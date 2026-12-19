#include "packed.h"
#include "state.h"
#include "../src/internal.h"
#include "../src/packed_read.hpp"
#include "../src/util.h"
#include <mbedtls/sha256.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define pack_seek _fseeki64
#else
#define pack_seek fseeko
#endif

static const uint64_t gap_limit = 64u * 1024u;

struct pl_packed {
	const pl_options *options;
	pack_repository *repositories;
	bool finished_versions;
	pack_block_cache cache;
	pack_object *inline_objects;
	size_t inline_count;
	size_t inline_capacity;
};

static publisher_status read_catalog(pl_packed *packed, size_t provider,
	publisher_error *error)
{
	const pl_options *options = packed->options;
	auto *repo = &packed->repositories[provider];
	if (repo->loaded)
		return PUBLISHER_OK;
	publisher_status status = px_packed_load(repo, provider,
		options->repositories[provider], options->progress,
		options->state, error);
	if (status == PUBLISHER_OK && packed->finished_versions)
		px_packed_drop_versions(repo);
	return status;
}

/* Bound an installation's cache to 1024 files of at most 128 KiB.
 * A collision only evicts the previous block at the digest's slot.
 */
static constexpr size_t cached_block_limit = 128 * 1024;

static void cached_block_path(const unsigned char *hash, char path[24])
{
	unsigned slot = hash[0] * 4 + (hash[1] >> 6);
	snprintf(path, 24, "catalog-blocks/%03x", slot);
}

static bool read_cached_block(void *opaque, const unsigned char *hash,
	unsigned char *bytes, size_t size)
{
	if (size > cached_block_limit)
		return false;
	char path[24];
	cached_block_path(hash, path);
	FILE *file = NULL;
	auto *fs = (pl_fs *)opaque;
	if (pl_fs_read(fs, path, &file, NULL) != PUBLISHER_OK)
		return false;
	bool ok = fread(bytes, 1, size, file) == size &&
		fgetc(file) == EOF && !ferror(file);
	fclose(file);
	return ok;
}

static void write_cached_block(void *opaque, const unsigned char *hash,
	const unsigned char *bytes, size_t size)
{
	if (size > cached_block_limit)
		return;
	auto *fs = (pl_fs *)opaque;
	const char *pending = "catalog-blocks/pending";
	FILE *file = NULL;
	if (pl_fs_write(fs, pending, 1, &file, NULL) != PUBLISHER_OK)
		return;
	bool ok = fwrite(bytes, 1, size, file) == size;
	ok = fclose(file) == 0 && ok;
	char path[24];
	cached_block_path(hash, path);
	if (!ok || pl_fs_replace(fs, pending, fs, path, NULL) != PUBLISHER_OK)
		pl_fs_remove(fs, pending, 0, NULL);
}

publisher_status pl_packed_open(const pl_options *options, pl_packed **out,
	publisher_error *error, pl_fs *cache)
{
	*out = NULL;
	pl_packed *packed = (pl_packed *)calloc(1, sizeof(pl_packed));
	if (!packed)
		return px_fail(error, PUBLISHER_MEMORY,
			"File pack provider allocation failed");
	if (options->repository_count) {
		packed->repositories = (pack_repository *)calloc(
			options->repository_count, sizeof(pack_repository));
		if (!packed->repositories) {
			free(packed);
			return px_fail(error, PUBLISHER_MEMORY,
				"File pack provider allocation failed");
		}
	}
	packed->options = options;
	bool remote = false;
	for (size_t i = 0; i < options->repository_count; ++i)
		remote |= !strncmp(options->repositories[i], "http://", 7) ||
			!strncmp(options->repositories[i], "https://", 8);
	if (cache && remote && !options->offline &&
	    pl_fs_mkdirs(cache, "catalog-blocks", NULL) == PUBLISHER_OK) {
		pl_fs_remove(cache, "catalog-blocks/pending", 0, NULL);
		packed->cache = {cache, read_cached_block, write_cached_block};
		for (size_t i = 0; i < options->repository_count; ++i)
			packed->repositories[i].block_cache = &packed->cache;
	}
	*out = packed;
	return PUBLISHER_OK;
}

