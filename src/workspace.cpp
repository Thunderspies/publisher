#include "internal.h"
#include "low_level.hpp"
#include "pack_authoring.hpp"
#include "authoring_store.hpp"
#include "database.h"
#include "util.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Edit exact release references without retaining or inspecting sources. */

static const char *schema =
	"PRAGMA application_id=1347764786; PRAGMA user_version=2;"
	"CREATE TABLE settings(key TEXT PRIMARY KEY,value TEXT NOT NULL);"
	"CREATE TABLE working(name TEXT PRIMARY KEY,version TEXT NOT NULL,"
	"kind INTEGER NOT NULL,archive TEXT);"
	"CREATE TABLE baseline(name TEXT PRIMARY KEY,version TEXT NOT NULL,"
	"kind INTEGER NOT NULL,archive TEXT);"
	"CREATE INDEX working_archive ON working(kind,archive);"
	"CREATE INDEX baseline_archive ON baseline(kind,archive);"
	"CREATE TABLE edited(name TEXT PRIMARY KEY);";

static publisher_status enter(publisher_workspace *w, publisher_error *error)
{
	px_clear(error);
	if (!w || !w->db)
		return px_fail(
			error, PUBLISHER_INVALID, "Workspace is required");
	if (w->active)
		return px_fail(error, PUBLISHER_BUSY,
			"Workspace operation is already active");
	w->active = 1;
	return PUBLISHER_OK;
}

static publisher_status leave(publisher_workspace *w, publisher_status status)
{
	w->active = 0;
	return status;
}

struct published_release {
	const char *name;
	int replaced;
};

/* A database rollback cannot undo an already visible publication. */
static publisher_status finish_transaction(publisher_workspace *w,
	publisher_status status, const published_release *published,
	publisher_error *error)
{
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db, "COMMIT", error);
	if (status == PUBLISHER_OK)
		return status;
	sqlite3_exec(w->db, "ROLLBACK", NULL, NULL, NULL);
	if (published && error) {
		char context[192];
		snprintf(context, sizeof(context),
			" Release '%s' was %s. The draft baseline was not "
			"advanced.", published->name,
			published->replaced ? "updated" :
				"published and its name is consumed");
		size_t used = px_utf8_prefix(error->message,
			sizeof(error->message) - strlen(context) - 1);
		snprintf(error->message + used, sizeof(error->message) - used,
			"%s", context);
	}
	return status;
}

static publisher_status memory(publisher_error *error)
{
	return px_fail(error, PUBLISHER_MEMORY, "Allocation failed");
}

static int equal(const char *a, const char *b)
{
	return (!a && !b) || (a && b && !strcmp(a, b));
}

static publisher_status setting(publisher_workspace *w, const char *key,
	const char *value, publisher_error *error)
{
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"INSERT INTO settings VALUES(?1,?2) ON CONFLICT(key) "
		"DO UPDATE SET value=excluded.value WHERE "
		"value<>excluded.value",
		&statement, error);
	if (status != PUBLISHER_OK)
		return status;
	status = px_db_bind_text(w->db, statement, 1, key, status, error);
	status = px_db_bind_text(w->db,
		statement, 2, value ? value : "", status, error);
	return px_db_done(w->db, statement, error, status);
}

static publisher_status get_setting(publisher_workspace *w, const char *key,
	char **out, publisher_error *error)
{
	*out = NULL;
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"SELECT value FROM settings WHERE key=?", &statement, error);
	if (status == PUBLISHER_OK && sqlite3_bind_text(statement, 1, key,
		-1, SQLITE_STATIC) != SQLITE_OK)
		status = px_db_error(w->db, error);
	if (status == PUBLISHER_OK) {
		int code = status == PUBLISHER_OK
			? sqlite3_step(statement) : SQLITE_DONE;
		if (code == SQLITE_ROW &&
			sqlite3_column_type(statement, 0) == SQLITE_TEXT) {
			status = px_db_copy_column(statement, 0, out, error);
		} else if (code == SQLITE_ROW || code == SQLITE_DONE)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Required workspace setting is invalid");
		else
			status = px_db_error(w->db, error);
	}
	sqlite3_finalize(statement);
	if (status != PUBLISHER_OK)
		return status;
	const char *kind = !strncmp(key, "baseline_", 9) ? key + 9 : key;
	int valid = 1;
	if (!strcmp(kind, "archives") || !strcmp(kind, "arguments")) {
		yyjson_read_err read_error = {};
		yyjson_doc *doc = yyjson_read_opts(*out, strlen(*out), 0,
			NULL, &read_error);
		if (!doc && read_error.code ==
			YYJSON_READ_ERROR_MEMORY_ALLOCATION)
			status = memory(error);
		valid = doc && yyjson_is_arr(yyjson_doc_get_root(doc));
		if (valid && !strcmp(kind, "arguments") &&
			yyjson_arr_size(yyjson_doc_get_root(doc)) >
				PX_ARGUMENT_LIMIT)
			valid = 0;
		if (valid) {
			size_t index, maximum;
			yyjson_val *value;
			yyjson_arr_foreach(yyjson_doc_get_root(doc), index,
				maximum, value) {
				const char *item = yyjson_get_str(value);
				if (!item ||
					strlen(item) != yyjson_get_len(value) ||
					(!strcmp(kind, "archives") &&
						!px_archive_name(item)))
					valid = 0;
			}
		}
		yyjson_doc_free(doc);
	} else if (!strcmp(kind, "entrypoint")) {
		publisher_buffer *normalized = NULL;
		if (**out) {
			publisher_status checked =
				publisher_normalize_name(*out,
				&normalized, error);
			if (checked == PUBLISHER_MEMORY)
				status = checked;
			valid = checked == PUBLISHER_OK &&
				!strcmp(*out, (const char *)
					publisher_buffer_data(normalized));
		}
		publisher_buffer_free(&normalized);
	} else {
		valid = **out != 0;
	}
	if (!valid && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid persisted workspace setting");
	if (status != PUBLISHER_OK) {
		free(*out);
		*out = NULL;
	}
	return status;
}

static publisher_status string_append(
	publisher_strings *r, const char *value, publisher_error *error)
{
	char *copy = px_strdup(value);
	if (!copy)
		return memory(error);
	char **items =
		(char **)realloc(r->items, (r->count + 1) * sizeof(*items));
	if (!items) {
		free(copy);
		return memory(error);
	}
	r->items = items;
	r->items[r->count++] = copy;
	return PUBLISHER_OK;
}

static publisher_status draft_presence(publisher_workspace *w, int *out,
	publisher_error *error)
{
	*out = 0;
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"SELECT value FROM settings WHERE key='draft_present'",
		&statement, error);
	if (status == PUBLISHER_OK) {
		int code = sqlite3_step(statement);
		if (code == SQLITE_DONE)
			*out = 1;
		else if (code == SQLITE_ROW) {
			const char *value = NULL;
			status = px_db_text_column(statement, 0, &value, error);
			if (status == PUBLISHER_OK &&
				(!value || (strcmp(value, "0") &&
					strcmp(value, "1"))))
				status = px_fail(error, PUBLISHER_INTEGRITY,
					"Invalid saved draft presence");
			if (status == PUBLISHER_OK)
				*out = !strcmp(value, "1");
		} else
			status = px_db_error(w->db, error);
	}
	sqlite3_finalize(statement);
	return status;
}

static publisher_status query_strings(publisher_workspace *w, const char *query,
	publisher_strings **out, publisher_error *error)
{
	*out = (publisher_strings *)calloc(1, sizeof(**out));
	if (!*out)
		return memory(error);
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		query, &statement, error);
	int code = SQLITE_DONE;
	while (status == PUBLISHER_OK &&
		(code = sqlite3_step(statement)) == SQLITE_ROW) {
		const char *value = NULL;
		status = px_db_text_column(statement, 0, &value, error);
		if (status == PUBLISHER_OK && !value)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Required saved text is NULL");
		if (status == PUBLISHER_OK)
			status = string_append(*out, value, error);
	}
	if (status == PUBLISHER_OK && code != SQLITE_DONE)
		status = px_db_error(w->db, error);
	sqlite3_finalize(statement);
	if (status != PUBLISHER_OK)
		publisher_strings_free(out);
	return status;
}

publisher_status px_workspace_read_version(publisher_workspace *workspace,
	const char *name, const char *version, publisher_progress_fn progress,
	void *state, publisher_version **out, publisher_error *error)
{
	auto *connections = workspace->repositories;
	*out = NULL;
	for (size_t i = 0; i < connections->count; ++i) {
		px_authoring_store store = {};
		auto status = px_store_read(&store,
			connections->items[i].path,
			name, version, progress, state, out, error);
		px_store_clear(&store);
		if (status != PUBLISHER_NOT_FOUND)
			return status;
	}
	return px_fail(error, PUBLISHER_NOT_FOUND,
		"Version unavailable in connected repositories");
}

static publisher_status known_version(publisher_workspace *w,
	const char *name, const char *version, publisher_version **out,
	publisher_error *error, px_authoring_store *pack)
{
	const char *hint = name && strlen(name) == 64 &&
		!strncmp(name, version, 64) ? NULL : name;
	auto status = px_store_read(pack, w->files, hint, version, NULL, NULL,
		out, error);
	if (status != PUBLISHER_NOT_FOUND)
		return status;
	px_clear(error);
	if (!pack->local)
		return PUBLISHER_OK;
	if (px_packed_is_retired(&pack->published, version) ||
			px_packed_is_retired(&pack->temporary, version))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Version is retired; restore it and pack any queued "
			"restore before selecting it");
	publisher_version *history = NULL;
	status = px_pack_read_history(w->files, version, &history, NULL, NULL,
		error);
	publisher_version_free(&history);
	if (status == PUBLISHER_OK)
		return px_fail(error, PUBLISHER_CONFLICT,
			"Pack the pending file version before selecting it");
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	return status;
}

static publisher_status validate_saved_reference(const char *name,
	const char *version, publisher_error *error)
{
	publisher_fingerprint_info fingerprint = {};
	publisher_status status = publisher_fingerprint_decode(version,
		&fingerprint, error);
	if (status == PUBLISHER_OK)
		status = px_reference_name(name, version) ? PUBLISHER_OK
			: px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid saved name identity");
	if (status == PUBLISHER_INVALID || status == PUBLISHER_UNSUPPORTED)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid saved file reference");
	return status;
}

static publisher_status edited_names(publisher_workspace *w,
	publisher_strings **out, publisher_error *error)
{
	publisher_status status = query_strings(w,
		"SELECT name FROM edited ORDER BY name", out, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < (*out)->count; ++i) {
		const char *name = (*out)->items[i];
		char *canonical = NULL;
		status = px_normalize_owned(name, &canonical, error);
		if (status == PUBLISHER_INVALID ||
			(status == PUBLISHER_OK && !equal(name, canonical)))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid saved edited name");
		free(canonical);
	}
	if (status != PUBLISHER_OK)
		publisher_strings_free(out);
	return status;
}

static publisher_status mark_edited(
	publisher_workspace *w, const char *name, publisher_error *error)
{
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"INSERT OR IGNORE INTO edited VALUES(?)", &statement, error);
	if (status != PUBLISHER_OK)
		return status;
	status = px_db_bind_text(w->db, statement, 1, name, status, error);
	return px_db_done(w->db, statement, error, status);
}

static publisher_status archive_add(
	publisher_workspace *w, const char *archive, publisher_error *error)
{
	if (!archive)
		return PUBLISHER_OK;
	char *saved = NULL;
	publisher_status status = get_setting(w, "archives", &saved, error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_doc *old = yyjson_read(saved, strlen(saved), 0);
	if (!old) {
		free(saved);
		return memory(error);
	}
	yyjson_val *root = yyjson_doc_get_root(old);
	size_t index, maximum;
	yyjson_val *value;
	int found = 0;
	yyjson_arr_foreach(root, index, maximum, value)
		found |= equal(yyjson_get_str(value), archive);
	if (found) {
		free(saved);
		yyjson_doc_free(old);
		return PUBLISHER_OK;
	}
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	yyjson_mut_val *array = doc ? yyjson_val_mut_copy(doc, root) : NULL;
	if (!array || !yyjson_mut_arr_add_strcpy(doc, array, archive))
		status = memory(error);
	if (status == PUBLISHER_OK)
		yyjson_mut_doc_set_root(doc, array);
	char *encoded = status == PUBLISHER_OK
		? yyjson_mut_write(doc, 0, NULL) : NULL;
	if (status == PUBLISHER_OK)
		status = encoded ? setting(w, "archives", encoded, error)
				 : memory(error);
	free(encoded);
	free(saved);
	yyjson_doc_free(old);
	yyjson_mut_doc_free(doc);
	return status;
}

static publisher_status import_archives(publisher_workspace *w,
	const publisher_release_info *info, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	yyjson_mut_val *array = doc ? yyjson_mut_arr(doc) : NULL;
	publisher_status status = array ? PUBLISHER_OK : memory(error);
	if (array)
		yyjson_mut_doc_set_root(doc, array);
	for (size_t i = 0; status == PUBLISHER_OK && i < info->archive_count;
		++i) {
		status = px_progress(progress, state, "initialize archives",
			info->archives[i], i, info->archive_count, error);
		if (status == PUBLISHER_OK && !yyjson_mut_arr_add_strcpy(doc,
			array, info->archives[i]))
			status = memory(error);
	}
	char *encoded = status == PUBLISHER_OK
		? yyjson_mut_write(doc, 0, NULL) : NULL;
	if (status == PUBLISHER_OK && !encoded)
		status = memory(error);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "initialize archives",
			w->path, info->archive_count, info->archive_count,
			error);
	if (status == PUBLISHER_OK)
		status = setting(w, "archives", encoded, error);
	free(encoded);
	yyjson_mut_doc_free(doc);
	return status;
}

static int repository_separator(char value)
{
#ifdef _WIN32
	return value == '/' || value == '\\';
#else
	return value == '/';
#endif
}

static int repository_path_valid(const char *path)
{
	if (!path || !*path || strstr(path, "://") ||
		px_utf8_prefix(path, strlen(path)) != strlen(path))
		return 0;
#ifdef _WIN32
	int drive = ((path[0] >= 'a' && path[0] <= 'z') ||
		(path[0] >= 'A' && path[0] <= 'Z')) && path[1] == ':' &&
		repository_separator(path[2]);
	int unc = repository_separator(path[0]) &&
		repository_separator(path[1]);
	bool unix_path = path[0] == '/' && path[1] != '/' &&
		px_wine_host_paths();
	if (!drive && !unc && !unix_path)
		return 0;
	const char *component = path + (drive ? 3 : unc ? 2 : 1);
#else
	if (path[0] != '/')
		return 0;
	const char *component = path + 1;
#endif
	size_t count = 0;
	for (const char *at = component;; ++at) {
		if (*at && !repository_separator(*at))
			continue;
		size_t length = (size_t)(at - component);
		int namespace_prefix = 0;
#ifdef _WIN32
		namespace_prefix = unc && component == path + 2 &&
			length == 1 && *component == '.';
#endif
		if ((!length && *at) ||
			(length == 1 && *component == '.' &&
				!namespace_prefix) ||
			(length == 2 && !memcmp(component, "..", 2)))
			return 0;
		count += length != 0;
		if (!*at)
			break;
		component = at + 1;
	}
#ifdef _WIN32
	if (unc && count < 2)
		return 0;
#else
	(void)count;
#endif
	return 1;
}

