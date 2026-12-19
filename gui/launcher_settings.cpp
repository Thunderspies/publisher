#include "launcher_settings.h"
#include "launcher.h"
#include "arguments.h"
#include "../src/internal.h"
#include <SDL3/SDL.h>

static const size_t settings_limit = 1024 * 1024;

static const char *text(const char *value)
{
	return value ? value : "";
}

static bool setting_text(const char *value)
{
	size_t length = strlen(value);
	return length < LAUNCHER_SETTING_CAPACITY &&
		px_utf8_prefix(value, length) == length;
}

static publisher_status allocation_failed(publisher_error *error)
{
	return px_fail(error, PUBLISHER_MEMORY, "Cannot allocate settings.");
}

static publisher_status native_setting(const char *input, char **out,
	publisher_error *error)
{
	publisher_status status = px_absolute(input, out, error);
	if (status == PUBLISHER_OK && !setting_text(*out)) {
		free(*out);
		*out = nullptr;
		return px_fail(error, PUBLISHER_INVALID,
			"The absolute path is too long or invalid.");
	}
	return status;
}

static publisher_status install_setting(const char *input, char **out,
	publisher_error *error)
{
	publisher_status status = native_setting(input, out, error);
	if (status != PUBLISHER_OK)
		return status;
	char *path = *out;
	size_t length = strlen(path);
	while (length > 1 && path[length - 1] == '/' &&
		!(length == 3 && path[1] == ':'))
		path[--length] = 0;
	bool root = path[length - 1] == '/';
#ifdef _WIN32
	root = root || !strncmp(path, "//", 2);
#endif
	if (root) {
		free(*out);
		*out = nullptr;
		return px_fail(error, PUBLISHER_INVALID,
			"Choose a named directory on a local drive.");
	}
	return PUBLISHER_OK;
}

void launcher_settings_clear(launcher_settings *settings)
{
	if (!settings)
		return;
	for (size_t i = 0; i < settings->index_count; ++i)
		free(settings->indexes[i]);
	free(settings->indexes);
	auto &set = settings->overlays;
	for (size_t i = 0; i < set.index_count; ++i)
		free(set.indexes[i]);
	free(set.indexes);
	free(set.items);
	free(settings->install_path);
	free(settings->arguments);
	free(settings->wine_runner);
	*settings = {};
}

static publisher_status append_overlay(pl_overlay_set *set, size_t number,
	const char *alias, const char *digest, publisher_error *error)
{
	if (!number || number > set->index_count || !px_identifier(alias) ||
	    !px_digest_valid(digest, 64))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid overlay channel.");
	for (size_t i = 0; i < set->count; ++i)
		if (set->items[i].index == number &&
		    !strcmp(set->items[i].alias, alias))
			return px_fail(error, PUBLISHER_INVALID,
				"Overlay already selected.");
	if (set->count == SIZE_MAX / sizeof(pl_overlay))
		return px_fail(error, PUBLISHER_CAPACITY, "Too many overlays.");
	auto *items = (pl_overlay *)realloc(set->items,
		(set->count + 1) * sizeof(pl_overlay));
	if (!items)
		return allocation_failed(error);
	set->items = items;
	auto &item = items[set->count++];
	item = {};
	item.index = number;
	item.kind = PL_SOURCE_CHANNEL;
	strcpy(item.alias, alias);
	strcpy(item.source_digest, digest);
	return PUBLISHER_OK;
}

publisher_status launcher_add_overlay(pl_overlay_set *set, size_t row,
	const pl_index_entry *entry, publisher_error *error)
{
	char digest[65];
	auto status = pl_play_source_digest(entry->location, digest, error);
	return status == PUBLISHER_OK ?
		append_overlay(set, row + 1, entry->name, digest, error) :
		status;
}

void launcher_remove_overlay(pl_overlay_set *set, size_t row)
{
	if (row >= set->count)
		return;
	--set->count;
	memmove(set->items + row, set->items + row + 1,
		(set->count - row) * sizeof(pl_overlay));
}

