#include "app.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
	DRAFT_LOOSE = 1, DRAFT_HOGG, DRAFT_REMOVED, DRAFT_SETTINGS,
	DRAFT_DIVIDER
};

static int action_row(gui_app *app, gui_icon icon, const char *text,
	gui_action_style style = GUI_ACTION_QUIET, int enabled = 1)
{
	const char *actions[] = {text};
	gui_toolbar_row(app, actions, 1);
	return gui_toolbar_button(app, icon, text, style, enabled);
}

static void toolbar_row(gui_app *app, int labels, int icons)
{
	struct nk_context *ctx = &app->render.context;
	nk_layout_row_template_begin(ctx, row_height(app));
	for (int i = 0; i < labels; ++i)
		nk_layout_row_template_push_dynamic(ctx);
	for (int i = 0; i < icons; ++i)
		nk_layout_row_template_push_static(ctx, row_height(app));
	nk_layout_row_template_end(ctx);
}

static char *copy_text(const char *text)
{
	if (!text)
		return NULL;
	size_t size = strlen(text) + 1;
	char *copy = (char *)malloc(size);
	if (copy)
		memcpy(copy, text, size);
	return copy;
}

void table_rows_clear(gui_table *table)
{
	for (size_t i = 0; i < table->count; ++i)
		free(table->rows[i].key);
	free(table->rows);
	table->rows = NULL;
	table->count = 0;
	table->capacity = 0;
	table->cookie = NULL;
	table->dirty = 1;
}

void table_clear(gui_table *table)
{
	table_rows_clear(table);
	gui_keys_clear(&table->selected);
	free(table->focus);
	free(table->anchor);
	memset(table, 0, sizeof(*table));
}

void tables_invalidate(gui_app *app)
{
	table_rows_clear(&app->added_table);
	table_rows_clear(&app->picker_table);
	table_rows_clear(&app->draft_table);
	table_rows_clear(&app->draft_groups);
	table_rows_clear(&app->releases_table);
	table_rows_clear(&app->channels_table);
}

static const char *display_name(const gui_row *row)
{
	return row->display_name ? row->display_name : row->name;
}

static int matches(const gui_row *row, const char *filter)
{
	return gui_filter_matches(display_name(row), filter) ||
		(row->version && gui_filter_matches(row->version, filter)) ||
		(row->archive && gui_filter_matches(row->archive, filter));
}

static int sort_column;
static int compare_rows(const void *a, const void *b)
{
	const gui_row *left = (const gui_row *)a;
	const gui_row *right = (const gui_row *)b;
	int result = 0;
	if (sort_column == 1)
		result = strcmp(left->version  ? left->version
				: left->detail ? left->detail
					       : "",
			right->version		? right->version
				: right->detail ? right->detail
						: "");
	else if (sort_column == 2 && (left->version || right->version))
		result = strcmp(left->detail ? left->detail : "",
			right->detail ? right->detail : "");
	if (!result)
		result = strcmp(display_name(left), display_name(right));
	if (!result)
		result = strcmp(left->key, right->key);
	return result;
}

static void append_unfiltered(gui_table *table, const gui_row *row)
{
	if (table->count == table->capacity) {
		size_t capacity = table->capacity ? table->capacity * 2 : 64;
		gui_row *next = (gui_row *)realloc(
			table->rows, capacity * sizeof(*next));
		if (!next)
			return;
		table->rows = next;
		table->capacity = capacity;
	}
	gui_row *items = table->rows;
	items[table->count] = *row;
	items[table->count].key = copy_text(row->key);
	if (items[table->count].key) {
		if (row->group) {
			items[table->count].name = items[table->count].key;
			if (row->group == DRAFT_HOGG && row->archive)
				items[table->count].archive =
					items[table->count].key;
		}
		table->count++;
	}
}

static void append_row(gui_table *table, const gui_row *row)
{
	if (matches(row, table->filter))
		append_unfiltered(table, row);
}

static int need_rows(
	gui_table *table, const void *cookie, size_t count, int variant)
{
	if (!table->dirty && table->cookie == cookie &&
		table->cookie_count == count && table->variant == variant &&
		table->applied_sort == table->sort &&
		!strcmp(table->filter, table->applied_filter))
		return 0;
	table_rows_clear(table);
	table->cookie = cookie;
	table->cookie_count = count;
	table->variant = variant;
	table->applied_sort = table->sort;
	SDL_strlcpy(table->applied_filter, table->filter,
		sizeof(table->applied_filter));
	table->dirty = 0;
	return 1;
}

static void sort_rows(gui_table *table)
{
	sort_column = table->sort;
	if (table->count > 1)
		qsort(table->rows, table->count, sizeof(*table->rows),
			compare_rows);
}

static void retain_available(gui_keys *selected, const gui_keys *available)
{
	gui_keys kept = {};
	for (size_t i = 0; i < selected->count; ++i) {
		if (!gui_keys_contains(available, selected->items[i]))
			continue;
		if (gui_keys_add(&kept, selected->items[i]) != PUBLISHER_OK) {
			gui_keys_clear(&kept);
			return;
		}
	}
	gui_keys_clear(selected);
	*selected = kept;
}

static void added_date(uint64_t value, char text[100])
{
	time_t seconds = (time_t)(value / 1000);
	struct tm *date = value ? localtime(&seconds) : NULL;
	char formatted[60];
	if (!date || !strftime(formatted, sizeof(formatted),
		"%Y-%m-%d %H:%M:%S", date))
		SDL_strlcpy(formatted, "Unknown", sizeof(formatted));
	SDL_snprintf(text, 100, "Last added: %s", formatted);
}

static size_t digest_chunk(gui_app *app, const char *text, size_t length,
	float width)
{
	const struct nk_user_font *font = app->render.context.style.font;
	size_t count = length > 64 ? 64 : length;
	while (count > 1 && font->width(font->userdata, font->height,
		text, (int)count) > width)
		count--;
	return count;
}

int gui_version_id_lines(gui_app *app, const char *version, float width)
{
	if (!version || strlen(version) != 128)
		return 0;
	int lines = 0;
	for (size_t offset = 0; offset < 128; ++lines)
		offset += digest_chunk(app, version + offset, 128 - offset,
			width);
	return lines;
}

static void draw_digest(gui_app *app, const char *text)
{
	if (!text)
		return;
	size_t length = strlen(text);
	struct nk_context *ctx = &app->render.context;
	float width = nk_window_get_content_region_size(ctx).x - 12;
	for (size_t offset = 0; offset < length;) {
		size_t count = digest_chunk(app, text + offset, length - offset,
			width);
		char line[65];
		memcpy(line, text + offset, count);
		line[count] = 0;
		rows(app, 1);
		label(app, line);
		offset += count;
	}
}

void draw_version_id(gui_app *app, const char *version)
{
	if (version && strlen(version) == 128)
		draw_digest(app, version);
}

static const char *pack_status_text(const gui_row *row)
{
	if (row->restore_pending)
		return "Retired — pending restore";
	switch (row->pack_status) {
	case PX_PACK_PENDING:
		return row->wip ? "WIP - pending pack" : "Pending pack";
	case PX_PACK_RETIRED:
		return row->wip ? "WIP - retired" : "Retired";
	default:
		return row->wip ? "WIP - available" : "Available";
	}
}

static bool retired_row(const gui_row *row)
{
	return row->pack_status == PX_PACK_RETIRED || row->restore_pending;
}

static const struct nk_color retired_color = {255, 130, 134, 255};

static void repository_row_status(gui_app *app, gui_row *row)
{
	const px_pack_entry *entry = px_pack_find(app->snapshot->pack_view,
		row->version);
	row->wip = entry && entry->wip;
	row->pack_status = entry ? entry->status : PX_PACK_AVAILABLE;
	row->restore_pending = entry && entry->status == PX_PACK_PENDING &&
		entry->retired_unix_ms > 0;
}

static bool picker_eligible(gui_app *app,
	const publisher_repository_version *item)
{
	const px_pack_entry *entry = px_pack_find(app->snapshot->pack_view,
		item->version);
	return !entry || entry->status == PX_PACK_AVAILABLE;
}

static bool visible_version(gui_app *app, bool choosing, bool wip,
	const publisher_repository_version *item)
{
	if (choosing)
		return picker_eligible(app, item);
	const auto *entry = px_pack_find(app->snapshot->pack_view,
		item->version);
	return !wip || (entry && entry->wip);
}

static void repository_rows(gui_app *app, gui_table *table,
	gui_keys *expanded)
{
	const publisher_repository_versions *inventory =
		app->snapshot->inventory;
	size_t count = publisher_repository_versions_count(inventory);
	bool choosing = table == &app->picker_table;
	bool wip = !choosing && app->wip_only && app->snapshot->pack_view &&
		app->snapshot->pack_view->packed;
	if (!need_rows(table, inventory, count, wip))
		return;
	const publisher_repository_version *items =
		publisher_repository_versions_data(inventory);
	for (size_t i = 0; i < count;) {
		size_t end = i + 1;
		while (end < count && !strcmp(items[i].name, items[end].name))
			end++;
		size_t first = i;
		while (first < end && !visible_version(app, choosing, wip,
				items + first))
			first++;
		if (first == end) {
			i = end;
			continue;
		}
		int name_match = gui_filter_matches(items[i].name,
			table->filter);
		int version_match = 0;
		for (size_t j = i; !version_match && j < end; ++j)
			if (visible_version(app, choosing, wip, items + j))
				version_match = gui_filter_matches(
					items[j].version, table->filter);
		if (!name_match && !version_match) {
			i = end;
			continue;
		}
		gui_row row = {};
		row.key = (char *)items[i].name;
		row.name = items[i].name;
		row.version = items[first].version;
		row.last_added_unix_ms = items[first].last_added_unix_ms;
		repository_row_status(app, &row);
		row.group = 1;
		append_unfiltered(table, &row);
		if (gui_keys_contains(expanded, items[i].name) ||
			(*table->filter && version_match)) {
			for (size_t j = i; j < end; ++j) {
				if (!visible_version(app, choosing, wip,
						items + j))
					continue;
				if (!name_match && !gui_filter_matches(
					items[j].version, table->filter))
					continue;
				row.key = gui_version_key(items[j].name,
					items[j].version);
				if (!row.key)
					continue;
				row.version = items[j].version;
				repository_row_status(app, &row);
				row.last_added_unix_ms =
					items[j].last_added_unix_ms;
				row.group = 0;
				for (row.part = 0; row.part < 3; row.part++)
					append_unfiltered(table, &row);
				free(row.key);
			}
		}
		i = end;
	}
}

void picker_clear(gui_app *app)
{
	table_clear(&app->picker_table);
	gui_keys_clear(&app->picker_expanded);
	gui_keys_clear(&app->picker_versions);
	app->picker_manual = 0;
	app->manual_name[0] = 0;
	app->manual_version[0] = 0;
	app->manual_archive[0] = 0;
	app->manual_kind = PUBLISHER_AUTO;
}

void open_file_picker(gui_app *app)
{
	app->picker_kind = PUBLISHER_AUTO;
	app->picker_archive[0] = 0;
	open_modal(app, MODAL_REFERENCE);
}

void open_destination_picker(gui_app *app, publisher_file_kind kind,
	const char *archive)
{
	app->picker_kind = kind;
	SDL_strlcpy(app->picker_archive, archive ? archive : "",
		sizeof(app->picker_archive));
	/* The picker draws in the same frame as the draft button. */
	struct nk_input *input = &app->render.context.input;
	input->mouse.buttons[NK_BUTTON_LEFT].clicked = 0;
	open_modal(app, MODAL_REFERENCE);
}

static const publisher_repository_version *picker_version(gui_app *app,
	const char *name)
{
	const publisher_repository_version *items =
		publisher_repository_versions_data(app->snapshot->inventory);
	size_t count = publisher_repository_versions_count(
		app->snapshot->inventory);
	size_t low = 0;
	size_t high = count;
	while (low < high) {
		size_t middle = low + (high - low) / 2;
		if (strcmp(items[middle].name, name) < 0)
			low = middle + 1;
		else
			high = middle;
	}
	const publisher_repository_version *latest = NULL;
	for (size_t i = low; i < count && !strcmp(items[i].name, name); ++i) {
		if (!picker_eligible(app, items + i))
			continue;
		if (!latest)
			latest = items + i;
		char *key = gui_version_key(name, items[i].version);
		int chosen = key &&
			gui_keys_contains(&app->picker_versions, key);
		free(key);
		if (chosen)
			return items + i;
	}
	return latest;
}

static void picker_choose(gui_app *app, const gui_row *row)
{
	const publisher_repository_version *items =
		publisher_repository_versions_data(app->snapshot->inventory);
	size_t count = publisher_repository_versions_count(
		app->snapshot->inventory);
	for (size_t i = 0; i < count; ++i) {
		if (strcmp(items[i].name, row->name))
			continue;
		char *key = gui_version_key(items[i].name, items[i].version);
		if (key)
			gui_keys_remove(&app->picker_versions, key);
		free(key);
	}
	gui_keys_add(&app->picker_versions, row->key);
	gui_keys_add(&app->picker_table.selected, row->name);
}

