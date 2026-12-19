#include "../cli/log.h"
#include "controller.h"
#include "files.h"
#include "defaults.h"
#include "session.h"
#include "../src/util.h"
#include <SDL3/SDL.h>
#include <stdio.h>

struct gui_draft_name {
	const char *digest;
	char *name;
};

struct gui_controller {
	SDL_Mutex *mutex;
	SDL_Thread *thread;
	SDL_AtomicInt cancelled;
	int running;
	gui_request request;
	gui_snapshot *completion;
	gui_progress progress;
	char *source;
	char *workspace;
	char *repository;
	char *preferences_file;
	gui_capture *captures;
	size_t capture_count;
	size_t capture_capacity;
	uint64_t draft_revision;
};

static publisher_status memory(publisher_error *error)
{
	return px_fail(error, PUBLISHER_MEMORY, "GUI allocation failed");
}

static int same_path(const char *left, const char *right)
{
	return (!left && !right) ||
		(left && right && !strcmp(left, right));
}

static void capture_clear(gui_capture *capture)
{
	free(capture->source);
	free(capture->name);
	free(capture->version);
	memset(capture, 0, sizeof(*capture));
}

static void captures_clear(gui_controller *controller)
{
	for (size_t i = 0; i < controller->capture_count; ++i)
		capture_clear(controller->captures + i);
	free(controller->captures);
	controller->captures = nullptr;
	controller->capture_count = 0;
	controller->capture_capacity = 0;
}

void gui_snapshot_free(gui_snapshot **out)
{
	if (!out || !*out)
		return;
	gui_snapshot *snapshot = *out;
	free(snapshot->default_base);
	free(snapshot->source);
	free(snapshot->workspace);
	free(snapshot->repository);
	free(snapshot->inspected_name);
	free(snapshot->inspected_version_id);
	for (size_t i = 0; i < snapshot->capture_count; ++i)
		capture_clear(snapshot->captures + i);
	free(snapshot->captures);
	for (size_t i = 0; i < snapshot->add_result_count; ++i) {
		free(snapshot->add_results[i].source);
		free(snapshot->add_results[i].name);
	}
	free(snapshot->add_results);
	for (size_t i = 0; i < snapshot->selection_result_count; ++i) {
		free(snapshot->selection_results[i].name);
		free(snapshot->selection_results[i].version);
	}
	free(snapshot->selection_results);
	for (size_t i = 0; i < snapshot->draft_name_count; ++i)
		free(snapshot->draft_names[i].name);
	free(snapshot->draft_names);
	publisher_selections_free(&snapshot->selections);
	publisher_strings_free(&snapshot->archives);
	publisher_changes_free(&snapshot->changes);
	publisher_release_free(&snapshot->reviewed);
	publisher_changes_free(&snapshot->review_changes);
	publisher_strings_free(&snapshot->releases);
	publisher_channels_free(&snapshot->channels);
	publisher_launch_settings_free(&snapshot->launch);
	publisher_release_free(&snapshot->inspected);
	publisher_repository_versions_free(&snapshot->inventory);
	px_pack_view_free(&snapshot->pack_view);
	px_pack_result_clear(&snapshot->pack_result);
	publisher_repository_connections_free(&snapshot->repositories);
	publisher_version_free(&snapshot->inspected_version);
	free(snapshot);
	*out = nullptr;
}

static void request_free(gui_request *request)
{
	free((void *)request->source);
	free((void *)request->path);
	free((void *)request->repository);
	free((void *)request->base_file);
	free((void *)request->release);
	free((void *)request->name);
	free((void *)request->version);
	free((void *)request->archive);
	free((void *)request->review_token);
	const publisher_channel_display *display = request->channel_display;
	if (display) {
		const publisher_channel_display_field *fields[] = {
			&display->name, &display->description, &display->icon};
		for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); ++i) {
			free((void *)fields[i]->text);
			free((void *)fields[i]->url);
		}
		free((void *)display);
	}
	for (size_t i = 0; i < request->count; ++i)
		free((void *)request->items[i]);
	free((void *)request->items);
	for (size_t i = 0; i < request->addition_count; ++i) {
		free((void *)request->additions[i].source);
		free((void *)request->additions[i].name);
	}
	free((void *)request->additions);
	for (size_t i = 0; i < request->selection_count; ++i) {
		const gui_selection_request *item = request->selections + i;
		free((void *)item->name);
		free((void *)item->version);
		free((void *)item->archive);
	}
	free((void *)request->selections);
	memset(request, 0, sizeof(*request));
}

static publisher_status copy_string(const char *input, const char **out,
	publisher_error *error)
{
	*out = input ? px_strdup(input) : nullptr;
	return input && !*out ? memory(error) : PUBLISHER_OK;
}

static publisher_status copy_display(const publisher_channel_display *input,
	const publisher_channel_display **out, publisher_error *error)
{
	publisher_channel_display *display =
		(publisher_channel_display *)calloc(1, sizeof(*display));
	if (!display)
		return memory(error);
	*out = display;
	const publisher_channel_display_field *fields[] = {
		&input->name, &input->description, &input->icon};
	publisher_channel_display_field *targets[] = {
		&display->name, &display->description, &display->icon};
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK &&
		i < sizeof(fields) / sizeof(*fields); ++i) {
		targets[i]->refresh_seconds = fields[i]->refresh_seconds;
		targets[i]->has_refresh_seconds =
			fields[i]->has_refresh_seconds;
		status = copy_string(fields[i]->text, &targets[i]->text, error);
		if (status == PUBLISHER_OK)
			status = copy_string(fields[i]->url, &targets[i]->url,
				error);
	}
	return status;
}

