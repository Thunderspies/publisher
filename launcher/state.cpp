#include "state.h"
#include "pool.h"
#include "../src/internal.h"
#include "../src/util.h"
#include <mbedtls/sha256.h>
#include <stdlib.h>
#include <string.h>

static const char *state_text(yyjson_val *value)
{
	const char *text = yyjson_get_str(value);
	return text && strlen(text) == yyjson_get_len(value) ? text : NULL;
}

static int state_fields(yyjson_val *value, const char *const *names,
	size_t count)
{
	if (!yyjson_is_obj(value) || yyjson_obj_size(value) != count)
		return 0;
	unsigned seen = 0;
	size_t i, length;
	yyjson_val *key, *item;
	yyjson_obj_foreach(value, i, length, key, item) {
		const char *name = state_text(key);
		size_t n = 0;
		while (name && n < count && strcmp(name, names[n]))
			++n;
		if (!name || n == count || (seen & (1u << n)))
			return 0;
		seen |= 1u << n;
	}
	return 1;
}

static publisher_status invalid_state(publisher_error *error)
{
	return px_fail(error, PUBLISHER_INTEGRITY,
		"Invalid saved launcher inventory");
}

int pl_binding_compare(const void *left, const void *right)
{
	return strcmp(((const pl_destination_binding *)left)->name,
		((const pl_destination_binding *)right)->name);
}

const char *pl_destination_path(const pl_inventory *inventory,
	const char *name)
{
	if (!inventory->binding_count)
		return name;
	pl_destination_binding key = {(char *)name, NULL};
	auto *binding = (const pl_destination_binding *)bsearch(&key,
		inventory->bindings, inventory->binding_count, sizeof(key),
		pl_binding_compare);
	return binding ? binding->path : name;
}

void pl_inventory_free(pl_inventory *inventory)
{
	if (!inventory)
		return;
	publisher_release_free(&inventory->release);
	for (size_t i = 0; i < inventory->count; ++i) {
		auto *record = &inventory->records[i];
		if (!record->borrowed_version)
			publisher_version_free(&record->version);
		free(record->archive);
	}
	free(inventory->records);
	for (size_t i = 0; i < inventory->owned.count; ++i)
		free(inventory->owned.items[i]);
	free(inventory->owned.items);
	for (size_t i = 0; i < inventory->directories.count; ++i)
		free(inventory->directories.items[i]);
	free(inventory->directories.items);
	for (size_t i = 0; i < inventory->attempt_count; ++i)
		free(inventory->attempts[i].path);
	free(inventory->attempts);
	for (size_t i = 0; i < inventory->verified_count; ++i)
		free(inventory->verified[i].path);
	free(inventory->verified);
	for (size_t i = 0; i < inventory->binding_count; ++i) {
		free(inventory->bindings[i].name);
		free(inventory->bindings[i].path);
	}
	free(inventory->bindings);
	memset(inventory, 0, sizeof(*inventory));
}

publisher_status pl_read_private(pl_fs *fs, const char *name, size_t limit,
	char **out, size_t *length, char *generation, publisher_error *error)
{
	*out = NULL;
	*length = 0;
	int kind = 0;
	uint64_t size = 0;
	publisher_status status = pl_fs_stat(fs, name, &kind, &size, error);
	if (status != PUBLISHER_OK || !kind)
		return status;
	if (kind != 1)
		return invalid_state(error);
	if (size > limit || size > SIZE_MAX - YYJSON_PADDING_SIZE)
		return px_fail(error, PUBLISHER_CAPACITY,
			"Saved launcher inventory exceeds addressable memory");
	char *bytes = (char *)malloc((size_t)size + YYJSON_PADDING_SIZE);
	if (!bytes)
		return px_fail(error, PUBLISHER_MEMORY,
			"Inventory allocation failed");
	FILE *file = NULL;
	status = pl_fs_read(fs, name, &file, error);
	if (status == PUBLISHER_OK) {
		size_t got = fread(bytes, 1, (size_t)size, file);
		int extra = fgetc(file);
		if (ferror(file))
			status = px_fail(error, PUBLISHER_IO,
				"Cannot read saved launcher inventory");
		else if (got != size || extra != EOF)
			status = invalid_state(error);
		if (status == PUBLISHER_OK && generation)
			status = px_observe_file(file, generation, NULL, error);
		if (fclose(file) && status == PUBLISHER_OK)
			status = px_fail(error, PUBLISHER_IO,
				"Cannot close saved launcher inventory");
	}
	if (status != PUBLISHER_OK) {
		free(bytes);
		return status;
	}
	memset(bytes + size, 0, YYJSON_PADDING_SIZE);
	*out = bytes;
	*length = (size_t)size;
	return PUBLISHER_OK;
}

static publisher_status state_json_bytes(yyjson_val *value, char **out,
	size_t *length, publisher_error *error)
{
	*out = NULL;
	*length = 0;
	char *bytes = yyjson_val_write(value, 0, length);
	if (!bytes)
		return px_fail(error, PUBLISHER_MEMORY,
			"Inventory JSON allocation failed");
	if (*length > SIZE_MAX - 2) {
		free(bytes);
		return px_fail(error, PUBLISHER_CAPACITY,
			"Inventory JSON exceeds addressable memory");
	}
	char *resized = (char *)realloc(bytes, *length + 2);
	if (!resized) {
		free(bytes);
		return px_fail(error, PUBLISHER_MEMORY,
			"Inventory JSON allocation failed");
	}
	resized[(*length)++] = '\n';
	resized[*length] = 0;
	*out = resized;
	return PUBLISHER_OK;
}

static publisher_status decode_strings(yyjson_val *array, pl_strings *out,
	publisher_error *error)
{
	if (!yyjson_is_arr(array))
		return invalid_state(error);
	size_t count = yyjson_arr_size(array);
	if (count > SIZE_MAX / sizeof(*out->items))
		return invalid_state(error);
	if (count) {
		out->items = (char **)calloc(count, sizeof(*out->items));
		if (!out->items)
			return px_fail(error, PUBLISHER_MEMORY,
				"Inventory path allocation failed");
	}
	out->count = count;
	size_t i, length;
	yyjson_val *value;
	yyjson_arr_foreach(array, i, length, value) {
		const char *text = state_text(value);
		if (!pl_relative(text))
			return invalid_state(error);
		out->items[i] = px_strdup(text);
		if (!out->items[i])
			return px_fail(error, PUBLISHER_MEMORY,
				"Inventory path allocation failed");
	}
	return PUBLISHER_OK;
}

