#include "launcher_self_update.h"
#include "../src/internal.h"
#include "../src/low_level.hpp"
#include <SDL3/SDL.h>
#include <curl/curl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static const char release_api[] =
	"https://api.github.com/repos/Thunderspies/publisher/releases/";
static const char installer_name[] = "Sweet-Tea-x64.msi";
static constexpr uint64_t metadata_limit = 2u * 1024 * 1024;
static constexpr uint64_t installer_limit = 2u * 1024 * 1024 * 1024;

struct update_transfer {
	CURL *curl;
	FILE *file;
	SDL_IOStream *memory;
	publisher_progress_fn progress;
	publisher_error *error;
	void *state;
	uint64_t limit;
	uint64_t received;
	publisher_status status;
};

static bool parse_version(const char *text, uint64_t parts[3])
{
	if (!text)
		return false;
	for (size_t i = 0; i < 3; ++i) {
		if (*text < '0' || *text > '9' ||
		    (*text == '0' && text[1] >= '0' && text[1] <= '9'))
			return false;
		uint64_t value = 0;
		do {
			unsigned digit = *text++ - '0';
			if (value > (UINT64_MAX - digit) / 10)
				return false;
			value = value * 10 + digit;
		} while (*text >= '0' && *text <= '9');
		parts[i] = value;
		if (i < 2 && *text++ != '.')
			return false;
	}
	return !*text;
}

static bool newer_version(const uint64_t latest[3], const uint64_t current[3])
{
	for (size_t i = 0; i < 3; ++i)
		if (latest[i] != current[i])
			return latest[i] > current[i];
	return false;
}

static const char *json_text(yyjson_val *object, const char *key)
{
	yyjson_val *value = yyjson_obj_get(object, key);
	const char *text = yyjson_get_str(value);
	return text && strlen(text) == yyjson_get_len(value) ? text : nullptr;
}

static publisher_status read_installer(yyjson_val *root, const char *version,
	launcher_self_update *out, publisher_error *error)
{
	yyjson_val *assets = yyjson_obj_get(root, "assets");
	size_t index, count;
	yyjson_val *asset;
	yyjson_arr_foreach(assets, index, count, asset) {
		const char *name = json_text(asset, "name");
		const char *state = json_text(asset, "state");
		if (!name || strcmp(name, installer_name) ||
		    !state || strcmp(state, "uploaded"))
			continue;
		yyjson_val *asset_id = yyjson_obj_get(asset, "id");
		yyjson_val *asset_size = yyjson_obj_get(asset, "size");
		uint64_t id = yyjson_get_uint(asset_id);
		uint64_t size = yyjson_get_uint(asset_size);
		const char *digest = json_text(asset, "digest");
		if (!yyjson_is_uint(asset_id) || !id ||
		    !yyjson_is_uint(asset_size) || !size ||
		    size > installer_limit || !digest ||
		    strncmp(digest, "sha256:", 7) ||
		    !px_digest_valid(digest + 7, 64))
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid launcher installer metadata.");
		out->asset_id = id;
		out->size = size;
		memcpy(out->version, version, strlen(version) + 1);
		memcpy(out->sha256, digest + 7, sizeof(out->sha256));
		return PUBLISHER_OK;
	}
	return px_fail(error, PUBLISHER_NOT_FOUND,
		"The latest release has no Sweet Tea x64 installer.");
}

