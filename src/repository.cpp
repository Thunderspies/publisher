#include "internal.h"
#include "database.h"
#include "pack_authoring.hpp"
#include "util.h"

static publisher_status memory(publisher_error *error)
{
	return px_fail(error, PUBLISHER_MEMORY,
		"Repository inventory allocation failed");
}

static publisher_status catalog_schema(sqlite3 *db, int write,
	publisher_error *error)
{
	int application = 0, version = 0, tables = 0;
	publisher_status status = px_db_integer(db, "PRAGMA application_id",
		&application, error);
	if (status == PUBLISHER_OK)
		status = px_db_integer(db, "PRAGMA user_version", &version,
			error);
	if (status != PUBLISHER_OK)
		return status;
	if (application == 1347764788 && (version == 2 || version == 3))
		return PUBLISHER_OK;
	if (!application && !version) {
		status = px_db_integer(db,
			"SELECT count(*) FROM sqlite_master WHERE type='table'",
			&tables, error);
		if (status != PUBLISHER_OK)
			return status;
		if (!tables && !write)
			return PUBLISHER_NOT_FOUND;
		if (!tables)
			return px_db_execute(db,
				"PRAGMA application_id=1347764788;"
				"PRAGMA user_version=2;"
				"CREATE TABLE versions("
				"version TEXT PRIMARY KEY,"
				"name TEXT NOT NULL,"
				"last_added_unix_ms INTEGER NOT NULL,"
				"sequence INTEGER NOT NULL UNIQUE);"
				"CREATE INDEX versions_by_name "
				"ON versions(name,sequence DESC)", error);
	}
	return px_fail(error, PUBLISHER_UNSUPPORTED,
		"Unsupported repository inventory schema");
}

