#include "internal.h"
#include "../src/internal.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>

struct index_origin {
	const char *url;
	const char *directory;
};

static publisher_status invalid_index(publisher_error *error,
	const char *message)
{
	return px_fail(error, PUBLISHER_INTEGRITY, message);
}

static publisher_status index_memory(publisher_error *error)
{
	return px_fail(error, PUBLISHER_MEMORY,
		"Launcher index allocation failed");
}

static const char *index_text(yyjson_val *value)
{
	const char *text = yyjson_get_str(value);
	return text && *text && strlen(text) == yyjson_get_len(value)
		? text : NULL;
}

static int ascii_letter(char value)
{
	return (value >= 'a' && value <= 'z') ||
		(value >= 'A' && value <= 'Z');
}

static int has_scheme(const char *text)
{
	if (!ascii_letter(*text++))
		return 0;
	while (ascii_letter(*text) || (*text >= '0' && *text <= '9') ||
		(*text && strchr("+.-", *text)))
		++text;
	return *text == ':';
}

static const char *http_authority(const char *location)
{
	if (curl_strnequal(location, "https://", 8))
		return location + 8;
	if (curl_strnequal(location, "http://", 7))
		return location + 7;
	return NULL;
}

static publisher_status resolve_url(const char *base, const char *reference,
	int repository, char **out, publisher_error *error)
{
	const char *authority = http_authority(reference);
	if (!authority && !strncmp(reference, "//", 2))
		authority = reference + 2;
	if ((!authority && has_scheme(reference)) ||
		(authority && (!*authority || strchr("/?#", *authority))) ||
		strchr(reference, '\\'))
		return invalid_index(error, "Invalid launcher index HTTP URL");
	if (repository && strpbrk(reference, "?#"))
		return invalid_index(error,
			"Index repository URL has a query or fragment");
	CURLU *url = curl_url();
	if (!url)
		return index_memory(error);
	CURLUcode code = base ? curl_url_set(url, CURLUPART_URL, base, 0)
		: CURLUE_OK;
	if (code == CURLUE_OK)
		code = curl_url_set(url, CURLUPART_URL, reference, 0);
	char *resolved = NULL;
	if (code == CURLUE_OK)
		code = curl_url_get(url, CURLUPART_URL, &resolved,
			CURLU_GET_EMPTY);
	publisher_status status = PUBLISHER_OK;
	if (code == CURLUE_OUT_OF_MEMORY)
		status = index_memory(error);
	else if (code != CURLUE_OK || !resolved || !http_authority(resolved))
		status = invalid_index(error,
			"Invalid launcher index HTTP URL");
	else if (repository && strpbrk(resolved, "?#"))
		status = invalid_index(error,
			"Index repository URL has a query or fragment");
	else if (!(*out = px_strdup(resolved)))
		status = index_memory(error);
	curl_free(resolved);
	curl_url_cleanup(url);
	return status;
}

static int native_separator(char value)
{
#ifdef _WIN32
	return value == '/' || value == '\\';
#else
	return value == '/';
#endif
}

static int native_absolute(const char *reference)
{
#ifdef _WIN32
	return (native_separator(reference[0]) &&
		native_separator(reference[1])) ||
		(ascii_letter(reference[0]) && reference[1] == ':' &&
		 native_separator(reference[2]));
#else
	return native_separator(reference[0]);
#endif
}

static publisher_status resolve_location(const index_origin *origin,
	yyjson_val *value, int repository, char **out, publisher_error *error)
{
	const char *reference = index_text(value);
	if (!reference)
		return invalid_index(error, "Invalid launcher index location");
	if (http_authority(reference))
		return resolve_url(NULL, reference, repository, out, error);
	if (origin->url)
		return resolve_url(origin->url, reference, repository, out,
			error);
	int absolute = native_absolute(reference);
	if (strstr(reference, "://") || (!absolute &&
		(has_scheme(reference) || native_separator(*reference))))
		return invalid_index(error,
			"Invalid launcher index native path");
	*out = absolute ? px_strdup(reference)
		: px_join(origin->directory, reference);
	return *out ? PUBLISHER_OK : index_memory(error);
}

static void free_repositories(const char **roots, size_t count)
{
	for (size_t i = 0; i < count; ++i)
		free((void *)roots[i]);
	free(roots);
}

