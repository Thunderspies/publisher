#include "app.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dialog_actions(gui_app *app, const char *const *labels, int count)
{
	gui_toolbar_row(app, labels, count, 0);
	nk_spacing(&app->render.context, 1);
}

static const publisher_repository_connection *connection_find(gui_app *app,
	const char *name)
{
	const publisher_repository_connections *connections = app->snapshot
		? app->snapshot->repositories : NULL;
	const publisher_repository_connection *items =
		publisher_repository_connections_data(connections);
	for (size_t i = 0;
		i < publisher_repository_connections_count(connections); ++i)
		if ((!name && items[i].active) ||
			(name && !strcmp(items[i].name, name)))
			return items + i;
	return NULL;
}

void draw_repository_selector(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	const publisher_repository_connection *active =
		connection_find(app, NULL);
	nk_layout_row_template_begin(ctx, row_height(app));
	nk_layout_row_template_push_static(ctx, 100 * app->render.scale);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_end(ctx);
	label(app, "Repository");
	struct nk_rect bounds = nk_widget_bounds(ctx);
	int open = gui_combo_begin_label(app, active ? active->name : "default",
		nk_vec2(nk_widget_width(ctx), 180 * app->render.scale));
	if (active)
		gui_tooltip(app, bounds, active->path);
	if (!open)
		return;
	const publisher_repository_connections *connections = app->snapshot
		? app->snapshot->repositories : NULL;
	const publisher_repository_connection *items =
		publisher_repository_connections_data(connections);
	rows(app, 1);
	for (size_t i = 0;
		i < publisher_repository_connections_count(connections); ++i) {
		if (!nk_combo_item_label(ctx, items[i].name, NK_TEXT_LEFT) ||
			items[i].active)
			continue;
		gui_request request = {};
		request.command = GUI_REPOSITORY_USE;
		request.name = items[i].name;
		if (submit(app, &request))
			app->discard_edits = 0;
	}
	gui_combo_end(app);
}

static void workspace_view(gui_app *app, gui_workspace_mode mode)
{
	const gui_snapshot *snapshot = app->snapshot;
	if (!snapshot || !snapshot->workspace)
		mode = GUI_WORKSPACE_CHOOSE;
	app->workspace_mode = mode;
	app->workspace_error = {};
	app->discard_edits = 0;
	app->editor_target = app->editor_cursor = -1;
	app->editor_active = 0;
	if (app->render.context.current)
		nk_edit_unfocus(&app->render.context);
	if (snapshot && snapshot->source)
		SDL_strlcpy(app->source, snapshot->source, sizeof(app->source));
	if (mode == GUI_WORKSPACE_CHOOSE && snapshot && snapshot->workspace)
		SDL_strlcpy(app->workspace, snapshot->workspace,
			sizeof(app->workspace));
}

void open_modal(gui_app *app, gui_modal modal)
{
	app->modal = modal;
	if (modal == MODAL_REVIEW) {
		gui_publish_review_clear(app);
		refresh_publish_review(app);
	}
	app->editor_target = -1;
	app->editor_cursor = -1;
	if (modal == MODAL_WORKSPACE)
		workspace_view(app, app->workspace_mode);
	if (modal == MODAL_REPOSITORIES) {
		app->repository_error = {};
		app->connection_adding = 0;
		const publisher_repository_connection *active =
			connection_find(app, NULL);
		SDL_strlcpy(app->connection_name, active ? active->name : "",
			sizeof(app->connection_name));
		SDL_strlcpy(app->connection_rename, app->connection_name,
			sizeof(app->connection_rename));
		app->connection_path[0] = 0;
	}
	if (modal == MODAL_NEW_REPOSITORY) {
		app->new_repository_page = 0;
		app->repository_error = {};
		gui_additions_clear(&app->pending_files);
		gui_files_repository_name(app->snapshot
			? app->snapshot->workspace : NULL, app->snapshot
			? app->snapshot->repositories : NULL,
			app->new_repository_name, &app->repository_error);
	}
	if (modal == MODAL_NEW_RELEASE) {
		app->new_release_page = 0;
		app->new_release_latest = app->snapshot &&
			app->snapshot->repository != NULL;
		SDL_strlcpy(app->base_file,
			app->snapshot && app->snapshot->default_base
				? app->snapshot->default_base : "",
			sizeof(app->base_file));
		app->discard_edits = 0;
	}
	if (modal == MODAL_EDIT_RELEASE) {
		app->discard_edits = 0;
		app->edit_release_error = {};
	}
	if (modal == MODAL_REFERENCE)
		picker_clear(app);
	if (modal == MODAL_REFERENCE || modal == MODAL_ADD_HOGG ||
		modal == MODAL_REMOVE_HOGG)
		app->destination_error = {};
	if (modal == MODAL_ADD_HOGG) {
		gui_keys names = {};
		const char *const *archives = app->snapshot
			? publisher_strings_data(app->snapshot->archives)
			: NULL;
		for (size_t i = 0; app->snapshot && i <
			publisher_strings_count(app->snapshot->archives); ++i)
			gui_keys_add(&names, archives[i]);
		for (uint64_t number = 1;; ++number) {
			SDL_snprintf(app->hogg_name, sizeof(app->hogg_name),
				"piggs/archive-%llu.hogg",
				(unsigned long long)number);
			if (!gui_keys_contains(&names, app->hogg_name))
				break;
			if (number == UINT64_MAX) {
				app->hogg_name[0] = 0;
				break;
			}
		}
		gui_keys_clear(&names);
	}
	if (modal == MODAL_LAUNCH && !app->launch_dirty)
		launch_load(app);
}

static void workspace_failure(gui_app *app, const char *title)
{
	if (app->workspace_error.status == PUBLISHER_OK)
		return;
	struct nk_context *ctx = &app->render.context;
	rows(app, 1);
	nk_label_colored(ctx, title, NK_TEXT_LEFT, nk_rgb(242, 140, 122));
	char *message = publisher_gui_display_text(&app->render,
		app->workspace_error.message);
	if (message) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_edit_string_zero_terminated(ctx, NK_EDIT_BOX |
			NK_EDIT_READ_ONLY | NK_EDIT_CLIPBOARD |
			NK_EDIT_NO_HORIZONTAL_SCROLL, message,
			(int)strlen(message) + 1, nk_filter_default);
		SDL_free(message);
	}
}

static void current_workspace_form(gui_app *app);

static void workspace_views(gui_app *app)
{
	static const char *views[] = {"Current workspace", "Open or create"};
	static const gui_workspace_mode modes[] = {
		GUI_WORKSPACE_CURRENT, GUI_WORKSPACE_CHOOSE};
	static const gui_icon icons[] = {GUI_ICON_SETTINGS, GUI_ICON_FOLDER};
	gui_toolbar_row(app, views, 2);
	for (int i = 0; i < 2; ++i) {
		int active = modes[i] != GUI_WORKSPACE_CURRENT ||
			(app->snapshot && app->snapshot->workspace);
		gui_action_style style = app->workspace_mode == modes[i]
			? GUI_ACTION_PRIMARY : GUI_ACTION_QUIET;
		if (gui_toolbar_button(app, icons[i], views[i], style,
			!app->busy && active,
			"Open or create a workspace to edit its settings.") &&
			app->workspace_mode != modes[i])
			workspace_view(app, modes[i]);
	}
}

static void workspace_form(gui_app *app)
{
	workspace_views(app);
	if (app->workspace_mode == GUI_WORKSPACE_CURRENT) {
		current_workspace_form(app);
		return;
	}
	workspace_failure(app, "Could not open or create workspace");
	path_field(app, "Source directory",
		"Existing game installation.", app->source, PATH_SOURCE);
	path_field(app, "Workspace (optional)",
		"Choose an existing workspace or enter an empty or new "
		"directory. Leave blank to create one in Documents/Publisher "
		"Workspaces.", app->workspace, PATH_WORKSPACE);
	char *resolved_path = NULL;
	publisher_error path_error = {};
	publisher_status path_status = PUBLISHER_OK;
	if (!*app->workspace && *app->source) {
		path_status = gui_files_default_workspace(
			SDL_GetUserFolder(SDL_FOLDER_DOCUMENTS), app->source,
			&resolved_path, &path_error);
		rows(app, 1);
		label(app, "Automatic workspace location:");
		rows(app, 1);
		label(app, path_status == PUBLISHER_OK ? resolved_path
			: path_error.message);
	}
	int dirty = app->launch_dirty || app->placement_dirty;
	if (dirty) {
		rows(app, 1);
		gui_checkbox(app, "Discard unsaved edits after switching",
			&app->discard_edits);
	}
	const char *actions[] = {"Open or create workspace", "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, GUI_ICON_FOLDER, actions[0],
		GUI_ACTION_PRIMARY,
		!app->busy && (!dirty || app->discard_edits),
		"Save pending edits or select Discard unsaved edits after "
		"switching.")) {
		if (!*app->source) {
			path_status = path_error.status = PUBLISHER_INVALID;
			SDL_strlcpy(path_error.message, "Choose a source directory.",
				sizeof(path_error.message));
		}
		gui_request request = {};
		request.command = GUI_WORKSPACE_SELECT;
		request.source = app->source;
		request.path = *app->workspace ? app->workspace : resolved_path;
		if (path_status == PUBLISHER_OK)
			submit(app, &request);
		else {
			app->workspace_error = path_error;
			message_error(app, &path_error);
		}
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel", GUI_ACTION_QUIET))
		app->modal = MODAL_NONE;
	free(resolved_path);
}

static void picker_cancel(gui_app *app)
{
	picker_clear(app);
	app->modal = MODAL_NONE;
	app->editor_target = -1;
	app->focus_filter = 0;
}