static publisher_status decode_bindings(yyjson_val *object, pl_inventory *out,
	publisher_error *error)
{
	size_t count = yyjson_obj_size(object);
	if (!count || count > SIZE_MAX / sizeof(*out->bindings))
		return invalid_state(error);
	out->bindings = (pl_destination_binding *)calloc(count,
		sizeof(*out->bindings));
	if (!out->bindings)
		return px_fail(error, PUBLISHER_MEMORY,
			"Destination binding allocation failed");
	size_t i, length;
	yyjson_val *key, *value;
	yyjson_obj_foreach(object, i, length, key, value) {
		const char *name = state_text(key), *path = state_text(value);
		if (!px_canonical_name(name) || !pl_relative(path))
			return invalid_state(error);
		auto &binding = out->bindings[out->binding_count++];
		binding.name = px_strdup(name);
		binding.path = px_strdup(path);
		if (!binding.name || !binding.path)
			return px_fail(error, PUBLISHER_MEMORY,
				"Destination binding allocation failed");
	}
	return PUBLISHER_OK;
}

struct record_batch {
	yyjson_arr_iter iter;
	pl_record *records;
	size_t count;
};

static publisher_status decode_batch(void *opaque, publisher_progress_fn,
	void *, publisher_error *error)
{
	auto *batch = (record_batch *)opaque;
	static const char *const fields[] = {"version", "archive", "metadata"};
	for (size_t i = 0; i < batch->count; ++i) {
		auto *value = yyjson_arr_iter_next(&batch->iter);
		if (!state_fields(value, fields, 3))
			return invalid_state(error);
		const char *version = state_text(yyjson_obj_get(value,
			"version"));
		yyjson_val *archive = yyjson_obj_get(value, "archive");
		const char *path = state_text(archive);
		if (!px_digest_valid(version, 128) ||
			(!yyjson_is_null(archive) && !px_archive_name(path)))
			return invalid_state(error);
		yyjson_val *metadata = yyjson_obj_get(value, "metadata");
		pl_record *record = &batch->records[i];
		publisher_status status = px_version_decode_node(metadata,
			version, &record->version, error);
		if (status != PUBLISHER_OK)
			return status;
		if (path) {
			record->archive = px_strdup(path);
			if (!record->archive)
				return px_fail(error, PUBLISHER_MEMORY,
					"Inventory archive allocation failed");
		}
	}
	return PUBLISHER_OK;
}

static publisher_status decode_records(yyjson_val *array, pl_inventory *out,
	publisher_error *error)
{
	if (!yyjson_is_arr(array))
		return invalid_state(error);
	size_t count = yyjson_arr_size(array);
	if (count > SIZE_MAX / sizeof(*out->records))
		return invalid_state(error);
	if (count) {
		out->records = (pl_record *)calloc(count,
			sizeof(*out->records));
		if (!out->records)
			return px_fail(error, PUBLISHER_MEMORY,
				"Inventory metadata allocation failed");
	}
	out->count = count;
	record_batch all{yyjson_arr_iter_with(array), out->records, count};
	size_t workers = count / 1024;
	if (workers > PL_DEFAULT_JOBS)
		workers = PL_DEFAULT_JOBS;
	pl_pool *pool = NULL;
	if (workers < 2 || pl_pool_open(workers, &pool, NULL) != PUBLISHER_OK)
		return decode_batch(&all, NULL, NULL, error);

	/* The document stays read-only. Each worker has its own iterator
	 * and writes a disjoint range in the original record order. */
	record_batch batches[PL_DEFAULT_JOBS];
	for (size_t i = 0; i < workers; ++i) {
		size_t n = all.count / (workers - i);
		batches[i] = {all.iter, all.records, n};
		pl_pool_submit(pool, i, decode_batch, &batches[i]);
		if (i + 1 < workers) {
			for (size_t j = 0; j < n; ++j)
				yyjson_arr_iter_next(&all.iter);
			all.records += n;
			all.count -= n;
		}
	}
	size_t first = workers;
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; i < workers; ++i) {
		pl_job_result result = {};
		auto wait = pl_pool_wait(pool, NULL, NULL, &result, error);
		if (wait != PUBLISHER_OK) {
			status = wait;
			break;
		}
		if (result.status != PUBLISHER_OK && result.worker < first) {
			first = result.worker;
			status = result.status;
			if (error)
				*error = result.error;
		}
	}
	pl_pool_close(&pool);
	return status;
}

static int record_order(const char *version, const char *archive,
	const pl_record *record)
{
	const publisher_file_info *info =
		publisher_version_info(record->version);
	int compared = strcmp(version, info->version);
	if (compared)
		return compared;
	return strcmp(archive ? archive : "", record->archive ?
		record->archive : "");
}

static publisher_status decode_attempts(yyjson_val *array, pl_inventory *out,
	publisher_error *error)
{
	if (!yyjson_is_arr(array))
		return invalid_state(error);
	size_t count = yyjson_arr_size(array);
	if (count > SIZE_MAX / sizeof(*out->attempts))
		return invalid_state(error);
	if (count) {
		out->attempts = (pl_attempt *)calloc(count,
			sizeof(*out->attempts));
		if (!out->attempts)
			return px_fail(error, PUBLISHER_MEMORY,
				"Inventory attempt allocation failed");
	}
	out->attempt_count = count;
	static const char *const fields[] = {"path", "identity"};
	size_t i, length;
	yyjson_val *value;
	yyjson_arr_foreach(array, i, length, value) {
		const char *path = state_text(yyjson_obj_get(value, "path"));
		const char *identity = state_text(yyjson_obj_get(value,
			"identity"));
		if (!state_fields(value, fields, 2) ||
			!pl_relative(path) ||
			!identity || !*identity || strlen(identity) > 127)
			return invalid_state(error);
		out->attempts[i].path = px_strdup(path);
		if (!out->attempts[i].path)
			return px_fail(error, PUBLISHER_MEMORY,
				"Inventory attempt allocation failed");
		memcpy(out->attempts[i].identity, identity,
			strlen(identity) + 1);
	}
	return PUBLISHER_OK;
}