void launcher_swap_overlays(pl_overlay_set *set, size_t a, size_t b)
{
	if (a >= set->count || b >= set->count)
		return;
	auto temp = set->items[a];
	set->items[a] = set->items[b];
	set->items[b] = temp;
}

void launcher_swap_subscriptions(pl_overlay_set *set, size_t a, size_t b)
{
	if (a >= set->index_count || b >= set->index_count)
		return;
	auto *temp = set->indexes[a];
	set->indexes[a] = set->indexes[b];
	set->indexes[b] = temp;
	for (size_t i = 0; i < set->count; ++i) {
		auto &number = set->items[i].index;
		if (number == a + 1)
			number = b + 1;
		else if (number == b + 1)
			number = a + 1;
	}
}

void launcher_unsubscribe(pl_overlay_set *set, size_t row)
{
	if (row >= set->index_count)
		return;
	free(set->indexes[row]);
	--set->index_count;
	memmove(set->indexes + row, set->indexes + row + 1,
		(set->index_count - row) * sizeof(*set->indexes));
	size_t used = 0;
	for (size_t i = 0; i < set->count; ++i) {
		auto item = set->items[i];
		if (item.index == row + 1)
			continue;
		if (item.index > row + 1)
			--item.index;
		set->items[used++] = item;
	}
	set->count = used;
}