static void manual_reference(gui_app *app)
{
	field(app, "Version fingerprint",
		"Full 128-character exact version ID.",
		app->manual_version, sizeof(app->manual_version));
	const char *known_name = NULL;
	const publisher_repository_version *items =
		publisher_repository_versions_data(app->snapshot->inventory);
	for (size_t i = 0; i < publisher_repository_versions_count(
		app->snapshot->inventory); ++i)
		if (!strcmp(items[i].version, app->manual_version)) {
			known_name = items[i].name;
			break;
		}
	const publisher_selection *selected =
		publisher_selections_data(app->snapshot->selections);
	for (size_t i = 0; !known_name && i < publisher_selections_count(
		app->snapshot->selections); ++i)
		if (!strcmp(selected[i].version, app->manual_version))
			known_name = selected[i].name;
	if (known_name) {
		rows(app, 1);
		label(app, known_name);
	} else {
		field(app, "File name",
			"Use the logical name recorded in the file version.",
			app->manual_name, sizeof(app->manual_name));
	}
	if (app->picker_kind == PUBLISHER_AUTO) {
		static const char *placements[] = {"Keep or use default",
			"Install in a HOGG", "Install as loose file"};
		rows(app, 1);
		app->manual_kind = gui_combo(app, placements, 3,
			app->manual_kind, (int)row_height(app),
			nk_vec2(240 * app->render.scale,
				130 * app->render.scale));
		if (app->manual_kind == PUBLISHER_ASSET)
			field(app, "Archive (optional)",
				"Destination ending in .hogg. Blank retains "
				"or defaults the archive.", app->manual_archive,
				sizeof(app->manual_archive));
	}
	draw_version_id(app, app->manual_version);
	const char *actions[] = {"Add or replace file", "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, GUI_ICON_SELECT_FILE, actions[0],
		GUI_ACTION_PRIMARY, !app->busy)) {
		gui_request request = {};
		request.command = app->picker_kind == PUBLISHER_AUTO
			? GUI_SELECT : GUI_SELECT_DESTINATION;
		request.name = known_name ? known_name : app->manual_name;
		request.version = app->manual_version;
		request.kind = app->picker_kind == PUBLISHER_AUTO
			? (publisher_file_kind)app->manual_kind
			: app->picker_kind;
		if (request.kind == PUBLISHER_ASSET) {
			const char *archive = app->picker_kind == PUBLISHER_AUTO
				? app->manual_archive : app->picker_archive;
			request.archive = *archive ? archive : NULL;
		}
		gui_selection_request selection = {request.name,
			request.version, request.kind, request.archive};
		if (app->picker_kind != PUBLISHER_AUTO) {
			request.selections = &selection;
			request.selection_count = 1;
		}
		submit(app, &request);
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel", GUI_ACTION_QUIET))
		picker_cancel(app);
}

static float dialog_list_height(gui_app *app, int reserved_rows)
{
	struct nk_context *ctx = &app->render.context;
	float unit = row_height(app) + ctx->style.window.spacing.y;
	float bottom = nk_window_get_content_region_max(ctx).y;
	float top = nk_widget_bounds(ctx).y;
	float height = bottom - top - unit * reserved_rows -
		ctx->style.window.padding.y;
	return height > unit ? height : unit;
}

static void file_picker(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	if (app->picker_kind != PUBLISHER_AUTO) {
		rows(app, 1);
		label(app, app->picker_kind == PUBLISHER_ASSET
			? app->picker_archive : "Loose files");
	}
	if (app->destination_error.status != PUBLISHER_OK) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->destination_error.message);
	}
	rows(app, 2);
	if (nk_option_label(ctx, "File repository", !app->picker_manual))
		app->picker_manual = 0;
	if (nk_option_label(ctx, "Enter fingerprint", app->picker_manual))
		app->picker_manual = 1;
	if (app->picker_manual) {
		manual_reference(app);
		return;
	}
	if (!app->snapshot->repository) {
		nk_layout_row_dynamic(ctx, row_height(app) * 3, 1);
		nk_label_wrap(ctx, "Create a file repo to choose stored "
			"versions, or enter an exact fingerprint.");
		const char *actions[] = {"Create file repo", "Cancel"};
		dialog_actions(app, actions, 2);
		if (gui_toolbar_button(app, GUI_ICON_FOLDER, actions[0],
			GUI_ACTION_PRIMARY, !app->busy))
			open_modal(app, MODAL_NEW_REPOSITORY);
		if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel",
			GUI_ACTION_QUIET))
			picker_cancel(app);
		return;
	}
	draw_repository_selector(app);
	float height = dialog_list_height(app, 2);
	draw_repository(app, height, 1);
	char apply[80];
	SDL_snprintf(apply, sizeof(apply), "Apply selected files (%llu)",
		(unsigned long long)app->picker_table.selected.count);
	const char *actions[] = {apply, "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, GUI_ICON_SELECT_FILE, apply,
		GUI_ACTION_PRIMARY,
		!app->busy && app->picker_table.selected.count,
		"Choose at least one file to apply."))
		select_added(app);
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel", GUI_ACTION_QUIET))
		picker_cancel(app);
}

static void active_path(gui_app *app, const char *title, const char *path)
{
	struct nk_context *ctx = &app->render.context;
	rows(app, 1);
	label(app, title);
	if (!path)
		path = "";
	size_t size = strlen(path);
	char *copy = (char *)malloc(size + 1);
	if (copy) {
		memcpy(copy, path, size + 1);
		rows(app, 1);
		nk_edit_string_zero_terminated(ctx,
			NK_EDIT_FIELD | NK_EDIT_READ_ONLY | NK_EDIT_CLIPBOARD,
			copy, (int)size + 1, nk_filter_default);
		free(copy);
	}
	const char *actions[] = {"Copy full path"};
	dialog_actions(app, actions, 1);
	if (gui_toolbar_button(app, GUI_ICON_COPY, actions[0],
		GUI_ACTION_QUIET))
		SDL_SetClipboardText(path);
}

static void current_workspace_form(gui_app *app)
{
	workspace_failure(app, "Could not change source directory");
	active_path(app, "Active workspace", app->snapshot->workspace);
	active_path(app, "File repository", app->snapshot->repository);
	const char *manage[] = {"Manage repositories..."};
	dialog_actions(app, manage, 1);
	if (gui_toolbar_button(app, GUI_ICON_SETTINGS, manage[0]))
		open_modal(app, MODAL_REPOSITORIES);
	path_field(app, "Source directory",
		"Changing the source does not alter stored versions or draft "
		"references.", app->source, PATH_SOURCE);
	const char *actions[] = {
		"Refresh workspace", "Use source directory", "Close"};
	dialog_actions(app, actions, 3);
	if (gui_toolbar_button(app, GUI_ICON_REFRESH, actions[0],
		GUI_ACTION_QUIET, !app->busy))
		command(app, GUI_REFRESH);
	if (gui_toolbar_button(app, GUI_ICON_CHECK, actions[1],
		GUI_ACTION_PRIMARY, !app->busy)) {
		gui_request request = {};
		request.command = GUI_SOURCE;
		request.path = app->source;
		submit(app, &request);
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Close", GUI_ACTION_QUIET))
		app->modal = MODAL_NONE;
}

static void connection_choices(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	rows(app, 1);
	label(app, "Connection");
	rows(app, 1);
	const publisher_repository_connection *chosen =
		connection_find(app, app->connection_name);
	const char *name = chosen ? chosen->name : "Choose connection";
	if (!gui_combo_begin_label(app, name,
		nk_vec2(nk_widget_width(ctx), 180 * app->render.scale)))
		return;
	const publisher_repository_connections *connections = app->snapshot
		? app->snapshot->repositories : NULL;
	const publisher_repository_connection *items =
		publisher_repository_connections_data(connections);
	rows(app, 1);
	for (size_t i = 0;
		i < publisher_repository_connections_count(connections); ++i) {
		if (!nk_combo_item_label(ctx, items[i].name, NK_TEXT_LEFT))
			continue;
		SDL_strlcpy(app->connection_name, items[i].name,
			sizeof(app->connection_name));
		SDL_strlcpy(app->connection_rename, items[i].name,
			sizeof(app->connection_rename));
		app->repository_error = {};
	}
	gui_combo_end(app);
}

static void repositories_form(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	rows(app, 2);
	if (nk_option_label(ctx, "Existing connection",
		!app->connection_adding))
		app->connection_adding = 0;
	if (nk_option_label(ctx, "New connection", app->connection_adding))
		app->connection_adding = 1;
	if (app->connection_adding) {
		field(app, "Connection name",
			"Use a unique portable name, "
			"such as private or public.",
			app->connection_rename, sizeof(app->connection_rename));
		path_field(app, "Repository directory",
			"An independent native file repository outside the "
			"game source. Connecting it does not copy or publish "
			"files.",
			app->connection_path, PATH_CONNECTION);
		const char *actions[] = {"Connect repository"};
		dialog_actions(app, actions, 1);
		if (gui_toolbar_button(app, GUI_ICON_FOLDER, actions[0],
			GUI_ACTION_PRIMARY, *app->connection_rename &&
			*app->connection_path && !app->busy,
			!*app->connection_rename && !*app->connection_path
			? "Enter a connection name and choose a repository "
			  "directory."
			: !*app->connection_rename ? "Enter a connection name."
			: "Choose a repository directory.")) {
			gui_request request = {};
			request.command = GUI_REPOSITORY_ADD;
			request.name = app->connection_rename;
			request.path = app->connection_path;
			submit(app, &request);
		}
	} else {
		connection_choices(app);
		const publisher_repository_connection *chosen =
			connection_find(app, app->connection_name);
		active_path(app, "Directory", chosen ? chosen->path : "");
		field(app, "New connection name",
			"Renaming preserves the directory, "
			"stored files and draft.",
			app->connection_rename, sizeof(app->connection_rename));
		const char *actions[] = {"Use repository", "Rename connection",
			"Remove connection"};
		dialog_actions(app, actions, 3);
		if (gui_toolbar_button(app, GUI_ICON_CHECK, actions[0],
			GUI_ACTION_NORMAL,
			chosen && !chosen->active && !app->busy,
			!chosen
			? "Choose a repository connection first."
			: "This repository is already active.")) {
			gui_request request = {};
			request.command = GUI_REPOSITORY_USE;
			request.name = app->connection_name;
			submit(app, &request);
		}
		if (gui_toolbar_button(app, GUI_ICON_SETTINGS, actions[1],
			GUI_ACTION_NORMAL, chosen &&
			*app->connection_rename && strcmp(chosen->name,
				app->connection_rename) && !app->busy, !chosen
			? "Choose a repository connection first."
			: !*app->connection_rename ? "Enter a connection name."
			: "Enter a different connection name.")) {
			gui_request request = {};
			request.command = GUI_REPOSITORY_RENAME;
			request.name = app->connection_name;
			request.version = app->connection_rename;
			submit(app, &request);
		}
		if (gui_toolbar_button(app, GUI_ICON_MINUS, actions[2],
			GUI_ACTION_DANGER, chosen &&
			(!chosen->active ||
			 publisher_repository_connections_count(
				app->snapshot->repositories) == 1) &&
			!app->busy,
			!chosen
			? "Choose a repository connection first."
			: "Use another repository before removing this "
			  "connection.")) {
			gui_request request = {};
			request.command = GUI_REPOSITORY_REMOVE;
			request.name = app->connection_name;
			submit(app, &request);
		}
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, "Removing a connection keeps stored files "
			"and exact draft references. Select another repository "
			"first when several connections remain.");
	}
	if (app->repository_error.status != PUBLISHER_OK) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->repository_error.message);
	}
	const char *actions[] = {"Close"};
	dialog_actions(app, actions, 1);
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Close", GUI_ACTION_QUIET))
		app->modal = MODAL_NONE;
}

