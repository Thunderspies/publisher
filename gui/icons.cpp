#include "app.h"

#include <math.h>
#include <string.h>

struct icon_pen {
	struct nk_command_buffer *canvas;
	float x;
	float y;
	float unit;
	float stroke;
	struct nk_color color;
};

static void line(icon_pen *pen, float x0, float y0, float x1, float y1)
{
	nk_stroke_line(pen->canvas, pen->x + x0 * pen->unit,
		pen->y + y0 * pen->unit, pen->x + x1 * pen->unit,
		pen->y + y1 * pen->unit, pen->stroke, pen->color);
}

static void path(icon_pen *pen, const float *coordinates, int count,
	int closed)
{
	float points[64];
	if (count > 32)
		return;
	for (int i = 0; i < count; ++i) {
		points[i * 2] = pen->x + coordinates[i * 2] * pen->unit;
		points[i * 2 + 1] = pen->y +
			coordinates[i * 2 + 1] * pen->unit;
	}
	if (closed)
		nk_stroke_polygon(pen->canvas, points, count, pen->stroke,
			pen->color);
	else
		nk_stroke_polyline(pen->canvas, points, count, pen->stroke,
			pen->color);
}

static void circle(icon_pen *pen, float x, float y, float radius)
{
	nk_stroke_circle(pen->canvas, nk_rect(
		pen->x + (x - radius) * pen->unit,
		pen->y + (y - radius) * pen->unit,
		radius * 2 * pen->unit, radius * 2 * pen->unit),
		pen->stroke, pen->color);
}

static void box(icon_pen *pen, float x, float y, float w, float h)
{
	nk_stroke_rect(pen->canvas, nk_rect(pen->x + x * pen->unit,
		pen->y + y * pen->unit, w * pen->unit, h * pen->unit),
		pen->unit, pen->stroke, pen->color);
}

static void document(icon_pen *pen)
{
	static const float outline[] = {5, 2, 14, 2, 19, 7, 19, 22, 5, 22};
	static const float fold[] = {14, 2, 14, 7, 19, 7};
	path(pen, outline, 5, 1);
	path(pen, fold, 3, 0);
}

static void check(icon_pen *pen)
{
	static const float points[] = {7, 12, 10, 15, 17, 8};
	path(pen, points, 3, 0);
}

static void arrow(icon_pen *pen, int down)
{
	float start = down ? 4.0f : 20.0f;
	float end = down ? 20.0f : 4.0f;
	float side = down ? 13.0f : 11.0f;
	line(pen, 12, start, 12, end);
	line(pen, 5, side, 12, end);
	line(pen, 19, side, 12, end);
}

static void gear(icon_pen *pen)
{
	float points[64];
	for (int i = 0; i < 32; ++i) {
		float angle = (float)i * 6.2831853f / 32;
		float radius = i % 4 < 2 ? 10.0f : 7.5f;
		points[i * 2] = 12 + cosf(angle) * radius;
		points[i * 2 + 1] = 12 + sinf(angle) * radius;
	}
	path(pen, points, 32, 1);
	circle(pen, 12, 12, 3.3f);
}

