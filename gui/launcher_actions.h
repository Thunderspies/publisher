#ifndef PUBLISHER_LAUNCHER_ACTIONS_H
#define PUBLISHER_LAUNCHER_ACTIONS_H

#include "launcher_settings.h"
#include "../launcher/internal.h"

struct pl_play_record;
struct pl_catalog;

struct launcher_legacy_migration {
	const char *preferences;
	const char *source;
	bool in_place = false;
};

bool launcher_same_install(const char *source, const char *install);
/* Returns an owned source path, with prompt set when consent is needed. */
publisher_status launcher_check_legacy_migration(const char *path, bool manual,
	char **source, bool *prompt, publisher_error *error,
	const char *install, bool *in_place);
/* An empty source marks the migration handled. NULL clears the decision. */
publisher_status launcher_save_legacy_migration(const char *path,
	const char *source, publisher_error *error, bool in_place = false);

publisher_status launcher_read_catalog(const launcher_settings *settings,
	publisher_progress_fn progress, void *state, pl_catalog *out,
	bool *cached, publisher_error *error,
	pl_work_progress_fn work_progress = nullptr);

/* Online rows carry the source location. Cached rows carry its digest. */
publisher_status launcher_update_channel(const launcher_settings *settings,
	const char *alias, const char *observed_source,
	const char *display_name, publisher_progress_fn progress, void *state,
	publisher_error *error, bool cached = false,
	bool *used_cache = nullptr, bool repair = false,
	pl_work_progress_fn work_progress = nullptr,
	pl_play_record *play = nullptr,
	const launcher_legacy_migration *migration = nullptr);

/* Verify and start the installed release using local state and literal args.
	* Inputs are borrowed for the call.
	*/
publisher_status launcher_play_installed(const launcher_settings *settings,
	const pl_play_record *expected, publisher_progress_fn progress,
	void *state, publisher_error *error);

#endif