static void new_release_form(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	const gui_snapshot *snapshot = app->snapshot;
	int active = snapshot && snapshot->workspace;
	if (!app->new_release_page) {
		app->discard_edits = 0;
		nk_layout_row_dynamic(ctx, row_height(app) * 1.5f, 1);
		nk_label_wrap(ctx, "Choose a release to copy and use as the "
			"base for your changes, or leave this blank to start "
			"a release with an empty piggs/assets.hogg "
			"destination.");
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, "A release records which versions of files "
			"belong in a game installation, where they go, and how "
			"the game starts. Your changes will be shown relative "
			"to the release you copy.");
		release_copy_field(app);
		if (snapshot &&
			snapshot->default_base_error.status != PUBLISHER_OK) {
			nk_layout_row_dynamic(ctx, row_height(app) * 3, 1);
			nk_label_wrap(ctx,
				snapshot->default_base_error.message);
		}
		const char *actions[] = {"Next", "Cancel"};
		dialog_actions(app, actions, 2);
		if (gui_toolbar_button(app, GUI_ICON_CHEVRON_RIGHT, "Next",
			GUI_ACTION_PRIMARY, active && !app->busy,
			"Open or create a workspace before continuing."))
			app->new_release_page = 1;
		if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel",
			GUI_ACTION_QUIET))
			app->modal = MODAL_NONE;
		return;
	}
	rows(app, 1);
	label(app, "Choose file versions for the release");
	if (snapshot && snapshot->repository)
		draw_repository_selector(app);
	else
		app->new_release_latest = 0;
	nk_layout_row_dynamic(ctx, row_height(app) * 1.5f, 1);
	nk_label_wrap(ctx, "Adding a file includes a stored version in the "
		"release. Replacing a file changes the version selected for "
		"that file.");
	rows(app, 1);
	int latest = app->new_release_latest;
	int no_repository = !snapshot || !snapshot->repository;
	int disable_latest = no_repository &&
		!ctx->current->widgets_disabled;
	if (disable_latest)
		nk_widget_disable_begin(ctx);
	if (gui_checkbox(app,
		"Add or replace with latest versions of every repository file",
		&latest)) {
		app->new_release_latest = latest;
		app->discard_edits = 0;
	}
	if (disable_latest)
		nk_widget_disable_end(ctx);
	nk_layout_row_dynamic(ctx, row_height(app) * 1.5f, 1);
	nk_label_wrap(ctx, "This option selects the latest stored version of "
		"each repository file. Matching entries are replaced, new "
		"files are added, and base files absent from the repository "
		"stay included.");
	rows(app, 1);
	nk_label_wrap(ctx, *app->base_file
		? "Leave it off to keep only the copied files and layout."
		: "Leave it off to start with an empty piggs/assets.hogg.");
	int replace = active && (!snapshot->draft_empty ||
		app->launch_dirty || app->placement_dirty);
	if (replace) {
		rows(app, 1);
		gui_checkbox(app, "Replace current draft",
			&app->discard_edits);
		rows(app, 1);
		nk_label_wrap(ctx, "This replaces the current draft. Published "
			"releases and repository files are kept.");
	}
	int complete = active && (!replace || app->discard_edits) &&
		(app->new_release_latest == 0 || app->new_release_latest == 1);
	const char *actions[] = {"Back", "Create draft", "Cancel"};
	dialog_actions(app, actions, 3);
	if (gui_toolbar_button(app, GUI_ICON_PARENT, "Back",
		GUI_ACTION_QUIET)) {
		app->new_release_page = 0;
		app->discard_edits = 0;
		complete = 0;
	}
	const char *reason = !active
		? "Open or create a workspace before creating a draft."
		: replace && !app->discard_edits
		? "Select Replace current draft to continue."
		: "Choose whether to use the latest file versions.";
	if (gui_toolbar_button(app, GUI_ICON_PLUS, "Create draft",
		GUI_ACTION_PRIMARY, complete && !app->busy, reason)) {
		gui_request request = {};
		request.command = GUI_NEW_DRAFT;
		request.base_file = *app->base_file ? app->base_file : NULL;
		request.include_latest = app->new_release_latest;
		submit(app, &request);
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel", GUI_ACTION_QUIET))
		app->modal = MODAL_NONE;
}

static void review_version(gui_app *app, const char *version,
	const char *missing, int lines)
{
	struct nk_context *ctx = &app->render.context;
	int drawn = gui_version_id_lines(app, version,
		nk_window_get_content_region_size(ctx).x - 12);
	if (version)
		draw_version_id(app, version);
	else {
		rows(app, 1);
		label(app, missing);
		drawn = 1;
	}
	for (; drawn < lines; ++drawn) {
		rows(app, 1);
		label(app, "");
	}
}

static void edit_release_form(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	const gui_snapshot *snapshot = app->snapshot;
	int replace = app->launch_dirty || app->placement_dirty ||
		publisher_changes_count(snapshot->changes);
	rows(app, 1);
	struct nk_rect name_bounds = nk_widget_bounds(ctx);
	label(app, app->edit_release_name);
	gui_tooltip(app, name_bounds, app->edit_release_name);
	nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
	nk_label_wrap(ctx, "Open this published release as the current draft. "
		"Its published contents will change when you publish edits.");
	if (replace) {
		rows(app, 1);
		gui_checkbox(app, "Replace current draft", &app->discard_edits);
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx,
			"Unpublished draft changes will be discarded.");
	}
	if (app->edit_release_error.status != PUBLISHER_OK) {
		nk_layout_row_dynamic(ctx, row_height(app) * 3, 1);
		nk_label_wrap(ctx, app->edit_release_error.message);
	}
	const char *actions[] = {"Edit release", "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, GUI_ICON_REVIEW, actions[0],
		GUI_ACTION_PRIMARY, (!replace || app->discard_edits) &&
		!app->busy, "Select Replace current draft to continue.")) {
		gui_request request = {};
		request.command = GUI_EDIT_RELEASE;
		request.name = app->edit_release_name;
		request.discard_changes = app->discard_edits;
		submit(app, &request);
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, actions[1],
		GUI_ACTION_QUIET))
		app->modal = MODAL_NONE;
}

static void publish_error_message(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	char *display = publisher_gui_display_text(&app->render,
		app->publish_error.message);
	const char *text = display ? display : app->publish_error.message;
	const struct nk_user_font *font = ctx->style.font;
	float width = nk_window_get_content_region_size(ctx).x - 12;
	float extent = font->width(font->userdata, font->height, text,
		(int)strlen(text));
	int lines = 2 + (int)(extent / (width > 1 ? width : 1));
	for (const char *at = text; *at; ++at)
		if (*at == '\n')
			lines++;
	nk_layout_row_dynamic(ctx, font->height * lines, 1);
	nk_label_wrap(ctx, text);
	SDL_free(display);
	const char *actions[] = {"Copy publish error"};
	dialog_actions(app, actions, 1);
	if (gui_toolbar_button(app, GUI_ICON_COPY, actions[0],
		GUI_ACTION_QUIET))
		SDL_SetClipboardText(app->publish_error.message);
}

