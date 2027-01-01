#include "main.h"
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

void message_error(gui_app *app, const publisher_error *error)
{
	app->error = 1;
	SDL_snprintf(app->message, sizeof(app->message), "%s: %s",
		publisher_status_name(error->status), error->message);
}

static void clear_input(gui_app *app)
{
	struct nk_input *input = &app->render.context.input;
	memset(&input->keyboard, 0, sizeof(input->keyboard));
	memset(input->mouse.buttons, 0, sizeof(input->mouse.buttons));
	input->mouse.scroll_delta = nk_vec2(0, 0);
	app->scrollbar_drag = NULL;
	SDL_free(app->render.pending_text);
	app->render.pending_text = NULL;
	app->render.pending_size = 0;
	app->render.pending_offset = 0;
	app->editor_target = -1;
	app->focus_filter = 0;
}

int gui_background_read(const gui_app *app)
{
	return app->busy &&
		((app->submitted.command == GUI_VERSION &&
		  app->version_loading) ||
		(app->submitted.command == GUI_RELEASE &&
		 app->release_inspector.loading));
}

int submit(gui_app *app, const gui_request *request,
	publisher_error *out_error)
{
	if (out_error)
		*out_error = {};
	if (app->busy) {
		if (out_error) {
			out_error->status = PUBLISHER_BUSY;
			SDL_strlcpy(out_error->message,
				"Wait for the current operation to finish.",
				sizeof(out_error->message));
		}
		return 0;
	}
	int release_read = request->command == GUI_RELEASE &&
		app->release_inspector.loading;
	gui_request bound = *request;
	int repository_bound = request->command == GUI_ADD ||
		request->command == GUI_PACK_REPOSITORY ||
		request->command == GUI_EXPORT_WIP ||
		(request->command == GUI_VERSION &&
		 request->version_scope == GUI_VERSION_ACTIVE) ||
		request->command == GUI_SELECT ||
		request->command == GUI_SELECT_BATCH ||
		request->command == GUI_SELECT_DESTINATION ||
		(request->command == GUI_NEW_DRAFT && request->include_latest);
	if (repository_bound && !bound.repository && app->snapshot)
		bound.repository = app->snapshot->repository;
	publisher_error error = {};
	publisher_status status = gui_controller_submit(app->controller,
		&bound, &error);
	if (status != PUBLISHER_OK) {
		if (out_error)
			*out_error = error;
		if (release_read)
			return 0;
		if (gui_workspace_command(request->command) ||
			(request->command == GUI_SOURCE &&
			 app->modal == MODAL_WORKSPACE &&
			 app->workspace_mode == GUI_WORKSPACE_CURRENT))
			app->workspace_error = error;
		if ((request->command == GUI_CHANNEL_SET ||
			request->command == GUI_CHANNEL_REMOVE ||
			request->command == GUI_CHANNEL_DISPLAY) &&
			(app->modal == MODAL_CHANNEL ||
			 app->modal == MODAL_CHANNEL_DISPLAY))
			app->channel_error = error;
		if (request->command >= GUI_REPOSITORY_ADD &&
			request->command <= GUI_REPOSITORY_CREATE)
			app->repository_error = error;
		if (request->command == GUI_REVIEW ||
			request->command == GUI_PUBLISH)
			app->publish_error = error;
		if (request->command == GUI_EDIT_RELEASE)
			app->edit_release_error = error;
		if (request->command == GUI_ARCHIVE_ADD ||
			request->command == GUI_ARCHIVE_REMOVE ||
			request->command == GUI_SELECT_DESTINATION)
			app->destination_error = error;
		message_error(app, &error);
		return 0;
	}
	if (request->command == GUI_PREVIEW || request->command == GUI_REFRESH)
		gui_review_clear(&app->review);
	memset(&app->submitted, 0, sizeof(app->submitted));
	app->submitted.command = request->command;
	app->submitted.count = request->count;
	app->submitted.addition_count = request->addition_count;
	app->submitted.selection_count = request->selection_count;
	app->submitted.version_scope = request->version_scope;
	app->submitted.kind = request->kind;
	app->submitted.pack_action = request->pack_action;
	app->submitted.pack_apply = request->pack_apply;
	if (request->archive) {
		SDL_strlcpy(app->submitted_archive, request->archive,
			sizeof(app->submitted_archive));
		app->submitted.archive = app->submitted_archive;
	}
	if (bound.repository) {
		SDL_strlcpy(app->submitted_repository, bound.repository,
			sizeof(app->submitted_repository));
		app->submitted.repository = app->submitted_repository;
	}
	if (request->name) {
		SDL_strlcpy(app->submitted_name, request->name,
			sizeof(app->submitted_name));
		app->submitted.name = app->submitted_name;
	}
	if (request->release) {
		SDL_strlcpy(app->submitted_release, request->release,
			sizeof(app->submitted_release));
		app->submitted.release = app->submitted_release;
	}
	if (request->version) {
		SDL_strlcpy(app->submitted_version, request->version,
			sizeof(app->submitted_version));
		app->submitted.version = app->submitted_version;
	}
	if (request->path) {
		SDL_strlcpy(app->submitted_path, request->path,
			sizeof(app->submitted_path));
		app->submitted.path = app->submitted_path;
	}
	app->busy = 1;
	app->cancel_requested = 0;
	app->close_requested = 0;
	if (!release_read) {
		clear_input(app);
		app->error = 0;
		SDL_strlcpy(app->message, "Working", sizeof(app->message));
	}
	return 1;
}

void command(gui_app *app, gui_command kind)
{
	gui_request request = {};
	request.command = kind;
	submit(app, &request);
}