static publisher_status request_copy(const gui_request *input,
	gui_request *out, publisher_error *error)
{
	memset(out, 0, sizeof(*out));
	if (!input || input->command < GUI_SOURCE ||
		input->command > GUI_EDIT_RELEASE ||
		(input->count && !input->items) ||
		input->count > SIZE_MAX / sizeof(char *) ||
		(input->addition_count && !input->additions) ||
		input->addition_count > SIZE_MAX / sizeof(gui_add_request) ||
		(input->selection_count && !input->selections) ||
		input->selection_count >
			SIZE_MAX / sizeof(gui_selection_request))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid GUI request");
	out->command = input->command;
	out->kind = input->kind;
	out->pack_action = input->pack_action;
	out->pack_apply = input->pack_apply;
	out->repository_pick = input->repository_pick;
	if (input->command == GUI_VERSION &&
		input->version_scope != GUI_VERSION_ACTIVE &&
		input->version_scope != GUI_VERSION_WORKSPACE)
		return px_fail(error, PUBLISHER_INVALID,
			"Choose repository or workspace version scope");
	out->version_scope = input->version_scope;
	if (input->command == GUI_NEW_DRAFT && input->include_latest != 0 &&
		input->include_latest != 1)
		return px_fail(error, PUBLISHER_INVALID,
			"Choose whether to include latest repository versions");
	out->include_latest = input->include_latest;
	out->discard_changes = input->discard_changes;
	const char *strings[] = {input->source, input->path, input->repository,
		input->base_file, input->release,
		input->name, input->version, input->archive,
		input->review_token};
	const char **targets[] = {&out->source, &out->path, &out->repository,
		&out->base_file, &out->release,
		&out->name, &out->version, &out->archive,
		&out->review_token};
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK &&
		i < sizeof(strings) / sizeof(*strings); ++i)
		status = copy_string(strings[i], targets[i], error);
	if (status == PUBLISHER_OK && input->channel_display)
		status = copy_display(input->channel_display,
			&out->channel_display, error);
	char **items = nullptr;
	if (status == PUBLISHER_OK && input->count) {
		items = (char **)calloc(input->count, sizeof(*items));
		if (!items)
			status = memory(error);
	}
	out->items = items;
	if (items)
		out->count = input->count;
	for (size_t i = 0; status == PUBLISHER_OK && i < out->count; ++i) {
		if (!input->items[i]) {
			status = px_fail(error, PUBLISHER_INVALID,
				"GUI request items must not be NULL");
			break;
		}
		items[i] = px_strdup(input->items[i]);
		if (!items[i])
			status = memory(error);
	}
	gui_add_request *additions = nullptr;
	if (status == PUBLISHER_OK && input->addition_count) {
		additions = (gui_add_request *)calloc(input->addition_count,
			sizeof(*additions));
		if (!additions)
			status = memory(error);
	}
	out->additions = additions;
	if (additions)
		out->addition_count = input->addition_count;
	for (size_t i = 0; status == PUBLISHER_OK &&
		i < out->addition_count; ++i) {
		const gui_add_request *item = input->additions + i;
		gui_add_request *copy = additions + i;
		copy->compression = item->compression;
		copy->header_policy = item->header_policy;
		if (!item->source)
			status = px_fail(error, PUBLISHER_INVALID,
				"An Add source must not be NULL");
		else
			status = copy_string(item->source, &copy->source,
				error);
		if (status == PUBLISHER_OK)
			status = copy_string(item->name, &copy->name, error);
	}
	gui_selection_request *selections = nullptr;
	if (status == PUBLISHER_OK && input->selection_count) {
		selections = (gui_selection_request *)calloc(
			input->selection_count, sizeof(*selections));
		if (!selections)
			status = memory(error);
	}
	out->selections = selections;
	if (selections)
		out->selection_count = input->selection_count;
	for (size_t i = 0; status == PUBLISHER_OK &&
		i < out->selection_count; ++i) {
		const gui_selection_request *item = input->selections + i;
		gui_selection_request *copy = selections + i;
		copy->kind = item->kind;
		status = copy_string(item->name, &copy->name, error);
		if (status == PUBLISHER_OK)
			status = copy_string(item->version, &copy->version,
				error);
		if (status == PUBLISHER_OK)
			status = copy_string(item->archive, &copy->archive,
				error);
	}
	if (status != PUBLISHER_OK)
		request_free(out);
	return status;
}

static int progress(const publisher_progress *event, void *state)
{
	gui_controller *controller = (gui_controller *)state;
	SDL_LockMutex(controller->mutex);
	gui_progress *out = &controller->progress;
	snprintf(out->phase, sizeof(out->phase), "%s",
		event->phase ? event->phase : "");
	snprintf(out->path, sizeof(out->path), "%s",
		event->path ? event->path : "");
	out->completed = event->completed;
	out->total = event->total;
	if (event->phase && !strcmp(event->phase, "verify-local"))
		controller->completion->verified_local_count = event->completed;
	if (event->phase && !strcmp(event->phase, "verify-external"))
		controller->completion->verified_external_count =
			event->completed;
	SDL_UnlockMutex(controller->mutex);
	return !SDL_GetAtomicInt(&controller->cancelled);
}

static publisher_status cancelled(gui_controller *controller,
	publisher_error *error)
{
	return SDL_GetAtomicInt(&controller->cancelled)
		? px_fail(error, PUBLISHER_CANCELLED, "Operation cancelled")
		: PUBLISHER_OK;
}

static publisher_status validate_output(const char *source,
	const char *workspace, const char *repository,
	publisher_error *error)
{
	char *resolved = nullptr;
	publisher_status status = gui_files_separate(source, workspace,
		&resolved, error);
	free(resolved);
	resolved = nullptr;
	if (status == PUBLISHER_OK)
		status = gui_files_separate(source, repository, &resolved,
			error);
	free(resolved);
	return status;
}

static publisher_status validate_workspace_output(const char *source,
	const char *path, publisher_workspace *workspace,
	publisher_error *error,
	publisher_repository_connections **out = nullptr)
{
	publisher_repository_connections *connections = nullptr;
	char *resolved = nullptr;
	publisher_status status = gui_files_separate(source, path, &resolved,
		error);
	free(resolved);
	if (status == PUBLISHER_OK)
		status = publisher_workspace_repositories(workspace,
			&connections, error);
	const publisher_repository_connection *items =
		publisher_repository_connections_data(connections);
	size_t count = publisher_repository_connections_count(connections);
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i)
		status = validate_output(source, path, items[i].path, error);
	if (status == PUBLISHER_OK && out) {
		publisher_repository_connections_free(out);
		*out = connections;
		connections = nullptr;
	}
	publisher_repository_connections_free(&connections);
	return status;
}

static publisher_status load_repository(gui_controller *controller,
	publisher_workspace *workspace, publisher_error *error)
{
	const char *active = publisher_workspace_repository(workspace);
	char *repository = active ? px_strdup(active) : nullptr;
	if (active && !repository)
		return memory(error);
	if (!same_path(controller->repository, repository))
		captures_clear(controller);
	free(controller->repository);
	controller->repository = repository;
	return PUBLISHER_OK;
}

static publisher_status refresh_repositories(gui_controller *controller,
	publisher_workspace *workspace, publisher_error *error)
{
	publisher_status status = validate_workspace_output(controller->source,
		controller->workspace, workspace, error,
		&controller->completion->repositories);
	return status == PUBLISHER_OK
		? load_repository(controller, workspace, error) : status;
}

static publisher_status open_current(gui_controller *controller,
	publisher_workspace **workspace, publisher_error *error)
{
	*workspace = nullptr;
	if (!controller->source || !controller->workspace)
		return px_fail(error, PUBLISHER_INVALID,
			"Choose a game source and create or open a workspace");
	char *path = nullptr;
	publisher_status status = gui_files_separate(controller->source,
		controller->workspace, &path, error);
	free(path);
	if (status == PUBLISHER_OK)
		status = publisher_workspace_open(controller->workspace,
			workspace, error);
	if (status == PUBLISHER_OK)
		status = validate_workspace_output(controller->source,
			controller->workspace, *workspace, error,
			&controller->completion->repositories);
	if (status == PUBLISHER_OK)
		status = load_repository(controller, *workspace, error);
	if (status != PUBLISHER_OK)
		publisher_workspace_close(workspace);
	return status;
}