static publisher_status decode_verified(yyjson_val *array, pl_inventory *out,
	publisher_error *error)
{
	if (!yyjson_is_arr(array))
		return invalid_state(error);
	size_t count = yyjson_arr_size(array);
	if (count > SIZE_MAX / sizeof(*out->verified))
		return invalid_state(error);
	if (count) {
		out->verified = (pl_verified_destination *)calloc(count,
			sizeof(*out->verified));
		if (!out->verified)
			return px_fail(error, PUBLISHER_MEMORY,
				"Inventory verification allocation failed");
	}
	out->verified_count = count;
	static const char *const fields[] = {
		"path", "identity", "size", "links", "times", "writable"};
	size_t i, length;
	yyjson_val *value;
	yyjson_arr_foreach(array, i, length, value) {
		pl_verified_destination *verified = &out->verified[i];
		const char *path = state_text(yyjson_obj_get(value, "path"));
		const char *identity = state_text(yyjson_obj_get(value,
			"identity"));
		yyjson_val *size = yyjson_obj_get(value, "size");
		yyjson_val *links = yyjson_obj_get(value, "links");
		yyjson_val *times = yyjson_obj_get(value, "times");
		yyjson_val *writable = yyjson_obj_get(value, "writable");
		if (!state_fields(value, fields, 6) ||
			!pl_relative(path) || !identity || !*identity ||
			strlen(identity) >= sizeof(verified->file.identity) ||
			!yyjson_is_uint(size) || !yyjson_is_uint(links) ||
			!yyjson_is_bool(writable) || !yyjson_is_arr(times) ||
			yyjson_arr_size(times) != 4)
			return invalid_state(error);
		for (size_t n = 0; n < 4; ++n) {
			yyjson_val *time = yyjson_arr_get(times, n);
			if (!yyjson_is_uint(time))
				return invalid_state(error);
			verified->file.times[n] = yyjson_get_uint(time);
		}
		verified->path = px_strdup(path);
		if (!verified->path)
			return px_fail(error, PUBLISHER_MEMORY,
				"Inventory verification allocation failed");
		strcpy(verified->file.identity, identity);
		verified->file.size = yyjson_get_uint(size);
		verified->file.links = yyjson_get_uint(links);
		verified->file.writable = yyjson_get_bool(writable);
	}
	return PUBLISHER_OK;
}

static int compare_records(const void *a, const void *b)
{
	const pl_record *first = *(const pl_record *const *)a;
	const pl_record *second = *(const pl_record *const *)b;
	return record_order(publisher_version_info(first->version)->version,
		first->archive, second);
}

static int strings_contain(char *const *strings, size_t count,
	const char *text)
{
	return count && bsearch(&text, strings, count, sizeof(*strings),
		px_string_compare) != NULL;
}

static publisher_status sorted_strings(const pl_strings *strings,
	char ***out, publisher_error *error)
{
	*out = NULL;
	if (!strings->count)
		return PUBLISHER_OK;
	if (!strings->items || strings->count > SIZE_MAX / sizeof(**out))
		return invalid_state(error);
	char **sorted = (char **)malloc(strings->count * sizeof(*sorted));
	if (!sorted)
		return px_fail(error, PUBLISHER_MEMORY,
			"Inventory path allocation failed");
	for (size_t i = 0; i < strings->count; ++i) {
	if (!pl_relative(strings->items[i])) {
			free(sorted);
			return invalid_state(error);
		}
		sorted[i] = strings->items[i];
	}
	qsort(sorted, strings->count, sizeof(*sorted), px_string_compare);
	for (size_t i = 1; i < strings->count; ++i) {
		if (!strcmp(sorted[i - 1], sorted[i])) {
			free(sorted);
			return invalid_state(error);
		}
	}
	*out = sorted;
	return PUBLISHER_OK;
}

static publisher_status check_complete(const pl_inventory *inventory,
	const pl_record *const *records, char *const *owned,
	publisher_error *error)
{
	const publisher_release_info *release =
		publisher_release_info_get(inventory->release);
	if (!release)
		return inventory->count || inventory->owned.count ||
			inventory->binding_count ?
			invalid_state(error) : PUBLISHER_OK;
	if (inventory->count != release->entry_count)
		return invalid_state(error);
	size_t physical = release->archive_count;
	size_t linked = 0;
	for (size_t i = 0; i < release->archive_count; ++i) {
		const char *name = release->archives[i];
		const char *path = pl_destination_path(inventory, name);
		linked += path != name;
		if (!strings_contain(owned, inventory->owned.count,
				path))
			return invalid_state(error);
	}
	for (size_t i = 0; i < release->entry_count; ++i) {
		const publisher_release_entry *entry = &release->entries[i];
		size_t low = 0, high = inventory->count;
		while (low < high) {
			size_t middle = low + (high - low) / 2;
			if (record_order(entry->version, entry->archive,
					records[middle]) > 0)
				low = middle + 1;
			else
				high = middle;
		}
		if (low == inventory->count || record_order(entry->version,
				entry->archive, records[low]))
			return invalid_state(error);
		if (!entry->archive) {
			if (physical == SIZE_MAX)
				return invalid_state(error);
			++physical;
			const publisher_file_info *info =
				publisher_version_info(records[low]->version);
			const char *path = pl_destination_path(inventory,
				info->name);
			linked += path != info->name;
			if (!strings_contain(owned, inventory->owned.count,
					path))
				return invalid_state(error);
		}
	}
	return physical == inventory->owned.count &&
		linked == inventory->binding_count ? PUBLISHER_OK :
		invalid_state(error);
}

static publisher_status check_attempts(const pl_inventory *inventory,
	publisher_error *error)
{
	if (!inventory->attempt_count)
		return PUBLISHER_OK;
	if (!inventory->incomplete || !inventory->attempts ||
		inventory->attempt_count > SIZE_MAX / sizeof(char *))
		return invalid_state(error);
	pl_strings paths = {};
	paths.count = inventory->attempt_count;
	paths.items = (char **)malloc(paths.count * sizeof(*paths.items));
	if (!paths.items)
		return px_fail(error, PUBLISHER_MEMORY,
			"Inventory attempt allocation failed");
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; i < paths.count; ++i) {
		const pl_attempt *attempt = &inventory->attempts[i];
		if (!attempt->identity[0] || !memchr(attempt->identity, 0,
				sizeof(attempt->identity))) {
			status = invalid_state(error);
			break;
		}
		paths.items[i] = attempt->path;
	}
	char **sorted = NULL;
	if (status == PUBLISHER_OK)
		status = sorted_strings(&paths, &sorted, error);
	free(sorted);
	free(paths.items);
	return status;
}

