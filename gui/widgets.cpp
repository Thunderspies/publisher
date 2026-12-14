#include "app.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

float row_height(struct gui_app *app)
{
	return 28.0f * app->render.scale;
}

void rows(struct gui_app *app, int count)
{
	nk_layout_row_dynamic(&app->render.context, row_height(app), count);
}

static struct nk_style_button toolbar_style(gui_app *app,
	gui_action_style role)
{
	struct nk_style_button style = app->render.context.style.button;
	style.rounding = 5 * app->render.scale;
	style.border = app->render.scale;
	style.padding = nk_vec2(10 * app->render.scale,
		4 * app->render.scale);
	if (role == GUI_ACTION_PRIMARY) {
		style.normal = nk_style_item_color(nk_rgb(43, 107, 166));
		style.hover = nk_style_item_color(nk_rgb(56, 126, 190));
		style.active = nk_style_item_color(nk_rgb(34, 88, 142));
		style.border_color = nk_rgb(83, 148, 205);
		style.text_normal = style.text_hover = style.text_active =
			nk_rgb(245, 249, 253);
	} else if (role == GUI_ACTION_QUIET) {
		style.normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
		style.hover = nk_style_item_color(nk_rgb(55, 65, 78));
		style.active = nk_style_item_color(nk_rgb(43, 53, 66));
		style.border_color = nk_rgba(0, 0, 0, 0);
	} else if (role == GUI_ACTION_DANGER) {
		style.normal = nk_style_item_color(nk_rgb(106, 47, 54));
		style.hover = nk_style_item_color(nk_rgb(137, 57, 67));
		style.active = nk_style_item_color(nk_rgb(89, 37, 45));
		style.border_color = nk_rgb(170, 81, 91);
		style.text_normal = style.text_hover = style.text_active =
			nk_rgb(255, 232, 235);
	}
	return style;
}

static const char *trigger_disabled_reason(gui_app *app);

float gui_toolbar_width(gui_app *app, const char *text)
{
	const struct nk_user_font *font = app->render.context.style.font;
	char *display = publisher_gui_display_text(&app->render, text);
	const char *value = display ? display : text;
	float width = font->width(font->userdata, font->height, value,
		(int)strlen(value));
	SDL_free(display);
	return ceilf(width) + 48 * app->render.scale;
}

void gui_toolbar_row(gui_app *app, const char *const *labels, int count,
	int right_from)
{
	struct nk_context *ctx = &app->render.context;
	int spacer = right_from >= 0 && right_from <= count
		? right_from : count;
	nk_layout_row_template_begin(ctx, row_height(app));
	for (int i = 0; i <= count; ++i) {
		if (i == spacer)
			nk_layout_row_template_push_dynamic(ctx);
		if (i < count)
			nk_layout_row_template_push_static(ctx,
				gui_toolbar_width(app, labels[i]));
	}
	nk_layout_row_template_end(ctx);
}

int gui_toolbar_button(gui_app *app, gui_icon icon, const char *text,
	gui_action_style role, int enabled, const char *disabled_reason)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	struct nk_style_button style = toolbar_style(app, role);
	const char *reason = gui_button_disabled_reason(app, enabled,
		disabled_reason);
	int disabled = ctx->current->widgets_disabled;
	int pressed = gui_button_styled(app, &style, "", enabled,
		disabled_reason);
	struct nk_color color = style.text_normal;
	if (ctx->last_widget_state & NK_WIDGET_STATE_ACTIVED)
		color = style.text_active;
	else if (ctx->last_widget_state & NK_WIDGET_STATE_HOVER)
		color = style.text_hover;
	float factor = reason && !disabled ? style.disabled_factor
		: style.color_factor_text;
	color.r = (nk_byte)(color.r * factor);
	color.g = (nk_byte)(color.g * factor);
	color.b = (nk_byte)(color.b * factor);
	float scale = app->render.scale;
	struct nk_rect symbol = nk_rect(bounds.x + 10 * scale,
		bounds.y + (bounds.h - 22 * scale) / 2,
		22 * scale, 22 * scale);
	gui_icon_draw(nk_window_get_canvas(ctx), icon, symbol, color, scale);
	char *display = publisher_gui_display_text(&app->render, text);
	const char *value = display ? display : text;
	struct nk_rect label = nk_rect(bounds.x + 38 * scale,
		bounds.y + (bounds.h - ctx->style.font->height) / 2,
		bounds.w - 48 * scale, ctx->style.font->height);
	if (label.w > 0)
		nk_draw_text(nk_window_get_canvas(ctx), label, value,
			(int)strlen(value), ctx->style.font,
			nk_rgba(0, 0, 0, 0), color);
	SDL_free(display);
	return pressed;
}

int gui_checkbox(gui_app *app, const char *text, int *value)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_window *window = ctx->current;
	struct nk_style_toggle saved = ctx->style.checkbox;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	bounds.x = (float)(int)bounds.x;
	bounds.y = (float)(int)bounds.y;
	bounds.w = (float)(int)bounds.w;
	bounds.h = (float)(int)bounds.h;
	int disabled = window->widgets_disabled;
	int blocked = disabled || app->busy ||
		(window->layout->flags & NK_WINDOW_ROM) ||
		(app->modal != MODAL_NONE && !app->in_dialog);
	if (blocked) {
		window->widgets_disabled = nk_true;
		if (!disabled)
			ctx->style.checkbox.color_factor =
				saved.disabled_factor;
	}
	float factor = ctx->style.checkbox.color_factor;
	struct nk_style_item transparent =
		nk_style_item_color(nk_rgba(0, 0, 0, 0));
	ctx->style.checkbox.cursor_normal = transparent;
	ctx->style.checkbox.cursor_hover = transparent;
	int candidate = *value;
	int changed = nk_checkbox_label(ctx, text, &candidate);
	ctx->style.checkbox = saved;
	window->widgets_disabled = disabled;
	if (!blocked)
		*value = candidate;
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	struct nk_rect clip = window->layout->clip;
	clip.x = (float)(int)clip.x;
	clip.y = (float)(int)clip.y;
	clip.w = (float)(int)clip.w;
	clip.h = (float)(int)clip.h;
	int visible = bounds.x < clip.x + clip.w &&
		bounds.x + bounds.w > clip.x && bounds.y < clip.y + clip.h &&
		bounds.y + bounds.h > clip.y;
	if (!visible)
		return changed && !blocked;
	float size = ctx->style.font->height;
	float height = size + saved.padding.y * 2;
	if (height < bounds.h)
		height = bounds.h;
	struct nk_rect selector = nk_rect(bounds.x,
		bounds.y + (height - size) / 2, size, size);
	struct nk_color color = saved.text_normal;
	if (ctx->last_widget_state & NK_WIDGET_STATE_ACTIVED)
		color = saved.text_active;
	else if (ctx->last_widget_state & NK_WIDGET_STATE_HOVER)
		color = saved.text_hover;
	color.r = (nk_byte)(color.r * factor);
	color.g = (nk_byte)(color.g * factor);
	color.b = (nk_byte)(color.b * factor);
	nk_stroke_rect(canvas, selector, 0, app->render.scale, color);
	if (*value)
		gui_icon_draw(canvas, GUI_ICON_CHECK, selector, color,
			app->render.scale);
	return changed && !blocked;
}

