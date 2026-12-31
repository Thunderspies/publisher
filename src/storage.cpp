#include "internal.h"
#include "low_level.hpp"
#include "packed_read.hpp"
#include "util.h"

#include <curl/curl.h>
#include <mbedtls/md5.h>
#include <mbedtls/sha256.h>
#include <zlib-ng.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define px_seek _fseeki64
#else
#define px_seek fseeko
#endif

publisher_status px_hash_stream(FILE *file, uint64_t expected,
	const char *expected_sha, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	if (px_seek(file, 0, SEEK_SET)) {
		px_log_file(PUBLISHER_IO, "Rewind content", expected_sha, errno);
		return px_fail(error, PUBLISHER_IO, "Cannot rewind content");
	}
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	publisher_status status =
		mbedtls_sha256_starts(&hash, 0) ? PUBLISHER_IO : PUBLISHER_OK;
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "hash", expected_sha, 0,
			expected, error);
	unsigned char buffer[PX_CHUNK_SIZE];
	uint64_t count = 0;
	while (status == PUBLISHER_OK) {
		size_t length = fread(buffer, 1, sizeof(buffer), file);
		if (length > expected - count) {
			px_log("error", "verify_object", "length_mismatch",
				PUBLISHER_INTEGRITY, expected_sha);
			status = PUBLISHER_INTEGRITY;
			break;
		}
		count += length;
		if (mbedtls_sha256_update(&hash, buffer, length)) {
			status = PUBLISHER_IO;
			break;
		}
		status = px_progress(progress, state, "hash", expected_sha,
			count, expected, error);
		if (status != PUBLISHER_OK)
			break;
		if (length < sizeof(buffer)) {
			if (ferror(file))
				status = PUBLISHER_IO;
			break;
		}
	}
	unsigned char digest[32];
	char actual[65];
	if (status == PUBLISHER_OK && count != expected) {
		status = PUBLISHER_INTEGRITY;
		px_log("error", "verify_object", "length_mismatch", status,
			expected_sha);
	} else if (status == PUBLISHER_OK &&
		   mbedtls_sha256_finish(&hash, digest)) {
		status = PUBLISHER_INTEGRITY;
		px_log("error", "verify_object", "validation_failed", status,
			expected_sha);
	}
	if (status == PUBLISHER_OK) {
		px_hex_encode(digest, sizeof(digest), actual);
		if (strcmp(actual, expected_sha)) {
			status = PUBLISHER_INTEGRITY;
			px_log("error", "verify_object", "checksum_mismatch",
				status, expected_sha, "publisher", 0, 0, actual);
		}
	}
	if (status == PUBLISHER_IO)
		px_log("error", "verify_object", "validation_failed", status,
			expected_sha);
	mbedtls_sha256_free(&hash);
	if (status == PUBLISHER_CANCELLED)
		return status;
	return status == PUBLISHER_OK
		       ? status
		       : px_fail(error, status,
				 "Stored object length or SHA256 is invalid");
}

publisher_status px_native_repository(const char *repository, char **out,
	publisher_error *error)
{
	*out = NULL;
	if (!repository || !*repository || strstr(repository, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"A native repository root is required");
	publisher_status status = px_absolute(repository, out, error);
	if (status == PUBLISHER_OK)
		status = px_inspect(*out, 1, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	if (status != PUBLISHER_OK) {
		free(*out);
		*out = NULL;
	}
	return status;
}

publisher_status px_write_snapshot(const char *release_root,
	const publisher_release *release, int replace,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	const char *name = release->info.name;
	char *root = NULL;
	publisher_status status =
		px_native_repository(release_root, &root, error);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "publish", name, 0, 1,
			error);
	publisher_buffer *bytes = NULL;
	if (status == PUBLISHER_OK)
		status = px_snapshot_encode(release, &bytes, error);
	char relative[128];
	snprintf(relative, sizeof(relative), "snapshots/%s.bin", name);
	char *path = root ? px_join(root, relative) : NULL;
	px_release_lock lock{};
	if (status == PUBLISHER_OK && replace)
		status = px_lock_releases(root, &lock, error);
	if (status == PUBLISHER_OK)
		status = path ? px_write(path, publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), replace, progress, state,
			error)
			: px_fail(error, PUBLISHER_MEMORY,
				"Release path allocation failed");
	px_unlock_releases(&lock);
	free(path);
	free(root);
	publisher_buffer_free(&bytes);
	return status;
}

publisher_status publisher_write_release(const char *release_root,
	const publisher_release_info *info, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	px_clear(error);
	if (!release_root || !*release_root || strstr(release_root, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"A native release repository is required");
	publisher_buffer *bytes = NULL;
	publisher_release *release = NULL;
	publisher_status status = publisher_release_encode(info, &bytes, error);
	if (status == PUBLISHER_OK)
		status = publisher_release_decode(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), &release, error);
	publisher_buffer_free(&bytes);
	if (status == PUBLISHER_OK)
		status = px_write_snapshot(release_root, release, 0, progress,
			state, error);
	publisher_release_free(&release);
	return status;
}

struct channel_document {
	yyjson_doc *json;
	const char *release;
	const char *snapshot_sha256; /* Digest of canonical release JSON. */
	publisher_channel_display display;
	int has_display;
};

static publisher_status read_channel_document(const char *repository,
	const char *name, publisher_progress_fn progress, void *state,
	channel_document *out, publisher_error *error);

static publisher_status clone_channel_display(
	const publisher_channel_display *display,
	publisher_channel_display **out, publisher_error *error);

static publisher_status check_channel_display(
	const publisher_channel_display *display, publisher_error *error);

static int add_channel_display(yyjson_mut_doc *doc, yyjson_mut_val *root,
	const publisher_channel_display *display);

static publisher_status parse_channel_document(const void *data, size_t size,
	channel_document *out, publisher_error *error);

static publisher_status stale_channel(const char *path, publisher_error *error)
{
	px_log("error", "channel_revision", "base_changed", PUBLISHER_CONFLICT,
		path);
	return px_fail(error, PUBLISHER_CONFLICT,
		"Source channel or snapshot changed, review the base again");
}

static publisher_status snapshot_digest(const publisher_release *release,
	char digest[65], publisher_error *error)
{
	publisher_buffer *canonical = NULL;
	auto status = publisher_release_encode(
		publisher_release_info_get(release), &canonical, error);
	if (status == PUBLISHER_OK)
		status = px_hash(canonical->data, canonical->size, digest,
			error);
	publisher_buffer_free(&canonical);
	return status;
}

/* Include file identity to detect replacement by an identical document
	* when the filesystem supplies a distinct observation.
	*/
static publisher_status channel_revision(const char *root, const char *path,
	const char *channel,
	publisher_progress_fn progress, void *state, channel_document *document,
	publisher_release **out, char revision[65], publisher_error *error)
{
	char before[256], after[256], pointer[65], snapshot[65];
	publisher_buffer *bytes = NULL;
	auto status = px_source_stat(path, before, error);
	if (status == PUBLISHER_OK)
		status = px_read_file(path, PX_METADATA_LIMIT, progress, state,
			&bytes, error);
	if (status == PUBLISHER_OK)
		status = parse_channel_document(bytes->data, bytes->size,
			document, error);
	if (status == PUBLISHER_OK)
		status = px_hash(bytes->data, bytes->size, pointer, error);
	publisher_buffer_free(&bytes);
	if (status == PUBLISHER_OK)
		status = publisher_read_release(root, document->release,
			progress, state, out, error);
	if (status == PUBLISHER_OK)
		status = snapshot_digest(*out, snapshot, error);
	if (status == PUBLISHER_OK && document->snapshot_sha256 &&
	    strcmp(document->snapshot_sha256, snapshot)) {
		px_log("error", "channel_revision", "pin_mismatch",
			PUBLISHER_INTEGRITY, path, "publisher", 0, 0,
			document->release);
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Source snapshot differs from its channel pin");
	}
	if (status == PUBLISHER_OK)
		status = px_source_stat(path, after, error);
	if (status == PUBLISHER_OK && strcmp(before, after))
		status = stale_channel(path, error);
	if (status == PUBLISHER_OK) {
		char context[454];
		snprintf(context, sizeof(context), "%s:%s:%s:%s", channel,
			pointer, snapshot, before);
		status = px_hash(context, strlen(context), revision, error);
	}
	if (status != PUBLISHER_OK)
		publisher_release_free(out);
	return status;
}

