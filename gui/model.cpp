#include "model.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static publisher_status inspector_error(publisher_error *error,
	publisher_status status, const char *message)
{
	if (error) {
		memset(error, 0, sizeof(*error));
		error->status = status;
		snprintf(error->message, sizeof(error->message), "%s", message);
	}
	return status;
}

static char *copy_text(const char *value);

static int release_target_matches(const gui_release_inspector *state,
	const char *workspace, const char *name)
{
	return state && state->workspace && state->name && workspace && name &&
		!strcmp(state->workspace, workspace) &&
		!strcmp(state->name, name);
}

void gui_release_inspector_lines_clear(gui_release_inspector *state)
{
	if (!state)
		return;
	for (size_t i = 0; i < state->count; ++i)
		free(state->lines[i].text);
	free(state->lines);
	state->lines = nullptr;
	state->count = 0;
	state->capacity = 0;
	state->lines_width = 0;
	state->lines_font = nullptr;
	state->lines_page = 0;
	state->lines_generation = 0;
}

static void release_manifest_clear(gui_release_inspector *state)
{
	gui_release_inspector_lines_clear(state);
	publisher_release_free(&state->manifest);
	state->loaded_generation = 0;
}

publisher_status gui_release_inspector_select(gui_release_inspector *state,
	const char *workspace, const char *name, int reload,
	publisher_error *error)
{
	if (error)
		memset(error, 0, sizeof(*error));
	if (!state || !workspace || !*workspace || !name || !*name ||
		(reload != 0 && reload != 1))
		return inspector_error(error, PUBLISHER_INVALID,
			"A workspace and release name are required");
	int same = release_target_matches(state, workspace, name);
	if (same && !reload)
		return PUBLISHER_OK;
	if (state->generation == UINT64_MAX)
		return inspector_error(error, PUBLISHER_CONFLICT,
			"Release inspector generation is exhausted");
	if (!same) {
		char *workspace_copy = copy_text(workspace);
		char *name_copy = copy_text(name);
		if (!workspace_copy || !name_copy) {
			free(workspace_copy);
			free(name_copy);
			return inspector_error(error, PUBLISHER_MEMORY,
				"Cannot select this release");
		}
		int changed_workspace = !state->workspace ||
			strcmp(state->workspace, workspace);
		release_manifest_clear(state);
		free(state->workspace);
		free(state->name);
		state->workspace = workspace_copy;
		state->name = name_copy;
		if (changed_workspace)
			state->page = 0;
	}
	state->generation++;
	state->pending = 1;
	state->cancelled = 0;
	state->error = {};
	return PUBLISHER_OK;
}

uint64_t gui_release_inspector_started(gui_release_inspector *state)
{
	if (!state || !state->pending || state->loading || !state->workspace ||
		!state->name)
		return 0;
	state->pending = 0;
	state->loading = 1;
	state->inflight_generation = state->generation;
	return state->inflight_generation;
}

int gui_release_inspector_complete(gui_release_inspector *state,
	const char *workspace, const char *name, uint64_t generation,
	publisher_status status, const publisher_error *error,
	publisher_release **transfer)
{
	if (!state || !generation || !state->loading ||
		generation != state->inflight_generation)
		return 0;
	state->loading = 0;
	state->inflight_generation = 0;
	if (state->cancelled || generation != state->generation ||
		!release_target_matches(state, workspace, name))
		return 0;
	publisher_error result_error = error ? *error : publisher_error{};
	const publisher_release_info *info = transfer
		? publisher_release_info_get(*transfer) : nullptr;
	if (status == PUBLISHER_OK && (!info || !info->name ||
		strcmp(info->name, state->name))) {
		status = inspector_error(&result_error, PUBLISHER_INTEGRITY,
			"Loaded release does not match the selected release");
	}
	state->pending = 0;
	state->cancelled = status == PUBLISHER_CANCELLED;
	if (status == PUBLISHER_OK) {
		release_manifest_clear(state);
		state->manifest = *transfer;
		*transfer = nullptr;
		state->loaded_generation = generation;
		state->error = {};
	} else {
		state->error = result_error;
		state->error.status = status;
		if (!*state->error.message)
			snprintf(state->error.message,
				sizeof(state->error.message), "%s",
				status == PUBLISHER_CANCELLED
				? "Release inspection cancelled."
				: "Could not load the selected release.");
	}
	return 1;
}