const char *gui_button_disabled_reason(gui_app *app, int enabled,
	const char *reason)
{
	struct nk_window *window = app->render.context.current;
	if (enabled && !window->widgets_disabled &&
		!(window->layout->flags & NK_WINDOW_ROM))
		return nullptr;
	if (app->busy)
		return "Wait for the current operation to finish.";
	if (app->dialog)
		return "Close the file chooser to use this action.";
	if (app->modal != MODAL_NONE && !app->in_dialog)
		return "Close the open dialog to use this action.";
	if (reason && *reason)
		return reason;
	return "This view is read-only.";
}

int gui_button_styled(gui_app *app, const struct nk_style_button *style,
	const char *text, int enabled, const char *disabled_reason)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_window *window = ctx->current;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	const char *reason = gui_button_disabled_reason(app, enabled,
		disabled_reason);
	int disabled = window->widgets_disabled;
	struct nk_style_button appearance = *style;
	if (reason) {
		window->widgets_disabled = nk_true;
		if (!disabled) {
			appearance.color_factor_background =
				appearance.disabled_factor;
			appearance.color_factor_text =
				appearance.disabled_factor;
		}
	}
	int pressed = nk_button_label_styled(ctx, &appearance, text);
	window->widgets_disabled = disabled;
	if (reason)
		gui_disabled_tooltip(app, bounds, reason);
	return pressed && !reason;
}

int gui_button(gui_app *app, const char *text, int enabled,
	const char *disabled_reason)
{
	return gui_button_styled(app, &app->render.context.style.button,
		text, enabled, disabled_reason);
}

int gui_primary_button(gui_app *app, const char *title, int enabled,
	const char *disabled_reason)
{
	struct nk_style_button style = toolbar_style(app, GUI_ACTION_PRIMARY);
	return gui_button_styled(app, &style, title, enabled && !app->busy,
		disabled_reason);
}

static const char *trigger_disabled_reason(gui_app *app)
{
	struct nk_window *window = app->render.context.current;
	/* An open menu or combo makes its parent panel read-only while the
	 * trigger still owns the popup and must keep drawing its contents.
	 */
	if (!window->widgets_disabled && window->popup.active &&
		(window->popup.type & NK_PANEL_SET_NONBLOCK))
		return nullptr;
	return gui_button_disabled_reason(app, 1, nullptr);
}

int gui_menu_begin_label(gui_app *app, const char *text, nk_flags alignment,
	struct nk_vec2 size)
{
	struct nk_context *ctx = &app->render.context;
	if (trigger_disabled_reason(app)) {
		struct nk_style_button style = ctx->style.menu_button;
		style.text_alignment = alignment;
		gui_button_styled(app, &style, text, 0);
		return 0;
	}
	return nk_menu_begin_label(ctx, text, alignment, size);
}

int gui_combo_begin_label(gui_app *app, const char *text, struct nk_vec2 size)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	const char *reason = trigger_disabled_reason(app);
	int open = nk_combo_begin_label(ctx, text, size);
	if (reason) {
		if (open) {
			nk_popup_close(ctx);
			gui_combo_end(app);
		}
		gui_disabled_tooltip(app, bounds, reason);
	}
	return open && !reason;
}

int gui_combo(gui_app *app, const char *const *items, int count, int selected,
	int item_height, struct nk_vec2 size)
{
	struct nk_context *ctx = &app->render.context;
	const struct nk_style_window *window = &ctx->style.window;
	float height = count * (item_height + window->spacing.y) +
		window->combo_padding.y + 2 * window->combo_border;
	size.y = fminf(size.y, height);
	if (count > 0 && gui_combo_begin_label(app, items[selected], size)) {
		nk_layout_row_dynamic(ctx, (float)item_height, 1);
		for (int i = 0; i < count; ++i)
			if (nk_combo_item_label(ctx, items[i], NK_TEXT_LEFT))
				selected = i;
		gui_combo_end(app);
	}
	return selected;
}

void label(struct gui_app *app, const char *text)
{
	char *display = publisher_gui_display_text(&app->render, text);
	nk_label(&app->render.context, display ? display : "Out of memory",
		NK_TEXT_LEFT);
	SDL_free(display);
}

void edit(
	struct gui_app *app, const char *placeholder, char *value, int capacity)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	int track = app->modal == MODAL_NONE || app->in_dialog;
	int index = track ? app->editor_count++ : -1;
	if (track && app->editor_target == index) {
		nk_edit_focus(ctx, NK_EDIT_AUTO_SELECT);
		app->editor_target = -1;
	}
	nk_flags state = nk_edit_string_zero_terminated(ctx,
		NK_EDIT_FIELD | NK_EDIT_CLIPBOARD, value, capacity,
		nk_filter_default);
	if (track && (state & NK_EDIT_ACTIVE)) {
		app->editor_active = 1;
		app->editor_cursor = index;
	}
	if (*value || (state & NK_EDIT_ACTIVE))
		return;
	const struct nk_style_edit *style = &ctx->style.edit;
	float padding = style->padding.x + style->border;
	bounds.x += padding;
	bounds.w -= padding * 2;
	bounds.y += (bounds.h - ctx->style.font->height) / 2;
	bounds.h = ctx->style.font->height;
	struct nk_color color = style->text_normal;
	color.a = (nk_byte)(color.a * 3 / 4);
	if (bounds.w > 0)
		nk_draw_text(nk_window_get_canvas(ctx), bounds, placeholder,
			(int)strlen(placeholder), ctx->style.font,
			nk_rgba(0, 0, 0, 0), color);
}

void help_icon(struct gui_app *app, const char *text)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	gui_button(app, "?");
	if (!gui_button_disabled_reason(app, 1, nullptr))
		gui_tooltip(app, bounds, text);
}

static void field_row(struct gui_app *app, const char *title, int browse_button)
{
	struct nk_context *ctx = &app->render.context;
	const struct nk_user_font *font = ctx->style.font;
	float width = font->width(font->userdata, font->height, title,
		(int)strlen(title)) + 2 * ctx->style.text.padding.x +
		4 * app->render.scale;
	nk_layout_row_template_begin(ctx, row_height(app));
	nk_layout_row_template_push_static(ctx,
		fmaxf(row_height(app) * 6, ceilf(width)));
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_static(ctx, row_height(app));
	if (browse_button)
		nk_layout_row_template_push_static(ctx, row_height(app));
	nk_layout_row_template_end(ctx);
	label(app, title);
}

void escaped_preview(struct gui_app *app, const char *value)
{
	char *display = publisher_gui_display_text(&app->render, value);
	if (display && strcmp(value, display)) {
		rows(app, 2);
		nk_label(&app->render.context, "Path preview", NK_TEXT_LEFT);
		nk_label(&app->render.context, display, NK_TEXT_LEFT);
	}
	SDL_free(display);
}

void field(struct gui_app *app, const char *placeholder, const char *help,
	char *value, int capacity)
{
	field_row(app, placeholder, 0);
	edit(app, "", value, capacity);
	help_icon(app, help);
	escaped_preview(app, value);
}

static void dialog_free(struct path_dialog *dialog)
{
	for (size_t i = 0; i < dialog->count; ++i)
		SDL_free(dialog->paths[i]);
	SDL_free(dialog->paths);
	SDL_free(dialog->source);
	SDL_free(dialog->workspace);
	SDL_free(dialog->repository);
	SDL_DestroyMutex(dialog->mutex);
	SDL_free(dialog);
}