static int repository_path_equal(const char *left, const char *right)
{
	size_t a = strlen(left), b = strlen(right);
	while (a > 1 && repository_separator(left[a - 1]))
		--a;
	while (b > 1 && repository_separator(right[b - 1]))
		--b;
	if (a != b)
		return 0;
	for (size_t i = 0; i < a; ++i) {
		unsigned char x = (unsigned char)left[i];
		unsigned char y = (unsigned char)right[i];
#ifdef _WIN32
		if (x == '\\')
			x = '/';
		if (y == '\\')
			y = '/';
		if (x >= 'A' && x <= 'Z')
			x += 'a' - 'A';
		if (y >= 'A' && y <= 'Z')
			y += 'a' - 'A';
#endif
		if (x != y)
			return 0;
	}
	return 1;
}

static publisher_status connection_append(publisher_repository_connections *r,
	const char *name, const char *path, int active, publisher_error *error)
{
	if (r->count >= SIZE_MAX / sizeof(*r->items))
		return memory(error);
	char *copied_name = px_strdup(name), *copied_path = px_strdup(path);
	if (!copied_name || !copied_path) {
		free(copied_name);
		free(copied_path);
		return memory(error);
	}
	void *items = realloc(r->items, (r->count + 1) * sizeof(*r->items));
	if (!items) {
		free(copied_name);
		free(copied_path);
		return memory(error);
	}
	r->items = (publisher_repository_connection *)items;
	r->items[r->count++] = {copied_name, copied_path, active};
	return PUBLISHER_OK;
}

static publisher_status connections_copy(
	const publisher_repository_connections *source,
	publisher_repository_connections **out, publisher_error *error)
{
	*out = (publisher_repository_connections *)calloc(1, sizeof(**out));
	if (!*out)
		return memory(error);
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK && i < source->count; ++i) {
		const publisher_repository_connection *item = source->items + i;
		status = connection_append(*out, item->name, item->path,
			item->active, error);
	}
	if (status != PUBLISHER_OK)
		publisher_repository_connections_free(out);
	return status;
}

static publisher_status connections_native(publisher_repository_connections *r,
	publisher_error *error)
{
#ifdef _WIN32
	for (size_t i = 0; i < r->count; ++i) {
		auto &item = r->items[i];
		char *mapped = NULL;
		auto status = px_wine_host_path(item.path, &mapped, error);
		if (status != PUBLISHER_OK)
			return status;
		if (mapped) {
			free((void *)item.path);
			item.path = mapped;
		}
	}
#else
	(void)r;
	(void)error;
#endif
	return PUBLISHER_OK;
}

static publisher_status connection_parse(publisher_repository_connections *r,
	yyjson_val *value, const char *selected, publisher_error *error)
{
	yyjson_val *alias = yyjson_obj_get(value, "name");
	yyjson_val *location = yyjson_obj_get(value, "path");
	const char *name = yyjson_get_str(alias);
	const char *path = yyjson_get_str(location);
	if (!yyjson_is_obj(value) || yyjson_obj_size(value) != 2 ||
		!px_identifier(name) || !repository_path_valid(path) ||
		strlen(name) != yyjson_get_len(alias) ||
		strlen(path) != yyjson_get_len(location))
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid saved repository connection");
	for (size_t i = 0; i < r->count; ++i) {
		const publisher_repository_connection *item = r->items + i;
		if (!strcmp(item->name, name) ||
			repository_path_equal(item->path, path))
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Duplicate saved repository connection");
	}
	int active = repository_path_equal(path, selected);
	return connection_append(r, name, path, active, error);
}

static publisher_status connections_read(publisher_workspace *w,
	publisher_repository_connections **out, publisher_error *error)
{
	*out = NULL;
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"SELECT (SELECT value FROM settings WHERE "
		"key='file_repository'),(SELECT value FROM settings WHERE "
		"key='file_repositories'),EXISTS(SELECT 1 FROM settings WHERE "
		"key='file_repositories')", &statement, error);
	char *selected = NULL, *encoded = NULL;
	int present = 0;
	if (status == PUBLISHER_OK) {
		int code = sqlite3_step(statement);
		if (code != SQLITE_ROW)
			status = px_db_error(w->db, error);
	}
	if (status == PUBLISHER_OK)
		status = px_db_copy_column(statement, 0, &selected, error);
	if (status == PUBLISHER_OK)
		status = px_db_copy_column(statement, 1, &encoded, error);
	if (status == PUBLISHER_OK)
		present = sqlite3_column_int(statement, 2);
	sqlite3_finalize(statement);
	if (status == PUBLISHER_OK && (!selected ||
		(*selected && !repository_path_valid(selected)) ||
		(!present && !*selected) || (present && !encoded)))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid saved repository configuration");
	publisher_repository_connections *result = NULL;
	if (status == PUBLISHER_OK) {
		result = (publisher_repository_connections *)calloc(1,
			sizeof(*result));
		if (!result)
			status = memory(error);
	}
	if (status == PUBLISHER_OK && !present)
		status = connection_append(result, "default", selected, 1,
			error);
	yyjson_doc *doc = NULL;
	if (status == PUBLISHER_OK && present) {
		yyjson_read_err read_error = {};
		doc = yyjson_read_opts(encoded, strlen(encoded), 0, NULL,
			&read_error);
		if (!doc)
			status = read_error.code ==
				YYJSON_READ_ERROR_MEMORY_ALLOCATION
				? memory(error) : px_fail(error,
					PUBLISHER_INTEGRITY,
					"Invalid saved repository connections");
		else if (!yyjson_is_arr(yyjson_doc_get_root(doc)))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid repository connections");
	}
	if (status == PUBLISHER_OK && doc) {
		size_t index, maximum;
		yyjson_val *value;
		yyjson_arr_foreach(yyjson_doc_get_root(doc), index, maximum,
			value) {
			status = connection_parse(result, value, selected,
				error);
			if (status != PUBLISHER_OK)
				break;
		}
	}
	if (status == PUBLISHER_OK) {
		size_t active = 0;
		for (size_t i = 0; i < result->count; ++i)
			active += result->items[i].active != 0;
		if ((result->count && active != 1) ||
			(!result->count && *selected))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Active repository is not connected");
	}
	yyjson_doc_free(doc);
	free(selected);
	free(encoded);
	if (status == PUBLISHER_OK)
		*out = result;
	else
		publisher_repository_connections_free(&result);
	return status;
}

static publisher_status connections_encode(
	const publisher_repository_connections *connections, char **out,
	publisher_error *error)
{
	*out = NULL;
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	yyjson_mut_val *array = doc ? yyjson_mut_arr(doc) : NULL;
	publisher_status status = array ? PUBLISHER_OK : memory(error);
	for (size_t i = 0; status == PUBLISHER_OK && i < connections->count;
		++i) {
		const publisher_repository_connection *item =
			connections->items + i;
		yyjson_mut_val *value = yyjson_mut_obj(doc);
		if (!value || !yyjson_mut_obj_add_strcpy(doc, value, "name",
			item->name) || !yyjson_mut_obj_add_strcpy(doc, value,
			"path", item->path) ||
			!yyjson_mut_arr_append(array, value))
			status = memory(error);
	}
	if (status == PUBLISHER_OK) {
		yyjson_mut_doc_set_root(doc, array);
		*out = yyjson_mut_write(doc, 0, NULL);
		if (!*out)
			status = memory(error);
	}
	yyjson_mut_doc_free(doc);
	return status;
}

static const char *connections_active(
	const publisher_repository_connections *connections)
{
	for (size_t i = 0; i < connections->count; ++i)
		if (connections->items[i].active)
			return connections->items[i].path;
	return NULL;
}

static publisher_status connections_prepare(publisher_workspace *w,
	const publisher_repository_connections *connections, char **path,
	px_workspace_repository_path **retired, publisher_error *error)
{
	*path = NULL;
	*retired = NULL;
	const char *selected = connections_active(connections);
	if (equal(w->files, selected))
		return PUBLISHER_OK;
	*path = px_strdup(selected);
	*retired = (px_workspace_repository_path *)calloc(1,
		sizeof(**retired));
	if ((!selected || *path) && *retired)
		return PUBLISHER_OK;
	free(*path);
	free(*retired);
	*path = NULL;
	*retired = NULL;
	return memory(error);
}

static void connections_install(publisher_workspace *w,
	publisher_repository_connections *connections, char *path,
	px_workspace_repository_path *retired)
{
	if (retired) {
		retired->value = w->files;
		retired->next = w->repository_paths;
		w->repository_paths = retired;
		w->files = path;
	}
	publisher_repository_connections_free(&w->repositories);
	w->repositories = connections;
}

static publisher_status connections_load(publisher_workspace *w,
	publisher_error *error)
{
	publisher_repository_connections *connections = NULL;
	publisher_status status = connections_read(w, &connections, error);
	if (status == PUBLISHER_OK)
		status = connections_native(connections, error);
	char *path = NULL;
	px_workspace_repository_path *retired = NULL;
	if (status == PUBLISHER_OK)
		status = connections_prepare(w, connections, &path, &retired,
			error);
	if (status == PUBLISHER_OK)
		connections_install(w, connections, path, retired);
	else
		publisher_repository_connections_free(&connections);
	return status;
}

void publisher_workspace_close(publisher_workspace **out)
{
	if (!out || !*out)
		return;
	publisher_workspace *w = *out;
	if (w->active)
		return;
	sqlite3_close(w->db);
	free(w->path);
	free(w->files);
	free(w->releases);
	publisher_repository_connections_free(&w->repositories);
	while (w->repository_paths) {
		px_workspace_repository_path *path = w->repository_paths;
		w->repository_paths = path->next;
		free(path->value);
		free(path);
	}
	free(w);
	*out = NULL;
}

static publisher_status workspace_allocate(
	const char *path, publisher_workspace **out, publisher_error *error)
{
	*out = (publisher_workspace *)calloc(1, sizeof(**out));
	if (!*out)
		return memory(error);
	publisher_workspace *w = *out;
	publisher_status status = px_directory_path(path, &w->path, error);
	if (status != PUBLISHER_OK) {
		publisher_workspace_close(out);
		return status;
	}
	w->files = w->path ? px_join(w->path, "files") : NULL;
	w->releases = w->path ? px_join(w->path, "releases") : NULL;
	if (!w->path || !w->files || !w->releases) {
		publisher_workspace_close(out);
		return memory(error);
	}
	return PUBLISHER_OK;
}

static publisher_status table_layout(publisher_workspace *w,
	const char *table, int count, publisher_error *error)
{
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"SELECT name,type,pk FROM pragma_table_info(?1) "
		"ORDER BY cid", &statement, error);
	status = px_db_bind_text(w->db, statement, 1, table, status, error);
	const char *names[] = {"name", "version", "kind", "archive"};
	const char *types[] = {"TEXT", "TEXT", "INTEGER", "TEXT"};
	for (int i = 0; status == PUBLISHER_OK && i < count; ++i) {
		int code = sqlite3_step(statement);
		const char *name = NULL, *type = NULL;
		if (code != SQLITE_ROW && code != SQLITE_DONE)
			status = px_db_error(w->db, error);
		if (status == PUBLISHER_OK && code == SQLITE_ROW)
			status = px_db_text_column(statement, 0, &name, error);
		if (status == PUBLISHER_OK && code == SQLITE_ROW)
			status = px_db_text_column(statement, 1, &type, error);
		if (status == PUBLISHER_OK && (code != SQLITE_ROW ||
			!equal(name, names[i]) || !equal(type, types[i]) ||
			sqlite3_column_int(statement, 2) != !i))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid release-draft layout");
	}
	if (status == PUBLISHER_OK && sqlite3_step(statement) != SQLITE_DONE)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid release-draft layout");
	sqlite3_finalize(statement);
	return status;
}

static publisher_status workspace_layout(publisher_workspace *w,
	publisher_error *error)
{
	const char *tables[] = {"working", "baseline", "edited"};
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK && i < 3; ++i)
		status = table_layout(w, tables[i], i == 2 ? 1 : 4, error);
	return status;
}

static inline publisher_status workspace_pragma(publisher_workspace *w,
	const char *query, int expected, const char *message,
	publisher_error *error)
{
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		query, &statement, error);
	if (status == PUBLISHER_OK) {
		int code = sqlite3_step(statement);
		if (code != SQLITE_ROW && code != SQLITE_DONE)
			status = px_db_error(w->db, error);
		else if (code != SQLITE_ROW ||
			sqlite3_column_int(statement, 0) != expected)
			status = px_fail(error, PUBLISHER_UNSUPPORTED, message);
	}
	sqlite3_finalize(statement);
	return status;
}

const char *publisher_workspace_repository(const publisher_workspace *workspace)
{
	return workspace ? workspace->files : NULL;
}

publisher_status publisher_workspace_repositories(publisher_workspace *w,
	publisher_repository_connections **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!out)
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"Repository connection output is required"));
	publisher_repository_connections *connections = NULL, *copied = NULL;
	status = connections_read(w, &connections, error);
	if (status == PUBLISHER_OK)
		status = connections_native(connections, error);
	if (status == PUBLISHER_OK)
		status = connections_copy(connections, &copied, error);
	char *path = NULL;
	px_workspace_repository_path *retired = NULL;
	if (status == PUBLISHER_OK)
		status = connections_prepare(w, connections, &path, &retired,
			error);
	if (status == PUBLISHER_OK) {
		connections_install(w, connections, path, retired);
		*out = copied;
	} else {
		publisher_repository_connections_free(&connections);
		publisher_repository_connections_free(&copied);
	}
	return leave(w, status);
}

publisher_status px_workspace_repositories(publisher_workspace *w,
	publisher_repository_connections **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!out)
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"Repository connection output is required"));
	status = connections_copy(w->repositories, out, error);
	return leave(w, status);
}

size_t publisher_repository_connections_count(
	const publisher_repository_connections *connections)
{
	return connections ? connections->count : 0;
}

const publisher_repository_connection *publisher_repository_connections_data(
	const publisher_repository_connections *connections)
{
	return connections ? connections->items : NULL;
}

void publisher_repository_connections_free(
	publisher_repository_connections **out)
{
	if (!out || !*out)
		return;
	publisher_repository_connections *connections = *out;
	for (size_t i = 0; i < connections->count; ++i) {
		free((void *)connections->items[i].name);
		free((void *)connections->items[i].path);
	}
	free(connections->items);
	free(connections);
	*out = NULL;
}

static publisher_status repository_normalize(const char *path, char **out,
	publisher_error *error)
{
	*out = NULL;
	if (!path || !*path || strstr(path, "://") ||
		px_utf8_prefix(path, strlen(path)) != strlen(path))
		return px_fail(error, PUBLISHER_INVALID,
			"A native UTF-8 repository path is required");
	publisher_status status = px_absolute(path, out, error);
	if (status == PUBLISHER_OK) {
		size_t length = strlen(*out);
		while (length > 1 && (*out)[length - 1] == '/' &&
			!(length == 3 && (*out)[1] == ':'))
			(*out)[--length] = 0;
		if (!repository_path_valid(*out))
			status = px_fail(error, PUBLISHER_INVALID,
				"Invalid normalized repository path");
		if (status == PUBLISHER_OK)
			status = px_inspect(*out, 1, error);
	}
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	} else if (status == PUBLISHER_CONFLICT) {
		status = px_fail(error, PUBLISHER_INVALID,
			"Repository path must be a native directory");
	}
	if (status != PUBLISHER_OK) {
		free(*out);
		*out = NULL;
	}
	return status;
}

