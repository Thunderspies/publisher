#include "pack_authoring.hpp"
#include "authoring_store.hpp"
#include "util.h"

#include <mbedtls/sha256.h>
#include <piggle/piggle.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>

#ifdef _WIN32
#include <windows.h>
#define pack_seek _fseeki64
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#define pack_seek fseeko
#endif

struct pack_options {
	const char *input;
	struct pack_catalog *source;
	const char *repository;
	const char *output;
	const char *drop_list;
	uint64_t max_bytes;
	int compact;
	int expire;
	int include_base;
	int apply;
	publisher_progress_fn progress;
	void *state;
};

struct pack_record {
	char id[65];
	uint64_t size;
	int base;
	int live;
};

struct object_record {
	char id[65];
	char pack[65];
	uint64_t offset;
	uint64_t size;
	size_t order;
	size_t pack_order;
	int live;
	bool imported;
};

struct version_record {
	char id[PUBLISHER_FINGERPRINT_TEXT_CAPACITY];
	const char *json;
	size_t size;
	publisher_buffer *owned;
	int retired;
};

struct retired_record {
	char id[PUBLISHER_FINGERPRINT_TEXT_CAPACITY];
};

struct pack_catalog {
	pack_record *packs;
	size_t pack_count;
	size_t pack_capacity;
	object_record *objects;
	size_t object_count;
	size_t object_capacity;
	version_record *versions;
	size_t version_count;
	size_t version_capacity;
	retired_record *retired;
	size_t retired_count;
	size_t retired_capacity;
	publisher_buffer *source;
	int existing;
	char digest[65];
};

struct pack_summary {
	size_t versions;
	size_t packs;
	size_t dropped;
	uint64_t rewrite;
	uint64_t written;
	uint64_t expired_bytes;
	size_t expired_packs;
};

static publisher_status memory_error(publisher_error *error)
{
	return px_fail(error, PUBLISHER_MEMORY, "Cannot allocate pack catalog");
}

static publisher_status catalog_error(publisher_error *error)
{
	return px_fail(error, PUBLISHER_INTEGRITY, "Invalid pack catalog");
}

static void *grow(void *items, size_t item_size, size_t count,
	size_t *capacity)
{
	if (count < *capacity)
		return items;
	size_t limit = SIZE_MAX / item_size;
	if (count >= limit)
		return NULL;
	size_t next = count + 1;
	if (next < 32 && limit >= 32)
		next = 32;
	else if (count < limit / 2)
		next = count * 2;
	void *expanded = realloc(items, next * item_size);
	if (expanded)
		*capacity = next;
	return expanded;
}

static void clear_catalog(pack_catalog *catalog)
{
	for (size_t i = 0; i < catalog->version_count; ++i)
		publisher_buffer_free(&catalog->versions[i].owned);
	publisher_buffer_free(&catalog->source);
	free(catalog->retired);
	free(catalog->versions);
	free(catalog->objects);
	free(catalog->packs);
}

static int compare_objects(const void *left, const void *right)
{
	const object_record *a = (const object_record *)left;
	const object_record *b = (const object_record *)right;
	int name = strcmp(a->id, b->id);
	if (name)
		return name;
	return a->order < b->order ? -1 : a->order != b->order;
}

static int compare_object_key(const void *key, const void *value)
{
	return strcmp((const char *)key, ((const object_record *)value)->id);
}

static int compare_version_key(const void *key, const void *value)
{
	return strcmp((const char *)key, ((const version_record *)value)->id);
}

static int compare_retired_key(const void *key, const void *value)
{
	return strcmp((const char *)key, ((const retired_record *)value)->id);
}

static int compare_retired(const void *left, const void *right)
{
	return compare_retired_key(((const retired_record *)left)->id, right);
}

static int compare_order(const void *left, const void *right)
{
	const object_record *a = *(object_record *const *)left;
	const object_record *b = *(object_record *const *)right;
	return a->order < b->order ? -1 : a->order != b->order;
}

static int compare_pack_order(const void *left, const void *right)
{
	const object_record *a = *(object_record *const *)left;
	const object_record *b = *(object_record *const *)right;
	if (a->pack_order != b->pack_order)
		return a->pack_order < b->pack_order ? -1 : 1;
	if (a->offset != b->offset)
		return a->offset < b->offset ? -1 : 1;
	return strcmp(a->id, b->id);
}

static pack_record *find_pack(pack_catalog *catalog, const char *id)
{
	for (size_t i = 0; i < catalog->pack_count; ++i) {
		if (!strcmp(catalog->packs[i].id, id))
			return &catalog->packs[i];
	}
	return NULL;
}

static object_record *find_object(pack_catalog *catalog, const char *id,
	size_t sorted_count)
{
	return sorted_count ? (object_record *)bsearch(id, catalog->objects,
		sorted_count, sizeof(*catalog->objects), compare_object_key)
		: NULL;
}

static version_record *find_version(pack_catalog *catalog, const char *id,
	size_t sorted_count)
{
	return sorted_count ? (version_record *)bsearch(id, catalog->versions,
		sorted_count, sizeof(*catalog->versions), compare_version_key)
		: NULL;
}

static retired_record *find_retired(pack_catalog *catalog, const char *id)
{
	return catalog->retired_count ? (retired_record *)bsearch(id,
		catalog->retired, catalog->retired_count,
		sizeof(*catalog->retired), compare_retired_key) : NULL;
}

static bool is_retired(pack_catalog *catalog, const char *id)
{
	return find_retired(catalog, id) != NULL;
}

static publisher_status add_pack(pack_catalog *catalog, const char *id,
	uint64_t size, int base, publisher_error *error)
{
	pack_record *record = find_pack(catalog, id);
	if (record) {
		if (record->size != size)
			return catalog_error(error);
		record->base |= base;
		record->live = 1;
		return PUBLISHER_OK;
	}
	pack_record *items = (pack_record *)grow(catalog->packs, sizeof(*items),
		catalog->pack_count, &catalog->pack_capacity);
	if (!items)
		return memory_error(error);
	catalog->packs = items;
	record = &items[catalog->pack_count++];
	*record = {};
	strcpy(record->id, id);
	record->size = size;
	record->base = base;
	record->live = 1;
	return PUBLISHER_OK;
}

static publisher_status add_object(pack_catalog *catalog, const char *id,
	const char *pack, uint64_t offset, uint64_t size,
	publisher_error *error)
{
	object_record *items = (object_record *)grow(catalog->objects,
		sizeof(*items), catalog->object_count,
		&catalog->object_capacity);
	if (!items)
		return memory_error(error);
	catalog->objects = items;
	object_record *record = &items[catalog->object_count];
	*record = {};
	strcpy(record->id, id);
	if (pack)
		strcpy(record->pack, pack);
	record->offset = offset;
	record->size = size;
	record->order = catalog->object_count++;
	record->live = 1;
	return PUBLISHER_OK;
}

static publisher_status add_version(pack_catalog *catalog, const char *id,
	const char *json, size_t size, publisher_buffer *owned,
	publisher_error *error)
{
	version_record *items = (version_record *)grow(catalog->versions,
		sizeof(*items), catalog->version_count,
		&catalog->version_capacity);
	if (!items)
		return memory_error(error);
	catalog->versions = items;
	version_record *record = &items[catalog->version_count++];
	*record = {};
	strcpy(record->id, id);
	record->json = json;
	record->size = size;
	record->owned = owned;
	return PUBLISHER_OK;
}

static publisher_status add_retired(pack_catalog *catalog, const char *id,
	publisher_error *error)
{
	retired_record *items = (retired_record *)grow(catalog->retired,
		sizeof(*items), catalog->retired_count,
		&catalog->retired_capacity);
	if (!items)
		return memory_error(error);
	catalog->retired = items;
	strcpy(items[catalog->retired_count++].id, id);
	return PUBLISHER_OK;
}