static publisher_status choose_source(gui_controller *controller,
	publisher_error *error)
{
	char *source = nullptr;
	publisher_status status = gui_files_root(controller->request.path,
		&source, error);
	publisher_workspace *workspace = nullptr;
	if (status == PUBLISHER_OK && controller->workspace) {
		status = publisher_workspace_open(controller->workspace,
			&workspace, error);
		if (status == PUBLISHER_OK)
			status = validate_workspace_output(source,
				controller->workspace, workspace, error);
	}
	publisher_workspace_close(&workspace);
	if (status == PUBLISHER_OK) {
		free(controller->source);
		controller->source = source;
		captures_clear(controller);
	} else {
		free(source);
	}
	return status;
}

static publisher_status setup_workspace(gui_controller *controller,
	publisher_workspace **out, publisher_error *error)
{
	const gui_request *request = &controller->request;
	if (request->command != GUI_OPEN &&
		(request->repository || request->base_file))
		return px_fail(error, PUBLISHER_INVALID,
			"Create an empty workspace, then create a file repo "
			"or release with its wizard");
	if (!request->source && !controller->source)
		return px_fail(error, PUBLISHER_INVALID,
			"Choose a game source directory first");
	char *source = nullptr;
	char *chosen = nullptr;
	char *path = nullptr;
	char *repository = nullptr;
	publisher_status status = PUBLISHER_OK;
	if (request->source)
		status = gui_files_root(request->source, &source, error);
	else {
		source = px_strdup(controller->source);
		if (!source)
			status = memory(error);
	}
	if (status == PUBLISHER_OK)
		status = px_directory_path(request->path, &chosen, error);
	if (status == PUBLISHER_OK)
		status = gui_files_separate(source, chosen, &path, error);
	free(chosen);
	if (status == PUBLISHER_OK && request->command != GUI_CREATE)
		status = publisher_workspace_open(path, out, error);
	if ((status == PUBLISHER_OK && request->command == GUI_CREATE) ||
	    (status == PUBLISHER_NOT_FOUND && path &&
	     request->command == GUI_WORKSPACE_SELECT))
		status = px_workspace_init_deferred(path, progress, controller,
			out, error);
	if (status == PUBLISHER_OK)
		status = validate_workspace_output(source, path, *out, error,
			&controller->completion->repositories);
	if (status == PUBLISHER_OK && publisher_workspace_repository(*out))
		status = gui_files_separate(source,
			publisher_workspace_repository(*out), &repository,
			error);
	if (status == PUBLISHER_OK) {
		free(controller->source);
		free(controller->workspace);
		free(controller->repository);
		controller->source = source;
		controller->workspace = path;
		controller->repository = repository;
		captures_clear(controller);
	} else {
		free(source);
		free(path);
		free(repository);
		publisher_workspace_close(out);
	}
	return status;
}

struct capture_input {
	char *path;
	char *name;
};

static int capture_compare(const void *left, const void *right)
{
	const capture_input *a = *(const capture_input *const *)left;
	const capture_input *b = *(const capture_input *const *)right;
	return strcmp(a->name, b->name);
}

static publisher_status reserve_captures(gui_controller *controller,
	size_t additional, publisher_error *error)
{
	if (additional > SIZE_MAX / sizeof(gui_capture) -
		controller->capture_count)
		return memory(error);
	size_t needed = controller->capture_count + additional;
	if (needed <= controller->capture_capacity)
		return PUBLISHER_OK;
	gui_capture *items = (gui_capture *)realloc(controller->captures,
		needed * sizeof(*items));
	if (!items)
		return memory(error);
	controller->captures = items;
	controller->capture_capacity = needed;
	return PUBLISHER_OK;
}

