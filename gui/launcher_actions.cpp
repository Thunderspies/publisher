#include "launcher_actions.h"
#include "arguments.h"
#include "../launcher/catalog.h"
#include "../src/internal.h"
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>

static bool path_separator(wchar_t c)
{
	return c == L'\\' || c == L'/';
}

static char *legacy_install_path()
{
	const wchar_t key[] = L"Software\\Thunderspy Gaming\\Sweet Tea";
	DWORD bytes = 0;
	LONG read = RegGetValueW(HKEY_CURRENT_USER, key, L"datadir",
		RRF_RT_REG_SZ, nullptr, nullptr, &bytes);
	if (read != ERROR_SUCCESS || bytes < sizeof(wchar_t) ||
	    bytes > 32768 * sizeof(wchar_t) || bytes % sizeof(wchar_t))
		return nullptr;
	auto *path = (wchar_t *)calloc(bytes / sizeof(wchar_t) + 1,
		sizeof(wchar_t));
	if (!path)
		return nullptr;
	read = RegGetValueW(HKEY_CURRENT_USER, key, L"datadir",
		RRF_RT_REG_SZ, nullptr, path, &bytes);
	char *utf8 = nullptr;
	if (read == ERROR_SUCCESS) {
		size_t length = wcslen(path);
		bool drive = length >= 3 && path[1] == L':' &&
			path_separator(path[2]);
		bool unc = length >= 3 && path_separator(path[0]) &&
			path_separator(path[1]);
		if ((drive || unc) && (length + 1) * sizeof(*path) == bytes) {
			const DWORD conversion = WC_ERR_INVALID_CHARS;
			int size = WideCharToMultiByte(CP_UTF8, conversion,
				path, -1, nullptr, 0, nullptr, nullptr);
			if (size > 0)
				utf8 = (char *)malloc((size_t)size);
			if (utf8 && !WideCharToMultiByte(CP_UTF8, conversion,
			    path, -1, utf8, size, nullptr, nullptr)) {
				free(utf8);
				utf8 = nullptr;
			}
		}
	}
	free(path);
	return utf8;
}
#endif

static char *find_legacy_install()
{
#ifdef _WIN32
	char *path = legacy_install_path();
	pl_fs *directory = nullptr;
	if (path && pl_fs_open_install(path, 0, &directory, nullptr) ==
	    PUBLISHER_OK) {
		pl_fs_close(&directory);
		return path;
	}
	free(path);
#endif
	return nullptr;
}

static publisher_status read_legacy_migration(const char *path,
	char **source, publisher_error *error)
{
	*source = nullptr;
	publisher_buffer *bytes = nullptr;
	auto status = px_read_file(path, LAUNCHER_SETTING_CAPACITY - 1,
		nullptr, nullptr, &bytes, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	if (status == PUBLISHER_OK) {
		const char *data = (const char *)publisher_buffer_data(bytes);
		size_t size = publisher_buffer_size(bytes);
		if ((size && memchr(data, '\0', size)) ||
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
	char **source, bool *prompt, publisher_error *error)
{
	*source = nullptr;
	*prompt = false;
	px_clear(error);
	if (!path)
		return PUBLISHER_OK;
	if (!manual) {
		auto status = read_legacy_migration(path, source, error);
		if (status != PUBLISHER_OK)
			return status;
		if (*source) {
			if (!**source) {
				free(*source);
				*source = nullptr;
			}
			return PUBLISHER_OK;
		}
	}
	*source = find_legacy_install();
	*prompt = *source != nullptr;
	return PUBLISHER_OK;
}

publisher_status launcher_save_legacy_migration(const char *path,
	const char *source, publisher_error *error)
{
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
	if (status == PUBLISHER_OK || !unavailable) {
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
		} else if (options.retain_channels && unavailable) {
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
		}
	}
	if (status == PUBLISHER_OK) {
#ifdef _WIN32
		options.skip_install_piggs = true;
#endif
		if (migration)
			options.legacy_install = migration->source;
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
