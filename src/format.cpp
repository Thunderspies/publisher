#include "internal.h"
#include "low_level.hpp"
#include "util.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *publisher_status_name(publisher_status status)
{
	static const char *const names[] = {"ok", "invalid", "not-found",
		"conflict", "integrity", "io", "network", "busy", "cancelled",
		"memory", "unsupported", "capacity"};
	return status >= PUBLISHER_OK && status <= PUBLISHER_CAPACITY
		       ? names[status]
		       : "unknown";
}

const void *publisher_buffer_data(const publisher_buffer *data)
{
	return data ? data->data : NULL;
}

size_t publisher_buffer_size(const publisher_buffer *data)
{
	return data ? data->size : 0;
}

void publisher_buffer_free(publisher_buffer **data)
{
	if (!data || !*data)
		return;
	free((*data)->data);
	free(*data);
	*data = NULL;
}

static int valid_utf8(const char *text)
{
	if (!text)
		return 0;
	size_t length = strlen(text);
	return px_utf8_prefix(text, length) == length;
}

publisher_status publisher_normalize_name(
	const char *name, publisher_buffer **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || !name || !*name || strlen(name) > 1024 || !valid_utf8(name))
		return px_fail(
			error, PUBLISHER_INVALID, "Invalid logical name");
	char *copy = px_strdup(name);
	if (!copy)
		return px_fail(
			error, PUBLISHER_MEMORY, "Name allocation failed");
	size_t length = strlen(copy);
	for (size_t i = 0; i < length; ++i) {
		unsigned char value = (unsigned char)copy[i];
		if (value >= 'A' && value <= 'Z')
			copy[i] = (char)(value + 'a' - 'A');
		else if (value == '\\')
			copy[i] = '/';
	}
	int valid = px_canonical_name(copy);
	if (!valid) {
		free(copy);
		return px_fail(error, PUBLISHER_INVALID, "Unsafe logical name");
	}
	return px_buffer_take(copy, length, out, error);
}

int px_identifier(const char *name)
{
	if (!name || !*name || strlen(name) > 64 ||
		px_device_name(name, strlen(name)))
		return 0;
	for (size_t i = 0; name[i]; ++i) {
		unsigned char c = (unsigned char)name[i];
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
			(i && (c == '-' || c == '_')))
			continue;
		return 0;
	}
	return 1;
}

publisher_status px_check_identifier(const char *name, const char *kind,
	publisher_error *error)
{
	if (px_identifier(name))
		return PUBLISHER_OK;
	char message[384];
	snprintf(message, sizeof(message),
		"Invalid %s name: use 1-64 ASCII characters matching "
		"[a-z0-9][a-z0-9_-]{0,63}; reserved device names "
		"(con, prn, aux, nul, com1-com9, lpt1-lpt9) are forbidden. "
		"Example: mymod-001.", kind ? kind : "release/channel");
	return px_fail(error, PUBLISHER_INVALID, message);
}

int px_digest_valid(const char *digest, size_t size)
{
	if (!digest)
		return 0;
	for (size_t i = 0; i < size; ++i)
		if (!((digest[i] >= '0' && digest[i] <= '9') ||
			    (digest[i] >= 'a' && digest[i] <= 'f')))
			return 0;
	return !digest[size];
}

int px_recipe_valid(const publisher_header_recipe *recipe)
{
	if (!recipe || recipe->mode < PUBLISHER_HEADER_NONE ||
		recipe->mode > PUBLISHER_HEADER_U32BE)
		return 0;
	if (recipe->mode == PUBLISHER_HEADER_PREFIX)
		return recipe->prefix_size <= PX_HEADER_LIMIT &&
		       !recipe->adjustment;
	if (recipe->prefix_size)
		return 0;
	return recipe->mode == PUBLISHER_HEADER_U32LE ||
	       recipe->mode == PUBLISHER_HEADER_U32BE || !recipe->adjustment;
}

static const char version_schema[] = "publisher.file-version/1";