static publisher_status add_files(gui_controller *controller,
	publisher_workspace *workspace, publisher_error *error,
	int create_repository = 0)
{
	const gui_request *request = &controller->request;
	gui_snapshot *snapshot = controller->completion;
	size_t count = request->addition_count;
	snapshot->requested_count = count;
	if ((!count && !create_repository) || request->count ||
		request->items ||
		count > SIZE_MAX / sizeof(capture_input) ||
		count > SIZE_MAX / sizeof(capture_input *) ||
		count > SIZE_MAX / sizeof(gui_add_result))
		return px_fail(error, PUBLISHER_INVALID,
			"Choose explicit source files to add");
	if (count) {
		snapshot->add_results = (gui_add_result *)calloc(count,
			sizeof(*snapshot->add_results));
		if (!snapshot->add_results)
			return memory(error);
	}
	for (size_t i = 0; i < count; ++i) {
		gui_add_result *row = snapshot->add_results +
			snapshot->add_result_count++;
		row->source = px_strdup(request->additions[i].source);
		const char *name = request->additions[i].name;
		row->name = name ? px_strdup(name) : nullptr;
		row->compression = request->additions[i].compression;
		row->header_policy = request->additions[i].header_policy;
		if (!row->source || (name && !row->name))
			return memory(error);
	}
	capture_input *inputs = count ? (capture_input *)calloc(count,
		sizeof(*inputs)) : nullptr;
	capture_input **sorted = count ? (capture_input **)calloc(count,
		sizeof(*sorted)) : nullptr;
	publisher_status status = !count || (inputs && sorted) ? PUBLISHER_OK
		: memory(error);
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const gui_add_request *addition = request->additions + i;
		status = cancelled(controller, error);
		int valid_compression =
			addition->compression == PUBLISHER_COMPRESSION_AUTO ||
			addition->compression == PUBLISHER_COMPRESSION_NEVER;
		int valid_header = addition->header_policy == GUI_HEADER_AUTO ||
			addition->header_policy == GUI_HEADER_NEVER;
		if (status == PUBLISHER_OK &&
			(!valid_compression || !valid_header))
			status = px_fail(error, PUBLISHER_INVALID,
				"Use valid capture and Auto/Never policies");
		if (status == PUBLISHER_OK)
			status = gui_files_capture_source(controller->source,
				addition->source,
				&inputs[i].path, &inputs[i].name, error,
				addition->name);
		if (status != PUBLISHER_OK) {
			gui_add_result *row = snapshot->add_results + i;
			row->state = GUI_ADD_FAILED;
			row->status = status;
			row->error = *error;
		}
		sorted[i] = inputs + i;
	}
	if (status == PUBLISHER_OK && count)
		qsort(sorted, count, sizeof(*sorted), capture_compare);
	for (size_t i = 1; status == PUBLISHER_OK && i < count; ++i)
		if (!strcmp(sorted[i - 1]->name, sorted[i]->name)) {
			status = px_fail(error, PUBLISHER_INVALID,
				"Selected files derive the same canonical "
				"name");
			for (size_t side = i - 1; side <= i; ++side) {
				size_t index = (size_t)(sorted[side] - inputs);
				gui_add_result *row = snapshot->add_results +
					index;
				row->state = GUI_ADD_FAILED;
				row->status = status;
				row->error = *error;
			}
		}
	if (status == PUBLISHER_OK && create_repository)
		status = cancelled(controller, error);
	if (status == PUBLISHER_OK && create_repository) {
		status = px_workspace_repository_create(workspace,
			request->name, error);
		if (status == PUBLISHER_OK) {
			snapshot->repository_created = 1;
			publisher_repository_connections_free(
				&snapshot->repositories);
			status = px_workspace_repositories(workspace,
				&snapshot->repositories, error);
			if (status == PUBLISHER_OK)
				status = load_repository(controller, workspace,
					error);
		}
	}
	if (status == PUBLISHER_OK)
		status = reserve_captures(controller, count, error);
	const char *repository = publisher_workspace_repository(workspace);
	if (status == PUBLISHER_OK && !repository)
		status = px_fail(error, PUBLISHER_INVALID,
			"Create or connect a file repo before adding files");
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const gui_add_request *addition = request->additions + i;
		status = cancelled(controller, error);
		gui_add_result *row = snapshot->add_results + i;
		gui_capture capture = {};
		if (status == PUBLISHER_OK) {
			capture.source = px_strdup(addition->source);
			capture.name = px_strdup(inputs[i].name);
			capture.version = (char *)malloc(
				PUBLISHER_FINGERPRINT_TEXT_CAPACITY);
			if (!capture.source || !capture.name ||
				!capture.version)
				status = memory(error);
		}
		publisher_version *version = nullptr;
		if (status == PUBLISHER_OK) {
			row->attempted = 1;
			publisher_header_recipe none = {PUBLISHER_HEADER_NONE,
				0, 0};
			const publisher_header_recipe *header =
				addition->header_policy == GUI_HEADER_NEVER
				? &none : nullptr;
			status = publisher_capture_version(repository,
				inputs[i].path, inputs[i].name,
				header, addition->compression, progress,
				controller, &version, error);
		}
		if (status == PUBLISHER_OK) {
			strcpy(capture.version,
				publisher_version_info(version)->version);
			row->state = GUI_ADD_SUCCEEDED;
			size_t index = 0;
			while (index < controller->capture_count) {
				const gui_capture *old = controller->captures +
					index;
				if (!strcmp(old->name, capture.name) &&
					!strcmp(old->version, capture.version))
					break;
				++index;
			}
			row->capture_index = index;
			if (index == controller->capture_count) {
				controller->captures[index] = capture;
				++controller->capture_count;
			} else {
				gui_capture *old = controller->captures + index;
				free(old->source);
				old->source = capture.source;
				capture.source = nullptr;
				capture_clear(&capture);
			}
			++snapshot->added_count;
		} else {
			capture_clear(&capture);
			px_error_context(error, "Add", addition->source);
			row->state = GUI_ADD_FAILED;
			row->status = status;
			row->error = *error;
		}
		publisher_version_free(&version);
	}
	if (inputs)
		for (size_t i = 0; i < count; ++i) {
			free(inputs[i].path);
			free(inputs[i].name);
		}
	free(inputs);
	free(sorted);
	return status;
}

static int selection_compare(const void *left, const void *right)
{
	const gui_selection_result *a =
		*(const gui_selection_result *const *)left;
	const gui_selection_result *b =
		*(const gui_selection_result *const *)right;
	return strcmp(a->name, b->name);
}

static void selection_failure(gui_selection_result *row,
	publisher_status status, publisher_error *error)
{
	px_error_context(error, "Draft edit", row->name);
	row->state = GUI_ITEM_FAILED;
	row->status = status;
	row->error = *error;
}

static publisher_status selection_preflight(
	const gui_selection_request *input, gui_selection_result *row,
	int remove, publisher_error *error)
{
	char *name = nullptr;
	publisher_status status = px_normalize_owned(input->name, &name,
		error);
	if (status == PUBLISHER_OK) {
		free(row->name);
		row->name = name;
	}
	if (status != PUBLISHER_OK || remove)
		return status;
	publisher_fingerprint_info fingerprint = {};
	status = publisher_fingerprint_decode(input->version, &fingerprint,
		error);
	if (status == PUBLISHER_OK)
		status = publisher_fingerprint_validate_name(row->name,
			&fingerprint, error);
	if (status == PUBLISHER_OK && input->kind != PUBLISHER_AUTO &&
		input->kind != PUBLISHER_ASSET &&
		input->kind != PUBLISHER_LOOSE)
		status = px_fail(error, PUBLISHER_INVALID,
			"Invalid selected file kind");
	if (status == PUBLISHER_OK && input->archive &&
		input->kind == PUBLISHER_LOOSE)
		status = px_fail(error, PUBLISHER_INVALID,
			"Loose files cannot have an archive destination");
	char *archive = nullptr;
	if (status == PUBLISHER_OK && input->archive) {
		status = px_normalize_owned(input->archive, &archive, error);
		if (status == PUBLISHER_OK && !px_archive_name(archive))
			status = px_fail(error, PUBLISHER_INVALID,
				"Archive destination must end in .hogg");
	}
	free(archive);
	return status;
}

static publisher_status selection_batch(gui_controller *controller,
	publisher_workspace *workspace, publisher_error *error)
{
	const gui_request *request = &controller->request;
	gui_snapshot *snapshot = controller->completion;
	size_t count = request->selection_count;
	int remove = request->command == GUI_REMOVE_BATCH;
	snapshot->requested_count = count;
	if (!count || count > SIZE_MAX / sizeof(gui_selection_result) ||
		count > SIZE_MAX / sizeof(gui_selection_result *))
		return px_fail(error, PUBLISHER_INVALID,
			"Choose exact draft references to edit");
	snapshot->selection_results = (gui_selection_result *)calloc(count,
		sizeof(*snapshot->selection_results));
	gui_selection_result **sorted = (gui_selection_result **)calloc(count,
		sizeof(*sorted));
	publisher_status status = snapshot->selection_results && sorted
		? PUBLISHER_OK : memory(error);
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const gui_selection_request *input = request->selections + i;
		gui_selection_result *row = snapshot->selection_results +
			snapshot->selection_result_count++;
		row->name = px_strdup(input->name ? input->name : "");
		row->version = !remove && input->version
			? px_strdup(input->version) : nullptr;
		if (!row->name || (!remove && input->version && !row->version))
			status = memory(error);
		sorted[i] = row;
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		status = cancelled(controller, error);
		if (status != PUBLISHER_OK)
			break;
		gui_selection_result *row = snapshot->selection_results + i;
		status = selection_preflight(request->selections + i, row,
			remove, error);
		if (status != PUBLISHER_OK)
			selection_failure(row, status, error);
	}
	if (status == PUBLISHER_OK)
		qsort(sorted, count, sizeof(*sorted), selection_compare);
	for (size_t i = 1; status == PUBLISHER_OK && i < count; ++i) {
		if (strcmp(sorted[i - 1]->name, sorted[i]->name))
			continue;
		status = px_fail(error, PUBLISHER_INVALID,
			"Batch references derive the same canonical name");
		selection_failure(sorted[i - 1], status, error);
		selection_failure(sorted[i], status, error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		status = cancelled(controller, error);
		if (status != PUBLISHER_OK)
			break;
		const gui_selection_request *input = request->selections + i;
		gui_selection_result *row = snapshot->selection_results + i;
		row->attempted = 1;
		if (remove) {
			status = publisher_workspace_remove(workspace,
				row->name, error);
		} else {
			publisher_select_options options = {};
			options.kind = input->kind;
			options.archive = input->archive;
			status = publisher_workspace_select(workspace,
				row->name, input->version, &options, progress,
				controller, error);
		}
		if (status == PUBLISHER_OK) {
			row->state = GUI_ITEM_SUCCEEDED;
			++snapshot->selection_succeeded_count;
		} else {
			selection_failure(row, status, error);
		}
	}
	free(sorted);
	return status;
}

