#include "launcher_actions.h"
#include "arguments.h"
#include "../launcher/catalog.h"
#include "../src/internal.h"
#include <stdlib.h>
#include <SDL3/SDL_stdinc.h>
#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>

static char *legacy_drive_path(const wchar_t *path)
{
	if (!*path || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/'))
		return nullptr;
	const DWORD flags = WC_ERR_INVALID_CHARS;
	int size = WideCharToMultiByte(CP_UTF8, flags, path, -1, nullptr, 0,
		nullptr, nullptr);
	if (size <= 0 || size > LAUNCHER_SETTING_CAPACITY)
		return nullptr;
	char *utf8 = (char *)malloc((size_t)size);
	if (utf8 && !WideCharToMultiByte(CP_UTF8, flags, path, -1, utf8, size,
	    nullptr, nullptr)) {
		free(utf8);
		return nullptr;
	}
	return utf8;
}

static char *legacy_install_path(const wchar_t *value)
{
	const wchar_t key[] = L"Software\\Thunderspy Gaming\\Sweet Tea";
	DWORD bytes = 0;
	LONG read = RegGetValueW(HKEY_CURRENT_USER, key, value,
		RRF_RT_REG_SZ, nullptr, nullptr, &bytes);
	if (read != ERROR_SUCCESS || bytes < sizeof(wchar_t) ||
	    bytes > 32768 * sizeof(wchar_t) || bytes % sizeof(wchar_t))
		return nullptr;
	auto *path = (wchar_t *)calloc(bytes / sizeof(wchar_t) + 1,
		sizeof(wchar_t));
	if (!path)
		return nullptr;
	read = RegGetValueW(HKEY_CURRENT_USER, key, value,
		RRF_RT_REG_SZ, nullptr, path, &bytes);
	char *utf8 = nullptr;
	if (read == ERROR_SUCCESS &&
	    (wcslen(path) + 1) * sizeof(*path) == bytes)
		utf8 = legacy_drive_path(path);
	free(path);
	return utf8;
}

static char *legacy_default_path()
{
	/* Qt DataLocation when the player never saved a custom datadir. */
	wchar_t *folder = nullptr;
	HRESULT result = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0,
		nullptr, &folder);
	char *base = SUCCEEDED(result) ? legacy_drive_path(folder) : nullptr;
	CoTaskMemFree(folder);
	char *path = base ? px_join(base, "Thunderspy Gaming/Sweet Tea") :
		nullptr;
	free(base);
	return path;
}

#endif

static bool has_legacy_files(pl_fs *directory, bool configured)
{
	bool found = false;
	auto visit = [](const char *name, int kind, void *state) -> int {
		const char *ext = strrchr(name, '.');
		if (kind != 1 || !ext || SDL_strcasecmp(ext, ".pigg"))
			return 1;
		*(bool *)state = true;
		return 0;
	};
	pl_fs_list(directory, "piggs", visit, &found, nullptr);
	if (found || !configured)
		return found;
	/* A partial download may have loose files only. */
	int kind = 0;
	char *path = px_join(pl_fs_path(directory), pl_private_directory);
	pl_fs *private_fs = nullptr;
	if (path)
		pl_fs_open_sidecar(path, 0, &private_fs, nullptr);
	free(path);
	if (private_fs) {
		pl_fs_close(&private_fs);
		return false;
	}
	const char *names[] = {"cg.dll", "cgGL.dll", "Thunderspy.exe",
		"Thunderspy.glsl.exe", "Rebirth.exe"};
	for (const char *name : names) {
		if (pl_fs_stat(directory, name, &kind, nullptr, nullptr) ==
		    PUBLISHER_OK && kind == 1)
			return true;
	}
	return false;
}

static char *legacy_candidate(const char *path, bool configured)
{
	pl_fs *directory = nullptr;
	if (!path || !*path || pl_fs_open_install(path, 0, &directory,
	    nullptr) != PUBLISHER_OK)
		return nullptr;
	const char *root = pl_fs_path(directory);
	size_t length = strlen(root);
	char *source = nullptr;
	if (length > 3 && length < LAUNCHER_SETTING_CAPACITY &&
	    has_legacy_files(directory, configured))
		source = px_strdup(root);
	pl_fs_close(&directory);
	return source;
}

static char *find_legacy_install(const char *install)
{
	char *source = legacy_candidate(install, false);
	if (source)
		return source;
#ifdef _WIN32
	const wchar_t *settings[] = {L"datadir", L"oldDir"};
	for (const wchar_t *value : settings) {
		char *path = legacy_install_path(value);
		source = legacy_candidate(path, true);
		free(path);
		if (source)
			return source;
	}
	char *path = legacy_default_path();
	source = legacy_candidate(path, false);
	free(path);
	return source;
#else
	return nullptr;
#endif
}