static void draft_rows(gui_app *app)
{
	gui_table *table = &app->draft_table;
	size_t count = app->draft_all
		? publisher_selections_count(app->snapshot->selections)
		: publisher_changes_count(app->snapshot->changes);
	if (!need_rows(table, app->snapshot, count, app->draft_all))
		return;
	const publisher_selection *selections =
		publisher_selections_data(app->snapshot->selections);
	const publisher_change *changes =
		publisher_changes_data(app->snapshot->changes);
	gui_keys available = {};
	gui_keys added = {};
	gui_keys modified = {};
	for (size_t i = 0;
		i < publisher_changes_count(app->snapshot->changes); ++i) {
		if (changes[i].kind == PUBLISHER_ADDED)
			gui_keys_add(&added, changes[i].name);
		else if (changes[i].kind == PUBLISHER_MODIFIED)
			gui_keys_add(&modified, changes[i].name);
	}
	for (size_t i = 0; i < publisher_selections_count(
		app->snapshot->selections); ++i)
		gui_keys_add(&available, selections[i].name);
	for (size_t i = 0; i < count; ++i) {
		const publisher_selection *item = NULL;
		gui_row row = {};
		if (app->draft_all) {
			item = selections + i;
			row.name = item->name;
			row.detail = "Unchanged";
			if (gui_keys_contains(&added, item->name))
				row.detail = "Added";
			else if (gui_keys_contains(&modified, item->name))
				row.detail = "Modified";
		} else {
			row.name = changes[i].name;
			row.before_version = changes[i].before_version;
			row.version = changes[i].after_version
				? changes[i].after_version
				: changes[i].before_version;
			row.metadata = !changes[i].before_version &&
				!changes[i].after_version;
			row.removed = changes[i].kind == PUBLISHER_REMOVED;
			row.detail = row.removed ? "Removed"
				: changes[i].kind == PUBLISHER_ADDED
				? "Added"
				: "Modified";
			size_t low = 0, high = publisher_selections_count(
				app->snapshot->selections);
			while (!row.metadata && low < high) {
				size_t middle = low + (high - low) / 2;
				int order = strcmp(row.name,
					selections[middle].name);
				if (!order) {
					item = selections + middle;
					break;
				}
				if (order > 0)
					low = middle + 1;
				else
					high = middle;
			}
		}
		char metadata_key[1200];
		row.key = (char *)row.name;
		if (row.metadata) {
			SDL_snprintf(metadata_key, sizeof(metadata_key),
				"\1%s", row.name);
			row.key = metadata_key;
		}
		if (item) {
			row.version = item->version;
			row.archive = item->archive;
			row.kind = item->kind;
		}
		row.display_name = gui_draft_display_name(app->snapshot,
			row.name, row.version);
		row.changed = !strcmp(row.detail, "Added") ||
			!strcmp(row.detail, "Modified");
		append_row(table, &row);
	}
	retain_available(&table->selected, &available);
	gui_keys_clear(&available);
	gui_keys_clear(&added);
	gui_keys_clear(&modified);
	sort_rows(table);
}

static int archive_name_compare(const void *left, const void *right)
{
	return strcmp(*(const char *const *)left, *(const char *const *)right);
}

static int draft_destination_compare(const void *left, const void *right)
{
	const gui_row *a = *(const gui_row *const *)left;
	const gui_row *b = *(const gui_row *const *)right;
	if (a->kind != b->kind)
		return a->kind == PUBLISHER_LOOSE ? -1 : 1;
	int order = strcmp(a->archive ? a->archive : "",
		b->archive ? b->archive : "");
	return order ? order : strcmp(display_name(a), display_name(b));
}

static int draft_member_compare(const void *left, const void *right)
{
	const publisher_selection *a =
		*(const publisher_selection *const *)left;
	const publisher_selection *b =
		*(const publisher_selection *const *)right;
	if (a->kind != b->kind)
		return a->kind == PUBLISHER_LOOSE ? -1 : 1;
	int order = strcmp(a->archive ? a->archive : "",
		b->archive ? b->archive : "");
	return order ? order : strcmp(a->name, b->name);
}

static void draft_heading(gui_table *table, int group, const char *name,
	size_t members)
{
	gui_row row = {};
	row.key = (char *)name;
	row.name = name;
	row.archive = group == DRAFT_HOGG ? name : NULL;
	row.group = group;
	row.member_count = members;
	append_unfiltered(table, &row);
}

static void draft_group_rows(gui_app *app)
{
	gui_table *table = &app->draft_groups;
	gui_table *files = &app->draft_table;
	SDL_strlcpy(table->filter, files->filter, sizeof(table->filter));
	if (!need_rows(table, app->snapshot, files->count, app->draft_all))
		return;
	gui_keys archives = {};
	const char *const *declared =
		publisher_strings_data(app->snapshot->archives);
	for (size_t i = 0;
		i < publisher_strings_count(app->snapshot->archives); ++i)
		gui_keys_add(&archives, declared[i]);
	const publisher_selection *selections =
		publisher_selections_data(app->snapshot->selections);
	size_t member_count = publisher_selections_count(
		app->snapshot->selections);
	const publisher_selection **members = member_count
		? (const publisher_selection **)calloc(member_count,
			sizeof(*members)) : NULL;
	gui_row **ordered = files->count ? (gui_row **)calloc(files->count,
		sizeof(*ordered)) : NULL;
	if ((member_count && !members) || (files->count && !ordered)) {
		free(members);
		free(ordered);
		gui_keys_clear(&archives);
		return;
	}
	for (size_t i = 0; i < member_count; ++i) {
		members[i] = selections + i;
		if (!app->snapshot->archives && selections[i].archive)
			gui_keys_add(&archives, selections[i].archive);
	}
	size_t ordered_count = 0;
	for (size_t i = 0; i < files->count; ++i)
		if (!files->rows[i].metadata && !files->rows[i].removed)
			ordered[ordered_count++] = files->rows + i;
	if (ordered_count > 1)
		qsort(ordered, ordered_count, sizeof(*ordered),
			draft_destination_compare);
	if (member_count > 1)
		qsort(members, member_count, sizeof(*members),
			draft_member_compare);
	if (!app->snapshot->archives && archives.count > 1)
		qsort(archives.items, archives.count, sizeof(*archives.items),
			archive_name_compare);
	size_t at = 0, actual = 0;
	while (actual < member_count &&
		members[actual]->kind == PUBLISHER_LOOSE)
		actual++;
	draft_heading(table, DRAFT_LOOSE, "Loose files", actual);
	while (at < ordered_count && ordered[at]->kind == PUBLISHER_LOOSE)
		append_unfiltered(table, ordered[at++]);
	if (archives.count)
		draft_heading(table, DRAFT_DIVIDER, "", 0);
	for (size_t i = 0; i < archives.count; ++i) {
		const char *archive = archives.items[i];
		size_t begin = at, first = actual;
		while (at < ordered_count && ordered[at]->archive &&
			!strcmp(ordered[at]->archive, archive))
			at++;
		while (actual < member_count && members[actual]->archive &&
			!strcmp(members[actual]->archive, archive))
			actual++;
		int matches_archive = gui_filter_matches(archive,
			files->filter);
		if (*files->filter && begin == at && !matches_archive)
			continue;
		draft_heading(table, DRAFT_HOGG, archive, actual - first);
		if (!*files->filter &&
			gui_keys_contains(&app->draft_collapsed, archive))
			continue;
		for (size_t j = begin; j < at; ++j)
			append_unfiltered(table, ordered[j]);
	}
	for (int category = 0; category < 2; ++category) {
		int heading = 0;
		for (size_t i = 0; i < files->count; ++i) {
			gui_row *row = files->rows + i;
			if (!(category ? row->metadata : row->removed))
				continue;
			if (!heading++)
				draft_heading(table, category ? DRAFT_SETTINGS
					: DRAFT_REMOVED, category
					? "Release settings" : "Removed files",
					0);
			append_unfiltered(table, row);
		}
	}
	free(members);
	free(ordered);
	gui_keys_clear(&archives);
}

static gui_table *active_table(gui_app *app, gui_region region)
{
	switch (region) {
	case REGION_ADDED:
		return &app->added_table;
	case REGION_DRAFT:
		return &app->draft_table;
	case REGION_RELEASES:
		return &app->releases_table;
	case REGION_CHANNELS:
		return &app->channels_table;
	default:
		return NULL;
	}
}

static const gui_row *focused_row(gui_table *table)
{
	for (size_t i = 0; table->focus && i < table->count; ++i)
		if (!strcmp(table->focus, table->rows[i].key))
			return table->rows + i;
	return NULL;
}

static void remember_focus(
	gui_app *app, gui_table *table, const gui_row *row, gui_region region)
{
	if (region == REGION_RELEASES) {
		gui_release_select(app, row->name);
		return;
	}
	free(table->focus);
	table->focus = copy_text(row->key);
	app->focus_region = region;
	if (region == REGION_CHANNELS)
		return;
	if (region == REGION_ADDED) {
		app->inspector_region = region;
		load_version_details(app, row);
		return;
	}
	if (!app->inspector_key || strcmp(app->inspector_key, row->key) ||
		app->inspector_region != region) {
		free(app->inspector_key);
		app->inspector_key = copy_text(row->key);
		app->inspector_region = region;
		SDL_strlcpy(app->selected_name, row->name,
			sizeof(app->selected_name));
		SDL_strlcpy(app->selected_version,
			row->version ? row->version : "",
			sizeof(app->selected_version));
		SDL_strlcpy(app->selected_archive,
			row->archive ? row->archive : "",
			sizeof(app->selected_archive));
		app->selected_kind = row->kind;
		app->bound_kind = row->kind;
		app->placement_dirty = 0;
		app->placement_stale = 0;
		SDL_strlcpy(app->bound_version,
			row->version ? row->version : "",
			sizeof(app->bound_version));
		SDL_strlcpy(app->bound_archive,
			row->archive ? row->archive : "",
			sizeof(app->bound_archive));
	}
	if (region == REGION_DRAFT && !row->metadata && row->version)
		load_version_details(app, row, GUI_VERSION_WORKSPACE);
}

static const char **visible_keys(gui_table *table, size_t *count)
{
	*count = 0;
	const char **keys = (const char **)calloc(table->count, sizeof(*keys));
	if (!keys)
		return NULL;
	for (size_t i = 0; i < table->count; ++i)
		if (!table->rows[i].group && !table->rows[i].metadata &&
			!table->rows[i].removed)
			keys[(*count)++] = table->rows[i].key;
	return keys;
}

static void choose_row(
	gui_app *app, gui_table *table, const gui_row *row, gui_region region)
{
	struct nk_context *ctx = &app->render.context;
	remember_focus(app, table, row, region);
	if (region == REGION_ADDED || region == REGION_RELEASES ||
		region == REGION_CHANNELS || row->metadata || row->removed)
		return;
	if (ctx->input.keyboard.keys[NK_KEY_SHIFT].down && table->anchor) {
		size_t count = 0;
		const char **keys = visible_keys(region == REGION_DRAFT
			? &app->draft_groups : table, &count);
		if (keys)
			gui_keys_range(&table->selected, keys, count,
				table->anchor, row->key, 1);
		free(keys);
	} else if (ctx->input.keyboard.keys[NK_KEY_CTRL].down) {
		gui_keys_toggle(&table->selected, row->key);
	} else {
		gui_keys_clear(&table->selected);
		gui_keys_add(&table->selected, row->key);
	}
	free(table->anchor);
	table->anchor = copy_text(row->key);
}

static void table_filter(gui_app *app, gui_table *table)
{
	struct nk_context *ctx = &app->render.context;
	if (app->focus_filter && app->modal == MODAL_NONE) {
		nk_edit_focus(ctx, NK_EDIT_AUTO_SELECT);
		app->focus_filter = 0;
	}
	int draft = table == &app->draft_table;
	nk_layout_row_template_begin(ctx, row_height(app));
	nk_layout_row_template_push_static(ctx, 40 * app->render.scale);
	nk_layout_row_template_push_dynamic(ctx);
	nk_layout_row_template_push_static(ctx, row_height(app));
	if (draft) {
		nk_layout_row_template_push_static(ctx, 90 * app->render.scale);
		nk_layout_row_template_push_static(ctx,
			120 * app->render.scale);
	}
	nk_layout_row_template_end(ctx);
	label(app, "Filter");
	edit(app, "File name or fingerprint", table->filter,
		sizeof(table->filter));
	help_icon(app, table == &app->added_table
		? "Matches file names or full fingerprints."
		: "Matches names or full fingerprints. "
		  "Hidden selections remain selected.");
	if (draft) {
		if (nk_option_label(ctx, "All files", app->draft_all))
			app->draft_all = 1;
		if (nk_option_label(ctx, "Changes only", !app->draft_all))
			app->draft_all = 0;
	}
}

void remove_hogg(gui_app *app, const char *archive)
{
	publisher_status status = gui_archive_removal_set(&app->archive_removal,
		app->snapshot->selections, archive);
	if (status != PUBLISHER_OK) {
		app->destination_error.status = status;
		SDL_strlcpy(app->destination_error.message,
			"Cannot prepare HOGG removal",
			sizeof(app->destination_error.message));
		message_error(app, &app->destination_error);
		return;
	}
	if (app->archive_removal.count) {
		open_modal(app, MODAL_REMOVE_HOGG);
		return;
	}
	gui_request request = {};
	request.command = GUI_ARCHIVE_REMOVE;
	request.archive = app->archive_removal.archive;
	submit(app, &request);
}