static void SDLCALL dialog_result(
	void *state, const char *const *paths, int filter)
{
	(void)filter;
	struct path_dialog *dialog = (struct path_dialog *)state;
	SDL_LockMutex(dialog->mutex);
	if (dialog->abandoned) {
		SDL_UnlockMutex(dialog->mutex);
		dialog_free(dialog);
		return;
	}
	dialog->failed = !paths;
	if (!paths)
		SDL_strlcpy(dialog->error, SDL_GetError(),
			sizeof(dialog->error));
	size_t count = 0;
	while (paths && paths[count])
		count++;
	if (count) {
		dialog->paths = (char **)SDL_calloc(count, sizeof(char *));
		if (!dialog->paths)
			dialog->failed = 1;
	}
	for (size_t i = 0; !dialog->failed && i < count; ++i) {
		dialog->paths[i] = SDL_strdup(paths[i]);
		if (dialog->paths[i])
			dialog->count++;
		else
			dialog->failed = 1;
	}
	if (dialog->failed && !*dialog->error)
		SDL_strlcpy(dialog->error, "Cannot read the chosen paths",
			sizeof(dialog->error));
	dialog->done = 1;
	SDL_UnlockMutex(dialog->mutex);
}

static int same_path(const char *a, const char *b)
{
	return (!a && !b) || (a && b && !strcmp(a, b));
}

static int dialog_matches(gui_app *app, path_dialog *dialog)
{
	const gui_snapshot *snapshot = app->snapshot;
	return app->modal == dialog->modal &&
		same_path(dialog->source, snapshot ? snapshot->source : NULL) &&
		same_path(dialog->workspace,
			snapshot ? snapshot->workspace : NULL) &&
		same_path(dialog->repository,
			snapshot ? snapshot->repository : NULL);
}

static void browse(struct gui_app *app, int target)
{
	if (app->dialog || app->busy)
		return;
	if (target == PATH_ADD_FILES &&
		(!app->snapshot || !app->snapshot->source))
		return;
	struct path_dialog *dialog =
		(struct path_dialog *)SDL_calloc(1, sizeof(*dialog));
	if (dialog)
		dialog->mutex = SDL_CreateMutex();
	if (!dialog || !dialog->mutex) {
		SDL_free(dialog);
		app->error = 1;
		SDL_strlcpy(app->message,
			"Cannot open the file chooser",
			sizeof(app->message));
		return;
	}
	dialog->target = target;
	dialog->modal = app->modal;
	const gui_snapshot *snapshot = app->snapshot;
	if (snapshot) {
		dialog->source = snapshot->source ?
			SDL_strdup(snapshot->source) : NULL;
		dialog->workspace = snapshot->workspace ?
			SDL_strdup(snapshot->workspace) : NULL;
		dialog->repository = snapshot->repository ?
			SDL_strdup(snapshot->repository) : NULL;
		if ((snapshot->source && !dialog->source) ||
			(snapshot->workspace && !dialog->workspace) ||
			(snapshot->repository && !dialog->repository)) {
			dialog_free(dialog);
			app->error = 1;
			SDL_strlcpy(app->message,
				"Cannot open the file chooser",
				sizeof(app->message));
			return;
		}
	}
	const char *initial = target == PATH_SOURCE ? app->source :
		target == PATH_WORKSPACE ? app->workspace :
		target == PATH_REPOSITORY ? app->repository :
		target == PATH_CONNECTION ? app->connection_path :
		snapshot->source;
	char *folder = NULL;
	if (target == PATH_ADD_FILES) {
		size_t size = strlen(initial);
		folder = (char *)SDL_malloc(size + 2);
		if (!folder) {
			dialog_free(dialog);
			app->error = 1;
			SDL_strlcpy(app->message,
				"Cannot open the file chooser",
				sizeof(app->message));
			return;
		}
		SDL_snprintf(folder, size + 2, "%s/", initial);
		initial = folder;
	}
	app->dialog = dialog;
	/* Native callbacks may outlive the renderer during shutdown. */
	if (target == PATH_ADD_FILES)
		SDL_ShowOpenFileDialog(dialog_result, dialog,
			NULL, NULL, 0, *initial ? initial : NULL, true);
	else
		SDL_ShowOpenFolderDialog(dialog_result, dialog,
			NULL, *initial ? initial : NULL, false);
	SDL_free(folder);
}

void browse_files(gui_app *app)
{
	browse(app, PATH_ADD_FILES);
}

static void review_chosen_files(gui_app *app, path_dialog *dialog)
{
	gui_additions chosen = {};
	publisher_error error = {};
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK && i < dialog->count; ++i) {
		char *relative = NULL;
		status = gui_files_relative(dialog->source, dialog->paths[i],
			&relative, &error);
		if (status == PUBLISHER_OK) {
			status = gui_additions_add(&chosen, relative,
				PUBLISHER_COMPRESSION_AUTO);
			if (status != PUBLISHER_OK) {
				error.status = status;
				SDL_strlcpy(error.message,
					"Cannot store selected files",
					sizeof(error.message));
			}
		}
		free(relative);
	}
	if (status == PUBLISHER_OK) {
		if (app->modal == MODAL_NEW_REPOSITORY) {
			for (size_t i = 0; i < chosen.count; ++i) {
				const gui_add_request *item = chosen.items + i;
				status = gui_additions_add(&app->pending_files,
					item->source,
					item->compression,
					item->header_policy, item->name);
				if (status != PUBLISHER_OK)
					break;
			}
			gui_additions_clear(&chosen);
			if (status != PUBLISHER_OK) {
				error.status = status;
				SDL_strlcpy(error.message,
					"Cannot store selected files",
					sizeof(error.message));
				message_error(app, &error);
			}
		} else {
			gui_additions_clear(&app->pending_files);
			app->pending_files = chosen;
			open_modal(app, MODAL_BASKET);
		}
	} else {
		gui_additions_clear(&chosen);
		message_error(app, &error);
	}
}

void poll_dialog(struct gui_app *app)
{
	struct path_dialog *dialog = app->dialog;
	if (!dialog)
		return;
	SDL_LockMutex(dialog->mutex);
	int done = dialog->done;
	SDL_UnlockMutex(dialog->mutex);
	if (!done)
		return;
	if (!dialog_matches(app, dialog)) {
		app->dialog = NULL;
		dialog_free(dialog);
		return;
	}
	if (dialog->failed) {
		app->error = 1;
		SDL_snprintf(app->message, sizeof(app->message),
			"File chooser failed: %s", dialog->error);
	} else if (dialog->count && dialog->target == PATH_ADD_FILES) {
		review_chosen_files(app, dialog);
	} else if (dialog->count) {
		char *target = dialog->target == PATH_SOURCE ? app->source :
			dialog->target == PATH_WORKSPACE ? app->workspace :
			dialog->target == PATH_REPOSITORY ? app->repository :
			app->connection_path;
		if (strlen(dialog->paths[0]) >= GUI_PATH_CAPACITY) {
			app->error = 1;
			SDL_strlcpy(app->message, "Chosen path is too long",
				sizeof(app->message));
		} else {
			SDL_strlcpy(target, dialog->paths[0],
				GUI_PATH_CAPACITY);
		}
	}
	app->dialog = NULL;
	dialog_free(dialog);
}

