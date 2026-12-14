#include "app.h"

#include <math.h>

static double edit_scroll_height(const struct nk_text_edit *text, float row)
{
	const char *bytes = nk_str_get_const(&text->string);
	int length = nk_str_len_char(&text->string);
	size_t lines = 1;
	for (int i = 0; i < length; ++i)
		lines += bytes[i] == '\n';
	return lines * (double)row;
}

nk_flags gui_multiline_edit(gui_app *app, struct nk_text_edit *text,
	nk_flags flags, nk_uint *offset)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_style_edit *style = &ctx->style.edit;
	struct nk_style_edit saved = *style;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	struct nk_rect clip = nk_window_get_canvas(ctx)->clip;
	float inset = style->border + style->padding.y;
	float width = 16 * app->render.scale;
	struct nk_rect viewport = nk_rect(bounds.x + style->border,
		bounds.y + inset, bounds.w - style->border * 2,
		bounds.h - inset * 2);
	struct nk_rect track = viewport;
	track.x += viewport.w - width;
	track.w = width;
	float row = ctx->style.font->height + style->row_padding;
	int enabled = !ctx->current->widgets_disabled &&
		!(ctx->current->layout->flags &
			(NK_WINDOW_ROM | NK_WINDOW_NO_INPUT));

	/* Keep Nuklear's cursor following and reserve space for our thumb. */
	struct nk_color clear = nk_rgba(0, 0, 0, 0);
	struct nk_style_item hidden = nk_style_item_color(clear);
	style->scrollbar_size.x = width;
	style->scrollbar.normal = style->scrollbar.hover =
		style->scrollbar.active = hidden;
	style->scrollbar.cursor_normal = style->scrollbar.cursor_hover =
		style->scrollbar.cursor_active = hidden;
	style->scrollbar.border_color = style->scrollbar.cursor_border_color =
		clear;
	style->scrollbar.show_buttons = 0;

	struct nk_input *input = &ctx->input;
	struct nk_mouse_button *left = &input->mouse.buttons[NK_BUTTON_LEFT];
	struct nk_mouse_button button = *left;
	float wheel = input->mouse.scroll_delta.y;
	input->mouse.scroll_delta.y = 0;
	/* A drag started on the rail must not select text in the editor. */
	if (enabled && nk_input_has_mouse_click_down_in_rect(input,
		NK_BUTTON_LEFT, track, nk_true) &&
		nk_input_has_mouse_click_down_in_rect(input, NK_BUTTON_LEFT,
			clip, nk_true) &&
		edit_scroll_height(text, row) > viewport.h)
		*left = {};

	text->scrollbar.y = (float)*offset;
	nk_flags state = nk_edit_buffer(ctx, flags, text, nk_filter_default);
	*left = button;
	input->mouse.scroll_delta.y = wheel;
	*style = saved;

	*offset = (nk_uint)fmin(UINT32_MAX, ceil(fmax(0, text->scrollbar.y)));
	gui_scrollbar(app, offset, track, viewport, clip,
		edit_scroll_height(text, row), 1, enabled);
	text->scrollbar.y = (float)*offset;
	return state;
}
