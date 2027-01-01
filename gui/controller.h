#ifndef PUBLISHER_GUI_CONTROLLER_H
#define PUBLISHER_GUI_CONTROLLER_H

#include <publisher/publisher.h>
#include "../src/pack_authoring.hpp"

enum gui_command {
	GUI_SOURCE,
	GUI_CREATE,
	GUI_OPEN,
	GUI_WORKSPACE_SELECT,
	GUI_ADD,
	GUI_SELECT,
	GUI_REMOVE,
	GUI_LAUNCH,
	GUI_PREVIEW,
	GUI_COMMIT,
	GUI_VERIFY,
	GUI_RELEASE,
	GUI_CHANNEL_SET,
	GUI_CHANNEL_REMOVE,
	GUI_REFRESH,
	GUI_SELECT_BATCH,
	GUI_REMOVE_BATCH,
	GUI_VERSION,
	GUI_NEW_DRAFT,
	GUI_REPOSITORY_ADD,
	GUI_REPOSITORY_USE,
	GUI_REPOSITORY_REMOVE,
	GUI_REPOSITORY_RENAME,
	GUI_REPOSITORY_CREATE,
	GUI_REVIEW,
	GUI_PUBLISH,
	GUI_ARCHIVE_ADD,
	GUI_ARCHIVE_REMOVE,
	GUI_SELECT_DESTINATION,
	GUI_CHANNEL_DISPLAY,
	GUI_PACK_REPOSITORY,
	GUI_EXPORT_WIP,
	GUI_EDIT_RELEASE
};

static inline bool gui_workspace_command(gui_command command)
{
	return command == GUI_CREATE || command == GUI_OPEN ||
		command == GUI_WORKSPACE_SELECT;
}

/* One borrowed exact-reference edit. Remove batches use only name.
	* Select batches use name/version, kind and optional archive. Requests
	* are copied by submit(), including every referenced string.
	*/
struct gui_selection_request {
	const char *name;
	const char *version;
	publisher_file_kind kind;
	const char *archive;
};

/* Request-local cached-header policy. Zero initialization means Auto. */
typedef int32_t gui_header_policy;
enum { GUI_HEADER_AUTO = 0, GUI_HEADER_NEVER = 1 };

/* Version inspection defaults to the active repository. Workspace scope
	* searches connections in registration order, without capture.
	*/
typedef int32_t gui_version_scope;
enum { GUI_VERSION_ACTIVE = 0, GUI_VERSION_WORKSPACE = 1 };

/* One reviewed source-relative capture. A NULL name uses the default
	* logical name. Compression and header_policy are Auto
	* or Never independently. Inputs are copied by submit().
	*/
struct gui_add_request {
	const char *source;
	publisher_compression_policy compression;
	gui_header_policy header_policy;
	const char *name;
	int wip;
};