void pl_packed_free(pl_packed **packed)
{
	pl_packed *value = *packed;
	if (!value)
		return;
	for (size_t i = 0; i < value->options->repository_count; ++i)
		px_packed_clear(&value->repositories[i]);
	free(value->repositories);
	free(value->inline_objects);
	free(value);
	*packed = NULL;
}

static int compare_inline_object(const void *a, const void *b)
{
	return strcmp(((const pack_object *)a)->digest,
		((const pack_object *)b)->digest);
}

static const pack_object *find_inline_object(const pl_packed *packed,
	const char *digest, size_t provider)
{
	if (!packed->inline_count || provider)
		return NULL;
	pack_object key = {};
	key.digest = digest;
	return (const pack_object *)bsearch(&key, packed->inline_objects,
		packed->inline_count, sizeof(key), compare_inline_object);
}

static publisher_status add_inline_routes(pl_packed *packed,
	pack_repository *repo, const publisher_version *version,
	publisher_error *error)
{
	pack_object routes[2] = {};
	auto status = px_packed_inline_routes(repo, version, routes, error);
	if (status != PUBLISHER_OK)
		return status;
	for (const auto &route : routes) {
		if (!route.pack)
			continue;
		if (packed->inline_count == packed->inline_capacity) {
			const size_t capacity = packed->inline_capacity ?
				packed->inline_capacity * 2 : 64;
			if (capacity > SIZE_MAX / sizeof(pack_object))
				return px_fail(error, PUBLISHER_MEMORY,
					"Too many inline object routes");
			auto *objects = (pack_object *)realloc(
				packed->inline_objects,
				capacity * sizeof(pack_object));
			if (!objects)
				return px_fail(error, PUBLISHER_MEMORY,
					"Cannot allocate inline object routes");
			packed->inline_objects = objects;
			packed->inline_capacity = capacity;
		}
		packed->inline_objects[packed->inline_count++] = route;
	}
	return PUBLISHER_OK;
}

publisher_status pl_packed_versions(pl_packed *packed,
	const publisher_release_info *release, pl_record *records, bool sparse,
	publisher_error *error)
{
	const auto *options = packed->options;
	/* Start object-only providers with an empty version mask on warm
	 * installs. A provider's mask is valid until its first load. */
	static constexpr bool empty[256] = {};
	if (sparse)
		for (size_t p = 0; p < options->repository_count; ++p)
			packed->repositories[p].wanted_versions = empty;
	for (size_t p = 0; p < options->repository_count; ++p) {
		bool wanted[256] = {};
		bool missing = false;
		for (size_t i = 0; i < release->entry_count; ++i) {
			if (records[i].version)
				continue;
			missing = true;
			if (sparse) {
				const char *id = release->entries[i].version;
				char prefix[] = {id[0], id[1], 0};
				wanted[strtoul(prefix, NULL, 16)] = true;
			}
		}
		if (!missing) {
			px_clear(error);
			return PUBLISHER_OK;
		}
		auto *repo = &packed->repositories[p];
		if (sparse)
			repo->wanted_versions = wanted;
		auto status = read_catalog(packed, p, error);
		repo->wanted_versions = sparse ? empty : NULL;
		if (status != PUBLISHER_OK)
			return status;
		for (size_t i = 0; i < release->entry_count; ++i) {
			if (records[i].version)
				continue;
			status = px_read_version_cached(options->repositories +
				p, 1, NULL, release->entries[i].version,
				options->progress, options->state,
				&records[i].version, error, repo);
			if (status != PUBLISHER_OK &&
			    status != PUBLISHER_NOT_FOUND)
				return status;
			if (status == PUBLISHER_OK && !p) {
				status = add_inline_routes(packed, repo,
					records[i].version, error);
				if (status != PUBLISHER_OK)
					return status;
			}
		}
	}
	for (size_t i = 0; i < release->entry_count; ++i)
		if (!records[i].version) {
			auto status = px_fail(error, PUBLISHER_NOT_FOUND,
				"Exact file version is absent from configured "
				"repositories");
			px_log("error", "read_version", "version_not_found",
				status, NULL, "publisher", 0, 0, NULL,
				release->entries[i].version,
				options->repository_count);
			px_error_context(error, "Find version",
				release->entries[i].version);
			return status;
		}
	px_clear(error);
	return PUBLISHER_OK;
}