enum repository_edit {
	REPOSITORY_ADD,
	REPOSITORY_USE,
	REPOSITORY_REMOVE,
	REPOSITORY_RENAME,
	REPOSITORY_CREATE
};

static publisher_status connections_edit(
	publisher_repository_connections *connections, repository_edit edit,
	const char *name, const char *value, publisher_error *error)
{
	size_t found = connections->count;
	for (size_t i = 0; i < connections->count; ++i)
		if (!strcmp(connections->items[i].name, name))
			found = i;
	if (edit == REPOSITORY_ADD) {
		if (found != connections->count)
			return px_fail(error, PUBLISHER_CONFLICT,
				"Repository connection name already exists");
		for (size_t i = 0; i < connections->count; ++i) {
			int duplicate = repository_path_equal(value,
				connections->items[i].path);
#ifdef _WIN32
			char *relative = NULL, *mapped = NULL;
			const char *saved = connections->items[i].path;
			publisher_status status = px_wine_host_path(saved, &mapped,
				error);
			if (status == PUBLISHER_OK)
				status = px_relative_path(value, mapped ? mapped : saved,
					&relative, error);
			duplicate |= relative && !*relative;
			free(relative);
			free(mapped);
			if (status != PUBLISHER_OK)
				return status;
#endif
			if (duplicate)
				return px_fail(error, PUBLISHER_CONFLICT,
					"Repository path is already connected");
		}
		return connection_append(connections, name, value,
			connections->count == 0, error);
	}
	if (found == connections->count)
		return px_fail(error, PUBLISHER_NOT_FOUND,
			"Repository connection was not found");
	publisher_repository_connection *item = connections->items + found;
	if (edit == REPOSITORY_USE) {
		for (size_t i = 0; i < connections->count; ++i)
			connections->items[i].active = i == found;
	} else if (edit == REPOSITORY_REMOVE) {
		if (item->active && connections->count > 1)
			return px_fail(error, PUBLISHER_CONFLICT,
				"Use another repository before disconnecting "
				"the active connection");
		free((void *)item->name);
		free((void *)item->path);
		memmove(item, item + 1,
			(connections->count - found - 1) * sizeof(*item));
		--connections->count;
	} else if (strcmp(name, value)) {
		for (size_t i = 0; i < connections->count; ++i)
			if (!strcmp(connections->items[i].name, value))
				return px_fail(error, PUBLISHER_CONFLICT,
					"Repository name already exists");
		char *renamed = px_strdup(value);
		if (!renamed)
			return memory(error);
		free((void *)item->name);
		item->name = renamed;
	}
	return PUBLISHER_OK;
}

static publisher_status repository_mutate(publisher_workspace *w,
	repository_edit edit, const char *name, const char *value,
	publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!px_identifier(name) ||
		(edit == REPOSITORY_RENAME && !px_identifier(value)))
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"A portable repository connection name is required"));
	char *absolute = NULL;
	if (edit == REPOSITORY_ADD)
		status = repository_normalize(value, &absolute, error);
	else if (edit == REPOSITORY_CREATE) {
		char *parent = px_join(w->path, "files");
		absolute = parent ? px_join(parent, name) : NULL;
		free(parent);
		if (!absolute)
			status = memory(error);
	}
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db, "BEGIN IMMEDIATE", error);
	int transaction = status == PUBLISHER_OK;
	publisher_repository_connections *connections = NULL;
	if (status == PUBLISHER_OK)
		status = connections_read(w, &connections, error);
	if (status == PUBLISHER_OK)
		status = connections_edit(connections,
			edit == REPOSITORY_CREATE ? REPOSITORY_ADD : edit, name,
			edit == REPOSITORY_ADD || edit == REPOSITORY_CREATE
				? absolute : value, error);
	if (status == PUBLISHER_OK && edit == REPOSITORY_CREATE) {
		status = px_inspect(absolute, 1, error);
		if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			status = connections_edit(connections, REPOSITORY_USE,
				name, NULL, error);
		} else if (status == PUBLISHER_OK)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Managed repository directory already exists");
	}
	char *encoded = NULL, *path = NULL, *selected = NULL;
	px_workspace_repository_path *retired = NULL;
	if (status == PUBLISHER_OK)
		status = connections_encode(connections, &encoded, error);
	if (status == PUBLISHER_OK) {
		const char *active = connections_active(connections);
		selected = px_strdup(active);
		if (active && !selected)
			status = memory(error);
	}
	if (status == PUBLISHER_OK)
		status = connections_native(connections, error);
	if (status == PUBLISHER_OK)
		status = connections_prepare(w, connections, &path, &retired,
			error);
	if (status == PUBLISHER_OK && edit == REPOSITORY_CREATE)
		status = px_pack_init(absolute, error);
	if (status == PUBLISHER_OK)
		status = setting(w, "file_repository", selected, error);
	if (status == PUBLISHER_OK)
		status = setting(w, "file_repositories", encoded, error);
	if (transaction)
		status = finish_transaction(w, status, NULL, error);
	if (status == PUBLISHER_OK)
		connections_install(w, connections, path, retired);
	else {
		publisher_repository_connections_free(&connections);
		free(path);
		free(retired);
	}
	if (status != PUBLISHER_OK && edit == REPOSITORY_CREATE)
		px_error_context(error, "Create repository", absolute);
	free(absolute);
	free(encoded);
	free(selected);
	return leave(w, status);
}

publisher_status publisher_workspace_repository_add(publisher_workspace *w,
	const char *name, const char *path, publisher_error *error)
{
	publisher_status status = repository_mutate(w, REPOSITORY_ADD, name,
		path, error);
	if (status != PUBLISHER_OK)
		px_error_context(error, "Connect repository", path);
	return status;
}

publisher_status publisher_workspace_repository_use(publisher_workspace *w,
	const char *name, publisher_error *error)
{
	return repository_mutate(w, REPOSITORY_USE, name, NULL, error);
}

publisher_status publisher_workspace_repository_remove(publisher_workspace *w,
	const char *name, publisher_error *error)
{
	return repository_mutate(w, REPOSITORY_REMOVE, name, NULL, error);
}

publisher_status publisher_workspace_repository_rename(publisher_workspace *w,
	const char *name, const char *new_name, publisher_error *error)
{
	return repository_mutate(w, REPOSITORY_RENAME, name, new_name, error);
}

publisher_status publisher_workspace_open(
	const char *path, publisher_workspace **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || !path || !*path)
		return px_fail(
			error, PUBLISHER_INVALID, "Workspace path is required");
	publisher_status status = workspace_allocate(path, out, error);
	if (status != PUBLISHER_OK)
		return status;
	publisher_workspace *w = *out;
	char *db_path = px_join(w->path, ".publisher/state.sqlite3");
	char observation[256];
	status = db_path ? px_source_stat(db_path, observation, error)
			 : memory(error);
	if (status == PUBLISHER_OK &&
		sqlite3_open_v2(db_path, &w->db, SQLITE_OPEN_READWRITE, NULL) !=
			SQLITE_OK)
		status = px_db_error(w->db, error);
	free(db_path);
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db,
			"PRAGMA foreign_keys=ON;"
			"PRAGMA trusted_schema=OFF",
			error);
	if (status == PUBLISHER_OK)
		status = workspace_pragma(w,
			"PRAGMA application_id", 1347764786,
			"Unsupported legacy workspace; preserve files/releases "
			"and initialize a new draft from a published release",
			error);
	if (status == PUBLISHER_OK)
		status = workspace_pragma(w, "PRAGMA user_version", 2,
			"Unsupported workspace schema", error);
	if (status == PUBLISHER_OK)
		status = workspace_layout(w, error);
	const char *required[] = {"archives", "arguments",
		"entrypoint", "baseline_archives", "baseline_arguments",
		"baseline_entrypoint"};
	for (size_t i = 0; status == PUBLISHER_OK && i < 6; ++i) {
		char *value = NULL;
		status = get_setting(w, required[i], &value, error);
		free(value);
	}
	if (status == PUBLISHER_OK)
		status = connections_load(w, error);
	int present = 0;
	if (status == PUBLISHER_OK)
		status = draft_presence(w, &present, error);
	if (status != PUBLISHER_OK)
		publisher_workspace_close(out);
	return status;
}

static publisher_status entrypoint_impl(publisher_workspace *w,
	const char *input, const char *const *arguments, size_t count,
	publisher_error *error);
static publisher_status select_impl(publisher_workspace *w,
	const char *input, const char *version,
	const publisher_select_options *options, int own_transaction,
	publisher_progress_fn progress, void *state, publisher_error *error,
	px_authoring_store *pack);
static publisher_status snapshot(publisher_workspace *w, const char *name,
	publisher_release **out, publisher_buffer **bytes,
	publisher_error *error);

static publisher_status import_snapshot(publisher_workspace *w,
	const publisher_release_info *info, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"INSERT INTO working VALUES(?,?,?,?)", &statement, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < info->entry_count;
		++i) {
		const publisher_release_entry *entry = &info->entries[i];
		status = px_progress(progress, state, "initialize", entry->name,
			i, info->entry_count, error);
		if (status != PUBLISHER_OK)
			break;
		status = px_db_bind_text(w->db,
			statement, 1, entry->name, status, error);
		status = px_db_bind_text(w->db,
			statement, 2, entry->version, status, error);
		sqlite3_bind_int(statement, 3, entry->kind);
		status = px_db_bind_text(w->db,
			statement, 4, entry->archive, status, error);
		if (status == PUBLISHER_OK &&
			sqlite3_step(statement) != SQLITE_DONE)
			status = px_db_error(w->db, error);
		sqlite3_reset(statement);
	}
	sqlite3_finalize(statement);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "initialize", w->path,
			info->entry_count, info->entry_count, error);
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db,
			"INSERT INTO baseline SELECT name,version,"
			"kind,archive FROM working",
			error);
	if (status == PUBLISHER_OK)
		status = import_archives(w, info, progress, state, error);
	if (status == PUBLISHER_OK)
		status = entrypoint_impl(w, info->entrypoint,
			info->run_arguments, info->run_argument_count, error);
	if (status == PUBLISHER_OK) {
		status = px_db_execute(w->db,
			"INSERT OR REPLACE INTO settings SELECT "
			"'baseline_'||key,value FROM settings WHERE key IN "
			"('entrypoint','arguments','archives')",
			error);
	}
	if (status == PUBLISHER_OK)
		status = setting(w, "draft_present", "1", error);
	return status;
}

static publisher_status replace_draft_impl(publisher_workspace *w,
	const publisher_release *base,
	const publisher_repository_versions *versions, const px_pack_view *view,
	int default_archive,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	publisher_status status = px_db_execute(w->db,
		"DELETE FROM working; DELETE FROM baseline; DELETE FROM edited;"
		"DELETE FROM settings WHERE key='release_edit'",
		error);
	publisher_release_info empty = {};
	const publisher_release_info *info = base
		? publisher_release_info_get(base) : &empty;
	if (status == PUBLISHER_OK)
		status = import_snapshot(w, info, progress, state, error);
	if (status == PUBLISHER_OK && default_archive)
		status = archive_add(w, "piggs/assets.hogg", error);
	const publisher_repository_version *items =
		publisher_repository_versions_data(versions);
	size_t count = publisher_repository_versions_count(versions);
	const char *last = NULL;
	px_authoring_store pack = {};
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const px_pack_entry *entry = px_pack_find(view,
			items[i].version);
		if (view && view->packed &&
			(!entry || entry->status != PX_PACK_AVAILABLE))
			continue;
		if (last && !strcmp(last, items[i].name))
			continue;
		last = items[i].name;
		status = select_impl(w, items[i].name, items[i].version,
			NULL, 0, progress, state, error, &pack);
	}
	px_store_clear(&pack);
	publisher_release *validated = NULL;
	if (status == PUBLISHER_OK)
		status = snapshot(w, "draft", &validated, NULL, error);
	publisher_release_free(&validated);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "reset draft",
			w->path, 1, 1, error);
	return status;
}

static publisher_status replace_draft(publisher_workspace *w,
	const publisher_release *base,
	const publisher_repository_versions *versions, const px_pack_view *view,
	int default_archive,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	publisher_status status = px_db_execute(w->db, "BEGIN IMMEDIATE",
		error);
	if (status != PUBLISHER_OK)
		return status;
	status = replace_draft_impl(w, base, versions, view, default_archive,
		progress, state, error);
	return finish_transaction(w, status, NULL, error);
}

static publisher_status read_draft_base(publisher_workspace *w,
	const char *input, int names, publisher_progress_fn progress,
	void *state, publisher_release **out, publisher_error *error)
{
	*out = NULL;
	if (!input)
		return PUBLISHER_OK;
	if (names && px_identifier(input)) {
		publisher_status status = publisher_read_release(
			w->releases, input, progress, state, out, error);
		if (status != PUBLISHER_NOT_FOUND)
			return status;
	}
	publisher_buffer *bytes = NULL;
	publisher_status status = names
		? px_read_document(input, PX_RELEASE_LIMIT, progress, state,
			&bytes, error)
		: px_read_file(input, PX_RELEASE_LIMIT, progress, state,
			&bytes, error);
	if (status == PUBLISHER_OK)
		status = publisher_release_decode(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), out, error);
	publisher_buffer_free(&bytes);
	return status;
}

publisher_status px_workspace_reset(publisher_workspace *w,
	const char *release_file, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	status = px_progress(progress, state, "reset draft", w->path, 0, 1,
		error);
	publisher_release *base = NULL;
	if (status == PUBLISHER_OK)
		status = read_draft_base(w, release_file, 0, progress, state,
			&base, error);
	if (status == PUBLISHER_OK)
		status = replace_draft(w, base, NULL, NULL, 0, progress, state,
			error);
	publisher_release_free(&base);
	return leave(w, status);
}

publisher_status px_workspace_create_draft(publisher_workspace *w,
	const char *base, int latest, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	if (latest != 0 && latest != 1)
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"Latest versions must be enabled or disabled"));
	if (latest && !w->files)
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"Choose a file repository before including latest "
			"versions"));
	status = px_progress(progress, state, "reset draft", w->path, 0, 1,
		error);
	publisher_release *copied = NULL;
	if (status == PUBLISHER_OK)
		status = read_draft_base(w, base && *base ? base : NULL, 1,
			progress, state, &copied, error);
	publisher_repository_versions *versions = NULL;
	px_pack_view *view = NULL;
	if (status == PUBLISHER_OK && latest)
		status = publisher_list_versions(w->files, &versions, error);
	if (status == PUBLISHER_OK && latest)
		status = px_pack_inventory(w->files, versions, &view, error);
	if (status == PUBLISHER_OK)
		status = replace_draft(w, copied, versions, view,
			!base || !*base, progress, state, error);
	px_pack_view_free(&view);
	publisher_repository_versions_free(&versions);
	publisher_release_free(&copied);
	return leave(w, status);
}

