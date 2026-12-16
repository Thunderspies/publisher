#include "internal.h"
#include "retention.h"
#include "../src/internal.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>

static int separator(char value, int remote)
{
#ifdef _WIN32
	return value == '/' || (!remote && value == '\\');
#else
	(void)remote;
	return value == '/';
#endif
}

/* Only conventional collection paths imply a release repository root. */
static publisher_status collection_path(const char *source,
	const char *collection, const char *extension, char **root, char name[65],
	publisher_error *error)
{
	*root = NULL;
	name[0] = 0;
	int remote = !strncmp(source, "http://", 7) ||
		!strncmp(source, "https://", 8);
	size_t end = remote ? strcspn(source, "?#") : strlen(source);
	size_t file = end;
	while (file && !separator(source[file - 1], remote))
		--file;
	size_t suffix = strlen(extension);
	if (!file || end - file <= suffix ||
	    memcmp(source + end - suffix, extension, suffix))
		return PUBLISHER_OK;
	size_t length = end - file - suffix;
	if (length > 64)
		return PUBLISHER_OK;
	memcpy(name, source + file, length);
	name[length] = 0;
	if (!px_identifier(name)) {
		name[0] = 0;
		return PUBLISHER_OK;
	}
	size_t directory_end = file - 1;
	size_t directory = directory_end;
	while (directory && !separator(source[directory - 1], remote))
		--directory;
	if (directory_end - directory != strlen(collection) ||
	    memcmp(source + directory, collection, strlen(collection))) {
		name[0] = 0;
		return PUBLISHER_OK;
	}
	size_t root_size = directory ? directory - 1 : 0;
	if (directory == 1)
		root_size = 1;
#ifdef _WIN32
	if (!remote && directory == 3 && source[1] == ':')
		root_size = 3;
#endif
	*root = root_size ? (char *)malloc(root_size + 1) : px_strdup(".");
	if (!*root)
		return px_fail(error, PUBLISHER_MEMORY,
			"Source repository allocation failed");
	if (root_size) {
		memcpy(*root, source, root_size);
		(*root)[root_size] = 0;
	}
	return PUBLISHER_OK;
}

bool pl_source_unavailable(publisher_status status,
	const publisher_error *error)
{
	if (!error)
		return false;
	if (status == PUBLISHER_NOT_FOUND)
		return !error->http_status;
	if (status != PUBLISHER_NETWORK)
		return false;
	if (error->http_status == 408 || error->http_status == 429 ||
	    (error->http_status >= 500 && error->http_status <= 599))
		return true;
	if (error->http_status && error->http_status / 100 != 2)
		return false;
	switch (error->native_code) {
	case CURLE_COULDNT_RESOLVE_PROXY:
	case CURLE_COULDNT_RESOLVE_HOST:
	case CURLE_COULDNT_CONNECT:
	case CURLE_OPERATION_TIMEDOUT:
	case CURLE_SEND_ERROR:
	case CURLE_RECV_ERROR:
	case CURLE_GOT_NOTHING:
		return true;
	default:
		return false;
	}
}

static publisher_status read_channel_snapshot(const pl_options *options,
	const char *repository, const char *release, const char *digest,
	pl_fs *retention, publisher_release **out, publisher_error *error)
{
	if (*digest && retention && options->channel_cache) {
		char source[65];
		publisher_error ignored = {};
		if (pl_play_source_digest(options->source, source, &ignored) ==
		    PUBLISHER_OK)
			pl_retained_release(retention, options->retained_key,
				out, &ignored, options->channel_cache, source,
				digest);
		if (*out && !strcmp(release,
				publisher_release_info_get(*out)->name))
			return PUBLISHER_OK;
		publisher_release_free(out);
	}
	auto status = publisher_read_release(repository, release,
		options->progress, options->state, out, error);
	if (status != PUBLISHER_OK || !*digest)
		return status;

	publisher_buffer *canonical = NULL;
	status = publisher_release_encode(publisher_release_info_get(*out),
		&canonical, error);
	char actual[65];
	if (status == PUBLISHER_OK)
		status = px_hash(canonical->data, canonical->size, actual,
			error);
	publisher_buffer_free(&canonical);
	if (status == PUBLISHER_OK && strcmp(digest, actual))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Snapshot digest mismatch");
	return status;
}

