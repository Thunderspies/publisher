#ifndef PUBLISHER_INTERNAL_H
#define PUBLISHER_INTERNAL_H

#include <publisher/publisher.h>
#include "workspace.h"
#include <yyjson.h>
#include <stddef.h>
#include <stdint.h>

#define PX_HEADER_LIMIT (16u * 1024u * 1024u)
#define PX_METADATA_LIMIT (16u * 1024u * 1024u)
#define PX_RELEASE_LIMIT (256u * 1024u * 1024u)
#define PX_ARGUMENT_LIMIT 4096u
#define PX_CHUNK_SIZE (256u * 1024u)

struct publisher_buffer {
	unsigned char *data;
	size_t size;
};

struct publisher_strings {
	char **items;
	size_t count;
};

struct publisher_selections {
	publisher_selection *items;
	size_t count;
};

struct publisher_changes {
	publisher_change *items;
	size_t count;
};

struct publisher_channels {
	publisher_channel *items;
	publisher_channel_display **displays;
	size_t count;
};

struct publisher_launch_settings {
	publisher_launch_info info;
};

struct publisher_repository_versions {
	publisher_repository_version *items;
	bool *wip;
	size_t count;
};

struct publisher_repository_connections {
	publisher_repository_connection *items;
	size_t count;
};

struct px_workspace_repository_path {
	char *value;
	px_workspace_repository_path *next;
};

struct publisher_workspace {
	struct sqlite3 *db;
	char *path;
	char *files;
	char *releases;
	publisher_repository_connections *repositories;
	px_workspace_repository_path *repository_paths;
	int active;
};

/* Allocation and filesystem helpers return owned strings/buffers. Location
	* reads append an uncounted NUL. Existing unsafe paths are errors. */
publisher_status px_native_repository(const char *repository, char **out,
	publisher_error *error);
void px_log_file(publisher_status status, const char *operation,
	const char *path, int code, bool win32 = false);
void px_diagnostic_location(const char *location, char out[193]);
bool px_logging();
void px_deliver(const publisher_diagnostic *event);
void px_log(const char *level, const char *operation, const char *reason,
	publisher_status status, const char *location = NULL,
	const char *domain = "publisher", int code = 0, long http = 0,
	const char *resource = NULL, const char *version = NULL,
	size_t repositories = 0);

publisher_status px_fail(
	publisher_error *error, publisher_status status, const char *message);
void px_clear(publisher_error *error);
publisher_status px_progress(publisher_progress_fn callback, void *state,
	const char *phase, const char *path, uint64_t completed, uint64_t total,
	publisher_error *error);
void px_error_context(publisher_error *error, const char *operation,
	const char *location);
size_t px_utf8_prefix(const char *text, size_t limit);
char *px_strdup(const char *text);
char *px_join(const char *left, const char *right);
/* Return an owned relative suffix, or NULL when path is outside root. */
publisher_status px_relative_path(const char *path, const char *root,
	char **out, publisher_error *error);
publisher_status px_absolute(const char *path, char **out,
	publisher_error *error);
/* Resolve a chosen directory, including an absent tail for creation. */
publisher_status px_directory_path(const char *path, char **out,
	publisher_error *error);
#ifdef _WIN32
bool px_wine_host_paths(void);
publisher_status px_wine_host_path(const char *path, char **out,
	publisher_error *error);
#endif
publisher_status px_mkdirs(const char *path, publisher_error *error);
publisher_status px_inspect(const char *path, int directory,
	publisher_error *error);
int px_archive_name(const char *name);
publisher_status px_read_location(const char *root, const char *relative,
	size_t limit, publisher_progress_fn progress, void *state,
	publisher_buffer **out, publisher_error *error);
publisher_status px_read_file(const char *path, size_t limit,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	publisher_error *error);
publisher_status px_write(const char *path, const void *data, size_t size,
	int replace, publisher_progress_fn progress, void *state,
	publisher_error *error);
publisher_status px_remove(const char *path, publisher_error *error);
publisher_status px_list(
	const char *path, publisher_strings **out, publisher_error *error);
publisher_status px_source_stat(
	const char *path, char observation[256], publisher_error *error);
int px_unix_time_ms(int64_t *milliseconds);
/* Native regular-file modification time, as Unix seconds plus nanoseconds. */
publisher_status px_file_mtime(const char *path, int64_t *seconds,
	uint32_t *nanoseconds, publisher_error *error);
publisher_status px_hash(
	const void *data, size_t size, char out[65], publisher_error *error);
int px_identifier(const char *name);
/* Request identifiers use the wire grammar unchanged; failures explain it. */
publisher_status px_check_identifier(const char *name, const char *kind,
	publisher_error *error);
int px_recipe_valid(const publisher_header_recipe *recipe);
int px_digest_decode(const char *hex, unsigned char out[32]);

/* Capture stores shared content objects and canonical metadata, then
	* returns its decoded version. Source reads remain bounded and stable.
	* */
publisher_status px_capture(const char *files_root, const char *source,
	const char *name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error);

publisher_status px_named_documents(const char *root, const char *child,
	const char *extension,
	publisher_strings **out, publisher_error *error);
publisher_status px_repository_record(const char *root, bool wip,
	const publisher_file_info *info, publisher_error *error);

/* Serialize channel mutations and in-place snapshot edits on this host. */
struct px_release_lock {
	intptr_t handle;
	bool held;
};
publisher_status px_lock_releases(const char *root, px_release_lock *lock,
	publisher_error *error);
void px_unlock_releases(px_release_lock *lock);
/* Publish the ordered selections of a decoded canonical JSON release. */
publisher_status px_write_snapshot(const char *release_root,
	const publisher_release *release, int replace,
	publisher_progress_fn progress, void *state, publisher_error *error);

#endif