static void review_release(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	const char *target = app->snapshot->editing_release;
	int editing = *target != 0;
	if (editing) {
		char title[80];
		SDL_snprintf(title, sizeof(title), "Updating %s", target);
		rows(app, 1);
		struct nk_rect bounds = nk_widget_bounds(ctx);
		label(app, title);
		gui_tooltip(app, bounds, title);
	} else {
		field(app, "New release name",
			"1-64 lowercase letters, digits, - or _, starting "
			"with a letter or digit.",
			app->release_name, sizeof(app->release_name));
		target = app->release_name;
	}
	const publisher_release_info *reviewed =
		publisher_release_info_get(app->reviewed_release);
	int complete = reviewed && app->reviewed_changes &&
		*app->publish_review_token && !app->publish_review_loading &&
		!app->publish_review_pending;
	int dirty = app->launch_dirty || app->placement_dirty;
	char summary[160];
	if (complete)
		SDL_snprintf(summary, sizeof(summary),
			"Snapshot: %llu selected files; %llu baseline changes",
			(unsigned long long)reviewed->entry_count,
			(unsigned long long)publisher_changes_count(
				app->reviewed_changes));
	else {
		const char *message = app->publish_review_loading ||
			app->publish_review_pending
			? "Loading the release review..."
			: "Release review unavailable. Retry to continue.";
		SDL_strlcpy(summary, message, sizeof(summary));
	}
	rows(app, 1);
	label(app, summary);
	rows(app, 3);
	static const char *pages[] = {"Changes", "All selected", "Launch"};
	for (int i = 0; i < 3; ++i)
		if (nk_option_label(ctx, pages[i], app->review_page == i))
			app->review_page = i;
	int retry_review = !complete && !app->publish_review_loading &&
		!app->publish_review_pending && !app->publication_completed;
	int notice_rows = app->publication_completed ? 3 : dirty ? 3 : 0;
	if (app->publish_error.status != PUBLISHER_OK)
		notice_rows += 3;
	if (app->publish_review_refreshed > 0)
		notice_rows += 2;
	if (retry_review)
		notice_rows++;
	if (notice_rows) {
		float unit = row_height(app) + ctx->style.window.spacing.y;
		nk_layout_row_dynamic(ctx,
			unit * (notice_rows > 5 ? 5 : notice_rows), 1);
	}
	int notices = notice_rows &&
		nk_group_begin(ctx, "publish-notices", NK_WINDOW_BORDER);
	if (notices) {
		if (app->publication_completed) {
			rows(app, 1);
			label(app, app->completed_release);
			nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
			nk_label_wrap(ctx, "The release is published. Inspect "
				"its contents before publishing again.");
		} else if (dirty) {
			nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
			nk_label_wrap(ctx, "Apply your unsaved launch or "
				"placement edits before publishing. "
				"The review shows saved values.");
			const char *actions[2];
			int count = 0;
			if (app->launch_dirty)
				actions[count++] = "Edit launch settings";
			if (app->placement_dirty)
				actions[count++] = "Review placement edits";
			dialog_actions(app, actions, count);
			if (app->launch_dirty &&
				gui_toolbar_button(app, GUI_ICON_SETTINGS,
					"Edit launch settings"))
				focus_run_command(app);
			if (app->placement_dirty &&
				gui_toolbar_button(app, GUI_ICON_REVIEW,
					"Review placement edits")) {
				app->inspector_region = REGION_DRAFT;
				open_modal(app, MODAL_DETAILS);
			}
		}
		if (app->publish_error.status != PUBLISHER_OK)
			publish_error_message(app);
		if (app->publish_review_refreshed > 0) {
			nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
			nk_label_wrap(ctx, "Review refreshed. Check the "
				"details before trying again.");
		}
		if (retry_review) {
			const char *actions[] = {"Retry review"};
			dialog_actions(app, actions, 1);
			if (gui_toolbar_button(app, GUI_ICON_RETRY, actions[0],
				GUI_ACTION_NORMAL, !app->busy))
				refresh_publish_review(app);
		}
		gui_group_end(app);
	}
	float height = dialog_list_height(app, 3);
	if (app->review_page == 2) {
		publisher_launch_info launch = {};
		if (reviewed) {
			launch.entrypoint = reviewed->entrypoint;
			launch.run_arguments = reviewed->run_arguments;
			launch.run_argument_count =
				reviewed->run_argument_count;
		}
		nk_layout_row_dynamic(ctx, height, 1);
		if (nk_group_begin(ctx, "publish-launch", NK_WINDOW_BORDER)) {
			float unit = row_height(app) +
				ctx->style.window.spacing.y;
			float arguments = height - unit -
				ctx->style.window.padding.y * 2;
			gui_launch_summary(app, &launch,
				arguments > unit ? arguments : unit);
			gui_group_end(app);
		}
	} else {
		size_t count = app->review_page ? reviewed
			? reviewed->entry_count : 0
			: publisher_changes_count(app->reviewed_changes);
		float width = nk_window_get_content_region_size(ctx).x -
			ctx->style.window.padding.x * 2 -
			ctx->style.window.scrollbar_size.x - 12;
		int id_lines = 2;
		for (size_t i = 0; i < count; ++i) {
			const char *before = NULL, *after = NULL;
			if (app->review_page)
				after = reviewed->entries[i].version;
			else {
				const publisher_change *change =
					publisher_changes_data(
						app->reviewed_changes) + i;
				before = change->before_version;
				after = change->after_version;
			}
			int before_lines = gui_version_id_lines(app, before,
				width);
			int after_lines = gui_version_id_lines(app, after,
				width);
			if (before_lines > id_lines)
				id_lines = before_lines;
			if (after_lines > id_lines)
				id_lines = after_lines;
		}
		int lines = app->review_page ? 1 + id_lines
			: 4 + id_lines * 2;
		nk_layout_row_dynamic(ctx, height, 1);
		struct nk_list_view list = {};
		if (nk_list_view_begin(ctx, &list, "review-references",
			    NK_WINDOW_BORDER,
			    (int)(row_height(app) * lines +
				    ctx->style.window.spacing.y * (lines - 1)),
			    (int)count)) {
			for (int i = list.begin; i < list.end; ++i) {
				if (app->review_page) {
					const publisher_release_entry *item =
						reviewed->entries + i;
					nk_layout_row_template_begin(ctx,
						row_height(app));
					nk_layout_row_template_push_dynamic(
						ctx);
					nk_layout_row_template_push_static(ctx,
						row_height(app));
					nk_layout_row_template_end(ctx);
					label(app,
						item->kind == PUBLISHER_ASSET
							? item->archive
							: "Loose file");
					if (gui_icon_button(app, GUI_ICON_COPY,
						    "Copy exact version ID", 1))
						SDL_SetClipboardText(
							item->version);
					review_version(app, item->version, "",
						id_lines);
				} else {
					const publisher_change *item =
						publisher_changes_data(
							app->reviewed_changes) +
						i;
					rows(app, 1);
					label(app, item->name);
					rows(app, 1);
					const char *kind = "Modified";
					if (item->kind == PUBLISHER_ADDED)
						kind = "Added";
					else if (item->kind ==
						PUBLISHER_REMOVED)
						kind = "Removed";
					label(app, kind);
					const char *titles[] = {
						"Before", "After"};
					const char *versions[] = {
						item->before_version,
						item->after_version};
					const char *missing[] = {
						"No baseline version",
						"No current version"};
					for (int side = 0; side < 2; ++side) {
						rows(app, 1);
						label(app, titles[side]);
						review_version(app,
							versions[side],
							missing[side],
							id_lines);
					}
				}
			}
			gui_list_view_end(app, &list);
		}
	}
	nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
	nk_label_wrap(ctx, editing
		? "External references may remain unverified. Channels "
			"pointing to this release will serve the updated "
			"contents."
		: "External references may remain unverified. Assign channels "
			"from Published releases.");
	const char *actions[] = {app->publication_completed
		? "View published release" : "Verify and publish", "Close"};
	dialog_actions(app, actions, 2);
	const char *reason = !complete
		? (app->publish_review_loading || app->publish_review_pending
		? "Wait for the release review to finish loading."
		: "Retry the release review before publishing.")
		: app->launch_dirty && app->placement_dirty
		? "Apply launch and placement edits before publishing."
		: app->launch_dirty ? "Apply launch edits before publishing."
		: app->placement_dirty
		? "Apply placement edits before publishing."
		: "Enter a release name before publishing.";
	if (app->publication_completed) {
		if (gui_toolbar_button(app, GUI_ICON_DETAILS, actions[0],
			GUI_ACTION_PRIMARY, !app->busy))
			view_published_release(app);
	} else if (gui_toolbar_button(app, GUI_ICON_VERIFY, actions[0],
		GUI_ACTION_PRIMARY,
		complete && *target && !dirty && !app->busy,
		reason)) {
		gui_request request = {};
		request.command = GUI_PUBLISH;
		request.name = target;
		request.review_token = app->publish_review_token;
		submit(app, &request);
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Close", GUI_ACTION_QUIET))
		app->modal = MODAL_NONE;
}

static const publisher_channel *channel_find(gui_app *app, const char *name)
{
	const publisher_channel *items =
		publisher_channels_data(app->snapshot->channels);
	for (size_t i = 0;
		i < publisher_channels_count(app->snapshot->channels); ++i)
		if (!strcmp(items[i].name, name))
			return items + i;
	return NULL;
}

static int channel_release_exists(gui_app *app)
{
	const char *const *items =
		publisher_strings_data(app->snapshot->releases);
	for (size_t i = 0;
		i < publisher_strings_count(app->snapshot->releases); ++i)
		if (!strcmp(items[i], app->channel_release))
			return 1;
	return 0;
}

static void channel_choices(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	rows(app, 1);
	label(app, "Channel");
	rows(app, 1);
	const publisher_channel *chosen = channel_find(app, app->channel_name);
	const char *name = chosen ? chosen->name : "Choose a channel";
	if (!gui_combo_begin_label(app, name,
		nk_vec2(nk_widget_width(ctx), 180 * app->render.scale)))
		return;
	const publisher_channel *items =
		publisher_channels_data(app->snapshot->channels);
	rows(app, 1);
	for (size_t i = 0;
		i < publisher_channels_count(app->snapshot->channels); ++i) {
		if (!nk_combo_item_label(ctx, items[i].name, NK_TEXT_LEFT))
			continue;
		if (strcmp(app->channel_name, items[i].name)) {
			SDL_strlcpy(app->channel_name, items[i].name,
				sizeof(app->channel_name));
			SDL_strlcpy(app->channel_release, items[i].release,
				sizeof(app->channel_release));
			app->channel_error = {};
		}
	}
	gui_combo_end(app);
}

static void channel_release_choices(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	rows(app, 1);
	label(app, "Release");
	rows(app, 1);
	const char *name = channel_release_exists(app) ? app->channel_release
		: "Choose a release";
	if (!gui_combo_begin_label(app, name,
		nk_vec2(nk_widget_width(ctx), 180 * app->render.scale)))
		return;
	const char *const *items =
		publisher_strings_data(app->snapshot->releases);
	rows(app, 1);
	for (size_t i = 0;
		i < publisher_strings_count(app->snapshot->releases); ++i) {
		if (!nk_combo_item_label(ctx, items[i], NK_TEXT_LEFT))
			continue;
		SDL_strlcpy(app->channel_release, items[i],
			sizeof(app->channel_release));
		app->channel_error = {};
	}
	gui_combo_end(app);
}

static void channel_error(gui_app *app, publisher_status status,
	const char *message)
{
	app->channel_error = {};
	app->channel_error.status = status;
	SDL_strlcpy(app->channel_error.message, message,
		sizeof(app->channel_error.message));
}

void gui_channel_display_clear(gui_app *app)
{
	if (!app->channel_display_ready)
		return;
	for (gui_display_field &field : app->channel_display) {
		nk_textedit_free(&field.value);
		nk_textedit_free(&field.refresh);
	}
	memset(app->channel_display, 0, sizeof(app->channel_display));
	app->channel_display_ready = 0;
	app->channel_display_scroll = 0;
}

static int channel_display_prefill(struct nk_text_edit *edit, const char *text)
{
	if (!text || !*text)
		return 1;
	size_t size = strlen(text);
	if (size > INT_MAX)
		return 0;
	nk_str_append_text_char(&edit->string, text, (int)size);
	return (size_t)nk_str_len_char(&edit->string) == size;
}

void gui_channel_display_load(gui_app *app,
	const publisher_channel_display *display)
{
	gui_channel_display_clear(app);
	for (gui_display_field &field : app->channel_display) {
		nk_textedit_init_default(&field.value);
		nk_textedit_init_default(&field.refresh);
	}
	app->channel_display_ready = 1;
	if (!display)
		return;
	const publisher_channel_display_field *values[] = {
		&display->name, &display->description, &display->icon};
	for (int i = 0; i < 3; ++i) {
		gui_display_field *field = &app->channel_display[i];
		const publisher_channel_display_field *value = values[i];
		if (value->url)
			field->mode = GUI_DISPLAY_URL;
		else if (value->text)
			field->mode = GUI_DISPLAY_TEXT;
		char refresh[32] = {};
		if (value->has_refresh_seconds)
			snprintf(refresh, sizeof(refresh), "%" PRIu64,
				value->refresh_seconds);
		if (!channel_display_prefill(&field->value,
				value->url ? value->url : value->text) ||
			!channel_display_prefill(&field->refresh, refresh)) {
			gui_channel_display_clear(app);
			channel_error(app, PUBLISHER_MEMORY,
				"Cannot load the channel display fields.");
			return;
		}
	}
}

static void channel_display_edit(gui_app *app, struct nk_text_edit *text,
	int multiline)
{
	struct nk_context *ctx = &app->render.context;
	int index = app->editor_count++;
	if (app->editor_target == index) {
		nk_edit_focus(ctx, NK_EDIT_AUTO_SELECT);
		app->editor_target = -1;
	}
	nk_flags flags = (multiline ? NK_EDIT_BOX : NK_EDIT_FIELD) |
		NK_EDIT_CLIPBOARD | NK_EDIT_ALWAYS_INSERT_MODE;
	nk_flags state = multiline
		? gui_multiline_edit(app, text, flags,
			&app->channel_display_scroll)
		: nk_edit_buffer(ctx, flags, text, nk_filter_default);
	if (state & NK_EDIT_ACTIVE) {
		app->editor_active = 1;
		app->editor_cursor = index;
	}
}

static float channel_display_height(gui_app *app)
{
	const struct nk_style_window *style = &app->render.context.style.window;
	int lines = 3;
	if (app->channel_display[1].mode == GUI_DISPLAY_TEXT)
		lines += 3;
	return lines * (row_height(app) + style->spacing.y) +
		2 * (style->group_padding.y + style->group_border);
}

static void channel_display_fields(gui_app *app)
{
	if (!app->channel_display_ready)
		return;
	struct nk_context *ctx = &app->render.context;
	rows(app, 1);
	label(app, "Display details");
	int reserve = app->channel_error.status == PUBLISHER_OK ? 1 : 5;
	float height = channel_display_height(app);
	float available = dialog_list_height(app, reserve);
	nk_layout_row_dynamic(ctx, height < available ? height : available, 1);
	if (!nk_group_begin(ctx, "channel-display-fields", NK_WINDOW_BORDER))
		return;
	const char *labels[] = {"Display name", "Description", "Icon"};
	const char *modes[] = {"Unset", "Text", "URL"};
	float scale = app->render.scale;
	for (int i = 0; i < 3; ++i) {
		gui_display_field *field = &app->channel_display[i];
		gui_display_mode before = field->mode;
		nk_layout_row_template_begin(ctx, row_height(app));
		nk_layout_row_template_push_static(ctx, 92 * scale);
		nk_layout_row_template_push_static(ctx, 58 * scale);
		nk_layout_row_template_push_static(ctx, 53 * scale);
		nk_layout_row_template_push_static(ctx, 53 * scale);
		nk_layout_row_template_push_dynamic(ctx);
		if (before == GUI_DISPLAY_URL) {
			nk_layout_row_template_push_static(ctx, 72 * scale);
			nk_layout_row_template_push_static(ctx, 55 * scale);
		}
		nk_layout_row_template_end(ctx);
		label(app, labels[i]);
		for (int mode = GUI_DISPLAY_UNSET; mode <= GUI_DISPLAY_URL;
			++mode) {
			if (i == 2 && mode == GUI_DISPLAY_TEXT)
				nk_spacing(ctx, 1);
			else if (nk_option_label(ctx, modes[mode],
				before == mode) && before != mode)
				field->mode = (gui_display_mode)mode;
		}
		if (before == GUI_DISPLAY_URL ||
			(before == GUI_DISPLAY_TEXT && i != 1))
			channel_display_edit(app, &field->value, 0);
		if (before == GUI_DISPLAY_URL) {
			label(app, "Refresh (s)");
			struct nk_rect bounds = nk_widget_bounds(ctx);
			channel_display_edit(app, &field->refresh, 0);
			gui_tooltip(app, bounds, "Blank or zero fetches once.");
		}
		if (before == GUI_DISPLAY_TEXT && i == 1) {
			nk_layout_row_dynamic(ctx, row_height(app) * 3, 1);
			channel_display_edit(app, &field->value, 1);
		}
		if (i == 1 && before != field->mode)
			app->channel_display_scroll = 0;
	}
	gui_group_end(app);
}

static int channel_display_seconds(const struct nk_str *text, uint64_t *out)
{
	*out = 0;
	const char *digits = nk_str_get_const(text);
	int count = nk_str_len_char(text);
	for (int i = 0; i < count; ++i) {
		if (digits[i] < '0' || digits[i] > '9')
			return 0;
		unsigned digit = (unsigned)(digits[i] - '0');
		if (*out > (UINT64_MAX - digit) / 10)
			return 0;
		*out = *out * 10 + digit;
	}
	return 1;
}

static void channel_display_submit(gui_app *app, const char *release)
{
	publisher_channel_display display = {};
	publisher_channel_display_field *values[] = {
		&display.name, &display.description, &display.icon};
	char *strings[3] = {};
	int has_display = 0;
	app->channel_error = {};
	for (int i = 0; i < 3; ++i) {
		const gui_display_field *field = &app->channel_display[i];
		if (field->mode == GUI_DISPLAY_UNSET)
			continue;
		has_display = 1;
		int length = nk_str_len_char(&field->value.string);
		strings[i] = (char *)malloc((size_t)length + 1);
		if (!strings[i]) {
			channel_error(app, PUBLISHER_MEMORY,
				"Cannot copy the channel display fields.");
			break;
		}
		if (length)
			memcpy(strings[i], nk_str_get_const(&field->value.string),
				(size_t)length);
		strings[i][length] = 0;
		publisher_channel_display_field *value = values[i];
		if (field->mode == GUI_DISPLAY_TEXT) {
			value->text = strings[i];
			continue;
		}
		value->url = strings[i];
		value->has_refresh_seconds =
			nk_str_len_char(&field->refresh.string) != 0;
		if (!channel_display_seconds(&field->refresh.string,
			&value->refresh_seconds)) {
			channel_error(app, PUBLISHER_INVALID,
				"Refresh seconds must be a whole number from 0 "
				"to 18446744073709551615, or blank.");
			break;
		}
	}
	if (app->channel_error.status == PUBLISHER_OK) {
		gui_request request = {};
		request.command = GUI_CHANNEL_DISPLAY;
		request.name = app->channel_name;
		request.release = release;
		request.channel_display = has_display ? &display : NULL;
		submit(app, &request, &app->channel_error);
	}
	for (char *string : strings)
		free(string);
}

static size_t channel_error_line(gui_app *app, const char *text, float width)
{
	const struct nk_user_font *font = app->render.context.style.font;
	size_t length = strlen(text);
	size_t count = length;
	while (count && font->width(font->userdata, font->height, text,
		(int)count) > width) {
		size_t previous = count;
		count--;
		while (count && ((unsigned char)text[count] & 0xc0) == 0x80)
			count--;
		if (!count)
			return previous;
	}
	if (count == length)
		return count;
	for (size_t word = count; word; --word)
		if (text[word - 1] == ' ')
			return word;
	return count;
}

static float channel_error_width(gui_app *app, float width)
{
	struct nk_context *ctx = &app->render.context;
	return width - ctx->style.window.group_padding.x * 2 -
		ctx->style.window.scrollbar_size.x -
		ctx->style.text.padding.x * 2 - 8 * app->render.scale;
}

static float channel_error_height(gui_app *app, const char *text, float width)
{
	struct nk_context *ctx = &app->render.context;
	float line = ctx->style.font->height + ctx->style.text.padding.y * 2;
	float spacing = ctx->style.window.spacing.y;
	float height = ctx->style.window.group_padding.y * 2 +
		ctx->style.window.group_border * 2;
	for (size_t offset = 0; text[offset];) {
		offset += channel_error_line(app, text + offset, width);
		height += line + spacing;
	}
	return height;
}

static float channel_height(gui_app *app, float width)
{
	struct nk_context *ctx = &app->render.context;
	const struct nk_style_window *style = &ctx->style.window;
	float unit = row_height(app) + style->spacing.y;
	int display = app->modal == MODAL_CHANNEL_DISPLAY;
	float height = (display ? 2 : app->channel_create ? 5 : 8) * unit +
		ctx->style.font->height + style->header.padding.y * 2 +
		style->header.label_padding.y * 2 + style->padding.y * 2 +
		style->border * 2 + 8 * app->render.scale;
	if ((display || app->channel_create) && app->channel_display_ready)
		height += unit * 2 + channel_display_height(app);
	if (app->channel_error.status != PUBLISHER_OK) {
		char *message = publisher_gui_display_text(&app->render,
			app->channel_error.message);
		width -= style->padding.x * 2 + style->border * 2 +
			style->scrollbar_size.x;
		height += unit * 2 + channel_error_height(app,
			message ? message : "Out of memory",
			channel_error_width(app, width));
		SDL_free(message);
	}
	return height;
}

static void channel_failure(gui_app *app)
{
	if (app->channel_error.status == PUBLISHER_OK)
		return;
	struct nk_context *ctx = &app->render.context;
	rows(app, 1);
	nk_label_colored(ctx, "Could not update channel", NK_TEXT_LEFT,
		nk_rgb(242, 140, 122));
	char *message = publisher_gui_display_text(&app->render,
		app->channel_error.message);
	const char *text = message ? message : "Out of memory";
	float width = channel_error_width(app,
		nk_window_get_content_region_size(ctx).x);
	float height = channel_error_height(app, text, width);
	float available = dialog_list_height(app, 2);
	if (height > available)
		height = available;
	nk_layout_row_dynamic(ctx, height, 1);
	if (nk_group_begin(ctx, "channel-error", NK_WINDOW_BORDER)) {
		for (size_t offset = 0; text[offset];) {
			size_t count = channel_error_line(app, text + offset,
				width);
			nk_layout_row_dynamic(ctx, ctx->style.font->height +
				ctx->style.text.padding.y * 2, 1);
			nk_text(ctx, text + offset, (int)count, NK_TEXT_LEFT);
			offset += count;
		}
		gui_group_end(app);
	}
	SDL_free(message);
	const char *actions[] = {"Copy error text"};
	dialog_actions(app, actions, 1);
	if (gui_toolbar_button(app, GUI_ICON_COPY, actions[0],
		GUI_ACTION_QUIET))
		SDL_SetClipboardText(app->channel_error.message);
}

static void channel_form(gui_app *app)
{
	if (app->channel_create) {
		char before[65];
		SDL_strlcpy(before, app->channel_name, sizeof(before));
		field(app, "New channel name",
			"Use 1-64 lowercase letters, digits, hyphens or "
			"underscores, starting with a letter or digit.",
			app->channel_name, sizeof(app->channel_name));
		if (strcmp(before, app->channel_name))
			app->channel_error = {};
	} else {
		channel_choices(app);
	}
	const publisher_channel *existing =
		channel_find(app, app->channel_name);
	if (!app->channel_create) {
		rows(app, 1);
		label(app, "Current release");
		rows(app, 1);
		label(app, existing ? existing->release
			: "No channel selected");
	}
	channel_release_choices(app);
	rows(app, 1);
	if (!app->snapshot->channels || !app->snapshot->releases)
		label(app, "Lists unavailable. Refresh and retry.");
	else if (app->channel_create && existing)
		label(app, "This channel already exists.");
	else
		label(app, "Choose the release this channel points to.");
	if (app->channel_create)
		channel_display_fields(app);
	channel_failure(app);
	const char *actions[3];
	int count = 0;
	actions[count++] = app->channel_create ? "Create channel"
		: "Assign release";
	if (!app->channel_create)
		actions[count++] = "Remove channel";
	actions[count++] = "Cancel";
	dialog_actions(app, actions, count);
	int complete = app->snapshot->channels && app->snapshot->releases &&
		channel_release_exists(app) && *app->channel_name &&
		(app->channel_create ? !existing && app->channel_display_ready
			: existing != NULL);
	const char *reason = !app->snapshot->channels ||
		!app->snapshot->releases
		? "Refresh the release and channel lists before continuing."
		: !channel_release_exists(app)
		? "Choose a published release first."
		: !*app->channel_name ? "Enter a channel name."
		: app->channel_create && existing
		? "This channel already exists. Choose a different name."
		: "Choose an existing channel first.";
	if (gui_toolbar_button(app, GUI_ICON_CHANNEL, actions[0],
		GUI_ACTION_PRIMARY, complete && !app->busy, reason)) {
		if (app->channel_create) {
			channel_display_submit(app, app->channel_release);
		} else {
			gui_request request = {};
			request.command = GUI_CHANNEL_SET;
			request.name = app->channel_name;
			request.release = app->channel_release;
			submit(app, &request);
		}
	}
	if (!app->channel_create) {
		if (gui_toolbar_button(app, GUI_ICON_MINUS, "Remove channel",
			GUI_ACTION_DANGER, existing && !app->busy,
			"Choose an existing channel first.")) {
			gui_request request = {};
			request.command = GUI_CHANNEL_REMOVE;
			request.name = app->channel_name;
			submit(app, &request);
		}
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel", GUI_ACTION_QUIET)) {
		gui_channel_display_clear(app);
		app->modal = MODAL_NONE;
	}
}

static void channel_display_form(gui_app *app)
{
	rows(app, 1);
	label(app, app->channel_name);
	channel_display_fields(app);
	channel_failure(app);
	const char *actions[] = {"Save display", "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, GUI_ICON_CHECK, actions[0],
		GUI_ACTION_PRIMARY, app->channel_display_ready && !app->busy,
		"Display fields could not be loaded. Reopen the editor."))
		channel_display_submit(app, NULL);
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, actions[1], GUI_ACTION_QUIET)) {
		gui_channel_display_clear(app);
		app->modal = MODAL_NONE;
	}
}