bool launcher_same_install(const char *source, const char *install)
{
	pl_fs *a = nullptr, *b = nullptr;
	char first[128], second[128];
	bool same = source && *source && install && *install &&
		pl_fs_open_install(source, 0, &a, nullptr) == PUBLISHER_OK &&
		pl_fs_open_install(install, 0, &b, nullptr) == PUBLISHER_OK &&
		pl_fs_identity(a, first, nullptr) == PUBLISHER_OK &&
		pl_fs_identity(b, second, nullptr) == PUBLISHER_OK &&
		!strcmp(first, second);
	pl_fs_close(&a);
	pl_fs_close(&b);
	return same;
}

/* Permission to borrow files never grants permission to move them. */
static const char in_place_prefix[] = "in-place\n";

static publisher_status read_legacy_migration(const char *path,
	char **source, bool *in_place, publisher_error *error)
{
	*source = nullptr;
	publisher_buffer *bytes = nullptr;
	auto status = px_read_file(path,
		LAUNCHER_SETTING_CAPACITY + sizeof(in_place_prefix),
		nullptr, nullptr, &bytes, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	if (status == PUBLISHER_OK) {
		const char *data = (const char *)publisher_buffer_data(bytes);
		size_t size = publisher_buffer_size(bytes);
		size_t prefix = sizeof(in_place_prefix) - 1;
		if (size > prefix && !memcmp(data, in_place_prefix, prefix)) {
			*in_place = true;
			data += prefix;
			size -= prefix;
		}
		if (size >= LAUNCHER_SETTING_CAPACITY ||
		    (size && memchr(data, '\0', size)) ||
		    px_utf8_prefix(data, size) != size) {
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid Sweet Tea migration preference.");
		} else {
			*source = (char *)calloc(size + 1, 1);
			if (!*source)
				status = px_fail(error, PUBLISHER_MEMORY,
					"Cannot read migration preference.");
			else if (size)
				memcpy(*source, data, size);
		}
	}
	publisher_buffer_free(&bytes);
	return status;
}

publisher_status launcher_check_legacy_migration(const char *path, bool manual,
	char **source, bool *prompt, publisher_error *error,
	const char *install, bool *in_place)
{
	*source = nullptr;
	*prompt = false;
	*in_place = false;
	px_clear(error);
	if (!path)
		return PUBLISHER_OK;
	if (!manual) {
		auto status = read_legacy_migration(path, source, in_place,
			error);
		if (status != PUBLISHER_OK)
			return status;
		if (*source) {
			if (!**source) {
				free(*source);
				*source = nullptr;
			} else {
				bool same = launcher_same_install(*source,
					install);
				*prompt = same && !*in_place;
				*in_place = same;
			}
			return PUBLISHER_OK;
		}
	}
	*source = find_legacy_install(install);
	*prompt = *source != nullptr;
	*in_place = launcher_same_install(*source, install);
	return PUBLISHER_OK;
}

publisher_status launcher_save_legacy_migration(const char *path,
	const char *source, publisher_error *error, bool in_place)
{
	if (source && *source && in_place) {
		char saved[LAUNCHER_SETTING_CAPACITY + sizeof(in_place_prefix)];
		int size = snprintf(saved, sizeof(saved), "%s%s",
			in_place_prefix, source);
		if (size < 0 || (size_t)size >= sizeof(saved))
			return px_fail(error, PUBLISHER_INVALID,
				"Sweet Tea path is too long");
		return px_write(path, saved, size, 1, nullptr, nullptr, error);
	}
	if (source)
		return px_write(path, source, strlen(source), 1, nullptr,
			nullptr, error);
	auto status = px_remove(path, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	return status;
}

publisher_status launcher_read_catalog(const launcher_settings *settings,
	publisher_progress_fn progress, void *state, pl_catalog *out,
	bool *cached, publisher_error *error, pl_work_progress_fn work_progress)
{
	if (!settings || !out || !cached)
		return px_fail(error, PUBLISHER_INVALID,
			"Settings and catalog outputs are required.");
	*cached = false;
	const auto *indexes = (const char *const *)settings->indexes;
	publisher_error live = {};
	bool unavailable = false;
	bool has_install = settings->install_path && *settings->install_path;
	auto status = pl_catalog_read(indexes, settings->index_count,
		progress, state, out, &live, has_install ? &unavailable : NULL,
		work_progress);
	if (status == PUBLISHER_OK || !unavailable ||
	    settings->overlays.count) {
		if (error)
			*error = live;
		return status;
	}
	pl_catalog_free(out);
	auto local = pl_read_retained_channels(settings->install_path, indexes,
		settings->index_count, &out->index, error);
	if (local == PUBLISHER_NOT_FOUND || local == PUBLISHER_UNSUPPORTED ||
	    (local == PUBLISHER_OK && !out->index.channel_count)) {
		pl_catalog_free(out);
		if (error)
			*error = live;
		return status;
	}
	if (local != PUBLISHER_OK)
		return local;
	out->channels = (pl_channel_card *)calloc(out->index.channel_count,
		sizeof(*out->channels));
	if (!out->channels) {
		pl_catalog_free(out);
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate cached channel list.");
	}
	*cached = true;
	return PUBLISHER_OK;
}

publisher_status launcher_update_channel(const launcher_settings *settings,
	const char *alias, const char *observed_source,
	const char *display_name, publisher_progress_fn progress, void *state,
	publisher_error *error, bool cached, bool *used_cache,
	bool repair, pl_work_progress_fn work_progress, pl_play_record *play,
	const launcher_legacy_migration *migration)
{
	px_clear(error);
	if (used_cache)
		*used_cache = false;
	if (!settings || !settings->install_path || !*settings->install_path ||
		!alias || !*alias || !observed_source || !*observed_source)
		return px_fail(error, PUBLISHER_INVALID,
			"Choose a channel and install path before updating.");
	pl_options options = {};
	options.install = settings->install_path;
	options.repair = repair;
	options.progress = progress;
	options.work_progress = work_progress;
	options.state = state;
	options.source_kind = PL_SOURCE_CHANNEL;
	if (cached && settings->overlays.count)
		return px_fail(error, PUBLISHER_CONFLICT,
			"Overlays require live sources. Refresh channels.");
	if (settings->overlays.index_count)
		options.overlays = &settings->overlays;
	const auto *indexes = (const char *const *)settings->indexes;
	pl_channel_cache cache = {};
	auto status = pl_select_channel_cache(&options, indexes,
		settings->index_count, alias, &cache, error);
	if (status != PUBLISHER_OK)
		return status;
	pl_index index = {};
	const pl_index_entry *selected = nullptr;
	const char **repositories = nullptr;
	char digest[65];
	publisher_error live = {};
	if (!cached) {
		bool unavailable = false;
		status = pl_read_indexes(indexes, settings->index_count,
			progress, state, &index, &live,
			options.retain_channels ? &unavailable : nullptr);
		if (status == PUBLISHER_OK) {
			for (size_t i = 0; i < index.channel_count; ++i) {
				const auto &entry = index.channels[i];
				if (!strcmp(entry.name, alias)) {
					selected = &entry;
					options.source = entry.location;
					break;
				}
			}
			if (!options.source || strcmp(options.source,
			    observed_source))
				status = px_fail(error, PUBLISHER_CONFLICT,
					"Selected channel changed. "
					"Refresh channels first.");
		} else if (options.retain_channels && unavailable &&
			   !settings->overlays.count) {
			status = pl_play_source_digest(observed_source, digest,
				error);
			observed_source = digest;
			cached = true;
		} else if (error) {
			*error = live;
		}
	}
	if (status == PUBLISHER_OK) {
		options.offline = cached;
		if (cached)
			options.source = observed_source;
		else {
			status = pl_index_repositories(&index, selected,
				nullptr, 0, &repositories,
				&options.repository_count, error);
			options.repositories = repositories;
			options.shared_repository_count =
				index.repository_count;
		}
	}
	if (status == PUBLISHER_OK) {
		options.skip_install_piggs = true;
		if (migration && migration->source) {
			options.legacy_install = migration->source;
			options.adopt_legacy = migration->in_place;
		}
		pl_result result = {};
		status = pl_update(&options, alias, display_name, &result,
			error, play);
		if (status == PUBLISHER_OK && used_cache)
			*used_cache = result.cached;
		if (status == PUBLISHER_NOT_FOUND &&
		    live.status != PUBLISHER_OK) {
			status = live.status;
			if (error)
				*error = live;
		}
		if (status == PUBLISHER_OK && options.legacy_install &&
		    migration->preferences)
			status = launcher_save_legacy_migration(
				migration->preferences, "", error);
	}
	free(repositories);
	pl_index_free(&index);
	return status;
}

publisher_status launcher_play_installed(const launcher_settings *settings,
	const pl_play_record *expected, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	px_clear(error);
	if (!settings || !settings->install_path || !*settings->install_path ||
		!expected)
		return px_fail(error, PUBLISHER_INVALID,
			"An installed channel is required to play.");
	char digest[65];
	auto checked = pl_overlay_digest(&settings->overlays, digest, error);
	if (checked != PUBLISHER_OK)
		return checked;
	if (strcmp(digest, expected->overlay_digest))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Update to apply overlays before playing.");
	char **arguments = nullptr;
	size_t count = 0;
	size_t offset = 0;
	publisher_status status = gui_arguments_parse(
		settings->arguments ? settings->arguments : "", &arguments,
		&count, &offset, error);
	const char *wine_runner = nullptr;
#ifdef __linux__
	wine_runner = settings->wine_runner && *settings->wine_runner
		? settings->wine_runner : "wine";
#endif
	if (status == PUBLISHER_OK)
		status = pl_play(settings->install_path, expected,
			(const char *const *)arguments, count, wine_runner,
			progress, state, error);
	gui_arguments_free(&arguments, &count);
	return status;
}
