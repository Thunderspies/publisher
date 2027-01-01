#ifndef PUBLISHER_WORKSPACE_H
#define PUBLISHER_WORKSPACE_H

#include <publisher/publisher.h>

/* Initialize GUI authoring state without a repository or an existing draft.
	* Public initialization retains its established defaults. Output clears
	* on failure; cancellation is accepted before state creation.
	*/
publisher_status px_workspace_init_deferred(const char *path,
	publisher_progress_fn progress, void *state, publisher_workspace **out,
	publisher_error *error);
/* Initialize CLI authoring state and use packed storage for a newly created
	* repository. Existing repositories keep their format. */
publisher_status px_workspace_init_packed(const char *path,
	const publisher_init_options *options, const char *expected,
	publisher_progress_fn progress,
	void *state, publisher_workspace **out, publisher_error *error);
/* Read persistent draft presence; legacy state without a marker is present.
	* out is required and remains zero on failure. No repository I/O occurs.
	*/
publisher_status px_workspace_has_draft(publisher_workspace *workspace,
	int *out, publisher_error *error);
publisher_status px_workspace_read_version(publisher_workspace *workspace,
	const char *name, const char *version, publisher_progress_fn progress,
	void *state, publisher_version **out, publisher_error *error);
/* Copy loaded connections without reloading settings or performing I/O.
	* The owned snapshot uses the public connection accessors and free.
	* out is required and clears on failure; serialize workspace operations.
	*/
publisher_status px_workspace_repositories(publisher_workspace *workspace,
	publisher_repository_connections **out, publisher_error *error);
/* Read coherent owned files and sorted effective HOGG destinations,
	* including declared empty HOGGs. Use the public selections/strings
	* frees. Both outputs are required and clear on failure. An absent
	* draft returns empty snapshots; no repository I/O occurs.
	*/
publisher_status px_workspace_layout(publisher_workspace *workspace,
	publisher_selections **files, publisher_strings **archives,
	publisher_error *error);
/* Add one canonicalized HOGG to a present draft. An effective duplicate
	* returns CONFLICT. No public files or baseline state change.
	*/
publisher_status px_workspace_archive_add(publisher_workspace *workspace,
	const char *archive, publisher_error *error);
/* Remove the HOGG and exactly its confirmed name/version set atomically.
	* Only name/version fields are consumed; other row fields are ignored.
	* Expected names are canonical and unique; order does not matter. NULL
	* expected is allowed only with zero count. Missing or changed groups
	* return CONFLICT. Baseline/public files remain unchanged.
	*/
publisher_status px_workspace_archive_remove(publisher_workspace *workspace,
	const char *archive, const publisher_selection *expected, size_t count,
	publisher_error *error);
/* Select names/versions atomically into one explicit destination. Per-row
	* kind/archive fields are ignored. ASSET requires an existing HOGG;
	* LOOSE requires NULL archive. A missing destination returns CONFLICT.
	* count must be positive. Names normalize and duplicates are INVALID.
	* Selecting an asset version for the executable clears launch settings;
	* loose replacements retain them. Failure/cancellation rolls back the
	* complete batch.
	*/
publisher_status px_workspace_select_into(publisher_workspace *workspace,
	publisher_file_kind kind, const char *archive,
	const publisher_selection *files, size_t count,
	publisher_progress_fn progress, void *state, publisher_error *error);
/* Create a packed repository at WORKSPACE/files/name and atomically
	* connect and activate it. Name and directory must be unused. Failure
	* preserves configuration; created directories may remain. Draft state
	* does not change. Inputs borrow the call and no callbacks occur.
	*/
publisher_status px_workspace_repository_create(publisher_workspace *workspace,
	const char *name, publisher_error *error);

/* Read one coherent draft and its baseline changes without repository I/O.
	* All outputs are required and clear on failure. Success owns a release
	* named draft and changes through their public frees. token receives
	* lowercase SHA256 binding the canonical draft and active edit target,
	* including its published revision. An absent draft is INVALID.
	* Cancellation preserves all state.
	*/
publisher_status px_workspace_review(publisher_workspace *workspace,
	publisher_progress_fn progress, void *state, publisher_release **out,
	publisher_changes **changes, char token[65], publisher_error *error);
/* Verify and publish the reviewed draft under one workspace write lock.
	* All outputs are required and initially cleared. A stale token returns
	* CONFLICT before verification. Every present native copy is checked;
	* unavailable external refs are counted and allowed. Counts retain
	* completed refs on failure. published becomes one when bytes are
	* visible, including if later private bookkeeping fails; out clears
	* on any failure. Publication has one final cancellable publish event,
	* then performs no callbacks. Inputs borrow the synchronous call.
	*/
publisher_status px_workspace_publish(publisher_workspace *workspace,
	const char *name, const char *expected_token,
	publisher_progress_fn progress, void *state, publisher_release **out,
	uint64_t *verified, uint64_t *external, int *published,
	publisher_error *error);

/* Replace the selected workspace's complete draft and comparison baseline.
	* NULL release_file clears both; otherwise import one native manifest.
	* Failure/cancellation preserves draft state. Public files never change.
	*/
publisher_status px_workspace_reset(publisher_workspace *workspace,
	const char *release_file, publisher_progress_fn progress, void *state,
	publisher_error *error);

/* Base is a workspace release name or a native manifest path; empty means
	* none. latest is zero or one. The copied base remains the baseline;
	* latest overlays change working refs in the same atomic replacement.
	* With no base, working layout starts with piggs/assets.hogg while the
	* baseline remains empty.
	*/
publisher_status px_workspace_create_draft(publisher_workspace *workspace,
	const char *base, int latest, publisher_progress_fn progress,
	void *state, publisher_error *error);
/* Owned default: existing recorded completion, newest local manifest mtime
	* (ties use name ascending), fallback, or empty. Failure clears out.
	*/
publisher_status px_workspace_default_base(publisher_workspace *workspace,
	const char *fallback, char **out, publisher_error *error);

/* Read whether draft references, baseline, archives and launch are empty.
	* out is required, remains zero on failure, and owns no resources.
	*/
publisher_status px_workspace_draft_empty(publisher_workspace *workspace,
	int *out, publisher_error *error);

#endif