void path_field(struct gui_app *app, const char *placeholder, const char *help,
	char *value, int target)
{
	field_row(app, placeholder, 1);
	edit(app, "", value, GUI_PATH_CAPACITY);
	help_icon(app, help);
	const char *tooltip = target == PATH_SOURCE ?
		"Browse for source directory" : target == PATH_WORKSPACE ?
		"Browse for workspace" :
		"Browse for file repository";
	if (gui_icon_button(app, GUI_ICON_FOLDER, tooltip, !app->dialog))
		browse(app, target);
	escaped_preview(app, value);
}

void release_copy_field(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	const gui_snapshot *snapshot = app->snapshot;
	const publisher_strings *releases = snapshot ? snapshot->releases : NULL;
	size_t count = publisher_strings_count(releases);
	float width = 180 * app->render.scale;
	rows(app, 1);
	label(app, "Release to copy (optional)");
	nk_layout_row_template_begin(ctx, row_height(app));
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_static(ctx, width);
	nk_layout_row_template_end(ctx);
	edit(app, "File path or URL", app->base_file, sizeof(app->base_file));
	if (gui_combo_begin_label(app, "Workspace releases",
		nk_vec2(width, 180 * app->render.scale))) {
		const char *const *names = publisher_strings_data(releases);
		const char *chosen = NULL;
		rows(app, 1);
		if (!count)
			label(app, "No workspace releases");
		for (size_t i = 0; i < count; ++i)
			if (nk_combo_item_label(ctx, names[i], NK_TEXT_LEFT))
				chosen = names[i];
		gui_combo_end(app);
		if (chosen) {
			char *path = NULL;
			int length = SDL_asprintf(&path,
				"%s/releases/snapshots/%s.json",
				snapshot->workspace, chosen);
			if (length >= 0 &&
				(size_t)length < sizeof(app->base_file))
				SDL_strlcpy(app->base_file, path,
					sizeof(app->base_file));
			else {
				app->error = 1;
				SDL_strlcpy(app->message, length < 0
					? "Cannot store the release path"
					: "The release path is too long",
					sizeof(app->message));
			}
			SDL_free(path);
		}
	}
	escaped_preview(app, app->base_file);
}

static void launch_text_free(gui_app *app)
{
	if (app->launch_text_ready)
		nk_textedit_free(&app->launch_text);
	memset(&app->launch_text, 0, sizeof(app->launch_text));
	free(app->launch_text_value);
	app->launch_text_value = NULL;
	app->launch_text_ready = app->launch_text_active = 0;
	app->launch_parse_valid = app->launch_exact = 0;
	app->launch_arguments_changed = 0;
	app->launch_parse_error = app->launch_editor_error = {};
	app->launch_parse_offset = 0;
}

void launch_choices_clear(gui_app *app)
{
	free(app->launch_choices);
	app->launch_choices = NULL;
	if (app->scrollbar_drag == &app->launch_choice_scroll.y)
		app->scrollbar_drag = NULL;
}

void arguments_clear(struct gui_app *app)
{
	gui_arguments_free(&app->arguments, &app->argument_count);
	launch_text_free(app);
	launch_choices_clear(app);
	app->exact_argument_first = app->exact_argument_visible = 0;
	app->launch_search[0] = 0;
}

static int launch_error(publisher_error *error, const char *message)
{
	error->status = PUBLISHER_MEMORY;
	SDL_strlcpy(error->message, message, sizeof(error->message));
	return 0;
}

static int mutable_arguments(const char *const *items, size_t count,
	char ***out, publisher_error *error)
{
	*out = NULL;
	if (count > SIZE_MAX / sizeof(char *))
		return launch_error(error, "Too many launch arguments");
	char **next = count ? (char **)calloc(count, sizeof(*next)) : NULL;
	if (count && !next)
		return launch_error(error, "Cannot allocate launch arguments");
	for (size_t i = 0; i < count; ++i) {
		size_t size = strlen(items[i]) + 1;
		if (size < GUI_PATH_CAPACITY)
			size = GUI_PATH_CAPACITY;
		next[i] = (char *)calloc(size, 1);
		if (!next[i]) {
			gui_arguments_free(&next, &count);
			return launch_error(error,
				"Cannot copy launch arguments");
		}
		memcpy(next[i], items[i], strlen(items[i]) + 1);
	}
	*out = next;
	return 1;
}

struct launch_text_snapshot {
	struct nk_text_edit edit;
	char *value;
	int ready;
};

static void launch_snapshot_free(launch_text_snapshot *snapshot)
{
	if (snapshot->ready)
		nk_textedit_free(&snapshot->edit);
	free(snapshot->value);
	memset(snapshot, 0, sizeof(*snapshot));
}

static int launch_snapshot_prepare(const char *const *items, size_t count,
	launch_text_snapshot *out, publisher_error *error)
{
	memset(out, 0, sizeof(*out));
	if (gui_arguments_format(items, count, &out->value, error) !=
		PUBLISHER_OK)
		return 0;
	size_t length = strlen(out->value);
	if (length > INT_MAX) {
		launch_snapshot_free(out);
		return launch_error(error,
			"Launch arguments are too large to edit");
	}
	nk_textedit_init_default(&out->edit);
	out->ready = 1;
	if (length)
		nk_str_append_text_char(&out->edit.string, out->value,
			(int)length);
	if ((size_t)nk_str_len_char(&out->edit.string) != length) {
		launch_snapshot_free(out);
		return launch_error(error,
			"Cannot allocate the argument editor");
	}
	return 1;
}

static void launch_snapshot_commit(gui_app *app,
	launch_text_snapshot *snapshot)
{
	launch_text_free(app);
	app->launch_text = snapshot->edit;
	app->launch_text_value = snapshot->value;
	app->launch_text_ready = app->launch_parse_valid = 1;
	app->launch_exact = gui_arguments_exact(
		(const char *const *)app->arguments, app->argument_count);
	memset(snapshot, 0, sizeof(*snapshot));
}

static int launch_sync_arguments(gui_app *app)
{
	launch_text_snapshot next = {};
	publisher_error error = {};
	if (!launch_snapshot_prepare((const char *const *)app->arguments,
		app->argument_count, &next, &error)) {
		app->launch_editor_error = error;
		app->launch_parse_valid = 0;
		return 0;
	}
	launch_snapshot_commit(app, &next);
	return 1;
}

int argument_add(struct gui_app *app, const char *value)
{
	if (app->argument_count >= 4096) {
		app->error = 1;
		SDL_strlcpy(app->message, "At most 4,096 launch arguments",
			sizeof(app->message));
		return 0;
	}
	char *copy = (char *)calloc(GUI_PATH_CAPACITY, 1);
	if (copy)
		SDL_strlcpy(copy, value, GUI_PATH_CAPACITY);
	char **next = (char **)realloc(
		app->arguments, (app->argument_count + 1) * sizeof(*next));
	if (!copy || !next) {
		free(copy);
		if (next)
			app->arguments = next;
		app->error = 1;
		SDL_strlcpy(app->message, "Cannot allocate a launch argument",
			sizeof(app->message));
		return 0;
	}
	app->arguments = next;
	app->arguments[app->argument_count++] = copy;
	app->launch_arguments_changed = 1;
	return 1;
}