void gui_release_inspector_cancel(gui_release_inspector *state)
{
	if (!state || !state->name || state->cancelled)
		return;
	if (state->generation != UINT64_MAX)
		state->generation++;
	state->pending = 0;
	state->cancelled = 1;
	inspector_error(&state->error, PUBLISHER_CANCELLED,
		"Release inspection cancelled.");
}

int gui_release_inspector_remove(gui_release_inspector *state,
	const char *workspace, const char *name)
{
	if (!release_target_matches(state, workspace, name))
		return 0;
	if (state->generation != UINT64_MAX)
		state->generation++;
	release_manifest_clear(state);
	free(state->name);
	state->name = nullptr;
	state->pending = 0;
	state->cancelled = 0;
	inspector_error(&state->error, PUBLISHER_NOT_FOUND,
		"Selected release is no longer available.");
	return 1;
}

publisher_status gui_release_inspector_line_add(gui_release_inspector *state,
	gui_release_line_kind kind, size_t index, const char *text,
	size_t length)
{
	if (!state || !text || kind < GUI_RELEASE_LINE_TEXT ||
		kind > GUI_RELEASE_LINE_ARGUMENT || length == SIZE_MAX ||
		state->count >= INT_MAX || memchr(text, 0, length))
		return PUBLISHER_INVALID;
	char *copy = (char *)malloc(length + 1);
	if (!copy)
		return PUBLISHER_MEMORY;
	memcpy(copy, text, length);
	copy[length] = 0;
	if (state->count == state->capacity) {
		size_t capacity = state->capacity ? state->capacity * 2 : 32;
		if (capacity < state->capacity ||
			capacity > SIZE_MAX / sizeof(*state->lines)) {
			free(copy);
			return PUBLISHER_MEMORY;
		}
		gui_release_line *lines = (gui_release_line *)realloc(
			state->lines, capacity * sizeof(*lines));
		if (!lines) {
			free(copy);
			return PUBLISHER_MEMORY;
		}
		state->lines = lines;
		state->capacity = capacity;
	}
	gui_release_line *line = state->lines + state->count++;
	line->text = copy;
	line->kind = kind;
	line->index = index;
	return PUBLISHER_OK;
}

void gui_release_inspector_clear(gui_release_inspector *state)
{
	if (!state)
		return;
	release_manifest_clear(state);
	free(state->workspace);
	free(state->name);
	memset(state, 0, sizeof(*state));
}

static char *copy_text(const char *value)
{
	if (!value)
		return nullptr;
	size_t size = strlen(value) + 1;
	char *copy = (char *)malloc(size);
	if (copy)
		memcpy(copy, value, size);
	return copy;
}

static size_t key_hash(const char *key)
{
	uint64_t hash = UINT64_C(14695981039346656037);
	for (; *key; ++key) {
		hash ^= (unsigned char)*key;
		hash *= UINT64_C(1099511628211);
	}
	return (size_t)hash;
}

static size_t key_slot(char *const *slots, size_t capacity, const char *key)
{
	size_t index = key_hash(key) & (capacity - 1);
	while (slots[index] && strcmp(slots[index], key))
		index = (index + 1) & (capacity - 1);
	return index;
}

static publisher_status reserve_slots(gui_keys *keys)
{
	if (keys->count < keys->slot_capacity / 2)
		return PUBLISHER_OK;
	size_t capacity = keys->slot_capacity ? keys->slot_capacity * 2 : 32;
	if (capacity <= keys->slot_capacity ||
		capacity > SIZE_MAX / sizeof(char *))
		return PUBLISHER_MEMORY;
	char **slots = (char **)calloc(capacity, sizeof(*slots));
	if (!slots)
		return PUBLISHER_MEMORY;
	for (size_t i = 0; i < keys->count; ++i) {
		size_t slot = key_slot(slots, capacity, keys->items[i]);
		slots[slot] = keys->items[i];
	}
	free(keys->slots);
	keys->slots = slots;
	keys->slot_capacity = capacity;
	return PUBLISHER_OK;
}