void gui_draft_ui_clear(gui_app *app)
{
	table_clear(&app->draft_groups);
	gui_keys_clear(&app->draft_collapsed);
	gui_archive_removal_clear(&app->archive_removal);
	app->picker_kind = PUBLISHER_AUTO;
	app->picker_archive[0] = 0;
	app->destination_error = {};
}

void gui_publish_review_clear(gui_app *app)
{
	publisher_release_free(&app->reviewed_release);
	publisher_changes_free(&app->reviewed_changes);
	app->publish_review_token[0] = 0;
	app->publish_review_loading = 0;
	app->publish_review_pending = 0;
	app->publish_review_refreshed = 0;
	app->publish_error = {};
	app->publication_completed = 0;
	app->completed_release[0] = 0;
}

void refresh_publish_review(gui_app *app)
{
	publisher_release_free(&app->reviewed_release);
	publisher_changes_free(&app->reviewed_changes);
	app->publish_review_token[0] = 0;
	app->publish_review_pending = 1;
	if (app->busy || !app->controller)
		return;
	gui_request request = {};
	request.command = GUI_REVIEW;
	app->publish_review_loading = submit(app, &request);
	app->publish_review_pending = 0;
}

static void restore_dialog(gui_app *app)
{
	app->workspace_mode = GUI_WORKSPACE_CHOOSE;
	open_modal(app, MODAL_WORKSPACE);
	SDL_strlcpy(app->source, app->startup_session.source
		? app->startup_session.source : "", sizeof(app->source));
	SDL_strlcpy(app->workspace, app->startup_session.workspace
		? app->startup_session.workspace : "", sizeof(app->workspace));
}

void restore_workspace(gui_app *app, const char *preferences_file)
{
	gui_session_clear(&app->startup_session);
	app->restoring_workspace = 0;
	publisher_error error = {};
	publisher_status status = preferences_file
		? gui_session_load(preferences_file, &app->startup_session,
			&error) : PUBLISHER_NOT_FOUND;
	if (status == PUBLISHER_NOT_FOUND) {
		app->workspace_mode = GUI_WORKSPACE_CHOOSE;
		open_modal(app, MODAL_WORKSPACE);
		return;
	}
	if (status != PUBLISHER_OK) {
		restore_dialog(app);
		app->workspace_error = error;
		message_error(app, &error);
		return;
	}
	gui_request request = {};
	request.command = GUI_OPEN;
	request.source = app->startup_session.source;
	request.path = app->startup_session.workspace;
	app->modal = MODAL_NONE;
	if (submit(app, &request)) {
		app->restoring_workspace = 1;
	} else {
		publisher_error error = app->workspace_error;
		restore_dialog(app);
		app->workspace_error = error;
		gui_session_clear(&app->startup_session);
	}
}

int gui_process_event(gui_app *app, const SDL_Event *event)
{
	if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST ||
		event->type == SDL_EVENT_WINDOW_RESIZED ||
		event->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
		event->type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED)
		app->scrollbar_drag = NULL;
	if (event->type == SDL_EVENT_QUIT ||
		event->type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
		if (!app->busy)
			return 1;
		app->close_requested = 1;
		return 0;
	}
	if (app->busy && !gui_background_read(app)) {
		gui_command command = app->submitted.command;
		switch (event->type) {
		case SDL_EVENT_KEY_DOWN:
		case SDL_EVENT_KEY_UP:
		case SDL_EVENT_TEXT_INPUT:
		case SDL_EVENT_TEXT_EDITING:
		case SDL_EVENT_TEXT_EDITING_CANDIDATES:
		case SDL_EVENT_MOUSE_WHEEL:
			return 0;
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_BUTTON_UP:
			if (!gui_operation_cancellable(command) ||
				app->cancel_requested)
				return 0;
			break;
		default:
			break;
		}
	}
	if (event->type == SDL_EVENT_KEY_DOWN)
		gui_ui_key(app, &event->key);
	SDL_Event copy = *event;
	publisher_gui_renderer_event(&app->render, &copy);
	return 0;
}

static int different(const char *a, const char *b)
{
	return (a == NULL) != (b == NULL) || (a && strcmp(a, b));
}

static void reset_context(gui_app *app, int preserve_published = 0)
{
	gui_draft_ui_clear(app);
	gui_publish_review_clear(app);
	app->version_name[0] = 0;
	app->version_id[0] = 0;
	app->version_repository[0] = 0;
	app->version_loading = 0;
	app->version_error = {};
	gui_additions_clear(&app->pending_files);
	picker_clear(app);
	gui_keys_clear(&app->repository_expanded);
	table_clear(&app->added_table);
	table_clear(&app->draft_table);
	if (!preserve_published) {
		table_clear(&app->releases_table);
		table_clear(&app->channels_table);
		gui_release_inspector_clear(&app->release_inspector);
	}
	free(app->inspector_key);
	app->inspector_key = NULL;
	app->inspector_region = REGION_NONE;
	app->focus_region = REGION_NONE;
	app->selected_name[0] = 0;
	app->selected_version[0] = 0;
	app->selected_archive[0] = 0;
	app->placement_dirty = 0;
	app->placement_stale = 0;
	app->bound_version[0] = 0;
	app->bound_archive[0] = 0;
	app->bound_kind = PUBLISHER_AUTO;
	app->channel_name[0] = 0;
	app->channel_release[0] = 0;
	app->channel_create = 0;
	app->channel_error = {};
	app->release_name[0] = 0;
	app->draft_all = 1;
	app->tab = GUI_TAB_FILES;
	app->launch_dirty = 0;
	app->launch_text_active = 0;
	app->focus_launch = 0;
	gui_review_clear(&app->review);
}