publisher_status launcher_settings_load(const char *path,
	launcher_settings *out, publisher_error *error)
{
	px_clear(error);
	if (!out || !path || !*path)
		return px_fail(error, PUBLISHER_INVALID,
			"A preferences path and output are required.");
	launcher_settings_clear(out);
	publisher_buffer *bytes = nullptr;
	publisher_status status = px_read_file(path, settings_limit,
		nullptr, nullptr, &bytes, error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_read_err read_error = {};
	yyjson_doc *document = yyjson_read_opts(
		(char *)publisher_buffer_data(bytes),
		publisher_buffer_size(bytes), 0, nullptr, &read_error);
	yyjson_val *root = yyjson_doc_get_root(document);
	yyjson_val *schema = yyjson_obj_get(root, "schema");
	yyjson_val *indexes = yyjson_obj_get(root, "indexes");
	yyjson_val *subscriptions = yyjson_obj_get(root, "overlay_indexes");
	yyjson_val *overlays = yyjson_obj_get(root, "overlays");
	bool extended = yyjson_get_uint(schema) == 2;
	yyjson_val *install = yyjson_obj_get(root, "install_path");
	yyjson_val *arguments = yyjson_obj_get(root, "arguments");
	yyjson_val *wine = yyjson_obj_get(root, "wine_runner");
	auto plain_text = [](yyjson_val *value) {
		const char *string = yyjson_get_str(value);
		return string && strlen(string) == yyjson_get_len(value) &&
			setting_text(string);
	};
	if (!document && read_error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION)
		status = allocation_failed(error);
	else if (yyjson_is_uint(schema) && yyjson_get_uint(schema) != 1 &&
		 !extended)
		status = px_fail(error, PUBLISHER_UNSUPPORTED,
			"Unsupported launcher preferences schema.");
	else if (!yyjson_is_uint(schema) ||
		yyjson_obj_size(root) != (extended ? 7u : 5u) ||
		(extended && (!yyjson_is_arr(subscriptions) ||
		 !yyjson_is_arr(overlays))) ||
		!yyjson_is_arr(indexes) || !plain_text(install) ||
		!plain_text(arguments) || !plain_text(wine))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid launcher preferences.");
	if (status == PUBLISHER_OK)
		status = launcher_settings_set_options(out,
			yyjson_get_str(install), yyjson_get_str(arguments),
			yyjson_get_str(wine), error);
	size_t position, count;
	yyjson_val *location;
	yyjson_arr_foreach(indexes, position, count, location) {
		if (status != PUBLISHER_OK)
			break;
		if (!plain_text(location))
			status = PUBLISHER_INVALID;
		else
			status = launcher_settings_add(out,
				yyjson_get_str(location), error);
	}
	yyjson_arr_foreach(subscriptions, position, count, location) {
		if (status != PUBLISHER_OK)
			break;
		status = plain_text(location) ?
			launcher_subscribe(&out->overlays,
				yyjson_get_str(location), error) :
			PUBLISHER_INVALID;
	}
	yyjson_val *item;
	yyjson_arr_foreach(overlays, position, count, item) {
		if (status != PUBLISHER_OK)
			break;
		auto *number = yyjson_obj_get(item, "index");
		auto *alias = yyjson_obj_get(item, "channel");
		auto *digest = yyjson_obj_get(item, "source_digest");
		if (yyjson_obj_size(item) != 3 || !yyjson_is_uint(number) ||
		    yyjson_get_uint(number) > out->overlays.index_count ||
		    !plain_text(alias) || !plain_text(digest))
			status = PUBLISHER_INVALID;
		else
			status = append_overlay(&out->overlays,
				(size_t)yyjson_get_uint(number),
				yyjson_get_str(alias), yyjson_get_str(digest),
				error);
	}
	if (status == PUBLISHER_INVALID)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid launcher preferences.");
	if (status != PUBLISHER_OK)
		launcher_settings_clear(out);
	yyjson_doc_free(document);
	publisher_buffer_free(&bytes);
	return status;
}

publisher_status launcher_settings_default_index(launcher_settings *settings,
	const char *index, publisher_error *error)
{
	if (!settings->index_count && index && *index)
		return launcher_settings_add(settings, index, error);
	return PUBLISHER_OK;
}

publisher_status launcher_settings_load_or_default(const char *path,
	const char *index, launcher_settings *out, publisher_error *error)
{
	auto status = launcher_settings_load(path, out, error);
	if (status != PUBLISHER_OK &&
	    (status != PUBLISHER_NOT_FOUND || !index || !*index))
		return status;
	return launcher_settings_default_index(out, index, error);
}

publisher_status launcher_settings_save(const char *path,
	const launcher_settings *settings, publisher_error *error)
{
	px_clear(error);
	if (!path || !*path || !settings)
		return px_fail(error, PUBLISHER_INVALID,
			"A launcher preferences path is required.");
	yyjson_mut_doc *document = yyjson_mut_doc_new(nullptr);
	yyjson_mut_val *root = document ? yyjson_mut_obj(document) : nullptr;
	yyjson_mut_val *indexes = root ? yyjson_mut_arr(document) : nullptr;
	bool encoded = indexes && yyjson_mut_obj_add_uint(document, root,
		"schema", 2) && yyjson_mut_obj_add_val(document, root,
		"indexes", indexes) && yyjson_mut_obj_add_strcpy(document, root,
		"install_path", text(settings->install_path)) &&
		yyjson_mut_obj_add_strcpy(document, root, "arguments",
			text(settings->arguments)) &&
		yyjson_mut_obj_add_strcpy(document, root, "wine_runner",
			text(settings->wine_runner));
	for (size_t i = 0; encoded && i < settings->index_count; i++)
		encoded = yyjson_mut_arr_add_strcpy(document, indexes,
			settings->indexes[i]);
	const auto &set = settings->overlays;
	auto *locations = encoded ? yyjson_mut_obj_add_arr(document, root,
		"overlay_indexes") : nullptr;
	auto *order = encoded ? yyjson_mut_obj_add_arr(document, root,
		"overlays") : nullptr;
	encoded = locations && order;
	for (size_t i = 0; encoded && i < set.index_count; ++i)
		encoded = yyjson_mut_arr_add_str(document, locations,
			set.indexes[i]);
	for (size_t i = 0; encoded && i < set.count; ++i) {
		const auto &item = set.items[i];
		auto *row = yyjson_mut_arr_add_obj(document, order);
		encoded = row && yyjson_mut_obj_add_uint(document, row,
			"index", item.index) &&
			yyjson_mut_obj_add_str(document, row, "channel",
				item.alias) &&
			yyjson_mut_obj_add_str(document, row, "source_digest",
				item.source_digest);
	}
	if (root)
		yyjson_mut_doc_set_root(document, root);
	size_t size = 0;
	char *json = encoded ? yyjson_mut_write(document, 0, &size) : nullptr;
	publisher_status status;
	if (!json)
		status = allocation_failed(error);
	else if (size > settings_limit)
		status = px_fail(error, PUBLISHER_CAPACITY,
			"Launcher preferences exceed their size limit.");
	else
		status = px_write(path, json, size, 1, nullptr, nullptr, error);
	free(json);
	yyjson_mut_doc_free(document);
	return status;
}

bool launcher_about_due(const char *path, const char *version)
{
	publisher_buffer *bytes = nullptr;
	if (!path || px_read_file(path, 128, nullptr, nullptr, &bytes,
	    nullptr) != PUBLISHER_OK)
		return true;
	size_t length = strlen(version);
	bool due = publisher_buffer_size(bytes) != length ||
		memcmp(publisher_buffer_data(bytes), version, length);
	publisher_buffer_free(&bytes);
	return due;
}

publisher_status launcher_about_seen(const char *path, const char *version,
	publisher_error *error)
{
	return px_write(path, version, strlen(version), 1, nullptr, nullptr,
		error);
}

publisher_status launcher_preferences_path(const char *name, char **out,
	publisher_error *error)
{
	px_clear(error);
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"A preferences path output is required.");
	*out = nullptr;
	char *directory = SDL_GetPrefPath(nullptr, "Publisher");
	if (!directory)
		return px_fail(error, PUBLISHER_IO,
			"Cannot find the launcher preferences directory.");
	*out = px_join(directory, name);
	SDL_free(directory);
	return *out ? PUBLISHER_OK : allocation_failed(error);
}