static publisher_status recorded_completion(publisher_workspace *w,
	char **out, publisher_error *error)
{
	*out = NULL;
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"SELECT value FROM settings WHERE key='last_completed_release'",
		&statement, error);
	if (status != PUBLISHER_OK)
		return status;
	int code = sqlite3_step(statement);
	if (code == SQLITE_ROW &&
		sqlite3_column_type(statement, 0) == SQLITE_TEXT) {
		int length = sqlite3_column_bytes(statement, 0);
		const char *name =
			(const char *)sqlite3_column_text(statement, 0);
		if (!name)
			status = memory(error);
		else if (length > 0 && length <= 64 &&
			!memchr(name, 0, (size_t)length) &&
			px_identifier(name)) {
			*out = px_strdup(name);
			if (!*out)
				status = memory(error);
		}
	} else if (code != SQLITE_ROW && code != SQLITE_DONE)
		status = px_db_error(w->db, error);
	sqlite3_finalize(statement);
	return status;
}

static publisher_status release_mtime(publisher_workspace *w,
	const char *name, int64_t *seconds, uint32_t *nanoseconds,
	publisher_error *error)
{
	char relative[128];
	snprintf(relative, sizeof(relative), "snapshots/%s.bin", name);
	char *path = px_join(w->releases, relative);
	publisher_status status = path ? px_file_mtime(path, seconds,
		nanoseconds, error) : memory(error);
	free(path);
	return status;
}

publisher_status px_workspace_default_base(publisher_workspace *w,
	const char *fallback, char **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	char *recorded = NULL;
	status = recorded_completion(w, &recorded, error);
	int64_t seconds = 0;
	uint32_t nanoseconds = 0;
	if (status == PUBLISHER_OK && recorded) {
		status = release_mtime(w, recorded, &seconds, &nanoseconds,
			error);
		if (status == PUBLISHER_OK) {
			*out = recorded;
			return leave(w, status);
		}
		if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			status = PUBLISHER_OK;
		}
	}
	free(recorded);
	publisher_strings *names = NULL;
	if (status == PUBLISHER_OK)
		status = px_named_documents(w->releases, "snapshots", ".bin",
			&names, error);
	const char *chosen = NULL;
	int64_t newest = 0;
	uint32_t newest_ns = 0;
	for (size_t i = 0; status == PUBLISHER_OK && i <
		publisher_strings_count(names); ++i) {
		const char *name = publisher_strings_data(names)[i];
		status = release_mtime(w, name, &seconds, &nanoseconds, error);
		if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			status = PUBLISHER_OK;
			continue;
		}
		if (status == PUBLISHER_OK && (!chosen || seconds > newest ||
			(seconds == newest && nanoseconds > newest_ns))) {
			chosen = name;
			newest = seconds;
			newest_ns = nanoseconds;
		}
	}
	if (status == PUBLISHER_OK && !chosen) {
		chosen = fallback ? fallback : "";
		size_t size = strlen(chosen);
		if (size >= 65536 || px_utf8_prefix(chosen, size) != size ||
			strstr(chosen, "://"))
			status = px_fail(error, PUBLISHER_INVALID,
				"Default base needs a local name or path");
	}
	if (status == PUBLISHER_OK) {
		*out = px_strdup(chosen);
		if (!*out)
			status = memory(error);
	}
	publisher_strings_free(&names);
	return leave(w, status);
}

static publisher_status initialize_file_repository(const char *files,
	bool packed, publisher_error *error)
{
	if (packed) {
		publisher_strings *children = NULL;
		publisher_status status = px_list(files, &children, error);
		if (status == PUBLISHER_OK &&
			!publisher_strings_count(children))
			status = px_pack_init(files, error);
		publisher_strings_free(&children);
		return status;
	}
	bool managed = false;
	publisher_status status = px_pack_managed(files, &managed, error);
	if (status != PUBLISHER_OK)
		return status;
	char *catalog = px_join(files, px_catalog_path);
	if (!catalog)
		return memory(error);
	status = px_inspect(catalog, 0, error);
	free(catalog);
	if (status != PUBLISHER_NOT_FOUND)
		return status;
	if (managed)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Managed packed repository is missing its catalog");
	px_clear(error);
	status = PUBLISHER_OK;
	const char *children[] = {"versions", "objects"};
	for (size_t i = 0; status == PUBLISHER_OK && i < 2; ++i) {
		char *directory = px_join(files, children[i]);
		status = directory ? px_mkdirs(directory, error) :
			memory(error);
		free(directory);
	}
	return status;
}

static inline publisher_status initialize_workspace(publisher_workspace *w,
	const publisher_init_options *options, int deferred, bool packed,
	publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	if (deferred) {
		free(w->files);
		w->files = NULL;
	} else if (options->file_repository) {
		char *primary = NULL;
		status = repository_normalize(options->file_repository,
			&primary, error);
		if (status == PUBLISHER_OK) {
			free(w->files);
			w->files = primary;
		}
	}
	const char *children[] = {".publisher", "releases/snapshots",
		"releases/channels"};
	for (size_t i = 0; status == PUBLISHER_OK && i < 3; ++i) {
		char *directory = px_join(w->path, children[i]);
		status = directory ? px_mkdirs(directory, error)
			: memory(error);
		free(directory);
	}
	if (status == PUBLISHER_OK && w->files)
		status = initialize_file_repository(w->files, packed, error);
	char *db_path = w ? px_join(w->path, ".publisher/state.sqlite3") : NULL;
	if (status == PUBLISHER_OK &&
		(!db_path || sqlite3_open_v2(db_path, &w->db,
				     SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
				     NULL) != SQLITE_OK))
		status = db_path ? px_db_error(w->db, error) : memory(error);
	free(db_path);
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db, schema, error);
	if (status == PUBLISHER_OK)
		status = setting(w, "file_repository", w->files, error);
	if (status == PUBLISHER_OK && deferred)
		status = setting(w, "file_repositories", "[]", error);
	if (status == PUBLISHER_OK)
		status = setting(w, "draft_present", deferred ? "0" : "1",
			error);
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db,
			"INSERT INTO settings VALUES"
			"('archives','[]'),('arguments','[]'),('entrypoint','')"
			","
			"('baseline_archives','[]'),('baseline_arguments','[]')"
			","
			"('baseline_entrypoint','')",
			error);
	if (status == PUBLISHER_OK)
		status = connections_load(w, error);
	char *connections = NULL;
	if (status == PUBLISHER_OK)
		status = connections_encode(w->repositories, &connections,
			error);
	if (status == PUBLISHER_OK)
		status = setting(w, "file_repositories", connections, error);
	free(connections);
	return status;
}

publisher_status px_workspace_has_draft(publisher_workspace *w, int *out,
	publisher_error *error)
{
	if (out)
		*out = 0;
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!out)
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"Draft presence output is required"));
	status = draft_presence(w, out, error);
	return leave(w, status);
}

publisher_status px_workspace_repository_create(publisher_workspace *w,
	const char *name, publisher_error *error)
{
	return repository_mutate(w, REPOSITORY_CREATE, name, NULL, error);
}

static publisher_status workspace_init(const char *path,
	const publisher_init_options *options, int deferred, bool packed,
	const char *expected, publisher_progress_fn progress, void *state,
	publisher_workspace **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	publisher_init_options empty = {};
	if (!options)
		options = &empty;
	if (!out || !path || !*path ||
		(expected && (!options->channel ||
			!px_digest_valid(expected, 64))) ||
		(options->file_repository && (!*options->file_repository ||
			strstr(options->file_repository, "://"))) ||
		(options->release_repository &&
			(!!options->release + !!options->channel != 1)) ||
		(!options->release_repository &&
			(options->release || options->channel)) ||
		(options->release_file && (!*options->release_file ||
			strstr(options->release_file, "://") ||
			options->release_repository || options->release ||
			options->channel)))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid initialization options");
	publisher_release *base = NULL;
	publisher_buffer *channel = NULL;
	publisher_status status =
		px_progress(progress, state, "initialize", path, 0, 1, error);
	if (status != PUBLISHER_OK)
		return status;
	if (options->release_file) {
		publisher_buffer *bytes = NULL;
		status = px_read_file(options->release_file, PX_RELEASE_LIMIT,
			progress, state, &bytes, error);
		if (status == PUBLISHER_OK)
			status = publisher_release_decode(
				publisher_buffer_data(bytes),
				publisher_buffer_size(bytes), &base, error);
		publisher_buffer_free(&bytes);
	} else if (expected) {
		char revision[65];
		status = publisher_read_channel_revision(
			options->release_repository, options->channel, progress,
			state, &base, revision, error);
		if (status == PUBLISHER_OK && strcmp(revision, expected)) {
			publisher_release_free(&base);
			px_log("error", "initialize", "base_changed",
				PUBLISHER_CONFLICT, options->release_repository,
				"publisher", 0, 0, options->channel);
			return px_fail(error, PUBLISHER_CONFLICT,
				"Channel moved, review the base again");
		}
	} else if (options->release_repository) {
		const char *name = options->release;
		if (options->channel) {
			status = publisher_read_channel(
				options->release_repository, options->channel,
				progress, state, &channel, error);
			name = channel ? (const char *)publisher_buffer_data(
						 channel)
				       : NULL;
		}
		if (status == PUBLISHER_OK)
			status = publisher_read_release(
				options->release_repository, name,
				progress, state, &base, error);
	}
	publisher_buffer_free(&channel);
	if (status != PUBLISHER_OK)
		return status;
	publisher_strings *existing = NULL;
	status = workspace_allocate(path, out, error);
	publisher_workspace *w = *out;
	if (status == PUBLISHER_OK)
		status = px_list(w->path, &existing, error);
	if (status == PUBLISHER_OK && existing->count)
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Workspace directory is not empty");
	publisher_strings_free(&existing);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "initialize", path, 0, 1,
			error);
	if (status == PUBLISHER_OK)
		status = initialize_workspace(w, options, deferred, packed,
			error);
	if (status == PUBLISHER_OK && base) {
		status = px_db_execute(w->db, "BEGIN", error);
		if (status == PUBLISHER_OK)
			status = import_snapshot(
				w, publisher_release_info_get(base), progress,
				state, error);
		if (status == PUBLISHER_OK)
			status = px_db_execute(w->db, "COMMIT", error);
		else
			sqlite3_exec(w->db, "ROLLBACK", NULL, NULL, NULL);
	}
	publisher_release_free(&base);
	if (status != PUBLISHER_OK)
		publisher_workspace_close(out);
	return status;
}

publisher_status publisher_workspace_init(const char *path,
	const publisher_init_options *options,
	publisher_progress_fn progress, void *state, publisher_workspace **out,
	publisher_error *error)
{
	return workspace_init(path, options, 0, false, NULL, progress,
		state, out, error);
}

publisher_status px_workspace_init_packed(const char *path,
	const publisher_init_options *options, const char *expected,
	publisher_progress_fn progress, void *state, publisher_workspace **out,
	publisher_error *error)
{
	return workspace_init(path, options, 0, true, expected, progress,
		state, out, error);
}

publisher_status px_workspace_init_deferred(const char *path,
	publisher_progress_fn progress, void *state, publisher_workspace **out,
	publisher_error *error)
{
	return workspace_init(path, NULL, 1, true, NULL, progress, state,
		out, error);
}

static publisher_status read_selection(sqlite3_stmt *statement,
	publisher_selection *item, publisher_error *error)
{
	publisher_status status = px_db_copy_column(statement,
		0, &item->name, error);
	if (status == PUBLISHER_OK)
		status = px_db_copy_column(statement, 1, &item->version, error);
	if (status == PUBLISHER_OK && sqlite3_column_type(statement, 2) !=
		SQLITE_INTEGER)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid saved file kind");
	sqlite3_int64 kind = status == PUBLISHER_OK
		? sqlite3_column_int64(statement, 2) : 0;
	if (status == PUBLISHER_OK && kind != PUBLISHER_ASSET &&
		kind != PUBLISHER_LOOSE)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid saved file kind");
	if (status == PUBLISHER_OK) {
		item->kind = (publisher_file_kind)kind;
		status = px_db_copy_column(statement, 3, &item->archive, error);
	}
	if (status == PUBLISHER_OK && (!item->name || !item->version ||
		(item->kind == PUBLISHER_ASSET &&
			(!item->archive || !px_archive_name(item->archive))) ||
		(item->kind == PUBLISHER_LOOSE && item->archive)))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid exact selection");
	if (status == PUBLISHER_OK)
		status = validate_saved_reference(item->name, item->version,
			error);
	return status;
}

static publisher_status selections_read(publisher_workspace *w,
	const char *query, const char *name, publisher_selections **out,
	publisher_error *error)
{
	*out = (publisher_selections *)calloc(1, sizeof(**out));
	if (!*out)
		return memory(error);
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		query, &statement, error);
	if (name && status == PUBLISHER_OK)
		status = px_db_bind_text(w->db,
			statement, 1, name, status, error);
	int code = SQLITE_DONE;
	while (status == PUBLISHER_OK &&
		(code = sqlite3_step(statement)) == SQLITE_ROW) {
		publisher_selection *items = (publisher_selection *)realloc(
			(*out)->items, ((*out)->count + 1) * sizeof(*items));
		if (!items) {
			status = memory(error);
			break;
		}
		(*out)->items = items;
		publisher_selection *item = &items[(*out)->count++];
		memset(item, 0, sizeof(*item));
		status = read_selection(statement, item, error);
	}
	if (status == PUBLISHER_OK && code != SQLITE_DONE)
		status = px_db_error(w->db, error);
	sqlite3_finalize(statement);
	if (status != PUBLISHER_OK)
		publisher_selections_free(out);
	return status;
}

static publisher_status selections_query(publisher_workspace *w,
	const char *name, int baseline, publisher_selections **out,
	publisher_error *error)
{
	const char *query = !name
		? "SELECT name,version,kind,archive FROM working ORDER BY name"
		: baseline
		? "SELECT name,version,kind,archive FROM baseline WHERE name=?"
		: "SELECT name,version,kind,archive FROM working WHERE name=?";
	publisher_status status = selections_read(w, query, name, out, error);
	if (status != PUBLISHER_OK || !name || (*out)->count)
		return status;
	char digest[65];
	status = px_hash(name, strlen(name), digest, error);
	if (status != PUBLISHER_OK)
		return status;
	publisher_selections_free(out);
	return selections_read(w, query, digest, out, error);
}

publisher_status publisher_workspace_selections(publisher_workspace *w,
	publisher_selections **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	return leave(w, selections_query(w, NULL, 0, out, error));
}

static publisher_status put_working(publisher_workspace *w, const char *name,
	const char *version, publisher_file_kind kind, const char *archive,
	publisher_error *error)
{
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"INSERT INTO working VALUES(?,?,?,?) ON CONFLICT(name) "
		"DO UPDATE SET version=excluded.version,kind=excluded.kind,"
		"archive=excluded.archive",
		&statement, error);
	if (status != PUBLISHER_OK)
		return status;
	status = px_db_bind_text(w->db, statement, 1, name, status, error);
	status = px_db_bind_text(w->db, statement, 2, version, status, error);
	sqlite3_bind_int(statement, 3, kind);
	status = px_db_bind_text(w->db, statement, 4, archive, status, error);
	status = px_db_done(w->db, statement, error, status);
	if (status == PUBLISHER_OK)
		status = mark_edited(w, name, error);
	if (status == PUBLISHER_OK)
		status = archive_add(w, archive, error);
	return status;
}

static publisher_status safe_archive(
	const char *input, char **out, publisher_error *error)
{
	publisher_status status = px_normalize_owned(input, out, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!px_archive_name(*out)) {
		free(*out);
		*out = NULL;
		return px_fail(error, PUBLISHER_INVALID,
			"Archive destination must end in .hogg");
	}
	return PUBLISHER_OK;
}