static publisher_status request_files(const gui_request *request,
	publisher_selection **out, publisher_error *error)
{
	*out = nullptr;
	size_t count = request->selection_count;
	if (count > SIZE_MAX / sizeof(**out))
		return memory(error);
	if (!count)
		return PUBLISHER_OK;
	*out = (publisher_selection *)calloc(count, sizeof(**out));
	if (!*out)
		return memory(error);
	for (size_t i = 0; i < count; ++i) {
		const gui_selection_request *item = request->selections + i;
		(*out)[i] = {item->name, item->version, item->kind,
			item->archive};
	}
	return PUBLISHER_OK;
}

static publisher_status destination_batch(gui_controller *controller,
	publisher_workspace *workspace, publisher_error *error)
{
	const gui_request *request = &controller->request;
	gui_snapshot *snapshot = controller->completion;
	size_t count = request->selection_count;
	snapshot->requested_count = count;
	if (!count || count > SIZE_MAX / sizeof(gui_selection_result))
		return px_fail(error, PUBLISHER_INVALID,
			"Choose files for the destination");
	publisher_selection *files = nullptr;
	publisher_status status = request_files(request, &files, error);
	if (status == PUBLISHER_OK) {
		snapshot->selection_results = (gui_selection_result *)calloc(
			count, sizeof(*snapshot->selection_results));
		if (!snapshot->selection_results)
			status = memory(error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		gui_selection_result *row = snapshot->selection_results +
			snapshot->selection_result_count++;
		row->name = files[i].name ? px_strdup(files[i].name) : nullptr;
		row->version = files[i].version
			? px_strdup(files[i].version) : nullptr;
		if ((files[i].name && !row->name) ||
			(files[i].version && !row->version))
			status = memory(error);
	}
	int attempted = status == PUBLISHER_OK;
	if (attempted)
		status = px_workspace_select_into(workspace, request->kind,
			request->archive, files, count, progress, controller,
			error);
	for (size_t i = 0; i < snapshot->selection_result_count; ++i) {
		gui_selection_result *row = snapshot->selection_results + i;
		row->attempted = attempted;
		row->state = status == PUBLISHER_OK
			? GUI_ITEM_SUCCEEDED : GUI_ITEM_FAILED;
		row->status = status;
		if (status != PUBLISHER_OK && error)
			row->error = *error;
	}
	if (status == PUBLISHER_OK)
		snapshot->selection_succeeded_count = count;
	free(files);
	return status;
}

static publisher_status workspace_version(gui_controller *controller,
	publisher_workspace *workspace, publisher_error *error)
{
	const gui_request *request = &controller->request;
	gui_snapshot *result = controller->completion;
	publisher_repository_connections *connections = nullptr;
	publisher_status status = px_workspace_repositories(workspace,
		&connections, error);
	size_t count = publisher_repository_connections_count(connections);
	const char **roots = nullptr;
	if (status == PUBLISHER_OK && count) {
		roots = (const char **)calloc(count, sizeof(*roots));
		if (!roots)
			status = memory(error);
	}
	const publisher_repository_connection *items =
		publisher_repository_connections_data(connections);
	for (size_t i = 0; roots && i < count; ++i)
		roots[i] = items[i].path;
	const char *name = px_reference_digest(request->name, request->version)
		? nullptr : request->name;
	if (status == PUBLISHER_OK)
		status = publisher_read_version(roots, count, name,
			request->version, progress, controller,
			&result->inspected_version, error);
	free(roots);
	publisher_repository_connections_free(&connections);
	return status;
}

static publisher_status pack_repository(gui_controller *controller,
	publisher_error *error)
{
	const gui_request *request = &controller->request;
	if (!controller->repository)
		return px_fail(error, PUBLISHER_INVALID,
			"Choose a file repository to maintain");
	if (request->pack_action == PX_PACK_SEAL ||
		request->pack_action == PX_PACK_CONSOLIDATE) {
		if (request->pack_apply && !request->review_token)
			return px_fail(error, PUBLISHER_INVALID,
				"Review repository changes before applying");
	} else if ((request->pack_action != PX_PACK_RETIRE &&
		request->pack_action != PX_PACK_RESTORE) ||
		!request->pack_apply || !request->version) {
		return px_fail(error, PUBLISHER_INVALID,
			"Choose an exact version to retire or restore");
	}
	px_pack_request pack = {};
	pack.action = request->pack_action;
	pack.apply = request->pack_apply;
	pack.version = request->version;
	pack.expected_revision = request->review_token;
	return px_pack_run(controller->repository, &pack,
		&controller->completion->pack_result, progress, controller,
		error);
}

static publisher_status inventory_view(const char *repository,
	publisher_repository_versions **versions, px_pack_view **view,
	publisher_error *error)
{
	publisher_status status = publisher_list_versions(repository, versions,
		error);
	if (status == PUBLISHER_OK)
		status = px_pack_inventory(repository, *versions, view, error);
	return status;
}

static publisher_status check_repository_pick(gui_controller *controller,
	publisher_error *error)
{
	const gui_request *request = &controller->request;
	if (!request->repository_pick)
		return PUBLISHER_OK;
	bool managed = false;
	publisher_status status = px_pack_managed(controller->repository,
		&managed, error);
	if (status != PUBLISHER_OK || !managed)
		return status;
	publisher_repository_versions *versions = nullptr;
	px_pack_view *view = nullptr;
	status = inventory_view(controller->repository, &versions, &view,
		error);
	for (size_t i = 0; status == PUBLISHER_OK &&
		i < request->selection_count; ++i) {
		const px_pack_entry *entry = px_pack_find(view,
			request->selections[i].version);
		if (!entry || entry->status != PX_PACK_AVAILABLE)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"A selected version is no longer available "
				"from the active file repository");
	}
	px_pack_view_free(&view);
	publisher_repository_versions_free(&versions);
	return status;
}