static void draw_grouped_draft(gui_app *app, float height,
	const char *identity)
{
	struct nk_context *ctx = &app->render.context;
	gui_table *table = &app->draft_groups;
	gui_table *files = &app->draft_table;
	float unit = row_height(app) + ctx->style.window.spacing.y;
	nk_layout_row_dynamic(ctx, height > unit ? height : unit, 1);
	if (files->scroll_focus && files->focus) {
		for (size_t i = 0; i < table->count; ++i) {
			if (table->rows[i].group ||
				strcmp(table->rows[i].key, files->focus))
				continue;
			nk_group_set_scroll(ctx, identity, 0,
				(nk_uint)(i * unit));
			break;
		}
		files->scroll_focus = 0;
	}
	struct nk_list_view list = {};
	if (!nk_list_view_begin(ctx, &list, identity, NK_WINDOW_BORDER,
		(int)row_height(app), (int)table->count))
		return;
	for (int i = list.begin; i < list.end; ++i) {
		gui_row *row = table->rows + i;
		if (row->group == DRAFT_DIVIDER) {
			nk_layout_row_dynamic(ctx, row_height(app), 1);
			struct nk_rect bounds = {};
			nk_widget(&bounds, ctx);
			nk_stroke_line(nk_window_get_canvas(ctx), bounds.x,
				bounds.y + bounds.h / 2, bounds.x + bounds.w,
				bounds.y + bounds.h / 2, app->render.scale,
				nk_rgb(85, 100, 115));
			continue;
		}
		if (row->group) {
			int destination = row->group == DRAFT_LOOSE ||
				row->group == DRAFT_HOGG;
			nk_layout_row_template_begin(ctx, row_height(app));
			nk_layout_row_template_push_static(ctx,
				row_height(app));
			nk_layout_row_template_push_dynamic(ctx);
			if (destination) {
				nk_layout_row_template_push_static(ctx,
					row_height(app));
				nk_layout_row_template_push_static(ctx,
					row_height(app));
			}
			nk_layout_row_template_end(ctx);
			if (row->group == DRAFT_HOGG) {
				int collapsed = gui_keys_contains(
					&app->draft_collapsed, row->archive);
				gui_icon icon = collapsed
					? GUI_ICON_CHEVRON_RIGHT
					: GUI_ICON_CHEVRON_DOWN;
				const char *tip = collapsed ? "Expand HOGG"
					: "Collapse HOGG";
				if (gui_icon_button(app, icon, tip, 1)) {
					gui_keys_toggle(&app->draft_collapsed,
						row->archive);
					table->dirty = 1;
				}
			} else {
				label(app, "");
			}
			struct nk_rect bounds = nk_widget_bounds(ctx);
			label(app, row->name);
			char caption[1200];
			SDL_snprintf(caption, sizeof(caption), "%s: %llu files",
				row->name,
				(unsigned long long)row->member_count);
			gui_tooltip(app, bounds, caption);
			if (!destination)
				continue;
			SDL_snprintf(caption, sizeof(caption),
				"Add or replace files in %s", row->name);
			if (gui_icon_button(app, GUI_ICON_ADD_FILE, caption,
				!app->busy))
				open_destination_picker(app, row->group ==
					DRAFT_HOGG ? PUBLISHER_ASSET
					: PUBLISHER_LOOSE, row->archive);
			if (row->group == DRAFT_HOGG) {
				SDL_snprintf(caption, sizeof(caption),
					"Remove HOGG %s from draft",
					row->archive);
				if (gui_icon_button(app, GUI_ICON_MINUS,
					caption, !app->busy))
					remove_hogg(app, row->archive);
			} else {
				label(app, "");
			}
			continue;
		}
		nk_layout_row_template_begin(ctx, row_height(app));
		nk_layout_row_template_push_static(ctx, row_height(app));
		nk_layout_row_template_push_dynamic(ctx);
		nk_layout_row_template_push_static(ctx, 82 * app->render.scale);
		nk_layout_row_template_push_static(ctx, row_height(app));
		nk_layout_row_template_end(ctx);
		nk_spacing(ctx, 1);
		int selected = gui_keys_contains(&files->selected, row->key);
		if (row->removed || row->metadata)
			selected = files->focus &&
				!strcmp(files->focus, row->key);
		int bold = row->changed && app->render.bold_font &&
			nk_style_push_font(ctx, &app->render.bold_font->handle);
		const char *title = display_name(row);
		char *name = publisher_gui_display_text(&app->render, title);
		struct nk_rect bounds = nk_widget_bounds(ctx);
		if (nk_selectable_label(ctx, name ? name : "", NK_TEXT_LEFT,
			&selected))
			choose_row(app, files, row, REGION_DRAFT);
		const struct nk_user_font *font = ctx->style.font;
		float text_width = font->width(font->userdata, font->height,
			name ? name : title, (int)strlen(name ? name : title));
		if (bold)
			nk_style_pop_font(ctx);
		if (text_width > bounds.w -
			ctx->style.selectable.padding.x * 2)
			gui_tooltip(app, bounds, name ? name : title);
		SDL_free(name);
		label(app, row->detail ? row->detail : "");
		if (row->removed || row->metadata) {
			label(app, "");
		} else {
			char caption[1200];
			SDL_snprintf(caption, sizeof(caption),
				"Remove %s from draft", title);
			if (gui_icon_button(app, GUI_ICON_REMOVE_FILE, caption,
				!app->busy)) {
				gui_request request = {};
				request.command = GUI_REMOVE;
				request.name = row->name;
				submit(app, &request);
			}
		}
	}
	gui_list_view_end(app, &list);
}

void add_basket(gui_app *app)
{
	if (app->busy || !app->pending_files.count)
		return;
	gui_request request = {};
	request.command = GUI_ADD;
	request.additions = app->pending_files.items;
	request.addition_count = app->pending_files.count;
	if (submit(app, &request)) {
		gui_additions_clear(&app->pending_files);
		app->modal = MODAL_NONE;
	}
}

void select_added(gui_app *app)
{
	gui_keys *keys = &app->picker_table.selected;
	if (app->busy || !keys->count)
		return;
	gui_selection_request *items = (gui_selection_request *)calloc(
		keys->count, sizeof(*items));
	if (!items)
		return;
	size_t count = 0;
	for (size_t i = 0; i < keys->count; ++i) {
		const publisher_repository_version *item =
			picker_version(app, keys->items[i]);
		if (!item)
			continue;
		items[count].name = item->name;
		items[count].version = item->version;
		items[count].kind = app->picker_kind;
		items[count].archive = app->picker_kind == PUBLISHER_ASSET
			? app->picker_archive : NULL;
		count++;
	}
	if (count) {
		gui_request request = {};
		request.command = app->picker_kind == PUBLISHER_AUTO
			? GUI_SELECT_BATCH : GUI_SELECT_DESTINATION;
		request.kind = app->picker_kind;
		request.archive = app->picker_kind == PUBLISHER_ASSET
			? app->picker_archive : NULL;
		request.selections = items;
		request.selection_count = count;
		request.repository_pick = true;
		if (submit(app, &request) &&
			app->picker_kind == PUBLISHER_AUTO) {
			picker_clear(app);
			app->modal = MODAL_NONE;
		}
	}
	free(items);
}

void remove_draft(gui_app *app)
{
	gui_keys *keys = &app->draft_table.selected;
	if (app->busy || !keys->count)
		return;
	gui_selection_request *items =
		(gui_selection_request *)calloc(keys->count, sizeof(*items));
	if (!items)
		return;
	for (size_t i = 0; i < keys->count; ++i)
		items[i].name = keys->items[i];
	if (keys->count) {
		gui_request request = {};
		request.command = GUI_REMOVE_BATCH;
		request.selections = items;
		request.selection_count = keys->count;
		submit(app, &request);
	}
	free(items);
}

static void inspect_version(gui_app *app)
{
	if (*app->selected_version) {
		draw_version_id(app, app->selected_version);
		gui_icon_row(app, 1);
		if (gui_icon_button(app, GUI_ICON_COPY,
			    "Copy full version ID", 1))
			SDL_SetClipboardText(app->selected_version);
	}
}

static float release_id_width(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	return nk_window_get_content_region_size(ctx).x -
		ctx->style.window.padding.x * 2 -
		ctx->style.window.scrollbar_size.x - 12;
}

static void cached_header_details(gui_app *app,
	const publisher_file_info *info)
{
	if (info->header_recipe.mode == PUBLISHER_HEADER_NONE) {
		rows(app, 1);
		label(app, "No cached header");
		return;
	}
	char text[120];
	SDL_snprintf(text, sizeof(text), "Cached header: %llu bytes",
		(unsigned long long)info->header_size);
	rows(app, 1);
	label(app, text);
	rows(app, 1);
	switch (info->header_recipe.mode) {
	case PUBLISHER_HEADER_FULL:
		label(app, "Header recipe: Full");
		break;
	case PUBLISHER_HEADER_PREFIX:
		label(app, "Header recipe: Prefix");
		SDL_snprintf(text, sizeof(text), "Prefix length: %llu bytes",
			(unsigned long long)info->header_recipe.prefix_size);
		rows(app, 1);
		label(app, text);
		break;
	case PUBLISHER_HEADER_U32LE:
	case PUBLISHER_HEADER_U32BE:
		label(app, info->header_recipe.mode == PUBLISHER_HEADER_U32LE
			? "Header recipe: U32 little-endian"
			: "Header recipe: U32 big-endian");
		SDL_snprintf(text, sizeof(text), "Adjustment: %+lld bytes",
			(long long)info->header_recipe.adjustment);
		rows(app, 1);
		label(app, text);
		break;
	default:
		label(app, "Header recipe unavailable");
		break;
	}
	rows(app, 1);
	label(app, "Cached header SHA256");
	draw_digest(app, info->header_sha256);
	if (action_row(app, GUI_ICON_COPY, "Copy cached header SHA256") &&
		info->header_sha256)
		SDL_SetClipboardText(info->header_sha256);
}

static const publisher_file_info *version_details(const gui_app *app,
	const gui_row *row, gui_version_scope scope)
{
	const gui_snapshot *snapshot = app->snapshot;
	if (snapshot->version_scope != scope || !row->version ||
		!snapshot->inspected_name || !snapshot->inspected_version_id ||
		strcmp(snapshot->inspected_name, row->name) ||
		strcmp(snapshot->inspected_version_id, row->version))
		return nullptr;
	return publisher_version_info(snapshot->inspected_version);
}

void load_version_details(gui_app *app, const gui_row *row,
	gui_version_scope scope)
{
	if (!row || !row->version || !app->snapshot)
		return;
	const char *context = scope == GUI_VERSION_WORKSPACE
		? app->snapshot->workspace : app->snapshot->repository;
	if (!context)
		return;
	int same = app->version_scope == scope &&
		!strcmp(app->version_name, row->name) &&
		!strcmp(app->version_id, row->version) &&
		!strcmp(app->version_repository, context);
	if (same && app->version_error.status != PUBLISHER_OK)
		return;
	if (row->name != app->version_name)
		SDL_strlcpy(app->version_name, row->name,
			sizeof(app->version_name));
	if (row->version != app->version_id)
		SDL_strlcpy(app->version_id, row->version,
			sizeof(app->version_id));
	SDL_strlcpy(app->version_repository, context,
		sizeof(app->version_repository));
	app->version_scope = scope;
	app->version_error = {};
	if (version_details(app, row, scope))
		return;
	if (app->busy)
		return;
	gui_request request = {};
	request.command = GUI_VERSION;
	request.name = row->name;
	request.version = row->version;
	request.version_scope = scope;
	app->version_loading = submit(app, &request);
}

static void repository_details(gui_app *app, const gui_row *row)
{
	struct nk_context *ctx = &app->render.context;
	int same = !strcmp(app->version_name, row->name) &&
		!strcmp(app->version_id, row->version) &&
		app->version_scope == GUI_VERSION_ACTIVE &&
		app->snapshot->repository &&
		!strcmp(app->version_repository, app->snapshot->repository);
	int loading = same && app->version_loading;
	int failed = same && app->version_error.status != PUBLISHER_OK;
	rows(app, 1);
	label(app, row->name);
	if (app->snapshot->pack_view && app->snapshot->pack_view->packed) {
		rows(app, 1);
		if (retired_row(row))
			nk_label_colored(ctx, pack_status_text(row),
				NK_TEXT_LEFT, retired_color);
		else
			label(app, pack_status_text(row));
		if (!row->group && row->wip &&
			row->pack_status == PX_PACK_AVAILABLE &&
			action_row(app, GUI_ICON_CHECK, "Promote version...",
				GUI_ACTION_PRIMARY, !app->busy))
			open_pack_review(app, PX_PACK_PROMOTE, row->version);
		if (!row->group && row->pack_status == PX_PACK_AVAILABLE &&
			action_row(app, GUI_ICON_REMOVE_FILE,
				"Retire version...", GUI_ACTION_DANGER,
				!app->busy))
			open_pack_review(app, PX_PACK_RETIRE, row->version);
		if (!row->group && row->pack_status == PX_PACK_RETIRED &&
			action_row(app, GUI_ICON_RETRY, "Restore version...",
				GUI_ACTION_NORMAL, !app->busy))
			open_pack_review(app, PX_PACK_RESTORE, row->version);
	}
	if (loading) {
		rows(app, 1);
		label(app, "Loading version details...");
	} else if (failed) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->version_error.message);
		if (action_row(app, GUI_ICON_RETRY, "Retry version details",
			GUI_ACTION_NORMAL, !app->busy)) {
			app->version_error = {};
			load_version_details(app, row);
		}
	}
	draw_version_id(app, row->version);
	char date[100];
	added_date(row->last_added_unix_ms, date);
	rows(app, 1);
	label(app, date);
	if (action_row(app, GUI_ICON_COPY, "Copy full version ID"))
		SDL_SetClipboardText(row->version);
	const publisher_file_info *info =
		version_details(app, row, GUI_VERSION_ACTIVE);
	if (info) {
		char size[120];
		SDL_snprintf(size, sizeof(size),
			"Size: %llu bytes; stored: %llu bytes",
			(unsigned long long)info->size,
			(unsigned long long)info->stored_size);
		rows(app, 1);
		label(app, size);
		rows(app, 1);
		label(app, info->encoding == PUBLISHER_ZLIB ? "Encoding: zlib"
			: "Encoding: raw");
		cached_header_details(app, info);
		rows(app, 1);
		label(app, "SHA256");
		draw_digest(app, info->sha256);
		rows(app, 1);
		label(app, "Logical MD5");
		rows(app, 1);
		label(app, info->logical_md5);
	} else if (!loading && !failed) {
		if (action_row(app, GUI_ICON_DETAILS, "Load version details",
			GUI_ACTION_NORMAL, !app->busy)) {
			load_version_details(app, row);
		}
	}
	if (app->modal == MODAL_DETAILS) {
		if (action_row(app, GUI_ICON_CLOSE, "Close"))
			app->modal = MODAL_NONE;
	}
}

