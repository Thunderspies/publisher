#ifndef PUBLISHER_GUI_MODEL_H
#define PUBLISHER_GUI_MODEL_H

#include "arguments.h"
#include "controller.h"

/* Display-only owned visual lines. Field kinds refer to the original
	* manifest entry/argument at index, so copying never uses escaped text.
	* TEXT has no source field. Cache generation identifies the loaded
	* manifest; width/font/page are renderer-owned invalidation keys.
	*/
enum gui_release_line_kind {
	GUI_RELEASE_LINE_TEXT,
	GUI_RELEASE_LINE_DESTINATION, GUI_RELEASE_LINE_VERSION,
	GUI_RELEASE_LINE_ENTRYPOINT, GUI_RELEASE_LINE_ARGUMENT
};

struct gui_release_line {
	char *text;
	size_t index;
	gui_release_line_kind kind;
};

/* Main-thread-only release inspection state. Zero initialization is
	* sufficient. workspace/name and manifest are owned. A selected target
	* is independent of table order and worker snapshot lifetime. page is
	* Files=0 or Launch=1 and survives target changes within one workspace.
	* loading describes the outstanding request, even if superseded;
	* pending describes a desired request waiting to start. An error or
	* cancellation is terminal until explicit selection with reload=1.
	*/
struct gui_release_inspector {
	char *workspace;
	char *name;
	publisher_release *manifest;
	uint64_t generation;
	uint64_t inflight_generation;
	uint64_t loaded_generation;
	int pending;
	int loading;
	int cancelled;
	publisher_error error;
	int page;
	gui_release_line *lines;
	size_t count;
	size_t capacity;
	float lines_width;
	const void *lines_font;
	int lines_page;
	uint64_t lines_generation;
};

/* Copy a nonempty workspace/name atomically. A new target or reload
	* advances generation; selecting the same target without reload is a
	* no-op, including after failure. New targets release their old manifest
	* and lines; same-target reload retains them until completion succeeds.
	* Actual workspace changes reset page. Failure leaves all state intact.
	*/
publisher_status gui_release_inspector_select(gui_release_inspector *state,
	const char *workspace, const char *name, int reload,
	publisher_error *error);
/* Start pending work only when no request is outstanding. Returns its
	* nonzero generation, or zero without changing state if not startable.
	*/
uint64_t gui_release_inspector_started(gui_release_inspector *state);
/* Complete the outstanding generation, clearing its loading flag even
	* when superseded. Only a matching desired workspace/name/generation
	* accepts the result (return one). Success consumes/clears *transfer;
	* stale/failing results remain caller-owned. Success requires a matching
	* non-NULL manifest. Failures retain a same-target cached handle and
	* record a terminal error. Inputs are borrowed through return.
	*/
int gui_release_inspector_complete(gui_release_inspector *state,
	const char *workspace, const char *name, uint64_t generation,
	publisher_status status, const publisher_error *error,
	publisher_release **transfer);
/* Cancel the desired target, invalidate late results and stop pending
	* work. A running request remains loading until its completion arrives.
	* The caller separately requests worker cancellation when appropriate.
	*/
void gui_release_inspector_cancel(gui_release_inspector *state);
/* Clear a confirmed missing matching target, preserving workspace/page
	* and recording a NOT_FOUND notice. Returns one when removed; unrelated
	* keys leave all state untouched.
	*/
int gui_release_inspector_remove(gui_release_inspector *state,
	const char *workspace, const char *name);
/* Release every owned line and invalidate cache keys, preserving state. */
void gui_release_inspector_lines_clear(gui_release_inspector *state);
/* Append one copied display substring. text is required, length may be
	* zero, embedded NUL is invalid. Failure preserves the current cache.
	*/
publisher_status gui_release_inspector_line_add(gui_release_inspector *state,
	gui_release_line_kind kind, size_t index, const char *text,
	size_t length);
/* Teardown: release lines before manifest, then reset every field. */
void gui_release_inspector_clear(gui_release_inspector *state);

/* Session-only key sets. Keys are copied and compared byte-for-byte; table
	* ordering and filtering never change membership. Zero initialization is
	* sufficient. Free accepts an empty set and clears all fields. */
struct gui_keys {
	char **items;
	size_t count;
	size_t capacity;
	char **slots;
	size_t slot_capacity;
};

