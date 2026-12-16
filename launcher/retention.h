#ifndef PUBLISHER_LAUNCHER_RETENTION_H
#define PUBLISHER_LAUNCHER_RETENTION_H

#include "state.h"

publisher_status pl_retained_release(pl_fs *fs, const char *key,
	publisher_release **release, publisher_error *error,
	const pl_channel_cache *selection = NULL,
	const char *source_digest = NULL, const char *snapshot_digest = NULL);
publisher_status pl_remember_release(pl_fs *fs, const char *key,
	const publisher_release *release, publisher_error *error,
	const pl_channel_cache *selection = NULL, const char *source = NULL,
	const publisher_buffer *bytes = NULL);
publisher_status pl_retained_list(pl_fs *fs, const char *scope,
	pl_index *out, publisher_error *error);
publisher_status pl_other_retained_channel(pl_fs *fs, const char *key,
	bool *other, publisher_error *error);
publisher_status pl_exchange_versions(pl_fs *fs, const pl_inventory *old,
	pl_inventory *next, bool save, publisher_error *error,
	bool allow_misses = false);
publisher_status pl_retain_departing(pl_fs *cache, pl_fs *install,
	const pl_inventory *old, const pl_inventory *next,
	const pl_options *options, publisher_error *error);
publisher_status pl_restore_loose(pl_fs *cache, pl_fs *stage, const char *path,
	const publisher_file_info *info, const pl_options *options,
	publisher_error *error);
publisher_status pl_release_active_loose(pl_fs *cache,
	const pl_inventory *installed, publisher_error *error);
#endif
