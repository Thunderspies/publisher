#include "internal.h"
#include "low_level.hpp"
#include "database.h"
#include "pack_authoring.hpp"
#include "authoring_store.hpp"
#include "util.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A tree owns a connection, never a monitored set or release selection. */
struct publisher_tree {
	char *root;
	char *repository;
	int active;
};

struct publisher_ingestions {
	publisher_ingestion *items;
	size_t count;
};

struct tree_request {
	char *source;
	char *relative;
	char *name;
	publisher_header_recipe recipe;
	publisher_compression_policy compression;
};

struct tree_memo {
	sqlite3 *db;
	sqlite3_stmt *lookup;
	sqlite3_stmt *save;
	int transaction;
};

static publisher_status memory(publisher_error *error)
{
	return px_fail(error, PUBLISHER_MEMORY, "Tree allocation failed");
}

static publisher_status absolute(const char *path, char **out,
	publisher_error *error)
{
	publisher_status status = px_absolute(path, out, error);
	if (status == PUBLISHER_OK) {
		size_t length = strlen(*out);
		while (length > 1 && (*out)[length - 1] == '/' &&
			!(length == 3 && (*out)[1] == ':'))
			(*out)[--length] = 0;
	}
	return status;
}

static publisher_status legacy_state(const char *root, publisher_error *error)
{
	char *path = px_join(root, ".publisher/state.sqlite3");
	if (!path)
		return memory(error);
	publisher_status status = px_inspect(path, 0, error);
	free(path);
	if (status == PUBLISHER_OK)
		return px_fail(error, PUBLISHER_UNSUPPORTED,
			"Directory contains a release or legacy workspace. "
			"Choose a separate asset tree; state is unchanged.");
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	return status;
}

static publisher_status validate_repository(publisher_tree *tree,
	const char *repository, publisher_error *error)
{
	if (!repository || !*repository || strstr(repository, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"A native repository outside the tree is required");
	publisher_status status = absolute(repository, &tree->repository,
		error);
	char *relative = NULL;
	if (status == PUBLISHER_OK)
		status = px_relative_path(tree->repository, tree->root,
			&relative, error);
	int overlap = relative != NULL;
	free(relative);
	relative = NULL;
	if (status == PUBLISHER_OK && !overlap)
		status = px_relative_path(tree->root, tree->repository,
			&relative, error);
	overlap |= relative != NULL;
	free(relative);
	if (status == PUBLISHER_OK && overlap)
		status = px_fail(error, PUBLISHER_INVALID,
			"Asset tree and file repository must not overlap");
	return status;
}

static publisher_status allocate_tree(const char *root, publisher_tree **out,
	publisher_error *error)
{
	*out = (publisher_tree *)calloc(1, sizeof(**out));
	if (!*out)
		return memory(error);
	publisher_status status = absolute(root, &(*out)->root, error);
	if (status == PUBLISHER_OK)
		status = px_inspect((*out)->root, 1, error);
	return status;
}

publisher_status publisher_tree_init(const char *root, const char *repository,
	publisher_tree **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Tree output is required");
	publisher_tree *tree = NULL;
	publisher_status status = allocate_tree(root, &tree, error);
	if (status == PUBLISHER_OK)
		status = validate_repository(tree, repository, error);
	if (status == PUBLISHER_OK)
		status = legacy_state(tree->root, error);
	char *path = tree ? px_join(tree->root, ".publisher/tree.json") : NULL;
	if (status == PUBLISHER_OK && !path)
		status = memory(error);
	if (status == PUBLISHER_OK) {
		status = px_inspect(path, 0, error);
		if (status == PUBLISHER_OK)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Asset tree is already initialized");
		else if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			status = PUBLISHER_OK;
		}
	}
	yyjson_mut_doc *doc = NULL;
	char *bytes = NULL;
	if (status == PUBLISHER_OK) {
		doc = yyjson_mut_doc_new(NULL);
		yyjson_mut_val *object = doc ? yyjson_mut_obj(doc) : NULL;
		if (!object || !yyjson_mut_obj_add_int(doc, object,
			"version", 1) || !yyjson_mut_obj_add_strcpy(doc,
			object, "repository", tree->repository))
			status = memory(error);
		if (status == PUBLISHER_OK) {
			yyjson_mut_doc_set_root(doc, object);
			bytes = yyjson_mut_write(doc, 0, NULL);
			if (!bytes)
				status = memory(error);
		}
	}
	const char *children[] = {"objects", "versions"};
	for (size_t i = 0; status == PUBLISHER_OK && i < 2; ++i) {
		char *directory = px_join(tree->repository, children[i]);
		status = directory ? px_mkdirs(directory, error)
			: memory(error);
		free(directory);
	}
	if (status == PUBLISHER_OK)
		status = px_write(path, bytes, strlen(bytes), 0, NULL, NULL,
			error);
	free(bytes);
	yyjson_mut_doc_free(doc);
	free(path);
	if (status == PUBLISHER_OK)
		*out = tree;
	else
		publisher_tree_close(&tree);
	return status;
}

