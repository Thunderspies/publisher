#include "../cli/log.h"
#include "launcher.h"
#include "defaults.h"
#include "launcher_actions.h"
#include "launcher_menu.h"
#include "renderer.h"
#include "../launcher/catalog.h"
#include "../launcher/overlay.h"
#include "../src/internal.h"
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
#include "launcher_self_update.h"
#include "launcher_update_windows.h"
#endif

enum catalog_task { CATALOG_READ, CATALOG_NAME, CATALOG_ICON };
enum install_task {
	INSTALL_READ, INSTALL_UPDATE, INSTALL_REPAIR, INSTALL_DISCARD,
	INSTALL_PLAY
};

struct launcher_task {
	SDL_Thread *thread;
	SDL_AtomicInt cancelled;
	SDL_AtomicInt done;
	SDL_AtomicInt progress;
	publisher_error error;
};

struct catalog_work {
	launcher_task task;
	catalog_task kind;
	launcher_settings settings;
	size_t row;
	char *url;
	pl_catalog result;
	bool cached;
	publisher_buffer *asset;
};

struct overlay_work {
	launcher_task task;
	launcher_settings settings;
	launcher_overlay_index *indexes;
	size_t channels;
	launcher_overlay_name *pending;
	const publisher_channel_display *display;
	publisher_buffer *result;
};

struct install_work {
	launcher_task task;
	install_task kind;
	const launcher_settings *settings;
	const pl_play_record *expected;
	char *source;
	char *alias;
	char *display_name;
	char *legacy_install;
	bool in_place;
	const char *migration_preferences;
	bool cached;
	bool used_cache;
	pl_play_record result;
	bool result_valid;
	bool pending;
};

#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
enum self_update_stage {
	SELF_UPDATE_CHECK, SELF_UPDATE_DOWNLOAD, SELF_UPDATE_READY
};

struct self_update_work {
	launcher_task task;
	self_update_stage stage;
	bool manual;
	launcher_self_update release;
	launcher_update_file update_file;
};
#endif

struct channel_assets {
	publisher_buffer *name;
	SDL_Texture *icon;
	uint64_t name_due;
	uint64_t icon_due;
	publisher_error name_error;
	publisher_error icon_error;
};

struct migration_prompt {
	char *source;
	launcher_command action;
	char channel[65];
	int dont_ask;
	bool in_place;
	bool dismiss;
};

struct launcher_window {
	publisher_gui_renderer render;
	launcher_settings settings;
	launcher_settings draft;
	char *preferences;
	char *migration_preferences;
	migration_prompt migration;
	bool suggested_install;
	char *about_path;
	bool about;
	bool dismiss_about;
	bool refresh_key;
	bool pending;
	char index[LAUNCHER_SETTING_CAPACITY];
	char path[LAUNCHER_SETTING_CAPACITY];
	char arguments[LAUNCHER_SETTING_CAPACITY];
	char wine[LAUNCHER_SETTING_CAPACITY];
	char selected[65];
	int options;
	bool editing_overlays;
	bool load_order;
	bool load_pending;
	size_t overlay_choice;
	bool overlays_changed;
	int closing;
	int refresh;
	bool offline_selected;
	bool selected_explicitly;
	bool cached_catalog;
	bool installed_from_cache;
	pl_catalog catalog;
	channel_assets *assets;
	pl_play_record installed;
	size_t installed_row;
	catalog_work fetch;
	overlay_work picker;
	install_work install;
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	self_update_work self_update;
#endif
	publisher_error catalog_error;
	publisher_error install_error;
	publisher_error options_error;
};

static const char *text(const char *value)
{
	return value ? value : "";
}

static int working(const launcher_task *task)
{
	return task->thread != nullptr;
}

static void cancel(launcher_task *task)
{
	if (working(task))
		SDL_SetAtomicInt(&task->cancelled, 1);
}

enum { PROGRESS_SCALE = 1000 };

static void report_work(uint64_t completed, uint64_t total, void *state)
{
	auto *task = (launcher_task *)state;
	/* Zero is indeterminate. Publish the whole display state at once. */
	int value = total ? 1 + (int)(PROGRESS_SCALE *
		((double)SDL_min(completed, total) / total)) : 0;
	SDL_SetAtomicInt(&task->progress, value);
}

static int keep_working(const publisher_progress *, void *state)
{
	auto *task = (launcher_task *)state;
	return !SDL_GetAtomicInt(&task->cancelled);
}

static int track_progress(const publisher_progress *event, void *state)
{
	report_work(event->completed, event->total, state);
	return keep_working(event, state);
}

static bool completed(launcher_task *task)
{
	if (!working(task) || !SDL_GetAtomicInt(&task->done))
		return false;
	SDL_WaitThread(task->thread, nullptr);
	task->thread = nullptr;
	return true;
}

static bool updating_launcher(const launcher_window *app)
{
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	return app->self_update.stage != SELF_UPDATE_CHECK;
#else
	(void)app;
	return false;
#endif
}

static bool workers_running(const launcher_window *app)
{
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	if (working(&app->self_update.task))
		return true;
#endif
	return working(&app->fetch.task) || working(&app->install.task) ||
		working(&app->picker.task);
}

#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
static int track_launcher_download(const publisher_progress *event, void *state)
{
	/* Download and hash the same bytes, then close the staged file. */
	uint64_t offset = !strcmp(event->phase, "hash") ? event->total : 0;
	report_work(offset + event->completed, 2 * event->total + 1, state);
	return keep_working(event, state);
}

static int SDLCALL update_launcher(void *state)
{
	cli_enable_logging();
	auto *work = (self_update_work *)state;
	launcher_task *task = &work->task;
	if (work->stage == SELF_UPDATE_CHECK) {
		launcher_self_update_check(PUBLISHER_LAUNCHER_VERSION,
			keep_working, task, &work->release, &task->error);
	} else {
		FILE *output = nullptr;
		if (launcher_update_stage(&work->update_file, &output,
		    &task->error) == PUBLISHER_OK) {
			publisher_status status = launcher_self_update_download(
				&work->release, output, track_launcher_download,
				task, &task->error);
			if (fclose(output) && status == PUBLISHER_OK)
				status = px_fail(&task->error, PUBLISHER_IO,
					"Cannot close the launcher download.");
			if (status == PUBLISHER_OK)
				report_work(1, 1, task);
		}
	}
	SDL_SetAtomicInt(&task->done, 1);
	return 0;
}

static void clear_self_update(self_update_work *work)
{
	cancel(&work->task);
	if (work->task.thread)
		SDL_WaitThread(work->task.thread, nullptr);
	launcher_update_discard(&work->update_file);
	*work = {};
}
#endif

static int SDLCALL fetch_data(void *state)
{
	cli_enable_logging();
	auto *work = (catalog_work *)state;
	launcher_task *task = &work->task;
	switch (work->kind) {
	case CATALOG_READ:
		launcher_read_catalog(&work->settings, keep_working, task,
			&work->result, &work->cached, &task->error,
			report_work);
		break;
	case CATALOG_NAME:
		pl_read_display_name(work->url, track_progress, task,
			&work->asset, &task->error);
		break;
	case CATALOG_ICON:
		pl_read_display_icon(work->url, track_progress, task,
			&work->asset, &task->error);
		break;
	}
	SDL_SetAtomicInt(&task->done, 1);
	return 0;
}

/* Read each index separately to keep matching aliases selectable. */
static int SDLCALL fetch_overlays(void *state)
{
	cli_enable_logging();
	auto *work = (overlay_work *)state;
	auto *task = &work->task;
	const auto &set = work->settings.overlays;
	for (size_t i = 0; i < set.index_count && keep_working(nullptr, task);
	     ++i) {
		publisher_error detail = {};
		auto &index = work->indexes[i];
		auto &catalog = index.catalog;
		auto status = pl_read_overlay_index(set.indexes[i],
			keep_working, task, &catalog.index, &detail);
		if (status == PUBLISHER_OK)
			status = pl_catalog_read_cards(&catalog, keep_working,
				task, &detail);
		size_t count = catalog.index.channel_count;
		if (count) {
			index.names = (launcher_overlay_name *)calloc(count,
				sizeof(*index.names));
			if (!index.names)
				status = px_fail(&detail, PUBLISHER_MEMORY,
					"Cannot allocate overlay names.");
		}
		if (status != PUBLISHER_OK && !task->error.status)
			task->error = detail;
		work->channels += count;
		report_work(i + 1, set.index_count, task);
	}
	SDL_SetAtomicInt(&task->done, 1);
	return 0;
}

static void clear_picker(overlay_work *work)
{
	cancel(&work->task);
	if (work->task.thread)
		SDL_WaitThread(work->task.thread, nullptr);
	size_t count = work->settings.overlays.index_count;
	publisher_buffer_free(&work->result);
	for (size_t i = 0; work->indexes && i < count; ++i) {
		auto &index = work->indexes[i];
		size_t rows = index.catalog.index.channel_count;
		for (size_t j = 0; index.names && j < rows; ++j)
			publisher_buffer_free(&index.names[j].fetched);
		free(index.names);
		pl_catalog_free(&index.catalog);
	}
	free(work->indexes);
	launcher_settings_clear(&work->settings);
	*work = {};
}