static publisher_status check_verified(const pl_inventory *inventory,
	char *const *owned, publisher_error *error)
{
	if (!inventory->verified_count)
		return PUBLISHER_OK;
	if (inventory->incomplete || !inventory->verified ||
		inventory->verified_count > inventory->owned.count)
		return invalid_state(error);
	for (size_t i = 0; i < inventory->verified_count; ++i) {
		const auto *verified = &inventory->verified[i];
		const auto *file = &verified->file;
		if (!pl_relative(verified->path) ||
			!strings_contain(owned, inventory->owned.count,
				verified->path) ||
			(i && strcmp(inventory->verified[i - 1].path,
				verified->path) >= 0) ||
			!file->identity[0] || !memchr(file->identity, 0,
				sizeof(file->identity)) || !file->links ||
			(!file->times[2] && !file->times[3]))
			return invalid_state(error);
	}
	return PUBLISHER_OK;
}

static publisher_status check_checkpoint_ownership(
	const pl_inventory *inventory, char *const *owned,
	const pl_checkpoint_validation *validation, publisher_error *error)
{
	const auto *release = publisher_release_info_get(inventory->release);
	if (!release)
		return invalid_state(error);
	size_t linked = 0;
	auto owns = [&](const char *name) {
		const char *path = pl_destination_path(inventory, name);
		linked += path != name;
		return strings_contain(owned, inventory->owned.count, path);
	};
	for (size_t i = 0; i < release->archive_count; ++i)
		if (!owns(release->archives[i]))
			return invalid_state(error);
	for (size_t i = 0; i < validation->count; ++i)
		if (!owns(validation->loose[i]))
			return invalid_state(error);
	return release->archive_count + validation->count ==
		inventory->owned.count && linked == inventory->binding_count ?
		PUBLISHER_OK : invalid_state(error);
}

static publisher_status check_inventory(const pl_inventory *inventory,
	publisher_error *error, pl_checkpoint_validation *validation = NULL)
{
	for (size_t i = 0; i < inventory->binding_count; ++i) {
		const auto &binding = inventory->bindings[i];
		if (!px_canonical_name(binding.name) || !pl_relative(binding.path) ||
		    !strcmp(binding.name, binding.path) ||
		    (i && pl_binding_compare(&binding - 1, &binding) >= 0))
			return invalid_state(error);
	}
	if (inventory->incomplete != 0 && inventory->incomplete != 1)
		return invalid_state(error);
	bool fixed = validation && validation->ready;
	const pl_record **records = NULL;
	publisher_status status = PUBLISHER_OK;
	if (!fixed) {
		if ((inventory->count && !inventory->records) ||
			inventory->count > SIZE_MAX / sizeof(pl_record *))
			return invalid_state(error);
		if (inventory->count)
			records = (const pl_record **)malloc(inventory->count *
				sizeof(*records));
		if (inventory->count && !records)
			return px_fail(error, PUBLISHER_MEMORY,
				"Inventory metadata allocation failed");
		for (size_t i = 0; i < inventory->count; ++i) {
			const auto *record = &inventory->records[i];
			const publisher_file_info *info =
				publisher_version_info(record->version);
			bool invalid_archive = record->archive &&
				!px_archive_name(record->archive);
			if (!info || !px_digest_valid(info->version, 128) ||
				!px_digest_valid(info->logical_sha256, 64) ||
				invalid_archive) {
				status = invalid_state(error);
				break;
			}
			records[i] = record;
		}
		if (status == PUBLISHER_OK && inventory->count) {
			qsort(records, inventory->count, sizeof(*records),
				compare_records);
			for (size_t i = 1; i < inventory->count; ++i) {
				if (compare_records(&records[i - 1],
						&records[i]))
					continue;
				status = invalid_state(error);
				break;
			}
		}
	}
	char **owned = NULL, **directories = NULL;
	if (status == PUBLISHER_OK)
		status = sorted_strings(&inventory->owned, &owned, error);
	if (status == PUBLISHER_OK)
		status = sorted_strings(&inventory->directories, &directories,
			error);
	if (status == PUBLISHER_OK)
		status = check_attempts(inventory, error);
	if (status == PUBLISHER_OK)
		status = check_verified(inventory, owned, error);
	if (status == PUBLISHER_OK && !inventory->incomplete)
		status = fixed ?
			check_checkpoint_ownership(inventory, owned, validation,
				error) :
			check_complete(inventory, records, owned, error);
	for (size_t i = 0; status == PUBLISHER_OK && !inventory->incomplete &&
			i < inventory->directories.count; ++i)
		if (strings_contain(owned, inventory->owned.count,
				directories[i]))
			status = invalid_state(error);
	if (status == PUBLISHER_OK && validation && !fixed &&
	    !inventory->incomplete && inventory->release) {
		const auto *release =
			publisher_release_info_get(inventory->release);
		size_t loose = inventory->owned.count - release->archive_count;
		if (loose)
			validation->loose = (const char **)calloc(loose,
				sizeof(*validation->loose));
		if (loose && !validation->loose) {
			status = px_fail(error, PUBLISHER_MEMORY,
				"Checkpoint destination allocation failed");
		} else {
			for (size_t i = 0; i < inventory->count; ++i) {
				const auto *record = records[i];
				if (record->archive)
					continue;
				const auto *info =
					publisher_version_info(record->version);
				validation->loose[validation->count++] =
					info->name;
			}
			validation->ready = true;
		}
	}
	free(records);
	free(owned);
	free(directories);
	return status;
}

static const char *record_version(const pl_record *record)
{
	return publisher_version_info(record->version)->version;
}

static pl_record *find_version(pl_record **index, size_t count,
	const char *version)
{
	auto **found = count ? (pl_record **)bsearch(version, index, count,
		sizeof(*index), [](const void *key, const void *row) {
			return strcmp((const char *)key,
				record_version(*(pl_record *const *)row));
		}) : NULL;
	return found ? *found : NULL;
}

