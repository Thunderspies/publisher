#ifndef PUBLISHER_LAUNCHER_TRANSACTION_H
#define PUBLISHER_LAUNCHER_TRANSACTION_H

#include "internal.h"

struct pl_transaction;

enum pl_transaction_kind : uint32_t {
	PL_TXN_REPLACE = 1,
	PL_TXN_ARCHIVE,
	PL_TXN_EDIT,
	PL_TXN_REMOVE_FILE,
	PL_TXN_REMOVE_DIRECTORY,
	PL_TXN_CREATE_DIRECTORY,
	PL_TXN_KEEP,
	/* A READY relocation names the obsolete installed source in staged. */
	PL_TXN_RELOCATE,
	/* Move a legacy file to its private backup during activation. */
	PL_TXN_MIGRATE
};

enum pl_transaction_phase : uint32_t {
	PL_TXN_RESERVED = 1,
	PL_TXN_READY,
	PL_TXN_APPLIED
};

struct pl_transaction_operation {
	uint32_t kind;
	uint32_t phase;
	const char *path;
	const char *staged;
	const char *identity;
	const char *old_identity;
	const char *stamp;
	const char *old_stamp;
	uint8_t prepare_id[16];
};

/* Hold the private installation lock through all calls. Open returns a null
 * handle when no update is pending. Begin moves the old inventory under the
 * transaction after making the pinned snapshot durable. Both output slots
 * must initially be null. Load and save inventories through the borrowed
 * base and target directory handles.
 */
publisher_status pl_transaction_open(pl_fs *fs, const char *identity,
	pl_transaction **out, publisher_error *error);
publisher_status pl_transaction_begin(pl_fs *fs, const char *identity,
	const publisher_release *release, pl_transaction **out,
	publisher_error *error, bool repair = false,
	bool retain_snapshot = true);
void pl_transaction_close(pl_transaction **transaction);
const publisher_release *pl_transaction_release(
	const pl_transaction *transaction);
const char *pl_transaction_snapshot_digest(const pl_transaction *transaction);
const char *pl_transaction_token(const pl_transaction *transaction);
/* Transfer the decoded snapshot from a reopened transaction. Begin can
 * omit this copy when its caller already owns the validated release. */
publisher_release *pl_transaction_take_release(pl_transaction *transaction);
publisher_status pl_transaction_verify_release(
	const pl_transaction *transaction, const publisher_release *release,
	publisher_error *error);
pl_fs *pl_transaction_base(const pl_transaction *transaction);
pl_fs *pl_transaction_target(const pl_transaction *transaction);
bool pl_transaction_committed(const pl_transaction *transaction);
bool pl_transaction_repair(const pl_transaction *transaction);

/* Operation views may move when adding. The referenced strings stay valid
 * until close. Add copies all fields. Checkpoint publishes pending records
 * as one atomic frame. Commit includes all pending records. After a commit,
 * ready replacements may supersede damaged staging for an existing path.
 */
size_t pl_transaction_operation_count(const pl_transaction *transaction);
size_t pl_transaction_precommit_count(const pl_transaction *transaction);
const pl_transaction_operation *pl_transaction_operation_at(
	const pl_transaction *transaction, size_t index);
publisher_status pl_transaction_add(pl_transaction *transaction,
	const pl_transaction_operation *operation, publisher_error *error);
publisher_status pl_transaction_checkpoint(pl_transaction *transaction,
	publisher_error *error);
publisher_status pl_transaction_commit(pl_transaction *transaction,
	publisher_error *error);

/* Completion publishes a previously synced target inventory. Before discard,
 * the caller must release prepared writes and private staging. Both calls
 * consume the handle after accepting the terminal journal record. Open
 * finishes a terminal transaction interrupted during retirement.
 */
publisher_status pl_transaction_complete(pl_transaction **transaction,
	publisher_error *error);
publisher_status pl_transaction_discard(pl_transaction **transaction,
	publisher_error *error);

#endif