static void review_batch_options(gui_app *app)
{
	gui_additions *files = &app->pending_files;
	int compression = files->count ? files->items[0].compression
		: PUBLISHER_COMPRESSION_AUTO;
	int header = files->count ? files->items[0].header_policy
		: GUI_HEADER_AUTO;
	for (size_t i = 1; i < files->count; ++i) {
		if (compression != files->items[i].compression)
			compression = PUBLISHER_COMPRESSION_DEFAULT;
		if (header != files->items[i].header_policy)
			header = -1;
	}
	rows(app, 1);
	label(app, "All reviewed files");
	rows(app, 2);
	static const char *policies[] = {"Compression: Mixed",
		"Compression: Auto", "Compression: Never"};
	int mixed = compression == PUBLISHER_COMPRESSION_DEFAULT;
	int index = mixed ? 0 : compression == PUBLISHER_COMPRESSION_AUTO
		? 1 : 2;
	int chosen = gui_combo(app, policies + (mixed ? 0 : 1), mixed ? 3 : 2,
		index - (mixed ? 0 : 1), (int)row_height(app),
		nk_vec2(280 * app->render.scale, 140 * app->render.scale)) +
		(mixed ? 0 : 1);
	if (chosen != index && chosen) {
		publisher_compression_policy value =
			chosen == 1 ? PUBLISHER_COMPRESSION_AUTO
				: PUBLISHER_COMPRESSION_NEVER;
		for (size_t i = 0; i < files->count; ++i)
			files->items[i].compression = value;
	}
	static const char *headers[] = {"Cached header: Mixed",
		"Cached header: Auto", "Cached header: Never"};
	mixed = header < 0;
	index = mixed ? 0 : header == GUI_HEADER_AUTO ? 1 : 2;
	chosen = gui_combo(app, headers + (mixed ? 0 : 1), mixed ? 3 : 2,
		index - (mixed ? 0 : 1), (int)row_height(app),
		nk_vec2(280 * app->render.scale, 140 * app->render.scale)) +
		(mixed ? 0 : 1);
	if (chosen != index && chosen) {
		gui_header_policy value = chosen == 1 ? GUI_HEADER_AUTO
			: GUI_HEADER_NEVER;
		for (size_t i = 0; i < files->count; ++i)
			files->items[i].header_policy = value;
	}
}