static void draft_version_metadata(gui_app *app, const gui_row *row)
{
	if (!row->version || row->metadata)
		return;
	struct nk_context *ctx = &app->render.context;
	int same = app->version_scope == GUI_VERSION_WORKSPACE &&
		!strcmp(app->version_name, row->name) &&
		!strcmp(app->version_id, row->version) &&
		app->snapshot->workspace && !strcmp(app->version_repository,
			app->snapshot->workspace);
	if (same && app->version_loading) {
		rows(app, 1);
		label(app, "Loading version details...");
		return;
	}
	if (same && app->version_error.status != PUBLISHER_OK) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->version_error.message);
		if (action_row(app, GUI_ICON_RETRY, "Retry version details",
			GUI_ACTION_NORMAL, !app->busy)) {
			app->version_error = {};
			load_version_details(app, row, GUI_VERSION_WORKSPACE);
		}
		return;
	}
	const publisher_file_info *info =
		version_details(app, row, GUI_VERSION_WORKSPACE);
	if (!info) {
		if (action_row(app, GUI_ICON_DETAILS, "Load version details",
			GUI_ACTION_NORMAL, !app->busy))
			load_version_details(app, row, GUI_VERSION_WORKSPACE);
		return;
	}
	char size[120];
	SDL_snprintf(size, sizeof(size), "Size: %llu bytes; stored: %llu bytes",
		(unsigned long long)info->size,
		(unsigned long long)info->stored_size);
	rows(app, 1);
	label(app, size);
	rows(app, 1);
	label(app, info->encoding == PUBLISHER_ZLIB
		? "Encoding: zlib" : "Encoding: raw");
	cached_header_details(app, info);
}

static void draft_placement(gui_app *app, const gui_row *row)
{
	struct nk_context *ctx = &app->render.context;
	int current = app->selected_kind;
	rows(app, 2);
	if (nk_option_label(ctx, "Install in HOGG",
		current == PUBLISHER_ASSET) && current != PUBLISHER_ASSET)
		app->selected_kind = PUBLISHER_ASSET;
	if (nk_option_label(ctx, "Install loose", current == PUBLISHER_LOOSE) &&
		current != PUBLISHER_LOOSE)
		app->selected_kind = PUBLISHER_LOOSE;
	if (app->selected_kind != current)
		app->placement_dirty = 1;
	if (app->selected_kind == PUBLISHER_ASSET) {
		char before[sizeof(app->selected_archive)];
		memcpy(before, app->selected_archive, sizeof(before));
		field(app, "Archive (optional)",
			"Destination ending in .hogg. Blank keeps or defaults "
			"the archive.", app->selected_archive,
			sizeof(app->selected_archive));
		if (strcmp(before, app->selected_archive))
			app->placement_dirty = 1;
	}
	if (action_row(app, GUI_ICON_CHECK, "Apply placement",
		GUI_ACTION_PRIMARY, !app->busy)) {
		gui_request request = {};
		request.command = GUI_SELECT;
		request.name = row->name;
		request.version = row->version;
		request.kind = (publisher_file_kind)app->selected_kind;
		request.archive = request.kind == PUBLISHER_ASSET &&
			*app->selected_archive ? app->selected_archive : NULL;
		submit(app, &request);
	}
}

void draw_inspector(gui_app *app)
{
	if (app->modal != MODAL_NONE && app->modal != MODAL_DETAILS)
		return;
	struct nk_context *ctx = &app->render.context;
	if (app->inspector_region == REGION_RELEASES)
		return;
	gui_table *table = active_table(app, app->inspector_region);
	const gui_row *row = table ? focused_row(table) : NULL;
	if (!row) {
		rows(app, 1);
		nk_label(ctx, "Select an item for details.", NK_TEXT_LEFT);
		if (app->modal == MODAL_DETAILS) {
			if (action_row(app, GUI_ICON_CLOSE, "Close"))
				app->modal = MODAL_NONE;
		}
		return;
	}
	if (app->inspector_region == REGION_ADDED) {
		repository_details(app, row);
		return;
	}
	int changed = app->bound_kind != row->kind ||
		strcmp(app->bound_version, row->version ? row->version : "") ||
		strcmp(app->bound_archive, row->archive ? row->archive : "");
	if (!app->inspector_key || (changed && !app->placement_dirty)) {
		free(app->inspector_key);
		app->inspector_key = NULL;
		remember_focus(app, table, row, app->inspector_region);
	} else if (changed) {
		app->placement_stale = 1;
	}
	if (app->inspector_region == REGION_CHANNELS) {
		rows(app, 1);
		label(app, row->name);
		rows(app, 1);
		label(app, row->detail);
		if (action_row(app, GUI_ICON_CLOSE, "Close"))
			app->modal = MODAL_NONE;
		return;
	}
	rows(app, 1);
	label(app, display_name(row));
	if (!row->metadata) {
		rows(app, 1);
		if (row->kind == PUBLISHER_ASSET && row->archive) {
			char destination[1100];
			SDL_snprintf(destination, sizeof(destination),
				"Asset in %s", row->archive);
			label(app, destination);
		} else {
			label(app, row->kind == PUBLISHER_ASSET
				? "Asset" : "Loose file");
		}
	}
	draft_version_metadata(app, row);
	inspect_version(app);
	if (row->before_version) {
		rows(app, 1);
		nk_label(ctx, "Baseline version", NK_TEXT_LEFT);
		rows(app, 1);
		label(app, row->before_version);
		gui_icon_row(app, 1);
		if (gui_icon_button(app, GUI_ICON_COPY,
			    "Copy baseline version ID", 1))
			SDL_SetClipboardText(row->before_version);
	}
	if (app->placement_stale) {
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx,
			"The draft reference changed. Reload details "
			"before applying placement; your edits are retained.");
		gui_icon_row(app, 1);
		if (gui_icon_button(app, GUI_ICON_REFRESH,
			    "Reload details; discard placement edits", 1)) {
			app->placement_dirty = 0;
			free(app->inspector_key);
			app->inspector_key = NULL;
		}
		if (app->modal == MODAL_DETAILS) {
			if (action_row(app, GUI_ICON_CLOSE, "Close"))
				app->modal = MODAL_NONE;
		}
		return;
	}
	if (row->metadata) {
		rows(app, 1);
		label(app, "Workspace metadata change");
		if (!strcmp(row->name, "(launch settings)")) {
			gui_icon_row(app, 1);
			if (gui_icon_button(app, GUI_ICON_SETTINGS,
				    "Edit launch settings", 1))
				focus_run_command(app);
		}
	} else if (row->removed) {
		rows(app, 1);
		nk_label(ctx, "Removed from this draft", NK_TEXT_LEFT);
	} else if (app->inspector_region == REGION_DRAFT) {
		draft_placement(app, row);
	}
	if (app->modal == MODAL_DETAILS) {
		if (action_row(app, GUI_ICON_CLOSE, "Close"))
			app->modal = MODAL_NONE;
	}
}

static void selection_summary(gui_app *app, gui_table *table)
{
	size_t count = 0;
	const char **keys = visible_keys(table == &app->draft_table
		? &app->draft_groups : table, &count);
	size_t hidden = gui_keys_hidden(&table->selected, keys, count);
	free(keys);
	char text[140];
	SDL_snprintf(text, sizeof(text),
		"%llu shown; %llu selected (%llu hidden)",
		(unsigned long long)count,
		(unsigned long long)table->selected.count,
		(unsigned long long)hidden);
	rows(app, 1);
	label(app, text);
}

static void focus_list_row(gui_app *app, const char *identity, size_t row,
	float item_height)
{
	struct nk_context *ctx = &app->render.context;
	const struct nk_style_window *style = &ctx->style.window;
	int spacing = (int)style->spacing.y;
	int stride = (int)item_height + spacing;
	float height = nk_widget_bounds(ctx).h - style->scrollbar_size.y -
		2 * style->group_border - style->group_padding.y;
	size_t visible = (size_t)fmaxf(1, (height + spacing) / stride);
	nk_uint x = 0, y = 0;
	nk_group_get_scroll(ctx, identity, &x, &y);
	size_t first = y / stride;
	if (row < first)
		nk_group_set_scroll(ctx, identity, x, (nk_uint)(row * stride));
	else if (row - first >= visible)
		nk_group_set_scroll(ctx, identity, x,
			(nk_uint)((row - visible + 1) * stride));
}

static int repository_date(gui_app *app, const gui_row *row, int *focused)
{
	struct nk_context *ctx = &app->render.context;
	char date[100];
	added_date(row->last_added_unix_ms, date);
	const px_pack_view *view = app->snapshot->pack_view;
	if (!view || !view->packed)
		return nk_selectable_label(ctx, date, NK_TEXT_LEFT, focused);
	char text[132];
	SDL_snprintf(text, sizeof(text), "%s  %s", pack_status_text(row), date);
	if (!retired_row(row))
		return nk_selectable_label(ctx, text, NK_TEXT_LEFT, focused);
	struct nk_style_selectable original = ctx->style.selectable;
	ctx->style.selectable.text_normal = retired_color;
	ctx->style.selectable.text_hover = retired_color;
	ctx->style.selectable.text_pressed = retired_color;
	ctx->style.selectable.text_normal_active = retired_color;
	ctx->style.selectable.text_hover_active = retired_color;
	ctx->style.selectable.text_pressed_active = retired_color;
	int selected = nk_selectable_label(ctx, text, NK_TEXT_LEFT, focused);
	ctx->style.selectable = original;
	return selected;
}

void draw_repository(gui_app *app, float height, int choosing)
{
	struct nk_context *ctx = &app->render.context;
	gui_table *table = choosing ? &app->picker_table : &app->added_table;
	gui_keys *expanded = choosing ? &app->picker_expanded
		: &app->repository_expanded;
	if (app->snapshot->inventory_error.status != PUBLISHER_OK) {
		rows(app, 1);
		label(app, "File repository unavailable");
		nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
		nk_label_wrap(ctx, app->snapshot->inventory_error.message);
		return;
	}
	table_filter(app, table);
	repository_rows(app, table, expanded);
	float unit = row_height(app) + ctx->style.window.spacing.y;
	nk_layout_row_dynamic(ctx, height > unit ? height : unit, 1);
	const char *identity = choosing ? "picker-version-rows"
		: "repository-version-rows";
	if (table->scroll_focus && table->focus) {
		for (size_t i = 0; i < table->count; ++i) {
			if (table->rows[i].part ||
				strcmp(table->rows[i].key, table->focus))
				continue;
			focus_list_row(app, identity, i, row_height(app));
			break;
		}
		table->scroll_focus = 0;
	}
	struct nk_list_view list = {};
	if (!nk_list_view_begin(ctx, &list, identity,
		NK_WINDOW_BORDER, (int)row_height(app), (int)table->count))
		return;
	for (int i = list.begin; i < list.end; ++i) {
		gui_row *row = table->rows + i;
		/* Picker continuations have no controls. Give the complete
		 * fingerprint half the full row width at the minimum window.
		 */
		if (choosing && row->part) {
			char half[65];
			memcpy(half, row->version + (row->part - 1) * 64, 64);
			half[64] = 0;
			rows(app, 1);
			label(app, half);
			continue;
		}
		nk_layout_row_template_begin(ctx, row_height(app));
		nk_layout_row_template_push_static(ctx, row_height(app));
		if (choosing)
			nk_layout_row_template_push_static(ctx,
				row_height(app));
		nk_layout_row_template_push_dynamic(ctx);
		nk_layout_row_template_push_static(ctx, row_height(app));
		nk_layout_row_template_end(ctx);
		if (row->group) {
			int open = gui_keys_contains(expanded, row->name);
			if (gui_icon_button(app, open ? GUI_ICON_CHEVRON_DOWN
					: GUI_ICON_CHEVRON_RIGHT,
				    open ? "Collapse file versions"
					 : "Expand file versions", 1)) {
				gui_keys_toggle(expanded, row->name);
				table->dirty = 1;
			}
			if (choosing) {
				int selected = gui_keys_contains(
					&table->selected, row->name);
				if (gui_checkbox(app, "", &selected))
					gui_keys_toggle(&table->selected,
						row->name);
			}
			int focused = table->focus &&
				!strcmp(table->focus, row->key);
			char *name = publisher_gui_display_text(&app->render,
				row->name);
			if (nk_selectable_label(ctx, name ? name : "",
				NK_TEXT_LEFT, &focused)) {
				if (choosing)
					gui_keys_toggle(&table->selected,
						row->name);
				else
					remember_focus(app, table, row,
						REGION_ADDED);
			}
			SDL_free(name);
			nk_label(ctx, "", NK_TEXT_LEFT);
		} else if (row->part) {
			nk_spacing(ctx, choosing ? 2 : 1);
			char half[65];
			memcpy(half, row->version + (row->part - 1) * 64, 64);
			half[64] = 0;
			if (retired_row(row))
				nk_label_colored(ctx, half, NK_TEXT_LEFT,
					retired_color);
			else
				label(app, half);
			nk_label(ctx, "", NK_TEXT_LEFT);
		} else {
			nk_spacing(ctx, 1);
			if (choosing) {
				const publisher_repository_version *chosen =
					picker_version(app, row->name);
				int selected = chosen &&
					!strcmp(chosen->version, row->version);
				if (nk_option_label(ctx, "", selected) &&
					!selected)
					picker_choose(app, row);
			}
			int focused = table->focus &&
				!strcmp(table->focus, row->key);
			if (repository_date(app, row, &focused) && !choosing)
				remember_focus(app, table, row, REGION_ADDED);
			if (gui_icon_button(app, GUI_ICON_COPY,
				    "Copy full version ID", 1))
				SDL_SetClipboardText(row->version);
		}
	}
	gui_list_view_end(app, &list);
}