int launch_load(struct gui_app *app)
{
	if (app->snapshot->workspace && !app->snapshot->launch) {
		app->launch_complete = 0;
		return 0;
	}
	const publisher_launch_info *info =
		publisher_launch_settings_info(app->snapshot->launch);
	size_t count = info ? info->run_argument_count : 0;
	const char *const *items = info ? info->run_arguments : NULL;
	char **next = NULL;
	launch_text_snapshot text = {};
	publisher_error error = {};
	if (!mutable_arguments(items, count, &next, &error) ||
		!launch_snapshot_prepare(items, count, &text, &error)) {
		gui_arguments_free(&next, &count);
		launch_snapshot_free(&text);
		app->launch_complete = 0;
		app->launch_editor_error = error;
		return 0;
	}
	gui_arguments_free(&app->arguments, &app->argument_count);
	app->arguments = next;
	app->argument_count = count;
	launch_snapshot_commit(app, &text);
	SDL_strlcpy(app->launch_name, info && info->entrypoint
		? info->entrypoint : "", sizeof(app->launch_name));
	app->launch_search[0] = 0;
	app->launch_dirty = 0;
	app->launch_complete = 1;
	return 1;
}

static void argument_focus_clear(gui_app *app)
{
	nk_edit_unfocus(&app->render.context);
	app->editor_target = -1;
	app->editor_cursor = -1;
	app->editor_active = 0;
}

static int argument_cell(gui_app *app, int i, float field_width)
{
	struct nk_context *ctx = &app->render.context;
	nk_layout_row_push(ctx, field_width);
	char before[GUI_PATH_CAPACITY];
	SDL_strlcpy(before, app->arguments[i], sizeof(before));
	int disable = app->busy &&
		!ctx->current->widgets_disabled;
	if (disable)
		nk_widget_disable_begin(ctx);
	edit(app, "Argument (empty allowed)", app->arguments[i],
		GUI_PATH_CAPACITY);
	if (disable)
		nk_widget_disable_end(ctx);
	if (strcmp(before, app->arguments[i])) {
		app->launch_dirty = 1;
		app->launch_arguments_changed = 1;
	}
	nk_layout_row_push(ctx, row_height(app));
	help_icon(app,
		"One literal argument. Spaces, quotes and "
		"empty rows are preserved exactly; no shell "
		"parsing.");
	nk_layout_row_push(ctx, row_height(app));
	if (gui_icon_button(app, GUI_ICON_ARROW_UP,
		    "Move argument up", !app->busy && i > 0,
		    "This is already the first argument.") &&
		i) {
		char *value = app->arguments[i - 1];
		app->arguments[i - 1] = app->arguments[i];
		app->arguments[i] = value;
		app->launch_dirty = 1;
		app->launch_arguments_changed = 1;
		argument_focus_clear(app);
	}
	int has_next = (size_t)i + 1 < app->argument_count;
	nk_layout_row_push(ctx, row_height(app));
	if (gui_icon_button(app, GUI_ICON_ARROW_DOWN,
		    "Move argument down",
		    !app->busy && has_next,
		    "This is already the last argument.") &&
		(size_t)i + 1 < app->argument_count) {
		char *value = app->arguments[i + 1];
		app->arguments[i + 1] = app->arguments[i];
		app->arguments[i] = value;
		app->launch_dirty = 1;
		app->launch_arguments_changed = 1;
		argument_focus_clear(app);
	}
	nk_layout_row_push(ctx, row_height(app));
	if (gui_icon_button(app, GUI_ICON_MINUS,
		    "Remove argument", !app->busy)) {
		argument_focus_clear(app);
		free(app->arguments[i]);
		memmove(app->arguments + i,
			app->arguments + i + 1,
			(app->argument_count - (size_t)i - 1) *
				sizeof(*app->arguments));
		app->argument_count--;
		app->launch_dirty = 1;
		app->launch_arguments_changed = 1;
		return 1;
	}
	return 0;
}

static void argument_rows(gui_app *app, float height, const char *identity)
{
	struct nk_context *ctx = &app->render.context;
	nk_layout_row_dynamic(ctx, height, 1);
	struct nk_list_view list = {};
	if (nk_list_view_begin(ctx, &list, identity,
		NK_WINDOW_BORDER, (int)row_height(app),
		(int)app->argument_count)) {
		size_t first = (size_t)list.begin;
		if (first > app->argument_count)
			first = app->argument_count;
		size_t visible = (size_t)list.end;
		if (visible > app->argument_count)
			visible = app->argument_count;
		visible -= first;
		/* Native edit identities follow visible emission order. Blur
		 * before scrolling or reflow can map an edit to another value.
		 */
		if (first != app->exact_argument_first ||
			visible != app->exact_argument_visible) {
			argument_focus_clear(app);
			app->exact_argument_first = first;
			app->exact_argument_visible = visible;
		}
		float field_width = nk_window_get_content_region_size(ctx).x -
			ctx->style.window.spacing.x * 4 - row_height(app) * 4;
		for (int i = list.begin; i < list.end; ++i) {
			nk_layout_row_begin(ctx, NK_STATIC, row_height(app), 5);
			int removed = argument_cell(app, i, field_width);
			nk_layout_row_end(ctx);
			if (removed)
				break;
		}
		gui_list_view_end(app, &list);
	}
}

static void save_launch(gui_app *app)
{
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = app->launch_name;
	request.items = (const char *const *)app->arguments;
	request.count = app->argument_count;
	submit(app, &request);
}

static size_t run_text_chunk(gui_app *app, const char *text, float width)
{
	const struct nk_user_font *font = app->render.context.style.font;
	size_t count = 0;
	float measured = 0;
	while (*text) {
		size_t bytes = 1;
		while (((unsigned char)text[bytes] & 0xc0) == 0x80)
			bytes++;
		measured += font->width(font->userdata, font->height, text,
			(int)bytes);
		if (count && measured > width)
			break;
		count += bytes;
		text += bytes;
	}
	return count;
}

struct gui_launch_choice {
	const char *name;
	float height;
	/* The leading entries also index the filtered rows by height. */
	size_t match;
	float end;
};

static int run_choices_prepare(gui_app *app, float width, float unit)
{
	int rebuild = !app->launch_choices ||
		app->launch_choice_width != width ||
		app->launch_choice_unit != unit;
	if (rebuild) {
		launch_choices_clear(app);
		const publisher_selections *selections = app->snapshot->selections;
		const publisher_selection *items =
			publisher_selections_data(selections);
		size_t count = publisher_selections_count(selections);
		size_t loose = 1;
		for (size_t i = 0; i < count; ++i)
			loose += items[i].kind == PUBLISHER_LOOSE;
		auto *choices = (gui_launch_choice *)calloc(loose,
			sizeof(gui_launch_choice));
		if (!choices)
			return 0;
		app->launch_choices = choices;
		app->launch_choice_count = loose;
		app->launch_choice_width = width;
		app->launch_choice_unit = unit;
		choices[0].name = "";
		for (size_t i = 0, j = 1; i < count; ++i)
			if (items[i].kind == PUBLISHER_LOOSE)
				choices[j++].name = items[i].name;
	}
	if (!rebuild && !strcmp(app->launch_choice_filter, app->launch_search))
		return 1;

	SDL_strlcpy(app->launch_choice_filter, app->launch_search,
		sizeof(app->launch_choice_filter));
	app->launch_choice_scroll = {};
	if (app->scrollbar_drag == &app->launch_choice_scroll.y)
		app->scrollbar_drag = NULL;
	float end = 0;
	size_t matches = 0;
	gui_launch_choice *choices = app->launch_choices;
	for (size_t i = 0; i < app->launch_choice_count; ++i) {
		if (i && !gui_filter_matches(choices[i].name, app->launch_search))
			continue;
		if (!choices[i].height) {
			const char *name = i ? choices[i].name : "No executable";
			char *display = publisher_gui_display_text(&app->render,
				name);
			const char *text = display ? display : name;
			for (size_t at = 0; text[at]; choices[i].height += unit)
				at += run_text_chunk(app, text + at, width);
			SDL_free(display);
		}
		end += choices[i].height;
		choices[matches].match = i;
		choices[matches++].end = end;
	}
	app->launch_match_count = matches;
	return 1;
}