/* Inputs are borrowed only through submit(), which copies them. Source
	* chooses path. Create/open choose workspace path. Create starts with
	* no repositories or draft; repository and base_file must be NULL.
	* Outside create, repository may bind an operation to the expected
	* active native path; a changed target returns CONFLICT before work.
	* Repository commands use name, add uses path, and rename uses version
	* for the new connection name. Adding does not change the active root.
	* Repository create initializes workspace/files/name, activates it, and
	* optionally captures additions. Inputs are preflighted before creation.
	* Capture failure retains the created repository and completed captures.
	* Add uses additions/addition_count with explicit per-file policies.
	* Packed repository maintenance uses pack_action and pack_apply.
	* Seal and consolidate apply require the preview's review_token.
	* Retirement and restoration take an exact version fingerprint.
	* Repository picker batches require currently available selections.
	* Select takes
	* name/version, kind and optional archive. Launch takes name and literal
	* argument items; NULL/empty name clears launch settings.
	* Preview/commit/release take name. Version takes name and fingerprint.
	* Version scope chooses active-only or all connected repositories. For
	* workspace reads, metadata describes the exact version.
	* Archive add/remove use archive. Remove selections contain the full
	* confirmed group membership, including exact versions and placement;
	* a changed group returns CONFLICT without mutation. Destination select
	* uses kind/archive and selections' names/versions. The entire batch is
	* atomic; destination kind is fixed and an asset target must exist.
	* Review reads one coherent draft and comparison, with a content token.
	* Publish takes name and the review_token, verifies that exact draft and
	* publishes it. Changed content fails with CONFLICT. Missing metadata
	* remains an unverified external reference; corrupt present copies fail.
	* Publication becomes noncancellable after the publish progress phase.
	* New draft replaces the current workspace's draft and baseline, using
	* an optional base_file workspace release name or native file path.
	* include_latest overlays the newest repository versions into working
	* state only. Zero omits that overlay. Failure preserves the draft.
	* Edit release takes the published name. discard_changes is one after
	* the user confirms replacing the current draft.
	* Verify takes optional release name. Channel set takes name and
	* release.
	* Channel display takes name and optional display metadata. A release
	* creates a new channel. NULL release updates an existing channel's
	* display fields; NULL channel_display removes the display object.
	* All operations are serialized on one background worker.
	* Create/open may supply source to validate and
	* activate both directories together; failure retains the old session.
	* Otherwise they use the session's existing source. Batch commands use
	* selections/selection_count. Batches preflight names and request
	* fields, then apply independent SDK operations until failure or
	* cancellation. Metadata-dependent errors may occur during each edit.
	* Earlier successful edits remain applied.
	*/
struct gui_request {
	gui_command command;
	const char *source;
	const char *path;
	const char *repository;
	const char *base_file;
	const char *release;
	const char *name;
	const char *version;
	const char *archive;
	const char *review_token;
	publisher_file_kind kind;
	const char *const *items;
	size_t count;
	const gui_selection_request *selections;
	size_t selection_count;
	const gui_add_request *additions;
	size_t addition_count;
	int include_latest;
	int discard_changes;
	gui_version_scope version_scope;
	const publisher_channel_display *channel_display;
	px_pack_action pack_action;
	bool pack_apply;
	bool repository_pick;
};

struct gui_capture {
	char *source;
	char *name;
	char *version;
};

enum gui_add_state {
	GUI_ADD_UNATTEMPTED,
	GUI_ADD_SUCCEEDED,
	GUI_ADD_FAILED
};

/* One current Add request row. attempted is one only when capture began;
	* preflight rejection leaves it zero. A successful capture_index
	* addresses this snapshot's captures. Failed rows own their diagnostic
	* by value.
	*/
struct gui_add_result {
	char *source;
	publisher_compression_policy compression;
	gui_add_state state;
	int attempted;
	publisher_status status;
	publisher_error error;
	size_t capture_index;
	gui_header_policy header_policy;
	char *name;
	int wip;
};

enum gui_item_state {
	GUI_ITEM_UNATTEMPTED,
	GUI_ITEM_SUCCEEDED,
	GUI_ITEM_FAILED
};

/* One select/remove batch row, in request order. attempted is zero for
	* preflight rejections. NULL version is normal for removal. Successful
	* rows describe applied edits, including when a later row fails.
	* For destination batches, attempted records invocation of the atomic
	* batch; no rows report success unless all commit.
	*/
struct gui_selection_result {
	char *name;
	char *version;
	gui_item_state state;
	int attempted;
	publisher_status status;
	publisher_error error;
};

struct gui_draft_name;

/* Owned immutable completion snapshot. Public result accessors may be
	* used until gui_snapshot_free(). Captures accumulate in this session
	* and never select a release. Name/full-version duplicates share one
	* capture row; each Add still records its own successful outcome.
	* A failed add retains earlier successful
	* captures. Changes contain preview output after preview, otherwise
	* current status. inspected is populated after release inspection or
	* successful commit. status/error report the requested operation;
	* refresh_error independently reports incomplete current-state loading.
	* inventory_error independently reports repository listing failures;
	* those do not prevent reading or editing draft references.
	* preference_error reports failure to remember a successful workspace or
	* source change; the requested operation remains successful.
	* default_base/default_base_error independently describe the wizard's
	* proposed base, without changing operation or refresh status.
	* inspected_version is populated by GUI_VERSION. inspected_name and
	* inspected_version_id identify the requested metadata, including when
	* the read fails.
	* reviewed/review_changes/review_token form the owned frozen GUI_REVIEW
	* result; the token binds the draft and its edit target. Publish sets
	* publication_completed when its manifest becomes visible, including a
	* later private bookkeeping failure. inspected is populated on success.
	* GUI_REFRESH reports loading errors in status/error too. Paths may be
	* NULL before setup.
	*/