void gui_icon_draw(struct nk_command_buffer *canvas, gui_icon icon,
	struct nk_rect bounds, struct nk_color color, float scale)
{
	float size = 18 * scale;
	if (size > bounds.w - 4 * scale)
		size = bounds.w - 4 * scale;
	if (size > bounds.h - 4 * scale)
		size = bounds.h - 4 * scale;
	if (size <= 0)
		return;
	icon_pen pen = {canvas, bounds.x + (bounds.w - size) / 2,
		bounds.y + (bounds.h - size) / 2, size / 24, size / 12, color};
	switch (icon) {
	case GUI_ICON_REFRESH:
	case GUI_ICON_RETRY:
		publisher_gui_draw_refresh(canvas, bounds, color, scale);
		break;
	case GUI_ICON_FOLDER: {
		static const float points[] = {2, 6, 9, 6, 11, 9, 22, 9,
			22, 21, 2, 21};
		path(&pen, points, 6, 1);
		break;
	}
	case GUI_ICON_PARENT:
	case GUI_ICON_ARROW_UP:
		arrow(&pen, 0);
		break;
	case GUI_ICON_ARROW_DOWN:
		arrow(&pen, 1);
		break;
	case GUI_ICON_HOME: {
		static const float roof[] = {2, 11, 12, 2, 22, 11};
		static const float walls[] = {5, 9, 5, 22, 10, 22, 10, 15,
			14, 15, 14, 22, 19, 22, 19, 9};
		path(&pen, roof, 3, 0);
		path(&pen, walls, 8, 0);
		break;
	}
	case GUI_ICON_COPY:
		box(&pen, 8, 8, 13, 13);
		line(&pen, 4, 16, 3, 16);
		line(&pen, 3, 16, 3, 3);
		line(&pen, 3, 3, 16, 3);
		line(&pen, 16, 3, 16, 4);
		break;
	case GUI_ICON_ADD_FILE:
	case GUI_ICON_SELECT_FILE:
	case GUI_ICON_REMOVE_FILE:
	case GUI_ICON_REVIEW:
		document(&pen);
		if (icon == GUI_ICON_SELECT_FILE) {
			static const float points[] = {8, 15, 11, 18, 16, 12};
			path(&pen, points, 3, 0);
		} else if (icon == GUI_ICON_REVIEW) {
			circle(&pen, 13, 14, 3.5f);
			line(&pen, 15.5f, 16.5f, 20.5f, 21.5f);
		} else {
			line(&pen, 8, 15, 16, 15);
			if (icon == GUI_ICON_ADD_FILE)
				line(&pen, 12, 11, 12, 19);
		}
		break;
	case GUI_ICON_VERIFY: {
		static const float points[] = {12, 2, 21, 5, 20, 13,
			17, 18, 12, 22, 7, 18, 4, 13, 3, 5};
		path(&pen, points, 8, 1);
		check(&pen);
		break;
	}
	case GUI_ICON_SETTINGS:
		gear(&pen);
		break;
	case GUI_ICON_REFERENCE: {
		static const float first[] = {8, 10, 4, 14, 4, 18, 6, 20,
			10, 20, 14, 16};
		static const float second[] = {10, 8, 14, 4, 18, 4, 20, 6,
			20, 10, 16, 14};
		path(&pen, first, 6, 0);
		path(&pen, second, 6, 0);
		line(&pen, 8, 16, 16, 8);
		break;
	}
	case GUI_ICON_CHANNEL: {
		static const float tag[] = {3, 3, 12, 3, 21, 12, 12, 21,
			3, 12};
		static const float head[] = {14, 8, 18, 12, 14, 16};
		path(&pen, tag, 5, 1);
		circle(&pen, 7, 7, 1);
		line(&pen, 9, 12, 18, 12);
		path(&pen, head, 3, 0);
		break;
	}
	case GUI_ICON_DETAILS:
		circle(&pen, 12, 12, 10);
		line(&pen, 12, 11, 12, 18);
		line(&pen, 12, 6, 12, 7);
		break;
	case GUI_ICON_BASKET: {
		static const float tray[] = {3, 9, 7, 9, 9, 13, 15, 13,
			17, 9, 21, 9, 21, 21, 3, 21};
		path(&pen, tray, 8, 1);
		line(&pen, 3, 9, 7, 3);
		line(&pen, 7, 3, 17, 3);
		line(&pen, 17, 3, 21, 9);
		break;
	}
	case GUI_ICON_CLEAR:
		line(&pen, 3, 5, 21, 5);
		line(&pen, 3, 10, 13, 10);
		line(&pen, 3, 15, 8, 15);
		line(&pen, 14, 14, 21, 21);
		line(&pen, 21, 14, 14, 21);
		break;
	case GUI_ICON_HISTORY: {
		static const float head[] = {2, 3, 2, 9, 8, 9};
		nk_stroke_arc(canvas, pen.x + 12 * pen.unit,
			pen.y + 12 * pen.unit, 9 * pen.unit, 3.7f, 9.2f,
			pen.stroke, pen.color);
		path(&pen, head, 3, 0);
		line(&pen, 12, 6, 12, 12);
		line(&pen, 12, 12, 16, 15);
		break;
	}
	case GUI_ICON_CHEVRON_RIGHT: {
		static const float points[] = {8, 4, 16, 12, 8, 20};
		path(&pen, points, 3, 0);
		break;
	}
	case GUI_ICON_CHEVRON_DOWN: {
		static const float points[] = {4, 8, 12, 16, 20, 8};
		path(&pen, points, 3, 0);
		break;
	}
	case GUI_ICON_PLUS:
		line(&pen, 12, 3, 12, 21);
		line(&pen, 3, 12, 21, 12);
		break;
	case GUI_ICON_MINUS:
		line(&pen, 3, 12, 21, 12);
		break;
	case GUI_ICON_CLOSE:
		line(&pen, 4, 4, 20, 20);
		line(&pen, 4, 20, 20, 4);
		break;
	case GUI_ICON_STOP:
		box(&pen, 4, 4, 16, 16);
		break;
	case GUI_ICON_CHECK:
		pen.stroke = 2 * scale;
		line(&pen, 4, 12, 10, 18);
		line(&pen, 10, 18, 20, 6);
		break;
	}
}