static char *channel_path(const char *root, const char *channel)
{
	char relative[90];
	snprintf(relative, sizeof(relative), "channels/%s.json", channel);
	return px_join(root, relative);
}

publisher_status publisher_read_channel_revision(const char *release_root,
	const char *channel, publisher_progress_fn progress, void *state,
	publisher_release **out, char revision[65], publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (revision)
		*revision = 0;
	if (!out || !revision)
		return px_fail(error, PUBLISHER_INVALID,
			"Channel snapshot and revision outputs are required");
	auto status = px_check_identifier(channel, "channel", error);
	char *root = NULL;
	if (status == PUBLISHER_OK)
		status = px_native_repository(release_root, &root, error);
	char *path = root ? channel_path(root, channel) : NULL;
	if (status == PUBLISHER_OK && !path)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Channel path allocation failed");
	channel_document document{};
	if (status == PUBLISHER_OK)
		status = channel_revision(root, path, channel, progress, state,
			&document, out, revision, error);
	yyjson_doc_free(document.json);
	free(path);
	free(root);
	return status;
}

enum channel_write_mode { CHANNEL_MOVE, CHANNEL_CREATE, CHANNEL_EDIT };

static publisher_status write_channel(const char *release_root,
	const char *channel, const char *release,
	const publisher_channel_display *display, channel_write_mode mode,
	publisher_progress_fn progress, void *state, publisher_error *error,
	const char *expected = NULL)
{
	px_clear(error);
	publisher_status status =
		px_check_identifier(channel, "channel", error);
	if (status == PUBLISHER_OK && mode != CHANNEL_EDIT)
		status = px_check_identifier(release, "release", error);
	if (status == PUBLISHER_OK && display)
		status = check_channel_display(display, error);
	char *root = NULL;
	if (status == PUBLISHER_OK)
		status = px_native_repository(release_root, &root, error);
	char *path = root ? channel_path(root, channel) : NULL;
	if (status == PUBLISHER_OK && !path)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Channel path allocation failed");
	px_release_lock lock{};
	if (status == PUBLISHER_OK)
		status = px_lock_releases(root, &lock, error);
	if (expected && status == PUBLISHER_NOT_FOUND)
		status = stale_channel(path, error);
	if (status == PUBLISHER_OK && mode == CHANNEL_CREATE) {
		status = px_inspect(path, 0, error);
		if (status == PUBLISHER_OK)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Channel already exists");
		else if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			status = PUBLISHER_OK;
		}
	}
	char snapshot_sha256[65] = {};
	channel_document previous{};
	if (status == PUBLISHER_OK && expected) {
		char actual[65];
		publisher_release *base = NULL;
		status = channel_revision(root, path, channel, progress, state,
			&previous, &base, actual, error);
		publisher_release_free(&base);
		if (status == PUBLISHER_NOT_FOUND ||
		    (status == PUBLISHER_OK && strcmp(expected, actual)))
			status = stale_channel(path, error);
	}
	publisher_release *target = NULL;
	if (status == PUBLISHER_OK && mode != CHANNEL_EDIT)
		status = publisher_read_release(root, release, progress, state,
			&target, error);
	if (status == PUBLISHER_OK && !expected && mode != CHANNEL_CREATE) {
		status = read_channel_document(root, channel, progress, state,
			&previous, error);
		/* Moving a channel remains a way to repair a corrupt pointer. */
		if (mode == CHANNEL_MOVE && (status == PUBLISHER_NOT_FOUND ||
			status == PUBLISHER_INTEGRITY)) {
			px_clear(error);
			status = PUBLISHER_OK;
		}
		if (status == PUBLISHER_OK && mode == CHANNEL_EDIT) {
			release = previous.release;
			if (previous.snapshot_sha256)
				memcpy(snapshot_sha256,
					previous.snapshot_sha256,
					sizeof(snapshot_sha256));
		}
	}
	if (status == PUBLISHER_OK && target) {
		const char *experiment = getenv(
			"PUBLISHER_EXPERIMENT_CHANNEL_DIGEST");
		if (previous.snapshot_sha256 ||
		    (experiment && !strcmp(experiment, "1")))
			status = snapshot_digest(target, snapshot_sha256,
				error);
	}
	publisher_release_free(&target);

	yyjson_mut_doc *doc = status == PUBLISHER_OK
		? yyjson_mut_doc_new(NULL) : NULL;
	if (status == PUBLISHER_OK && !doc)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Channel JSON allocation failed");
	if (status == PUBLISHER_OK) {
		yyjson_mut_val *object = yyjson_mut_obj(doc);
		yyjson_mut_doc_set_root(doc, object);
		yyjson_val *old_display = previous.json && mode == CHANNEL_MOVE
			? yyjson_obj_get(yyjson_doc_get_root(previous.json),
				"display") : NULL;
		int ok = object != NULL;
		if (ok && old_display)
			ok = yyjson_mut_obj_add_val(doc, object, "display",
				yyjson_val_mut_copy(doc, old_display));
		if (ok && display)
			ok = add_channel_display(doc, object, display);
		if (!ok || !yyjson_mut_obj_add_str(doc, object, "release",
			release) || !yyjson_mut_obj_add_str(doc, object,
			"schema", *snapshot_sha256 ? "publisher.channel/2" :
				"publisher.channel/1") || (*snapshot_sha256 &&
			!yyjson_mut_obj_add_str(doc, object, "snapshot_sha256",
				snapshot_sha256)))
			status = px_fail(error, PUBLISHER_MEMORY,
				"Channel JSON allocation failed");
		size_t size = 0;
		char *encoded = status == PUBLISHER_OK
			? yyjson_mut_write(doc, 0, &size) : NULL;
		if (status == PUBLISHER_OK && !encoded)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Channel output allocation failed");
		if (status == PUBLISHER_OK && size >= PX_METADATA_LIMIT)
			status = px_fail(error, PUBLISHER_INVALID,
				"Channel metadata exceeds its size limit");
		if (status == PUBLISHER_OK) {
			encoded[size] = '\n';
			status = px_write(path, encoded, size + 1,
				mode != CHANNEL_CREATE, progress, state, error);
		}
		free(encoded);
	}
	yyjson_mut_doc_free(doc);
	yyjson_doc_free(previous.json);
	px_unlock_releases(&lock);
	free(path);
	free(root);
	return status;
}

publisher_status publisher_write_channel(const char *release_root,
	const char *channel, const char *release,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	return write_channel(release_root, channel, release, NULL,
		CHANNEL_MOVE, progress, state, error);
}

publisher_status publisher_write_channel_if_revision(const char *release_root,
	const char *channel, const char *release, const char *revision,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	if (!px_digest_valid(revision, 64))
		return px_fail(error, PUBLISHER_INVALID,
			"Expected a 64-character channel revision");
	return write_channel(release_root, channel, release, NULL,
		CHANNEL_MOVE, progress, state, error, revision);
}

