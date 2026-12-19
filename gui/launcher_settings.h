#ifndef PUBLISHER_LAUNCHER_SETTINGS_H
#define PUBLISHER_LAUNCHER_SETTINGS_H

#include "../launcher/catalog.h"

enum { LAUNCHER_SETTING_CAPACITY = 65536 };

struct launcher_settings {
	char **indexes;
	size_t index_count;
	char *install_path;
	char *arguments;
	char *wine_runner;
	pl_overlay_set overlays;
};

/* Zero initialization represents default preferences. The record owns all
	* strings and its ordered index array. Load replaces the output.
	*/
void launcher_settings_clear(launcher_settings *settings);
publisher_status launcher_settings_load(const char *path,
	launcher_settings *out, publisher_error *error);
publisher_status launcher_settings_load_or_default(const char *path,
	const char *index, launcher_settings *out, publisher_error *error);
publisher_status launcher_settings_default_index(launcher_settings *settings,
	const char *index, publisher_error *error);
publisher_status launcher_settings_save(const char *path,
	const launcher_settings *settings, publisher_error *error);
bool launcher_about_due(const char *path, const char *version);
publisher_status launcher_about_seen(const char *path, const char *version,
	publisher_error *error);
publisher_status launcher_preferences_path(const char *name, char **out,
	publisher_error *error);

/* Copy or edit atomically in memory. Relative local paths become absolute
	* when added. Index entries retain their order and exact HTTP(S) URLs.
	*/
publisher_status launcher_settings_copy(const launcher_settings *settings,
	launcher_settings *out, publisher_error *error);
publisher_status launcher_settings_add(launcher_settings *settings,
	const char *location, publisher_error *error);
void launcher_settings_remove(launcher_settings *settings, size_t index);
publisher_status launcher_subscribe(pl_overlay_set *set, const char *location,
	publisher_error *error);
void launcher_unsubscribe(pl_overlay_set *set, size_t row);
void launcher_swap_subscriptions(pl_overlay_set *set, size_t a, size_t b);
publisher_status launcher_add_overlay(pl_overlay_set *set, size_t row,
	const pl_index_entry *entry, publisher_error *error);
void launcher_remove_overlay(pl_overlay_set *set, size_t row);
void launcher_swap_overlays(pl_overlay_set *set, size_t a, size_t b);
publisher_status launcher_settings_set_options(launcher_settings *settings,
	const char *install, const char *arguments, const char *wine_runner,
	publisher_error *error);

struct launcher_overlay_name {
	publisher_buffer *fetched;
	uint64_t due;
};

struct launcher_overlay_index {
	pl_catalog catalog;
	launcher_overlay_name *names;
};

/* Leave room for a UTF-8 title, an alias and a redacted index source. */
enum { OVERLAY_LABEL_SIZE = 832 };
/* Returns the title length in bytes before any distinguishing suffix. */
size_t launcher_overlay_label(const pl_overlay_set &set,
	const launcher_overlay_index *indexes, size_t row, const char *alias,
	char label[OVERLAY_LABEL_SIZE]);

#endif
