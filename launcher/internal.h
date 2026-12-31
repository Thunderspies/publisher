#ifndef PUBLISHER_LAUNCHER_INTERNAL_H
#define PUBLISHER_LAUNCHER_INTERNAL_H

#include "../src/low_level.hpp"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum pl_source_kind {
	PL_SOURCE_AUTO,
	PL_SOURCE_CHANNEL,
	PL_SOURCE_SNAPSHOT
};

/* Zero index means an unqualified alias. Direct sources use AUTO. */
struct pl_overlay {
	pl_source_kind kind;
	size_t index;
	char alias[65];
	char source_digest[65];
	const char *source;
	const char *release_root;
};

struct pl_overlay_set {
	char **indexes;
	size_t index_count;
	pl_overlay *items;
	size_t count;
};

publisher_status pl_overlay_digest(const pl_overlay_set *set, char out[65],
	publisher_error *error);

struct pl_channel_cache {
	char key[65];
	char scope[65];
	const char *alias;
};

typedef void (*pl_work_progress_fn)(uint64_t completed, uint64_t total,
	void *state);

/* Private installer inputs are borrowed for the duration of install. */
struct pl_options {
	const char *source;
	const char *install;
	const char *release_root;
	const char *const *repositories;
	size_t repository_count;
	publisher_progress_fn progress;
	void *state;
	size_t jobs;
	bool repair = false;
	pl_source_kind source_kind = PL_SOURCE_AUTO;
	bool retain_channels = false;
	bool offline = false;
	const char *retained_key = NULL;
	const pl_channel_cache *channel_cache = NULL;
	/* Optional overall progress, reported by the calling thread. */
	pl_work_progress_fn work_progress = NULL;
	/* Optional read-only root for legacy PIGG donors. */
	const char *legacy_install = NULL;
	bool skip_install_piggs = false;
	/* Explicit permission to migrate the initial install in place. */
	bool adopt_legacy = false;
	const pl_overlay_set *overlays = NULL;
	/* Trailing shared roots follow all selected channel roots. */
	size_t shared_repository_count = 0;
	bool disable_view_recovery = false;
};

publisher_status pl_select_channel_cache(pl_options *options,
	const char *const *indexes, size_t count, const char *alias,
	pl_channel_cache *cache, publisher_error *error);
bool pl_source_unavailable(publisher_status status,
	const publisher_error *error);
publisher_status pl_retention_key(const char *const *indexes, size_t count,
	const char *channel, const char *release_root, char out[65],
	publisher_error *error);

enum { PL_DEFAULT_JOBS = 4, PL_MAX_JOBS = 16 };

struct pl_result {
	char release[65];
	size_t files;
	size_t archives;
	bool cached;
};

publisher_status pl_check_archive_space(const char *path, uint64_t reserved,
	uint64_t growth, uint64_t metadata, uint64_t available, bool retry,
	publisher_error *error);

/* Installs one complete target. Failure can leave an incomplete installation;
	* the private ownership journal permits a later explicit retry. */
publisher_status pl_install(const pl_options *options, pl_result *out,
	publisher_error *error);
publisher_status pl_discard_pending(const pl_options *options,
	publisher_error *error);

struct pl_play_record {
	char *channel;
	char *display_name;
	char release[65];
	char source_digest[65];
	char generation[256];
	int has_entrypoint;
	char overlay_digest[65];
};

/* Record the selected channel only after a successful verified install. */
publisher_status pl_update(const pl_options *options, const char *channel,
	const char *display_name, pl_result *out, publisher_error *error,
	pl_play_record *play = NULL);
publisher_status pl_play_source_digest(const char *source, char out[65],
	publisher_error *error);
/* Output strings are owned. No matching complete record returns NOT_FOUND. */
publisher_status pl_read_play(const char *install, pl_play_record *out,
	publisher_error *error, bool *pending = nullptr);
void pl_play_record_free(pl_play_record *record);
/* Recheck the expected installation and launch its verified entrypoint. */
publisher_status pl_play(const char *install, const pl_play_record *expected,
	const char *const *arguments, size_t argument_count,
	const char *wine_runner, publisher_progress_fn progress, void *state,
	publisher_error *error);

struct pl_fs;

/* Direct document locations accept HTTP(S) or native paths. Output is owned. */
publisher_status pl_read_source(const pl_options *options,
	publisher_release **out, publisher_error *error,
	char selected_release[65] = NULL, pl_fs *retention = NULL,
	char selected_digest[65] = NULL);

