#ifndef PUBLISHER_LAUNCHER_POOL_H
#define PUBLISHER_LAUNCHER_POOL_H

#include "internal.h"

struct pl_pool;
typedef publisher_status (*pl_job_fn)(void *, publisher_progress_fn, void *,
	publisher_error *);

struct pl_job_result {
	size_t worker;
	publisher_status status;
	publisher_error error;
};

publisher_status pl_pool_open(size_t count, pl_pool **out,
	publisher_error *error);
/* Only the coordinator submits to an idle slot. It owns the job argument
	* until completion or pool close. */
void pl_pool_submit(pl_pool *pool, size_t worker, pl_job_fn run, void *state);
/* The coordinator waits for one completion and delivers progress itself. */
publisher_status pl_pool_wait(pl_pool *pool, publisher_progress_fn progress,
	void *state, pl_job_result *out, publisher_error *error);
void pl_pool_close(pl_pool **pool);

#endif