static void free_entry(pl_index_entry *entry)
{
	free(entry->name);
	free(entry->location);
	free_repositories(entry->repositories, entry->repository_count);
}

static void free_entries(pl_index_entry *entries, size_t count)
{
	for (size_t i = 0; i < count; ++i)
		free_entry(&entries[i]);
	free(entries);
}

void pl_index_free(pl_index *index)
{
	if (!index)
		return;
	free_repositories(index->repositories, index->repository_count);
	free_entries(index->channels, index->channel_count);
	free_entries(index->snapshots, index->snapshot_count);
	*index = {};
}

static publisher_status read_repositories(yyjson_val *array,
	const index_origin *origin, const char ***out, size_t *out_count,
	publisher_error *error)
{
	size_t count = yyjson_arr_size(array);
	if (!count)
		return PUBLISHER_OK;
	*out = (const char **)calloc(count, sizeof(**out));
	if (!*out)
		return index_memory(error);
	*out_count = count;
	size_t position, maximum;
	yyjson_val *value;
	yyjson_arr_foreach(array, position, maximum, value) {
		char *location = NULL;
		publisher_status status = resolve_location(origin, value, 1,
			&location, error);
		if (status != PUBLISHER_OK)
			return status;
		(*out)[position] = location;
	}
	return PUBLISHER_OK;
}

static int compare_entries(const void *left, const void *right)
{
	const auto *first = (const pl_index_entry *)left;
	const auto *second = (const pl_index_entry *)right;
	int name_order = strcmp(first->name, second->name);
	return name_order ? name_order :
		(first->index_order > second->index_order) -
		(first->index_order < second->index_order);
}

static publisher_status read_entries(yyjson_val *object,
	const index_origin *origin, bool channel, pl_index_entry **out,
	size_t *count, publisher_error *error)
{
	size_t size = yyjson_obj_size(object);
	if (!size)
		return PUBLISHER_OK;
	pl_index_entry *entries = (pl_index_entry *)calloc(size,
		sizeof(*entries));
	if (!entries)
		return index_memory(error);
	*out = entries;
	*count = size;
	size_t position, maximum;
	yyjson_val *key, *value;
	yyjson_obj_foreach(object, position, maximum, key, value) {
		const char *name = index_text(key);
		if (!name || !px_identifier(name))
			return invalid_index(error,
				"Invalid launcher index alias");
		pl_index_entry *entry = &entries[position];
		entry->name = px_strdup(name);
		if (!entry->name)
			return index_memory(error);
		yyjson_val *source = value;
		yyjson_val *roots = NULL;
		if (channel && yyjson_is_obj(value)) {
			source = yyjson_obj_get(value, "source");
			roots = yyjson_obj_get(value, "file_repositories");
			if (!source || yyjson_obj_size(value) != 1u + !!roots ||
			    (roots && !yyjson_is_arr(roots)))
				return invalid_index(error,
					"Invalid channel fields");
		}
		publisher_status status = resolve_location(origin, source, 0,
			&entry->location, error);
		if (status == PUBLISHER_OK && roots)
			status = read_repositories(roots, origin,
				&entry->repositories, &entry->repository_count,
				error);
		if (status != PUBLISHER_OK)
			return status;
	}
	if (size > 1)
		qsort(entries, size, sizeof(*entries), compare_entries);
	for (size_t i = 1; i < size; ++i)
		if (!strcmp(entries[i - 1].name, entries[i].name))
			return invalid_index(error,
				"Duplicate launcher index alias");
	return PUBLISHER_OK;
}

static publisher_status decode_index(yyjson_val *root,
	const index_origin *origin, pl_index *out, publisher_error *error)
{
	const char *schema = index_text(yyjson_obj_get(root, "schema"));
	if (!schema || strcmp(schema, "publisher.launcher-index/2"))
		return invalid_index(error, "Invalid launcher index schema");
	yyjson_val *repositories = yyjson_obj_get(root, "file_repositories");
	yyjson_val *channels = yyjson_obj_get(root, "channels");
	yyjson_val *snapshots = yyjson_obj_get(root, "snapshots");
	size_t fields = 1u + !!repositories + !!channels + !!snapshots;
	if (yyjson_obj_size(root) != fields ||
		(repositories && !yyjson_is_arr(repositories)) ||
		(channels && !yyjson_is_obj(channels)) ||
		(snapshots && !yyjson_is_obj(snapshots)))
		return invalid_index(error, "Invalid launcher index fields");
	publisher_status status = read_repositories(repositories, origin,
		&out->repositories, &out->repository_count, error);
	if (status == PUBLISHER_OK)
		status = read_entries(channels, origin, true, &out->channels,
			&out->channel_count, error);
	if (status == PUBLISHER_OK)
		status = read_entries(snapshots, origin, false, &out->snapshots,
			&out->snapshot_count, error);
	return status;
}