struct pl_index_entry {
	char *name;
	char *location;
	size_t index_order;
	char source_digest[65] = {};
	const char **repositories = NULL;
	size_t repository_count = 0;
};

struct pl_index {
	const char **repositories;
	size_t repository_count;
	pl_index_entry *channels;
	size_t channel_count;
	pl_index_entry *snapshots;
	size_t snapshot_count;
};

/* Resolves each catalog's locations without fetching the entries. Repositories
	* retain lookup order. The first catalog supplies each alias within its
	* kind. The caller releases the output with pl_index_free. */
publisher_status pl_read_indexes(const char *const *locations, size_t count,
	publisher_progress_fn progress, void *state, pl_index *out,
	publisher_error *error, bool *unavailable = NULL);
void pl_index_free(pl_index *index);
/* The caller frees only the returned array. The strings are borrowed. */
publisher_status pl_index_repositories(const pl_index *index,
	const pl_index_entry *entry, const char *const *explicit_roots,
	size_t explicit_count, const char ***out, size_t *count,
	publisher_error *error);
publisher_status pl_read_retained_channels(const char *install,
	const char *const *indexes, size_t count, pl_index *out,
	publisher_error *error);

/* Native operations retain directory identities and reject link traversal.
	* stat kinds: absent=0, regular=1, directory=2. Paths are root-relative.
	* Returned streams and allocated strings belong to the caller. */
struct pl_fs;
constexpr char pl_private_directory[] = ".launcher";
int pl_relative(const char *path);
publisher_status pl_fs_resolve_destination(pl_fs *fs, const char *path,
	char **out, publisher_error *error);
publisher_status pl_fs_open(const char *path, int create, pl_fs **out,
	publisher_error *error);
/* Resolve the user-selected installation path before opening its root. */
publisher_status pl_fs_open_install(const char *path, int create, pl_fs **out,
	publisher_error *error);
publisher_status pl_fs_open_sidecar(const char *path, int create, pl_fs **out,
	publisher_error *error);
void pl_fs_close(pl_fs **fs);
const char *pl_fs_path(pl_fs *fs);
#ifndef _WIN32
int pl_fs_descriptor(pl_fs *fs);
#endif
publisher_status pl_fs_identity(pl_fs *fs, char out[128],
	publisher_error *error);
publisher_status pl_fs_validate(pl_fs *fs, publisher_error *error);
publisher_status pl_fs_same_volume(pl_fs *a, pl_fs *b,
	publisher_error *error);
publisher_status pl_fs_lock(pl_fs *fs, publisher_error *error, int create = 1);
publisher_status pl_fs_stat(pl_fs *fs, const char *path, int *kind,
	uint64_t *size, publisher_error *error);
publisher_status pl_fs_mkdirs(pl_fs *fs, const char *path,
	publisher_error *error);
/* Create one directory; existing safe directories return created=0. */
publisher_status pl_fs_mkdir(pl_fs *fs, const char *path, int *created,
	publisher_error *error);
publisher_status pl_fs_read(pl_fs *fs, const char *path, FILE **out,
	publisher_error *error);
/* On Windows also deny writes and replacement until the stream is closed. */
publisher_status pl_fs_read_stable(pl_fs *fs, const char *path, FILE **out,
	publisher_error *error);
/* If supported, deny content writes while allowing rename. Close after the
 * destination observation. NULL leaves the caller responsible for rehashing. */
FILE *pl_fs_guard_rename(pl_fs *fs, const char *path);
publisher_status pl_fs_write(pl_fs *fs, const char *path, int exclusive,
	FILE **out, publisher_error *error);
/* Open an existing singly-linked file for update without truncating it.
 * Require the native identity obtained at reservation. The caller closes
 * the returned stream.
 */
publisher_status pl_fs_update(pl_fs *fs, const char *path,
	const char *identity, FILE **out, uint64_t *size,
	publisher_error *error);
publisher_status pl_fs_move(pl_fs *from, const char *source, pl_fs *to,
	const char *dest, publisher_error *error);
publisher_status pl_fs_replace(pl_fs *from, const char *source, pl_fs *to,
	const char *dest, publisher_error *error);
/* Keep parent alive through external native-path users such as Piggle. */
publisher_status pl_fs_pin(pl_fs *fs, const char *path, int createparents,
	pl_fs **parent, char **absolute, publisher_error *error);
