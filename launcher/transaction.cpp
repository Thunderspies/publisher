#include "transaction.h"
#include "../src/internal.h"
#include "../src/util.h"

#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

static const char active[] = "transaction";
static const char starting[] = "transaction.next";
static const char retired[] = "transaction.done";
static const char inventory[] = "state.json";

enum frame_action {
	FRAME_CHECKPOINT, FRAME_COMMIT, FRAME_COMPLETE, FRAME_DISCARD
};

struct pl_transaction {
	pl_fs *root;
	pl_fs *directory;
	pl_fs *base;
	pl_fs *target;
	pl_fs *journal;
	publisher_release *release;
	char token[128];
	char snapshot_hash[65];
	pl_transaction_operation *operations;
	size_t count;
	size_t capacity;
	size_t saved;
	size_t committed_count;
	uint64_t next;
	frame_action terminal;
	bool committed;
	bool repair;
	bool reopen;
};

static publisher_status bad_journal(publisher_error *error)
{
	return px_fail(error, PUBLISHER_INTEGRITY,
		"Invalid launcher transaction journal");
}

static const char *json_text(yyjson_val *value)
{
	const char *text = yyjson_get_str(value);
	return text && strlen(text) == yyjson_get_len(value) ? text : NULL;
}

static publisher_status open_directory(pl_fs *root, const char *path,
	pl_fs **out, publisher_error *error)
{
	char *native = NULL;
	publisher_status status = pl_fs_pin(root, path, 0, out,
		&native, error);
	free(native);
	return status;
}