int gui_icon_button(gui_app *app, gui_icon icon, const char *tooltip,
	int enabled, const char *disabled_reason)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	const char *reason = gui_button_disabled_reason(app, enabled,
		disabled_reason);
	int disabled = ctx->current->widgets_disabled;
	int pressed = gui_button(app, "", enabled, disabled_reason);
	const struct nk_style_button *style = &ctx->style.button;
	struct nk_color color = style->text_normal;
	if (ctx->last_widget_state & NK_WIDGET_STATE_ACTIVED)
		color = style->text_active;
	else if (ctx->last_widget_state & NK_WIDGET_STATE_HOVER)
		color = style->text_hover;
	float factor = reason && !disabled ? style->disabled_factor :
		style->color_factor_text;
	color.r = (nk_byte)(color.r * factor);
	color.g = (nk_byte)(color.g * factor);
	color.b = (nk_byte)(color.b * factor);
	gui_icon_draw(nk_window_get_canvas(ctx), icon, bounds, color,
		app->render.scale);
	if (!reason)
		gui_tooltip(app, bounds, tooltip);
	return pressed;
}

void gui_icon_row(gui_app *app, int count)
{
	nk_layout_row_static(&app->render.context, row_height(app),
		(int)row_height(app), count);
}

static void tooltip_contents(struct nk_context *ctx, struct nk_panel *panel,
	float width, float height, struct nk_vec2 offset, const char *text)
{
	/* Nuklear changes these flags on every parent when opening a popup.
	 * Restore the entire chain so hovering cannot enable later controls.
	 */
	if (panel) {
		nk_flags mask = NK_WINDOW_ROM | NK_WINDOW_REMOVE_ROM;
		nk_flags flags = panel->flags & mask;
		tooltip_contents(ctx, panel->parent, width, height, offset,
			text);
		panel->flags = (panel->flags & ~mask) | flags;
	} else if (nk_tooltip_begin_offset(ctx, width, NK_TOP_LEFT, offset)) {
		nk_layout_row_dynamic(ctx, height, 1);
		nk_label_wrap(ctx, text);
		nk_tooltip_end(ctx);
	}
}