publisher_status publisher_write_channel_display(const char *release_root,
	const char *channel, const char *release,
	const publisher_channel_display *display, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	return write_channel(release_root, channel, release, display,
		release ? CHANNEL_CREATE : CHANNEL_EDIT, progress, state, error);
}

static int document_name_compare(const void *left, const void *right)
{
	return strcmp(*(const char *const *)left, *(const char *const *)right);
}

publisher_status px_named_documents(const char *root, const char *child,
	const char *extension,
	publisher_strings **out, publisher_error *error)
{
	*out = NULL;
	char *path = px_join(root, child);
	publisher_status status = path ? px_list(path, out, error)
		: px_fail(error, PUBLISHER_MEMORY,
			"Directory allocation failed");
	free(path);
	if (status != PUBLISHER_OK)
		return status;
	publisher_strings *files = *out;
	size_t count = 0;
	size_t suffix = strlen(extension);
	for (size_t i = 0; i < files->count; ++i) {
		char *name = files->items[i];
		size_t length = strlen(name);
		if (length > suffix &&
		    !strcmp(name + length - suffix, extension)) {
			name[length - suffix] = 0;
			if (px_identifier(name)) {
				files->items[count++] = name;
				continue;
			}
		}
		free(name);
	}
	files->count = count;
	if (count > 1)
		qsort(files->items, count, sizeof(*files->items),
			document_name_compare);
	return PUBLISHER_OK;
}

size_t publisher_channels_count(const publisher_channels *r)
{
	return r ? r->count : 0;
}

const publisher_channel *publisher_channels_data(const publisher_channels *r)
{
	return r ? r->items : NULL;
}

const publisher_channel_display *publisher_channels_display(
	const publisher_channels *r, size_t index)
{
	return r && index < r->count ? r->displays[index] : NULL;
}

void publisher_channels_free(publisher_channels **out)
{
	if (!out || !*out)
		return;
	publisher_channels *r = *out;
	for (size_t i = 0; i < r->count; ++i) {
		free((void *)r->items[i].name);
		free((void *)r->items[i].release);
		publisher_channel_display_free(&r->displays[i]);
	}
	free(r->items);
	free(r->displays);
	free(r);
	*out = NULL;
}

publisher_status publisher_list_channels(const char *release_root,
	publisher_channels **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	char *root = NULL;
	publisher_status status = px_native_repository(release_root, &root, error);
	publisher_strings *names = NULL;
	if (status == PUBLISHER_OK)
		status = px_named_documents(root, "channels", ".json", &names,
			error);
	if (status == PUBLISHER_OK) {
		*out = (publisher_channels *)calloc(1, sizeof(**out));
		if (!*out)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Channel-list allocation failed");
	}
	if (status == PUBLISHER_OK && names->count) {
		publisher_channels *channels = *out;
		if (names->count <= SIZE_MAX / sizeof(*channels->items))
			channels->items = (publisher_channel *)calloc(
				names->count, sizeof(*channels->items));
		if (names->count <= SIZE_MAX / sizeof(*channels->displays))
			channels->displays = (publisher_channel_display **)calloc(
				names->count, sizeof(*channels->displays));
		if (!channels->items || !channels->displays)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Channel-list allocation failed");
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < names->count; ++i) {
		channel_document document{};
		status = read_channel_document(root, names->items[i],
			NULL, NULL, &document, error);
		if (status == PUBLISHER_OK) {
			publisher_channel *item =
				&(*out)->items[(*out)->count++];
			item->name = px_strdup(names->items[i]);
			item->release = px_strdup(document.release);
			if (!item->name || !item->release)
				status = px_fail(error, PUBLISHER_MEMORY,
					"Channel-list allocation failed");
			if (status == PUBLISHER_OK && document.has_display)
				status = clone_channel_display(&document.display,
					&(*out)->displays[i], error);
		}
		yyjson_doc_free(document.json);
	}
	publisher_strings_free(&names);
	free(root);
	if (status != PUBLISHER_OK)
		publisher_channels_free(out);
	return status;
}

publisher_status publisher_read_release(const char *repository,
	const char *name, publisher_progress_fn progress, void *state,
	publisher_release **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || !repository)
		return px_fail(
			error, PUBLISHER_INVALID, "Invalid release location");
	publisher_status status = px_check_identifier(name, "release", error);
	if (status != PUBLISHER_OK)
		return status;
	char relative[90];
	snprintf(relative, sizeof(relative), "snapshots/%s.bin", name);
	publisher_buffer *bytes = NULL;
	status = px_progress(
		progress, state, "metadata", relative, 0, 0, error);
	if (status == PUBLISHER_OK)
		status = px_read_location(repository, relative,
			PX_RELEASE_LIMIT, progress, state, &bytes, error);
	if (status == PUBLISHER_OK)
		status = publisher_release_decode(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), out, error);
	if (status == PUBLISHER_OK &&
		strcmp(name, publisher_release_info_get(*out)->name)) {
		publisher_release_free(out);
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Release name does not match the requested snapshot");
	}
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "metadata", relative,
			publisher_buffer_size(bytes),
			publisher_buffer_size(bytes), error);
	if (status != PUBLISHER_OK)
		publisher_release_free(out);
	publisher_buffer_free(&bytes);
	return status;
}

static const char *const channel_display_keys[] = {
	"name", "description", "icon"
};

static const char *channel_text(yyjson_val *value)
{
	const char *text = yyjson_get_str(value);
	return text && strlen(text) == yyjson_get_len(value) ? text : NULL;
}

static publisher_status channel_url(const char *text)
{
	CURLU *url = curl_url();
	if (!url)
		return PUBLISHER_MEMORY;
	CURLUcode code = curl_url_set(url, CURLUPART_URL, text, 0);
	char *scheme = NULL;
	if (code == CURLUE_OK)
		code = curl_url_get(url, CURLUPART_SCHEME, &scheme, 0);
	int valid = code == CURLUE_OK &&
		(curl_strequal(scheme, "http") ||
		 curl_strequal(scheme, "https"));
	curl_free(scheme);
	curl_url_cleanup(url);
	if (code == CURLUE_OUT_OF_MEMORY)
		return PUBLISHER_MEMORY;
	return valid ? PUBLISHER_OK : PUBLISHER_INVALID;
}

static int channel_utf8(const char *text)
{
	size_t length = strlen(text);
	return length <= PX_METADATA_LIMIT &&
		px_utf8_prefix(text, length) == length;
}

static publisher_status check_channel_field(
	const publisher_channel_display_field *field, int icon)
{
	if (field->text && (icon || field->url || !channel_utf8(field->text)))
		return PUBLISHER_INVALID;
	if ((field->has_refresh_seconds != 0 &&
		field->has_refresh_seconds != 1) ||
		(field->has_refresh_seconds && !field->url) ||
		(!field->has_refresh_seconds && field->refresh_seconds))
		return PUBLISHER_INVALID;
	if (field->url)
		return channel_utf8(field->url) ? channel_url(field->url)
			: PUBLISHER_INVALID;
	return PUBLISHER_OK;
}

static publisher_status check_channel_display(
	const publisher_channel_display *display, publisher_error *error)
{
	const publisher_channel_display_field *fields[] = {
		&display->name, &display->description, &display->icon
	};
	for (size_t i = 0; i < 3; ++i) {
		publisher_status status = check_channel_field(fields[i], i == 2);
		if (status != PUBLISHER_OK) {
			px_fail(error, status, "Invalid channel display field");
			px_error_context(error, "Validate display",
				channel_display_keys[i]);
			return status;
		}
	}
	return PUBLISHER_OK;
}