static publisher_status read_catalog(pack_catalog *catalog, const char *root,
	int required, publisher_error *error)
{
	pack_repository input = {};
	pack_repository *decoded = &input;
	publisher_status status = px_read_location(root, px_catalog_path,
		px_catalog_limit, NULL, NULL, &decoded->catalog, error);
	if (status == PUBLISHER_NOT_FOUND && !required) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	if (status != PUBLISHER_OK)
		return status;
	catalog->existing = 1;
	status = px_hash(publisher_buffer_data(decoded->catalog),
		publisher_buffer_size(decoded->catalog), catalog->digest, error);
	if (status == PUBLISHER_OK)
		status = px_catalog_decode(decoded, 0, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < decoded->file_count;
	     ++i) {
		const pack_file *file = &decoded->files[i];
		status = add_pack(catalog, file->id, file->size, file->base,
			error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < decoded->object_count;
	     ++i) {
		const pack_object *object = &decoded->objects[i];
		status = add_object(catalog, object->digest, object->pack->id,
			object->offset, object->size, error);
		if (status == PUBLISHER_OK)
			catalog->objects[i].order = object->order;
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < decoded->version_count;
	     ++i) {
		const pack_version *version = &decoded->versions[i];
		status = add_version(catalog, version->id, version->metadata,
			version->size, NULL, error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < decoded->retired_count;
	     ++i)
		status = add_retired(catalog, decoded->retired[i], error);
	if (status == PUBLISHER_OK) {
		catalog->source = decoded->catalog;
		decoded->catalog = NULL;
	}
	px_packed_clear(decoded);
	return status;
}

static publisher_status add_reference(pack_catalog *catalog,
	const char *id, uint64_t size, size_t previous, publisher_error *error)
{
	if (!id)
		return PUBLISHER_OK;
	object_record *known = find_object(catalog, id, previous);
	if (known)
		return known->size == size ? PUBLISHER_OK :
			catalog_error(error);
	return add_object(catalog, id, NULL, 0, size, error);
}

static publisher_status deduplicate_objects(pack_catalog *catalog,
	publisher_error *error)
{
	if (!catalog->object_count)
		return PUBLISHER_OK;
	qsort(catalog->objects, catalog->object_count,
		sizeof(*catalog->objects), compare_objects);
	size_t out = 0;
	for (size_t i = 0; i < catalog->object_count; ++i) {
		object_record *object = &catalog->objects[i];
		if (out && !strcmp(catalog->objects[out - 1].id, object->id)) {
			if (catalog->objects[out - 1].size != object->size)
				return catalog_error(error);
			continue;
		}
		catalog->objects[out++] = *object;
	}
	catalog->object_count = out;
	return PUBLISHER_OK;
}

static publisher_status ingest_inventory(pack_catalog *catalog,
	const char *root, pack_summary *summary, publisher_error *error)
{
	publisher_repository_versions *inventory = NULL;
	publisher_status status = publisher_list_versions(root, &inventory,
		error);
	const publisher_repository_version *items =
		publisher_repository_versions_data(inventory);
	size_t count = publisher_repository_versions_count(inventory);
	size_t old_versions = catalog->version_count;
	size_t old_objects = catalog->object_count;
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const publisher_repository_version *entry = &items[i];
		if (find_version(catalog, entry->version, old_versions) ||
			is_retired(catalog, entry->version))
			continue;
		publisher_version *version = NULL;
		publisher_buffer *canonical = NULL;
		status = publisher_read_version(&root, 1, entry->name,
			entry->version, NULL, NULL, &version, error);
		if (status == PUBLISHER_OK) {
			const publisher_file_info *info =
				publisher_version_info(version);
			status = add_reference(catalog, info->sha256,
				info->stored_size, old_objects, error);
			if (status == PUBLISHER_OK)
				status = add_reference(catalog,
					info->header_sha256, info->header_size,
					old_objects, error);
			if (status == PUBLISHER_OK)
				status = px_version_serialize(version,
					&canonical, error);
		}
		if (status == PUBLISHER_OK)
			status = add_version(catalog, entry->version,
				(const char *)publisher_buffer_data(canonical),
				publisher_buffer_size(canonical), canonical,
				error);
		if (status == PUBLISHER_OK)
			canonical = NULL;
		publisher_buffer_free(&canonical);
		publisher_version_free(&version);
	}
	publisher_repository_versions_free(&inventory);
	summary->versions = catalog->version_count - old_versions;
	return status == PUBLISHER_OK ? deduplicate_objects(catalog, error)
		: status;
}

static publisher_status retire_versions(pack_catalog *catalog,
	const char *file, pack_summary *summary, publisher_error *error)
{
	if (!file)
		return PUBLISHER_OK;
	publisher_buffer *input = NULL;
	publisher_status status = px_read_file(file, px_catalog_limit, NULL, NULL,
		&input, error);
	if (status != PUBLISHER_OK)
		return status;
	const char *text = (const char *)publisher_buffer_data(input);
	size_t size = publisher_buffer_size(input);
	size_t previous = catalog->retired_count;
	for (size_t i = 0; status == PUBLISHER_OK && i < size;) {
		size_t start = i;
		while (i < size && text[i] != '\n')
			++i;
		size_t length = i - start;
		if (length && text[start + length - 1] == '\r')
			--length;
		if (i < size)
			++i;
		if (!length)
			continue;
		char id[PUBLISHER_FINGERPRINT_TEXT_CAPACITY] = {};
		if (length != sizeof(id) - 1 ||
			memchr(text + start, 0, length)) {
			status = px_fail(error, PUBLISHER_INVALID,
				"Drop list requires one fingerprint per line");
			break;
		}
		memcpy(id, text + start, length);
		if (!px_digest_valid(id, length)) {
			status = px_fail(error, PUBLISHER_INVALID,
				"Drop list contains a malformed fingerprint");
			break;
		}
		/* The new records are still unsorted until parsing finishes. */
		size_t append_count = catalog->retired_count;
		catalog->retired_count = previous;
		int retired = is_retired(catalog, id);
		catalog->retired_count = append_count;
		if (retired)
			continue;
		version_record *record = find_version(catalog, id,
			catalog->version_count);
		if (!record) {
			status = px_fail(error, PUBLISHER_NOT_FOUND,
				"Drop list fingerprint is absent from "
				"the catalog");
		} else if (!record->retired) {
			record->retired = 1;
			status = add_retired(catalog, id, error);
			++summary->dropped;
		}
	}
	publisher_buffer_free(&input);
	if (catalog->retired_count)
		qsort(catalog->retired, catalog->retired_count,
			sizeof(*catalog->retired), compare_retired);
	return status;
}

static publisher_status mark_object(pack_catalog *catalog, const char *id,
	uint64_t size, publisher_error *error)
{
	if (!id)
		return PUBLISHER_OK;
	object_record *object = find_object(catalog, id, catalog->object_count);
	if (!object || object->size != size)
		return catalog_error(error);
	object->live = 1;
	return PUBLISHER_OK;
}

static publisher_status mark_retained(pack_catalog *catalog,
	publisher_error *error)
{
	for (size_t i = 0; i < catalog->object_count; ++i)
		catalog->objects[i].live = 0;
	for (size_t i = 0; i < catalog->version_count; ++i) {
		const version_record *record = &catalog->versions[i];
		if (record->retired)
			continue;
		publisher_version *version = NULL;
		publisher_status status = publisher_version_decode(record->json,
			record->size, record->id, &version, error);
		if (status == PUBLISHER_OK) {
			const publisher_file_info *info =
				publisher_version_info(version);
			status = mark_object(catalog, info->sha256,
				info->stored_size, error);
			if (status == PUBLISHER_OK)
				status = mark_object(catalog,
					info->header_sha256, info->header_size,
					error);
		}
		publisher_version_free(&version);
		if (status != PUBLISHER_OK)
			return status;
	}
	return PUBLISHER_OK;
}

static publisher_status encode_catalog(pack_catalog *catalog,
	publisher_buffer **out, publisher_error *error)
{
	pack_repository records = {};
	auto *file_indexes = (size_t *)calloc(catalog->pack_count,
		sizeof(size_t));
	records.files = (pack_file *)calloc(catalog->pack_count,
		sizeof(pack_file));
	records.objects = (pack_object *)calloc(catalog->object_count,
		sizeof(pack_object));
	records.versions = (pack_version *)calloc(catalog->version_count,
		sizeof(pack_version));
	records.retired = (const char **)calloc(catalog->retired_count,
		sizeof(const char *));
	publisher_status status = PUBLISHER_OK;
	if ((catalog->pack_count && (!file_indexes || !records.files)) ||
	    (catalog->object_count && !records.objects) ||
	    (catalog->version_count && !records.versions) ||
	    (catalog->retired_count && !records.retired))
		status = memory_error(error);
	for (size_t i = 0; status == PUBLISHER_OK && i < catalog->pack_count;
	     ++i) {
		const pack_record *pack = &catalog->packs[i];
		if (pack->live) {
			file_indexes[i] = records.file_count;
			records.files[records.file_count++] =
				{pack->id, pack->size, pack->base != 0};
		}
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < catalog->object_count;
	     ++i) {
		const object_record *object = &catalog->objects[i];
		if (object->live) {
			const pack_record *pack = find_pack(catalog, object->pack);
			size_t index = file_indexes[pack - catalog->packs];
			records.objects[records.object_count++] = {object->id,
				&records.files[index], 0, object->offset,
				object->size, 0};
		}
	}
	if (status == PUBLISHER_OK) {
		for (size_t i = 0; i < catalog->version_count; ++i) {
			const version_record *version = &catalog->versions[i];
			if (!version->retired)
				records.versions[records.version_count++] =
					{version->id, version->json,
					 version->size};
		}
		for (size_t i = 0; i < catalog->retired_count; ++i)
			records.retired[records.retired_count++] =
				catalog->retired[i].id;
		status = px_catalog_encode(&records, out, error);
	}
	free(file_indexes);
	px_packed_clear(&records);
	return status;
}

static publisher_status write_catalog(pack_catalog *catalog, const char *root,
	publisher_error *error, bool keep_layers = false)
{
	for (size_t i = 0; !keep_layers && i < catalog->pack_count; ++i)
		catalog->packs[i].live = 0;
	for (size_t i = 0; i < catalog->object_count; ++i) {
		const object_record *record = &catalog->objects[i];
		if (!record->live)
			continue;
		pack_record *pack = find_pack(catalog, record->pack);
		if (!pack)
			return catalog_error(error);
		pack->live = 1;
	}
	char *path = px_join(root, px_catalog_path);
	publisher_buffer *bytes = NULL;
	publisher_status status = path ? encode_catalog(catalog, &bytes, error)
		: memory_error(error);
	if (status == PUBLISHER_OK)
		status = px_write(path, publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), catalog->existing, NULL,
			NULL, error);
	free(path);
	publisher_buffer_free(&bytes);
	return status;
}

static char *pack_path(const char *root, const char *id)
{
	char relative[sizeof("packs/") + 64 + sizeof(".hogg")];
	snprintf(relative, sizeof(relative), "packs/%s.hogg", id);
	return px_join(root, relative);
}

static publisher_status piggle_status(pg_status code, const pg_error *detail,
	publisher_error *error)
{
	if (code == PG_OK)
		return PUBLISHER_OK;
	if (error) {
		px_fail(error, PUBLISHER_IO,
			"Piggle could not build or read pack");
		snprintf(error->message, sizeof(error->message),
			"Piggle could not build or read pack (%d)", (int)code);
		error->native_code = detail->native_code;
	}
	return PUBLISHER_IO;
}

static publisher_status stage_object(pg_archive_builder *builder,
	pack_catalog *catalog, const pack_options *options,
	const object_record *record, publisher_error *error)
{
	char relative[sizeof("objects/") + 64];
	snprintf(relative, sizeof(relative), "objects/%s", record->id);
	const char *input_root = options->input ? options->input :
		options->output;
	char *path = options->compact ? pack_path(input_root, record->pack)
		: px_join(options->repository, relative);
	if (!path)
		return memory_error(error);
	char observation[256];
	uint64_t size = 0;
	FILE *input = NULL;
	publisher_status status = px_open_source(path, &input, observation,
		&size, error);
	free(path);
	const pack_record *pack = options->compact ?
		find_pack(options->source ? options->source : catalog,
			record->pack) : NULL;
	if (status == PUBLISHER_OK && (options->compact ?
		!pack || size != pack->size : size != record->size))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Pack source length differs from its catalog");
	if (status == PUBLISHER_OK && (record->offset > INT64_MAX ||
		pack_seek(input, (int64_t)record->offset, SEEK_SET)))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot seek pack source");

	pg_writer *writer = NULL;
	pg_error detail = {};
	pg_write_options write_options;
	pg_write_options_init(&write_options, record->size);
	write_options.entry.compression = PG_COMPRESS_NEVER;
	write_options.entry.cached_header_policy = PG_HEADER_CACHE_NONE;
	if (status == PUBLISHER_OK) {
		pg_status code = pg_writer_open_archive_builder(builder,
			record->id, &write_options, &writer, &detail);
		status = piggle_status(code, &detail, error);
	}
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	if (status == PUBLISHER_OK && mbedtls_sha256_starts(&hash, 0))
		status = px_fail(error, PUBLISHER_IO, "Cannot start SHA-256");
	unsigned char buffer[64 * 1024];
	uint64_t remaining = record->size;
	if (status == PUBLISHER_OK)
		status = px_progress(options->progress, options->state,
			"pack", record->id, 0, record->size, error);
	while (status == PUBLISHER_OK && remaining) {
		size_t length = remaining < sizeof(buffer) ?
			(size_t)remaining : sizeof(buffer);
		if (fread(buffer, 1, length, input) != length ||
			mbedtls_sha256_update(&hash, buffer, length)) {
			status = px_fail(error, PUBLISHER_IO,
				"Cannot read pack source");
			break;
		}
		size_t written;
		pg_status code = pg_writer_write(writer, buffer, length,
			&written, &detail);
		status = piggle_status(code, &detail, error);
		remaining -= length;
		if (status == PUBLISHER_OK)
			status = px_progress(options->progress, options->state,
				"pack", record->id, record->size - remaining,
				record->size, error);
	}
	if (status == PUBLISHER_OK) {
		unsigned char digest[32];
		char hex[65];
		if (mbedtls_sha256_finish(&hash, digest)) {
			status = px_fail(error, PUBLISHER_IO,
				"Cannot finish SHA-256");
		} else {
			px_hex_encode(digest, sizeof(digest), hex);
			if (strcmp(hex, record->id))
				status = px_fail(error, PUBLISHER_INTEGRITY,
					"Pack source SHA-256 mismatch");
		}
	}
	mbedtls_sha256_free(&hash);
	if (input && fclose(input) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close pack source");
	if (status == PUBLISHER_OK)
		status = piggle_status(pg_writer_finish(writer, &detail),
			&detail, error);
	pg_status closed = pg_writer_close(&writer, &detail);
	if (status == PUBLISHER_OK)
		status = piggle_status(closed, &detail, error);
	return status;
}

static uint64_t little_endian(const unsigned char *bytes, size_t length)
{
	uint64_t value = 0;
	for (size_t i = 0; i < length; ++i)
		value |= (uint64_t)bytes[i] << (i * 8);
	return value;
}

/* Piggle supplies final record indexes. HOGG10 stores archive-relative
	* offsets and lengths in the first twelve bytes of each table record. */
static publisher_status index_pack(pg_context *context, pack_catalog *catalog,
	const char *path, const char *id, FILE *bytes, uint64_t size,
	size_t expected_count, publisher_error *error)
{
	unsigned char header[24];
	if (fread(header, 1, sizeof(header), bytes) != sizeof(header) ||
		little_endian(header, 4) != 0xdeadf00d ||
		little_endian(header + 4, 2) != 10)
		return catalog_error(error);
	uint64_t table = 24 + little_endian(header + 6, 2) +
		little_endian(header + 20, 2);
	uint64_t slots = little_endian(header + 8, 4) / 32;
	pg_source *source = NULL;
	pg_cursor *cursor = NULL;
	pg_source_options options = {PG_HOGG10, PG_READ, PG_CHECKSUM_LOGICAL};
	pg_error detail = {};
	publisher_status status = piggle_status(pg_source_open(context, path,
		&options, &source, &detail), &detail, error);
	if (status == PUBLISHER_OK)
		status = piggle_status(pg_source_files(source, NULL, &cursor,
			&detail), &detail, error);
	size_t count = 0;
	while (status == PUBLISHER_OK) {
		pg_file *file = NULL;
		pg_status code = pg_cursor_next(cursor, &file, &detail);
		if (code == PG_END)
			break;
		status = piggle_status(code, &detail, error);
		pg_file_info info = {};
		if (status == PUBLISHER_OK)
			status = piggle_status(pg_file_inspect(file, &info,
				&detail), &detail, error);
		if (status == PUBLISHER_OK) {
			object_record *record = find_object(catalog,
				info.canonical_name, catalog->object_count);
			unsigned char slot[12];
			if (!record || info.archive_record >= slots ||
				pack_seek(bytes, (int64_t)(table +
					info.archive_record * 32), SEEK_SET) ||
				fread(slot, 1, sizeof(slot), bytes) !=
					sizeof(slot)) {
				status = catalog_error(error);
			} else {
				uint64_t offset = little_endian(slot, 8);
				uint64_t length = little_endian(slot + 8, 4);
				if (length != record->size || offset > size ||
					length > size - offset) {
					status = catalog_error(error);
				} else {
					record->offset = offset;
					strcpy(record->pack, id);
					++count;
				}
			}
		}
		pg_file_close(&file, NULL);
	}
	if (status == PUBLISHER_OK && count != expected_count)
		status = catalog_error(error);
	pg_cursor_close(&cursor, NULL);
	pg_source_close(&source, NULL);
	return status;
}

static publisher_status pack_digest(FILE *file, uint64_t size, char out[65],
	publisher_error *error)
{
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	int failed = mbedtls_sha256_starts(&hash, 0);
	unsigned char bytes[64 * 1024];
	while (!failed && size) {
		size_t count = size < sizeof(bytes) ? (size_t)size :
			sizeof(bytes);
		failed = fread(bytes, 1, count, file) != count ||
			mbedtls_sha256_update(&hash, bytes, count);
		size -= count;
	}
	unsigned char digest[32];
	failed = failed || mbedtls_sha256_finish(&hash, digest) ||
		pack_seek(file, 0, SEEK_SET);
	mbedtls_sha256_free(&hash);
	if (failed)
		return px_fail(error, PUBLISHER_IO,
			"Cannot hash finished HOGG");
	px_hex_encode(digest, sizeof(digest), out);
	return PUBLISHER_OK;
}

#ifdef _WIN32
static wchar_t *wide_path(const char *path)
{
	int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		path, -1, NULL, 0);
	wchar_t *wide = length ? (wchar_t *)malloc(
		(size_t)length * sizeof(*wide)) : NULL;
	if (wide && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		path, -1, wide, length)) {
		free(wide);
		wide = NULL;
	}
	return wide;
}
#endif