static void review_path(gui_app *app, const char *title, const char *value,
	const char *path, const char *copy_label)
{
	struct nk_context *ctx = &app->render.context;
	nk_layout_row_template_begin(ctx, row_height(app));
	nk_layout_row_template_push_static(ctx, 100 * app->render.scale);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_static(ctx, gui_toolbar_width(app,
		copy_label));
	nk_layout_row_template_end(ctx);
	label(app, title);
	struct nk_rect bounds = nk_widget_bounds(ctx);
	label(app, value);
	char *display = publisher_gui_display_text(&app->render, path);
	gui_tooltip(app, bounds, display ? display : path);
	SDL_free(display);
	if (gui_toolbar_button(app, GUI_ICON_COPY, copy_label,
		GUI_ACTION_QUIET))
		SDL_SetClipboardText(path);
}

static void review_capture_name(gui_app *app, size_t index)
{
	gui_additions *files = &app->pending_files;
	const gui_add_request *item = files->items + index;
	char *default_name = NULL;
	if (!item->name)
		gui_files_name(item->source, &default_name, NULL);
	const char *before = item->name ? item->name : default_name;
	char name[1025];
	SDL_strlcpy(name, before ? before : "", sizeof(name));
	struct nk_context *ctx = &app->render.context;
	const char *copy = "Copy logical name";
	nk_layout_row_template_begin(ctx, row_height(app));
	nk_layout_row_template_push_static(ctx, 100 * app->render.scale);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_static(ctx, gui_toolbar_width(app, copy));
	nk_layout_row_template_end(ctx);
	label(app, "Logical name");
	edit(app, "", name, sizeof(name));
	if (strcmp(before ? before : "", name)) {
		publisher_status status = gui_additions_set_name(files, index,
			name);
		if (status != PUBLISHER_OK) {
			publisher_error error = {};
			error.status = status;
			SDL_strlcpy(error.message, "Cannot store logical name",
				sizeof(error.message));
			message_error(app, &error);
		}
	}
	if (gui_toolbar_button(app, GUI_ICON_COPY, copy, GUI_ACTION_QUIET))
		SDL_SetClipboardText(name);
	free(default_name);
}