static int run_option(gui_app *app, const char *name, int selected, float width)
{
	struct nk_context *ctx = &app->render.context;
	char *display = publisher_gui_display_text(&app->render, name);
	const char *text = display ? display : name;
	float unit = row_height(app) + ctx->style.window.spacing.y;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	int chosen = nk_selectable_label(ctx, " ", NK_TEXT_LEFT, &selected);
	bounds.x += ctx->style.selectable.padding.x;
	bounds.w = width;
	bounds.y += (row_height(app) - ctx->style.font->height) / 2;
	bounds.h = ctx->style.font->height;
	for (size_t at = 0; text[at]; bounds.y += unit) {
		size_t count = run_text_chunk(app, text + at, width);
		nk_draw_text(nk_window_get_canvas(ctx), bounds, text + at,
			(int)count, ctx->style.font, nk_rgba(0, 0, 0, 0),
			ctx->style.selectable.text_normal);
		at += count;
	}
	SDL_free(display);
	return chosen;
}

static const char *run_choices(gui_app *app, float height)
{
	struct nk_context *ctx = &app->render.context;
	float spacing = ctx->style.window.spacing.y;
	nk_layout_row_dynamic(ctx, height, 1);
	if (!nk_group_scrolled_begin(ctx, &app->launch_choice_scroll,
		"launch-choices", NK_WINDOW_NO_SCROLLBAR))
		return NULL;

	const char *chosen = NULL;
	struct nk_rect clip = nk_window_get_canvas(ctx)->clip;
	struct nk_rect track = clip;
	track.w = 16 * app->render.scale;
	track.x += clip.w - track.w;
	float width = clip.w - track.w - ctx->style.window.spacing.x;
	float text_width = width - ctx->style.selectable.padding.x * 2;
	if (run_choices_prepare(app, text_width, row_height(app) + spacing)) {
		const gui_launch_choice *choices = app->launch_choices;
		size_t count = app->launch_match_count;
		float content = choices[count - 1].end - spacing;
		nk_layout_space_begin(ctx, NK_STATIC, content, INT_MAX);
		nk_layout_space_push(ctx, nk_rect(0, 0, width, 0));
		float origin = nk_widget_bounds(ctx).y +
			app->launch_choice_scroll.y - clip.y;
		int handled = gui_scrollbar(app, &app->launch_choice_scroll.y,
			track, clip, clip, content + origin, 1, 1);
		float top = app->launch_choice_scroll.y - origin;
		size_t first = 0, last = count;
		/* Find the first row that intersects the viewport. */
		while (first < last) {
			size_t mid = first + (last - first) / 2;
			if (choices[mid].end <= top)
				first = mid + 1;
			else
				last = mid;
		}
		float y = first ? choices[first - 1].end : 0;
		for (size_t i = first; i < count && y < top + clip.h; ++i) {
			const char *name = choices[choices[i].match].name;
			float end = choices[i].end;
			nk_layout_space_push(ctx,
				nk_rect(0, y, width, end - y - spacing));
			if (run_option(app, *name ? name : "No executable",
				!strcmp(name, app->launch_name), text_width) &&
				!handled)
				chosen = name;
			y = end;
		}
		nk_layout_space_end(ctx);
	} else {
		rows(app, 1);
		label(app, "Executable list unavailable.");
	}
	nk_group_scrolled_end(ctx);
	return chosen;
}

static void run_filter(gui_app *app, int opening)
{
	struct nk_context *ctx = &app->render.context;
	const struct nk_user_font *font = ctx->style.font;
	static const char title[] = "Filter by name";
	float width = font->width(font->userdata, font->height, title,
		sizeof(title) - 1);
	nk_layout_row_template_begin(ctx, row_height(app));
	nk_layout_row_template_push_static(ctx,
		ceilf(width) + ctx->style.text.padding.x * 2);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_end(ctx);
	struct nk_rect bounds = nk_widget_bounds(ctx);
	label(app, title);

	struct nk_mouse_button *left =
		&ctx->input.mouse.buttons[NK_BUTTON_LEFT];
	unsigned int clicks = left->clicked;
	if (opening)
		app->launch_search[0] = 0;
	if (opening || nk_input_is_mouse_click_down_in_rect(&ctx->input,
		NK_BUTTON_LEFT, bounds, nk_true)) {
		/* Keep the opening or label click outside the edit. */
		left->clicked = 0;
		nk_edit_focus(ctx, NK_EDIT_ALWAYS_INSERT_MODE);
	}
	edit(app, "", app->launch_search, sizeof(app->launch_search));
	left->clicked = clicks;
}

static void run_executable(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	const char *name = *app->launch_name ? app->launch_name
		: "No executable";
	char *display = publisher_gui_display_text(&app->render, name);
	int width = 0, height = 0;
	SDL_GetRenderOutputSize(app->render.renderer, &width, &height);
	float margin = 8 * app->render.scale;
	float popup_height = height - bounds.y - bounds.h - margin;
	if (popup_height > 240 * app->render.scale)
		popup_height = 240 * app->render.scale;
	float popup_width = bounds.w;
	if (popup_width > width - bounds.x - margin)
		popup_width = width - bounds.x - margin;
	const struct nk_style_window *window = &ctx->style.window;
	float spacing = window->spacing.y;
	float chrome = window->combo_padding.y + window->combo_border * 2 +
		window->scrollbar_size.y;
	float list_height = popup_height - chrome - row_height(app) - spacing;
	float minimum_height = row_height(app) + window->group_padding.y +
		window->scrollbar_size.y;
	int fits = popup_width > 0 && list_height >= minimum_height;
	int available = !app->busy && app->launch_complete && fits;
	int was_open = ctx->current->popup.win && ctx->current->popup.active &&
		ctx->current->popup.type == NK_PANEL_COMBO;
	int open = available && gui_combo_begin_label(app,
		display ? display : name, nk_vec2(popup_width, popup_height));
	const char *chosen = NULL;
	if (!available) {
		struct nk_style_button style = ctx->style.button;
		style.normal = ctx->style.combo.normal;
		style.hover = ctx->style.combo.hover;
		style.active = ctx->style.combo.active;
		style.text_alignment = NK_TEXT_LEFT;
		gui_button_styled(app, &style, display ? display : name, 0,
			!app->launch_complete
			? "Reload the complete launch settings before choosing "
			  "an executable."
			: "Enlarge the window to choose an executable.");
	} else if (open) {
		run_filter(app, !was_open);
		chosen = run_choices(app, list_height);
		if (chosen) {
			nk_combo_close(ctx);
			app->launch_choice_scroll = {};
		}
		gui_combo_end(app);
	}
	if ((!open || chosen) &&
		app->scrollbar_drag == &app->launch_choice_scroll.y)
		app->scrollbar_drag = NULL;
	if (available) {
		const char *action = "Choose a loose file from this draft "
			"to run. Type a name to filter the list. "
			"Saving does not execute it.";
		const struct nk_user_font *font = ctx->style.font;
		float text_width = font->width(font->userdata, font->height,
			display ? display : name,
			(int)strlen(display ? display : name));
		char *tooltip = NULL;
		if (text_width > bounds.w - row_height(app))
			SDL_asprintf(&tooltip, "%s\n%s", action,
				display ? display : name);
		gui_tooltip(app, bounds, tooltip ? tooltip : action);
		SDL_free(tooltip);
	}
	SDL_free(display);
	if (chosen && (strcmp(chosen, app->launch_name) ||
		(!*chosen && (app->argument_count || (app->launch_text_ready &&
		 nk_str_len_char(&app->launch_text.string)))))) {
		if (!*chosen) {
			launch_text_snapshot empty = {};
			publisher_error error = {};
			if (!launch_snapshot_prepare(NULL, 0, &empty, &error)) {
				app->launch_editor_error = error;
				return;
			}
			argument_focus_clear(app);
			gui_arguments_free(&app->arguments,
				&app->argument_count);
			launch_snapshot_commit(app, &empty);
		}
		SDL_strlcpy(app->launch_name, chosen, sizeof(app->launch_name));
		argument_focus_clear(app);
		app->launch_dirty = 1;
	}
}