publisher_status pl_packed_select_objects(pl_packed *packed,
	const pl_fetch_route **required, size_t count, publisher_error *error)
{
	if (!packed->options->repository_count ||
	    !packed->repositories[0].wanted_versions)
		return PUBLISHER_OK;
	size_t providers = packed->options->repository_count;
	for (size_t i = 0; count && i < providers; ++i) {
		auto status = read_catalog(packed, i, error);
		if (status != PUBLISHER_OK)
			return status;
		auto *repo = &packed->repositories[i];
		/* Existence at a loose provider is established by the actual
		 * object request. Later providers remain lazy in that case. */
		if (!repo->catalog)
			break;
		if (repo->index) {
			bool wanted[256] = {};
			for (size_t n = 0; n < count; ++n) {
				const char *digest = required[n]->digest;
				if (find_inline_object(packed, digest, i))
					continue;
				char prefix[] = {digest[0], digest[1], 0};
				wanted[strtoul(prefix, NULL, 16)] = true;
			}
			status = px_packed_select_objects(repo, wanted, error);
			if (status != PUBLISHER_OK)
				return status;
		}
		size_t remaining = 0;
		for (size_t n = 0; n < count; ++n) {
			const char *digest = required[n]->digest;
			if (!find_inline_object(packed, digest, i) &&
			    !px_packed_find_object(repo, digest))
				required[remaining++] = required[n];
		}
		count = remaining;
	}
	return PUBLISHER_OK;
}

void pl_packed_finish_versions(pl_packed *packed)
{
	packed->finished_versions = true;
	if (packed->inline_count > 1)
		qsort(packed->inline_objects, packed->inline_count,
			sizeof(*packed->inline_objects), compare_inline_object);
	for (size_t i = 0; i < packed->options->repository_count; ++i)
		px_packed_drop_versions(&packed->repositories[i]);
}

static publisher_status resolve_route(pl_packed *packed, const char *digest,
	uint64_t size, size_t first_provider, pl_fetch_route *out,
	publisher_error *error, bool load_catalogs)
{
	px_clear(error);
	*out = {};
	const pl_options *options = packed->options;
	for (size_t i = first_provider; i < options->repository_count; ++i) {
		pack_repository *repo = &packed->repositories[i];
		if (!repo->loaded) {
			if (!load_catalogs)
				break;
			publisher_status status = read_catalog(packed, i,
				error);
			if (status != PUBLISHER_OK)
				return status;
		}
		if (!repo->catalog) {
			*out = {digest, size, i, options->repositories[i],
				NULL, 0};
			return PUBLISHER_OK;
		}
		const auto *object = find_inline_object(packed, digest, i);
		if (!object) {
			if (load_catalogs && repo->index) {
				auto status = px_packed_objects(repo, digest,
					error);
				if (status != PUBLISHER_OK)
					return status;
			}
			object = px_packed_find_object(repo, digest);
		}
		if (!object && !load_catalogs && repo->index)
			break;
		if (!object)
			continue;
		if (object->size != size)
			return px_fail(error, PUBLISHER_INTEGRITY,
				"File pack object size disagrees with version "
				"metadata");
		*out = {digest, size, i, options->repositories[i],
			object->pack, object->offset};
		return PUBLISHER_OK;
	}
	return px_fail(error, PUBLISHER_NOT_FOUND,
		"Exact stored object is absent from configured repositories");
}