static int window_covers_pointer(struct nk_context *ctx,
	struct nk_window *window)
{
	if (!window || (window->flags & (NK_WINDOW_HIDDEN | NK_WINDOW_CLOSED)))
		return 0;
	if (nk_input_is_mouse_hovering_rect(&ctx->input, window->bounds))
		return 1;
	return window->popup.active && window->popup.type != NK_PANEL_TOOLTIP &&
		window->popup.win &&
		nk_input_is_mouse_hovering_rect(&ctx->input,
			window->popup.win->bounds);
}

static void tooltip(gui_app *app, struct nk_rect bounds, const char *text,
	int disabled_reason)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_window *window = ctx->current;
	struct nk_rect clip = nk_window_get_canvas(ctx)->clip;
	int obscured = app->modal != MODAL_NONE && !app->in_dialog &&
		(window->widgets_disabled ||
		 (window->layout->flags & NK_WINDOW_ROM));
	if (disabled_reason) {
		obscured = ctx->active != window &&
			window_covers_pointer(ctx, ctx->active);
		for (struct nk_window *above = window->next; above;
			above = above->next)
			obscured |= window_covers_pointer(ctx, above);
		if (app->modal != MODAL_NONE && !app->in_dialog)
			obscured |= nk_input_is_mouse_hovering_rect(&ctx->input,
				gui_dialog_bounds(app));
		if (app->busy && !gui_background_read(app)) {
			gui_progress progress = {};
			gui_controller_progress(app->controller, &progress);
			obscured |= nk_input_is_mouse_hovering_rect(&ctx->input,
				gui_processing_bounds(app, &progress));
		}
	}
	if (window->layout->type & NK_PANEL_SET_POPUP)
		return;
	if (window->popup.active &&
		(window->popup.type & NK_PANEL_SET_NONBLOCK))
		return;
	if (app->busy && !disabled_reason)
		return;
	if (!text || !*text || obscured ||
		!nk_input_is_mouse_hovering_rect(&ctx->input, bounds) ||
		!nk_input_is_mouse_hovering_rect(&ctx->input, clip))
		return;
	int viewport_width = 0;
	int viewport_height = 0;
	if (!SDL_GetRenderOutputSize(app->render.renderer, &viewport_width,
		&viewport_height))
		return;
	float margin = 8 * app->render.scale;
	float width = 360 * app->render.scale;
	const struct nk_user_font *font = ctx->style.font;
	float text_width = font->width(font->userdata, font->height, text,
		(int)strlen(text));
	if (disabled_reason) {
		float preferred = text_width + ctx->style.window.padding.x * 2 +
			ctx->style.text.padding.x * 2 + margin;
		width = fmaxf(width, fminf(preferred, 540 * app->render.scale));
	}
	if (width > viewport_width - margin * 2)
		width = viewport_width - margin * 2;
	float content = width - ctx->style.window.padding.x * 2;
	if (content <= 0)
		return;
	float height = font->height * (2 + text_width / content);
	float padding = ctx->style.window.spacing.y +
		2 * (ctx->style.window.padding.y +
			ctx->style.window.tooltip_border);
	if (height + padding > viewport_height - margin * 2)
		height = viewport_height - margin * 2 - padding;
	if (height <= 0)
		return;
	float x = bounds.x - width - margin;
	if (x < margin)
		x = margin;
	float y = bounds.y + bounds.h + margin;
	if (y + height + padding > viewport_height - margin)
		y = bounds.y - height - padding - margin;
	if (y < margin)
		y = margin;
	struct nk_vec2 offset = nk_vec2(x - ctx->input.mouse.pos.x - 1,
		y - ctx->input.mouse.pos.y - 1);
	tooltip_contents(ctx, window->layout, width, height, offset, text);
}

void gui_tooltip(gui_app *app, struct nk_rect bounds, const char *text)
{
	tooltip(app, bounds, text, 0);
}

void gui_disabled_tooltip(gui_app *app, struct nk_rect bounds,
	const char *text)
{
	tooltip(app, bounds, text, 1);
}