static publisher_status resolve_working_key(publisher_workspace *w,
	char **name, publisher_error *error)
{
	char digest[65];
	publisher_status status = px_hash(*name, strlen(*name), digest, error);
	sqlite3_stmt *statement = NULL;
	if (status == PUBLISHER_OK)
		status = px_db_prepare(w->db,
			"SELECT name FROM working WHERE name=?1 OR name=?2 "
			"ORDER BY name=?1 DESC LIMIT 1", &statement, error);
	status = px_db_bind_text(w->db, statement, 1, *name, status, error);
	status = px_db_bind_text(w->db, statement, 2, digest, status, error);
	if (status == PUBLISHER_OK) {
		int code = sqlite3_step(statement);
		if (code == SQLITE_ROW) {
			const char *key = NULL;
			status = px_db_copy_column(statement, 0, &key, error);
			if (status == PUBLISHER_OK) {
				free(*name);
				*name = (char *)key;
			}
		} else if (code != SQLITE_DONE) {
			status = px_db_error(w->db, error);
		}
	}
	sqlite3_finalize(statement);
	return status;
}

static publisher_status clear_selected_entrypoint(publisher_workspace *w,
	const char *name, publisher_error *error)
{
	char *entrypoint = NULL;
	publisher_status status = get_setting(w, "entrypoint", &entrypoint,
		error);
	char digest[65] = {};
	if (status == PUBLISHER_OK && entrypoint && *entrypoint)
		status = px_hash(entrypoint, strlen(entrypoint), digest, error);
	if (status == PUBLISHER_OK && (equal(name, entrypoint) ||
		equal(name, digest))) {
		status = setting(w, "entrypoint", "", error);
		if (status == PUBLISHER_OK)
			status = setting(w, "arguments", "[]", error);
	}
	free(entrypoint);
	return status;
}

publisher_status publisher_workspace_remove(
	publisher_workspace *w, const char *input, publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	char *name = NULL;
	status = px_normalize_owned(input, &name, error);
	int transaction = 0;
	if (status == PUBLISHER_OK) {
		status = px_db_execute(w->db, "BEGIN IMMEDIATE", error);
		transaction = status == PUBLISHER_OK;
	}
	if (status == PUBLISHER_OK)
		status = resolve_working_key(w, &name, error);
	sqlite3_stmt *statement = NULL;
	if (status == PUBLISHER_OK)
		status = px_db_prepare(w->db,
			"DELETE FROM working WHERE name=?",
			&statement, error);
	if (status == PUBLISHER_OK) {
		status = px_db_bind_text(w->db,
			statement, 1, name, status, error);
		status = px_db_done(w->db, statement, error, status);
	}
	if (status == PUBLISHER_OK)
		status = mark_edited(w, name, error);
	if (status == PUBLISHER_OK)
		status = clear_selected_entrypoint(w, name, error);
	if (transaction)
		status = finish_transaction(w, status, NULL, error);
	free(name);
	return leave(w, status);
}

static publisher_status select_impl(publisher_workspace *w,
	const char *input, const char *version,
	const publisher_select_options *options, int own_transaction,
	publisher_progress_fn progress, void *state, publisher_error *error,
	px_authoring_store *pack)
{
	publisher_status status = PUBLISHER_OK;
	publisher_select_options defaults = {};
	if (!options)
		options = &defaults;
	if (options->kind != PUBLISHER_AUTO &&
		options->kind != PUBLISHER_ASSET &&
		options->kind != PUBLISHER_LOOSE)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid install destination");
	if (options->kind == PUBLISHER_LOOSE && options->archive)
		return px_fail(error, PUBLISHER_INVALID,
			"Loose files cannot have an archive destination");
	char *name = NULL;
	status = px_normalize_owned(input, &name, error);
	publisher_fingerprint_info fingerprint = {};
	if (status == PUBLISHER_OK)
		status = publisher_fingerprint_decode(version, &fingerprint,
			error);
	if (status == PUBLISHER_OK)
		status = px_reference_name(name, version) ? PUBLISHER_OK
			: px_fail(error, PUBLISHER_INTEGRITY,
				"Fingerprint belongs to another name");
	publisher_version *metadata = NULL;
	if (status == PUBLISHER_OK)
		status = known_version(w, name, version, &metadata, error,
			pack);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "select", name, 0, 1,
			error);
	int transaction = 0;
	if (status == PUBLISHER_OK && own_transaction) {
		status = px_db_execute(w->db, "BEGIN IMMEDIATE", error);
		transaction = status == PUBLISHER_OK;
	}
	publisher_selections *old = NULL;
	if (status == PUBLISHER_OK)
		status = selections_query(w, name, 0, &old, error);
	publisher_file_kind kind = options->kind;
	if (status == PUBLISHER_OK && kind == PUBLISHER_AUTO) {
		if (options->archive)
			kind = PUBLISHER_ASSET;
		else if (old->count)
			kind = old->items[0].kind;
		else
			kind = PUBLISHER_ASSET;
	}
	char *archive = NULL;
	if (status == PUBLISHER_OK && kind == PUBLISHER_ASSET) {
		const char *fallback = old->count && old->items[0].archive
			? old->items[0].archive : "piggs/assets.hogg";
		status = safe_archive(options->archive ? options->archive
			: fallback, &archive, error);
	}
	if (status == PUBLISHER_OK && old->count &&
		strcmp(name, old->items[0].name)) {
		char *key = px_strdup(old->items[0].name);
		if (!key)
			status = memory(error);
		else {
			free(name);
			name = key;
		}
	}
	if (status == PUBLISHER_OK)
		status = put_working(w, name, version, kind, archive, error);
	if (status == PUBLISHER_OK && kind == PUBLISHER_ASSET &&
		old->count && old->items[0].kind == PUBLISHER_LOOSE)
		status = clear_selected_entrypoint(w, name, error);
	if (status == PUBLISHER_OK)
		status = setting(w, "draft_present", "1", error);
	if (transaction)
		status = finish_transaction(w, status, NULL, error);
	free(name);
	free(archive);
	publisher_version_free(&metadata);
	publisher_selections_free(&old);
	return status;
}

publisher_status publisher_workspace_select(publisher_workspace *w,
	const char *input, const char *version,
	const publisher_select_options *options,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	px_authoring_store pack = {};
	status = select_impl(w, input, version, options, 1, progress, state,
		error, &pack);
	px_store_clear(&pack);
	return leave(w, status);
}

static publisher_status change_append(publisher_changes *r, const char *name,
	publisher_change_kind kind, const char *before, const char *after,
	publisher_error *error)
{
	publisher_change *items = (publisher_change *)realloc(
		r->items, (r->count + 1) * sizeof(*items));
	if (!items)
		return memory(error);
	r->items = items;
	publisher_change *item = &items[r->count++];
	item->name = px_strdup(name);
	item->kind = kind;
	item->before_version = before ? px_strdup(before) : NULL;
	item->after_version = after ? px_strdup(after) : NULL;
	return item->name && (!before || item->before_version) &&
			       (!after || item->after_version)
		       ? PUBLISHER_OK
		       : memory(error);
}


static int contains(const publisher_strings *set, const char *name)
{
	return set->count && bsearch(&name, set->items, set->count,
		sizeof(*set->items), px_string_compare);
}

static void sort_strings(publisher_strings *set)
{
	if (set->count > 1)
		qsort(set->items, set->count, sizeof(*set->items),
			px_string_compare);
}

static publisher_status archive_settings(publisher_workspace *w,
	const char *key, publisher_strings *out, publisher_error *error)
{
	char *saved = NULL;
	publisher_status status = get_setting(w, key, &saved, error);
	yyjson_doc *doc = saved ? yyjson_read(saved, strlen(saved), 0) : NULL;
	if (status == PUBLISHER_OK && !doc)
		status = memory(error);
	if (doc) {
		size_t index, maximum;
		yyjson_val *value;
		yyjson_arr_foreach(yyjson_doc_get_root(doc), index, maximum,
			value) {
			if (status != PUBLISHER_OK)
				break;
			status = string_append(out, yyjson_get_str(value),
				error);
		}
	}
	free(saved);
	yyjson_doc_free(doc);
	sort_strings(out);
	return status;
}

static void clear_strings(publisher_strings *set)
{
	for (size_t i = 0; i < set->count; ++i)
		free(set->items[i]);
	free(set->items);
}

static publisher_status require_draft(publisher_workspace *w,
	publisher_error *error)
{
	int present = 0;
	publisher_status status = draft_presence(w, &present, error);
	if (status == PUBLISHER_OK && !present)
		status = px_fail(error, PUBLISHER_INVALID,
			"Create a draft before editing its destinations");
	return status;
}

static void unique_strings(publisher_strings *strings)
{
	sort_strings(strings);
	size_t count = 0;
	for (size_t i = 0; i < strings->count; ++i) {
		char *value = strings->items[i];
		if (count && !strcmp(strings->items[count - 1], value))
			free(value);
		else
			strings->items[count++] = value;
	}
	strings->count = count;
}

static publisher_status archive_exists(publisher_workspace *w,
	const char *archive, int *out, publisher_error *error)
{
	*out = 0;
	publisher_strings declared = {};
	publisher_status status = archive_settings(w, "archives", &declared,
		error);
	if (status == PUBLISHER_OK)
		*out = contains(&declared, archive);
	clear_strings(&declared);
	if (status != PUBLISHER_OK || *out)
		return status;
	sqlite3_stmt *statement = NULL;
	status = px_db_prepare(w->db, "SELECT EXISTS(SELECT 1 FROM working "
		"WHERE kind=1 AND archive=?1)", &statement, error);
	status = px_db_bind_text(w->db, statement, 1, archive, status, error);
	if (status == PUBLISHER_OK) {
		if (sqlite3_step(statement) == SQLITE_ROW)
			*out = sqlite3_column_int(statement, 0);
		else
			status = px_db_error(w->db, error);
	}
	sqlite3_finalize(statement);
	return status;
}

static publisher_status archive_drop(publisher_workspace *w,
	const char *archive, publisher_error *error)
{
	publisher_strings declared = {};
	publisher_status status = archive_settings(w, "archives", &declared,
		error);
	yyjson_mut_doc *doc = NULL;
	yyjson_mut_val *array = NULL;
	if (status == PUBLISHER_OK) {
		doc = yyjson_mut_doc_new(NULL);
		array = doc ? yyjson_mut_arr(doc) : NULL;
		if (!array)
			status = memory(error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < declared.count; ++i)
		if (strcmp(declared.items[i], archive) &&
			!yyjson_mut_arr_add_strcpy(doc, array,
				declared.items[i]))
			status = memory(error);
	char *encoded = NULL;
	if (status == PUBLISHER_OK) {
		yyjson_mut_doc_set_root(doc, array);
		encoded = yyjson_mut_write(doc, 0, NULL);
		if (!encoded)
			status = memory(error);
	}
	if (status == PUBLISHER_OK)
		status = setting(w, "archives", encoded, error);
	free(encoded);
	yyjson_mut_doc_free(doc);
	clear_strings(&declared);
	return status;
}

static int selection_name_compare(const void *left, const void *right)
{
	const publisher_selection *a = (const publisher_selection *)left;
	const publisher_selection *b = (const publisher_selection *)right;
	return strcmp(a->name, b->name);
}

static publisher_status references_copy(const publisher_selection *files,
	size_t count, int canonical, publisher_selections **out,
	publisher_error *error)
{
	*out = NULL;
	if ((count && !files) || count > SIZE_MAX / sizeof(*files))
		return px_fail(error, PUBLISHER_INVALID,
			"A valid exact-reference array is required");
	publisher_selections *result =
		(publisher_selections *)calloc(1, sizeof(*result));
	if (!result)
		return memory(error);
	result->items = count ? (publisher_selection *)calloc(count,
		sizeof(*result->items)) : NULL;
	result->count = result->items ? count : 0;
	publisher_status status = count && !result->items ? memory(error)
		: PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		publisher_selection *item = result->items + i;
		char *name = NULL;
		status = px_normalize_owned(files[i].name, &name, error);
		item->name = name;
		if (status == PUBLISHER_OK && canonical &&
			strcmp(files[i].name, name))
			status = px_fail(error, PUBLISHER_INVALID,
				"Confirmed file names must be canonical");
		publisher_fingerprint_info fingerprint = {};
		if (status == PUBLISHER_OK)
			status = publisher_fingerprint_decode(files[i].version,
				&fingerprint, error);
		if (status == PUBLISHER_OK)
			status = px_reference_name(name, files[i].version)
				? PUBLISHER_OK
				: px_fail(error, PUBLISHER_INVALID,
					"Fingerprint belongs to another name");
		if (status == PUBLISHER_OK) {
			item->version = px_strdup(files[i].version);
			if (!item->version)
				status = memory(error);
		}
	}
	if (status == PUBLISHER_OK && count > 1)
		qsort(result->items, count, sizeof(*result->items),
			selection_name_compare);
	for (size_t i = 1; status == PUBLISHER_OK && i < count; ++i)
		if (!strcmp(result->items[i - 1].name, result->items[i].name))
			status = px_fail(error, PUBLISHER_INVALID,
				"Duplicate file names in the request");
	if (status == PUBLISHER_OK)
		*out = result;
	else
		publisher_selections_free(&result);
	return status;
}

publisher_status px_workspace_layout(publisher_workspace *w,
	publisher_selections **files, publisher_strings **archives,
	publisher_error *error)
{
	if (files)
		*files = NULL;
	if (archives)
		*archives = NULL;
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!files || !archives)
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"Layout outputs are required"));
	status = px_db_execute(w->db, "BEGIN", error);
	int transaction = status == PUBLISHER_OK;
	int present = 0;
	if (status == PUBLISHER_OK)
		status = draft_presence(w, &present, error);
	if (status == PUBLISHER_OK && present)
		status = selections_query(w, NULL, 0, files, error);
	else if (status == PUBLISHER_OK) {
		*files = (publisher_selections *)calloc(1, sizeof(**files));
		if (!*files)
			status = memory(error);
	}
	if (status == PUBLISHER_OK) {
		*archives = (publisher_strings *)calloc(1, sizeof(**archives));
		if (!*archives)
			status = memory(error);
	}
	if (status == PUBLISHER_OK && present)
		status = archive_settings(w, "archives", *archives, error);
	publisher_strings *placed = NULL;
	if (status == PUBLISHER_OK && present)
		status = query_strings(w,
			"SELECT DISTINCT archive FROM working "
			"WHERE kind=1 ORDER BY archive", &placed, error);
	for (size_t i = 0; status == PUBLISHER_OK && placed &&
		i < placed->count; ++i)
		status = string_append(*archives, placed->items[i], error);
	publisher_strings_free(&placed);
	if (status == PUBLISHER_OK)
		unique_strings(*archives);
	if (transaction)
		status = finish_transaction(w, status, NULL, error);
	if (status != PUBLISHER_OK) {
		publisher_selections_free(files);
		publisher_strings_free(archives);
	}
	return leave(w, status);
}

publisher_status px_workspace_archive_add(publisher_workspace *w,
	const char *archive, publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	char *name = NULL;
	status = safe_archive(archive, &name, error);
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db, "BEGIN IMMEDIATE", error);
	int transaction = status == PUBLISHER_OK;
	if (status == PUBLISHER_OK)
		status = require_draft(w, error);
	int found = 0;
	if (status == PUBLISHER_OK)
		status = archive_exists(w, name, &found, error);
	if (status == PUBLISHER_OK && found)
		status = px_fail(error, PUBLISHER_CONFLICT,
			"The HOGG destination already exists");
	if (status == PUBLISHER_OK)
		status = archive_add(w, name, error);
	if (transaction)
		status = finish_transaction(w, status, NULL, error);
	free(name);
	return leave(w, status);
}