static int move_pack(const char *source, const char *destination)
{
#ifdef _WIN32
	wchar_t *wide_source = wide_path(source);
	wchar_t *wide_target = wide_path(destination);
	int moved = wide_source && wide_target &&
		MoveFileExW(wide_source, wide_target, MOVEFILE_WRITE_THROUGH);
	free(wide_source);
	free(wide_target);
	return moved;
#else
	return rename(source, destination) == 0;
#endif
}

static publisher_status publish_pack(const char *source, const char *target,
	uint64_t expected_size, const char *id, publisher_error *error)
{
	publisher_status status = px_inspect(target, 0, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return move_pack(source, target) ? PUBLISHER_OK :
			px_fail(error, PUBLISHER_IO, "Cannot publish HOGG");
	}
	if (status != PUBLISHER_OK)
		return status;
	/* A prior generation may already have published these exact bytes. */
	char observation[256];
	uint64_t size;
	FILE *bytes = NULL;
	status = px_open_source(target, &bytes, observation, &size, error);
	if (status == PUBLISHER_OK && size != expected_size)
		status = catalog_error(error);
	if (status == PUBLISHER_OK)
		status = px_hash_stream(bytes, size, id, NULL, NULL, error);
	if (bytes)
		fclose(bytes);
	return status;
}

static publisher_status build_pack(pack_catalog *catalog,
	const pack_options *options, object_record *const *items, size_t count,
	int base, pack_summary *summary, publisher_error *error)
{
	char *temporary = px_join(options->output, ".next-pack.hogg");
	if (!temporary)
		return memory_error(error);
	pg_context *context = NULL;
	pg_archive_builder *builder = NULL;
	pg_archive_build_options build = {};
	build.archive.format = PG_HOGG10;
	build.archive.flags = PG_OVERWRITE;
	build.staging_directory = options->output;
	build.hogg_user_capacity = count;

	pg_error detail = {};
	publisher_status status = piggle_status(pg_context_open(&context,
		&detail), &detail, error);
	if (status == PUBLISHER_OK)
		status = piggle_status(pg_archive_builder_create_config(context,
			temporary, &build, &builder, &detail), &detail, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i)
		status = stage_object(builder, catalog, options, items[i],
			error);
	if (status == PUBLISHER_OK)
		status = piggle_status(pg_archive_builder_finish(builder,
			&detail), &detail, error);
	pg_archive_builder_close(&builder, NULL);

	FILE *bytes = NULL;
	char observation[256], id[65];
	uint64_t size = 0;
	if (status == PUBLISHER_OK)
		status = px_open_source(temporary, &bytes, observation, &size,
			error);
	if (status == PUBLISHER_OK)
		status = pack_digest(bytes, size, id, error);
	if (status == PUBLISHER_OK)
		status = index_pack(context, catalog, temporary, id, bytes,
			size, count, error);
	if (bytes && fclose(bytes) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close finished HOGG");
	if (status == PUBLISHER_OK) {
		char *path = pack_path(options->output, id);
		status = path ? publish_pack(temporary, path, size, id, error)
			: memory_error(error);
		free(path);
	}
	if (status == PUBLISHER_OK)
		status = add_pack(catalog, id, size, base, error);
	if (status == PUBLISHER_OK) {
		++summary->packs;
		summary->written += size;
	}
	pg_context_close(&context, NULL);
	px_remove(temporary, NULL);
	free(temporary);
	return status;
}

static publisher_status rebuild(pack_catalog *catalog,
	const pack_options *options, pack_summary *summary,
	publisher_error *error)
{
	if (!catalog->object_count)
		return PUBLISHER_OK;
	object_record **items = (object_record **)malloc(
		catalog->object_count * sizeof(*items));
	if (!items)
		return memory_error(error);
	size_t count = 0;
	for (size_t i = 0; i < catalog->object_count; ++i) {
		object_record *record = &catalog->objects[i];
		pack_record *pack = options->compact ?
			find_pack(catalog, record->pack) : NULL;
		if (record->live && (options->compact ?
			pack && (!pack->base || options->include_base) :
			!*record->pack)) {
			if (pack)
				record->pack_order =
					(size_t)(pack - catalog->packs);
			items[count++] = record;
		}
	}
	/* Keep the proximity of entries in an existing patch. */
	qsort(items, count, sizeof(*items),
		options->compact ? compare_pack_order : compare_order);
	uint64_t limit = options->max_bytes ? options->max_bytes : UINT64_MAX;
	publisher_status status = PUBLISHER_OK;
	for (size_t start = 0; status == PUBLISHER_OK && start < count;) {
		size_t end = start;
		uint64_t bytes = 0;
		/* Reserve record, name and index overhead on bounded packs. */
		uint64_t planned = 5 * 1024;
		do {
			uint64_t size = items[end]->size;
			if (size > UINT32_MAX - 1) {
				status = px_fail(error, PUBLISHER_CAPACITY,
					"An object exceeds the HOGG entry "
					"limit");
				break;
			}
			uint64_t cost = size + 128;
			if (end > start && (planned > limit ||
				cost > limit - planned))
				break;
			planned += cost;
			bytes += size;
			++end;
		} while (end < count);
		summary->rewrite += bytes;
		if (status == PUBLISHER_OK && options->apply)
			status = build_pack(catalog, options, items + start,
				end - start, !catalog->existing ||
					options->include_base, summary, error);
		else if (status == PUBLISHER_OK)
			++summary->packs;
		start = end;
	}
	free(items);
	return status;
}

/* Keep the inode in place so every writer sees the same lock. The OS
	* releases it automatically when the owning process closes or exits. */
struct pack_lock {
#ifdef _WIN32
	HANDLE handle;
#else
	int descriptor;
#endif
};

static publisher_status lock_repository(const char *path, pack_lock *lock,
	publisher_error *error)
{
#ifdef _WIN32
	wchar_t *native = wide_path(path);
	if (!native)
		return memory_error(error);
	HANDLE handle = CreateFileW(native, GENERIC_READ | GENERIC_WRITE,
		0, NULL, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	DWORD code = GetLastError();
	free(native);
	if (handle == INVALID_HANDLE_VALUE)
		return px_fail(error, code == ERROR_SHARING_VIOLATION ?
			PUBLISHER_BUSY : PUBLISHER_IO,
			"Cannot lock packed file repository");
	BY_HANDLE_FILE_INFORMATION file;
	if (!GetFileInformationByHandle(handle, &file) ||
		(file.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY |
			FILE_ATTRIBUTE_REPARSE_POINT))) {
		CloseHandle(handle);
		return px_fail(error, PUBLISHER_CONFLICT,
			"Unsafe pack lock file");
	}
	lock->handle = handle;
#else
	int descriptor = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC,
		0600);
	if (descriptor < 0)
		return px_fail(error, PUBLISHER_IO, "Cannot open pack lock");
	struct stat file;
	if (fstat(descriptor, &file) || !S_ISREG(file.st_mode)) {
		close(descriptor);
		return px_fail(error, PUBLISHER_CONFLICT,
			"Unsafe pack lock file");
	}
	if (flock(descriptor, LOCK_EX | LOCK_NB)) {
		int code = errno;
		close(descriptor);
		return px_fail(error, code == EWOULDBLOCK ? PUBLISHER_BUSY :
			PUBLISHER_IO, "Cannot lock packed file repository");
	}
	lock->descriptor = descriptor;
#endif
	return PUBLISHER_OK;
}

static void unlock_repository(pack_lock *lock)
{
#ifdef _WIN32
	CloseHandle(lock->handle);
#else
	close(lock->descriptor);
#endif
}

static publisher_status describe_layer(px_pack_result *out, const char *id,
	publisher_error *error);

static publisher_status expire_packs(pack_catalog *catalog, const char *root,
	const pack_options *options, px_pack_result *plan,
	pack_summary *summary, publisher_error *error)
{
	publisher_strings *names = NULL;
	publisher_status status = px_list(root, &names, error);
	size_t count = publisher_strings_count(names);
	const char *const *items = publisher_strings_data(names);
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		if (strlen(items[i]) != 64 + strlen(".hogg") ||
			strcmp(items[i] + 64, ".hogg"))
			continue;
		char id[65] = {};
		memcpy(id, items[i], 64);
		if (!px_digest_valid(id, 64) || find_pack(catalog, id))
			continue;
		char *path = px_join(root, items[i]);
		if (!path) {
			status = memory_error(error);
			break;
		}
		char observation[256];
		uint64_t size = 0;
		FILE *source = NULL;
		status = px_open_source(path, &source, observation, &size,
			error);
		if (status == PUBLISHER_CONFLICT ||
			status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			free(path);
			status = PUBLISHER_OK;
			continue;
		}
		unsigned char header[6];
		int hogg = status == PUBLISHER_OK &&
			fread(header, 1, sizeof(header), source) ==
				sizeof(header) &&
			little_endian(header, 4) == 0xdeadf00d &&
			little_endian(header + 4, 2) == 10;
		if (hogg) {
			status = px_hash_stream(source, size, id,
				options->progress, options->state, error);
			if (status == PUBLISHER_INTEGRITY) {
				px_clear(error);
				status = PUBLISHER_OK;
				hogg = 0;
			}
		}
		if (source && fclose(source) && status == PUBLISHER_OK)
			status = px_fail(error, PUBLISHER_IO,
				"Cannot close expired pack");
		if (status == PUBLISHER_OK && hogg) {
			if (plan)
				status = describe_layer(plan, id, error);
			else if (options->apply)
				status = px_remove(path, error);
		}
		if (status == PUBLISHER_OK && hogg) {
			++summary->expired_packs;
			summary->expired_bytes += size;
		}
		free(path);
	}
	publisher_strings_free(&names);
	return status;
}

