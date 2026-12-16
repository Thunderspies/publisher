#ifndef PUBLISHER_LAUNCHER_PACKED_H
#define PUBLISHER_LAUNCHER_PACKED_H

#include "internal.h"

/* A provider catalog is pinned for this installation. */
struct pl_packed;
struct pack_file;

/* Routes borrow the digest and pinned catalog. A route without a pack is a
	* loose lookup whose existence is established by its GET. */
struct pl_fetch_route {
	const char *digest;
	uint64_t size;
	size_t provider;
	const char *root;
	const pack_file *pack;
	uint64_t offset;
};

struct pl_fetch_range {
	const char *root;
	const pack_file *pack;
	size_t provider;
	uint64_t offset;
	uint64_t size;
	const pl_fetch_route **objects;
	size_t count;
};

publisher_status pl_packed_open(const pl_options *options, pl_packed **out,
	publisher_error *error, pl_fs *cache = NULL);
void pl_packed_free(pl_packed **packed);
struct pl_record;
publisher_status pl_packed_versions(pl_packed *packed,
	const publisher_release_info *release, pl_record *records, bool sparse,
	publisher_error *error);
publisher_status pl_packed_select_objects(pl_packed *packed,
	const pl_fetch_route **required, size_t count, publisher_error *error);
void pl_packed_finish_versions(pl_packed *packed);
/* Coordinator only. Resume after a loose NOT_FOUND with provider + 1. */
publisher_status pl_packed_resolve(pl_packed *packed, const char *digest,
	uint64_t size, size_t first_provider, pl_fetch_route *out,
	publisher_error *error);
/* Probe in provider order without opening a catalog or a loose object. */
bool pl_packed_has_cached_http(const pl_packed *packed);
bool pl_packed_cached_http_route(pl_packed *packed, const char *digest,
	uint64_t size, pl_fetch_route *out);
/* Caller owns the range array, which borrows stable routes. The optional
 * occupied spans block gap coalescing for the same provider and pack.
 */
publisher_status pl_packed_ranges(const pl_fetch_route *const *routes,
	size_t count, pl_fetch_range **out, size_t *out_count,
	publisher_error *error, bool merge_gaps = true,
	const pl_fetch_range *const *occupied = NULL,
	size_t occupied_count = 0);
void pl_packed_ranges_free(pl_fetch_range **ranges, size_t count);
/* Stage one span. Skip slice verification only when the consuming readers
 * verify exact stored bytes before publishing them.
 */
publisher_status pl_fetch_range_stage(const pl_fetch_range *range,
	pl_fs *stage, const char *path, publisher_progress_fn progress,
	void *state, publisher_error *error, bool verify_slices = true,
	px_http_range_reader *reader = NULL);
/* Fetch a nonempty packed span into caller-owned storage of range->size
 * bytes. Use the same slice verification policy as the staged-file path. */
publisher_status pl_fetch_range_memory(const pl_fetch_range *range,
	unsigned char *bytes, publisher_progress_fn progress, void *state,
	publisher_error *error, bool verify_slices = true);
/* Open one response covering adjacent ranges starting at the first span. */
publisher_status pl_fetch_range_stream(const pl_fetch_range *first,
	uint64_t size, px_http_range_reader **out, publisher_error *error);
/* Open an independent stream bounded to the exact object or append its
	* bytes to an existing stream. Only use a successfully staged span. */
publisher_status pl_fetch_slice_open(pl_fs *stage, const char *path,
	const pl_fetch_range *range, const pl_fetch_route *route, FILE **out,
	publisher_progress_fn progress, void *state, publisher_error *error,
	unsigned char *memory = NULL);
publisher_status pl_fetch_slice_copy(pl_fs *stage, const char *path,
	const pl_fetch_range *range, const pl_fetch_route *route, FILE *out,
	publisher_progress_fn progress, void *state, publisher_error *error);

enum {
	PL_FETCH_WINDOW = 8 * 1024 * 1024,
	PL_STAGED_SPAN_LIMIT = 32 * 1024 * 1024
};

struct pl_fetch_window {
	unsigned char *bytes;
	size_t capacity;
};

struct pl_fetch_reader {
	pl_fetch_route route;
	FILE *stream;
	unsigned char *window;
	size_t window_offset;
	uint64_t offset;
	uint64_t remaining;
	uint64_t buffered;
	publisher_progress_fn progress;
	void *state;
};

/* Read the suffix beginning at start within a resolved stored object.
 * Borrow the route's catalog and strings until close. Fetch lazily in
 * windows of at most PL_FETCH_WINDOW. Unpacked objects also need range
 * support. The caller verifies the full digest, including any prefix.
 */
publisher_status pl_fetch_reader_open(const pl_fetch_route *route,
	uint64_t start, publisher_progress_fn progress, void *state,
	pl_fetch_reader *out, publisher_error *error);
/* Borrow a caller-owned window for suffix fetches. Start with a zeroed
 * window and free its bytes after the last reader closes. Allow only one
 * live reader per window. A fetch can overwrite all previous contents.
 */
publisher_status pl_fetch_reader_open_memory(const pl_fetch_route *route,
	uint64_t start, publisher_progress_fn progress, void *state,
	pl_fetch_window *window, pl_fetch_reader *out, publisher_error *error);
/* Read a suffix from a successfully staged span without copying it.
 * If memory is supplied, borrow its bytes instead of opening the file.
 * Keep the borrowed storage valid and unchanged until all readers close.
 * All open functions initialize out. Close a live reader before reuse.
 */
publisher_status pl_fetch_reader_slice(pl_fs *stage, const char *path,
	const pl_fetch_range *range, const pl_fetch_route *route,
	uint64_t start, pl_fetch_reader *out, publisher_error *error,
	unsigned char *memory = NULL);
/* Read bounded stored bytes. A successful zero length indicates EOF when
 * capacity is positive. Close after error. Serialize reads and close.
 * Close clears the state.
 */
publisher_status pl_fetch_reader_read(void *reader, unsigned char *bytes,
	size_t capacity, size_t *length, publisher_error *error);
publisher_status pl_fetch_reader_close(pl_fetch_reader *reader,
	publisher_error *error);

#endif