static void reset_repository_context(gui_app *app)
{
	if (app->version_scope == GUI_VERSION_ACTIVE) {
		app->version_name[0] = 0;
		app->version_id[0] = 0;
		app->version_repository[0] = 0;
		app->version_loading = 0;
		app->version_error = {};
	}
	gui_additions_clear(&app->pending_files);
	if (app->modal == MODAL_REFERENCE && app->picker_manual) {
		table_clear(&app->picker_table);
		gui_keys_clear(&app->picker_expanded);
		gui_keys_clear(&app->picker_versions);
	} else {
		picker_clear(app);
	}
	gui_keys_clear(&app->repository_expanded);
	table_clear(&app->added_table);
	if (app->inspector_region == REGION_ADDED) {
		free(app->inspector_key);
		app->inspector_key = NULL;
		app->inspector_region = REGION_NONE;
	}
	if (app->focus_region == REGION_ADDED)
		app->focus_region = REGION_NONE;
}

static void focus_named_row(gui_table *table, const char *name)
{
	free(table->focus);
	table->focus = NULL;
	gui_keys_clear(&table->selected);
	table->scroll_focus = 0;
	if (!name)
		return;
	size_t size = strlen(name) + 1;
	table->focus = (char *)malloc(size);
	if (table->focus)
		memcpy(table->focus, name, size);
	gui_keys_add(&table->selected, name);
	table->scroll_focus = 1;
}

void view_published_release(gui_app *app)
{
	if (!gui_release_select(app, app->completed_release))
		return;
	app->modal = MODAL_NONE;
	app->tab = GUI_TAB_PUBLISHED;
	app->focus_region = REGION_RELEASES;
	gui_release_pump(app);
}

void gui_release_pump(gui_app *app)
{
	gui_release_inspector *state = &app->release_inspector;
	if (app->busy || app->close_requested ||
		app->tab != GUI_TAB_PUBLISHED || app->modal != MODAL_NONE ||
		!app->snapshot || !state->workspace || !state->name ||
		different(state->workspace, app->snapshot->workspace))
		return;
	uint64_t generation = gui_release_inspector_started(state);
	if (!generation)
		return;
	gui_request request = {};
	request.command = GUI_RELEASE;
	request.name = state->name;
	publisher_error error = {};
	if (!submit(app, &request, &error))
		gui_release_inspector_complete(state, state->workspace,
			state->name, generation, error.status, &error, NULL);
}

int gui_release_select(gui_app *app, const char *name, int reload)
{
	if (!app->snapshot || !app->snapshot->workspace || !name || !*name)
		return 0;
	size_t size = strlen(name) + 1;
	char *focus = (char *)malloc(size);
	publisher_error error = {};
	if (!focus) {
		error.status = PUBLISHER_MEMORY;
		SDL_strlcpy(error.message, "Cannot select this release",
			sizeof(error.message));
		message_error(app, &error);
		return 0;
	}
	memcpy(focus, name, size);
	if (gui_release_inspector_select(&app->release_inspector,
		app->snapshot->workspace, focus, reload, &error) !=
		PUBLISHER_OK) {
		free(focus);
		message_error(app, &error);
		return 0;
	}
	gui_table *table = &app->releases_table;
	int changed = !table->focus || strcmp(table->focus, focus);
	free(table->focus);
	table->focus = focus;
	table->scroll_focus |= changed;
	app->focus_region = REGION_RELEASES;
	gui_release_pump(app);
	return 1;
}

void gui_release_retry(gui_app *app)
{
	gui_release_inspector *state = &app->release_inspector;
	if (state->name && !app->busy)
		gui_release_select(app, state->name, 1);
}

void gui_release_cancel(gui_app *app)
{
	gui_release_inspector *state = &app->release_inspector;
	int running = app->busy && state->loading &&
		app->submitted.command == GUI_RELEASE;
	gui_release_inspector_cancel(state);
	if (running) {
		gui_controller_cancel(app->controller);
		app->cancel_requested = 1;
	}
}

static int release_available(const gui_snapshot *snapshot, const char *name)
{
	const char *const *names = publisher_strings_data(snapshot->releases);
	for (size_t i = 0; i < publisher_strings_count(snapshot->releases); ++i)
		if (!strcmp(names[i], name))
			return 1;
	return 0;
}

static void restore_release_focus(gui_app *app)
{
	gui_release_inspector *state = &app->release_inspector;
	if (!state->name || !app->snapshot ||
		different(state->workspace, app->snapshot->workspace))
		return;
	if (app->snapshot->releases &&
		!release_available(app->snapshot, state->name)) {
		gui_release_inspector_remove(state, state->workspace,
			state->name);
		free(app->releases_table.focus);
		app->releases_table.focus = NULL;
		gui_keys_clear(&app->releases_table.selected);
		return;
	}
	if (!app->releases_table.focus ||
		strcmp(app->releases_table.focus, state->name))
		focus_named_row(&app->releases_table, state->name);
}

static int adopt_published_release(gui_app *app, gui_snapshot *snapshot,
	publisher_error *error)
{
	const publisher_release_info *info =
		publisher_release_info_get(snapshot->inspected);
	const char *name = info ? info->name : app->submitted.name;
	gui_release_inspector *state = &app->release_inspector;
	if (gui_release_inspector_select(state, snapshot->workspace, name, 1,
		error) != PUBLISHER_OK)
		return 0;
	if (snapshot->inspected) {
		uint64_t generation = gui_release_inspector_started(state);
		gui_release_inspector_complete(state, snapshot->workspace, name,
			generation, PUBLISHER_OK, NULL, &snapshot->inspected);
	}
	focus_named_row(&app->releases_table, name);
	return 1;
}