publisher_status launcher_settings_copy(const launcher_settings *settings,
	launcher_settings *out, publisher_error *error)
{
	px_clear(error);
	if (!settings || !out)
		return px_fail(error, PUBLISHER_INVALID,
			"Settings are required.");
	if (settings == out)
		return PUBLISHER_OK;
	launcher_settings copy = {};
	copy.install_path = px_strdup(text(settings->install_path));
	copy.arguments = px_strdup(text(settings->arguments));
	copy.wine_runner = px_strdup(text(settings->wine_runner));
	if (settings->index_count)
		copy.indexes = (char **)calloc(settings->index_count,
			sizeof(*copy.indexes));
	bool copied = copy.install_path && copy.arguments && copy.wine_runner &&
		(!settings->index_count || copy.indexes);
	while (copied && copy.index_count < settings->index_count) {
		size_t i = copy.index_count;
		copy.indexes[i] = px_strdup(settings->indexes[i]);
		copied = copy.indexes[i] != nullptr;
		copy.index_count += copied;
	}
	const auto &set = settings->overlays;
	for (size_t i = 0; copied && i < set.index_count; ++i) {
		auto status = launcher_subscribe(&copy.overlays, set.indexes[i],
			error);
		if (status != PUBLISHER_OK) {
			launcher_settings_clear(&copy);
			return status;
		}
	}
	if (copied && set.count) {
		size_t bytes = set.count * sizeof(pl_overlay);
		copy.overlays.items = (pl_overlay *)malloc(bytes);
		copied = copy.overlays.items != nullptr;
		if (copied) {
			memcpy(copy.overlays.items, set.items, bytes);
			copy.overlays.count = set.count;
		}
	}
	if (!copied) {
		launcher_settings_clear(&copy);
		return allocation_failed(error);
	}
	launcher_settings_clear(out);
	*out = copy;
	return PUBLISHER_OK;
}

