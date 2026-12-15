#ifndef PUBLISHER_LAUNCHER_UPDATE_WINDOWS_H
#define PUBLISHER_LAUNCHER_UPDATE_WINDOWS_H

#include <publisher/publisher.h>
#include <stdio.h>

struct launcher_update_file {
	wchar_t application[260];
	wchar_t token[17];
	wchar_t path[260];
};

/* The caller closes the binary read/write stream before running or discarding
	* the executable. The file starts empty and is owned by the update. */
publisher_status launcher_update_stage(launcher_update_file *file,
	FILE **stream, publisher_error *error);
publisher_status launcher_update_run(launcher_update_file *file,
	publisher_error *error);
void launcher_update_cleanup();
void launcher_update_discard(launcher_update_file *file);

#endif