static publisher_status active_version(gui_controller *controller,
	publisher_error *error)
{
	const gui_request *request = &controller->request;
	gui_snapshot *result = controller->completion;
	const char *root = controller->repository;
	if (!root)
		return px_fail(error, PUBLISHER_INVALID,
			"Choose a repo before inspecting versions");
	bool managed = false;
	publisher_status status = px_pack_managed(root, &managed, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!managed)
		return publisher_read_version(&root, 1, request->name,
			request->version, progress, controller,
			&result->inspected_version, error);
	if (!request->name || !request->version)
		return px_fail(error, PUBLISHER_INVALID,
			"Choose an exact file version to inspect");
	status = px_pack_read_history(root, request->version,
		&result->inspected_version, progress, controller, error);
	const publisher_file_info *info =
		publisher_version_info(result->inspected_version);
	if (status == PUBLISHER_OK && strcmp(info->name, request->name)) {
		publisher_version_free(&result->inspected_version);
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"File name and stored version disagree");
	}
	return status;
}

static publisher_status execute(gui_controller *controller,
	publisher_workspace **workspace, publisher_error *error)
{
	const gui_request *request = &controller->request;
	gui_snapshot *result = controller->completion;
	int batch = request->command == GUI_SELECT_BATCH ||
		request->command == GUI_REMOVE_BATCH ||
		request->command == GUI_ADD ||
		request->command == GUI_REPOSITORY_CREATE;
	publisher_status status = batch ? PUBLISHER_OK
		: cancelled(controller, error);
	if (status != PUBLISHER_OK)
		return status;
	if (request->command == GUI_SOURCE)
		return choose_source(controller, error);
	if (gui_workspace_command(request->command))
		return setup_workspace(controller, workspace, error);
	status = open_current(controller, workspace, error);
	if (status != PUBLISHER_OK)
		return status;
	publisher_workspace *current = *workspace;
	if (request->repository && !same_path(request->repository,
		publisher_workspace_repository(current)))
		return px_fail(error, PUBLISHER_CONFLICT,
			"The active file repository changed; review the target "
			"and retry");
	status = check_repository_pick(controller, error);
	if (status != PUBLISHER_OK)
		return status;
	switch (request->command) {
	case GUI_PACK_REPOSITORY:
		return pack_repository(controller, error);
	case GUI_ARCHIVE_ADD:
		return px_workspace_archive_add(current, request->archive,
			error);
	case GUI_ARCHIVE_REMOVE: {
		publisher_selection *files = nullptr;
		status = request_files(request, &files, error);
		result->requested_count = request->selection_count;
		if (status == PUBLISHER_OK)
			status = px_workspace_archive_remove(current,
				request->archive, files,
				request->selection_count,
				error);
		free(files);
		return status;
	}
	case GUI_SELECT_DESTINATION:
		return destination_batch(controller, current, error);
	case GUI_REPOSITORY_CREATE:
		return add_files(controller, current, error, 1);
	case GUI_REPOSITORY_ADD: {
		char *path = nullptr;
		status = gui_files_separate(controller->source, request->path,
			&path, error);
		if (status == PUBLISHER_OK)
			status = publisher_workspace_repository_add(current,
				request->name, path, error);
		free(path);
		if (status == PUBLISHER_OK)
			status = refresh_repositories(controller, current,
				error);
		return status;
	}
	case GUI_REPOSITORY_USE:
		status = publisher_workspace_repository_use(current,
			request->name, error);
		if (status == PUBLISHER_OK)
			status = refresh_repositories(controller, current,
				error);
		return status;
	case GUI_REPOSITORY_REMOVE:
		status = publisher_workspace_repository_remove(current,
			request->name, error);
		if (status == PUBLISHER_OK)
			status = refresh_repositories(controller, current,
				error);
		return status;
	case GUI_REPOSITORY_RENAME:
		status = publisher_workspace_repository_rename(current,
			request->name, request->version, error);
		if (status == PUBLISHER_OK)
			status = refresh_repositories(controller, current,
				error);
		return status;
	case GUI_SELECT_BATCH:
	case GUI_REMOVE_BATCH:
		return selection_batch(controller, current, error);
	case GUI_ADD:
		return add_files(controller, current, error);
	case GUI_SELECT: {
		publisher_select_options options = {};
		options.kind = request->kind;
		options.archive = request->archive;
		return publisher_workspace_select(current, request->name,
			request->version, &options, progress, controller,
			error);
	}
	case GUI_REMOVE:
		return publisher_workspace_remove(current, request->name,
			error);
	case GUI_LAUNCH:
		return publisher_workspace_entrypoint(current, request->name,
			request->items, request->count, error);
	case GUI_REVIEW:
		return px_workspace_review(current, progress, controller,
			&result->reviewed, &result->review_changes,
			result->review_token, error);
	case GUI_PUBLISH:
		return px_workspace_publish(current, request->name,
			request->review_token, progress, controller,
			&result->inspected, &result->verified_local_count,
			&result->verified_external_count,
			&result->publication_completed, error);
	case GUI_PREVIEW:
		return publisher_workspace_preview(current, request->name,
			progress, controller, &result->changes, error);
	case GUI_COMMIT:
		return publisher_workspace_commit(current, request->name,
			progress, controller, &result->inspected, error);
	case GUI_VERIFY:
		return publisher_workspace_verify(current, request->release,
			progress, controller, error);
	case GUI_RELEASE: {
		char *repository = px_join(controller->workspace, "releases");
		status = repository ? publisher_read_release(repository,
			request->name, progress, controller, &result->inspected,
			error) : memory(error);
		free(repository);
		return status;
	}
	case GUI_NEW_DRAFT:
		return px_workspace_create_draft(current, request->base_file,
			request->include_latest, progress, controller, error);
	case GUI_EDIT_RELEASE:
		return publisher_workspace_edit(current, request->name,
			request->discard_changes, progress, controller, error);
	case GUI_VERSION: {
		result->inspected_name = request->name
			? px_strdup(request->name) : nullptr;
		result->inspected_version_id = request->version
			? px_strdup(request->version) : nullptr;
		if ((request->name && !result->inspected_name) ||
			(request->version && !result->inspected_version_id))
			return memory(error);
		if (request->version_scope == GUI_VERSION_WORKSPACE)
			return workspace_version(controller, current, error);
		return active_version(controller, error);
	}
	case GUI_CHANNEL_SET:
		return publisher_workspace_channel_set(current, request->name,
			request->release, error);
	case GUI_CHANNEL_DISPLAY:
		return publisher_workspace_channel_display_set(current,
			request->name, request->release,
			request->channel_display, progress, controller, error);
	case GUI_CHANNEL_REMOVE:
		return publisher_workspace_channel_remove(current,
			request->name, error);
	case GUI_REFRESH:
		return PUBLISHER_OK;
	default:
		return px_fail(error, PUBLISHER_INVALID, "Invalid GUI command");
	}
}