publisher_status px_workspace_archive_remove(publisher_workspace *w,
	const char *archive, const publisher_selection *expected, size_t count,
	publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	char *name = NULL;
	status = safe_archive(archive, &name, error);
	publisher_selections *confirmed = NULL, *current = NULL;
	if (status == PUBLISHER_OK)
		status = references_copy(expected, count, 1, &confirmed, error);
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db, "BEGIN IMMEDIATE", error);
	int transaction = status == PUBLISHER_OK;
	if (status == PUBLISHER_OK)
		status = require_draft(w, error);
	int found = 0;
	if (status == PUBLISHER_OK)
		status = archive_exists(w, name, &found, error);
	if (status == PUBLISHER_OK)
		status = selections_read(w,
			"SELECT name,version,kind,archive FROM working "
			"WHERE kind=1 AND archive=? ORDER BY name", name,
			&current, error);
	int matched = found && current && current->count == count;
	for (size_t i = 0; status == PUBLISHER_OK && matched && i < count;
		++i) {
		const publisher_selection *a = current->items + i;
		const publisher_selection *b = confirmed->items + i;
		matched = equal(a->name, b->name) &&
			equal(a->version, b->version);
	}
	if (status == PUBLISHER_OK && !matched)
		status = px_fail(error, PUBLISHER_CONFLICT,
			"The HOGG contents changed; review removal again");
	char *entrypoint = NULL;
	if (status == PUBLISHER_OK && count)
		status = get_setting(w, "entrypoint", &entrypoint, error);
	int clear_launch = 0;
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		status = mark_edited(w, current->items[i].name, error);
		clear_launch |= equal(entrypoint, current->items[i].name);
	}
	sqlite3_stmt *statement = NULL;
	if (status == PUBLISHER_OK)
		status = px_db_prepare(w->db,
			"DELETE FROM working WHERE kind=1 AND archive=?",
			&statement, error);
	if (status == PUBLISHER_OK) {
		status = px_db_bind_text(w->db, statement, 1, name, status,
			error);
		status = px_db_done(w->db, statement, error, status);
	}
	if (status == PUBLISHER_OK)
		status = archive_drop(w, name, error);
	if (status == PUBLISHER_OK && clear_launch)
		status = setting(w, "entrypoint", "", error);
	if (status == PUBLISHER_OK && clear_launch)
		status = setting(w, "arguments", "[]", error);
	if (transaction)
		status = finish_transaction(w, status, NULL, error);
	free(entrypoint);
	free(name);
	publisher_selections_free(&confirmed);
	publisher_selections_free(&current);
	return leave(w, status);
}

publisher_status px_workspace_select_into(publisher_workspace *w,
	publisher_file_kind kind, const char *archive,
	const publisher_selection *files, size_t count,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!count || !files ||
		(kind != PUBLISHER_ASSET && kind != PUBLISHER_LOOSE) ||
		(kind == PUBLISHER_LOOSE && archive))
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"An explicit destination and files are required"));
	char *name = NULL;
	if (kind == PUBLISHER_ASSET)
		status = safe_archive(archive, &name, error);
	publisher_selections *prepared = NULL;
	if (status == PUBLISHER_OK)
		status = references_copy(files, count, 0, &prepared, error);
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db, "BEGIN IMMEDIATE", error);
	int transaction = status == PUBLISHER_OK;
	if (status == PUBLISHER_OK)
		status = require_draft(w, error);
	int found = 0;
	if (status == PUBLISHER_OK && kind == PUBLISHER_ASSET)
		status = archive_exists(w, name, &found, error);
	if (status == PUBLISHER_OK && kind == PUBLISHER_ASSET && !found)
		status = px_fail(error, PUBLISHER_CONFLICT,
			"The HOGG destination changed; refresh the draft");
	publisher_select_options options = {kind, name};
	px_authoring_store pack = {};
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i)
		status = select_impl(w, files[i].name, files[i].version,
			&options, 0, progress, state, error, &pack);
	px_store_clear(&pack);
	if (transaction)
		status = finish_transaction(w, status, NULL, error);
	free(name);
	publisher_selections_free(&prepared);
	return leave(w, status);
}

publisher_status px_workspace_draft_empty(publisher_workspace *w,
	int *out, publisher_error *error)
{
	if (out)
		*out = 0;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	sqlite3_stmt *statement = NULL;
	status = px_db_prepare(w->db,
		"SELECT NOT EXISTS(SELECT 1 FROM working UNION ALL "
		"SELECT 1 FROM baseline) AND NOT EXISTS(SELECT 1 FROM "
		"settings WHERE key IN ('entrypoint','baseline_entrypoint') "
		"AND value<>'')", &statement, error);
	int empty = 0;
	if (status == PUBLISHER_OK) {
		if (sqlite3_step(statement) == SQLITE_ROW)
			empty = sqlite3_column_int(statement, 0);
		else
			status = px_db_error(w->db, error);
	}
	sqlite3_finalize(statement);
	const char *keys[] = {"archives", "baseline_archives"};
	for (size_t i = 0; status == PUBLISHER_OK && empty && i < 2; ++i) {
		char *encoded = NULL;
		status = get_setting(w, keys[i], &encoded, error);
		yyjson_doc *doc = status == PUBLISHER_OK
			? yyjson_read(encoded, strlen(encoded), 0) : NULL;
		if (status == PUBLISHER_OK && !doc)
			status = memory(error);
		if (status == PUBLISHER_OK)
			empty = yyjson_arr_size(yyjson_doc_get_root(doc)) == 0;
		yyjson_doc_free(doc);
		free(encoded);
	}
	if (status == PUBLISHER_OK)
		*out = empty;
	return leave(w, status);
}

static publisher_status archive_status(publisher_workspace *w,
	publisher_changes *changes, publisher_error *error)
{
	publisher_strings before = {};
	publisher_strings after = {};
	publisher_strings candidates = {};
	publisher_strings *placements = NULL;
	publisher_strings *explained = NULL;
	publisher_status status = archive_settings(w, "baseline_archives",
		&before, error);
	if (status == PUBLISHER_OK)
		status = archive_settings(w, "archives", &after, error);
	for (size_t side = 0; status == PUBLISHER_OK && side < 2; ++side) {
		const publisher_strings *set = side ? &after : &before;
		const publisher_strings *other = side ? &before : &after;
		for (size_t i = 0; status == PUBLISHER_OK && i < set->count;
			++i)
			if (!contains(other, set->items[i]))
				status = string_append(&candidates,
					set->items[i], error);
	}
	if (status == PUBLISHER_OK)
		status = query_strings(w,
			"SELECT b.archive FROM edited e CROSS JOIN baseline b "
			"ON b.name=e.name WHERE b.kind=1 UNION "
			"SELECT b.archive FROM edited e CROSS JOIN working b "
			"ON b.name=e.name WHERE b.kind=1", &placements, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < placements->count;
		++i)
		status = string_append(&candidates, placements->items[i],
			error);
	if (status == PUBLISHER_OK)
		status = query_strings(w,
			"SELECT b.archive FROM edited e CROSS JOIN baseline b "
			"ON b.name=e.name LEFT JOIN working a ON a.name=e.name "
			"WHERE b.kind=1 AND (a.kind IS NOT b.kind OR "
			"a.archive IS NOT b.archive) UNION "
			"SELECT b.archive FROM edited e CROSS JOIN working b "
			"ON b.name=e.name "
			"LEFT JOIN baseline a ON a.name=e.name "
			"WHERE b.kind=1 AND (a.kind IS NOT b.kind OR "
			"a.archive IS NOT b.archive)", &explained, error);
	sqlite3_stmt *statement = NULL;
	if (status == PUBLISHER_OK)
		status = px_db_prepare(w->db,
			"SELECT EXISTS(SELECT 1 FROM baseline "
			"WHERE kind=1 AND archive=?1),"
			"EXISTS(SELECT 1 FROM working "
			"WHERE kind=1 AND archive=?1)", &statement, error);
	int changed = 0;
	for (size_t i = 0; status == PUBLISHER_OK && !changed &&
		i < candidates.count; ++i) {
		const char *name = candidates.items[i];
		if (contains(explained, name))
			continue;
		status = px_db_bind_text(w->db,
			statement, 1, name, status, error);
		if (status != PUBLISHER_OK)
			break;
		if (sqlite3_step(statement) != SQLITE_ROW) {
			status = px_db_error(w->db, error);
			break;
		}
		int a = contains(&before, name) ||
			sqlite3_column_int(statement, 0);
		int b = contains(&after, name) ||
			sqlite3_column_int(statement, 1);
		changed = a != b;
		sqlite3_reset(statement);
	}
	if (status == PUBLISHER_OK && changed)
		status = change_append(changes, "(archive layout)",
			PUBLISHER_MODIFIED, NULL, NULL, error);
	sqlite3_finalize(statement);
	clear_strings(&before);
	clear_strings(&after);
	clear_strings(&candidates);
	publisher_strings_free(&placements);
	publisher_strings_free(&explained);
	return status;
}

static publisher_status status_impl(publisher_workspace *w,
	publisher_progress_fn progress, void *state, publisher_changes **out,
	publisher_error *error)
{
	publisher_status status =
		px_progress(progress, state, "status", w->path, 0, 0, error);
	if (status != PUBLISHER_OK)
		return status;
	*out = (publisher_changes *)calloc(1, sizeof(**out));
	if (!*out)
		return memory(error);
	publisher_strings *names = NULL;
	status = edited_names(w, &names, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < names->count; ++i) {
		const char *name = names->items[i];
		status = px_progress(progress, state, "status", name, i,
			names->count, error);
		if (status != PUBLISHER_OK)
			break;
		publisher_selections *selected = NULL;
		status = selections_query(w, name, 0, &selected, error);
		const publisher_selection *item =
			selected && selected->count ? selected->items : NULL;
		publisher_selections *baseline = NULL;
		if (status == PUBLISHER_OK)
			status = selections_query(w, name, 1, &baseline, error);
		const publisher_selection *old =
			baseline && baseline->count ? baseline->items : NULL;
		const char *before = old ? old->version : NULL;
		const char *after = item ? item->version : NULL;
		int changed = old && item
			? old->kind != item->kind ||
				!equal(old->archive, item->archive) ||
				!equal(before, after)
			: item || old;
		if (status == PUBLISHER_OK && changed) {
			publisher_change_kind kind =
				!before ? PUBLISHER_ADDED
				: !item ? PUBLISHER_REMOVED
				: PUBLISHER_MODIFIED;
			status = change_append(
				*out, name, kind, before, after, error);
		}
		publisher_selections_free(&baseline);
		publisher_selections_free(&selected);
	}
	publisher_strings_free(&names);
	if (status == PUBLISHER_OK)
		status = archive_status(w, *out, error);
	char *entry = NULL;
	if (status == PUBLISHER_OK)
		status = get_setting(w, "entrypoint", &entry, error);
	char *before_entry = NULL;
	if (status == PUBLISHER_OK)
		status = get_setting(w, "baseline_entrypoint", &before_entry,
			error);
	char *args = NULL;
	if (status == PUBLISHER_OK)
		status = get_setting(w, "arguments", &args, error);
	char *before_args = NULL;
	if (status == PUBLISHER_OK)
		status = get_setting(w, "baseline_arguments", &before_args,
			error);
	if (status == PUBLISHER_OK &&
		(!equal(entry, before_entry) || !equal(args, before_args)))
		status = change_append(*out, "(launch settings)",
			PUBLISHER_MODIFIED, NULL, NULL, error);
	free(entry);
	free(before_entry);
	free(args);
	free(before_args);
	if (status != PUBLISHER_OK)
		publisher_changes_free(out);
	return status;
}

publisher_status publisher_workspace_status(publisher_workspace *w,
	publisher_progress_fn progress, void *state, publisher_changes **out,
	publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	return leave(w, status_impl(w, progress, state, out, error));
}

struct release_edit {
	char name[65];
	char hash[65];
};

static publisher_status release_edit_read(publisher_workspace *w,
	release_edit *edit, publisher_error *error)
{
	*edit = {};
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(w->db,
		"SELECT value FROM settings WHERE key='release_edit'",
		&statement, error);
	if (status != PUBLISHER_OK)
		return status;
	int code = sqlite3_step(statement);
	if (code == SQLITE_ROW) {
		const char *value = NULL;
		status = px_db_text_column(statement, 0, &value, error);
		size_t length = value ? strlen(value) : 0;
		if (status == PUBLISHER_OK && length) {
			unsigned char hash[32];
			if (length < 66 || length > 129 || value[64] != ' ' ||
				!px_identifier(value + 65)) {
				status = PUBLISHER_INTEGRITY;
			} else {
				memcpy(edit->hash, value, 64);
				strcpy(edit->name, value + 65);
				if (!px_digest_decode(edit->hash, hash))
					status = PUBLISHER_INTEGRITY;
			}
			if (status == PUBLISHER_INTEGRITY)
				status = px_fail(error, status,
					"Invalid saved release edit target");
		}
	} else if (code != SQLITE_DONE)
		status = px_db_error(w->db, error);
	sqlite3_finalize(statement);
	return status;
}

static publisher_status release_edit_save(publisher_workspace *w,
	const char *name, const char *hash, publisher_error *error)
{
	char record[130] = {};
	if (name)
		snprintf(record, sizeof(record), "%s %s", hash, name);
	return setting(w, "release_edit", record, error);
}

static publisher_status release_hash(const publisher_release *release,
	char hash[65], publisher_error *error)
{
	publisher_buffer *bytes = NULL;
	publisher_status status = publisher_release_encode(
		publisher_release_info_get(release), &bytes, error);
	if (status == PUBLISHER_OK)
		status = px_hash(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), hash, error);
	publisher_buffer_free(&bytes);
	return status;
}

publisher_status publisher_workspace_edit(publisher_workspace *w,
	const char *name, int discard_changes, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	if (discard_changes != 0 && discard_changes != 1)
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"Discard changes must be zero or one"));
	status = px_check_identifier(name, "release", error);
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db, "BEGIN IMMEDIATE", error);
	if (status != PUBLISHER_OK)
		return leave(w, status);
	if (!discard_changes) {
		publisher_changes *changes = NULL;
		status = status_impl(w, progress, state, &changes, error);
		if (status == PUBLISHER_OK && publisher_changes_count(changes))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Draft has unpublished changes; publish or "
				"explicitly discard them before editing");
		publisher_changes_free(&changes);
	}
	publisher_release *release = NULL;
	if (status == PUBLISHER_OK)
		status = publisher_read_release(w->releases, name, progress,
			state, &release, error);
	char hash[65];
	if (status == PUBLISHER_OK)
		status = release_hash(release, hash, error);
	if (status == PUBLISHER_OK)
		status = replace_draft_impl(w, release, NULL, NULL, 0, progress,
			state, error);
	if (status == PUBLISHER_OK)
		status = release_edit_save(w, name, hash, error);
	publisher_release_free(&release);
	status = finish_transaction(w, status, NULL, error);
	return leave(w, status);
}