static int SDLCALL fetch_overlay_name(void *state)
{
	cli_enable_logging();
	auto *work = (overlay_work *)state;
	pl_read_display_name(work->display->name.url, keep_working, &work->task,
		&work->result, &work->task.error);
	SDL_SetAtomicInt(&work->task.done, 1);
	return 0;
}

static void adopt_overlay_name(overlay_work *work)
{
	auto *name = work->pending;
	if (work->result && publisher_buffer_size(work->result)) {
		publisher_buffer_free(&name->fetched);
		name->fetched = work->result;
		work->result = nullptr;
	}
	publisher_buffer_free(&work->result);
	name->due = launcher_display_refresh_due(SDL_GetTicks(),
		work->display->name.refresh_seconds);
	work->pending = nullptr;
	work->display = nullptr;
}

/* Remote names refresh independently of the usable channel list. */
static void fetch_due_overlay_name(overlay_work *work)
{
	uint64_t earliest = UINT64_MAX;
	uint64_t now = SDL_GetTicks();
	for (size_t i = 0; i < work->settings.overlays.index_count; ++i) {
		auto &index = work->indexes[i];
		if (!index.names)
			continue;
		const auto &catalog = index.catalog;
		for (size_t j = 0; j < catalog.index.channel_count; ++j) {
			auto *display = catalog.channels[j].display;
			auto &name = index.names[j];
			if (!display || !display->name.url ||
			    name.due > now || name.due >= earliest)
				continue;
			earliest = name.due;
			work->display = display;
			work->pending = &name;
		}
	}
	if (!work->pending)
		return;
	work->task = {};
	work->task.thread = SDL_CreateThread(fetch_overlay_name,
		"overlay name", work);
	if (!work->task.thread) {
		px_fail(&work->task.error, PUBLISHER_IO,
			"Cannot start loading an overlay name.");
		adopt_overlay_name(work);
	}
}

static void poll_picker(launcher_window *app)
{
	auto *work = &app->picker;
	if (completed(&work->task)) {
		if (SDL_GetAtomicInt(&work->task.cancelled))
			clear_picker(work);
		else if (work->pending)
			adopt_overlay_name(work);
		else
			app->options_error = work->task.error;
	}
	if (working(&work->task) || app->closing)
		return;
	if (!app->load_pending) {
		if (app->load_order && work->indexes)
			fetch_due_overlay_name(work);
		return;
	}
	app->load_pending = false;
	clear_picker(work);
	size_t count = app->draft.overlays.index_count;
	if (!count || launcher_settings_copy(&app->draft, &work->settings,
	    &app->options_error) != PUBLISHER_OK)
		return;
	work->indexes = (launcher_overlay_index *)calloc(count,
		sizeof(*work->indexes));
	if (!work->indexes)
		px_fail(&app->options_error, PUBLISHER_MEMORY,
			"Cannot allocate overlay indexes.");
	else {
		work->task.thread = SDL_CreateThread(fetch_overlays,
			"overlay indexes", work);
		if (work->task.thread)
			return;
		px_fail(&app->options_error, PUBLISHER_IO,
			"Cannot start loading overlays.");
	}
	clear_picker(work);
}

static int SDLCALL use_installation(void *state)
{
	cli_enable_logging();
	auto *work = (install_work *)state;
	launcher_task *task = &work->task;
	if (work->kind == INSTALL_UPDATE || work->kind == INSTALL_REPAIR) {
		const launcher_legacy_migration migration = {
			work->migration_preferences, work->legacy_install,
			work->in_place};
		launcher_update_channel(work->settings, work->alias,
			work->source, work->display_name, keep_working, task,
			&task->error, work->cached, &work->used_cache,
			work->kind == INSTALL_REPAIR, report_work,
			&work->result, &migration);
		work->result_valid = task->error.status == PUBLISHER_OK ||
			work->result.channel;
	} else if (work->kind == INSTALL_DISCARD) {
		pl_options options = {};
		options.install = work->settings->install_path;
		pl_discard_pending(&options, &task->error);
	} else if (work->kind == INSTALL_PLAY) {
		launcher_play_installed(work->settings, work->expected,
			track_progress, task, &task->error);
	}
	publisher_error read_error = {};
	if (!work->result_valid && !SDL_GetAtomicInt(&task->cancelled)) {
		const char *path = work->settings->install_path;
		publisher_status status = pl_read_play(path, &work->result,
			&read_error, &work->pending);
		work->result_valid = status == PUBLISHER_OK ||
			status == PUBLISHER_NOT_FOUND;
		if (task->error.status == PUBLISHER_OK &&
			!work->result_valid)
			task->error = read_error;
	}
	SDL_SetAtomicInt(&task->done, 1);
	return 0;
}

static void clear_fetch(catalog_work *work)
{
	cancel(&work->task);
	if (work->task.thread)
		SDL_WaitThread(work->task.thread, nullptr);
	launcher_settings_clear(&work->settings);
	pl_catalog_free(&work->result);
	publisher_buffer_free(&work->asset);
	free(work->url);
	*work = {};
}

static void clear_install(install_work *work)
{
	cancel(&work->task);
	if (work->task.thread)
		SDL_WaitThread(work->task.thread, nullptr);
	pl_play_record_free(&work->result);
	free(work->source);
	free(work->alias);
	free(work->display_name);
	free(work->legacy_install);
	*work = {};
}

const char *launcher_channel_title(const pl_catalog *catalog, size_t row,
	const publisher_buffer *name)
{
	const auto *fetched = (const char *)publisher_buffer_data(name);
	if (fetched && *fetched)
		return fetched;
	const auto *display = catalog->channels[row].display;
	if (display && display->name.text && *display->name.text)
		return display->name.text;
	return catalog->index.channels[row].name;
}

size_t launcher_installed_channel_row(const pl_catalog *catalog,
	const pl_play_record *installed)
{
	if (!installed->channel)
		return SIZE_MAX;
	for (size_t i = 0; i < catalog->index.channel_count; i++) {
		const pl_index_entry *entry = &catalog->index.channels[i];
		if (strcmp(installed->channel, entry->name))
			continue;
		char digest[65];
		const char *source = entry->source_digest;
		if (entry->location) {
			if (pl_play_source_digest(entry->location, digest,
			    nullptr) != PUBLISHER_OK)
				return SIZE_MAX;
			source = digest;
		}
		if (!strcmp(installed->source_digest, source))
			return i;
		return SIZE_MAX;
	}
	return SIZE_MAX;
}

SDL_Texture *launcher_channel_texture(SDL_Renderer *renderer,
	const publisher_buffer *png)
{
	SDL_IOStream *io = SDL_IOFromConstMem(publisher_buffer_data(png),
		publisher_buffer_size(png));
	SDL_Surface *surface = io ? SDL_LoadPNG_IO(io, true) : nullptr;
	if (!surface)
		return nullptr;
	SDL_Texture *texture = SDL_CreateTextureFromSurface(renderer, surface);
	SDL_DestroySurface(surface);
	return texture;
}

static void clear_catalog(launcher_window *app)
{
	for (size_t i = 0; app->assets && i < app->catalog.index.channel_count;
		i++) {
		publisher_buffer_free(&app->assets[i].name);
		SDL_DestroyTexture(app->assets[i].icon);
	}
	free(app->assets);
	app->assets = nullptr;
	pl_catalog_free(&app->catalog);
	app->cached_catalog = false;
}

static void select_available(launcher_window *app)
{
	char digest[65];
	app->overlays_changed = app->installed.channel &&
		(pl_overlay_digest(&app->settings.overlays, digest, nullptr) !=
		 PUBLISHER_OK || strcmp(digest, app->installed.overlay_digest));
	const pl_index &index = app->catalog.index;
	app->installed_row = launcher_installed_channel_row(&app->catalog,
		&app->installed);
	bool has_offline = app->installed.channel &&
		app->installed_row == SIZE_MAX;
	if (!app->selected_explicitly && app->installed.channel) {
		app->offline_selected = has_offline;
		SDL_strlcpy(app->selected, app->installed.channel,
			sizeof(app->selected));
	}
	if (app->offline_selected && has_offline)
		return;
	if (app->offline_selected && app->installed_row != SIZE_MAX) {
		SDL_strlcpy(app->selected, app->installed.channel,
			sizeof(app->selected));
	}
	app->offline_selected = !index.channel_count && has_offline;
	for (size_t i = 0; i < index.channel_count; i++) {
		if (!strcmp(app->selected, index.channels[i].name))
			return;
	}
	SDL_strlcpy(app->selected, index.channel_count
		? index.channels[0].name : "", sizeof(app->selected));
}

static void adopt_catalog(launcher_window *app)
{
	size_t count = app->fetch.result.index.channel_count;
	auto *assets = count
		? (channel_assets *)calloc(count, sizeof(channel_assets))
		: nullptr;
	if (count && !assets) {
		px_fail(&app->catalog_error, PUBLISHER_MEMORY,
			"Cannot allocate channel display.");
		return;
	}
	clear_catalog(app);
	app->catalog = app->fetch.result;
	app->cached_catalog = app->fetch.cached;
	app->fetch.result = {};
	app->assets = assets;
	select_available(app);
}

uint64_t launcher_display_refresh_due(uint64_t now, uint64_t seconds)
{
	if (!seconds || seconds > (UINT64_MAX - now) / 1000)
		return UINT64_MAX;
	return now + seconds * 1000;
}