static publisher_status snapshot_session(gui_controller *controller,
	publisher_error *error)
{
	gui_snapshot *snapshot = controller->completion;
	const char *paths[] = {controller->source, controller->workspace,
		controller->repository};
	char **targets[] = {&snapshot->source, &snapshot->workspace,
		&snapshot->repository};
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK && i < 3; ++i) {
		*targets[i] = paths[i] ? px_strdup(paths[i]) : nullptr;
		if (paths[i] && !*targets[i])
			status = memory(error);
	}
	if (status == PUBLISHER_OK && controller->capture_count) {
		snapshot->captures = (gui_capture *)calloc(
			controller->capture_count, sizeof(*snapshot->captures));
		if (!snapshot->captures)
			status = memory(error);
	}
	for (size_t i = 0; status == PUBLISHER_OK &&
		i < controller->capture_count; ++i) {
		const gui_capture *input = controller->captures + i;
		gui_capture *out = snapshot->captures +
			snapshot->capture_count++;
		out->source = px_strdup(input->source);
		out->name = px_strdup(input->name);
		out->version = px_strdup(input->version);
		if (!out->source || !out->name || !out->version)
			status = memory(error);
	}
	return status;
}

static publisher_status snapshot_workspace(gui_controller *controller,
	publisher_workspace *workspace, publisher_error *error)
{
	gui_snapshot *snapshot = controller->completion;
	if (!workspace)
		return PUBLISHER_OK;
	publisher_status status = px_workspace_layout(workspace,
		&snapshot->selections, &snapshot->archives, error);
	int present = 0;
	if (status == PUBLISHER_OK)
		status = px_workspace_has_draft(workspace, &present, error);
	if (status == PUBLISHER_OK)
		snapshot->has_draft = present;
	if (status == PUBLISHER_OK)
		status = publisher_workspace_editing(workspace,
			snapshot->editing_release, error);
	if (status == PUBLISHER_OK && !snapshot->changes)
		status = publisher_workspace_status(workspace, nullptr, nullptr,
			&snapshot->changes, error);
	if (status == PUBLISHER_OK)
		status = publisher_workspace_releases(workspace,
			&snapshot->releases, error);
	if (status == PUBLISHER_OK)
		status = publisher_workspace_channels(workspace,
			&snapshot->channels, error);
	if (status == PUBLISHER_OK)
		status = publisher_workspace_launch_settings(workspace,
			&snapshot->launch, error);
	if (status == PUBLISHER_OK)
		status = px_workspace_draft_empty(workspace,
			&snapshot->draft_empty, error);
	return status;
}

static int compare_draft_digest(const void *key, const void *entry)
{
	const gui_draft_name *item = (const gui_draft_name *)entry;
	return strncmp((const char *)key, item->digest, 64);
}

static int compare_draft_names(const void *left, const void *right)
{
	return compare_draft_digest(((const gui_draft_name *)left)->digest,
		right);
}

static gui_draft_name *find_draft_name(const gui_snapshot *snapshot,
	const char *digest)
{
	return snapshot->draft_name_count ? (gui_draft_name *)bsearch(digest,
		snapshot->draft_names, snapshot->draft_name_count,
		sizeof(*snapshot->draft_names), compare_draft_digest) : nullptr;
}

const char *gui_draft_display_name(const gui_snapshot *snapshot,
	const char *name, const char *version)
{
	if (!px_reference_digest(name, version))
		return name;
	const gui_draft_name *item = find_draft_name(snapshot, name);
	return item && item->name ? item->name : version;
}

static void index_draft_names(gui_snapshot *snapshot)
{
	const publisher_selection *files =
		publisher_selections_data(snapshot->selections);
	size_t file_count = publisher_selections_count(snapshot->selections);
	const publisher_change *changes =
		publisher_changes_data(snapshot->changes);
	size_t change_count = publisher_changes_count(snapshot->changes);
	if (!file_count && !change_count)
		return;
	gui_draft_name *items = (gui_draft_name *)calloc(file_count +
		change_count, sizeof(*items));
	if (!items)
		return;
	size_t count = 0;
	for (size_t i = 0; i < file_count; ++i)
		if (px_reference_digest(files[i].name, files[i].version))
			items[count++].digest = files[i].name;
	for (size_t i = 0; i < change_count; ++i) {
		const publisher_change *change = changes + i;
		const char *version = change->after_version
			? change->after_version : change->before_version;
		if (px_reference_digest(change->name, version))
			items[count++].digest = change->name;
	}
	if (!count) {
		free(items);
		return;
	}
	qsort(items, count, sizeof(*items), compare_draft_names);
	size_t unique = 1;
	for (size_t i = 1; i < count; ++i)
		if (strcmp(items[unique - 1].digest, items[i].digest))
			items[unique++] = items[i];
	snapshot->draft_names = items;
	snapshot->draft_name_count = unique;
}

static void resolve_draft_names(publisher_workspace *workspace,
	gui_snapshot *snapshot)
{
	index_draft_names(snapshot);
	size_t missing = snapshot->draft_name_count;
	if (!missing)
		return;
	publisher_repository_connections *connections = nullptr;
	if (px_workspace_repositories(workspace, &connections, nullptr) !=
		PUBLISHER_OK)
		return;
	const publisher_repository_connection *repos =
		publisher_repository_connections_data(connections);
	for (size_t i = 0; missing &&
		i < publisher_repository_connections_count(connections); ++i) {
		publisher_repository_versions *loaded = nullptr;
		const publisher_repository_versions *inventory =
			snapshot->inventory;
		if (!same_path(repos[i].path, snapshot->repository)) {
			if (publisher_list_versions(repos[i].path, &loaded,
				nullptr) != PUBLISHER_OK)
				continue;
			inventory = loaded;
		}
		const publisher_repository_version *versions =
			publisher_repository_versions_data(inventory);
		size_t count = publisher_repository_versions_count(inventory);
		/* The catalog validates each name against its fingerprint. */
		for (size_t j = 0; j < count && missing; ++j) {
			gui_draft_name *item =
				find_draft_name(snapshot, versions[j].version);
			if (item && !item->name) {
				item->name = px_strdup(versions[j].name);
				if (item->name)
					--missing;
			}
		}
		publisher_repository_versions_free(&loaded);
	}
	publisher_repository_connections_free(&connections);
}