static int add_channel_display(yyjson_mut_doc *doc, yyjson_mut_val *root,
	const publisher_channel_display *display)
{
	yyjson_mut_val *object = yyjson_mut_obj_add_obj(doc, root, "display");
	if (!object)
		return 0;
	const publisher_channel_display_field *fields[] = {
		&display->name, &display->description, &display->icon
	};
	for (size_t i = 0; i < 3; ++i) {
		const publisher_channel_display_field *field = fields[i];
		if (field->text && !yyjson_mut_obj_add_str(doc, object,
			channel_display_keys[i], field->text))
			return 0;
		if (!field->url)
			continue;
		yyjson_mut_val *remote = yyjson_mut_obj_add_obj(doc, object,
			channel_display_keys[i]);
		if (!remote || !yyjson_mut_obj_add_str(doc, remote, "url",
			field->url) || (field->has_refresh_seconds &&
			!yyjson_mut_obj_add_uint(doc, remote, "refresh_seconds",
				field->refresh_seconds)))
			return 0;
	}
	return 1;
}

static publisher_status decode_channel_field(yyjson_val *value, int icon,
	publisher_channel_display_field *out)
{
	*out = {};
	if (yyjson_is_str(value)) {
		out->text = channel_text(value);
		return out->text && !icon ? PUBLISHER_OK : PUBLISHER_INTEGRITY;
	}
	if (!yyjson_is_obj(value))
		return PUBLISHER_INTEGRITY;
	size_t i, count;
	yyjson_val *key, *item;
	yyjson_obj_foreach(value, i, count, key, item)
	{
		const char *name = channel_text(key);
		if (!name)
			return PUBLISHER_INTEGRITY;
		if (!strcmp(name, "url")) {
			if (out->url)
				return PUBLISHER_INTEGRITY;
			out->url = channel_text(item);
			if (!out->url)
				return PUBLISHER_INTEGRITY;
		} else if (!strcmp(name, "refresh_seconds")) {
			if (out->has_refresh_seconds || !yyjson_is_uint(item))
				return PUBLISHER_INTEGRITY;
			out->has_refresh_seconds = 1;
			out->refresh_seconds = yyjson_get_uint(item);
		} else {
			return PUBLISHER_INTEGRITY;
		}
	}
	if (!out->url)
		return PUBLISHER_INTEGRITY;
	publisher_status status = channel_url(out->url);
	return status == PUBLISHER_INVALID ? PUBLISHER_INTEGRITY : status;
}

static publisher_status decode_channel_display(yyjson_val *value,
	publisher_channel_display *out)
{
	*out = {};
	if (!yyjson_is_obj(value))
		return PUBLISHER_INTEGRITY;
	publisher_channel_display_field *fields[] = {
		&out->name, &out->description, &out->icon
	};
	unsigned seen = 0;
	size_t i, count;
	yyjson_val *key, *item;
	yyjson_obj_foreach(value, i, count, key, item)
	{
		const char *name = channel_text(key);
		if (!name)
			return PUBLISHER_INTEGRITY;
		size_t field = 0;
		while (field < 3 && strcmp(name, channel_display_keys[field]))
			++field;
		if (field == 3 || (seen & (1u << field)))
			return PUBLISHER_INTEGRITY;
		seen |= 1u << field;
		publisher_status status = decode_channel_field(item, field == 2,
			fields[field]);
		if (status != PUBLISHER_OK)
			return status;
	}
	return PUBLISHER_OK;
}

void publisher_channel_display_free(publisher_channel_display **out)
{
	if (!out || !*out)
		return;
	publisher_channel_display *display = *out;
	publisher_channel_display_field *fields[] = {
		&display->name, &display->description, &display->icon
	};
	for (size_t i = 0; i < 3; ++i) {
		free((void *)fields[i]->text);
		free((void *)fields[i]->url);
	}
	free(display);
	*out = NULL;
}

static publisher_status clone_channel_display(
	const publisher_channel_display *display,
	publisher_channel_display **out, publisher_error *error)
{
	*out = (publisher_channel_display *)calloc(1, sizeof(**out));
	if (!*out)
		return px_fail(error, PUBLISHER_MEMORY,
			"Channel display allocation failed");
	const publisher_channel_display_field *fields[] = {
		&display->name, &display->description, &display->icon
	};
	publisher_channel_display_field *copies[] = {
		&(*out)->name, &(*out)->description, &(*out)->icon
	};
	for (size_t i = 0; i < 3; ++i) {
		const publisher_channel_display_field *field = fields[i];
		publisher_channel_display_field *copy = copies[i];
		copy->text = field->text ? px_strdup(field->text) : NULL;
		copy->url = field->url ? px_strdup(field->url) : NULL;
		if ((field->text && !copy->text) || (field->url && !copy->url)) {
			publisher_channel_display_free(out);
			return px_fail(error, PUBLISHER_MEMORY,
				"Channel display allocation failed");
		}
		copy->refresh_seconds = field->refresh_seconds;
		copy->has_refresh_seconds = field->has_refresh_seconds;
	}
	return PUBLISHER_OK;
}

publisher_status publisher_channel_display_decode(const void *data,
	size_t size, publisher_channel_display **out, publisher_error *error)
{
	px_clear(error);
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	*out = NULL;
	if (!data || size > PX_METADATA_LIMIT)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid channel display JSON");
	yyjson_read_err parse_error{};
	yyjson_doc *json = yyjson_read_opts((char *)data, size, 0, NULL,
		&parse_error);
	publisher_channel_display display{};
	publisher_status status =
		parse_error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION
		? PUBLISHER_MEMORY : decode_channel_display(
			yyjson_doc_get_root(json), &display);
	if (status == PUBLISHER_OK)
		status = clone_channel_display(&display, out, error);
	else
		px_fail(error, status, "Invalid channel display JSON");
	yyjson_doc_free(json);
	return status;
}

static publisher_status parse_channel_document(const void *data, size_t size,
	channel_document *out, publisher_error *error)
{
	*out = {};
	if (!data || size > PX_METADATA_LIMIT)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid channel metadata");
	yyjson_read_err parse_error{};
	yyjson_doc *json = yyjson_read_opts((char *)data, size, 0, NULL,
		&parse_error);
	yyjson_val *root = yyjson_doc_get_root(json);
	const char *schema = channel_text(yyjson_obj_get(root, "schema"));
	const char *release = channel_text(yyjson_obj_get(root, "release"));
	bool pinned = schema && !strcmp(schema, "publisher.channel/2");
	int valid = yyjson_is_obj(root) && schema &&
		(pinned || !strcmp(schema, "publisher.channel/1")) &&
		px_identifier(release);
	int seen_release = 0, seen_schema = 0, seen_display = 0;
	const char *snapshot_sha256 = NULL;
	size_t i, count;
	yyjson_val *key, *value;
	publisher_status status = PUBLISHER_OK;
	if (valid) {
		yyjson_obj_foreach(root, i, count, key, value)
		{
			const char *name = channel_text(key);
			if (!name)
				valid = 0;
			else if (!strcmp(name, "schema"))
				valid = !seen_schema++;
			else if (!strcmp(name, "release"))
				valid = !seen_release++;
			else if (!strcmp(name, "display") && !seen_display++) {
				status = decode_channel_display(value,
					&out->display);
			} else if (pinned && !snapshot_sha256 &&
				   !strcmp(name, "snapshot_sha256")) {
				snapshot_sha256 = channel_text(value);
				valid = px_digest_valid(snapshot_sha256, 64);
			} else
				valid = 0;
			if (!valid || status != PUBLISHER_OK)
				break;
		}
	}
	valid &= !pinned || snapshot_sha256 != NULL;
	if (parse_error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION)
		status = PUBLISHER_MEMORY;
	else if (!valid)
		status = PUBLISHER_INTEGRITY;
	if (status != PUBLISHER_OK) {
		yyjson_doc_free(json);
		*out = {};
		return px_fail(error, status, "Invalid channel metadata");
	}
	out->json = json;
	out->release = release;
	out->snapshot_sha256 = snapshot_sha256;
	out->has_display = seen_display;
	return PUBLISHER_OK;
}