static publisher_status restore_checkpoint_records(pl_inventory *out,
	const pl_inventory *base, const publisher_release_info *release,
	publisher_error *error)
{
	if (out->count > release->entry_count)
		return invalid_state(error);
	const size_t limit = SIZE_MAX / sizeof(pl_record *);
	if (base->count > limit || out->count > limit - base->count ||
	    release->entry_count > SIZE_MAX / sizeof(pl_record))
		return px_fail(error, PUBLISHER_CAPACITY,
			"Launcher checkpoint has too many records");
	size_t total = base->count + out->count;
	auto **index = (pl_record **)calloc(total ? total : 1,
		sizeof(pl_record *));
	auto *records = (pl_record *)calloc(release->entry_count ?
		release->entry_count : 1, sizeof(pl_record));
	if (!index || !records) {
		free(index);
		free(records);
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot restore launcher checkpoint records");
	}
	auto **added = index + base->count;
	for (size_t i = 0; i < base->count; ++i)
		index[i] = base->records + i;
	for (size_t i = 0; i < out->count; ++i)
		added[i] = out->records + i;
	qsort(index, base->count, sizeof(*index), compare_records);
	qsort(added, out->count, sizeof(*added), compare_records);

	size_t used = 0;
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; i < release->entry_count; ++i) {
		const auto &entry = release->entries[i];
		auto *record = find_version(added, out->count, entry.version);
		if (record && record_order(entry.version, entry.archive, record)) {
			status = invalid_state(error);
			break;
		}
		auto *previous = record ? record :
			find_version(index, base->count, entry.version);
		if (!previous) {
			status = invalid_state(error);
			break;
		}
		auto &target = records[i];
		if (entry.archive && !(target.archive = px_strdup(entry.archive))) {
			status = px_fail(error, PUBLISHER_MEMORY,
				"Cannot restore launcher checkpoint placement");
			break;
		}
		target.version = previous->version;
		target.borrowed_version = !record;
		if (record)
			record->borrowed_version = true;
		used += record != NULL;
	}
	if (status == PUBLISHER_OK && used != out->count)
		status = invalid_state(error);
	pl_inventory discard = {};
	discard.records = records;
	discard.count = release->entry_count;
	if (status == PUBLISHER_OK) {
		discard.records = out->records;
		discard.count = out->count;
		out->records = records;
		out->count = release->entry_count;
	}
	pl_inventory_free(&discard);
	free(index);
	return status;
}

static publisher_status decode_state(char *bytes, size_t size,
	const char *identity, pl_inventory *out, publisher_error *error,
	const char *token, publisher_release **pinned,
	const pl_inventory *base)
{
	yyjson_read_err detail = {};
	yyjson_doc *doc = yyjson_read_opts(bytes, size, YYJSON_READ_INSITU,
		NULL, &detail);
	if (!doc)
		return px_fail(error,
			detail.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION ?
				PUBLISHER_MEMORY : PUBLISHER_INTEGRITY,
			"Cannot decode saved launcher inventory");
	yyjson_val *root = yyjson_doc_get_root(doc);
	static const char *const fields[] = {"schema", "identity", "incomplete",
		"release", "records", "owned", "directories", "attempts",
		"verified", "bindings"};
	static const char *const checkpoint_fields[] = {"schema", "identity",
		"incomplete", "transaction", "records", "owned", "directories",
		"attempts", "verified", "bindings"};
	publisher_status status = PUBLISHER_OK;
	const char *schema = state_text(yyjson_obj_get(root, "schema"));
	const char *saved_identity = state_text(yyjson_obj_get(root,
		"identity"));
	bool checkpoint = schema && !strcmp(schema,
		"publisher.launcher-checkpoint/1");
	bool bindings = checkpoint ? yyjson_obj_get(root, "bindings") != NULL :
		schema && !strcmp(schema, "publisher.launcher/5");
	if (!schema)
		status = invalid_state(error);
	else if (!checkpoint && !bindings &&
		 strcmp(schema, "publisher.launcher/4"))
		status = px_fail(error, PUBLISHER_UNSUPPORTED,
			"Unsupported launcher inventory schema");
	else if (!state_fields(root, checkpoint ? checkpoint_fields : fields,
			 bindings ? 10 : 9) ||
		!saved_identity ||
		!yyjson_is_bool(yyjson_obj_get(root, "incomplete")))
		status = invalid_state(error);
	else if (strcmp(saved_identity, identity))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Launcher state belongs to a different installation");
	if (status == PUBLISHER_OK && checkpoint) {
		const char *saved_token = state_text(yyjson_obj_get(root,
			"transaction"));
		if (!token || !pinned || !*pinned || !base ||
		    !saved_token || strcmp(saved_token, token))
			status = invalid_state(error);
	}
	if (status == PUBLISHER_OK) {
		out->incomplete = yyjson_get_bool(yyjson_obj_get(root,
			"incomplete"));
		yyjson_val *release = yyjson_obj_get(root, "release");
		if (!checkpoint && !yyjson_is_null(release)) {
			char *encoded = NULL;
			size_t length = 0;
			status = state_json_bytes(release, &encoded, &length,
				error);
			if (status == PUBLISHER_OK)
				status = publisher_release_decode(encoded,
					length, &out->release, error);
			free(encoded);
		}
	}
	if (status == PUBLISHER_OK)
		status = decode_records(yyjson_obj_get(root, "records"), out,
			error);
	if (status == PUBLISHER_OK)
		status = decode_strings(yyjson_obj_get(root, "owned"),
			&out->owned, error);
	if (status == PUBLISHER_OK)
		status = decode_strings(yyjson_obj_get(root, "directories"),
			&out->directories, error);
	if (status == PUBLISHER_OK)
		status = decode_attempts(yyjson_obj_get(root, "attempts"), out,
			error);
	if (status == PUBLISHER_OK)
		status = decode_verified(yyjson_obj_get(root, "verified"), out,
			error);
	if (status == PUBLISHER_OK && bindings)
		status = decode_bindings(yyjson_obj_get(root, "bindings"), out,
			error);
	if (status == PUBLISHER_OK && checkpoint) {
		status = restore_checkpoint_records(out, base,
			publisher_release_info_get(*pinned), error);
		if (status == PUBLISHER_OK) {
			out->release = *pinned;
			*pinned = NULL;
		}
	}
	if (status == PUBLISHER_OK)
		status = check_inventory(out, error);
	yyjson_doc_free(doc);
	return status;
}

