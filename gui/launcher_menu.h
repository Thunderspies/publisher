#ifndef PUBLISHER_LAUNCHER_MENU_H
#define PUBLISHER_LAUNCHER_MENU_H

#include <stddef.h>

struct publisher_gui_renderer;

enum launcher_command {
	LAUNCHER_NONE,
	LAUNCHER_REFRESH,
	LAUNCHER_GAME_FOLDER,
	LAUNCHER_SETTINGS_FOLDER,
	LAUNCHER_EXIT,
	LAUNCHER_PLAY,
	LAUNCHER_UPDATE,
	LAUNCHER_REPAIR,
	LAUNCHER_DISCARD,
	LAUNCHER_MIGRATE,
	LAUNCHER_PREFERENCES,
	LAUNCHER_OVERLAYS,
	LAUNCHER_DOCUMENTATION,
	LAUNCHER_NOTES,
	LAUNCHER_ISSUES,
	LAUNCHER_VIEW_LOG,
	LAUNCHER_SOURCE,
	LAUNCHER_CHECK,
	LAUNCHER_ABOUT
};

struct launcher_controls {
	size_t selected;
	bool refresh;
	bool game_folder;
	bool play;
	bool update;
	bool repair;
	bool discard;
	bool migrate;
	bool preferences;
	bool check;
	bool cached;
};

launcher_command launcher_menu(publisher_gui_renderer *render, float row,
	const launcher_controls &controls);
void launcher_open_link(publisher_gui_renderer *render,
	launcher_command action);
bool launcher_open_log(const char *path, bool (*open)(const char *));
void launcher_open_folder(publisher_gui_renderer *render, const char *path);

#endif