static void basket_form(gui_app *app, int creating = 0)
{
	struct nk_context *ctx = &app->render.context;
	gui_additions *files = &app->pending_files;
	if (creating) {
		nk_layout_row_template_begin(ctx, row_height(app));
		nk_layout_row_template_push_dynamic(ctx);
		nk_layout_row_template_push_static(ctx,
			gui_toolbar_width(app, "Add files..."));
		nk_layout_row_template_end(ctx);
		label(app, app->new_repository_name);
		if (gui_toolbar_button(app, GUI_ICON_ADD_FILE, "Add files...",
			GUI_ACTION_NORMAL, !app->busy) && !app->dialog)
			browse_files(app);
		rows(app, 1);
		label(app, "Initial files are optional. "
			"Review their capture options before creating.");
	} else {
		const publisher_repository_connection *active =
			connection_find(app, NULL);
		review_path(app, "Destination", active ? active->name : "",
			app->snapshot && app->snapshot->repository
				? app->snapshot->repository : "",
			"Copy repository path");
	}
	review_batch_options(app);
	float unit = row_height(app) + ctx->style.window.spacing.y;
	int error_rows = creating &&
		app->repository_error.status != PUBLISHER_OK ? 2 : 0;
	float height = dialog_list_height(app, 1 + error_rows);
	nk_layout_row_dynamic(ctx, height, 1);
	struct nk_list_view view = {};
	if (nk_list_view_begin(ctx, &view, "selection-basket", NK_WINDOW_BORDER,
		(int)(unit * 4 - ctx->style.window.spacing.y),
		(int)files->count)) {
		for (int i = view.begin; i < view.end; ++i) {
			gui_add_request *item = files->items + i;
			const char *filename = strrchr(item->source, '/');
			filename = filename ? filename + 1 : item->source;
			nk_layout_row_template_begin(ctx, row_height(app));
			nk_layout_row_template_push_dynamic(ctx);
			nk_layout_row_template_push_static(ctx,
				row_height(app));
			nk_layout_row_template_end(ctx);
			label(app, filename);
			char *caption = NULL;
			SDL_asprintf(&caption, "Remove %s from capture review",
				item->source);
			int remove = gui_icon_button(app, GUI_ICON_REMOVE_FILE,
				caption ? caption : "Remove file from "
				"capture review",
				!app->busy);
			SDL_free(caption);
			if (remove) {
				gui_additions_remove(files, item->source);
				break;
			}
			char *source = NULL;
			const char *root = app->snapshot
				&& app->snapshot->source
				? app->snapshot->source : "";
			size_t length = strlen(root);
			const char *separator = length &&
				root[length - 1] != '/' &&
				root[length - 1] != '\\'
				? "/" : "";
			SDL_asprintf(&source, "%s%s%s", root, separator,
				item->source);
			review_path(app, "Source path", item->source,
				source ? source : item->source,
				"Copy source path");
			SDL_free(source);
			review_capture_name(app, (size_t)i);
			bool packed = !creating && app->snapshot &&
				app->snapshot->pack_view &&
				app->snapshot->pack_view->has_base;
			rows(app, packed ? 3 : 2);
			if (packed)
				gui_checkbox(app, "Work in progress",
					&item->wip);
			static const char *policies[] = {"Auto compression",
				"Never compress"};
			int policy = item->compression ==
				PUBLISHER_COMPRESSION_AUTO ? 0 : 1;
			policy = gui_combo(app, policies, 2, policy,
				(int)row_height(app),
				nk_vec2(220 * app->render.scale,
					100 * app->render.scale));
			item->compression = policy ? PUBLISHER_COMPRESSION_NEVER
				: PUBLISHER_COMPRESSION_AUTO;
			static const char *headers[] = {"Header: Auto",
				"Header: Never"};
			int header = item->header_policy == GUI_HEADER_AUTO
				? 0 : 1;
			header = gui_combo(app, headers, 2, header,
				(int)row_height(app),
				nk_vec2(220 * app->render.scale,
					100 * app->render.scale));
			item->header_policy = header ? GUI_HEADER_NEVER
				: GUI_HEADER_AUTO;
		}
		gui_list_view_end(app, &view);
	}
	if (error_rows) {
		nk_layout_row_dynamic(ctx, row_height(app) * error_rows, 1);
		nk_label_wrap(ctx, app->repository_error.message);
	}
	char add_text[80];
	SDL_snprintf(add_text, sizeof(add_text), "Add selected files (%llu)",
		(unsigned long long)files->count);
	const char *actions[] = {"Back",
		creating ? "Create repository" : add_text, "Cancel"};
	dialog_actions(app, actions + (creating ? 0 : 1), creating ? 3 : 2);
	if (creating && gui_toolbar_button(app, GUI_ICON_PARENT, "Back",
		GUI_ACTION_QUIET))
		app->new_repository_page = 0;
	if (gui_toolbar_button(app, GUI_ICON_ADD_FILE, actions[1],
		GUI_ACTION_PRIMARY,
		!app->busy && (creating || files->count),
		"Choose at least one file to add.")) {
		if (creating) {
			gui_request request = {};
			request.command = GUI_REPOSITORY_CREATE;
			request.name = app->new_repository_name;
			request.additions = files->items;
			request.addition_count = files->count;
			submit(app, &request);
		} else if (files->count) {
			add_basket(app);
		}
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel",
		GUI_ACTION_QUIET)) {
		gui_additions_clear(files);
		app->modal = MODAL_NONE;
	}
}

static void new_repository_form(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	if (app->new_repository_page) {
		basket_form(app, 1);
		return;
	}
	nk_layout_row_dynamic(ctx, row_height(app) * 3, 1);
	nk_label_wrap(ctx, "Added file versions are pending until you pack "
		"them. The first pack creates the base HOGG. Later packs add "
		"patch layers.");
	field(app, "Repository name",
		"Use 1-64 lowercase letters, digits, hyphens or underscores, "
		"starting with a letter or digit.", app->new_repository_name,
		sizeof(app->new_repository_name));
	if (app->repository_error.status != PUBLISHER_OK) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->repository_error.message);
	}
	const char *actions[] = {"Next", "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, GUI_ICON_CHEVRON_RIGHT, "Next",
		GUI_ACTION_PRIMARY, *app->new_repository_name && !app->busy,
		"Enter a repository name to continue.")) {
		app->new_repository_page = 1;
		app->repository_error = {};
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel",
		GUI_ACTION_QUIET)) {
		gui_additions_clear(&app->pending_files);
		app->modal = MODAL_NONE;
	}
}

static void add_hogg_form(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	field(app, "HOGG name",
		"Installation-relative destination ending in .hogg. "
		"This creates an empty output group, without reading a file.",
		app->hogg_name, sizeof(app->hogg_name));
	if (app->destination_error.status != PUBLISHER_OK) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->destination_error.message);
	}
	const char *actions[] = {"Add HOGG", "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, GUI_ICON_PLUS, "Add HOGG",
		GUI_ACTION_PRIMARY, *app->hogg_name && !app->busy,
		"Enter a HOGG name to add.")) {
		gui_request request = {};
		request.command = GUI_ARCHIVE_ADD;
		request.archive = app->hogg_name;
		submit(app, &request);
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel", GUI_ACTION_QUIET))
		app->modal = MODAL_NONE;
}

static void remove_hogg_form(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	gui_archive_removal *removal = &app->archive_removal;
	rows(app, 1);
	label(app, removal->archive ? removal->archive : "");
	char summary[180];
	SDL_snprintf(summary, sizeof(summary), "Remove this HOGG and all "
		"%llu selected files? Stored versions and published releases "
		"are kept.", (unsigned long long)removal->count);
	nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
	nk_label_wrap(ctx, summary);
	if (app->destination_error.status != PUBLISHER_OK) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->destination_error.message);
	}
	float height = dialog_list_height(app, 1);
	nk_layout_row_dynamic(ctx, height, 1);
	struct nk_list_view list = {};
	if (nk_list_view_begin(ctx, &list, "remove-hogg-members",
		NK_WINDOW_BORDER, (int)row_height(app), (int)removal->count)) {
		for (int i = list.begin; i < list.end; ++i) {
			rows(app, 1);
			label(app, removal->members[i].name);
		}
		gui_list_view_end(app, &list);
	}
	const char *actions[] = {"Remove HOGG", "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, GUI_ICON_MINUS, "Remove HOGG",
		GUI_ACTION_DANGER, removal->archive != NULL && !app->busy,
		"Choose a HOGG to remove.")) {
		gui_request request = {};
		request.command = GUI_ARCHIVE_REMOVE;
		request.archive = removal->archive;
		request.selections = removal->members;
		request.selection_count = removal->count;
		submit(app, &request);
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Cancel",
		GUI_ACTION_QUIET)) {
		gui_archive_removal_clear(removal);
		app->modal = MODAL_NONE;
	}
}