int gui_keys_contains(const gui_keys *keys, const char *key)
{
	return keys && key && keys->slot_capacity &&
		keys->slots[key_slot(keys->slots, keys->slot_capacity, key)];
}

publisher_status gui_keys_add(gui_keys *keys, const char *key)
{
	if (!keys || !key)
		return PUBLISHER_INVALID;
	if (gui_keys_contains(keys, key))
		return PUBLISHER_OK;
	if (reserve_slots(keys) != PUBLISHER_OK)
		return PUBLISHER_MEMORY;
	char *copy = copy_text(key);
	if (!copy)
		return PUBLISHER_MEMORY;
	if (keys->count == keys->capacity) {
		size_t capacity = keys->capacity ? keys->capacity * 2 : 16;
		if (capacity <= keys->capacity ||
			capacity > SIZE_MAX / sizeof(char *)) {
			free(copy);
			return PUBLISHER_MEMORY;
		}
		char **items = (char **)realloc(keys->items,
			capacity * sizeof(*items));
		if (!items) {
			free(copy);
			return PUBLISHER_MEMORY;
		}
		keys->items = items;
		keys->capacity = capacity;
	}
	keys->items[keys->count++] = copy;
	keys->slots[key_slot(keys->slots, keys->slot_capacity, copy)] = copy;
	return PUBLISHER_OK;
}

void gui_keys_remove(gui_keys *keys, const char *key)
{
	if (!gui_keys_contains(keys, key))
		return;
	size_t slot = key_slot(keys->slots, keys->slot_capacity, key);
	char *removed = keys->slots[slot];
	keys->slots[slot] = nullptr;
	for (size_t next = (slot + 1) & (keys->slot_capacity - 1);
		keys->slots[next];
		next = (next + 1) & (keys->slot_capacity - 1)) {
		char *value = keys->slots[next];
		keys->slots[next] = nullptr;
		keys->slots[key_slot(keys->slots, keys->slot_capacity, value)] =
			value;
	}
	for (size_t i = 0; i < keys->count; ++i) {
		if (keys->items[i] != removed)
			continue;
		memmove(keys->items + i, keys->items + i + 1,
			(keys->count - i - 1) * sizeof(*keys->items));
		--keys->count;
		break;
	}
	free(removed);
}

publisher_status gui_keys_toggle(gui_keys *keys, const char *key)
{
	if (!keys || !key)
		return PUBLISHER_INVALID;
	if (gui_keys_contains(keys, key)) {
		gui_keys_remove(keys, key);
		return PUBLISHER_OK;
	}
	return gui_keys_add(keys, key);
}

void gui_keys_clear(gui_keys *keys)
{
	if (!keys)
		return;
	for (size_t i = 0; i < keys->count; ++i)
		free(keys->items[i]);
	free(keys->items);
	free(keys->slots);
	memset(keys, 0, sizeof(*keys));
}

size_t gui_keys_hidden(const gui_keys *keys, const char *const *visible,
	size_t count)
{
	if (!keys)
		return 0;
	gui_keys shown = {};
	size_t hidden = keys->count;
	for (size_t i = 0; visible && i < count; ++i) {
		if (!gui_keys_contains(keys, visible[i]) ||
			gui_keys_contains(&shown, visible[i]))
			continue;
		if (gui_keys_add(&shown, visible[i]) != PUBLISHER_OK) {
			gui_keys_clear(&shown);
			hidden = keys->count;
			for (size_t j = 0; j < keys->count; ++j)
				for (size_t k = 0; k < count; ++k)
					if (visible[k] &&
						!strcmp(keys->items[j],
							visible[k])) {
						--hidden;
						break;
					}
			return hidden;
		}
		--hidden;
	}
	gui_keys_clear(&shown);
	return hidden;
}

