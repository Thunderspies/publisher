#include "retention.h"
#include "../src/internal.h"
#include "../src/util.h"
#include <curl/curl.h>
#include <mbedtls/sha256.h>
#include <stdlib.h>
#include <string.h>

/* Include the ordered index set: aliases have meaning only in that scope. */
publisher_status pl_retention_key(const char *const *indexes, size_t count,
	const char *channel, const char *release_root, char out[65],
	publisher_error *error)
{
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	int result = mbedtls_sha256_starts(&hash, 0);
	auto add = [&](const char *value) {
		if (!result)
			result = mbedtls_sha256_update(&hash,
				(const unsigned char *)value,
				strlen(value) + 1);
	};
	publisher_status status = PUBLISHER_OK;
	auto add_location = [&](const char *location) {
		if (status != PUBLISHER_OK)
			return;
		if (!location || curl_strnequal(location, "http://", 7) ||
		    curl_strnequal(location, "https://", 8)) {
			add(location ? location : "");
			return;
		}
		char *absolute = NULL;
		status = px_absolute(location, &absolute, error);
		if (status == PUBLISHER_OK)
			add(absolute);
		free(absolute);
	};
	add(channel);
	add_location(release_root);
	for (size_t i = 0; i < count; ++i)
		add_location(indexes[i]);
	unsigned char digest[32];
	if (!result)
		result = mbedtls_sha256_finish(&hash, digest);
	mbedtls_sha256_free(&hash);
	if (status != PUBLISHER_OK)
		return status;
	if (result)
		return px_fail(error, PUBLISHER_IO, "Cannot hash channel key");
	px_hex_encode(digest, sizeof(digest), out);
	return PUBLISHER_OK;
}

publisher_status pl_select_channel_cache(pl_options *options,
	const char *const *indexes, size_t count, const char *alias,
	pl_channel_cache *cache, publisher_error *error)
{
	if (!options || !cache || !px_identifier(alias) || !indexes || !count)
		return px_fail(error, PUBLISHER_INVALID,
			"An indexed channel is required");
#ifdef PL_PIGGLE_RETENTION
	*cache = {};
	auto status = pl_retention_key(indexes, count, alias,
		options->release_root, cache->key, error);
	if (status == PUBLISHER_OK)
		status = pl_retention_key(indexes, count, "",
			options->release_root, cache->scope, error);
	if (status == PUBLISHER_OK) {
		cache->alias = alias;
		options->channel_cache = cache;
		options->retained_key = cache->key;
		options->retain_channels = true;
	}
	return status;
#else
	if (options->retain_channels || options->offline)
		return px_fail(error, PUBLISHER_UNSUPPORTED,
			"Piggle has no retained HOGG view support");
	return PUBLISHER_OK;
#endif
}

static publisher_status cache_read(pl_fs *fs, const char *name, size_t limit,
	char **out, size_t *size, publisher_error *error)
{
	auto status = pl_read_private(fs, name, limit, out, size, NULL, error);
	if (status == PUBLISHER_OK && !*out)
		return px_fail(error, PUBLISHER_NOT_FOUND,
			"Channel content has not been cached");
	return status;
}

static publisher_status finish_file(pl_fs *fs, FILE *file, const char *name,
	publisher_status status, publisher_error *error)
{
	if (!file)
		return status;
	if (status == PUBLISHER_OK)
		status = pl_file_flush(file, error);
	if (fclose(file) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO, "Close retention file");
	if (status == PUBLISHER_OK)
		status = pl_fs_replace(fs, "pending", fs, name, error);
	if (status != PUBLISHER_OK)
		pl_fs_remove(fs, "pending", 0, NULL);
	return status;
}

