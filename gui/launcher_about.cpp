#include "launcher.h"
#include "launcher_menu.h"
#include "renderer.h"

static const struct {
	const char *title;
	const char *description;
} benefits[] = {
	{"No installation required.",
	 "Just download and run. Linux users can easily add Sweet Tea as a "
	 "non-Steam game or run it through Bottles without going through an "
	 "installer."},
	{"Small and self-contained.",
	 "Only a few megabytes, with no .NET Framework or additional runtime "
	 "dependencies to install."},
	{"Smaller, faster updates.",
	 "In-place patching of game archives and HTTP range requests reduce "
	 "download sizes and update times."},
	{"Multiple servers, one launcher.",
	 "Subscribe to different communities and switch between their releases "
	 "without maintaining separate installations."},
	{"Open source.",
	 "Anyone can inspect the code, contribute improvements, or build their "
	 "own launcher."}
};

static void paragraph(nk_context *ctx, const char *text, float row)
{
	const auto *font = ctx->style.font;
	while (*text) {
		nk_layout_row_dynamic(ctx, row, 1);
		float width = nk_widget_width(ctx) -
			2 * ctx->style.text.padding.x;
		const char *end = text;
		do {
			const char *next = SDL_strchr(end + 1, ' ');
			if (!next)
				next = end + SDL_strlen(end);
			int size = (int)(next - text);
			if (end != text && font->width(font->userdata,
			    font->height, text, size) > width)
				break;
			end = next;
		} while (*end);
		nk_text(ctx, text, (int)(end - text), NK_TEXT_LEFT);
		text = *end ? end + 1 : end;
	}
}

static void about_contents(publisher_gui_renderer *render)
{
	auto *ctx = &render->context;
	float scale = render->scale;
	float row = 20 * scale;
	paragraph(ctx, "A lightweight, open-source launcher for City of "
		"Heroes.", row);
	for (const auto &item : benefits) {
		nk_layout_row_dynamic(ctx, 23 * scale, 1);
		auto bounds = nk_widget_bounds(ctx);
		float size = 6 * scale;
		nk_fill_circle(nk_window_get_canvas(ctx), nk_rect(bounds.x,
			bounds.y + (bounds.h - size) / 2, size, size),
			nk_rgb(141, 205, 255));
		bool bold = render->bold_font &&
			nk_style_push_font(ctx, &render->bold_font->handle);
		nk_labelf_colored(ctx, NK_TEXT_LEFT, nk_rgb(141, 205, 255),
			"   %s", item.title);
		if (bold)
			nk_style_pop_font(ctx);
		paragraph(ctx, item.description, row);
	}
}

bool launcher_about(publisher_gui_renderer *render, bool dismiss)
{
	auto *ctx = &render->context;
	float scale = render->scale;
	auto area = nk_window_get_content_region(ctx);
	nk_fill_rect(nk_window_get_canvas(ctx), area, 0, nk_rgba(0, 0, 0, 160));
	float width = SDL_min(660 * scale, area.w);
	float height = SDL_min(520 * scale, area.h);
	auto bounds = nk_rect((area.w - width) / 2, (area.h - height) / 2,
		width, height);
	if (!nk_popup_begin(ctx, NK_POPUP_STATIC, "About Sweet Tea",
	    NK_WINDOW_TITLE | NK_WINDOW_NO_SCROLLBAR, bounds))
		return true;
	float row = 34 * scale;
	float spacing = ctx->style.window.spacing.y;
	float body = nk_window_get_content_region_size(ctx).y -
		2 * (row + spacing) - 10 * scale;
	nk_layout_row_dynamic(ctx, row, 1);
	nk_label(ctx, "Version " PUBLISHER_LAUNCHER_VERSION, NK_TEXT_CENTERED);
	nk_layout_row_dynamic(ctx, body, 1);
	if (nk_group_begin(ctx, "About contents", 0)) {
		about_contents(render);
		nk_group_end(ctx);
	}
	nk_layout_row_template_begin(ctx, row);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_static(ctx, 72 * scale);
	nk_layout_row_template_end(ctx);
	if (nk_button_label(ctx, "What's new in v" PUBLISHER_LAUNCHER_VERSION))
		launcher_open_link(render, LAUNCHER_NOTES);
	if (nk_button_label(ctx, "View source on GitHub"))
		launcher_open_link(render, LAUNCHER_SOURCE);
	if (nk_button_label(ctx, "Close") || dismiss) {
		dismiss = true;
		nk_popup_close(ctx);
	}
	nk_popup_end(ctx);
	return !dismiss;
}