publisher_status publisher_workspace_editing(publisher_workspace *w,
	char out[65], publisher_error *error)
{
	if (out)
		*out = 0;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	release_edit edit;
	status = release_edit_read(w, &edit, error);
	if (status == PUBLISHER_OK)
		strcpy(out, edit.name);
	return leave(w, status);
}

static publisher_status release_available(
	publisher_workspace *w, const char *name, publisher_error *error)
{
	publisher_status status = px_check_identifier(name, "release", error);
	if (status != PUBLISHER_OK)
		return status;
	char relative[128];
	snprintf(relative, sizeof(relative), "snapshots/%s.bin", name);
	char *path = px_join(w->releases, relative);
	if (!path)
		return memory(error);
	status = px_inspect(path, 0, error);
	free(path);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	return status == PUBLISHER_OK
		? px_fail(error, PUBLISHER_CONFLICT,
			"Release name already exists; choose a new name or "
			"open it for editing")
		: status;
}

static publisher_status snapshot(publisher_workspace *w, const char *name,
	publisher_release **out, publisher_buffer **bytes,
	publisher_error *error)
{
	*out = NULL;
	if (bytes)
		*bytes = NULL;
	publisher_selections *selected = NULL;
	publisher_status status = selections_query(w, NULL, 0, &selected,
		error);
	publisher_release_entry *entries = NULL;
	if (status == PUBLISHER_OK && selected->count) {
		entries = (publisher_release_entry *)calloc(
			selected->count, sizeof(*entries));
		if (!entries)
			status = memory(error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < selected->count; ++i) {
		const publisher_selection *item = &selected->items[i];
		entries[i].name = item->name;
		entries[i].version = item->version;
		entries[i].kind = item->kind;
		entries[i].archive = item->archive;
		if (status == PUBLISHER_OK && !entries[i].version)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Selection has no exact version");
	}
	char *archive_json = NULL;
	if (status == PUBLISHER_OK)
		status = get_setting(w, "archives", &archive_json, error);
	char *argument_json = NULL;
	if (status == PUBLISHER_OK)
		status = get_setting(w, "arguments", &argument_json, error);
	char *entrypoint = NULL;
	if (status == PUBLISHER_OK)
		status = get_setting(w, "entrypoint", &entrypoint, error);
	yyjson_doc *archives = archive_json ? yyjson_read(archive_json,
						      strlen(archive_json), 0)
					    : NULL;
	yyjson_doc *arguments =
		argument_json
			? yyjson_read(argument_json, strlen(argument_json), 0)
			: NULL;
	if (status == PUBLISHER_OK && (!archives || !arguments))
		status = memory(error);
	if (status == PUBLISHER_OK &&
		(!archives || !arguments ||
			!yyjson_is_arr(yyjson_doc_get_root(archives)) ||
			!yyjson_is_arr(yyjson_doc_get_root(arguments)) ||
			!entrypoint))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid workspace layout or launch settings");
	size_t archive_count =
		archives ? yyjson_arr_size(yyjson_doc_get_root(archives)) : 0;
	size_t argument_count =
		arguments ? yyjson_arr_size(yyjson_doc_get_root(arguments)) : 0;
	const char **archive_items =
		archive_count ? (const char **)calloc(
					archive_count, sizeof(*archive_items))
			      : NULL;
	const char **argument_items =
		argument_count ? (const char **)calloc(argument_count,
					 sizeof(*argument_items))
			       : NULL;
	if (status == PUBLISHER_OK &&
		((archive_count && !archive_items) ||
			(argument_count && !argument_items)))
		status = memory(error);
	for (size_t i = 0; status == PUBLISHER_OK && i < archive_count; ++i)
		archive_items[i] = yyjson_get_str(
			yyjson_arr_get(yyjson_doc_get_root(archives), i));
	for (size_t i = 0; status == PUBLISHER_OK && i < argument_count; ++i)
		argument_items[i] = yyjson_get_str(
			yyjson_arr_get(yyjson_doc_get_root(arguments), i));
	publisher_release_info info = {};
	info.name = name;
	info.entries = entries;
	info.entry_count = selected ? selected->count : 0;
	info.archives = archive_items;
	info.archive_count = archive_count;
	info.entrypoint = entrypoint && *entrypoint ? entrypoint : NULL;
	info.run_arguments = argument_items;
	info.run_argument_count = argument_count;
	publisher_buffer *encoded = NULL;
	if (status == PUBLISHER_OK)
		status = publisher_release_encode(&info, &encoded, error);
	if (status == PUBLISHER_OK)
		status =
			publisher_release_decode(publisher_buffer_data(encoded),
				publisher_buffer_size(encoded), out, error);
	if (status == PUBLISHER_OK && bytes) {
		*bytes = encoded;
		encoded = NULL;
	}
	publisher_buffer_free(&encoded);
	free(archive_items);
	free(argument_items);
	free(archive_json);
	free(argument_json);
	free(entrypoint);
	free(entries);
	yyjson_doc_free(archives);
	yyjson_doc_free(arguments);
	publisher_selections_free(&selected);
	return status;
}

static publisher_status check_release_revision(publisher_workspace *w,
	const release_edit *edit, const publisher_buffer *replacement,
	char hash[65], publisher_error *error)
{
	publisher_status status = px_hash(publisher_buffer_data(replacement),
		publisher_buffer_size(replacement), hash, error);
	publisher_release *current = NULL;
	if (status == PUBLISHER_OK)
		status = publisher_read_release(w->releases, edit->name, NULL,
			NULL, &current, error);
	char current_hash[65];
	if (status == PUBLISHER_OK)
		status = release_hash(current, current_hash, error);
	publisher_release_free(&current);
	/* Matching the replacement allows retry after a database rollback. */
	if (status == PUBLISHER_NOT_FOUND || (status == PUBLISHER_OK &&
		strcmp(current_hash, edit->hash) && strcmp(current_hash, hash)))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Published release changed since it was opened for "
			"editing; reopen it before publishing");
	return status;
}

publisher_status publisher_workspace_preview(publisher_workspace *w,
	const char *name, publisher_progress_fn progress, void *state,
	publisher_changes **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	status = px_db_execute(w->db, "BEGIN", error);
	if (status != PUBLISHER_OK)
		return leave(w, status);
	release_edit edit;
	status = release_edit_read(w, &edit, error);
	int replace = status == PUBLISHER_OK && *edit.name &&
		equal(edit.name, name);
	if (status == PUBLISHER_OK && !replace)
		status = release_available(w, name, error);
	publisher_release *preflight = NULL;
	publisher_buffer *encoded = NULL;
	if (status == PUBLISHER_OK)
		status = snapshot(w, name, &preflight,
			replace ? &encoded : NULL, error);
	publisher_release_free(&preflight);
	char hash[65];
	if (status == PUBLISHER_OK && replace)
		status = check_release_revision(w, &edit, encoded, hash, error);
	publisher_buffer_free(&encoded);
	if (status == PUBLISHER_OK)
		status = status_impl(w, progress, state, out, error);
	status = finish_transaction(w, status, NULL, error);
	if (status != PUBLISHER_OK)
		publisher_changes_free(out);
	return leave(w, status);
}

static const char *baseline_updates =
	"DELETE FROM baseline WHERE name IN (SELECT name FROM edited); "
	"INSERT INTO baseline SELECT name,version,kind,archive FROM working "
	"WHERE name IN (SELECT name FROM edited); DELETE FROM edited; "
	"INSERT OR REPLACE INTO settings SELECT 'baseline_'||key,value "
	"FROM settings WHERE key IN ('archives','entrypoint','arguments')";

static publisher_status draft_token(const publisher_buffer *bytes,
	const release_edit *edit, char token[65], publisher_error *error)
{
	publisher_status status = px_hash(publisher_buffer_data(bytes),
		publisher_buffer_size(bytes), token, error);
	if (status == PUBLISHER_OK && *edit->name) {
		char context[195];
		snprintf(context, sizeof(context), "%s %s %s", token,
			edit->name, edit->hash);
		status = px_hash(context, strlen(context), token, error);
	}
	return status;
}

publisher_status px_workspace_review(publisher_workspace *w,
	publisher_progress_fn progress, void *state, publisher_release **out,
	publisher_changes **changes, char token[65], publisher_error *error)
{
	if (out)
		*out = NULL;
	if (changes)
		*changes = NULL;
	if (token)
		token[0] = 0;
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!out || !changes || !token)
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"Review outputs are required"));
	status = px_db_execute(w->db, "BEGIN", error);
	int transaction = status == PUBLISHER_OK;
	int present = 0;
	if (status == PUBLISHER_OK)
		status = draft_presence(w, &present, error);
	if (status == PUBLISHER_OK && !present)
		status = px_fail(error, PUBLISHER_INVALID,
			"Create a draft before reviewing it");
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "review", w->path, 0, 0,
			error);
	publisher_buffer *encoded = NULL;
	if (status == PUBLISHER_OK)
		status = snapshot(w, "draft", out, &encoded, error);
	if (status == PUBLISHER_OK)
		status = status_impl(w, progress, state, changes, error);
	release_edit edit;
	if (status == PUBLISHER_OK)
		status = release_edit_read(w, &edit, error);
	if (status == PUBLISHER_OK)
		status = draft_token(encoded, &edit, token, error);
	if (transaction)
		status = finish_transaction(w, status, NULL, error);
	publisher_buffer_free(&encoded);
	if (status != PUBLISHER_OK) {
		publisher_release_free(out);
		publisher_changes_free(changes);
		token[0] = 0;
	}
	return leave(w, status);
}

static publisher_status verify_entries(publisher_workspace *w,
	const publisher_release *release, publisher_progress_fn progress,
	void *state, uint64_t *verified, uint64_t *external,
	publisher_error *error);

static publisher_status publication_snapshot(publisher_workspace *w,
	const char *name, const char *expected_token,
	const release_edit *edit, publisher_release **out,
	publisher_buffer **encoded, publisher_error *error)
{
	if (!expected_token)
		return snapshot(w, name, out, encoded, error);
	publisher_release *draft = NULL;
	publisher_buffer *bytes = NULL;
	publisher_status status = snapshot(w, "draft", &draft, &bytes, error);
	char current_token[65];
	if (status == PUBLISHER_OK)
		status = draft_token(bytes, edit, current_token, error);
	if (status == PUBLISHER_OK && strcmp(expected_token, current_token))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Draft changed; refresh the review before publishing");
	if (status == PUBLISHER_OK) {
		publisher_release_info info =
			*publisher_release_info_get(draft);
		info.name = name;
		status = publisher_release_encode(&info, encoded, error);
	}
	if (status == PUBLISHER_OK)
		status = publisher_release_decode(
			publisher_buffer_data(*encoded),
			publisher_buffer_size(*encoded), out, error);
	publisher_release_free(&draft);
	publisher_buffer_free(&bytes);
	return status;
}

static publisher_status commit_impl(publisher_workspace *w,
	const char *name, const char *expected_token,
	publisher_progress_fn progress, void *state, publisher_release **out,
	uint64_t *verified, uint64_t *external, int *published,
	publisher_error *error)
{
	publisher_status status =
		px_db_execute(w->db, "BEGIN IMMEDIATE", error);
	int transaction = status == PUBLISHER_OK;
	if (status == PUBLISHER_OK && expected_token)
		status = connections_load(w, error);
	int present = 0;
	if (status == PUBLISHER_OK && expected_token)
		status = draft_presence(w, &present, error);
	if (status == PUBLISHER_OK && expected_token && !present)
		status = px_fail(error, PUBLISHER_INVALID,
			"Create a draft before publishing it");
	release_edit edit;
	if (status == PUBLISHER_OK)
		status = release_edit_read(w, &edit, error);
	int replace = status == PUBLISHER_OK && *edit.name &&
		equal(edit.name, name);
	if (status == PUBLISHER_OK && !replace)
		status = release_available(w, name, error);
	publisher_buffer *encoded = NULL;
	if (status == PUBLISHER_OK)
		status = publication_snapshot(w, name, expected_token, &edit,
			out, &encoded, error);
	publisher_strings *edited = NULL;
	if (status == PUBLISHER_OK)
		status = edited_names(w, &edited, error);
	publisher_strings_free(&edited);
	if (status == PUBLISHER_OK && expected_token)
		status = px_progress(progress, state, "verify-local", name,
			0, 0, error);
	if (status == PUBLISHER_OK && expected_token)
		status = px_progress(progress, state, "verify-external", name,
			0, 0, error);
	if (status == PUBLISHER_OK && expected_token)
		status = verify_entries(w, *out, progress, state, verified,
			external, error);
	if (status == PUBLISHER_OK)
		status = setting(w, "draft_present", "1", error);
	if (status == PUBLISHER_OK && (expected_token || replace))
		status = px_progress(progress, state, "publish", name, 0, 1,
			error);
	char hash[65];
	if (status == PUBLISHER_OK && replace)
		status = check_release_revision(w, &edit, encoded, hash, error);
	if (status == PUBLISHER_OK) {
		status = px_write_snapshot(w->releases, *out,
			replace, expected_token || replace ? NULL : progress,
			state, error);
		*published = status == PUBLISHER_OK;
	}
	if (status == PUBLISHER_OK)
		status = px_db_execute(w->db, baseline_updates, error);
	if (status == PUBLISHER_OK)
		status = setting(w, "last_completed_release", name, error);
	if (status == PUBLISHER_OK && *edit.name)
		status = release_edit_save(w, replace ? name : NULL, hash,
			error);
	if (transaction) {
		published_release result = {name, replace};
		status = finish_transaction(w, status,
			*published ? &result : NULL, error);
	}
	publisher_buffer_free(&encoded);
	if (status != PUBLISHER_OK)
		publisher_release_free(out);
	return status;
}

publisher_status px_workspace_publish(publisher_workspace *w,
	const char *name, const char *expected_token,
	publisher_progress_fn progress, void *state, publisher_release **out,
	uint64_t *verified, uint64_t *external, int *published,
	publisher_error *error)
{
	if (out)
		*out = NULL;
	if (verified)
		*verified = 0;
	if (external)
		*external = 0;
	if (published)
		*published = 0;
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	unsigned char decoded[32];
	if (!out || !verified || !external || !published ||
		!px_digest_decode(expected_token, decoded))
		return leave(w, px_fail(error, PUBLISHER_INVALID,
			"Publish outputs and review token are required"));
	status = commit_impl(w, name, expected_token, progress, state, out,
		verified, external, published, error);
	return leave(w, status);
}

publisher_status publisher_workspace_commit(publisher_workspace *w,
	const char *name, publisher_progress_fn progress, void *state,
	publisher_release **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	int published = 0;
	status = commit_impl(w, name, NULL, progress, state, out, NULL, NULL,
		&published, error);
	return leave(w, status);
}

