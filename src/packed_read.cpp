#include "packed_read.hpp"
#include "internal.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

static const size_t catalog_limit = 128u * 1024u * 1024u;

static int compare_files(const void *a, const void *b)
{
	return strcmp(((const pack_file *)a)->id, ((const pack_file *)b)->id);
}

static int compare_versions(const void *a, const void *b)
{
	return strcmp(((const pack_version *)a)->id,
		((const pack_version *)b)->id);
}

static int compare_objects(const void *a, const void *b)
{
	return strcmp(((const pack_object *)a)->digest,
		((const pack_object *)b)->digest);
}

pack_object *px_packed_find_object(pack_repository *repo, const char *digest)
{
	pack_object key{};
	key.digest = digest;
	return repo->object_count ? (pack_object *)bsearch(&key, repo->objects,
		repo->object_count, sizeof(key), compare_objects) : NULL;
}

static const pack_version *find_version(pack_repository *repo, const char *id)
{
	pack_version key{id, NULL, 0};
	return repo->version_count ? (const pack_version *)bsearch(&key,
		repo->versions, repo->version_count, sizeof(key),
		compare_versions) : NULL;
}

bool px_packed_is_retired(const pack_repository *repo, const char *version)
{
	return repo->retired_count && bsearch(&version, repo->retired,
		repo->retired_count, sizeof(*repo->retired), px_string_compare);
}

static bool catalog_digest(yyjson_val *value, size_t size)
{
	return yyjson_get_len(value) == size &&
		px_digest_valid(yyjson_get_str(value), size);
}

static publisher_status catalog_error(publisher_error *error)
{
	return px_fail(error, PUBLISHER_INTEGRITY, "Invalid file pack catalog");
}