static publisher_status check_version(
	const publisher_file_info *info, publisher_error *error)
{
	if (!info || !px_canonical_name(info->name) ||
		(info->encoding != PUBLISHER_RAW &&
			info->encoding != PUBLISHER_ZLIB) ||
		!px_digest_valid(info->sha256, 64) ||
		!px_digest_valid(info->logical_md5, 32) ||
		!px_digest_valid(info->logical_sha256, 64) ||
		!px_recipe_valid(&info->header_recipe) ||
		info->header_size > PX_HEADER_LIMIT ||
		info->header_size > info->size ||
		(info->header_recipe.mode == PUBLISHER_HEADER_NONE ?
			info->header_sha256 != NULL :
			!px_digest_valid(info->header_sha256, 64)))
		return px_fail(
			error, PUBLISHER_INVALID, "Invalid file metadata");
	if ((info->encoding == PUBLISHER_RAW &&
			(info->size != info->stored_size ||
				strcmp(info->logical_sha256, info->sha256))) ||
		(info->encoding == PUBLISHER_ZLIB &&
			(!info->stored_size ||
				info->stored_size >= info->size)))
		return px_fail(error, PUBLISHER_INVALID,
			"Contradictory file representation");
	publisher_header_mode mode = info->header_recipe.mode;
	if ((mode == PUBLISHER_HEADER_NONE && info->header_size) ||
		(mode == PUBLISHER_HEADER_FULL &&
			info->header_size != info->size) ||
		(mode == PUBLISHER_HEADER_PREFIX &&
			info->header_size != info->header_recipe.prefix_size) ||
		((mode == PUBLISHER_HEADER_U32LE ||
			mode == PUBLISHER_HEADER_U32BE) && info->size < 4) ||
		(mode != PUBLISHER_HEADER_NONE && !info->header_size &&
			strcmp(info->header_sha256,
				"e3b0c44298fc1c149afbf4c8996fb92427"
				"ae41e4649b934ca495991b7852b855")))
		return px_fail(error, PUBLISHER_INVALID,
			"Header does not match its extraction recipe");
	return PUBLISHER_OK;
}

static publisher_status write_json(yyjson_mut_doc *document,
	publisher_buffer **out, publisher_error *error)
{
	size_t size;
	char *bytes = yyjson_mut_write(document, 0, &size);
	if (!bytes)
		return px_fail(error, PUBLISHER_MEMORY, "JSON encoding failed");
	char *resized = (char *)realloc(bytes, size + 2);
	if (!resized) {
		free(bytes);
		return px_fail(
			error, PUBLISHER_MEMORY, "JSON allocation failed");
	}
	resized[size++] = '\n';
	resized[size] = 0;
	return px_buffer_take(resized, size, out, error);
}

