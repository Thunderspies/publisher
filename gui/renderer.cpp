#define SDL_MAIN_HANDLED
#include <SDL3/SDL_main.h>
#include "renderer.h"

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#endif

extern "C" int publisher_gui_font_is_usable(const void *data, size_t size);
extern "C" int publisher_gui_font_has_glyph(const void *data,
	unsigned int codepoint);

static void render_error(struct publisher_gui_renderer *r, const char *what)
{
	SDL_snprintf(r->error, sizeof(r->error), "%s: %s", what,
		SDL_GetError());
}

static void clipboard_copy(nk_handle state, const char *text, int count)
{
	(void)state;
	if (!text || count <= 0)
		return;
	/* Nuklear reports selected codepoints here, rather than byte length. */
	const char *end = text;
	for (int i = 0; i < count; ++i) {
		nk_rune rune;
		int bytes = nk_utf_decode(end, &rune, NK_UTF_SIZE);
		if (bytes <= 0)
			break;
		end += bytes;
	}
	size_t size = (size_t)(end - text);
	char *copy = (char *)SDL_malloc(size + 1);
	if (!copy)
		return;
	memcpy(copy, text, size);
	copy[size] = 0;
	SDL_SetClipboardText(copy);
	SDL_free(copy);
}

static void clipboard_paste(nk_handle state, struct nk_text_edit *edit)
{
	(void)state;
	char *text = SDL_GetClipboardText();
	if (!text)
		return;
	size_t size = strlen(text);
	if (size && size <= INT_MAX) {
		nk_textedit_delete_selection(edit);
		nk_textedit_text(edit, text, (int)size);
	}
	SDL_free(text);
}

static struct gui_font_data load_font(const char *directory, const char *file)
{
	char *path = NULL;
	if (!file || SDL_asprintf(&path, "%s/%s", directory, file) < 0)
		return {};
	struct gui_font_data font = {};
	font.bytes = SDL_LoadFile(path, &font.size);
	SDL_free(path);
	if (font.bytes && publisher_gui_font_is_usable(font.bytes, font.size))
		return font;
	SDL_free(font.bytes);
	return {};
}

int publisher_gui_find_fonts(struct gui_fonts *fonts,
	const char *const *directories, size_t directory_count,
	const struct gui_font_file_pair *files, size_t file_count)
{
	for (size_t directory = 0; directory < directory_count; ++directory) {
		const char *root = directories[directory];
		if (!root)
			continue;
		for (size_t i = 0; i < file_count; ++i) {
			struct gui_font_data regular = load_font(root,
				files[i].regular);
			if (!regular.bytes)
				continue;
			struct gui_font_data bold = load_font(root, files[i].bold);
			if (bold.bytes) {
				SDL_free(fonts->regular.bytes);
				fonts->regular = regular;
				fonts->bold = bold;
				return 1;
			}
			if (!fonts->regular.bytes)
				fonts->regular = regular;
			else
				SDL_free(regular.bytes);
		}
	}
	return fonts->regular.bytes != NULL;
}

#ifdef _WIN32
static struct gui_font_data load_mapped_font(HDC dc, const LOGFONTW *request,
	wchar_t *family)
{
	struct gui_font_data font = {};
	HFONT face = CreateFontIndirectW(request);
	if (!face)
		return font;
	HGDIOBJ previous = SelectObject(dc, face);
	if (previous) {
		DWORD size = GetFontData(dc, 0, 0, NULL, 0);
		if (size && size != GDI_ERROR) {
			void *bytes = SDL_malloc(size);
			if (bytes &&
				GetFontData(dc, 0, 0, bytes, size) == size &&
				publisher_gui_font_is_usable(bytes, size) &&
				GetTextFaceW(dc, LF_FACESIZE, family))
				font = {bytes, size};
			else
				SDL_free(bytes);
		}
		SelectObject(dc, previous);
	}
	DeleteObject(face);
	return font;
}

