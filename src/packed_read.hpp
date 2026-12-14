#ifndef PUBLISHER_PACKED_READ_HPP
#define PUBLISHER_PACKED_READ_HPP

#include "low_level.hpp"
#include "pack_format.h"

/* Catalog records borrow strings from their owning repository. */
struct pack_file {
	const char *id;
	uint64_t size;
};

struct pack_version {
	const char *id;
	const char *metadata;
	size_t size;
};

struct pack_object {
	const char *digest;
	const pack_file *pack;
	size_t provider;
	uint64_t offset;
	uint64_t size;
};

struct pack_repository {
	/* Compact catalog strings to routing keys before acquisition. */
	publisher_buffer *catalog;
	pack_file *files;
	size_t file_count;
	pack_version *versions;
	size_t version_count;
	pack_object *objects;
	size_t object_count;
	const char **retired;
	size_t retired_count;
	bool loaded;
};

/* An initially zeroed repository pins a provider's catalog for one operation.
	* With a successful load, a NULL catalog indicates a loose provider. */
publisher_status px_packed_load(pack_repository *repo, size_t provider,
	const char *root, publisher_progress_fn progress, void *state,
	publisher_error *error);
void px_packed_clear(pack_repository *repo);
/* Discard descriptor lookup data after resolving all selected versions. */
void px_packed_drop_versions(pack_repository *repo);
pack_object *px_packed_find_object(pack_repository *repo, const char *digest);
bool px_packed_is_retired(const pack_repository *repo, const char *version);
publisher_status px_packed_find_version(pack_repository *repo,
	const char *version, publisher_version **out, size_t *size,
	publisher_error *error);
publisher_status px_packed_fetch_range(const char *root, const pack_file *pack,
	FILE *output, uint64_t offset, uint64_t size,
	publisher_progress_fn progress, void *state, publisher_error *error);
publisher_status px_packed_fetch_range_into(const char *root,
	const pack_file *pack, unsigned char *output, uint64_t offset,
	size_t size, publisher_progress_fn progress, void *state,
	publisher_error *error);
publisher_status px_read_version_cached(const char *const *repositories,
	size_t count, const char *name, const char *version,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error, pack_repository *packs);
publisher_status px_verify_version_cached(const char *const *repositories,
	size_t count, const publisher_version *version,
	publisher_progress_fn progress, void *state, publisher_error *error,
	pack_repository *packs);

#endif