static publisher_status read_release(const char *data, size_t size,
	const uint64_t current[3], launcher_self_update *out,
	publisher_error *error)
{
	yyjson_read_err parse_error = {};
	yyjson_doc *document = yyjson_read_opts((char *)data, size, 0, nullptr,
		&parse_error);
	yyjson_val *root = yyjson_doc_get_root(document);
	yyjson_val *draft = yyjson_obj_get(root, "draft");
	yyjson_val *prerelease = yyjson_obj_get(root, "prerelease");
	const char *tag = json_text(root, "tag_name");
	uint64_t latest[3];
	publisher_status status = PUBLISHER_OK;
	if (parse_error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate launcher release metadata.");
	else if (!yyjson_is_bool(draft) || !yyjson_is_bool(prerelease) || !tag)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid launcher release metadata.");
	else if (!yyjson_get_bool(draft) && !yyjson_get_bool(prerelease)) {
		if (tag[0] != 'v' || !parse_version(tag + 1, latest))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid launcher release version.");
		else if (newer_version(latest, current))
			status = read_installer(root, tag + 1, out, error);
	}
	yyjson_doc_free(document);
	return status;
}

static bool read_authorization(char *header, DWORD capacity)
{
	static const char prefix[] = "Authorization: Bearer ";
	memcpy(header, prefix, sizeof(prefix));
	char *token = header + sizeof(prefix) - 1;
	capacity -= sizeof(prefix) - 1;
	SetLastError(ERROR_SUCCESS);
	DWORD length = GetEnvironmentVariableA("GH_TOKEN", token, capacity);
	if (!length && GetLastError() == ERROR_ENVVAR_NOT_FOUND) {
		DWORD bytes = capacity;
		LSTATUS status = RegGetValueA(HKEY_CURRENT_USER, "Environment",
			"GH_TOKEN", RRF_RT_REG_SZ, nullptr, token, &bytes);
		if (status == ERROR_SUCCESS)
			length = (DWORD)strlen(token);
		else if (status != ERROR_FILE_NOT_FOUND &&
			 status != ERROR_PATH_NOT_FOUND)
			return false;
	}
	if (!length)
		*header = 0;
	return length < capacity && strspn(token,
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
		"0123456789_-.") == length;
}

static size_t write_response(char *data, size_t size, size_t count, void *state)
{
	auto *transfer = (update_transfer *)state;
	size_t bytes = size * count;
	long response = 0;
	curl_easy_getinfo(transfer->curl, CURLINFO_RESPONSE_CODE, &response);
	if (response != 200)
		return bytes;
	if (bytes > transfer->limit - transfer->received) {
		transfer->status = px_fail(transfer->error, PUBLISHER_INTEGRITY,
			"GitHub sent more update data than expected.");
		return 0;
	}
	size_t saved = transfer->file ? fwrite(data, 1, bytes, transfer->file)
		: SDL_WriteIO(transfer->memory, data, bytes);
	if (saved != bytes)
		transfer->status = transfer->file
			? px_fail(transfer->error, PUBLISHER_IO,
				"Cannot write the downloaded installer.")
			: px_fail(transfer->error, PUBLISHER_MEMORY,
				"Cannot allocate launcher release metadata.");
	transfer->received += saved;
	return saved;
}

static int transfer_progress(void *state, curl_off_t, curl_off_t, curl_off_t,
	curl_off_t)
{
	auto *transfer = (update_transfer *)state;
	return px_progress(transfer->progress, transfer->state, "transfer",
		transfer->file ? installer_name : "launcher release",
		transfer->received, transfer->file ? transfer->limit : 0,
		nullptr) != PUBLISHER_OK;
}

static CURLcode request(update_transfer *transfer, const char *url,
	curl_slist *headers, bool redirect, long *response)
{
	CURL *curl = transfer->curl;
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "Publisher Launcher");
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
	curl_easy_setopt(curl, CURLOPT_DISALLOW_USERNAME_IN_URL, 1L);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, redirect ? 1L : 0L);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, transfer->file ? 300L : 15L);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_response);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, transfer);
	curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, transfer_progress);
	curl_easy_setopt(curl, CURLOPT_XFERINFODATA, transfer);
	curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
	CURLcode result = curl_easy_perform(curl);
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, response);
	return result;
}

