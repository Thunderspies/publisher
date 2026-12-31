#ifndef PUBLISHER_PUBLISHER_H
#define PUBLISHER_PUBLISHER_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32) && defined(PUBLISHER_SHARED)
#ifdef PUBLISHER_BUILD
#define PUBLISHER_API __declspec(dllexport)
#else
#define PUBLISHER_API __declspec(dllimport)
#endif
#elif defined(__GNUC__)
#define PUBLISHER_API __attribute__((visibility("default")))
#else
#define PUBLISHER_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Publisher 0.1.0. Strings are UTF-8; names fold ASCII capitals and
	* '\\'. Callers serialize each tree/workspace; independent contexts may
	* run in parallel. No function throws. Inputs are borrowed for the call
	* and copied when retained. Callbacks run on the calling thread and must
	* not reenter their context. Failed operations may leave immutable
	* output; transaction guarantees apply to the documented private-state
	* changes.
	*/
typedef enum publisher_status {
	PUBLISHER_OK = 0,
	PUBLISHER_INVALID,
	PUBLISHER_NOT_FOUND,
	PUBLISHER_CONFLICT,
	PUBLISHER_INTEGRITY,
	PUBLISHER_IO,
	PUBLISHER_NETWORK,
	PUBLISHER_BUSY,
	PUBLISHER_CANCELLED,
	PUBLISHER_MEMORY,
	PUBLISHER_UNSUPPORTED,
	PUBLISHER_CAPACITY
} publisher_status;

/* Optional caller-owned diagnostic, overwritten by fallible operations. */
typedef struct publisher_error {
	publisher_status status;
	int native_code;
	long http_status;
	char message[512];
} publisher_error;

/* Diagnostic identifiers are static ASCII strings. Locations are bounded
	* UTF-8 display text with URL credentials, queries and fragments removed.
	* The event is borrowed for the duration of the callback.
	*/
typedef struct publisher_diagnostic {
	const char *level;
	const char *operation;
	const char *reason;
	const char *domain;
	publisher_status status;
	int native_code;
	long http_status;
	char location[193];
	char resource[193];
	char version[129];
	size_t repositories;
	uint64_t required_bytes;
	uint64_t available_bytes;
} publisher_diagnostic;

typedef void (*publisher_log_fn)(const publisher_diagnostic *, void *);

typedef struct publisher_logger {
	publisher_log_fn write;
	void *state;
} publisher_logger;

/* Install on this calling thread and return the previous logger. Restore
	* it before releasing state. A zero-initialized logger disables delivery.
	*/
PUBLISHER_API publisher_logger publisher_set_thread_logger(
	publisher_logger logger);

/* File placement belongs to a release, not to its version metadata.
	* AUTO lets selection infer a placement. */
typedef enum publisher_file_kind {
	PUBLISHER_AUTO = 0,
	PUBLISHER_ASSET = 1,
	PUBLISHER_LOOSE = 2
} publisher_file_kind;

typedef enum publisher_encoding {
	PUBLISHER_RAW = 0,
	PUBLISHER_ZLIB = 1
} publisher_encoding;

/* Private capture policy, independent of published encoding. DEFAULT is valid
	* for tree requests and resolves to AUTO. AUTO compresses when smaller.
	* NEVER skips compression. */
typedef int32_t publisher_compression_policy;
enum {
	PUBLISHER_COMPRESSION_DEFAULT = 0,
	PUBLISHER_COMPRESSION_AUTO = 1,
	PUBLISHER_COMPRESSION_NEVER = 2
};

/* Recipes copy header bytes without removing them from logical content. */
typedef enum publisher_header_mode {
	PUBLISHER_HEADER_NONE = 0,
	PUBLISHER_HEADER_FULL,
	PUBLISHER_HEADER_PREFIX,
	PUBLISHER_HEADER_U32LE,
	PUBLISHER_HEADER_U32BE,
	/* Local capture policy; fingerprints contain a resolved recipe. */
	PUBLISHER_HEADER_AUTO
} publisher_header_mode;

/* U32LE/U32BE read the first uint32 in the indicated byte order and add the
	* signed adjustment. There is no implicit extra four bytes. Headers are
	* at most 16 MiB. AUTO is local policy and requires zero parameters. */
typedef struct publisher_header_recipe {
	publisher_header_mode mode;
	uint64_t prefix_size;
	int64_t adjustment;
} publisher_header_recipe;

enum {
	PUBLISHER_FINGERPRINT_BINARY_MAX = 64,
	PUBLISHER_FINGERPRINT_TEXT_MAX = 128,
	PUBLISHER_FINGERPRINT_TEXT_CAPACITY = 129
};

/* Caller-owned identity: SHA256 of canonical UTF-8 name bytes, followed by
	* SHA256 of exact canonical file-version JSON including its final LF.
	* All 64 bytes are significant; there are no pointers, tags, or
	* prefixes.
	* Copy by value. Native struct padding is never serialized.
	*/
