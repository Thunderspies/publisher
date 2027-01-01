#ifndef PUBLISHER_PACK_AUTHORING_HPP
#define PUBLISHER_PACK_AUTHORING_HPP

#include "pack_format.h"

enum px_pack_status {
	PX_PACK_AVAILABLE,
	PX_PACK_PENDING,
	PX_PACK_RETIRED
};

struct px_pack_entry {
	char version[PUBLISHER_FINGERPRINT_TEXT_CAPACITY];
	px_pack_status status;
	bool wip;
	int64_t retired_unix_ms;
};

struct px_pack_view {
	bool packed;
	bool has_base;
	size_t count;
	px_pack_entry *entries;
};

enum px_pack_action {
	PX_PACK_SEAL,
	PX_PACK_RETIRE,
	PX_PACK_RESTORE,
	PX_PACK_CONSOLIDATE,
	PX_PACK_EXPIRE,
	PX_PACK_PROMOTE
};

struct px_pack_request {
	px_pack_action action;
	bool apply;
	const char *version;
	const char *expected_revision;
	uint64_t small_bytes;
	uint64_t target_bytes;
};

struct px_pack_result {
	char revision[65];
	size_t versions_added;
	size_t versions_dropped;
	size_t layers_written;
	size_t layers_removed;
	size_t layers_after;
	uint64_t payload_bytes;
	uint64_t pack_bytes;
	uint64_t reclaimed_bytes;
	bool restore_pending;
	publisher_strings *layers;
};

struct px_pack_capture;

inline constexpr char px_wip_path[] = ".publisher/wip";

publisher_status px_capture_file(bool wip, const char *files_root,
	const char *source, const char *canonical_name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error);
publisher_status px_tree_add(bool wip, publisher_tree *tree,
	const publisher_tree_request *inputs, size_t count, int no_cache,
	publisher_progress_fn progress, void *state, publisher_ingestions **out,
	publisher_error *error);
publisher_status px_export_wip(const char *root, const char *releases,
	const char *name, const char *output, publisher_progress_fn progress,
	void *state, publisher_error *error);

/* Create a fresh managed repository. */
publisher_status px_pack_init(const char *root, publisher_error *error);

/* On success staging owns a path. A managed capture holds the repository
	* writer lock through close. Unmanaged captures have a NULL guard. */
publisher_status px_pack_capture_open(const char *root, bool wip,
	char **staging,
	px_pack_capture **guard, publisher_error *error);
void px_pack_capture_close(px_pack_capture **guard);

/* Read an exact descriptor retained in private capture history. */
publisher_status px_pack_read_history(const char *root, const char *version,
	publisher_version **out, publisher_progress_fn progress, void *state,
	publisher_error *error);

/* Entries are independent of the supplied inventory and sorted by version.
	* The caller owns the returned view. Legacy entries are available. */
publisher_status px_pack_inventory(const char *root,
	const publisher_repository_versions *inventory, px_pack_view **out,
	publisher_error *error);
const px_pack_entry *px_pack_find(const px_pack_view *view,
	const char *version);
void px_pack_view_free(px_pack_view **view);

/* Preview is read-only. On apply, a supplied revision must match the input
	* that was previewed. Caller owns the optional list of affected layers.
	* Clear the result after any attempted operation. */
publisher_status px_pack_run(const char *root, const px_pack_request *request,
	px_pack_result *out, publisher_progress_fn progress, void *state,
	publisher_error *error);
void px_pack_result_clear(px_pack_result *out);

/* Private compatibility entry point for the experiment's two-root exporter. */
publisher_status px_pack_export(const char *source, const char *output,
	const px_pack_request *request, const char *drop_list,
	bool include_base, px_pack_result *out, publisher_error *error);

#endif