struct gui_snapshot {
	gui_command command;
	publisher_status status;
	publisher_error error;
	publisher_error refresh_error;
	publisher_error inventory_error;
	publisher_error preference_error;
	publisher_error default_base_error;
	char *default_base;
	char *source;
	char *workspace;
	char *repository;
	char *inspected_name;
	char *inspected_version_id;
	gui_version_scope version_scope;
	publisher_repository_connections *repositories;
	gui_capture *captures;
	size_t capture_count;
	size_t added_count;
	size_t requested_count;
	gui_add_result *add_results;
	size_t add_result_count;
	gui_selection_result *selection_results;
	size_t selection_result_count;
	size_t selection_succeeded_count;
	/* Session revision advances on successful draft edits, workspace
		* changes and commit, including partially successful batches.
		* Source browsing, repository changes, Add, inspection,
		* verification and channels do not advance it. This is not a
		* cross-process token.
		*/
	uint64_t draft_revision;
	int draft_empty;
	/* -1 when loading failed or no workspace, 0 absent, 1 present. */
	int has_draft;
	char editing_release[65];
	int repository_created;
	int publication_completed;
	uint64_t verified_local_count;
	uint64_t verified_external_count;
	char review_token[65];
	publisher_release *reviewed;
	publisher_changes *review_changes;
	publisher_selections *selections;
	/* Sorted effective HOGG destinations, including declared empties.
		* Owned with selections from one coherent layout read.
		*/
	publisher_strings *archives;
	publisher_changes *changes;
	/* Display names for imported references, indexed by name digest.
	 * Digest keys borrow from selections and changes.
	 */
	gui_draft_name *draft_names;
	size_t draft_name_count;
	publisher_strings *releases;
	publisher_channels *channels;
	publisher_launch_settings *launch;
	publisher_release *inspected;
	publisher_repository_versions *inventory;
	px_pack_view *pack_view;
	size_t pending_pack_count;
	px_pack_result pack_result;
	publisher_version *inspected_version;
};

struct gui_progress {
	char phase[64];
	char path[1025];
	uint64_t completed;
	uint64_t total;
};

struct gui_controller;
/* Controller lifecycle, submit, and poll calls belong to one UI thread.
	* Progress and cancellation are synchronized with its background worker.
	* preferences_file is copied; NULL disables session persistence.
	*/
publisher_status gui_controller_create(gui_controller **out,
	publisher_error *error, const char *preferences_file = nullptr);
/* Returns BUSY while running or while an untaken completion is pending.
	* Submission errors leave the active session unchanged.
	*/
publisher_status gui_controller_submit(gui_controller *controller,
	const gui_request *request, publisher_error *error);
/* Take a completed snapshot; returns one when transferred, zero
	* otherwise. out is cleared when no completion is available. No waiting
	* occurs.
	*/
int gui_controller_poll(gui_controller *controller, gui_snapshot **out);
int gui_controller_busy(gui_controller *controller);
/* Copies current progress; total zero means unknown.
	*/
void gui_controller_progress(gui_controller *controller, gui_progress *out);
void gui_controller_cancel(gui_controller *controller);
/* Cancel and join the worker, release pending results, and clear *out.
	*/
void gui_controller_free(gui_controller **out);
void gui_snapshot_free(gui_snapshot **out);
const char *gui_draft_display_name(const gui_snapshot *snapshot,
	const char *name, const char *version);

#endif
