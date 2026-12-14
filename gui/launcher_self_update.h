#ifndef PUBLISHER_LAUNCHER_SELF_UPDATE_H
#define PUBLISHER_LAUNCHER_SELF_UPDATE_H

#include <publisher/publisher.h>
#include <stdio.h>

struct launcher_self_update {
	char version[64];
	char sha256[65];
	uint64_t asset_id;
	uint64_t size;
};

/* An empty version on success means there is no newer published release. */
publisher_status launcher_self_update_check(const char *current_version,
	publisher_progress_fn progress, void *state, launcher_self_update *out,
	publisher_error *error);

/* The output is an empty binary read/write stream owned by the caller. */
publisher_status launcher_self_update_download(
	const launcher_self_update *update, FILE *output,
	publisher_progress_fn progress, void *state,
	publisher_error *error);

#endif