publisher_status px_pack_managed(const char *root, bool *out,
	publisher_error *error)
{
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing format output");
	*out = false;
	if (!root || !*root || strstr(root, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"A native file repository is required");
	char *path = px_join(root, px_managed_marker_path);
	publisher_buffer *bytes = NULL;
	publisher_status status = path ? px_read_file(path, 64, NULL, NULL,
		&bytes, error) :
		px_fail(error, PUBLISHER_MEMORY, "Cannot allocate pack catalog");
	if (status == PUBLISHER_OK) {
		if (publisher_buffer_size(bytes) !=
				sizeof(px_managed_marker) - 1 ||
			memcmp(publisher_buffer_data(bytes), px_managed_marker,
				sizeof(px_managed_marker) - 1))
			status = catalog_error(error);
		else
			*out = true;
	} else if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	publisher_buffer_free(&bytes);
	free(path);
	return status;
}

static bool parse_files(pack_repository *repo, yyjson_val *files)
{
	yyjson_obj_iter iter = yyjson_obj_iter_with(files);
	for (size_t i = 0; i < repo->file_count; ++i) {
		yyjson_val *key = yyjson_obj_iter_next(&iter);
		yyjson_val *entry = yyjson_obj_iter_get_val(key);
		yyjson_val *size = yyjson_obj_get(entry, "size");
		if (!catalog_digest(key, 64) || yyjson_obj_size(entry) != 2 ||
			!yyjson_is_uint(size) || !yyjson_get_uint(size) ||
			yyjson_get_uint(size) > INT64_MAX ||
			!yyjson_is_bool(yyjson_obj_get(entry, "base")))
			return false;
		repo->files[i] = {yyjson_get_str(key), yyjson_get_uint(size)};
	}
	if (repo->file_count > 1)
		qsort(repo->files, repo->file_count, sizeof(pack_file),
			compare_files);
	for (size_t i = 1; i < repo->file_count; ++i)
		if (!compare_files(&repo->files[i - 1], &repo->files[i]))
			return false;
	return true;
}

static bool parse_versions(pack_repository *repo, yyjson_val *versions,
	yyjson_val *retired)
{
	const size_t fingerprint_size = PUBLISHER_FINGERPRINT_TEXT_CAPACITY - 1;
	yyjson_obj_iter iter = yyjson_obj_iter_with(versions);
	for (size_t i = 0; i < repo->version_count; ++i) {
		yyjson_val *key = yyjson_obj_iter_next(&iter);
		yyjson_val *metadata = yyjson_obj_iter_get_val(key);
		if (!catalog_digest(key, fingerprint_size) ||
			!yyjson_is_str(metadata) || !yyjson_get_len(metadata) ||
			yyjson_get_len(metadata) > PX_METADATA_LIMIT)
			return false;
		repo->versions[i] = {yyjson_get_str(key),
			yyjson_get_str(metadata), yyjson_get_len(metadata)};
	}
	if (repo->version_count > 1)
		qsort(repo->versions, repo->version_count, sizeof(pack_version),
			compare_versions);
	for (size_t i = 1; i < repo->version_count; ++i)
		if (!compare_versions(&repo->versions[i - 1],
				&repo->versions[i]))
			return false;
	size_t index, count;
	yyjson_val *item;
	yyjson_arr_foreach(retired, index, count, item) {
		if (!catalog_digest(item, fingerprint_size) ||
			find_version(repo, yyjson_get_str(item)))
			return false;
		repo->retired[index] = yyjson_get_str(item);
	}
	if (repo->retired_count > 1)
		qsort(repo->retired, repo->retired_count,
			sizeof(*repo->retired), px_string_compare);
	for (size_t i = 1; i < repo->retired_count; ++i)
		if (!strcmp(repo->retired[i - 1], repo->retired[i]))
			return false;
	return true;
}

static bool parse_objects(pack_repository *repo, size_t provider,
	yyjson_val *objects)
{
	yyjson_obj_iter iter = yyjson_obj_iter_with(objects);
	for (size_t i = 0; i < repo->object_count; ++i) {
		yyjson_val *key = yyjson_obj_iter_next(&iter);
		yyjson_val *entry = yyjson_obj_iter_get_val(key);
		yyjson_val *id = yyjson_obj_get(entry, "pack");
		yyjson_val *offset = yyjson_obj_get(entry, "offset");
		yyjson_val *size = yyjson_obj_get(entry, "size");
		if (!catalog_digest(key, 64) || !catalog_digest(id, 64) ||
			yyjson_obj_size(entry) != 3 ||
			!yyjson_is_uint(offset) || !yyjson_is_uint(size) ||
			!repo->file_count)
			return false;
		pack_file target{yyjson_get_str(id), 0};
		const pack_file *pack = (const pack_file *)bsearch(&target,
			repo->files, repo->file_count, sizeof(target),
			compare_files);
		uint64_t start = yyjson_get_uint(offset);
		uint64_t length = yyjson_get_uint(size);
		if (!pack || start > pack->size || length > pack->size - start)
			return false;
		repo->objects[i] = {yyjson_get_str(key), pack, provider, start,
			length};
	}
	if (repo->object_count > 1)
		qsort(repo->objects, repo->object_count, sizeof(pack_object),
			compare_objects);
	for (size_t i = 1; i < repo->object_count; ++i)
		if (!compare_objects(&repo->objects[i - 1], &repo->objects[i]))
			return false;
	return true;
}

static publisher_status index_catalog(pack_repository *repo, size_t provider,
	yyjson_val *root, publisher_error *error)
{
	yyjson_val *files = yyjson_obj_get(root, "packs");
	yyjson_val *versions = yyjson_obj_get(root, "versions");
	yyjson_val *objects = yyjson_obj_get(root, "objects");
	yyjson_val *retired = yyjson_obj_get(root, "retired");
	if (yyjson_obj_size(root) != 5 ||
		!yyjson_equals_str(yyjson_obj_get(root, "schema"),
			"publisher.pack-catalog/1") ||
		!yyjson_is_obj(files) || !yyjson_is_obj(versions) ||
		!yyjson_is_obj(objects) || !yyjson_is_arr(retired))
		return catalog_error(error);
	repo->file_count = yyjson_obj_size(files);
	repo->version_count = yyjson_obj_size(versions);
	repo->object_count = yyjson_obj_size(objects);
	repo->retired_count = yyjson_arr_size(retired);
	if (repo->file_count)
		repo->files = (pack_file *)calloc(repo->file_count,
			sizeof(pack_file));
	if (repo->version_count)
		repo->versions = (pack_version *)calloc(repo->version_count,
			sizeof(pack_version));
	if (repo->object_count)
		repo->objects = (pack_object *)calloc(repo->object_count,
			sizeof(pack_object));
	if (repo->retired_count)
		repo->retired = (const char **)calloc(repo->retired_count,
			sizeof(*repo->retired));
	if ((repo->file_count && !repo->files) ||
		(repo->version_count && !repo->versions) ||
		(repo->object_count && !repo->objects) ||
		(repo->retired_count && !repo->retired))
		return px_fail(error, PUBLISHER_MEMORY,
			"File pack catalog allocation failed");
	return parse_files(repo, files) &&
		parse_versions(repo, versions, retired) &&
		parse_objects(repo, provider, objects) ? PUBLISHER_OK :
		catalog_error(error);
}

static publisher_status parse_catalog(pack_repository *repo, size_t provider,
	publisher_error *error)
{
	/* Parsing in place gives index strings the catalog buffer's lifetime.
	 * The full JSON value tree can be released once indexes are built. */
	publisher_buffer *catalog = repo->catalog;
	auto *data = (unsigned char *)realloc(catalog->data,
		catalog->size + YYJSON_PADDING_SIZE);
	if (!data)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate packed catalog input");
	catalog->data = data;
	memset(data + catalog->size, 0, YYJSON_PADDING_SIZE);
	yyjson_read_err detail{};
	yyjson_doc *doc = yyjson_read_opts((char *)data, catalog->size,
		YYJSON_READ_INSITU, NULL, &detail);
	if (!doc && detail.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot parse packed catalog");
	publisher_status status = index_catalog(repo, provider,
		yyjson_doc_get_root(doc), error);
	yyjson_doc_free(doc);
	return status;
}

void px_packed_drop_versions(pack_repository *repo)
{
	if (!repo->catalog)
		return;
	/* Only pack names and object digests are still needed. Each is a
	 * validated 64-character key in the bounded catalog input. */
	size_t size = (repo->file_count + repo->object_count) * 65;
	auto *names = (unsigned char *)malloc(size ? size : 1);
	if (!names)
		return;
	char *next = (char *)names;
	for (size_t i = 0; i < repo->file_count; ++i) {
		memcpy(next, repo->files[i].id, 65);
		repo->files[i].id = next;
		next += 65;
	}
	for (size_t i = 0; i < repo->object_count; ++i) {
		memcpy(next, repo->objects[i].digest, 65);
		repo->objects[i].digest = next;
		next += 65;
	}
	free(repo->versions);
	repo->versions = NULL;
	repo->version_count = 0;
	free(repo->retired);
	repo->retired = NULL;
	repo->retired_count = 0;
	free(repo->catalog->data);
	repo->catalog->data = names;
	repo->catalog->size = size;
}

void px_packed_clear(pack_repository *repo)
{
	publisher_buffer_free(&repo->catalog);
	free(repo->objects);
	free(repo->versions);
	free(repo->files);
	free(repo->retired);
	*repo = {};
}

publisher_status px_packed_load(pack_repository *repo, size_t provider,
	const char *root, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	if (repo->loaded)
		return PUBLISHER_OK;
	publisher_status status = px_read_location(root, "catalog.json",
		catalog_limit, progress, state, &repo->catalog, error);
	if (status == PUBLISHER_NOT_FOUND) {
		bool managed = false;
		px_clear(error);
		status = strstr(root, "://") ? PUBLISHER_OK :
			px_pack_managed(root, &managed, error);
		if (status == PUBLISHER_OK && managed)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Packed repository is missing its catalog");
	} else if (status == PUBLISHER_OK) {
		status = parse_catalog(repo, provider, error);
	}
	if (status == PUBLISHER_OK)
		repo->loaded = true;
	else
		px_packed_clear(repo);
	return status;
}

publisher_status px_packed_find_version(pack_repository *repo,
	const char *version, publisher_version **out, size_t *size,
	publisher_error *error)
{
	const pack_version *entry = find_version(repo, version);
	if (!entry)
		return PUBLISHER_NOT_FOUND;
	*size = entry->size;
	return publisher_version_decode(entry->metadata, *size, version, out,
		error);
}

static publisher_status fetch_packed_range(const char *root,
	const pack_file *pack, FILE *stream, unsigned char *bytes,
	uint64_t offset, uint64_t size, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	if (!size)
		return PUBLISHER_OK;
	char relative[80];
	snprintf(relative, sizeof(relative), "packs/%s.hogg", pack->id);
	publisher_status status = bytes ?
		px_fetch_range_into(root, relative, bytes, offset, (size_t)size,
			pack->size, progress, state, error) :
		px_fetch_range(root, relative, stream, offset, size, pack->size,
			progress, state, error);
	if (status == PUBLISHER_NOT_FOUND)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"File pack referenced by catalog is missing");
	return status;
}

publisher_status px_packed_fetch_range(const char *root, const pack_file *pack,
	FILE *output, uint64_t offset, uint64_t size,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	return fetch_packed_range(root, pack, output, NULL, offset, size,
		progress, state, error);
}

publisher_status px_packed_fetch_range_into(const char *root,
	const pack_file *pack, unsigned char *output, uint64_t offset,
	size_t size, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	return fetch_packed_range(root, pack, NULL, output, offset, size,
		progress, state, error);
}