static publisher_status pack_operation(const pack_options *options,
	pack_summary *summary, publisher_error *error)
{
	char *packs = px_join(options->output, "packs");
	char *lock = px_join(options->output, ".pack.lock");
	pack_catalog catalog = {};
	publisher_status status = packs && lock ? PUBLISHER_OK
		: memory_error(error);
	pack_lock repository_lock = {};
	int locked = 0;
	if (status == PUBLISHER_OK && options->repository)
		status = px_inspect(options->repository, 1, error);
	if (status == PUBLISHER_OK && options->apply) {
		if (options->compact || options->expire)
			status = px_inspect(packs, 1, error);
		else
			status = px_mkdirs(packs, error);
		if (status == PUBLISHER_OK) {
			status = lock_repository(lock, &repository_lock,
				error);
			locked = status == PUBLISHER_OK;
		}
	}
	if (status == PUBLISHER_OK)
		status = read_catalog(&catalog, options->output,
			options->compact || options->expire, error);
	if (status == PUBLISHER_OK && !options->compact && !options->expire)
		status = ingest_inventory(&catalog, options->repository,
			summary, error);
	if (status == PUBLISHER_OK && options->compact)
		status = retire_versions(&catalog, options->drop_list, summary,
			error);
	if (status == PUBLISHER_OK)
		status = mark_retained(&catalog, error);
	if (status == PUBLISHER_OK)
		status = options->expire ? expire_packs(&catalog, packs,
			options, NULL, summary, error) :
			rebuild(&catalog, options, summary, error);
	if (status == PUBLISHER_OK && options->apply && !options->expire &&
		(!catalog.existing || summary->packs || summary->versions ||
			summary->dropped))
		status = write_catalog(&catalog, options->output, error);
	if (locked)
		unlock_repository(&repository_lock);
	clear_catalog(&catalog);
	free(packs);
	free(lock);
	return status;
}

static constexpr const char *staging_path = ".publisher/staging";

struct px_pack_capture {
	pack_lock lock;
};

static publisher_status lock_pack_root(const char *root, pack_lock *lock,
	publisher_error *error)
{
	char *path = px_join(root, ".publisher/pack.lock");
	publisher_status status = path ? lock_repository(path, lock, error)
		: memory_error(error);
	free(path);
	return status;
}

publisher_status px_pack_init(const char *root, publisher_error *error)
{
	bool managed = false;
	publisher_status status = px_pack_managed(root, &managed, error);
	if (status != PUBLISHER_OK || managed)
		return status;
	const char *const loose_paths[] = {"versions", "objects"};
	for (const char *relative : loose_paths) {
		char *path = px_join(root, relative);
		status = path ? px_inspect(path, 1, error) :
			memory_error(error);
		free(path);
		if (status != PUBLISHER_NOT_FOUND)
			return status == PUBLISHER_OK
				? px_fail(error, PUBLISHER_CONFLICT,
					"Repository already has loose storage")
				: status;
		px_clear(error);
	}
	const char *const children[] = {".publisher", staging_path, "packs"};
	/* Establish the lock parent before initializing publication state. */
	for (const char *relative : children) {
		char *path = px_join(root, relative);
		status = path ? px_mkdirs(path, error) : memory_error(error);
		free(path);
		if (status != PUBLISHER_OK)
			return status;
	}
	pack_lock lock = {};
	status = lock_pack_root(root, &lock, error);
	if (status != PUBLISHER_OK)
		return status;
	pack_catalog catalog = {};
	status = px_pack_managed(root, &managed, error);
	if (status == PUBLISHER_OK && !managed) {
		status = read_catalog(&catalog, root, false, error);
		if (status == PUBLISHER_OK && (catalog.version_count ||
				catalog.pack_count || catalog.retired_count))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Repository already contains a pack export");
		if (status == PUBLISHER_OK && !catalog.existing)
			status = write_catalog(&catalog, root, error, true);
		char *path = px_join(root, px_managed_marker_path);
		if (status == PUBLISHER_OK)
			status = path ? px_write(path, px_managed_marker,
				sizeof(px_managed_marker) - 1, 0, NULL, NULL, error) :
				memory_error(error);
		free(path);
	}
	clear_catalog(&catalog);
	unlock_repository(&lock);
	return status;
}

publisher_status px_pack_capture_open(const char *root, bool wip,
	char **staging,
	px_pack_capture **guard, publisher_error *error)
{
	*staging = NULL;
	*guard = NULL;
	bool managed = false;
	publisher_status status = px_pack_managed(root, &managed, error);
	if (status != PUBLISHER_OK)
		return status;
	if (wip && !managed) {
		px_log("error", "capture_wip", "unmanaged_repository",
			PUBLISHER_INVALID, root);
		return px_fail(error, PUBLISHER_INVALID,
			"WIP requires a managed packed repository");
	}
	if (!managed) {
		char *catalog = px_join(root, px_catalog_path);
		status = catalog ? px_inspect(catalog, 0, error) :
			memory_error(error);
		free(catalog);
		if (status == PUBLISHER_OK)
			return px_fail(error, PUBLISHER_CONFLICT,
				"Cannot capture into a packed export");
		if (status != PUBLISHER_NOT_FOUND)
			return status;
		px_clear(error);
	}
	char *path = managed ? px_join(root, staging_path) : px_strdup(root);
	if (!path)
		return memory_error(error);
	if (managed) {
		px_pack_capture *writer = (px_pack_capture *)
			calloc(1, sizeof(*writer));
		status = writer ? lock_pack_root(root, &writer->lock, error)
			: memory_error(error);
		if (status != PUBLISHER_OK) {
			free(path);
			free(writer);
			return status;
		}
		*guard = writer;
	}
	if (wip) {
		/* The pack count is in the fixed header for both layouts. */
		char *catalog = px_join(root, px_catalog_path);
		FILE *file = NULL;
		char observation[256];
		uint64_t size = 0;
		unsigned char header[12];
		status = catalog ? px_open_source(catalog, &file, observation,
			&size, error) : memory_error(error);
		free(catalog);
		if (status == PUBLISHER_OK &&
			fread(header, 1, sizeof(header), file) !=
				sizeof(header))
			status = catalog_error(error);
		if (file)
			fclose(file);
		if (status == PUBLISHER_OK && !little_endian(header + 8, 4))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Pack the base before capturing WIP versions");
		if (status != PUBLISHER_OK) {
			px_log("error", "capture_wip", "base_unavailable",
				status, root);
			px_pack_capture_close(guard);
			free(path);
			return status;
		}
	}
	*staging = path;
	return PUBLISHER_OK;
}

void px_pack_capture_close(px_pack_capture **guard)
{
	if (!guard || !*guard)
		return;
	unlock_repository(&(*guard)->lock);
	free(*guard);
	*guard = NULL;
}

void px_store_clear(px_authoring_store *store)
{
	px_packed_clear(&store->published);
	px_packed_clear(&store->temporary);
	free(store->local);
}

publisher_status px_store_read(px_authoring_store *store, const char *root,
	const char *name, const char *version, publisher_progress_fn progress,
	void *state, publisher_version **out, publisher_error *error,
	bool *temporary)
{
	auto status = px_read_version_cached(&root, root ? 1 : 0, name,
		version, progress, state, out, error, &store->published);
	if (status != PUBLISHER_NOT_FOUND || !store->published.catalog)
		return status;
	if (!store->checked) {
		bool managed = false;
		status = px_pack_managed(root, &managed, error);
		if (status != PUBLISHER_OK)
			return status;
		if (managed) {
			store->local = px_join(root, px_wip_path);
			if (!store->local)
				return memory_error(error);
		}
		store->checked = true;
	}
	if (!store->local || px_packed_is_retired(&store->published, version))
		return PUBLISHER_NOT_FOUND;
	if (temporary)
		*temporary = true;
	const char *path = store->local;
	return px_read_version_cached(&path, 1, name, version, progress, state,
		out, error, &store->temporary);
}

publisher_status px_pack_read_history(const char *root, const char *version,
	publisher_version **out, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	*out = NULL;
	bool managed = false;
	publisher_status status = px_pack_managed(root, &managed, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!managed)
		return publisher_read_version(&root, 1, NULL, version, progress,
			state, out, error);
	char *path = px_join(root, staging_path);
	status = path ? publisher_read_version(&path, 1, NULL, version,
		progress, state, out, error) : memory_error(error);
	free(path);
	return status;
}

static char *private_record_path(const char *root, const char *kind,
	const char *version)
{
	char relative[200];
	snprintf(relative, sizeof(relative), ".publisher/%s/%s", kind,
		version);
	return px_join(root, relative);
}

static publisher_status queued_restore(const char *root, const char *version,
	bool *out, publisher_error *error)
{
	char *path = private_record_path(root, "restores", version);
	publisher_status status = path ? px_inspect(path, 0, error)
		: memory_error(error);
	free(path);
	*out = status == PUBLISHER_OK;
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	return status;
}

static publisher_status retirement_time(const char *root, const char *version,
	int64_t *out, publisher_error *error)
{
	char *path = private_record_path(root, "retirements", version);
	publisher_buffer *bytes = NULL;
	publisher_status status = path ? px_read_file(path, 32, NULL, NULL,
		&bytes, error) : memory_error(error);
	free(path);
	*out = 0;
	if (status == PUBLISHER_OK) {
		const char *text = (const char *)publisher_buffer_data(bytes);
		char *end;
		errno = 0;
		intmax_t value = strtoimax(text, &end, 10);
		if (errno || value <= 0 || value > INT64_MAX || *end ||
			end - text != (ptrdiff_t)publisher_buffer_size(bytes))
			status = catalog_error(error);
		else
			*out = (int64_t)value;
	}
	publisher_buffer_free(&bytes);
	return status;
}

static publisher_status record_retirement(const char *root,
	const char *version, publisher_error *error)
{
	int64_t now;
	if (!px_unix_time_ms(&now) || now < 1000)
		return px_fail(error, PUBLISHER_IO,
			"Cannot determine retirement time");
	char stamp[32];
	int length = snprintf(stamp, sizeof(stamp), "%" PRId64, now);
	char *path = private_record_path(root, "retirements", version);
	publisher_status status = path ? px_write(path, stamp, length, 1,
		NULL, NULL, error) : memory_error(error);
	free(path);
	return status;
}

static int compare_view_key(const void *key, const void *value)
{
	const px_pack_entry *entry = (const px_pack_entry *)value;
	return strcmp((const char *)key, entry->version);
}

static int compare_view_entries(const void *left, const void *right)
{
	return compare_view_key(((const px_pack_entry *)left)->version, right);
}

void px_pack_view_free(px_pack_view **view)
{
	if (view && *view) {
		free((*view)->entries);
		free(*view);
		*view = NULL;
	}
}

const px_pack_entry *px_pack_find(const px_pack_view *view, const char *version)
{
	return view && view->count && version ? (const px_pack_entry *)bsearch(
		version, view->entries, view->count, sizeof(*view->entries),
		compare_view_key) : NULL;
}

