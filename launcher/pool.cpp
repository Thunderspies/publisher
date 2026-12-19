#include "pool.h"
#include "../src/internal.h"
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <process.h>
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>
#endif

struct progress_path {
	char *text;
	size_t capacity;
};

struct pl_worker {
	pl_pool *pool;
#ifdef _WIN32
	HANDLE thread;
#else
	pthread_t thread;
#endif
	pl_job_fn run;
	void *state;
	bool ready;
	bool complete;
	publisher_status status;
	publisher_error error;
	bool changed;
	bool pending;
	publisher_diagnostic diagnostic;
	publisher_progress event;
	progress_path paths[2];
	bool path_slot;
	char phase[32];
};

struct pl_pool {
#ifdef _WIN32
	CRITICAL_SECTION mutex;
	CONDITION_VARIABLE changed;
#else
	pthread_mutex_t mutex;
	pthread_cond_t changed;
#endif
	size_t count;
	bool stop;
	bool logging;
	pl_worker *workers;
};

static void lock(pl_pool *pool)
{
#ifdef _WIN32
	EnterCriticalSection(&pool->mutex);
#else
	pthread_mutex_lock(&pool->mutex);
#endif
}

static void unlock(pl_pool *pool)
{
#ifdef _WIN32
	LeaveCriticalSection(&pool->mutex);
#else
	pthread_mutex_unlock(&pool->mutex);
#endif
}

static void wake(pl_pool *pool)
{
#ifdef _WIN32
	WakeAllConditionVariable(&pool->changed);
#else
	pthread_cond_broadcast(&pool->changed);
#endif
}

static bool wait_change(pl_pool *pool, bool periodic)
{
#ifdef _WIN32
	return !SleepConditionVariableCS(&pool->changed, &pool->mutex,
		periodic ? 100 : INFINITE) && GetLastError() == ERROR_TIMEOUT;
#else
	if (!periodic) {
		pthread_cond_wait(&pool->changed, &pool->mutex);
		return false;
	}
	struct timespec until = {};
	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_nsec += 100000000;
	if (until.tv_nsec >= 1000000000) {
		++until.tv_sec;
		until.tv_nsec -= 1000000000;
	}
	return pthread_cond_timedwait(&pool->changed, &pool->mutex, &until) ==
		ETIMEDOUT;
#endif
}

static const char *copy_progress_path(progress_path *slot, const char *path)
{
	if (!path)
		return NULL;
	if (slot->text && !strcmp(slot->text, path))
		return slot->text;
	size_t length = strlen(path) + 1;
	if (length > slot->capacity) {
		size_t grown = slot->capacity <= SIZE_MAX / 2 ?
			slot->capacity * 2 : length;
		size_t capacity = grown < length ? length : grown;
		char *text = (char *)realloc(slot->text, capacity);
		/* Progress paths are optional when allocation fails. */
		if (!text)
			return NULL;
		*slot = {text, capacity};
	}
	memcpy(slot->text, path, length);
	return slot->text;
}

/* Keep one outstanding event per worker. Only the caller invokes the
	* application callback. Pool shutdown releases blocked producers.
	*/
static void worker_log(const publisher_diagnostic *event, void *state)
{
	pl_worker *worker = (pl_worker *)state;
	pl_pool *pool = worker->pool;
	lock(pool);
	while (worker->pending && !pool->stop)
		wait_change(pool, false);
	if (!pool->stop) {
		worker->diagnostic = *event;
		worker->pending = true;
		wake(pool);
	}
	unlock(pool);
}

static int worker_progress(const publisher_progress *event, void *state)
{
	pl_worker *worker = (pl_worker *)state;
	pl_pool *pool = worker->pool;
	lock(pool);
	if (!pool->stop) {
		const char *path = copy_progress_path(
			&worker->paths[worker->path_slot], event->path);
		snprintf(worker->phase, sizeof(worker->phase), "%s",
			event->phase ? event->phase : "staging");
		worker->event = {worker->phase, path, event->completed,
			event->total};
		if (!worker->changed) {
			worker->changed = true;
			wake(pool);
		}
	}
	int keep = !pool->stop;
	unlock(pool);
	return keep;
}

#ifdef _WIN32
static unsigned __stdcall worker_main(void *state)
#else
static void *worker_main(void *state)
#endif
{
	pl_worker *worker = (pl_worker *)state;
	pl_pool *pool = worker->pool;
	if (pool->logging)
		publisher_set_thread_logger({worker_log, worker});
	lock(pool);
	while (!pool->stop) {
		if (!worker->ready) {
			wait_change(pool, false);
			continue;
		}
		worker->ready = false;
		unlock(pool);
		publisher_error error = {};
		publisher_status status = worker->run(worker->state,
			worker_progress, worker, &error);
		lock(pool);
		worker->status = status;
		worker->error = error;
		worker->complete = true;
		wake(pool);
	}
	unlock(pool);
	return 0;
}