static publisher_status copy_channel_release(const char *release,
	publisher_buffer **out, publisher_error *error)
{
	char *copy = px_strdup(release);
	return copy ? px_buffer_take(copy, strlen(copy), out, error)
		: px_fail(error, PUBLISHER_MEMORY,
			"Channel result allocation failed");
}

publisher_status px_decode_channel(const void *data, size_t size,
	publisher_buffer **out, publisher_error *error, char digest[65])
{
	px_clear(error);
	if (digest)
		*digest = 0;
	if (!out)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid channel metadata");
	*out = NULL;
	channel_document document{};
	publisher_status status = parse_channel_document(data, size, &document,
		error);
	if (status == PUBLISHER_OK)
		status = copy_channel_release(document.release, out, error);
	if (status == PUBLISHER_OK && digest && document.snapshot_sha256)
		memcpy(digest, document.snapshot_sha256, 65);
	yyjson_doc_free(document.json);
	return status;
}

publisher_status px_decode_channel_display(const void *data, size_t size,
	publisher_channel_display **out, publisher_error *error)
{
	px_clear(error);
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	*out = NULL;
	channel_document document{};
	publisher_status status = parse_channel_document(data, size, &document,
		error);
	if (status == PUBLISHER_OK && document.has_display)
		status = clone_channel_display(&document.display, out, error);
	yyjson_doc_free(document.json);
	return status;
}

static publisher_status read_channel_document(const char *repository,
	const char *name, publisher_progress_fn progress, void *state,
	channel_document *out, publisher_error *error)
{
	*out = {};
	publisher_status status = px_check_identifier(name, "channel", error);
	if (status != PUBLISHER_OK)
		return status;
	char relative[90];
	snprintf(relative, sizeof(relative), "channels/%s.json", name);
	publisher_buffer *bytes = NULL;
	status = px_progress(
		progress, state, "metadata", relative, 0, 0, error);
	if (status == PUBLISHER_OK)
		status = px_read_location(repository, relative,
			PX_METADATA_LIMIT, progress, state, &bytes, error);
	if (status == PUBLISHER_OK)
		status = parse_channel_document(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), out, error);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "metadata", relative,
			publisher_buffer_size(bytes),
			publisher_buffer_size(bytes), error);
	if (status != PUBLISHER_OK) {
		yyjson_doc_free(out->json);
		*out = {};
	}
	publisher_buffer_free(&bytes);
	return status;
}

publisher_status publisher_read_channel(const char *repository,
	const char *name, publisher_progress_fn progress, void *state,
	publisher_buffer **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || !repository)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid channel location");
	channel_document document{};
	publisher_status status = read_channel_document(repository, name,
		progress, state, &document, error);
	if (status == PUBLISHER_OK)
		status = copy_channel_release(document.release, out, error);
	yyjson_doc_free(document.json);
	return status;
}

publisher_status px_read_version_cached(const char *const *repositories,
	size_t count, const char *name, const char *version,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error, pack_repository *packs, size_t *provider)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || (count && !repositories))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid exact version query");
	publisher_buffer *canonical = NULL;
	publisher_status status = name
		? publisher_normalize_name(name, &canonical, error)
		: PUBLISHER_OK;
	if (status != PUBLISHER_OK)
		return status;
	publisher_fingerprint_info fingerprint = {};
	status = publisher_fingerprint_decode(version, &fingerprint, error);
	if (status == PUBLISHER_OK && name)
		status = publisher_fingerprint_validate_name(
			(const char *)publisher_buffer_data(canonical),
			&fingerprint, error);
	if (status != PUBLISHER_OK) {
		publisher_buffer_free(&canonical);
		return status;
	}
	char relative[PUBLISHER_FINGERPRINT_TEXT_CAPACITY + 16];
	snprintf(relative, sizeof(relative), "versions/%s.json", version);
	status = px_progress(
		progress, state, "metadata", relative, 0, 0, error);
	if (status != PUBLISHER_OK) {
		publisher_buffer_free(&canonical);
		return status;
	}
	status = PUBLISHER_NOT_FOUND;
	for (size_t i = 0; i < count; ++i) {
		publisher_buffer *bytes = NULL;
		pack_repository temporary = {};
		pack_repository *repo = packs ? packs + i : &temporary;
		size_t bytes_read = 0;
		status = px_progress(
			progress, state, "metadata", relative, 0, 0, error);
		if (status == PUBLISHER_OK)
			status = px_packed_load(repo, i, repositories[i],
				progress, state, error);
		if (status == PUBLISHER_OK && repo->catalog) {
			status = px_packed_find_version(repo, version, out,
				&bytes_read, error);
		} else if (status == PUBLISHER_OK) {
			status = px_read_location(repositories[i], relative,
				PX_METADATA_LIMIT, progress, state, &bytes,
				error);
			if (status == PUBLISHER_OK) {
				bytes_read = publisher_buffer_size(bytes);
				status = publisher_version_decode(
					publisher_buffer_data(bytes),
					bytes_read, version, out, error);
			}
		}
		publisher_buffer_free(&bytes);
		px_packed_clear(&temporary);
		if (status == PUBLISHER_NOT_FOUND) {
			px_log("debug", "read_version", "provider_miss",
				status, repositories[i], "publisher", 0, 0,
				name, version);
			status = px_progress(progress, state, "metadata",
				relative, 0, 0, error);
			if (status != PUBLISHER_OK)
				break;
			status = PUBLISHER_NOT_FOUND;
			continue;
		}
		if (status == PUBLISHER_OK && name &&
			strcmp((const char *)publisher_buffer_data(canonical),
				publisher_version_info(*out)->name)) {
			publisher_version_free(out);
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Exact version belongs to a different logical "
				"file");
		}
		if (status == PUBLISHER_OK)
			status = px_progress(progress, state, "metadata",
				relative, bytes_read, bytes_read, error);
		if (status == PUBLISHER_INTEGRITY)
			px_log("error", "read_version", "invalid_metadata",
				status, repositories[i], "publisher", 0, 0,
				name, version);
		if (status != PUBLISHER_OK)
			publisher_version_free(out);
		else if (provider)
			*provider = i;
		break;
	}
	if (status == PUBLISHER_NOT_FOUND && error) {
		const char *logical =
			name ? (const char *)publisher_buffer_data(canonical)
				: version;
		error->status = status;
		snprintf(error->message, sizeof(error->message),
			"File version %s for '%.*s' was not found in %zu file "
			"repositories; check configured upstream file "
			"repositories",
			version, (int)px_utf8_prefix(logical, 128), logical,
			count);
	}
	publisher_buffer_free(&canonical);
	return status;
}

static publisher_status read_exact_version(const char *const *repositories,
	size_t count, const char *name, const char *version,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error, pack_repository *packs, size_t *provider)
{
	auto status = px_read_version_cached(repositories, count, name,
		version, progress, state, out, error, packs, provider);
	if (status == PUBLISHER_NOT_FOUND)
		px_log("error", "read_version", "version_not_found", status,
			NULL, "publisher", 0, 0, name, version, count);
	return status;
}

publisher_status publisher_read_version(const char *const *repositories,
	size_t count, const char *name, const char *version,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error)
{
	return read_exact_version(repositories, count, name, version, progress,
		state, out, error, NULL, NULL);
}