static publisher_status read_index(publisher_buffer *bytes, char *effective,
	pl_index *out, publisher_error *error)
{
	index_origin origin{};
	if (http_authority(effective)) {
		origin.url = effective;
	} else {
		char *slash = strrchr(effective, '/');
		if (!slash)
			return invalid_index(error,
				"Invalid launcher index path");
		slash[1] = 0;
		origin.directory = effective;
	}
	yyjson_doc *document = yyjson_read(
		(const char *)publisher_buffer_data(bytes),
		publisher_buffer_size(bytes), 0);
	if (!document)
		return invalid_index(error, "Invalid launcher index JSON");
	publisher_status status = decode_index(yyjson_doc_get_root(document),
		&origin, out, error);
	yyjson_doc_free(document);
	return status;
}

static publisher_status read_index_location(const char *location,
	publisher_progress_fn progress, void *state, pl_index *out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = {};
	if (!out || !location || !*location)
		return px_fail(error, PUBLISHER_INVALID,
			"A launcher index location is required");
	char *request = NULL, *effective = NULL;
	publisher_buffer *bytes = NULL;
	publisher_status status = px_progress(progress, state, "metadata",
		location, 0, 0, error);
	if (status == PUBLISHER_OK && http_authority(location))
		status = resolve_url(NULL, location, 0, &request, error);
	if (status == PUBLISHER_OK)
		status = px_read_document(request ? request : location,
			PX_METADATA_LIMIT, progress, state, &bytes, &effective,
			error);
	if (status == PUBLISHER_OK)
		status = read_index(bytes, effective, out, error);
	if (status == PUBLISHER_OK) {
		size_t size = publisher_buffer_size(bytes);
		status = px_progress(progress, state, "metadata", location,
			size, size, error);
	}
	if (status != PUBLISHER_OK) {
		px_error_context(error, "Read launcher index", location);
		pl_index_free(out);
	}
	publisher_buffer_free(&bytes);
	free(effective);
	free(request);
	return status;
}

static publisher_status allocate_combined_index(const pl_index *indexes,
	size_t count, pl_index *out, publisher_error *error)
{
	size_t repositories = 0, channels = 0, snapshots = 0;
	size_t repository_limit = SIZE_MAX / sizeof(*out->repositories);
	size_t entry_limit = SIZE_MAX / sizeof(pl_index_entry);
	for (size_t i = 0; i < count; ++i) {
		const pl_index *index = &indexes[i];
		if (index->repository_count > repository_limit - repositories ||
			index->channel_count > entry_limit - channels ||
			index->snapshot_count > entry_limit - snapshots)
			return px_fail(error, PUBLISHER_CAPACITY,
				"Combined launcher index exceeds capacity");
		repositories += index->repository_count;
		channels += index->channel_count;
		snapshots += index->snapshot_count;
	}
	if (repositories)
		out->repositories = (const char **)malloc(repositories *
			sizeof(*out->repositories));
	if (channels)
		out->channels = (pl_index_entry *)malloc(channels *
			sizeof(*out->channels));
	if (snapshots)
		out->snapshots = (pl_index_entry *)malloc(snapshots *
			sizeof(*out->snapshots));
	if ((repositories && !out->repositories) ||
		(channels && !out->channels) || (snapshots && !out->snapshots))
		return index_memory(error);
	return PUBLISHER_OK;
}

static void move_entries(pl_index_entry *out, size_t *used,
	const pl_index_entry *entries, size_t count, size_t index_order)
{
	for (size_t i = 0; i < count; ++i) {
		out[*used] = entries[i];
		out[*used].index_order = index_order;
		++*used;
	}
}

