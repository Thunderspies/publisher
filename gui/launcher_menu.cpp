#include "launcher_menu.h"
#include "renderer.h"

struct menu_item {
	const char *label;
	launcher_command action;
	bool enabled = true;
};

static launcher_command dropdown(publisher_gui_renderer *render, float row,
	const char *name, float width, const menu_item *items, size_t count)
{
	auto *ctx = &render->context;
	float height = (row + ctx->style.window.spacing.y) * count +
		2 * ctx->style.window.menu_padding.y + 4;
	if (!nk_menu_begin_label(ctx, name, NK_TEXT_CENTERED,
	    nk_vec2(width * render->scale, height)))
		return LAUNCHER_NONE;
	launcher_command action = LAUNCHER_NONE;
	for (size_t i = 0; i < count; ++i) {
		const auto &item = items[i];
		nk_layout_row_dynamic(ctx, row, 1);
		if (!item.enabled)
			nk_label_colored(ctx, item.label, NK_TEXT_LEFT,
				nk_rgb(134, 139, 146));
		else if (nk_menu_item_label(ctx, item.label, NK_TEXT_LEFT))
			action = item.action;
	}
	nk_menu_end(ctx);
	return action;
}

launcher_command launcher_menu(publisher_gui_renderer *render, float row,
	const launcher_controls &controls)
{
	const menu_item file[] = {
		{"Refresh channels    F5", LAUNCHER_REFRESH, controls.refresh},
		{"Open game folder", LAUNCHER_GAME_FOLDER,
			controls.game_folder},
		{"Open launcher settings folder", LAUNCHER_SETTINGS_FOLDER},
		{"Exit    Alt+F4", LAUNCHER_EXIT}
	};
	const menu_item game[] = {
		{"Play", LAUNCHER_PLAY, controls.play},
		{controls.cached ? "Switch" : "Update", LAUNCHER_UPDATE,
			controls.update},
		{"Repair installation", LAUNCHER_REPAIR, controls.repair},
		{"Check for Sweet Tea files...", LAUNCHER_MIGRATE,
			controls.migrate},
		{"Discard pending update...", LAUNCHER_DISCARD,
			controls.discard}
	};
	const menu_item options[] = {
		{"Preferences...", LAUNCHER_PREFERENCES, controls.preferences},
		{"Overlays...", LAUNCHER_OVERLAYS, controls.preferences}
	};
	const menu_item help[] = {
		{"Launcher documentation", LAUNCHER_DOCUMENTATION},
		{"Release notes", LAUNCHER_NOTES},
		{"Report an issue", LAUNCHER_ISSUES},
		{"View Log", LAUNCHER_VIEW_LOG},
		{"View source on GitHub", LAUNCHER_SOURCE},
		{"Check for updates...", LAUNCHER_CHECK, controls.check},
		{"About Sweet Tea", LAUNCHER_ABOUT}
	};
	auto *ctx = &render->context;
	float scale = render->scale;
	const float widths[] = {50 * scale, 64 * scale, 80 * scale, 56 * scale};
	nk_layout_row(ctx, NK_STATIC, row, 4, widths);
	const launcher_command actions[] = {
		dropdown(render, row, "File", 270, file, SDL_arraysize(file)),
		dropdown(render, row, "Game", 234, game, SDL_arraysize(game)),
		dropdown(render, row, "Options", 170, options,
			SDL_arraysize(options)),
		dropdown(render, row, "Help", 230, help, SDL_arraysize(help))
	};
	for (auto action : actions)
		if (action != LAUNCHER_NONE)
			return action;
	return LAUNCHER_NONE;
}

#define LAUNCHER_REPOSITORY "https://github.com/Thunderspies/publisher"

void launcher_open_link(publisher_gui_renderer *render, launcher_command action)
{
	const char *url;
	switch (action) {
	case LAUNCHER_DOCUMENTATION:
		url = LAUNCHER_REPOSITORY "/blob/master/docs/launcher.md";
		break;
	case LAUNCHER_NOTES:
		url = LAUNCHER_REPOSITORY "/releases/tag/v"
			PUBLISHER_LAUNCHER_VERSION;
		break;
	case LAUNCHER_ISSUES:
		url = LAUNCHER_REPOSITORY "/issues/new";
		break;
	case LAUNCHER_SOURCE:
		url = LAUNCHER_REPOSITORY;
		break;
	case LAUNCHER_CHECK:
		url = LAUNCHER_REPOSITORY "/releases/latest";
		break;
	default:
		return;
	}
	if (!SDL_OpenURL(url))
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
			"Cannot open browser", url, render->window);
}

void launcher_open_folder(publisher_gui_renderer *render, const char *path)
{
	SDL_PathInfo info = {};
	if (!path || !SDL_GetPathInfo(path, &info) ||
	    info.type != SDL_PATHTYPE_DIRECTORY || !SDL_OpenURL(path))
		SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR,
			"Cannot open folder", path ? path : SDL_GetError(),
			render->window);
}

bool launcher_open_log(const char *path, bool (*open)(const char *))
{
	SDL_PathInfo info = {};
	return path && SDL_GetPathInfo(path, &info) &&
		info.type == SDL_PATHTYPE_FILE && open(path);
}