static publisher_status fetch_object(const char *const *repositories,
	size_t count, const publisher_file_info *info, const char *role,
	const char *digest, uint64_t size, FILE **out,
	publisher_progress_fn progress, void *state, publisher_error *error,
	const px_object_fetch *fetch = NULL, size_t *provider = NULL)
{
	*out = NULL;
	char relative[80];
	snprintf(relative, sizeof(relative), "objects/%s", digest);
	publisher_status status = px_progress(
		progress, state, "transfer", relative, 0, size, error);
	if (status != PUBLISHER_OK)
		return status;
	status = PUBLISHER_NOT_FOUND;
	for (size_t i = 0; i < count; ++i) {
		status = px_progress(
			progress, state, "transfer", relative, 0, size, error);
		if (status != PUBLISHER_OK)
			return status;
		FILE *stage = tmpfile();
		if (!stage) {
			px_log_file(PUBLISHER_IO, "Stage object", digest, errno);
			return px_fail(error, PUBLISHER_IO,
				"Cannot stage object verification");
		}
		bool handled = false;
		if (fetch)
			status = fetch->read(fetch->state, i, digest, size, stage,
				&handled, error);
		if (status == PUBLISHER_OK && !handled)
			status = px_fetch_stream(repositories[i], relative, stage,
				size, size, progress, state, error);
		if (status == PUBLISHER_OK)
			status = px_hash_stream(
				stage, size, digest, progress, state, error);
		if (status == PUBLISHER_OK) {
			*out = stage;
			if (provider)
				*provider = i;
			return PUBLISHER_OK;
		}
		fclose(stage);
		if (status != PUBLISHER_NOT_FOUND)
			return status;
		if (provider)
			px_log("debug", "fetch_object", "provider_miss",
				status, repositories[i], "publisher", 0, 0,
				info->name, info->version, count);
		status = px_progress(
			progress, state, "transfer", relative, 0, size, error);
		if (status != PUBLISHER_OK)
			return status;
		status = PUBLISHER_NOT_FOUND;
	}
	px_log("error", "fetch_object", "object_not_found", status, digest,
		"publisher", 0, 0, info->name, info->version, count);
	if (error) {
		error->status = status;
		snprintf(error->message, sizeof(error->message),
			"Missing %s object %s for '%.*s' version %s in %zu "
			"file repositories; check configured upstream file "
			"repositories",
			role, digest, (int)px_utf8_prefix(info->name, 96),
			info->name, info->version, count);
	}
	return status;
}

static publisher_status verify_logical_reader(px_payload_read_fn read,
	void *reader,
	const publisher_file_info *info, publisher_progress_fn progress,
	void *state, publisher_error *error, FILE *prefix = NULL,
	FILE *output_file = NULL, unsigned char *prefix_memory = NULL)
{
	if (!info || !px_digest_valid(info->logical_sha256, 64))
		return px_fail(error, PUBLISHER_INVALID,
			"Missing logical SHA256");
	if (prefix_memory && (info->header_size > SIZE_MAX ||
		info->header_size > info->size))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid logical prefix length");
	int compressed = info->encoding == PUBLISHER_ZLIB;
	mbedtls_md5_context md5;
	mbedtls_md5_init(&md5);
	mbedtls_sha256_context sha;
	mbedtls_sha256_init(&sha);
	publisher_status status =
		mbedtls_md5_starts(&md5)
			? PUBLISHER_IO
			: PUBLISHER_OK;
	if (mbedtls_sha256_starts(&sha, 0))
		status = PUBLISHER_IO;
	const char *phase = output_file ? "copy" : "verify";
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, phase, info->name, 0,
			info->size, error);
	zng_stream decoder = {};
	int started = 0, finished = !compressed;
	if (status == PUBLISHER_OK && compressed) {
		if (zng_inflateInit(&decoder) != Z_OK)
			status = PUBLISHER_MEMORY;
		else
			started = 1;
	}
	unsigned char input[PX_CHUNK_SIZE], output[PX_CHUNK_SIZE];
	uint64_t count = 0;
	bool read_failed = false;
	while (status == PUBLISHER_OK) {
		size_t length = 0;
		status = read(reader, input, sizeof(input), &length, error);
		read_failed = status != PUBLISHER_OK;
		if (read_failed || !length)
			break;
		if (compressed && finished) {
			status = PUBLISHER_INTEGRITY;
			break;
		}
		decoder.next_in = input;
		decoder.avail_in = (uint32_t)length;
		do {
			const unsigned char *bytes = input;
			size_t produced = length;
			if (compressed) {
				decoder.next_out = output;
				decoder.avail_out = sizeof(output);
				int code = zng_inflate(&decoder, Z_NO_FLUSH);
				/* An empty-input probe may need another chunk. */
				if (code == Z_BUF_ERROR && !decoder.avail_in &&
				    decoder.avail_out == sizeof(output))
					break;
				if (code != Z_OK && code != Z_STREAM_END) {
					status = PUBLISHER_INTEGRITY;
					break;
				}
				bytes = output;
				produced = sizeof(output) - decoder.avail_out;
				if (code == Z_STREAM_END) {
					finished = 1;
					if (decoder.avail_in) {
						status = PUBLISHER_INTEGRITY;
						break;
					}
				}
			}
			if (produced > info->size - count) {
				status = PUBLISHER_INTEGRITY;
				break;
			}
			if ((prefix || prefix_memory) &&
				count < info->header_size) {
				size_t take = produced;
				uint64_t remaining = info->header_size - count;
				if (remaining < take)
					take = (size_t)remaining;
				if (prefix_memory)
					memcpy(prefix_memory + count,
						bytes, take);
				else if (fwrite(bytes, 1, take, prefix) !=
					take) {
					px_log_file(PUBLISHER_IO,
						"Write header", info->name,
						errno);
					status = PUBLISHER_IO;
					break;
				}
			}
			if (output_file && produced &&
				fwrite(bytes, 1, produced, output_file) !=
					produced) {
				px_log_file(PUBLISHER_IO, "Write payload",
					info->name, errno);
				status = PUBLISHER_IO;
				break;
			}
			count += produced;
			if (mbedtls_md5_update(&md5, bytes, produced) ||
				mbedtls_sha256_update(&sha, bytes, produced)) {
				status = PUBLISHER_IO;
				break;
			}
			status = px_progress(progress, state, phase,
				info->name, count, info->size, error);
		} while (status == PUBLISHER_OK && compressed && !finished &&
			 (decoder.avail_in || !decoder.avail_out));
	}
	const char *reason = "invalid_content";
	unsigned char md5_bytes[16];
	char md5_hex[33];
	if (status == PUBLISHER_OK &&
		(!finished || count != info->size ||
			mbedtls_md5_finish(&md5, md5_bytes)))
		status = PUBLISHER_INTEGRITY;
	if (status == PUBLISHER_OK) {
		px_hex_encode(md5_bytes, sizeof(md5_bytes), md5_hex);
		if (strcmp(md5_hex, info->logical_md5)) {
			reason = "md5_mismatch";
			status = PUBLISHER_INTEGRITY;
		}
	}
	if (status == PUBLISHER_OK) {
		unsigned char sha_bytes[32];
		char sha_hex[65];
		if (mbedtls_sha256_finish(&sha, sha_bytes)) {
			status = PUBLISHER_IO;
		} else {
			px_hex_encode(sha_bytes, sizeof(sha_bytes), sha_hex);
			if (strcmp(sha_hex, info->logical_sha256)) {
				reason = "sha256_mismatch";
				status = PUBLISHER_INTEGRITY;
			}
		}
	}
	if (started)
		zng_inflateEnd(&decoder);
	mbedtls_md5_free(&md5);
	mbedtls_sha256_free(&sha);
	if (status == PUBLISHER_IO || status == PUBLISHER_INTEGRITY)
		px_log("error", "verify_content", status == PUBLISHER_IO ?
			"validation_failed" : reason, status, info->sha256,
			"publisher", 0, 0, info->name, info->version);
	if (read_failed || status == PUBLISHER_CANCELLED)
		return status;
	return status == PUBLISHER_OK
		       ? status
		       : px_fail(error, status,
				 "Logical content length, encoding, or digest "
				 "is invalid");
}

