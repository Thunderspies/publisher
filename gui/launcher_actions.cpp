#include "launcher_actions.h"
#include "arguments.h"
#include "../launcher/catalog.h"
#include "../src/internal.h"
#include <stdlib.h>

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
	bool repair, pl_work_progress_fn work_progress, pl_play_record *play)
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