static publisher_status load_state(pl_fs *fs, const char *identity,
	pl_inventory *out, char generation[256], publisher_error *error,
	const char *token, publisher_release **pinned,
	const pl_inventory *base)
{
	px_clear(error);
	if (generation)
		*generation = 0;
	if (out)
		memset(out, 0, sizeof(*out));
	if (!fs || !identity || !*identity || !out)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid launcher inventory input");
	char *bytes = NULL;
	size_t size = 0;
	auto status = pl_read_private(fs, "state.json", SIZE_MAX - 1,
		&bytes, &size, generation, error);
	if (status == PUBLISHER_OK && bytes)
		status = decode_state(bytes, size, identity, out, error, token,
			pinned, base);
	free(bytes);
	if (status != PUBLISHER_OK) {
		pl_inventory_free(out);
		if (generation)
			*generation = 0;
	}
	return status;
}

publisher_status pl_state_load(pl_fs *fs, const char *identity,
	pl_inventory *out, char generation[256], publisher_error *error)
{
	return load_state(fs, identity, out, generation, error, NULL, NULL,
		NULL);
}

publisher_status pl_checkpoint_load(pl_fs *fs, const char *identity,
	const char *token, publisher_release **pinned,
	const pl_inventory *base, pl_inventory *out, publisher_error *error)
{
	return load_state(fs, identity, out, NULL, error, token, pinned,
		base);
}
publisher_status pl_state_load(pl_fs *fs, const char *identity,
	pl_inventory *out, publisher_error *error)
{
	return pl_state_load(fs, identity, out, NULL, error);
}

static int encode_strings(yyjson_mut_doc *doc, yyjson_mut_val *root,
	const char *key, const pl_strings *strings)
{
	yyjson_mut_val *array = yyjson_mut_arr(doc);
	int ok = array && yyjson_mut_obj_add_val(doc, root, key, array);
	for (size_t i = 0; ok && i < strings->count; ++i)
		ok = yyjson_mut_arr_add_str(doc, array, strings->items[i]);
	return ok;
}

static bool encode_verified(yyjson_mut_doc *doc, yyjson_mut_val *root,
	const pl_inventory *inventory)
{
	yyjson_mut_val *array = yyjson_mut_arr(doc);
	if (!array || !yyjson_mut_obj_add_val(doc, root, "verified", array))
		return false;
	for (size_t i = 0; i < inventory->verified_count; ++i) {
		const auto *verified = &inventory->verified[i];
		const auto *file = &verified->file;
		yyjson_mut_val *value = yyjson_mut_obj(doc);
		yyjson_mut_val *times = yyjson_mut_arr(doc);
		if (!value || !times ||
			!yyjson_mut_arr_add_val(array, value) ||
			!yyjson_mut_obj_add_str(doc, value, "path",
				verified->path) ||
			!yyjson_mut_obj_add_str(doc, value, "identity",
				file->identity) ||
			!yyjson_mut_obj_add_uint(doc, value, "size",
				file->size) ||
			!yyjson_mut_obj_add_uint(doc, value, "links",
				file->links) ||
			!yyjson_mut_obj_add_bool(doc, value, "writable",
				file->writable) ||
			!yyjson_mut_obj_add_val(doc, value, "times", times))
			return false;
		for (size_t n = 0; n < 4; ++n) {
			uint64_t time = file->times[n];
			if (!yyjson_mut_arr_add_uint(doc, times, time))
				return false;
		}
	}
	return true;
}

struct inventory_output {
	FILE *file;
	mbedtls_sha256_context *hash;
};

static publisher_status write_bytes(inventory_output *output, const char *bytes,
	size_t size, publisher_error *error)
{
	if (output->file && fwrite(bytes, 1, size, output->file) != size)
		return px_fail(error, PUBLISHER_IO,
			"Cannot write launcher inventory");
	if (output->hash && mbedtls_sha256_update(output->hash,
			(const unsigned char *)bytes, size))
		return px_fail(error, PUBLISHER_IO,
			"Cannot hash launcher inventory");
	return PUBLISHER_OK;
}

/* Emit the immutable release and one record at a time. Keep the existing
 * field order, quoting and whitespace so state digests remain stable. */
static publisher_status write_record(inventory_output *output,
	const pl_record *record, bool first, publisher_error *error)
{
	publisher_buffer *metadata = NULL;
	publisher_status status = px_version_serialize(record->version,
		&metadata, error);
	if (status != PUBLISHER_OK)
		return status;
	const auto *info = publisher_version_info(record->version);
	const char *start = first ? "{\"version\":\"" : ",{\"version\":\"";
	status = write_bytes(output, start, strlen(start), error);
	if (status == PUBLISHER_OK)
		status = write_bytes(output, info->version, 128, error);
	/* check_inventory requires a canonical path, whose bytes can be
	 * written inside JSON quotes without escaping. */
	const char *path = record->archive;
	const char *key = path ? "\",\"archive\":\"" : "\",\"archive\":null";
	if (status == PUBLISHER_OK)
		status = write_bytes(output, key, strlen(key), error);
	if (status == PUBLISHER_OK && path)
		status = write_bytes(output, path, strlen(path), error);
	const char *field = path ? "\",\"metadata\":" : ",\"metadata\":";
	if (status == PUBLISHER_OK)
		status = write_bytes(output, field, strlen(field), error);
	if (status == PUBLISHER_OK)
		status = write_bytes(output, (const char *)metadata->data,
			metadata->size - 1, error);
	publisher_buffer_free(&metadata);
	if (status == PUBLISHER_OK)
		status = write_bytes(output, "}", 1, error);
	return status;
}

static publisher_status write_release_records(inventory_output *output,
	const pl_inventory *inventory, const char *token,
	publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	if (!token) {
		status = write_bytes(output, ",\"release\":", 11, error);
		publisher_buffer *release = NULL;
		if (status == PUBLISHER_OK && inventory->release)
			status = publisher_release_encode(
				publisher_release_info_get(inventory->release),
				&release, error);
		if (status == PUBLISHER_OK)
			status = release ? write_bytes(output,
				(const char *)release->data, release->size - 1,
				error) : write_bytes(output, "null", 4, error);
		publisher_buffer_free(&release);
	}
	if (status == PUBLISHER_OK)
		status = write_bytes(output, ",\"records\":[", 12, error);
	bool first = true;
	for (size_t i = 0; status == PUBLISHER_OK && i < inventory->count; ++i) {
		const auto *record = &inventory->records[i];
		if (token && record->borrowed_version)
			continue;
		status = write_record(output, record, first, error);
		first = false;
	}
	if (status == PUBLISHER_OK)
		status = write_bytes(output, "],", 2, error);
	return status;
}