publisher_status publisher_version_encode(const publisher_file_info *info,
	publisher_buffer **out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing version output");
	publisher_status status = check_version(info, error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	if (!doc)
		return px_fail(error, PUBLISHER_MEMORY,
			"JSON allocation failed");
	yyjson_mut_val *root = yyjson_mut_obj(doc);
	yyjson_mut_doc_set_root(doc, root);
	int ok = root && yyjson_mut_obj_add_str(doc, root, "encoding",
		info->encoding == PUBLISHER_RAW ? "raw" : "zlib");
	publisher_header_mode mode = info->header_recipe.mode;
	if (mode == PUBLISHER_HEADER_NONE) {
		ok = ok && yyjson_mut_obj_add_null(doc, root, "header");
	} else {
		yyjson_mut_val *header = yyjson_mut_obj(doc);
		yyjson_mut_val *recipe = yyjson_mut_obj(doc);
		const char *name = mode == PUBLISHER_HEADER_FULL ? "full" :
			mode == PUBLISHER_HEADER_PREFIX ? "prefix" :
			mode == PUBLISHER_HEADER_U32LE ? "u32le" : "u32be";
		ok = ok && header && recipe &&
			yyjson_mut_obj_add_val(doc, root, "header", header) &&
			yyjson_mut_obj_add_val(doc, header, "recipe", recipe);
		if (mode == PUBLISHER_HEADER_U32LE ||
			mode == PUBLISHER_HEADER_U32BE)
			ok = ok && yyjson_mut_obj_add_sint(doc, recipe,
				"adjustment", info->header_recipe.adjustment);
		ok = ok && yyjson_mut_obj_add_str(doc, recipe, "mode", name) &&
			yyjson_mut_obj_add_str(doc, header, "sha256",
				info->header_sha256) &&
			yyjson_mut_obj_add_uint(doc, header, "size",
				info->header_size);
	}
	ok = ok && yyjson_mut_obj_add_str(doc, root, "logical_md5",
		info->logical_md5) &&
		yyjson_mut_obj_add_str(doc, root, "logical_sha256",
			info->logical_sha256) &&
		yyjson_mut_obj_add_str(doc, root, "name", info->name) &&
		yyjson_mut_obj_add_str(doc, root, "schema", version_schema) &&
		yyjson_mut_obj_add_str(doc, root, "sha256", info->sha256) &&
		yyjson_mut_obj_add_uint(doc, root, "size", info->size) &&
		yyjson_mut_obj_add_uint(doc, root, "stored_size",
			info->stored_size);
	status = ok ? write_json(doc, out, error) :
		px_fail(error, PUBLISHER_MEMORY, "JSON allocation failed");
	yyjson_mut_doc_free(doc);
	if (status == PUBLISHER_OK && (*out)->size > PX_METADATA_LIMIT) {
		publisher_buffer_free(out);
		status = px_fail(error, PUBLISHER_INVALID,
			"Version metadata exceeds its size limit");
	}
	return status;
}

publisher_status px_version_serialize(const publisher_version *version,
	publisher_buffer **out, publisher_error *error)
{
	return publisher_version_encode(publisher_version_info(version), out,
		error);
}

static const char *json_string(yyjson_val *value)
{
	const char *text = yyjson_get_str(value);
	return text && strlen(text) == yyjson_get_len(value) ? text : NULL;
}

static int fields(yyjson_val *object, const char *const *names, size_t count)
{
	if (!yyjson_is_obj(object) || yyjson_obj_size(object) != count ||
		count > 63)
		return 0;
	uint64_t seen = 0;
	size_t index, maximum;
	yyjson_val *key, *value;
	yyjson_obj_foreach(object, index, maximum, key, value)
	{
		const char *text = json_string(key);
		size_t position = 0;
		if (!text)
			return 0;
		while (position < count && strcmp(text, names[position]))
			++position;
		if (position == count || (seen & (UINT64_C(1) << position)))
			return 0;
		seen |= UINT64_C(1) << position;
	}
	return seen == (UINT64_C(1) << count) - 1;
}

static int unsigned_value(yyjson_val *value, uint64_t *out)
{
	/* The JSON writer normalizes signed zero in saved metadata. */
	if (!yyjson_is_uint(value) &&
		!(yyjson_is_sint(value) && yyjson_get_sint(value) == 0))
		return 0;
	*out = yyjson_get_uint(value);
	return 1;
}

static publisher_status read_json(const void *data, size_t size, size_t limit,
	yyjson_doc **out, publisher_error *error)
{
	*out = NULL;
	if (!data || !size || size > limit)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Metadata is empty or exceeds its size limit");
	*out = yyjson_read((const char *)data, size, 0);
	return *out ? PUBLISHER_OK
		    : px_fail(error, PUBLISHER_INTEGRITY,
			      "Invalid JSON metadata");
}

static int signed_value(yyjson_val *value, int64_t *out)
{
	if (yyjson_is_sint(value)) {
		*out = yyjson_get_sint(value);
		return 1;
	}
	if (!yyjson_is_uint(value) || yyjson_get_uint(value) > INT64_MAX)
		return 0;
	*out = (int64_t)yyjson_get_uint(value);
	return 1;
}

static inline int read_header_recipe(yyjson_val *header,
	publisher_file_info *info)
{
	if (yyjson_is_null(header))
		return 1;
	static const char *const header_names[] = {"recipe", "sha256", "size"};
	static const char *const recipe_names[] = {"mode"};
	static const char *const adjusted_names[] = {"adjustment", "mode"};
	yyjson_val *recipe = yyjson_obj_get(header, "recipe");
	const char *mode = json_string(yyjson_obj_get(recipe, "mode"));
	info->header_sha256 = json_string(yyjson_obj_get(header, "sha256"));
	int ok = fields(header, header_names,
		sizeof(header_names) / sizeof(*header_names)) && mode &&
		unsigned_value(yyjson_obj_get(header, "size"),
			&info->header_size);
	if (mode && !strcmp(mode, "full")) {
		info->header_recipe.mode = PUBLISHER_HEADER_FULL;
		ok = ok && fields(recipe, recipe_names, 1);
	} else if (mode && !strcmp(mode, "prefix")) {
		info->header_recipe.mode = PUBLISHER_HEADER_PREFIX;
		info->header_recipe.prefix_size = info->header_size;
		ok = ok && fields(recipe, recipe_names, 1);
	} else if (mode && (!strcmp(mode, "u32le") || !strcmp(mode, "u32be"))) {
		info->header_recipe.mode = !strcmp(mode, "u32le") ?
			PUBLISHER_HEADER_U32LE : PUBLISHER_HEADER_U32BE;
		ok = ok && fields(recipe, adjusted_names, 2) &&
			signed_value(yyjson_obj_get(recipe, "adjustment"),
				&info->header_recipe.adjustment);
	} else {
		ok = 0;
	}
	return ok;
}

static inline int read_version_fields(yyjson_val *root,
	publisher_file_info *info)
{
	static const char *const names[] = {"encoding", "header",
		"logical_md5", "logical_sha256", "name", "schema", "sha256",
		"size", "stored_size"};
	const char *encoding = json_string(yyjson_obj_get(root, "encoding"));
	info->name = json_string(yyjson_obj_get(root, "name"));
	info->sha256 = json_string(yyjson_obj_get(root, "sha256"));
	info->logical_md5 = json_string(yyjson_obj_get(root, "logical_md5"));
	info->logical_sha256 =
		json_string(yyjson_obj_get(root, "logical_sha256"));
	int ok = fields(root, names, sizeof(names) / sizeof(*names)) &&
		encoding &&
		unsigned_value(yyjson_obj_get(root, "size"), &info->size) &&
		unsigned_value(yyjson_obj_get(root, "stored_size"),
			&info->stored_size);
	if (encoding) {
		ok = ok && (!strcmp(encoding, "raw") ||
			!strcmp(encoding, "zlib"));
		info->encoding = !strcmp(encoding, "zlib") ?
			PUBLISHER_ZLIB : PUBLISHER_RAW;
	}
	return ok && read_header_recipe(yyjson_obj_get(root, "header"), info);
}

static publisher_status check_version_input(const void *data, size_t size,
	const char *expected_version, char metadata_digest[65],
	publisher_version **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || !data || !size || size > PX_METADATA_LIMIT)
		return px_fail(error, !out ? PUBLISHER_INVALID :
			PUBLISHER_INTEGRITY, "Invalid version metadata input");
	if (expected_version && !px_digest_valid(expected_version,
			PUBLISHER_FINGERPRINT_TEXT_MAX))
		return px_fail(error, PUBLISHER_INVALID,
			"Fingerprint must contain 128 lowercase hex digits");
	publisher_status status = px_hash(data, size, metadata_digest, error);
	if (status == PUBLISHER_OK && expected_version &&
		strcmp(expected_version + 64, metadata_digest))
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Version metadata SHA256 mismatch");
	return status;
}