static void launch_parse_text(gui_app *app)
{
	int length = nk_str_len_char(&app->launch_text.string);
	const char *value = nk_str_get_const(&app->launch_text.string);
	if (app->launch_text_value &&
		strlen(app->launch_text_value) == (size_t)length &&
		(!length || !memcmp(app->launch_text_value, value, length)))
		return;
	app->launch_dirty = 1;
	char *copy = (char *)malloc((size_t)length + 1);
	if (!copy) {
		app->launch_parse_valid = 0;
		launch_error(&app->launch_parse_error,
			"Cannot retain the pending arguments");
		return;
	}
	if (length)
		memcpy(copy, value, length);
	copy[length] = 0;
	char **parsed = NULL, **mutable_items = NULL;
	size_t count = 0, offset = 0;
	publisher_error error = {};
	int valid = gui_arguments_parse(copy, &parsed, &count, &offset,
		&error) == PUBLISHER_OK;
	if (valid)
		valid = mutable_arguments((const char *const *)parsed, count,
			&mutable_items, &error);
	size_t parsed_count = count;
	gui_arguments_free(&parsed, &parsed_count);
	free(app->launch_text_value);
	app->launch_text_value = copy;
	app->launch_parse_valid = valid;
	app->launch_parse_error = error;
	app->launch_parse_offset = offset;
	app->launch_editor_error = {};
	if (!valid)
		return;
	gui_arguments_free(&app->arguments, &app->argument_count);
	app->arguments = mutable_items;
	app->argument_count = count;
	app->launch_exact = gui_arguments_exact(
		(const char *const *)app->arguments, count);
	app->launch_arguments_changed = 0;
}

static void launch_argument_field(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	if (app->launch_exact) {
		app->launch_text_active = 0;
		app->focus_launch = 0;
		struct nk_rect bounds = nk_widget_bounds(ctx);
		if (gui_button(app, "Exact arguments...", !app->busy,
			"Wait for the current operation to finish."))
			open_modal(app, MODAL_LAUNCH);
		gui_tooltip(app, bounds, "These arguments contain control "
			"characters. Edit their exact literal values here, "
			"then "
			"Apply in Run command.");
		return;
	}
	struct nk_rect bounds = nk_widget_bounds(ctx);
	int track = app->modal == MODAL_NONE || app->in_dialog;
	int index = track ? app->editor_count++ : -1;
	if (!app->busy && (app->focus_launch ||
		(track && app->editor_target == index))) {
		nk_edit_focus(ctx, NK_EDIT_AUTO_SELECT);
		app->editor_target = -1;
		app->focus_launch = 0;
	}
	nk_flags flags = NK_EDIT_FIELD | NK_EDIT_CLIPBOARD |
		NK_EDIT_ALWAYS_INSERT_MODE;
	if (app->busy)
		flags |= NK_EDIT_READ_ONLY;
	nk_flags state = nk_edit_buffer(ctx, flags, &app->launch_text,
		nk_filter_default);
	app->launch_text_active = track && (state & NK_EDIT_ACTIVE) != 0;
	if (track && app->launch_text_active) {
		app->editor_active = 1;
		app->editor_cursor = index;
	}
	launch_parse_text(app);
	gui_tooltip(app, bounds, "Separate arguments with spaces. Use double "
		"quotes for spaces and \"\" for an empty value. Windows "
		"quoting rules apply; shell and environment expansion are "
		"not performed.");
	if (!nk_str_len_char(&app->launch_text.string) &&
		!app->launch_text_active) {
		const struct nk_style_edit *style = &ctx->style.edit;
		float padding = style->padding.x + style->border;
		bounds.x += padding;
		bounds.w -= padding * 2;
		bounds.y += (bounds.h - ctx->style.font->height) / 2;
		bounds.h = ctx->style.font->height;
		if (bounds.w > 0)
			nk_draw_text(nk_window_get_canvas(ctx), bounds,
				"Arguments",
				9, ctx->style.font, nk_rgba(0, 0, 0, 0),
				style->text_normal);
	}
}

static void launch_preview(gui_app *app, float height)
{
	struct nk_context *ctx = &app->render.context;
	const char *title = "Arguments preview";
	const struct nk_user_font *font = ctx->style.font;
	float width = font->width(font->userdata, font->height, title,
		(int)strlen(title)) + 2 * ctx->style.text.padding.x +
		4 * app->render.scale;
	width = fmaxf(width, 130 * app->render.scale);
	nk_layout_row_begin(ctx, NK_STATIC, height, 2);
	nk_layout_row_push(ctx, width);
	label(app, title);
	nk_layout_row_push(ctx, nk_window_get_content_region_size(ctx).x -
		width - ctx->style.window.spacing.x);
	struct nk_list_view list = {};
	size_t count = app->launch_parse_valid
		? app->argument_count : 0;
	if (nk_list_view_begin(ctx, &list, "launch-preview-rows",
		NK_WINDOW_BORDER,
		(int)row_height(app), (int)(count ? count : 1))) {
		for (int i = list.begin; i < list.end; ++i) {
			rows(app, 1);
			if (!count) {
				label(app, app->launch_parse_valid
					? "No arguments"
					: "Fix the arguments "
					"to preview their values.");
				continue;
			}
			char *formatted = NULL, *line = NULL;
			const char *value = app->arguments[i];
			if (gui_arguments_format(&value, 1, &formatted,
				NULL) == PUBLISHER_OK)
				SDL_asprintf(&line, "[%d] %s", i + 1,
					formatted);
			struct nk_rect bounds = nk_widget_bounds(ctx);
			label(app, line ? line : "Preview unavailable");
			gui_tooltip(app, bounds, line);
			SDL_free(line);
			free(formatted);
		}
		gui_list_view_end(app, &list);
	}
	nk_layout_row_end(ctx);
}