int gui_keys_contains(const gui_keys *keys, const char *key);
publisher_status gui_keys_add(gui_keys *keys, const char *key);
void gui_keys_remove(gui_keys *keys, const char *key);
publisher_status gui_keys_toggle(gui_keys *keys, const char *key);
void gui_keys_clear(gui_keys *keys);
size_t gui_keys_hidden(const gui_keys *keys, const char *const *visible,
	size_t count);
/* Inclusive range selection in current visible order; additive zero
	* replaces membership, one preserves hidden/cross-folder selections.
	* Missing endpoints reject without changing the set. */
publisher_status gui_keys_range(gui_keys *keys, const char *const *visible,
	size_t count, const char *anchor, const char *target, int additive);
/* ASCII case-insensitive substrings; UTF-8 bytes remain intact. */
int gui_filter_matches(const char *value, const char *filter);
/* Allocated unambiguous name/version key; caller releases with free(). */
char *gui_version_key(const char *name, const char *version);
/* Display metadata hash starting at character 65, initially 12 characters.
	* Extend against distinct colliding peers; out holds 65 bytes.
	* Only display markers are abbreviated; operations keep full IDs. */
void gui_version_marker(const char *version, const char *const *peers,
	size_t count, char out[65]);

/* Owned review rows. Source names are copied and unique; adding an existing
	* source preserves its reviewed options. Remove preserves other rows.
	* Zero initialization is sufficient; clear resets the whole collection.
	*/
struct gui_additions {
	gui_add_request *items;
	size_t count;
	size_t capacity;
};

int gui_additions_contains(const gui_additions *additions, const char *source);
publisher_status gui_additions_add(gui_additions *additions,
	const char *source, publisher_compression_policy compression,
	gui_header_policy header_policy = GUI_HEADER_AUTO,
	const char *name = nullptr);
publisher_status gui_additions_set_name(gui_additions *additions,
	size_t index, const char *name);
void gui_additions_remove(gui_additions *additions, const char *source);
void gui_additions_clear(gui_additions *additions);

/* Owned complete membership of one HOGG removal confirmation. */
struct gui_archive_removal {
	char *archive;
	gui_selection_request *members;
	size_t count;
};

publisher_status gui_archive_removal_set(gui_archive_removal *removal,
	const publisher_selections *selections, const char *archive);
void gui_archive_removal_clear(gui_archive_removal *removal);

struct gui_review {
	char *workspace;
	char *name;
	uint64_t revision;
	int valid;
};

publisher_status gui_review_set(gui_review *review, const char *workspace,
	const char *name, uint64_t revision);
int gui_review_matches(const gui_review *review, const char *workspace,
	const char *name, uint64_t revision);
void gui_review_clear(gui_review *review);

struct gui_activity_item {
	char *label;
	char *capture_name;
	publisher_compression_policy compression;
	gui_header_policy header_policy;
	int wip;
	gui_add_state state;
	int attempted;
	publisher_error error;
};

struct gui_activity_record {
	gui_command command;
	int repository_created;
	int publication_completed;
	publisher_status status;
	publisher_error error;
	publisher_error refresh_error;
	char *source;
	char *workspace;
	char *repository;
	char *target;
	gui_activity_item *items;
	size_t count;
	uint64_t verified_local_count;
	uint64_t verified_external_count;
};

struct gui_activity {
	gui_activity_record *records;
	size_t count;
};

/* Retain compact owned outcomes, not library snapshots. request supplies the
	* submitted target; snapshot supplies the completed context and results.
	* Inputs may be freed after return. Failure leaves the log unchanged. */
publisher_status gui_activity_append(gui_activity *activity,
	const gui_request *request, const gui_snapshot *snapshot);
int gui_activity_can_retry(const gui_activity_record *record,
	const char *source, const char *workspace, const char *repository);
/* Copies failed/unattempted Add rows with their original reviewed options.
	* Rejected preflight inputs count as failed. No captures or selections
	* occur here. Matching context is required before retry submission.
	* out must be an empty collection; failures leave it empty.
	*/
publisher_status gui_activity_retry_additions(const gui_activity_record *record,
	const char *source, const char *workspace, const char *repository,
	gui_additions *out);
void gui_activity_clear(gui_activity *activity);

#endif