static void submit_pack_review(gui_app *app, bool apply)
{
	gui_request request = {};
	request.command = GUI_PACK_REPOSITORY;
	request.repository = app->pack_repository;
	request.pack_action = app->pack_action;
	request.pack_apply = apply;
	if (*app->pack_version)
		request.version = app->pack_version;
	if (apply && app->pack_review_ready)
		request.review_token = app->snapshot->pack_result.revision;
	app->pack_review_ready = false;
	app->pack_error = {};
	submit(app, &request, &app->pack_error);
}

void open_pack_review(gui_app *app, px_pack_action action,
	const char *version)
{
	app->pack_action = action;
	app->pack_error = {};
	app->pack_review_ready = false;
	SDL_strlcpy(app->pack_repository, app->snapshot->repository,
		sizeof(app->pack_repository));
	SDL_strlcpy(app->pack_version, version ? version : "",
		sizeof(app->pack_version));
	open_modal(app, MODAL_PACK_REPOSITORY);
	if (action == PX_PACK_SEAL || action == PX_PACK_CONSOLIDATE)
		submit_pack_review(app, false);
}

static void pack_rows(gui_app *app, const publisher_strings *items,
	bool versions)
{
	size_t count = publisher_strings_count(items);
	if (!count)
		return;
	const char *const *values = publisher_strings_data(items);
	struct nk_context *ctx = &app->render.context;
	int lines = versions ? 2 : 1;
	int entries = count < (size_t)(INT_MAX / lines) ? (int)count
		: INT_MAX / lines;
	nk_layout_row_dynamic(ctx, dialog_list_height(app, 2), 1);
	struct nk_list_view list = {};
	if (!nk_list_view_begin(ctx, &list, "repository-maintenance-items",
		NK_WINDOW_BORDER, (int)row_height(app), entries * lines))
		return;
	for (int i = list.begin; i < list.end; ++i) {
		char half[65];
		SDL_strlcpy(half, values[i / lines] + i % lines * 64,
			sizeof(half));
		rows(app, 1);
		label(app, half);
	}
	gui_list_view_end(app, &list);
}

static bool draw_pack_preview(gui_app *app, bool seal)
{
	const px_pack_result *result = &app->snapshot->pack_result;
	struct nk_context *ctx = &app->render.context;
	char summary[256];
	if (seal && !result->versions_added) {
		rows(app, 1);
		label(app, "No pending versions to pack.");
		return false;
	}
	if (!seal && !result->layers_removed && !result->layers_written) {
		rows(app, 1);
		label(app, "No patch layers are eligible for consolidation.");
		return false;
	}
	if (seal)
		SDL_snprintf(summary, sizeof(summary),
			"Pack %" PRIu64 " exact versions with %" PRIu64
			" bytes of payload.",
			(uint64_t)result->versions_added,
			result->payload_bytes);
	else
		SDL_snprintf(summary, sizeof(summary),
			"Replace %" PRIu64 " patch layers with %" PRIu64
			" layers. "
			"Expiry can recover approximately %" PRIu64 " bytes.",
			(uint64_t)result->layers_removed,
			(uint64_t)result->layers_written,
			result->reclaimed_bytes);
	nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
	nk_label_wrap(ctx, summary);
	pack_rows(app, result->layers, seal);
	return true;
}

static void export_wip_form(gui_app *app)
{
	rows(app, 1);
	label(app, app->edit_release_name);
	field(app, "New build directory",
		"Deploy under wip/BUILD/ at the permanent repository root.",
		app->export_path, sizeof(app->export_path));
	if (app->pack_error.status != PUBLISHER_OK) {
		nk_layout_row_dynamic(&app->render.context,
			row_height(app) * 2, 1);
		nk_label_wrap(&app->render.context, app->pack_error.message);
	}
	const char *actions[] = {"Export build", "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, GUI_ICON_FOLDER, actions[0],
			GUI_ACTION_PRIMARY, *app->export_path && !app->busy)) {
		gui_request request = {};
		request.command = GUI_EXPORT_WIP;
		request.release = app->edit_release_name;
		request.path = app->export_path;
		submit(app, &request, &app->pack_error);
	}
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, actions[1],
			GUI_ACTION_QUIET))
		app->modal = MODAL_NONE;
}

static void pack_repository_form(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	bool seal = app->pack_action == PX_PACK_SEAL;
	bool retire = app->pack_action == PX_PACK_RETIRE;
	bool promote = app->pack_action == PX_PACK_PROMOTE;
	bool exact = promote || retire || app->pack_action == PX_PACK_RESTORE;
	const char *apply = seal ? "Pack versions" : retire ? "Retire version"
		: promote ? "Promote version"
		: exact ? "Restore version" : "Apply consolidation";
	rows(app, 1);
	label(app, app->pack_repository);
	bool can_apply = exact;
	if (exact) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, promote ?
			"Make this version permanent and eligible for "
			"consolidation. Other WIP versions stay temporary." :
			retire ?
			"Remove this version from the repository catalog." :
			"Restore this exact version to the repository catalog. "
			"Versions needing a new layer are queued for packing.");
		draw_version_id(app, app->pack_version);
	} else if (app->pack_review_ready) {
		can_apply = draw_pack_preview(app, seal);
	}
	if (app->pack_error.status != PUBLISHER_OK) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->pack_error.message);
	}
	bool retry = !exact && !app->pack_review_ready && !app->busy;
	const char *actions[] = {retry ? "Review again" : apply, "Cancel"};
	dialog_actions(app, actions, 2);
	if (gui_toolbar_button(app, retry ? GUI_ICON_RETRY : GUI_ICON_CHECK,
		actions[0], retire ? GUI_ACTION_DANGER : GUI_ACTION_PRIMARY,
		!app->busy && (can_apply || retry)))
		submit_pack_review(app, !retry);
	if (gui_toolbar_button(app, GUI_ICON_CLOSE, actions[1],
		GUI_ACTION_QUIET))
		app->modal = MODAL_NONE;
}

struct nk_rect gui_dialog_bounds(gui_app *app)
{
	if (app->modal == MODAL_NONE)
		return nk_rect(0, 0, 0, 0);
	int width = 0;
	int height = 0;
	SDL_GetRenderOutputSize(app->render.renderer, &width, &height);
	float scale = app->render.scale;
	float w = 660 * scale;
	float h = (app->modal == MODAL_REFERENCE ||
		app->modal == MODAL_WORKSPACE || app->modal == MODAL_BASKET ||
		app->modal == MODAL_REPOSITORIES ||
		app->modal == MODAL_NEW_REPOSITORY ||
		app->modal == MODAL_REMOVE_HOGG ||
		app->modal == MODAL_DETAILS || app->modal == MODAL_REVIEW
		? 620 : 460) * scale;
	if (w > width - 24 * scale)
		w = width - 24 * scale;
	if (app->modal == MODAL_CHANNEL || app->modal == MODAL_CHANNEL_DISPLAY)
		h = channel_height(app, w);
	if (h > height - 24 * scale)
		h = height - 24 * scale;
	return nk_rect((width - w) / 2, (height - h) / 2, w, h);
}

void draw_dialog(gui_app *app)
{
	if (app->modal == MODAL_NONE)
		return;
	struct nk_context *ctx = &app->render.context;
	const char *titles[] = {"", "Workspace", "Details",
		"Add or replace files", "Exact arguments",
		"Publish release", "Channel",
		"Review selected files", "New release", "File repositories",
		"New file repo", "Add HOGG", "Remove HOGG", "Edit display",
		"File repository maintenance", "Edit release",
		"Export WIP build"};
	const char *title = app->modal == MODAL_CHANNEL
		? (app->channel_create ? "Create channel" : "Assign release")
		: titles[app->modal];
	struct nk_rect body = gui_dialog_bounds(app);
	nk_window_set_focus(ctx, title);
	if (nk_begin(ctx, title, body,
		    NK_WINDOW_BORDER | NK_WINDOW_TITLE)) {
		app->in_dialog = 1;
		int disabled = app->busy || app->dialog;
		if (disabled)
			nk_widget_disable_begin(ctx);
		switch (app->modal) {
		case MODAL_WORKSPACE:
			workspace_form(app);
			break;
		case MODAL_DETAILS:
			draw_inspector(app);
			break;
		case MODAL_REFERENCE:
			file_picker(app);
			break;
		case MODAL_LAUNCH:
			launch_editor(app);
			break;
		case MODAL_REVIEW:
			review_release(app);
			break;
		case MODAL_CHANNEL:
			channel_form(app);
			break;
		case MODAL_CHANNEL_DISPLAY:
			channel_display_form(app);
			break;
		case MODAL_BASKET:
			basket_form(app);
			break;
		case MODAL_NEW_RELEASE:
			new_release_form(app);
			break;
		case MODAL_EDIT_RELEASE:
			edit_release_form(app);
			break;
		case MODAL_REPOSITORIES:
			repositories_form(app);
			break;
		case MODAL_NEW_REPOSITORY:
			new_repository_form(app);
			break;
		case MODAL_ADD_HOGG:
			add_hogg_form(app);
			break;
		case MODAL_REMOVE_HOGG:
			remove_hogg_form(app);
			break;
		case MODAL_EXPORT_WIP:
			export_wip_form(app);
			break;
		case MODAL_PACK_REPOSITORY:
			pack_repository_form(app);
			break;
		case MODAL_NONE:
			break;
		}
		if (disabled)
			nk_widget_disable_end(ctx);
		app->in_dialog = 0;
	}
	gui_window_end(app);
}