typedef struct publisher_fingerprint_info {
	unsigned char name_sha256[32];
	unsigned char metadata_sha256[32];
} publisher_fingerprint_info;

/* Opaque results are library-owned; matching free/close accepts NULL and clears
	* *out. Constructors clear *out on failure. Result accessor pointers are
	* borrowed until that result is freed; they survive later operations. */
typedef struct publisher_workspace publisher_workspace;
typedef struct publisher_buffer publisher_buffer;
typedef struct publisher_version publisher_version;
typedef struct publisher_release publisher_release;
typedef struct publisher_selections publisher_selections;
typedef struct publisher_tree publisher_tree;
typedef struct publisher_ingestions publisher_ingestions;
typedef struct publisher_changes publisher_changes;
typedef struct publisher_strings publisher_strings;
typedef struct publisher_channels publisher_channels;
typedef struct publisher_repository_versions publisher_repository_versions;
typedef struct publisher_repository_connections
	publisher_repository_connections;
typedef struct publisher_launch_settings publisher_launch_settings;

/* I/O and content-processing counters are bytes; workspace changes and
	* publication counters are steps. A zero total is unknown. The optional
	* callback and state are borrowed for the call; path is borrowed for
	* the callback. Returning zero cancels. Cancellation does not roll back
	* completed work. */
typedef struct publisher_progress {
	const char *phase;
	const char *path;
	uint64_t completed;
	uint64_t total;
} publisher_progress;
typedef int (*publisher_progress_fn)(const publisher_progress *, void *);

/* Exact version metadata. SHA256 strings contain 64 lowercase hex digits;
	* MD5 contains 32. NONE uses NULL header_sha256 and zero header_size.
	* A non-NONE empty header retains SHA256(empty) and its concrete recipe.
	* The encoder ignores version; decoders derive its 128-character
	* identity from the name and canonical metadata. Recipes are concrete,
	* never AUTO.
	*/
typedef struct publisher_file_info {
	const char *name;
	const char *version;
	publisher_encoding encoding;
	uint64_t size;
	uint64_t stored_size;
	const char *sha256;
	const char *logical_md5;
	const char *logical_sha256;
	const char *header_sha256;
	uint64_t header_size;
	publisher_header_recipe header_recipe;
} publisher_file_info;

/* Placement is independent of version identity. NULL archive means loose;
	* otherwise archive is a safe relative .hogg destination. Encoders allow
	* NULL name and AUTO kind, validating optional name/kind hints locally.
	* Decoders expose the fingerprint's 64-character name digest in name,
	* deriving kind from placement without resolving file metadata.
	* These hints are never serialized in release snapshots. */
typedef struct publisher_release_entry {
	const char *name;
	const char *version;
	publisher_file_kind kind;
	const char *archive;
} publisher_release_entry;

/* Complete editable snapshot, with optional empty archives and executable.
	* entrypoint must name a selected loose file; arguments are literal.
	* NULL arrays are permitted only when their corresponding count is zero.
	*/
typedef struct publisher_release_info {
	const char *name;
	const publisher_release_entry *entries;
	size_t entry_count;
	const char *const *archives;
	size_t archive_count;
	const char *entrypoint;
	const char *const *run_arguments;
	size_t run_argument_count;
} publisher_release_info;

/* Borrowed view of an owned launch-settings snapshot. An unset entrypoint
	* uses NULL with a NULL argument array and zero count. Arguments retain
	* their exact literal UTF-8 strings, including empty strings. */
typedef struct publisher_launch_info {
	const char *entrypoint;
	const char *const *run_arguments;
	size_t run_argument_count;
} publisher_launch_info;

/* One exact release-draft reference. No source file is followed. */
typedef struct publisher_selection {
	const char *name;
	const char *version;
	publisher_file_kind kind;
	const char *archive;
} publisher_selection;

typedef enum publisher_change_kind {
	PUBLISHER_ADDED,
	PUBLISHER_MODIFIED,
	PUBLISHER_REMOVED
} publisher_change_kind;

typedef struct publisher_change {
	const char *name;
	publisher_change_kind kind;
	const char *before_version;
	const char *after_version;
} publisher_change;

typedef struct publisher_channel {
	const char *name;
	const char *release;
} publisher_channel;

/* Display fields hold literal UTF-8 text, an absolute HTTP(S) URL, or
	* neither when absent. A field cannot hold text and URL together.
	* Empty text is valid. has_refresh_seconds must be 0 or 1, and may
	* be 1 only with a URL. With flag 0, refresh_seconds must be zero.
	* An omitted rate and an explicit zero both mean fetch once.
	*/
typedef struct publisher_channel_display_field {
	const char *text;
	const char *url;
	uint64_t refresh_seconds;
	int has_refresh_seconds;
} publisher_channel_display_field;

/* All fields are optional. icon accepts only URL or absent. An all-zero
	* display represents an explicit empty object.
	*/