static void adopt_asset(launcher_window *app)
{
	catalog_work *work = &app->fetch;
	channel_assets *asset = &app->assets[work->row];
	const auto *display = app->catalog.channels[work->row].display;
	uint64_t now = SDL_GetTicks();
	if (work->kind == CATALOG_NAME) {
		asset->name_error = work->task.error;
		asset->name_due = launcher_display_refresh_due(now,
			display->name.refresh_seconds);
		if (asset->name_error.status == PUBLISHER_OK) {
			publisher_buffer_free(&asset->name);
			asset->name = work->asset;
			work->asset = nullptr;
		}
		return;
	}
	asset->icon_error = work->task.error;
	asset->icon_due = launcher_display_refresh_due(now,
		display->icon.refresh_seconds);
	if (asset->icon_error.status != PUBLISHER_OK)
		return;
	SDL_Texture *icon = launcher_channel_texture(app->render.renderer,
		work->asset);
	if (icon) {
		SDL_DestroyTexture(asset->icon);
		asset->icon = icon;
	} else {
		px_fail(&asset->icon_error, PUBLISHER_INTEGRITY,
			"Cannot decode a channel icon.");
	}
}

static void start_fetch(launcher_window *app, catalog_task kind,
	size_t row, const char *url)
{
	catalog_work *work = &app->fetch;
	work->kind = kind;
	work->row = row;
	publisher_status status = PUBLISHER_OK;
	if (kind == CATALOG_READ) {
		app->catalog_error = {};
		status = launcher_settings_copy(&app->settings, &work->settings,
			&work->task.error);
	} else if (!(work->url = px_strdup(url))) {
		status = px_fail(&work->task.error, PUBLISHER_MEMORY,
			"Cannot allocate the channel display URL.");
	}
	if (status == PUBLISHER_OK) {
		work->task.thread = SDL_CreateThread(fetch_data, "channel data",
			work);
		if (work->task.thread)
			return;
		px_fail(&work->task.error, PUBLISHER_IO,
			"Cannot start loading channel data.");
	}
	if (kind == CATALOG_READ)
		app->catalog_error = work->task.error;
	else
		adopt_asset(app);
	clear_fetch(work);
}

static void fetch_due_channels(launcher_window *app)
{
	if (app->refresh) {
		app->refresh = 0;
		start_fetch(app, CATALOG_READ, 0, nullptr);
		return;
	}
	uint64_t now = SDL_GetTicks();
	uint64_t earliest = UINT64_MAX;
	catalog_task kind = CATALOG_NAME;
	const char *url = nullptr;
	size_t row = 0;
	for (size_t i = 0; i < app->catalog.index.channel_count; i++) {
		const auto *display = app->catalog.channels[i].display;
		if (!display)
			continue;
		channel_assets *asset = &app->assets[i];
		if (display->name.url && asset->name_due < earliest) {
			kind = CATALOG_NAME;
			url = display->name.url;
			earliest = asset->name_due;
			row = i;
		}
		if (display->icon.url && asset->icon_due < earliest) {
			kind = CATALOG_ICON;
			url = display->icon.url;
			earliest = asset->icon_due;
			row = i;
		}
	}
	if (url && earliest <= now)
		start_fetch(app, kind, row, url);
}

static void refresh_catalog(launcher_window *app)
{
	cancel(&app->fetch.task);
	app->refresh = 1;
}

static void poll_workers(launcher_window *app)
{
	poll_picker(app);
	catalog_work *fetch = &app->fetch;
	if (completed(&fetch->task)) {
		if (!SDL_GetAtomicInt(&fetch->task.cancelled)) {
			if (fetch->kind == CATALOG_READ) {
				app->catalog_error = fetch->task.error;
				if (app->catalog_error.status == PUBLISHER_OK)
					adopt_catalog(app);
			} else {
				adopt_asset(app);
			}
		}
		clear_fetch(fetch);
	}
	if (!app->closing && !updating_launcher(app) && !working(&fetch->task))
		fetch_due_channels(app);
	install_work *install = &app->install;
	if (completed(&install->task)) {
		if (!SDL_GetAtomicInt(&install->task.cancelled)) {
			app->install_error = install->task.error;
			app->pending = install->pending;
			if (install->result_valid) {
				bool success = install->task.error.status ==
					PUBLISHER_OK;
				bool updated = success &&
					(install->kind == INSTALL_UPDATE ||
					 install->kind == INSTALL_REPAIR);
				if (install->kind != INSTALL_PLAY)
					app->installed_from_cache = updated &&
						install->used_cache;
				pl_play_record_free(&app->installed);
				app->installed = install->result;
				install->result = {};
				if (updated && app->installed.channel) {
					app->offline_selected = true;
					app->selected_explicitly = true;
					app->selected[0] = 0;
				}
				select_available(app);
			}
		}
		clear_install(install);
	}
}

static void start_install(launcher_window *app, install_task kind, size_t row,
	char *legacy_install = nullptr, bool in_place = false)
{
	install_work *work = &app->install;
	app->install_error = {};
	if (!*text(app->settings.install_path)) {
		free(legacy_install);
		return;
	}
	work->kind = kind;
	work->settings = &app->settings;
	work->expected = &app->installed;
	work->legacy_install = legacy_install;
	work->in_place = in_place;
	work->migration_preferences = app->migration_preferences;
	if (kind == INSTALL_UPDATE || kind == INSTALL_REPAIR) {
		const pl_index_entry *entry = &app->catalog.index.channels[row];
		work->cached = app->cached_catalog;
		work->source = px_strdup(work->cached ? entry->source_digest :
			entry->location);
		work->alias = px_strdup(entry->name);
		work->display_name = px_strdup(launcher_channel_title(
			&app->catalog, row, app->assets[row].name));
		if (!work->source || !work->alias || !work->display_name) {
			px_fail(&app->install_error, PUBLISHER_MEMORY,
				"Cannot allocate the selected channel.");
			clear_install(work);
			return;
		}
	}
	work->task.thread = SDL_CreateThread(use_installation, "installation",
		work);
	if (!work->task.thread) {
		px_fail(&app->install_error, PUBLISHER_IO,
			"Cannot start the installation operation.");
		clear_install(work);
	}
}

static void check_legacy_migration(launcher_window *app,
	launcher_command action, size_t row)
{
	bool manual = action == LAUNCHER_MIGRATE;
	char *source = nullptr;
	bool prompt = false, in_place = false;
	if (launcher_check_legacy_migration(app->migration_preferences, manual,
	    &source, &prompt, &app->install_error,
	    app->settings.install_path, &in_place) != PUBLISHER_OK)
		return;
	if (prompt) {
		app->migration.source = source;
		app->migration.action = action;
		app->migration.dont_ask = 1;
		app->migration.in_place = in_place;
		if (!manual)
			SDL_strlcpy(app->migration.channel,
				app->catalog.index.channels[row].name,
				sizeof(app->migration.channel));
		return;
	}
	if (manual) {
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION,
			"Sweet Tea installation",
			"No configured Sweet Tea game folder was found.",
			app->render.window);
		return;
	}
	start_install(app, action == LAUNCHER_REPAIR ?
		INSTALL_REPAIR : INSTALL_UPDATE, row, source, in_place);
}

static void answer_legacy_migration(launcher_window *app, bool reuse)
{
	auto prompt = app->migration;
	app->migration = {};
	if (prompt.in_place && !reuse && prompt.action == LAUNCHER_MIGRATE) {
		free(prompt.source);
		return;
	}
	if (app->suggested_install && (reuse || prompt.in_place)) {
		if (launcher_settings_save(app->preferences, &app->settings,
		    &app->install_error) != PUBLISHER_OK) {
			free(prompt.source);
			return;
		}
		app->suggested_install = false;
	}
	const char *decision = reuse ? prompt.source :
		prompt.dont_ask ? "" : nullptr;
	auto status = launcher_save_legacy_migration(app->migration_preferences,
		decision, &app->install_error, prompt.in_place);
	if (status == PUBLISHER_OK && prompt.action != LAUNCHER_MIGRATE) {
		const auto &index = app->catalog.index;
		for (size_t i = 0; i < index.channel_count; ++i) {
			if (strcmp(prompt.channel, index.channels[i].name))
				continue;
			start_install(app, prompt.action == LAUNCHER_REPAIR ?
				INSTALL_REPAIR : INSTALL_UPDATE, i,
				reuse ? prompt.source : nullptr,
				prompt.in_place);
			if (reuse)
				prompt.source = nullptr;
			break;
		}
	}
	free(prompt.source);
}

static bool same_indexes(const launcher_settings *first,
	const launcher_settings *second)
{
	if (first->index_count != second->index_count)
		return false;
	for (size_t i = 0; i < first->index_count; i++) {
		if (strcmp(first->indexes[i], second->indexes[i]))
			return false;
	}
	return true;
}

static void open_options(launcher_window *app, bool overlays = false)
{
	if (launcher_settings_copy(&app->settings, &app->draft,
		&app->options_error) != PUBLISHER_OK) {
		app->install_error = app->options_error;
		return;
	}
	app->index[0] = 0;
	app->editing_overlays = overlays;
	SDL_strlcpy(app->path, text(app->settings.install_path),
		sizeof(app->path));
	SDL_strlcpy(app->arguments, text(app->settings.arguments),
		sizeof(app->arguments));
	const char *wine = text(app->settings.wine_runner);
#ifdef __linux__
	if (!*wine)
		wine = "wine";
#endif
	SDL_strlcpy(app->wine, wine, sizeof(app->wine));
	app->options = 1;
}