static void launch_update_dirty(gui_app *app)
{
	const publisher_launch_info *saved = app->snapshot
		? publisher_launch_settings_info(app->snapshot->launch) : NULL;
	if (!saved)
		return;
	int same = app->launch_parse_valid && !app->launch_arguments_changed &&
		app->launch_editor_error.status == PUBLISHER_OK &&
		!strcmp(app->launch_name,
			saved->entrypoint ? saved->entrypoint : "") &&
		app->argument_count == saved->run_argument_count;
	for (size_t i = 0; same && i < app->argument_count; ++i)
		if (strcmp(app->arguments[i], saved->run_arguments[i]))
			same = 0;
	app->launch_dirty = !same;
}

float gui_run_command(gui_app *app, float max_height)
{
	struct nk_context *ctx = &app->render.context;
	float spacing = ctx->style.window.spacing.y;
	float unit = row_height(app) + spacing;
	float consumed = unit;
	if (!app->launch_text_ready || app->launch_arguments_changed)
		launch_sync_arguments(app);
	nk_layout_row_template_begin(ctx, row_height(app));
	nk_layout_row_template_push_static(ctx, 100 * app->render.scale);
	float width = nk_window_get_content_region_size(ctx).x -
		100 * app->render.scale - ctx->style.window.spacing.x * 2;
	nk_layout_row_template_push_static(ctx, width / 3);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_end(ctx);
	label(app, "Run command");
	run_executable(app);
	if (app->launch_text_ready)
		launch_argument_field(app);
	else
		label(app, "Arguments unavailable");
	launch_update_dirty(app);
	if (!app->launch_parse_valid && app->launch_parse_error.message[0]) {
		char message[650];
		SDL_snprintf(message, sizeof(message),
			"Arguments error at byte %llu: %s",
			(unsigned long long)app->launch_parse_offset,
			app->launch_parse_error.message);
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, message);
		consumed += row_height(app) * 2 + spacing;
	}
	if (app->launch_editor_error.message[0]) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->launch_editor_error.message);
		consumed += row_height(app) * 2 + spacing;
	}
	if (app->launch_dirty) {
		int complete = app->launch_complete && app->snapshot &&
			app->snapshot->launch;
		int selected = !*app->launch_name && !app->argument_count;
		const publisher_selection *items = publisher_selections_data(
			app->snapshot->selections);
		for (size_t i = 0; *app->launch_name &&
			i < publisher_selections_count(
				app->snapshot->selections); ++i)
			if (items[i].kind == PUBLISHER_LOOSE &&
				!strcmp(items[i].name, app->launch_name))
				selected = 1;
		const char *reason = !complete
			? "Reload the complete launch settings before applying."
			: app->launch_arguments_changed ||
			  app->launch_editor_error.status != PUBLISHER_OK
			? "Finish synchronizing the argument editor "
			  "before applying."
			: !app->launch_parse_valid
			? "Fix the arguments before applying."
			: !*app->launch_name && app->argument_count
			? "Choose an executable or clear the arguments "
			  "before applying."
			: "Choose a loose file that is selected in this draft.";
		static const char *actions[] = {
			"Unsaved changes", "Apply", "Discard"};
		gui_toolbar_row(app, actions, 3, 1);
		label(app, "Unsaved changes");
		nk_spacing(ctx, 1);
		if (gui_toolbar_button(app, GUI_ICON_CHECK, "Apply",
			GUI_ACTION_PRIMARY, !app->busy && complete &&
			app->launch_parse_valid &&
			!app->launch_arguments_changed &&
			app->launch_editor_error.status == PUBLISHER_OK &&
			selected, reason))
			save_launch(app);
		if (gui_toolbar_button(app, GUI_ICON_CLOSE, "Discard",
			GUI_ACTION_QUIET, !app->busy)) {
			if (!launch_load(app)) {
				if (!app->launch_editor_error.message[0]) {
					publisher_error *error =
						&app->launch_editor_error;
					const char *message = "Launch settings "
						"are unavailable. Refresh the "
						"workspace "
						"before discarding.";
					error->status = PUBLISHER_IO;
					SDL_strlcpy(error->message, message,
						sizeof(error->message));
				}
			} else {
				argument_focus_clear(app);
			}
		}
		consumed += unit;
	}
	if (app->launch_text_active) {
		float height = row_height(app) * 2 + spacing +
			ctx->style.window.group_padding.y * 2 +
			ctx->style.window.group_border * 2 +
			ctx->style.window.scrollbar_size.y;
		float available = max_height - consumed - spacing;
		if (height > available)
			height = available;
		if (height > row_height(app)) {
			launch_preview(app, height);
			consumed += height + spacing;
		}
	}
	return consumed;
}

void launch_editor(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
	nk_label_wrap(ctx, "Each field is one literal argument. Empty fields "
		"remain empty; no quoting is interpreted here. Changes stay "
		"local until Apply in Run command.");
	argument_rows(app, 200 * app->render.scale, "literal-arguments");
	static const char *actions[] = {"Add argument", "Done"};
	gui_toolbar_row(app, actions, 2, 1);
	if (gui_toolbar_button(app, GUI_ICON_PLUS, "Add argument",
		GUI_ACTION_NORMAL, !app->busy && app->argument_count < 4096,
		"At most 4,096 launch arguments are supported.")) {
		if (argument_add(app, ""))
			app->launch_dirty = 1;
	}
	nk_spacing(ctx, 1);
	if (gui_toolbar_button(app, GUI_ICON_CHECK, "Done", GUI_ACTION_PRIMARY,
		!app->busy) && launch_sync_arguments(app)) {
		argument_focus_clear(app);
		app->modal = MODAL_NONE;
		app->focus_launch = 1;
	}
}

void abandon_dialog(gui_app *app)
{
	if (!app->dialog)
		return;
	SDL_LockMutex(app->dialog->mutex);
	int done = app->dialog->done;
	app->dialog->abandoned = 1;
	SDL_UnlockMutex(app->dialog->mutex);
	if (done)
		dialog_free(app->dialog);
	app->dialog = NULL;
}

void gui_launch_summary(
	gui_app *app, const publisher_launch_info *info, float height)
{
	struct nk_context *ctx = &app->render.context;
	rows(app, 1);
	label(app,
		info ? (info->entrypoint ? info->entrypoint : "No entrypoint")
		     : "Launch settings unavailable");
	if (!info)
		return;
	nk_layout_row_dynamic(ctx, height, 1);
	struct nk_list_view list = {};
	if (nk_list_view_begin(ctx, &list, "readonly-arguments",
		    NK_WINDOW_BORDER, (int)row_height(app),
		    (int)info->run_argument_count)) {
		for (int i = list.begin; i < list.end; ++i) {
			nk_layout_row_template_begin(ctx, row_height(app));
			nk_layout_row_template_push_dynamic(ctx);
			nk_layout_row_template_push_static(ctx,
				row_height(app));
			nk_layout_row_template_end(ctx);
			label(app,
				*info->run_arguments[i] ? info->run_arguments[i]
							: "(empty argument)");
			if (gui_icon_button(app, GUI_ICON_COPY,
				"Copy literal argument", 1))
				SDL_SetClipboardText(info->run_arguments[i]);
		}
		gui_list_view_end(app, &list);
	}
}