static int placement_removed(gui_app *app, const gui_snapshot *snapshot)
{
	if (!*app->selected_name || !snapshot->selections)
		return 0;
	int removed = snapshot->command == GUI_REMOVE &&
		snapshot->status == PUBLISHER_OK && app->submitted.name &&
		!strcmp(app->submitted.name, app->selected_name);
	for (size_t i = 0; snapshot->command == GUI_REMOVE_BATCH &&
		i < snapshot->selection_result_count; ++i) {
		const gui_selection_result *row =
			snapshot->selection_results + i;
		if (row->state == GUI_ITEM_SUCCEEDED &&
			!strcmp(row->name, app->selected_name))
			removed = 1;
	}
	const publisher_selection *before = publisher_selections_data(
		app->snapshot ? app->snapshot->selections : nullptr);
	for (size_t i = 0; snapshot->command == GUI_ARCHIVE_REMOVE &&
		snapshot->status == PUBLISHER_OK && app->submitted.archive &&
		app->snapshot && i < publisher_selections_count(
			app->snapshot->selections); ++i)
		if (!strcmp(before[i].name, app->selected_name) &&
			before[i].kind == PUBLISHER_ASSET &&
			before[i].archive &&
			!strcmp(before[i].archive, app->submitted.archive))
			removed = 1;
	const publisher_selection *after = publisher_selections_data(
		snapshot->selections);
	for (size_t i = 0; removed &&
		i < publisher_selections_count(snapshot->selections); ++i)
		if (!strcmp(after[i].name, app->selected_name))
			return 0;
	return removed;
}