static int load_mapped_fonts(struct gui_fonts *fonts)
{
	HDC dc = CreateCompatibleDC(NULL);
	if (!dc)
		return 0;
	/* Wine can map this request to a host font outside Windows/Fonts. */
	LOGFONTW request = {};
	request.lfCharSet = DEFAULT_CHARSET;
	request.lfOutPrecision = OUT_TT_ONLY_PRECIS;
	request.lfPitchAndFamily = FF_SWISS;
	request.lfWeight = FW_NORMAL;
	wcscpy(request.lfFaceName, L"Arial");
	wchar_t family[LF_FACESIZE];
	fonts->regular = load_mapped_font(dc, &request, family);
	if (fonts->regular.bytes) {
		wcscpy(request.lfFaceName, family);
		request.lfWeight = FW_BOLD;
		wchar_t bold_family[LF_FACESIZE];
		struct gui_font_data bold = load_mapped_font(dc, &request,
			bold_family);
		/* A synthesized bold face can return the regular font data. */
		if (bold.bytes && wcscmp(family, bold_family) == 0 &&
			(bold.size != fonts->regular.size ||
			memcmp(bold.bytes, fonts->regular.bytes, bold.size)))
			fonts->bold = bold;
		else
			SDL_free(bold.bytes);
	}
	DeleteDC(dc);
	return fonts->regular.bytes != NULL;
}
#endif

static int load_system_fonts(struct publisher_gui_renderer *r)
{
#ifdef _WIN32
	static const struct gui_font_file_pair files[] = {
		{"Fonts/segoeui.ttf", "Fonts/segoeuib.ttf"},
		{"Fonts/arial.ttf", "Fonts/arialbd.ttf"}
	};
	wchar_t windows_path[MAX_PATH];
	UINT length = GetSystemWindowsDirectoryW(windows_path, MAX_PATH);
	char *system_path = length && length < MAX_PATH
		? SDL_iconv_wchar_utf8(windows_path) : NULL;
	const char *directories[] = {system_path};
	const char *error = "No usable desktop font found. "
		"Install Segoe UI or Arial.";
#else
	static const struct gui_font_file_pair files[] = {
		{"truetype/dejavu/DejaVuSans.ttf",
			"truetype/dejavu/DejaVuSans-Bold.ttf"},
		{"dejavu/DejaVuSans.ttf", "dejavu/DejaVuSans-Bold.ttf"},
		{"dejavu-sans-fonts/DejaVuSans.ttf",
			"dejavu-sans-fonts/DejaVuSans-Bold.ttf"},
		{"truetype/DejaVuSans.ttf", "truetype/DejaVuSans-Bold.ttf"},
		{"TTF/DejaVuSans.ttf", "TTF/DejaVuSans-Bold.ttf"},
		{"DejaVuSans.ttf", "DejaVuSans-Bold.ttf"},
		{"truetype/liberation2/LiberationSans-Regular.ttf",
			"truetype/liberation2/LiberationSans-Bold.ttf"},
		{"truetype/liberation/LiberationSans-Regular.ttf",
			"truetype/liberation/LiberationSans-Bold.ttf"},
		{"liberation-sans/LiberationSans-Regular.ttf",
			"liberation-sans/LiberationSans-Bold.ttf"},
		{"TTF/LiberationSans-Regular.ttf", "TTF/LiberationSans-Bold.ttf"},
		{"LiberationSans-Regular.ttf", "LiberationSans-Bold.ttf"},
		{"truetype/noto/NotoSans-Regular.ttf",
			"truetype/noto/NotoSans-Bold.ttf"},
		{"noto/NotoSans-Regular.ttf", "noto/NotoSans-Bold.ttf"},
		{"google-noto-sans-fonts/NotoSans-Regular.ttf",
			"google-noto-sans-fonts/NotoSans-Bold.ttf"},
		{"truetype/NotoSans-Regular.ttf", "truetype/NotoSans-Bold.ttf"},
		{"NotoSans-Regular.ttf", "NotoSans-Bold.ttf"}
	};
	static const char *directories[] = {
		"/usr/share/fonts", "/usr/local/share/fonts"
	};
	const char *error = "No usable desktop font found. "
		"Install DejaVu Sans, Liberation Sans, or Noto Sans.";
#endif
	int found = publisher_gui_find_fonts(&r->fonts, directories,
		SDL_arraysize(directories), files, SDL_arraysize(files));
#ifdef _WIN32
	SDL_free(system_path);
	if (!found)
		found = load_mapped_fonts(&r->fonts);
#endif
	if (!found)
		SDL_strlcpy(r->error, error, sizeof(r->error));
	return found;
}