static void close_options(launcher_window *app)
{
	app->editing_overlays = false;
	app->load_order = false;
	app->load_pending = false;
	app->overlay_choice = 0;
	if (working(&app->picker.task))
		cancel(&app->picker.task);
	else
		clear_picker(&app->picker);
	launcher_settings_clear(&app->draft);
	nk_edit_unfocus(&app->render.context);
	app->options = 0;
}

static void save_options(launcher_window *app)
{
	if (app->editing_overlays) {
		if (*app->index && launcher_subscribe(&app->draft.overlays,
		    app->index, &app->options_error) != PUBLISHER_OK)
			return;
		app->index[0] = 0;
		if (launcher_settings_save(app->preferences, &app->draft,
		    &app->options_error) != PUBLISHER_OK)
			return;
		bool changed = !!app->settings.overlays.count !=
			!!app->draft.overlays.count;
		launcher_settings_clear(&app->settings);
		app->settings = app->draft;
		app->draft = {};
		app->install_error = {};
		close_options(app);
		if (changed) {
			if (app->cached_catalog)
				clear_catalog(app);
			refresh_catalog(app);
		}
		select_available(app);
		return;
	}
	if (*app->index) {
		if (launcher_settings_add(&app->draft, app->index,
			&app->options_error) != PUBLISHER_OK)
			return;
		app->index[0] = 0;
	}
	publisher_status status = launcher_settings_set_options(&app->draft,
		app->path, app->arguments, app->wine, &app->options_error);
	if (status == PUBLISHER_OK)
		status = launcher_settings_default_index(&app->draft,
			PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL,
			&app->options_error);
	if (status == PUBLISHER_OK)
		status = launcher_settings_save(app->preferences, &app->draft,
			&app->options_error);
	if (status != PUBLISHER_OK)
		return;
	bool changed_path = strcmp(text(app->settings.install_path),
		text(app->draft.install_path));
	bool changed_indexes = !same_indexes(&app->settings, &app->draft);
	launcher_settings_clear(&app->settings);
	app->settings = app->draft;
	app->suggested_install = false;
	app->draft = {};
	app->install_error = {};
	close_options(app);
	if (changed_path) {
		app->pending = false;
		app->installed_from_cache = false;
		pl_play_record_free(&app->installed);
		start_install(app, INSTALL_READ, 0);
	}
	if (changed_path || changed_indexes) {
		clear_catalog(app);
		refresh_catalog(app);
		select_available(app);
	}
}

static bool button(struct nk_context *ctx, const char *label, bool enabled)
{
	if (!enabled)
		nk_widget_disable_begin(ctx);
	bool pressed = nk_button_label(ctx, label);
	if (!enabled)
		nk_widget_disable_end(ctx);
	return enabled && pressed;
}

static char *display_text(launcher_window *app, const char *value)
{
	char shortened[516];
	size_t length = strlen(value);
	if (length <= 512)
		return publisher_gui_display_text(&app->render, value);
	length = px_utf8_prefix(value, 512);
	memcpy(shortened, value, length);
	memcpy(shortened + length, "...", 4);
	return publisher_gui_display_text(&app->render, shortened);
}

static void draw_icon(launcher_window *app, SDL_Texture *texture)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_rect cell;
	float width = 0, height = 0;
	if (!nk_widget(&cell, ctx))
		return;
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	float size = SDL_min(cell.w, cell.h) - 8 * app->render.scale;
	if (size <= 0)
		return;
	if (!texture || !SDL_GetTextureSize(texture, &width, &height)) {
		struct nk_rect bounds = nk_rect(cell.x + (cell.w - size) / 2,
			cell.y + (cell.h - size) / 2, size, size);
		nk_fill_rect(canvas, bounds, 5 * app->render.scale,
			nk_rgb(54, 64, 76));
		return;
	}
	float scale = size / SDL_max(width, height);
	width *= scale;
	height *= scale;
	struct nk_rect bounds = nk_rect(cell.x + (cell.w - width) / 2,
		cell.y + (cell.h - height) / 2, width, height);
	struct nk_image image = nk_image_ptr(texture);
	nk_draw_image(canvas, bounds, &image, nk_rgb(255, 255, 255));
}

static float list_extent(const nk_context *ctx, float row, size_t count)
{
	const auto &style = ctx->style.window;
	return style.group_padding.y + 2 * style.group_border +
		row * (float)count +
		style.spacing.y * (float)(count ? count - 1 : 0);
}

bool launcher_list_begin(nk_context *ctx, const char *id, float height,
	float row, size_t count, float *scrollbar_height)
{
	nk_layout_row_dynamic(ctx, height, 1);
	struct nk_rect bounds = nk_widget_bounds(ctx);
	struct nk_rect viewport = nk_window_get_content_region(ctx);
	float bottom = SDL_min(bounds.y + bounds.h, viewport.y + viewport.h);
	nk_flags flags = NK_WINDOW_BORDER;
	if (list_extent(ctx, row, count) <= bottom - bounds.y) {
		flags |= NK_WINDOW_NO_SCROLLBAR;
		nk_group_set_scroll(ctx, id, 0, 0);
	}
	/* The rows fit the allotted width, so omit the horizontal gutter. */
	*scrollbar_height = ctx->style.window.scrollbar_size.y;
	ctx->style.window.scrollbar_size.y = 0;
	if (nk_group_begin(ctx, id, flags))
		return true;
	ctx->style.window.scrollbar_size.y = *scrollbar_height;
	return false;
}

void launcher_list_end(nk_context *ctx, float scrollbar_height)
{
	nk_group_end(ctx);
	ctx->style.window.scrollbar_size.y = scrollbar_height;
}

static bool draw_channel_row(launcher_window *app, float row,
	const char *title, SDL_Texture *icon, bool selected, bool installed)
{
	struct nk_context *ctx = &app->render.context;
	nk_layout_row_template_begin(ctx, row);
	nk_layout_row_template_push_static(ctx, row);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_end(ctx);
	draw_icon(app, icon);
	char installed_title[540];
	if (installed) {
		size_t length = px_utf8_prefix(title, 480);
		SDL_snprintf(installed_title, sizeof(installed_title),
			"%s  %.*s%s", app->installed_from_cache
				? "Installed from cache" : "Installed",
			(int)length, title,
			title[length] ? "..." : "");
		title = installed_title;
	}
	char *name = display_text(app, title);
	bool chosen = nk_select_label(ctx, name ? name : "Channel",
		NK_TEXT_LEFT, selected);
	SDL_free(name);
	return chosen && !selected;
}

static void draw_channels(launcher_window *app, float height)
{
	struct nk_context *ctx = &app->render.context;
	float row = 44 * app->render.scale;
	bool offline = app->installed.channel && app->installed_row == SIZE_MAX;
	size_t count = app->catalog.index.channel_count + offline;
	float scrollbar_height;
	if (!launcher_list_begin(ctx, "Channels", height, row,
		count ? count : 1, &scrollbar_height))
		return;
	if (!app->catalog.index.channel_count && !offline) {
		const char *empty = app->settings.index_count
			? "No channels to display."
			: "Add an index in Options > Preferences.";
		nk_layout_row_dynamic(ctx, row, 1);
		nk_label(ctx, empty, NK_TEXT_CENTERED);
	}
	for (size_t i = 0; i < app->catalog.index.channel_count; i++) {
		const char *alias = app->catalog.index.channels[i].name;
		bool picked = !app->offline_selected &&
			!strcmp(app->selected, alias);
		const char *title = app->cached_catalog &&
			i == app->installed_row && app->installed.display_name
			? app->installed.display_name : launcher_channel_title(
				&app->catalog, i, app->assets[i].name);
		if (draw_channel_row(app, row, title,
			app->assets[i].icon, picked, i == app->installed_row)) {
			SDL_strlcpy(app->selected, alias,
				sizeof(app->selected));
			app->offline_selected = false;
			app->selected_explicitly = true;
		}
	}
	const char *installed = app->installed.display_name
		? app->installed.display_name : app->installed.channel;
	if (offline && draw_channel_row(app, row, installed, nullptr,
		app->offline_selected, true)) {
		app->offline_selected = true;
		app->selected_explicitly = true;
	}
	launcher_list_end(ctx, scrollbar_height);
}

static const publisher_error *current_error(const launcher_window *app)
{
	if (app->options && app->options_error.status != PUBLISHER_OK)
		return &app->options_error;
	if (app->editing_overlays)
		return nullptr;
	if (app->install_error.status != PUBLISHER_OK)
		return &app->install_error;
	if (app->catalog_error.status != PUBLISHER_OK)
		return &app->catalog_error;
	for (size_t i = 0; i < app->catalog.index.channel_count; i++) {
		const pl_channel_card *channel = &app->catalog.channels[i];
		if (channel->error.status != PUBLISHER_OK)
			return &channel->error;
		if (app->assets[i].name_error.status != PUBLISHER_OK)
			return &app->assets[i].name_error;
		if (app->assets[i].icon_error.status != PUBLISHER_OK)
			return &app->assets[i].icon_error;
	}
	return nullptr;
}