publisher_status publisher_tree_open(const char *root, publisher_tree **out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Tree output is required");
	publisher_tree *tree = NULL;
	publisher_status status = allocate_tree(root, &tree, error);
	publisher_buffer *bytes = NULL;
	if (status == PUBLISHER_OK)
		status = px_read_location(tree->root, ".publisher/tree.json",
			PX_METADATA_LIMIT, NULL, NULL, &bytes, error);
	if (status == PUBLISHER_NOT_FOUND) {
		publisher_status old = legacy_state(tree->root, error);
		status = old == PUBLISHER_OK
			? px_fail(error, PUBLISHER_NOT_FOUND,
				"Tree is not initialized; use tree init TREE "
				"--repository FILE_ROOT") : old;
	}
	yyjson_doc *doc = NULL;
	if (status == PUBLISHER_OK) {
		doc = yyjson_read((const char *)publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), 0);
		yyjson_val *object = doc ? yyjson_doc_get_root(doc) : NULL;
		yyjson_val *version = yyjson_obj_get(object, "version");
		yyjson_val *value = yyjson_obj_get(object, "repository");
		const char *repository = yyjson_get_str(value);
		if (!yyjson_is_obj(object) || yyjson_obj_size(object) != 2 ||
			!yyjson_is_int(version) ||
			yyjson_get_sint(version) != 1 ||
			!repository ||
			strlen(repository) != yyjson_get_len(value))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid asset-tree configuration");
		else if (!(repository[0] == '/' || repository[0] == '\\' ||
			(strlen(repository) > 1 && repository[1] == ':')))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Tree repository must be an absolute path");
		else
			status = validate_repository(tree, repository, error);
	}
	yyjson_doc_free(doc);
	publisher_buffer_free(&bytes);
	if (status == PUBLISHER_OK)
		*out = tree;
	else
		publisher_tree_close(&tree);
	return status;
}

void publisher_tree_close(publisher_tree **tree)
{
	if (!tree || !*tree || (*tree)->active)
		return;
	free((*tree)->root);
	free((*tree)->repository);
	free(*tree);
	*tree = NULL;
}

const char *publisher_tree_repository(const publisher_tree *tree)
{
	return tree ? tree->repository : NULL;
}

size_t publisher_ingestions_count(const publisher_ingestions *result)
{
	return result ? result->count : 0;
}

const publisher_ingestion *publisher_ingestions_data(
	const publisher_ingestions *result)
{
	return result ? result->items : NULL;
}

void publisher_ingestions_free(publisher_ingestions **result)
{
	if (!result || !*result)
		return;
	for (size_t i = 0; i < (*result)->count; ++i) {
		free((void *)(*result)->items[i].source);
		free((void *)(*result)->items[i].name);
		free((void *)(*result)->items[i].version);
	}
	free((*result)->items);
	free(*result);
	*result = NULL;
}