static int rebuild_font(struct publisher_gui_renderer *r)
{
	static const nk_rune ranges[] = {
		0x20, 0x24f, 0x370, 0x52f, 0x1e00, 0x1eff,
		0x2000, 0x206f, 0
	};
	if (r->atlas_initialized)
		nk_font_atlas_clear(&r->atlas);
	nk_font_atlas_init_default(&r->atlas);
	r->atlas_initialized = 1;
	nk_font_atlas_begin(&r->atlas);
	struct nk_font_config config = nk_font_config(17.0f * r->scale);
	config.range = ranges;
	config.oversample_h = 2;
	config.oversample_v = 2;
	r->font = nk_font_atlas_add_from_memory(&r->atlas,
		r->fonts.regular.bytes, r->fonts.regular.size, config.size,
		&config);
	if (!r->font) {
		SDL_strlcpy(r->error, "Cannot load the desktop font",
			sizeof(r->error));
		return 0;
	}
	r->bold_font = NULL;
	if (r->fonts.bold.bytes) {
		r->bold_font = nk_font_atlas_add_from_memory(&r->atlas,
			r->fonts.bold.bytes, r->fonts.bold.size, config.size,
			&config);
		if (!r->bold_font) {
			SDL_strlcpy(r->error, "Cannot load the bold desktop font",
				sizeof(r->error));
			return 0;
		}
	}
	int width = 0;
	int height = 0;
	const void *pixels = nk_font_atlas_bake(&r->atlas, &width, &height,
		NK_FONT_ATLAS_RGBA32);
	if (!pixels) {
		SDL_strlcpy(r->error, "Cannot build the font atlas",
			sizeof(r->error));
		return 0;
	}
	SDL_Texture *texture = SDL_CreateTexture(r->renderer,
		SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
		width, height);
	if (!texture) {
		render_error(r, "Cannot create the font texture");
		return 0;
	}
	if (!SDL_UpdateTexture(texture, NULL, pixels, width * 4) ||
		!SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND)) {
		render_error(r, "Cannot upload the font texture");
		SDL_DestroyTexture(texture);
		return 0;
	}
	SDL_DestroyTexture(r->texture);
	r->texture = texture;
	nk_font_atlas_end(&r->atlas, nk_handle_ptr(texture),
		&r->null_texture);
	nk_style_default(&r->context);
	r->context.style.window.scrollbar_size =
		nk_vec2(16 * r->scale, 16 * r->scale);
	nk_style_set_font(&r->context, &r->font->handle);
	struct nk_style_button *button = &r->context.style.button;
	button->normal = nk_style_item_color(nk_rgb(47, 54, 63));
	button->hover = nk_style_item_color(nk_rgb(60, 70, 83));
	button->active = nk_style_item_color(nk_rgb(38, 47, 59));
	button->border_color = nk_rgb(75, 86, 101);
	button->text_normal = nk_rgb(225, 231, 238);
	button->text_hover = button->text_active = nk_rgb(245, 249, 253);
	button->border = r->scale;
	button->rounding = 5 * r->scale;
	button->padding = nk_vec2(4 * r->scale, 3 * r->scale);
	struct nk_style_button *menu = &r->context.style.menu_button;
	menu->normal = nk_style_item_color(nk_rgba(0, 0, 0, 0));
	menu->hover = nk_style_item_color(nk_rgb(55, 65, 78));
	menu->active = nk_style_item_color(nk_rgb(43, 53, 66));
	menu->border_color = nk_rgba(0, 0, 0, 0);
	menu->text_normal = button->text_normal;
	menu->text_hover = menu->text_active = button->text_hover;
	menu->border = r->scale;
	menu->rounding = 5 * r->scale;
	menu->padding = nk_vec2(2 * r->scale, 4 * r->scale);
	struct nk_style_combo *combo = &r->context.style.combo;
	combo->normal = button->normal;
	combo->hover = button->hover;
	combo->active = button->active;
	combo->border_color = button->border_color;
	combo->label_normal = combo->symbol_normal = button->text_normal;
	combo->label_hover = combo->symbol_hover = button->text_hover;
	combo->label_active = combo->symbol_active = button->text_active;
	combo->border = r->scale;
	combo->rounding = 5 * r->scale;
	combo->button = *button;
	combo->button.border_color = nk_rgba(0, 0, 0, 0);
	return 1;
}