static publisher_status read_payload_file(void *reader, unsigned char *bytes,
	size_t capacity, size_t *length, publisher_error *error)
{
	auto *file = static_cast<FILE *>(reader);
	*length = fread(bytes, 1, capacity, file);
	return ferror(file) ? px_fail(error, PUBLISHER_IO,
		"Logical content length, encoding, or digest is invalid")
		: PUBLISHER_OK;
}

static publisher_status verify_logical(FILE *file,
	const publisher_file_info *info, publisher_progress_fn progress,
	void *state, publisher_error *error, FILE *prefix = NULL,
	FILE *output_file = NULL)
{
	if (px_seek(file, 0, SEEK_SET))
		return px_fail(
			error, PUBLISHER_IO, "Cannot rewind verification");
	return verify_logical_reader(read_payload_file, file, info, progress,
		state, error, prefix, output_file);
}

struct stored_payload_reader {
	px_payload_read_fn read;
	void *reader;
	const publisher_file_info *info;
	publisher_progress_fn progress;
	void *state;
	mbedtls_sha256_context hash;
	uint64_t count;
};

static publisher_status read_and_hash_payload(void *opaque,
	unsigned char *bytes, size_t capacity, size_t *length,
	publisher_error *error)
{
	auto *input = static_cast<stored_payload_reader *>(opaque);
	publisher_status status = input->read(input->reader, bytes, capacity,
		length, error);
	if (status != PUBLISHER_OK)
		return status;
	const auto *info = input->info;
	if (*length > capacity || *length > info->stored_size - input->count)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Installed payload exceeds its stored length");
	if (!*length)
		return PUBLISHER_OK;
	/* RAW stored bytes and logical bytes share one SHA256. */
	if (info->encoding == PUBLISHER_ZLIB &&
		mbedtls_sha256_update(&input->hash, bytes, *length))
		return px_fail(error, PUBLISHER_IO,
			"Cannot hash stored archive payload");
	input->count += *length;
	return px_progress(input->progress, input->state, "hash", info->sha256,
		input->count, info->stored_size, error);
}

static publisher_status finish_stored_hash(stored_payload_reader *input,
	bool compressed, publisher_error *error)
{
	unsigned char hash[32];
	const auto *info = input->info;
	if (input->count == info->stored_size) {
		if (!compressed)
			return PUBLISHER_OK;
		if (!mbedtls_sha256_finish(&input->hash, hash)) {
			char actual[65];
			px_hex_encode(hash, sizeof(hash), actual);
			if (!strcmp(actual, info->sha256))
				return PUBLISHER_OK;
		}
	}
	return px_fail(error, PUBLISHER_INTEGRITY,
		"Stored object length or SHA256 is invalid");
}

static publisher_status verify_stored_reader(px_payload_read_fn read,
	void *reader, const publisher_file_info *info,
	publisher_progress_fn progress, void *state, publisher_error *error,
	unsigned char *prefix, FILE *output)
{
	if (!info || !px_digest_valid(info->sha256, 64) ||
		!px_digest_valid(info->logical_sha256, 64))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid payload SHA256");
	bool compressed = info->encoding == PUBLISHER_ZLIB;
	if (!compressed && strcmp(info->sha256, info->logical_sha256))
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Stored object length or SHA256 is invalid");
	stored_payload_reader input = {read, reader, info, progress, state,
		{}, 0};
	mbedtls_sha256_init(&input.hash);
	publisher_status status = compressed &&
		mbedtls_sha256_starts(&input.hash, 0)
		? px_fail(error, PUBLISHER_IO,
			"Cannot hash stored archive payload")
		: px_progress(progress, state, "hash", info->sha256, 0,
			info->stored_size, error);
	if (status == PUBLISHER_OK)
		status = verify_logical_reader(read_and_hash_payload, &input,
			info, progress, state, error, NULL, output, prefix);
	if (status == PUBLISHER_OK)
		status = finish_stored_hash(&input, compressed, error);
	mbedtls_sha256_free(&input.hash);
	return status;
}

publisher_status px_verify_stored_zlib_reader(px_payload_read_fn read,
	void *reader, const publisher_file_info *info,
	publisher_progress_fn progress, void *state, publisher_error *error,
	unsigned char *prefix, bool *prefix_ready)
{
	*prefix_ready = false;
	if (!info || info->encoding != PUBLISHER_ZLIB ||
	    !px_digest_valid(info->sha256, 64) ||
	    (prefix && (info->header_size > UINT32_MAX ||
			info->header_size > info->size)))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid stored zlib verification input");

	stored_payload_reader input = {read, reader, info, progress, state,
		{}, 0};
	mbedtls_sha256_init(&input.hash);
	auto status = mbedtls_sha256_starts(&input.hash, 0)
		? px_fail(error, PUBLISHER_IO, "Cannot hash archive payload")
		: px_progress(progress, state, "hash", info->sha256, 0,
			info->stored_size, error);
	zng_stream decoder = {};
	bool started = status == PUBLISHER_OK && prefix && info->header_size &&
		zng_inflateInit(&decoder) == Z_OK;
	bool decoding = started;
	if (started) {
		decoder.next_out = prefix;
		decoder.avail_out = (uint32_t)info->header_size;
	}
	unsigned char bytes[PX_CHUNK_SIZE];
	while (status == PUBLISHER_OK) {
		size_t length = 0;
		status = read_and_hash_payload(&input, bytes, sizeof(bytes),
			&length, error);
		if (status != PUBLISHER_OK || !length)
			break;
		if (decoding) {
			decoder.next_in = bytes;
			decoder.avail_in = (uint32_t)length;
			int result;
			do {
				result = zng_inflate(&decoder, Z_NO_FLUSH);
			} while (result == Z_OK && decoder.avail_in &&
				 decoder.avail_out);
			*prefix_ready = !decoder.avail_out &&
				(result == Z_OK || result == Z_STREAM_END);
			decoding = decoder.avail_out && result == Z_OK;
		}
	}
	if (started)
		zng_inflateEnd(&decoder);
	if (status == PUBLISHER_OK)
		status = finish_stored_hash(&input, true, error);
	mbedtls_sha256_free(&input.hash);
	return status;
}

publisher_status px_verify_payload_reader(px_payload_read_fn read,
	void *reader, const publisher_file_info *info,
	publisher_progress_fn progress, void *state, publisher_error *error,
	unsigned char *prefix)
{
	return verify_stored_reader(read, reader, info, progress, state,
		error, prefix, NULL);
}

publisher_status px_decode_payload_reader(px_payload_read_fn read, void *reader,
	const publisher_file_info *info, FILE *output,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	return verify_stored_reader(read, reader, info, progress, state,
		error, NULL, output);
}

publisher_status px_verify_payload(FILE *file,
	const publisher_file_info *info, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	publisher_status status = verify_logical(file, info, progress, state,
		error);
	if (status == PUBLISHER_OK && px_seek(file, 0, SEEK_SET))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot rewind verified payload");
	return status;
}

publisher_status px_decode_payload(FILE *file,
	const publisher_file_info *info, FILE *output,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	return verify_logical(file, info, progress, state, error, NULL,
		output);
}