static publisher_status decode_version_node(yyjson_val *root,
	const void *data, size_t size, const char *metadata_digest,
	const char *expected_version, publisher_version **out,
	publisher_error *error)
{
	const char *schema = json_string(yyjson_obj_get(root, "schema"));
	if (!schema || strcmp(schema, version_schema))
		return px_fail(error, PUBLISHER_UNSUPPORTED,
			"Unsupported file-version schema");
	publisher_file_info info{};
	publisher_status status = PUBLISHER_OK;
	if (!read_version_fields(root, &info) ||
		check_version(&info, NULL) != PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid file-version fields");
	publisher_buffer *canonical = NULL;
	if (status == PUBLISHER_OK)
		status = publisher_version_encode(&info, &canonical, error);
	if (status == PUBLISHER_OK &&
		(publisher_buffer_size(canonical) != size ||
			memcmp(publisher_buffer_data(canonical), data, size)))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"File-version bytes are not canonical");
	publisher_buffer_free(&canonical);
	char name_digest[65];
	if (status == PUBLISHER_OK)
		status = px_hash(info.name, strlen(info.name), name_digest,
			error);
	if (status == PUBLISHER_OK && expected_version &&
		strncmp(expected_version, name_digest, 64))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"File-version identity does not match the request");
	if (status != PUBLISHER_OK)
		return status;

	/* Only the decoded fields need to outlive the JSON document. Names
	 * are bounded by the descriptor size, checked on input. */
	size_t name_length = strlen(info.name) + 1;
	size_t extra = name_length + (info.header_sha256 ? 65 : 0);
	auto *version = (publisher_version *)malloc(sizeof(publisher_version) +
		extra);
	if (!version)
		return px_fail(error, PUBLISHER_MEMORY,
			"Version allocation failed");
	char *name = (char *)(version + 1);
	memcpy(name, info.name, name_length);
	info.name = name;
	if (info.header_sha256) {
		char *header = name + name_length;
		memcpy(header, info.header_sha256, 65);
		info.header_sha256 = header;
	}
	memcpy(version->sha256, info.sha256, sizeof(version->sha256));
	info.sha256 = version->sha256;
	memcpy(version->logical_md5, info.logical_md5,
		sizeof(version->logical_md5));
	info.logical_md5 = version->logical_md5;
	memcpy(version->logical_sha256, info.logical_sha256,
		sizeof(version->logical_sha256));
	info.logical_sha256 = version->logical_sha256;
	memcpy(version->identity, name_digest, 64);
	memcpy(version->identity + 64, metadata_digest, 65);
	info.version = version->identity;
	version->info = info;
	*out = version;
	return PUBLISHER_OK;
}