publisher_status pl_packed_resolve(pl_packed *packed, const char *digest,
	uint64_t size, size_t first_provider, pl_fetch_route *out,
	publisher_error *error)
{
	auto status = resolve_route(packed, digest, size, first_provider, out,
		error, true);
	if (status == PUBLISHER_NOT_FOUND)
		px_log("debug", "fetch_object", "object_not_found", status,
			digest, "publisher", 0, 0, NULL, NULL,
			packed->options->repository_count);
	return status;
}

static bool http_root(const char *root)
{
	return !strncmp(root, "http://", 7) || !strncmp(root, "https://", 8);
}

bool pl_packed_has_cached_http(const pl_packed *packed)
{
	for (size_t i = 0; i < packed->options->repository_count; ++i) {
		const auto &repo = packed->repositories[i];
		if (!repo.loaded || !repo.catalog)
			break;
		if (http_root(packed->options->repositories[i]))
			return true;
	}
	return false;
}

bool pl_packed_cached_http_route(pl_packed *packed, const char *digest,
	uint64_t size, pl_fetch_route *out)
{
	return resolve_route(packed, digest, size, 0, out, NULL, false) ==
		PUBLISHER_OK && out->pack && http_root(out->root);
}

static int compare_routes(const void *a, const void *b)
{
	const auto *left = *(const pl_fetch_route *const *)a;
	const auto *right = *(const pl_fetch_route *const *)b;
	if (left->provider != right->provider)
		return left->provider < right->provider ? -1 : 1;
	if (!left->pack || !right->pack) {
		if (left->pack != right->pack)
			return left->pack ? -1 : 1;
		return strcmp(left->digest, right->digest);
	}
	int order = strcmp(left->pack->id, right->pack->id);
	if (order)
		return order;
	/* Empty entries must not split runs of nonempty neighbors. */
	if ((left->size == 0) != (right->size == 0))
		return left->size ? -1 : 1;
	if (left->offset != right->offset)
		return left->offset < right->offset ? -1 : 1;
	return strcmp(left->digest, right->digest);
}

static bool merge_route(pl_fetch_range *range, const pl_fetch_route *route,
	uint64_t max_gap, const pl_fetch_range *const *occupied,
	size_t occupied_count)
{
	if (!route->pack || route->pack != range->pack ||
		route->provider != range->provider || !route->size ||
		!range->size || range->size > PL_STAGED_SPAN_LIMIT)
		return false;
	uint64_t end = route->offset + route->size;
	uint64_t range_end = range->offset + range->size;
	if ((route->offset > range_end &&
			route->offset - range_end > max_gap) ||
		end - range->offset > PL_STAGED_SPAN_LIMIT)
		return false;
	if (range_end < route->offset)
		for (size_t i = 0; i < occupied_count; ++i) {
			const auto *span = occupied[i];
			if (span->provider == range->provider &&
			    span->pack == range->pack && span->size &&
			    span->offset < route->offset &&
			    range_end < span->offset + span->size)
				return false;
		}
	if (end > range_end)
		range->size = end - range->offset;
	++range->count;
	return true;
}