/* Consume one owned worker completion on the main thread. */
static void complete_controller_snapshot(gui_app *app, gui_snapshot *snapshot)
{
	int release_read = snapshot->command == GUI_RELEASE &&
		app->release_inspector.loading &&
		app->submitted.command == GUI_RELEASE;
	int retain_context = release_read && app->snapshot &&
		app->snapshot->workspace && (!snapshot->workspace ||
		 snapshot->refresh_error.status != PUBLISHER_OK);
	const char *workspace = snapshot->workspace;
	if (!workspace && retain_context)
		workspace = app->snapshot->workspace;
	if (!release_read)
		clear_input(app);
	if (release_read)
		gui_release_inspector_complete(&app->release_inspector,
			workspace, app->submitted.name,
			app->release_inspector.inflight_generation,
			snapshot->status, &snapshot->error,
			&snapshot->inspected);
	app->busy = 0;
	app->cancel_requested = 0;
	gui_activity_append(&app->activity, &app->submitted, snapshot);
	if (app->activity.count)
		app->activity_index = app->activity.count - 1;
	if (retain_context) {
		/* A metadata read cannot change the workspace. Keep the
		 * complete view if its accompanying refresh was partial.
		 */
		gui_snapshot_free(&snapshot);
		gui_release_pump(app);
		return;
	}
	int success = snapshot->status == PUBLISHER_OK;
	if (gui_workspace_command(snapshot->command) ||
		(snapshot->command == GUI_SOURCE &&
		 app->modal == MODAL_WORKSPACE &&
		 app->workspace_mode == GUI_WORKSPACE_CURRENT))
		app->workspace_error = success ? publisher_error{}
			: snapshot->error;
	if ((snapshot->command == GUI_CHANNEL_SET ||
		snapshot->command == GUI_CHANNEL_REMOVE ||
		snapshot->command == GUI_CHANNEL_DISPLAY) &&
		(app->modal == MODAL_CHANNEL || app->modal == MODAL_CHANNEL_DISPLAY))
		app->channel_error = success ? publisher_error{}
			: snapshot->error;
	int repository_command = snapshot->command >= GUI_REPOSITORY_ADD &&
		snapshot->command <= GUI_REPOSITORY_CREATE;
	if (repository_command)
		app->repository_error = success ? publisher_error{}
			: snapshot->error;
	if (snapshot->command == GUI_ARCHIVE_ADD ||
		snapshot->command == GUI_ARCHIVE_REMOVE ||
		snapshot->command == GUI_SELECT_DESTINATION)
		app->destination_error = snapshot->error;
	if (snapshot->command == GUI_EDIT_RELEASE)
		app->edit_release_error = snapshot->error;
	int setup = success && gui_workspace_command(snapshot->command);
	int replaced_draft = success && (snapshot->command == GUI_NEW_DRAFT ||
		snapshot->command == GUI_EDIT_RELEASE);
	int source_changed = (success && snapshot->command == GUI_SOURCE) ||
		!app->snapshot || different(snapshot->source,
			app->snapshot->source);
	int workspace_identity_changed = !app->snapshot ||
		different(snapshot->workspace, app->snapshot->workspace);
	int workspace_changed = setup || workspace_identity_changed;
	int repository_changed = !app->snapshot ||
		different(snapshot->repository, app->snapshot->repository);
	if (placement_removed(app, snapshot)) {
		gui_keys_remove(&app->draft_table.selected, app->selected_name);
		app->placement_dirty = app->placement_stale = 0;
		app->selected_name[0] = 0;
		app->selected_version[0] = 0;
		app->selected_archive[0] = 0;
		app->selected_kind = PUBLISHER_AUTO;
		app->bound_version[0] = 0;
		app->bound_archive[0] = 0;
		app->bound_kind = PUBLISHER_AUTO;
		free(app->inspector_key);
		app->inspector_key = nullptr;
	}
	tables_invalidate(app);
	if (workspace_changed || replaced_draft)
		reset_context(app, !workspace_identity_changed);
	else if (repository_changed)
		reset_repository_context(app);
	if (source_changed || setup) {
		gui_additions_clear(&app->pending_files);
		gui_review_clear(&app->review);
	}
	if (!workspace_changed && app->snapshot &&
		app->snapshot->inspected_version &&
		(!repository_changed || app->snapshot->version_scope ==
		 GUI_VERSION_WORKSPACE) && snapshot->command != GUI_VERSION &&
		!snapshot->inspected_version) {
		snapshot->inspected_version = app->snapshot->inspected_version;
		snapshot->inspected_name = app->snapshot->inspected_name;
		snapshot->inspected_version_id =
			app->snapshot->inspected_version_id;
		snapshot->version_scope = app->snapshot->version_scope;
		app->snapshot->inspected_version = NULL;
		app->snapshot->inspected_name = NULL;
		app->snapshot->inspected_version_id = NULL;
	}
	launch_choices_clear(app);
	gui_snapshot_free(&app->snapshot);
	app->snapshot = snapshot;
	if (snapshot->command == GUI_EXPORT_WIP) {
		app->pack_error = snapshot->error;
		if (success)
			app->modal = MODAL_NONE;
	}
	if (snapshot->command == GUI_PACK_REPOSITORY &&
		app->modal == MODAL_PACK_REPOSITORY) {
		app->pack_error = snapshot->error;
		app->pack_review_ready = success && !app->submitted.pack_apply;
		if (success && app->submitted.pack_apply)
			app->modal = MODAL_NONE;
	}
	if (snapshot->command == GUI_ARCHIVE_REMOVE && !success &&
		snapshot->status == PUBLISHER_CONFLICT &&
		app->archive_removal.archive)
		gui_archive_removal_set(&app->archive_removal,
			snapshot->selections, app->archive_removal.archive);
	if (snapshot->command == GUI_REVIEW) {
		app->publish_review_loading = 0;
		if (success && snapshot->reviewed && snapshot->review_changes) {
			publisher_release_free(&app->reviewed_release);
			publisher_changes_free(&app->reviewed_changes);
			app->reviewed_release = snapshot->reviewed;
			app->reviewed_changes = snapshot->review_changes;
			snapshot->reviewed = NULL;
			snapshot->review_changes = NULL;
			SDL_strlcpy(app->publish_review_token,
				snapshot->review_token,
				sizeof(app->publish_review_token));
			if (app->publish_review_refreshed < 0)
				app->publish_review_refreshed = 1;
			if (!app->publish_review_refreshed)
				app->publish_error = {};
		} else if (!success) {
			app->publish_error = snapshot->error;
		}
	}
	if (snapshot->command == GUI_PUBLISH) {
		app->publish_error = snapshot->error;
		app->publication_completed = snapshot->publication_completed;
		if (snapshot->publication_completed)
			SDL_strlcpy(app->completed_release, app->submitted.name,
				sizeof(app->completed_release));
		if (!success && !snapshot->publication_completed &&
			snapshot->status == PUBLISHER_CONFLICT) {
			app->publish_review_refreshed = -1;
			app->publish_review_pending = 1;
			app->publish_review_token[0] = 0;
		}
	}
	if ((success || snapshot->repository_created) && repository_command) {
		const char *name = snapshot->command == GUI_REPOSITORY_RENAME
			? app->submitted.version : app->submitted.name;
		if (snapshot->command == GUI_REPOSITORY_REMOVE) {
			const publisher_repository_connection *items =
				publisher_repository_connections_data(
					snapshot->repositories);
			for (size_t i = 0; i <
				publisher_repository_connections_count(
					snapshot->repositories); ++i)
				if (items[i].active)
					name = items[i].name;
		}
		SDL_strlcpy(app->connection_name, name ? name : "",
			sizeof(app->connection_name));
		SDL_strlcpy(app->connection_rename, app->connection_name,
			sizeof(app->connection_rename));
		app->connection_adding = 0;
	}
	if (snapshot->command == GUI_VERSION) {
		app->version_loading = 0;
		const char *context = snapshot->version_scope ==
			GUI_VERSION_WORKSPACE ? snapshot->workspace
			: snapshot->repository;
		if (snapshot->inspected_name &&
			snapshot->inspected_version_id &&
			!strcmp(snapshot->inspected_name, app->version_name) &&
			!strcmp(snapshot->inspected_version_id,
				app->version_id) &&
			snapshot->version_scope == app->version_scope &&
			context &&
			!strcmp(context, app->version_repository))
			app->version_error = snapshot->error;
	}
	int editing_launch = app->launch_text_active &&
		app->tab == GUI_TAB_DRAFT && app->modal == MODAL_NONE;
	int reload_launch = (!app->launch_dirty && !editing_launch) ||
		(success && (snapshot->command == GUI_LAUNCH || setup));
	int launch_loaded = !reload_launch || launch_load(app);
	if (!release_read)
		app->error = !success;
	if (release_read) {
		/* The selected inspector owns metadata-read status. */
	} else if (!success) {
		message_error(app, &snapshot->error);
		if (snapshot->command != GUI_VERSION)
			app->activity_expanded = 1;
	} else if (snapshot->command == GUI_EXPORT_WIP) {
		SDL_strlcpy(app->message, "Exported WIP build",
			sizeof(app->message));
	} else if (snapshot->command == GUI_PACK_REPOSITORY) {
		const char *message = "Repository changes reviewed";
		if (app->submitted.pack_apply) {
			switch (app->submitted.pack_action) {
			case PX_PACK_SEAL:
				message = "Packed pending versions";
				break;
			case PX_PACK_CONSOLIDATE:
				message = "Consolidated patch layers";
				break;
			case PX_PACK_PROMOTE:
				message = "Promoted WIP version";
				break;
			case PX_PACK_RETIRE:
				message = "Retired file version";
				break;
			case PX_PACK_RESTORE:
				message = snapshot->pack_result.restore_pending
					? "Restore queued for packing"
					: "Restored file version";
				break;
			default:
				break;
			}
		}
		SDL_strlcpy(app->message, message, sizeof(app->message));
	} else if (snapshot->command == GUI_ADD) {
		SDL_snprintf(app->message, sizeof(app->message),
			"Added %llu of %llu files; "
			"exact draft selections unchanged",
			(unsigned long long)snapshot->added_count,
			(unsigned long long)snapshot->requested_count);
	} else if (snapshot->command == GUI_VERIFY) {
		SDL_snprintf(app->message, sizeof(app->message),
			"Verified %llu local; %llu external remain unverified",
			(unsigned long long)snapshot->verified_local_count,
			(unsigned long long)snapshot->verified_external_count);
	} else {
		SDL_strlcpy(app->message, "Operation completed",
			sizeof(app->message));
	}
	if (success && snapshot->command == GUI_PREVIEW)
		gui_review_set(&app->review, snapshot->workspace,
			app->submitted.name, snapshot->draft_revision);
	if (success && snapshot->command == GUI_SELECT &&
		app->submitted.name &&
		!strcmp(app->submitted.name, app->selected_name))
		app->placement_dirty = 0;
	if (success && (snapshot->command == GUI_SELECT ||
		snapshot->command == GUI_SELECT_DESTINATION) &&
		app->modal == MODAL_REFERENCE)
		picker_clear(app);
	if (replaced_draft) {
		app->tab = GUI_TAB_DRAFT;
		app->focus_region = REGION_DRAFT;
		app->inspector_region = REGION_DRAFT;
	}
	if (snapshot->command == GUI_REPOSITORY_CREATE &&
		snapshot->repository_created) {
		gui_additions_clear(&app->pending_files);
		app->modal = MODAL_NONE;
		app->tab = GUI_TAB_FILES;
		app->focus_region = REGION_ADDED;
		app->inspector_region = REGION_ADDED;
	}
	if (success && (setup || replaced_draft ||
		snapshot->command == GUI_LAUNCH ||
		snapshot->command == GUI_CHANNEL_SET ||
		snapshot->command == GUI_CHANNEL_DISPLAY ||
		snapshot->command == GUI_CHANNEL_REMOVE ||
		(snapshot->command == GUI_SOURCE &&
		 app->modal == MODAL_WORKSPACE &&
		 app->workspace_mode == GUI_WORKSPACE_CURRENT) ||
		(snapshot->command == GUI_SELECT &&
		 app->modal == MODAL_REFERENCE) ||
		(snapshot->command == GUI_SELECT_DESTINATION &&
		 app->modal == MODAL_REFERENCE) ||
		snapshot->command == GUI_ARCHIVE_ADD ||
		snapshot->command == GUI_ARCHIVE_REMOVE))
		app->modal = MODAL_NONE;
	if (success && snapshot->command == GUI_ARCHIVE_REMOVE)
		gui_archive_removal_clear(&app->archive_removal);
	if (success && snapshot->command == GUI_ARCHIVE_ADD)
		gui_keys_remove(&app->draft_collapsed, app->submitted.archive);
	if (success && (snapshot->command == GUI_COMMIT ||
		snapshot->command == GUI_PUBLISH)) {
		app->modal = MODAL_NONE;
		app->tab = GUI_TAB_PUBLISHED;
		app->focus_region = REGION_RELEASES;
		publisher_error details_error = {};
		int inspected = adopt_published_release(app, snapshot,
			&details_error);
		gui_review_clear(&app->review);
		if (snapshot->command == GUI_PUBLISH)
			SDL_snprintf(app->message, sizeof(app->message),
				"Release %s. Verified %llu local references. "
				"%llu external references remain unverified.",
				*snapshot->editing_release ? "updated"
					: "published",
				(unsigned long long)
					snapshot->verified_local_count,
				(unsigned long long)
					snapshot->verified_external_count);
		else
			SDL_strlcpy(app->message,
				"Release created; channel updates "
				"remain separate",
				sizeof(app->message));
		if (!inspected) {
			app->error = 1;
			SDL_snprintf(app->message, sizeof(app->message),
				"Release published; details unavailable: %s",
				details_error.message);
		}
	}
	if (success && (snapshot->command == GUI_CHANNEL_SET ||
		snapshot->command == GUI_CHANNEL_DISPLAY)) {
		gui_channel_display_clear(app);
		app->tab = GUI_TAB_PUBLISHED;
		app->focus_region = REGION_CHANNELS;
		focus_named_row(&app->channels_table, app->submitted.name);
	}
	if (success && snapshot->command == GUI_CHANNEL_REMOVE) {
		app->tab = GUI_TAB_PUBLISHED;
		focus_named_row(&app->channels_table, NULL);
		app->focus_region = REGION_CHANNELS;
	}
	if (!release_read && snapshot->refresh_error.status != PUBLISHER_OK) {
		app->error = 1;
		app->activity_expanded = 1;
		if (success)
			SDL_snprintf(app->message, sizeof(app->message),
				"Operation completed; view refresh failed: %s",
				snapshot->refresh_error.message);
	}
	if (!release_read && success &&
		snapshot->inventory_error.status != PUBLISHER_OK) {
		app->error = 1;
		SDL_snprintf(app->message, sizeof(app->message),
			"Repository inventory unavailable: %s",
			snapshot->inventory_error.message);
	}
	if (!release_read && !launch_loaded && success) {
		app->error = 1;
		SDL_strlcpy(app->message, "Launch settings could not load "
			"completely; saving is disabled", sizeof(app->message));
	}
	if (!release_read && success &&
		snapshot->preference_error.status != PUBLISHER_OK &&
		snapshot->refresh_error.status == PUBLISHER_OK &&
		snapshot->inventory_error.status == PUBLISHER_OK &&
		launch_loaded) {
		app->error = 1;
		SDL_snprintf(app->message, sizeof(app->message),
			"Workspace is active; could not remember it: %s",
			snapshot->preference_error.message);
	}
	if (app->restoring_workspace) {
		if (!success) {
			restore_dialog(app);
			app->workspace_error = snapshot->error;
		}
		gui_session_clear(&app->startup_session);
		app->restoring_workspace = 0;
	}
	restore_release_focus(app);
	if (snapshot->command == GUI_REFRESH &&
		app->release_inspector.name) {
		publisher_error error = {};
		gui_release_inspector *state = &app->release_inspector;
		if (gui_release_inspector_select(state, state->workspace,
			state->name, 1, &error) != PUBLISHER_OK)
			message_error(app, &error);
	}
	if (app->publish_review_pending) {
		if (app->modal == MODAL_REVIEW)
			refresh_publish_review(app);
		else
			app->publish_review_pending = 0;
		return;
	}
	const char *version_context = app->version_scope ==
		GUI_VERSION_WORKSPACE ? snapshot->workspace
		: snapshot->repository;
	if (snapshot->command == GUI_VERSION && *app->version_name &&
		version_context && !strcmp(app->version_repository,
			version_context) && snapshot->inspected_name &&
		snapshot->inspected_version_id &&
		(strcmp(app->version_name, snapshot->inspected_name) ||
		 strcmp(app->version_id, snapshot->inspected_version_id) ||
		 app->version_scope != snapshot->version_scope)) {
		gui_row row = {};
		row.name = app->version_name;
		row.version = app->version_id;
		load_version_details(app, &row, app->version_scope);
	}
	gui_release_pump(app);
}