static int worker(void *state)
{
	cli_enable_logging();
	gui_controller *controller = (gui_controller *)state;
	gui_snapshot *snapshot = controller->completion;
	publisher_workspace *workspace = nullptr;
	snapshot->status = execute(controller, &workspace, &snapshot->error);
	gui_command command = snapshot->command;
	if (snapshot->status == PUBLISHER_OK && controller->preferences_file &&
		controller->workspace && (gui_workspace_command(command) ||
		command == GUI_SOURCE)) {
		gui_session session = {
			controller->workspace, controller->source};
		gui_session_save(controller->preferences_file, &session,
			&snapshot->preference_error);
	}
	int edited = snapshot->selection_succeeded_count != 0;
	if (snapshot->status == PUBLISHER_OK &&
		(gui_workspace_command(command) ||
		command == GUI_SELECT || command == GUI_REMOVE ||
		command == GUI_LAUNCH || command == GUI_COMMIT ||
		command == GUI_PUBLISH ||
		command == GUI_ARCHIVE_ADD || command == GUI_ARCHIVE_REMOVE ||
		command == GUI_SELECT_DESTINATION ||
		command == GUI_NEW_DRAFT || command == GUI_EDIT_RELEASE))
		edited = 1;
	if (edited)
		++controller->draft_revision;
	snapshot->draft_revision = controller->draft_revision;
	publisher_error refresh_error = {};
	publisher_status status = PUBLISHER_OK;
	if (!workspace && controller->workspace)
		status = open_current(controller, &workspace, &refresh_error);
	publisher_error session_error = {};
	publisher_status session_status = snapshot_session(controller,
		&session_error);
	if (status == PUBLISHER_OK && session_status != PUBLISHER_OK) {
		status = session_status;
		refresh_error = session_error;
	}
	if (status == PUBLISHER_OK)
		status = snapshot_workspace(controller, workspace,
			&refresh_error);
	if (status != PUBLISHER_OK) {
		snapshot->refresh_error = refresh_error;
		if (snapshot->command == GUI_REFRESH &&
			snapshot->status == PUBLISHER_OK) {
			snapshot->status = status;
			snapshot->error = refresh_error;
		}
	}
	if (controller->repository &&
		inventory_view(controller->repository, &snapshot->inventory,
			&snapshot->pack_view, &snapshot->inventory_error) ==
			PUBLISHER_OK) {
		const px_pack_view *view = snapshot->pack_view;
		for (size_t i = 0; i < view->count; ++i)
			if (view->entries[i].status == PX_PACK_PENDING)
				++snapshot->pending_pack_count;
	}
	if (workspace) {
		resolve_draft_names(workspace, snapshot);
		px_workspace_default_base(workspace,
			PUBLISHER_GUI_DEFAULT_BASE_RELEASE,
			&snapshot->default_base,
			&snapshot->default_base_error);
	}
	publisher_workspace_close(&workspace);
	SDL_LockMutex(controller->mutex);
	controller->running = 0;
	SDL_UnlockMutex(controller->mutex);
	return 0;
}

publisher_status gui_controller_create(gui_controller **out,
	publisher_error *error, const char *preferences_file)
{
	px_clear(error);
	if (out)
		*out = nullptr;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	gui_controller *controller =
		(gui_controller *)calloc(1, sizeof(*controller));
	if (!controller)
		return memory(error);
	controller->preferences_file = preferences_file
		? px_strdup(preferences_file) : nullptr;
	if (preferences_file && !controller->preferences_file) {
		free(controller);
		return memory(error);
	}
	controller->mutex = SDL_CreateMutex();
	if (!controller->mutex) {
		free(controller->preferences_file);
		free(controller);
		return px_fail(error, PUBLISHER_IO,
			"Cannot create GUI worker synchronization");
	}
	*out = controller;
	return PUBLISHER_OK;
}

publisher_status gui_controller_submit(gui_controller *controller,
	const gui_request *request, publisher_error *error)
{
	px_clear(error);
	if (!controller)
		return px_fail(error, PUBLISHER_INVALID,
			"GUI controller is required");
	SDL_LockMutex(controller->mutex);
	if (controller->running || controller->completion) {
		SDL_UnlockMutex(controller->mutex);
		return px_fail(error, PUBLISHER_BUSY,
			"A GUI operation or completion is already pending");
	}
	SDL_UnlockMutex(controller->mutex);
	if (controller->thread) {
		SDL_WaitThread(controller->thread, nullptr);
		controller->thread = nullptr;
	}
	publisher_status status = request_copy(request, &controller->request,
		error);
	if (status != PUBLISHER_OK)
		return status;
	gui_snapshot *snapshot = (gui_snapshot *)calloc(1, sizeof(*snapshot));
	if (!snapshot) {
		request_free(&controller->request);
		return memory(error);
	}
	snapshot->command = request->command;
	snapshot->version_scope = request->version_scope;
	snapshot->has_draft = -1;
	SDL_SetAtomicInt(&controller->cancelled, 0);
	SDL_LockMutex(controller->mutex);
	controller->completion = snapshot;
	controller->running = 1;
	memset(&controller->progress, 0, sizeof(controller->progress));
	SDL_UnlockMutex(controller->mutex);
	controller->thread = SDL_CreateThread(worker, "Publisher", controller);
	if (!controller->thread) {
		SDL_LockMutex(controller->mutex);
		controller->completion = nullptr;
		controller->running = 0;
		SDL_UnlockMutex(controller->mutex);
		gui_snapshot_free(&snapshot);
		request_free(&controller->request);
		return px_fail(error, PUBLISHER_IO, "Cannot start GUI worker");
	}
	return PUBLISHER_OK;
}

int gui_controller_poll(gui_controller *controller, gui_snapshot **out)
{
	if (out)
		*out = nullptr;
	if (!controller || !out)
		return 0;
	SDL_LockMutex(controller->mutex);
	if (!controller->running && controller->completion) {
		*out = controller->completion;
		controller->completion = nullptr;
	}
	SDL_UnlockMutex(controller->mutex);
	if (*out)
		request_free(&controller->request);
	return *out != nullptr;
}

int gui_controller_busy(gui_controller *controller)
{
	if (!controller)
		return 0;
	SDL_LockMutex(controller->mutex);
	int running = controller->running;
	SDL_UnlockMutex(controller->mutex);
	return running;
}

void gui_controller_progress(gui_controller *controller, gui_progress *out)
{
	if (!out)
		return;
	memset(out, 0, sizeof(*out));
	if (!controller)
		return;
	SDL_LockMutex(controller->mutex);
	*out = controller->progress;
	SDL_UnlockMutex(controller->mutex);
}

void gui_controller_cancel(gui_controller *controller)
{
	if (controller)
		SDL_SetAtomicInt(&controller->cancelled, 1);
}

void gui_controller_free(gui_controller **out)
{
	if (!out || !*out)
		return;
	gui_controller *controller = *out;
	gui_controller_cancel(controller);
	if (controller->thread)
		SDL_WaitThread(controller->thread, nullptr);
	gui_snapshot_free(&controller->completion);
	request_free(&controller->request);
	captures_clear(controller);
	free(controller->source);
	free(controller->workspace);
	free(controller->repository);
	free(controller->preferences_file);
	SDL_DestroyMutex(controller->mutex);
	free(controller);
	*out = nullptr;
}