publisher_status px_pack_inventory(const char *root,
	const publisher_repository_versions *inventory, px_pack_view **out,
	publisher_error *error)
{
	*out = NULL;
	px_pack_view *view = (px_pack_view *)calloc(1, sizeof(*view));
	if (!view)
		return memory_error(error);
	pack_catalog catalog = {};
	publisher_status status = px_pack_managed(root, &view->packed, error);
	if (status == PUBLISHER_OK && view->packed)
		status = read_catalog(&catalog, root, true, error);
	view->has_base = catalog.pack_count > 0;
	pack_catalog temporary = {};
	char *path = px_join(root, px_wip_path);
	if (status == PUBLISHER_OK && view->packed)
		status = path ? read_catalog(&temporary, path, false, error)
			: memory_error(error);
	const publisher_repository_version *items =
		publisher_repository_versions_data(inventory);
	view->count = publisher_repository_versions_count(inventory);
	if (status == PUBLISHER_OK && view->count) {
		view->entries = (px_pack_entry *)
			calloc(view->count, sizeof(*view->entries));
		if (!view->entries)
			status = memory_error(error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < view->count; ++i) {
		px_pack_entry *entry = &view->entries[i];
		strcpy(entry->version, items[i].version);
		if (!view->packed || find_version(&catalog, entry->version,
				catalog.version_count))
			continue;
		entry->wip = inventory->wip[i] &&
			!is_retired(&catalog, entry->version);
		if (entry->wip && find_version(&temporary, entry->version,
				temporary.version_count))
			continue;
		entry->status = PX_PACK_PENDING;
		if (is_retired(entry->wip ? &temporary : &catalog,
				entry->version)) {
			const char *store = entry->wip ? path : root;
			bool queued = false;
			status = retirement_time(store, entry->version,
				&entry->retired_unix_ms, error);
			if (status == PUBLISHER_OK)
				status = queued_restore(store, entry->version,
					&queued, error);
			if (!queued)
				entry->status = PX_PACK_RETIRED;
		}
	}
	free(path);
	clear_catalog(&temporary);
	clear_catalog(&catalog);
	if (status == PUBLISHER_OK) {
		if (view->count > 1)
			qsort(view->entries, view->count,
				sizeof(*view->entries), compare_view_entries);
		*out = view;
	} else {
		px_pack_view_free(&view);
	}
	return status;
}

void px_pack_result_clear(px_pack_result *out)
{
	if (out) {
		publisher_strings_free(&out->layers);
		*out = {};
	}
}

static publisher_status describe_layer(px_pack_result *out, const char *id,
	publisher_error *error)
{
	if (!out->layers)
		out->layers = (publisher_strings *)
			calloc(1, sizeof(*out->layers));
	if (!out->layers || out->layers->count >= SIZE_MAX / sizeof(char *))
		return memory_error(error);
	publisher_strings *list = out->layers;
	char **entries = (char **)realloc(list->items,
		(list->count + 1) * sizeof(*entries));
	if (!entries)
		return memory_error(error);
	list->items = entries;
	char *copy = px_strdup(id);
	if (!copy)
		return memory_error(error);
	entries[list->count++] = copy;
	return PUBLISHER_OK;
}

static void remove_retired_record(pack_catalog *catalog, const char *version)
{
	retired_record *record = find_retired(catalog, version);
	if (!record)
		return;
	retired_record *end = catalog->retired + catalog->retired_count;
	memmove(record, record + 1, (end - record - 1) * sizeof(*record));
	--catalog->retired_count;
}

static publisher_status load_pending(pack_catalog *catalog, const char *root,
	const char *staging, const publisher_repository_versions *inventory,
	pack_catalog *permanent, px_pack_result *out, publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	const publisher_repository_version *items =
		publisher_repository_versions_data(inventory);
	size_t count = publisher_repository_versions_count(inventory);
	size_t old_versions = catalog->version_count;
	size_t old_objects = catalog->object_count;
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const char *version = items[i].version;
		if (permanent && (!inventory->wip[i] ||
				find_version(permanent, version,
					permanent->version_count) ||
				is_retired(permanent, version)))
			continue;
		if (!permanent && inventory->wip[i] &&
				!is_retired(catalog, version))
			continue;
		if (find_version(catalog, version, old_versions))
			continue;
		if (is_retired(catalog, version)) {
			bool queued = false;
			status = queued_restore(root, version, &queued, error);
			if (status != PUBLISHER_OK || !queued)
				continue;
		}
		status = describe_layer(out, version, error);
		publisher_version *file = NULL;
		if (status == PUBLISHER_OK)
			status = publisher_read_version(&staging, 1,
				items[i].name, version, NULL, NULL, &file,
				error);
		publisher_buffer *canonical = NULL;
		if (status == PUBLISHER_OK) {
			const publisher_file_info *info =
				publisher_version_info(file);
			status = add_reference(catalog, info->sha256,
				info->stored_size, old_objects, error);
			if (status == PUBLISHER_OK)
				status = add_reference(catalog,
					info->header_sha256, info->header_size,
					old_objects, error);
			if (status == PUBLISHER_OK)
				status = px_version_serialize(file,
					&canonical, error);
		}
		if (status == PUBLISHER_OK)
			status = add_version(catalog, version,
				(const char *)publisher_buffer_data(canonical),
				publisher_buffer_size(canonical), canonical,
				error);
		if (status == PUBLISHER_OK) {
			remove_retired_record(catalog, version);
			canonical = NULL;
		}
		publisher_buffer_free(&canonical);
		publisher_version_free(&file);
	}
	out->versions_added += catalog->version_count - old_versions;
	return status == PUBLISHER_OK ? deduplicate_objects(catalog, error)
		: status;
}

static publisher_status preview_revision(const char *root,
	const pack_catalog *catalog, const px_pack_request *request,
	px_pack_result *out, publisher_error *error,
	const pack_catalog *wip = NULL)
{
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	int failed = mbedtls_sha256_starts(&hash, 0) ||
		mbedtls_sha256_update(&hash, (const unsigned char *)root,
			strlen(root) + 1) ||
		mbedtls_sha256_update(&hash,
			(const unsigned char *)catalog->digest,
			strlen(catalog->digest) + 1);
	if (wip)
		failed = failed || mbedtls_sha256_update(&hash,
			(const unsigned char *)wip->digest,
			strlen(wip->digest) + 1);
	char parameters[64];
	snprintf(parameters, sizeof(parameters), "%d/%" PRIu64 "/%" PRIu64,
		(int)request->action, request->small_bytes,
		request->target_bytes);
	failed = failed || mbedtls_sha256_update(&hash,
		(const unsigned char *)parameters, strlen(parameters) + 1);
	if (request->version)
		failed = failed || mbedtls_sha256_update(&hash,
			(const unsigned char *)request->version,
			strlen(request->version) + 1);
	size_t count = publisher_strings_count(out->layers);
	for (size_t i = 0; !failed && i < count; ++i)
		failed = mbedtls_sha256_update(&hash,
			(const unsigned char *)out->layers->items[i],
			strlen(out->layers->items[i]) + 1);
	unsigned char digest[32];
	failed = failed || mbedtls_sha256_finish(&hash, digest);
	mbedtls_sha256_free(&hash);
	if (failed)
		return px_fail(error, PUBLISHER_IO, "Cannot hash pack preview");
	px_hex_encode(digest, sizeof(digest), out->revision);
	if (request->expected_revision &&
		strcmp(request->expected_revision, out->revision))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Repository changed since preview");
	return PUBLISHER_OK;
}

static publisher_status cleanup_seal(const char *root, const char *staging,
	pack_catalog *catalog, px_pack_result *out, publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	const size_t count = publisher_strings_count(out->layers);
	const char *const *items = publisher_strings_data(out->layers);
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		char *path = private_record_path(root, "restores", items[i]);
		status = path ? px_remove(path, error) : memory_error(error);
		free(path);
	}
	char *directory = px_join(staging, "objects");
	publisher_strings *objects = NULL;
	if (status == PUBLISHER_OK)
		status = directory ? px_list(directory, &objects, error)
			: memory_error(error);
	items = publisher_strings_data(objects);
	for (size_t i = 0; status == PUBLISHER_OK &&
			i < publisher_strings_count(objects); ++i) {
		object_record *object = find_object(catalog, items[i],
			catalog->object_count);
		if (!object || !object->live || !*object->pack)
			continue;
		char *path = px_join(directory, items[i]);
		status = path ? px_remove(path, error) : memory_error(error);
		free(path);
	}
	publisher_strings_free(&objects);
	free(directory);
	return status;
}

static publisher_status record_dormant_objects(pack_catalog *catalog,
	const char *root, const version_record *record, publisher_error *error)
{
	publisher_version *version = NULL;
	publisher_status status = publisher_version_decode(record->json,
		record->size, record->id, &version, error);
	if (status != PUBLISHER_OK)
		return status;
	const publisher_file_info *info = publisher_version_info(version);
	const char *const digests[] = {info->sha256, info->header_sha256};
	for (const char *digest : digests) {
		if (!digest)
			continue;
		object_record *object = find_object(catalog, digest,
			catalog->object_count);
		if (!object) {
			status = catalog_error(error);
			break;
		}
		char locator[192];
		int length = snprintf(locator, sizeof(locator),
			"{\"pack\":\"%s\",\"offset\":%" PRIu64
			",\"size\":%" PRIu64 "}",
			object->pack, object->offset, object->size);
		char *path = private_record_path(root, "dormant", digest);
		status = path ? px_write(path, locator, (size_t)length, 1,
			NULL, NULL, error) : memory_error(error);
		free(path);
		if (status != PUBLISHER_OK)
			break;
	}
	publisher_version_free(&version);
	return status;
}

static publisher_status retire_managed(pack_catalog *catalog,
	const char *root, const px_pack_request *request, px_pack_result *out,
	publisher_error *error)
{
	if (is_retired(catalog, request->version))
		return PUBLISHER_OK;
	version_record *record = find_version(catalog, request->version,
		catalog->version_count);
	if (!record)
		return px_fail(error, PUBLISHER_NOT_FOUND,
			"Retirement requires an available, packed version");
	publisher_status status = add_retired(catalog, request->version, error);
	if (status == PUBLISHER_OK && request->apply)
		status = record_dormant_objects(catalog, root, record, error);
	if (status == PUBLISHER_OK && request->apply)
		status = record_retirement(root, request->version, error);
	/* Clear any restore queue left by a successful seal. */
	if (status == PUBLISHER_OK && request->apply) {
		char *queued = private_record_path(root, "restores",
			record->id);
		status = queued ? px_remove(queued, error) :
			memory_error(error);
		free(queued);
	}
	if (status == PUBLISHER_OK) {
		record->retired = 1;
		out->versions_dropped = 1;
		qsort(catalog->retired, catalog->retired_count,
			sizeof(*catalog->retired), compare_retired);
	}
	return status;
}

struct retained_object {
	object_record record;
	uint64_t pack_size;
	bool current;
	bool staged;
};

static publisher_status find_pack_entry(const char *root, const char *id,
	const char *digest, uint64_t expected, retained_object *out,
	publisher_error *error)
{
	char *path = pack_path(root, id);
	if (!path)
		return memory_error(error);
	pg_context *context = NULL;
	pg_source *source = NULL;
	pg_file *file = NULL;
	pg_error detail = {};
	const pg_source_options options = {
		PG_HOGG10, PG_READ, PG_CHECKSUM_LOGICAL
	};
	pg_status code = pg_context_open(&context, &detail);
	if (code == PG_OK)
		code = pg_source_open(context, path, &options, &source,
			&detail);
	bool opened = code == PG_OK;
	if (opened)
		code = pg_source_find(source, digest, &file, &detail);
	pg_file_info info = {};
	if (code == PG_OK)
		code = pg_file_inspect(file, &info, &detail);
	publisher_status status = opened && code == PG_NOT_FOUND
		? PUBLISHER_NOT_FOUND : piggle_status(code, &detail, error);

	FILE *bytes = NULL;
	char observation[256];
	uint64_t size = 0, offset = 0;
	if (status == PUBLISHER_OK && info.stored_size != expected)
		status = catalog_error(error);
	if (status == PUBLISHER_OK)
		status = px_open_source(path, &bytes, observation, &size,
			error);
	if (status == PUBLISHER_OK) {
		unsigned char header[24], slot[12];
		bool valid = fread(header, 1, sizeof(header), bytes) ==
			sizeof(header) &&
			little_endian(header, 4) == 0xdeadf00d &&
			little_endian(header + 4, 2) == 10;
		uint64_t table = valid ? 24 + little_endian(header + 6, 2) +
			little_endian(header + 20, 2) : 0;
		if (!valid || info.archive_record >=
				little_endian(header + 8, 4) / 32 ||
			pack_seek(bytes, (int64_t)(table + info.archive_record *
				32), SEEK_SET) ||
			fread(slot, 1, sizeof(slot), bytes) != sizeof(slot)) {
			status = catalog_error(error);
		} else {
			offset = little_endian(slot, 8);
			if (little_endian(slot + 8, 4) != expected ||
				offset > size || expected > size - offset)
				status = catalog_error(error);
		}
	}
	if (status == PUBLISHER_OK) {
		strcpy(out->record.id, digest);
		strcpy(out->record.pack, id);
		out->record.offset = offset;
		out->record.size = expected;
		out->pack_size = size;
	}
	if (bytes)
		fclose(bytes);
	pg_file_close(&file, NULL);
	pg_source_close(&source, NULL);
	pg_context_close(&context, NULL);
	free(path);
	return status;
}