static publisher_status prepare_request(publisher_tree *tree,
	const publisher_tree_request *input, tree_request *out,
	publisher_error *error)
{
	if (!input->path || !*input->path ||
		input->compression < PUBLISHER_COMPRESSION_DEFAULT ||
		input->compression > PUBLISHER_COMPRESSION_NEVER ||
		(input->header_recipe &&
			!px_recipe_valid(input->header_recipe)))
		return px_fail(error, PUBLISHER_INVALID,
			"Path and valid capture policies are required");
	out->recipe = input->header_recipe ? *input->header_recipe
		: publisher_header_recipe{PUBLISHER_HEADER_AUTO, 0, 0};
	out->compression = input->compression == PUBLISHER_COMPRESSION_DEFAULT
		? PUBLISHER_COMPRESSION_AUTO : input->compression;
	int rooted = input->path[0] == '/' || input->path[0] == '\\' ||
		(strlen(input->path) > 1 && input->path[1] == ':');
	char *joined = rooted ? px_strdup(input->path)
		: px_join(tree->root, input->path);
	publisher_status status = joined
		? px_absolute(joined, &out->source, error) : memory(error);
	free(joined);
	if (status == PUBLISHER_OK)
		status = px_inspect(out->source, 0, error);
	if (status == PUBLISHER_OK)
		status = px_relative_path(out->source, tree->root,
			&out->relative, error);
	if (status == PUBLISHER_OK && !out->relative)
		status = px_fail(error, PUBLISHER_INVALID,
			"File is outside the asset tree");
	if (status == PUBLISHER_OK)
		status = px_normalize_owned(out->relative, &out->name, error,
			"Tree allocation failed");
	if (status == PUBLISHER_OK &&
		(!strcmp(out->name, ".publisher") ||
			!strncmp(out->name, ".publisher/", 11)))
		status = px_fail(error, PUBLISHER_INVALID,
			"Private .publisher files cannot be ingested");
	return status;
}

static int compare_requests(const void *left, const void *right)
{
	const tree_request *a = *(const tree_request *const *)left;
	const tree_request *b = *(const tree_request *const *)right;
	return strcmp(a->name, b->name);
}

static publisher_status prepare_requests(publisher_tree *tree,
	const publisher_tree_request *inputs, size_t count, tree_request **out,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	*out = (tree_request *)calloc(count, sizeof(**out));
	tree_request **sorted = (tree_request **)calloc(count, sizeof(*sorted));
	if (!*out || !sorted) {
		free(sorted);
		return memory(error);
	}
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; i < count && status == PUBLISHER_OK; ++i) {
		status = px_progress(progress, state, "validate",
			inputs[i].path, i, count, error);
		if (status == PUBLISHER_OK)
			status = prepare_request(tree, inputs + i, *out + i,
				error);
		sorted[i] = *out + i;
		if (status != PUBLISHER_OK)
			px_error_context(error, "Add", inputs[i].path);
	}
	if (status == PUBLISHER_OK)
		qsort(sorted, count, sizeof(*sorted), compare_requests);
	for (size_t i = 1; status == PUBLISHER_OK && i < count; ++i)
		if (!strcmp(sorted[i - 1]->name, sorted[i]->name)) {
			status = px_fail(error, PUBLISHER_INVALID,
				"Requested files derive the same name");
			px_error_context(error, "Name", sorted[i]->name);
		}
	free(sorted);
	return status;
}