struct launcher_operation {
	const char *label;
	launcher_task *task;
};

static launcher_operation current_operation(launcher_window *app)
{
	if (app->closing)
		return {"Closing", nullptr};
	if (app->editing_overlays) {
		if (working(&app->picker.task) && !app->picker.pending)
			return {"Loading overlay indexes", &app->picker.task};
		return {};
	}
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	auto *update = &app->self_update;
	if (update->manual && !updating_launcher(app) && working(&update->task))
		return {"Checking for launcher updates", &update->task};
	if (update->stage == SELF_UPDATE_DOWNLOAD)
		return {"Updating launcher", &update->task};
	if (update->stage == SELF_UPDATE_READY)
		return {"Restarting launcher", nullptr};
#endif
	auto *install = &app->install.task;
	if (working(install)) {
		switch (app->install.kind) {
		case INSTALL_READ:
			return {"Checking installation", install};
		case INSTALL_UPDATE:
			return {app->install.legacy_install ?
				"Migrating Sweet Tea files" : "Updating",
				install};
		case INSTALL_REPAIR:
			return {"Repairing installation", install};
		case INSTALL_DISCARD:
			return {"Discarding pending update", install};
		case INSTALL_PLAY:
			return {"Verifying and starting game", install};
		}
	}
	if (working(&app->fetch.task))
		return {app->fetch.kind == CATALOG_READ ? "Loading channels"
			: "Loading channel artwork and names",
			&app->fetch.task};
	return {};
}

static void draw_status(launcher_window *app, float row, const char *hint)
{
	struct nk_context *ctx = &app->render.context;
	launcher_operation busy = current_operation(app);
	const publisher_error *error = current_error(app);
	bool show_busy = busy.label && (!app->options ||
		app->options_error.status == PUBLISHER_OK);
	static const float widths[] = {0.72f, 0.28f};
	if (show_busy)
		nk_layout_row(ctx, NK_DYNAMIC, row, 2, widths);
	else
		nk_layout_row_dynamic(ctx, row, 1);
	char *message = nullptr;
	struct nk_rect message_bounds = {};
	if (show_busy) {
		nk_label(ctx, busy.label, NK_TEXT_LEFT);
		int value = busy.task ? SDL_GetAtomicInt(&busy.task->progress)
			: 0;
		publisher_gui_progress_bar(&app->render, 10 * app->render.scale,
			value ? value - 1 : 0, value ? PROGRESS_SCALE : 0,
			SDL_GetTicks());
	} else if (error) {
		message = display_text(app, error->message);
		message_bounds = nk_widget_bounds(ctx);
		nk_label_colored_wrap(ctx, message ? message : "Error",
			nk_rgb(253, 165, 160));
	} else if (hint) {
		nk_label_wrap(ctx, hint);
	} else {
		nk_spacing(ctx, 1);
	}
	if (message && nk_input_is_mouse_hovering_rect(&ctx->input,
		message_bounds) && nk_tooltip_begin_offset(ctx,
		message_bounds.w * 0.9f, NK_TOP_LEFT, nk_vec2(0, -row))) {
		nk_layout_row_dynamic(ctx, 3 * row, 1);
		nk_label_wrap(ctx, message);
		nk_tooltip_end(ctx);
	}
	SDL_free(message);
}

static bool refresh_button(launcher_window *app, bool enabled,
	float status_space)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	bool pressed = button(ctx, "", enabled);
	struct nk_color color = ctx->style.button.text_normal;
	if (!enabled) {
		float factor = ctx->style.button.disabled_factor;
		color.r = (nk_byte)(color.r * factor);
		color.g = (nk_byte)(color.g * factor);
		color.b = (nk_byte)(color.b * factor);
	} else if (ctx->last_widget_state & NK_WIDGET_STATE_ACTIVED) {
		color = ctx->style.button.text_active;
	} else if (ctx->last_widget_state & NK_WIDGET_STATE_HOVER) {
		color = ctx->style.button.text_hover;
	}
	float scale = app->render.scale;
	publisher_gui_draw_refresh(nk_window_get_canvas(ctx), bounds, color,
		scale);
	if (nk_input_is_mouse_hovering_rect(&ctx->input, bounds))
		nk_tooltip_offset(ctx, "Refresh", NK_BOTTOM_LEFT,
			nk_vec2(0, -bounds.h / 2 - status_space));
	return pressed;
}

static const char *main_status_hint(const launcher_window *app, bool has_path)
{
	if (app->pending)
		return "Pending update. Resume with Update or use Game > "
			"Discard pending update.";
	if (app->suggested_install)
		return "Sweet Tea found. Select a channel to migrate.";
	if (!has_path && *app->selected && !app->offline_selected)
		return "Set an install path in Options > Preferences";
	if (app->overlays_changed)
		return "Overlay selection changed. Update before playing.";
	if (app->installed.channel && !app->installed.has_entrypoint &&
	    (app->offline_selected || (app->installed_row != SIZE_MAX &&
	     !strcmp(app->selected, app->installed.channel))))
		return "This release has no launch command";
	return app->cached_catalog ? "Offline. Showing cached channels." :
		nullptr;
}

static launcher_controls controls_for(const launcher_window *app)
{
	launcher_controls controls = {};
	controls.selected = SIZE_MAX;
	const auto &index = app->catalog.index;
	for (size_t i = 0; !app->offline_selected && i < index.channel_count;
	     ++i) {
		if (!strcmp(index.channels[i].name, app->selected)) {
			controls.selected = i;
			break;
		}
	}
	bool idle = !app->closing && !app->options &&
		!app->migration.source && !working(&app->install.task) &&
		!updating_launcher(app);
	bool installed = app->installed.channel && (app->offline_selected ||
		(controls.selected != SIZE_MAX &&
		 controls.selected == app->installed_row));
	controls.game_folder = *text(app->settings.install_path);
	controls.refresh = idle && (!working(&app->fetch.task) ||
		app->fetch.kind != CATALOG_READ);
	controls.play = idle && installed && app->installed.has_entrypoint &&
		!app->overlays_changed;
	controls.cached = app->cached_catalog;
	controls.update = idle && controls.game_folder &&
		controls.selected != SIZE_MAX &&
		(!controls.cached || ((!installed || app->overlays_changed) &&
		 !app->settings.overlays.count));
	controls.repair = controls.update && installed && !controls.cached;
	controls.discard = idle && app->pending;
	controls.migrate = idle && app->migration_preferences;
	controls.preferences = idle;
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	controls.check = idle && !app->self_update.manual;
#else
	controls.check = idle;
#endif
	return controls;
}

static launcher_command draw_main(launcher_window *app, float height, float row,
	const launcher_controls &controls)
{
	struct nk_context *ctx = &app->render.context;
	launcher_command action = LAUNCHER_NONE;
	float scale = app->render.scale;
	float action_row = 54 * scale;
	bool has_path = *text(app->settings.install_path);
	const char *hint = main_status_hint(app, has_path);
	bool show_status = current_operation(app).label || current_error(app) ||
		hint;
	float status_row = row + 10 * scale;
	struct nk_vec2 spacing = ctx->style.window.spacing;
	float status_space = show_status ? status_row + spacing.y : 0;
	draw_channels(app, SDL_max(row,
		height - action_row - status_space - 18 * scale));
	if (show_status)
		draw_status(app, status_row, hint);
	spacing.x = 8 * scale;
	bool spaced = nk_style_push_vec2(ctx, &ctx->style.window.spacing,
		spacing);
	nk_layout_row_template_begin(ctx, action_row);
	nk_layout_row_template_push_static(ctx, 4 * scale);
	nk_layout_row_template_push_static(ctx, action_row);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_static(ctx, 4 * scale);
	nk_layout_row_template_end(ctx);
	nk_spacing(ctx, 1);
	if (refresh_button(app, controls.refresh, status_space))
		action = LAUNCHER_REFRESH;
	if (app->render.bold_font)
		nk_style_push_font(ctx, &app->render.bold_font->handle);
	const char *label = app->suggested_install ? "Migrate" :
		controls.cached ? "Switch" : "Update";
	if (button(ctx, label, controls.update))
		action = LAUNCHER_UPDATE;
	if (button(ctx, "Play", controls.play))
		action = LAUNCHER_PLAY;
	if (app->render.bold_font)
		nk_style_pop_font(ctx);
	nk_spacing(ctx, 1);
	if (spaced)
		nk_style_pop_vec2(ctx);
	return action;
}

static void option_field(struct nk_context *ctx, float row,
	const char *label, char *value)
{
	static const float widths[] = {0.36f, 0.64f};
	nk_layout_row(ctx, NK_DYNAMIC, row, 2, widths);
	nk_label(ctx, label, NK_TEXT_LEFT);
	nk_edit_string_zero_terminated(ctx, NK_EDIT_FIELD, value,
		LAUNCHER_SETTING_CAPACITY, nk_filter_default);
}