static publisher_status write_inventory(inventory_output *output,
	const char *identity, const pl_inventory *inventory,
	bool fixed_snapshot, const char *token, publisher_error *error)
{
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	yyjson_mut_val *head = doc ? yyjson_mut_obj(doc) : NULL;
	const char *schema = token ? "publisher.launcher-checkpoint/1" :
		inventory->binding_count ? "publisher.launcher/5" :
		"publisher.launcher/4";
	bool ok = head && yyjson_mut_obj_add_str(doc, head, "schema", schema) &&
		yyjson_mut_obj_add_str(doc, head, "identity", identity) &&
		yyjson_mut_obj_add_bool(doc, head, "incomplete",
			inventory->incomplete != 0);
	if (token)
		ok = ok && yyjson_mut_obj_add_str(doc, head, "transaction",
			token);
	size_t size = 0;
	char *bytes = ok ? yyjson_mut_val_write(head, 0, &size) : NULL;
	publisher_status status = bytes ?
		write_bytes(output, bytes, size - 1, error) :
		px_fail(error, PUBLISHER_MEMORY,
			"Inventory JSON allocation failed");
	free(bytes);
	/* A transaction pins the release and resolved records. Only the
	 * surrounding fields participate in its checkpoint comparison.
	 * The checkpoint writes only descriptors absent from the base. */
	if (status == PUBLISHER_OK && (!fixed_snapshot || output->file)) {
		inventory_output records = *output;
		if (fixed_snapshot)
			records.hash = NULL;
		status = write_release_records(&records, inventory, token, error);
	}
	if (status != PUBLISHER_OK) {
		yyjson_mut_doc_free(doc);
		return status;
	}

	yyjson_mut_val *root = yyjson_mut_obj(doc);
	ok = root && encode_strings(doc, root, "owned", &inventory->owned) &&
		encode_strings(doc, root, "directories",
			&inventory->directories);
	yyjson_mut_val *attempts = doc ? yyjson_mut_arr(doc) : NULL;
	ok = ok && attempts && yyjson_mut_obj_add_val(doc, root, "attempts",
		attempts);
	for (size_t i = 0; ok && i < inventory->attempt_count; ++i) {
		const pl_attempt *attempt = &inventory->attempts[i];
		yyjson_mut_val *value = yyjson_mut_obj(doc);
		ok = value && yyjson_mut_arr_add_val(attempts, value) &&
			yyjson_mut_obj_add_str(doc, value, "path",
				attempt->path) &&
			yyjson_mut_obj_add_str(doc, value, "identity",
				attempt->identity);
	}
	if (ok)
		ok = encode_verified(doc, root, inventory);
	if (ok && inventory->binding_count) {
		yyjson_mut_val *bindings = yyjson_mut_obj(doc);
		ok = bindings && yyjson_mut_obj_add_val(doc, root, "bindings",
			bindings);
		for (size_t i = 0; ok && i < inventory->binding_count; ++i) {
			const auto &binding = inventory->bindings[i];
			ok = yyjson_mut_obj_add_str(doc, bindings, binding.name,
				binding.path);
		}
	}
	bytes = ok ? yyjson_mut_val_write(root, 0, &size) : NULL;
	status = bytes ? write_bytes(output, bytes + 1, size - 1, error) :
		px_fail(error, PUBLISHER_MEMORY,
			"Inventory JSON allocation failed");
	free(bytes);
	yyjson_mut_doc_free(doc);
	return status;
}