publisher_status pl_packed_ranges(const pl_fetch_route *const *routes,
	size_t count, pl_fetch_range **out, size_t *out_count,
	publisher_error *error, bool merge_gaps,
	const pl_fetch_range *const *occupied, size_t occupied_count)
{
	*out = NULL;
	*out_count = 0;
	if (!count)
		return PUBLISHER_OK;
	if (count > SIZE_MAX / sizeof(pl_fetch_range) ||
		count > SIZE_MAX / sizeof(pl_fetch_route *))
		return px_fail(error, PUBLISHER_MEMORY, "Too many file ranges");
	const pl_fetch_route **sorted = (const pl_fetch_route **)malloc(
		count * sizeof(*sorted));
	pl_fetch_range *ranges = (pl_fetch_range *)calloc(count,
		sizeof(*ranges));
	if (!sorted || !ranges) {
		free(sorted);
		free(ranges);
		return px_fail(error, PUBLISHER_MEMORY,
			"File range plan allocation failed");
	}
	memcpy(sorted, routes, count * sizeof(*sorted));
	qsort(sorted, count, sizeof(*sorted), compare_routes);
	size_t used = 0;
	uint64_t max_gap = merge_gaps ? gap_limit : 0;
	for (size_t i = 0; i < count; ++i) {
		const pl_fetch_route *route = sorted[i];
		if (used && merge_route(&ranges[used - 1], route, max_gap,
				occupied, occupied_count))
			continue;
		ranges[used++] = {route->root, route->pack, route->provider,
			route->offset, route->size, sorted + i, 1};
	}
	*out = ranges;
	*out_count = used;
	return PUBLISHER_OK;
}

void pl_packed_ranges_free(pl_fetch_range **ranges, size_t count)
{
	if (!*ranges)
		return;
	if (count)
		free((*ranges)[0].objects);
	free(*ranges);
	*ranges = NULL;
}

static publisher_status slice_offset(const pl_fetch_range *range,
	const pl_fetch_route *route, uint64_t start, uint64_t *out,
	publisher_error *error)
{
	if (route->provider != range->provider || route->pack != range->pack ||
		route->offset < range->offset)
		return px_fail(error, PUBLISHER_INVALID, "Invalid pack slice");
	uint64_t offset = route->offset - range->offset;
	if (offset > range->size || offset > INT64_MAX ||
		route->size > range->size - offset || start > route->size ||
		start > INT64_MAX - offset)
		return px_fail(error, PUBLISHER_INVALID, "Invalid pack slice");
	*out = offset + start;
	return PUBLISHER_OK;
}

static publisher_status seek_slice(FILE *input, const pl_fetch_range *range,
	const pl_fetch_route *route, publisher_error *error, uint64_t start = 0)
{
	uint64_t offset = 0;
	publisher_status status = slice_offset(range, route, start, &offset,
		error);
	if (status != PUBLISHER_OK)
		return status;
	if (pack_seek(input, (int64_t)offset, SEEK_SET))
		return px_fail(error, PUBLISHER_IO, "Cannot seek pack slice");
	return PUBLISHER_OK;
}

static publisher_status verify_slice(FILE *input, const pl_fetch_range *range,
	const pl_fetch_route *route, publisher_progress_fn progress,
	void *state, publisher_error *error, const unsigned char *memory = NULL)
{
	uint64_t offset = 0;
	publisher_status status = memory ? slice_offset(range, route, 0,
		&offset, error) : seek_slice(input, range, route, error);
	if (status != PUBLISHER_OK)
		return status;
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	if (mbedtls_sha256_starts(&hash, 0))
		status = px_fail(error, PUBLISHER_IO, "Cannot hash pack slice");
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "hash", route->digest,
			0, route->size, error);
	unsigned char bytes[PX_CHUNK_SIZE];
	uint64_t count = 0;
	while (status == PUBLISHER_OK && count < route->size) {
		uint64_t left = route->size - count;
		size_t take = left < sizeof(bytes)
			? (size_t)left : sizeof(bytes);
		if (!memory && fread(bytes, 1, take, input) != take)
			status = px_fail(error, ferror(input) ? PUBLISHER_IO :
				PUBLISHER_INTEGRITY, "Cannot read pack slice");
		else if (mbedtls_sha256_update(&hash,
			memory ? memory + offset + count : bytes, take))
			status = px_fail(error, PUBLISHER_IO,
				"Cannot hash pack slice");
		else {
			count += take;
			status = px_progress(progress, state, "hash",
				route->digest, count, route->size, error);
		}
	}
	unsigned char digest[32];
	if (status == PUBLISHER_OK && mbedtls_sha256_finish(&hash, digest))
		status = px_fail(error, PUBLISHER_IO, "Cannot hash pack slice");
	if (status == PUBLISHER_OK) {
		char actual[65];
		px_hex_encode(digest, sizeof(digest), actual);
		if (strcmp(actual, route->digest)) {
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Stored object length or SHA256 is invalid");
			px_log("error", "verify_object", "checksum_mismatch",
				status, route->digest, "publisher", 0, 0,
				actual);
		}
	} else if (status == PUBLISHER_IO) {
		px_log("error", "verify_object", "validation_failed", status,
			route->digest);
	}
	mbedtls_sha256_free(&hash);
	return status;
}