publisher_status gui_keys_range(gui_keys *keys, const char *const *visible,
	size_t count, const char *anchor, const char *target, int additive)
{
	if (!keys || !visible || !anchor || !target ||
		(additive != 0 && additive != 1))
		return PUBLISHER_INVALID;
	size_t first = count;
	size_t last = count;
	for (size_t i = 0; i < count; ++i) {
		if (!visible[i])
			return PUBLISHER_INVALID;
		if (!strcmp(visible[i], anchor))
			first = i;
		if (!strcmp(visible[i], target))
			last = i;
	}
	if (first == count || last == count)
		return PUBLISHER_INVALID;
	if (first > last) {
		size_t swap = first;
		first = last;
		last = swap;
	}
	gui_keys replacement = {};
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; additive && status == PUBLISHER_OK &&
		i < keys->count; ++i)
		status = gui_keys_add(&replacement, keys->items[i]);
	for (size_t i = first; status == PUBLISHER_OK && i <= last; ++i)
		status = gui_keys_add(&replacement, visible[i]);
	if (status == PUBLISHER_OK) {
		gui_keys_clear(keys);
		*keys = replacement;
	} else {
		gui_keys_clear(&replacement);
	}
	return status;
}

int gui_additions_contains(const gui_additions *additions, const char *source)
{
	if (!additions || !source)
		return 0;
	for (size_t i = 0; i < additions->count; ++i)
		if (!strcmp(additions->items[i].source, source))
			return 1;
	return 0;
}

publisher_status gui_additions_add(gui_additions *additions,
	const char *source, publisher_compression_policy compression,
	gui_header_policy header_policy, const char *name)
{
	if (!additions || !source || !*source ||
		(compression != PUBLISHER_COMPRESSION_AUTO &&
			compression != PUBLISHER_COMPRESSION_NEVER) ||
		(header_policy != GUI_HEADER_AUTO &&
			header_policy != GUI_HEADER_NEVER))
		return PUBLISHER_INVALID;
	if (gui_additions_contains(additions, source))
		return PUBLISHER_OK;
	char *owned = copy_text(source);
	char *logical = copy_text(name);
	if (!owned || (name && !logical)) {
		free(owned);
		free(logical);
		return PUBLISHER_MEMORY;
	}
	if (additions->count == additions->capacity) {
		size_t capacity = additions->capacity
			? additions->capacity * 2 : 16;
		if (capacity <= additions->capacity ||
			capacity > SIZE_MAX / sizeof(*additions->items)) {
			free(owned);
			free(logical);
			return PUBLISHER_MEMORY;
		}
		void *items = realloc(additions->items,
			capacity * sizeof(*additions->items));
		if (!items) {
			free(owned);
			free(logical);
			return PUBLISHER_MEMORY;
		}
		additions->items = (gui_add_request *)items;
		additions->capacity = capacity;
	}
	gui_add_request *item = additions->items + additions->count++;
	item->source = owned;
	item->compression = compression;
	item->header_policy = header_policy;
	item->name = logical;
	item->wip = 0;
	return PUBLISHER_OK;
}

publisher_status gui_additions_set_name(gui_additions *additions,
	size_t index, const char *name)
{
	if (!additions || index >= additions->count)
		return PUBLISHER_INVALID;
	char *logical = copy_text(name);
	if (name && !logical)
		return PUBLISHER_MEMORY;
	free((void *)additions->items[index].name);
	additions->items[index].name = logical;
	return PUBLISHER_OK;
}

void gui_additions_remove(gui_additions *additions, const char *source)
{
	if (!additions || !source)
		return;
	for (size_t i = 0; i < additions->count; ++i) {
		if (strcmp(additions->items[i].source, source))
			continue;
		free((void *)additions->items[i].source);
		free((void *)additions->items[i].name);
		memmove(additions->items + i, additions->items + i + 1,
			(additions->count - i - 1) * sizeof(*additions->items));
		--additions->count;
		return;
	}
}

