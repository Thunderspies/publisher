#ifndef PUBLISHER_AUTHORING_STORE_HPP
#define PUBLISHER_AUTHORING_STORE_HPP

#include "packed_read.hpp"

/* Cache both catalogs per connection for bulk selection and verification.
 * Only authoring sees the private root. Retirement in the permanent catalog
 * takes precedence over a local copy retained after promotion. */
struct px_authoring_store {
	pack_repository published;
	pack_repository temporary;
	char *local;
	bool checked;
};

void px_store_clear(px_authoring_store *store);
publisher_status px_store_read(px_authoring_store *store, const char *root,
	const char *name, const char *version, publisher_progress_fn progress,
	void *state, publisher_version **out, publisher_error *error,
	bool *temporary = NULL);

#endif
