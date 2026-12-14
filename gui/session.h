#ifndef PUBLISHER_GUI_SESSION_H
#define PUBLISHER_GUI_SESSION_H

#include <publisher/publisher.h>

enum { GUI_SESSION_PATH_CAPACITY = 65536 };

struct gui_session {
	char *workspace;
	char *source;
};

/* Initialize owned sessions to zero; clear accepts NULL. Load replaces out
	* and leaves it empty on failure. Paths are absolute native UTF-8;
	* those directories need not currently exist.
	*/
void gui_session_clear(gui_session *session);
publisher_status gui_session_load(const char *path, gui_session *out,
	publisher_error *error);
/* Save atomically replaces the record without touching source/workspace.
	* Settings must be outside the source directory. Inputs are borrowed.
	*/
publisher_status gui_session_save(const char *path,
	const gui_session *session, publisher_error *error);
/* Returns a malloc-owned path in the platform's Publisher preferences dir. */
publisher_status gui_session_default_path(char **out, publisher_error *error);

#endif