publisher_status px_acquire_payload(const char *const *repositories,
	size_t count, const publisher_file_info *info, FILE **payload,
	publisher_progress_fn progress, void *state, publisher_error *error,
	const px_object_fetch *fetch)
{
	if (payload)
		*payload = NULL;
	if (!payload || !info || (count && !repositories))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid payload acquisition input");
	publisher_status status = fetch_object(repositories, count, info,
		"payload", info->sha256, info->stored_size, payload,
		progress, state, error, fetch);
	if (status == PUBLISHER_OK && px_seek(*payload, 0, SEEK_SET)) {
		fclose(*payload);
		*payload = NULL;
		return px_fail(error, PUBLISHER_IO,
			"Cannot rewind acquired payload");
	}
	return status;
}

publisher_status px_acquire_objects(const char *const *repositories,
	size_t count, const publisher_file_info *info, FILE **payload,
	FILE **header, publisher_progress_fn progress, void *state,
	publisher_error *error, const px_object_fetch *fetch)
{
	px_clear(error);
	if (payload)
		*payload = NULL;
	if (header)
		*header = NULL;
	if (!payload || !header || payload == header || !info ||
		(count && !repositories))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid object acquisition input");
	publisher_status status = px_acquire_payload(repositories, count, info,
		payload, progress, state, error, fetch);
	if (status == PUBLISHER_OK)
		status = px_acquire_header(repositories, count, info, *payload,
			header, progress, state, error, fetch);
	if (status != PUBLISHER_OK && *payload) {
		fclose(*payload);
		*payload = NULL;
	}
	return status;
}

publisher_status px_acquire_header(const char *const *repositories,
	size_t count, const publisher_file_info *info, FILE *payload,
	FILE **header, publisher_progress_fn progress, void *state,
	publisher_error *error, const px_object_fetch *fetch)
{
	px_clear(error);
	if (header)
		*header = NULL;
	if (!header || !payload || !info || (count && !repositories))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid cached-header acquisition input");
	FILE *candidate = info->header_size ? tmpfile() : NULL;
	if (info->header_size && !candidate)
		return px_fail(error, PUBLISHER_IO,
			"Cannot stage cached header");
	publisher_status status = verify_logical(payload, info, progress, state,
		error, candidate);
	if (status == PUBLISHER_OK && candidate) {
		status = px_hash_stream(candidate, info->header_size,
			info->header_sha256, progress, state, error);
		if (status == PUBLISHER_INTEGRITY) {
			fclose(candidate);
			candidate = NULL;
			status = fetch_object(repositories, count, info,
				"cached header", info->header_sha256,
				info->header_size, &candidate, progress, state,
				error, fetch);
		}
	}
	int failed_rewind = px_seek(payload, 0, SEEK_SET);
	if (status == PUBLISHER_OK && (failed_rewind ||
		(candidate && px_seek(candidate, 0, SEEK_SET))))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot rewind acquired objects");
	if (status == PUBLISHER_OK) {
		*header = candidate;
		px_clear(error);
	} else {
		if (candidate)
			fclose(candidate);
	}
	return status;
}

struct packed_verifier {
	const char *const *repositories;
	pack_repository *packs;
	publisher_progress_fn progress;
	void *state;
};

static publisher_status read_packed_object(void *state, size_t provider,
	const char *digest, uint64_t size, FILE *output, bool *handled,
	publisher_error *error)
{
	packed_verifier *verifier = (packed_verifier *)state;
	pack_repository *repo = verifier->packs + provider;
	const char *root = verifier->repositories[provider];
	publisher_status status = px_packed_load(repo, provider, root,
		verifier->progress, verifier->state, error);
	if (status != PUBLISHER_OK)
		return status;
	*handled = repo->catalog != NULL;
	if (!*handled)
		return PUBLISHER_OK;
	const pack_object *object = px_packed_find_object(repo, digest);
	if (!object)
		return PUBLISHER_NOT_FOUND;
	if (object->size != size)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Pack object size disagrees with version metadata");
	return px_packed_fetch_range(root, object->pack, output, object->offset,
		size, verifier->progress, verifier->state, error);
}

publisher_status px_verify_version_cached(const char *const *repositories,
	size_t count, const publisher_version *version,
	publisher_progress_fn progress, void *state, publisher_error *error,
	pack_repository *packs, publisher_version_providers *providers)
{
	px_clear(error);
	if ((count && !repositories) || !version)
		return px_fail(
			error, PUBLISHER_INVALID, "Invalid verification input");
	pack_repository *owned = !packs && count ?
		(pack_repository *)calloc(count, sizeof(*owned)) : NULL;
	if (count && !packs && !owned)
		return px_fail(error, PUBLISHER_MEMORY,
			"File pack provider allocation failed");
	packed_verifier verifier{repositories, packs ? packs : owned, progress,
		state};
	const px_object_fetch fetch{read_packed_object, &verifier};
	const publisher_file_info *info = publisher_version_info(version);
	FILE *content = NULL;
	const char *role = "payload";
	const char *digest = info->sha256;
	publisher_status status =
		fetch_object(repositories, count, info, role, digest,
			info->stored_size, &content, progress, state, error,
			&fetch, providers ? &providers->payload : NULL);
	if (status == PUBLISHER_OK)
		status = verify_logical(content, info, progress, state, error);
	if (content)
		fclose(content);
	if (status == PUBLISHER_OK && info->header_size) {
		FILE *header = NULL;
		role = "cached header";
		digest = info->header_sha256;
		status = fetch_object(repositories, count, info, role, digest,
			info->header_size, &header, progress, state, error,
			&fetch, providers ? &providers->header : NULL);
		if (header)
			fclose(header);
	}
	if (error && status != PUBLISHER_OK &&
		status != PUBLISHER_NOT_FOUND) {
		char cause[sizeof(error->message)];
		memcpy(cause, error->message, sizeof(cause));
		cause[sizeof(cause) - 1] = 0;
		snprintf(error->message, sizeof(error->message),
			"Verify %s object %s for '%.*s' version %s: %.*s",
			role, digest, (int)px_utf8_prefix(info->name, 64),
			info->name, info->version,
			(int)px_utf8_prefix(cause, 160), cause);
	}
	if (status == PUBLISHER_OK)
		px_clear(error);
	for (size_t i = 0; owned && i < count; ++i)
		px_packed_clear(owned + i);
	free(owned);
	return status;
}

publisher_status publisher_verify_version(const char *const *repositories,
	size_t count, const publisher_version *version,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	return px_verify_version_cached(repositories, count, version, progress,
		state, error, NULL);
}

publisher_status publisher_verify_exact_version(const char *const *repositories,
	size_t count, const char *name, const char *version,
	publisher_progress_fn progress, void *state,
	publisher_version_providers *out, publisher_error *error)
{
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Provider output is required");
	*out = {SIZE_MAX, SIZE_MAX, SIZE_MAX};
	if ((count && !repositories) ||
	    count > SIZE_MAX / sizeof(pack_repository))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid repository array");
	/* Pin each packed catalog across all three independent searches. */
	auto *packs = (pack_repository *)calloc(count, sizeof(pack_repository));
	if (count && !packs)
		return px_fail(error, PUBLISHER_MEMORY,
			"File pack provider allocation failed");
	publisher_version_providers used = *out;
	publisher_version *metadata = NULL;
	auto status = read_exact_version(repositories, count, name, version,
		progress, state, &metadata, error, packs, &used.metadata);
	if (status == PUBLISHER_OK)
		status = px_verify_version_cached(repositories, count, metadata,
			progress, state, error, packs, &used);
	if (status == PUBLISHER_OK)
		*out = used;
	publisher_version_free(&metadata);
	for (size_t i = 0; i < count; ++i)
		px_packed_clear(packs + i);
	free(packs);
	return status;
}