void poll_controller(gui_app *app)
{
	gui_snapshot *snapshot = NULL;
	if (gui_controller_poll(app->controller, &snapshot))
		complete_controller_snapshot(app, snapshot);
}

static void workspace_action(gui_app *app)
{
	if (gui_toolbar_button(app, GUI_ICON_FOLDER, "Workspace...",
		GUI_ACTION_QUIET)) {
		app->workspace_mode = app->snapshot && app->snapshot->workspace
			? GUI_WORKSPACE_CURRENT : GUI_WORKSPACE_CHOOSE;
		open_modal(app, MODAL_WORKSPACE);
	}
}

static void draw_header(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	int published_empty = app->snapshot && app->snapshot->releases &&
		!publisher_strings_count(app->snapshot->releases);
	if (published_empty && app->tab == GUI_TAB_PUBLISHED) {
		app->tab = GUI_TAB_DRAFT;
		app->focus_region = REGION_DRAFT;
		app->inspector_region = REGION_DRAFT;
	}
	nk_layout_row_template_begin(ctx, row_height(app));
	nk_layout_row_template_push_static(ctx,
		gui_toolbar_width(app, "Workspace..."));
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_end(ctx);
	workspace_action(app);
	const char *workspace = app->snapshot ? app->snapshot->workspace : NULL;
	struct nk_rect context_bounds = nk_widget_bounds(ctx);
	const char *name = workspace;
	if (name)
		for (const char *p = workspace; *p; ++p)
			if (*p == '/' || *p == '\\')
				name = p + 1;
	label(app, name && *name ? name : "No workspace");
	gui_tooltip(app, context_bounds, workspace);
	rows(app, 3);
	static const char *tabs[] = {
		"File repository", "Draft release", "Published releases"
	};
	static const gui_region regions[] = {
		REGION_ADDED, REGION_DRAFT, REGION_RELEASES
	};
	for (int i = 0; i < 3; ++i) {
		int blocked = i == GUI_TAB_PUBLISHED && published_empty;
		struct nk_style_button style = ctx->style.button;
		style.border = 0;
		style.normal = nk_style_item_color(nk_rgb(39, 42, 47));
		style.hover = nk_style_item_color(nk_rgb(51, 57, 65));
		style.active = nk_style_item_color(nk_rgb(46, 63, 81));
		if (app->tab == i) {
			style.normal = nk_style_item_color(nk_rgb(46, 63, 81));
			style.text_normal = nk_rgb(185, 220, 250);
		}
		struct nk_rect bounds = nk_widget_bounds(ctx);
		if (gui_button_styled(app, &style, tabs[i], !blocked,
			"There are no published releases yet.")) {
			app->tab = i;
			app->focus_region = regions[i];
			app->inspector_region = regions[i];
		}
		if (app->tab == i) {
			float scale = app->render.scale;
			struct nk_rect line = nk_rect(bounds.x + 8 * scale,
				bounds.y + bounds.h - 2 * scale,
				bounds.w - 16 * scale, 2 * scale);
			nk_fill_rect(nk_window_get_canvas(ctx), line, scale,
				nk_rgb(87, 166, 230));
		}
	}
}