static void empty_state(gui_app *app, float height, const char *title,
	const char *description, const char *action, gui_modal modal)
{
	struct nk_context *ctx = &app->render.context;
	float scale = app->render.scale;
	float available = nk_window_get_content_region_size(ctx).x;
	float width = available < 540 * scale ? available : 540 * scale;
	float x = (available - width) / 2;
	float unit = row_height(app) + ctx->style.window.spacing.y;
	float top = height > unit * 6 ? (height - unit * 6) / 2 : 0;
	nk_layout_space_begin(ctx, NK_STATIC, height, 3);
	nk_layout_space_push(ctx, nk_rect(x, top, width, unit));
	nk_label(ctx, title, NK_TEXT_CENTERED);
	nk_layout_space_push(ctx, nk_rect(x, top + unit, width, unit * 3));
	nk_label_wrap(ctx, description);
	float button = width < 240 * scale ? width : 240 * scale;
	nk_layout_space_push(ctx, nk_rect((available - button) / 2,
		top + unit * 4, button, row_height(app)));
	if (gui_toolbar_button(app, GUI_ICON_PLUS, action,
		GUI_ACTION_PRIMARY, !app->busy))
		open_modal(app, modal);
	nk_layout_space_end(ctx);
}

void draw_files(gui_app *app, float height)
{
	struct nk_context *ctx = &app->render.context;
	if (app->snapshot->repositories &&
		!publisher_repository_connections_count(
			app->snapshot->repositories)) {
		empty_state(app, height, "No file repositories yet",
			"A file repository stores exact versions "
			"of your files. "
			"Create one before adding files, then select stored "
			"versions when you create a release.",
			"Create file repo", MODAL_NEW_REPOSITORY);
		return;
	}
	draw_repository_selector(app);
	const char *actions[] = {"Add files...", "New file repo...",
		"Refresh file repository"};
	gui_toolbar_row(app, actions, 3, 2);
	if (gui_toolbar_button(app, GUI_ICON_ADD_FILE, actions[0],
		GUI_ACTION_PRIMARY, !app->busy && !app->dialog,
		"Close the file chooser before adding more files."))
		browse_files(app);
	if (gui_toolbar_button(app, GUI_ICON_FOLDER, actions[1],
		GUI_ACTION_NORMAL, !app->busy))
		open_modal(app, MODAL_NEW_REPOSITORY);
	nk_spacing(ctx, 1);
	if (gui_toolbar_button(app, GUI_ICON_REFRESH, actions[2],
		GUI_ACTION_QUIET, !app->busy))
		command(app, GUI_REFRESH);
	bool packed = app->snapshot->pack_view &&
		app->snapshot->pack_view->packed;
	if (packed) {
		const char *maintenance[] = {"Pack pending versions",
			"Consolidate", "WIP only"};
		gui_toolbar_row(app, maintenance, 3);
		if (gui_toolbar_button(app, GUI_ICON_BASKET, maintenance[0],
			GUI_ACTION_NORMAL, !app->busy &&
				app->snapshot->pending_pack_count > 0,
			"No pending versions to pack."))
			open_pack_review(app, PX_PACK_SEAL);
		if (gui_toolbar_button(app, GUI_ICON_SETTINGS, maintenance[1],
			GUI_ACTION_NORMAL, !app->busy))
			open_pack_review(app, PX_PACK_CONSOLIDATE);
		gui_checkbox(app, maintenance[2], &app->wip_only);
	}
	float scale = app->render.scale;
	float width = nk_window_get_content_region_size(ctx).x;
	int wide = width >= 1100 * scale;
	float details_width = wide ? 300 * scale : 0;
	float table_width = width - details_width - (wide ? 8 * scale : 0);
	float unit = row_height(app) + ctx->style.window.spacing.y;
	float remaining = height - unit * (packed ? 3 : 2) - 8 * scale;
	float inventory_height = wide ? remaining : remaining * 0.55f;
	nk_layout_row_begin(ctx, NK_STATIC, inventory_height, wide ? 2 : 1);
	nk_layout_row_push(ctx, table_width);
	if (nk_group_begin(ctx, "file-inventory", 0)) {
		draw_repository(app, inventory_height - unit - 8 * scale, 0);
		gui_group_end(app);
	}
	if (wide) {
		nk_layout_row_push(ctx, details_width);
		if (nk_group_begin(ctx, "file-details", NK_WINDOW_BORDER)) {
			draw_inspector(app);
			gui_group_end(app);
		}
	}
	nk_layout_row_end(ctx);
	if (!wide) {
		nk_layout_row_dynamic(ctx, remaining - inventory_height, 1);
		if (nk_group_begin(ctx, "file-details", NK_WINDOW_BORDER)) {
			draw_inspector(app);
			gui_group_end(app);
		}
	}
}

void focus_run_command(gui_app *app)
{
	struct nk_context *ctx = &app->render.context;
	if (ctx->current)
		nk_edit_unfocus(ctx);
	app->modal = MODAL_NONE;
	app->tab = GUI_TAB_DRAFT;
	app->focus_region = REGION_DRAFT;
	app->inspector_region = REGION_DRAFT;
	app->editor_target = -1;
	app->editor_active = 0;
	app->focus_filter = 0;
	app->focus_launch = 1;
}

void draw_draft(gui_app *app, float height)
{
	struct nk_context *ctx = &app->render.context;
	if (app->snapshot->has_draft == 0) {
		empty_state(app, height, "No draft release yet",
			"A release selects exact file versions and describes "
			"how they belong in a game installation. Create a "
			"draft to start from an existing release or choose "
			"stored files.",
			"Create release", MODAL_NEW_RELEASE);
		return;
	}
	if (app->snapshot->has_draft < 0 || !app->snapshot->selections ||
		!app->snapshot->changes) {
		rows(app, 1);
		nk_label(ctx, "Draft view unavailable. Refresh to retry.",
			NK_TEXT_LEFT);
		gui_icon_row(app, 1);
		if (gui_icon_button(app, GUI_ICON_REFRESH,
			    "Refresh workspace (F5)", !app->busy))
			command(app, GUI_REFRESH);
		return;
	}
	float scale = app->render.scale;
	float width = nk_window_get_content_region_size(ctx).x;
	int wide = width >= 1100 * scale;
	const char *actions[] = {"New release...", "Add HOGG..."};
	float action_width = gui_toolbar_width(app, actions[0]) +
		gui_toolbar_width(app, actions[1]) +
		gui_toolbar_width(app, "Publish release...");
	bool compact = !wide && width >= action_width + 150 * scale;
	nk_layout_row_template_begin(ctx, row_height(app) * 1.3f);
	nk_layout_row_template_push_dynamic(ctx);
	if (compact) {
		nk_layout_row_template_push_static(ctx,
			gui_toolbar_width(app, actions[0]));
		nk_layout_row_template_push_static(ctx,
			gui_toolbar_width(app, actions[1]));
	}
	nk_layout_row_template_push_static(ctx,
		gui_toolbar_width(app, "Publish release..."));
	nk_layout_row_template_end(ctx);
	if (*app->snapshot->editing_release) {
		char title[80];
		SDL_snprintf(title, sizeof(title), "Editing %s",
			app->snapshot->editing_release);
		struct nk_rect bounds = nk_widget_bounds(ctx);
		label(app, title);
		gui_tooltip(app, bounds, title);
	} else {
		label(app, "Draft release");
	}
	if (!compact) {
		if (gui_toolbar_button(app, GUI_ICON_REVIEW,
			"Publish release...", GUI_ACTION_PRIMARY, !app->busy))
			open_modal(app, MODAL_REVIEW);
		gui_toolbar_row(app, actions, 2);
	}
	if (gui_toolbar_button(app, GUI_ICON_PLUS, actions[0],
		GUI_ACTION_NORMAL, !app->busy))
		open_modal(app, MODAL_NEW_RELEASE);
	if (gui_toolbar_button(app, GUI_ICON_ADD_FILE, actions[1],
		GUI_ACTION_NORMAL, !app->busy))
		open_modal(app, MODAL_ADD_HOGG);
	if (compact && gui_toolbar_button(app, GUI_ICON_REVIEW,
		"Publish release...", GUI_ACTION_PRIMARY, !app->busy))
		open_modal(app, MODAL_REVIEW);
	float run_height = gui_run_command(app, height * 0.4f);
	table_filter(app, &app->draft_table);
	draft_rows(app);
	draft_group_rows(app);
	selection_summary(app, &app->draft_table);
	float unit = row_height(app) + ctx->style.window.spacing.y;
	float remaining = height - unit * (compact ? 3 : 4) - run_height -
		row_height(app) * 0.3f - 8 * scale;
	int details = wide || app->draft_table.focus;
	float inventory_height = wide || !details ? remaining
		: remaining * 0.6f;
	nk_layout_row_begin(ctx, NK_STATIC, inventory_height, wide ? 2 : 1);
	nk_layout_row_push(ctx, wide ? width - 310 * scale : width);
	if (nk_group_begin(ctx, "draft-inventory", 0)) {
		draw_grouped_draft(app, inventory_height - 8 * scale,
			"draft-rows");
		gui_group_end(app);
	}
	if (wide) {
		nk_layout_row_push(ctx, 300 * scale);
		if (nk_group_begin(ctx, "draft-details", NK_WINDOW_BORDER)) {
			draw_inspector(app);
			gui_group_end(app);
		}
	}
	nk_layout_row_end(ctx);
	if (!wide && details) {
		nk_layout_row_dynamic(ctx, remaining - inventory_height, 1);
		if (nk_group_begin(ctx, "draft-details", NK_WINDOW_BORDER)) {
			draw_inspector(app);
			gui_group_end(app);
		}
	}
}

static int release_name_lines(gui_app *app, const char *text, float width)
{
	int lines = 0;
	for (size_t offset = 0, size = strlen(text); offset < size; ++lines)
		offset += digest_chunk(app, text + offset, size - offset,
			width);
	return lines ? lines : 1;
}

static void release_cell_text(gui_app *app, struct nk_rect bounds,
	const char *text, struct nk_color color)
{
	struct nk_context *ctx = &app->render.context;
	float unit = row_height(app) + ctx->style.window.spacing.y;
	bounds.y += (row_height(app) - ctx->style.font->height) / 2;
	float bottom = bounds.y + bounds.h;
	bounds.h = ctx->style.font->height;
	for (size_t offset = 0, size = strlen(text); offset < size &&
		bounds.y + bounds.h <= bottom; bounds.y += unit) {
		size_t count = digest_chunk(app, text + offset, size - offset,
			bounds.w);
		nk_draw_text(nk_window_get_canvas(ctx), bounds, text + offset,
			(int)count, ctx->style.font, nk_rgba(0, 0, 0, 0),
			color);
		offset += count;
	}
}

/* The snapshot remains authoritative until the selected target is saved.
	* Bind the open popup to its channel, since virtual list scrolling can
	* change Nuklear's per-frame combo indices. */