publisher_status publisher_version_decode(const void *data, size_t size,
	const char *expected_version, publisher_version **out,
	publisher_error *error)
{
	char metadata_digest[65];
	publisher_status status = check_version_input(data, size,
		expected_version, metadata_digest, out, error);
	yyjson_doc *doc = NULL;
	if (status == PUBLISHER_OK)
		status = read_json(data, size, PX_METADATA_LIMIT, &doc, error);
	if (status == PUBLISHER_OK)
		status = decode_version_node(yyjson_doc_get_root(doc), data,
			size, metadata_digest, expected_version, out, error);
	yyjson_doc_free(doc);
	return status;
}

publisher_status px_version_decode_node(yyjson_val *metadata,
	const char *expected_version, publisher_version **out,
	publisher_error *error)
{
	size_t size = 0;
	char *bytes = yyjson_val_write(metadata, YYJSON_WRITE_NEWLINE_AT_END,
		&size);
	if (!bytes) {
		if (out)
			*out = NULL;
		return px_fail(error, PUBLISHER_MEMORY,
			"Inventory JSON allocation failed");
	}
	char metadata_digest[65];
	publisher_status status = check_version_input(bytes, size,
		expected_version, metadata_digest, out, error);
	if (status == PUBLISHER_OK)
		status = decode_version_node(metadata, bytes, size,
			metadata_digest, expected_version, out, error);
	free(bytes);
	return status;
}

const publisher_file_info *publisher_version_info(
	const publisher_version *version)
{
	return version ? &version->info : NULL;
}

void publisher_version_free(publisher_version **version)
{
	if (!version || !*version)
		return;
	free(*version);
	*version = NULL;
}

int px_archive_name(const char *name)
{
	return px_canonical_name(name) && strlen(name) >= 5 &&
	       !strcmp(name + strlen(name) - 5, ".hogg");
}

static int release_collection_sizes(size_t entries, size_t archives,
	size_t arguments)
{
	return entries <= SIZE_MAX / sizeof(publisher_release_entry) &&
	       archives <= SIZE_MAX / sizeof(const char *) &&
	       arguments <= SIZE_MAX / sizeof(const char *) &&
	       entries <= SIZE_MAX - archives &&
	       entries + archives <= SIZE_MAX / sizeof(const char *);
}

publisher_status px_check_release(
	const publisher_release_info *info, publisher_error *error)
{
	if (!info || !px_identifier(info->name) ||
		!release_collection_sizes(info->entry_count,
			info->archive_count, info->run_argument_count) ||
		info->run_argument_count > PX_ARGUMENT_LIMIT ||
		(info->entry_count && !info->entries) ||
		(info->archive_count && !info->archives) ||
		(info->run_argument_count && !info->run_arguments))
		return px_fail(
			error, PUBLISHER_INVALID, "Invalid release fields");
	for (size_t i = 0; i < info->archive_count; ++i)
		if (!px_archive_name(info->archives[i]))
			return px_fail(error, PUBLISHER_INVALID,
				"Invalid archive destination");
	for (size_t i = 0; i < info->run_argument_count; ++i)
		if (!valid_utf8(info->run_arguments[i]) ||
			strlen(info->run_arguments[i]) > 65535)
			return px_fail(error, PUBLISHER_INVALID,
				"Invalid literal launch argument");
	char entrypoint_digest[65];
	if (info->entrypoint && (!px_canonical_name(info->entrypoint) ||
		px_hash(info->entrypoint, strlen(info->entrypoint),
			entrypoint_digest, NULL) != PUBLISHER_OK))
		return px_fail(error, PUBLISHER_INVALID,
			"Entrypoint must name a selected loose file");
	int found_entrypoint = info->entrypoint == NULL;
	const char **names =
		info->entry_count
			? (const char **)malloc(
				  info->entry_count * sizeof(*names))
			: NULL;
	if (info->entry_count && !names)
		return px_fail(error, PUBLISHER_MEMORY,
			"Selection validation allocation failed");
	for (size_t i = 0; i < info->entry_count; ++i) {
		const publisher_release_entry *entry = &info->entries[i];
		if (!entry->version ||
			(entry->kind == PUBLISHER_AUTO
				? (entry->archive &&
					!px_archive_name(entry->archive))
				: entry->kind == PUBLISHER_ASSET
					? !px_archive_name(entry->archive)
					: (entry->kind != PUBLISHER_LOOSE ||
						  entry->archive))) {
			free(names);
			return px_fail(error, PUBLISHER_INVALID,
				"Invalid release selection");
		}
		if (!px_digest_valid(entry->version,
			    PUBLISHER_FINGERPRINT_TEXT_MAX) ||
			(entry->name && !px_reference_name(entry->name,
				entry->version))) {
			free(names);
			return px_fail(error, PUBLISHER_INVALID,
				"Release fingerprint does not match its name");
		}
		names[i] = entry->version;
		if (!found_entrypoint && !entry->archive &&
			!strncmp(entrypoint_digest, entry->version, 64))
			found_entrypoint = 1;
	}
	if (!found_entrypoint ||
		(!info->entrypoint && info->run_argument_count)) {
		free(names);
		return px_fail(error, PUBLISHER_INVALID,
			"Entrypoint must name a selected loose file");
	}
	if (info->entry_count > 1)
		qsort(names, info->entry_count, sizeof(*names),
			px_string_compare);
	for (size_t i = 0; i < info->entry_count; ++i) {
		if (i && !strncmp(names[i - 1], names[i], 64)) {
			free(names);
			return px_fail(error, PUBLISHER_CONFLICT,
				"Duplicate canonical file names");
		}
	}
	free(names);
	return PUBLISHER_OK;
}

