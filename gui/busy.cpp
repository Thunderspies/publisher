#include "app.h"

#include <string.h>

int gui_operation_cancellable(gui_command command)
{
	switch (command) {
	case GUI_ADD:
	case GUI_PACK_REPOSITORY:
	case GUI_REPOSITORY_CREATE:
	case GUI_SELECT:
	case GUI_SELECT_BATCH:
	case GUI_SELECT_DESTINATION:
	case GUI_REMOVE_BATCH:
	case GUI_PREVIEW:
	case GUI_REVIEW:
	case GUI_PUBLISH:
	case GUI_VERIFY:
	case GUI_RELEASE:
	case GUI_VERSION:
	case GUI_NEW_DRAFT:
	case GUI_EDIT_RELEASE:
		return 1;
	default:
		return 0;
	}
}

static const char *processing_action(gui_command command)
{
	switch (command) {
	case GUI_SOURCE:
		return "Updating source directory";
	case GUI_CREATE:
		return "Creating workspace";
	case GUI_OPEN:
		return "Opening workspace";
	case GUI_WORKSPACE_SELECT:
		return "Preparing workspace";
	case GUI_PACK_REPOSITORY:
		return "Maintaining file repository";
	case GUI_ADD:
		return "Adding files";
	case GUI_SELECT:
	case GUI_SELECT_BATCH:
	case GUI_SELECT_DESTINATION:
		return "Updating draft selections";
	case GUI_REMOVE:
	case GUI_REMOVE_BATCH:
		return "Removing draft references";
	case GUI_LAUNCH:
		return "Saving launch settings";
	case GUI_PREVIEW:
		return "Preparing release preview";
	case GUI_COMMIT:
		return "Creating release";
	case GUI_VERIFY:
		return "Verifying content";
	case GUI_RELEASE:
		return "Inspecting release";
	case GUI_VERSION:
		return "Reading file version details";
	case GUI_NEW_DRAFT:
		return "Starting new draft";
	case GUI_EDIT_RELEASE:
		return "Opening published release for editing";
	case GUI_CHANNEL_SET:
		return "Updating";
	case GUI_CHANNEL_DISPLAY:
		return "Saving channel display";
	case GUI_CHANNEL_REMOVE:
		return "Removing channel";
	case GUI_REFRESH:
		return "Refreshing workspace";
	case GUI_REPOSITORY_ADD:
		return "Connecting file repository";
	case GUI_REPOSITORY_USE:
		return "Selecting file repository";
	case GUI_REPOSITORY_REMOVE:
		return "Removing repository connection";
	case GUI_REPOSITORY_RENAME:
		return "Renaming repository connection";
	case GUI_REPOSITORY_CREATE:
		return "Creating file repository";
	case GUI_REVIEW:
		return "Loading release review";
	case GUI_PUBLISH:
		return "Verifying and publishing release";
	case GUI_ARCHIVE_ADD:
		return "Adding HOGG destination";
	case GUI_ARCHIVE_REMOVE:
		return "Removing HOGG destination";
	}
	return "Processing";
}

static void processing_path(gui_app *app, const char *path)
{
	struct nk_context *ctx = &app->render.context;
	nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
	char *display = publisher_gui_display_text(&app->render, path);
	nk_label_wrap(ctx, display ? display : "");
	SDL_free(display);
}

struct nk_rect gui_processing_bounds(gui_app *app,
	const gui_progress *progress)
{
	int viewport_width = 0;
	int viewport_height = 0;
	if (!SDL_GetRenderOutputSize(app->render.renderer, &viewport_width,
		&viewport_height))
		return nk_rect(0, 0, 0, 0);
	float scale = app->render.scale;
	float width = 520 * scale;
	float height = row_height(app) * 4 + 48 * scale;
	if (*progress->path)
		height += row_height(app) * 2 + 4 * scale;
	if (progress->total)
		height += row_height(app) * 2 + 4 * scale;
	if (app->close_requested)
		height += row_height(app) + 4 * scale;
	if (width > viewport_width - 24 * scale)
		width = viewport_width - 24 * scale;
	if (height > viewport_height - 24 * scale)
		height = viewport_height - 24 * scale;
	return nk_rect((viewport_width - width) / 2,
		(viewport_height - height) / 2, width, height);
}

void draw_processing(gui_app *app)
{
	if (!app->busy || gui_background_read(app))
		return;
	struct nk_context *ctx = &app->render.context;
	gui_progress progress = {};
	gui_controller_progress(app->controller, &progress);
	struct nk_rect body = gui_processing_bounds(app, &progress);
	if (body.w <= 0 || body.h <= 0)
		return;
	float scale = app->render.scale;
	int cancellable = gui_operation_cancellable(app->submitted.command);
	if (app->submitted.command == GUI_PUBLISH &&
		!strcmp(progress.phase, "publish"))
		cancellable = 0;
	nk_window_set_bounds(ctx, "Processing", body);
	nk_window_set_focus(ctx, "Processing");
	if (nk_begin(ctx, "Processing", body,
		    NK_WINDOW_BORDER | NK_WINDOW_TITLE |
			    NK_WINDOW_NO_SCROLLBAR)) {
		int previous_dialog = app->in_dialog;
		app->in_dialog = 1;
		nk_layout_row_begin(ctx, NK_STATIC, row_height(app) * 1.5f, 2);
		nk_layout_row_push(ctx, row_height(app) * 1.5f);
		struct nk_rect spinner;
		nk_widget(&spinner, ctx);
		publisher_gui_draw_throbber(&app->render, spinner,
			SDL_GetTicks());
		nk_layout_row_push(ctx,
			body.w - row_height(app) * 1.5f - 24 * scale);
		nk_label_wrap(ctx, processing_action(app->submitted.command));
		nk_layout_row_end(ctx);
		rows(app, 1);
		nk_label(ctx, app->cancel_requested ? "Cancelling" :
			cancellable ? "Working" : "Please wait", NK_TEXT_LEFT);
		if (app->close_requested) {
			rows(app, 1);
			nk_label(ctx, "Finishing before closing", NK_TEXT_LEFT);
		}
		if (*progress.path)
			processing_path(app, progress.path);
		if (progress.total) {
			double ratio = (double)progress.completed /
				(double)progress.total;
			nk_size value =
				(nk_size)((ratio > 1 ? 1 : ratio) * 1000);
			rows(app, 1);
			nk_progress(ctx, &value, 1000, NK_FIXED);
			char count[100];
			SDL_snprintf(count, sizeof(count), "%llu / %llu",
				(unsigned long long)progress.completed,
				(unsigned long long)progress.total);
			rows(app, 1);
			nk_label(ctx, count, NK_TEXT_LEFT);
		}
		if (cancellable && !app->cancel_requested) {
			rows(app, 1);
			if (gui_button(app, "Cancel")) {
				app->cancel_requested = 1;
				gui_controller_cancel(app->controller);
			}
		}
		app->in_dialog = previous_dialog;
	}
	nk_end(ctx);
}