static void draw_index_list(launcher_window *app, float height, float row)
{
	size_t count = app->draft.index_count;
	if (!count)
		return;
	struct nk_context *ctx = &app->render.context;
	height = SDL_min(height, list_extent(ctx, row, count));
	float scrollbar_height;
	if (!launcher_list_begin(ctx, "Index list", height, row, count,
		&scrollbar_height))
		return;
	static const float widths[] = {0.76f, 0.24f};
	size_t remove = SIZE_MAX;
	for (size_t i = 0; i < count; i++) {
		nk_layout_row(ctx, NK_DYNAMIC, row, 2, widths);
		char *location = display_text(app, app->draft.indexes[i]);
		nk_label(ctx, location ? location : "", NK_TEXT_LEFT);
		SDL_free(location);
		if (nk_button_label(ctx, "Remove"))
			remove = i;
	}
	launcher_list_end(ctx, scrollbar_height);
	if (remove != SIZE_MAX)
		launcher_settings_remove(&app->draft, remove);
}

static bool overlay_loading(launcher_window *app)
{
	return app->load_pending ||
		(working(&app->picker.task) && !app->picker.pending);
}

static void overlay_hint(launcher_window *app, size_t row,
	struct nk_rect bounds)
{
	auto *ctx = &app->render.context;
	if (!nk_input_is_mouse_hovering_rect(&ctx->input, bounds))
		return;
	char safe[193];
	px_diagnostic_location(app->draft.overlays.indexes[row], safe);
	char *hint = display_text(app, safe);
	if (hint)
		nk_tooltip(ctx, hint);
	SDL_free(hint);
}

/* Comparing titles requires looking through the catalogs. Skip rows
 * outside the viewport, including in the scrollable dropdown.
 */
static bool overlay_visible(nk_context *ctx)
{
	auto bounds = nk_widget_bounds(ctx);
	auto clip = nk_window_get_content_region(ctx);
	if (bounds.y + bounds.h > clip.y && bounds.y < clip.y + clip.h)
		return true;
	nk_spacing(ctx, 1);
	return false;
}

static void overlay_label(launcher_window *app, size_t row,
	const char *alias)
{
	auto *ctx = &app->render.context;
	if (!overlay_visible(ctx))
		return;
	const auto &set = app->draft.overlays;
	char label[OVERLAY_LABEL_SIZE];
	size_t length = 0;
	if (alias) {
		auto *indexes = overlay_loading(app) ? nullptr :
			app->picker.indexes;
		length = launcher_overlay_label(set, indexes, row, alias, label);
	} else {
		px_diagnostic_location(set.indexes[row], label);
	}
	auto bounds = nk_widget_bounds(ctx);
	overlay_hint(app, row, bounds);
	char *suffix = alias && label[length] ?
		display_text(app, label + length) : nullptr;
	if (alias)
		label[length] = 0;
	char *title = publisher_gui_display_text(&app->render, label);
	nk_label(ctx, text(title), NK_TEXT_LEFT);
	if (!suffix) {
		SDL_free(title);
		return;
	}
	auto *font = ctx->style.font;
	float offset = ctx->style.text.padding.x + font->width(font->userdata,
		font->height, text(title), (int)strlen(text(title)));
	SDL_free(title);
	if (bounds.w <= offset) {
		SDL_free(suffix);
		return;
	}
	bounds.x += offset;
	bounds.w -= offset;
	bounds.y += (bounds.h - font->height) / 2;
	bounds.h = font->height;
	auto color = ctx->style.text.color;
	color.a = (nk_byte)(color.a * 3 / 4);
	nk_draw_text(nk_window_get_canvas(ctx), bounds, suffix,
		(int)strlen(suffix), font, nk_rgba(0, 0, 0, 0), color);
	SDL_free(suffix);
}

static bool overlay_button(nk_context *ctx, enum nk_symbol_type symbol,
	const char *hint, bool enabled)
{
	auto bounds = nk_widget_bounds(ctx);
	if (!enabled)
		nk_widget_disable_begin(ctx);
	auto style = ctx->style.button;
	style.padding = nk_vec2(0, 0);
	style.border *= 2;
	bool pressed = nk_button_symbol_styled(ctx, &style, symbol);
	if (!enabled)
		nk_widget_disable_end(ctx);
	if (enabled && nk_input_is_mouse_hovering_rect(&ctx->input, bounds))
		nk_tooltip(ctx, hint);
	return enabled && pressed;
}

static void draw_ordered_list(launcher_window *app, float height, float row)
{
	auto *ctx = &app->render.context;
	auto &set = app->draft.overlays;
	bool channels = app->load_order;
	size_t count = channels ? set.count : set.index_count;
	float scrollbar;
	if (!launcher_list_begin(ctx, channels ? "Enabled overlays" :
	    "Overlay indexes", height, row, count ? count : 1, &scrollbar))
		return;
	if (!count) {
		nk_layout_row_dynamic(ctx, row, 1);
		nk_label(ctx, channels ? "No overlays enabled" :
			"No overlay subscriptions", NK_TEXT_CENTERED);
	}
	size_t remove = SIZE_MAX, from = SIZE_MAX, to = SIZE_MAX;
	for (size_t i = 0; i < count; ++i) {
		nk_layout_row_template_begin(ctx, row);
		nk_layout_row_template_push_static(ctx, row);
		nk_layout_row_template_push_static(ctx, row);
		nk_layout_row_template_push_static(ctx, row);
		nk_layout_row_template_push_dynamic(ctx);
		nk_layout_row_template_end(ctx);
		if (overlay_button(ctx, NK_SYMBOL_CHEVRON_UP, "Move up",
		    i > 0)) {
			from = i;
			to = i - 1;
		}
		if (overlay_button(ctx, NK_SYMBOL_CHEVRON_DOWN, "Move down",
		    i + 1 < count)) {
			from = i;
			to = i + 1;
		}
		if (overlay_button(ctx, NK_SYMBOL_X, "Remove", true))
			remove = i;
		if (channels)
			overlay_label(app, set.items[i].index - 1,
				set.items[i].alias);
		else
			overlay_label(app, i, nullptr);
	}
	launcher_list_end(ctx, scrollbar);
	if (remove != SIZE_MAX) {
		if (channels)
			launcher_remove_overlay(&set, remove);
		else
			launcher_unsubscribe(&set, remove);
		app->options_error = {};
	} else if (from != SIZE_MAX) {
		if (channels)
			launcher_swap_overlays(&set, from, to);
		else
			launcher_swap_subscriptions(&set, from, to);
	}
}

static bool overlay_available(const pl_overlay_set &set, size_t index,
	const char *alias)
{
	for (size_t i = 0; i < set.count; ++i)
		if (set.items[i].index == index + 1 &&
		    !strcmp(set.items[i].alias, alias))
			return false;
	return true;
}

static void draw_available(launcher_window *app, float row)
{
	auto *ctx = &app->render.context;
	const auto &picker = app->picker;
	auto &set = app->draft.overlays;
	bool ready = !overlay_loading(app);
	size_t indexes = ready && picker.indexes ? set.index_count : 0;
	size_t count = 0, choice = 0, selected_index = 0;
	const pl_index_entry *selected = nullptr;
	for (size_t i = 0; i < indexes; ++i) {
		const auto &index = picker.indexes[i].catalog.index;
		for (size_t j = 0; j < index.channel_count; ++j) {
			const auto &entry = index.channels[j];
			++choice;
			if (!overlay_available(set, i, entry.name))
				continue;
			++count;
			if (choice == app->overlay_choice) {
				selected = &entry;
				selected_index = i;
			}
		}
	}
	if (!selected)
		app->overlay_choice = 0;
	char label[OVERLAY_LABEL_SIZE];
	const char *prompt = !ready ? "Loading channels..." :
		count ? "Select a channel" : "No available channels";
	char *caption = nullptr;
	if (selected) {
		launcher_overlay_label(set, picker.indexes, selected_index,
			selected->name, label);
		caption = publisher_gui_display_text(&app->render, label);
		prompt = caption ? caption : label;
	}
	nk_layout_row_template_begin(ctx, row);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_static(ctx, 74 * app->render.scale);
	nk_layout_row_template_end(ctx);
	struct nk_rect bounds = nk_widget_bounds(ctx);
	float height = (row + ctx->style.window.spacing.y) *
		(float)SDL_min(count, (size_t)6) +
		ctx->style.window.combo_padding.y * 2 +
		ctx->style.window.combo_border * 2;
	if (!count)
		nk_widget_disable_begin(ctx);
	if (nk_combo_begin_label(ctx, prompt, nk_vec2(bounds.w, height))) {
		choice = 0;
		nk_layout_row_dynamic(ctx, row, 1);
		for (size_t i = 0; i < indexes; ++i) {
			const auto &index = picker.indexes[i].catalog.index;
			for (size_t j = 0; j < index.channel_count; ++j) {
				const auto &entry = index.channels[j];
				++choice;
				if (!overlay_available(set, i, entry.name) ||
				    !overlay_visible(ctx))
					continue;
				launcher_overlay_label(set, picker.indexes, i,
					entry.name, label);
				char *item = publisher_gui_display_text(
					&app->render, label);
				bool chosen = nk_combo_item_label(ctx,
					item ? item : label, NK_TEXT_LEFT);
				SDL_free(item);
				if (chosen) {
					app->overlay_choice = choice;
					selected = &entry;
					selected_index = i;
				}
			}
		}
		nk_combo_end(ctx);
	} else if (selected) {
		overlay_hint(app, selected_index, bounds);
	}
	SDL_free(caption);
	if (!count)
		nk_widget_disable_end(ctx);
	if (button(ctx, "Add", selected != nullptr) &&
	    launcher_add_overlay(&set, selected_index, selected,
		&app->options_error) == PUBLISHER_OK)
		app->overlay_choice = 0;
}