static void channel_release_cell(gui_app *app, const gui_row *row)
{
	struct nk_context *ctx = &app->render.context;
	struct nk_rect bounds = nk_widget_bounds(ctx);
	const char *const *releases =
		publisher_strings_data(app->snapshot->releases);
	size_t count = publisher_strings_count(app->snapshot->releases);
	const char *reason = !app->snapshot->releases
		? "Refresh the release list before assigning a channel."
		: "Publish a release before assigning a channel.";
	int available = !app->busy && count;
	int width = 0, height = 0;
	SDL_GetRenderOutputSize(app->render.renderer, &width, &height);
	float margin = 8 * app->render.scale;
	float popup_height = height - bounds.y - bounds.h - margin;
	if (popup_height > 240 * app->render.scale)
		popup_height = 240 * app->render.scale;
	float popup_width = bounds.w;
	if (popup_width > width - bounds.x - margin)
		popup_width = width - bounds.x - margin;
	float minimum_height = row_height(app) +
		ctx->style.window.padding.y * 2 + margin;
	if (available && (popup_width <= 0 || popup_height < minimum_height)) {
		available = 0;
		reason = "Scroll this channel into view to choose a release.";
	}
	struct nk_style_combo saved = ctx->style.combo;
	ctx->style.combo.sym_normal = NK_SYMBOL_NONE;
	ctx->style.combo.sym_hover = NK_SYMBOL_NONE;
	ctx->style.combo.sym_active = NK_SYMBOL_NONE;
	const char *chosen = NULL;
	if (!available) {
		struct nk_style_button style = ctx->style.button;
		style.normal = saved.normal;
		style.hover = saved.hover;
		style.active = saved.active;
		gui_button_styled(app, &style, "", 0, reason);
	} else {
		int was_open = ctx->current->popup.active &&
			ctx->current->popup.type == NK_PANEL_COMBO;
		int open = gui_combo_begin_label(app, "",
			nk_vec2(popup_width, popup_height));
		ctx->style.combo = saved;
		if (open) {
			if (was_open && strcmp(app->channel_popup, row->key)) {
				nk_combo_close(ctx);
			} else {
				SDL_strlcpy(app->channel_popup, row->key,
					sizeof(app->channel_popup));
				remember_focus(app, &app->channels_table, row,
					REGION_CHANNELS);
				struct nk_vec2 size =
					nk_window_get_content_region_size(ctx);
				float content = size.x -
					ctx->style.selectable.padding.x * 2;
				float unit = row_height(app) +
					ctx->style.window.spacing.y;
				for (size_t i = 0; i < count; ++i) {
					const char *name = releases[i];
					int lines = release_name_lines(app,
						name, content);
					float height = unit * lines -
						ctx->style.window.spacing.y;
					nk_layout_row_dynamic(ctx, height, 1);
					struct nk_rect item =
						nk_widget_bounds(ctx);
					int selected = !strcmp(row->detail,
						name);
					if (nk_selectable_label(ctx, " ",
						NK_TEXT_LEFT, &selected)) {
						chosen = name;
						nk_combo_close(ctx);
					}
					const struct nk_style_selectable *style;
					style = &ctx->style.selectable;
					item.x += style->padding.x;
					item.w -= style->padding.x * 2;
					release_cell_text(app, item, name,
						style->text_normal);
				}
			}
			gui_combo_end(app);
		}
	}
	ctx->style.combo = saved;
	struct nk_color color = saved.label_normal;
	float factor = saved.color_factor;
	if (!available && !ctx->current->widgets_disabled)
		factor = saved.disabled_factor;
	color.r = (nk_byte)(color.r * factor);
	color.g = (nk_byte)(color.g * factor);
	color.b = (nk_byte)(color.b * factor);
	struct nk_rect text = bounds;
	text.x += saved.content_padding.x;
	text.w -= saved.content_padding.x * 2 + row_height(app);
	release_cell_text(app, text, row->detail, color);
	struct nk_rect arrow = nk_rect(bounds.x + bounds.w - row_height(app),
		bounds.y + (bounds.h - row_height(app)) / 2, row_height(app),
		row_height(app));
	gui_icon_draw(nk_window_get_canvas(ctx), GUI_ICON_CHEVRON_DOWN, arrow,
		color, app->render.scale);
	if (available)
		gui_tooltip(app, bounds,
			"Choose the release this channel points "
			"to. Selecting a release updates the channel.");
	if (chosen && strcmp(chosen, row->detail)) {
		gui_request request = {};
		request.command = GUI_CHANNEL_SET;
		request.name = row->key;
		request.release = chosen;
		submit(app, &request);
	}
}

static void release_list(gui_app *app, gui_table *table, gui_region region,
	float height, const char *identity)
{
	struct nk_context *ctx = &app->render.context;
	int channels = region == REGION_CHANNELS;
	float unit = row_height(app) + ctx->style.window.spacing.y;
	if (channels) {
		nk_layout_row_begin(ctx, NK_DYNAMIC, row_height(app), 2);
		nk_layout_row_push(ctx, 0.35f);
		if (gui_button(app, "Channel"))
			table->sort = 0;
		nk_layout_row_push(ctx, 0.65f);
		if (gui_button(app, "Release"))
			table->sort = 1;
		nk_layout_row_end(ctx);
		height -= unit;
	}
	if (height < unit)
		height = unit;
	float width = release_id_width(app) -
		ctx->style.selectable.padding.x * 2;
	float widths[] = {channels ? width * 0.35f : width, width * 0.65f};
	if (channels)
		widths[1] -= row_height(app) +
			ctx->style.combo.content_padding.x * 2;
	int lines = 1;
	for (size_t i = 0; i < table->count; ++i) {
		int name_lines = release_name_lines(app, table->rows[i].name,
			widths[0]);
		if (name_lines > lines)
			lines = name_lines;
		if (channels) {
			int target_lines = release_name_lines(app,
				table->rows[i].detail, widths[1]);
			if (target_lines > lines)
				lines = target_lines;
		}
	}
	float stride = unit * lines;
	nk_layout_row_dynamic(ctx, height, 1);
	if (table->scroll_focus && table->focus) {
		for (size_t i = 0; i < table->count; ++i) {
			if (strcmp(table->focus, table->rows[i].key))
				continue;
			focus_list_row(app, identity, i, stride -
				ctx->style.window.spacing.y);
			break;
		}
		table->scroll_focus = 0;
	}
	struct nk_list_view list = {};
	if (!nk_list_view_begin(ctx, &list, identity, NK_WINDOW_BORDER,
		(int)(stride - ctx->style.window.spacing.y), (int)table->count))
		return;
	for (int i = list.begin; i < list.end; ++i) {
		gui_row *row = table->rows + i;
		if (channels) {
			nk_layout_row_begin(ctx, NK_DYNAMIC,
				stride - ctx->style.window.spacing.y, 2);
			nk_layout_row_push(ctx, 0.35f);
			struct nk_rect bounds = nk_widget_bounds(ctx);
			int selected = table->focus &&
				!strcmp(table->focus, row->key);
			if (nk_selectable_label(ctx, " ", NK_TEXT_LEFT,
				&selected))
				choose_row(app, table, row, region);
			bounds.x += ctx->style.selectable.padding.x;
			bounds.w -= ctx->style.selectable.padding.x * 2;
			struct nk_color color = selected
				? ctx->style.selectable.text_normal_active
				: ctx->style.selectable.text_normal;
			float factor = ctx->style.selectable.color_factor;
			color.r = (nk_byte)(color.r * factor);
			color.g = (nk_byte)(color.g * factor);
			color.b = (nk_byte)(color.b * factor);
			release_cell_text(app, bounds, row->name, color);
			nk_layout_row_push(ctx, 0.65f);
			channel_release_cell(app, row);
			nk_layout_row_end(ctx);
			continue;
		}
		char *names[] = {
			publisher_gui_display_text(&app->render, row->name),
			channels ? publisher_gui_display_text(&app->render,
				row->detail) : NULL};
		size_t offsets[] = {0, 0};
		int columns = channels ? 2 : 1;
		for (int line = 0; line < lines; ++line) {
			nk_layout_row_begin(ctx, NK_DYNAMIC, row_height(app),
				columns);
			for (int column = 0; column < columns; ++column) {
				nk_layout_row_push(ctx, channels
					? (column ? 0.65f : 0.35f) : 1.0f);
				const char *text = names[column]
					? names[column] + offsets[column] : "";
				if (!*text) {
					label(app, "");
					continue;
				}
				size_t count = digest_chunk(app, text,
					strlen(text), widths[column]);
				char part[65];
				memcpy(part, text, count);
				part[count] = 0;
				int selected = table->focus &&
					!strcmp(table->focus, row->key);
				if (nk_selectable_label(ctx, part, NK_TEXT_LEFT,
					&selected))
					choose_row(app, table, row, region);
				offsets[column] += count;
			}
			nk_layout_row_end(ctx);
		}
		SDL_free(names[0]);
		SDL_free(names[1]);
	}
	gui_list_view_end(app, &list);
}

static void release_rows(gui_app *app, int channels)
{
	gui_table *table =
		channels ? &app->channels_table : &app->releases_table;
	size_t count = channels
		? publisher_channels_count(app->snapshot->channels)
		: publisher_strings_count(app->snapshot->releases);
	if (!need_rows(table, app->snapshot, count, channels))
		return;
	const publisher_channel *channel =
		publisher_channels_data(app->snapshot->channels);
	const char *const *names =
		publisher_strings_data(app->snapshot->releases);
	for (size_t i = 0; i < count; ++i) {
		gui_row row = {};
		row.key = (char *)(channels ? channel[i].name : names[i]);
		row.name = row.key;
		row.detail = channels ? channel[i].release : NULL;
		append_row(table, &row);
	}
	sort_rows(table);
}

static void channel_open(gui_app *app, int create)
{
	app->channel_create = create;
	app->channel_error = {};
	app->channel_name[0] = 0;
	app->channel_release[0] = 0;
	app->channel_before[0] = 0;
	const publisher_channel *channels =
		publisher_channels_data(app->snapshot->channels);
	size_t count = publisher_channels_count(app->snapshot->channels);
	if (!create && count) {
		const publisher_channel *chosen = channels;
		for (size_t i = 0; i < count; ++i)
			if (app->channels_table.focus &&
				!strcmp(channels[i].name,
					app->channels_table.focus))
				chosen = channels + i;
		SDL_strlcpy(app->channel_name, chosen->name,
			sizeof(app->channel_name));
		SDL_strlcpy(app->channel_release, chosen->release,
			sizeof(app->channel_release));
	}
	const char *const *releases =
		publisher_strings_data(app->snapshot->releases);
	count = publisher_strings_count(app->snapshot->releases);
	for (size_t i = 0; i < count; ++i)
		if (app->releases_table.focus && !strcmp(releases[i],
			app->releases_table.focus))
			SDL_strlcpy(app->channel_release, releases[i],
				sizeof(app->channel_release));
	if (!*app->channel_release && count)
		SDL_strlcpy(app->channel_release, releases[0],
			sizeof(app->channel_release));
	if (create)
		gui_channel_display_load(app, NULL);
	open_modal(app, MODAL_CHANNEL);
}

static void channel_display_open(gui_app *app, const char *name)
{
	const publisher_channels *list = app->snapshot->channels;
	const publisher_channel *channels = publisher_channels_data(list);
	for (size_t i = 0; i < publisher_channels_count(list); ++i) {
		if (strcmp(name, channels[i].name))
			continue;
		SDL_strlcpy(app->channel_name, name, sizeof(app->channel_name));
		app->channel_error = {};
		gui_channel_display_load(app, publisher_channels_display(list, i));
		open_modal(app, MODAL_CHANNEL_DISPLAY);
		return;
	}
}

static size_t release_text_chunk(gui_app *app, const char *text,
	size_t length, float width)
{
	const struct nk_user_font *font = app->render.context.style.font;
	size_t high = length > 512 ? 512 : length;
	while (high < length && high &&
		((unsigned char)text[high] & 0xc0) == 0x80)
		high--;
	size_t low = 0;
	while (low < high) {
		size_t middle = low + (high - low + 1) / 2;
		while (middle < high &&
			((unsigned char)text[middle] & 0xc0) == 0x80)
			middle++;
		if (font->width(font->userdata, font->height, text,
			(int)middle) <= width) {
			low = middle;
		} else {
			high = middle - 1;
			while (high &&
				((unsigned char)text[high] & 0xc0) == 0x80)
				high--;
		}
	}
	if (!low && length) {
		nk_rune rune;
		int bytes = nk_utf_decode(text, &rune,
			length > 4 ? 4 : (int)length);
		return bytes > 0 ? (size_t)bytes : 1;
	}
	return low;
}

static publisher_status release_line(gui_app *app,
	gui_release_inspector *cache, gui_release_line_kind kind,
	size_t index, const char *text, float width)
{
	char *display = publisher_gui_display_text(&app->render, text);
	if (!display)
		return PUBLISHER_MEMORY;
	size_t length = strlen(display);
	publisher_status status = PUBLISHER_OK;
	for (size_t offset = 0; status == PUBLISHER_OK;) {
		size_t count = release_text_chunk(app, display + offset,
			length - offset, width);
		status = gui_release_inspector_line_add(cache, kind, index,
			display + offset, count);
		offset += count;
		if (offset == length)
			break;
	}
	SDL_free(display);
	return status;
}

static int release_lines(gui_app *app, const publisher_release_info *info,
	float width)
{
	gui_release_inspector *state = &app->release_inspector;
	if (state->lines_generation == state->loaded_generation &&
		state->lines_font == app->render.context.style.font &&
		state->lines_width == width && state->lines_page == state->page)
		return 1;
	gui_release_inspector cache = {};
	publisher_status status = PUBLISHER_OK;
	if (!state->page) {
		if (!info->entry_count)
			status = release_line(app, &cache,
				GUI_RELEASE_LINE_TEXT,
				0, "No files in this release.", width);
		for (size_t i = 0; status == PUBLISHER_OK &&
			i < info->entry_count; ++i) {
			const publisher_release_entry *entry =
				info->entries + i;
			status = release_line(app, &cache,
				GUI_RELEASE_LINE_DESTINATION, i,
				entry->archive ? entry->archive : "Loose file",
				width);
			if (status == PUBLISHER_OK)
				status = release_line(app, &cache,
					GUI_RELEASE_LINE_VERSION, i,
					entry->version, width);
			if (status == PUBLISHER_OK && i + 1 < info->entry_count)
				status = release_line(app, &cache,
					GUI_RELEASE_LINE_TEXT, i, "", width);
		}
	} else {
		status = release_line(app, &cache, GUI_RELEASE_LINE_TEXT, 0,
			"Entrypoint", width);
		if (status == PUBLISHER_OK)
			status = release_line(app, &cache, info->entrypoint
				? GUI_RELEASE_LINE_ENTRYPOINT
					: GUI_RELEASE_LINE_TEXT,
				0, info->entrypoint ? info->entrypoint
					: "No entrypoint",
				width);
		if (status == PUBLISHER_OK)
			status = release_line(app, &cache,
				GUI_RELEASE_LINE_TEXT,
				0, "Arguments", width);
		if (status == PUBLISHER_OK && !info->run_argument_count)
			status = release_line(app, &cache,
				GUI_RELEASE_LINE_TEXT,
				0, "No run arguments", width);
		for (size_t i = 0; status == PUBLISHER_OK &&
			i < info->run_argument_count; ++i) {
			char *text = NULL;
			SDL_asprintf(&text, "[%llu] %s",
				(unsigned long long)i + 1,
				*info->run_arguments[i] ? info->run_arguments[i]
					: "\"\" (empty)");
			status = text ? release_line(app, &cache,
				GUI_RELEASE_LINE_ARGUMENT, i, text, width)
				: PUBLISHER_MEMORY;
			SDL_free(text);
		}
	}
	if (status != PUBLISHER_OK) {
		gui_release_inspector_lines_clear(&cache);
		return 0;
	}
	if (!state->lines_generation)
		nk_group_set_scroll(&app->render.context,
			"published-release-lines", 0, 0);
	gui_release_inspector_lines_clear(state);
	state->lines = cache.lines;
	state->count = cache.count;
	state->capacity = cache.capacity;
	state->lines_generation = state->loaded_generation;
	state->lines_font = app->render.context.style.font;
	state->lines_width = width;
	state->lines_page = state->page;
	return 1;
}