static publisher_status begin_file(pl_fs *fs, FILE **out,
	publisher_error *error)
{
	auto status = pl_fs_remove(fs, "pending", 0, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_write(fs, "pending", 1, out, error);
	return status;
}

static publisher_status store_document(pl_fs *fs, const char *name,
	const publisher_buffer *bytes, publisher_error *error)
{
	size_t size = publisher_buffer_size(bytes);
	char *old = NULL;
	size_t old_size = 0;
	auto status = pl_read_private(fs, name, size, &old, &old_size, NULL,
		error);
	bool same = old && old_size == size &&
		!memcmp(old, publisher_buffer_data(bytes), size);
	free(old);
	if (status == PUBLISHER_OK && same)
		return PUBLISHER_OK;
	if (status != PUBLISHER_OK && status != PUBLISHER_CAPACITY)
		return status;
	px_clear(error);
	FILE *file = NULL;
	status = begin_file(fs, &file, error);
	if (status == PUBLISHER_OK &&
	    fwrite(publisher_buffer_data(bytes), 1, size, file) != size)
		status = px_fail(error, PUBLISHER_IO, "Write cached metadata");
	return finish_file(fs, file, name, status, error);
}

/* The index stores source and release digests. The release bytes must
 * match the binding even after a crash between the two replacements. */
struct binding {
	char source[65];
	char release[65];
};

static publisher_status read_binding(pl_fs *fs, const char *name,
	binding *out, publisher_error *error)
{
	char *bytes = NULL;
	size_t size = 0;
	auto status = cache_read(fs, name, sizeof(*out), &bytes, &size, error);
	if (status == PUBLISHER_OK && size == sizeof(*out))
		memcpy(out, bytes, size);
	free(bytes);
	if (status == PUBLISHER_OK && (size != sizeof(*out) ||
	    !px_digest_valid(out->source, 64) ||
	    !px_digest_valid(out->release, 64)))
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid cached channel binding");
	return status;
}

static void binding_path(const pl_channel_cache *selection, char path[160])
{
	snprintf(path, 160, "indexes-%s/ch-%s", selection->scope,
		selection->alias);
}

publisher_status pl_retained_release(pl_fs *fs, const char *key,
	publisher_release **release, publisher_error *error,
	const pl_channel_cache *selection, const char *source_digest,
	const char *snapshot_digest)
{
	char path[96];
	snprintf(path, sizeof(path), "channel-%s.json", key);
	char *bytes = NULL;
	size_t size = 0;
	auto status = cache_read(fs, path, PX_RELEASE_LIMIT, &bytes, &size,
		error);
	if (status == PUBLISHER_OK && selection) {
		char name[160], actual[65];
		binding value = {};
		binding_path(selection, name);
		status = read_binding(fs, name, &value, error);
		if (status == PUBLISHER_OK && source_digest &&
		    strcmp(source_digest, value.source))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Cached channel has a different source");
		if (status == PUBLISHER_OK && snapshot_digest &&
		    strcmp(snapshot_digest, value.release))
			status = px_fail(error, PUBLISHER_NOT_FOUND,
				"Selected snapshot has changed");
		if (status == PUBLISHER_OK)
			status = px_hash(bytes, size, actual, error);
		if (status == PUBLISHER_OK && strcmp(actual, value.release))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Cached release differs from its binding");
		/* Explicit CLI offline mode can also open a prototype cache. */
		if (status == PUBLISHER_NOT_FOUND && !source_digest &&
		    !snapshot_digest) {
			px_clear(error);
			status = PUBLISHER_OK;
		}
	}
	if (status == PUBLISHER_OK)
		status = publisher_release_decode(bytes, size, release, error);
	free(bytes);
	return status;
}

publisher_status pl_remember_release(pl_fs *fs, const char *key,
	const publisher_release *release, publisher_error *error,
	const pl_channel_cache *selection, const char *source,
	const publisher_buffer *bytes)
{
	char path[96];
	snprintf(path, sizeof(path), "channel-%s.json", key);
	publisher_buffer *encoded = NULL;
	publisher_status status = PUBLISHER_OK;
	if (!bytes) {
		status = publisher_release_encode(
			publisher_release_info_get(release), &encoded, error);
		bytes = encoded;
	}
	if (status == PUBLISHER_OK)
		status = store_document(fs, path, bytes, error);
	if (status == PUBLISHER_OK && selection) {
		char name[160], directory[80];
		binding value = {};
		status = pl_play_source_digest(source, value.source, error);
		if (status == PUBLISHER_OK)
			status = px_hash(publisher_buffer_data(bytes),
				publisher_buffer_size(bytes), value.release,
				error);
		snprintf(directory, sizeof(directory), "indexes-%s",
			selection->scope);
		if (status == PUBLISHER_OK)
			status = pl_fs_mkdirs(fs, directory, error);
		binding_path(selection, name);
		publisher_buffer record = {(unsigned char *)&value,
			sizeof(value)};
		if (status == PUBLISHER_OK)
			status = store_document(fs, name, &record, error);
	}
	publisher_buffer_free(&encoded);
	if (status == PUBLISHER_OK)
		status = pl_fs_flush(fs, error);
	return status;
}

struct list_bindings {
	pl_fs *fs;
	const char *directory;
	pl_index *index;
	publisher_status status;
	publisher_error detail;
};

static int list_binding(const char *name, int kind, void *opaque)
{
	auto *list = (list_bindings *)opaque;
	if (strncmp(name, "ch-", 3))
		return 1;
	const char *alias = name + 3;
	auto *index = list->index;
	if (kind != 1 || !px_identifier(alias)) {
		list->status = px_fail(&list->detail, PUBLISHER_INTEGRITY,
			"Invalid cached channel listing");
		return 0;
	}
	char path[160];
	snprintf(path, sizeof(path), "%s/%s", list->directory, name);
	binding value = {};
	list->status = read_binding(list->fs, path, &value, &list->detail);
	if (list->status != PUBLISHER_OK)
		return 0;
	size_t n = index->channel_count;
	auto *entries = n == SIZE_MAX / sizeof(pl_index_entry) ? NULL :
		(pl_index_entry *)realloc(index->channels,
			(n + 1) * sizeof(pl_index_entry));
	if (entries) {
		index->channels = entries;
		entries[n] = {};
		entries[n].name = px_strdup(alias);
	}
	if (!entries || !entries[n].name) {
		list->status = px_fail(&list->detail, PUBLISHER_MEMORY,
			"Allocate cached channel listing");
		return 0;
	}
	memcpy(entries[n].source_digest, value.source, sizeof(value.source));
	++index->channel_count;
	return 1;
}

publisher_status pl_retained_list(pl_fs *fs, const char *scope, pl_index *out,
	publisher_error *error)
{
	char path[sizeof("retained/indexes-") + 64];
	snprintf(path, sizeof(path), "retained/indexes-%s", scope);
	list_bindings list = {fs, path, out, PUBLISHER_OK, {}};
	int kind = 0;
	auto status = pl_fs_stat(fs, path, &kind, NULL, error);
	if (status == PUBLISHER_OK && kind)
		status = pl_fs_list(fs, path, list_binding, &list, error);
	if (list.status != PUBLISHER_OK) {
		if (error)
			*error = list.detail;
		status = list.status;
	}
	if (status != PUBLISHER_OK)
		pl_index_free(out);
	else if (out->channel_count > 1)
		qsort(out->channels, out->channel_count, sizeof(*out->channels),
			[](const void *a, const void *b) {
				return strcmp(((const pl_index_entry *)a)->name,
					((const pl_index_entry *)b)->name);
			});
	return status;
}

static publisher_status read_legacy_version(pl_fs *fs, const char *version,
	publisher_version **out, publisher_error *error)
{
	char *bytes = NULL;
	size_t size = 0;
	auto status = cache_read(fs, version, PX_METADATA_LIMIT, &bytes,
		&size, error);
	if (status == PUBLISHER_OK)
		status = publisher_version_decode(bytes, size, version, out,
			error);
	free(bytes);
	return status;
}

/* Manifest keys cover all ordered index scopes of this installation.
 * A confirmed second key makes subsequent lookups constant-time. */
publisher_status pl_other_retained_channel(pl_fs *fs, const char *key,
	bool *other, publisher_error *error)
{
	*other = false;
	int kind = 0;
	auto status = pl_fs_stat(fs, "shared", &kind, NULL, error);
	if (status != PUBLISHER_OK)
		return status;
	if (kind == 2) {
		*other = true;
		return PUBLISHER_OK;
	}
	struct channels {
		const char *key;
		bool current, other;
	} found = {key, false, false};
	auto visit = [](const char *name, int type, void *state) {
		auto *seen = (channels *)state;
		if (type != 1 || strncmp(name, "channel-", 8) ||
		    strlen(name + 8) != 64 + 5 || strcmp(name + 72, ".json"))
			return 1;
		char digest[65];
		memcpy(digest, name + 8, 64);
		digest[64] = 0;
		if (px_digest_valid(digest, 64)) {
			if (strcmp(seen->key, digest))
				seen->other = true;
			else
				seen->current = true;
		}
		return 1;
	};
	status = pl_fs_list(fs, "", visit, &found, error);
	if (status == PUBLISHER_OK && found.current && found.other)
		status = pl_fs_mkdirs(fs, "shared", error);
	*other = found.other;
	return status;
}

/* Each shard is sorted by fingerprint. A row is the 128-byte fingerprint,
 * a little-endian uint32 length, and the exact canonical descriptor bytes. */
struct version_request {
	const char *id;
	const publisher_version *save;
	pl_record *target;
};

static int compare_request(const void *a, const void *b)
{
	return strcmp(((const version_request *)a)->id,
		((const version_request *)b)->id);
}

struct version_row {
	char id[PUBLISHER_FINGERPRINT_TEXT_CAPACITY];
	char *data;
	size_t size, capacity;
};

static publisher_status read_row(FILE *file, char shard, version_row *row,
	publisher_error *error)
{
	const size_t key = PUBLISHER_FINGERPRINT_TEXT_MAX;
	unsigned char header[key + 4];
	size_t n = file ? fread(header, 1, sizeof(header), file) : 0;
	if (!n && (!file || !ferror(file))) {
		row->id[0] = 0;
		return PUBLISHER_OK;
	}
	if (n != sizeof(header) || header[0] != (unsigned char)shard ||
	    (row->id[0] && memcmp(row->id, header, key) >= 0))
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid retained version group");
	memcpy(row->id, header, key);
	row->id[key] = 0;
	uint32_t size = 0;
	for (unsigned i = 0; i < 4; ++i)
		size |= (uint32_t)header[key + i] << (8 * i);
	if (!px_digest_valid(row->id, key) || !size ||
	    size > PX_METADATA_LIMIT)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid retained version row");
	if (row->capacity < size) {
		char *data = (char *)realloc(row->data, size);
		if (!data)
			return px_fail(error, PUBLISHER_MEMORY,
				"Cannot allocate retained descriptor");
		row->data = data;
		row->capacity = size;
	}
	row->size = size;
	if (fread(row->data, 1, size, file) != size)
		return px_fail(error, ferror(file) ? PUBLISHER_IO :
			PUBLISHER_INTEGRITY, "Cannot read retained descriptor");
	return PUBLISHER_OK;
}

static publisher_status write_row(FILE *output, const char *id,
	const void *data, size_t size, publisher_error *error)
{
	if (!output)
		return PUBLISHER_OK;
	unsigned char length[4];
	for (unsigned i = 0; i < 4; ++i)
		length[i] = (unsigned char)(size >> (8 * i));
	const size_t key = PUBLISHER_FINGERPRINT_TEXT_MAX;
	if (fwrite(id, 1, key, output) != key ||
	    fwrite(length, 1, sizeof(length), output) != sizeof(length) ||
	    fwrite(data, 1, size, output) != size)
		return px_fail(error, PUBLISHER_IO,
			"Cannot write retained version group");
	return PUBLISHER_OK;
}

static publisher_status exchange_group(pl_fs *fs, const version_request *items,
	size_t count, bool allow_misses, publisher_error *error)
{
	char name[] = "versions-0.pack";
	char shard = items[0].id[0];
	name[sizeof("versions-") - 1] = shard;
	FILE *input = NULL, *output = NULL;
	auto status = pl_fs_read_stable(fs, name, &input, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		if (items[i].save) {
			status = begin_file(fs, &output, error);
			break;
		}
	}
	bool changed = false;
	version_row row = {};
	if (status == PUBLISHER_OK)
		status = read_row(input, shard, &row, error);
	size_t i = 0;
	while (status == PUBLISHER_OK && (i < count || (output && *row.id))) {
		const auto *item = i < count ? items + i : NULL;
		int order = !item ? -1 : !*row.id ? 1 :
			strcmp(row.id, item->id);
		if (order < 0) {
			status = write_row(output, row.id, row.data, row.size,
				error);
		} else if (item->save) {
			publisher_buffer *bytes = NULL;
			status = px_version_serialize(item->save, &bytes,
				error);
			if (status == PUBLISHER_OK) {
				const void *data = publisher_buffer_data(bytes);
				size_t size = publisher_buffer_size(bytes);
				changed |= order || size != row.size ||
					memcmp(data, row.data, size);
				status = write_row(output, item->id, data,
					size, error);
			}
			publisher_buffer_free(&bytes);
			++i;
		} else {
			do {
				auto *target = items[i++].target;
				auto **out = &target->version;
				if (!order)
					status = publisher_version_decode(
						row.data, row.size, item->id,
						out, error);
				else if (!allow_misses)
					status = read_legacy_version(fs,
						item->id, out, error);
				target->retained_version = *out != NULL;
			} while (status == PUBLISHER_OK && i < count &&
				!strcmp(item->id, items[i].id));
			if (status == PUBLISHER_OK && !order)
				status = write_row(output, row.id, row.data,
					row.size, error);
		}
		if (status == PUBLISHER_OK && order <= 0)
			status = read_row(input, shard, &row, error);
	}
	free(row.data);
	if (input && fclose(input) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO, "Close version group");
	if (output && status == PUBLISHER_OK && !changed) {
		if (fclose(output))
			return px_fail(error, PUBLISHER_IO,
				"Close temporary version group");
		return pl_fs_remove(fs, "pending", 0, error);
	}
	return finish_file(fs, output, name, status, error);
}

publisher_status pl_exchange_versions(pl_fs *fs, const pl_inventory *old,
	pl_inventory *next, bool save, publisher_error *error,
	bool allow_misses)
{
	const auto *release = publisher_release_info_get(next->release);
	const size_t limit = SIZE_MAX / sizeof(version_request);
	if (old->count > limit || next->count > limit - old->count)
		return px_fail(error, PUBLISHER_CAPACITY,
			"Too many retained versions");
	size_t count = old->count + next->count;
	if (!count)
		return PUBLISHER_OK;
	auto *items = (version_request *)malloc(
		count * sizeof(version_request));
	if (!items)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot index retained versions");
	for (size_t i = 0; i < old->count; ++i) {
		const auto *version = old->records[i].version;
		items[i] = {publisher_version_info(version)->version,
			version, NULL};
	}
	for (size_t i = 0; i < next->count; ++i)
		items[old->count + i] = {release->entries[i].version, NULL,
			next->records + i};
	qsort(items, count, sizeof(*items), compare_request);
	/* Active descriptors already live in the installed inventory. Emit a
	 * single save per departing ID, plus requests for missing targets. */
	size_t used = 0;
	for (size_t i = 0; i < count;) {
		size_t end = i;
		bool active = false;
		const publisher_version *departing = NULL;
		do {
			active |= items[end].target != NULL;
			if (items[end].save)
				departing = items[end].save;
			++end;
		} while (end < count && !strcmp(items[i].id, items[end].id));
		if (!active && save) {
			items[used++] = {items[i].id, departing, NULL};
		} else {
			for (size_t j = i; j < end; ++j)
				if (items[j].target &&
				    !items[j].target->version)
					items[used++] = items[j];
		}
		i = end;
	}
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK && i < used;) {
		size_t end = i + 1;
		while (end < used && items[end].id[0] == items[i].id[0])
			++end;
		status = exchange_group(fs, items + i, end - i, allow_misses,
			error);
		i = end;
	}
	free(items);
	return status;
}

