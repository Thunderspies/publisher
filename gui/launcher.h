#ifndef PUBLISHER_LAUNCHER_GUI_H
#define PUBLISHER_LAUNCHER_GUI_H

#include <stddef.h>
#include <stdint.h>

struct publisher_gui_renderer;
struct pl_catalog;
struct pl_play_record;
struct publisher_buffer;
struct nk_context;
struct SDL_Renderer;
struct SDL_Texture;

/* Run the launcher window on the calling main thread. */
int publisher_launcher_gui_run(void);
bool launcher_about(publisher_gui_renderer *render, bool dismiss);

/* Presentation helpers borrow parsed catalog and display data. A missing
	* installed match is SIZE_MAX. A disabled refresh is UINT64_MAX.
	*/
const char *launcher_channel_title(const pl_catalog *catalog, size_t row,
	const publisher_buffer *name);
size_t launcher_installed_channel_row(const pl_catalog *catalog,
	const pl_play_record *installed);
uint64_t launcher_display_refresh_due(uint64_t now, uint64_t seconds);
/* Decode bounded PNG bytes accepted by pl_read_display_icon. The main
	* thread owns the returned texture. Invalid images return NULL.
	*/
SDL_Texture *launcher_channel_texture(SDL_Renderer *renderer,
	const publisher_buffer *png);

/* Open a bordered list of fixed-height rows. A successful begin must be
	* paired with end using the saved scrollbar height.
	*/
bool launcher_list_begin(nk_context *ctx, const char *id, float height,
	float row, size_t count, float *scrollbar_height);
void launcher_list_end(nk_context *ctx, float scrollbar_height);

#endif