void draw_app(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	int width = 0;
	int height = 0;
	SDL_GetRenderOutputSize(app->render.renderer, &width, &height);
	app->editor_count = 0;
	app->editor_active = 0;
	app->scrollbar_seen = 0;
	if (nk_begin(ctx, "Publisher", nk_rect(0, 0, (float)width,
		(float)height), NK_WINDOW_NO_SCROLLBAR)) {
		int details_busy = gui_background_read(app);
		int disabled = app->modal != MODAL_NONE ||
			(app->busy && !details_busy) ||
			app->dialog;
		if (disabled)
			nk_widget_disable_begin(ctx);
		draw_header(app);
		float activity_height = app->activity_expanded ?
			120 * app->render.scale : 0;
		float content_height = nk_window_get_content_region_size(ctx).y;
		float body = content_height - row_height(app) * 3.5f -
			ctx->style.window.spacing.y - activity_height;
		if (body < 180 * app->render.scale)
			body = 180 * app->render.scale;
		nk_layout_row_dynamic(ctx, body, 1);
		int published = app->tab == GUI_TAB_PUBLISHED;
		const char *content = published ? "published-content"
			: "workspace-content";
		if (nk_group_begin(ctx, content,
			published ? 0 : NK_WINDOW_NO_SCROLLBAR)) {
			if (!app->snapshot || !app->snapshot->workspace) {
				const char *actions[] = {"Open or create workspace"};
				gui_toolbar_row(app, actions, 1);
				if (gui_toolbar_button(app, GUI_ICON_FOLDER,
					actions[0], GUI_ACTION_PRIMARY)) {
					app->workspace_mode = GUI_WORKSPACE_CHOOSE;
					open_modal(app, MODAL_WORKSPACE);
				}
			} else if (app->tab == GUI_TAB_FILES) {
				draw_files(app, body - 8 * app->render.scale);
			} else {
				float remaining = body - 8 * app->render.scale;
				if (app->tab == GUI_TAB_PUBLISHED)
					draw_releases(app, remaining);
				else
					draw_draft(app, remaining);
			}
			gui_group_end(app);
		}
		if (activity_height) {
			if (app->activity.count) {
				draw_activity(app, activity_height);
			} else {
				nk_layout_row_dynamic(ctx, activity_height, 1);
				label(app, "No activity yet");
			}
		}
		nk_layout_row_template_begin(ctx, row_height(app));
		nk_layout_row_template_push_static(ctx, row_height(app));
		nk_layout_row_template_push_static(ctx, 6 * app->render.scale);
		nk_layout_row_template_push_dynamic(ctx);
		nk_layout_row_template_end(ctx);
		const char *activity_tooltip = app->activity_expanded ?
			"Hide activity" : "Show activity";
		if (gui_icon_button(app, GUI_ICON_HISTORY, activity_tooltip, 1))
			app->activity_expanded = !app->activity_expanded;
		nk_spacing(ctx, 1);
		if (app->busy) {
			gui_progress progress = {};
			gui_controller_progress(app->controller, &progress);
			label(app, *progress.phase ? progress.phase :
				"Working");
		} else {
			label(app, app->message);
		}
		if (disabled)
			nk_widget_disable_end(ctx);
	}
	nk_end(ctx);
	draw_dialog(app);
	draw_processing(app);
	if (!app->scrollbar_seen)
		app->scrollbar_drag = NULL;
	app->editor_total = app->editor_count;
}

