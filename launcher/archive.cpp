#include "internal.h"
#include "archive_layout.h"
#include "pool.h"
#include "../src/internal.h"
#include <piggle/piggle.h>
#ifdef PL_PIGGLE_SESSION
#include <piggle/hogg.h>
#endif
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#endif

static const size_t archive_chunk = 64u * 1024u;

struct archive_view {
	pl_fs *root;
	pl_fs *parent;
	char *path;
	pg_context *context;
	pg_source *source;
	FILE *guard;
};

struct pl_archive_source {
	archive_view view;
	bool pigg;
#ifdef PL_PIGGLE_SESSION
	unsigned char *pigg_rows;
	uint32_t pigg_count;
	uint64_t pigg_size;
#endif
#ifdef _WIN32
	SRWLOCK lookup;
#else
	pthread_mutex_t lookup;
#endif
};

struct pl_archive_stage {
	archive_view view;
	pg_archive_builder *builder;
	size_t count;
	size_t appended;
};

static publisher_status piggle_error(pg_status code, const pg_error *detail,
	const char *operation, publisher_error *error)
{
	publisher_status status = PUBLISHER_INTEGRITY;
	if (code == PG_NOMEM)
		status = PUBLISHER_MEMORY;
	else if (code == PG_NOT_FOUND)
		status = PUBLISHER_NOT_FOUND;
	else if (code == PG_BUSY)
		status = PUBLISHER_BUSY;
	else if (code == PG_CONFLICT || code == PG_STALE || code == PG_RETRY ||
		code == PG_EXISTS)
		status = PUBLISHER_CONFLICT;
	else if (code == PG_LIMIT || code == PG_UNSUPPORTED)
		status = PUBLISHER_UNSUPPORTED;
	else if (code == PG_IO || code == PG_COMMITTED ||
		code == PG_INDETERMINATE || code == PG_PARTIAL)
		status = PUBLISHER_IO;
	char message[512];
	snprintf(message, sizeof(message), "%s: %s (Piggle %d)", operation,
		detail && detail->message[0] ? detail->message :
			"Archive operation failed", (int)code);
	px_fail(error, status, message);
	if (error && detail)
		error->native_code = detail->native_code;
	return status;
}