static publisher_status add_index(char ***locations, size_t *count,
	const char *location, bool unique, publisher_error *error)
{
	px_clear(error);
	if (!location || !*location || !setting_text(location) ||
		strpbrk(location, "\r\n\t"))
		return px_fail(error, PUBLISHER_INVALID,
			"Enter an HTTP(S) index URL or a local index path.");
	const char *host = nullptr;
	if (!SDL_strncasecmp(location, "https://", 8))
		host = location + 8;
	else if (!SDL_strncasecmp(location, "http://", 7))
		host = location + 7;
	if ((host && (!*host || strchr("/?#", *host) ||
		strpbrk(host, " \\"))) || (!host && strstr(location, "://")))
		return px_fail(error, PUBLISHER_INVALID,
			"Enter an HTTP(S) index URL or a local index path.");
	if (*count == SIZE_MAX / sizeof(char *))
		return px_fail(error, PUBLISHER_CAPACITY,
			"Too many launcher index locations.");
	char *stored = nullptr;
	publisher_status status = PUBLISHER_OK;
	if (host) {
		stored = px_strdup(location);
		if (!stored)
			status = allocation_failed(error);
	} else {
		status = native_setting(location, &stored, error);
	}
	if (status != PUBLISHER_OK)
		return status;
	for (size_t i = 0; unique && i < *count; ++i) {
		if (!strcmp((*locations)[i], stored)) {
			free(stored);
			return px_fail(error, PUBLISHER_INVALID,
				"Already subscribed to this overlay index.");
		}
	}
	auto *entries = (char **)realloc(*locations,
		(*count + 1) * sizeof(char *));
	if (!entries) {
		free(stored);
		return allocation_failed(error);
	}
	*locations = entries;
	entries[(*count)++] = stored;
	return PUBLISHER_OK;
}

publisher_status launcher_settings_add(launcher_settings *settings,
	const char *location, publisher_error *error)
{
	if (!settings)
		return px_fail(error, PUBLISHER_INVALID, "Missing settings.");
	return add_index(&settings->indexes, &settings->index_count, location,
		false, error);
}

static const char *overlay_title(const launcher_overlay_index &index, size_t i)
{
	return launcher_channel_title(&index.catalog, i, index.names ?
		index.names[i].fetched : nullptr);
}

static const char *selected_title(const launcher_overlay_index *indexes,
	size_t row, const char *alias)
{
	if (!indexes)
		return alias;
	const auto &index = indexes[row].catalog.index;
	size_t low = 0, high = index.channel_count;
	while (low < high) {
		size_t mid = low + (high - low) / 2;
		int order = strcmp(index.channels[mid].name, alias);
		if (!order)
			return overlay_title(indexes[row], mid);
		if (order < 0)
			low = mid + 1;
		else
			high = mid;
	}
	return alias;
}

static bool matching_title(const pl_overlay_set &set,
	const launcher_overlay_index *indexes, size_t row, const char *title,
	const char *exclude)
{
	if (indexes) {
		const auto &index = indexes[row].catalog.index;
		for (size_t i = 0; i < index.channel_count; ++i) {
			if (exclude && !strcmp(index.channels[i].name, exclude))
				continue;
			if (!strcmp(overlay_title(indexes[row], i), title))
				return true;
		}
	}
	/* Include saved channels missing from the current catalog. */
	for (size_t i = 0; i < set.count; ++i) {
		const auto &item = set.items[i];
		if (item.index != row + 1 ||
		    (exclude && !strcmp(item.alias, exclude)))
			continue;
		if (!strcmp(selected_title(indexes, row, item.alias), title))
			return true;
	}
	return false;
}

static const char *overlay_source(const char *location, char safe[193])
{
	px_diagnostic_location(location, safe);
	const char *scheme = strstr(safe, "://");
	return scheme ? scheme + 3 : safe;
}