static publisher_status open_layout(pl_transaction *transaction,
	const char *name, publisher_error *error)
{
	char path[64];
	snprintf(path, sizeof(path), "%s/header", name);
	publisher_status status = open_directory(transaction->root, path,
		&transaction->directory, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_identity(transaction->directory,
			transaction->token, error);
	if (status == PUBLISHER_OK)
		status = open_directory(transaction->directory,
			"base/state.json", &transaction->base, error);
	if (status == PUBLISHER_OK)
		status = open_directory(transaction->directory,
			"target/state.json", &transaction->target, error);
	if (status == PUBLISHER_OK)
		status = open_directory(transaction->directory,
			"journal/frame.next", &transaction->journal, error);
	return status;
}

static publisher_status write_document(pl_fs *fs, const char *path,
	const void *bytes, size_t size, publisher_error *error,
	char saved_digest[65] = NULL)
{
	char digest[65];
	publisher_status status = px_hash(bytes, size, digest, error);
	FILE *file = NULL;
	if (status == PUBLISHER_OK)
		status = pl_fs_write(fs, path, 1, &file, error);
	if (status == PUBLISHER_OK &&
		(fwrite(digest, 1, 64, file) != 64 ||
		 fwrite(bytes, 1, size, file) != size)) {
		px_log_file(PUBLISHER_IO, "Write transaction", path, errno);
		status = px_fail(error, PUBLISHER_IO,
			"Cannot write launcher transaction");
	}
	if (status == PUBLISHER_OK)
		status = pl_file_flush(file, error);
	if (file && fclose(file) && status == PUBLISHER_OK) {
		px_log_file(PUBLISHER_IO, "Close transaction", path, errno);
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close launcher transaction");
	}
	if (status == PUBLISHER_OK && saved_digest)
		memcpy(saved_digest, digest, sizeof(digest));
	return status;
}

static publisher_status read_document(pl_fs *fs, const char *path,
	char **out, size_t *length, publisher_error *error,
	char verified_digest[65] = NULL)
{
	*out = NULL;
	*length = 0;
	uint64_t size = 0;
	int kind = 0;
	publisher_status status = pl_fs_stat(fs, path, &kind, &size, error);
	if (status != PUBLISHER_OK)
		return status;
	if (kind != 1 || size <= 64 || size > SIZE_MAX)
		return bad_journal(error);
	char *data = (char *)malloc((size_t)size - 64);
	if (!data)
		return px_fail(error, PUBLISHER_MEMORY,
			"Launcher transaction allocation failed");
	FILE *file = NULL;
	char digest[65];
	status = pl_fs_read(fs, path, &file, error);
	if (status == PUBLISHER_OK) {
		size_t start = fread(digest, 1, 64, file);
		size_t got = fread(data, 1, (size_t)size - 64, file);
		int extra = fgetc(file);
		if (ferror(file))
			status = px_fail(error, PUBLISHER_IO,
				"Cannot read launcher transaction");
		else if (start != 64 || got != size - 64 || extra != EOF)
			status = bad_journal(error);
	}
	if (file && fclose(file) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close launcher transaction");
	char actual[65];
	if (status == PUBLISHER_OK)
		status = px_hash(data, (size_t)size - 64, actual, error);
	if (status == PUBLISHER_OK && memcmp(digest, actual, 64))
		status = bad_journal(error);
	if (status != PUBLISHER_OK) {
		free(data);
		return status;
	}
	if (verified_digest)
		memcpy(verified_digest, actual, sizeof(actual));
	*out = data;
	*length = (size_t)size - 64;
	return PUBLISHER_OK;
}

static publisher_status write_json(pl_fs *fs, const char *path,
	yyjson_mut_doc *doc, bool ok, publisher_error *error)
{
	size_t size = 0;
	char *bytes = ok ? yyjson_mut_write(doc, 0, &size) : NULL;
	publisher_status status = bytes ?
		write_document(fs, path, bytes, size, error) :
		px_fail(error, PUBLISHER_MEMORY,
			"Launcher transaction JSON allocation failed");
	free(bytes);
	yyjson_mut_doc_free(doc);
	return status;
}

static publisher_status read_json(pl_fs *fs, const char *path,
	yyjson_doc **out, publisher_error *error)
{
	size_t length = 0;
	char *bytes = NULL;
	publisher_status status = read_document(fs, path, &bytes, &length,
		error);
	if (status == PUBLISHER_OK) {
		yyjson_read_err detail = {};
		*out = yyjson_read_opts(bytes, length, 0, NULL, &detail);
		if (!*out) {
			bool oom = detail.code ==
				YYJSON_READ_ERROR_MEMORY_ALLOCATION;
			status = oom ? px_fail(error, PUBLISHER_MEMORY,
				"Transaction JSON allocation failed") :
				bad_journal(error);
		}
	}
	free(bytes);
	return status;
}

static void close_layout(pl_transaction *transaction)
{
	pl_fs_close(&transaction->journal);
	pl_fs_close(&transaction->target);
	pl_fs_close(&transaction->base);
	pl_fs_close(&transaction->directory);
}

void pl_transaction_close(pl_transaction **transaction)
{
	if (!transaction || !*transaction)
		return;
	auto *owned = *transaction;
	*transaction = NULL;
	for (size_t i = 0; i < owned->count; ++i)
		free((void *)owned->operations[i].path);
	free(owned->operations);
	publisher_release_free(&owned->release);
	close_layout(owned);
	free(owned);
}

static void frame_name(uint64_t sequence, char name[21])
{
	snprintf(name, 21, "%020" PRIu64, sequence);
}

static bool frame_number(const char *name, uint64_t *out)
{
	if (strlen(name) != 20)
		return false;
	uint64_t result = 0;
	for (size_t i = 0; i < 20; ++i) {
		if (name[i] < '0' || name[i] > '9')
			return false;
		unsigned digit = (unsigned)(name[i] - '0');
		if (result > (UINT64_MAX - digit) / 10)
			return false;
		result = result * 10 + digit;
	}
	*out = result;
	return true;
}

struct frame_visit {
	pl_fs *root;
	publisher_error *error;
	publisher_status status;
	uint64_t count;
	uint64_t largest;
	bool remove;
};

static int visit_frame(const char *name, int kind, void *opaque)
{
	auto *visit = (frame_visit *)opaque;
	uint64_t number = 0;
	bool temporary = !strcmp(name, "frame.next");
	if (kind != 1 || (!temporary && !frame_number(name, &number))) {
		visit->status = bad_journal(visit->error);
		return 0;
	}
	if (visit->remove)
		visit->status = pl_fs_remove(visit->root, name, 0,
			visit->error);
	else if (!temporary) {
		if (visit->count == UINT64_MAX) {
			visit->status = bad_journal(visit->error);
			return 0;
		}
		++visit->count;
		if (number > visit->largest)
			visit->largest = number;
	}
	return visit->status == PUBLISHER_OK;
}

static publisher_status cleanup_layout(pl_fs *fs, const char *name,
	bool remove_state, publisher_error *error)
{
	int kind = 0;
	publisher_status status = pl_fs_stat(fs, name, &kind, NULL, error);
	if (status != PUBLISHER_OK || !kind)
		return status;
	if (kind != 2)
		return bad_journal(error);
	if (remove_state) {
		status = pl_fs_stat(fs, inventory, &kind, NULL, error);
		if (status != PUBLISHER_OK)
			return status;
		if (kind != 1)
			return bad_journal(error);
	}
	char path[64];
	snprintf(path, sizeof(path), "%s/journal", name);
	status = pl_fs_stat(fs, path, &kind, NULL, error);
	if (status == PUBLISHER_OK && kind == 2) {
		pl_fs *journal = NULL;
		snprintf(path, sizeof(path), "%s/journal/frame.next", name);
		status = open_directory(fs, path, &journal, error);
		frame_visit visitor = {journal, error, PUBLISHER_OK,
			0, 0, true};
		if (status == PUBLISHER_OK)
			status = pl_fs_list(journal, "", visit_frame, &visitor,
				error);
		if (status == PUBLISHER_OK)
			status = visitor.status;
		pl_fs_close(&journal);
	} else if (status == PUBLISHER_OK && kind)
		status = bad_journal(error);
	const char *files[] = {"header", "snapshot", "target/state.next",
		"target/state.json", "base/state.json"};
	size_t count = remove_state ? sizeof(files) / sizeof(*files) : 2;
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		snprintf(path, sizeof(path), "%s/%s", name, files[i]);
		status = pl_fs_remove(fs, path, 0, error);
	}
	const char *dirs[] = {"journal", "base", "target"};
	for (auto *dir : dirs) {
		if (status != PUBLISHER_OK)
			break;
		snprintf(path, sizeof(path), "%s/%s", name, dir);
		status = pl_fs_remove(fs, path, 1, error);
	}
	return status == PUBLISHER_OK ? pl_fs_remove(fs, name, 1, error) :
		status;
}

static bool valid_operation(const pl_transaction_operation *operation,
	bool committed)
{
	return operation && operation->kind >= PL_TXN_REPLACE &&
		operation->kind <= PL_TXN_MIGRATE &&
		(operation->kind != PL_TXN_MIGRATE ||
		 (!committed && operation->phase == PL_TXN_READY &&
		  operation->identity && *operation->identity &&
		  operation->stamp && *operation->stamp)) &&
		(operation->kind != PL_TXN_RELOCATE ||
		 (operation->phase == PL_TXN_READY &&
		  operation->staged && *operation->staged &&
		  operation->identity && *operation->identity)) &&
		operation->phase >= PL_TXN_RESERVED &&
		operation->phase <= PL_TXN_APPLIED &&
		(committed ? operation->phase == PL_TXN_APPLIED ||
		   (operation->kind == PL_TXN_REPLACE &&
		    operation->phase == PL_TXN_READY) :
		   operation->phase != PL_TXN_APPLIED) &&
		pl_relative(operation->path) &&
		(!operation->staged || !*operation->staged ||
		 pl_relative(operation->staged)) &&
		(!operation->identity || strlen(operation->identity) < 128) &&
		(!operation->old_identity ||
		 strlen(operation->old_identity) < 128) &&
		(!operation->stamp || strlen(operation->stamp) < 256) &&
		(!operation->old_stamp || strlen(operation->old_stamp) < 256);
}

publisher_status pl_transaction_add(pl_transaction *transaction,
	const pl_transaction_operation *operation, publisher_error *error)
{
	if (!transaction || transaction->terminal || transaction->reopen ||
		!valid_operation(operation, transaction->committed))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid launcher transaction operation");
	auto copy = *operation;
	if (transaction->count == transaction->capacity) {
		if (transaction->capacity > SIZE_MAX / 2 /
			sizeof(*transaction->operations))
			return px_fail(error, PUBLISHER_CAPACITY,
				"Too many launcher transaction operations");
		size_t count = transaction->capacity ?
			2 * transaction->capacity : 16;
		auto *next = (pl_transaction_operation *)realloc(
			transaction->operations,
			count * sizeof(pl_transaction_operation));
		if (!next)
			return px_fail(error, PUBLISHER_MEMORY,
				"Transaction operation allocation failed");
		transaction->capacity = count;
		transaction->operations = next;
	}
	const char **strings[] = {&copy.path, &copy.staged, &copy.identity,
		&copy.old_identity, &copy.stamp, &copy.old_stamp};
	size_t size = 0;
	for (auto *string : strings) {
		if (!*string)
			*string = "";
		size += strlen(*string) + 1;
	}
	char *cursor = (char *)malloc(size);
	if (!cursor)
		return px_fail(error, PUBLISHER_MEMORY,
			"Transaction operation allocation failed");
	for (auto *string : strings) {
		size_t part = strlen(*string) + 1;
		memcpy(cursor, *string, part);
		*string = cursor;
		cursor += part;
	}
	transaction->operations[transaction->count++] = copy;
	return PUBLISHER_OK;
}

static bool write_operation(yyjson_mut_doc *doc, yyjson_mut_val *array,
	const pl_transaction_operation *operation)
{
	yyjson_mut_val *obj = yyjson_mut_obj(doc);
	char prepare[33];
	px_hex_encode(operation->prepare_id, sizeof(operation->prepare_id),
		prepare);
	return obj && yyjson_mut_arr_add_val(array, obj) &&
		yyjson_mut_obj_add_uint(doc, obj, "kind", operation->kind) &&
		yyjson_mut_obj_add_uint(doc, obj, "phase", operation->phase) &&
		yyjson_mut_obj_add_str(doc, obj, "path", operation->path) &&
		yyjson_mut_obj_add_str(doc, obj, "staged", operation->staged) &&
		yyjson_mut_obj_add_str(doc, obj, "identity",
			operation->identity) &&
		yyjson_mut_obj_add_str(doc, obj, "old_identity",
			operation->old_identity) &&
		yyjson_mut_obj_add_str(doc, obj, "stamp", operation->stamp) &&
		yyjson_mut_obj_add_str(doc, obj, "old_stamp",
			operation->old_stamp) &&
		yyjson_mut_obj_add_strcpy(doc, obj, "prepare", prepare);
}

static publisher_status read_operation(pl_transaction *transaction,
	yyjson_val *value, publisher_error *error)
{
	auto *kind = yyjson_obj_get(value, "kind");
	auto *phase = yyjson_obj_get(value, "phase");
	const char *prepare = json_text(yyjson_obj_get(value, "prepare"));
	if (!yyjson_is_obj(value) || yyjson_obj_size(value) != 9 ||
		!yyjson_is_uint(kind) || yyjson_get_uint(kind) > UINT32_MAX ||
		!yyjson_is_uint(phase) || yyjson_get_uint(phase) > UINT32_MAX ||
		!px_digest_valid(prepare, 32))
		return bad_journal(error);
	pl_transaction_operation operation = {};
	operation.kind = (uint32_t)yyjson_get_uint(kind);
	operation.phase = (uint32_t)yyjson_get_uint(phase);
	operation.path = json_text(yyjson_obj_get(value, "path"));
	operation.staged = json_text(yyjson_obj_get(value, "staged"));
	operation.identity = json_text(yyjson_obj_get(value, "identity"));
	operation.old_identity = json_text(yyjson_obj_get(value,
		"old_identity"));
	operation.stamp = json_text(yyjson_obj_get(value, "stamp"));
	operation.old_stamp = json_text(yyjson_obj_get(value, "old_stamp"));
	for (size_t i = 0; i < sizeof(operation.prepare_id); ++i) {
		char hex[] = {prepare[i * 2], prepare[i * 2 + 1], 0};
		operation.prepare_id[i] = (uint8_t)strtoul(hex, NULL, 16);
	}
	if (!operation.staged || !operation.identity ||
		!operation.old_identity || !operation.stamp ||
		!operation.old_stamp ||
		!valid_operation(&operation, transaction->committed))
		return bad_journal(error);
	return pl_transaction_add(transaction, &operation, error);
}

static bool valid_action(pl_transaction *transaction, uint64_t action)
{
	switch (action) {
	case FRAME_CHECKPOINT:
		return true;
	case FRAME_COMMIT:
	case FRAME_DISCARD:
		return !transaction->committed;
	case FRAME_COMPLETE:
		return transaction->committed;
	default:
		return false;
	}
}

static void accept_frame(pl_transaction *transaction, frame_action action)
{
	++transaction->next;
	transaction->saved = transaction->count;
	if (action == FRAME_COMMIT) {
		transaction->committed = true;
		transaction->committed_count = transaction->count;
	}
	if (action == FRAME_COMPLETE || action == FRAME_DISCARD)
		transaction->terminal = action;
}

static publisher_status write_frame(pl_transaction *transaction,
	frame_action action, publisher_error *error)
{
	if (!transaction || transaction->terminal || transaction->reopen ||
		!valid_action(transaction, action))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid launcher transaction transition");
	if (action == FRAME_CHECKPOINT &&
		transaction->saved == transaction->count)
		return PUBLISHER_OK;
	if (transaction->next == UINT64_MAX)
		return px_fail(error, PUBLISHER_CAPACITY,
			"Launcher transaction journal is full");
	char name[21];
	frame_name(transaction->next, name);
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	yyjson_mut_val *root = doc ? yyjson_mut_obj(doc) : NULL;
	if (root)
		yyjson_mut_doc_set_root(doc, root);
	yyjson_mut_val *ops = root ? yyjson_mut_obj_add_arr(doc, root,
		"operations") : NULL;
	bool ok = ops && yyjson_mut_obj_add_str(doc, root, "transaction",
		transaction->token) &&
		yyjson_mut_obj_add_uint(doc, root, "sequence",
			transaction->next) &&
		yyjson_mut_obj_add_uint(doc, root, "action", action);
	for (size_t i = transaction->saved; ok && i < transaction->count; ++i)
		ok = write_operation(doc, ops, &transaction->operations[i]);
	publisher_status status = pl_fs_remove(transaction->journal,
		"frame.next", 0, error);
	if (status == PUBLISHER_OK)
		status = write_json(transaction->journal, "frame.next", doc,
			ok, error);
	else
		yyjson_mut_doc_free(doc);
	if (status == PUBLISHER_OK)
		status = pl_fs_move(transaction->journal, "frame.next",
			transaction->journal, name, error);
	if (status == PUBLISHER_OK)
		accept_frame(transaction, action);
	else
		transaction->reopen = true;
	return status;
}

static publisher_status read_frame(pl_transaction *transaction,
	publisher_error *error)
{
	char name[21];
	frame_name(transaction->next, name);
	yyjson_doc *doc = NULL;
	publisher_status status = read_json(transaction->journal, name, &doc,
		error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_val *root = yyjson_doc_get_root(doc);
	const char *token = json_text(yyjson_obj_get(root, "transaction"));
	yyjson_val *sequence = yyjson_obj_get(root, "sequence");
	yyjson_val *action = yyjson_obj_get(root, "action");
	yyjson_val *ops = yyjson_obj_get(root, "operations");
	if (transaction->terminal || !yyjson_is_obj(root) ||
		yyjson_obj_size(root) != 4 || !token ||
		strcmp(token, transaction->token) ||
		!yyjson_is_uint(sequence) ||
		yyjson_get_uint(sequence) != transaction->next ||
		!yyjson_is_uint(action) || !yyjson_is_arr(ops) ||
		!valid_action(transaction, yyjson_get_uint(action))) {
		status = bad_journal(error);
	} else {
		size_t i, max;
		yyjson_val *operation;
		yyjson_arr_foreach(ops, i, max, operation) {
			status = read_operation(transaction, operation, error);
			if (status != PUBLISHER_OK)
				break;
		}
		if (status == PUBLISHER_OK)
			accept_frame(transaction,
				(frame_action)yyjson_get_uint(action));
	}
	yyjson_doc_free(doc);
	return status;
}

static publisher_status write_header(pl_transaction *transaction,
	const char *identity, const publisher_release *release,
	publisher_error *error)
{
	publisher_buffer *bytes = NULL;
	publisher_status status = publisher_release_encode(
		publisher_release_info_get(release), &bytes, error);
	if (status == PUBLISHER_OK)
		status = write_document(transaction->directory, "snapshot",
			publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), error,
			transaction->snapshot_hash);
	publisher_buffer_free(&bytes);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	yyjson_mut_val *root = doc ? yyjson_mut_obj(doc) : NULL;
	if (root)
		yyjson_mut_doc_set_root(doc, root);
	bool ok = root && yyjson_mut_obj_add_str(doc, root, "schema",
		"publisher.launcher-transaction/1") &&
		yyjson_mut_obj_add_str(doc, root, "installation", identity) &&
		yyjson_mut_obj_add_str(doc, root, "transaction",
			transaction->token) &&
		yyjson_mut_obj_add_bool(doc, root, "repair",
			transaction->repair) &&
		yyjson_mut_obj_add_str(doc, root, "snapshot",
			transaction->snapshot_hash);
	return write_json(transaction->directory, "header", doc, ok, error);
}

static publisher_status read_header(pl_transaction *transaction,
	const char *identity, const char *known_snapshot,
	publisher_error *error)
{
	yyjson_doc *doc = NULL;
	publisher_status status = read_json(transaction->directory, "header",
		&doc, error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_val *root = yyjson_doc_get_root(doc);
	const char *schema = json_text(yyjson_obj_get(root, "schema"));
	const char *install = json_text(yyjson_obj_get(root, "installation"));
	const char *token = json_text(yyjson_obj_get(root, "transaction"));
	const char *hash = json_text(yyjson_obj_get(root, "snapshot"));
	yyjson_val *repair = yyjson_obj_get(root, "repair");
	if (!yyjson_is_obj(root) || yyjson_obj_size(root) != 5 || !schema ||
		strcmp(schema, "publisher.launcher-transaction/1") ||
		!install || !token || !px_digest_valid(hash, 64) ||
		!yyjson_is_bool(repair))
		status = bad_journal(error);
	else if (strcmp(install, identity) || strcmp(token, transaction->token))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Transaction belongs to another installation");
	char *bytes = NULL;
	size_t size = 0;
	if (status == PUBLISHER_OK)
		status = read_document(transaction->directory, "snapshot",
			&bytes, &size, error, transaction->snapshot_hash);
	if (status == PUBLISHER_OK &&
	    (strcmp(hash, transaction->snapshot_hash) ||
	     (known_snapshot && strcmp(known_snapshot, hash))))
		status = bad_journal(error);
	if (status == PUBLISHER_OK && !known_snapshot)
		status = publisher_release_decode(bytes, size,
			&transaction->release, error);
	if (status == PUBLISHER_OK)
		transaction->repair = yyjson_get_bool(repair);
	free(bytes);
	yyjson_doc_free(doc);
	return status;
}

static publisher_status ensure_guard(pl_transaction *transaction,
	publisher_error *error)
{
	int root_kind = 0, base_kind = 0;
	publisher_status status = pl_fs_stat(transaction->root, inventory,
		&root_kind, NULL, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(transaction->base, inventory, &base_kind,
			NULL, error);
	if (status != PUBLISHER_OK)
		return status;
	if (base_kind == 1 && !root_kind)
		return PUBLISHER_OK;
	if (!base_kind && root_kind == 1 && !transaction->next)
		return pl_fs_move(transaction->root, inventory,
			transaction->base, inventory, error);
	return bad_journal(error);
}

static publisher_status retire_transaction(pl_transaction *transaction,
	publisher_error *error)
{
	pl_fs *source = transaction->terminal == FRAME_COMPLETE ?
		transaction->target : transaction->base;
	int kind = 0, root_kind = 0;
	publisher_status status = pl_fs_stat(source, inventory, &kind, NULL,
		error);
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(transaction->root, inventory, &root_kind,
			NULL, error);
	if (status == PUBLISHER_OK && kind == 1 && !root_kind)
		status = pl_fs_move(source, inventory, transaction->root,
			inventory, error);
	else if (status == PUBLISHER_OK && (kind || root_kind != 1))
		status = bad_journal(error);
	if (status == PUBLISHER_OK) {
		close_layout(transaction);
		status = pl_fs_move(transaction->root, active,
			transaction->root, retired, error);
	}
	if (status == PUBLISHER_OK)
		status = cleanup_layout(transaction->root, retired, true,
			error);
	return status;
}

static publisher_status open_transaction(pl_fs *fs, const char *identity,
	pl_transaction **out, const char *known_snapshot,
	publisher_error *error)
{
	if (!fs || !identity || !*identity || !out || *out)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid launcher transaction open");
	publisher_status status = cleanup_layout(fs, starting, false, error);
	if (status == PUBLISHER_OK)
		status = cleanup_layout(fs, retired, true, error);
	int kind = 0;
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(fs, active, &kind, NULL, error);
	if (status != PUBLISHER_OK || !kind)
		return status;
	if (kind != 2)
		return bad_journal(error);
	auto *transaction = (pl_transaction *)calloc(1, sizeof(pl_transaction));
	if (!transaction)
		return px_fail(error, PUBLISHER_MEMORY,
			"Launcher transaction allocation failed");
	transaction->root = fs;
	status = open_layout(transaction, active, error);
	if (status == PUBLISHER_OK)
		status = read_header(transaction, identity, known_snapshot,
			error);
	frame_visit visitor = {transaction->journal, error, PUBLISHER_OK,
		0, 0, false};
	if (status == PUBLISHER_OK)
		status = pl_fs_list(transaction->journal, "", visit_frame,
			&visitor, error);
	if (status == PUBLISHER_OK)
		status = visitor.status;
	if (status == PUBLISHER_OK && visitor.count &&
		visitor.largest != visitor.count - 1)
		status = bad_journal(error);
	while (status == PUBLISHER_OK && transaction->next < visitor.count)
		status = read_frame(transaction, error);
	if (status == PUBLISHER_OK)
		status = transaction->terminal ?
			retire_transaction(transaction, error) :
			ensure_guard(transaction, error);
	if (status == PUBLISHER_OK && !transaction->terminal)
		*out = transaction;
	else
		pl_transaction_close(&transaction);
	return status;
}

publisher_status pl_transaction_open(pl_fs *fs, const char *identity,
	pl_transaction **out, publisher_error *error)
{
	return open_transaction(fs, identity, out, NULL, error);
}

publisher_status pl_transaction_begin(pl_fs *fs, const char *identity,
	const publisher_release *release, pl_transaction **out,
	publisher_error *error, bool repair, bool retain_snapshot)
{
	if (!fs || !identity || !*identity || !release || !out || *out)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid launcher transaction begin");
	publisher_status status = pl_transaction_open(fs, identity, out, error);
	if (status != PUBLISHER_OK)
		return status;
	if (*out) {
		pl_transaction_close(out);
		return px_fail(error, PUBLISHER_BUSY,
			"A launcher transaction is already pending");
	}
	int kind = 0;
	status = pl_fs_stat(fs, inventory, &kind, NULL, error);
	if (status == PUBLISHER_OK && kind != 1)
		status = bad_journal(error);
	const char *dirs[] = {"transaction.next/base",
		"transaction.next/target", "transaction.next/journal"};
	for (auto *path : dirs) {
		if (status != PUBLISHER_OK)
			break;
		status = pl_fs_mkdirs(fs, path, error);
	}
	pl_transaction temporary = {};
	temporary.root = fs;
	temporary.repair = repair;
	if (status == PUBLISHER_OK)
		status = open_layout(&temporary, starting, error);
	if (status == PUBLISHER_OK)
		status = write_header(&temporary, identity, release, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_flush(temporary.directory, error);
	close_layout(&temporary);
	if (status == PUBLISHER_OK)
		status = pl_fs_move(fs, starting, fs, active, error);
	if (status == PUBLISHER_OK)
		status = open_transaction(fs, identity, out, retain_snapshot ?
			NULL : temporary.snapshot_hash, error);
	return status;
}

const publisher_release *pl_transaction_release(
	const pl_transaction *transaction)
{
	return transaction ? transaction->release : NULL;
}

const char *pl_transaction_snapshot_digest(const pl_transaction *transaction)
{
	return transaction->snapshot_hash;
}

const char *pl_transaction_token(const pl_transaction *transaction)
{
	return transaction->token;
}

publisher_release *pl_transaction_take_release(pl_transaction *transaction)
{
	publisher_release *release = transaction->release;
	transaction->release = NULL;
	return release;
}

publisher_status pl_transaction_verify_release(
	const pl_transaction *transaction, const publisher_release *release,
	publisher_error *error)
{
	if (!transaction || !release)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing pinned launcher release");
	publisher_buffer *bytes = NULL;
	publisher_status status = publisher_release_encode(
		publisher_release_info_get(release), &bytes, error);
	char hash[65];
	if (status == PUBLISHER_OK)
		status = px_hash(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), hash, error);
	publisher_buffer_free(&bytes);
	if (status == PUBLISHER_OK && strcmp(transaction->snapshot_hash, hash))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Pending inventory differs from the pinned release");
	return status;
}

pl_fs *pl_transaction_base(const pl_transaction *transaction)
{
	return transaction ? transaction->base : NULL;
}

pl_fs *pl_transaction_target(const pl_transaction *transaction)
{
	return transaction ? transaction->target : NULL;
}

bool pl_transaction_committed(const pl_transaction *transaction)
{
	return transaction && transaction->committed;
}

bool pl_transaction_repair(const pl_transaction *transaction)
{
	return transaction && transaction->repair;
}

size_t pl_transaction_operation_count(const pl_transaction *transaction)
{
	return transaction ? transaction->count : 0;
}

size_t pl_transaction_precommit_count(const pl_transaction *transaction)
{
	return transaction->committed ? transaction->committed_count :
		transaction->count;
}

const pl_transaction_operation *pl_transaction_operation_at(
	const pl_transaction *transaction, size_t index)
{
	return transaction && index < transaction->count ?
		&transaction->operations[index] : NULL;
}

publisher_status pl_transaction_checkpoint(pl_transaction *transaction,
	publisher_error *error)
{
	return write_frame(transaction, FRAME_CHECKPOINT, error);
}

publisher_status pl_transaction_commit(pl_transaction *transaction,
	publisher_error *error)
{
	int kind = 0;
	publisher_status status = pl_fs_stat(pl_transaction_target(transaction),
		inventory, &kind, NULL, error);
	if (status == PUBLISHER_OK && kind != 1)
		status = bad_journal(error);
	return status == PUBLISHER_OK ?
		write_frame(transaction, FRAME_COMMIT, error) : status;
}

static publisher_status finish_transaction(pl_transaction **transaction,
	frame_action action, publisher_error *error)
{
	if (!transaction || !*transaction)
		return px_fail(error, PUBLISHER_INVALID,
			"No launcher transaction to finish");
	auto *owned = *transaction;
	pl_fs *source = action == FRAME_COMPLETE ? owned->target : owned->base;
	int kind = 0;
	publisher_status status = pl_fs_stat(source, inventory, &kind, NULL,
		error);
	if (status == PUBLISHER_OK && kind != 1)
		status = bad_journal(error);
	if (status == PUBLISHER_OK)
		status = write_frame(owned, action, error);
	if (status == PUBLISHER_OK) {
		status = retire_transaction(owned, error);
		pl_transaction_close(transaction);
	}
	return status;
}

publisher_status pl_transaction_complete(pl_transaction **transaction,
	publisher_error *error)
{
	return finish_transaction(transaction, FRAME_COMPLETE, error);
}

publisher_status pl_transaction_discard(pl_transaction **transaction,
	publisher_error *error)
{
	return finish_transaction(transaction, FRAME_DISCARD, error);
}
