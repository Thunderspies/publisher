#ifndef PUBLISHER_LAUNCHER_CATALOG_H
#define PUBLISHER_LAUNCHER_CATALOG_H

#include "internal.h"

struct pl_channel_card {
	publisher_channel_display *display;
	publisher_error error;
};

struct pl_catalog {
	pl_index index;
	pl_channel_card *channels;
};

/* Initialize out before use, and free it before reusing it. Indexes are
	* resolved together. A count of zero yields an empty catalog. Channel
	* errors keep aliases available. Cards follow index.channels order.
	* No snapshots or display URLs are fetched.
	*/
publisher_status pl_catalog_read(const char *const *locations, size_t count,
	publisher_progress_fn progress, void *state, pl_catalog *out,
	publisher_error *error, bool *unavailable = NULL,
	pl_work_progress_fn work_progress = NULL);
/* Populate cards for an already resolved index. */
publisher_status pl_catalog_read_cards(pl_catalog *out,
	publisher_progress_fn progress, void *state, publisher_error *error,
	pl_work_progress_fn work_progress = NULL);
void pl_catalog_free(pl_catalog *catalog);

/* Fetch presentation data through HTTP(S). Outputs belong to the caller.
	* Names are trimmed UTF-8 and NUL terminated. PNG icons have bounded
	* dimensions and still require validation by the image decoder. */
publisher_status pl_read_display_name(const char *url,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	publisher_error *error);
publisher_status pl_read_display_icon(const char *url,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	publisher_error *error);

#endif