static publisher_status save_private(pl_fs *fs, const char *name,
	const char *temporary, publisher_status (*write_body)(FILE *, void *,
		publisher_error *), void *state, publisher_error *error)
{
	FILE *file = NULL;
	/* Unlink stale regular names before creating a fresh inode.
		* Truncating an existing hardlink could modify an outside file.
		*/
	publisher_status status = pl_fs_remove(fs, temporary, 0, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_write(fs, temporary, 1, &file, error);
	int started = file != NULL;
	if (status == PUBLISHER_OK)
		status = write_body(file, state, error);
	if (status == PUBLISHER_OK && fputc('\n', file) == EOF)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot write launcher inventory");
	if (status == PUBLISHER_OK)
		status = pl_file_flush(file, error);
	if (file && fclose(file) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close launcher inventory");
	if (status == PUBLISHER_OK)
		status = pl_fs_replace(fs, temporary, fs, name, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_flush(fs, error);
	if (started && status != PUBLISHER_OK)
		pl_fs_remove(fs, temporary, 0, NULL);
	return status;
}

struct inventory_save {
	const char *identity;
	const pl_inventory *inventory;
	char *digest;
	bool fixed_snapshot;
	const char *token;
};

static publisher_status serialize_state(FILE *file, void *state,
	publisher_error *error)
{
	const auto *save = (const inventory_save *)state;
	if (file)
		setvbuf(file, NULL, _IOFBF, 64 * 1024);
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	inventory_output output{file, save->digest ? &hash : NULL};
	publisher_status status = PUBLISHER_OK;
	if (output.hash && mbedtls_sha256_starts(&hash, 0))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot hash launcher inventory");
	if (status == PUBLISHER_OK)
		status = write_inventory(&output, save->identity,
			save->inventory, save->fixed_snapshot, save->token,
			error);
	if (status == PUBLISHER_OK && output.hash) {
		unsigned char raw[32];
		if (mbedtls_sha256_finish(&hash, raw))
			status = px_fail(error, PUBLISHER_IO,
				"Cannot hash launcher inventory");
		else
			px_hex_encode(raw, sizeof(raw), save->digest);
	}
	mbedtls_sha256_free(&hash);
	return status;
}

static publisher_status save_state(pl_fs *fs, const char *identity,
	const pl_inventory *inventory, publisher_error *error,
	char saved_digest[65], bool fixed_snapshot, const char *token,
	pl_checkpoint_validation *validation)
{
	px_clear(error);
	if (!fs || !identity || !*identity || !inventory)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid launcher inventory input");
	publisher_status status = check_inventory(inventory, error, validation);
	if (status != PUBLISHER_OK)
		return status;
	char digest[65];
	inventory_save save{identity, inventory, saved_digest ? digest : NULL,
		fixed_snapshot, token};
	if (saved_digest && *saved_digest) {
		/* An unchanged checkpoint needs no temporary file. */
		status = serialize_state(NULL, &save, error);
		if (status != PUBLISHER_OK || !strcmp(digest, saved_digest))
			return status;
		save.digest = NULL;
	}
	status = save_private(fs, "state.json", "state.next", serialize_state,
		&save, error);
	if (status == PUBLISHER_OK && saved_digest)
		memcpy(saved_digest, digest, sizeof(digest));
	return status;
}

publisher_status pl_state_save(pl_fs *fs, const char *identity,
	const pl_inventory *inventory, publisher_error *error,
	char saved_digest[65], bool fixed_snapshot)
{
	return save_state(fs, identity, inventory, error, saved_digest,
		fixed_snapshot, NULL, NULL);
}

publisher_status pl_checkpoint_save(pl_fs *fs, const char *identity,
	const char *token, const pl_inventory *inventory, char digest[65],
	publisher_error *error, pl_checkpoint_validation *validation)
{
	return save_state(fs, identity, inventory, error, digest, true,
		token, validation);
}

enum { PLAY_NAME_LIMIT = 4096, PLAY_RECORD_LIMIT = 32 * 1024 };

void pl_play_record_free(pl_play_record *record)
{
	if (record) {
		free(record->channel);
		free(record->display_name);
		*record = {};
	}
}

publisher_status pl_play_record_load(pl_fs *fs, const char *generation,
	pl_play_record *out, publisher_error *error)
{
	char *bytes = NULL;
	size_t size = 0;
	publisher_status status = pl_read_private(fs, "play.json",
		PLAY_RECORD_LIMIT, &bytes, &size, NULL, error);
	if (status == PUBLISHER_OK && !bytes)
		return px_fail(error, PUBLISHER_NOT_FOUND,
			"Update a channel before playing");
	if (status != PUBLISHER_OK)
		return status;
	yyjson_read_err detail{};
	yyjson_doc *doc = yyjson_read_opts(bytes, size, 0, NULL, &detail);
	free(bytes);
	yyjson_val *root = yyjson_doc_get_root(doc);
	static const char *const fields[] = {"schema", "generation", "channel",
		"display_name", "source_digest", "overlay_digest"};
	const char *schema = state_text(yyjson_obj_get(root, "schema"));
	bool layered = schema && !strcmp(schema, "publisher.launcher-play/2");
	const char *overlays = state_text(yyjson_obj_get(root,
		"overlay_digest"));
	const char *saved = state_text(yyjson_obj_get(root, "generation"));
	const char *channel = state_text(yyjson_obj_get(root, "channel"));
	const char *name = state_text(yyjson_obj_get(root, "display_name"));
	const char *digest = state_text(yyjson_obj_get(root, "source_digest"));
	if (detail.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Launcher Play record allocation failed");
	else if (!state_fields(root, fields, layered ? 6 : 5) || !schema ||
		(layered ? !px_digest_valid(overlays, 64) :
		 strcmp(schema, "publisher.launcher-play/1")) || !saved ||
		!*saved || strlen(saved) >= sizeof(out->generation) ||
		!px_identifier(channel) || !name ||
		strlen(name) > PLAY_NAME_LIMIT ||
		!px_digest_valid(digest, 64))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid launcher Play record");
	else if (strcmp(saved, generation))
		status = px_fail(error, PUBLISHER_NOT_FOUND,
			"Update a channel before playing");
	else {
		out->channel = px_strdup(channel);
		out->display_name = px_strdup(name);
		if (!out->channel || !out->display_name)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Launcher Play record allocation failed");
		else {
			strcpy(out->source_digest, digest);
			strcpy(out->overlay_digest, layered ? overlays : "");
			strcpy(out->generation, saved);
		}
	}
	yyjson_doc_free(doc);
	if (status != PUBLISHER_OK)
		pl_play_record_free(out);
	return status;
}

publisher_status pl_play_record_save(pl_fs *fs, const char *channel,
	const char *name, const char *digest, const char *overlays,
	publisher_error *error, pl_play_record *out)
{
	FILE *file = NULL;
	char generation[256];
	publisher_status status = pl_fs_read(fs, "state.json", &file, error);
	if (status == PUBLISHER_OK)
		status = px_observe_file(file, generation, NULL, error);
	if (file && fclose(file) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close saved launcher inventory");
	if (status != PUBLISHER_OK)
		return status;
	size_t length = strlen(name);
	if (length > PLAY_NAME_LIMIT)
		length = PLAY_NAME_LIMIT;
	length = px_utf8_prefix(name, length);
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	yyjson_mut_val *root = doc ? yyjson_mut_obj(doc) : NULL;
	if (root)
		yyjson_mut_doc_set_root(doc, root);
	int ok = root && yyjson_mut_obj_add_str(doc, root, "schema",
		(*overlays ? "publisher.launcher-play/2" :
		 "publisher.launcher-play/1")) &&
		(!*overlays || yyjson_mut_obj_add_str(doc, root,
			"overlay_digest", overlays)) &&
		yyjson_mut_obj_add_str(doc, root, "generation", generation) &&
		yyjson_mut_obj_add_str(doc, root, "channel", channel) &&
		yyjson_mut_obj_add_strn(doc, root, "display_name", name,
			length) &&
		yyjson_mut_obj_add_str(doc, root, "source_digest", digest);
	size_t size = 0;
	char *bytes = ok ? yyjson_mut_write(doc, 0, &size) : NULL;
	if (!bytes)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Launcher Play record allocation failed");
	else {
		publisher_buffer play{(unsigned char *)bytes, size};
		auto write_play = [](FILE *file, void *state,
			publisher_error *error) {
			const auto *play = (const publisher_buffer *)state;
			return fwrite(play->data, 1, play->size, file) ==
				play->size ? PUBLISHER_OK :
				px_fail(error, PUBLISHER_IO,
					"Cannot write launcher Play record");
		};
		status = save_private(fs, "play.json", "play.next", write_play,
			&play, error);
		if (status == PUBLISHER_OK && out)
			status = pl_play_record_load(fs, generation, out, error);
	}
	free(bytes);
	yyjson_mut_doc_free(doc);
	return status;
}