static publisher_status fetch_update(update_transfer *transfer, const char *url,
	long *response, publisher_error *error)
{
	static const CURLcode initialized = curl_global_init(
		CURL_GLOBAL_DEFAULT);
	transfer->curl = initialized == CURLE_OK ? curl_easy_init() : nullptr;
	if (!transfer->curl)
		return px_fail(error, PUBLISHER_NETWORK,
			"Cannot initialize the launcher update connection.");
	char auth[1024] = {};
	if (!read_authorization(auth, sizeof(auth))) {
		SecureZeroMemory(auth, sizeof(auth));
		curl_easy_cleanup(transfer->curl);
		return px_fail(error, PUBLISHER_INVALID,
			"GH_TOKEN is not a valid GitHub access token.");
	}
	char octet[] = "Accept: application/octet-stream";
	char json[] = "Accept: application/vnd.github+json";
	char api[] = "X-GitHub-Api-Version: 2022-11-28";
	curl_slist authorization = {auth, nullptr};
	curl_slist api_version = {api, *auth ? &authorization : nullptr};
	curl_slist accept = {transfer->file ? octet : json, &api_version};
	transfer->error = error;
	CURLcode code = request(transfer, url, &accept, false, response);
	curl_easy_setopt(transfer->curl, CURLOPT_HTTPHEADER, nullptr);
	SecureZeroMemory(auth, sizeof(auth));
	/* The asset CDN receives a fresh request without GitHub credentials. */
	if (code == CURLE_OK && transfer->file && *response >= 300 &&
	    *response < 400) {
		char *location = nullptr;
		curl_easy_getinfo(transfer->curl, CURLINFO_REDIRECT_URL,
			&location);
		if (location) {
			char *redirect = px_strdup(location);
			if (redirect) {
				code = request(transfer, redirect, nullptr,
					true, response);
				free(redirect);
			} else {
				code = CURLE_OUT_OF_MEMORY;
			}
		}
	}
	curl_easy_cleanup(transfer->curl);
	if (transfer->status != PUBLISHER_OK)
		return transfer->status;
	if (code == CURLE_ABORTED_BY_CALLBACK)
		return px_fail(error, PUBLISHER_CANCELLED,
			"Operation cancelled.");
	if (code != CURLE_OK) {
		publisher_status status = code == CURLE_OUT_OF_MEMORY
			? PUBLISHER_MEMORY : PUBLISHER_NETWORK;
		px_fail(error, status, curl_easy_strerror(code));
		if (error)
			error->native_code = (int)code;
		return status;
	}
	return PUBLISHER_OK;
}

static publisher_status unexpected_status(long response, publisher_error *error)
{
	char message[96];
	snprintf(message, sizeof(message), "GitHub returned HTTP %ld.",
		response);
	publisher_status status = px_fail(error, PUBLISHER_NETWORK, message);
	if (error)
		error->http_status = response;
	return status;
}

publisher_status launcher_self_update_check(const char *current_version,
	publisher_progress_fn progress, void *state, launcher_self_update *out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = {};
	uint64_t current[3];
	if (!out || !parse_version(current_version, current))
		return px_fail(error, PUBLISHER_INVALID,
			"The installed launcher version is invalid.");
	update_transfer transfer = {};
	transfer.memory = SDL_IOFromDynamicMem();
	if (!transfer.memory)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate launcher release metadata.");
	transfer.limit = metadata_limit;
	transfer.progress = progress;
	transfer.state = state;
	char url[sizeof(release_api) + sizeof("latest") - 1];
	snprintf(url, sizeof(url), "%slatest", release_api);
	long response = 0;
	auto status = fetch_update(&transfer, url, &response, error);
	if (status == PUBLISHER_OK && response == 200) {
		SDL_PropertiesID props = SDL_GetIOProperties(transfer.memory);
		const char *data = (const char *)SDL_GetPointerProperty(props,
			SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr);
		status = read_release(data, (size_t)transfer.received, current,
			out, error);
	} else if (status == PUBLISHER_OK && response != 404) {
		status = unexpected_status(response, error);
	}
	SDL_CloseIO(transfer.memory);
	return status;
}

publisher_status launcher_self_update_download(
	const launcher_self_update *update, FILE *output,
	publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	px_clear(error);
	if (!update || !update->asset_id || !update->size ||
	    update->size > installer_limit || !output ||
	    !px_digest_valid(update->sha256, 64))
		return px_fail(error, PUBLISHER_INVALID,
			"The launcher installer is invalid.");
	update_transfer transfer = {};
	transfer.file = output;
	transfer.progress = progress;
	transfer.state = state;
	transfer.limit = update->size;
	char url[sizeof(release_api) + sizeof("assets/") + 20];
	snprintf(url, sizeof(url), "%sassets/%" PRIu64, release_api,
		update->asset_id);
	long response = 0;
	auto status = fetch_update(&transfer, url, &response, error);
	if (status != PUBLISHER_OK)
		return status;
	if (response != 200)
		return unexpected_status(response, error);
	status = px_hash_stream(output, update->size, update->sha256, progress,
		state, error);
	if (status != PUBLISHER_OK && status != PUBLISHER_CANCELLED)
		px_error_context(error, "Verify downloaded installer", nullptr);
	return status;
}