static void release_json_copy(gui_app *app, const publisher_release_info *info)
{
	publisher_buffer *encoded = NULL;
	publisher_error error = {};
	if (publisher_release_encode(info, &encoded, &error) == PUBLISHER_OK) {
		size_t size = publisher_buffer_size(encoded);
		char *copy = (char *)malloc(size + 1);
		if (copy) {
			memcpy(copy, publisher_buffer_data(encoded), size);
			copy[size] = 0;
			SDL_SetClipboardText(copy);
			free(copy);
		}
	} else {
		message_error(app, &error);
	}
	publisher_buffer_free(&encoded);
}

static const char *release_copy_value(const publisher_release_info *info,
	const gui_release_line *line, const char **tooltip)
{
	switch (line->kind) {
	case GUI_RELEASE_LINE_DESTINATION: {
		const publisher_release_entry *entry =
			info->entries + line->index;
		*tooltip = "Copy destination";
		return entry->kind == PUBLISHER_ASSET
			? entry->archive : "loose";
	}
	case GUI_RELEASE_LINE_VERSION:
		*tooltip = "Copy exact version ID";
		return info->entries[line->index].version;
	case GUI_RELEASE_LINE_ENTRYPOINT:
		*tooltip = "Copy entrypoint";
		return info->entrypoint;
	case GUI_RELEASE_LINE_ARGUMENT:
		*tooltip = "Copy argument";
		return info->run_arguments[line->index];
	default:
		return NULL;
	}
}

static void release_error(gui_app *app, const char *text)
{
	struct nk_context *ctx = &app->render.context;
	float height = nk_window_get_content_region_max(ctx).y -
		nk_widget_bounds(ctx).y - ctx->style.window.group_padding.y;
	if (height <= 0)
		return;
	char *message = publisher_gui_display_text(&app->render, text);
	if (!message)
		return;
	nk_layout_row_dynamic(ctx, height, 1);
	nk_edit_string_zero_terminated(ctx, NK_EDIT_BOX |
		NK_EDIT_READ_ONLY | NK_EDIT_CLIPBOARD |
		NK_EDIT_NO_HORIZONTAL_SCROLL, message,
		(int)strlen(message) + 1, nk_filter_default);
	SDL_free(message);
}

void gui_release_view(gui_app *app, float height)
{
	struct nk_context *ctx = &app->render.context;
	gui_release_inspector *state = &app->release_inspector;
	const publisher_release_info *info = publisher_release_info_get(
		state->manifest);
	if (!state->workspace || !app->snapshot ||
		!app->snapshot->workspace ||
		strcmp(state->workspace, app->snapshot->workspace) ||
		!state->name || (info && strcmp(info->name, state->name)))
		info = NULL;
	int ready = info && state->loaded_generation == state->generation &&
		!state->pending && !state->loading && !state->cancelled &&
		state->error.status == PUBLISHER_OK;
	int loading = state->pending ||
		(state->loading && !state->cancelled);
	int failed = state->cancelled || state->error.status != PUBLISHER_OK;
	float unit = row_height(app) + ctx->style.window.spacing.y;
	if (height < 200 * app->render.scale)
		height = 200 * app->render.scale;
	nk_layout_row_dynamic(ctx, height, 1);
	if (!nk_group_begin(ctx, "published-release-contents",
		NK_WINDOW_BORDER | NK_WINDOW_NO_SCROLLBAR))
		return;
	const char *actions[] = {"Release contents", "Copy full manifest JSON",
		loading ? "Cancel" : "Retry"};
	gui_toolbar_row(app, actions,
		state->name && (loading || failed) ? 3 : 2, 1);
	label(app, actions[0]);
	nk_spacing(ctx, 1);
	const char *reason = !state->name
		? "Select a release before copying its contents."
		: "Wait for this release to load successfully before copying.";
	if (gui_toolbar_button(app, GUI_ICON_COPY, actions[1],
		GUI_ACTION_QUIET, ready, reason))
		release_json_copy(app, info);
	if (state->name && loading && gui_toolbar_button(app, GUI_ICON_STOP,
		"Cancel",
		GUI_ACTION_QUIET, !app->busy || gui_background_read(app)))
		gui_release_cancel(app);
	if (state->name && !loading && failed &&
		gui_toolbar_button(app, GUI_ICON_RETRY,
		"Retry", GUI_ACTION_NORMAL,
		!app->busy))
		gui_release_retry(app);
	if (!state->name) {
		rows(app, 1);
		label(app, "Select a release to view its contents.");
		if (state->error.message[0])
			release_error(app, state->error.message);
		gui_group_end(app);
		return;
	}
	rows(app, 1);
	label(app, state->name);
	static const char *pages[] = {"Files", "Launch"};
	gui_toolbar_row(app, pages, 2);
	for (int i = 0; i < 2; ++i)
		if (gui_toolbar_button(app, i ? GUI_ICON_SETTINGS :
			GUI_ICON_REFERENCE, pages[i], state->page == i
				? GUI_ACTION_PRIMARY : GUI_ACTION_QUIET) &&
			state->page != i) {
			state->page = i;
			nk_group_set_scroll(ctx,
				"published-release-lines", 0, 0);
		}
	nk_label(ctx, "", NK_TEXT_LEFT);
	if (loading || failed) {
		rows(app, 1);
		label(app, state->cancelled ? "Release inspection cancelled."
			: state->error.status != PUBLISHER_OK
			? "Release inspection failed."
			: info ? "Reloading release contents..."
			: "Loading release contents...");
	}
	if (failed) {
		if (state->error.message[0])
			release_error(app, state->error.message);
		gui_group_end(app);
		return;
	}
	if (!info) {
		nk_group_set_scroll(ctx, "published-release-lines", 0, 0);
		gui_group_end(app);
		return;
	}
	float width = nk_window_get_content_region_size(ctx).x -
		ctx->style.window.group_padding.x * 2 -
		ctx->style.window.group_border * 2 -
		ctx->style.window.scrollbar_size.x - row_height(app) -
		ctx->style.window.spacing.x;
	if (!release_lines(app, info, width > 1 ? width : 1)) {
		state->error.status = PUBLISHER_MEMORY;
		SDL_strlcpy(state->error.message,
			"Cannot display release contents. Retry to reload this "
			"release.", sizeof(state->error.message));
		release_error(app, state->error.message);
		gui_group_end(app);
		return;
	}
	float remaining = nk_window_get_content_region_max(ctx).y -
		nk_widget_bounds(ctx).y - ctx->style.window.group_padding.y;
	if (remaining < unit)
		remaining = unit;
	nk_layout_row_dynamic(ctx, remaining, 1);
	struct nk_list_view list = {};
	if (nk_list_view_begin(ctx, &list, "published-release-lines",
		NK_WINDOW_BORDER, (int)row_height(app), (int)state->count)) {
		for (int i = list.begin; i < list.end; ++i) {
			const gui_release_line *line = state->lines + i;
			toolbar_row(app, 1, 1);
			nk_label(ctx, line->text, NK_TEXT_LEFT);
			const char *tooltip = NULL;
			const char *copy = release_copy_value(info, line,
				&tooltip);
			if (copy && gui_icon_button(app, GUI_ICON_COPY, tooltip,
				ready, reason))
				SDL_SetClipboardText(copy);
			else if (!copy)
				nk_label(ctx, "", NK_TEXT_LEFT);
		}
		gui_list_view_end(app, &list);
	}
	gui_group_end(app);
}

static float release_navigation_height(gui_app *app, float height)
{
	struct nk_context *ctx = &app->render.context;
	float unit = row_height(app) + ctx->style.window.spacing.y;
	float width = (nk_window_get_content_region_size(ctx).x -
		ctx->style.window.spacing.x) / 2 -
		ctx->style.window.group_padding.x * 2 -
		ctx->style.window.padding.x * 2 -
		ctx->style.window.scrollbar_size.x - 12 -
		ctx->style.selectable.padding.x * 2;
	float target = width * 0.65f - row_height(app) -
		ctx->style.combo.content_padding.x * 2;
	int lines = 1;
	gui_table *tables[] = {&app->releases_table, &app->channels_table};
	for (int t = 0; t < 2; ++t)
		for (size_t i = 0; i < tables[t]->count; ++i) {
			const gui_row *row = tables[t]->rows + i;
			int count = release_name_lines(app, row->name,
				t ? width * 0.35f : width);
			if (count > lines)
				lines = count;
			if (t) {
				count = release_name_lines(app, row->detail,
					target);
				if (count > lines)
					lines = count;
			}
		}
	float minimum = unit * (2 + lines) +
		ctx->style.window.group_padding.y * 4 +
		ctx->style.window.group_border * 4 +
		ctx->style.window.scrollbar_size.y;
	float result = height * 0.32f;
	return result < minimum ? minimum : result;
}

void draw_releases(gui_app *app, float height)
{
	struct nk_context *ctx = &app->render.context;
	gui_release_pump(app);
	release_rows(app, 0);
	release_rows(app, 1);
	const char *actions[] = {"Edit release...", "Verify content",
		"Create channel...",
		"Edit display...", "Remove channel", "Refresh"};
	float unit = row_height(app) + ctx->style.window.spacing.y;
	float toolbar_width = ctx->style.window.spacing.x * 6;
	for (const char *action : actions)
		toolbar_width += gui_toolbar_width(app, action);
	bool wrap = toolbar_width > nk_window_get_content_region_size(ctx).x;
	gui_toolbar_row(app, actions, wrap ? 3 : 6, wrap ? 3 : 5);
	int release_selected = app->releases_table.focus != NULL;
	if (gui_toolbar_button(app, GUI_ICON_REVIEW, actions[0],
		GUI_ACTION_NORMAL, !app->busy && release_selected,
		"Select a published release first.")) {
		SDL_strlcpy(app->edit_release_name, app->releases_table.focus,
			sizeof(app->edit_release_name));
		open_modal(app, MODAL_EDIT_RELEASE);
	}
	if (gui_toolbar_button(app, GUI_ICON_VERIFY, actions[1],
		GUI_ACTION_NORMAL, !app->busy && release_selected,
		"Select a published release first.")) {
		gui_request request = {};
		request.command = GUI_VERIFY;
		request.release = app->releases_table.focus;
		submit(app, &request);
	}
	int releases = app->snapshot->releases &&
		publisher_strings_count(app->snapshot->releases);
	int channels = app->snapshot->channels &&
		publisher_channels_count(app->snapshot->channels);
	int lists = app->snapshot->releases && app->snapshot->channels;
	if (gui_toolbar_button(app, GUI_ICON_CHANNEL, actions[2],
		GUI_ACTION_NORMAL, !app->busy && releases &&
		app->snapshot->channels, !lists
		? "Refresh the release and channel lists before continuing."
		: "Publish a release before creating a channel."))
		channel_open(app, 1);
	if (wrap) {
		nk_spacing(ctx, 1);
		gui_toolbar_row(app, actions + 3, 3, 2);
		height -= unit;
	}
	const gui_row *selected_channel = focused_row(&app->channels_table);
	if (gui_toolbar_button(app, GUI_ICON_SETTINGS, actions[3],
		GUI_ACTION_NORMAL, !app->busy && selected_channel != NULL,
		"Select a channel to edit its display details."))
		channel_display_open(app, selected_channel->key);
	if (gui_toolbar_button(app, GUI_ICON_MINUS, actions[4],
		GUI_ACTION_DANGER, !app->busy && selected_channel != NULL,
		"Select a channel to remove.")) {
		gui_request request = {};
		request.command = GUI_CHANNEL_REMOVE;
		request.name = selected_channel->key;
		submit(app, &request);
	}
	nk_spacing(ctx, 1);
	if (gui_toolbar_button(app, GUI_ICON_REFRESH, actions[5],
		GUI_ACTION_QUIET, !app->busy))
		command(app, GUI_REFRESH);
	if (app->snapshot->pack_view && app->snapshot->pack_view->packed) {
		const char *export_action[] = {"Export WIP build..."};
		gui_toolbar_row(app, export_action, 1);
		if (gui_toolbar_button(app, GUI_ICON_FOLDER, export_action[0],
				GUI_ACTION_NORMAL,
				!app->busy && release_selected,
				"Select a published release first.")) {
			SDL_strlcpy(app->edit_release_name,
				app->releases_table.focus,
				sizeof(app->edit_release_name));
			int n = SDL_snprintf(app->export_path,
				sizeof(app->export_path), "%s/wip/%s",
				app->snapshot->repository,
				app->edit_release_name);
			if (n < 0 || (size_t)n >= sizeof(app->export_path))
				app->export_path[0] = 0;
			app->pack_error = {};
			open_modal(app, MODAL_EXPORT_WIP);
		}
		height -= unit;
	}
	float panes = release_navigation_height(app, height - unit);
	nk_layout_row_dynamic(ctx, panes, 2);
	if (nk_group_begin(ctx, "published-releases", NK_WINDOW_BORDER)) {
		rows(app, 1);
		label(app, "Releases");
		if (!releases) {
			rows(app, 1);
			label(app, app->snapshot->releases
				? "No published releases."
				: "Release list unavailable.");
			rows(app, 1);
			label(app, app->snapshot->releases
				? "Create a release from Draft release."
				: "Refresh to retry.");
		} else {
			release_list(app, &app->releases_table, REGION_RELEASES,
				panes - unit - ctx->style.window.padding.y * 2,
				"published-release-rows");
		}
		gui_group_end(app);
	}
	if (nk_group_begin(ctx, "published-channels", NK_WINDOW_BORDER)) {
		rows(app, 1);
		label(app, "Channels");
		if (!channels) {
			rows(app, 1);
			label(app, app->snapshot->channels ? "No channels."
				: "Channel list unavailable.");
			rows(app, 1);
			label(app, !releases
				? "A channel needs a published release."
				: "Choose Create channel... to add one.");
		} else {
			release_list(app, &app->channels_table, REGION_CHANNELS,
				panes - unit - ctx->style.window.padding.y * 2,
				"published-channel-rows");
		}
		gui_group_end(app);
	}
	gui_release_view(app, height - unit * 2 - panes >
		200 * app->render.scale ? height - unit * 2 - panes
			: 200 * app->render.scale);
}