publisher_status pl_fs_remove(pl_fs *fs, const char *path, int directory,
	publisher_error *error);
publisher_status pl_fs_flush(pl_fs *fs, publisher_error *error);
publisher_status pl_file_flush(FILE *file, publisher_error *error);
publisher_status pl_fs_empty(pl_fs *fs, const char *path, int *empty,
	publisher_error *error);
publisher_status pl_fs_list(pl_fs *fs, const char *path,
	int (*visit)(const char *name, int kind, void *state), void *state,
	publisher_error *error);
publisher_status pl_fs_spell(pl_fs *fs, const char *path, char **out,
	publisher_error *error);

struct pl_archive_file {
	const publisher_file_info *info;
	/* Set when this payload was verified and its observed file matches. */
	bool payload_verified = false;
};

publisher_status pl_spawn(pl_fs *root, const char *executable, FILE *verified,
	const char *const *arguments, const char *wine_runner,
	publisher_error *error);

/* Acquired streams are verified, rewound, and owned by the archive caller. */
typedef publisher_status (*pl_payload_fn)(const pl_archive_file *file,
	FILE **payload, FILE **header, void *state, publisher_error *error);

struct pl_archive_source;
/* Owns a pinned archive and its index. Close after workers join. */
publisher_status pl_archive_source_open(pl_fs *fs, const char *path,
	pl_archive_source **out, publisher_error *error, bool pigg = false);
/* Borrows the source and returns owned, verified streams. */
publisher_status pl_archive_source_extract(pl_archive_source *source,
	const publisher_file_info *info, FILE **payload, FILE **header,
	publisher_progress_fn progress, void *state, publisher_error *error);
/* Checks stored entry metadata without reading or verifying the payload. */
publisher_status pl_archive_source_probe(pl_archive_source *source,
	const publisher_file_info *info, publisher_error *error);
publisher_status pl_archive_source_close(pl_archive_source **source,
	publisher_error *error);

publisher_status pl_archive_extract(pl_fs *fs, const char *path,
	const publisher_file_info *info, FILE **payload, FILE **header,
	publisher_progress_fn progress, void *state, publisher_error *error);
/* Verify inventory on the caller, with payload work on up to jobs threads.
 * Progress is delivered on the caller and may cancel verification.
 */
publisher_status pl_archive_verify(pl_fs *fs, const char *path,
	const pl_archive_file *files, size_t count,
	publisher_progress_fn progress, void *state, publisher_error *error,
	size_t jobs = 1);
struct pl_archive_write {
	const pl_archive_file *file;
	bool replace;
	bool bad_payload = false;
};

struct pl_archive_edits {
	pl_archive_write *writes;
	size_t write_count;
	char **removals;
	size_t removal_count;
};

/* Plan against a verified listing. Writes borrow files; removals own names.
	* Integrity errors allow a rebuild. After replaying eligible redo, return
	* recovered and let the caller refresh the file observation and replan.
	* The caller releases the plan, including on failure. */
publisher_status pl_archive_plan_edits(pl_fs *fs, const char *path,
	const pl_archive_file *files, size_t count, pl_archive_edits *edits,
	bool recover, bool *recovered, publisher_progress_fn progress,
	void *state, publisher_error *error, bool repair = false,
	size_t jobs = 1);
void pl_archive_edits_free(pl_archive_edits *edits);
/* Remove obsolete entries, then apply verified writes from a private stage.
	* Deletion-only plans need no stage. Validate the anchored destination
	* after opening and before each commit, passing the number of edits
	* committed by this call. Failure can leave earlier edits committed. */
typedef publisher_status (*pl_archive_validate_fn)(void *, size_t,
	publisher_error *);
publisher_status pl_archive_apply_edits(pl_fs *fs, const char *path,
	pl_fs *staging, const char *staged, const pl_archive_edits *edits,
	pl_archive_validate_fn validate, void *validate_state,
	publisher_progress_fn progress, void *state, publisher_error *error);

/* Begin a private HOGG with room for exactly count entries. The caller
	* owns the returned stage, keeps fs alive, and serializes stage calls.
	* Begin clears out on failure. Append borrows metadata and acquires
	* exact, verified streams using the callback above.
	* Finish publishes to path once all entries were appended. Finish and
	* abort consume the stage and clear the pointer even on failure. */
struct pl_archive_stage;
publisher_status pl_archive_stage_begin(pl_fs *fs, const char *path,
	size_t count, pl_archive_stage **out, publisher_error *error);