static publisher_status locate_object(pack_catalog *catalog, const char *root,
	const char *digest, uint64_t expected, retained_object *out,
	publisher_error *error)
{
	object_record *known = find_object(catalog, digest,
		catalog->object_count);
	if (known) {
		pack_record *packed = find_pack(catalog, known->pack);
		if (!packed || known->size != expected)
			return catalog_error(error);
		out->record = *known;
		out->pack_size = packed->size;
		out->current = true;
		return PUBLISHER_OK;
	}
	for (size_t i = 0; i < catalog->pack_count; ++i) {
		publisher_status status = find_pack_entry(root,
			catalog->packs[i].id, digest, expected, out, error);
		if (status != PUBLISHER_NOT_FOUND) {
			out->current = status == PUBLISHER_OK;
			return status;
		}
	}
	char *path = px_join(root, "packs");
	publisher_strings *names = NULL;
	publisher_status status = path ? px_list(path, &names, error)
		: memory_error(error);
	free(path);
	const char *const *items = publisher_strings_data(names);
	bool found = false;
	for (size_t i = 0; status == PUBLISHER_OK && !found &&
			i < publisher_strings_count(names); ++i) {
		if (strlen(items[i]) != 69 || strcmp(items[i] + 64, ".hogg"))
			continue;
		char id[65] = {};
		memcpy(id, items[i], 64);
		if (!px_digest_valid(id, 64) || find_pack(catalog, id))
			continue;
		status = find_pack_entry(root, id, digest, expected, out,
			error);
		if (status == PUBLISHER_NOT_FOUND)
			status = PUBLISHER_OK;
		else
			found = status == PUBLISHER_OK;
	}
	publisher_strings_free(&names);
	return status == PUBLISHER_OK && !found ? PUBLISHER_NOT_FOUND : status;
}

static char *staged_object_path(const char *staging, const char *digest)
{
	char relative[sizeof("objects/") + 64];
	snprintf(relative, sizeof(relative), "objects/%s", digest);
	return px_join(staging, relative);
}

static publisher_status restore_stream(pack_catalog *catalog, const char *root,
	const char *staging, const char *digest, uint64_t size,
	const pack_options *options, retained_object *where, FILE **out,
	publisher_error *error)
{
	*out = NULL;
	publisher_status status = locate_object(catalog, root, digest, size,
		where, error);
	FILE *bytes = NULL;
	if (status == PUBLISHER_NOT_FOUND) {
		char *path = staged_object_path(staging, digest);
		char observation[256];
		uint64_t length = 0;
		status = path ? px_open_source(path, &bytes, observation,
			&length, error) : memory_error(error);
		free(path);
		if (status == PUBLISHER_NOT_FOUND)
			return px_fail(error, PUBLISHER_NOT_FOUND,
				"Stored bytes have expired. Recapture the "
				"exact version");
		if (status == PUBLISHER_OK && length != size)
			status = catalog_error(error);
		where->staged = status == PUBLISHER_OK;
	} else if (status == PUBLISHER_OK) {
		bytes = tmpfile();
		if (!bytes)
			return px_fail(error, PUBLISHER_IO,
				"Cannot stage restoration bytes");
		if (size) {
			char relative[sizeof("packs/") + 64 + sizeof(".hogg")];
			snprintf(relative, sizeof(relative), "packs/%s.hogg",
				where->record.pack);
			status = px_fetch_range(root, relative, bytes,
				where->record.offset, size, where->pack_size,
				options->progress, options->state, error);
		}
	}
	if (status == PUBLISHER_OK)
		status = px_hash_stream(bytes, size, digest, options->progress,
			options->state, error);
	if (status == PUBLISHER_OK)
		*out = bytes;
	else if (bytes)
		fclose(bytes);
	return status;
}

static publisher_status restore_managed(pack_catalog *catalog,
	const char *root, const char *staging, const pack_options *options,
	const px_pack_request *request, px_pack_result *out,
	publisher_error *error)
{
	if (!is_retired(catalog, request->version)) {
		if (find_version(catalog, request->version,
				catalog->version_count))
			return PUBLISHER_OK;
		return px_fail(error, PUBLISHER_NOT_FOUND,
			"Version is absent from retirement history");
	}
	publisher_version *file = NULL;
	publisher_status status = publisher_read_version(&staging, 1, NULL,
		request->version, options->progress, options->state, &file,
		error);
	const publisher_file_info *info = publisher_version_info(file);
	if (status != PUBLISHER_OK)
		return status;
	const char *const hashes[] = {info->sha256, info->header_sha256};
	const uint64_t sizes[] = {info->stored_size, info->header_size};
	retained_object objects[2] = {};
	FILE *bytes[2] = {};
	size_t count = hashes[1] ? 2 : 1;
	bool current = true;
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		status = restore_stream(catalog, root, staging, hashes[i],
			sizes[i], options, &objects[i], &bytes[i], error);
		current = current && objects[i].current;
	}
	if (status == PUBLISHER_OK && current) {
		size_t previous = catalog->object_count;
		for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
			if (find_object(catalog, hashes[i], previous))
				continue;
			const object_record &object = objects[i].record;
			status = add_object(catalog, object.id, object.pack,
				object.offset, object.size, error);
		}
		if (status == PUBLISHER_OK)
			status = deduplicate_objects(catalog, error);
		publisher_buffer *metadata = NULL;
		if (status == PUBLISHER_OK)
			status = px_version_serialize(file, &metadata,
				error);
		if (status == PUBLISHER_OK)
			status = add_version(catalog, request->version,
				(const char *)publisher_buffer_data(metadata),
				publisher_buffer_size(metadata), metadata,
				error);
		if (status == PUBLISHER_OK) {
			metadata = NULL;
			remove_retired_record(catalog, request->version);
			out->versions_added = 1;
		}
		publisher_buffer_free(&metadata);
	} else if (status == PUBLISHER_OK && request->apply) {
		for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
			/* Reuse verified bytes already in staging. */
			if (objects[i].staged)
				continue;
			char *path = staged_object_path(staging, hashes[i]);
			status = path ? px_write_stream(path, bytes[i], 1,
				options->progress, options->state, error)
				: memory_error(error);
			free(path);
		}
		if (status == PUBLISHER_OK) {
			char *queue = private_record_path(root, "restores",
				request->version);
			status = queue ? px_write(queue, "1", 1, 1,
				NULL, NULL, error) : memory_error(error);
			free(queue);
		}
	}
	for (FILE *stream : bytes) {
		if (stream)
			fclose(stream);
	}
	publisher_version_free(&file);
	out->restore_pending = status == PUBLISHER_OK && !current;
	return status;
}

static publisher_status measure_pack_payload(const char *root, const char *id,
	uint64_t *out, publisher_error *error)
{
	*out = 0;
	char *path = pack_path(root, id);
	if (!path)
		return memory_error(error);
	pg_context *context = NULL;
	pg_source *source = NULL;
	pg_cursor *cursor = NULL;
	const pg_source_options options = {
		PG_HOGG10, PG_READ, PG_CHECKSUM_LOGICAL
	};
	pg_error detail = {};
	pg_status code = pg_context_open(&context, &detail);
	if (code == PG_OK)
		code = pg_source_open(context, path, &options, &source,
			&detail);
	if (code == PG_OK)
		code = pg_source_files(source, NULL, &cursor, &detail);
	while (code == PG_OK) {
		pg_file *file = NULL;
		pg_file_info info = {};
		code = pg_cursor_next(cursor, &file, &detail);
		if (code == PG_OK)
			code = pg_file_inspect(file, &info, &detail);
		pg_file_close(&file, NULL);
		if (code == PG_OK) {
			if (info.stored_size > UINT64_MAX - *out)
				code = PG_CAPACITY;
			else
				*out += info.stored_size;
		}
	}
	pg_cursor_close(&cursor, NULL);
	pg_source_close(&source, NULL);
	pg_context_close(&context, NULL);
	free(path);
	return code == PG_END ? PUBLISHER_OK :
		piggle_status(code, &detail, error);
}

struct compact_layer {
	uint64_t live_bytes;
	size_t live_objects;
	size_t group;
};

struct compact_group {
	uint64_t bytes;
	uint64_t previous;
	uint64_t payload;
	size_t layers;
};

static constexpr uint64_t small_layer_default = 64u * 1024 * 1024;
static constexpr uint64_t target_layer_default = 256u * 1024 * 1024;
static constexpr uint64_t hogg_overhead = 5u * 1024;

static inline uint64_t stored_cost(const compact_layer &layer)
{
	return layer.live_bytes + 128 * (uint64_t)layer.live_objects;
}

static publisher_status plan_compact(pack_catalog *catalog, const char *root,
	const px_pack_request *request, compact_layer *layers,
	compact_group *groups, size_t *group_count, px_pack_result *out,
	publisher_error *error)
{
	*group_count = 0;
	uint64_t small_layer_limit = request->small_bytes ? request->small_bytes
		: small_layer_default;
	uint64_t target = request->target_bytes ? request->target_bytes
		: target_layer_default;
	if (target <= hogg_overhead)
		return px_fail(error, PUBLISHER_INVALID,
			"Target layer size cannot fit a HOGG header");

	for (size_t i = 0; i < catalog->object_count; ++i) {
		object_record *object = &catalog->objects[i];
		if (!object->live)
			continue;
		pack_record *pack = find_pack(catalog, object->pack);
		if (!pack)
			return catalog_error(error);
		object->pack_order = (size_t)(pack - catalog->packs);
		compact_layer &layer = layers[object->pack_order];
		if (layer.live_bytes > pack->size ||
			object->size > pack->size - layer.live_bytes)
			return catalog_error(error);
		layer.live_bytes += object->size;
		++layer.live_objects;
	}

	for (size_t i = 0; i < catalog->pack_count; ++i) {
		compact_layer &layer = layers[i];
		if (catalog->packs[i].base || !layer.live_objects ||
			layer.live_bytes > small_layer_limit ||
			stored_cost(layer) > target - hogg_overhead)
			continue;
		if (!*group_count || stored_cost(layer) >
				target - groups[*group_count].bytes)
			groups[++*group_count].bytes = hogg_overhead;
		layer.group = *group_count;
		groups[layer.group].bytes += stored_cost(layer);
		++groups[layer.group].layers;
	}
	for (size_t i = 0; i < catalog->pack_count; ++i) {
		compact_layer &layer = layers[i];
		const pack_record &pack = catalog->packs[i];
		if (pack.base)
			continue;
		if (!layer.live_objects) {
			out->reclaimed_bytes += pack.size;
		} else if (groups[layer.group].layers < 2) {
			if (pack.size - layer.live_bytes < small_layer_default)
				continue;
			uint64_t archived = 0;
			publisher_status status = measure_pack_payload(root,
				pack.id, &archived, error);
			if (status != PUBLISHER_OK)
				return status;
			if (archived < layer.live_bytes || archived > pack.size)
				return catalog_error(error);
			uint64_t dead = archived - layer.live_bytes;
			if (dead < small_layer_default ||
				dead < layer.live_bytes)
				continue;
			/* Sparse rewrites can exceed the merge target. */
			if (!layer.group)
				layer.group = ++*group_count;
			groups[layer.group].bytes =
				stored_cost(layer) + hogg_overhead;
			groups[layer.group].layers = 1;
		}
		publisher_status status = describe_layer(out, pack.id, error);
		if (status != PUBLISHER_OK)
			return status;
		++out->layers_removed;
		if (layer.group) {
			groups[layer.group].previous += pack.size;
			groups[layer.group].payload += layer.live_bytes;
		}
	}
	for (size_t i = 1; i <= *group_count; ++i) {
		const compact_group &group = groups[i];
		if (!group.previous)
			continue;
		++out->layers_written;
		out->payload_bytes += group.payload;
		out->pack_bytes += group.bytes;
		if (group.previous > group.bytes)
			out->reclaimed_bytes += group.previous - group.bytes;
	}
	return PUBLISHER_OK;
}