static bool subscribe(launcher_window *app)
{
	if (*app->index && launcher_subscribe(&app->draft.overlays,
	    app->index, &app->options_error) != PUBLISHER_OK)
		return false;
	app->index[0] = 0;
	return true;
}

static void draw_overlays(launcher_window *app, float height, float row)
{
	auto *ctx = &app->render.context;
	float gap = ctx->style.window.spacing.y;
	float lists = height - 4 * row - 6 * gap - 36 * app->render.scale;
	nk_layout_row_dynamic(ctx, row, 2);
	if (button(ctx, "Subscriptions", app->load_order)) {
		app->load_order = false;
		app->load_pending = false;
		cancel(&app->picker.task);
		app->options_error = {};
	}
	if (button(ctx, "Load order", !app->load_order) && subscribe(app)) {
		app->load_order = true;
		app->overlay_choice = 0;
		app->load_pending = true;
		app->options_error = {};
	}
	if (app->load_order) {
		draw_available(app, row);
		draw_ordered_list(app, SDL_max(row, lists), row * 0.85f);
	} else {
		static const float widths[] = {0.76f, 0.24f};
		nk_layout_row(ctx, NK_DYNAMIC, row, 2, widths);
		nk_flags edit = nk_edit_string_zero_terminated(ctx,
			NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, app->index,
			sizeof(app->index), nk_filter_default);
		if (button(ctx, "Add", *app->index != 0) ||
		    (edit & NK_EDIT_COMMITED))
			subscribe(app);
		draw_ordered_list(app, SDL_max(row, lists), row * 0.85f);
	}
	nk_layout_row_dynamic(ctx, row, 2);
	bool discard = button(ctx, "Cancel", !app->closing);
	bool save = button(ctx, "Save", !app->closing);
	draw_status(app, row + 10 * app->render.scale, nullptr);
	if (discard)
		close_options(app);
	else if (save)
		save_options(app);
}

static void draw_options(launcher_window *app, float height, float row)
{
	struct nk_context *ctx = &app->render.context;
	nk_layout_row_dynamic(ctx, SDL_max(row,
		height - 2 * row - 38 * app->render.scale), 1);
	if (nk_group_begin(ctx, "Launcher options",
		NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR)) {
		const auto &style = ctx->style.window;
		const float label = row * 0.7f;
		const float stride = row + style.spacing.y;
		int fields = 2;
#ifdef __linux__
		fields++;
#endif
		float list_height = nk_window_get_content_region_size(ctx).y -
			style.group_padding.y - label - style.spacing.y -
			(1 + fields) * stride;
		nk_layout_row_dynamic(ctx, row * 0.7f, 1);
		bool fallback = !app->draft.index_count &&
			*PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL;
		nk_label(ctx, fallback ? "Empty list uses the default index" :
			"Index URLs or local paths", NK_TEXT_LEFT);
		static const float widths[] = {0.76f, 0.24f};
		nk_layout_row(ctx, NK_DYNAMIC, row, 2, widths);
		nk_flags edit = nk_edit_string_zero_terminated(ctx,
			NK_EDIT_FIELD | NK_EDIT_SIG_ENTER, app->index,
			sizeof(app->index), nk_filter_default);
		bool add = button(ctx, "Add", *app->index != 0);
		if ((add || (edit & NK_EDIT_COMMITED)) && *app->index &&
			launcher_settings_add(&app->draft, app->index,
				&app->options_error) == PUBLISHER_OK)
			app->index[0] = 0;
		draw_index_list(app, SDL_max(row, list_height), row);
		option_field(ctx, row, "Install path", app->path);
		option_field(ctx, row, "Extra run arguments", app->arguments);
#ifdef __linux__
		option_field(ctx, row, "Wine executable", app->wine);
#endif
		nk_group_end(ctx);
	}
	nk_layout_row_dynamic(ctx, row, 2);
	bool cancel_options = button(ctx, "Cancel", !app->closing);
	bool save = button(ctx, "Save", !app->closing);
	draw_status(app, row + 10 * app->render.scale, nullptr);
	if (cancel_options)
		close_options(app);
	else if (save)
		save_options(app);
}

static void dispatch(launcher_window *app, launcher_command action, size_t row);

static void draw_legacy_migration(launcher_window *app)
{
	auto *ctx = &app->render.context;
	float scale = app->render.scale;
	auto area = nk_window_get_content_region(ctx);
	float width = SDL_min(area.w, 476 * scale);
	bool same = app->migration.in_place;
	float height = SDL_min(area.h, (same ? 255 : 240) * scale);
	auto bounds = nk_rect((area.w - width) / 2, (area.h - height) / 2,
		width, height);
	nk_fill_rect(nk_window_get_canvas(ctx), area, 0, nk_rgba(0, 0, 0, 160));
	if (!nk_popup_begin(ctx, NK_POPUP_STATIC, same ?
	    "Migrate your game here?" : "Reuse Sweet Tea files?",
	    NK_WINDOW_TITLE, bounds))
		return;
	nk_layout_row_dynamic(ctx, 42 * scale, 1);
	char *path = display_text(app, app->migration.source);
	auto location = nk_widget_bounds(ctx);
	nk_label_colored_wrap(ctx, path ? path : app->migration.source,
		nk_rgb(141, 205, 255));
	if (nk_input_is_mouse_hovering_rect(&ctx->input, location))
		nk_tooltip(ctx, path ? path : app->migration.source);
	SDL_free(path);
	nk_layout_row_dynamic(ctx, (same ? 94 : 52) * scale, 1);
	nk_label_wrap(ctx, same ?
		"Sweet Tea will reuse your game data and manage updates in "
		"this folder. Once the update is ready, it will back up old "
		"archives and replaced game files in .launcher/sweet-tea. "
		"Your screenshots and settings will stay in place." :
		"Reuse compatible game files from this folder to reduce the "
		"download. The original installation will stay intact.");
	if (!same) {
		nk_layout_row_dynamic(ctx, 30 * scale, 1);
		nk_checkbox_label(ctx, "Don't ask again",
			&app->migration.dont_ask);
	}
	nk_layout_row_dynamic(ctx, 34 * scale, same ? 3 : 2);
	bool skip = nk_button_label(ctx, same ?
		(app->migration.action == LAUNCHER_MIGRATE ? "Cancel" :
		 "Install normally") : "Skip");
	bool change = same && nk_button_label(ctx, "Change folder");
	bool reuse = nk_button_label(ctx, same ? "Migrate" : "Reuse files");
	bool dismiss = app->migration.dismiss;
	if (skip || reuse || dismiss || change)
		nk_popup_close(ctx);
	nk_popup_end(ctx);
	if (dismiss || change) {
		free(app->migration.source);
		app->migration = {};
		if (change)
			open_options(app);
	} else if (skip || reuse) {
		answer_legacy_migration(app, reuse);
	}
}

static void draw_window(launcher_window *app)
{
	struct nk_context *ctx = &app->render.context;
	int width = 0, height = 0;
	SDL_GetRenderOutputSize(app->render.renderer, &width, &height);
	float row = 32 * app->render.scale;
	struct nk_rect bounds = nk_rect(0, 0, (float)width, (float)height);
	auto controls = controls_for(app);
	auto action = LAUNCHER_NONE;
	if (nk_begin(ctx, "Launcher", bounds, NK_WINDOW_NO_SCROLLBAR)) {
		action = launcher_menu(&app->render, row, controls);
		float remaining = height - row - ctx->style.window.spacing.y;
		if (app->editing_overlays)
			draw_overlays(app, remaining, row);
		else if (app->options)
			draw_options(app, remaining, row);
		else {
			auto button = draw_main(app, remaining, row, controls);
			if (action == LAUNCHER_NONE)
				action = button;
		}
		if (app->about) {
			app->about = launcher_about(&app->render,
				app->dismiss_about);
			action = LAUNCHER_NONE;
		} else if (app->migration.source) {
			draw_legacy_migration(app);
			action = LAUNCHER_NONE;
		} else if (app->refresh_key && controls.refresh) {
			action = LAUNCHER_REFRESH;
		}
		app->dismiss_about = false;
	}
	nk_end(ctx);
	app->refresh_key = false;
	if (!app->closing)
		dispatch(app, action, controls.selected);
}

static void request_close(launcher_window *app)
{
	app->closing = 1;
	cancel(&app->fetch.task);
	cancel(&app->picker.task);
	cancel(&app->install.task);
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	cancel(&app->self_update.task);
#endif
}

#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
static bool confirm_launcher_update(launcher_window *app, const char *version)
{
	char message[256];
	SDL_snprintf(message, sizeof(message),
		"Publisher Launcher %s is available. You are using %s.\n\n"
		"Download and replace this launcher? It will restart "
		"after the update.", version, PUBLISHER_LAUNCHER_VERSION);
	const SDL_MessageBoxButtonData buttons[] = {
		{0, 1, "Update launcher"},
		{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT |
			SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Later"},
	};
	const SDL_MessageBoxData dialog = {SDL_MESSAGEBOX_INFORMATION,
		app->render.window, "Launcher update available", message,
		SDL_arraysize(buttons), buttons, nullptr};
	int choice = 0;
	return SDL_ShowMessageBox(&dialog, &choice) && choice == 1;
}

static void show_launcher_update_error(launcher_window *app)
{
	publisher_error error = app->self_update.task.error;
	clear_self_update(&app->self_update);
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Launcher update failed",
		error.message, app->render.window);
}