static int release_placement_compare(const void *left, const void *right)
{
	const publisher_release_entry *a =
		(const publisher_release_entry *)left;
	const publisher_release_entry *b =
		(const publisher_release_entry *)right;
	int placement = strcmp(a->archive ? a->archive : "",
		b->archive ? b->archive : "");
	return placement ? placement : strcmp(a->version, b->version);
}

publisher_status publisher_release_encode(const publisher_release_info *info,
	publisher_buffer **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(
			error, PUBLISHER_INVALID, "Missing release output");
	publisher_status status = px_check_release(info, error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	publisher_release_entry *ordered =
		info->entry_count
			? (publisher_release_entry *)malloc(
				  info->entry_count * sizeof(*ordered))
			: NULL;
	size_t capacity = info->archive_count + info->entry_count;
	const char **archives =
		capacity ? (const char **)malloc(capacity * sizeof(*archives))
			 : NULL;
	if (!doc || (info->entry_count && !ordered) ||
		(capacity && !archives)) {
		yyjson_mut_doc_free(doc);
		free(ordered);
		free(archives);
		return px_fail(
			error, PUBLISHER_MEMORY, "Release allocation failed");
	}
	if (info->entry_count)
		memcpy(ordered, info->entries,
			info->entry_count * sizeof(*ordered));
	if (info->entry_count > 1)
		qsort(ordered, info->entry_count, sizeof(*ordered),
			release_placement_compare);
	size_t archive_count = 0;
	for (size_t i = 0; i < info->archive_count; ++i)
		archives[archive_count++] = info->archives[i];
	for (size_t i = 0; i < info->entry_count; ++i)
		if (ordered[i].archive)
			archives[archive_count++] = ordered[i].archive;
	if (archive_count > 1)
		qsort(archives, archive_count, sizeof(*archives),
			px_string_compare);
	yyjson_mut_val *root = yyjson_mut_obj(doc);
	yyjson_mut_val *groups = yyjson_mut_obj(doc);
	yyjson_mut_val *loose = yyjson_mut_arr(doc);
	yyjson_mut_val *arguments = yyjson_mut_arr(doc);
	yyjson_mut_doc_set_root(doc, root);
	int ok = root && groups && loose && arguments &&
		yyjson_mut_obj_add_val(doc, root, "archives", groups);
	size_t entry = 0;
	while (ok && entry < info->entry_count && !ordered[entry].archive) {
		ok = yyjson_mut_arr_add_str(doc, loose, ordered[entry].version);
		++entry;
	}
	for (size_t i = 0; ok && i < archive_count; ++i) {
		if (i && !strcmp(archives[i - 1], archives[i]))
			continue;
		yyjson_mut_val *files = yyjson_mut_arr(doc);
		ok = files && yyjson_mut_obj_add_val(doc, groups,
			archives[i], files);
		while (ok && entry < info->entry_count &&
			!strcmp(ordered[entry].archive, archives[i])) {
			ok = yyjson_mut_arr_add_str(doc, files,
				ordered[entry].version);
			++entry;
		}
	}
	ok = ok && (info->entrypoint ? yyjson_mut_obj_add_str(doc, root,
					       "entrypoint", info->entrypoint)
				     : yyjson_mut_obj_add_null(
					       doc, root, "entrypoint"));
	ok = ok && yyjson_mut_obj_add_val(doc, root, "loose", loose) &&
		yyjson_mut_obj_add_str(doc, root, "name", info->name) &&
	     yyjson_mut_obj_add_val(doc, root, "run_arguments", arguments);
	for (size_t i = 0; ok && i < info->run_argument_count; ++i)
		ok = yyjson_mut_arr_add_str(
			doc, arguments, info->run_arguments[i]);
	ok = ok &&
	     yyjson_mut_obj_add_str(doc, root, "schema", "publisher.release/1");
	status = ok ? write_json(doc, out, error)
		    : px_fail(error, PUBLISHER_MEMORY,
			      "Release JSON allocation failed");
	if (status == PUBLISHER_OK &&
		publisher_buffer_size(*out) > PX_RELEASE_LIMIT) {
		publisher_buffer_free(out);
		status = px_fail(error, PUBLISHER_INVALID,
			"Release exceeds the metadata size limit");
	}
	free(ordered);
	free(archives);
	yyjson_mut_doc_free(doc);
	return status;
}

static inline int read_release_fields(yyjson_val *root,
	publisher_release_info *info)
{
	static const char *const names[] = {"archives", "entrypoint", "loose",
		"name", "run_arguments", "schema"};
	info->name = json_string(yyjson_obj_get(root, "name"));
	info->entrypoint = json_string(yyjson_obj_get(root, "entrypoint"));
	yyjson_val *loose = yyjson_obj_get(root, "loose");
	yyjson_val *archives = yyjson_obj_get(root, "archives");
	yyjson_val *arguments = yyjson_obj_get(root, "run_arguments");
	if (!fields(root, names, sizeof(names) / sizeof(*names)) ||
		!yyjson_is_arr(loose) || !yyjson_is_obj(archives) ||
		!yyjson_is_arr(arguments) || (!info->entrypoint &&
			!yyjson_is_null(yyjson_obj_get(root, "entrypoint"))))
		return 0;
	info->entry_count = yyjson_arr_size(loose);
	info->archive_count = yyjson_obj_size(archives);
	info->run_argument_count = yyjson_arr_size(arguments);
	yyjson_obj_iter iterator = yyjson_obj_iter_with(archives);
	yyjson_val *key;
	while ((key = yyjson_obj_iter_next(&iterator))) {
		yyjson_val *files = yyjson_obj_iter_get_val(key);
		size_t count = yyjson_arr_size(files);
		if (!json_string(key) || !yyjson_is_arr(files) ||
			count > SIZE_MAX - info->entry_count)
			return 0;
		info->entry_count += count;
	}
	return release_collection_sizes(info->entry_count,
		info->archive_count, info->run_argument_count) &&
		info->entry_count <= SIZE_MAX / 65 &&
		info->run_argument_count <= PX_ARGUMENT_LIMIT;
}

static inline publisher_status allocate_release_collections(
	publisher_release_info *info, publisher_error *error)
{
	publisher_release_entry *items =
		info->entry_count ? (publisher_release_entry *)calloc(
					    info->entry_count, sizeof(*items))
				  : NULL;
	const char **groups =
		info->archive_count ? (const char **)calloc(info->archive_count,
					      sizeof(*groups))
				    : NULL;
	const char **args =
		info->run_argument_count
			? (const char **)calloc(
				  info->run_argument_count, sizeof(*args))
			: NULL;
	info->entries = items;
	info->archives = groups;
	info->run_arguments = args;
	if ((info->entry_count && !items) || (info->archive_count && !groups) ||
		(info->run_argument_count && !args))
		return px_fail(error, PUBLISHER_MEMORY,
			"Release collection allocation failed");
	return PUBLISHER_OK;
}

/* Consume fingerprint arrays once, retaining no logical names. */
static int read_release_group(yyjson_val *files, const char *archive,
	publisher_release *release, size_t *offset)
{
	yyjson_arr_iter iterator = yyjson_arr_iter_with(files);
	yyjson_val *value;
	while ((value = yyjson_arr_iter_next(&iterator))) {
		publisher_release_entry *entries =
			(publisher_release_entry *)release->info.entries;
		publisher_release_entry *entry = entries + *offset;
		entry->version = json_string(value);
		if (!entry->version ||
			yyjson_get_len(value) != PUBLISHER_FINGERPRINT_TEXT_MAX)
			return 0;
		char *digest = release->name_digests + *offset * 65;
		memcpy(digest, entry->version, 64);
		entry->name = digest;
		entry->archive = archive;
		entry->kind = archive ? PUBLISHER_ASSET : PUBLISHER_LOOSE;
		++*offset;
	}
	return 1;
}

static inline void read_string_array(yyjson_val *array, const char **items,
	size_t count)
{
	yyjson_arr_iter iterator = yyjson_arr_iter_with(array);
	for (size_t i = 0; i < count; ++i)
		items[i] = json_string(yyjson_arr_iter_next(&iterator));
}

publisher_status publisher_release_decode(const void *data, size_t size,
	publisher_release **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(
			error, PUBLISHER_INVALID, "Missing release output");
	yyjson_doc *doc = NULL;
	publisher_status status =
		read_json(data, size, PX_RELEASE_LIMIT, &doc, error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_val *root = yyjson_doc_get_root(doc);
	const char *schema = json_string(yyjson_obj_get(root, "schema"));
	if (!schema || strcmp(schema, "publisher.release/1")) {
		yyjson_doc_free(doc);
		return px_fail(error, PUBLISHER_UNSUPPORTED,
			"Unsupported release schema");
	}
	publisher_release *release =
		(publisher_release *)calloc(1, sizeof(*release));
	if (!release) {
		yyjson_doc_free(doc);
		return px_fail(
			error, PUBLISHER_MEMORY, "Release allocation failed");
	}
	release->document = doc;
	publisher_release_info *info = &release->info;
	if (!read_release_fields(root, info))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid release collections");
	if (status == PUBLISHER_OK)
		status = allocate_release_collections(info, error);
	if (status != PUBLISHER_OK) {
		publisher_release_free(&release);
		return status;
	}
	release->name_digests = info->entry_count
		? (char *)calloc(info->entry_count, 65) : NULL;
	if (info->entry_count && !release->name_digests) {
		publisher_release_free(&release);
		return px_fail(error, PUBLISHER_MEMORY,
			"Release identity allocation failed");
	}
	size_t offset = 0, group = 0;
	int ok = 1;
	yyjson_obj_iter iterator = yyjson_obj_iter_with(
		yyjson_obj_get(root, "archives"));
	yyjson_val *key;
	while (ok && (key = yyjson_obj_iter_next(&iterator))) {
		const char *archive = json_string(key);
		((const char **)info->archives)[group++] = archive;
		ok = read_release_group(yyjson_obj_iter_get_val(key), archive,
			release, &offset);
	}
	ok = ok && read_release_group(yyjson_obj_get(root, "loose"), NULL,
		release, &offset);
	if (!ok) {
		publisher_release_free(&release);
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid release fingerprint array");
	}
	const char **sorted = info->archive_count
		? (const char **)malloc(info->archive_count * sizeof(*sorted))
		: NULL;
	if (info->archive_count && !sorted) {
		publisher_release_free(&release);
		return px_fail(error, PUBLISHER_MEMORY,
			"Archive validation allocation failed");
	}
	if (info->archive_count)
		memcpy(sorted, info->archives,
			info->archive_count * sizeof(*sorted));
	if (info->archive_count > 1)
		qsort(sorted, info->archive_count, sizeof(*sorted),
			px_string_compare);
	for (size_t i = 1; ok && i < info->archive_count; ++i)
		ok = strcmp(sorted[i - 1], sorted[i]) != 0;
	free(sorted);
	read_string_array(yyjson_obj_get(root, "run_arguments"),
		(const char **)info->run_arguments, info->run_argument_count);
	if (!ok || px_check_release(info, NULL) != PUBLISHER_OK) {
		publisher_release_free(&release);
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid release selections or launch settings");
	}
	*out = release;
	return PUBLISHER_OK;
}

const publisher_release_info *publisher_release_info_get(
	const publisher_release *release)
{
	return release ? &release->info : NULL;
}

void publisher_release_free(publisher_release **release)
{
	if (!release || !*release)
		return;
	yyjson_doc_free((*release)->document);
	free((*release)->name_digests);
	free((void *)(*release)->info.entries);
	free((void *)(*release)->info.archives);
	free((void *)(*release)->info.run_arguments);
	free(*release);
	*release = NULL;
}