static size_t unique_entries(pl_index_entry *entries, size_t count)
{
	if (count > 1)
		qsort(entries, count, sizeof(*entries), compare_entries);
	size_t used = 0;
	for (size_t i = 0; i < count; ++i) {
		if (used && !strcmp(entries[used - 1].name, entries[i].name)) {
			free_entry(&entries[i]);
		} else {
			entries[used++] = entries[i];
		}
	}
	return used;
}

static publisher_status merge_indexes(pl_index *indexes, size_t count,
	pl_index *out, publisher_error *error)
{
	publisher_status status = allocate_combined_index(indexes, count, out,
		error);
	if (status != PUBLISHER_OK)
		return status;
	for (size_t i = 0; i < count; ++i) {
		pl_index *index = &indexes[i];
		if (index->repository_count) {
			memcpy(out->repositories + out->repository_count,
				index->repositories, index->repository_count *
				sizeof(*out->repositories));
			out->repository_count += index->repository_count;
		}
		move_entries(out->channels, &out->channel_count,
			index->channels, index->channel_count, i);
		move_entries(out->snapshots, &out->snapshot_count,
			index->snapshots, index->snapshot_count, i);
		/* Leave only the source arrays for pl_index_free. */
		index->repository_count = 0;
		index->channel_count = 0;
		index->snapshot_count = 0;
	}
	out->channel_count = unique_entries(out->channels, out->channel_count);
	out->snapshot_count = unique_entries(out->snapshots,
		out->snapshot_count);
	return PUBLISHER_OK;
}

publisher_status pl_read_indexes(const char *const *locations, size_t count,
	publisher_progress_fn progress, void *state, pl_index *out,
	publisher_error *error, bool *unavailable)
{
	px_clear(error);
	if (unavailable)
		*unavailable = false;
	if (out)
		*out = {};
	if (!out || !locations || !count)
		return px_fail(error, PUBLISHER_INVALID,
			"A launcher index location is required");
	if (count == 1) {
		auto status = read_index_location(locations[0], progress,
			state, out,
			error);
		if (unavailable)
			*unavailable = pl_source_unavailable(status, error);
		return status;
	}
	if (count > SIZE_MAX / sizeof(pl_index))
		return px_fail(error, PUBLISHER_CAPACITY,
			"Too many launcher indexes");
	pl_index *indexes = (pl_index *)calloc(count, sizeof(*indexes));
	if (!indexes)
		return index_memory(error);
	publisher_status status = PUBLISHER_OK;
	size_t disconnected = 0;
	for (size_t i = 0; i < count; ++i) {
		publisher_error detail = {};
		auto read = read_index_location(locations[i], progress, state,
			&indexes[i], &detail);
		if (read == PUBLISHER_OK)
			continue;
		bool retry = unavailable &&
			pl_source_unavailable(read, &detail);
		if (status == PUBLISHER_OK || !retry) {
			status = read;
			if (error)
				*error = detail;
		}
		if (!retry)
			break;
		++disconnected;
	}
	if (unavailable)
		*unavailable = disconnected == count;
	if (status == PUBLISHER_OK)
		status = merge_indexes(indexes, count, out, error);
	if (status != PUBLISHER_OK)
		pl_index_free(out);
	for (size_t i = 0; i < count; ++i)
		pl_index_free(&indexes[i]);
	free(indexes);
	return status;
}

publisher_status pl_index_repositories(const pl_index *index,
	const pl_index_entry *entry, const char *const *explicit_roots,
	size_t explicit_count, const char ***out, size_t *count,
	publisher_error *error)
{
	const char *const *groups[] = {explicit_roots, entry->repositories,
		index->repositories};
	const size_t sizes[] = {explicit_count, entry->repository_count,
		index->repository_count};
	*out = NULL;
	*count = 0;
	size_t total = 0;
	for (size_t size : sizes) {
		if (size > SIZE_MAX / sizeof(**out) - total)
			return px_fail(error, PUBLISHER_CAPACITY,
				"Too many selected file repositories");
		total += size;
	}
	if (!total)
		return PUBLISHER_OK;
	auto **roots = (const char **)malloc(total * sizeof(**out));
	if (!roots)
		return index_memory(error);
	for (size_t i = 0; i < 3; ++i) {
		if (sizes[i])
			memcpy(roots + *count, groups[i],
				sizes[i] * sizeof(*roots));
		*count += sizes[i];
	}
	*out = roots;
	return PUBLISHER_OK;
}