int publisher_gui_renderer_open_named(struct publisher_gui_renderer *r,
	const char *title, int width, int height, int min_width, int min_height)
{
	memset(r, 0, sizeof(*r));
	SDL_SetMainReady();
	if (!SDL_Init(SDL_INIT_VIDEO)) {
		render_error(r, "Cannot initialize the desktop");
		return 0;
	}
	if (!load_system_fonts(r))
		return 0;
	r->window = SDL_CreateWindow(title, width, height,
		SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
	if (!r->window) {
		render_error(r, "Cannot create the Publisher window");
		return 0;
	}
	SDL_SetWindowMinimumSize(r->window, min_width, min_height);
	r->renderer = SDL_CreateRenderer(r->window, NULL);
	if (!r->renderer)
		r->renderer = SDL_CreateRenderer(r->window, "software");
	if (!r->renderer) {
		render_error(r, "Cannot initialize rendering");
		return 0;
	}
	if (!nk_init_default(&r->context, NULL)) {
		SDL_strlcpy(r->error, "Cannot allocate the GUI context",
			sizeof(r->error));
		return 0;
	}
	r->initialized = 1;
	r->context.clip.copy = clipboard_copy;
	r->context.clip.paste = clipboard_paste;
	r->context.clip.userdata = nk_handle_ptr(r);
	nk_buffer_init_default(&r->commands);
	nk_buffer_init_default(&r->vertices);
	nk_buffer_init_default(&r->indices);
	r->scale = SDL_GetWindowDisplayScale(r->window);
	if (r->scale < 1.0f)
		r->scale = 1.0f;
	return rebuild_font(r);
}

int publisher_gui_renderer_open(struct publisher_gui_renderer *r)
{
	return publisher_gui_renderer_open_named(r, "Publisher",
		1180, 820, 760, 540);
}

void publisher_gui_renderer_close(struct publisher_gui_renderer *r)
{
	SDL_free(r->pending_text);
	if (r->initialized) {
		nk_buffer_free(&r->commands);
		nk_buffer_free(&r->vertices);
		nk_buffer_free(&r->indices);
		nk_free(&r->context);
	}
	if (r->atlas_initialized)
		nk_font_atlas_clear(&r->atlas);
	SDL_free(r->fonts.regular.bytes);
	SDL_free(r->fonts.bold.bytes);
	SDL_DestroyTexture(r->texture);
	SDL_DestroyRenderer(r->renderer);
	SDL_DestroyWindow(r->window);
	SDL_Quit();
	memset(r, 0, sizeof(*r));
}

static void consume_text(struct publisher_gui_renderer *r)
{
	while (r->pending_offset < r->pending_size) {
		const char *p = r->pending_text + r->pending_offset;
		nk_rune rune;
		size_t left = r->pending_size - r->pending_offset;
		int size = nk_utf_decode(p, &rune, left > 4 ? 4 : (int)left);
		if (size <= 0) {
			r->pending_offset++;
			continue;
		}
		if (r->context.input.keyboard.text_len + size >= NK_INPUT_MAX)
			break;
		nk_input_unicode(&r->context, rune);
		r->pending_offset += (size_t)size;
	}
	if (r->pending_offset == r->pending_size) {
		r->pending_offset = 0;
		r->pending_size = 0;
	}
}

void publisher_gui_renderer_begin(struct publisher_gui_renderer *r)
{
	nk_input_begin(&r->context);
	consume_text(r);
}

static void queue_text(struct publisher_gui_renderer *r, const char *text)
{
	if (!text)
		return;
	size_t size = strlen(text);
	if (size > 1024 * 1024 || r->pending_size > 1024 * 1024 - size) {
		SDL_strlcpy(r->error, "Text input exceeds the input queue",
			sizeof(r->error));
		return;
	}
	char *next = (char *)SDL_realloc(r->pending_text,
		r->pending_size + size + 1);
	if (!next) {
		SDL_strlcpy(r->error, "Cannot allocate text input",
			sizeof(r->error));
		return;
	}
	r->pending_text = next;
	memcpy(next + r->pending_size, text, size + 1);
	r->pending_size += size;
	consume_text(r);
}

static void keyboard_event(struct publisher_gui_renderer *r,
	const SDL_KeyboardEvent *event)
{
	struct nk_context *ctx = &r->context;
	int down = event->down ? 1 : 0;
	int ctrl = (event->mod & SDL_KMOD_CTRL) != 0;
	nk_input_key(ctx, NK_KEY_CTRL, ctrl);
	nk_input_key(ctx, NK_KEY_SHIFT, (event->mod & SDL_KMOD_SHIFT) != 0);
	switch (event->key) {
	case SDLK_BACKSPACE: nk_input_key(ctx, NK_KEY_BACKSPACE, down); break;
	case SDLK_DELETE: nk_input_key(ctx, NK_KEY_DEL, down); break;
	case SDLK_RETURN:
	case SDLK_KP_ENTER: nk_input_key(ctx, NK_KEY_ENTER, down); break;
	case SDLK_TAB: nk_input_key(ctx, NK_KEY_TAB, down); break;
	case SDLK_UP: nk_input_key(ctx, NK_KEY_UP, down); break;
	case SDLK_DOWN: nk_input_key(ctx, NK_KEY_DOWN, down); break;
	case SDLK_LEFT:
		nk_input_key(ctx, ctrl ? NK_KEY_TEXT_WORD_LEFT : NK_KEY_LEFT,
			down);
		break;
	case SDLK_RIGHT:
		nk_input_key(ctx, ctrl ? NK_KEY_TEXT_WORD_RIGHT : NK_KEY_RIGHT,
			down);
		break;
	case SDLK_HOME: nk_input_key(ctx, NK_KEY_TEXT_START, down); break;
	case SDLK_END: nk_input_key(ctx, NK_KEY_TEXT_END, down); break;
	case SDLK_C: nk_input_key(ctx, NK_KEY_COPY, down && ctrl); break;
	case SDLK_V: nk_input_key(ctx, NK_KEY_PASTE, down && ctrl); break;
	case SDLK_X: nk_input_key(ctx, NK_KEY_CUT, down && ctrl); break;
	case SDLK_Z: nk_input_key(ctx, NK_KEY_TEXT_UNDO, down && ctrl); break;
	case SDLK_R: nk_input_key(ctx, NK_KEY_TEXT_REDO, down && ctrl); break;
	case SDLK_A:
		nk_input_key(ctx, NK_KEY_TEXT_SELECT_ALL, down && ctrl);
		break;
	default:
		break;
	}
}

void publisher_gui_renderer_event(struct publisher_gui_renderer *r,
	SDL_Event *event)
{
	struct nk_context *ctx = &r->context;
	switch (event->type) {
	case SDL_EVENT_KEY_DOWN:
	case SDL_EVENT_KEY_UP:
		keyboard_event(r, &event->key);
		break;
	case SDL_EVENT_TEXT_INPUT:
		queue_text(r, event->text.text);
		break;
	case SDL_EVENT_MOUSE_MOTION: {
		float x = event->motion.x;
		float y = event->motion.y;
		SDL_RenderCoordinatesFromWindow(r->renderer, x, y, &x, &y);
		nk_input_motion(ctx, (int)x, (int)y);
		break;
	}
	case SDL_EVENT_MOUSE_BUTTON_DOWN:
	case SDL_EVENT_MOUSE_BUTTON_UP: {
		float x = event->button.x;
		float y = event->button.y;
		SDL_RenderCoordinatesFromWindow(r->renderer, x, y, &x, &y);
		enum nk_buttons button = NK_BUTTON_LEFT;
		if (event->button.button == SDL_BUTTON_RIGHT)
			button = NK_BUTTON_RIGHT;
		else if (event->button.button == SDL_BUTTON_MIDDLE)
			button = NK_BUTTON_MIDDLE;
		else if (event->button.button != SDL_BUTTON_LEFT)
			break;
		nk_input_button(ctx, button, (int)x, (int)y,
			event->button.down);
		break;
	}
	case SDL_EVENT_MOUSE_WHEEL:
		nk_input_scroll(ctx, nk_vec2(event->wheel.x, event->wheel.y));
		break;
	case SDL_EVENT_WINDOW_FOCUS_LOST:
		for (int i = 0; i < NK_KEY_MAX; ++i)
			nk_input_key(ctx, (enum nk_keys)i, 0);
		break;
	default:
		break;
	}
}

void publisher_gui_renderer_end(struct publisher_gui_renderer *r)
{
	nk_input_end(&r->context);
}

struct gui_vertex {
	float position[2];
	float uv[2];
	float color[4];
};

int publisher_gui_renderer_draw(struct publisher_gui_renderer *r)
{
	struct nk_context *ctx = &r->context;
	const struct nk_window *active = ctx->active;
	if (active && active->popup.active && active->popup.win &&
		active->popup.win->seq == ctx->seq &&
		active->popup.type != NK_PANEL_TOOLTIP)
		active = active->popup.win;
	int text_active = active && active->edit.active;
	if (text_active != r->text_active) {
		if (text_active)
			SDL_StartTextInput(r->window);
		else
			SDL_StopTextInput(r->window);
		r->text_active = text_active;
	}
	static const struct nk_draw_vertex_layout_element layout[] = {
		{ NK_VERTEX_POSITION, NK_FORMAT_FLOAT,
			offsetof(struct gui_vertex, position) },
		{ NK_VERTEX_TEXCOORD, NK_FORMAT_FLOAT,
			offsetof(struct gui_vertex, uv) },
		{ NK_VERTEX_COLOR, NK_FORMAT_R32G32B32A32_FLOAT,
			offsetof(struct gui_vertex, color) },
		{ NK_VERTEX_LAYOUT_END }
	};
	struct nk_convert_config config = {};
	config.vertex_layout = layout;
	config.vertex_size = sizeof(struct gui_vertex);
	config.vertex_alignment = NK_ALIGNOF(struct gui_vertex);
	config.tex_null = r->null_texture;
	config.circle_segment_count = 22;
	config.curve_segment_count = 22;
	config.arc_segment_count = 22;
	config.global_alpha = 1.0f;
	config.shape_AA = NK_ANTI_ALIASING_ON;
	config.line_AA = NK_ANTI_ALIASING_ON;
	nk_flags converted = nk_convert(ctx, &r->commands, &r->vertices,
		&r->indices, &config);
	if (converted != NK_CONVERT_SUCCESS) {
		SDL_strlcpy(r->error, "Cannot allocate GUI draw buffers",
			sizeof(r->error));
		return 0;
	}
	SDL_SetRenderDrawColor(r->renderer, 22, 26, 33, 255);
	SDL_RenderClear(r->renderer);
	SDL_SetRenderDrawBlendMode(r->renderer, SDL_BLENDMODE_BLEND);
	const struct nk_draw_command *command;
	const nk_draw_index *indices = (const nk_draw_index *)
		nk_buffer_memory_const(&r->indices);
	const struct gui_vertex *vertices = (const struct gui_vertex *)
		nk_buffer_memory_const(&r->vertices);
	int vertex_count = (int)(r->vertices.allocated /
		sizeof(struct gui_vertex));
	nk_draw_foreach(command, ctx, &r->commands) {
		if (!command->elem_count)
			continue;
		SDL_Rect clip = {
			(int)command->clip_rect.x, (int)command->clip_rect.y,
			(int)command->clip_rect.w, (int)command->clip_rect.h
		};
		SDL_SetRenderClipRect(r->renderer, &clip);
		if (!SDL_RenderGeometryRaw(r->renderer,
			(SDL_Texture *)command->texture.ptr,
			vertices[0].position, sizeof(*vertices),
			(const SDL_FColor *)vertices[0].color,
			sizeof(*vertices),
			vertices[0].uv, sizeof(*vertices), vertex_count,
			indices, (int)command->elem_count,
			sizeof(nk_draw_index))) {
			render_error(r, "Cannot render the interface");
			return 0;
		}
		indices += command->elem_count;
	}
	SDL_SetRenderClipRect(r->renderer, NULL);
	SDL_RenderPresent(r->renderer);
	nk_clear(ctx);
	nk_buffer_clear(&r->commands);
	nk_buffer_clear(&r->vertices);
	nk_buffer_clear(&r->indices);
	float scale = SDL_GetWindowDisplayScale(r->window);
	if (scale < 1.0f)
		scale = 1.0f;
	if (scale != r->scale) {
		r->scale = scale;
		return rebuild_font(r);
	}
	return 1;
}

char *publisher_gui_display_text(struct publisher_gui_renderer *r,
	const char *text)
{
	if (!text)
		text = "";
	size_t length = strlen(text);
	if (length > (SIZE_MAX - 1) / 12)
		return NULL;
	char *result = (char *)SDL_malloc(length * 12 + 1);
	if (!result)
		return NULL;
	char *out = result;
	const char *end = text + length;
	int bold = r->bold_font &&
		r->context.style.font == &r->bold_font->handle;
	const struct nk_font *font = bold ? r->bold_font : r->font;
	const void *font_data = bold ? r->fonts.bold.bytes
		: r->fonts.regular.bytes;
	while (text < end) {
		nk_rune rune;
		int bytes = nk_utf_decode(text, &rune,
			end - text > 4 ? 4 : (int)(end - text));
		if (bytes <= 0) {
			rune = (unsigned char)*text;
			bytes = 1;
		}
		const struct nk_font_glyph *glyph =
			nk_font_find_glyph(font, rune);
		if (rune == '\\') {
			*out++ = '\\';
			*out++ = '\\';
		} else if (rune < 0x20 || !glyph || glyph->codepoint != rune ||
			!publisher_gui_font_has_glyph(font_data, rune)) {
			out += SDL_snprintf(out, 13, "\\u{%X}", (unsigned)rune);
		} else {
			memcpy(out, text, (size_t)bytes);
			out += bytes;
		}
		text += bytes;
	}
	*out = 0;
	return result;
}

void publisher_gui_draw_refresh(struct nk_command_buffer *canvas,
	struct nk_rect bounds, struct nk_color color, float scale)
{
	float size = SDL_min(18 * scale,
		SDL_min(bounds.w, bounds.h) - 4 * scale);
	if (size <= 0)
		return;
	float stroke = SDL_max(1.0f, size / 9);
	float x = bounds.x + bounds.w / 2;
	float y = bounds.y + bounds.h / 2;
	float radius = size * 0.36f;
	/* Nuklear's stroked arc closes through the center. */
	const int segments = 16;
	float arc[(segments + 1) * 2];
	for (int i = 0; i <= segments; ++i) {
		float angle = 0.65f + 5.0f * i / segments;
		arc[i * 2] = x + radius * cosf(angle);
		arc[i * 2 + 1] = y + radius * sinf(angle);
	}
	nk_stroke_polyline(canvas, arc, segments + 1, stroke, color);
	float tip_x = arc[segments * 2];
	float tip_y = arc[segments * 2 + 1];
	float arm = size / 4;
	float head[] = {tip_x - arm, tip_y, tip_x, tip_y, tip_x, tip_y - arm};
	nk_stroke_polyline(canvas, head, 3, stroke, color);
}

void publisher_gui_draw_throbber(struct publisher_gui_renderer *r,
	struct nk_rect bounds, uint64_t ticks)
{
	struct nk_context *ctx = &r->context;
	struct nk_command_buffer *canvas = nk_window_get_canvas(ctx);
	struct nk_color base = ctx->style.text.color;
	float radius = (bounds.w < bounds.h ? bounds.w : bounds.h) * 0.42f;
	float x = bounds.x + bounds.w / 2;
	float y = bounds.y + bounds.h / 2;
	unsigned active = (unsigned)((ticks / 80) % 12);
	for (unsigned i = 0; i < 12; ++i) {
		float angle = (float)i * 6.2831853f / 12 - 1.5707963f;
		float dx = cosf(angle);
		float dy = sinf(angle);
		unsigned age = (active + 12 - i) % 12;
		float fade = 0.2f + 0.8f * (float)(12 - age) / 12;
		struct nk_color color = base;
		color.r = (nk_byte)(color.r * fade);
		color.g = (nk_byte)(color.g * fade);
		color.b = (nk_byte)(color.b * fade);
		nk_stroke_line(canvas, x + dx * radius * 0.48f,
			y + dy * radius * 0.48f, x + dx * radius,
			y + dy * radius, 2 * r->scale, color);
	}
}