static void free_app(gui_app *app)
{
	gui_draft_ui_clear(app);
	gui_publish_review_clear(app);
	abandon_dialog(app);
	gui_controller_free(&app->controller);
	gui_release_inspector_clear(&app->release_inspector);
	gui_snapshot_free(&app->snapshot);
	gui_session_clear(&app->startup_session);
	arguments_clear(app);
	gui_channel_display_clear(app);
	gui_additions_clear(&app->pending_files);
	picker_clear(app);
	gui_keys_clear(&app->repository_expanded);
	table_clear(&app->added_table);
	table_clear(&app->draft_table);
	table_clear(&app->releases_table);
	table_clear(&app->channels_table);
	gui_review_clear(&app->review);
	gui_activity_clear(&app->activity);
	free(app->inspector_key);
	publisher_gui_renderer_close(&app->render);
	free(app);
}

int publisher_gui_run(void)
{
#ifdef _WIN32
	DWORD processes[2];
	if (GetConsoleProcessList(processes, 2) == 1)
		FreeConsole();
#endif
	gui_app *app = (gui_app *)calloc(1, sizeof(*app));
	if (!app)
		return 1;
	app->editor_target = -1;
	app->editor_cursor = -1;
	app->launch_complete = 1;
	app->draft_all = 1;
	int result = 0;
	if (!publisher_gui_renderer_open(&app->render)) {
		fprintf(stderr, "Publisher GUI: %s\n", app->render.error);
		free_app(app);
		return 1;
	}
	char *preferences_file = NULL;
	publisher_error preference_error = {};
	gui_session_default_path(&preferences_file, &preference_error);
	publisher_error error = {};
	if (gui_controller_create(&app->controller, &error,
		preferences_file) != PUBLISHER_OK) {
		fprintf(stderr, "Publisher GUI: %s\n", error.message);
		free(preferences_file);
		free_app(app);
		return 1;
	}
	restore_workspace(app, preferences_file);
	free(preferences_file);
	if (preference_error.status != PUBLISHER_OK)
		message_error(app, &preference_error);
	int running = 1;
	while (running) {
		SDL_Event event;
		int received = SDL_WaitEventTimeout(&event,
			app->busy || app->render.pending_size ? 16 : 40);
		publisher_gui_renderer_begin(&app->render);
		do {
			if (!received)
				break;
			if (gui_process_event(app, &event)) {
				running = 0;
				break;
			}
			received = SDL_PollEvent(&event);
		} while (received);
		publisher_gui_renderer_end(&app->render);
		if (!running)
			break;
		poll_controller(app);
		if (app->close_requested && !app->busy)
			break;
		if (!app->busy)
			poll_dialog(app);
		draw_app(app);
		if (!publisher_gui_renderer_draw(&app->render)) {
			fprintf(stderr, "Publisher GUI: %s\n",
				app->render.error);
			result = 1;
			break;
		}
	}
	free_app(app);
	return result;
}