size_t launcher_overlay_label(const pl_overlay_set &set,
	const launcher_overlay_index *indexes, size_t row, const char *alias,
	char label[OVERLAY_LABEL_SIZE])
{
	const char *title = selected_title(indexes, row, alias);
	size_t used = px_utf8_prefix(title, 512);
	memcpy(label, title, used);
	label[used] = 0;
	if (title[used]) {
		memcpy(label + used, "...", 4);
		used += 3;
	}
	if (matching_title(set, indexes, row, title, alias))
		snprintf(label + used, OVERLAY_LABEL_SIZE - used, " [%s]",
			alias);
	size_t offset = strlen(label);
	char *suffix = label + offset;
	size_t capacity = OVERLAY_LABEL_SIZE - offset;
	char safe[193];
	const char *source = overlay_source(set.indexes[row], safe);
	bool local = source == safe;
	size_t length = strlen(source), shared = 0;
	bool duplicate = false;
	for (size_t i = 0; i < set.index_count; ++i) {
		if (i == row || !matching_title(set, indexes, i, title, nullptr))
			continue;
		duplicate = true;
		char other[193];
		const char *peer = overlay_source(set.indexes[i], other);
		/* A local filename only competes with the remote host. */
		if (local && peer != other)
			other[peer - other + strcspn(peer, "/")] = 0;
		if (!strcmp(source, peer)) {
			snprintf(suffix, capacity, " (%s #%zu)", source, row + 1);
			return used;
		}
		size_t n = strlen(peer), same = 0;
		while (same < length && same < n) {
			size_t a = local ? length - same - 1 : same;
			size_t b = local ? n - same - 1 : same;
			if (source[a] != peer[b])
				break;
			++same;
		}
		if (same == n && same < length)
			++same;
		if (same > shared)
			shared = same;
	}
	if (!duplicate)
		return used;
	/* Extend through the first differing component, starting at the
	 * host for URLs and at the filename for local paths.
	 */
	if (local) {
		size_t start = length - shared;
		while (start && !strchr("/\\", source[start - 1]))
			--start;
		source += start;
		length -= start;
	} else {
		length = shared + strcspn(source + shared, "/");
	}
	snprintf(suffix, capacity, " (%.*s)", (int)length, source);
	return used;
}

publisher_status launcher_subscribe(pl_overlay_set *set, const char *location,
	publisher_error *error)
{
	return add_index(&set->indexes, &set->index_count, location, true,
		error);
}

void launcher_settings_remove(launcher_settings *settings, size_t index)
{
	if (!settings || index >= settings->index_count)
		return;
	free(settings->indexes[index]);
	settings->index_count--;
	memmove(settings->indexes + index, settings->indexes + index + 1,
		(settings->index_count - index) * sizeof(*settings->indexes));
}

publisher_status launcher_settings_set_options(launcher_settings *settings,
	const char *install, const char *arguments, const char *wine_runner,
	publisher_error *error)
{
	px_clear(error);
	install = text(install);
	arguments = text(arguments);
	wine_runner = text(wine_runner);
	if (!settings || !setting_text(install) || !setting_text(arguments) ||
		!setting_text(wine_runner) || strpbrk(install, "\r\n\t") ||
		strpbrk(wine_runner, "\r\n\t") || strstr(install, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"Use valid paths and UTF-8 launcher options.");
	char **parsed = nullptr;
	size_t count = 0;
	size_t offset = 0;
	publisher_status status = gui_arguments_parse(arguments, &parsed,
		&count, &offset, error);
	gui_arguments_free(&parsed, &count);
	launcher_settings fields = {};
	if (status == PUBLISHER_OK && *install)
		status = install_setting(install, &fields.install_path, error);
#ifdef __linux__
	if (status == PUBLISHER_OK && strchr(wine_runner, '/'))
		status = native_setting(wine_runner, &fields.wine_runner,
			error);
#endif
	if (status == PUBLISHER_OK) {
		if (!fields.install_path)
			fields.install_path = px_strdup(install);
		if (!fields.wine_runner)
			fields.wine_runner = px_strdup(wine_runner);
		fields.arguments = px_strdup(arguments);
		if (!fields.install_path || !fields.wine_runner ||
			!fields.arguments)
			status = allocation_failed(error);
	}
	if (status != PUBLISHER_OK) {
		launcher_settings_clear(&fields);
		return status;
	}
	free(settings->install_path);
	free(settings->wine_runner);
	free(settings->arguments);
	settings->install_path = fields.install_path;
	settings->wine_runner = fields.wine_runner;
	settings->arguments = fields.arguments;
	return PUBLISHER_OK;
}