static publisher_status memo_open(publisher_tree *tree, tree_memo *memo,
	publisher_error *error)
{
	char *path = px_join(tree->root, ".publisher/cache.sqlite3");
	if (!path)
		return memory(error);
	publisher_status status = px_inspect(path, 0, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	if (status == PUBLISHER_OK && sqlite3_open_v2(path, &memo->db,
		SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
			SQLITE_OPEN_NOFOLLOW,
		NULL) != SQLITE_OK)
		status = memo->db ? px_db_error(memo->db, error)
			: memory(error);
	free(path);
	int application = 0, version = 0, tables = 0;
	if (status == PUBLISHER_OK)
		status = px_db_integer(memo->db, "PRAGMA application_id",
			&application, error);
	if (status == PUBLISHER_OK)
		status = px_db_integer(memo->db, "PRAGMA user_version",
			&version, error);
	int fresh = !application && !version;
	if (status == PUBLISHER_OK && fresh)
		status = px_db_integer(memo->db,
			"SELECT count(*) FROM sqlite_master WHERE type='table'",
			&tables, error);
	if (status == PUBLISHER_OK &&
		((fresh && tables) || (!fresh &&
			(application != 1347764787 || version != 2))))
		status = px_fail(error, PUBLISHER_UNSUPPORTED,
			"Unsupported cache; remove .publisher/cache.sqlite3 "
			"to rebuild memoization");
	if (status == PUBLISHER_OK)
		status = px_db_execute(memo->db,
			"PRAGMA trusted_schema=OFF; BEGIN IMMEDIATE", error);
	memo->transaction = status == PUBLISHER_OK;
	if (status == PUBLISHER_OK && fresh)
		status = px_db_execute(memo->db,
			"PRAGMA application_id=1347764787;"
			"PRAGMA user_version=2;"
			"CREATE TABLE memo(path TEXT PRIMARY KEY,"
			"repository TEXT NOT NULL,mode INTEGER NOT NULL,"
			"prefix INTEGER NOT NULL,adjustment INTEGER NOT NULL,"
			"compression INTEGER NOT NULL,"
			"observation TEXT NOT NULL,"
			"version TEXT NOT NULL)", error);
	const char *lookup = "SELECT observation,version FROM memo WHERE "
		"path=?1 AND repository=?2 AND mode=?3 AND prefix=?4 AND "
		"adjustment=?5 AND compression=?6";
	const char *save = "INSERT INTO memo VALUES(?1,?2,?3,?4,?5,?6,?7,?8) "
		"ON CONFLICT(path) DO UPDATE SET "
		"repository=excluded.repository,"
		"mode=excluded.mode,prefix=excluded.prefix,"
		"adjustment=excluded.adjustment,"
		"compression=excluded.compression,"
		"observation=excluded.observation,version=excluded.version";
	if (status == PUBLISHER_OK)
		status = px_db_prepare(memo->db, lookup, &memo->lookup, error);
	if (status == PUBLISHER_OK)
		status = px_db_prepare(memo->db, save, &memo->save, error);
	return status;
}

static publisher_status memo_bind(tree_memo *memo, sqlite3_stmt *statement,
	publisher_tree *tree, const tree_request *request,
	publisher_error *error)
{
	sqlite3_reset(statement);
	sqlite3_clear_bindings(statement);
	if (sqlite3_bind_text(statement, 1, request->relative, -1,
		SQLITE_STATIC) != SQLITE_OK ||
		sqlite3_bind_text(statement, 2, tree->repository, -1,
			SQLITE_STATIC) != SQLITE_OK ||
		sqlite3_bind_int(statement, 3, request->recipe.mode) !=
			SQLITE_OK ||
		sqlite3_bind_int64(statement, 4,
			(sqlite3_int64)request->recipe.prefix_size) !=
			SQLITE_OK ||
		sqlite3_bind_int64(statement, 5, request->recipe.adjustment) !=
			SQLITE_OK ||
		sqlite3_bind_int(statement, 6, request->compression) !=
			SQLITE_OK)
		return px_db_error(memo->db, error);
	return PUBLISHER_OK;
}

static publisher_status object_present(const char *repository,
	const char *digest, uint64_t expected, publisher_error *error)
{
	char relative[80];
	snprintf(relative, sizeof(relative), "objects/%s", digest);
	char *path = px_join(repository, relative);
	if (!path)
		return memory(error);
	FILE *file = NULL;
	char observation[256];
	uint64_t size = 0;
	publisher_status status = px_open_source(path, &file, observation,
		&size, error);
	if (file)
		fclose(file);
	free(path);
	if (status == PUBLISHER_OK && size != expected)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Cached object has incorrect size");
	return status;
}

static publisher_status memo_lookup(tree_memo *memo, publisher_tree *tree,
	const char *staging, px_authoring_store *packed,
	const tree_request *request, const char *observation,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error)
{
	publisher_status status = memo_bind(memo, memo->lookup, tree, request,
		error);
	int code = status == PUBLISHER_OK ? sqlite3_step(memo->lookup)
		: SQLITE_ERROR;
	if (status == PUBLISHER_OK && code == SQLITE_ROW) {
		const char *saved = (const char *)sqlite3_column_text(
			memo->lookup, 0);
		const char *version = (const char *)sqlite3_column_text(
			memo->lookup, 1);
		if (!saved || !version ||
			strlen(saved) != (size_t)sqlite3_column_bytes(
			memo->lookup, 0) ||
			strlen(version) != (size_t)sqlite3_column_bytes(
				memo->lookup, 1))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid requested tree-cache row");
		else if (!strcmp(saved, observation)) {
			const char *repositories[] = {tree->repository};
			bool local = false;
			if (packed)
				status = px_store_read(packed, tree->repository,
					request->name, version, progress,
					state, out, error, &local);
			else
				status = publisher_read_version(repositories, 1,
					request->name, version, progress,
					state, out, error);
			pack_repository *sealed = NULL;
			if (status == PUBLISHER_OK && packed) {
				sealed = local ? &packed->temporary :
					&packed->published;
				if (local)
					repositories[0] = packed->local;
			}
			if (status == PUBLISHER_NOT_FOUND && packed) {
				px_clear(error);
				repositories[0] = staging;
				status = publisher_read_version(repositories, 1,
					request->name, version, progress, state,
					out, error);
			}
			if (status == PUBLISHER_INVALID)
				status = px_fail(error, PUBLISHER_INTEGRITY,
					"Invalid tree-cache version");
			const publisher_file_info *info =
				publisher_version_info(*out);
			if (status == PUBLISHER_OK && packed)
				status = px_verify_version_cached(repositories,
					1, *out, progress, state, error,
					sealed);
			if (status == PUBLISHER_OK && !packed)
				status = object_present(tree->repository,
					info->sha256, info->stored_size, error);
			if (status == PUBLISHER_OK && !packed &&
				info->header_size)
				status = object_present(tree->repository,
					info->header_sha256, info->header_size,
					error);
			if (status == PUBLISHER_NOT_FOUND) {
				publisher_version_free(out);
				px_clear(error);
				status = PUBLISHER_OK;
			}
		}
	} else if (status == PUBLISHER_OK && code != SQLITE_DONE) {
		status = px_db_error(memo->db, error);
	}
	sqlite3_reset(memo->lookup);
	sqlite3_clear_bindings(memo->lookup);
	return status;
}

static publisher_status memo_save(tree_memo *memo, publisher_tree *tree,
	const tree_request *request, const char *observation,
	const char *version, publisher_error *error)
{
	publisher_status status = memo_bind(memo, memo->save, tree, request,
		error);
	if (status == PUBLISHER_OK &&
		(sqlite3_bind_text(memo->save, 7, observation, -1,
			SQLITE_STATIC) != SQLITE_OK ||
			sqlite3_bind_text(memo->save, 8, version, -1,
				SQLITE_STATIC) != SQLITE_OK))
		status = px_db_error(memo->db, error);
	if (status == PUBLISHER_OK && sqlite3_step(memo->save) != SQLITE_DONE)
		status = px_db_error(memo->db, error);
	sqlite3_reset(memo->save);
	sqlite3_clear_bindings(memo->save);
	return status;
}

static publisher_status ingest_one(bool wip, publisher_tree *tree,
	const char *staging, px_authoring_store *packs,
	const tree_request *request, tree_memo *memo,
	publisher_progress_fn progress, void *state, publisher_ingestion *out,
	int *capture_attempted, publisher_error *error)
{
	char before[256], after[256];
	publisher_status status = px_source_stat(request->source, before,
		error);
	publisher_version *version = NULL;
	if (status == PUBLISHER_OK && memo->db)
		status = memo_lookup(memo, tree, staging, packs, request,
			before, progress, state, &version, error);
	int cached = version != NULL;
	if (status == PUBLISHER_OK && !cached) {
		*capture_attempted = 1;
		status = px_capture(staging, request->source,
			request->name, &request->recipe,
			request->compression, progress, state, &version, error);
	}
	if (status == PUBLISHER_OK)
		status = px_source_stat(request->source, after, error);
	if (status == PUBLISHER_OK && strcmp(before, after))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Source changed during ingestion");
	const publisher_file_info *info = publisher_version_info(version);
	if (status == PUBLISHER_OK && memo->db && !cached)
		status = memo_save(memo, tree, request, after, info->version,
			error);
	if (status == PUBLISHER_OK) {
		out->source = px_strdup(request->relative);
		out->name = px_strdup(request->name);
		out->version = px_strdup(info->version);
		out->cached = cached;
		if (!out->source || !out->name || !out->version)
			status = memory(error);
	}
	if (status == PUBLISHER_OK)
		status = px_repository_record(staging, wip, info, error);
	publisher_version_free(&version);
	if (status != PUBLISHER_OK)
		px_error_context(error, "Add", request->source);
	return status;
}

publisher_status publisher_tree_add(publisher_tree *tree,
	const publisher_tree_request *inputs, size_t count, int no_cache,
	publisher_progress_fn progress, void *state, publisher_ingestions **out,
	publisher_error *error)
{
	return px_tree_add(false, tree, inputs, count, no_cache, progress,
		state, out, error);
}

publisher_status px_tree_add(bool wip, publisher_tree *tree,
	const publisher_tree_request *inputs, size_t count, int no_cache,
	publisher_progress_fn progress, void *state, publisher_ingestions **out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || !tree || !inputs || !count ||
		count > SIZE_MAX / sizeof(tree_request) ||
		count > SIZE_MAX / sizeof(publisher_ingestion) ||
		(no_cache != 0 && no_cache != 1))
		return px_fail(error, PUBLISHER_INVALID,
			"Tree, files, result and cache choice are required");
	if (tree->active)
		return px_fail(error, PUBLISHER_BUSY,
			"Tree operation is already active");
	tree->active = 1;
	tree_request *requests = NULL;
	publisher_status status = prepare_requests(tree, inputs, count,
		&requests, progress, state, error);
	publisher_ingestions *result = NULL;
	if (status == PUBLISHER_OK) {
		result = (publisher_ingestions *)calloc(1, sizeof(*result));
		if (result)
			result->items = (publisher_ingestion *)calloc(count,
				sizeof(*result->items));
		if (!result || !result->items)
			status = memory(error);
		else
			result->count = count;
	}
	tree_memo memo = {};
	char *staging = NULL;
	px_pack_capture *guard = NULL;
	px_authoring_store packed = {};
	int capture_attempted = 0;
	size_t completed = 0;
	if (status == PUBLISHER_OK)
		status = px_pack_capture_open(tree->repository, wip,
			&staging, &guard, error);
	if (status == PUBLISHER_OK && !no_cache)
		status = memo_open(tree, &memo, error);
	px_authoring_store *catalog = guard ? &packed : NULL;
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		status = px_progress(progress, state, "add", requests[i].name,
			i, count, error);
		if (status == PUBLISHER_OK)
			status = ingest_one(wip, tree, staging, catalog,
				requests + i, &memo, progress, state,
				result->items + i, &capture_attempted, error);
		if (status == PUBLISHER_OK)
			++completed;
	}
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "save", tree->root, count,
			count, error);
	if (status == PUBLISHER_OK && memo.transaction)
		status = px_db_execute(memo.db, "COMMIT", error);
	if (status != PUBLISHER_OK && memo.transaction)
		sqlite3_exec(memo.db, "ROLLBACK", NULL, NULL, NULL);
	sqlite3_finalize(memo.lookup);
	sqlite3_finalize(memo.save);
	if (memo.db)
		sqlite3_close(memo.db);
	px_store_clear(&packed);
	px_pack_capture_close(&guard);
	free(staging);
	if (requests)
		for (size_t i = 0; i < count; ++i) {
			free(requests[i].source);
			free(requests[i].relative);
			free(requests[i].name);
		}
	free(requests);
	if (status == PUBLISHER_OK)
		*out = result;
	else {
		publisher_ingestions_free(&result);
		const char *effect = capture_attempted
			? (memo.transaction
				? "Cache rolled back; immutable output "
					"may remain"
				: "Immutable output may remain")
			: (memo.transaction
				? "Cache rolled back. No public "
					"versions written"
				: "No public versions written");
		px_error_context(error, effect, tree->repository);
		if (completed)
			px_error_context(error,
				"Earlier repository inventory updates remain",
				tree->repository);
	}
	tree->active = 0;
	return status;
}
