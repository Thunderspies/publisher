#ifndef PUBLISHER_LAUNCHER_OVERLAY_H
#define PUBLISHER_LAUNCHER_OVERLAY_H

#include "internal.h"

struct pl_overlay_selection {
	const pl_index_entry *entry;
	size_t index;
};

struct pl_overlay_context {
	pl_index *indexes;
	size_t count;
	pl_overlay_selection *selected;
	const char **roots;
};

publisher_status pl_read_overlay_index(const char *location,
	publisher_progress_fn progress, void *state, pl_index *out,
	publisher_error *error);

/* Resolve subscriptions and lend the combined roots to options. */
publisher_status pl_overlay_resolve(pl_overlay_context *context,
	pl_options *options, publisher_error *error);
void pl_overlay_clear(pl_overlay_context *context);
publisher_status pl_overlay_target(const pl_overlay_context *context,
	const pl_options *options, publisher_release **out,
	publisher_error *error);

#endif