static const char *operation_name(gui_command command)
{
	switch (command) {
	case GUI_EXPORT_WIP:
		return "Export WIP build";
	case GUI_PACK_REPOSITORY:
		return "File repository maintenance";
	case GUI_ADD:
		return "Add";
	case GUI_VERSION:
		return "Version details";
	case GUI_SELECT:
	case GUI_SELECT_BATCH:
	case GUI_SELECT_DESTINATION:
		return "Select";
	case GUI_ARCHIVE_ADD:
		return "Add HOGG";
	case GUI_ARCHIVE_REMOVE:
		return "Remove HOGG";
	case GUI_REMOVE:
	case GUI_REMOVE_BATCH:
		return "Remove from draft";
	case GUI_CREATE:
		return "Create workspace";
	case GUI_NEW_DRAFT:
		return "New draft";
	case GUI_EDIT_RELEASE:
		return "Edit release";
	case GUI_REPOSITORY_ADD:
		return "Connect repository";
	case GUI_REPOSITORY_USE:
		return "Use repository";
	case GUI_REPOSITORY_REMOVE:
		return "Remove connection";
	case GUI_REPOSITORY_RENAME:
		return "Rename connection";
	case GUI_REPOSITORY_CREATE:
		return "Create file repo";
	case GUI_OPEN:
		return "Open workspace";
	case GUI_WORKSPACE_SELECT:
		return "Open or create workspace";
	case GUI_SOURCE:
		return "Change source";
	case GUI_LAUNCH:
		return "Launch settings";
	case GUI_PREVIEW:
		return "Preview";
	case GUI_REVIEW:
		return "Review release";
	case GUI_PUBLISH:
		return "Publish release";
	case GUI_COMMIT:
		return "Create release";
	case GUI_VERIFY:
		return "Verify";
	case GUI_RELEASE:
		return "Inspect release";
	case GUI_CHANNEL_SET:
		return "Set channel";
	case GUI_CHANNEL_DISPLAY:
		return "Save channel display";
	case GUI_CHANNEL_REMOVE:
		return "Remove channel";
	case GUI_REFRESH:
		return "Refresh";
	}
	return "Operation";
}

static void activity_error(gui_app *app, const char *text)
{
	struct nk_context *ctx = &app->render.context;
	float size = row_height(app);
	float width = nk_window_get_content_region_size(ctx).x;
	float text_width = width - size - ctx->style.window.spacing.x;
	nk_layout_space_begin(ctx, NK_STATIC, size * 2, 2);
	nk_layout_space_push(ctx, nk_rect(0, 0, text_width, size * 2));
	nk_label_wrap(ctx, text);
	nk_layout_space_push(ctx, nk_rect(width - size, 0, size, size));
	if (*text) {
		if (gui_icon_button(app, GUI_ICON_COPY, "Copy error", 1))
			SDL_SetClipboardText(text);
	} else {
		nk_label(ctx, "", NK_TEXT_LEFT);
	}
	nk_layout_space_end(ctx);
}

void draw_activity(gui_app *app, float height)
{
	struct nk_context *ctx = &app->render.context;
	if (!app->activity.count)
		return;
	if (app->activity_index >= app->activity.count)
		app->activity_index = app->activity.count - 1;
	nk_layout_row_dynamic(ctx, height, 2);
	if (nk_group_begin(ctx, "activity-jobs", NK_WINDOW_BORDER)) {
		rows(app, 1);
		label(app, "Operations");
		nk_layout_row_dynamic(ctx, height - row_height(app) - 16 *
			app->render.scale, 1);
		struct nk_list_view list = {};
		if (nk_list_view_begin(ctx, &list, "job-rows", 0,
			    (int)row_height(app), (int)app->activity.count)) {
			for (int i = list.begin; i < list.end; ++i) {
				rows(app, 1);
				char text[180];
				const gui_activity_record *job =
					app->activity.records + i;
				SDL_snprintf(text, sizeof(text), "%s: %s  %s",
					operation_name(job->command),
					publisher_status_name(job->status),
					job->target ? job->target
						    : "Operation");
				int selected = app->activity_index == (size_t)i;
				struct nk_rect bounds = nk_widget_bounds(ctx);
				if (nk_selectable_label(
					    ctx, text, NK_TEXT_LEFT, &selected))
					app->activity_index = (size_t)i;
				gui_tooltip(app, bounds, text);
			}
			gui_list_view_end(app, &list);
		}
		gui_group_end(app);
	}
	if (nk_group_begin(ctx, "activity-details", NK_WINDOW_BORDER)) {
		const gui_activity_record *job =
			app->activity.records + app->activity_index;
		rows(app, 1);
		label(app, operation_name(job->command));
		if (job->error.message[0]) {
			nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
			nk_label_wrap(ctx, job->error.message);
		}
		if (job->refresh_error.message[0]) {
			nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
			nk_label_wrap(ctx, job->refresh_error.message);
		}
		if (job->command == GUI_VERIFY || job->command == GUI_PUBLISH) {
			char counts[160];
			SDL_snprintf(counts, sizeof(counts),
				"Verified local: %llu; unverified external: "
				"%llu",
				(unsigned long long)job->verified_local_count,
				(unsigned long long)
					job->verified_external_count);
			rows(app, 1);
			label(app, counts);
		}
		if (job->command == GUI_PUBLISH && job->publication_completed &&
			job->status != PUBLISHER_OK) {
			nk_layout_row_dynamic(ctx, row_height(app) * 2, 1);
			nk_label_wrap(ctx, "The release was published before "
				"this error. Its name is occupied.");
		}
		if (app->snapshot &&
			gui_activity_can_retry(job, app->snapshot->source,
				app->snapshot->workspace,
				app->snapshot->repository)) {
			gui_icon_row(app, 1);
			if (gui_icon_button(app, GUI_ICON_RETRY,
				    "Retry failed and unattempted source files",
				    !app->busy)) {
				gui_additions retry = {};
				if (gui_activity_retry_additions(job,
					    app->snapshot->source,
					    app->snapshot->workspace,
					    app->snapshot->repository,
					    &retry) == PUBLISHER_OK) {
					gui_request request = {};
					request.command = GUI_ADD;
					request.additions = retry.items;
					request.addition_count = retry.count;
					submit(app, &request);
					gui_additions_clear(&retry);
				}
			}
		}
		if (!job->count) {
			rows(app, 1);
			label(app, publisher_status_name(job->status));
			gui_group_end(app);
			return;
		}
		float unit = row_height(app) + ctx->style.window.spacing.y;
		float result_height = height - unit * 3;
		if (result_height < row_height(app) * 2)
			result_height = row_height(app) * 2;
		nk_layout_row_dynamic(ctx, result_height, 1);
		struct nk_list_view results = {};
		if (nk_list_view_begin(ctx, &results, "activity-result-rows",
			NK_WINDOW_BORDER,
			(int)(row_height(app) * 3 +
				ctx->style.window.spacing.y),
			(int)job->count)) {
			for (int i = results.begin; i < results.end; ++i) {
				const gui_activity_item *item = job->items + i;
				rows(app, 2);
				label(app, item->label);
				const char *state = "Unattempted";
				if (item->state == GUI_ADD_SUCCEEDED)
					state = "Succeeded";
				else if (item->state == GUI_ADD_FAILED)
					state = item->attempted ? "Failed" :
						"Rejected before capture";
				label(app, state);
				activity_error(app, item->error.message);
			}
			gui_list_view_end(app, &results);
		}
		gui_group_end(app);
	}
}

void gui_ui_key(gui_app *app, const SDL_KeyboardEvent *event)
{
	if ((app->busy && !gui_background_read(app)) || app->dialog ||
		!event->down || event->repeat)
		return;
	if (event->key == SDLK_ESCAPE) {
		if (app->modal == MODAL_REMOVE_HOGG)
			gui_archive_removal_clear(&app->archive_removal);
		if (app->modal == MODAL_BASKET ||
			app->modal == MODAL_NEW_REPOSITORY)
			gui_additions_clear(&app->pending_files);
		if (app->modal == MODAL_REFERENCE)
			picker_clear(app);
		if (app->modal == MODAL_CHANNEL ||
			app->modal == MODAL_CHANNEL_DISPLAY)
			gui_channel_display_clear(app);
		app->modal = MODAL_NONE;
		return;
	}
	if (event->key == SDLK_TAB && app->editor_total) {
		int step = event->mod & SDL_KMOD_SHIFT ? -1 : 1;
		app->editor_target =
			(app->editor_cursor + step + app->editor_total) %
			app->editor_total;
		return;
	}
	if (app->modal != MODAL_NONE)
		return;
	if ((event->mod & SDL_KMOD_CTRL) && event->key == SDLK_F) {
		app->focus_filter = 1;
		return;
	}
	if (event->key == SDLK_F5) {
		if (!app->busy)
			command(app, GUI_REFRESH);
		return;
	}
	if (app->editor_active)
		return;
	gui_table *table = active_table(app, app->focus_region);
	if (!table)
		return;
	gui_table *navigation = app->focus_region == REGION_DRAFT
		? &app->draft_groups : table;
	if ((event->mod & SDL_KMOD_CTRL) && event->key == SDLK_A) {
		if (app->focus_region == REGION_ADDED)
			return;
		size_t count = 0;
		const char **keys = visible_keys(navigation, &count);
		for (size_t i = 0; keys && i < count; ++i)
			gui_keys_add(&table->selected, keys[i]);
		free(keys);
	} else if (event->key == SDLK_DELETE &&
		app->focus_region == REGION_DRAFT) {
		remove_draft(app);
	} else if (event->key == SDLK_RETURN) {
		const gui_row *row = focused_row(table);
		if (row && app->focus_region == REGION_CHANNELS) {
			channel_open(app, 0);
		} else if (row && app->focus_region == REGION_RELEASES) {
			gui_release_select(app, row->name,
				app->release_inspector.cancelled ||
				app->release_inspector.error.status !=
					PUBLISHER_OK);
		} else if (row) {
			open_modal(app, MODAL_DETAILS);
		}
	} else if (event->key == SDLK_SPACE) {
		const gui_row *row = focused_row(table);
		if (row && app->focus_region != REGION_ADDED &&
			!row->removed && !row->metadata)
			gui_keys_toggle(&table->selected, row->key);
	} else if (event->key == SDLK_UP || event->key == SDLK_DOWN) {
		size_t index = 0;
		int focused = 0;
		for (size_t i = 0; table->focus && i < navigation->count; ++i)
			if ((app->focus_region != REGION_DRAFT ||
				!navigation->rows[i].group) &&
				!strcmp(navigation->rows[i].key,
					table->focus)) {
				index = i;
				focused = 1;
				break;
			}
		if (focused && event->key == SDLK_UP && index) {
			size_t previous = index;
			do {
				previous--;
			} while (previous &&
				((app->focus_region == REGION_ADDED &&
				  navigation->rows[previous].part) ||
				 (app->focus_region == REGION_DRAFT &&
				  navigation->rows[previous].group)));
			if (!(app->focus_region == REGION_DRAFT &&
				navigation->rows[previous].group))
				index = previous;
		} else if (focused && event->key == SDLK_DOWN) {
			size_t next = index + 1;
			while (next < navigation->count &&
				((app->focus_region == REGION_ADDED &&
				  navigation->rows[next].part) ||
				 (app->focus_region == REGION_DRAFT &&
				  navigation->rows[next].group)))
				next++;
			if (next < navigation->count)
				index = next;
		}
		if (!focused && app->focus_region == REGION_DRAFT)
			while (index < navigation->count &&
				navigation->rows[index].group)
				index++;
		if (index < navigation->count) {
			if (event->mod & SDL_KMOD_SHIFT)
				choose_row(app, table, navigation->rows + index,
					app->focus_region);
			else
				remember_focus(app, table,
					navigation->rows + index,
					app->focus_region);
			table->scroll_focus = 1;
		}
	}
}
