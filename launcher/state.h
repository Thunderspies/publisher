#ifndef PUBLISHER_LAUNCHER_STATE_H
#define PUBLISHER_LAUNCHER_STATE_H

#include "internal.h"

publisher_status pl_read_private(pl_fs *fs, const char *name, size_t limit,
	char **out, size_t *length, char *generation, publisher_error *error);

struct pl_strings {
	char **items;
	size_t count;
};

struct pl_record {
	publisher_version *version;
	char *archive;
	/* An exact target version can borrow its validated base descriptor. */
	bool borrowed_version;
	/* A retained descriptor may have an offline payload at this install. */
	bool retained_version = false;
	/* Preflight rejected this local payload during the current install. */
	bool bad_payload = false;
	/* On the first record of a digest group, all donor archives
	 * were absent when probed during this install. */
	bool object_sources_missing = false;
};

/* New destinations are owned after a crash only when the activated native
	* file identity matches the staged file recorded before publication. */
struct pl_attempt {
	char *path;
	char identity[128];
};

struct pl_file_observation {
	char identity[128];
	uint64_t size;
	uint64_t links;
	/* Native modification and change timestamps, without access times. */
	uint64_t times[4];
	bool writable;
};

/* Binds payload verification to one physical destination in the release. */
struct pl_verified_destination {
	/* Computed from the accepted snapshot during planning. */
	size_t member_count;
	bool is_archive;
	bool relocating;
	char *path;
	pl_file_observation file;
};

struct pl_destination_binding {
	char *name;
	char *path;
};

struct pl_inventory {
	publisher_release *release;
	pl_record *records;
	size_t count;
	pl_strings owned;
	pl_strings directories;
	pl_attempt *attempts;
	size_t attempt_count;
	int incomplete;
	pl_verified_destination *verified;
	size_t verified_count;
	pl_destination_binding *bindings;
	size_t binding_count;
};

const char *pl_destination_path(const pl_inventory *inventory,
	const char *name);
int pl_binding_compare(const void *left, const void *right);

/* Missing state returns an empty inventory. Malformed state is preserved and
	* rejected. Save borrows inputs and durably replaces one JSON document.
	* Identity binds the sidecar to one retained installation directory. */
publisher_status pl_state_load(pl_fs *fs, const char *identity,
	pl_inventory *out, publisher_error *error);
publisher_status pl_state_load(pl_fs *fs, const char *identity,
	pl_inventory *out, char generation[256], publisher_error *error);
/* With fixed_snapshot, the digest covers only mutable checkpoint fields.
 * The caller must keep the release and serialized records unchanged. */
publisher_status pl_state_save(pl_fs *fs, const char *identity,
	const pl_inventory *inventory, publisher_error *error,
	char saved_digest[65] = NULL, bool fixed_snapshot = false);
/* Pending state uses the journal snapshot and borrows exact descriptors from
	* the saved inventory, which must outlive the restored checkpoint.
	* Loading a compact checkpoint takes ownership of the pinned release. */
publisher_status pl_checkpoint_load(pl_fs *fs, const char *identity,
	const char *token, publisher_release **pinned,
	const pl_inventory *base, pl_inventory *out, publisher_error *error);
/* Cache borrows names from fixed, fully validated checkpoint records.
 * Keep the same release and descriptors until the last checkpoint.
 */
struct pl_checkpoint_validation {
	const char **loose;
	size_t count;
	bool ready;
};

publisher_status pl_checkpoint_save(pl_fs *fs, const char *identity,
	const char *token, const pl_inventory *inventory, char digest[65],
	publisher_error *error, pl_checkpoint_validation *validation = NULL);
void pl_inventory_free(pl_inventory *inventory);

publisher_status pl_play_record_load(pl_fs *fs, const char *generation,
	pl_play_record *out, publisher_error *error);
publisher_status pl_play_record_save(pl_fs *fs, const char *channel,
	const char *name, const char *digest, const char *overlays,
	publisher_error *error, pl_play_record *out = NULL);

#endif