static publisher_status consolidate_managed(pack_catalog *catalog,
	const char *root, const pack_options *options,
	const px_pack_request *request, px_pack_result *out,
	publisher_error *error)
{
	size_t count = catalog->pack_count;
	compact_layer *layers = (compact_layer *)calloc(count, sizeof(*layers));
	compact_group *groups = (compact_group *)calloc(count + 1,
		sizeof(*groups));
	publisher_status status = (count && !layers) || !groups
		? memory_error(error) : PUBLISHER_OK;
	size_t group_count = 0;
	if (status == PUBLISHER_OK)
		status = plan_compact(catalog, root, request, layers, groups,
			&group_count, out, error);
	if (status == PUBLISHER_OK)
		status = preview_revision(root, catalog, request, out, error);
	if (status == PUBLISHER_OK && request->apply && out->layers_removed) {
		for (size_t i = 0; i < count; ++i) {
			const compact_layer &layer = layers[i];
			if (!catalog->packs[i].base && (!layer.live_objects ||
					groups[layer.group].previous))
				catalog->packs[i].live = 0;
		}
		object_record **items = (object_record **)malloc(
			catalog->object_count * sizeof(*items));
		if (!items && catalog->object_count)
			status = memory_error(error);
		pack_summary summary = {};
		for (size_t i = 1; status == PUBLISHER_OK && i <= group_count;
			++i) {
			if (!groups[i].previous)
				continue;
			size_t selected = 0;
			for (size_t j = 0; j < catalog->object_count; ++j) {
				object_record *object = &catalog->objects[j];
				if (object->live &&
					layers[object->pack_order].group == i)
					items[selected++] = object;
			}
			qsort(items, selected, sizeof(*items),
				compare_pack_order);
			status = build_pack(catalog, options, items, selected,
				false, &summary, error);
		}
		if (status == PUBLISHER_OK)
			out->pack_bytes = summary.written;
		free(items);
	}
	free(groups);
	free(layers);
	return status;
}

/* A delisted object may still occupy its original current HOGG. Reuse its
	* range for an alias without consulting unrelated HOGG indexes. */
static publisher_status reuse_dormant_object(pack_catalog *catalog,
	const char *root, object_record *object, const pack_options *options,
	publisher_error *error)
{
	char *path = private_record_path(root, "dormant", object->id);
	publisher_buffer *bytes = NULL;
	publisher_status status = path ? px_read_file(path, 192, NULL, NULL,
		&bytes, error) : memory_error(error);
	free(path);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	if (status != PUBLISHER_OK)
		return status;
	yyjson_doc *doc = yyjson_read(
		(const char *)publisher_buffer_data(bytes),
		publisher_buffer_size(bytes), 0);
	publisher_buffer_free(&bytes);
	yyjson_val *item = yyjson_doc_get_root(doc);
	yyjson_val *id = yyjson_obj_get(item, "pack");
	yyjson_val *offset = yyjson_obj_get(item, "offset");
	yyjson_val *size = yyjson_obj_get(item, "size");
	if (yyjson_get_len(id) != 64 ||
		!px_digest_valid(yyjson_get_str(id), 64) ||
		!yyjson_is_uint(offset) ||
		!yyjson_is_uint(size) || yyjson_get_uint(size) != object->size)
		status = catalog_error(error);
	const pack_record *packed = status == PUBLISHER_OK ?
		find_pack(catalog, yyjson_get_str(id)) : NULL;
	uint64_t start = yyjson_get_uint(offset);
	if (packed && (start > packed->size ||
			object->size > packed->size - start))
		status = catalog_error(error);
	if (status == PUBLISHER_OK && packed) {
		FILE *data = tmpfile();
		if (!data)
			status = px_fail(error, PUBLISHER_IO,
				"Cannot stage dormant-object verification");
		if (status == PUBLISHER_OK && object->size) {
			char relative[sizeof("packs/") + 64 + sizeof(".hogg")];
			snprintf(relative, sizeof(relative), "packs/%s.hogg",
				packed->id);
			status = px_fetch_range(root, relative, data, start,
				object->size, packed->size, options->progress,
				options->state, error);
		}
		if (status == PUBLISHER_OK)
			status = px_hash_stream(data, object->size, object->id,
				options->progress, options->state, error);
		if (data)
			fclose(data);
		if (status == PUBLISHER_OK) {
			strcpy(object->pack, packed->id);
			object->offset = start;
		}
	}
	yyjson_doc_free(doc);
	return status;
}

static publisher_status seal_layer(pack_catalog *catalog, const char *root,
	const pack_options *options, const px_pack_request *request,
	px_pack_result *out, publisher_error *error)
{
	bool has_retired = catalog->retired_count != 0;
	publisher_status status = mark_retained(catalog, error);
	if (status != PUBLISHER_OK || !out->versions_added)
		return status;
	object_record **items = (object_record **)malloc(
		catalog->object_count * sizeof(*items));
	if (!items && catalog->object_count)
		return memory_error(error);
	size_t count = 0;
	for (size_t i = 0; i < catalog->object_count; ++i) {
		object_record *item = &catalog->objects[i];
		if (!item->live || *item->pack)
			continue;
		if (has_retired)
			status = reuse_dormant_object(catalog, root, item,
				options, error);
		if (status != PUBLISHER_OK) {
			free(items);
			return status;
		}
		if (*item->pack)
			continue;
		if (item->size > UINT32_MAX - 1) {
			free(items);
			return px_fail(error, PUBLISHER_CAPACITY,
				"An object exceeds the HOGG entry limit");
		}
		out->payload_bytes += item->size;
		items[count++] = item;
	}
	if (status == PUBLISHER_OK && count) {
		++out->layers_written;
		if (request->apply) {
			char *path = px_join(root, "packs");
			status = path ? px_mkdirs(path, error)
				: memory_error(error);
			free(path);
		}
		if (status == PUBLISHER_OK && request->apply) {
			pack_summary summary = {};
			qsort(items, count, sizeof(*items), compare_order);
			status = build_pack(catalog, options, items, count,
				catalog->pack_count == 0, &summary, error);
			out->pack_bytes += summary.written;
		} else if (!request->apply) {
			out->pack_bytes += hogg_overhead + count * 128;
			for (size_t i = 0; i < count; ++i)
				out->pack_bytes += items[i]->size;
		}
	}
	free(items);
	return status;
}

/* Both layers share the inventory, writer lock and reviewed revision. */
static publisher_status seal_managed(pack_catalog *catalog, const char *root,
	pack_catalog *wip, const char *private_root, const char *staging,
	const pack_options *options, const px_pack_request *request,
	px_pack_result *out, publisher_error *error)
{
	publisher_repository_versions *inventory = NULL;
	publisher_status status = publisher_list_versions(staging, &inventory,
		error);
	if (status == PUBLISHER_OK)
		status = load_pending(wip, private_root, staging, inventory,
			catalog, out, error);
	size_t temporary = out->versions_added;
	if (status == PUBLISHER_OK && temporary && !catalog->pack_count)
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Pack the permanent base before adding WIP versions");
	if (status == PUBLISHER_OK)
		status = load_pending(catalog, root, staging, inventory,
			NULL, out, error);
	publisher_repository_versions_free(&inventory);
	if (status == PUBLISHER_OK)
		status = preview_revision(root, catalog, request, out, error,
			wip);
	pack_options local = *options;
	local.output = private_root;
	if (status == PUBLISHER_OK && temporary)
		status = seal_layer(wip, private_root, &local, request,
			out, error);
	if (status == PUBLISHER_OK && out->versions_added > temporary)
		status = seal_layer(catalog, root, options, request, out,
			error);
	if (status != PUBLISHER_OK || !request->apply)
		return status;
	if (temporary)
		status = write_catalog(wip, private_root, error, true);
	if (status == PUBLISHER_OK && out->versions_added > temporary)
		status = write_catalog(catalog, root, error, true);
	if (status == PUBLISHER_OK && (wip->existing || temporary))
		status = cleanup_seal(private_root, staging, wip, out, error);
	if (status == PUBLISHER_OK)
		status = cleanup_seal(root, staging, catalog, out, error);
	return status;
}

static publisher_status expire_managed(pack_catalog *catalog, const char *root,
	const pack_options *options, const px_pack_request *request,
	px_pack_result *out, publisher_error *error)
{
	char *packs = px_join(root, "packs");
	pack_summary summary = {};
	publisher_status status = packs ? expire_packs(catalog, packs, options,
		out, &summary, error) : memory_error(error);
	free(packs);
	out->layers_removed = summary.expired_packs;
	out->reclaimed_bytes = summary.expired_bytes;
	if (status == PUBLISHER_OK)
		status = preview_revision(root, catalog, request, out, error);
	if (status != PUBLISHER_OK || !request->apply || !out->layers_removed)
		return status;
	status = px_progress(options->progress, options->state,
		"expire HOGGs", root, 0, out->layers_removed, error);
	const char *const *ids = publisher_strings_data(out->layers);
	size_t count = out->layers_removed;
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		char *path = pack_path(root, ids[i]);
		status = path ? px_remove(path, error) : memory_error(error);
		free(path);
	}
	return status;
}

/* Repack only selected objects. Their old offsets belong to the private
 * catalog, even when the result is written to the permanent repository. */
static publisher_status copy_selected(pack_catalog *target, pack_catalog *wip,
	const char *private_root, const pack_options *options,
	px_pack_result *out, publisher_error *error)
{
	auto **items = (object_record **)calloc(target->object_count,
		sizeof(object_record *));
	if (target->object_count && !items)
		return memory_error(error);
	size_t count = 0;
	for (size_t i = 0; i < target->object_count; ++i) {
		auto *item = target->objects + i;
		if (!item->live || (wip != target && !item->imported))
			continue;
		items[count++] = item;
		out->payload_bytes += item->size;
	}
	publisher_status status = PUBLISHER_OK;
	if (count) {
		out->layers_written = 1;
		out->pack_bytes = hogg_overhead + out->payload_bytes +
			count * 128;
	}
	if (count && options->apply) {
		pack_options copy = *options;
		copy.compact = true;
		copy.input = private_root;
		copy.source = wip;
		pack_summary summary = {};
		qsort(items, count, sizeof(*items), compare_order);
		status = build_pack(target, &copy, items, count, false,
			&summary, error);
		out->pack_bytes = summary.written;
	}
	free(items);
	return status;
}

static publisher_status promote(pack_catalog *catalog, pack_catalog *wip,
	const char *private_root, const pack_options *options,
	const px_pack_request *request, px_pack_result *out,
	publisher_error *error)
{
	const char *id = request->version;
	if (find_version(catalog, id, catalog->version_count))
		return PUBLISHER_OK;
	auto *row = find_version(wip, id, wip->version_count);
	if (!row || is_retired(catalog, id))
		return px_fail(error, PUBLISHER_NOT_FOUND,
			"Choose a packed, available WIP version to promote");
	publisher_version *file = NULL;
	auto status = publisher_version_decode(row->json, row->size, id,
		&file, error);
	if (status != PUBLISHER_OK)
		return status;
	const auto *info = publisher_version_info(file);
	const char *digests[] = {info->sha256, info->header_sha256};
	size_t old = catalog->object_count;
	for (const char *digest : digests) {
		if (!digest || find_object(catalog, digest, old))
			continue;
		auto *obj = find_object(wip, digest, wip->object_count);
		if (!obj) {
			status = catalog_error(error);
			break;
		}
		status = add_object(catalog, digest, obj->pack, obj->offset,
			obj->size, error);
		if (status != PUBLISHER_OK)
			break;
		catalog->objects[catalog->object_count - 1].imported = true;
	}
	publisher_version_free(&file);
	if (status == PUBLISHER_OK)
		status = deduplicate_objects(catalog, error);
	if (status == PUBLISHER_OK)
		status = add_version(catalog, id, row->json, row->size, NULL,
			error);
	if (status == PUBLISHER_OK)
		status = mark_retained(catalog, error);
	if (status == PUBLISHER_OK)
		status = copy_selected(catalog, wip, private_root, options,
			out, error);
	if (status == PUBLISHER_OK)
		out->versions_added = 1;
	return status;
}

