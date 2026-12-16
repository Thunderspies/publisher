#ifndef PUBLISHER_GUI_RENDERER_H
#define PUBLISHER_GUI_RENDERER_H

#include <SDL3/SDL.h>
#include <nuklear.h>

struct gui_font_file_pair {
	const char *regular;
	const char *bold;
};

struct gui_font_data {
	void *bytes;
	size_t size;
};

struct gui_fonts {
	struct gui_font_data regular;
	struct gui_font_data bold;
};

struct publisher_gui_renderer {
	SDL_Window *window;
	SDL_Renderer *renderer;
	SDL_Texture *texture;
	struct nk_context context;
	struct nk_font_atlas atlas;
	struct nk_buffer commands;
	struct nk_buffer vertices;
	struct nk_buffer indices;
	struct nk_draw_null_texture null_texture;
	struct nk_font *font;
	struct nk_font *bold_font;
	struct gui_fonts fonts;
	float scale;
	int initialized;
	int atlas_initialized;
	int text_active;
	char *pending_text;
	size_t pending_size;
	size_t pending_offset;
	char error[512];
};

/* Fill an empty result with the first installed pair, or the first usable
	* regular face. Free the returned buffers with SDL_free. */
int publisher_gui_find_fonts(struct gui_fonts *fonts,
	const char *const *directories, size_t directory_count,
	const struct gui_font_file_pair *files, size_t file_count);

/* Initialize one resizable window and renderer. On failure error describes
	* the cause; close accepts partial initialization. Calls use the main
	* thread. Mirror input between begin/end before building widgets. */
int publisher_gui_renderer_open(struct publisher_gui_renderer *renderer);
int publisher_gui_renderer_open_named(struct publisher_gui_renderer *renderer,
	const char *title, int width, int height, int min_width,
	int min_height);
void publisher_gui_renderer_close(struct publisher_gui_renderer *renderer);
void publisher_gui_renderer_begin(struct publisher_gui_renderer *renderer);
void publisher_gui_renderer_event(struct publisher_gui_renderer *renderer,
	SDL_Event *event);
void publisher_gui_renderer_end(struct publisher_gui_renderer *renderer);
/* Draw accumulated widgets; zero reports a render/allocation failure. */
int publisher_gui_renderer_draw(struct publisher_gui_renderer *renderer);
void publisher_gui_draw_refresh(struct nk_command_buffer *canvas,
	struct nk_rect bounds, struct nk_color color, float scale);
void publisher_gui_progress_bar(struct publisher_gui_renderer *renderer,
	float height, uint64_t completed, uint64_t total, uint64_t ticks);
/* Copy text for labels, escaping characters absent from the current atlas.
	* Returns text released with SDL_free, or NULL on allocation failure. */
char *publisher_gui_display_text(struct publisher_gui_renderer *renderer,
	const char *text);

#endif