void gui_additions_clear(gui_additions *additions)
{
	if (!additions)
		return;
	for (size_t i = 0; i < additions->count; ++i) {
		free((void *)additions->items[i].source);
		free((void *)additions->items[i].name);
	}
	free(additions->items);
	memset(additions, 0, sizeof(*additions));
}

static unsigned char fold_ascii(unsigned char value)
{
	return value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value;
}

int gui_filter_matches(const char *value, const char *filter)
{
	if (!filter || !*filter)
		return 1;
	if (!value)
		return 0;
	for (; *value; ++value) {
		size_t i = 0;
		while (filter[i] && value[i] &&
			fold_ascii((unsigned char)filter[i]) ==
			fold_ascii((unsigned char)value[i]))
			++i;
		if (!filter[i])
			return 1;
	}
	return 0;
}

char *gui_version_key(const char *name, const char *version)
{
	if (!name || !version)
		return nullptr;
	size_t name_size = strlen(name);
	size_t version_size = strlen(version);
	if (name_size > SIZE_MAX - 32 ||
		version_size > SIZE_MAX - name_size - 32)
		return nullptr;
	char *key = (char *)malloc(name_size + version_size + 32);
	if (key)
		snprintf(key, name_size + version_size + 32, "%llu:%s%s",
			(unsigned long long)name_size, name, version);
	return key;
}

void gui_version_marker(const char *version, const char *const *peers,
	size_t count, char out[65])
{
	if (!out)
		return;
	out[0] = 0;
	if (!version || strlen(version) != 128)
		return;
	size_t length = 12;
	for (size_t i = 0; peers && i < count; ++i) {
		const char *peer = peers[i];
		if (!peer || strlen(peer) != 128 || !strcmp(peer, version))
			continue;
		while (length < 64 && !memcmp(version + 64, peer + 64,
			length))
			++length;
	}
	memcpy(out, version + 64, length);
	out[length] = 0;
}

void gui_archive_removal_clear(gui_archive_removal *removal)
{
	if (!removal)
		return;
	for (size_t i = 0; i < removal->count; ++i) {
		free((void *)removal->members[i].name);
		free((void *)removal->members[i].version);
	}
	free(removal->members);
	free(removal->archive);
	memset(removal, 0, sizeof(*removal));
}

publisher_status gui_archive_removal_set(gui_archive_removal *removal,
	const publisher_selections *selections, const char *archive)
{
	if (!removal || !archive || !*archive)
		return PUBLISHER_INVALID;
	gui_archive_removal next = {};
	next.archive = copy_text(archive);
	if (!next.archive)
		return PUBLISHER_MEMORY;
	const publisher_selection *items =
		publisher_selections_data(selections);
	size_t count = publisher_selections_count(selections);
	for (size_t i = 0; i < count; ++i)
		if (items[i].kind == PUBLISHER_ASSET && items[i].archive &&
			!strcmp(items[i].archive, archive))
			next.count++;
	if (next.count > SIZE_MAX / sizeof(*next.members)) {
		free(next.archive);
		return PUBLISHER_MEMORY;
	}
	next.members = next.count ? (gui_selection_request *)calloc(next.count,
		sizeof(*next.members)) : nullptr;
	if (next.count && !next.members) {
		free(next.archive);
		return PUBLISHER_MEMORY;
	}
	next.count = 0;
	for (size_t i = 0; i < count; ++i) {
		if (items[i].kind != PUBLISHER_ASSET || !items[i].archive ||
			strcmp(items[i].archive, archive))
			continue;
		gui_selection_request *member = next.members + next.count++;
		member->name = copy_text(items[i].name);
		member->version = copy_text(items[i].version);
		member->kind = PUBLISHER_ASSET;
		member->archive = next.archive;
		if (!member->name || !member->version) {
			gui_archive_removal_clear(&next);
			return PUBLISHER_MEMORY;
		}
	}
	gui_archive_removal_clear(removal);
	*removal = next;
	return PUBLISHER_OK;
}

void gui_review_clear(gui_review *review)
{
	if (!review)
		return;
	free(review->workspace);
	free(review->name);
	memset(review, 0, sizeof(*review));
}

