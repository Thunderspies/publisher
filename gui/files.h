#ifndef PUBLISHER_GUI_FILES_H
#define PUBLISHER_GUI_FILES_H

#include <publisher/publisher.h>

/* Resolve the chosen source root. Owned paths use UTF-8 and free(). */
publisher_status gui_files_root(const char *path, char **out,
	publisher_error *error);
/* Resolve a possibly missing output path and reject either containment
	* direction with source. This function does not create directories.
	*/
publisher_status gui_files_separate(const char *source, const char *path,
	char **out, publisher_error *error);

/* Resolve an explicit logical name or derive the default without I/O.
	* The default strips the conventional source data/ prefix; an explicit
	* reviewed name overrides it. The source path must be safe.
	* Failure clears required *out; success owns a free()-released string.
	*/
publisher_status gui_files_name(const char *relative,
	char **out, publisher_error *error,
	const char *reviewed_name = nullptr);
/* Validate a source and its reviewed name. Name/path outputs are required,
	* cleared on failure and released with free().
	*/
publisher_status gui_files_capture_source(const char *root,
	const char *relative, char **path,
	char **name, publisher_error *error,
	const char *reviewed_name = nullptr);

/* Convert a native chosen file to a validated source-relative path. */
publisher_status gui_files_relative(const char *root, const char *chosen,
	char **out, publisher_error *error);
/* Choose an unused Documents workspace path without creating it. */
publisher_status gui_files_default_workspace(const char *documents,
	const char *source, char **out, publisher_error *error);
/* Suggest the first unused repo-N alias and managed directory, without
	* writing files. out holds at least 65 bytes and clears on failure. */
publisher_status gui_files_repository_name(const char *workspace,
	const publisher_repository_connections *connections, char out[65],
	publisher_error *error);

#endif
