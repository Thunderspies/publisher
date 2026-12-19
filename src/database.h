#ifndef PUBLISHER_DATABASE_H
#define PUBLISHER_DATABASE_H

#include "internal.h"
#include <sqlite3.h>
#include <stdlib.h>
#include <string.h>

static inline publisher_status px_db_error(sqlite3 *db,
	publisher_error *error)
{
	int code = sqlite3_errcode(db);
	publisher_status status = PUBLISHER_IO;
	if (code == SQLITE_CORRUPT || code == SQLITE_NOTADB ||
		code == SQLITE_SCHEMA || code == SQLITE_ERROR)
		status = PUBLISHER_INTEGRITY;
	else if (code == SQLITE_BUSY || code == SQLITE_LOCKED)
		status = PUBLISHER_BUSY;
	else if (code == SQLITE_NOMEM)
		status = PUBLISHER_MEMORY;
	const char *reason = "database_failed";
	switch (code & 255) {
	case SQLITE_READONLY:
		reason = "read_only";
		break;
	case SQLITE_PERM:
	case SQLITE_AUTH:
		reason = "permission_denied";
		break;
	case SQLITE_FULL:
		reason = "disk_full";
		break;
	case SQLITE_CORRUPT:
	case SQLITE_NOTADB:
		reason = "invalid_database";
		break;
	case SQLITE_BUSY:
	case SQLITE_LOCKED:
		reason = "busy";
		break;
	}
	px_log("error", "database", reason, status, NULL, "sqlite",
		sqlite3_extended_errcode(db));
	px_fail(error, status, sqlite3_errmsg(db));
	if (error)
		error->native_code = code;
	return status;
}

static inline publisher_status px_db_execute(sqlite3 *db, const char *query,
	publisher_error *error)
{
	return sqlite3_exec(db, query, NULL, NULL, NULL) == SQLITE_OK
		? PUBLISHER_OK : px_db_error(db, error);
}

static inline publisher_status px_db_prepare(sqlite3 *db, const char *query,
	sqlite3_stmt **statement, publisher_error *error)
{
	return sqlite3_prepare_v2(db, query, -1, statement, NULL) == SQLITE_OK
		? PUBLISHER_OK : px_db_error(db, error);
}

static inline publisher_status px_db_bind_text(sqlite3 *db,
	sqlite3_stmt *statement, int index, const char *value,
	publisher_status prior, publisher_error *error)
{
	if (prior != PUBLISHER_OK)
		return prior;
	int code = value ? sqlite3_bind_text(statement, index, value, -1,
		SQLITE_TRANSIENT) : sqlite3_bind_null(statement, index);
	return code == SQLITE_OK ? PUBLISHER_OK : px_db_error(db, error);
}

static inline publisher_status px_db_text_column(sqlite3_stmt *statement,
	int index, const char **out, publisher_error *error)
{
	*out = NULL;
	if (sqlite3_column_type(statement, index) == SQLITE_NULL)
		return PUBLISHER_OK;
	if (sqlite3_column_type(statement, index) != SQLITE_TEXT)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Saved text has an invalid storage type");
	const char *value = (const char *)sqlite3_column_text(statement, index);
	if (!value) {
		publisher_status status = px_fail(error, PUBLISHER_MEMORY,
			"Column read failed");
		if (error)
			error->native_code = sqlite3_errcode(
				sqlite3_db_handle(statement));
		return status;
	}
	if (memchr(value, 0, (size_t)sqlite3_column_bytes(statement, index)))
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Saved text contains a NUL");
	*out = value;
	return PUBLISHER_OK;
}

static inline publisher_status px_db_copy_column(sqlite3_stmt *statement,
	int index, char **out, publisher_error *error)
{
	*out = NULL;
	const char *value = NULL;
	publisher_status status = px_db_text_column(statement, index, &value,
		error);
	if (status != PUBLISHER_OK || !value)
		return status;
	*out = px_strdup(value);
	return *out ? PUBLISHER_OK
		: px_fail(error, PUBLISHER_MEMORY, "Column allocation failed");
}

static inline publisher_status px_db_copy_column(sqlite3_stmt *statement,
	int index, const char **out, publisher_error *error)
{
	char *value = NULL;
	publisher_status status = px_db_copy_column(statement, index, &value,
		error);
	*out = value;
	return status;
}

static inline publisher_status px_db_done(sqlite3 *db,
	sqlite3_stmt *statement, publisher_error *error, publisher_status prior)
{
	if (prior != PUBLISHER_OK) {
		sqlite3_finalize(statement);
		return prior;
	}
	int code = sqlite3_step(statement);
	publisher_status status = code == SQLITE_DONE
		? PUBLISHER_OK : px_db_error(db, error);
	sqlite3_finalize(statement);
	return status;
}

static inline publisher_status px_db_integer(sqlite3 *db, const char *query,
	int *out, publisher_error *error)
{
	sqlite3_stmt *statement = NULL;
	publisher_status status = px_db_prepare(db, query, &statement, error);
	if (status == PUBLISHER_OK) {
		if (sqlite3_step(statement) == SQLITE_ROW)
			*out = sqlite3_column_int(statement, 0);
		else
			status = px_db_error(db, error);
	}
	sqlite3_finalize(statement);
	return status;
}

#endif