publisher_status gui_review_set(gui_review *review, const char *workspace,
	const char *name, uint64_t revision)
{
	if (!review || !workspace || !name)
		return PUBLISHER_INVALID;
	gui_review replacement = {};
	replacement.workspace = copy_text(workspace);
	replacement.name = copy_text(name);
	if (!replacement.workspace || !replacement.name) {
		gui_review_clear(&replacement);
		return PUBLISHER_MEMORY;
	}
	replacement.revision = revision;
	replacement.valid = 1;
	gui_review_clear(review);
	*review = replacement;
	return PUBLISHER_OK;
}

int gui_review_matches(const gui_review *review, const char *workspace,
	const char *name, uint64_t revision)
{
	return review && review->valid && workspace && name &&
		review->revision == revision &&
		!strcmp(review->workspace, workspace) &&
		!strcmp(review->name, name);
}

static void activity_record_clear(gui_activity_record *record)
{
	free(record->source);
	free(record->workspace);
	free(record->repository);
	free(record->target);
	for (size_t i = 0; i < record->count; ++i) {
		free(record->items[i].label);
		free(record->items[i].capture_name);
	}
	free(record->items);
	memset(record, 0, sizeof(*record));
}

void gui_activity_clear(gui_activity *activity)
{
	if (!activity)
		return;
	for (size_t i = 0; i < activity->count; ++i)
		activity_record_clear(activity->records + i);
	free(activity->records);
	memset(activity, 0, sizeof(*activity));
}

publisher_status gui_activity_append(gui_activity *activity,
	const gui_request *request, const gui_snapshot *snapshot)
{
	if (!activity || !request || !snapshot)
		return PUBLISHER_INVALID;
	gui_activity_record record = {};
	record.command = snapshot->command;
	record.repository_created = snapshot->repository_created;
	record.publication_completed = snapshot->publication_completed;
	record.status = snapshot->status;
	record.error = snapshot->error;
	record.refresh_error = snapshot->refresh_error;
	record.source = copy_text(snapshot->source);
	record.workspace = copy_text(snapshot->workspace);
	const char *repository = request->repository &&
		(snapshot->command == GUI_ADD ||
		 snapshot->command == GUI_PACK_REPOSITORY ||
		 snapshot->command == GUI_NEW_DRAFT ||
		 snapshot->command == GUI_VERSION ||
		 snapshot->command == GUI_SELECT ||
		 snapshot->command == GUI_SELECT_BATCH ||
		 snapshot->command == GUI_SELECT_DESTINATION)
		? request->repository : snapshot->repository;
	record.repository = copy_text(repository);
	const char *target = request->name ? request->name : request->path;
	if (snapshot->command == GUI_PACK_REPOSITORY)
		target = request->version;
	if (snapshot->command == GUI_ARCHIVE_ADD ||
		snapshot->command == GUI_ARCHIVE_REMOVE)
		target = request->archive;
	if (snapshot->command == GUI_SELECT_DESTINATION)
		target = request->archive ? request->archive : "Loose files";
	if (snapshot->command == GUI_NEW_DRAFT ||
		snapshot->command == GUI_REVIEW)
		target = snapshot->workspace;
	if (snapshot->command == GUI_VERIFY)
		target = request->release ? request->release : "Current draft";
	if (snapshot->command == GUI_CHANNEL_SET && request->name &&
		request->release) {
		size_t length = strlen(request->name) +
			strlen(request->release) + 5;
		record.target = (char *)malloc(length);
		if (record.target)
			snprintf(record.target, length, "%s -> %s",
				request->name, request->release);
	} else if (snapshot->command == GUI_REPOSITORY_RENAME &&
		request->name && request->version) {
		size_t length = strlen(request->name) +
			strlen(request->version) + 5;
		record.target = (char *)malloc(length);
		if (record.target)
			snprintf(record.target, length, "%s -> %s",
				request->name, request->version);
	} else {
		record.target = copy_text(target);
	}
	record.verified_local_count = snapshot->verified_local_count;
	record.verified_external_count = snapshot->verified_external_count;
	if ((snapshot->source && !record.source) ||
		(snapshot->workspace && !record.workspace) ||
		(repository && !record.repository) ||
		(target && !record.target)) {
		activity_record_clear(&record);
		return PUBLISHER_MEMORY;
	}
	int capture = snapshot->command == GUI_ADD ||
		snapshot->command == GUI_REPOSITORY_CREATE;
	size_t count = capture
		? snapshot->add_result_count : snapshot->selection_result_count;
	if (count > SIZE_MAX / sizeof(gui_activity_item)) {
		activity_record_clear(&record);
		return PUBLISHER_MEMORY;
	}
	if (count)
		record.items = (gui_activity_item *)calloc(count,
			sizeof(*record.items));
	if (count && !record.items) {
		activity_record_clear(&record);
		return PUBLISHER_MEMORY;
	}
	for (size_t i = 0; i < count; ++i) {
		gui_activity_item *item = record.items + record.count++;
		if (capture) {
			const gui_add_result *input = snapshot->add_results + i;
			item->label = copy_text(input->source);
			item->capture_name = copy_text(input->name);
			if (input->name && !item->capture_name) {
				activity_record_clear(&record);
				return PUBLISHER_MEMORY;
			}
			item->compression = input->compression;
			item->header_policy = input->header_policy;
			item->wip = input->wip;
			item->state = input->state;
			item->attempted = input->attempted;
			item->error = input->error;
		} else {
			const gui_selection_result *input =
				snapshot->selection_results + i;
			item->label = copy_text(input->name);
			item->state = input->state == GUI_ITEM_SUCCEEDED
				? GUI_ADD_SUCCEEDED : GUI_ADD_UNATTEMPTED;
			if (input->state == GUI_ITEM_FAILED)
				item->state = GUI_ADD_FAILED;
			item->attempted = input->attempted;
			item->error = input->error;
		}
		if (!item->label) {
			activity_record_clear(&record);
			return PUBLISHER_MEMORY;
		}
	}
	if (activity->count == SIZE_MAX / sizeof(*activity->records)) {
		activity_record_clear(&record);
		return PUBLISHER_MEMORY;
	}
	gui_activity_record *records = (gui_activity_record *)realloc(
		activity->records, (activity->count + 1) * sizeof(*records));
	if (!records) {
		activity_record_clear(&record);
		return PUBLISHER_MEMORY;
	}
	activity->records = records;
	activity->records[activity->count++] = record;
	return PUBLISHER_OK;
}

