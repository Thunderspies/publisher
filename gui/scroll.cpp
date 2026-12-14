#include "app.h"

#include <math.h>

static struct nk_rect scroll_clip(struct nk_rect bounds, struct nk_rect clip)
{
	float right = fminf(bounds.x + bounds.w, clip.x + clip.w);
	float bottom = fminf(bounds.y + bounds.h, clip.y + clip.h);
	bounds.x = fmaxf(bounds.x, clip.x);
	bounds.y = fmaxf(bounds.y, clip.y);
	bounds.w = fmaxf(0, right - bounds.x);
	bounds.h = fmaxf(0, bottom - bounds.y);
	return bounds;
}

int gui_scrollbar(gui_app *app, nk_uint *offset, struct nk_rect track,
	struct nk_rect viewport, struct nk_rect clip, double content,
	int vertical, int enabled)
{
	struct nk_context *ctx = &app->render.context;
	double page = vertical ? viewport.h : viewport.w;
	float length = vertical ? track.h : track.w;
	double limit = fmin(ceil(content - page), UINT32_MAX);
	int dragging = app->scrollbar_drag == offset;
	if (limit <= 0 || length <= 1 || page <= 0) {
		*offset = 0;
		if (dragging)
			app->scrollbar_drag = NULL;
		return 0;
	}

	double scroll = fmin(*offset, limit);
	float start = vertical ? track.y : track.x;
	float minimum = 24 * app->render.scale;
	float thumb_length = fminf(length - 1,
		fmaxf(minimum, length * (float)(page / content)));
	float travel = length - thumb_length;
	float position = start + (float)(travel * (scroll / limit));
	struct nk_rect thumb = vertical
		? nk_rect(track.x, position, track.w, thumb_length)
		: nk_rect(position, track.y, thumb_length, track.h);

	struct nk_input *input = &ctx->input;
	const struct nk_mouse_button *left =
		&input->mouse.buttons[NK_BUTTON_LEFT];
	struct nk_rect rail_hit = scroll_clip(track, clip);
	struct nk_rect thumb_hit = scroll_clip(thumb, clip);
	float press = vertical ? left->clicked_pos.y : left->clicked_pos.x;
	int pressed = enabled && nk_input_is_mouse_pressed(input,
		NK_BUTTON_LEFT);
	int handled = 0;
	if (pressed && (dragging || !app->scrollbar_drag)) {
		dragging = nk_input_is_mouse_click_down_in_rect(input,
			NK_BUTTON_LEFT, thumb_hit, nk_true);
		app->scrollbar_drag = dragging ? offset : NULL;
		if (dragging) {
			app->scrollbar_grab = press - position;
		} else if (nk_input_is_mouse_click_down_in_rect(input,
			NK_BUTTON_LEFT, rail_hit, nk_true)) {
			scroll += press < position ? -page : page;
			handled = 1;
		}
	}
	if (dragging) {
		if (enabled && !pressed && (left->down || left->clicked)) {
			float pointer = vertical ? input->mouse.pos.y
				: input->mouse.pos.x;
			float grab = app->scrollbar_grab;
			float at = left->down ? pointer : press;
			scroll = (at - start - grab) / travel * limit;
		}
		app->scrollbar_seen = 1;
		dragging = enabled && left->down;
		if (!dragging)
			app->scrollbar_drag = NULL;
		handled = 1;
	}
	if (enabled && nk_input_is_mouse_hovering_rect(input, clip) &&
		(nk_input_is_mouse_hovering_rect(input, viewport) ||
		 nk_input_is_mouse_hovering_rect(input, track))) {
		float *wheel = vertical ? &input->mouse.scroll_delta.y
			: &input->mouse.scroll_delta.x;
		/* Keep a clicked row in place for the current frame. */
		if (!handled && !pressed)
			scroll -= *wheel * page / 10;
		*wheel = 0;
	}
	*offset = (nk_uint)round(fmin(limit, fmax(0, scroll)));

	const struct nk_style_scrollbar *style = vertical
		? &ctx->style.scrollv : &ctx->style.scrollh;
	position = start + (float)(travel * (*offset / limit));
	if (vertical)
		thumb.y = position;
	else
		thumb.x = position;
	struct nk_color color = style->cursor_normal.data.color;
	if (dragging)
		color = style->cursor_active.data.color;
	else if (enabled && nk_input_is_mouse_hovering_rect(input,
		scroll_clip(thumb, clip)))
		color = style->cursor_hover.data.color;

	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	struct nk_rect previous = canvas->clip;
	nk_push_scissor(canvas, clip);
	nk_fill_rect(canvas, track, style->rounding, style->normal.data.color);
	nk_fill_rect(canvas, thumb, style->rounding_cursor, color);
	nk_push_scissor(canvas, previous);
	return handled;
}

static void panel_scrollbars(gui_app *app, float padding, int group)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_window *window = ctx->current;
	struct nk_panel *panel = window->layout;
	if (!panel || panel->flags & (NK_WINDOW_NO_SCROLLBAR |
		NK_WINDOW_HIDDEN | NK_WINDOW_MINIMIZED | NK_WINDOW_CLOSED) ||
		window->flags & NK_WINDOW_HIDDEN)
		return;

	struct nk_rect viewport = panel->bounds;
	struct nk_rect clip = group ? panel->parent->clip : window->bounds;
	struct nk_vec2 size = ctx->style.window.scrollbar_size;
	const struct nk_window *root = window;
	while (root->parent)
		root = root->parent;
	int enabled = root == ctx->active && !window->widgets_disabled;
	for (const struct nk_panel *ancestor = panel; ancestor;
		ancestor = ancestor->parent) {
		if (ancestor->flags & NK_WINDOW_NOT_INTERACTIVE)
			enabled = 0;
		if (ancestor->type & NK_PANEL_SET_POPUP)
			break;
	}
	struct nk_rect track = nk_rect(viewport.x + viewport.w + padding,
		viewport.y, size.x, viewport.h);
	double content = panel->at_y + panel->row.height - viewport.y;
	gui_scrollbar(app, panel->offset_y, track, viewport, clip, content,
		1, enabled);
	track = nk_rect(viewport.x, viewport.y + viewport.h,
		viewport.w, size.y);
	content = panel->max_x - viewport.x;
	gui_scrollbar(app, panel->offset_x, track, viewport, clip, content,
		0, enabled);

	/* Layout already includes the gutter. Skip native scrollbars. */
	panel->flags |= NK_WINDOW_NO_SCROLLBAR;
	if (group) {
		/* Group end reconstructs its outer bounds. */
		panel->bounds.w += size.x;
		panel->bounds.h += size.y;
	}
}

void gui_group_end(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	panel_scrollbars(app, ctx->style.window.group_padding.x, 1);
	nk_group_end(ctx);
}

void gui_list_view_end(gui_app *app, struct nk_list_view *view)
{
	struct nk_panel *panel = app->render.context.current->layout;
	/* Restore the virtual list offset and extent before ending it. */
	panel->at_y = panel->bounds.y + (float)view->total_height;
	*view->scroll_pointer += view->scroll_value;
	gui_group_end(app);
}

void gui_combo_end(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	panel_scrollbars(app, ctx->style.window.combo_padding.x, 0);
	nk_combo_end(ctx);
}

void gui_window_end(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	panel_scrollbars(app, ctx->style.window.padding.x, 0);
	nk_end(ctx);
}