/* Cache installed loose bytes in decoded form. This also handles a version
 * whose published representation was compressed. Verify while copying. */
static publisher_status copy_loose(FILE *from, FILE *to,
	const publisher_file_info *info, const pl_options *options,
	publisher_error *error)
{
	auto logical = *info;
	logical.encoding = PUBLISHER_RAW;
	logical.stored_size = info->size;
	logical.sha256 = info->logical_sha256;
	return px_decode_payload(from, &logical, to, options->progress,
		options->state, error);
}

static publisher_status save_loose(pl_fs *cache, pl_fs *install,
	const char *path, const publisher_file_info *info, const pl_options *options,
	publisher_error *error)
{
	char name[80];
	snprintf(name, sizeof(name), "loose-%s", info->logical_sha256);
	FILE *input = NULL, *output = NULL;
	auto status = pl_fs_read(install, path, &input, error);
	if (status == PUBLISHER_OK)
		status = begin_file(cache, &output, error);
	if (status == PUBLISHER_OK)
		status = copy_loose(input, output, info, options, error);
	if (input)
		fclose(input);
	status = finish_file(cache, output, name, status, error);
	if (status == PUBLISHER_NOT_FOUND || status == PUBLISHER_INTEGRITY) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	return status;
}

publisher_status pl_restore_loose(pl_fs *cache, pl_fs *stage, const char *path,
	const publisher_file_info *info, const pl_options *options,
	publisher_error *error)
{
	char name[80];
	snprintf(name, sizeof(name), "loose-%s", info->logical_sha256);
	FILE *input = NULL, *output = NULL;
	auto status = pl_fs_read(cache, name, &input, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_write(stage, path, 1, &output, error);
	if (status == PUBLISHER_OK)
		status = copy_loose(input, output, info, options, error);
	if (input)
		fclose(input);
	if (status == PUBLISHER_OK)
		status = pl_file_flush(output, error);
	if (output && fclose(output) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Close cached loose file");
	if (output && status != PUBLISHER_OK)
		pl_fs_remove(stage, path, 0, NULL);
	return status;
}

static int by_version(const void *a, const void *b)
{
	const auto *left = *(const pl_record *const *)a;
	const auto *right = *(const pl_record *const *)b;
	return strcmp(publisher_version_info(left->version)->version,
		publisher_version_info(right->version)->version);
}

publisher_status pl_retain_departing(pl_fs *cache, pl_fs *install,
	const pl_inventory *old, const pl_inventory *next,
	const pl_options *options, publisher_error *error)
{
	bool has_loose = false;
	for (size_t i = 0; i < old->count && !has_loose; ++i)
		has_loose = !old->records[i].archive;
	if (!has_loose)
		return PUBLISHER_OK;
	size_t count = 0;
	for (size_t i = 0; i < next->count; ++i)
		count += !next->records[i].archive;
	auto **sorted = (const pl_record **)calloc(count,
		sizeof(const pl_record *));
	if (count && !sorted)
		return px_fail(error, PUBLISHER_MEMORY, "Index retained files");
	size_t used = 0;
	for (size_t i = 0; i < next->count; ++i)
		if (!next->records[i].archive)
			sorted[used++] = next->records + i;
	if (count > 1)
		qsort(sorted, count, sizeof(*sorted), by_version);
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK && i < old->count; ++i) {
		const pl_record *record = old->records + i;
		if (record->archive)
			continue;
		const auto *info = publisher_version_info(record->version);
		auto **found = count ? (const pl_record **)bsearch(
			&record, sorted, count, sizeof(*sorted),
			by_version) : NULL;
		if (!found)
			status = save_loose(cache, install,
				pl_destination_path(old, info->name), info,
				options, error);
	}
	free(sorted);
	if (status == PUBLISHER_OK)
		status = pl_fs_flush(cache, error);
	return status;
}

publisher_status pl_release_active_loose(pl_fs *cache,
	const pl_inventory *installed, publisher_error *error)
{
	for (size_t i = 0; i < installed->count; ++i) {
		const auto *record = installed->records + i;
		if (record->archive)
			continue;
		const auto *info = publisher_version_info(record->version);
		char name[80];
		snprintf(name, sizeof(name), "loose-%s", info->logical_sha256);
		auto status = pl_fs_remove(cache, name, 0, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	return pl_fs_flush(cache, error);
}