static int equal_text(const char *left, const char *right)
{
	return left && right && !strcmp(left, right);
}

int gui_activity_can_retry(const gui_activity_record *record,
	const char *source, const char *workspace, const char *repository)
{
	if (!record || (record->command != GUI_ADD &&
		(record->command != GUI_REPOSITORY_CREATE ||
		 !record->repository_created)) ||
		!equal_text(record->source, source) ||
		!equal_text(record->workspace, workspace) ||
		!equal_text(record->repository, repository))
		return 0;
	for (size_t i = 0; i < record->count; ++i)
		if (record->items[i].state != GUI_ADD_SUCCEEDED)
			return 1;
	return 0;
}

publisher_status gui_activity_retry_additions(const gui_activity_record *record,
	const char *source, const char *workspace, const char *repository,
	gui_additions *out)
{
	if (!out || out->count ||
		!gui_activity_can_retry(record, source, workspace, repository))
		return PUBLISHER_INVALID;
	gui_additions retry = {};
	for (size_t i = 0; i < record->count; ++i) {
		const gui_activity_item *item = record->items + i;
		if (item->state == GUI_ADD_SUCCEEDED)
			continue;
		publisher_status status = gui_additions_add(&retry, item->label,
			item->compression, item->header_policy,
			item->capture_name);
		if (status == PUBLISHER_OK)
			retry.items[retry.count - 1].wip = item->wip;
		if (status != PUBLISHER_OK) {
			gui_additions_clear(&retry);
			return status;
		}
	}
	gui_additions_clear(out);
	*out = retry;
	return PUBLISHER_OK;
}