static publisher_status validate_view(archive_view *view,
	publisher_error *error)
{
	publisher_status status = pl_fs_validate(view->root, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_validate(view->parent, error);
	return status;
}

static publisher_status close_view(archive_view *view,
	publisher_status status, publisher_error *error)
{
	if (status == PUBLISHER_OK)
		status = validate_view(view, error);
	pg_error detail = {};
	pg_status pg = pg_source_close(&view->source, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close archive", error);
	pg = pg_context_close(&view->context, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close archive context",
			error);
	if (view->guard && fclose(view->guard) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close guarded archive");
	pl_fs_close(&view->parent);
	free(view->path);
	return status;
}

static publisher_status open_view_mode(pl_fs *fs, const char *path,
	uint32_t access, bool recover, bool *recovered, archive_view *view,
	publisher_error *error, bool guard = false, uint32_t format = PG_HOGG10)
{
	view->root = fs;
	publisher_status status = pl_fs_pin(fs, path, 0, &view->parent,
		&view->path, error);
	pg_error detail = {};
	pg_status pg = PG_OK;
	if (status == PUBLISHER_OK)
		status = validate_view(view, error);
#ifdef _WIN32
	/* The held parent and this deny-write/delete handle bind both readers
	 * to the same regular file. An existing writer retains Piggle's
	 * ordinary per-read checks. Recovery needs writable access. */
	if (status == PUBLISHER_OK && guard && !recover)
		pl_fs_read_stable(fs, path, &view->guard, NULL);
#else
	(void)guard;
#endif
	if (status == PUBLISHER_OK)
		pg = pg_context_open(&view->context, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Open archive context",
			error);
	pg_source_options options = {format, access, PG_CHECKSUM_LOGICAL};
	if (status == PUBLISHER_OK)
		pg = pg_source_open(view->context, view->path, &options,
			&view->source, &detail);
	if (status == PUBLISHER_OK && pg == PG_RECOVERY_REQUIRED && recover) {
		status = validate_view(view, error);
		if (status == PUBLISHER_OK)
			pg = pg_source_recover(view->context, view->path,
				&detail);
		if (status == PUBLISHER_OK && pg != PG_OK)
			status = piggle_error(pg, &detail, "Recover archive",
				error);
		if (status == PUBLISHER_OK && recovered)
			*recovered = true;
		if (status == PUBLISHER_OK)
			pg = pg_source_open(view->context, view->path,
				&options, &view->source, &detail);
	}
	if (status == PUBLISHER_OK && pg != PG_OK) {
		if (pg == PG_UNSUPPORTED && format == PG_HOGG10)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Managed destination is not a HOGG10 archive");
		else
			status = piggle_error(pg, &detail, "Open archive",
				error);
	}
	if (status == PUBLISHER_OK)
		status = validate_view(view, error);
	if (status != PUBLISHER_OK)
		close_view(view, status, error);
	return status;
}

static publisher_status open_view(pl_fs *fs, const char *path,
	archive_view *view, publisher_error *error)
{
	return open_view_mode(fs, path, PG_READ, false, NULL, view, error);
}

static unsigned hex_byte(const char *text)
{
	unsigned value = 0;
	for (size_t i = 0; i < 2; ++i)
		value = value * 16 + (unsigned)(text[i] <= '9' ?
			text[i] - '0' : text[i] - 'a' + 10);
	return value;
}

static publisher_status check_info(const publisher_file_info *info,
	publisher_error *error)
{
	if (!info || !info->name || !px_digest_valid(info->sha256, 64) ||
		!px_digest_valid(info->logical_md5, 32) ||
		!px_digest_valid(info->logical_sha256, 64) ||
		(info->encoding != PUBLISHER_RAW &&
		 info->encoding != PUBLISHER_ZLIB) ||
		(info->encoding == PUBLISHER_RAW &&
		 (info->size != info->stored_size ||
		  strcmp(info->sha256, info->logical_sha256))) ||
		(info->header_size &&
		 !px_digest_valid(info->header_sha256, 64)))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid archive entry metadata");
	if (info->stored_size > UINT32_MAX - 1u ||
		info->size > UINT32_MAX || info->header_size > PX_HEADER_LIMIT)
		return px_fail(error, PUBLISHER_UNSUPPORTED,
			"Archive entry exceeds HOGG version 10 limits");
	return PUBLISHER_OK;
}

static publisher_status check_entry(const pg_file_info *entry,
	const publisher_file_info *info, publisher_error *error)
{
	if (strcmp(entry->canonical_name, info->name) ||
		strcmp(entry->original_name, info->name) ||
		entry->logical_size != info->size ||
		entry->stored_size != info->stored_size ||
		entry->encoding != (info->encoding == PUBLISHER_ZLIB ?
			(uint32_t)PG_ZLIB : (uint32_t)PG_LOGICAL) ||
		entry->checksum_domain != PG_CHECKSUM_LOGICAL ||
		entry->digest_kind != PG_DIGEST_MD5_32 ||
		entry->cached_header_size != info->header_size)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Archive entry metadata differs from the snapshot");
	for (size_t i = 0; i < 4; ++i)
		if (entry->digest[i] != hex_byte(info->logical_md5 + i * 2))
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Archive checksum differs from logical MD5");
	if (info->header_size) {
		char digest[65];
		publisher_status status = px_hash(entry->cached_header,
			entry->cached_header_size, digest, error);
		if (status != PUBLISHER_OK)
			return status;
		if (strcmp(digest, info->header_sha256))
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Archive cached header differs from snapshot");
	}
	return PUBLISHER_OK;
}

static publisher_status close_stream(FILE **file, publisher_status status,
	publisher_error *error)
{
	if (*file && fclose(*file) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close staged archive content");
	*file = NULL;
	return status;
}

static publisher_status extract_entry(pg_file *file,
	const publisher_file_info *info, FILE **payload, FILE **header,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	pg_file_info entry = {};
	pg_error detail = {};
	pg_status pg = pg_file_inspect(file, &entry, &detail);
	publisher_status status = pg == PG_OK ?
		check_entry(&entry, info, error) :
		piggle_error(pg, &detail, "Inspect archive entry", error);
	FILE *content = NULL, *cached = NULL;
	pg_reader *reader = NULL;
	if (status == PUBLISHER_OK) {
		content = tmpfile();
		if (!content)
			status = px_fail(error, PUBLISHER_IO,
				"Cannot stage installed archive payload");
	}
	if (status == PUBLISHER_OK && info->header_size) {
		cached = tmpfile();
		if (!cached || fwrite(entry.cached_header, 1,
			entry.cached_header_size, cached) !=
			entry.cached_header_size)
			status = px_fail(error, PUBLISHER_IO,
				"Cannot stage installed archive header");
	}
	if (status == PUBLISHER_OK) {
		pg = pg_reader_open(file, PG_READ_STORED_UNCHECKED, &reader,
			&detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Read stored archive payload", error);
	}
	unsigned char bytes[archive_chunk];
	uint64_t count = 0;
	while (status == PUBLISHER_OK) {
		size_t got = 0;
		pg = pg_reader_read(reader, bytes, sizeof(bytes), &got,
			&detail);
		if (pg != PG_OK && pg != PG_END) {
			status = piggle_error(pg, &detail,
				"Read stored archive payload", error);
			break;
		}
		if (got > info->stored_size - count) {
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Installed payload exceeds its stored length");
			break;
		}
		count += got;
		if (got && fwrite(bytes, 1, got, content) != got) {
			status = px_fail(error, PUBLISHER_IO,
				"Cannot stage installed archive payload");
			break;
		}
		status = px_progress(progress, state, "verify", info->name,
			count, info->stored_size, error);
		if (pg == PG_END)
			break;
	}
	pg = pg_reader_close(&reader, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close stored reader",
			error);
	if (status == PUBLISHER_OK)
		status = px_hash_stream(content, info->stored_size,
			info->sha256, progress, state, error);
	if (status == PUBLISHER_OK)
		status = px_verify_payload(content, info, progress, state,
			error);
	if (status == PUBLISHER_OK &&
		(fseek(content, 0, SEEK_SET) ||
		 (cached && fseek(cached, 0, SEEK_SET))))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot rewind installed archive content");
	if (status == PUBLISHER_OK) {
		*payload = content;
		*header = cached;
	} else {
		close_stream(&content, status, error);
		close_stream(&cached, status, error);
	}
	return status;
}

#ifdef PL_PIGGLE_SESSION
/* Piggle validates PIGG metadata. Cache the common fixed table layout for
 * reads through the pinned stream, and let Piggle handle other layouts. */
static void load_pigg_table(pl_archive_source *source)
{
	FILE *file = source->view.guard;
	unsigned char header[16];
	char observation[256];
	if (!file || px_observe_file(file, observation, &source->pigg_size,
	    NULL) != PUBLISHER_OK ||
	    fread(header, 1, sizeof(header), file) != sizeof(header) ||
	    pl_hogg_le32(header) != 0x123 || pl_hogg_le16(header + 4) != 2 ||
	    pl_hogg_le16(header + 6) != 2 || pl_hogg_le16(header + 8) != 16 ||
	    pl_hogg_le16(header + 10) != 48)
		return;
	uint32_t count = pl_hogg_le32(header + 12);
	uint64_t bytes = (uint64_t)count * 48;
	if (!bytes || bytes > 32 * 1024 * 1024 ||
	    sizeof(header) + bytes > source->pigg_size)
		return;
	auto *rows = (unsigned char *)malloc((size_t)bytes);
	if (rows && fread(rows, 1, (size_t)bytes, file) == bytes) {
		source->pigg_rows = rows;
		source->pigg_count = count;
	} else {
		free(rows);
	}
}
#endif

publisher_status pl_archive_source_open(pl_fs *fs, const char *path,
	pl_archive_source **out, publisher_error *error, bool pigg)
{
	*out = NULL;
	auto *source = (pl_archive_source *)calloc(1,
		sizeof(pl_archive_source));
	if (!source)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate archive source");
	source->pigg = pigg;
	publisher_status status = open_view_mode(fs, path, PG_READ, false, NULL,
		&source->view, error, pigg, pigg ? PG_PIGG2 : PG_HOGG10);
	if (status == PUBLISHER_OK) {
#ifdef _WIN32
		InitializeSRWLock(&source->lookup);
#else
		if (pthread_mutex_init(&source->lookup, NULL)) {
			status = px_fail(error, PUBLISHER_IO,
				"Cannot initialize archive lookup lock");
			close_view(&source->view, status, error);
		}
#endif
	}
	if (status == PUBLISHER_OK) {
#ifdef PL_PIGGLE_SESSION
		if (pigg) {
#ifndef _WIN32
			pl_fs_read_stable(fs, path, &source->view.guard, NULL);
#endif
			load_pigg_table(source);
		}
#endif
		*out = source;
	} else {
		free(source);
	}
	return status;
}

publisher_status pl_archive_source_close(pl_archive_source **source,
	publisher_error *error)
{
	auto *value = *source;
	if (!value)
		return PUBLISHER_OK;
	publisher_status status = close_view(&value->view, PUBLISHER_OK,
		error);
#ifndef _WIN32
	pthread_mutex_destroy(&value->lookup);
#endif
#ifdef PL_PIGGLE_SESSION
	free(value->pigg_rows);
#endif
	free(value);
	*source = NULL;
	return status;
}

static void source_lock(pl_archive_source *source)
{
#ifdef _WIN32
	AcquireSRWLockExclusive(&source->lookup);
#else
	pthread_mutex_lock(&source->lookup);
#endif
}

static void source_unlock(pl_archive_source *source)
{
#ifdef _WIN32
	ReleaseSRWLockExclusive(&source->lookup);
#else
	pthread_mutex_unlock(&source->lookup);
#endif
}

static publisher_status find_source(pl_archive_source *source,
	const publisher_file_info *info, pg_file **out, publisher_error *error)
{
	publisher_status status = validate_view(&source->view, error);
	if (status != PUBLISHER_OK)
		return status;
	source_lock(source);
	pg_error detail = {};
	pg_status pg = pg_source_find(source->view.source, info->name, out,
		&detail);
	source_unlock(source);
	return pg == PG_OK ? PUBLISHER_OK :
		piggle_error(pg, &detail, "Find archive entry", error);
}

publisher_status pl_archive_source_probe(pl_archive_source *source,
	const publisher_file_info *info, publisher_error *error)
{
	publisher_status status = check_info(info, error);
	if (status != PUBLISHER_OK)
		return status;
	pg_file *file = NULL;
	status = find_source(source, info, &file, error);
	pg_error detail = {};
	if (status == PUBLISHER_OK) {
		pg_file_info entry = {};
		pg_status pg = pg_file_inspect(file, &entry, &detail);
		status = pg == PG_OK ? check_entry(&entry, info, error) :
			piggle_error(pg, &detail, "Inspect archive entry",
				error);
	}
	pg_status pg = pg_file_close(&file, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close archive entry",
			error);
	return status;
}

publisher_status pl_archive_source_extract(pl_archive_source *source,
	const publisher_file_info *info, FILE **payload, FILE **header,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	px_clear(error);
	*payload = NULL;
	*header = NULL;
	publisher_status status = check_info(info, error);
	if (status != PUBLISHER_OK)
		return status;
	pg_file *file = NULL;
	status = find_source(source, info, &file, error);
	if (status == PUBLISHER_OK)
		status = extract_entry(file, info, payload, header, progress,
			state, error);
	pg_error detail = {};
	pg_status pg = pg_file_close(&file, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close archive entry",
			error);
	if (status == PUBLISHER_OK)
		status = validate_view(&source->view, error);
	if (status != PUBLISHER_OK) {
		close_stream(payload, status, error);
		close_stream(header, status, error);
	}
	return status;
}

publisher_status pl_archive_extract(pl_fs *fs, const char *path,
	const publisher_file_info *info, FILE **payload, FILE **header,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	px_clear(error);
	if (payload)
		*payload = NULL;
	if (header)
		*header = NULL;
	if (!fs || !path || !payload || !header || payload == header)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid archive extraction input");
	publisher_status status = check_info(info, error);
	pl_archive_source *source = NULL;
	if (status == PUBLISHER_OK)
		status = pl_archive_source_open(fs, path, &source, error);
	if (status == PUBLISHER_OK)
		status = pl_archive_source_extract(source, info, payload,
			header, progress, state, error);
	publisher_status closed = pl_archive_source_close(&source,
		status == PUBLISHER_OK ? error : NULL);
	if (status == PUBLISHER_OK && closed != PUBLISHER_OK) {
		status = closed;
		close_stream(payload, status, error);
		close_stream(header, status, error);
	}
	return status;
}

static int entry_compare(const void *left, const void *right)
{
	const auto *a = *(const pl_archive_file *const *)left;
	const auto *b = *(const pl_archive_file *const *)right;
	return strcmp(a->info->name, b->info->name);
}

/* Compare a sorted entry with the unnamed directory after name. */
static int compare_descendant(const char *entry, const char *name,
	size_t length)
{
	int prefix = strncmp(entry, name, length);
	return prefix ? prefix : (unsigned char)entry[length] - '/';
}

static bool archive_hierarchy_conflict(const pl_archive_file *const *sorted,
	size_t count)
{
	for (size_t i = 0; i + 1 < count; ++i) {
		const char *name = sorted[i]->info->name;
		size_t length = strlen(name);
		size_t first = i + 1, last = count;
		int next = compare_descendant(sorted[first]->info->name,
			name, length);
		if (!next)
			return true;
		if (next > 0)
			continue;
		++first;
		while (first < last) {
			size_t middle = first + (last - first) / 2;
			int order = compare_descendant(
				sorted[middle]->info->name, name, length);
			if (!order)
				return true;
			if (order < 0)
				first = middle + 1;
			else
				last = middle;
		}
	}
	return false;
}

static publisher_status read_archive_payload(void *opaque,
	unsigned char *bytes, size_t capacity, size_t *length,
	publisher_error *error)
{
	auto *reader = static_cast<pg_reader *>(opaque);
	pg_error detail = {};
	pg_status pg = pg_reader_read(reader, bytes, capacity, length, &detail);
	return (pg == PG_OK || pg == PG_END) ? PUBLISHER_OK :
		piggle_error(pg, &detail, "Read stored archive payload", error);
}

static publisher_status verify_entry_payload(pg_file *file,
	const pl_archive_file *expected, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	pg_reader *reader = NULL;
	pg_error detail = {};
	pg_status pg = pg_reader_open(file, PG_READ_STORED_UNCHECKED, &reader,
		&detail);
	if (pg != PG_OK)
		return piggle_error(pg, &detail, "Read stored archive payload",
			error);
	publisher_status status = px_verify_payload_reader(read_archive_payload,
		reader, expected->info, progress, state, error);
	pg = pg_reader_close(&reader, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close stored reader",
			error);
	return status;
}

struct repair_payloads {
	FILE *file;
	unsigned char *rows;
	uint32_t slots;
	uint64_t size;
	uint64_t data_start;
	uint64_t remaining;
	char observation[256];
};

/* Piggle supplies the winning slots and validates their metadata. Only
 * cache the fixed file table, and leave unusual layouts to its reader. */
static void load_repair_payloads(repair_payloads *input, FILE *file)
{
	unsigned char header[24];
	uint64_t table = 0;
	uint32_t eas = 0;
	if (!file ||
	    px_observe_file(file, input->observation, &input->size, NULL) !=
		    PUBLISHER_OK ||
	    pl_hogg_read(file, header, sizeof(header), NULL) != PUBLISHER_OK ||
	    !pl_hogg_tables(header, &table, &input->slots, &eas))
		return;
	uint64_t bytes = (uint64_t)input->slots * 32;
	input->data_start = table + bytes + (uint64_t)eas * 16;
	if (!bytes || bytes > 32 * 1024 * 1024 ||
	    input->data_start > input->size || input->size > INT64_MAX ||
	    pl_hogg_seek(file, table, NULL) != PUBLISHER_OK)
		return;
	input->rows = (unsigned char *)malloc((size_t)bytes);
	if (input->rows && pl_hogg_read(file, input->rows, (size_t)bytes,
			NULL) == PUBLISHER_OK)
		input->file = file;
}

static publisher_status read_repair_payload(void *opaque, unsigned char *bytes,
	size_t capacity, size_t *length, publisher_error *error)
{
	auto *input = (repair_payloads *)opaque;
	size_t size = input->remaining < capacity ?
		(size_t)input->remaining : capacity;
	*length = fread(bytes, 1, size, input->file);
	input->remaining -= *length;
	if (*length != size)
		return px_fail(error, ferror(input->file) ? PUBLISHER_IO :
			PUBLISHER_INTEGRITY, "Cannot read archive payload");
	return PUBLISHER_OK;
}

static publisher_status verify_repair_payload(repair_payloads *input,
	pg_file *file, const pg_file_info *entry,
	const pl_archive_file *expected, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	if (input->file && entry->archive_record < input->slots) {
		const auto *row = input->rows + 32 * entry->archive_record;
		uint64_t offset = ((uint64_t)pl_hogg_le32(row + 4) << 32) |
			pl_hogg_le32(row);
		uint32_t size = pl_hogg_le32(row + 8);
		if (size == entry->stored_size && offset >= input->data_start &&
		    offset <= input->size && size <= input->size - offset) {
			auto status = pl_hogg_seek(input->file, offset, error);
			if (status != PUBLISHER_OK)
				return status;
			input->remaining = size;
			return px_verify_payload_reader(read_repair_payload,
				input, expected->info, progress, state, error);
		}
	}
	return verify_entry_payload(file, expected, progress, state, error);
}

void pl_archive_edits_free(pl_archive_edits *edits)
{
	for (size_t i = 0; i < edits->removal_count; ++i)
		free(edits->removals[i]);
	free(edits->removals);
	free(edits->writes);
	*edits = {};
}

static publisher_status plan_removal(pl_archive_edits *edits,
	size_t *capacity, const char *name, publisher_error *error)
{
	if (edits->removal_count == *capacity) {
		if (*capacity > SIZE_MAX / (2 * sizeof(*edits->removals)))
			return px_fail(error, PUBLISHER_MEMORY,
				"Too many archive removals");
		size_t count = *capacity ? *capacity * 2 : 16;
		auto **names = (char **)realloc(edits->removals,
			count * sizeof(*edits->removals));
		if (!names)
			return px_fail(error, PUBLISHER_MEMORY,
				"Cannot allocate archive removals");
		edits->removals = names;
		*capacity = count;
	}
	char *copy = px_strdup(name);
	if (!copy)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot copy archive entry name");
	edits->removals[edits->removal_count++] = copy;
	return PUBLISHER_OK;
}

static publisher_status confirm_payload_damage(pg_file *file,
	publisher_error *error)
{
	/* Preserve operational failures when accepting damage for repair. */
	pg_error detail = {};
	pg_status pg = pg_file_verify(file, &detail);
	if (pg != PG_OK && pg != PG_CHECKSUM && pg != PG_CORRUPT)
		return piggle_error(pg, &detail, "Verify archive entry",
			error);
	return PUBLISHER_OK;
}

static publisher_status inspect_target_entry(pg_file *file,
	const pg_file_info *entry, const pl_archive_file *expected,
	pl_archive_edits *edits, repair_payloads *input,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	publisher_status status = check_entry(entry, expected->info, error);
	bool bad_payload = false;
	if (status == PUBLISHER_OK && input && !expected->payload_verified) {
		status = verify_repair_payload(input, file, entry, expected,
			progress, state, error);
		if (edits && status == PUBLISHER_INTEGRITY) {
			bad_payload = true;
			auto confirmed = confirm_payload_damage(file, error);
			if (confirmed != PUBLISHER_OK)
				return confirmed;
		}
	}
	/* Piggle preserves the existing spelling when replacing a name. */
	if (edits && status == PUBLISHER_INTEGRITY &&
		!strcmp(entry->original_name, expected->info->name)) {
		edits->writes[edits->write_count++] = {
			expected, true, bad_payload};
		px_clear(error);
		return PUBLISHER_OK;
	}
	return status;
}

struct verify_job {
	pg_file *file;
	const pl_archive_file *expected;
	repair_payloads *input;
	pg_file_info entry;
};

struct verify_pool {
	pl_pool *pool;
	verify_job jobs[PL_MAX_JOBS];
	repair_payloads inputs[PL_MAX_JOBS];
	pl_archive_edits *edits;
	size_t count;
	size_t active;
};

static publisher_status close_verified_file(pg_file **file,
	publisher_status status, publisher_error *error)
{
	pg_error detail = {};
	pg_status pg = pg_file_close(file, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		return piggle_error(pg, &detail, "Close verified entry", error);
	return status;
}

static void open_repair_readers(verify_pool *queue, pl_fs *fs,
	const char *path, const repair_payloads &input)
{
	for (size_t i = 0; i < queue->count; ++i) {
		FILE *file = NULL;
		char observation[256];
		if (pl_fs_read_stable(fs, path, &file, NULL) ==
		    PUBLISHER_OK &&
		    px_observe_file(file, observation, NULL, NULL) ==
		    PUBLISHER_OK && !strcmp(input.observation, observation)) {
			queue->inputs[i] = input;
			queue->inputs[i].file = file;
		} else if (file) {
			fclose(file);
		}
	}
}

static publisher_status verify_job_step(void *opaque,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	const auto *job = (const verify_job *)opaque;
	if (job->input->file)
		return verify_repair_payload(job->input, job->file, &job->entry,
			job->expected, progress, state, error);
	return verify_entry_payload(job->file, job->expected, progress, state,
		error);
}

static publisher_status reap_verification(verify_pool *queue,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	pl_job_result result = {};
	publisher_status status = pl_pool_wait(queue->pool, progress, state,
		&result, error);
	if (status != PUBLISHER_OK)
		return status;
	auto *job = &queue->jobs[result.worker];
	status = result.status;
	if (status == PUBLISHER_INTEGRITY && queue->edits) {
		status = confirm_payload_damage(job->file, error);
		if (status == PUBLISHER_OK)
			queue->edits->writes[queue->edits->write_count++] = {
				job->expected, true, true};
	} else if (status != PUBLISHER_OK && error) {
		*error = result.error;
	}
	--queue->active;
	return close_verified_file(&job->file, status, error);
}

static publisher_status queue_verification(verify_pool *queue, pg_file **file,
	const pg_file_info &entry, const pl_archive_file *expected,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	if (queue->active == queue->count) {
		publisher_status status = reap_verification(queue, progress,
			state, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	size_t slot = 0;
	while (queue->jobs[slot].file)
		++slot;
	auto *job = &queue->jobs[slot];
	*job = {*file, expected, &queue->inputs[slot], entry};
	*file = NULL;
	++queue->active;
	pl_pool_submit(queue->pool, slot, verify_job_step, job);
	return PUBLISHER_OK;
}

static publisher_status inspect_archive(pl_fs *fs, const char *path,
	const pl_archive_file *files, size_t count, pl_archive_edits *edits,
	bool recover, bool *recovered, publisher_progress_fn progress,
	void *state, publisher_error *error, size_t jobs, bool repair = false)
{
	px_clear(error);
	if (recovered)
		*recovered = false;
	if (!fs || !path || (count && !files) ||
		count > SIZE_MAX / sizeof(*files))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid archive verification input");
	for (size_t i = 0; i < count; ++i) {
		publisher_status status = check_info(files[i].info, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	auto **sorted = (const pl_archive_file **)calloc(count ? count : 1,
		sizeof(const pl_archive_file *));
	if (!sorted)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot sort expected archive entries");
	for (size_t i = 0; i < count; ++i)
		sorted[i] = &files[i];
	qsort(sorted, count, sizeof(*sorted), entry_compare);
	publisher_status status = PUBLISHER_OK;
	if (edits && archive_hierarchy_conflict(sorted, count))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Target archive contains conflicting entry paths");
	if (status == PUBLISHER_OK && edits && count) {
		edits->writes = (pl_archive_write *)calloc(count,
			sizeof(*edits->writes));
		if (!edits->writes)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Cannot allocate archive writes");
	}
	archive_view view = {};
	const size_t min_parallel_entries = 64;
	if (status == PUBLISHER_OK)
		status = open_view_mode(fs, path, PG_READ, recover, recovered,
			&view, error, repair && count >= min_parallel_entries);
	if (status != PUBLISHER_OK || (recovered && *recovered)) {
		free(sorted);
		return status == PUBLISHER_OK ? close_view(&view, status, error)
			: status;
	}
	pg_cursor *cursor = NULL;
	pg_error detail = {};
	pg_status pg = pg_source_files(view.source, NULL, &cursor, &detail);
	if (pg != PG_OK)
		status = piggle_error(pg, &detail, "List archive entries",
			error);
	verify_pool queue = {};
	repair_payloads input = {};
	load_repair_payloads(&input, view.guard);
	if (status == PUBLISHER_OK && (!edits || repair) && jobs > 1 &&
	    jobs <= PL_MAX_JOBS && count >= min_parallel_entries) {
		size_t unchecked = 0;
		for (size_t i = 0; i < count; ++i)
			unchecked += !files[i].payload_verified;
		if (unchecked >= min_parallel_entries &&
		    pl_pool_open(jobs, &queue.pool, NULL) == PUBLISHER_OK) {
			queue.count = jobs;
			queue.edits = edits;
			if (input.file)
				open_repair_readers(&queue, fs, path, input);
		}
	}
	size_t index = 0, visible = 0, removal_capacity = 0;
	while (status == PUBLISHER_OK) {
		pg_file *file = NULL;
		pg = pg_cursor_next(cursor, &file, &detail);
		if (pg == PG_END)
			break;
		if (pg != PG_OK) {
			status = piggle_error(pg, &detail,
				"List archive entries", error);
			break;
		}
		++visible;
		pg_file_info entry = {};
		pg = pg_file_inspect(file, &entry, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Inspect archive entry", error);
		const char *name = entry.canonical_name;
		if (status == PUBLISHER_OK && edits)
			while (index < count &&
				strcmp(sorted[index]->info->name, name) < 0)
				edits->writes[edits->write_count++] =
					{sorted[index++], false};
		if (status == PUBLISHER_OK) {
			if (index < count &&
				!strcmp(sorted[index]->info->name, name)) {
				const auto *expected = sorted[index++];
				if (queue.pool) {
					status = check_entry(&entry,
						expected->info, error);
					if (status == PUBLISHER_INTEGRITY &&
					    edits)
						status = inspect_target_entry(
							file, &entry, expected,
							edits, NULL, progress,
							state, error);
					else if (status == PUBLISHER_OK &&
						 !expected->payload_verified)
						status = queue_verification(
							&queue, &file, entry,
							expected, progress,
							state, error);
				} else
					status = inspect_target_entry(file,
						&entry, expected, edits,
						&input, progress, state, error);
			} else if (edits)
				status = plan_removal(edits, &removal_capacity,
					name, error);
			else
				status = px_fail(error, PUBLISHER_INTEGRITY,
					"Archive contains unexpected entries");
		}
		status = close_verified_file(&file, status, error);
	}
	pg = pg_cursor_close(&cursor, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close archive listing",
			error);
	while (status == PUBLISHER_OK && queue.active)
		status = reap_verification(&queue, progress, state, error);
	if (status == PUBLISHER_OK && edits) {
		while (index < count)
			edits->writes[edits->write_count++] =
				{sorted[index++], false};
		status = pl_archive_check_edit_layout(fs, path, visible,
			edits->removal_count != 0, edits->write_count != 0, error);
	} else if (status == PUBLISHER_OK && index != count) {
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Archive is missing expected entries");
	}
	/* Join readers before closing their captured files or archive view. */
	pl_pool_close(&queue.pool);
	for (size_t i = 0; i < queue.count; ++i) {
		status = close_verified_file(&queue.jobs[i].file, status,
			error);
		status = close_stream(&queue.inputs[i].file, status, error);
	}
	if (status == PUBLISHER_OK && input.file) {
		char observation[256];
		status = px_observe_file(input.file, observation, NULL, error);
		if (status == PUBLISHER_OK &&
		    strcmp(observation, input.observation))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Archive changed during verification");
	}
	free(input.rows);
	free(sorted);
	return close_view(&view, status, error);
}

publisher_status pl_archive_verify(pl_fs *fs, const char *path,
	const pl_archive_file *files, size_t count,
	publisher_progress_fn progress, void *state, publisher_error *error,
	size_t jobs)
{
	if (jobs > PL_MAX_JOBS)
		return px_fail(error, PUBLISHER_INVALID,
			"Too many archive verification workers");
	return inspect_archive(fs, path, files, count, NULL, false, NULL,
		progress, state, error, jobs);
}

publisher_status pl_archive_plan_edits(pl_fs *fs, const char *path,
	const pl_archive_file *files, size_t count, pl_archive_edits *edits,
	bool recover, bool *recovered, publisher_progress_fn progress,
	void *state, publisher_error *error, bool repair, size_t jobs)
{
	if (!edits || (recover && !recovered))
		return px_fail(error, PUBLISHER_INVALID,
			"Missing archive edit plan output");
	*edits = {};
	return inspect_archive(fs, path, files, count, edits, recover, recovered,
		progress, state, error, jobs, repair);
}

static pg_stored_write_options stored_options(const publisher_file_info *info,
	const void *cached)
{
	pg_stored_write_options options = {};
	options.logical_size = info->size;
	options.stored_size = info->stored_size;
	options.encoding = info->encoding == PUBLISHER_ZLIB ?
		PG_ZLIB : PG_LOGICAL;
	options.digest_kind = PG_DIGEST_MD5;
	options.checksum_domain = PG_CHECKSUM_LOGICAL;
	options.cached_header = cached;
	options.cached_header_size = (size_t)info->header_size;
	for (size_t i = 0; i < 16; ++i)
		options.digest[i] = (uint8_t)hex_byte(info->logical_md5 +
			i * 2);
	return options;
}

static publisher_status stage_entry(pg_archive_builder *builder,
	const pl_archive_file *file, pl_payload_fn acquire,
	void *acquire_state, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	const publisher_file_info *info = file->info;
	FILE *payload = NULL, *header = NULL;
	publisher_status status = acquire(file, &payload, &header,
		acquire_state, error);
	unsigned char *cached = NULL;
	if (status == PUBLISHER_OK &&
		(!payload || (info->header_size && !header)))
		status = px_fail(error, PUBLISHER_IO,
			"Acquired archive content is missing");
	if (status == PUBLISHER_OK && info->header_size) {
		cached = (unsigned char *)malloc((size_t)info->header_size);
		if (!cached)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Cannot read acquired cached header");
		else if (fread(cached, 1, (size_t)info->header_size, header) !=
			info->header_size || fgetc(header) != EOF ||
			ferror(header))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Acquired header length differs from metadata");
	}
	pg_stored_write_options options = stored_options(info, cached);
	pg_writer *writer = NULL;
	pg_error detail = {};
	pg_status pg = PG_OK;
	if (status == PUBLISHER_OK) {
		pg = pg_writer_open_archive_builder_stored(builder, info->name,
			&options, &writer, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Stage stored archive entry", error);
	}
	unsigned char bytes[archive_chunk];
	uint64_t count = 0;
	while (status == PUBLISHER_OK) {
		size_t got = fread(bytes, 1, sizeof(bytes), payload);
		if (got > info->stored_size - count) {
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Acquired payload exceeds its stored length");
			break;
		}
		count += got;
		size_t written = 0;
		pg = pg_writer_write(writer, bytes, got, &written, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Write stored archive entry", error);
		if (status == PUBLISHER_OK)
			status = px_progress(progress, state, "pack",
				info->name, count, info->stored_size, error);
		if (got < sizeof(bytes)) {
			if (status == PUBLISHER_OK && ferror(payload))
				status = px_fail(error, PUBLISHER_IO,
					"Cannot read acquired archive payload");
			break;
		}
	}
	status = close_stream(&payload, status, error);
	status = close_stream(&header, status, error);
	if (status == PUBLISHER_OK) {
		pg = pg_writer_finish(writer, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Finish stored archive entry", error);
	}
	pg = pg_writer_close(&writer, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close archive writer",
			error);
	free(cached);
	return status;
}

struct archive_transfer {
	pg_reader *reader;
	pg_writer *writer;
};

struct archive_edit_views {
	archive_view edit;
	archive_view stage;
	pl_archive_validate_fn validate;
	void *validate_state;
	publisher_progress_fn progress;
	void *state;
};

static publisher_status copy_archive_payload(void *opaque,
	unsigned char *bytes, size_t capacity, size_t *length,
	publisher_error *error)
{
	auto *transfer = static_cast<archive_transfer *>(opaque);
	publisher_status status = read_archive_payload(transfer->reader,
		bytes, capacity, length, error);
	if (status != PUBLISHER_OK || !*length)
		return status;
	pg_error detail = {};
	size_t copied = 0;
	pg_status pg = pg_writer_write(transfer->writer, bytes, *length,
		&copied, &detail);
	return pg == PG_OK ? PUBLISHER_OK :
		piggle_error(pg, &detail, "Write archive entry", error);
}

static publisher_status validate_archive_edit(archive_edit_views *views,
	size_t completed, publisher_error *error)
{
	publisher_status status = validate_view(&views->edit, error);
	if (status == PUBLISHER_OK && views->validate)
		status = views->validate(views->validate_state, completed,
			error);
	return status;
}

static publisher_status write_staged_entry(archive_edit_views *views,
	pg_file *file, const pl_archive_file *expected, size_t completed,
	publisher_error *error)
{
	auto *edit = &views->edit;
	const publisher_file_info *info = expected->info;
	pg_file_info entry = {};
	pg_error detail = {};
	pg_status pg = pg_file_inspect(file, &entry, &detail);
	publisher_status status = pg == PG_OK ?
		check_entry(&entry, info, error) :
		piggle_error(pg, &detail, "Inspect staged entry", error);
	if (status == PUBLISHER_OK)
		status = validate_view(edit, error);
	archive_transfer transfer = {};
	if (status == PUBLISHER_OK) {
		pg = pg_reader_open(file, PG_READ_STORED_UNCHECKED,
			&transfer.reader, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Read staged archive entry", error);
	}
	if (status == PUBLISHER_OK) {
		pg_stored_write_options options =
			stored_options(info, entry.cached_header);
		pg = pg_writer_open_source_stored(edit->source, info->name,
			&options, &transfer.writer, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Open stored archive entry", error);
	}
	/* Piggle keeps the entry private until the verified finish. */
	if (status == PUBLISHER_OK)
		status = px_verify_payload_reader(copy_archive_payload,
			&transfer, info, views->progress, views->state,
			error);
	pg = pg_reader_close(&transfer.reader, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close staged entry reader",
			error);
	if (status == PUBLISHER_OK)
		status = validate_archive_edit(views, completed, error);
	if (status == PUBLISHER_OK) {
		pg = pg_writer_finish(transfer.writer, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Commit archive entry", error);
	}
	pg = pg_writer_close(&transfer.writer, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close archive entry",
			error);
	return status;
}

static publisher_status close_edit_file(pg_file **file,
	publisher_status status, publisher_error *error)
{
	pg_error detail = {};
	pg_status pg = pg_file_close(file, &detail);
	return (status == PUBLISHER_OK && pg != PG_OK) ?
		piggle_error(pg, &detail, "Close archive entry", error) : status;
}

static publisher_status remove_entry(archive_edit_views *views,
	const char *name, size_t completed, publisher_error *error)
{
	pg_file *file = NULL;
	pg_error detail = {};
	pg_status pg = pg_source_find(views->edit.source, name, &file,
		&detail);
	if (pg == PG_NOT_FOUND)
		return px_fail(error, PUBLISHER_CONFLICT,
			"An archive entry disappeared before removal");
	if (pg != PG_OK)
		return piggle_error(pg, &detail, "Find removal entry", error);
	publisher_status status = validate_archive_edit(views, completed,
		error);
	if (status == PUBLISHER_OK) {
		pg = pg_file_delete(file, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail, "Remove archive entry",
				error);
	}
	return close_edit_file(&file, status, error);
}

static publisher_status apply_write(archive_edit_views *views,
	const pl_archive_write *write, size_t completed, publisher_error *error)
{
	const char *name = write->file->info->name;
	pg_file *file = NULL;
	pg_error detail = {};
	pg_status pg = pg_source_find(views->edit.source, name, &file,
		&detail);
	if (pg != PG_OK && pg != PG_NOT_FOUND)
		return piggle_error(pg, &detail, "Check archive entry", error);
	publisher_status status = PUBLISHER_OK;
	if ((pg == PG_OK) != write->replace)
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Archive membership changed before applying write");
	status = close_edit_file(&file, status, error);
	if (status == PUBLISHER_OK)
		status = validate_view(&views->stage, error);
	if (status != PUBLISHER_OK)
		return status;
	pg = pg_source_find(views->stage.source, name, &file, &detail);
	if (pg != PG_OK)
		return piggle_error(pg, &detail, "Find staged archive entry",
			error);
	status = write_staged_entry(views, file, write->file, completed, error);
	return close_edit_file(&file, status, error);
}

static publisher_status apply_edits(archive_edit_views *views,
	const pl_archive_edits *edits, publisher_error *error)
{
	publisher_status status = validate_archive_edit(views, 0, error);
	if (status == PUBLISHER_OK && edits->write_count) {
		status = validate_view(&views->stage, error);
		if (status != PUBLISHER_OK)
			return status;
		pg_error detail = {};
		const char *directory = pl_fs_path(views->stage.parent);
		pg_status pg = pg_source_set_staging_directory(
			views->edit.source, directory, &detail);
		if (pg != PG_OK)
			return piggle_error(pg, &detail,
				"Set archive edit staging directory", error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < edits->removal_count;
		++i) {
		const char *name = edits->removals[i];
		status = px_progress(views->progress, views->state,
			"archive-remove", name, i, edits->removal_count, error);
		if (status == PUBLISHER_OK)
			status = remove_entry(views, name, i, error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < edits->write_count;
		++i) {
		const auto *write = &edits->writes[i];
		status = px_progress(views->progress, views->state,
			write->replace ? "replace" : "add", write->file->info->name,
			i, edits->write_count, error);
		if (status == PUBLISHER_OK)
			status = apply_write(views, write, edits->removal_count + i,
				error);
	}
	return status;
}

publisher_status pl_archive_apply_edits(pl_fs *fs, const char *path,
	pl_fs *staging, const char *staged, const pl_archive_edits *edits,
	pl_archive_validate_fn validate, void *validate_state,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	px_clear(error);
	if (!fs || !path || !edits ||
		(edits->write_count && (!staging || !staged || !edits->writes)) ||
		(edits->removal_count && !edits->removals) ||
		(!edits->write_count && !edits->removal_count))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid in-place archive edit input");
	for (size_t i = 0; i < edits->write_count; ++i) {
		publisher_status status = check_info(edits->writes[i].file->info,
			error);
		if (status != PUBLISHER_OK)
			return status;
	}
	archive_edit_views views = {{}, {}, validate, validate_state,
		progress, state};
	publisher_status status = PUBLISHER_OK;
	if (edits->write_count) {
		status = open_view(staging, staged, &views.stage, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	status = open_view_mode(fs, path, PG_WRITE, false, NULL,
		&views.edit, error);
	if (status == PUBLISHER_OK) {
		status = apply_edits(&views, edits, error);
		status = close_view(&views.edit, status, error);
	}
	return edits->write_count ? close_view(&views.stage, status, error) :
		status;
}

static publisher_status close_stage(pl_archive_stage **stage,
	publisher_status status, publisher_error *error)
{
	pl_archive_stage *value = *stage;
	pg_error detail = {};
	pg_status pg = pg_archive_builder_close(&value->builder, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close archive builder",
			error);
	status = close_view(&value->view, status, error);
	free(value);
	*stage = NULL;
	return status;
}

publisher_status pl_archive_stage_begin(pl_fs *fs, const char *path,
	size_t count, pl_archive_stage **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!fs || !path || !*path || !out)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid archive construction input");
	pl_archive_stage *stage = (pl_archive_stage *)calloc(1, sizeof(*stage));
	if (!stage)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate archive stage");

	archive_view *view = &stage->view;
	view->root = fs;
	stage->count = count;
	publisher_status status = pl_fs_pin(fs, path, 1, &view->parent,
		&view->path, error);
	if (status == PUBLISHER_OK)
		status = validate_view(view, error);
	pg_error detail = {};
	pg_status pg = PG_OK;
	if (status == PUBLISHER_OK)
		pg = pg_context_open(&view->context, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Open builder context",
			error);
	if (status == PUBLISHER_OK) {
		pg_archive_build_options options = {
			{PG_HOGG10, 0, PG_CHECKSUM_LOGICAL}, NULL, count};
		pg = pg_archive_builder_create_config(view->context, view->path,
			&options, &stage->builder, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Create HOGG archive", error);
	}
	if (status != PUBLISHER_OK)
		return close_stage(&stage, status, error);
	*out = stage;
	return PUBLISHER_OK;
}

publisher_status pl_archive_stage_append(pl_archive_stage *stage,
	const pl_archive_file *file, pl_payload_fn acquire, void *acquire_state,
	publisher_progress_fn progress, void *state, publisher_error *error,
	bool announce)
{
	px_clear(error);
	if (!stage || !file || !acquire || stage->appended == stage->count)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid archive entry append");
	publisher_status status = check_info(file->info, error);
	if (status == PUBLISHER_OK && announce)
		status = px_progress(progress, state, "pack", file->info->name,
			stage->appended, stage->count, error);
	if (status == PUBLISHER_OK)
		status = stage_entry(stage->builder, file, acquire,
			acquire_state, progress, state, error);
	if (status == PUBLISHER_OK)
		++stage->appended;
	return status;
}

publisher_status pl_archive_stage_finish(pl_archive_stage **stage,
	publisher_error *error)
{
	px_clear(error);
	if (!stage || !*stage)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing archive stage");
	pl_archive_stage *value = *stage;
	publisher_status status = value->appended == value->count
		? validate_view(&value->view, error)
		: px_fail(error, PUBLISHER_INVALID, "Incomplete archive stage");
	if (status == PUBLISHER_OK) {
		pg_error detail = {};
		pg_status pg = pg_archive_builder_finish(value->builder,
			&detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Publish staged HOGG archive", error);
	}
	return close_stage(stage, status, error);
}

void pl_archive_stage_abort(pl_archive_stage **stage)
{
	if (stage && *stage)
		close_stage(stage, PUBLISHER_CANCELLED, NULL);
}

publisher_status pl_archive_build(pl_fs *fs, const char *path,
	const pl_archive_file *files, size_t count,
	pl_payload_fn acquire, void *acquire_state,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	px_clear(error);
	if (!fs || !path || (count && (!files || !acquire)))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid archive construction input");
	for (size_t i = 0; i < count; ++i) {
		publisher_status status = check_info(files[i].info, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	pl_archive_stage *stage = NULL;
	publisher_status status = pl_archive_stage_begin(fs, path, count,
		&stage, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i)
		status = pl_archive_stage_append(stage, files + i, acquire,
			acquire_state, progress, state, error);
	if (status == PUBLISHER_OK)
		return pl_archive_stage_finish(&stage, error);
	pl_archive_stage_abort(&stage);
	return status;
}

#ifdef PL_PIGGLE_SESSION
struct pl_archive_session {
	archive_view view;
	pg_hogg_batch *batch;
	uint64_t partial;
	uint64_t uncheckpointed;
	uint64_t checkpoint_interval;
	bool verified_input;
	void (*observe_write)(void *, bool);
	void *observer;
#ifdef _WIN32
	SRWLOCK mutex;
#else
	pthread_mutex_t mutex;
	bool mutex_initialized;
#endif
};

struct pl_archive_reader {
	pl_archive_session *session;
	pl_archive_source *stored_source;
	pg_file *file;
	pg_reader *reader;
	uint32_t slot;
	uint64_t offset;
	uint64_t remaining;
	bool pigg;
};

static void session_lock(pl_archive_session *session)
{
#ifdef _WIN32
	AcquireSRWLockExclusive(&session->mutex);
#else
	pthread_mutex_lock(&session->mutex);
#endif
}

static void session_unlock(pl_archive_session *session)
{
#ifdef _WIN32
	ReleaseSRWLockExclusive(&session->mutex);
#else
	pthread_mutex_unlock(&session->mutex);
#endif
}

publisher_status pl_archive_source_list(pl_archive_source *source,
	publisher_status (*visit)(const char *name, uint64_t size,
		uint64_t compressed_size, void *state, publisher_error *error),
	void *state, publisher_error *error)
{
	pg_cursor *cursor = NULL;
	pg_error detail = {};
	pg_status pg = pg_source_files(source->view.source, NULL, &cursor,
		&detail);
	publisher_status status = pg == PG_OK ? PUBLISHER_OK :
		piggle_error(pg, &detail, "List legacy archive", error);
	while (status == PUBLISHER_OK) {
		pg_file *file = NULL;
		pg = pg_cursor_next(cursor, &file, &detail);
		if (pg == PG_END)
			break;
		pg_file_info entry = {};
		if (pg == PG_OK)
			pg = pg_file_inspect(file, &entry, &detail);
		if (pg == PG_OK) {
			uint64_t compressed = entry.encoding == PG_ZLIB ?
				entry.stored_size : 0;
			status = visit(entry.canonical_name, entry.logical_size,
				compressed, state, error);
		} else {
			status = piggle_error(pg, &detail,
				"List legacy archive", error);
		}
		status = close_edit_file(&file, status, error);
	}
	pg = pg_cursor_close(&cursor, &detail);
	return status == PUBLISHER_OK && pg != PG_OK ?
		piggle_error(pg, &detail, "Close legacy archive list", error) :
		status;
}

static publisher_status inspect_source(pl_archive_source *source,
	const publisher_file_info *info, pg_file **file, pg_file_info *entry,
	publisher_error *error)
{
	publisher_status status = check_info(info, error);
	if (status == PUBLISHER_OK)
		status = find_source(source, info, file, error);
	if (status != PUBLISHER_OK)
		return status;
	pg_error detail = {};
	pg_status pg = pg_file_inspect(*file, entry, &detail);
	if (pg != PG_OK)
		return piggle_error(pg, &detail, "Inspect archive source",
			error);
	if (!source->pigg)
		return check_entry(entry, info, error);
	if (entry->logical_size != info->size ||
	    (info->encoding == PUBLISHER_ZLIB &&
	     (entry->encoding != PG_ZLIB ||
	      entry->stored_size != info->stored_size)))
		return PUBLISHER_NOT_FOUND;
	/* PIGG's full MD5 is a cheap candidate filter. The staged bytes must
	 * still match the release's SHA256 before we accept the entry. */
	const unsigned char zero[16] = {};
	if (entry->digest_kind == PG_DIGEST_MD5 &&
	    memcmp(entry->digest, zero, sizeof(zero))) {
		for (size_t i = 0; i < sizeof(zero); ++i) {
			unsigned expected = hex_byte(info->logical_md5 + i * 2);
			if (entry->digest[i] != expected)
				return PUBLISHER_NOT_FOUND;
		}
	}
	return PUBLISHER_OK;
}

static bool use_pigg_span(pl_archive_reader *reader,
	pl_archive_source *source, const publisher_file_info *info,
	uint32_t slot, uint64_t start)
{
	if (slot >= source->pigg_count || start > info->stored_size)
		return false;
	const auto *row = source->pigg_rows + (size_t)slot * 48;
	uint32_t compressed = pl_hogg_le32(row + 44);
	uint64_t offset = pl_hogg_le32(row + 16);
	uint64_t payload_start = 40 + (uint64_t)source->pigg_count * 48;
	bool encoding_matches = info->encoding == PUBLISHER_ZLIB ?
		compressed && compressed == info->stored_size : !compressed;
	if (pl_hogg_le32(row) != 0x3456 || !encoding_matches ||
	    pl_hogg_le32(row + 8) != info->size ||
	    offset < payload_start || offset > source->pigg_size ||
	    info->stored_size > source->pigg_size - offset)
		return false;
	reader->stored_source = source;
	reader->offset = offset + start;
	reader->remaining = info->stored_size - start;
	return true;
}

static publisher_status verify_pigg_stored(pl_archive_source *source,
	pg_file *file, uint32_t slot,
	const publisher_file_info *info, publisher_error *error)
{
	pl_archive_reader reader = {};
	reader.pigg = true;
	pg_error detail = {};
	pg_status pg = use_pigg_span(&reader, source, info, slot, 0) ? PG_OK :
		pg_reader_open(file, PG_READ_STORED_UNCHECKED,
			&reader.reader, &detail);
	if (pg != PG_OK)
		return piggle_error(pg, &detail, "Read legacy archive", error);
	bool prefix_ready = false;
	auto status = px_verify_stored_zlib_reader(pl_archive_reader_read,
		&reader, info, NULL, NULL, error, NULL, &prefix_ready);
	pg = pg_reader_close(&reader.reader, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail,
			"Close legacy archive reader", error);
	return status;
}

publisher_status pl_archive_source_locate(pl_archive_source *source,
	const publisher_file_info *info, uint32_t *slot,
	unsigned char **header, publisher_error *error)
{
	*slot = UINT32_MAX;
	if (header)
		*header = NULL;
	pg_file *file = NULL;
	pg_file_info entry = {};
	publisher_status status = inspect_source(source, info, &file, &entry,
		error);
	if (status == PUBLISHER_OK && entry.archive_record >= UINT32_MAX)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid source archive slot");
	/* Legacy zlib streams can have equal lengths and different bytes.
	 * Reject small mismatches before they fragment packed downloads. */
	if (status == PUBLISHER_OK && source->pigg &&
	    info->encoding == PUBLISHER_ZLIB &&
	    info->stored_size <= archive_chunk)
		status = verify_pigg_stored(source, file,
			(uint32_t)entry.archive_record, info, error);
	unsigned char *copy = NULL;
	bool matching = entry.cached_header_size &&
		entry.cached_header_size == info->header_size;
	if (status == PUBLISHER_OK && header && source->pigg && matching) {
		char hash[65];
		status = px_hash(entry.cached_header, entry.cached_header_size,
			hash, error);
		matching = status == PUBLISHER_OK &&
			!strcmp(hash, info->header_sha256);
	}
	if (status == PUBLISHER_OK && header && matching) {
		copy = (unsigned char *)malloc(entry.cached_header_size);
		if (copy)
			memcpy(copy, entry.cached_header,
				entry.cached_header_size);
		else
			status = px_fail(error, PUBLISHER_MEMORY,
				"Cannot copy source archive header");
	}
	status = close_edit_file(&file, status, error);
	if (status != PUBLISHER_OK)
		free(copy);
	else {
		*slot = (uint32_t)entry.archive_record;
		if (header)
			*header = copy;
	}
	return status;
}

publisher_status pl_archive_reader_close(pl_archive_reader **out,
	publisher_error *error)
{
	auto *reader = *out;
	if (!reader)
		return PUBLISHER_OK;
	*out = NULL;
	pg_error detail = {};
	pg_status pg = pg_reader_close(&reader->reader, &detail);
	publisher_status status = pg == PG_OK ? PUBLISHER_OK :
		piggle_error(pg, &detail, "Close archive reader", error);
	status = close_edit_file(&reader->file, status, error);
	free(reader);
	return status;
}

publisher_status pl_archive_source_reader_open(pl_archive_source *source,
	const publisher_file_info *info, uint64_t start,
	pl_archive_reader **out, publisher_error *error, uint32_t slot)
{
	*out = NULL;
	pl_archive_reader *reader = (pl_archive_reader *)calloc(1,
		sizeof(*reader));
	if (!reader)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate archive reader");
	pg_file_info entry = {};
	reader->pigg = source->pigg;
	if (source->pigg && use_pigg_span(reader, source, info, slot, start)) {
		*out = reader;
		return PUBLISHER_OK;
	}
	publisher_status status = inspect_source(source, info, &reader->file,
		&entry, error);
	pg_error detail = {};
	if (status == PUBLISHER_OK) {
		bool decode = source->pigg && info->encoding == PUBLISHER_RAW &&
			entry.encoding == PG_ZLIB;
		uint32_t mode = decode ? PG_READ_LOGICAL_PAYLOAD :
			PG_READ_STORED_UNCHECKED;
		pg_status pg = pg_reader_open(reader->file,
			mode, &reader->reader, &detail);
		if (pg == PG_OK && start)
			pg = pg_reader_seek(reader->reader, start, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Open archive reader", error);
	}
	if (status == PUBLISHER_OK)
		*out = reader;
	else {
		pl_archive_reader_close(&reader, NULL);
		if (source->pigg && status != PUBLISHER_MEMORY)
			status = px_fail(error, PUBLISHER_NOT_FOUND,
				"Cannot open the legacy PIGG entry");
	}
	return status;
}

publisher_status pl_archive_session_original_reader(pl_archive_session *session,
	uint32_t slot, uint64_t start, pl_archive_reader **out,
	publisher_error *error)
{
	*out = NULL;
	publisher_status status = validate_view(&session->view, error);
	if (status != PUBLISHER_OK)
		return status;
	pl_archive_reader *reader = (pl_archive_reader *)calloc(1,
		sizeof(*reader));
	if (!reader)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate original archive reader");
	reader->session = session;
	reader->slot = slot;
	reader->offset = start;
	*out = reader;
	return PUBLISHER_OK;
}

publisher_status pl_archive_reader_read(void *opaque, unsigned char *data,
	size_t capacity, size_t *bytes, publisher_error *error)
{
	auto *reader = (pl_archive_reader *)opaque;
	auto *session = reader->session;
	if (reader->stored_source) {
		auto *source = reader->stored_source;
		size_t size = reader->remaining < capacity ?
			(size_t)reader->remaining : capacity;
		*bytes = 0;
		if (!size)
			return PUBLISHER_OK;
		FILE *file = source->view.guard;
		source_lock(source);
		if (pl_hogg_seek(file, reader->offset, NULL) == PUBLISHER_OK)
			*bytes = fread(data, 1, size, file);
		source_unlock(source);
		if (*bytes != size)
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Cannot read the legacy PIGG payload");
		reader->offset += size;
		reader->remaining -= size;
		return PUBLISHER_OK;
	}
	pg_error detail = {};
	pg_status pg;
	if (session) {
		session_lock(session);
		pg = pg_hogg_batch_read_original(session->batch, reader->slot,
			reader->offset, data, capacity, bytes, &detail);
		session_unlock(session);
		reader->offset += *bytes;
	} else {
		pg = pg_reader_read(reader->reader, data, capacity, bytes,
			&detail);
	}
	if (pg == PG_OK || pg == PG_END)
		return PUBLISHER_OK;
	if (reader->pigg && pg != PG_NOMEM)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Cannot finish reading the legacy PIGG entry");
	return piggle_error(pg, &detail, "Read stored archive source", error);
}

publisher_status pl_archive_session_seed(pl_fs *fs, const char *path,
	size_t count, publisher_error *error)
{
	size_t spare = count / 8 + 32;
	if (count > SIZE_MAX - spare)
		return px_fail(error, PUBLISHER_CAPACITY,
			"HOGG table capacity overflow");
	pl_archive_stage *stage = NULL;
	publisher_status status = pl_archive_stage_begin(fs, path,
		count + spare, &stage, error);
	if (status == PUBLISHER_OK) {
		stage->count = 0;
		status = pl_archive_stage_finish(&stage, error);
	}
	return status;
}

static publisher_status open_session_control_view(pl_fs *fs,
	const char *path, archive_view *view, publisher_error *error)
{
	view->root = fs;
	publisher_status status = pl_fs_pin(fs, path, 0, &view->parent,
		&view->path, error);
	if (status == PUBLISHER_OK)
		status = validate_view(view, error);
	pg_error detail = {};
	if (status == PUBLISHER_OK) {
		pg_status pg = pg_context_open(&view->context, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail, "Open HOGG context",
				error);
	}
	return status;
}

static publisher_status close_session(pl_archive_session **session,
	publisher_status status, publisher_error *error)
{
	auto *value = *session;
	if (!value)
		return status;
	*session = NULL;
	pg_error detail = {};
	if (value->batch) {
		session_lock(value);
		pg_status pg = pg_hogg_batch_close(&value->batch, &detail);
		session_unlock(value);
		if (status == PUBLISHER_OK && pg != PG_OK)
			status = piggle_error(pg, &detail, "Close HOGG update",
				error);
	}
	status = close_view(&value->view, status, error);
#ifndef _WIN32
	if (value->mutex_initialized)
		pthread_mutex_destroy(&value->mutex);
#endif
	free(value);
	return status;
}

publisher_status pl_archive_session_open(pl_fs *fs, const char *path,
	const uint8_t id[16], const pl_archive_edits *edits,
	const pl_archive_write *writes, size_t count,
	pl_archive_session **out, size_t *completed, uint64_t *partial,
	publisher_error *error, bool retain)
{
	*out = NULL;
	*completed = 0;
	*partial = 0;
	const size_t removals = edits ? edits->removal_count : 0;
	const size_t limit = SIZE_MAX / sizeof(pg_hogg_named_edit);
	if (removals > limit || count > limit - removals ||
		count > SIZE_MAX / sizeof(pg_stored_write_options))
		return px_fail(error, PUBLISHER_CAPACITY,
			"Too many HOGG edits");
	auto *session = (pl_archive_session *)calloc(1,
		sizeof(pl_archive_session));
	auto *changes = (pg_hogg_named_edit *)calloc(count + removals,
		sizeof(pg_hogg_named_edit));
	auto *entries = (pg_stored_write_options *)calloc(count,
		sizeof(pg_stored_write_options));
	if (!session || !changes || (count && !entries)) {
		free(session);
		free(changes);
		free(entries);
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate HOGG edit plan");
	}
	/* Private seed archives can amortize the durable journal writes
	 * over more data. Keep the tighter bound for live archive edits. */
	session->checkpoint_interval = (edits ? 64 : 256) * UINT64_C(1048576);
	pg_hogg_transaction_id identity = {};
	memcpy(identity.bytes, id, sizeof(identity.bytes));
	publisher_status status = PUBLISHER_OK;
#ifdef _WIN32
	InitializeSRWLock(&session->mutex);
#else
	session->mutex_initialized = !pthread_mutex_init(&session->mutex, NULL);
	if (!session->mutex_initialized)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot initialize archive session lock");
#endif
	auto *view = &session->view;
	if (status == PUBLISHER_OK)
		status = open_session_control_view(fs, path, view, error);
	for (size_t i = 0; i < removals; ++i)
		changes[i] = {PG_HOGG_REMOVE, edits->removals[i], NULL};
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const auto *info = writes[i].file->info;
		status = check_info(info, error);
		if (status != PUBLISHER_OK)
			break;
		entries[i] = stored_options(info, NULL);
		uint32_t action = writes[i].replace ?
			PG_HOGG_REPLACE : PG_HOGG_ADD;
		changes[removals + i] = {action, info->name, &entries[i]};
	}
	pg_error detail = {};
	pg_hogg_batch_progress resume = {};
	if (status == PUBLISHER_OK)
		status = validate_view(view, error);
	if (status == PUBLISHER_OK) {
		auto open = pg_hogg_batch_open_named_session;
#ifdef PL_PIGGLE_RETENTION
		if (retain)
			open = pg_hogg_batch_open_view_session;
#else
		(void)retain;
#endif
		pg_status pg = open(view->context,
			view->path, PG_CHECKSUM_LOGICAL, changes,
			count + removals, &identity, &session->batch,
			&resume, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail, "Open HOGG update",
				error);
	}
	free(changes);
	free(entries);
	if (status != PUBLISHER_OK)
		return close_session(&session, status, error);
	*completed = resume.completed;
	*partial = session->partial = resume.partial_bytes;
	*out = session;
	return PUBLISHER_OK;
}

#ifdef PL_PIGGLE_RETENTION
struct prepared_reader {
	pg_hogg_scan *scan;
	uint32_t slot;
	uint64_t offset;
	uint64_t size;
};

static publisher_status read_prepared(void *opaque, unsigned char *buffer,
	size_t capacity, size_t *size, publisher_error *error)
{
	auto *reader = (prepared_reader *)opaque;
	/* The scan already validated the stored extent. */
	if (reader->offset == reader->size) {
		*size = 0;
		return PUBLISHER_OK;
	}
	pg_error detail = {};
	auto pg = pg_hogg_scan_read_stored(reader->scan, PG_HOGG_REDO,
		reader->slot, reader->offset, buffer, capacity, size, &detail);
	if (pg != PG_OK && pg != PG_END)
		return piggle_error(pg, &detail, "Read retained asset", error);
	reader->offset += *size;
	return PUBLISHER_OK;
}

static int find_candidate(const void *name, const void *ptr)
{
	const auto *file = *(const pl_archive_file *const *)ptr;
	return strcmp((const char *)name, file->info->name);
}

static publisher_status verify_prepared_entries(pg_hogg_scan *scan,
	pl_archive_file *files, size_t count, publisher_progress_fn progress,
	void *state, publisher_error *error, bool reuse_payloads)
{
	auto **sorted = (pl_archive_file **)calloc(count,
		sizeof(pl_archive_file *));
	auto *seen = (bool *)calloc(count, sizeof(bool));
	publisher_status status = PUBLISHER_OK;
	if (count && (!sorted || !seen))
		status = px_fail(error, PUBLISHER_MEMORY,
			"Allocate retained verification index");
	if (status == PUBLISHER_OK && count) {
		for (size_t i = 0; i < count; ++i)
			sorted[i] = files + i;
		qsort(sorted, count, sizeof(*sorted), entry_compare);
	}
	size_t checked = 0;
	while (status == PUBLISHER_OK) {
		pg_hogg_candidate row = {};
		pg_error detail = {};
		auto pg = pg_hogg_scan_next(scan, &row, &detail);
		if (pg == PG_END)
			break;
		if (pg != PG_OK) {
			status = piggle_error(pg, &detail,
				"Inspect retained archive", error);
			break;
		}
		const auto &record = row.record;
		auto **found = count && row.name_status == PG_OK ?
			(pl_archive_file **)bsearch(record.name, sorted, count,
				sizeof(*sorted), find_candidate) : NULL;
		if (!found || seen[found - sorted] || !record.has_ea ||
		    row.payload_status != PG_OK ||
		    (row.header_status != PG_OK &&
		     row.header_status != PG_NOT_FOUND)) {
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid entry in retained archive");
			break;
		}
		seen[found - sorted] = true;
		++checked;
		uint32_t unpacked = pl_hogg_le32(record.ea + 8);
		pg_file_info entry = {};
		entry.original_name = entry.canonical_name = record.name;
		entry.stored_size = pl_hogg_le32(record.file + 8);
		entry.logical_size = unpacked ? unpacked : entry.stored_size;
		entry.encoding = unpacked ? PG_ZLIB : PG_LOGICAL;
		entry.checksum_domain = PG_CHECKSUM_LOGICAL;
		entry.digest_kind = PG_DIGEST_MD5_32;
		memcpy(entry.digest, record.file + 16, 4);
		entry.cached_header = record.cached_header;
		entry.cached_header_size = record.cached_header_size;
		status = check_entry(&entry, (*found)->info, error);
		if (status != PUBLISHER_OK || reuse_payloads ||
		    (*found)->payload_verified)
			continue;
		prepared_reader reader = {scan, row.slot, 0, entry.stored_size};
		status = px_verify_payload_reader(read_prepared, &reader,
			(*found)->info, progress, state, error);
	}
	if (status == PUBLISHER_OK && checked != count)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Entries missing from retained archive");
	free(seen);
	free(sorted);
	return status;
}

publisher_status pl_archive_verify_prepared(pl_fs *fs, const char *path,
	const uint8_t id[16], pl_archive_file *files, size_t count,
	publisher_progress_fn progress, void *state, bool *retained,
	publisher_error *error, bool reuse_payloads)
{
	*retained = false;
	archive_view view = {};
	auto status = open_session_control_view(fs, path, &view, error);
	pg_hogg_scan *scan = NULL;
	pg_error detail = {};
	if (status == PUBLISHER_OK) {
		pg_hogg_transaction_id txn = {};
		memcpy(txn.bytes, id, sizeof(txn.bytes));
		auto pg = pg_hogg_scan_open_prepared(view.context, view.path,
			PG_CHECKSUM_LOGICAL, &txn, &scan, &detail);
		if (pg == PG_OK)
			*retained = true;
		else if (pg != PG_UNSUPPORTED)
			status = piggle_error(pg, &detail,
				"Open prepared archive", error);
	}
	if (*retained)
		status = verify_prepared_entries(scan, files, count, progress,
			state, error, reuse_payloads);
	auto pg = pg_hogg_scan_close(&scan, &detail);
	if (pg != PG_OK && status == PUBLISHER_OK)
		status = piggle_error(pg, &detail, "Close prepared archive",
			error);
	return close_view(&view, status, error);
}

/* A restored archive need not match either release. Check the active
	* physical payloads under Piggle's lease before retiring old metadata.
	* The ordinary installation plan still verifies every target version.
	*/
publisher_status pl_archive_check_replacement(pl_fs *fs, const char *path,
	publisher_error *error)
{
	archive_view view = {};
	auto status = open_session_control_view(fs, path, &view, error);
	if (status == PUBLISHER_OK) {
		pg_hogg_report report = {};
		pg_error detail = {};
		auto pg = pg_hogg_check(view.context, view.path,
			PG_CHECKSUM_LOGICAL, NULL, NULL, &report, &detail);
		if (pg == PG_UNSUPPORTED)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Restored file is not a HOGG10 archive");
		else if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Check restored HOGG", error);
		else if (report.redo_status != PG_NOT_FOUND)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Restored HOGG has a pending journal");
		else if (report.current_status != PG_OK || report.damaged ||
			 report.unverified || report.unnamed ||
			 report.missing_headers)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Restored HOGG failed verification");
	}
	return close_view(&view, status, error);
}

publisher_status pl_archive_view(pl_fs *fs, const char *path, pl_fs *cache,
	const char *name, pl_view_action action, const uint8_t *id,
	bool *available, publisher_error *error)
{
	*available = false;
	archive_view view = {};
	pl_fs *parent = NULL;
	char *native = NULL;
	auto status = open_session_control_view(fs, path, &view, error);
	if (status == PUBLISHER_OK && name)
		status = pl_fs_pin(cache, name, 0, &parent, &native, error);
	if (status == PUBLISHER_OK) {
		pg_error detail = {};
		pg_status pg;
		if (action == PL_VIEW_SAVE)
			pg = pg_hogg_view_save(view.context, view.path, native,
				&detail);
		else if (action == PL_VIEW_PREPARE) {
			pg_hogg_transaction_id txn = {};
			memcpy(txn.bytes, id, sizeof(txn.bytes));
			pg = pg_hogg_view_prepare(view.context, view.path,
				native, &txn, &detail);
		} else
			pg = pg_hogg_views_forget(view.context, view.path,
				&detail);
		if (pg == PG_OK)
			*available = true;
		else if (action == PL_VIEW_FORGET || (pg != PG_STALE &&
			 pg != PG_NOT_FOUND && pg != PG_UNSUPPORTED &&
			 pg != PG_CORRUPT && pg != PG_CHECKSUM))
			status = piggle_error(pg, &detail,
				"Access retained HOGG view", error);
	}
	free(native);
	pl_fs_close(&parent);
	return close_view(&view, status, error);
}
#endif

void pl_archive_session_watch_writes(pl_archive_session *session,
	void (*observe)(void *state, bool after), void *state)
{
	session->observe_write = observe;
	session->observer = state;
}

publisher_status pl_archive_session_measure(pl_archive_session *session,
	uint64_t *growth, uint64_t *relocated, uint64_t *metadata,
	publisher_error *error)
{
	pg_hogg_batch_usage usage = {};
	pg_error detail = {};
	session_lock(session);
	pg_status pg = pg_hogg_batch_measure(session->batch, &usage, &detail);
	session_unlock(session);
	*growth = usage.archive_growth;
	*relocated = usage.relocated_bytes;
	*metadata = usage.metadata_bytes;
	return pg == PG_OK ? PUBLISHER_OK :
		piggle_error(pg, &detail, "Measure HOGG update", error);
}

struct session_transfer {
	pl_archive_session *session;
	size_t payload_index;
	px_payload_read_fn read;
	void *reader;
	pg_writer *writer;
	uint64_t replayed;
};

publisher_status pl_archive_session_checkpoint(pl_archive_session *session,
	publisher_error *error)
{
	/* Checkpoints open sibling files by name. Payload writes between
	 * checkpoints use the archive handle already held by the batch. */
	auto status = validate_view(&session->view, error);
	if (status != PUBLISHER_OK)
		return status;
	pg_error detail = {};
	session_lock(session);
	pg_status pg = pg_hogg_batch_checkpoint(session->batch, &detail);
	session_unlock(session);
	if (pg != PG_OK)
		return piggle_error(pg, &detail, "Checkpoint HOGG update",
			error);
	session->uncheckpointed = 0;
	return PUBLISHER_OK;
}

static publisher_status read_session_transfer(void *opaque,
	unsigned char *bytes, size_t capacity, size_t *length,
	publisher_error *error)
{
	auto *transfer = (session_transfer *)opaque;
	auto *session = transfer->session;
	pg_error detail = {};
	if (transfer->replayed < session->partial) {
		uint64_t remaining = session->partial - transfer->replayed;
		if (capacity > remaining)
			capacity = (size_t)remaining;
		session_lock(session);
		pg_status pg = pg_hogg_batch_read_staged(session->batch,
			transfer->payload_index, transfer->replayed, bytes,
			capacity, length, &detail);
		session_unlock(session);
		if (pg != PG_OK || !*length)
			return piggle_error(pg, &detail, "Read HOGG checkpoint",
				error);
		transfer->replayed += *length;
		return PUBLISHER_OK;
	}
	publisher_status status = transfer->read(transfer->reader, bytes,
		capacity, length, error);
	if (status != PUBLISHER_OK || !*length)
		return status;
	size_t written = 0;
	session_lock(session);
	if (session->observe_write)
		session->observe_write(session->observer, false);
	pg_status pg = pg_writer_write(transfer->writer, bytes, *length,
		&written, &detail);
	if (session->observe_write)
		session->observe_write(session->observer, true);
	session_unlock(session);
	if (pg != PG_OK || written != *length)
		return piggle_error(pg, &detail, "Write HOGG update", error);
	session->uncheckpointed += written;
	if (session->uncheckpointed >= session->checkpoint_interval)
		return pl_archive_session_checkpoint(session, error);
	return PUBLISHER_OK;
}

publisher_status pl_archive_session_append(pl_archive_session *session,
	size_t payload_index, const pl_archive_file *file,
	px_payload_read_fn read, void *reader,
	unsigned char *header, bool derive_header, bool validate, bool repair,
	uint64_t *partial,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	auto *info = file->info;
	publisher_status status = validate ?
		validate_view(&session->view, error) : PUBLISHER_OK;
	pg_error detail = {};
	session_transfer transfer = {session, payload_index, read, reader,
		NULL, 0};
	if (status == PUBLISHER_OK && info->header_size && !header)
		status = px_fail(error, PUBLISHER_INVALID,
			"Missing memory for HOGG header");
	if (status == PUBLISHER_OK) {
		session_lock(session);
		pg_status pg = pg_hogg_batch_open_writer(session->batch,
			&transfer.writer, &detail);
		session_unlock(session);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Open HOGG update entry", error);
	}
	bool prefix_ready = true;
	if (status == PUBLISHER_OK && !session->verified_input) {
		auto *prefix = derive_header ? header : NULL;
		if (!repair && info->encoding == PUBLISHER_ZLIB)
			status = px_verify_stored_zlib_reader(
				read_session_transfer, &transfer, info,
				progress, state, error, prefix, &prefix_ready);
		else
			status = px_verify_payload_reader(read_session_transfer,
				&transfer, info, progress, state, error,
				prefix);
	}
	if (status == PUBLISHER_OK) {
		session->verified_input = true;
		session->partial = *partial = info->stored_size;
	}
	if (status == PUBLISHER_OK && info->header_size) {
		const size_t length = (size_t)info->header_size;
		char digest[65];
		if (derive_header && !prefix_ready)
			status = PUBLISHER_NOT_FOUND;
		else
			status = px_progress(progress, state, "hash",
				info->header_sha256, 0, length, error);
		if (status == PUBLISHER_OK)
			status = px_hash(header, length, digest, error);
		if (status == PUBLISHER_OK &&
			strcmp(digest, info->header_sha256))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"HOGG cached header SHA256 is invalid");
		if (status == PUBLISHER_INTEGRITY && derive_header) {
			px_clear(error);
			status = PUBLISHER_NOT_FOUND;
		}
		if (status == PUBLISHER_OK)
			status = px_progress(progress, state, "hash",
				info->header_sha256, length, length, error);
		if (status == PUBLISHER_OK) {
			session_lock(session);
			pg_status pg = pg_hogg_batch_set_cached_header(
				session->batch, header, length, &detail);
			session_unlock(session);
			if (pg != PG_OK)
				status = piggle_error(pg, &detail,
					"Set HOGG cached header", error);
		}
	}
	const bool restart = status == PUBLISHER_INTEGRITY && transfer.writer;
	session_lock(session);
	if (status == PUBLISHER_OK) {
		pg_status pg = pg_writer_finish(transfer.writer, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Finish HOGG update entry", error);
	}
	pg_status pg = pg_writer_close(&transfer.writer, &detail);
	if (status == PUBLISHER_OK && pg != PG_OK)
		status = piggle_error(pg, &detail, "Close HOGG update entry",
			error);
	if (restart && pg == PG_OK) {
		publisher_error check_error{};
		const auto checked = validate_view(&session->view,
			&check_error);
		if (checked == PUBLISHER_OK)
			pg_hogg_batch_restart_entry(session->batch, NULL);
		else {
			status = checked;
			if (error)
				*error = check_error;
		}
	}
	session_unlock(session);
	if (status == PUBLISHER_OK || restart) {
		session->partial = *partial = 0;
		session->verified_input = false;
	}
	return status;
}

publisher_status pl_archive_session_prepare(pl_archive_session **session,
	publisher_error *error)
{
	auto *value = *session;
	publisher_status status = validate_view(&value->view, error);
	if (status == PUBLISHER_OK) {
		pg_error detail = {};
		session_lock(value);
		pg_status pg = pg_hogg_batch_prepare(value->batch, NULL,
			&detail);
		session_unlock(value);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Prepare HOGG update", error);
	}
	return close_session(session, status, error);
}

void pl_archive_session_close(pl_archive_session **session)
{
	close_session(session, PUBLISHER_CANCELLED, NULL);
}

typedef pg_status (PG_CALL *session_control)(pg_context *, const char *,
	const pg_hogg_transaction_id *, pg_error *);

static publisher_status archive_session_control(pl_fs *fs, const char *path,
	const uint8_t id[16], session_control control, publisher_error *error)
{
	archive_view view = {};
	publisher_status status = open_session_control_view(fs, path, &view,
		error);
	if (status == PUBLISHER_OK) {
		pg_hogg_transaction_id identity = {};
		pg_error detail = {};
		memcpy(identity.bytes, id, sizeof(identity.bytes));
		pg_status pg = control(view.context, view.path, &identity,
			&detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Recover prepared HOGG update", error);
	}
	return close_view(&view, status, error);
}

publisher_status pl_archive_session_inspect(pl_fs *fs,
	const char *path, const uint8_t id[16], bool *prepared, bool *stable,
	publisher_error *error)
{
	*prepared = false;
	*stable = false;
	archive_view view = {};
	publisher_status status = open_session_control_view(fs, path, &view,
		error);
	if (status == PUBLISHER_OK) {
		pg_hogg_transaction_id identity = {};
		pg_hogg_transaction_info info = {};
		pg_error detail = {};
		memcpy(identity.bytes, id, sizeof(identity.bytes));
		pg_status pg = pg_hogg_transaction_inspect(view.context,
			view.path, &identity, &info, &detail);
		if (pg != PG_OK)
			status = piggle_error(pg, &detail,
				"Inspect HOGG transaction", error);
		else {
			*prepared =
				info.state == PG_HOGG_TRANSACTION_PREPARED ||
				info.state == PG_HOGG_TRANSACTION_SELECTED;
			*stable = info.unchanged_since_checkpoint != 0;
		}
	}
	return close_view(&view, status, error);
}

publisher_status pl_archive_session_apply(pl_fs *fs, const char *path,
	const uint8_t id[16], publisher_error *error)
{
	return archive_session_control(fs, path, id, pg_hogg_transaction_apply,
		error);
}

publisher_status pl_archive_session_discard(pl_fs *fs, const char *path,
	const uint8_t id[16], publisher_error *error)
{
	publisher_status status = archive_session_control(fs, path, id,
		pg_hogg_transaction_discard, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	return status;
}
#endif