void pl_pool_close(pl_pool **value)
{
	pl_pool *pool = *value;
	if (!pool)
		return;
	lock(pool);
	pool->stop = true;
	wake(pool);
	unlock(pool);
	for (size_t i = 0; i < pool->count; ++i) {
		pl_worker *worker = &pool->workers[i];
#ifdef _WIN32
		WaitForSingleObject(worker->thread, INFINITE);
		CloseHandle(worker->thread);
#else
		pthread_join(worker->thread, NULL);
#endif
		for (const auto &path : worker->paths)
			free(path.text);
	}
#ifdef _WIN32
	DeleteCriticalSection(&pool->mutex);
#else
	pthread_cond_destroy(&pool->changed);
	pthread_mutex_destroy(&pool->mutex);
#endif
	free(pool->workers);
	free(pool);
	*value = NULL;
}

publisher_status pl_pool_open(size_t count, pl_pool **out,
	publisher_error *error)
{
	*out = NULL;
	pl_pool *pool = (pl_pool *)calloc(1, sizeof(*pool));
	if (!pool)
		return px_fail(error, PUBLISHER_MEMORY, "Cannot allocate pool");
	pool->workers = (pl_worker *)calloc(count, sizeof(*pool->workers));
	if (!pool->workers) {
		free(pool);
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate workers");
	}
#ifdef _WIN32
	int code = InitializeCriticalSectionEx(&pool->mutex, 0, 0)
		? 0 : (int)GetLastError();
	InitializeConditionVariable(&pool->changed);
#else
	int code = pthread_mutex_init(&pool->mutex, NULL);
	if (!code) {
		code = pthread_cond_init(&pool->changed, NULL);
		if (code)
			pthread_mutex_destroy(&pool->mutex);
	}
#endif
	if (code) {
		free(pool->workers);
		free(pool);
		return px_fail(error, PUBLISHER_IO, "Cannot initialize pool");
	}
	pool->logging = px_logging();
	for (; pool->count < count; ++pool->count) {
		pl_worker *worker = &pool->workers[pool->count];
		worker->pool = pool;
#ifdef _WIN32
		worker->thread = (HANDLE)_beginthreadex(NULL, 0, worker_main,
			worker, 0, NULL);
		code = worker->thread ? 0 : 1;
#else
		code = pthread_create(&worker->thread, NULL, worker_main,
			worker);
#endif
		if (code) {
			pl_pool_close(&pool);
			return px_fail(error, PUBLISHER_IO,
				"Cannot start installation worker");
		}
	}
	*out = pool;
	return PUBLISHER_OK;
}

void pl_pool_submit(pl_pool *pool, size_t index, pl_job_fn run, void *state)
{
	lock(pool);
	pl_worker *worker = &pool->workers[index];
	worker->run = run;
	worker->state = state;
	worker->ready = true;
	wake(pool);
	unlock(pool);
}

publisher_status pl_pool_wait(pl_pool *pool, publisher_progress_fn progress,
	void *state, pl_job_result *out, publisher_error *error)
{
	lock(pool);
	for (;;) {
		bool reported = false;
		for (size_t i = 0; i < pool->count; ++i) {
			pl_worker *worker = &pool->workers[i];
			if (worker->pending) {
				auto event = worker->diagnostic;
				worker->pending = false;
				wake(pool);
				unlock(pool);
				px_deliver(&event);
				lock(pool);
				reported = true;
			}
			if (worker->changed) {
				reported = true;
				char phase[sizeof(worker->phase)];
				memcpy(phase, worker->phase, sizeof(phase));
				publisher_progress event = worker->event;
				/* Keep this slot valid during the callback. */
				worker->path_slot = !worker->path_slot;
				worker->changed = false;
				unlock(pool);
				publisher_status status = px_progress(progress,
					state, phase, event.path,
					event.completed, event.total, error);
				if (status != PUBLISHER_OK)
					return status;
				lock(pool);
			}
			if (worker->complete && !worker->changed &&
			    !worker->pending) {
				*out = {i, worker->status, worker->error};
				worker->complete = false;
				unlock(pool);
				return PUBLISHER_OK;
			}
		}
		if (reported || !wait_change(pool, true))
			continue;
		unlock(pool);
		publisher_status status = px_progress(progress, state,
			"staging", NULL, 0, 0, error);
		if (status != PUBLISHER_OK)
			return status;
		lock(pool);
	}
}