static void check_for_updates(launcher_window *app, bool manual)
{
	auto *work = &app->self_update;
	if (working(&work->task)) {
		work->manual = manual;
		return;
	}
	clear_self_update(work);
	work->manual = manual;
	work->task.thread = SDL_CreateThread(update_launcher,
		"launcher update check", work);
	if (!work->task.thread)
		px_fail(&work->task.error, PUBLISHER_IO,
			"Cannot start the launcher update check.");
}

static void poll_self_update(launcher_window *app)
{
	self_update_work *work = &app->self_update;
	if (app->closing || (working(&work->task) && !completed(&work->task)))
		return;
	if (work->stage == SELF_UPDATE_DOWNLOAD) {
		if (work->task.error.status != PUBLISHER_OK) {
			show_launcher_update_error(app);
			return;
		}
		work->stage = SELF_UPDATE_READY;
		catalog_work *fetch = &app->fetch;
		if (working(&fetch->task) && fetch->kind == CATALOG_READ)
			refresh_catalog(app);
		else
			cancel(&fetch->task);
	}
	if (work->stage == SELF_UPDATE_READY) {
		if (working(&app->fetch.task))
			return;
		if (launcher_update_run(&work->update_file,
		    &work->task.error) == PUBLISHER_OK)
			request_close(app);
		else
			show_launcher_update_error(app);
		return;
	}
	if (app->options || app->about || working(&app->install.task))
		return;
	if (work->task.error.status != PUBLISHER_OK) {
		if (work->manual)
			show_launcher_update_error(app);
		return;
	}
	if (!*work->release.version) {
		if (work->manual) {
			work->manual = false;
			SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION,
				"Launcher updates", "No newer release found.",
				app->render.window);
		}
		return;
	}
	if (!confirm_launcher_update(app, work->release.version)) {
		clear_self_update(work);
		return;
	}
	work->stage = SELF_UPDATE_DOWNLOAD;
	work->task = {};
	work->task.thread = SDL_CreateThread(update_launcher, "launcher update",
		work);
	if (!work->task.thread) {
		px_fail(&work->task.error, PUBLISHER_IO,
			"Cannot start the launcher update download.");
		show_launcher_update_error(app);
	}
}
#endif

static bool confirm_discard(launcher_window *app)
{
	const SDL_MessageBoxButtonData buttons[] = {
		{0, 1, "Discard"},
		{SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT |
			SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, "Cancel"}
	};
	const SDL_MessageBoxData dialog = {SDL_MESSAGEBOX_WARNING,
		app->render.window, "Discard pending update?",
		"Discard staged files for this installation? You may need "
		"to run Update and download files again before playing.",
		SDL_arraysize(buttons), buttons, nullptr};
	int choice = 0;
	return SDL_ShowMessageBox(&dialog, &choice) && choice == 1;
}

static void dispatch(launcher_window *app, launcher_command action, size_t row)
{
	switch (action) {
	case LAUNCHER_NONE:
		break;
	case LAUNCHER_REFRESH:
		refresh_catalog(app);
		start_install(app, INSTALL_READ, 0);
		break;
	case LAUNCHER_GAME_FOLDER:
		launcher_open_folder(&app->render, app->settings.install_path);
		break;
	case LAUNCHER_SETTINGS_FOLDER: {
		char *path = SDL_GetPrefPath(nullptr, "Publisher");
		launcher_open_folder(&app->render, path);
		SDL_free(path);
		break;
	}
	case LAUNCHER_VIEW_LOG: {
		char *path = cli_log_path();
		if (!launcher_open_log(path, SDL_OpenURL))
			SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
				"Cannot open log", path ? path :
				"The launcher log is unavailable.",
				app->render.window);
		free(path);
		break;
	}
	case LAUNCHER_EXIT:
		request_close(app);
		break;
	case LAUNCHER_PLAY:
		start_install(app, INSTALL_PLAY, 0);
		break;
	case LAUNCHER_UPDATE:
	case LAUNCHER_REPAIR:
	case LAUNCHER_MIGRATE:
		check_legacy_migration(app, action, row);
		break;
	case LAUNCHER_DISCARD:
		if (confirm_discard(app))
			start_install(app, INSTALL_DISCARD, 0);
		break;
	case LAUNCHER_PREFERENCES:
		open_options(app);
		break;
	case LAUNCHER_OVERLAYS:
		open_options(app, true);
		break;
	case LAUNCHER_ABOUT:
		app->about = true;
		break;
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	case LAUNCHER_CHECK:
		check_for_updates(app, true);
		break;
#endif
	default:
		launcher_open_link(&app->render, action);
		break;
	}
}

static void process_input(launcher_window *app)
{
	SDL_Event event;
	bool received = SDL_WaitEventTimeout(&event,
		workers_running(app) || app->render.pending_size ? 16 : 40);
	publisher_gui_renderer_begin(&app->render);
	while (received) {
		if (event.type == SDL_EVENT_QUIT ||
			event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
			request_close(app);
		if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
		    event.key.key == SDLK_F5)
			app->refresh_key = true;
		if (app->about && event.type == SDL_EVENT_KEY_DOWN &&
		    event.key.key == SDLK_ESCAPE)
			app->dismiss_about = true;
		if (app->migration.source && event.type == SDL_EVENT_KEY_DOWN &&
		    event.key.key == SDLK_ESCAPE)
			app->migration.dismiss = true;
		if (!app->closing)
			publisher_gui_renderer_event(&app->render, &event);
		received = SDL_PollEvent(&event);
	}
	publisher_gui_renderer_end(&app->render);
}

static void clear_window(launcher_window *app)
{
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	clear_self_update(&app->self_update);
#endif
	clear_fetch(&app->fetch);
	clear_picker(&app->picker);
	clear_install(&app->install);
	clear_catalog(app);
	launcher_settings_clear(&app->settings);
	launcher_settings_clear(&app->draft);
	pl_play_record_free(&app->installed);
	free(app->preferences);
	free(app->migration_preferences);
	free(app->migration.source);
	free(app->about_path);
	publisher_gui_renderer_close(&app->render);
	free(app);
}

int publisher_launcher_gui_run(void)
{
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	launcher_update_cleanup();
#endif
	auto *app = (launcher_window *)calloc(1, sizeof(launcher_window));
	if (!app) {
		fputs("Publisher Launcher: Cannot allocate the window.\n",
			stderr);
		return 1;
	}
	app->installed_row = SIZE_MAX;
	if (!publisher_gui_renderer_open_named(&app->render,
		"Publisher Launcher", 720, 560, 480, 360)) {
		fprintf(stderr, "Publisher Launcher: %s\n", app->render.error);
		clear_window(app);
		return 1;
	}
	launcher_preferences_path("launcher-about-version", &app->about_path,
		nullptr);
	launcher_preferences_path("sweet-tea-migration",
		&app->migration_preferences, nullptr);
	app->about = launcher_about_due(app->about_path,
		PUBLISHER_LAUNCHER_VERSION);
	publisher_status status = launcher_preferences_path(
		"launcher-settings.json", &app->preferences,
		&app->install_error);
	if (status == PUBLISHER_OK)
		status = launcher_settings_load_or_default(app->preferences,
			PUBLISHER_LAUNCHER_DEFAULT_INDEX_URL, &app->settings,
			&app->install_error);
	if (status == PUBLISHER_NOT_FOUND)
		app->install_error = {};
	if (status == PUBLISHER_OK && !*text(app->settings.install_path)) {
		/* Suggest the old game folder without persisting it or
		 * changing any game files before the player agrees. */
		bool prompt = false, in_place = false;
		char *source = nullptr;
		auto found = launcher_check_legacy_migration(
			app->migration_preferences, false, &source, &prompt,
			nullptr, nullptr, &in_place);
		if (found == PUBLISHER_OK && prompt)
			app->suggested_install = launcher_settings_set_options(
				&app->settings, source, app->settings.arguments,
				app->settings.wine_runner, nullptr) ==
				PUBLISHER_OK;
		free(source);
	}
	if (status == PUBLISHER_OK) {
		app->refresh = 1;
		start_install(app, INSTALL_READ, 0);
	}
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
	check_for_updates(app, false);
#endif
	bool remember = app->about && app->about_path;
	int result = 0;
	for (;;) {
		process_input(app);
		poll_workers(app);
#ifdef PUBLISHER_LAUNCHER_SELF_UPDATE
		poll_self_update(app);
#endif
		if (app->closing && !workers_running(app))
			break;
		draw_window(app);
		if (!publisher_gui_renderer_draw(&app->render)) {
			fprintf(stderr, "Publisher Launcher: %s\n",
				app->render.error);
			result = 1;
			break;
		}
		if (remember) {
			publisher_error error = {};
			if (launcher_about_seen(app->about_path,
			    PUBLISHER_LAUNCHER_VERSION, &error) != PUBLISHER_OK)
				SDL_Log("%s", error.message);
			remember = false;
		}
	}
	clear_window(app);
	return result;
}