typedef struct publisher_channel_display {
	publisher_channel_display_field name;
	publisher_channel_display_field description;
	publisher_channel_display_field icon;
} publisher_channel_display;

/* Release-workspace initialization. file_repository is the initial active file
	* root; NULL defaults to WORKSPACE/files. Relative paths are resolved at
	* initialization and retained absolutely. An external root is shared,
	* never copied into the workspace. A collection base requires one
	* release or channel. Ordinary publication does not fetch file objects.
	* release_file optionally imports one downloaded release manifest from
	* a native UTF-8 file path instead of a collection. Relative paths
	* resolve during initialization. URLs are invalid. Do not combine this
	* field with release_repository, release or channel. The filename may
	* differ from the manifest's release name. Inputs are borrowed only
	* for the synchronous call.
	* Import copies selections, archive layout and launch settings into both
	* working state and baseline without publishing the imported release.
	*/
typedef struct publisher_init_options {
	const char *file_repository;
	const char *release_repository;
	const char *release;
	const char *channel;
	const char *release_file;
} publisher_init_options;

/* One borrowed ingestion request. path names an explicit regular file inside
	* the tree; relative paths are tree-relative. NULL recipe means AUTO.
	* DEFAULT compression means AUTO, never an inherited preference.
	* Inputs and recipes remain borrowed through publisher_tree_add. */
typedef struct publisher_tree_request {
	const char *path;
	const publisher_header_recipe *header_recipe;
	publisher_compression_policy compression;
} publisher_tree_request;

/* An immutable owned-result view. source is the physical relative path;
	* name is its canonical logical name; version is the exact 128-character
	* ID. cached is one when unchanged source/policy/output memoization was
	* used, otherwise zero. Strings survive tree operations and closure
	* until the containing publisher_ingestions is freed.
	*/
typedef struct publisher_ingestion {
	const char *source;
	const char *name;
	const char *version;
	int cached;
} publisher_ingestion;

/* One repository inventory row. last_added_unix_ms is UTC milliseconds
	* since the Unix epoch. Readding a fingerprint updates this date and
	* its addition order without changing immutable version metadata.
	* Strings borrow from the containing publisher_repository_versions.
	*/
typedef struct publisher_repository_version {
	const char *name;
	const char *version;
	int64_t last_added_unix_ms;
} publisher_repository_version;

/* One named native authoring connection. Names use the portable release-name
	* grammar. path is absolute UTF-8; active is zero or one. A nonempty
	* list has one active connection. Strings borrow the snapshot lifetime.
	*/
typedef struct publisher_repository_connection {
	const char *name;
	const char *path;
	int active;
} publisher_repository_connection;

/* Offline exact-selection options. NULL options means AUTO/NULL. AUTO
	* uses an explicit archive, then the existing draft placement, then
	* the default archive. ASSET honors archive or
	* retains/defaults the archive path. LOOSE requires a NULL archive.
	* No remote metadata is consulted. */
typedef struct publisher_select_options {
	publisher_file_kind kind;
	const char *archive;
} publisher_select_options;

PUBLISHER_API const char *publisher_status_name(publisher_status status);
PUBLISHER_API const void *publisher_buffer_data(const publisher_buffer *data);
PUBLISHER_API size_t publisher_buffer_size(const publisher_buffer *data);
PUBLISHER_API void publisher_buffer_free(publisher_buffer **data);
PUBLISHER_API publisher_status publisher_normalize_name(
	const char *name, publisher_buffer **out, publisher_error *error);

/* Pure reentrant caller-storage codec. required includes NUL and is
	* mandatory. NULL buffer is allowed only at capacity zero for sizing.
	* Success writes exactly 128 lowercase hexadecimal characters plus NUL.
	* CAPACITY reports required and leaves buffer untouched; other failures
	* set required zero and leave buffer untouched. Inputs/outputs cannot
	* overlap. No allocation, I/O, or callbacks occur.
	*/
PUBLISHER_API publisher_status publisher_fingerprint_encode_into(
	const publisher_fingerprint_info *info, char *buffer, size_t capacity,
	size_t *required, publisher_error *error);

/* Allocating convenience over encode_into; failure clears *out. The owned
	* buffer excludes its uncounted NUL; free with publisher_buffer_free.
	*/
PUBLISHER_API publisher_status publisher_fingerprint_encode(
	const publisher_fingerprint_info *info, publisher_buffer **out,
	publisher_error *error);

/* Decode exactly 128 terminated lowercase hexadecimal characters; any
	* other spelling is INVALID. out is required and zeroed on failure.
	* Inputs/output must not overlap. No allocation/I/O. Reentrant.
	*/
PUBLISHER_API publisher_status publisher_fingerprint_decode(const char *text,
	publisher_fingerprint_info *out, publisher_error *error);