publisher_status pl_archive_stage_append(pl_archive_stage *stage,
	const pl_archive_file *file, pl_payload_fn acquire, void *acquire_state,
	publisher_progress_fn progress, void *state, publisher_error *error,
	bool announce = true);
publisher_status pl_archive_stage_finish(pl_archive_stage **stage,
	publisher_error *error);
void pl_archive_stage_abort(pl_archive_stage **stage);

#ifdef PL_PIGGLE_SESSION
struct pl_archive_session;
struct pl_archive_reader;
/* Visit indexed PIGG metadata. The name is borrowed during the callback. */
publisher_status pl_archive_source_list(pl_archive_source *source,
	publisher_status (*visit)(const char *name, uint64_t size,
		uint64_t compressed_size, void *state, publisher_error *error),
	void *state, publisher_error *error);
/* Locate an exact installed descriptor. Cached header is optional and owned
 * by the caller. Reader handles borrow the source or session until closed.
 */
publisher_status pl_archive_source_locate(pl_archive_source *source,
	const publisher_file_info *info, uint32_t *slot,
	unsigned char **header, publisher_error *error);
publisher_status pl_archive_source_reader_open(pl_archive_source *source,
	const publisher_file_info *info, uint64_t start,
	pl_archive_reader **out, publisher_error *error,
	uint32_t slot = UINT32_MAX);
publisher_status pl_archive_session_original_reader(pl_archive_session *session,
	uint32_t slot, uint64_t start, pl_archive_reader **out,
	publisher_error *error);
publisher_status pl_archive_reader_read(void *reader, unsigned char *data,
	size_t capacity, size_t *bytes, publisher_error *error);
publisher_status pl_archive_reader_close(pl_archive_reader **reader,
	publisher_error *error);
publisher_status pl_archive_session_seed(pl_fs *fs, const char *path,
	size_t count, publisher_error *error);
publisher_status pl_archive_session_open(pl_fs *fs, const char *path,
	const uint8_t id[16], const pl_archive_edits *edits,
	const pl_archive_write *writes, size_t count,
	pl_archive_session **out, size_t *completed, uint64_t *partial,
	publisher_error *error, bool retain = false);
#ifdef PL_PIGGLE_RETENTION
enum pl_view_action { PL_VIEW_SAVE, PL_VIEW_PREPARE, PL_VIEW_FORGET };
publisher_status pl_archive_check_replacement(pl_fs *fs, const char *path,
	publisher_error *error);
publisher_status pl_archive_verify_prepared(pl_fs *fs, const char *path,
	const uint8_t id[16], pl_archive_file *files, size_t count,
	publisher_progress_fn progress, void *state, bool *retained,
	publisher_error *error, bool reuse_payloads = false);
publisher_status pl_archive_view(pl_fs *fs, const char *path, pl_fs *cache,
	const char *name, pl_view_action action, const uint8_t *id,
	bool *available, publisher_error *error);
#endif
void pl_archive_session_watch_writes(pl_archive_session *session,
	void (*observe)(void *state, bool after), void *state);
publisher_status pl_archive_session_measure(pl_archive_session *session,
	uint64_t *growth, uint64_t *relocated, uint64_t *metadata,
	publisher_error *error);
publisher_status pl_archive_session_checkpoint(pl_archive_session *session,
	publisher_error *error);
publisher_status pl_archive_session_append(pl_archive_session *session,
	size_t payload_index, const pl_archive_file *file,
	px_payload_read_fn read, void *reader,
	unsigned char *header, bool derive_header, bool validate, bool repair,
	uint64_t *partial,
	publisher_progress_fn progress, void *state, publisher_error *error);
publisher_status pl_archive_session_prepare(pl_archive_session **session,
	publisher_error *error);
void pl_archive_session_close(pl_archive_session **session);
publisher_status pl_archive_session_inspect(pl_fs *fs,
	const char *path, const uint8_t id[16], bool *prepared, bool *stable,
	publisher_error *error);
publisher_status pl_archive_session_apply(pl_fs *fs, const char *path,
	const uint8_t id[16], publisher_error *error);
publisher_status pl_archive_session_discard(pl_fs *fs, const char *path,
	const uint8_t id[16], publisher_error *error);
#endif

publisher_status pl_archive_build(pl_fs *fs, const char *path,
	const pl_archive_file *files, size_t count,
	pl_payload_fn acquire, void *acquire_state,
	publisher_progress_fn progress, void *state, publisher_error *error);

#endif