static publisher_status select_temporary(pack_catalog *catalog,
	pack_catalog *wip, const publisher_release_info *info,
	publisher_error *error)
{
	for (size_t i = 0; i < wip->version_count; ++i)
		wip->versions[i].retired = 1;
	for (size_t i = 0; i < info->entry_count; ++i) {
		const char *id = info->entries[i].version;
		if (find_version(catalog, id, catalog->version_count))
			continue;
		auto *row = find_version(wip, id, wip->version_count);
		if (!row || is_retired(catalog, id))
			return px_fail(error, PUBLISHER_NOT_FOUND,
				"Pack or restore all snapshot dependencies "
				"in this repository before exporting");
		row->retired = 0;
	}
	wip->retired_count = 0;
	auto status = mark_retained(wip, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < wip->object_count;
			++i) {
		auto *object = wip->objects + i;
		if (!object->live)
			continue;
		const auto *shared = find_object(catalog, object->id,
			catalog->object_count);
		if (shared && shared->size != object->size)
			return catalog_error(error);
		/* The second provider supplies permanent objects. */
		if (shared)
			object->live = 0;
	}
	return status;
}

static publisher_status write_build(const char *output,
	const publisher_release *release, publisher_error *error)
{
	publisher_buffer *snapshot = NULL;
	auto status = px_snapshot_encode(release, &snapshot, error);
	char *path = px_join(output, "snapshot.bin");
	if (status == PUBLISHER_OK)
		status = path ? px_write(path, publisher_buffer_data(snapshot),
			publisher_buffer_size(snapshot), 0, NULL, NULL, error)
			: memory_error(error);
	free(path);
	publisher_buffer_free(&snapshot);
	if (status != PUBLISHER_OK)
		return status;
	char index[256];
	int size = snprintf(index, sizeof(index),
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"./\",\"../../\"],"
		"\"snapshots\":{\"%s\":\"snapshot.bin\"}}\n",
		publisher_release_info_get(release)->name);
	if (size < 0 || (size_t)size >= sizeof(index))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid WIP snapshot name");
	path = px_join(output, "index.json");
	status = path ? px_write(path, index, size, 0, NULL, NULL, error)
		: memory_error(error);
	free(path);
	return status;
}

publisher_status px_export_wip(const char *root, const char *releases,
	const char *name, const char *output, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	bool managed = false;
	auto status = px_pack_managed(root, &managed, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!managed || !output || !*output || strstr(output, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"Choose a managed repository and new output directory");
	pack_lock lock = {};
	status = lock_pack_root(root, &lock, error);
	if (status != PUBLISHER_OK)
		return status;
	publisher_release *release = NULL;
	status = publisher_read_release(releases, name, progress, state,
		&release, error);
	pack_catalog catalog = {}, wip = {};
	char *path = px_join(root, px_wip_path);
	if (status == PUBLISHER_OK)
		status = read_catalog(&catalog, root, true, error);
	if (status == PUBLISHER_OK)
		status = path ? read_catalog(&wip, path, false, error)
			: memory_error(error);
	if (status == PUBLISHER_OK)
		status = select_temporary(&catalog, &wip,
			publisher_release_info_get(release), error);
	if (status == PUBLISHER_OK) {
		status = px_inspect(output, 1, error);
		if (status == PUBLISHER_OK)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Choose a new WIP build directory");
		else if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			char *packs = px_join(output, "packs");
			status = packs ? px_mkdirs(packs, error)
				: memory_error(error);
			free(packs);
		}
	}
	pack_options options = {};
	options.output = output;
	options.progress = progress;
	options.state = state;
	options.apply = 1;
	px_pack_result result = {};
	if (status == PUBLISHER_OK)
		status = copy_selected(&wip, &wip, path, &options, &result,
			error);
	if (status == PUBLISHER_OK) {
		wip.existing = 0;
		status = write_catalog(&wip, output, error);
	}
	if (status == PUBLISHER_OK)
		status = write_build(output, release, error);
	if (status != PUBLISHER_OK) {
		px_log("error", "export_wip", "export_failed", status,
			output, "publisher", 0, 0, name);
		px_error_context(error, "Export WIP snapshot", name);
	}
	publisher_release_free(&release);
	free(path);
	clear_catalog(&wip);
	clear_catalog(&catalog);
	unlock_repository(&lock);
	return status;
}

static publisher_status run_managed(const char *root, const char *staging,
	const px_pack_request *request, const pack_options *options,
	px_pack_result *out, publisher_error *error)
{
	pack_catalog catalog = {};
	publisher_status status = read_catalog(&catalog, root, true, error);
	size_t pack_count = catalog.pack_count;
	size_t base_count = 0;
	for (size_t i = 0; i < pack_count; ++i)
		base_count += catalog.packs[i].base != 0;
	if (status == PUBLISHER_OK && pack_count && base_count != 1)
		status = catalog_error(error);
	pack_catalog wip = {};
	char *path = px_join(root, px_wip_path);
	bool seal = request->action == PX_PACK_SEAL;
	bool promote_one = request->action == PX_PACK_PROMOTE;
	bool exact = promote_one || request->action == PX_PACK_RETIRE ||
		request->action == PX_PACK_RESTORE;
	if (status == PUBLISHER_OK && (seal || exact))
		status = path ? read_catalog(&wip, path, false, error)
			: memory_error(error);
	if (seal)
		pack_count += wip.pack_count;
	bool local = exact && !promote_one &&
		!find_version(&catalog, request->version, catalog.version_count)
		&& !is_retired(&catalog, request->version) &&
		(find_version(&wip, request->version, wip.version_count) ||
		 is_retired(&wip, request->version));
	pack_catalog *target = local ? &wip : &catalog;
	const char *store = local ? path : root;
	if (status == PUBLISHER_OK && exact)
		status = preview_revision(root, &catalog, request, out, error,
			&wip);
	if (status == PUBLISHER_OK)
		status = px_progress(options->progress, options->state,
			"pack repository", root, 0, 0, error);
	if (status == PUBLISHER_OK) {
		switch (request->action) {
		case PX_PACK_SEAL:
			status = seal_managed(&catalog, root, &wip, path,
				staging, options, request, out, error);
			break;
		case PX_PACK_PROMOTE:
			status = promote(&catalog, &wip, path, options,
				request, out, error);
			break;
		case PX_PACK_RETIRE:
			status = retire_managed(target, store, request, out,
				error);
			break;
		case PX_PACK_RESTORE:
			status = restore_managed(target, store, staging,
				options, request, out, error);
			break;
		case PX_PACK_CONSOLIDATE:
			status = mark_retained(&catalog, error);
			if (status == PUBLISHER_OK)
				status = consolidate_managed(&catalog, root,
					options, request, out, error);
			break;
		case PX_PACK_EXPIRE:
			status = expire_managed(&catalog, root, options,
				request, out, error);
			break;
		}
	}
	bool changes = !seal && request->action != PX_PACK_EXPIRE &&
		(out->versions_added || out->versions_dropped ||
		 out->layers_written || out->layers_removed);
	if (status == PUBLISHER_OK && changes && request->apply) {
		status = mark_retained(target, error);
		if (status == PUBLISHER_OK)
			status = px_progress(options->progress, options->state,
				"publish pack catalog", store, 0, 0, error);
		if (status == PUBLISHER_OK)
			status = write_catalog(target, store, error, true);
	}
	out->layers_after = pack_count + out->layers_written -
		(request->action == PX_PACK_EXPIRE ? 0 : out->layers_removed);
	free(path);
	clear_catalog(&wip);
	clear_catalog(&catalog);
	return status;
}

publisher_status px_pack_run(const char *root, const px_pack_request *request,
	px_pack_result *out, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	if (out)
		*out = {};
	if (!request || !out || request->action < PX_PACK_SEAL ||
		request->action > PX_PACK_PROMOTE)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid pack operation");
	if (request->action == PX_PACK_RETIRE ||
		request->action == PX_PACK_PROMOTE ||
		request->action == PX_PACK_RESTORE) {
		if (!request->version || strlen(request->version) != 128 ||
			!px_digest_valid(request->version, 128))
			return px_fail(error, PUBLISHER_INVALID,
				"An exact version fingerprint is required");
	}
	bool managed = false;
	publisher_status status = px_pack_managed(root, &managed, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!managed)
		return px_fail(error, PUBLISHER_INVALID,
			"Operation requires a managed packed repository");
	char *absolute = NULL;
	status = px_absolute(root, &absolute, error);
	char *staging = absolute ? px_join(absolute, staging_path) : NULL;
	if (status == PUBLISHER_OK && !staging)
		status = memory_error(error);
	pack_lock lock = {};
	bool locked = false;
	if (status == PUBLISHER_OK && request->apply) {
		status = lock_pack_root(absolute, &lock, error);
		locked = status == PUBLISHER_OK;
	}
	if (status == PUBLISHER_OK) {
		pack_options options = {};
		options.repository = staging;
		options.output = absolute;
		options.compact = request->action == PX_PACK_CONSOLIDATE;
		options.apply = request->apply;
		options.progress = progress;
		options.state = state;
		status = run_managed(absolute, staging, request, &options, out,
			error);
	}
	if (locked)
		unlock_repository(&lock);
	if (status != PUBLISHER_OK && request->action == PX_PACK_PROMOTE)
		px_log("error", "promote", "promotion_failed", status, root,
			"publisher", 0, 0, NULL, request->version);
	free(staging);
	free(absolute);
	return status;
}

publisher_status px_pack_export(const char *source, const char *output,
	const px_pack_request *request, const char *drop_list,
	bool include_base, px_pack_result *out, publisher_error *error)
{
	*out = {};
	bool managed = false;
	publisher_status status = px_pack_managed(output, &managed, error);
	if (status != PUBLISHER_OK)
		return status;
	if (managed)
		return px_fail(error, PUBLISHER_INVALID,
			"Use workspace commands for managed repositories");
	char *target = NULL, *repository = NULL;
	status = px_absolute(output, &target, error);
	if (status == PUBLISHER_OK && source)
		status = px_absolute(source, &repository, error);
	if (status == PUBLISHER_OK && repository && !strcmp(repository, target))
		status = px_fail(error, PUBLISHER_INVALID,
			"Authoring and packed repositories must be separate");
	if (status == PUBLISHER_OK && repository)
		status = px_pack_managed(repository, &managed, error);
	if (status == PUBLISHER_OK && managed)
		status = px_fail(error, PUBLISHER_INVALID,
			"Exporter requires a loose source repository");
	pack_summary summary = {};
	if (status == PUBLISHER_OK) {
		pack_options options = {};
		options.repository = repository;
		options.output = target;
		options.drop_list = drop_list;
		options.max_bytes = request->target_bytes;
		options.compact = request->action == PX_PACK_CONSOLIDATE;
		options.expire = request->action == PX_PACK_EXPIRE;
		options.include_base = include_base;
		options.apply = request->apply;
		status = pack_operation(&options, &summary, error);
	}
	out->versions_added = summary.versions;
	out->versions_dropped = summary.dropped;
	out->layers_written = summary.packs;
	out->layers_removed = summary.expired_packs;
	out->payload_bytes = summary.rewrite;
	out->pack_bytes = summary.written;
	out->reclaimed_bytes = summary.expired_bytes;
	free(repository);
	free(target);
	return status;
}