/* Match a decoded identifier's name SHA256 to a canonical logical name.
	* Invalid name/arguments -> INVALID; mismatched name -> INTEGRITY.
	* Does not validate metadata or infer kind, encoding, or header policy.
	* Inputs borrow through return, cannot overlap error; no mutation,
	* allocation, I/O, or callbacks. Reentrant; error is optional.
	*/
PUBLISHER_API publisher_status publisher_fingerprint_validate_name(
	const char *name, const publisher_fingerprint_info *info,
	publisher_error *error);

/* Pure bounded codecs. Encode writes placement-independent v1 metadata.
	* logical_sha256 is required and must equal sha256 for RAW. Decode
	* requires exact canonical v1 bytes, and verifies
	* expected_version when non-NULL. Unsupported schemas fail. */
PUBLISHER_API publisher_status publisher_version_encode(
	const publisher_file_info *info, publisher_buffer **out,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_version_decode(const void *data,
	size_t size, const char *expected_version, publisher_version **out,
	publisher_error *error);
PUBLISHER_API const publisher_file_info *publisher_version_info(
	const publisher_version *version);
PUBLISHER_API void publisher_version_free(publisher_version **version);
/* Releases encode to canonical JSON and decode from JSON or binary snapshots.
	* There is no fixed entry/archive count cap. Inputs and canonical JSON
	* output are bounded to 256 MiB. Collection sizes
	* whose allocation arithmetic overflows return INVALID before accessing
	* the caller's arrays. Other codec validation/ownership rules apply. */
PUBLISHER_API publisher_status publisher_release_encode(
	const publisher_release_info *info, publisher_buffer **out,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_release_decode(const void *data,
	size_t size, publisher_release **out, publisher_error *error);
PUBLISHER_API const publisher_release_info *publisher_release_info_get(
	const publisher_release *release);
PUBLISHER_API void publisher_release_free(publisher_release **release);
/* Decode a standalone display object from bounded UTF-8 JSON bytes. data and
	* out are required. On success *out owns its field strings. Free with
	* publisher_channel_display_free, which accepts NULL and clears *out.
	* Malformed input returns INTEGRITY and clears *out. No URLs are fetched.
	*/
PUBLISHER_API publisher_status publisher_channel_display_decode(
	const void *data, size_t size, publisher_channel_display **out,
	publisher_error *error);
PUBLISHER_API void publisher_channel_display_free(
	publisher_channel_display **out);

/* Metadata reads do not probe payload availability. Native paths and ordinary
	* HTTP(S) are supported. Only absence permits provider fallback.
	* read_version permits NULL name for fingerprint-only resolution. A
	* supplied name also checks the fingerprint's canonical-name half.
	* read_channel validates optional display declarations but returns only
	* the release name; it does not fetch display URLs. */
PUBLISHER_API publisher_status publisher_read_release(const char *repository,
	const char *name, publisher_progress_fn progress, void *state,
	publisher_release **out, publisher_error *error);
PUBLISHER_API publisher_status publisher_read_channel(const char *repository,
	const char *name, publisher_progress_fn progress, void *state,
	publisher_buffer **release_name,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_read_version(
	const char *const *repositories, size_t count, const char *name,
	const char *version, publisher_progress_fn progress, void *state,
	publisher_version **out, publisher_error *error);
PUBLISHER_API publisher_status publisher_verify_version(
	const char *const *repositories, size_t count,
	const publisher_version *version, publisher_progress_fn progress,
	void *state, publisher_error *error);

/* Zero-based indices into the caller's ordered repository array.
	* A missing or empty cached header has index SIZE_MAX. */
typedef struct publisher_version_providers {
	size_t metadata;
	size_t payload;
	size_t header;
} publisher_version_providers;

/* Read an exact version and verify all required objects. Each lookup
	* starts at repository zero. Only absence permits fallback. As in
	* publisher_read_version, name may be NULL. The caller supplies out.
	* All indices are SIZE_MAX on failure. */
PUBLISHER_API publisher_status publisher_verify_exact_version(
	const char *const *repositories, size_t count, const char *name,
	const char *version, publisher_progress_fn progress, void *state,
	publisher_version_providers *out, publisher_error *error);

/* Capture one file version directly to a native file-repository root. Required
	* files_root/source are nonempty native paths; canonical_name must be
	* canonical. The version is independent of release placement.
	* Compression is AUTO or NEVER.
	* NULL recipe means AUTO. Successful additions update repository-local
	* inventory dates, including reuse of identical immutable versions.
	* No tree memo, settings, release or workspace state is changed.
	* Sources must be regular stable files
	* outside files_root. Missing output directories are created safely.
	* out is required, owns the returned version, and is cleared on failure;
	* release it with publisher_version_free. Inputs/callback state are
	* borrowed through return; error is optional. Invalid requests return
	* INVALID, changed sources CONFLICT, corrupt reused content INTEGRITY.
	* Other errors follow the common I/O/allocation/cancellation contract.
	* Existing immutable bytes are checked before reuse. Failure may retain
	* already published objects or descriptors. Inventory failures clear
	* *out too; retry the addition to record any retained publication.
	* Calls stream source bytes with bounded
	* memory and invoke callbacks on the calling thread. Independent native
	* captures may share a same-machine repository; identical concurrent
	* publication is validated and reused. No network-filesystem guarantee.
	*/
PUBLISHER_API publisher_status publisher_capture_version(
	const char *files_root, const char *source, const char *canonical_name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error);

/* Supply up to capacity bytes in data, setting *count on each call.
	* Short reads are allowed. OK and zero bytes signals permanent EOF.
	* Return IO for producer failure or CANCELLED to abort. Other failures
	* are treated as IO. The buffer is borrowed only through this call.
	*/
typedef publisher_status (*publisher_read_fn)(void *state, void *data,
	size_t capacity, size_t *count);

/* Same repository, policy, ownership and progress contracts as
	* publisher_capture_version, with a synchronous reader instead of a
	* source path. read and a lowercase 64-digit expected_sha256 are
	* required. read_state is borrowed through return. The reader must
	* report EOF even for empty input and should check producer success
	* before doing so. Length mismatch returns CONFLICT, digest mismatch
	* INTEGRITY and an oversized count INVALID. All input checks precede
	* immutable publication and inventory updates.
	*/
PUBLISHER_API publisher_status publisher_capture_stream(
	const char *files_root, publisher_read_fn read, void *read_state,
	uint64_t size, const char *expected_sha256, const char *canonical_name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error);

/* Read the native repository's persistent addition inventory without source,
	* descriptor or object scans. root/out are required; error is optional.
	* A missing inventory returns an empty result without creating files.
	* No legacy repository scan or backfill is performed. Rows are ordered
	* by canonical name ascending, then most recent addition first, using
	* durable addition order to distinguish equal clock timestamps.
	* Readding one fingerprint updates its row instead of appending history.
	* Stored row types, names, fingerprints and dates are validated;
	* malformed rows return INTEGRITY, unsupported schemas UNSUPPORTED.
	* Other errors use the usual native I/O/allocation status contract.
	* Failure clears *out. Success owns an independent immutable snapshot;
	* free it with publisher_repository_versions_free. Calls block and
	* independent same-machine readers and writers may share the root.
	*/
PUBLISHER_API publisher_status publisher_list_versions(const char *root,
	publisher_repository_versions **out, publisher_error *error);
/* NULL results have count zero/data NULL. Free accepts NULL and clears the
	* result pointer; borrowed item strings survive until that free. */
PUBLISHER_API size_t publisher_repository_versions_count(
	const publisher_repository_versions *versions);
PUBLISHER_API const publisher_repository_version *
publisher_repository_versions_data(
	const publisher_repository_versions *versions);
PUBLISHER_API void publisher_repository_versions_free(
	publisher_repository_versions **versions);

/* Write canonical immutable release metadata to a native release root. Root
	* and info are required and borrowed through return. No references are
	* resolved and no workspace state is touched. Existing release names
	* return CONFLICT even for identical bytes; invalid fields are INVALID.
	* Missing directories are created. Callbacks/error and partial-output
	* rules are as above; serialize writes to the root. Encoding allocates
	* memory proportional to the bounded manifest and sorts its entries.
	*/
PUBLISHER_API publisher_status publisher_write_release(
	const char *release_root, const publisher_release_info *info,
	publisher_progress_fn progress, void *state, publisher_error *error);

/* Set a channel in a native release root after reading and validating its
	* local target manifest. All strings are required and borrowed through
	* return. No file references/providers or workspace state are consulted.
	* Valid existing display metadata is preserved without fetching its URLs.
	* Missing targets return NOT_FOUND; corrupt targets return INTEGRITY.
	* Invalid names/roots return INVALID. Target failures or cancellation
	* before replacement preserve the previous pointer. An existing corrupt
	* regular pointer may be replaced; unsafe destinations are rejected.
	* Callbacks/error and serialized-write requirements are as above.
	*/
PUBLISHER_API publisher_status publisher_write_channel(
	const char *release_root, const char *channel, const char *release,
	publisher_progress_fn progress, void *state, publisher_error *error);
/* Review an existing native channel and its exact local snapshot.
	* Both outputs are required and cleared on failure. Release *out with
	* publisher_release_free. revision receives an opaque 64-character local
	* token covering the local pointer, document and canonical snapshot.
	* A pin mismatch returns INTEGRITY. No file providers are read.
	*/
PUBLISHER_API publisher_status publisher_read_channel_revision(
	const char *release_root, const char *channel,
	publisher_progress_fn progress, void *state, publisher_release **out,
	char revision[65], publisher_error *error);
/* Like publisher_write_channel, but require the reviewed local revision.
	* A stale or missing base returns CONFLICT. Concurrent Publisher writers
	* to this collection can return BUSY. Serialize external writers.
	*/
PUBLISHER_API publisher_status publisher_write_channel_if_revision(
	const char *release_root, const char *channel, const char *release,
	const char *revision, publisher_progress_fn progress, void *state,
	publisher_error *error);
/* Author channel display metadata in a native release root. Non-NULL
	* release creates a channel targeting a validated local release and fails
	* with CONFLICT if the channel exists. NULL release edits an existing
	* valid channel using its current target without opening the snapshot.
	* A display replaces the complete object, and NULL display omits it.
	* Inputs are borrowed through return. Invalid display fields return
	* INVALID. Cancellation before replacement preserves existing bytes.
	* Serialize operations on the root. No display URLs are fetched.
	*/
PUBLISHER_API publisher_status publisher_write_channel_display(
	const char *release_root, const char *channel, const char *release,
	const publisher_channel_display *display, publisher_progress_fn progress,
	void *state, publisher_error *error);
/* List valid channel documents from a native release root without workspace
	* state or target-release resolution. Root/out are required; error is
	* optional. Returns an owned name-sorted result, including for absent or
	* empty channel directories. Free with publisher_channels_free. Invalid
	* roots/out return INVALID; corrupt validly named pointers fail with the
	* normal metadata status. Failure clears *out. Reads do not mutate the
	* repository; callers serialize this read with writes to the same root.
	*/
PUBLISHER_API publisher_status publisher_list_channels(
	const char *release_root, publisher_channels **out,
	publisher_error *error);

/* Initialize/open a source-free release draft. path is a native
	* workspace directory. init requires an empty/missing directory and
	* options may be NULL. Import reads only the selected release/channel,
	* or the native release_file manifest, not file objects. Invalid or
	* unreadable manifests fail before creating workspace state. Open
	* rejects legacy private schemas without
	* modifying any stored data. Open validates required table layouts and
	* fixed settings without scanning references. Saved references are
	* validated when read; selections and preview/commit read the full
	* working selection. Status validates edited keys and their current and
	* baseline references. Malformed consumed state returns INTEGRITY.
	* out is required and is cleared on failure;
	* close owns the result. Calls are synchronous and callers serialize
	* each workspace.
	*/
PUBLISHER_API publisher_status publisher_workspace_init(const char *path,
	const publisher_init_options *options,
	publisher_progress_fn progress, void *state, publisher_workspace **out,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_open(
	const char *path, publisher_workspace **out, publisher_error *error);
PUBLISHER_API void publisher_workspace_close(publisher_workspace **workspace);
/* Borrow the active absolute native file-repository path until workspace
	* closes, even after connection changes. A workspace with no connected
	* repositories, or NULL workspace, returns NULL.
	* Does not allocate, perform I/O, or inspect sources. Reads the handle's
	* loaded configuration; reopen or list connections to observe changes
	* from another handle. Callers serialize access with workspace closure.
	*/
PUBLISHER_API const char *publisher_workspace_repository(
	const publisher_workspace *workspace);

/* Reload named native authoring connections and return an independent owned
	* snapshot in registration order. Public initialization names its
	* initial connection default. A zero-connection snapshot is valid.
	* Legacy single-root workspaces load without changing stored state.
	* out is required and cleared on failure; free with connections_free.
	* Successful listing refreshes the handle's loaded configuration.
	* Repository contents and sources are not inspected. Operations pin the
	* loaded configuration; later external changes do not redirect them.
	* These synchronous calls follow workspace serialization rules.
	*/
PUBLISHER_API publisher_status publisher_workspace_repositories(
	publisher_workspace *workspace, publisher_repository_connections **out,
	publisher_error *error);
/* NULL snapshots have count zero and data NULL. Views borrow the snapshot. */
PUBLISHER_API size_t publisher_repository_connections_count(
	const publisher_repository_connections *connections);
PUBLISHER_API const publisher_repository_connection *
publisher_repository_connections_data(
	const publisher_repository_connections *connections);
/* Free and clear *connections. NULL arguments are accepted. */
PUBLISHER_API void publisher_repository_connections_free(
	publisher_repository_connections **connections);

/* Atomically edit native authoring connections, preserving draft/baseline
	* and public content. All inputs are required borrowed UTF-8 strings.
	* Names use the portable release-name grammar; invalid input is INVALID.
	* add resolves path absolutely at call time; URLs and existing files
	* are invalid. A missing directory is allowed. Registration creates
	* no repository files. The first connection becomes active; later adds
	* do not change the active destination.
	* Duplicate names or normalized paths return CONFLICT. Unknown names
	* return NOT_FOUND. Removing the sole connection leaves no active root.
	* Removing an active connection among several returns CONFLICT;
	* explicitly use another connection first. Rename preserves order and
	* selection; using the current name or renaming it to itself succeeds.
	* Mutators apply to freshly loaded settings under one transaction and
	* refresh the handle after success. Failure leaves settings and the
	* loaded configuration unchanged. Calls block and serialize per handle.
	*/
PUBLISHER_API publisher_status publisher_workspace_repository_add(
	publisher_workspace *workspace, const char *name, const char *path,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_repository_use(
	publisher_workspace *workspace, const char *name,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_repository_remove(
	publisher_workspace *workspace, const char *name,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_repository_rename(
	publisher_workspace *workspace, const char *name, const char *new_name,
	publisher_error *error);

/* Select exact references or remove them from the draft. Names normalize
	* to canonical logical names; version must validate against that name.
	* Selection does not read a source, acquire objects, or track later
	* edits. remove can discard a malformed saved reference and never
	* deletes public versions or objects. Options may be
	* NULL. Result snapshots are independently owned until their matching
	* free.
	*/
PUBLISHER_API publisher_status publisher_workspace_remove(
	publisher_workspace *workspace, const char *name,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_select(
	publisher_workspace *workspace, const char *name, const char *version,
	const publisher_select_options *options,
	publisher_progress_fn progress, void *state, publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_selections(
	publisher_workspace *workspace, publisher_selections **out,
	publisher_error *error);

/* Compare exact draft references and placement/launch settings with the
	* last committed/imported baseline. No source files or providers are
	* examined. out is required and clears on failure. Progress may cancel
	* reads.
	*/
PUBLISHER_API publisher_status publisher_workspace_status(
	publisher_workspace *workspace,
	publisher_progress_fn progress, void *state, publisher_changes **out,
	publisher_error *error);
/* Reopen a published release by its local portable name. Its complete
	* selections, archive layout and launch settings replace the draft and
	* baseline together. The name becomes the publication target for edits.
	* discard_changes is zero to return CONFLICT for unpublished draft
	* changes, or one to discard them. Missing releases return NOT_FOUND.
	* The call blocks on local manifest and database I/O and accesses no
	* file repository. Callers serialize use of workspace. The callback
	* and error are optional. Failure or cancellation preserves the draft,
	* baseline and edit target.
	*/
PUBLISHER_API publisher_status publisher_workspace_edit(
	publisher_workspace *workspace, const char *name, int discard_changes,
	publisher_progress_fn progress, void *state, publisher_error *error);
/* Read the persistent edit target into a caller-owned buffer of at least 65
	* bytes. The buffer receives a NUL-terminated name or an empty string
	* when no release is being edited or the call fails. No repository I/O.
	* workspace and out are required. Callers serialize use of workspace.
	*/
PUBLISHER_API publisher_status publisher_workspace_editing(
	publisher_workspace *workspace, char out[65], publisher_error *error);
/* Preview checks whether the draft can be published under name. Commit
	* publishes the complete snapshot and advances the baseline. The active
	* edit target can be replaced atomically and stays active after commit.
	* Reopen it if another writer published different contents during
	* editing. Other existing names return CONFLICT.
	* Committing under an unused name ends editing. Channels that refer to a
	* revised release resolve to its new contents. No source capture occurs.
	* out is required and clears on failure. Cancellation ends at the final
	* callback before publication. A later database failure can leave the
	* published snapshot visible; the error identifies that condition.
	* Commit validates edited keys before publishing.
	*/
PUBLISHER_API publisher_status publisher_workspace_preview(
	publisher_workspace *workspace, const char *name,
	publisher_progress_fn progress, void *state,
	publisher_changes **out, publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_commit(
	publisher_workspace *workspace, const char *name,
	publisher_progress_fn progress, void *state, publisher_release **out,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_entrypoint(
	publisher_workspace *workspace, const char *name,
	const char *const *arguments, size_t count, publisher_error *error);
/* Read current private launch settings without capturing or inspecting source
	* files, providers, or published metadata. Works before any selection.
	* workspace and out are required; error is optional. Success returns an
	* owned immutable snapshot, including when the entrypoint is unset.
	* Its view and strings survive later workspace operations and closure.
	* Failure clears *out: invalid inputs return INVALID, reentrant calls
	* return BUSY, and malformed/inconsistent saved settings return
	* INTEGRITY. Other database/allocation errors use the usual statuses.
	* Callers serialize workspace operations; reads only block on local
	* database work and allocation proportional to the launch settings. */
PUBLISHER_API publisher_status publisher_workspace_launch_settings(
	publisher_workspace *workspace, publisher_launch_settings **out,
	publisher_error *error);
/* Return a borrowed view until settings is freed; NULL returns NULL. */
PUBLISHER_API const publisher_launch_info *publisher_launch_settings_info(
	const publisher_launch_settings *settings);
/* Free the snapshot and clear *settings. NULL arguments are accepted. */
PUBLISHER_API void publisher_launch_settings_free(
	publisher_launch_settings **settings);

/* Release inspection/comparison reads manifest metadata only.
	* Verification checks all connected native roots independently, never
	* consumer providers or tree cache state. Every present metadata copy
	* and its required objects must pass within that same root. Another
	* copy cannot hide corruption or missing required objects. A reference
	* absent from every root is reported as unverified external; each
	* reference is counted once regardless of the number of present copies.
	* NULL release verifies current exact draft references.
	* verify-local/verify-external phases count checked/skipped references
	* with unknown total zero. Callbacks may cancel. Success with external
	* references is partial verification and does not establish their
	* availability.
	*/
PUBLISHER_API publisher_status publisher_workspace_releases(
	publisher_workspace *workspace, publisher_strings **out,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_diff(
	publisher_workspace *workspace, const char *before, const char *after,
	publisher_changes **out, publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_verify(
	publisher_workspace *workspace, const char *release,
	publisher_progress_fn progress, void *state, publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_channel_set(
	publisher_workspace *workspace, const char *name, const char *release,
	publisher_error *error);
/* Apply publisher_write_channel_display to the workspace release root. */
PUBLISHER_API publisher_status publisher_workspace_channel_display_set(
	publisher_workspace *workspace, const char *name, const char *release,
	const publisher_channel_display *display, publisher_progress_fn progress,
	void *state, publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_channel_remove(
	publisher_workspace *workspace, const char *name,
	publisher_error *error);
PUBLISHER_API publisher_status publisher_workspace_channels(
	publisher_workspace *workspace, publisher_channels **out,
	publisher_error *error);

/* Open/init one ingestion tree. root is an existing native source directory.
	* init creates private .publisher settings and connects repository, a
	* required native writable file root, resolving it absolutely. Neither
	* root may contain the other. Cache is created on first cached add.
	* Existing settings are never overwritten. Open requires initialization.
	* Neither function scans source files. out is required and clears on
	* failure. close accepts NULL, clears idle handles, and does nothing
	* during an active operation. Callers serialize
	* each tree; independent trees may share one immutable repository. */
PUBLISHER_API publisher_status publisher_tree_init(const char *root,
	const char *repository, publisher_tree **out, publisher_error *error);
PUBLISHER_API publisher_status publisher_tree_open(const char *root,
	publisher_tree **out, publisher_error *error);
PUBLISHER_API void publisher_tree_close(publisher_tree **tree);
/* Borrowed absolute repository path until tree closes; NULL returns NULL. */
PUBLISHER_API const char *publisher_tree_repository(const publisher_tree *tree);
/* Ingest only the explicitly requested files immediately as assets.
	* requests and nonzero count are required; duplicate canonical names,
	* directories, links, outside-root paths, and private .publisher paths
	* are rejected. No release draft is changed. Only requested sources are
	* inspected. no_cache is zero or one; one bypasses memo reads/writes
	* while retaining identical capture policies. Ordinary cache changes
	* commit together; failure/cancellation rolls them back and clears
	* required *out, although immutable output may remain and can be reused
	* on retry. Each completed file records its repository addition date,
	* including memo hits. These inventory updates survive later batch
	* failures or memo rollback. Results retain request order.
	* Inputs/callback state are
	* borrowed through this blocking call; callbacks must not reenter tree.
	* Error may be NULL.
	*/
PUBLISHER_API publisher_status publisher_tree_add(publisher_tree *tree,
	const publisher_tree_request *requests, size_t count, int no_cache,
	publisher_progress_fn progress, void *state, publisher_ingestions **out,
	publisher_error *error);
/* Owned snapshots. NULL has count zero/data NULL; free clears *out. */
PUBLISHER_API size_t publisher_ingestions_count(const publisher_ingestions *r);
PUBLISHER_API const publisher_ingestion *publisher_ingestions_data(
	const publisher_ingestions *r);
PUBLISHER_API void publisher_ingestions_free(publisher_ingestions **r);

/* Typed result views. NULL results have count zero/data NULL. */
PUBLISHER_API size_t publisher_selections_count(const publisher_selections *r);
PUBLISHER_API const publisher_selection *publisher_selections_data(
	const publisher_selections *r);
PUBLISHER_API void publisher_selections_free(publisher_selections **r);
PUBLISHER_API size_t publisher_changes_count(const publisher_changes *r);
PUBLISHER_API const publisher_change *publisher_changes_data(
	const publisher_changes *r);
PUBLISHER_API void publisher_changes_free(publisher_changes **r);
PUBLISHER_API size_t publisher_strings_count(const publisher_strings *r);
PUBLISHER_API const char *const *publisher_strings_data(
	const publisher_strings *r);
PUBLISHER_API void publisher_strings_free(publisher_strings **r);
PUBLISHER_API size_t publisher_channels_count(const publisher_channels *r);
PUBLISHER_API const publisher_channel *publisher_channels_data(
	const publisher_channels *r);
/* Return display metadata for the same index as publisher_channels_data.
	* NULL means absent, no result, or out of range. Borrowed until list free.
	* The returned fields are declarations and have no fetched content.
	*/
PUBLISHER_API const publisher_channel_display *publisher_channels_display(
	const publisher_channels *r, size_t index);
PUBLISHER_API void publisher_channels_free(publisher_channels **r);

#ifdef __cplusplus
}
#endif
#endif