publisher_status pl_fetch_range_stage(const pl_fetch_range *range,
	pl_fs *stage, const char *path, publisher_progress_fn progress,
	void *state, publisher_error *error, bool verify_slices,
	px_http_range_reader *reader)
{
	FILE *output = NULL;
	publisher_status status = pl_fs_write(stage, path, 1, &output, error);
	if (status != PUBLISHER_OK)
		return status;
	if (reader) {
		status = px_http_range_read(reader, output, range->size,
			progress, state, error);
		if (status == PUBLISHER_NOT_FOUND)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"File pack referenced by catalog is missing");
	} else if (range->pack) {
		status = px_packed_fetch_range(range->root, range->pack,
			output, range->offset, range->size, progress, state,
			error);
	} else {
		char relative[80];
		snprintf(relative, sizeof(relative), "objects/%s",
			range->objects[0]->digest);
		status = px_fetch_stream(range->root, relative, output,
			range->size, range->size, progress, state, error);
	}
	if (fclose(output) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close staged range");
	FILE *input = NULL;
	if (status == PUBLISHER_OK && verify_slices)
		status = pl_fs_read(stage, path, &input, error);
	for (size_t i = 0;
	     input && status == PUBLISHER_OK && i < range->count; ++i)
		status = verify_slice(input, range, range->objects[i], progress,
			state, error);
	if (input && fclose(input) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close staged range");
	if (status != PUBLISHER_OK)
		pl_fs_remove(stage, path, 0, NULL);
	return status;
}

publisher_status pl_fetch_range_memory(const pl_fetch_range *range,
	unsigned char *bytes, publisher_progress_fn progress, void *state,
	publisher_error *error, bool verify_slices)
{
	if (!range->pack || !bytes || !range->size || range->size > SIZE_MAX)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid packed memory range");
	publisher_status status = px_packed_fetch_range_into(range->root,
		range->pack, bytes, range->offset, (size_t)range->size,
		progress, state, error);
	for (size_t i = 0; verify_slices && status == PUBLISHER_OK &&
	     i < range->count; ++i)
		status = verify_slice(NULL, range, range->objects[i], progress,
			state, error, bytes);
	return status;
}

publisher_status pl_fetch_range_stream(const pl_fetch_range *first,
	uint64_t size, px_http_range_reader **out, publisher_error *error)
{
	char relative[80];
	snprintf(relative, sizeof(relative), "packs/%s.hogg", first->pack->id);
	return px_http_range_open(first->root, relative, first->offset, size,
		first->pack->size, out, error);
}

publisher_status pl_fetch_slice_copy(pl_fs *stage, const char *path,
	const pl_fetch_range *range, const pl_fetch_route *route, FILE *out,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	FILE *input = NULL;
	publisher_status status = pl_fs_read(stage, path, &input, error);
	if (status == PUBLISHER_OK)
		status = seek_slice(input, range, route, error);
	unsigned char bytes[PX_CHUNK_SIZE];
	uint64_t count = 0;
	while (status == PUBLISHER_OK && count < route->size) {
		uint64_t left = route->size - count;
		size_t take = left < sizeof(bytes)
			? (size_t)left : sizeof(bytes);
		if (fread(bytes, 1, take, input) != take ||
			fwrite(bytes, 1, take, out) != take) {
			status = px_fail(error, PUBLISHER_IO,
				"Cannot copy staged pack slice");
			break;
		}
		count += take;
		status = px_progress(progress, state, "copy", route->digest,
			count, route->size, error);
	}
	if (input && fclose(input) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close pack slice");
	return status;
}

publisher_status pl_fetch_slice_open(pl_fs *stage, const char *path,
	const pl_fetch_range *range, const pl_fetch_route *route, FILE **out,
	publisher_progress_fn progress, void *state, publisher_error *error,
	unsigned char *memory)
{
	*out = NULL;
	if (!memory && route->provider == range->provider &&
		route->pack == range->pack &&
		range->offset == route->offset && range->size == route->size)
		return pl_fs_read(stage, path, out, error);
	FILE *slice = tmpfile();
	if (!slice)
		return px_fail(error, PUBLISHER_IO,
			"Cannot stage an exact pack slice");
	publisher_status status = PUBLISHER_OK;
	if (memory) {
		uint64_t offset = 0;
		status = slice_offset(range, route, 0, &offset, error);
		if (status == PUBLISHER_OK &&
			(range->size > SIZE_MAX ||
			 fwrite(memory + offset, 1, (size_t)route->size,
				slice) != route->size))
			status = px_fail(error, PUBLISHER_IO,
				"Cannot copy memory pack slice");
		if (status == PUBLISHER_OK)
			status = px_progress(progress, state, "copy",
				route->digest, route->size, route->size, error);
	} else {
		status = pl_fetch_slice_copy(stage, path, range,
			route, slice, progress, state, error);
	}
	if (status == PUBLISHER_OK && pack_seek(slice, 0, SEEK_SET))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot rewind pack slice");
	if (status == PUBLISHER_OK)
		*out = slice;
	else
		fclose(slice);
	return status;
}

publisher_status pl_fetch_reader_open(const pl_fetch_route *route,
	uint64_t start, publisher_progress_fn progress, void *state,
	pl_fetch_reader *out, publisher_error *error)
{
	*out = {};
	if (!route || !route->root || !route->digest ||
	    start > route->size ||
	    (route->pack && (route->offset > route->pack->size ||
	     route->size > route->pack->size - route->offset)) ||
	    (!route->pack && (route->offset ||
	     !px_digest_valid(route->digest, 64))))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid packed object reader");
	out->route = *route;
	out->offset = route->offset + start;
	out->remaining = route->size - start;
	out->progress = progress;
	out->state = state;
	return PUBLISHER_OK;
}

publisher_status pl_fetch_reader_open_memory(const pl_fetch_route *route,
	uint64_t start, publisher_progress_fn progress, void *state,
	pl_fetch_window *window, pl_fetch_reader *out, publisher_error *error)
{
	publisher_status status = pl_fetch_reader_open(route, start, progress,
		state, out, error);
	if (status != PUBLISHER_OK || !out->remaining)
		return status;
	size_t capacity = PL_FETCH_WINDOW;
	if (out->remaining < capacity)
		capacity = (size_t)out->remaining;
	if (window->capacity < capacity) {
		/* Previous contents are scratch. Growth needs no copy. */
		free(window->bytes);
		*window = {};
		window->bytes = (unsigned char *)malloc(capacity);
		if (!window->bytes) {
			*out = {};
			return px_fail(error, PUBLISHER_MEMORY,
				"Cannot allocate stored object window");
		}
		window->capacity = capacity;
	}
	out->window = window->bytes;
	return PUBLISHER_OK;
}

publisher_status pl_fetch_reader_slice(pl_fs *stage, const char *path,
	const pl_fetch_range *range, const pl_fetch_route *route,
	uint64_t start, pl_fetch_reader *out, publisher_error *error,
	unsigned char *memory)
{
	*out = {};
	if (memory) {
		uint64_t offset = 0;
		publisher_status status = slice_offset(range, route, start,
			&offset, error);
		if (status != PUBLISHER_OK)
			return status;
		if (range->size > SIZE_MAX)
			return px_fail(error, PUBLISHER_CAPACITY,
				"Memory pack span exceeds addressable size");
		out->window = memory;
		out->window_offset = (size_t)offset;
		out->remaining = out->buffered = route->size - start;
		return PUBLISHER_OK;
	}
	FILE *input = NULL;
	publisher_status status = pl_fs_read(stage, path, &input, error);
	if (status == PUBLISHER_OK)
		status = seek_slice(input, range, route, error, start);
	if (status == PUBLISHER_OK) {
		out->stream = input;
		out->remaining = out->buffered = route->size - start;
	} else if (input) {
		fclose(input);
	}
	return status;
}

static publisher_status fetch_reader_window(pl_fetch_reader *reader,
	publisher_error *error)
{
	if (!reader->window) {
		if (!reader->stream)
			reader->stream = tmpfile();
		if (!reader->stream || pack_seek(reader->stream, 0, SEEK_SET))
			return px_fail(error, PUBLISHER_IO,
				"Cannot prepare packed object window");
	}
	size_t amount = PL_FETCH_WINDOW;
	if (reader->remaining < amount)
		amount = (size_t)reader->remaining;
	const auto *route = &reader->route;
	publisher_status status;
	if (route->pack) {
		status = reader->window ?
			px_packed_fetch_range_into(route->root, route->pack,
				reader->window, reader->offset, amount,
				reader->progress, reader->state, error) :
			px_packed_fetch_range(route->root, route->pack,
				reader->stream, reader->offset, amount,
				reader->progress, reader->state, error);
	} else {
		char relative[80];
		snprintf(relative, sizeof(relative), "objects/%s",
			route->digest);
		status = reader->window ? px_fetch_range_into(route->root,
			relative, reader->window, reader->offset, amount,
			route->size, reader->progress, reader->state, error) :
			px_fetch_range(route->root, relative, reader->stream,
				reader->offset, amount, route->size,
				reader->progress, reader->state, error);
	}
	if (status == PUBLISHER_OK && !reader->window &&
		pack_seek(reader->stream, 0, SEEK_SET))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot rewind packed object window");
	if (status == PUBLISHER_OK) {
		reader->buffered = amount;
		reader->window_offset = 0;
	}
	return status;
}

publisher_status pl_fetch_reader_read(void *opaque, unsigned char *bytes,
	size_t capacity, size_t *length, publisher_error *error)
{
	auto *reader = (pl_fetch_reader *)opaque;
	*length = 0;
	if (!capacity || !reader->remaining)
		return PUBLISHER_OK;
	if (!reader->buffered) {
		publisher_status status = fetch_reader_window(reader, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	size_t amount = capacity;
	if (amount > reader->buffered)
		amount = (size_t)reader->buffered;
	if (reader->window) {
		memcpy(bytes, reader->window + reader->window_offset, amount);
		reader->window_offset += amount;
	} else if (fread(bytes, 1, amount, reader->stream) != amount) {
		return px_fail(error, ferror(reader->stream) ?
			PUBLISHER_IO : PUBLISHER_INTEGRITY,
			"Truncated stored object stream");
	}
	reader->buffered -= amount;
	reader->remaining -= amount;
	reader->offset += amount;
	*length = amount;
	return PUBLISHER_OK;
}

publisher_status pl_fetch_reader_close(pl_fetch_reader *reader,
	publisher_error *error)
{
	FILE *stream = reader->stream;
	*reader = {};
	if (stream && fclose(stream))
		return px_fail(error, PUBLISHER_IO,
			"Cannot close stored object reader");
	return PUBLISHER_OK;
}