publisher_status publisher_workspace_launch_settings(publisher_workspace *w,
	publisher_launch_settings **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	char *entrypoint = NULL, *encoded = NULL;
	status = get_setting(w, "entrypoint", &entrypoint, error);
	if (status == PUBLISHER_OK)
		status = get_setting(w, "arguments", &encoded, error);
	yyjson_doc *arguments = status == PUBLISHER_OK
		? yyjson_read(encoded, strlen(encoded), 0) : NULL;
	if (status == PUBLISHER_OK && !arguments)
		status = memory(error);
	size_t count = arguments
		? yyjson_arr_size(yyjson_doc_get_root(arguments)) : 0;
	if (status == PUBLISHER_OK && !*entrypoint && count)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Launch arguments require an entrypoint");
	if (status == PUBLISHER_OK && *entrypoint) {
		publisher_selections *selected = NULL;
		status = selections_query(w, entrypoint, 0, &selected, error);
		if (status == PUBLISHER_OK && (!selected->count ||
			selected->items[0].kind != PUBLISHER_LOOSE))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid selected launch executable");
		publisher_selections_free(&selected);
	}
	if (status == PUBLISHER_OK) {
		*out = (publisher_launch_settings *)calloc(1, sizeof(**out));
		if (!*out)
			status = memory(error);
	}
	const char **items = NULL;
	if (status == PUBLISHER_OK && count) {
		items = (const char **)calloc(count, sizeof(*items));
		if (!items)
			status = memory(error);
	}
	if (status == PUBLISHER_OK) {
		if (*entrypoint) {
			(*out)->info.entrypoint = entrypoint;
			entrypoint = NULL;
		}
		(*out)->info.run_arguments = items;
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const char *value = yyjson_get_str(
			yyjson_arr_get(yyjson_doc_get_root(arguments), i));
		if (strlen(value) > 65535)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Persisted run argument is too long");
		else {
			items[i] = px_strdup(value);
			if (!items[i])
				status = memory(error);
			else
				++(*out)->info.run_argument_count;
		}
	}
	free(entrypoint);
	free(encoded);
	yyjson_doc_free(arguments);
	if (status != PUBLISHER_OK)
		publisher_launch_settings_free(out);
	return leave(w, status);
}

const publisher_launch_info *publisher_launch_settings_info(
	const publisher_launch_settings *settings)
{
	return settings ? &settings->info : NULL;
}

void publisher_launch_settings_free(publisher_launch_settings **out)
{
	if (!out || !*out)
		return;
	publisher_launch_settings *settings = *out;
	free((void *)settings->info.entrypoint);
	for (size_t i = 0; i < settings->info.run_argument_count; ++i)
		free((void *)settings->info.run_arguments[i]);
	free((void *)settings->info.run_arguments);
	free(settings);
	*out = NULL;
}

static publisher_status entrypoint_impl(publisher_workspace *w,
	const char *input, const char *const *arguments, size_t count,
	publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	if ((count && !arguments) || count > PX_ARGUMENT_LIMIT ||
		((!input || !*input) && count))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid launch arguments");
	char *name = NULL;
	publisher_selections *selected = NULL;
	if (input && *input) {
		status = px_normalize_owned(input, &name, error);
		if (status == PUBLISHER_OK)
			status = selections_query(w, name, 0, &selected, error);
		if (status == PUBLISHER_OK &&
			(!selected->count ||
				selected->items[0].kind != PUBLISHER_LOOSE))
			status = px_fail(error, PUBLISHER_INVALID,
				"Entrypoint must be a selected loose file");
	}
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	if (status == PUBLISHER_OK && !doc)
		status = memory(error);
	yyjson_mut_val *array = doc ? yyjson_mut_arr(doc) : NULL;
	if (doc)
		yyjson_mut_doc_set_root(doc, array);
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		if (!arguments[i] || strlen(arguments[i]) > 65535)
			status = px_fail(error, PUBLISHER_INVALID,
				"Run argument must not be NULL");
		else if (!yyjson_mut_arr_add_strcpy(doc, array, arguments[i]))
			status = memory(error);
	}
	yyjson_write_err write_error = {};
	char *encoded = status == PUBLISHER_OK
				? yyjson_mut_write_opts(
					  doc, 0, NULL, NULL, &write_error)
				: NULL;
	if (status == PUBLISHER_OK && !encoded)
		status = px_fail(error,
			write_error.code == YYJSON_WRITE_ERROR_INVALID_STRING
				? PUBLISHER_INVALID
				: PUBLISHER_MEMORY,
			"Cannot encode literal launch arguments");
	if (status == PUBLISHER_OK)
		status = setting(w, "arguments", encoded, error);
	if (status == PUBLISHER_OK)
		status = setting(w, "entrypoint", name, error);
	free(encoded);
	free(name);
	yyjson_mut_doc_free(doc);
	publisher_selections_free(&selected);
	return status;
}

publisher_status publisher_workspace_entrypoint(publisher_workspace *w,
	const char *input, const char *const *arguments, size_t count,
	publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	status = entrypoint_impl(w, input, arguments, count, error);
	return leave(w, status);
}

publisher_status publisher_workspace_releases(
	publisher_workspace *w, publisher_strings **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	status = px_named_documents(w->releases, "snapshots", ".bin", out,
		error);
	return leave(w, status);
}

publisher_status publisher_workspace_channel_set(publisher_workspace *w,
	const char *name, const char *release, publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	status = publisher_write_channel(w->releases, name, release,
		NULL, NULL, error);
	return leave(w, status);
}

publisher_status publisher_workspace_channel_display_set(
	publisher_workspace *w, const char *name, const char *release,
	const publisher_channel_display *display, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	status = publisher_write_channel_display(w->releases, name, release,
		display, progress, state, error);
	return leave(w, status);
}

publisher_status publisher_workspace_channel_remove(
	publisher_workspace *w, const char *name, publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	status = px_check_identifier(name, "channel", error);
	if (status != PUBLISHER_OK)
		return leave(w, status);
	char relative[128];
	snprintf(relative, sizeof(relative), "channels/%s.json", name);
	char *path = px_join(w->releases, relative);
	px_release_lock lock{};
	status = px_lock_releases(w->releases, &lock, error);
	if (status == PUBLISHER_OK)
		status = path ? px_remove(path, error) : memory(error);
	px_unlock_releases(&lock);
	free(path);
	return leave(w, status);
}

publisher_status publisher_workspace_channels(publisher_workspace *w,
	publisher_channels **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	status = publisher_list_channels(w->releases, out, error);
	return leave(w, status);
}


static publisher_status release_archives(const publisher_release_info *info,
	const publisher_release_info *other,
		const publisher_release_entry *sorted,
	publisher_strings *effective, publisher_strings *explained,
	publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK && i < info->archive_count;
		++i)
		status = string_append(effective, info->archives[i], error);
	for (size_t i = 0; status == PUBLISHER_OK && i < info->entry_count;
		++i) {
		const publisher_release_entry *entry = &info->entries[i];
		if (entry->kind != PUBLISHER_ASSET)
			continue;
		status = string_append(effective, entry->archive, error);
		const publisher_release_entry *match = other->entry_count
			? (const publisher_release_entry *)bsearch(entry,
				sorted,
				other->entry_count, sizeof(*sorted),
					px_release_entry_compare)
			: NULL;
		if (status == PUBLISHER_OK && (!match ||
			match->kind != entry->kind ||
			!equal(match->archive, entry->archive)))
			status = string_append(explained, entry->archive,
				error);
	}
	sort_strings(effective);
	return status;
}

static publisher_status archive_diff(const publisher_release_info *a,
	const publisher_release_info *b, const publisher_release_entry *left,
	const publisher_release_entry *right, publisher_changes *changes,
	publisher_error *error)
{
	publisher_strings before = {};
	publisher_strings after = {};
	publisher_strings explained = {};
	publisher_status status = release_archives(a, b, right, &before,
		&explained, error);
	if (status == PUBLISHER_OK)
		status = release_archives(b, a, left, &after, &explained,
			error);
	sort_strings(&explained);
	int changed = 0;
	for (size_t side = 0; status == PUBLISHER_OK && side < 2; ++side) {
		const publisher_strings *set = side ? &after : &before;
		const publisher_strings *other = side ? &before : &after;
		for (size_t i = 0; !changed && i < set->count; ++i)
			changed = !contains(other, set->items[i]) &&
				!contains(&explained, set->items[i]);
	}
	if (status == PUBLISHER_OK && changed)
		status = change_append(changes, "(archive layout)",
			PUBLISHER_MODIFIED, NULL, NULL, error);
	clear_strings(&before);
	clear_strings(&after);
	clear_strings(&explained);
	return status;
}

static inline publisher_status selection_diff(
	const publisher_release_info *a, const publisher_release_info *b,
	const publisher_release_entry *left,
	const publisher_release_entry *right, publisher_changes *out,
	publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	size_t i = 0;
	size_t j = 0;
	while (status == PUBLISHER_OK &&
		(i < a->entry_count || j < b->entry_count)) {
		int comparison =
			i == a->entry_count ? 1
			: j == b->entry_count
				? -1
				: strcmp(left[i].name, right[j].name);
		if (comparison < 0) {
			status = change_append(out, left[i].name,
				PUBLISHER_REMOVED, left[i].version,
				NULL, error);
			++i;
		} else if (comparison > 0) {
			status = change_append(out, right[j].name,
				PUBLISHER_ADDED, NULL, right[j].version,
				error);
			++j;
		} else {
			if (!equal(left[i].version, right[j].version) ||
				left[i].kind != right[j].kind ||
				!equal(left[i].archive,
					right[j].archive))
				status = change_append(out,
					left[i].name,
					PUBLISHER_MODIFIED,
					left[i].version,
					right[j].version, error);
			++i;
			++j;
		}
	}
	return status;
}

static inline int launch_changed(const publisher_release_info *a,
	const publisher_release_info *b)
{
	int changed =
		!equal(a->entrypoint, b->entrypoint) ||
		a->run_argument_count != b->run_argument_count;
	for (size_t n = 0; !changed && n < a->run_argument_count;
		++n)
		changed = !equal(
			a->run_arguments[n], b->run_arguments[n]);
	return changed;
}

publisher_status publisher_workspace_diff(publisher_workspace *w,
	const char *before_name, const char *after_name,
	publisher_changes **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	publisher_release *before = NULL;
	publisher_release *after = NULL;
	status = publisher_read_release(w->releases, before_name,
		NULL, NULL, &before, error);
	if (status == PUBLISHER_OK)
		status = publisher_read_release(w->releases, after_name,
			NULL, NULL, &after, error);
	const publisher_release_info *a = publisher_release_info_get(before);
	const publisher_release_info *b = publisher_release_info_get(after);
	publisher_release_entry *left = NULL;
	publisher_release_entry *right = NULL;
	if (status == PUBLISHER_OK) {
		*out = (publisher_changes *)calloc(1, sizeof(**out));
		left = a->entry_count ? (publisher_release_entry *)malloc(
						a->entry_count * sizeof(*left))
				      : NULL;
		right = b->entry_count
				? (publisher_release_entry *)malloc(
					  b->entry_count * sizeof(*right))
				: NULL;
		if (!*out || (a->entry_count && !left) ||
			(b->entry_count && !right))
			status = memory(error);
	}
	if (status == PUBLISHER_OK) {
		if (a->entry_count) {
			memcpy(left, a->entries,
				a->entry_count * sizeof(*left));
			qsort(left, a->entry_count, sizeof(*left),
				px_release_entry_compare);
		}
		if (b->entry_count) {
			memcpy(right, b->entries,
				b->entry_count * sizeof(*right));
			qsort(right, b->entry_count, sizeof(*right),
				px_release_entry_compare);
		}
		status = selection_diff(a, b, left, right, *out, error);
		if (status == PUBLISHER_OK)
			status = archive_diff(a, b, left, right, *out, error);
		if (status == PUBLISHER_OK && launch_changed(a, b))
			status = change_append(*out, "(launch settings)",
				PUBLISHER_MODIFIED, NULL, NULL, error);
	}
	free(left);
	free(right);
	publisher_release_free(&before);
	publisher_release_free(&after);
	if (status != PUBLISHER_OK)
		publisher_changes_free(out);
	return leave(w, status);
}

static publisher_status verify_repository_copy(const char *root,
	const publisher_release_entry *entry, int *present,
	publisher_progress_fn progress, void *state, publisher_error *error,
	px_authoring_store *pack)
{
	publisher_version *version = NULL;
	bool local = false;
	auto status = px_store_read(pack, root, NULL, entry->version, progress,
		state, &version, error, &local);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	if (status == PUBLISHER_OK) {
		*present = 1;
		const char *path = local ? pack->local : root;
		status = px_verify_version_cached(&path, 1, version,
			progress, state, error,
			local ? &pack->temporary : &pack->published);
	}
	publisher_version_free(&version);
	if (status != PUBLISHER_OK)
		px_error_context(error, "Verify repository", root);
	return status;
}

static publisher_status verify_entries(publisher_workspace *w,
	const publisher_release *release, publisher_progress_fn progress,
	void *state, uint64_t *verified, uint64_t *external,
	publisher_error *error)
{
	const publisher_release_info *info =
		publisher_release_info_get(release);
	size_t count = w->repositories->count;
	auto *packs = count ? (px_authoring_store *)calloc(count,
		sizeof(px_authoring_store)) : NULL;
	if (count && !packs)
		return memory(error);
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; status == PUBLISHER_OK && i < info->entry_count;
		++i) {
		const publisher_release_entry *entry = &info->entries[i];
		int present = 0;
		for (size_t root = 0; status == PUBLISHER_OK &&
			root < count; ++root) {
			const char *path = w->repositories->items[root].path;
			status = verify_repository_copy(path, entry, &present,
				progress, state, error, packs + root);
		}
		if (status == PUBLISHER_OK)
			status = px_progress(progress, state,
				present ? "verify-local" : "verify-external",
				entry->name,
				present ? ++*verified : ++*external, 0, error);
	}
	for (size_t i = 0; i < count; ++i)
		px_store_clear(packs + i);
	free(packs);
	return status;
}

publisher_status publisher_workspace_verify(publisher_workspace *w,
	const char *name, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	publisher_status status = enter(w, error);
	if (status != PUBLISHER_OK)
		return status;
	const char *scope = name ? name : "current draft";
	status = px_progress(progress, state, "verify-local", scope, 0, 0,
		error);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "verify-external", scope,
			0, 0, error);
	publisher_release *release = NULL;
	if (status == PUBLISHER_OK) {
		if (name)
			status = publisher_read_release(w->releases, name,
				progress, state, &release, error);
		else
			status = snapshot(w, "verify", &release, NULL, error);
	}
	uint64_t verified = 0, external = 0;
	if (status == PUBLISHER_OK)
		status = verify_entries(w, release, progress, state, &verified,
			&external, error);
	publisher_release_free(&release);
	return leave(w, status);
}

size_t publisher_selections_count(const publisher_selections *r)
{
	return r ? r->count : 0;
}

const publisher_selection *publisher_selections_data(
	const publisher_selections *r)
{
	return r ? r->items : NULL;
}

void publisher_selections_free(publisher_selections **out)
{
	if (!out || !*out)
		return;
	publisher_selections *r = *out;
	for (size_t i = 0; i < r->count; ++i) {
		free((void *)r->items[i].name);
		free((void *)r->items[i].version);
		free((void *)r->items[i].archive);
	}
	free(r->items);
	free(r);
	*out = NULL;
}

size_t publisher_changes_count(const publisher_changes *r)
{
	return r ? r->count : 0;
}

const publisher_change *publisher_changes_data(const publisher_changes *r)
{
	return r ? r->items : NULL;
}

void publisher_changes_free(publisher_changes **out)
{
	if (!out || !*out)
		return;
	publisher_changes *r = *out;
	for (size_t i = 0; i < r->count; ++i) {
		free((void *)r->items[i].name);
		free((void *)r->items[i].before_version);
		free((void *)r->items[i].after_version);
	}
	free(r->items);
	free(r);
	*out = NULL;
}