publisher_status pl_read_source(const pl_options *options,
	publisher_release **out, publisher_error *error,
	char selected_release[65], pl_fs *retention, char selected_digest[65])
{
	px_clear(error);
	if (selected_release)
		selected_release[0] = 0;
	if (selected_digest)
		selected_digest[0] = 0;
	if (out)
		*out = NULL;
	if (!out || !options || !options->source || !*options->source)
		return px_fail(error, PUBLISHER_INVALID,
			"A snapshot or channel document is required");
	publisher_buffer *bytes = NULL;
	publisher_status status = px_progress(options->progress, options->state,
		"metadata", options->source, 0, 0, error);
	if (status == PUBLISHER_OK)
		status = px_read_document(options->source, PX_RELEASE_LIMIT,
			options->progress, options->state, &bytes, error);
	bool binary = status == PUBLISHER_OK &&
		px_snapshot_binary(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes));
	yyjson_doc *document = status == PUBLISHER_OK && !binary ?
		yyjson_read((const char *)publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), 0) : NULL;
	yyjson_val *root = document ? yyjson_doc_get_root(document) : NULL;
	yyjson_val *schema = yyjson_obj_get(root, "schema");
	const char *text = yyjson_get_str(schema);
	int channel = text && strlen(text) == yyjson_get_len(schema) &&
		(!strcmp(text, "publisher.channel/1") ||
		 !strcmp(text, "publisher.channel/2"));
	int snapshot = binary ||
		(text && strlen(text) == yyjson_get_len(schema) &&
		 !strcmp(text, "publisher.release/1"));
	if (status == PUBLISHER_OK && !channel && !snapshot)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Source is not a supported snapshot or channel");
	if (status == PUBLISHER_OK &&
	    options->source_kind == PL_SOURCE_CHANNEL && !channel)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Indexed channel does not contain a channel document");
	if (status == PUBLISHER_OK &&
	    options->source_kind == PL_SOURCE_SNAPSHOT && !snapshot)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Indexed snapshot must contain a snapshot document");
	if (status == PUBLISHER_OK && channel &&
	    publisher_buffer_size(bytes) > PX_METADATA_LIMIT)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Channel metadata exceeds its size limit");
	yyjson_doc_free(document);
	char *inferred = NULL;
	char name[65];
	if (status == PUBLISHER_OK)
		status = collection_path(options->source,
			channel ? "channels" : "snapshots",
			channel ? ".json" : ".bin", &inferred, name, error);
	publisher_buffer *release_name = NULL;
	if (status == PUBLISHER_OK && snapshot) {
		status = publisher_release_decode(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), out, error);
		if (status == PUBLISHER_OK && *name &&
		    strcmp(name, publisher_release_info_get(*out)->name))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Release name does not match the requested "
				"snapshot");
	}
	char digest[65] = {};
	if (status == PUBLISHER_OK && channel)
		status = px_decode_channel(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), &release_name, error,
			digest);
	if (status == PUBLISHER_OK)
		status = px_progress(options->progress, options->state,
			"metadata", options->source,
			publisher_buffer_size(bytes),
			publisher_buffer_size(bytes), error);
	if (status == PUBLISHER_OK && channel) {
		if (selected_release)
			snprintf(selected_release, 65, "%s",
				(const char *)publisher_buffer_data(
					release_name));
		if (selected_digest)
			memcpy(selected_digest, digest, 65);
		const char *repository = options->release_root ?
			options->release_root : inferred;
		if (!repository || !*repository)
			status = px_fail(error, PUBLISHER_INVALID,
				"A channel outside channels/NAME.json requires "
				"--release-root");
		else
			status = read_channel_snapshot(options, repository,
				(const char *)release_name->data, digest,
				retention, out, error);
	}
	if (status != PUBLISHER_OK)
		publisher_release_free(out);
	free(inferred);
	publisher_buffer_free(&release_name);
	publisher_buffer_free(&bytes);
	return status;
}
