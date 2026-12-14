#ifndef PUBLISHER_LAUNCHER_LOOSE_RESUME_H
#define PUBLISHER_LAUNCHER_LOOSE_RESUME_H

#include "packed.h"

/* A private raw staged output is reserved in the install transaction.
 * Read its last durable prefix after confirming its identity. A missing
 * receipt is zero. The prefix is checked against the pinned exact digest
 * before counting the output ready for publication.
 */
bool pl_loose_checkpoint_file(const char *stage, const char *path);
publisher_status pl_loose_checkpoint_read(pl_fs *fs, const char *stage,
	uint64_t size, uint64_t *offset, publisher_error *error);
publisher_status pl_loose_resume(pl_fs *fs, const char *stage,
	const char *identity, uint64_t offset,
	const publisher_file_info *info, const pl_fetch_route *route,
	pl_fetch_window *window, bool *absent, publisher_progress_fn progress,
	void *state, publisher_error *error);

#endif