static publisher_status catalog_open(const char *root, int write,
	sqlite3 **out, publisher_error *error)
{
	*out = NULL;
	if (!root || !*root || strstr(root, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"A native file repository is required");
	char *absolute = NULL;
	publisher_status status = px_absolute(root, &absolute, error);
	char *directory = absolute ? px_join(absolute, ".publisher") : NULL;
	char *path = directory ? px_join(directory, "repository.sqlite3")
		: NULL;
	if (status == PUBLISHER_OK && !path)
		status = memory(error);
	if (status == PUBLISHER_OK && write)
		status = px_mkdirs(directory, error);
	if (status == PUBLISHER_OK)
		status = px_inspect(path, 0, error);
	if (status == PUBLISHER_NOT_FOUND && write) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	if (status == PUBLISHER_OK) {
		int flags = write ? SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE
			: SQLITE_OPEN_READONLY;
		if (sqlite3_open_v2(path, out, flags | SQLITE_OPEN_NOFOLLOW,
			NULL) != SQLITE_OK)
			status = *out ? px_db_error(*out, error)
				: memory(error);
	}
	if (status == PUBLISHER_OK && sqlite3_busy_timeout(*out, 5000) !=
		SQLITE_OK)
		status = px_db_error(*out, error);
	if (status == PUBLISHER_OK)
		status = px_db_execute(*out, "PRAGMA trusted_schema=OFF",
			error);
	if (status == PUBLISHER_OK)
		status = px_db_execute(*out,
			write ? "BEGIN IMMEDIATE" : "BEGIN", error);
	if (status == PUBLISHER_OK)
		status = catalog_schema(*out, write, error);
	free(path);
	free(directory);
	free(absolute);
	return status;
}

static publisher_status next_sequence(sqlite3 *db, int64_t *out,
	publisher_error *error)
{
	*out = 1;
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(db,
		"SELECT sequence FROM versions ORDER BY sequence DESC LIMIT 1",
		&statement, error);
	if (status == PUBLISHER_OK) {
		int code = sqlite3_step(statement);
		if (code == SQLITE_ROW) {
			int64_t previous = sqlite3_column_int64(statement, 0);
			int type = sqlite3_column_type(statement, 0);
			if (type != SQLITE_INTEGER || previous <= 0)
				status = px_fail(error, PUBLISHER_INTEGRITY,
					"Invalid repository addition sequence");
			else if (previous == INT64_MAX)
				status = px_fail(error, PUBLISHER_CAPACITY,
					"Repository sequence exhausted");
			else
				*out = previous + 1;
		} else if (code != SQLITE_DONE)
			status = px_db_error(db, error);
	}
	sqlite3_finalize(statement);
	return status;
}

publisher_status px_repository_record(const char *root, bool wip,
	const publisher_file_info *info, publisher_error *error)
{
	sqlite3 *db = NULL;
	publisher_status status = catalog_open(root, 1, &db, error);
	int64_t sequence = 0;
	/* Older writers must reject WIP inventories, otherwise they would
	 * publish every pending version into the permanent catalog. */
	if (status == PUBLISHER_OK && wip)
		status = px_db_execute(db, "CREATE TABLE IF NOT EXISTS "
			"wip(version TEXT PRIMARY KEY);"
			"PRAGMA user_version=3", error);
	if (status == PUBLISHER_OK && wip) {
		sqlite3_stmt *mark = NULL;
		status = px_db_prepare(db, "INSERT INTO wip SELECT ?1 "
			"WHERE NOT EXISTS(SELECT 1 FROM versions "
			"WHERE version=?1)", &mark, error);
		status = px_db_bind_text(db, mark, 1, info->version,
			status, error);
		if (status == PUBLISHER_OK && sqlite3_step(mark) != SQLITE_DONE)
			status = px_db_error(db, error);
		sqlite3_finalize(mark);
	}
	if (status == PUBLISHER_OK)
		status = next_sequence(db, &sequence, error);
	int64_t now = 0;
	if (status == PUBLISHER_OK && !px_unix_time_ms(&now))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot read repository addition time");
	sqlite3_stmt *statement = NULL;
	if (status == PUBLISHER_OK)
		status = px_db_prepare(db,
			"INSERT INTO versions VALUES(?1,?2,?3,?4) "
			"ON CONFLICT(version) DO UPDATE SET "
			"name=excluded.name,"
			"last_added_unix_ms=excluded.last_added_unix_ms,"
			"sequence=excluded.sequence", &statement, error);
	status = px_db_bind_text(db, statement, 1, info->version, status,
		error);
	status = px_db_bind_text(db, statement, 2, info->name, status, error);
	if (status == PUBLISHER_OK &&
		(sqlite3_bind_int64(statement, 3, now) != SQLITE_OK ||
		sqlite3_bind_int64(statement, 4, sequence) != SQLITE_OK))
		status = px_db_error(db, error);
	if (status == PUBLISHER_OK && sqlite3_step(statement) != SQLITE_DONE)
		status = px_db_error(db, error);
	sqlite3_finalize(statement);
	if (status == PUBLISHER_OK)
		status = px_db_execute(db, "COMMIT", error);
	if (status != PUBLISHER_OK) {
		if (db)
			sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
		px_error_context(error, "Repository inventory", root);
	}
	if (db)
		sqlite3_close(db);
	return status;
}

static publisher_status read_row(sqlite3_stmt *statement,
	publisher_repository_version *item, publisher_error *error)
{
	const char *name = NULL, *version = NULL;
	publisher_status status = px_db_text_column(statement, 0, &name, error);
	if (status == PUBLISHER_OK)
		status = px_db_text_column(statement, 1, &version, error);
	if (status != PUBLISHER_OK)
		return status;
	int64_t date = sqlite3_column_int64(statement, 2);
	if (!px_canonical_name(name) || !version ||
		sqlite3_column_type(statement, 2) != SQLITE_INTEGER ||
		date < 0 ||
		sqlite3_column_type(statement, 3) != SQLITE_INTEGER ||
		sqlite3_column_int64(statement, 3) <= 0)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid repository inventory row");
	publisher_fingerprint_info fingerprint = {};
	if (publisher_fingerprint_decode(version, &fingerprint, NULL) !=
		PUBLISHER_OK || publisher_fingerprint_validate_name(name,
			&fingerprint, NULL) != PUBLISHER_OK)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid repository inventory fingerprint");
	item->name = px_strdup(name);
	item->version = px_strdup(version);
	item->last_added_unix_ms = date;
	return item->name && item->version ? PUBLISHER_OK : memory(error);
}

publisher_status publisher_list_versions(const char *root,
	publisher_repository_versions **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Repository inventory output is required");
	sqlite3 *db = NULL;
	bool managed = false;
	char *staging = NULL;
	publisher_status status = px_pack_managed(root, &managed, error);
	if (status == PUBLISHER_OK && managed) {
		staging = px_join(root, ".publisher/staging");
		if (!staging)
			status = memory(error);
	}
	if (status == PUBLISHER_OK)
		status = catalog_open(staging ? staging : root, 0, &db, error);
	free(staging);
	int missing = status == PUBLISHER_NOT_FOUND;
	if (missing) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	publisher_repository_versions *result = NULL;
	if (status == PUBLISHER_OK) {
		result = (publisher_repository_versions *)calloc(1,
			sizeof(*result));
		if (!result)
			status = memory(error);
	}
	sqlite3_stmt *statement = NULL;
	int schema = 0;
	if (status == PUBLISHER_OK && !missing)
		status = px_db_integer(db, "PRAGMA user_version", &schema,
			error);
	if (status == PUBLISHER_OK && !missing)
		status = px_db_prepare(db, schema == 3 ?
			"SELECT name,version,last_added_unix_ms,sequence,"
			"version IN (SELECT version FROM wip) "
			"FROM versions ORDER BY name,sequence DESC" :
			"SELECT name,version,last_added_unix_ms,sequence,0 "
			"FROM versions ORDER BY name,sequence DESC",
			&statement, error);
	size_t capacity = 0;
	while (status == PUBLISHER_OK && statement) {
		int code = sqlite3_step(statement);
		if (code == SQLITE_DONE)
			break;
		if (code != SQLITE_ROW) {
			status = px_db_error(db, error);
			break;
		}
		if (result->count == capacity) {
			size_t maximum = SIZE_MAX / sizeof(*result->items);
			size_t next = capacity ? capacity * 2 : 16;
			if (capacity > maximum / 2 || next > maximum) {
				status = memory(error);
				break;
			}
			void *items = realloc(result->items,
				next * sizeof(*result->items));
			if (!items) {
				status = memory(error);
				break;
			}
			result->items = (publisher_repository_version *)items;
			auto *flags = (bool *)realloc(result->wip,
				next * sizeof(bool));
			if (!flags) {
				status = memory(error);
				break;
			}
			result->wip = flags;
			capacity = next;
		}
		result->wip[result->count] = sqlite3_column_int(statement, 4);
		publisher_repository_version *item = result->items +
			result->count++;
		memset(item, 0, sizeof(*item));
		status = read_row(statement, item, error);
	}
	sqlite3_finalize(statement);
	if (db)
		sqlite3_close(db);
	if (status == PUBLISHER_OK)
		*out = result;
	else {
		publisher_repository_versions_free(&result);
		px_error_context(error, "Repository inventory", root);
	}
	return status;
}

size_t publisher_repository_versions_count(
	const publisher_repository_versions *versions)
{
	return versions ? versions->count : 0;
}

const publisher_repository_version *publisher_repository_versions_data(
	const publisher_repository_versions *versions)
{
	return versions ? versions->items : NULL;
}

void publisher_repository_versions_free(publisher_repository_versions **out)
{
	if (!out || !*out)
		return;
	publisher_repository_versions *versions = *out;
	for (size_t i = 0; i < versions->count; ++i) {
		free((void *)versions->items[i].name);
		free((void *)versions->items[i].version);
	}
	free(versions->items);
	free(versions->wip);
	free(versions);
	*out = NULL;
}
