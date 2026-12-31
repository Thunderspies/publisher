#include "state.h"
#include "retention.h"
#include "overlay.h"
#include "packed.h"
#include "loose_resume.h"
#include "pool.h"
#include "transaction.h"
#include "../src/internal.h"
#include "../src/util.h"
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <curl/curl.h>
#ifdef PL_PIGGLE_SESSION
#include <mbedtls/entropy.h>
#ifdef PL_PIGGLE_RETENTION
#include <mbedtls/sha256.h>
#endif
#endif
#ifdef _WIN32
#include <io.h>
#include <wchar.h>
#else
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define pl_seek _fseeki64
#else
#define pl_seek fseeko
#endif

using archive_observation = pl_file_observation;

struct planned_archive_edits {
	archive_observation old;
	pl_archive_edits entries;
	bool rebuild;
};

struct destination {
	char *path;
	pl_archive_file *files;
	pl_record *loose;
	size_t count;
	size_t filled;
	int archive;
	int retained;
	int activated;
	archive_observation verified_file;
	archive_observation published_file;
	archive_observation prepared_file;
	FILE *relocation_guard;
	bool fresh_stage_verified;
	bool rejected_payloads;
	char staged[160];
	bool retain_payloads;
	bool check_prepared_view;
	bool recovered_view;
	planned_archive_edits *edit;
	pl_transaction_operation checkpoint;
	archive_observation original;
	bool direct;
	bool resume_replace;
	bool checkpoint_base_verified;
	uint64_t loose_offset;
};

struct cached_archive {
	const char *path;
	pl_archive_source *source;
	publisher_status status;
	publisher_error error;
};

#ifdef PL_PIGGLE_SESSION
struct pigg_entry {
	char *name;
	uint64_t size;
	uint64_t compressed_size;
	size_t source;
};
#endif

struct install_context {
	const pl_options *options;
	pl_overlay_context overlays;
	pl_fs *install;
	pl_fs *private_fs;
	pl_fs *retention;
	bool share_channels;
	bool cached_selection;
	bool same_placements;
	bool migrating;
	publisher_buffer *cached_manifest;
	int trusted_private;
	pl_inventory saved;
	pl_inventory target;
	pl_transaction *transaction;
	bool target_resolved;
	bool identical_release;
	char checkpoint_digest[65];
#ifdef PL_PIGGLE_RETENTION
	char view_keys[2][65];
#endif
	pl_checkpoint_validation checkpoint_validation;
	archive_observation target_saved;
	bool reuse_staged_verification;
	bool reuse_edit_verification;
	bool provider_unavailable;
	pl_record **index;
	pl_record **objects;
	pl_packed *packed;
#ifdef PL_PIGGLE_SESSION
	pl_fs *legacy_install;
	pl_archive_source **piggs;
	size_t pigg_count;
	pigg_entry *pigg_entries;
	size_t pigg_entry_count;
	size_t pigg_entry_capacity;
#endif
	cached_archive *archives;
	size_t archive_count;
	size_t archive_capacity;
	destination *destinations;
	pl_archive_file *destination_files;
	size_t count;
	uint64_t work_completed;
	uint64_t work_total;
	char identity[128];
};

static void report_install_work(install_context *context, uint64_t completed)
{
	context->work_completed = completed;
	if (context->options->work_progress)
		context->options->work_progress(completed, context->work_total,
			context->options->state);
}

static publisher_status observe_archive(pl_fs *fs, const char *path,
	archive_observation *out, publisher_error *error);
static publisher_status observe_stream(FILE *file, char identity[128],
	archive_observation *observation, publisher_error *error);
static bool same_archive(const archive_observation *a,
	const archive_observation *b);
static publisher_status clear_directory(pl_fs *fs, const char *path,
	publisher_error *error);
static publisher_status checkpoint_staging(install_context *context,
	publisher_error *error);
static publisher_status save_transaction_target(install_context *context,
	publisher_error *error);
static publisher_status checkpoint_destination(install_context *context,
	destination *dest, publisher_error *error);
static publisher_status reserve_loose(install_context *context,
	destination *dest, publisher_error *error);
#ifdef PL_PIGGLE_SESSION
static publisher_status reserve_archive(install_context *context,
	destination *dest, bool in_place, publisher_error *error);
#endif

static int strings_has(const pl_strings *strings, const char *value)
{
	for (size_t i = 0; i < strings->count; ++i)
		if (!strcmp(strings->items[i], value))
			return 1;
	return 0;
}

static publisher_status strings_add(
	pl_strings *strings, const char *value, publisher_error *error)
{
	if (strings_has(strings, value))
		return PUBLISHER_OK;
	if (strings->count >= SIZE_MAX / sizeof(char *) - 1)
		return px_fail(
			error, PUBLISHER_MEMORY, "Too many installation paths");
	char *copy = px_strdup(value);
	if (!copy)
		return px_fail(error, PUBLISHER_MEMORY,
			"Installation path allocation failed");
	char **next = (char **)realloc(
		strings->items, (strings->count + 1) * sizeof(char *));
	if (!next) {
		free(copy);
		return px_fail(error, PUBLISHER_MEMORY,
			"Installation paths allocation failed");
	}
	strings->items = next;
	strings->items[strings->count++] = copy;
	return PUBLISHER_OK;
}

static int destination_compare(const void *left, const void *right)
{
	return strcmp(((const destination *)left)->path,
		((const destination *)right)->path);
}

static destination *find_destination(install_context *context, const char *path)
{
	size_t first = 0, last = context->count;
	while (first < last) {
		size_t middle = first + (last - first) / 2;
		int order = strcmp(path, context->destinations[middle].path);
		if (!order)
			return &context->destinations[middle];
		if (order < 0)
			last = middle;
		else
			first = middle + 1;
	}
	return NULL;
}

static int record_compare(const void *left, const void *right)
{
	const pl_record *a = *(const pl_record *const *)left;
	const pl_record *b = *(const pl_record *const *)right;
	return strcmp(publisher_version_info(a->version)->version,
		publisher_version_info(b->version)->version);
}

static int object_compare(const void *left, const void *right)
{
	const pl_record *a = *(const pl_record *const *)left;
	const pl_record *b = *(const pl_record *const *)right;
	return strcmp(publisher_version_info(a->version)->sha256,
		publisher_version_info(b->version)->sha256);
}

static size_t first_record(install_context *context, const char *version)
{
	size_t first = 0, last = context->saved.count;
	while (first < last) {
		size_t middle = first + (last - first) / 2;
		const publisher_file_info *info =
			publisher_version_info(context->index[middle]->version);
		if (strcmp(info->version, version) < 0)
			first = middle + 1;
		else
			last = middle;
	}
	return first;
}

static size_t first_object(install_context *context, const char *digest)
{
	size_t lower = 0, upper = context->saved.count;
	while (lower < upper) {
		size_t middle = lower + (upper - lower) / 2;
		const publisher_file_info *info = publisher_version_info(
			context->objects[middle]->version);
		if (strcmp(info->sha256, digest) < 0)
			lower = middle + 1;
		else
			upper = middle;
	}
	return lower;
}

static publisher_status assign_archive(pl_record *record, const char *archive,
	publisher_error *error)
{
	if (!archive)
		return PUBLISHER_OK;
	const auto *info = publisher_version_info(record->version);
	if (info->stored_size > UINT32_C(0xfffffffe) ||
	    (info->encoding == PUBLISHER_ZLIB && info->size > UINT32_MAX))
		return px_fail(error, PUBLISHER_CAPACITY,
			"Asset exceeds HOGG10 size limits");
	record->archive = px_strdup(archive);
	return record->archive ? PUBLISHER_OK : px_fail(error,
		PUBLISHER_MEMORY, "Archive path allocation failed");
}

static publisher_status resolve_versions(
	install_context *context, publisher_error *error)
{
	const publisher_release_info *release =
		publisher_release_info_get(context->target.release);
	if (release->entry_count > SIZE_MAX / sizeof(pl_record) ||
		context->saved.count > SIZE_MAX / sizeof(pl_record *))
		return px_fail(error, PUBLISHER_MEMORY,
			"Installation collection is too large");
	if (!context->target_resolved)
		context->target.records = (pl_record *)calloc(
			release->entry_count, sizeof(pl_record));
	context->index =
		(pl_record **)calloc(context->saved.count, sizeof(pl_record *));
	context->objects =
		(pl_record **)calloc(context->saved.count, sizeof(pl_record *));
	if ((release->entry_count && !context->target.records) ||
		(context->saved.count &&
			(!context->index || !context->objects)))
		return px_fail(error, PUBLISHER_MEMORY,
			"Installation metadata allocation failed");
	for (size_t i = 0; i < context->saved.count; ++i) {
		context->index[i] = &context->saved.records[i];
		context->objects[i] = &context->saved.records[i];
	}
	if (context->saved.count > 1) {
		qsort(context->index, context->saved.count, sizeof(pl_record *),
			record_compare);
		qsort(context->objects, context->saved.count,
			sizeof(pl_record *), object_compare);
	}
	context->same_placements = context->share_channels &&
		!context->target_resolved &&
		context->saved.count == release->entry_count;
	bool missing_versions = false;
	for (size_t i = 0; !context->target_resolved &&
	     i < release->entry_count; ++i) {
		const publisher_release_entry *entry = &release->entries[i];
		pl_record *record = &context->target.records[i];
		context->target.count = i + 1;
		publisher_status status =
			px_progress(context->options->progress,
				context->options->state, "metadata",
				entry->version, i, release->entry_count, error);
		size_t previous = first_record(context, entry->version);
		if (status == PUBLISHER_OK && previous < context->saved.count &&
			!strcmp(publisher_version_info(
					context->index[previous]->version)
					->version,
				entry->version)) {
			record->version = context->index[previous]->version;
			record->borrowed_version = true;
			const char *prior = context->index[previous]->archive;
			if (context->same_placements)
				context->same_placements =
					!strcmp(prior ? prior : "",
					entry->archive ? entry->archive : "");
		} else {
			context->same_placements = false;
		}
		if (status != PUBLISHER_OK)
			return status;
		if (record->version) {
			status = assign_archive(record, entry->archive, error);
			if (status != PUBLISHER_OK)
				return status;
		} else {
			missing_versions = true;
		}
	}
	if (context->share_channels && !context->same_placements &&
	    (context->saved.release || context->options->offline)) {
		bool save = !context->transaction ||
			!pl_transaction_committed(context->transaction);
		auto status = pl_exchange_versions(context->retention,
			&context->saved, &context->target, save, error,
			!context->options->offline);
		if (status != PUBLISHER_OK)
			return status;
	}
	auto status = pl_packed_versions(context->packed, release,
		context->target.records, context->saved.count != 0, error);
	if (status != PUBLISHER_OK || !missing_versions)
		return status;
	for (size_t i = 0; i < release->entry_count; ++i) {
		const auto *entry = release->entries + i;
		auto *record = context->target.records + i;
		if (record->borrowed_version)
			continue;
		auto status = assign_archive(record, entry->archive, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	return PUBLISHER_OK;
}

static bool has_stored_representation(const pl_record *record)
{
	const publisher_file_info *info =
		publisher_version_info(record->version);
	return !record->bad_payload &&
		(record->archive || info->encoding == PUBLISHER_RAW);
}

static const char *record_path(const pl_inventory &inventory,
	const pl_record *record)
{
	return pl_destination_path(&inventory, record->archive ? record->archive :
		publisher_version_info(record->version)->name);
}

static void mark_rejected_payload(install_context *context, destination *dest,
	const publisher_file_info *info, bool rejected)
{
	/* A resumed session can have staged this input before interruption. */
	if (rejected && dest->checkpoint.kind)
		return;
	for (size_t i = first_record(context, info->version);
	     i < context->saved.count; ++i) {
		auto *record = context->index[i];
		const auto *old = publisher_version_info(record->version);
		if (strcmp(old->version, info->version))
			break;
		if ((!dest->archive && !record->archive) ||
		    (dest->archive && record->archive &&
		     !strcmp(dest->path, record_path(context->saved, record)))) {
			record->bad_payload = rejected;
			dest->rejected_payloads = rejected;
		}
	}
}

/* Negative results also belong to the observed physical file. A donor can
 * be restored while another destination is still undergoing preflight. */
static void refresh_rejected_payloads(install_context *context)
{
	for (size_t i = 0; i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		if (!dest->rejected_payloads)
			continue;
		archive_observation current = {};
		auto status = observe_archive(context->install, dest->path,
			&current, NULL);
		if ((status == PUBLISHER_OK &&
		     same_archive(&current, &dest->original)) ||
		    (status == PUBLISHER_NOT_FOUND &&
		     !*dest->original.identity))
			continue;
		for (size_t j = 0; j < dest->count; ++j)
			mark_rejected_payload(context, dest,
				dest->files[j].info, false);
	}
}

static publisher_status bind_destination(install_context *context,
	destination *dest, const char *name, publisher_error *error)
{
	auto status = pl_fs_resolve_destination(context->install, name,
		&dest->path, error);
	if (status != PUBLISHER_OK)
		return status;
	if (context->target_resolved || (context->transaction &&
	    pl_transaction_operation_count(context->transaction))) {
		const char *recorded = pl_destination_path(&context->target, name);
		if (!strcmp(recorded, dest->path))
			return PUBLISHER_OK;
		px_fail(error, PUBLISHER_CONFLICT,
			"Destination link changed during update");
		px_error_context(error, "Resolve destination", name);
		return PUBLISHER_CONFLICT;
	}
	if (!strcmp(name, dest->path))
		return PUBLISHER_OK;
	auto &target = context->target;
	if (!target.bindings)
		target.bindings = (pl_destination_binding *)calloc(context->count,
			sizeof(*target.bindings));
	if (!target.bindings)
		return px_fail(error, PUBLISHER_MEMORY,
			"Destination binding allocation failed");
	auto &binding = target.bindings[target.binding_count++];
	binding.name = px_strdup(name);
	binding.path = px_strdup(dest->path);
	return binding.name && binding.path ? PUBLISHER_OK :
		px_fail(error, PUBLISHER_MEMORY,
			"Destination binding allocation failed");
}

static publisher_status check_bound_paths(pl_fs *install,
	const pl_inventory &inventory, bool *match, publisher_error *error)
{
	*match = true;
	for (size_t i = 0; i < inventory.binding_count && *match; ++i) {
		const auto &binding = inventory.bindings[i];
		char *path = NULL;
		auto status = pl_fs_resolve_destination(install, binding.name,
			&path, error);
		if (status != PUBLISHER_OK)
			return status;
		*match = !strcmp(path, binding.path);
		free(path);
	}
	return PUBLISHER_OK;
}

static publisher_status check_target_bindings(install_context *context,
	publisher_error *error)
{
	bool match;
	auto status = check_bound_paths(context->install, context->target,
		&match, error);
	return status == PUBLISHER_OK && !match ?
		px_fail(error, PUBLISHER_CONFLICT,
			"A destination link changed during the update") : status;
}

static publisher_status collect_destinations(
	install_context *context, publisher_error *error)
{
	const publisher_release_info *release =
		publisher_release_info_get(context->target.release);
	size_t loose = 0;
	for (size_t i = 0; i < context->target.count; ++i)
		loose += !context->target.records[i].archive;
	if (release->archive_count > SIZE_MAX - loose ||
		loose + release->archive_count > SIZE_MAX / sizeof(destination))
		return px_fail(error, PUBLISHER_MEMORY,
			"Too many installation destinations");
	context->count = loose + release->archive_count;
	context->destinations =
		(destination *)calloc(context->count, sizeof(destination));
	if (context->count && !context->destinations)
		return px_fail(error, PUBLISHER_MEMORY,
			"Destination allocation failed");
	size_t next = 0;
	for (size_t i = 0; i < release->archive_count; ++i) {
		destination *dest = &context->destinations[next++];
		auto status = bind_destination(context, dest, release->archives[i],
			error);
		if (status != PUBLISHER_OK)
			return status;
		dest->archive = 1;
	}
	for (size_t i = 0; i < context->target.count; ++i) {
		const pl_record *record = &context->target.records[i];
		if (record->archive)
			continue;
		destination *dest = &context->destinations[next++];
		auto status = bind_destination(context, dest,
			publisher_version_info(record->version)->name, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	if (context->target.binding_count > 1)
		qsort(context->target.bindings, context->target.binding_count,
			sizeof(*context->target.bindings), pl_binding_compare);
	if (context->count > 1)
		qsort(context->destinations, context->count,
			sizeof(destination), destination_compare);
	for (size_t i = 0; i < context->count; ++i) {
		destination *dest = &context->destinations[i];
		if (i && !strcmp(dest[-1].path, dest->path))
			return px_fail(error, PUBLISHER_CONFLICT,
				"Installation destinations overlap");
		char *parent = px_strdup(dest->path);
		if (!parent)
			return px_fail(error, PUBLISHER_MEMORY,
				"Destination preflight allocation failed");
		publisher_status status = PUBLISHER_OK;
		for (char *slash = strchr(parent, '/'); slash;
			slash = strchr(slash + 1, '/')) {
			*slash = 0;
			if (find_destination(context, parent))
				status = px_fail(error, PUBLISHER_CONFLICT,
					"A destination is another "
					"destination's parent");
			*slash = '/';
			if (status != PUBLISHER_OK)
				break;
		}
		free(parent);
		if (status != PUBLISHER_OK)
			return status;
		status = strings_add(&context->target.owned, dest->path, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	for (size_t i = 0; i < context->target.count; ++i) {
		const pl_record *record = &context->target.records[i];
		destination *dest = find_destination(context,
			record_path(context->target, record));
		if (!dest || dest->count == SIZE_MAX / sizeof(*dest->files))
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid archive placement");
		++dest->count;
	}
	if (context->target.count) {
		context->destination_files = (pl_archive_file *)calloc(
			context->target.count,
			sizeof(*context->destination_files));
		if (!context->destination_files)
			return px_fail(error, PUBLISHER_MEMORY,
				"Archive entry allocation failed");
		pl_archive_file *files = context->destination_files;
		for (size_t i = 0; i < context->count; ++i) {
			destination *dest = &context->destinations[i];
			if (!dest->count)
				continue;
			dest->files = files;
			files += dest->count;
		}
	}
	for (size_t i = 0; i < context->target.count; ++i) {
		pl_record *record = &context->target.records[i];
		const publisher_file_info *info =
			publisher_version_info(record->version);
		destination *dest = find_destination(context,
			record_path(context->target, record));
		dest->files[dest->filled++] = {info};
		if (!record->archive)
			dest->loose = record;
	}
	return PUBLISHER_OK;
}

#ifdef _WIN32
static wchar_t *native_path(const char *path)
{
	int size = MultiByteToWideChar(
		CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
	wchar_t *result =
		size ? (wchar_t *)malloc((size_t)size * sizeof(wchar_t)) : NULL;
	if (result &&
		!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
			result, size)) {
		free(result);
		return NULL;
	}
	return result;
}

struct native_destination {
	wchar_t *name;
};

static int native_compare(const void *left, const void *right)
{
	const native_destination *a = (const native_destination *)left;
	const native_destination *b = (const native_destination *)right;
	return CompareStringOrdinal(a->name, -1, b->name, -1, TRUE) -
		CSTR_EQUAL;
}

static int native_contains(
	const native_destination *paths, size_t count, const wchar_t *key)
{
	size_t first = 0, last = count;
	while (first < last) {
		size_t middle = first + (last - first) / 2;
		int order = CompareStringOrdinal(
				    key, -1, paths[middle].name, -1, TRUE) -
			CSTR_EQUAL;
		if (!order)
			return 1;
		if (order < 0)
			last = middle;
		else
			first = middle + 1;
	}
	return 0;
}

static publisher_status native_collisions(
	install_context *context, publisher_error *error)
{
	if (context->count > SIZE_MAX / sizeof(native_destination))
		return px_fail(error, PUBLISHER_MEMORY,
			"Native destination collection is too large");
	native_destination *paths = (native_destination *)calloc(
		context->count, sizeof(native_destination));
	if (context->count && !paths)
		return px_fail(error, PUBLISHER_MEMORY,
			"Native destination allocation failed");
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; i < context->count; ++i) {
		paths[i].name = native_path(context->destinations[i].path);
		if (!paths[i].name) {
			status = px_fail(error, PUBLISHER_MEMORY,
				"Native destination allocation failed");
			break;
		}
	}
	if (status == PUBLISHER_OK && context->count > 1)
		qsort(paths, context->count, sizeof(*paths), native_compare);
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		int collision = i && !native_compare(&paths[i - 1], &paths[i]);
		wchar_t *copy = native_path(context->destinations[i].path);
		if (!copy) {
			status = px_fail(error, PUBLISHER_MEMORY,
				"Native destination allocation failed");
			break;
		}
		for (wchar_t *slash = wcschr(copy, L'/'); slash;
			slash = wcschr(slash + 1, L'/')) {
			*slash = 0;
			collision |=
				native_contains(paths, context->count, copy);
			*slash = L'/';
		}
		free(copy);
		if (collision)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Native installation destinations collide");
	}
	for (size_t i = 0; i < context->count; ++i)
		free(paths[i].name);
	free(paths);
	return status;
}
#else
static publisher_status native_collisions(install_context *, publisher_error *)
{
	return PUBLISHER_OK;
}
#endif

struct directory_check {
	install_context *context;
	const char *parent;
	publisher_status status;
	publisher_error *error;
};

static publisher_status check_owned_directory(
	install_context *context, const char *path, publisher_error *error);

static int check_owned_child(const char *name, int kind, void *opaque)
{
	directory_check *check = (directory_check *)opaque;
	char *path = px_join(check->parent, name);
	if (!path) {
		check->status = px_fail(check->error, PUBLISHER_MEMORY,
			"Directory preflight allocation failed");
		return 0;
	}
	if (kind == 2)
		check->status = check_owned_directory(
			check->context, path, check->error);
	else if (kind != 1 || !strings_has(&check->context->saved.owned, path))
		check->status = px_fail(check->error, PUBLISHER_CONFLICT,
			"Unmanaged contents block a directory transition");
	free(path);
	return check->status == PUBLISHER_OK;
}

static publisher_status check_owned_directory(
	install_context *context, const char *path, publisher_error *error)
{
	if (!strings_has(&context->saved.directories, path))
		return px_fail(error, PUBLISHER_CONFLICT,
			"An unmanaged directory blocks a destination");
	directory_check check = {context, path, PUBLISHER_OK, error};
	publisher_status status = pl_fs_list(
		context->install, path, check_owned_child, &check, error);
	return check.status == PUBLISHER_OK ? status : check.status;
}

/* Sweet Tea did not save a file list. Limit in-place adoption to the
 * loose game files from both legacy manifests, even when the first
 * channel selected does not use all of them. */
static bool legacy_game_file(const char *path)
{
	const char *names[] = {
		"cg.dll", "cgGL.dll", "version.ini", "Thunderspy.exe",
		"Thunderspy.glsl.exe", "Rebirth.exe", "cudart32_30_9.dll",
		"NxCooking.dll", "PhysXCooking.dll", "PhysXCore.dll",
		"PhysXLoader.dll"
	};
	for (const char *name : names)
		if (curl_strequal(path, name))
			return true;
	return false;
}

static bool migrating_loose(install_context *context, destination *dest)
{
	return !context->saved.release && !dest->archive &&
		(context->migrating || (dest->retained &&
		 pl_transaction_committed(context->transaction))) &&
		legacy_game_file(dest->path);
}

static publisher_status preflight_destination(
	install_context *context, destination *dest, publisher_error *error)
{
	char *path = px_strdup(dest->path);
	if (!path)
		return px_fail(error, PUBLISHER_MEMORY,
			"Path preflight allocation failed");
	publisher_status status = PUBLISHER_OK;
	int blocked = 0;
	for (char *slash = strchr(path, '/'); slash;
		slash = strchr(slash + 1, '/')) {
		*slash = 0;
		int kind = 0;
		if (!blocked)
			status = pl_fs_stat(
				context->install, path, &kind, NULL, error);
		if (status == PUBLISHER_OK && kind == 1) {
			if (!strings_has(&context->saved.owned, path))
				status = px_fail(error, PUBLISHER_CONFLICT,
					"An unmanaged file blocks a target "
					"parent");
			blocked = 1;
		}
		if (status == PUBLISHER_OK && kind == 2 &&
			strings_has(&context->saved.directories, path))
			status = strings_add(
				&context->target.directories, path, error);
		*slash = '/';
		if (status != PUBLISHER_OK)
			break;
	}
	int kind = 0;
	if (status == PUBLISHER_OK && !blocked)
		status = pl_fs_stat(context->install, path, &kind, NULL, error);
	if (status == PUBLISHER_OK && kind == 2)
		status = check_owned_directory(context, path, error);
	free(path);
	return status;
}

enum loose_read_mode { LOOSE_NORMAL, LOOSE_SNAPSHOT, LOOSE_EXECUTABLE };

static publisher_status verify_loose(pl_fs *fs, const char *path,
	const pl_record *record,
	publisher_progress_fn progress, void *state, FILE **out,
	publisher_error *error, loose_read_mode mode = LOOSE_NORMAL,
	char *verified_observation = NULL)
{
	*out = NULL;
	const publisher_file_info *info =
		publisher_version_info(record->version);
	FILE *file = NULL;
	publisher_status status = mode == LOOSE_EXECUTABLE ?
		pl_fs_read_stable(fs, path, &file, error) :
		pl_fs_read(fs, path, &file, error);
	char before[256];
	if (status == PUBLISHER_OK && mode == LOOSE_EXECUTABLE)
		status = px_observe_file(file, before, NULL, error);
	if (status == PUBLISHER_OK && mode == LOOSE_SNAPSHOT) {
		FILE *copy = tmpfile();
		if (!copy)
			status = px_fail(error, PUBLISHER_IO,
				"Cannot stage installed loose bytes");
		unsigned char bytes[64 * 1024];
		uint64_t completed = 0;
		while (status == PUBLISHER_OK) {
			size_t count = fread(bytes, 1, sizeof(bytes), file);
			if (count > info->size - completed)
				status = px_fail(error, PUBLISHER_INTEGRITY,
					"Installed loose file exceeds declared "
					"size");
			else if (count &&
				fwrite(bytes, 1, count, copy) != count)
				status = px_fail(error, PUBLISHER_IO,
					"Cannot snapshot installed loose file");
			completed += count;
			if (status == PUBLISHER_OK)
				status = px_progress(progress, state, "copy",
					info->name, completed,
					info->size, error);
			if (count < sizeof(bytes)) {
				if (status == PUBLISHER_OK && ferror(file))
					status = px_fail(error, PUBLISHER_IO,
						"Cannot snapshot installed "
						"loose file");
				break;
			}
		}
		if (fclose(file) && status == PUBLISHER_OK)
			status = px_fail(error, PUBLISHER_IO,
				"Cannot close installed loose file");
		file = copy;
	}
	if (status == PUBLISHER_OK) {
		publisher_file_info logical = *info;
		logical.encoding = PUBLISHER_RAW;
		logical.stored_size = info->size;
		logical.sha256 = info->logical_sha256;
		status = px_verify_payload(file, &logical, progress, state,
			error);
	}
	if (status == PUBLISHER_OK && mode == LOOSE_EXECUTABLE) {
		status = px_observe_file(file, verified_observation, NULL,
			error);
		if (status == PUBLISHER_OK &&
		    strcmp(before, verified_observation))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"The entrypoint changed during verification");
	}
	if (status == PUBLISHER_OK) {
		*out = file;
	} else if (file) {
		fclose(file);
	}
	return status;
}

/* A known owned file can block an obsolete descendant after a layout change.
	* Inspect ancestors individually; reject links and special files. */
static publisher_status inspect_path(install_context *context, const char *path,
	int *kind, publisher_error *error)
{
	*kind = 0;
	char *copy = px_strdup(path);
	if (!copy)
		return px_fail(error, PUBLISHER_MEMORY,
			"Path inspection allocation failed");
	publisher_status status = PUBLISHER_OK;
	int blocked = 0;
	for (char *slash = strchr(copy, '/'); slash;
		slash = strchr(slash + 1, '/')) {
		*slash = 0;
		int parent_kind = 0;
		status = pl_fs_stat(
			context->install, copy, &parent_kind, NULL, error);
		destination *dest = find_destination(context, copy);
		if (status == PUBLISHER_OK && parent_kind == 1 &&
			!strings_has(&context->saved.owned, copy) &&
			!(dest && dest->activated))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"An unmanaged file blocks an installation "
				"path");
		blocked = parent_kind != 2;
		*slash = '/';
		if (status != PUBLISHER_OK || blocked)
			break;
	}
	if (status == PUBLISHER_OK && !blocked)
		status = pl_fs_stat(context->install, path, kind, NULL, error);
	free(copy);
	return status;
}

static cached_archive *cached_source(install_context *context,
	const char *path)
{
	for (size_t i = 0; i < context->archive_count; ++i)
		if (!strcmp(context->archives[i].path, path))
			return &context->archives[i];
	return NULL;
}

/* The planner creates these entries before starting workers. */
static cached_archive *prepare_archive(install_context *context,
	const char *path)
{
	auto *archive = cached_source(context, path);
	if (archive)
		return archive;
	if (context->archive_count == context->archive_capacity) {
		if (context->archive_capacity > SIZE_MAX / 2 /
		    sizeof(cached_archive))
			return NULL;
		size_t count = context->archive_capacity ?
			2 * context->archive_capacity : 16;
		auto *next = (cached_archive *)realloc(context->archives,
			count * sizeof(cached_archive));
		if (!next)
			return NULL;
		context->archives = next;
		context->archive_capacity = count;
	}
	archive = &context->archives[context->archive_count++];
	*archive = {};
	archive->path = path;
	if (!strings_has(&context->saved.owned, path)) {
		archive->status = PUBLISHER_NOT_FOUND;
		return archive;
	}
	int kind = 0;
	archive->status = inspect_path(context, path, &kind, &archive->error);
	if (archive->status == PUBLISHER_OK)
		archive->status = kind == 1 ? pl_archive_source_open(
			context->install, path, &archive->source,
			&archive->error) : PUBLISHER_NOT_FOUND;
	return archive;
}

static publisher_status close_saved_archives(install_context *context,
	publisher_status status, publisher_error *error)
{
	for (size_t i = 0; i < context->archive_count; ++i) {
		publisher_status closed = pl_archive_source_close(
			&context->archives[i].source,
			status == PUBLISHER_OK ? error : NULL);
		if (status == PUBLISHER_OK)
			status = closed;
	}
	free(context->archives);
	context->archives = NULL;
	context->archive_count = context->archive_capacity = 0;
	return status;
}

static publisher_status saved_payload(install_context *context,
	const pl_record *record, FILE **payload, FILE **header,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	if (!has_stored_representation(record))
		return PUBLISHER_NOT_FOUND;
	const publisher_file_info *info =
		publisher_version_info(record->version);
	const char *path = record_path(context->saved, record);
	if (!strings_has(&context->saved.owned, path))
		return PUBLISHER_NOT_FOUND;
	int kind = 0;
	publisher_status status = inspect_path(context, path, &kind, error);
	if (status != PUBLISHER_OK || kind != 1)
		return status == PUBLISHER_OK ? PUBLISHER_NOT_FOUND : status;
	if (record->archive) {
		const auto *archive = cached_source(context, path);
		if (archive) {
			if (archive->source)
				return pl_archive_source_extract(
					archive->source, info, payload, header,
					progress, state, error);
			if (error && archive->error.status != PUBLISHER_OK)
				*error = archive->error;
			return archive->status;
		}
		return pl_archive_extract(context->install, path,
			info, payload, header, progress, state, error);
	}
	return verify_loose(context->install, path, record, progress, state,
		payload, error, LOOSE_SNAPSHOT);
}

static publisher_status reuse_stored(install_context *context,
	const pl_archive_file *file, FILE **payload, FILE **header,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	const publisher_file_info *info = file->info;
	*payload = NULL;
	if (header)
		*header = NULL;
	const pl_record *source = NULL;
	const pl_record *loose = NULL;
	FILE *old_header = NULL;
	size_t first = first_record(context, info->version);
	for (size_t i = first; i < context->saved.count; ++i) {
		const pl_record *record = context->index[i];
		if (strcmp(publisher_version_info(record->version)->version,
				info->version))
			break;
		/* Prefer the exact archive copy when a header is needed. */
		if (header && info->header_size && !record->archive) {
			loose = record;
			continue;
		}
		publisher_status status = saved_payload(context, record,
			payload, &old_header, progress, state, error);
		if (status == PUBLISHER_OK) {
			source = record;
			break;
		}
		if (status != PUBLISHER_NOT_FOUND &&
			status != PUBLISHER_INTEGRITY)
			return status;
		px_clear(error);
	}
	if (!source && loose) {
		publisher_status status = saved_payload(context, loose,
			payload, &old_header, progress, state, error);
		if (status == PUBLISHER_OK)
			source = loose;
		else if (status != PUBLISHER_NOT_FOUND &&
			status != PUBLISHER_INTEGRITY)
			return status;
		else
			px_clear(error);
	}
	/* A different descriptor can still name the same stored bytes. */
	size_t lower = first_object(context, info->sha256);
	for (size_t i = lower; !source && i < context->saved.count; ++i) {
		const pl_record *record = context->objects[i];
		const publisher_file_info *old =
			publisher_version_info(record->version);
		if (strcmp(old->sha256, info->sha256))
			break;
		if (!strcmp(old->version, info->version) ||
			old->stored_size != info->stored_size ||
			old->encoding != info->encoding ||
			old->size != info->size ||
			strcmp(old->logical_md5, info->logical_md5) ||
			strcmp(old->logical_sha256, info->logical_sha256))
			continue;
		publisher_status status = saved_payload(context, record,
			payload, &old_header, progress, state, error);
		if (status == PUBLISHER_OK) {
			source = record;
			break;
		}
		if (status != PUBLISHER_NOT_FOUND &&
			status != PUBLISHER_INTEGRITY)
			return status;
		px_clear(error);
	}
	if (!source)
		return PUBLISHER_NOT_FOUND;
	if (header && source->archive &&
		!strcmp(publisher_version_info(source->version)->version,
			info->version)) {
		*header = old_header;
		return PUBLISHER_OK;
	}
	if (old_header)
		fclose(old_header);
	return PUBLISHER_OK;
}

static pl_verified_destination *inventory_destination(
	const install_context *context, const char *path)
{
	size_t low = 0, high = context->saved.verified_count;
	while (low < high) {
		size_t middle = low + (high - low) / 2;
		auto *verified = &context->saved.verified[middle];
		int order = strcmp(path, verified->path);
		if (!order)
			return verified;
		if (order < 0)
			high = middle;
		else
			low = middle + 1;
	}
	return NULL;
}

static pl_verified_destination *saved_destination(
	const install_context *context, const char *path)
{
	return context->options->repair || context->saved.incomplete ? NULL :
		inventory_destination(context, path);
}

static const archive_observation *saved_verification(
	const install_context *context, const char *path)
{
	const auto *saved = saved_destination(context, path);
	return saved ? &saved->file : NULL;
}

static bool previously_verified(install_context *context, const char *version,
	const char *archive)
{
	for (size_t i = first_record(context, version);
		i < context->saved.count; ++i) {
		const pl_record *saved = context->index[i];
		if (strcmp(publisher_version_info(saved->version)->version,
				version))
			break;
		if (saved->archive && archive) {
			if (!strcmp(record_path(context->saved, saved), archive))
				return true;
		} else if (!saved->archive && !archive) {
			return true;
		}
	}
	return false;
}

static void index_archive_membership(install_context *context)
{
	const auto *release = publisher_release_info_get(context->saved.release);
	if (!release || !context->saved.verified_count)
		return;

	for (size_t i = 0; i < release->archive_count; ++i) {
		const char *path = pl_destination_path(&context->saved,
			release->archives[i]);
		auto *saved = inventory_destination(context, path);
		if (saved)
			saved->is_archive = true;
	}
	if (!context->reuse_staged_verification || context->options->repair)
		return;
	/* Both manifest readers keep entries in contiguous archive groups. */
	for (size_t i = 0; i < release->entry_count;) {
		const char *archive = release->entries[i].archive;
		size_t end = i + 1;
		while (end < release->entry_count &&
		       release->entries[end].archive == archive)
			++end;
		auto *saved = archive ? saved_destination(context,
			pl_destination_path(&context->saved, archive)) : NULL;
		if (saved)
			saved->member_count += end - i;
		i = end;
	}
}

static bool same_archive_membership(install_context *context,
	const destination *dest, const pl_verified_destination *saved)
{
	if (dest->count != saved->member_count)
		return false;
	for (size_t i = 0; i < dest->count; ++i)
		if (!previously_verified(context, dest->files[i].info->version,
				dest->path))
			return false;
	return true;
}

/* A null observation invalidates trust for all entries at this path. */
static void mark_entry_verification(install_context *context,
	destination *dest, const archive_observation *observed)
{
	const auto *saved = observed ?
		saved_verification(context, dest->path) : NULL;
	bool matching = saved && same_archive(observed, saved);
	for (size_t i = 0; i < dest->count; ++i) {
		auto *file = &dest->files[i];
		file->payload_verified = matching &&
			previously_verified(context, file->info->version,
				dest->path);
	}
}

static publisher_status verify_destination(
	install_context *context, destination *dest, publisher_error *error,
	bool parallel_archive = false)
{
	archive_observation observed = {};
	publisher_status status = observe_archive(context->install, dest->path,
		&observed, error);
	if (status != PUBLISHER_OK ||
		same_archive(&observed, &dest->verified_file))
		return status;
	const auto *options = context->options;
	if (dest->archive) {
		if (!dest->activated && !dest->edit)
			mark_entry_verification(context, dest, &observed);
		else if ((!dest->edit && !dest->checkpoint_base_verified &&
			  !dest->fresh_stage_verified) ||
			(dest->edit && dest->edit->rebuild) ||
			!same_archive(&observed, &dest->published_file))
			mark_entry_verification(context, dest, NULL);
		size_t jobs = options->jobs ? options->jobs :
			(size_t)PL_DEFAULT_JOBS;
		status = pl_archive_verify(context->install, dest->path,
			dest->files, dest->count, options->progress,
			options->state, error, parallel_archive ? jobs : 1);
	} else {
		const auto *saved = saved_verification(context, dest->path);
		const auto *version = dest->files[0].info->version;
		bool fresh = dest->activated && dest->fresh_stage_verified &&
			same_archive(&observed, &dest->published_file);
		if (!fresh && (!saved || !same_archive(&observed, saved) ||
			       !previously_verified(context, version, NULL))) {
			FILE *file = NULL;
			status = verify_loose(context->install, dest->path, dest->loose,
				options->progress, options->state, &file,
				error);
			if (file)
				fclose(file);
		}
	}
	archive_observation current = {};
	if (status == PUBLISHER_OK)
		status = observe_archive(context->install, dest->path, &current,
			error);
	if (status == PUBLISHER_OK &&
		!same_archive(&observed, &current))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Destination changed during verification");
	if (status == PUBLISHER_OK)
		dest->verified_file = current;
	return status;
}

/* Commit only observations that still match the verified destination. */
static publisher_status record_verified_destinations(install_context *context,
	publisher_error *error)
{
	auto *inventory = &context->target;
	/* Recovery can reload observations saved before final publication. */
	for (size_t i = 0; i < inventory->verified_count; ++i)
		free(inventory->verified[i].path);
	free(inventory->verified);
	inventory->verified = NULL;
	inventory->verified_count = 0;
	if (!context->count)
		return PUBLISHER_OK;
	if (context->count > SIZE_MAX / sizeof(*inventory->verified))
		return px_fail(error, PUBLISHER_MEMORY,
			"Too many verified destinations");
	inventory->verified = (pl_verified_destination *)calloc(context->count,
		sizeof(*inventory->verified));
	if (!inventory->verified)
		return px_fail(error, PUBLISHER_MEMORY,
			"Verification inventory allocation failed");
	for (size_t i = 0; i < context->count; ++i) {
		const auto *dest = &context->destinations[i];
		archive_observation current = {};
		publisher_status status = observe_archive(context->install,
			dest->path, &current, error);
		if (status != PUBLISHER_OK)
			return status;
		if (!same_archive(&current, &dest->verified_file))
			return px_fail(error, PUBLISHER_CONFLICT,
				"Verified destination changed");
		if (!current.times[2] && !current.times[3])
			continue;
		size_t index = inventory->verified_count;
		auto *verified = &inventory->verified[index];
		verified->path = px_strdup(dest->path);
		if (!verified->path)
			return px_fail(error, PUBLISHER_MEMORY,
				"Verification path allocation failed");
		verified->file = current;
		++inventory->verified_count;
	}
	return PUBLISHER_OK;
}

static publisher_status stage_loose(
	install_context *context, destination *dest, FILE *payload,
	publisher_progress_fn progress, void *state, publisher_error *error,
	px_payload_read_fn read = NULL, void *reader = NULL)
{
	const pl_archive_file *file = &dest->files[0];
	FILE *output = NULL;
	publisher_status status = pl_fs_write(context->private_fs,
		dest->staged, 1, &output, error);
	if (status == PUBLISHER_OK) {
		status = read ? px_decode_payload_reader(read, reader,
			file->info, output, progress, state, error) :
			px_decode_payload(payload, file->info, output,
				progress, state, error);
	}
	if (status == PUBLISHER_OK)
		status = pl_file_flush(output, error);
	if (output && fclose(output) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close staged loose destination");
	if (output && read && status != PUBLISHER_OK) {
		publisher_error cleanup = {};
		publisher_status removed = pl_fs_remove(context->private_fs,
			dest->staged, 0, &cleanup);
		if (removed != PUBLISHER_OK && status == PUBLISHER_NOT_FOUND) {
			status = removed;
			if (error)
				*error = cleanup;
		}
	}
	return status;
}

/* The coordinator owns routes and dependency counts. Workers execute
	* one transfer or a bounded batch of ready entries at a time. */
enum range_state {
	RANGE_PLANNED, RANGE_RUNNING, RANGE_READY, RANGE_EVICTED, RANGE_DONE
};

struct planned_range;

struct planned_object {
	pl_fetch_route route;
	planned_range *job;
	size_t users;
	bool verify_slice;
	bool demanded;
};

struct planned_entry {
	const pl_archive_file *file;
	planned_object *payload;
	planned_object *header;
	const pl_record *local;
	pl_archive_source *local_archive;
	unsigned char *local_header;
	uint32_t local_slot;
#ifdef PL_PIGGLE_SESSION
	size_t pigg_index;
#endif
	bool reuse;
	bool opaque;
	bool stream;
	bool replace;
	bool stream_to_loose;
	pl_fetch_route stream_route;
};

enum stage_step { STAGED_ENTRY, NEED_PAYLOAD, NEED_HEADER, NEXT_STREAM_ROUTE };

struct planned_destination {
	install_context *context;
	struct staging_plan *plan;
	destination *target;
	planned_entry *entries;
	size_t count;
	size_t next;
	size_t prefetch;
	size_t ready;
	size_t completed;
	bool busy;
	bool finished;
	stage_step result;
	pl_archive_stage *builder;
	pl_fetch_window *loose_window;
#ifdef PL_PIGGLE_SESSION
	pl_archive_session *session;
	uint64_t partial;
	bool fresh_session;
	bool fresh_base;
#endif
};

struct planned_range {
	pl_fetch_range *span;
	pl_fs *stage;
	unsigned char *memory;
	range_state state;
	size_t users;
	size_t order;
	char path[64];
	bool early;
	bool adopted;
	bool spilled;
	planned_range *adjacent;
	planned_range *stream_owner;
	planned_range *stream_front;
	px_http_range_reader *stream_reader;
	uint64_t stream_size;
};

struct range_batch {
	range_batch *next;
	pl_fetch_range *spans;
	planned_range *jobs;
	size_t count;
};

struct staging_plan {
	install_context *context;
	planned_destination *destinations;
	planned_entry *entries;
	size_t entry_count;
	planned_object *objects;
	size_t object_count;
	const pl_fetch_route **demand;
	size_t demand_count;
	size_t pending;
	size_t next_range;
	size_t next_destination;
	uint64_t read_ahead;
	uint64_t budget;
	uint64_t spilled_bytes;
	uint64_t staged_since_checkpoint;
	uint64_t reserved_disk;
	range_batch *ranges;
	range_batch *last_batch;
	range_batch *early;
	pl_fetch_route *early_routes;
	pl_pool *pool;
	pl_fetch_window loose_windows[PL_MAX_JOBS];
	bool stream_http;
	uint64_t stream_long_limit;
};

struct object_ref {
	const char *digest;
	uint64_t size;
	planned_object **entry;
};

static int compare_refs(const void *a, const void *b)
{
	return strcmp(((const object_ref *)a)->digest,
		((const object_ref *)b)->digest);
}

static planned_object *planned(const pl_fetch_route *route)
{
	/* The route is the first member of its owning planned object. */
	return (planned_object *)route;
}

static bool possible_archive_payload(install_context *context,
	const char *path, const publisher_file_info *info)
{
	const auto *archive = prepare_archive(context, path);
	if (!archive)
		return true;
	publisher_status status = archive->source ?
		pl_archive_source_probe(archive->source, info, NULL) :
		archive->status;
	/* Leave other failures to the ordered worker lookup. */
	return status != PUBLISHER_NOT_FOUND && status != PUBLISHER_INTEGRITY;
}

static const pl_record *local_candidate(install_context *context,
	const publisher_file_info *info, bool *rejected)
{
	const pl_record *loose = NULL;
	for (size_t i = first_record(context, info->version);
		i < context->saved.count; ++i) {
		const pl_record *saved = context->index[i];
		const auto *old = publisher_version_info(saved->version);
		if (strcmp(old->version, info->version))
			break;
		if (!has_stored_representation(saved))
			continue;
		if (!saved->archive) {
			loose = saved;
		} else if (possible_archive_payload(context,
			record_path(context->saved, saved), old)) {
			return saved;
		}
	}
	if (loose)
		return loose;

	size_t first = first_object(context, info->sha256);
	if (first == context->saved.count ||
	    context->objects[first]->object_sources_missing)
		return NULL;
	size_t i = first;
	for (; i < context->saved.count; ++i) {
		const pl_record *saved = context->objects[i];
		const auto *old = publisher_version_info(saved->version);
		if (strcmp(old->sha256, info->sha256))
			break;
		*rejected |= saved->bad_payload;
		if (!strcmp(old->version, info->version) ||
			!has_stored_representation(saved) ||
			old->stored_size != info->stored_size ||
			old->encoding != info->encoding ||
			old->size != info->size ||
			strcmp(old->logical_md5, info->logical_md5) ||
			strcmp(old->logical_sha256, info->logical_sha256))
			continue;
		if (!saved->archive || possible_archive_payload(context,
			record_path(context->saved, saved), old))
			return saved;
	}
	/* Many names can share the same bytes in a deleted archive.
	 * Cache only missing physical sources, independent of the
	 * representation or header that the next caller may need. */
	if (i - first > 1) {
		for (size_t n = first; n < i; ++n) {
			const auto *saved = context->objects[n];
			const auto *archive = saved->archive ?
				cached_source(context,
					record_path(context->saved, saved)) : NULL;
			if (!archive || archive->status != PUBLISHER_NOT_FOUND)
				return NULL;
		}
		context->objects[first]->object_sources_missing = true;
	}
	return NULL;
}

static publisher_status select_local_candidate(install_context *context,
	const publisher_file_info *info, const pl_record **out,
	publisher_error *error)
{
	bool rejected = false;
	*out = local_candidate(context, info, &rejected);
	if (*out || !rejected)
		return PUBLISHER_OK;
	pl_fetch_route route = {};
	if (!context->provider_unavailable) {
		auto status = pl_packed_resolve(context->packed, info->sha256,
			info->stored_size, 0, &route, error);
		if (status == PUBLISHER_CANCELLED || status == PUBLISHER_MEMORY)
			return status;
		if (status == PUBLISHER_OK && route.pack)
			return PUBLISHER_OK;
		context->provider_unavailable = status != PUBLISHER_OK &&
			status != PUBLISHER_NOT_FOUND;
	}
	/* Only a packed route can batch replacements. Try verified local
	 * data if the route is absent or loose. An unavailable catalog also
	 * disables speculation for other objects, avoiding repeated opens. */
	for (size_t i = first_object(context, info->sha256);
	     i < context->saved.count; ++i) {
		auto *saved = context->objects[i];
		const auto *old = publisher_version_info(saved->version);
		if (strcmp(old->sha256, info->sha256))
			break;
		saved->bad_payload = false;
	}
	px_clear(error);
	*out = local_candidate(context, info, &rejected);
	return PUBLISHER_OK;
}

static publisher_status plan_memory(publisher_error *error)
{
	return px_fail(error, PUBLISHER_MEMORY, "Cannot allocate install plan");
}

static size_t stage_workers(const install_context *context)
{
	const size_t jobs = context->options->jobs;
	return jobs ? jobs : (size_t)PL_DEFAULT_JOBS;
}

static uint64_t staging_sync_interval(const install_context *context)
{
	return (stage_workers(context) == 1 ? 2u : 3u) * PL_STAGED_SPAN_LIMIT;
}

static void init_range(staging_plan *plan, range_batch *batch, size_t index)
{
	auto *job = &batch->jobs[index];
	if (index + 1 < batch->count)
		job->adjacent = job + 1;
	job->span = &batch->spans[index];
	job->stage = plan->context->private_fs;
	job->order = plan->next_range++;
	snprintf(job->path, sizeof(job->path), "stage/range-%zu", job->order);
}

static void free_range_batch(range_batch *batch)
{
	for (size_t i = 0; batch->jobs && i < batch->count; ++i) {
		px_http_range_close(&batch->jobs[i].stream_reader);
		free(batch->jobs[i].memory);
	}
	pl_packed_ranges_free(&batch->spans, batch->count);
	free(batch->jobs);
	free(batch);
}

static int compare_route_digests(const void *a, const void *b)
{
	const auto *left = *(const pl_fetch_route *const *)a;
	const auto *right = *(const pl_fetch_route *const *)b;
	return strcmp(left->digest, right->digest);
}

#ifdef PL_PIGGLE_SESSION
static size_t first_pigg_entry(const install_context *context,
	const char *name)
{
	size_t low = 0, high = context->pigg_entry_count;
	while (low < high) {
		size_t middle = low + (high - low) / 2;
		if (strcmp(context->pigg_entries[middle].name, name) < 0)
			low = middle + 1;
		else
			high = middle;
	}
	return low;
}

static size_t next_pigg_entry(const install_context *context,
	const publisher_file_info *info, size_t start)
{
	for (size_t i = start; i < context->pigg_entry_count; ++i) {
		const auto &entry = context->pigg_entries[i];
		if (strcmp(entry.name, info->name))
			break;
		bool encoding_matches = info->encoding == PUBLISHER_RAW ||
			(entry.compressed_size &&
			 entry.compressed_size == info->stored_size);
		if (entry.size == info->size && encoding_matches)
			return i;
	}
	return context->pigg_entry_count;
}
#endif

/* Candidate selection uses only pinned catalogs and digests known to be
 * absent from the old inventory. The final plan owns reuse and routing.
 */
static void prepare_early_ranges(staging_plan *plan)
{
	const size_t limit = 4096;
	auto *context = plan->context;
	if (!context->saved.count || context->saved.incomplete ||
	    context->options->repair || context->target_resolved ||
	    pl_transaction_committed(context->transaction) ||
	    pl_transaction_operation_count(context->transaction) ||
	    !pl_packed_has_cached_http(context->packed))
		return;
	size_t capacity = context->target.count < limit ?
		context->target.count : limit;
	if (!capacity)
		return;
	pl_fetch_route *routes = (pl_fetch_route *)calloc(capacity,
		sizeof(*routes));
	const pl_fetch_route **refs = (const pl_fetch_route **)malloc(
		capacity * sizeof(*refs));
	if (!routes || !refs) {
		free(routes);
		free(refs);
		return;
	}
	size_t count = 0, attempts = 0;
	for (size_t i = 0; i < context->target.count && attempts < capacity;
	     ++i) {
		if (context->target.records[i].retained_version)
			continue;
		const auto *info = publisher_version_info(
			context->target.records[i].version);
		if (!info->stored_size ||
		    info->stored_size > PL_STAGED_SPAN_LIMIT)
			continue;
#ifdef PL_PIGGLE_SESSION
		if (context->target.records[i].archive &&
		    next_pigg_entry(context, info, first_pigg_entry(context,
			    info->name)) < context->pigg_entry_count)
			continue;
#endif
		size_t index = first_object(context, info->sha256);
		if (index < context->saved.count) {
			const auto *saved = publisher_version_info(
				context->objects[index]->version);
			if (!strcmp(saved->sha256, info->sha256))
				continue;
		}
		++attempts;
		if (pl_packed_cached_http_route(context->packed, info->sha256,
			info->stored_size, &routes[count])) {
			refs[count] = &routes[count];
			++count;
		}
	}
	qsort(refs, count, sizeof(*refs), compare_route_digests);
	size_t unique = 0;
	for (size_t i = 0; i < count; ++i)
		if (!i || strcmp(refs[i - 1]->digest, refs[i]->digest))
			refs[unique++] = refs[i];
	auto *batch = unique ? (range_batch *)calloc(1, sizeof(range_batch)) :
		NULL;
	publisher_status status = PUBLISHER_OK;
	if (batch)
		status = pl_packed_ranges(refs, unique, &batch->spans,
			&batch->count, NULL, false);
	free(refs);
	if (batch && status == PUBLISHER_OK) {
		size_t workers = stage_workers(context);
		uint64_t space = plan->budget / 2;
		size_t count = 0;
		while (count < batch->count && count < workers &&
		       batch->spans[count].size <= space)
			space -= batch->spans[count++].size;
		batch->count = count;
		batch->jobs = (planned_range *)calloc(batch->count,
			sizeof(*batch->jobs));
		if (batch->jobs && pl_pool_open(workers, &plan->pool, NULL) ==
		    PUBLISHER_OK) {
			plan->early = batch;
			plan->early_routes = routes;
			return;
		}
	}
	if (batch)
		free_range_batch(batch);
	free(routes);
}

static publisher_status range_step(void *opaque,
	publisher_progress_fn progress, void *state, publisher_error *error);

static void start_early_ranges(staging_plan *plan)
{
	/* Speculation was limited to half of the read-ahead budget. */
	for (size_t i = 0; i < plan->early->count; ++i) {
		init_range(plan, plan->early, i);
		auto *job = &plan->early->jobs[i];
		job->state = RANGE_RUNNING;
		job->early = true;
		plan->read_ahead += job->span->size;
		pl_pool_submit(plan->pool, i, range_step, job);
	}
}

static publisher_status clear_early_staging(staging_plan *plan,
	publisher_error *error)
{
	pl_pool_close(&plan->pool);
	publisher_status status = PUBLISHER_OK;
	for (size_t i = 0; plan->early && i < plan->early->count; ++i) {
		const auto *job = &plan->early->jobs[i];
		if (!*job->path || job->memory)
			continue;
		publisher_status removed = pl_fs_remove(job->stage, job->path,
			0, status == PUBLISHER_OK ? error : NULL);
		if (status == PUBLISHER_OK)
			status = removed;
	}
	return status;
}

#ifdef PL_PIGGLE_SESSION
/* Drop the batch before the authoritative range plan can borrow it. */
static publisher_status drop_early_ranges(staging_plan *plan,
	publisher_error *error)
{
	publisher_status status = clear_early_staging(plan, error);
	free_range_batch(plan->early);
	free(plan->early_routes);
	plan->early = NULL;
	plan->early_routes = NULL;
	plan->read_ahead = 0;
	return status;
}
#endif

static bool early_has_object(const pl_fetch_range *span,
	const pl_fetch_route *route)
{
	if (route->provider != span->provider || route->pack != span->pack ||
	    route->offset < span->offset ||
	    route->offset - span->offset >= span->size)
		return false;
	size_t lower = 0, upper = span->count;
	while (lower < upper) {
		size_t mid = lower + (upper - lower) / 2;
		if (span->objects[mid]->offset < route->offset)
			lower = mid + 1;
		else
			upper = mid;
	}
	for (; lower < span->count; ++lower) {
		const auto *candidate = span->objects[lower];
		if (candidate->offset != route->offset)
			break;
		if (candidate->size == route->size &&
		    !strcmp(candidate->digest, route->digest))
			return true;
	}
	return false;
}

static void adopt_early_ranges(staging_plan *plan)
{
	if (!plan->early)
		return;
	plan->ranges = plan->last_batch = plan->early;
	size_t remaining = 0;
	for (size_t i = 0; i < plan->demand_count; ++i) {
		const auto *route = plan->demand[i];
		auto *object = planned(route);
		for (size_t j = 0; j < plan->early->count; ++j) {
			auto *job = &plan->early->jobs[j];
			if (!early_has_object(job->span, route))
				continue;
			object->job = job;
			object->demanded = false;
			++job->users;
			job->adopted = true;
			break;
		}
		if (!object->job)
			plan->demand[remaining++] = route;
	}
	plan->demand_count = remaining;
}

static publisher_status demand_object(staging_plan *plan,
	planned_object *object, size_t first, publisher_error *error)
{
	if (object->job || object->demanded)
		return PUBLISHER_OK;
	publisher_status status = PUBLISHER_OK;
	if (!object->route.root)
		status = pl_packed_resolve(plan->context->packed,
			object->route.digest, object->route.size, first,
			&object->route, error);
	if (status == PUBLISHER_OK) {
		plan->demand[plan->demand_count++] = &object->route;
		object->demanded = true;
	}
	return status;
}

static publisher_status demand_stream(staging_plan *plan,
	planned_entry *entry, size_t first, publisher_error *error)
{
	const auto &route = entry->payload->route;
	return pl_packed_resolve(plan->context->packed, route.digest,
		route.size, first, &entry->stream_route, error);
}

static publisher_status plan_ranges(staging_plan *plan, publisher_error *error)
{
	if (!plan->demand_count)
		return PUBLISHER_OK;
	range_batch *batch = (range_batch *)calloc(1, sizeof(*batch));
	if (!batch)
		return plan_memory(error);
	if (plan->last_batch)
		plan->last_batch->next = batch;
	else
		plan->ranges = batch;
	plan->last_batch = batch;
	/* Keep adopted gaps excluded after their staging files are released. */
	const pl_fetch_range *occupied[PL_MAX_JOBS];
	size_t occupied_count = 0;
	for (size_t i = 0; plan->early && i < plan->early->count; ++i) {
		const auto &job = plan->early->jobs[i];
		if (job.adopted)
			occupied[occupied_count++] = job.span;
	}
	publisher_status status = pl_packed_ranges(plan->demand,
		plan->demand_count, &batch->spans, &batch->count, error,
		!plan->stream_http || plan->stream_long_limit, occupied,
		occupied_count);
	plan->demand_count = 0;
	if (status != PUBLISHER_OK)
		return status;
	batch->jobs = (planned_range *)calloc(batch->count,
		sizeof(*batch->jobs));
	if (batch->count && !batch->jobs)
		return plan_memory(error);
	for (size_t i = 0; i < batch->count; ++i) {
		init_range(plan, batch, i);
		auto *job = &batch->jobs[i];
		for (size_t j = 0; j < job->span->count; ++j) {
			auto *object = planned(job->span->objects[j]);
			object->job = job;
			object->demanded = false;
			job->users += object->users != 0;
		}
	}
	return PUBLISHER_OK;
}

static publisher_status bind_objects(staging_plan *plan, object_ref *refs,
	size_t count, publisher_error *error)
{
	if (count > 1)
		qsort(refs, count, sizeof(*refs), compare_refs);
	planned_object *object = plan->objects;
	for (size_t i = 0; i < count; ++i) {
		const auto &ref = refs[i];
		if (i && strcmp(refs[i - 1].digest, ref.digest))
			++object;
		if (!object->users) {
			object->route.digest = ref.digest;
			object->route.size = ref.size;
		}
		if (ref.size != object->route.size)
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Conflicting lengths for a stored object");
		++object->users;
		*ref.entry = object;
	}
	plan->object_count = count ? (size_t)(object - plan->objects) + 1 : 0;
	return PUBLISHER_OK;
}

static int compare_entries(const void *left, const void *right)
{
	const auto *a = (const planned_entry *)left;
	const auto *b = (const planned_entry *)right;
	size_t x = a->reuse ? 0 : a->payload->job->order + 1;
	size_t y = b->reuse ? 0 : b->payload->job->order + 1;
	if (x != y)
		return x < y ? -1 : 1;
	return strcmp(a->file->info->name, b->file->info->name);
}

static bool available_disk(const char *path, uint64_t *available)
{
#ifdef _WIN32
	wchar_t *root = native_path(path);
	ULARGE_INTEGER space = {};
	bool observed = root && GetDiskFreeSpaceExW(root, &space, NULL, NULL);
	free(root);
	*available = space.QuadPart;
	return observed;
#else
	struct statvfs space = {};
	if (statvfs(path, &space))
		return false;
	if (space.f_frsize && space.f_bavail > UINT64_MAX / space.f_frsize)
		*available = UINT64_MAX;
	else
		*available = (uint64_t)space.f_bavail * space.f_frsize;
	return true;
#endif
}

static bool observed_single_file(const archive_observation &file)
{
	return file.identity[0] && file.links == 1 &&
		(file.times[2] || file.times[3]);
}

publisher_status pl_check_archive_space(const char *path, uint64_t reserved,
	uint64_t growth, uint64_t metadata, uint64_t available, bool retry,
	publisher_error *error)
{
	if (reserved <= available && growth <= available - reserved &&
	    metadata <= available - reserved - growth)
		return PUBLISHER_OK;
	if (px_logging()) {
		publisher_diagnostic event = {};
		event.level = retry ? "warning" : "error";
		event.operation = "check_archive_space";
		event.reason = "insufficient_space";
		event.domain = "publisher";
		event.status = PUBLISHER_CAPACITY;
		event.available_bytes = available;
		event.required_bytes = growth > UINT64_MAX - reserved ||
			metadata > UINT64_MAX - reserved - growth ?
			UINT64_MAX : reserved + growth + metadata;
		px_diagnostic_location(path, event.location);
		px_deliver(&event);
	}
	return px_fail(error, PUBLISHER_CAPACITY,
		"Insufficient space for planned HOGG update");
}

#ifdef PL_PIGGLE_SESSION
static int compare_session_entries(const void *left, const void *right)
{
	auto *a = (const planned_entry *)left;
	auto *b = (const planned_entry *)right;
	return strcmp(a->file->info->name, b->file->info->name);
}

static publisher_status check_session_space(planned_destination *job,
	publisher_error *error)
{
	uint64_t growth = 0, relocated = 0, metadata = 0;
	publisher_status status = pl_archive_session_measure(job->session,
		&growth, &relocated, &metadata, error);
	if (status != PUBLISHER_OK)
		return status;
	const auto &op = job->target->checkpoint;
	auto *fs = *op.staged ? job->context->private_fs :
		job->context->install;
	const char *path = *op.staged ? op.staged : op.path;
	int kind = 0;
	uint64_t current = 0;
	status = pl_fs_stat(fs, path, &kind, &current, error);
	if (status != PUBLISHER_OK)
		return status;
	uint64_t original = strtoumax(*op.staged ? op.stamp : op.old_stamp,
		NULL, 10);
	if (current > original) {
		uint64_t materialized = current - original;
		growth = materialized < growth ? growth - materialized : 0;
	}
	uint64_t available = 0;
	bool observed = available_disk(pl_fs_path(job->context->install),
		&available);
	auto *plan = job->plan;
	if (observed) {
		status = pl_check_archive_space(path, plan->reserved_disk,
			growth, metadata, available, plan->early != NULL, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	if (growth <= UINT64_MAX - metadata &&
	    plan->reserved_disk <= UINT64_MAX - growth - metadata)
		plan->reserved_disk += growth + metadata;
	if (!relocated)
		return PUBLISHER_OK;
	if (job->context->options->repair)
		job->fresh_base = false;
	return px_progress(job->context->options->progress,
		job->context->options->state, "archive-growth", op.path, 0,
		relocated, error);
}

/* Keep the preflight observation across downloads and progress callbacks.
 * Only Piggle's own payload writes and prepare may advance the stamp. */
static void observe_repair_write(void *state, bool after)
{
	auto *job = (planned_destination *)state;
	if (!job->fresh_base)
		return;
	auto *dest = job->target;
	archive_observation current = {};
	if (observe_archive(job->context->install, dest->path, &current,
			NULL) != PUBLISHER_OK ||
	    !observed_single_file(current) ||
	    strcmp(current.identity, dest->edit->old.identity) ||
	    (!after && !same_archive(&current, &dest->prepared_file)))
		job->fresh_base = false;
	else if (after)
		dest->prepared_file = current;
}

static publisher_status open_session_job(planned_destination *job,
	publisher_error *error)
{
	const auto *dest = job->target;
	auto *writes = (pl_archive_write *)calloc(job->count,
		sizeof(pl_archive_write));
	if (job->count && !writes)
		return plan_memory(error);
	if (job->count > 1)
		qsort(job->entries, job->count, sizeof(*job->entries),
			compare_session_entries);
	for (size_t i = 0; i < job->count; ++i)
		writes[i] = {job->entries[i].file, job->entries[i].replace};
	publisher_status status = reserve_archive(job->context, job->target,
		dest->edit != NULL, error);
	if (status == PUBLISHER_OK) {
		const auto &op = dest->checkpoint;
		bool staged = *op.staged;
		auto *fs = staged ? job->context->private_fs :
			job->context->install;
		if (!staged && job->context->reuse_edit_verification) {
			archive_observation current = {};
			const auto &old = dest->edit->old;
			publisher_status observed = observe_archive(fs,
				dest->path, &current, NULL);
			job->fresh_base = (old.times[2] || old.times[3]) &&
				observed == PUBLISHER_OK &&
				same_archive(&old, &current);
			if (job->fresh_base && job->context->options->repair)
				job->target->prepared_file = current;
			if (!job->fresh_base)
				mark_entry_verification(job->context,
					job->target, NULL);
		}
		status = pl_archive_session_open(fs,
			staged ? op.staged : dest->path,
			op.prepare_id, staged ? NULL : &dest->edit->entries,
			writes, job->count,
			&job->session, &job->next, &job->partial, error,
			dest->retain_payloads);
#ifdef PL_PIGGLE_RETENTION
		if (status == PUBLISHER_UNSUPPORTED && dest->retain_payloads) {
			px_clear(error);
			status = pl_archive_session_open(fs, dest->path,
				op.prepare_id, &dest->edit->entries, writes,
				job->count, &job->session, &job->next,
				&job->partial, error);
		}
#endif
	}
	free(writes);
	if (status == PUBLISHER_OK && job->next > job->count)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Archive checkpoint exceeds update plan");
	if (status != PUBLISHER_OK)
		return status;
	bool reuse = *dest->checkpoint.staged ?
		job->context->reuse_staged_verification :
		job->context->reuse_edit_verification;
	job->fresh_session = reuse && !job->next && !job->partial;
	status = check_session_space(job, error);
	if (status == PUBLISHER_CAPACITY && job->plan->early) {
		/* Prefetch must not consume space required by the update. */
		status = drop_early_ranges(job->plan, error);
		if (status == PUBLISHER_OK) {
			px_clear(error);
			status = check_session_space(job, error);
		}
	}
	if (status == PUBLISHER_OK && job->context->options->repair &&
	    job->fresh_base && job->fresh_session)
		pl_archive_session_watch_writes(job->session,
			observe_repair_write, job);
	return status;
}

static publisher_status locate_session_source(install_context *context,
	planned_entry *entry, publisher_error *error)
{
	const char *path = record_path(context->saved, entry->local);
	if (!entry->local->archive) {
		if (!strings_has(&context->saved.owned, path))
			entry->local = NULL;
		return PUBLISHER_OK;
	}
	auto *cached = cached_source(context, path);
	if (!cached || !cached->source) {
		entry->local = NULL;
		return PUBLISHER_OK;
	}
	const auto *old = publisher_version_info(entry->local->version);
	const auto *info = entry->file->info;
	bool same_header = old->header_size && info->header_size &&
		old->header_size == info->header_size &&
		!strcmp(old->header_sha256, info->header_sha256);
	publisher_status status = pl_archive_source_locate(cached->source, old,
		&entry->local_slot, same_header ? &entry->local_header : NULL,
		error);
	if (status == PUBLISHER_OK)
		entry->local_archive = cached->source;
	else if (status == PUBLISHER_NOT_FOUND ||
		status == PUBLISHER_INTEGRITY) {
		entry->local = NULL;
		px_clear(error);
		status = PUBLISHER_OK;
	}
	return status;
}

static publisher_status add_pigg_entry(const char *name, uint64_t size,
	uint64_t compressed_size, void *state, publisher_error *error)
{
	auto *context = (install_context *)state;
	if (context->pigg_entry_count == context->pigg_entry_capacity) {
		size_t capacity = context->pigg_entry_capacity;
		if (capacity > SIZE_MAX / sizeof(pigg_entry) / 2)
			return plan_memory(error);
		capacity = capacity ? capacity * 2 : 256;
		auto *entries = (pigg_entry *)realloc(context->pigg_entries,
			capacity * sizeof(pigg_entry));
		if (!entries)
			return plan_memory(error);
		context->pigg_entries = entries;
		context->pigg_entry_capacity = capacity;
	}
	char *copy = px_strdup(name);
	if (!copy)
		return plan_memory(error);
	context->pigg_entries[context->pigg_entry_count++] =
		{copy, size, compressed_size, context->pigg_count};
	return PUBLISHER_OK;
}

static publisher_status index_pigg(install_context *context, pl_fs *root,
	const char *path, publisher_error *error)
{
	pl_archive_source *source = NULL;
	auto status = pl_archive_source_open(root, path, &source, error, true);
	if (status != PUBLISHER_OK)
		return status;
	size_t first = context->pigg_entry_count;
	status = pl_archive_source_list(source, add_pigg_entry, context, error);
	if (status == PUBLISHER_OK && context->pigg_entry_count != first) {
		size_t count = context->pigg_count;
		auto **sources = count == SIZE_MAX / sizeof(source) ? NULL :
			(pl_archive_source **)realloc(context->piggs,
				(count + 1) * sizeof(source));
		if (sources) {
			sources[count] = source;
			context->piggs = sources;
			++context->pigg_count;
			return PUBLISHER_OK;
		}
		status = plan_memory(error);
	}
	while (context->pigg_entry_count > first)
		free(context->pigg_entries[--context->pigg_entry_count].name);
	pl_archive_source_close(&source, NULL);
	return status;
}

static publisher_status scan_piggs(install_context *context, pl_fs *root,
	const char *directory, publisher_error *error)
{
	const auto *options = context->options;
	auto status = px_progress(options->progress, options->state, "legacy",
		directory, 0, 0, error);
	if (status != PUBLISHER_OK)
		return status;
	struct scan_state {
		install_context *context;
		pl_fs *root;
		const char *directory;
		publisher_error *error;
		publisher_status status;
	} scan = {context, root, directory, error, PUBLISHER_OK};
	auto visit = [](const char *name, int kind, void *data) -> int {
		auto *scan = (scan_state *)data;
		if (!*scan->directory &&
		    curl_strequal(name, pl_private_directory))
			return 1;
		const size_t size = strlen(name);
		if (kind != 2 && (kind != 1 || size < 5 ||
		    !curl_strnequal(name + size - 5, ".pigg", 5)))
			return 1;
		char *path = *scan->directory ?
			px_join(scan->directory, name) : px_strdup(name);
		if (!path) {
			scan->status = px_fail(scan->error, PUBLISHER_MEMORY,
				"Cannot allocate PIGG path");
			return 0;
		}
		auto *context = scan->context;
		if (kind == 2)
			scan->status = scan_piggs(context, scan->root, path,
				scan->error);
		else {
			auto status = index_pigg(context, scan->root, path,
				scan->error);
			if (status == PUBLISHER_MEMORY)
				scan->status = status;
			else
				px_clear(scan->error);
		}
		free(path);
		return scan->status == PUBLISHER_OK;
	};
	publisher_error listed = {};
	status = pl_fs_list(root, directory, visit, &scan, &listed);
	if (scan.status != PUBLISHER_OK)
		return scan.status;
	if (status == PUBLISHER_MEMORY && error)
		*error = listed;
	/* A directory that disappeared or cannot be read has no donors. */
	return status == PUBLISHER_MEMORY ? status : PUBLISHER_OK;
}

static int compare_pigg_entries(const void *left, const void *right)
{
	const auto *a = (const pigg_entry *)left;
	const auto *b = (const pigg_entry *)right;
	int order = strcmp(a->name, b->name);
	if (order)
		return order;
	return (a->source > b->source) - (a->source < b->source);
}

static publisher_status discover_piggs(install_context *context,
	publisher_error *error)
{
	/* Archive indexes live for one install, so removed donors disappear
	 * from the next plan. Use one scan for aliases of the selected root. */
	const char *path = context->options->legacy_install;
	auto **legacy = &context->legacy_install;
	if (path && *path) {
		publisher_error ignored = {};
		auto status = pl_fs_open_install(path, 0, legacy, &ignored);
		if (status == PUBLISHER_MEMORY) {
			if (error)
				*error = ignored;
			return status;
		}
		if (status == PUBLISHER_OK &&
		    !context->options->skip_install_piggs) {
			char donor[128], install[128];
			if (pl_fs_identity(*legacy, donor, NULL) !=
			    PUBLISHER_OK || pl_fs_identity(context->install,
			    install, NULL) != PUBLISHER_OK ||
			    !strcmp(donor, install))
				pl_fs_close(legacy);
		}
	}
	if (*legacy) {
		auto status = scan_piggs(context, *legacy, "", error);
		if (status != PUBLISHER_OK)
			return status;
	}
	auto status = context->options->skip_install_piggs ? PUBLISHER_OK :
		scan_piggs(context, context->install, "", error);
	if (status == PUBLISHER_OK && context->pigg_entry_count > 1)
		qsort(context->pigg_entries, context->pigg_entry_count,
			sizeof(*context->pigg_entries), compare_pigg_entries);
	return status;
}

static publisher_status locate_pigg(install_context *context,
	planned_entry *entry, publisher_error *error)
{
	const auto *info = entry->file->info;
	size_t start = entry->pigg_index ? entry->pigg_index :
		first_pigg_entry(context, info->name);
	for (size_t i = next_pigg_entry(context, info, start);
	     i < context->pigg_entry_count;
	     i = next_pigg_entry(context, info, i + 1)) {
		auto *source = context->piggs[context->pigg_entries[i].source];
		auto status = pl_archive_source_locate(source,
			entry->file->info, &entry->local_slot,
			&entry->local_header, error);
		if (status == PUBLISHER_OK) {
			entry->pigg_index = i + 1;
			entry->local_archive = source;
			return PUBLISHER_OK;
		}
		if (status == PUBLISHER_MEMORY)
			return status;
		px_clear(error);
	}
	entry->pigg_index = 0;
	return PUBLISHER_OK;
}
#endif

static publisher_status build_stage_plan(staging_plan *plan,
	publisher_error *error)
{
	install_context *context = plan->context;
	plan->destinations = (planned_destination *)calloc(context->count,
		sizeof(*plan->destinations));
	if (context->count && !plan->destinations)
		return plan_memory(error);
	size_t files = 0;
	bool direct_archive = false;
	for (size_t i = 0; i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		auto *job = &plan->destinations[i];
		job->context = context;
		job->plan = plan;
		job->target = dest;
		const bool in_place = dest->edit && !dest->edit->rebuild;
		job->count = in_place ? dest->edit->entries.write_count :
			dest->count;
		job->finished = dest->retained ||
			dest->checkpoint.phase >= PL_TXN_READY ||
			(in_place && !job->count && !dest->direct);
		if (!job->finished) {
			if (job->count > SIZE_MAX - files)
				return plan_memory(error);
			files += job->count;
			direct_archive |= dest->direct;
			++plan->pending;
		}
	}
	if (files > SIZE_MAX / sizeof(planned_entry) ||
	    files > SIZE_MAX / (2 * sizeof(planned_object)))
		return plan_memory(error);
	/* Leave room for concurrent fetches while shared ranges wait for
	 * later archive entries. Cap read-ahead even with more workers. */
	const size_t workers = stage_workers(context);
	if (direct_archive && workers > 2)
		plan->budget = (workers == 3 ? 5u : 7u) * PL_STAGED_SPAN_LIMIT;
	plan->entry_count = files;
	plan->entries = (planned_entry *)calloc(files, sizeof(*plan->entries));
	plan->objects = (planned_object *)calloc(files * 2,
		sizeof(*plan->objects));
	plan->demand = (const pl_fetch_route **)calloc(files * 2,
		sizeof(*plan->demand));
	object_ref *refs = (object_ref *)calloc(files * 2, sizeof(*refs));
	publisher_status status = PUBLISHER_OK;
	if (files && (!plan->entries || !plan->objects || !plan->demand ||
		      !refs))
		status = plan_memory(error);
	size_t refs_count = 0, next = 0;
#ifdef PL_PIGGLE_SESSION
	bool load_route = context->share_channels &&
		!context->options->offline &&
		context->reuse_staged_verification;
#endif
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		auto *job = &plan->destinations[i];
		if (job->finished)
			continue;
		const bool in_place = dest->edit && !dest->edit->rebuild;
		job->entries = files ? plan->entries + next : NULL;
		for (size_t j = 0; j < job->count; ++j) {
			auto *entry = &plan->entries[next++];
			entry->file = in_place
				? dest->edit->entries.writes[j].file : &dest->files[j];
			entry->replace = in_place &&
				dest->edit->entries.writes[j].replace;
			status = select_local_candidate(context,
				entry->file->info, &entry->local, error);
#ifdef PL_PIGGLE_SESSION
			if (status == PUBLISHER_OK && entry->local &&
			    (dest->direct || !dest->archive))
				status = locate_session_source(context, entry,
					error);
			if (status == PUBLISHER_OK && dest->direct &&
			    !entry->local && context->pigg_count)
				status = locate_pigg(context, entry, error);
			/* Parse the catalog before opening large HOGG sessions.
			 * A fresh pending write without a donor needs a route.
			 * Resumed sessions can already contain that payload. */
			const auto *info = entry->file->info;
			if (status == PUBLISHER_OK && load_route &&
			    dest->direct && dest->archive && !entry->local &&
			    !entry->pigg_index &&
			    info->stored_size) {
				pl_fetch_route route = {};
				status = pl_packed_resolve(context->packed,
					info->sha256, info->stored_size, 0,
					&route, error);
				load_route = false;
			}
#endif
			if (status != PUBLISHER_OK)
				break;
		}
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		auto *job = &plan->destinations[i];
		auto *dest = job->target;
		if (job->finished)
			continue;
#ifdef PL_PIGGLE_SESSION
		if (dest->direct)
			status = open_session_job(job, error);
#endif
		for (size_t j = job->next; status == PUBLISHER_OK &&
		     j < job->count; ++j) {
			auto *entry = &job->entries[j];
			const auto *info = entry->file->info;
			entry->reuse = entry->local != NULL;
			entry->stream_to_loose = !dest->archive &&
				info->stored_size > PL_STAGED_SPAN_LIMIT;
			entry->stream = entry->stream_to_loose;
			if (dest->checkpoint.kind == PL_TXN_REPLACE &&
			    dest->checkpoint.phase == PL_TXN_RESERVED)
				entry->reuse = dest->loose_offset ==
					info->stored_size;
#ifdef PL_PIGGLE_SESSION
			entry->reuse |= entry->pigg_index != 0;
			entry->stream |= dest->direct &&
				(info->stored_size > PL_STAGED_SPAN_LIMIT ||
				 (j == job->next && job->partial));
			if (entry->stream && j == job->next &&
			    info->stored_size == job->partial)
				entry->reuse = true;
#endif
			refs[refs_count++] = {info->sha256, info->stored_size,
				&entry->payload};
			if (dest->archive && info->header_size)
				refs[refs_count++] = {info->header_sha256,
					info->header_size, &entry->header};
		}
	}
	if (status == PUBLISHER_OK)
		status = bind_objects(plan, refs, refs_count, error);
	free(refs);
	size_t required = 0;
	for (size_t i = 0; status == PUBLISHER_OK && i < next; ++i) {
		const auto *entry = &plan->entries[i];
		if (entry->payload && !entry->reuse)
			plan->demand[required++] = &entry->payload->route;
	}
	if (status == PUBLISHER_OK)
		status = pl_packed_select_objects(context->packed, plan->demand,
			required, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < next; ++i) {
		auto *entry = &plan->entries[i];
		if (!entry->payload || entry->reuse)
			continue;
		if (entry->stream) {
			status = demand_stream(plan, entry, 0, error);
			continue;
		}
		if (!entry->reuse)
			status = demand_object(plan, entry->payload, 0, error);
	}
	if (status == PUBLISHER_OK) {
		adopt_early_ranges(plan);
		status = plan_ranges(plan, error);
	}
	/* Finish related entries together so a whole range can be released. */
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		auto *job = &plan->destinations[i];
		/* Reused content and resumed entries need no staging work. */
		size_t ready = job->finished ? job->target->count :
			job->target->count - job->count + job->next;
		report_install_work(context, context->work_completed + ready);
		if (!job->finished && !job->target->direct && job->count > 1)
			qsort(job->entries, job->count,
				sizeof(*job->entries), compare_entries);
	}
	return status;
}

static publisher_status read_object(pl_fs *stage, planned_object *object,
	FILE **out, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	return pl_fetch_slice_open(stage, object->job->path, object->job->span,
		&object->route, out, progress, state, error,
		object->job->memory);
}

struct entry_streams {
	FILE *payload;
	FILE *header;
};

static publisher_status take_streams(const pl_archive_file *, FILE **payload,
	FILE **header, void *state, publisher_error *)
{
	auto *streams = (entry_streams *)state;
	*payload = streams->payload;
	*header = streams->header;
	*streams = {};
	return PUBLISHER_OK;
}

static publisher_status stage_archive_entry(planned_destination *job,
	const pl_archive_file *file, entry_streams *streams, bool last,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	const destination *dest = job->target;
	publisher_status status = PUBLISHER_OK;
	if (!job->builder)
		status = pl_archive_stage_begin(job->context->private_fs,
			dest->staged, job->count, &job->builder, error);
	if (status == PUBLISHER_OK && file)
		status = pl_archive_stage_append(job->builder, file,
			take_streams, streams, progress, state, error, false);
	if (status == PUBLISHER_OK && last)
		status = pl_archive_stage_finish(&job->builder, error);
	return status;
}

#ifdef PL_PIGGLE_SESSION
static publisher_status empty_payload(void *, unsigned char *, size_t,
	size_t *length, publisher_error *)
{
	*length = 0;
	return PUBLISHER_OK;
}

static publisher_status read_session_file(void *opaque, unsigned char *bytes,
	size_t capacity, size_t *length, publisher_error *error)
{
	auto *file = (FILE *)opaque;
	*length = fread(bytes, 1, capacity, file);
	return ferror(file) ? px_fail(error, PUBLISHER_IO,
		"Cannot read installed payload") : PUBLISHER_OK;
}

static publisher_status open_local_session_reader(planned_destination *job,
	const planned_entry *entry, pl_archive_reader **out,
	publisher_error *error)
{
	const auto *local = entry->local;
	auto *dest = find_destination(job->context,
		record_path(job->context->saved, local));
	if (dest && dest->checkpoint.kind == PL_TXN_ARCHIVE &&
	    !*dest->checkpoint.staged) {
		size_t index = dest - job->context->destinations;
		auto *session = job->plan->destinations[index].session;
		if (session)
			return pl_archive_session_original_reader(session,
				entry->local_slot, job->partial, out, error);
	}
	return pl_archive_source_reader_open(entry->local_archive,
		publisher_version_info(local->version), job->partial, out,
		error);
}

static publisher_status stage_local_loose(planned_destination *job,
	const planned_entry *entry, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	pl_archive_reader *reader = NULL;
	publisher_status status = open_local_session_reader(job, entry, &reader,
		error);
	if (status == PUBLISHER_OK)
		status = stage_loose(job->context, job->target, NULL, progress,
			state, error, pl_archive_reader_read, reader);
	publisher_status closed = pl_archive_reader_close(&reader,
		status == PUBLISHER_OK ? error : NULL);
	if (status == PUBLISHER_OK)
		status = closed;
	if (status == PUBLISHER_NOT_FOUND || status == PUBLISHER_INTEGRITY) {
		px_clear(error);
		job->result = NEED_PAYLOAD;
		return PUBLISHER_OK;
	}
	return status;
}

static publisher_status stage_session_entry(planned_destination *job,
	const planned_entry *entry, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	pl_fetch_reader reader = {};
	pl_archive_reader *local_archive = NULL;
	FILE *local_file = NULL;
	px_payload_read_fn read = empty_payload;
	void *reader_state = NULL;
	const auto *file = entry->file;
	const auto *payload = entry->payload;
	uint64_t input_start = job->partial;
	publisher_status status = PUBLISHER_OK;
	pl_fs *stage = job->context->private_fs;
	if (status == PUBLISHER_OK && job->partial < file->info->stored_size) {
		if (entry->local_archive) {
			if (entry->pigg_index)
				status = pl_archive_source_reader_open(
					entry->local_archive, file->info,
					job->partial, &local_archive, error,
					entry->local_slot);
			else
				status = open_local_session_reader(job, entry,
					&local_archive, error);
			read = pl_archive_reader_read;
			reader_state = local_archive;
		} else if (entry->local) {
			const auto *old = publisher_version_info(
				entry->local->version);
			status = pl_fs_read(job->context->install, old->name,
				&local_file, error);
			if (status == PUBLISHER_OK &&
				pl_seek(local_file, job->partial, SEEK_SET))
				status = px_fail(error, PUBLISHER_IO,
					"Cannot seek installed payload");
			read = read_session_file;
			reader_state = local_file;
		} else {
			status = entry->stream ? pl_fetch_reader_open_memory(
				&entry->stream_route, job->partial,
				progress, state, job->loose_window,
				&reader, error) : pl_fetch_reader_slice(
				stage, payload->job->path,
				payload->job->span, &payload->route,
				job->partial, &reader, error,
				payload->job->memory);
			read = pl_fetch_reader_read;
			reader_state = &reader;
		}
	}
	unsigned char *header = entry->local_header;
	const bool derive_header = !header && !entry->opaque;
	if (status == PUBLISHER_OK && !header && file->info->header_size) {
		const size_t size = (size_t)file->info->header_size;
		header = (unsigned char *)malloc(size);
		if (!header)
			status = plan_memory(error);
		if (status == PUBLISHER_OK && entry->opaque) {
			const auto *object = entry->header;
			const auto *range = object->job;
			pl_fetch_reader source = {};
			status = pl_fetch_reader_slice(stage, range->path,
				range->span, &object->route, 0, &source, error,
				range->memory);
			size_t length = 0;
			if (status == PUBLISHER_OK)
				status = pl_fetch_reader_read(&source, header,
					size, &length, error);
			if (status == PUBLISHER_OK && length != size)
				status = px_fail(error, PUBLISHER_INTEGRITY,
					"Missing HOGG cached header");
			publisher_status closed = pl_fetch_reader_close(&source,
				status == PUBLISHER_OK ? error : NULL);
			if (status == PUBLISHER_OK)
				status = closed;
		}
	}
	/* Each dispatch starts with completed == 0, including retries.
	 * The session keeps the archive open across the batch and checks
	 * its directories again at checkpoint and prepare. */
	if (status == PUBLISHER_OK)
		status = pl_archive_session_append(job->session,
			(size_t)(entry - job->entries), file, read,
			reader_state, header, derive_header,
			!job->completed, job->context->options->repair,
			&job->partial, progress, state, error);
	if (local_file && fclose(local_file) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close installed payload");
	publisher_status closed = pl_archive_reader_close(&local_archive,
		status == PUBLISHER_OK ? error : NULL);
	if (status == PUBLISHER_OK)
		status = closed;
	if (header != entry->local_header)
		free(header);
	bool absent = status == PUBLISHER_NOT_FOUND &&
		reader.route.root && !reader.route.pack &&
		reader.offset == input_start;
	closed = pl_fetch_reader_close(&reader,
		status == PUBLISHER_OK ? error : NULL);
	if (status == PUBLISHER_OK)
		status = closed;
	if (absent) {
		px_clear(error);
		job->result = NEXT_STREAM_ROUTE;
		return PUBLISHER_OK;
	}
	if (status == PUBLISHER_NOT_FOUND && !entry->opaque &&
	    file->info->header_size &&
	    job->partial == file->info->stored_size) {
		px_clear(error);
		job->result = NEED_HEADER;
		return PUBLISHER_OK;
	}
	if ((entry->local || entry->pigg_index) &&
	    (status == PUBLISHER_NOT_FOUND || status == PUBLISHER_INTEGRITY ||
	     (entry->pigg_index && status == PUBLISHER_CONFLICT))) {
		px_clear(error);
		job->result = NEED_PAYLOAD;
		return PUBLISHER_OK;
	}
	return status;
}
#endif

static publisher_status stage_streamed_loose(planned_destination *job,
	const planned_entry *entry, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	if (job->target->checkpoint.kind == PL_TXN_REPLACE &&
	    job->target->checkpoint.phase == PL_TXN_RESERVED) {
		auto *dest = job->target;
		bool absent = false;
		const auto *info = entry->file->info;
		const pl_fetch_route *route =
			dest->loose_offset == info->stored_size ?
			NULL : &entry->stream_route;
		publisher_status status = pl_loose_resume(
			job->context->private_fs, dest->staged,
			dest->checkpoint.identity, dest->loose_offset, info,
			route, job->loose_window, &absent, progress, state, error);
		if (absent) {
			px_clear(error);
			job->result = NEXT_STREAM_ROUTE;
			return PUBLISHER_OK;
		}
		return status;
	}
	pl_fetch_reader reader = {};
	publisher_status status = pl_fetch_reader_open_memory(
		&entry->stream_route, 0, progress, state, job->loose_window,
		&reader, error);
	if (status == PUBLISHER_OK)
		status = stage_loose(job->context, job->target, NULL, progress,
			state, error, pl_fetch_reader_read, &reader);
	bool absent = status == PUBLISHER_NOT_FOUND &&
		!entry->stream_route.pack && reader.offset == 0;
	publisher_status closed = pl_fetch_reader_close(&reader,
		status == PUBLISHER_OK ? error : NULL);
	if (status == PUBLISHER_OK)
		status = closed;
	if (absent) {
		px_clear(error);
		job->result = NEXT_STREAM_ROUTE;
		status = PUBLISHER_OK;
	}
	return status;
}

static publisher_status stage_ranged_loose(planned_destination *job,
	const planned_entry *entry, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	const auto *payload = entry->payload;
	pl_fetch_reader reader = {};
	publisher_status status = pl_fetch_reader_slice(job->context->private_fs,
		payload->job->path, payload->job->span, &payload->route, 0,
		&reader, error, payload->job->memory);
	if (status == PUBLISHER_OK)
		status = stage_loose(job->context, job->target, NULL, progress,
			state, error, pl_fetch_reader_read, &reader);
	publisher_status closed = pl_fetch_reader_close(&reader,
		status == PUBLISHER_OK ? error : NULL);
	return status == PUBLISHER_OK ? closed : status;
}

static publisher_status stage_planned_entry(planned_destination *job,
	size_t index,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	auto *dest = job->target;
	job->result = STAGED_ENTRY;
	const auto *entry = &job->entries[index];
#ifdef PL_PIGGLE_SESSION
	if (dest->direct)
		return stage_session_entry(job, entry,
			progress, state, error);
	if (!dest->archive && entry->local_archive)
		return stage_local_loose(job, entry, progress, state, error);
#endif
	if (entry->stream_to_loose && (!entry->reuse ||
	    dest->checkpoint.phase == PL_TXN_RESERVED))
		return stage_streamed_loose(job, entry, progress, state, error);
	if (!dest->archive && !entry->reuse)
		return stage_ranged_loose(job, entry, progress, state, error);
	const auto *file = entry->file;
	pl_fs *stage = job->context->private_fs;
	entry_streams streams = {};
	publisher_status status;
	if (entry->reuse) {
		status = reuse_stored(job->context, file, &streams.payload,
			dest->archive ? &streams.header : NULL, progress,
			state, error);
		if (status == PUBLISHER_NOT_FOUND) {
			job->result = NEED_PAYLOAD;
			return PUBLISHER_OK;
		}
	} else {
		status = read_object(stage, entry->payload, &streams.payload,
			progress, state, error);
	}
	if (status == PUBLISHER_OK && dest->archive) {
		if (streams.header || entry->opaque) {
			status = px_verify_payload(streams.payload, file->info,
				progress, state, error);
			if (status == PUBLISHER_OK && !streams.header)
				status = read_object(stage, entry->header,
					&streams.header, progress, state,
					error);
		} else {
			status = px_acquire_header(NULL, 0, file->info,
				streams.payload, &streams.header, progress,
				state, error);
			if (status == PUBLISHER_NOT_FOUND) {
				job->result = NEED_HEADER;
				status = PUBLISHER_OK;
			}
		}
		if (status == PUBLISHER_OK && job->result == STAGED_ENTRY)
			status = stage_archive_entry(job, file, &streams,
				index + 1 == job->count, progress, state,
				error);
	} else if (status == PUBLISHER_OK) {
		status = stage_loose(job->context, dest, streams.payload,
			progress, state, error);
	}
	if (streams.payload)
		fclose(streams.payload);
	if (streams.header)
		fclose(streams.header);
	return status;
}

static publisher_status destination_step(void *opaque,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	auto *job = (planned_destination *)opaque;
	job->completed = 0;
	job->result = STAGED_ENTRY;
	if (job->next == job->count) {
#ifdef PL_PIGGLE_SESSION
		if (job->target->direct)
			return PUBLISHER_OK;
#endif
		return stage_archive_entry(job, NULL, NULL, true, progress,
			state, error);
	}
	while (job->completed < job->ready) {
		publisher_status status = stage_planned_entry(job,
			job->next + job->completed, progress, state, error);
		if (status != PUBLISHER_OK || job->result != STAGED_ENTRY)
			return status;
		++job->completed;
	}
	return PUBLISHER_OK;
}

static publisher_status range_step(void *opaque,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	auto *job = (planned_range *)opaque;
	/* Early ranges have no consumers while they are being staged. */
	bool verify = job->early;
	for (size_t i = 0; !verify && i < job->span->count; ++i)
		verify = planned(job->span->objects[i])->verify_slice;
	auto *owner = job->stream_owner;
	if (!owner && job->span->pack && job->span->size &&
		job->span->size <= PL_STAGED_SPAN_LIMIT) {
		job->memory = (unsigned char *)malloc((size_t)job->span->size);
		if (job->memory) {
			publisher_status status = pl_fetch_range_memory(
				job->span, job->memory, progress, state, error,
				verify);
			if (status != PUBLISHER_OK) {
				free(job->memory);
				job->memory = NULL;
			}
			return status;
		}
	}
	if (owner && !owner->stream_reader) {
		publisher_status status = pl_fetch_range_stream(owner->span,
			owner->stream_size, &owner->stream_reader, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	return pl_fetch_range_stage(job->span, job->stage, job->path, progress,
		state, error, verify, owner ? owner->stream_reader : NULL);
}

static planned_range *release_input(planned_object *object)
{
	if (!object || --object->users || !object->job)
		return NULL;
	planned_range *job = object->job;
	return --job->users == 0 ? job : NULL;
}

/* Oversized legacy inputs are written to disk. Admit them on demand and
 * reserve enough of the queue to leave one full span for a cached header. */
static uint64_t range_charge(const staging_plan *plan, uint64_t size)
{
	return size > PL_STAGED_SPAN_LIMIT ?
		plan->budget - PL_STAGED_SPAN_LIMIT : size;
}

static publisher_status discard_range(staging_plan *plan, planned_range *job,
	publisher_error *error)
{
	if (!job || job->state != RANGE_READY)
		return PUBLISHER_OK;
	job->state = RANGE_DONE;
	if (job->spilled) {
		plan->spilled_bytes -= job->span->size;
		job->spilled = false;
	} else {
		plan->read_ahead -= range_charge(plan, job->span->size);
	}
	if (job->memory) {
		free(job->memory);
		job->memory = NULL;
		return PUBLISHER_OK;
	}
	return pl_fs_remove(job->stage, job->path, 0, error);
}

static publisher_status clear_spilled_ranges(staging_plan *plan,
	publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	for (auto *batch = plan->ranges; batch && plan->spilled_bytes;
	     batch = batch->next)
		for (size_t i = 0; i < batch->count && plan->spilled_bytes;
		     ++i) {
			auto *job = &batch->jobs[i];
			if (!job->spilled)
				continue;
			publisher_status removed = discard_range(plan, job,
				status == PUBLISHER_OK ? error : NULL);
			if (status == PUBLISHER_OK)
				status = removed;
		}
	return status;
}

static publisher_status complete_destination(staging_plan *plan,
	planned_destination *job, publisher_error *error)
{
	job->busy = false;
	for (size_t i = 0; i < job->completed; ++i) {
		const auto *entry = &job->entries[job->next++];
		auto *payload = release_input(entry->payload);
		auto *header = release_input(entry->header);
		publisher_status status = discard_range(plan, payload, error);
		if (status == PUBLISHER_OK)
			status = discard_range(plan, header, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	report_install_work(plan->context,
		plan->context->work_completed + job->completed);
	if (job->next == job->count) {
		job->finished = true;
		--plan->pending;
		if (job->target->direct)
			return PUBLISHER_OK;
		publisher_status status = checkpoint_destination(plan->context,
			job->target, error);
		const auto &op = job->target->checkpoint;
		if (status == PUBLISHER_OK && *op.staged) {
			plan->staged_since_checkpoint += strtoumax(op.stamp,
				NULL, 10);
			if (plan->staged_since_checkpoint >=
			    staging_sync_interval(plan->context)) {
				status = checkpoint_staging(plan->context,
					error);
				plan->staged_since_checkpoint = 0;
			}
		}
		return status;
	}
	auto *entry = &job->entries[job->next];
	if (job->result != STAGED_ENTRY)
		job->prefetch = job->next;
	if (job->result == NEED_PAYLOAD) {
#ifdef PL_PIGGLE_SESSION
		if (entry->local || entry->pigg_index) {
			entry->local = NULL;
			entry->local_archive = NULL;
			free(entry->local_header);
			entry->local_header = NULL;
			entry->opaque = false;
			if (job->target->direct && plan->context->pigg_count) {
				auto status = locate_pigg(plan->context, entry,
					error);
				if (status != PUBLISHER_OK || entry->pigg_index)
					return status;
			}
		}
#endif
		entry->reuse = false;
		if (entry->stream)
			return demand_stream(plan, entry, 0, error);
		return demand_object(plan, entry->payload, 0, error);
	}
	if (job->result == NEXT_STREAM_ROUTE)
		return demand_stream(plan, entry,
			entry->stream_route.provider + 1, error);
	if (job->result == NEED_HEADER) {
		entry->opaque = true;
		if (job->target->direct) {
			auto *payload = release_input(entry->payload);
			entry->payload = NULL;
			entry->reuse = true;
			entry->stream = false;
			publisher_status status = discard_range(plan, payload,
				error);
			if (status != PUBLISHER_OK)
				return status;
		}
		return demand_object(plan, entry->header, 0, error);
	}
	return PUBLISHER_OK;
}

static publisher_status complete_range(staging_plan *plan, planned_range *job,
	publisher_status result, publisher_error *error)
{
	if (result == PUBLISHER_OK) {
		auto *owner = job->stream_owner;
		if (owner) {
			auto *next = job->adjacent;
			if (next && next->stream_owner == owner)
				owner->stream_front = next;
			else
				px_http_range_close(&owner->stream_reader);
		}
		job->state = RANGE_READY;
		return job->users ? PUBLISHER_OK :
			discard_range(plan, job, error);
	}
	if (result != PUBLISHER_NOT_FOUND || job->span->pack)
		return result;
	/* A loose probe can fail with genuine absence. Continue in order. */
	auto *object = planned(job->span->objects[0]);
	size_t first = object->route.provider + 1;
	job->state = RANGE_DONE;
	plan->read_ahead -= range_charge(plan, job->span->size);
	object->job = NULL;
	object->route.root = NULL;
	return object->users ? demand_object(plan, object, first, error)
		: PUBLISHER_OK;
}

static publisher_status complete_early_range(staging_plan *plan,
	planned_range *job, publisher_status result, publisher_error *error)
{
	if (result == PUBLISHER_OK || result == PUBLISHER_CANCELLED)
		return complete_range(plan, job, result, error);
	/* Failed speculation can include objects no destination actually needs.
	 * Retry the authoritative demand with its resolved provider.
	 */
	job->adopted = false;
	job->state = RANGE_DONE;
	plan->read_ahead -= job->span->size;
	px_clear(error);
	for (size_t i = 0; job->users && i < plan->object_count; ++i) {
		auto *object = &plan->objects[i];
		if (object->job != job || !object->users)
			continue;
		object->job = NULL;
		--job->users;
		publisher_status status = demand_object(plan, object,
			object->route.provider, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	return PUBLISHER_OK;
}

static planned_object *waiting_input(const planned_entry *entry)
{
	if (!entry->reuse && !entry->stream &&
	    entry->payload->job->state != RANGE_READY)
		return entry->payload;
	if (entry->opaque && entry->header->job->state != RANGE_READY)
		return entry->header;
	return NULL;
}

static bool fits_read_ahead(const staging_plan *plan, uint64_t amount)
{
	return amount <= plan->budget - plan->read_ahead;
}

/* The short variant reserves the entire group before opening the request.
 * The long variant reserves one part per scheduled stage job.
 */
static void group_stream_ranges(staging_plan *plan, planned_range *first)
{
	const auto *span = first->span;
	if (!plan->stream_http || first->stream_owner || first->early ||
	    !span->pack || !span->size || span->size > PL_STAGED_SPAN_LIMIT ||
	    (strncmp(span->root, "http://", 7) &&
	     strncmp(span->root, "https://", 8)))
		return;
	const uint64_t cap = plan->stream_long_limit ?
		plan->stream_long_limit : 2u * PL_STAGED_SPAN_LIMIT;
	uint64_t size = span->size;
	auto *last = first;
	for (auto *job = first->adjacent; job; job = job->adjacent) {
		const auto *next = job->span;
		if (job->state != RANGE_PLANNED || !job->users ||
		    job->stream_owner || next->pack != span->pack ||
		    next->provider != span->provider || !next->size ||
		    next->size > PL_STAGED_SPAN_LIMIT ||
		    next->offset != span->offset + size ||
		    next->size > cap - size ||
		    (!plan->stream_long_limit &&
		     !fits_read_ahead(plan, size + next->size)))
			break;
		size += next->size;
		last = job;
	}
	if (last == first)
		return;
	first->stream_front = first;
	first->stream_size = size;
	for (auto *job = first; job != last->adjacent; job = job->adjacent)
		job->stream_owner = first;
	if (!plan->stream_long_limit)
		plan->read_ahead += size;
}

static bool range_available(const staging_plan *plan, const planned_range *job)
{
	if (job->state != RANGE_PLANNED)
		return false;
	if (job->stream_owner)
		return job->stream_owner->stream_front == job &&
			(!plan->stream_long_limit ||
			 fits_read_ahead(plan, job->span->size));
	return job->users && fits_read_ahead(plan,
		range_charge(plan, job->span->size));
}

static planned_range *next_prefetch(staging_plan *plan)
{
	bool blocked = false;
	const size_t count = plan->context->count;
	if (!plan->stream_http && stage_workers(plan->context) > 1) {
		for (size_t i = 0; i < count; ++i) {
			auto *dest = &plan->destinations[
				(plan->next_destination + i) % count];
			if (dest->finished || !dest->target->direct)
				continue;
			size_t first = dest->next + (dest->busy ? dest->ready : 0);
			if (dest->prefetch < first)
				dest->prefetch = first;
			for (; dest->prefetch < dest->count; ++dest->prefetch) {
				auto *input = waiting_input(
					&dest->entries[dest->prefetch]);
				if (!input || input->job->state != RANGE_PLANNED ||
				    input->job->span->size > PL_STAGED_SPAN_LIMIT)
					continue;
				if (range_available(plan, input->job))
					return input->job;
				blocked = true;
				break;
			}
		}
	}
	/* Leave room for the next archive inputs before speculative work. */
	if (blocked)
		return NULL;
	for (auto *batch = plan->ranges; batch; batch = batch->next)
		for (size_t i = 0; i < batch->count; ++i) {
			auto *job = &batch->jobs[i];
			if (job->span->size <= PL_STAGED_SPAN_LIMIT &&
			    range_available(plan, job))
				return job;
		}
	return NULL;
}

static uint64_t range_cost(const staging_plan *plan,
	const planned_object *input)
{
	return range_charge(plan, input->job->state == RANGE_EVICTED ?
		input->route.size : input->job->span->size);
}

static uint64_t destination_scratch(const planned_destination *job,
	const planned_entry *entry)
{
	uint64_t bytes = entry->stream && !entry->reuse ? PL_FETCH_WINDOW : 0;
	if (!job->target->direct)
		return bytes;
	if (entry->header && !entry->local_header)
		bytes += entry->header->route.size;
	return bytes;
}

/* Restore consecutive waits from the same evicted span together. Always
 * admit the current object, then stop before the extent exceeds free space.
 * Objects outside this run keep their original, lazily restored routes. */
static publisher_status restore_input(staging_plan *plan,
	const planned_destination *dest, planned_object *input,
	publisher_error *error)
{
	auto *evicted = input->job;
	if (evicted->state != RANGE_EVICTED)
		return PUBLISHER_OK;
	uint64_t first = input->route.offset;
	uint64_t end = first + input->route.size;
	for (size_t i = dest->next; i < dest->count && evicted->users; ++i) {
		auto *waiting = waiting_input(&dest->entries[i]);
		if (!waiting || waiting->job != evicted)
			break;
		if (waiting->demanded)
			continue;
		const auto &route = waiting->route;
		if (route.offset < first)
			first = route.offset;
		if (route.offset + route.size > end)
			end = route.offset + route.size;
		if (i != dest->next && !fits_read_ahead(plan, end - first))
			break;
		plan->demand[plan->demand_count++] = &route;
		waiting->demanded = true;
		--evicted->users;
	}
	return plan_ranges(plan, error);
}

struct active_work {
	planned_destination *destination;
	planned_range *range;
	uint64_t scratch;
};

/* Report each scheduled archive entry on the caller before dispatch.
	* Byte progress can be coalesced, but these cancellation boundaries
	* cannot. */
static publisher_status announce_pack_batch(const planned_destination *job,
	size_t ready, publisher_error *error)
{
	const auto *options = job->context->options;
	if (!job->target->archive || !options->progress)
		return PUBLISHER_OK;
	for (size_t j = 0; j < ready; ++j) {
		const auto *info = job->entries[job->next + j].file->info;
		uint64_t completed = 0;
#ifdef PL_PIGGLE_SESSION
		if (!j && job->target->direct)
			completed = job->partial;
#endif
		publisher_status status = px_progress(options->progress,
			options->state, "pack", info->name, completed,
			info->stored_size, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	return PUBLISHER_OK;
}

static publisher_status submit_ready(staging_plan *plan, pl_pool *pool,
	size_t worker, active_work *out, publisher_error *error)
{
	planned_object *required = NULL;
	const planned_destination *waiting_dest = NULL;
	size_t count = plan->context->count;
	for (size_t i = 0; i < count; ++i) {
		size_t index = (plan->next_destination + i) % count;
		auto *job = &plan->destinations[index];
		if (job->finished || job->busy)
			continue;
		size_t left = job->count - job->next;
		auto *waiting = left ?
			waiting_input(&job->entries[job->next]) : NULL;
		if (waiting) {
			if (!required &&
			    (range_available(plan, waiting->job) ||
			     (waiting->job->state == RANGE_EVICTED &&
			      fits_read_ahead(plan,
				      range_cost(plan, waiting))))) {
				required = waiting;
				waiting_dest = job;
			}
			continue;
		}
		size_t ready = 0;
		uint64_t scratch = 0;
		while (ready < left && ready < 32) {
			const auto *entry = &job->entries[job->next + ready];
			if (waiting_input(entry))
				break;
			uint64_t cost = destination_scratch(job, entry);
			if (!fits_read_ahead(plan, cost))
				break;
			if (cost > scratch)
				scratch = cost;
			++ready;
		}
		if (left && !ready)
			continue;
		if (ready) {
			const auto *entry = &job->entries[job->next];
			if (entry->stream_to_loose && !entry->reuse &&
			    entry->file->info->encoding == PUBLISHER_RAW) {
				publisher_status status = reserve_loose(
					plan->context, job->target, error);
				if (status != PUBLISHER_OK)
					return status;
			}
		}
		publisher_status status = announce_pack_batch(job, ready,
			error);
		if (status != PUBLISHER_OK)
			return status;
		plan->next_destination = (index + 1) % count;
		job->ready = ready;
		job->busy = true;
		job->loose_window = &plan->loose_windows[worker];
		plan->read_ahead += scratch;
		pl_pool_submit(pool, worker, destination_step, job);
		*out = {job, NULL, scratch};
		return PUBLISHER_OK;
	}
	if (required) {
		publisher_status status = restore_input(plan, waiting_dest,
			required, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	auto *job = required ? required->job : next_prefetch(plan);
	if (job) {
		group_stream_ranges(plan, job);
		if (job->stream_owner)
			job->stream_owner->stream_front = NULL;
		if (!job->stream_owner || plan->stream_long_limit)
			plan->read_ahead += range_charge(plan, job->span->size);
		job->state = RANGE_RUNNING;
		pl_pool_submit(pool, worker, range_step, job);
		*out = {NULL, job, 0};
	}
	return PUBLISHER_OK;
}

static bool can_write_spill(const staging_plan *plan, const planned_range *job)
{
	uint64_t available = 0;
	if (!available_disk(pl_fs_path(job->stage), &available) ||
	    plan->reserved_disk > available)
		return false;
	available -= plan->reserved_disk;
	if (plan->budget > available)
		return false;
	available -= plan->budget;
	/* Direct archive sessions already reserved their output growth. */
	for (size_t i = 0; i < plan->context->count; ++i) {
		const auto *dest = &plan->destinations[i];
		if (dest->finished)
			continue;
		if (dest->target->archive) {
			if (!dest->target->direct)
				return false;
			continue;
		}
		uint64_t size = dest->target->files[0].info->size;
		if (size > available)
			return false;
		available -= size;
	}
	return job->span->size <= available;
}

/* Keep a ready pack range on disk when we can release its memory budget
 * without discarding bytes that a later archive entry still needs.
 */
static publisher_status spill_range(staging_plan *plan, planned_range *job,
	publisher_error *error)
{
	const uint64_t limit = 4u * PL_STAGED_SPAN_LIMIT;
	uint64_t size = job->span->size;
	if (!job->span->pack || !size || size > PL_STAGED_SPAN_LIMIT ||
	    size > limit - plan->spilled_bytes)
		return PUBLISHER_OK;
	if (job->memory) {
		if (!can_write_spill(plan, job))
			return PUBLISHER_OK;
		FILE *output = NULL;
		if (pl_fs_write(job->stage, job->path, 1, &output, NULL) !=
		    PUBLISHER_OK)
			return PUBLISHER_OK;
		bool written = fwrite(job->memory, 1, (size_t)size, output) ==
			size;
		if (fclose(output) || !written)
			return pl_fs_remove(job->stage, job->path, 0, error);
		free(job->memory);
		job->memory = NULL;
	}
	job->spilled = true;
	plan->spilled_bytes += size;
	plan->read_ahead -= size;
	return PUBLISHER_OK;
}

/* At an idle stall no reader can hold a pointer into a ready range.
 * Release consumed prefixes and suffixes before moving bytes to disk.
 * Halving the allocation bounds the total copying per range. */
static void trim_ready_range(staging_plan *plan, planned_range *job)
{
	if (job->state != RANGE_READY || !job->memory || job->early)
		return;
	auto *span = job->span;
	size_t first = (size_t)span->size, last = 0;
	for (size_t i = 0; i < span->count; ++i) {
		const auto *route = span->objects[i];
		if (!planned(route)->users)
			continue;
		size_t start = (size_t)(route->offset - span->offset);
		size_t end = start + (size_t)route->size;
		if (start < first)
			first = start;
		if (end > last)
			last = end;
	}
	if (last <= first || last - first > span->size / 2)
		return;
	size_t size = last - first;
	memmove(job->memory, job->memory + first, size);
	auto *memory = (unsigned char *)realloc(job->memory, size);
	if (!memory) {
		memmove(job->memory + first, job->memory, size);
		return;
	}
	job->memory = memory;
	plan->read_ahead -= span->size - size;
	span->offset += first;
	span->size = size;
}

/* At an idle stall, no worker can hold an open range file. Release far-ahead
 * ranges while keeping all inputs of the entry whose progress we unblock.
 */
static publisher_status make_read_ahead_room(staging_plan *plan,
	publisher_error *error)
{
	for (auto *batch = plan->ranges; batch; batch = batch->next)
		for (size_t i = 0; i < batch->count; ++i)
			trim_ready_range(plan, &batch->jobs[i]);
	size_t count = plan->context->count;
	for (size_t i = 0; i < count; ++i) {
		size_t index = (plan->next_destination + i) % count;
		const auto *job = &plan->destinations[index];
		if (job->finished || job->next == job->count)
			continue;
		const auto *entry = &job->entries[job->next];
		auto *waiting = waiting_input(entry);
		if (waiting && waiting->job->state != RANGE_PLANNED &&
		    waiting->job->state != RANGE_EVICTED)
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Installation range has no remaining worker");
		if (plan->stream_long_limit && waiting &&
		    waiting->job->state == RANGE_PLANNED) {
			auto *owner = waiting->job->stream_owner;
			if (owner && owner->stream_front != waiting->job) {
				/* Only staged parts remain reusable after abort. */
				for (auto *part = owner->stream_front;
				     part && part->stream_owner == owner;
				     part = part->adjacent)
					part->stream_owner = NULL;
				owner->stream_front = NULL;
				px_http_range_close(&owner->stream_reader);
			}
		}
		const planned_range *payload = !entry->reuse && !entry->stream ?
			entry->payload->job : NULL;
		const planned_range *header = entry->opaque ?
			entry->header->job : NULL;
		uint64_t protected_bytes = 0;
		if (payload && payload->state == RANGE_READY &&
		    !payload->spilled)
			protected_bytes += range_charge(plan,
				payload->span->size);
		if (header && header != payload &&
		    header->state == RANGE_READY && !header->spilled)
			protected_bytes += range_charge(plan,
				header->span->size);
		uint64_t needed = waiting ? range_cost(plan, waiting) :
			destination_scratch(job, entry);
		if (needed > plan->budget - protected_bytes)
			continue;
		for (auto *batch = plan->ranges;
		     batch && !fits_read_ahead(plan, needed);
		     batch = batch->next)
			for (size_t j = 0; j < batch->count &&
			     !fits_read_ahead(plan, needed); ++j) {
				auto *range = &batch->jobs[j];
				if (range->state != RANGE_READY ||
				    range->spilled || range == payload ||
				    range == header)
					continue;
				publisher_status status = spill_range(plan,
					range, error);
				if (status != PUBLISHER_OK)
					return status;
				if (range->spilled)
					continue;
				status = discard_range(plan, range, error);
				if (status != PUBLISHER_OK)
					return status;
				range->state = RANGE_EVICTED;
			}
		return PUBLISHER_OK;
	}
	return px_fail(error, PUBLISHER_CAPACITY,
		"Installation range exceeds the read-ahead budget");
}

static void classify_range_verification(staging_plan *plan)
{
	for (size_t i = 0; i < plan->context->count; ++i) {
		const auto *job = &plan->destinations[i];
		if (job->finished)
			continue;
		for (size_t j = job->next; j < job->count; ++j) {
			const auto *entry = &job->entries[j];
			if (job->target->archive && !job->target->direct)
				entry->payload->verify_slice = true;
			if (entry->header)
				entry->header->verify_slice = true;
		}
	}
}

static publisher_status execute_stage_plan(staging_plan *plan,
	publisher_error *error)
{
	const pl_options *options = plan->context->options;
	size_t count = stage_workers(plan->context);
	classify_range_verification(plan);
	publisher_status status = plan->pool ? PUBLISHER_OK :
		pl_pool_open(count, &plan->pool, error);
	pl_pool *pool = plan->pool;
	active_work work[PL_MAX_JOBS] = {};
	size_t active = plan->early ? plan->early->count : 0;
	for (size_t i = 0; i < active; ++i)
		work[i].range = &plan->early->jobs[i];
	while (status == PUBLISHER_OK && (plan->pending || active)) {
		for (size_t i = 0; status == PUBLISHER_OK && plan->pending &&
		     i < count; ++i) {
			if (!work[i].destination && !work[i].range) {
				status = submit_ready(plan, pool, i, &work[i],
					error);
				active += work[i].destination || work[i].range;
			}
		}
		if (status != PUBLISHER_OK)
			break;
		if (!active) {
			status = make_read_ahead_room(plan, error);
			continue;
		}
		pl_job_result result = {};
		status = pl_pool_wait(pool, options->progress, options->state,
			&result, error);
		if (status != PUBLISHER_OK)
			break;
		--active;
		active_work job = work[result.worker];
		work[result.worker] = {};
		plan->read_ahead -= job.scratch;
		if (result.status != PUBLISHER_OK && error)
			*error = result.error;
		if (job.range && job.range->early)
			status = complete_early_range(plan, job.range,
				result.status, error);
		else if (job.range)
			status = complete_range(plan, job.range, result.status,
				error);
		else if (result.status == PUBLISHER_OK)
			status = complete_destination(plan, job.destination,
				error);
		else
			status = result.status;
		if (status == PUBLISHER_OK)
			status = plan_ranges(plan, error);
	}
	pl_pool_close(&plan->pool);
	publisher_status cleaned = clear_spilled_ranges(plan,
		status == PUBLISHER_OK ? error : NULL);
	for (size_t i = 0; i < count; ++i)
		free(plan->loose_windows[i].bytes);
	return status == PUBLISHER_OK ? cleaned : status;
}

static void free_stage_plan(staging_plan *plan)
{
	for (size_t i = 0; plan->destinations && i < plan->context->count;
	     ++i) {
		pl_archive_stage_abort(&plan->destinations[i].builder);
#ifdef PL_PIGGLE_SESSION
		pl_archive_session_close(&plan->destinations[i].session);
#endif
	}
	for (size_t i = 0; plan->entries && i < plan->entry_count;
	     ++i)
		free(plan->entries[i].local_header);
	if (plan->early && plan->early != plan->ranges)
		free_range_batch(plan->early);
	while (plan->ranges) {
		range_batch *batch = plan->ranges;
		plan->ranges = batch->next;
		free_range_batch(batch);
	}
	free(plan->early_routes);
	free(plan->demand);
	free(plan->objects);
	free(plan->entries);
	free(plan->destinations);
}

static bool same_archive(const archive_observation *a,
	const archive_observation *b)
{
	return a->identity[0] && !strcmp(a->identity, b->identity) &&
		a->size == b->size &&
		a->links == b->links && a->writable == b->writable &&
		!memcmp(a->times, b->times, sizeof(a->times));
}

static void format_observation(const archive_observation &file, char out[160])
{
	snprintf(out, 160, "%" PRIu64 "/%" PRIu64 "/%" PRIu64 "/%" PRIu64
		"/%" PRIu64 "/%" PRIu64 "/%d", file.size, file.links,
		file.times[0], file.times[1], file.times[2], file.times[3],
		file.writable);
}

static publisher_status reserve_loose(install_context *context,
	destination *dest, publisher_error *error)
{
	if (dest->checkpoint.kind || pl_transaction_committed(
	    context->transaction))
		return PUBLISHER_OK;
	FILE *output = NULL;
	publisher_status status = pl_fs_write(context->private_fs,
		dest->staged, 1, &output, error);
	if (status == PUBLISHER_OK)
		status = pl_file_flush(output, error);
	if (output && fclose(output) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close reserved loose output");
	archive_observation staged = {};
	if (status == PUBLISHER_OK)
		status = observe_archive(context->private_fs, dest->staged,
			&staged, error);
	char old_stamp[160];
	format_observation(dest->original, old_stamp);
	pl_transaction_operation op = {};
	op.kind = PL_TXN_REPLACE;
	op.phase = PL_TXN_RESERVED;
	op.path = dest->path;
	op.staged = dest->staged;
	op.identity = staged.identity;
	op.old_identity = dest->original.identity;
	op.old_stamp = old_stamp;
	if (status == PUBLISHER_OK)
		status = pl_transaction_add(context->transaction, &op, error);
	if (status == PUBLISHER_OK)
		status = checkpoint_staging(context, error);
	if (status == PUBLISHER_OK) {
		size_t count = pl_transaction_operation_count(
			context->transaction);
		dest->checkpoint = *pl_transaction_operation_at(
			context->transaction, count - 1);
	}
	return status;
}

#ifdef PL_PIGGLE_SESSION
static const archive_observation *checkpoint_base(install_context *context,
	const destination *dest)
{
	const auto *saved = saved_verification(context, dest->path);
	if (!saved || strcmp(saved->identity, dest->checkpoint.old_identity))
		return NULL;
	char stamp[160];
	format_observation(*saved, stamp);
	return !strcmp(stamp, dest->checkpoint.old_stamp) ? saved : NULL;
}
#endif

static publisher_status checkpoint_destination(install_context *context,
	destination *dest, publisher_error *error)
{
	if (dest->checkpoint.phase >= PL_TXN_READY)
		return PUBLISHER_OK;
	bool in_place = dest->edit && !dest->edit->rebuild;
	bool has_stage = !dest->retained &&
		(!in_place || dest->edit->entries.write_count);
	if (dest->direct) {
		auto op = dest->checkpoint;
		op.phase = PL_TXN_READY;
		publisher_status status = pl_transaction_add(
			context->transaction, &op, error);
		if (status == PUBLISHER_OK) {
			size_t n = pl_transaction_operation_count(
				context->transaction);
			dest->checkpoint = *pl_transaction_operation_at(
				context->transaction, n - 1);
		}
		return status;
	}
	pl_transaction_operation op = {};
	op.kind = dest->retained ? PL_TXN_KEEP :
		in_place ? PL_TXN_EDIT : PL_TXN_REPLACE;
	op.phase = PL_TXN_READY;
	op.path = dest->path;
	const auto &original = dest->retained ? dest->verified_file :
		dest->original;
	op.old_identity = original.identity;
	char stamp[160], old_stamp[160];
	format_observation(original, old_stamp);
	op.old_stamp = old_stamp;
	archive_observation staged = {};
	op.staged = has_stage ? dest->staged : "";
	publisher_status status = PUBLISHER_OK;
	if (has_stage)
		status = observe_archive(context->private_fs, dest->staged,
			&staged, error);
	if (status == PUBLISHER_OK &&
	    dest->checkpoint.kind == PL_TXN_REPLACE &&
	    dest->checkpoint.phase == PL_TXN_RESERVED &&
	    strcmp(staged.identity, dest->checkpoint.identity))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Reserved loose output changed during acquisition");
	op.identity = staged.identity;
	format_observation(staged, stamp);
	op.stamp = stamp;
	if (status == PUBLISHER_OK)
		status = pl_transaction_add(context->transaction, &op, error);
	if (status == PUBLISHER_OK) {
		size_t n = pl_transaction_operation_count(context->transaction);
		dest->checkpoint = *pl_transaction_operation_at(
			context->transaction, n - 1);
		if (context->reuse_staged_verification &&
		    !context->options->repair && !dest->archive &&
		    has_stage && observed_single_file(staged))
			dest->fresh_stage_verified = true;
	}
	return status;
}

#ifdef PL_PIGGLE_SESSION
static publisher_status reserve_archive(install_context *context,
	destination *dest, bool in_place, publisher_error *error)
{
	if (dest->checkpoint.kind == PL_TXN_ARCHIVE)
		return PUBLISHER_OK;
	pl_transaction_operation op = {};
	op.kind = PL_TXN_ARCHIVE;
	op.phase = PL_TXN_RESERVED;
	op.path = dest->path;
	op.old_identity = dest->original.identity;
	archive_observation private_file = {};
	publisher_status status = PUBLISHER_OK;
	if (!in_place) {
		op.staged = dest->staged;
		status = pl_archive_session_seed(context->private_fs, op.staged,
			dest->count, error);
		if (status == PUBLISHER_OK)
			status = observe_archive(context->private_fs, op.staged,
				&private_file, error);
		op.identity = private_file.identity;
	}
	if (status != PUBLISHER_OK)
		return status;
	char stamp[160];
	format_observation(dest->original, stamp);
	op.old_stamp = stamp;
	char staged_stamp[160];
	format_observation(private_file, staged_stamp);
	op.stamp = staged_stamp;
	mbedtls_entropy_context entropy;
	mbedtls_entropy_init(&entropy);
	int failure = mbedtls_entropy_func(&entropy, op.prepare_id,
		sizeof(op.prepare_id));
	mbedtls_entropy_free(&entropy);
	if (failure)
		return px_fail(error, PUBLISHER_IO,
			"Cannot generate HOGG checkpoint identity");
	status = pl_transaction_add(context->transaction, &op, error);
	if (status == PUBLISHER_OK)
		status = pl_transaction_checkpoint(context->transaction, error);
	if (status == PUBLISHER_OK) {
		size_t n = pl_transaction_operation_count(context->transaction);
		dest->checkpoint = *pl_transaction_operation_at(
			context->transaction, n - 1);
	}
	return status;
}
#endif

static bool may_recover_archive(const install_context *context,
	const char *path, const char *identity)
{
	if (context->transaction && pl_transaction_committed(
	    context->transaction)) {
		for (size_t i = 0; i < context->count; ++i) {
			const auto *dest = &context->destinations[i];
			if (!strcmp(dest->path, path) &&
				dest->checkpoint.kind == PL_TXN_EDIT &&
				!strcmp(dest->checkpoint.old_identity,
					identity))
				return true;
		}
	}
	for (size_t i = 0; i < context->saved.attempt_count; ++i) {
		const auto *attempt = &context->saved.attempts[i];
		if (!strcmp(attempt->path, path) &&
			!strcmp(attempt->identity, identity))
			return true;
	}
	return false;
}

#ifndef PL_PIGGLE_SESSION
static bool should_rebuild_archive(const pl_archive_edits *edits,
	uint64_t installed_size)
{
	/* The legacy edit path stages a donor. Rebuilding can cost less
	 * space when a bulk update needs a donor larger than the archive.
	 */
	if (edits->write_count < 1024)
		return false;
	for (size_t i = 0; i < edits->write_count; ++i) {
		uint64_t size = edits->writes[i].file->info->stored_size;
		if (size > installed_size)
			return true;
		installed_size -= size;
	}
	return false;
}
#endif

static bool archive_redo_absent(pl_fs *fs, const char *path)
{
	/* Piggle can publish the journal before modifying the archive. */
	const char suffix[] = ".piggle-redo";
	size_t length = strlen(path);
	char *journal = (char *)malloc(length + sizeof(suffix));
	if (!journal)
		return false;
	memcpy(journal, path, length);
	memcpy(journal + length, suffix, sizeof(suffix));
	int kind = 0;
	publisher_status status = pl_fs_stat(fs, journal, &kind, NULL, NULL);
	free(journal);
	return status == PUBLISHER_OK && !kind;
}

#ifdef PL_PIGGLE_RETENTION
static bool checkpoint_path_conflict(install_context *context,
	const char *path);

static publisher_status archive_cache_key(install_context *context,
	const char *path, bool target, const char *suffix, char out[160],
	publisher_error *error)
{
	auto *key = context->view_keys[target];
	publisher_status status = PUBLISHER_OK;
	if (!*key && target && context->transaction)
		memcpy(key, pl_transaction_snapshot_digest(
			context->transaction), sizeof(context->view_keys[0]));
	if (!*key) {
		const auto *release = target ? context->target.release :
			context->saved.release;
		publisher_buffer *encoded = NULL;
		status = publisher_release_encode(
			publisher_release_info_get(release), &encoded, error);
		if (status == PUBLISHER_OK)
			status = px_hash(publisher_buffer_data(encoded),
				publisher_buffer_size(encoded), key, error);
		publisher_buffer_free(&encoded);
	}
	char digest[65];
	if (status == PUBLISHER_OK)
		status = px_hash(path, strlen(path), digest, error);
	if (status == PUBLISHER_OK)
		snprintf(out, 160, "hogg-cache/%s-%s.%s", key, digest, suffix);
	return status;
}

/* Whole archives absent from a channel can move between the installed
 * tree and the private cache. The ready transaction names the private file
 * directly, so a crash before publication does not orphan its only copy. */
static publisher_status restore_inactive_archive(install_context *context,
	destination *dest, publisher_error *error)
{
	char key[160];
	auto status = archive_cache_key(context, dest->path, true, "hogg",
		key, error);
	int kind = 0;
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(context->private_fs, key, &kind, NULL,
			error);
	if (status != PUBLISHER_OK || !kind)
		return status;
	archive_observation before = {}, after = {};
	status = observe_archive(context->private_fs, key, &before, error);
	if (status == PUBLISHER_OK)
		status = pl_archive_verify(context->private_fs, key,
			dest->files, dest->count, context->options->progress,
			context->options->state, error);
	if (status == PUBLISHER_INTEGRITY || status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	if (status == PUBLISHER_OK)
		status = observe_archive(context->private_fs, key, &after,
			error);
	if (status == PUBLISHER_OK && !same_archive(&before, &after))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Cached archive changed while verifying");
	if (status != PUBLISHER_OK)
		return status;
	char stamp[160];
	format_observation(after, stamp);
	pl_transaction_operation op = {};
	op.kind = PL_TXN_REPLACE;
	op.phase = PL_TXN_READY;
	op.path = dest->path;
	op.staged = key;
	op.identity = after.identity;
	op.stamp = stamp;
	status = pl_transaction_add(context->transaction, &op, error);
	if (status == PUBLISHER_OK) {
		size_t n = pl_transaction_operation_count(context->transaction);
		dest->checkpoint = *pl_transaction_operation_at(
			context->transaction, n - 1);
		dest->prepared_file = after;
		dest->fresh_stage_verified = true;
		for (size_t i = 0; i < dest->count; ++i)
			dest->files[i].payload_verified = true;
	}
	return status;
}

static bool cached_whole_archive(const destination *dest)
{
	const auto &op = dest->checkpoint;
	return dest->archive && op.kind == PL_TXN_REPLACE &&
		!strncmp(op.staged, "hogg-cache/", 11);
}

static publisher_status check_view_marker(install_context *context,
	const char *path, int *kind, publisher_error *error)
{
	char marker[1100];
	*kind = 0;
	/* In-tree links may resolve to a longer physical path. Leave room
	 * for the longest companion name checked during recovery.
	 */
	if (strlen(path) > sizeof(marker) - sizeof(".piggle-prepared"))
		return px_fail(error, PUBLISHER_CAPACITY,
			"Resolved HOGG control path is too long");
	snprintf(marker, sizeof(marker), "%s.piggle-views", path);
	if (checkpoint_path_conflict(context, marker)) {
		if (!context->share_channels)
			return PUBLISHER_OK;
		return px_fail(error, PUBLISHER_CONFLICT,
			"A game file occupies a retained HOGG control path");
	}
	auto status = pl_fs_stat(context->install, marker, kind, NULL, error);
	if (!context->share_channels &&
	    status == PUBLISHER_CONFLICT) {
		/* An unrelated symlink or special file cannot hold an epoch. */
		px_clear(error);
		return PUBLISHER_OK;
	}
	return status;
}

/* Bind a saved Piggle table to this launcher's exact release and path.
 * The archive epoch alone also accepts other releases of the same HOGG. */
static publisher_status bind_archive_view(pl_fs *fs, const char *key,
	bool save, bool *matches, publisher_error *error,
	const char *epoch = NULL, const char *binding = NULL)
{
	*matches = false;
	FILE *view = NULL;
	auto status = pl_fs_read_stable(fs, key, &view, error);
	if (status != PUBLISHER_OK)
		return status;
	unsigned char digest[32], bytes[64 * 1024];
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	bool failed = mbedtls_sha256_starts(&hash, 0) ||
		mbedtls_sha256_update(&hash, (const unsigned char *)key,
			strlen(key));
	size_t n;
	bool same_epoch = !epoch;
	while (!failed && (n = fread(bytes, 1, sizeof(bytes), view))) {
		if (epoch) {
			same_epoch = n >= 80 && !memcmp(bytes, "PGVIEW\1", 8) &&
				!memcmp(bytes + 8, epoch, 56);
			epoch = NULL;
		}
		failed = mbedtls_sha256_update(&hash, bytes, n) != 0;
	}
	failed = ferror(view) || failed || mbedtls_sha256_finish(&hash, digest);
	mbedtls_sha256_free(&hash);
	if (fclose(view) || failed)
		return px_fail(error, PUBLISHER_IO,
			"Cannot hash retained view");
	if (!same_epoch)
		return PUBLISHER_OK;

	char stamp[180];
	snprintf(stamp, sizeof(stamp), "%s.sha256", key);
	const char *tmp = "hogg-cache/binding.tmp";
	FILE *file = NULL;
	if (!save) {
		status = pl_fs_read(fs, binding ? binding : stamp, &file,
			error);
		if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			return PUBLISHER_OK;
		}
		if (status != PUBLISHER_OK)
			return status;
		*matches = fread(bytes, 1, sizeof(digest) + 1, file) ==
			sizeof(digest) &&
			!memcmp(bytes, digest, sizeof(digest));
		if (ferror(file))
			status = px_fail(error, PUBLISHER_IO,
				"Cannot read retained view binding");
	} else {
		status = pl_fs_remove(fs, tmp, 0, error);
		if (status == PUBLISHER_OK)
			status = pl_fs_write(fs, tmp, 1, &file, error);
		if (status == PUBLISHER_OK &&
		    fwrite(digest, 1, sizeof(digest), file) != sizeof(digest))
			status = px_fail(error, PUBLISHER_IO,
				"Cannot bind retained view");
		if (status == PUBLISHER_OK)
			status = pl_file_flush(file, error);
	}
	if (file && fclose(file) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close retained view binding");
	if (save && status == PUBLISHER_OK)
		status = pl_fs_replace(fs, tmp, fs, stamp, error);
	return status;
}

/* Piggle's forget operation intentionally leaves foreign markers alone.
	* The pinned v1 epoch and stamp precede an optional 32-byte nonce. An
	* interruption while writing the nonce leaves the accepted epoch valid.
	* Neither a writer conflict nor a timestamp proves replacement.
	*/
static uint64_t epoch_number(const char *bytes)
{
	uint64_t value = 0;
	for (int i = 7; i >= 0; --i)
		value = (value << 8) | (unsigned char)bytes[i];
	return value;
}

static bool epoch_matches(const char *epoch, const char *identity)
{
	uint64_t volume = epoch_number(epoch + 8);
	uint64_t file = epoch_number(epoch + 16);
	char key[128];
#ifdef _WIN32
	snprintf(key, sizeof(key), "file:%" PRIu64 ":%" PRIu64 ":%" PRIu64,
		volume, file >> 32, file & UINT64_C(0xffffffff));
#else
	snprintf(key, sizeof(key), "file:%" PRIu64 ":%" PRIu64, volume, file);
#endif
	return !strcmp(key, identity);
}

struct stale_views {
	pl_fs *fs;
	const char *epoch;
	char suffix[80];
	char digest[65];
	pl_strings bindings;
	bool found;
	publisher_status status;
	publisher_error *error;
};

static void view_binding_name(const stale_views *views, const char *release,
	bool retired, char out[180])
{
	if (retired)
		snprintf(out, 180, "hogg-cache/%s-%s.retired", release,
			views->digest);
	else
		snprintf(out, 180, "hogg-cache/%s%s.sha256", release,
			views->suffix);
}

/* A binding moved before an interruption still proves ownership of this
	* epoch. It is no longer consulted by ordinary retained view selection.
	*/
static int collect_stale_view(const char *name, int kind, void *opaque)
{
	auto *views = (stale_views *)opaque;
	if (strlen(name) <= 64 || strcmp(name + 64, views->suffix))
		return 1;
	char release[65] = {};
	memcpy(release, name, 64);
	if (!px_digest_valid(release, 64))
		return 1;
	if (kind != 1) {
		views->status = px_fail(views->error, PUBLISHER_CONFLICT,
			"Unsafe cached HOGG view");
		return 0;
	}
	char key[160], stamp[180];
	snprintf(key, sizeof(key), "hogg-cache/%s", name);
	view_binding_name(views, release, false, stamp);
	auto &status = views->status;
	auto *error = views->error;
	status = pl_fs_stat(views->fs, stamp, &kind, NULL, error);
	bool pending = kind != 0;
	if (status == PUBLISHER_OK && !pending) {
		view_binding_name(views, release, true, stamp);
		status = pl_fs_stat(views->fs, stamp, &kind, NULL, error);
	}
	if (status != PUBLISHER_OK || !kind)
		return status == PUBLISHER_OK;
	archive_observation file = {};
	status = observe_archive(views->fs, stamp, &file, error);
	if (status == PUBLISHER_OK && !observed_single_file(file))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Unsafe retained view binding");
	bool bound = false;
	if (status == PUBLISHER_OK)
		status = bind_archive_view(views->fs, key, false, &bound,
			error, views->epoch, stamp);
	if (status == PUBLISHER_OK && bound) {
		views->found = true;
		if (pending)
			status = strings_add(&views->bindings, release, error);
	}
	return status == PUBLISHER_OK;
}

static publisher_status check_view_sidecars(install_context *context,
	const char *path, publisher_error *error)
{
	const char *suffixes[] = {".piggle-batch", ".piggle-prepared",
		".piggle-redo"};
	for (const char *suffix : suffixes) {
		char name[1100];
		snprintf(name, sizeof(name), "%s%s", path, suffix);
		int kind = 0;
		auto status = pl_fs_stat(context->install, name, &kind, NULL,
			error);
		if (status != PUBLISHER_OK)
			return status;
		if (kind || checkpoint_path_conflict(context, name))
			return px_fail(error, PUBLISHER_CONFLICT,
				"Pending or conflicting HOGG transaction");
	}
	return PUBLISHER_OK;
}

static publisher_status quarantine_view(install_context *context,
	destination *dest, const char *marker, const archive_observation &file,
	const archive_observation &archive, stale_views *views,
	publisher_error *error)
{
	auto *fs = context->install;
	const char *path = dest->path;
	const auto *options = context->options;
	char quarantine[100];
	snprintf(quarantine, sizeof(quarantine), "hogg-cache/%s.piggle-views",
		views->digest);
	int kind = 0;
	auto status = pl_fs_stat(views->fs, quarantine, &kind, NULL, error);
	if (status != PUBLISHER_OK)
		return status;
	if (kind)
		return px_fail(error, PUBLISHER_CONFLICT,
			"HOGG marker quarantine already occupied");
	status = pl_fs_validate(views->fs, error);
	if (status != PUBLISHER_OK)
		return status;

	/* Invalidate only the bindings for this path and epoch. Move the
	 * marker last so that a restart can finish any interrupted sweep.
	 */
	auto &bindings = views->bindings;
	for (size_t i = 0; i <= bindings.count; ++i) {
		archive_observation current = {};
		status = observe_archive(fs, path, &current, error);
		if (status == PUBLISHER_OK && !same_archive(&current, &archive))
			return px_fail(error, PUBLISHER_CONFLICT,
				"HOGG changed during recovery");
		if (status == PUBLISHER_OK)
			status = observe_archive(fs, marker, &current, error);
		if (status == PUBLISHER_OK && !same_archive(&current, &file))
			return px_fail(error, PUBLISHER_CONFLICT,
				"HOGG marker changed during recovery");
		if (status == PUBLISHER_OK)
			status = check_view_sidecars(context, path, error);
		if (status != PUBLISHER_OK)
			return status;
		if (i == bindings.count)
			break;
		char stamp[180], retired[180];
		view_binding_name(views, bindings.items[i], false, stamp);
		view_binding_name(views, bindings.items[i], true, retired);
		status = pl_fs_move(views->fs, stamp, views->fs, retired,
			error);
		if (status != PUBLISHER_OK)
			return status;
	}
	status = pl_fs_move(fs, marker, views->fs, quarantine, error);
	if (status != PUBLISHER_OK)
		return status;
	dest->recovered_view = true;
	px_log("warning", "recover_hogg_view", "stale_view_quarantined",
		PUBLISHER_OK, path, "publisher", 0, 0, quarantine);
	return px_progress(options->progress, options->state,
		"recover-view", path, 1, 1, error);
}

static publisher_status recover_stale_view(install_context *context,
	destination *dest, const archive_observation &saved,
	const char *marker, const char *epoch, size_t length,
	const archive_observation &file, publisher_error *error)
{
	const char *path = dest->path;
	archive_observation archive = {};
	auto status = observe_archive(context->install, path, &archive, error);
	if (status == PUBLISHER_NOT_FOUND) {
		/* No replacement to verify. Leave the marker alone and let
		 * normal staging recreate the missing archive.
		 */
		px_clear(error);
		return check_view_sidecars(context, path, error);
	}
	if (status != PUBLISHER_OK || epoch_matches(epoch, archive.identity))
		return status;
	if (context->transaction)
		return px_fail(error, PUBLISHER_CONFLICT,
			"Restore the pending update's HOGG before resuming");
	if (!observed_single_file(archive) || !archive.writable ||
	    !observed_single_file(file) ||
	    (!epoch_matches(epoch, saved.identity) &&
	     !same_archive(&saved, &archive)))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Cannot establish HOGG and marker identities");
	if (context->options->disable_view_recovery)
		return px_fail(error, PUBLISHER_CONFLICT,
			"Stale HOGG marker, retry without --no-view-recovery");
	const auto *options = context->options;
	status = check_view_sidecars(context, path, error);
	if (status == PUBLISHER_OK)
		status = px_progress(options->progress, options->state,
			"recover-view", path, 0, 1, error);
	if (status == PUBLISHER_OK)
		status = pl_archive_check_replacement(context->install, path,
			error);
	if (status != PUBLISHER_OK)
		return status;
	stale_views views = {};
	views.fs = context->private_fs;
	views.epoch = epoch;
	views.error = error;
	char hash[65];
	status = px_hash(path, strlen(path), hash, error);
	if (status == PUBLISHER_OK)
		status = px_hash(epoch, length, views.digest, error);
	if (status == PUBLISHER_OK) {
		snprintf(views.suffix, sizeof(views.suffix), "-%s.view", hash);
		publisher_error listing = {};
		status = pl_fs_list(views.fs, "hogg-cache", collect_stale_view,
			&views, &listing);
		if (views.status != PUBLISHER_OK)
			status = views.status;
		else if (status != PUBLISHER_OK && error)
			*error = listing;
	}
	if (status == PUBLISHER_OK && !views.found)
		status = px_fail(error, PUBLISHER_CONFLICT,
			"No verified cache binding for the HOGG marker");
	if (status == PUBLISHER_OK)
		status = quarantine_view(context, dest, marker, file, archive,
			&views, error);
	for (size_t i = 0; i < views.bindings.count; ++i)
		free(views.bindings.items[i]);
	free(views.bindings.items);
	return status;
}

/* Run once, under the installation lock, before starting any transaction.
	* A successful quarantine falls through to ordinary edit planning.
	*/
static publisher_status preflight_view(install_context *context,
	destination *dest, publisher_error *error)
{
	/* A committed replacement already verified on resume must finish
	 * activation before attempting to retire any older view metadata.
	 */
	if (!dest->archive || dest->activated || context->saved.incomplete)
		return PUBLISHER_OK;
	const char *path = dest->path;
	const auto *saved = inventory_destination(context, path);
	if (!saved || !saved->is_archive)
		return PUBLISHER_OK;
	int kind = 0;
	auto status = check_view_marker(context, path, &kind, error);
	if (status == PUBLISHER_OK && !kind)
		return PUBLISHER_OK;
	char marker[1100];
	snprintf(marker, sizeof(marker), "%s.piggle-views", path);
	archive_observation file = {};
	if (status == PUBLISHER_OK && kind == 1)
		status = observe_archive(context->install, marker, &file,
			error);
	size_t length = 0;
	char *epoch = NULL;
	if (status == PUBLISHER_OK && file.size >= 96 && file.size <= 128)
		status = pl_read_private(context->install, marker, 128, &epoch,
			&length, NULL, error);
	if (status == PUBLISHER_OK && (!epoch || length != file.size ||
	    memcmp(epoch, "PGVEPO\1", 8))) {
		if (context->share_channels)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Unrecognized HOGG view marker");
	} else if (status == PUBLISHER_OK) {
		status = recover_stale_view(context, dest, saved->file, marker,
			epoch, length, file, error);
	}
	free(epoch);
	if (status != PUBLISHER_OK && status != PUBLISHER_CANCELLED) {
		px_error_context(error, "Check the archive and backup for",
			path);
		const char *reason = context->options->disable_view_recovery ?
			"view_recovery_disabled" : "view_recovery_failed";
		px_log("error", "recover_hogg_view", reason, status, path,
			"publisher", 0, 0, marker);
	}
	return status;
}

static publisher_status prepare_retained_archive(install_context *context,
	destination *dest, bool changed, publisher_error *error)
{
	const auto *options = context->options;
	if (!dest->archive || dest->recovered_view)
		return PUBLISHER_OK;
	/* An unchanged, fully scanned archive can still serve its saved
	 * views. Repair itself never activates a retained view. */
	if (options->repair && !changed && !context->saved.incomplete) {
		const auto *prior = inventory_destination(context, dest->path);
		if (prior && same_archive(&prior->file, &dest->original))
			return PUBLISHER_OK;
	}
	const auto *saved = saved_verification(context, dest->path);
	bool trusted = saved && same_archive(saved, &dest->original);
	bool pending = dest->checkpoint.kind != 0;
	if (!context->share_channels) {
		/* Retire views before accepting an external change, even when
		 * every active entry passes an ordinary repair. */
		if (trusted || pending)
			return PUBLISHER_OK;
		int cache = 0;
		auto status = pl_fs_stat(context->private_fs, "hogg-cache",
			&cache, NULL, error);
		if (status != PUBLISHER_OK || cache != 2)
			return status;
	}
	int marker = 0;
	auto status = check_view_marker(context, dest->path, &marker, error);
	if (status != PUBLISHER_OK)
		return status;
	bool available = false;
	if (!trusted) {
		if (pending && marker == 1)
			dest->retain_payloads = true;
		else if (marker == 1 && !pending)
			return pl_archive_view(context->install, dest->path,
				NULL, NULL, PL_VIEW_FORGET, NULL, &available,
				error);
		return PUBLISHER_OK;
	}
	if (!changed || options->repair)
		return PUBLISHER_OK;
	if (pending) {
		char staging[1100];
		snprintf(staging, sizeof(staging), "%s.piggle-batch",
			dest->path);
		int kind = 0;
		status = pl_fs_stat(context->install, staging, &kind, NULL,
			error);
		if (status != PUBLISHER_OK || kind) {
			dest->retain_payloads = marker == 1;
			return status;
		}
	}
	char key[160];
	status = archive_cache_key(context, dest->path, false, "view",
		key, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_mkdirs(context->private_fs, "hogg-cache", error);
	const char *temp = "hogg-cache/capture.tmp";
	if (status == PUBLISHER_OK)
		status = pl_fs_remove(context->private_fs, temp, 0, error);
	if (status == PUBLISHER_OK)
		status = pl_archive_view(context->install, dest->path,
			context->private_fs, temp, PL_VIEW_SAVE, NULL,
			&available, error);
	if (status != PUBLISHER_OK || !available)
		return status;
	archive_observation captured = {};
	status = observe_archive(context->install, dest->path, &captured,
		error);
	if (status != PUBLISHER_OK)
		return status;
	if (!same_archive(saved, &captured))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Archive changed while retaining its view");
	status = pl_fs_replace(context->private_fs, temp, context->private_fs,
		key, error);
	if (status == PUBLISHER_OK)
		status = bind_archive_view(context->private_fs, key, true,
			&available, error);
	if (status == PUBLISHER_OK)
		status = archive_cache_key(context, dest->path, true, "view",
			key, error);
	int kind = 0;
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(context->private_fs, key, &kind, NULL,
			error);
	dest->retain_payloads = true;
	if (status != PUBLISHER_OK || !kind)
		return status;
	status = bind_archive_view(context->private_fs, key, false,
		&available, error);
	if (status != PUBLISHER_OK || !available)
		return status;
	status = reserve_archive(context, dest, true, error);
	if (status == PUBLISHER_OK)
		status = pl_archive_view(context->install, dest->path,
			context->private_fs, key, PL_VIEW_PREPARE,
			dest->checkpoint.prepare_id, &available, error);
	if (status != PUBLISHER_OK || !available)
		return status;
	dest->direct = true;
	dest->check_prepared_view = true;
	status = observe_archive(context->install, dest->path,
		&dest->prepared_file, error);
	if (status == PUBLISHER_OK) {
		dest->fresh_stage_verified =
			same_archive(saved, &dest->prepared_file);
		status = checkpoint_destination(context, dest, error);
	}
	if (status == PUBLISHER_OK)
		status = px_progress(options->progress, options->state,
			"archive-view", dest->path, 1, 1, error);
	return status;
}
/* The snapshots already established that this verified archive differs.
 * A missing retained view falls back to normal edit planning. */
static publisher_status try_retained_view(install_context *context,
	destination *dest, publisher_error *error)
{
	char key[160];
	auto status = archive_cache_key(context, dest->path, true, "view",
		key, error);
	int kind = 0;
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(context->private_fs, key, &kind, NULL,
			error);
	bool bound = false;
	if (status == PUBLISHER_OK && kind == 1)
		status = bind_archive_view(context->private_fs, key, false,
			&bound, error);
	if (status != PUBLISHER_OK || !bound)
		return status;

	return prepare_retained_archive(context, dest, true, error);
}
#endif

static publisher_status plan_archive_update(install_context *context,
	destination *dest, publisher_error *error)
{
	if (!strings_has(&context->saved.owned, dest->path))
		return verify_destination(context, dest, error);
	archive_observation old = {};
	publisher_status status = observe_archive(context->install, dest->path,
		&old, error);
	if (status != PUBLISHER_OK)
		return status;
	const auto *saved = saved_destination(context, dest->path);
	if (context->reuse_staged_verification && saved && saved->is_archive &&
	    same_archive(&old, &saved->file) &&
	    archive_redo_absent(context->install, dest->path)) {
		if (same_archive_membership(context, dest, saved)) {
			dest->verified_file = old;
			return PUBLISHER_OK;
		}
#ifdef PL_PIGGLE_RETENTION
		if (context->share_channels && old.writable && old.links == 1 &&
		    !dest->checkpoint.kind && !dest->recovered_view &&
		    same_archive(&old, &dest->original)) {
			status = try_retained_view(context, dest, error);
			if (status != PUBLISHER_OK || dest->check_prepared_view)
				return status;
		}
#endif
	}
	if (!old.writable || old.links != 1)
		return verify_destination(context, dest, error);

	const archive_observation *verified = &old;
#ifdef PL_PIGGLE_SESSION
	if (dest->checkpoint_base_verified)
		verified = checkpoint_base(context, dest);
#endif
	mark_entry_verification(context, dest, verified);
	pl_archive_edits edits = {};
	const auto *options = context->options;
	size_t jobs = options->jobs ? options->jobs : (size_t)PL_DEFAULT_JOBS;
	bool recover = may_recover_archive(context, dest->path, old.identity);
	bool recovered = false;
	status = pl_archive_plan_edits(context->install, dest->path,
		dest->files, dest->count, &edits, recover, &recovered,
		options->progress, options->state, error, options->repair,
		jobs);
	if (status == PUBLISHER_OK && recovered) {
		pl_archive_edits_free(&edits);
		archive_observation replayed = {};
		status = observe_archive(context->install, dest->path,
			&replayed, error);
		if (status == PUBLISHER_OK &&
			(strcmp(old.identity, replayed.identity) ||
			 !replayed.writable || replayed.links != 1))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Archive changed during journal recovery");
		if (status == PUBLISHER_OK) {
			old = replayed;
			dest->original = replayed;
			mark_entry_verification(context, dest, NULL);
			status = pl_archive_plan_edits(context->install,
				dest->path, dest->files, dest->count, &edits,
				false, NULL, options->progress, options->state,
				error, options->repair, jobs);
		}
	}
	archive_observation current = {};
	if (status == PUBLISHER_OK)
		status = observe_archive(context->install, dest->path, &current,
			error);
	if (status == PUBLISHER_OK && !same_archive(&old, &current))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Archive changed while planning edits");
	if (status == PUBLISHER_OK &&
	    (edits.write_count || edits.removal_count)) {
		dest->edit = (planned_archive_edits *)malloc(
			sizeof(*dest->edit));
		if (dest->edit) {
			bool rebuild = false;
#ifndef PL_PIGGLE_SESSION
			rebuild = dest->checkpoint.kind != PL_TXN_EDIT &&
				should_rebuild_archive(&edits, old.size);
#endif
			for (size_t i = 0; i < edits.write_count; ++i) {
				const auto &write = edits.writes[i];
				if (write.bad_payload)
					mark_rejected_payload(context, dest,
						write.file->info, true);
				size_t index = write.file - dest->files;
				dest->files[index].payload_verified = false;
			}
			if (rebuild) {
				mark_entry_verification(context, dest, NULL);
				pl_archive_edits_free(&edits);
			}
			*dest->edit = {old, edits, rebuild};
#ifdef PL_PIGGLE_RETENTION
			if (!dest->retain_payloads)
				return prepare_retained_archive(context, dest,
					true, error);
			return PUBLISHER_OK;
#else
			return PUBLISHER_OK;
#endif
		}
		status = plan_memory(error);
	}
	if (status == PUBLISHER_OK)
		dest->verified_file = current;
	pl_archive_edits_free(&edits);
#ifdef PL_PIGGLE_RETENTION
	if (status == PUBLISHER_OK)
		status = prepare_retained_archive(context, dest, false, error);
#endif
	return status;
}

static bool replaces_archive(const destination *dest)
{
	const auto &op = dest->checkpoint;
	return dest->archive &&
		(op.kind == PL_TXN_REPLACE ||
		 (op.kind == PL_TXN_ARCHIVE && *op.staged)) &&
		*op.old_identity;
}

static publisher_status match_archive_original(const destination *dest,
	const archive_observation *observed, publisher_error *error)
{
	const auto &op = dest->checkpoint;
	char stamp[160];
	format_observation(*observed, stamp);
	if (strcmp(observed->identity, op.old_identity) ||
	    strcmp(stamp, op.old_stamp))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Archive changed before replacement");
	return PUBLISHER_OK;
}

static publisher_status load_checkpoint_destinations(install_context *context,
	publisher_error *error)
{
	size_t count = pl_transaction_operation_count(context->transaction);
	for (size_t i = 0; i < count; ++i) {
		const auto &op = *pl_transaction_operation_at(
			context->transaction, i);
		if (op.kind == PL_TXN_MIGRATE) {
			if (context->saved.release ||
			    !pl_transaction_committed(context->transaction))
				return px_fail(error, PUBLISHER_INTEGRITY,
					"Unexpected migration record");
			context->migrating = true;
			continue;
		}
		if (op.kind == PL_TXN_CREATE_DIRECTORY &&
			op.phase == PL_TXN_APPLIED) {
			publisher_status status = strings_add(
				&context->saved.directories, op.path, error);
			if (status != PUBLISHER_OK)
				return status;
			continue;
		}
		if (op.kind != PL_TXN_REPLACE && op.kind != PL_TXN_RELOCATE &&
		    op.kind != PL_TXN_KEEP && op.kind != PL_TXN_EDIT &&
		    op.kind != PL_TXN_ARCHIVE)
			continue;
		destination *dest = find_destination(context, op.path);
		if (!dest)
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Destination absent from pinned release");
		/* A replan before commit releases the original donor. After
		 * commit it may already have moved out of the public tree. */
		if (dest->checkpoint.kind == PL_TXN_RELOCATE &&
		    i < pl_transaction_precommit_count(context->transaction))
			inventory_destination(context,
				dest->checkpoint.staged)->relocating = false;
		if (op.kind == PL_TXN_RELOCATE) {
			auto *source = inventory_destination(context,
				op.staged);
			if (!dest->archive || !source || source->relocating ||
			    strcmp(source->file.identity, op.identity) ||
			    find_destination(context, op.staged))
				return px_fail(error, PUBLISHER_INTEGRITY,
					"Invalid archive relocation source");
			source->relocating = true;
		}
		dest->checkpoint = op;
	}
	return PUBLISHER_OK;
}

/* Rename changes the native change time even without a content write. */
static bool matches_renamed_file(const archive_observation &before,
	const archive_observation &after)
{
	return observed_single_file(before) && observed_single_file(after) &&
		!strcmp(before.identity, after.identity) &&
		before.size == after.size &&
		before.writable == after.writable &&
		!memcmp(before.times, after.times, 2 * sizeof(before.times[0]));
}

static bool relocation_source_matches(install_context *context,
	const pl_verified_destination *source)
{
	archive_observation observed = {};
	return archive_redo_absent(context->install, source->path) &&
		observe_archive(context->install, source->path, &observed,
			NULL) == PUBLISHER_OK &&
		same_archive(&source->file, &observed);
}

static publisher_status read_checkpoint_destination(install_context *context,
	destination *dest, publisher_error *error)
{
	const auto &op = dest->checkpoint;
#ifdef PL_PIGGLE_RETENTION
	if (cached_whole_archive(dest)) {
		char key[160];
		auto status = archive_cache_key(context, dest->path, true,
			"hogg", key, error);
		if (status != PUBLISHER_OK)
			return status;
		if (strcmp(key, op.staged))
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Wrong cached archive in transaction");
	}
#endif
	if (op.kind == PL_TXN_KEEP) {
		dest->retained = 1;
		archive_observation current = {};
		publisher_status status = observe_archive(context->install,
			dest->path, &current, error);
		char stamp[160];
		format_observation(current, stamp);
		if (status == PUBLISHER_OK &&
		    (!context->options->repair ||
		     pl_transaction_repair(context->transaction)) &&
		    !strcmp(current.identity, op.old_identity) &&
		    !strcmp(stamp, op.old_stamp))
			dest->verified_file = current;
		return status;
	}
	int kind = 0;
	archive_observation observed = {};
	publisher_status status = inspect_path(context, dest->path, &kind,
		error);
	if (status == PUBLISHER_OK && kind == 1)
		status = observe_archive(context->install, dest->path,
			&observed, error);
	if (status != PUBLISHER_OK)
		return status;
	const bool committed = pl_transaction_committed(context->transaction);
	if ((op.kind == PL_TXN_REPLACE || op.kind == PL_TXN_RELOCATE ||
	     (op.kind == PL_TXN_ARCHIVE && *op.staged)) && committed &&
	    !strcmp(observed.identity, op.identity) && *op.identity) {
		status = strings_add(&context->saved.owned, dest->path, error);
		if (status == PUBLISHER_OK)
			status = verify_destination(context, dest, error);
		if (status == PUBLISHER_OK) {
			dest->activated = 1;
			return status;
		}
		if (status != PUBLISHER_INTEGRITY)
			return status;
		px_clear(error);
		dest->original = observed;
		dest->checkpoint = {};
		dest->resume_replace = true;
		return PUBLISHER_OK;
	}
	/* Activation can stop after backing up the old loose file but
	 * before moving the staged replacement into place. */
	if (strcmp(observed.identity, op.old_identity) &&
	    !(committed && !kind && migrating_loose(context, dest)))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Destination changed during pending update");
	if (op.kind == PL_TXN_RELOCATE) {
		auto *source = inventory_destination(context, op.staged);
		if (relocation_source_matches(context, source))
			return PUBLISHER_OK;
		if (committed) {
			archive_observation held = {};
			status = observe_archive(context->private_fs,
				dest->staged, &held, error);
			if (status == PUBLISHER_OK &&
			    matches_renamed_file(source->file, held))
				return PUBLISHER_OK;
			if (status != PUBLISHER_OK &&
			    status != PUBLISHER_NOT_FOUND)
				return status;
			px_clear(error);
			status = inspect_path(context, op.staged, &kind, error);
			if (status != PUBLISHER_OK)
				return status;
			if (kind == 1)
				return px_fail(error, PUBLISHER_CONFLICT,
					"Relocation source changed");
			/* The donor was moved and its private stage was lost.
			 * Acquire a new replacement from the pinned release. */
			dest->resume_replace = true;
		} else
			source->relocating = false;
		dest->checkpoint = {};
		return PUBLISHER_OK;
	}
	if (replaces_archive(dest)) {
		status = match_archive_original(dest, &observed, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	if (op.kind == PL_TXN_ARCHIVE) {
#ifdef PL_PIGGLE_SESSION
		dest->direct = true;
		const bool staged = *op.staged;
		auto *fs = staged ? context->private_fs : context->install;
		const char *path = staged ? op.staged : dest->path;
		if (staged) {
			archive_observation archive = {};
			status = observe_archive(fs, path, &archive, error);
			if (status == PUBLISHER_NOT_FOUND && committed) {
				px_clear(error);
				dest->original = observed;
				dest->checkpoint = {};
				dest->direct = false;
				dest->resume_replace = true;
				return PUBLISHER_OK;
			}
			if (status != PUBLISHER_OK)
				return status;
			if (strcmp(archive.identity, op.identity))
				return px_fail(error, PUBLISHER_CONFLICT,
					"Pending HOGG identity changed");
		}
		const auto *base = staged ? NULL :
			checkpoint_base(context, dest);
		bool prepared = false, stable = false;
		status = pl_archive_session_inspect(fs, path, op.prepare_id,
			&prepared, &stable, error);
		if (status != PUBLISHER_OK)
			return status;
		if (prepared) {
			dest->check_prepared_view = !staged && !committed;
			if (base) {
				dest->checkpoint_base_verified = true;
				mark_entry_verification(context, dest, base);
			}
			if (op.phase == PL_TXN_RESERVED)
				return checkpoint_destination(context, dest,
					error);
			return PUBLISHER_OK;
		}
		if (op.phase == PL_TXN_RESERVED) {
			if (staged)
				return PUBLISHER_OK;
			dest->original = observed;
			if (base)
				dest->checkpoint_base_verified = stable;
			status = plan_archive_update(context, dest, error);
			if (status == PUBLISHER_OK && !dest->edit)
				status = px_fail(error, PUBLISHER_INTEGRITY,
					"Missing edits for pending HOGG");
			if (status == PUBLISHER_OK)
				dest->edit->rebuild = false;
		} else if (!committed) {
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Pending HOGG prepare is missing");
		}
		return status;
#else
		return px_fail(error, PUBLISHER_UNSUPPORTED,
			"This launcher cannot resume HOGG checkpoints");
#endif
	}
	if (*op.staged) {
		archive_observation staged = {};
		status = observe_archive(context->private_fs, op.staged,
			&staged, error);
		char stamp[160];
		format_observation(staged, stamp);
		bool loose_prefix = op.kind == PL_TXN_REPLACE &&
			op.phase == PL_TXN_RESERVED;
		if (status == PUBLISHER_OK &&
		    (strcmp(staged.identity, op.identity) ||
		     (loose_prefix ? staged.links != 1 :
		      strcmp(stamp, op.stamp))))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Pending staged bytes changed");
		if (op.kind == PL_TXN_REPLACE &&
		    (status == PUBLISHER_NOT_FOUND ||
		     status == PUBLISHER_CONFLICT)) {
			px_clear(error);
			dest->original = observed;
			dest->checkpoint = {};
			dest->resume_replace = committed;
			return PUBLISHER_OK;
		}
		if (status == PUBLISHER_OK && loose_prefix) {
			format_observation(observed, stamp);
			if (dest->archive || !dest->loose ||
			    strcmp(dest->staged, op.staged) ||
			    strcmp(stamp, op.old_stamp))
				return px_fail(error, PUBLISHER_CONFLICT,
					"Reserved loose destination changed");
			dest->original = observed;
			return pl_loose_checkpoint_read(context->private_fs,
				op.staged, staged.size, &dest->loose_offset,
				error);
		}
	}
	if (status == PUBLISHER_OK && op.kind == PL_TXN_EDIT) {
		status = plan_archive_update(context, dest, error);
		if (status == PUBLISHER_OK && !dest->edit)
			dest->activated = 1;
	}
	return status;
}

struct prune_stage {
	install_context *context;
	publisher_status status;
	publisher_error *error;
};

static int prune_stage_child(const char *name, int kind, void *opaque)
{
	auto *visit = (prune_stage *)opaque;
	char path[256];
	int length = snprintf(path, sizeof(path), "stage/%s", name);
	if (length < 0 || (size_t)length >= sizeof(path)) {
		visit->status = px_fail(visit->error, PUBLISHER_CONFLICT,
			"Unexpected name in staging directory");
		return 0;
	}
	char *suffix = NULL;
	uintmax_t index = strtoumax(name, &suffix, 10);
	if (suffix != name && index < visit->context->count) {
		const auto &op = visit->context->destinations[index].checkpoint;
		const char *staged = op.kind == PL_TXN_RELOCATE ?
			visit->context->destinations[index].staged : op.staged;
		if (op.kind && !strcmp(path, staged))
			return 1;
		if (op.kind == PL_TXN_REPLACE && op.phase == PL_TXN_RESERVED &&
		    pl_loose_checkpoint_file(op.staged, path))
			return 1;
		if (op.kind == PL_TXN_ARCHIVE && *op.staged) {
			size_t size = strlen(op.staged);
			if (!strncmp(path, op.staged, size) &&
			    (!strcmp(path + size, ".piggle-batch") ||
			     !strcmp(path + size, ".piggle-prepared") ||
			     !strcmp(path + size, ".piggle-redo")))
				return 1;
		}
	}
	auto *fs = visit->context->private_fs;
	if (kind == 2)
		visit->status = clear_directory(fs, path, visit->error);
	if (visit->status == PUBLISHER_OK)
		visit->status = pl_fs_remove(fs, path, kind == 2, visit->error);
	return visit->status == PUBLISHER_OK;
}

static publisher_status prune_staging(install_context *context,
	publisher_error *error)
{
	int kind = 0;
	publisher_status status = pl_fs_stat(context->private_fs, "stage",
		&kind, NULL, error);
	if (status != PUBLISHER_OK || !kind)
		return status;
	if (kind != 2)
		return px_fail(error, PUBLISHER_CONFLICT,
			"Staging path is not a directory");
	prune_stage visit = {context, PUBLISHER_OK, error};
	status = pl_fs_list(context->private_fs, "stage", prune_stage_child,
		&visit, error);
	return visit.status == PUBLISHER_OK ? status : visit.status;
}

static publisher_status checkpoint_staging(install_context *context,
	publisher_error *error)
{
	pl_fs *parent = NULL;
	char *absolute = NULL;
	int kind = 0;
	publisher_status status = pl_fs_stat(context->private_fs, "stage",
		&kind, NULL, error);
	if (status == PUBLISHER_OK && kind)
		status = pl_fs_pin(context->private_fs, "stage/.checkpoint", 0,
			&parent, &absolute, error);
	if (status == PUBLISHER_OK && parent)
		status = pl_fs_flush(parent, error);
	free(absolute);
	pl_fs_close(&parent);
	if (status == PUBLISHER_OK)
		status = pl_transaction_checkpoint(context->transaction, error);
	return status;
}

#ifdef PL_PIGGLE_SESSION
static bool checkpoint_path_conflict(install_context *context,
	const char *path)
{
	size_t lo = 0, hi = context->count;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (strcmp(context->destinations[mid].path, path) < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	size_t length = strlen(path);
	if (lo < context->count) {
		const char *next = context->destinations[lo].path;
		if (!strncmp(next, path, length) &&
		    (!next[length] || next[length] == '/'))
			return true;
	}
	return strings_has(&context->saved.owned, path);
}

static publisher_status preflight_archive_checkpoints(install_context *context,
	publisher_error *error)
{
	const char *suffixes[] = {".piggle-batch", ".piggle-prepared",
		".piggle-redo"};
	for (size_t i = 0; i < context->count; ++i) {
		const auto *dest = &context->destinations[i];
		if (!dest->direct || (!dest->edit &&
		    (dest->checkpoint.kind != PL_TXN_ARCHIVE ||
		     *dest->checkpoint.staged)))
			continue;
		size_t size = strlen(dest->path);
		for (const char *suffix : suffixes) {
			size_t end = strlen(suffix) + 1;
			char *path = (char *)malloc(size + end);
			if (!path)
				return plan_memory(error);
			memcpy(path, dest->path, size);
			memcpy(path + size, suffix, end);
			bool conflict = checkpoint_path_conflict(context, path);
			free(path);
			if (conflict)
				return px_fail(error, PUBLISHER_CONFLICT,
					"An install path overlaps a HOGG "
					"checkpoint");
		}
	}
	return PUBLISHER_OK;
}

static void select_direct_archives(install_context *context)
{
	for (size_t i = 0; i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		if (dest->retained || dest->resume_replace ||
		    dest->checkpoint.phase >= PL_TXN_READY)
			continue;
		if (dest->archive && (dest->edit || dest->count))
			dest->direct = true;
	}
}
#endif

#ifdef PL_PIGGLE_SESSION
static void remember_fresh_session(planned_destination *job)
{
	auto *dest = job->target;
	const auto &op = dest->checkpoint;
	bool staged = *op.staged;
	auto *fs = staged ? job->context->private_fs : job->context->install;
	const char *path = staged ? op.staged : dest->path;
	bool repair_existing = job->context->options->repair &&
		(!staged || *op.old_identity);
	if (repair_existing && !job->fresh_base)
		return;
	const char *identity = staged ? op.identity : dest->edit->old.identity;
	if (observe_archive(fs, path, &dest->prepared_file, NULL) !=
	    PUBLISHER_OK || !observed_single_file(dest->prepared_file) ||
	    strcmp(dest->prepared_file.identity, identity))
		return;
	dest->fresh_stage_verified = true;
	/* All inputs to a new archive were verified during this session.
	 * Repair rechecks replacements made to an existing archive. */
	if (job->fresh_base) {
		for (size_t i = 0; i < dest->count; ++i)
			dest->files[i].payload_verified = true;
		if (!repair_existing)
			return;
	}
	for (size_t i = 0; i < job->count; ++i) {
		size_t index = job->entries[i].file - dest->files;
		dest->files[index].payload_verified = !repair_existing;
	}
}
#endif

/* A verified obsolete archive may supply all the entries at a new path.
 * Leave sparse or heavily edited archives to the normal compact builder. */
static pl_verified_destination *relocation_source(
	install_context *context, const destination *dest)
{
	if (!dest->archive || !dest->count || dest->checkpoint.kind ||
	    *dest->original.identity)
		return NULL;
	const char *version = dest->files[0].info->version;
	size_t first = first_record(context, version);
	if (first == context->saved.count)
		return NULL;
	const auto *record = context->index[first];
	const char *path = record->archive ? record_path(context->saved, record) :
		NULL;
	if (!path || strcmp(publisher_version_info(record->version)->version,
			version) || find_destination(context, path))
		return NULL;
	auto *saved = saved_destination(context, path);
	if (!saved || saved->relocating ||
	    saved->member_count != dest->count ||
	    !observed_single_file(saved->file))
		return NULL;
	uint64_t live = 0;
	for (size_t i = 0; i < dest->count; ++i) {
		const auto *info = dest->files[i].info;
		if (!previously_verified(context, info->version, path))
			return NULL;
		/* Approximate the live payload, tables, names and headers. */
		live += info->stored_size + info->header_size +
			strlen(info->name) + 64;
	}
	if (saved->file.size > live + live / 8 + 64 * 1024)
		return NULL;
	return saved;
}

static publisher_status reserve_relocation(install_context *context,
	destination *dest, pl_verified_destination *source,
	publisher_error *error)
{
	if (!relocation_source_matches(context, source))
		return PUBLISHER_OK;
	pl_transaction_operation op = {};
	op.kind = PL_TXN_RELOCATE;
	op.phase = PL_TXN_READY;
	op.path = dest->path;
	op.staged = source->path;
	op.identity = source->file.identity;
	auto status = pl_transaction_add(context->transaction, &op, error);
	if (status == PUBLISHER_OK)
		status = pl_transaction_checkpoint(context->transaction, error);
	if (status == PUBLISHER_OK) {
		size_t n = pl_transaction_operation_count(context->transaction);
		dest->checkpoint = *pl_transaction_operation_at(
			context->transaction, n - 1);
		dest->direct = false;
		source->relocating = true;
		status = px_progress(context->options->progress,
			context->options->state, "relocate", dest->path, 1, 1,
			error);
	}
	return status;
}

static publisher_status stage_relocated_archives(install_context *context,
	publisher_error *error)
{
	if (!context->reuse_staged_verification || context->options->repair ||
	    context->identical_release || !context->saved.verified_count)
		return PUBLISHER_OK;
	for (size_t i = 0; i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		auto *source = relocation_source(context, dest);
		if (source) {
			auto status = reserve_relocation(context, dest, source,
				error);
			if (status != PUBLISHER_OK)
				return status;
		}
	}
	return PUBLISHER_OK;
}

static publisher_status stage_destinations(install_context *context,
	publisher_error *error)
{
	staging_plan plan = {};
	plan.context = context;
	/* Allow a payload, a cached-header span and the next download. */
	plan.budget = staging_sync_interval(context);
	const char *stream_http = getenv("PUBLISHER_EXPERIMENT_STREAM_HTTP");
	const char *stream_long = getenv("PUBLISHER_EXPERIMENT_STREAM_LONG_HTTP");
	if (stream_long) {
		char *end;
		uintmax_t mib = strtoumax(stream_long, &end, 10);
		if (mib == 1)
			mib = 256;
		const uint64_t bytes_per_mib = 1024 * 1024;
		if (!*end && mib >= 64 && mib <= UINT64_MAX / bytes_per_mib)
			plan.stream_long_limit = mib * bytes_per_mib;
	}
	plan.stream_http = plan.stream_long_limit ||
		(stream_http && !strcmp(stream_http, "1"));
	publisher_status status = native_collisions(context, error);
	if (status == PUBLISHER_OK && context->options->adopt_legacy &&
	    !context->saved.release && context->options->legacy_install &&
	    !pl_transaction_committed(context->transaction)) {
		pl_fs *source = NULL;
		char identity[128];
		status = pl_fs_open_install(context->options->legacy_install,
			0, &source, error);
		if (status == PUBLISHER_OK)
			status = pl_fs_identity(source, identity, error);
		context->migrating = status == PUBLISHER_OK &&
			!strcmp(identity, context->identity);
		pl_fs_close(&source);
		if (context->migrating) {
			int kind = 0;
			status = pl_fs_stat(context->private_fs, "sweet-tea",
				&kind, NULL, error);
			if (status == PUBLISHER_OK && kind)
				status = px_fail(error, PUBLISHER_CONFLICT,
					"Sweet Tea backup already exists");
		}
	}
	if (status == PUBLISHER_OK && context->transaction)
		status = load_checkpoint_destinations(context, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		snprintf(dest->staged, sizeof(dest->staged), "stage/%zu%s", i,
			dest->archive ? ".hogg" : ".loose");
		if (dest->checkpoint.kind)
			status = read_checkpoint_destination(context, dest,
				error);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i)
		status = preflight_destination(context,
			&context->destinations[i], error);
#ifdef PL_PIGGLE_RETENTION
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i)
		status = preflight_view(context, &context->destinations[i],
			error);
#endif
	/* A rejected destination must not pin this release for the next
	 * channel. Preserve existing transactions throughout recovery. */
	if (status == PUBLISHER_OK && !context->transaction)
		status = pl_transaction_begin(context->private_fs,
			context->identity, context->target.release,
			&context->transaction, error, context->options->repair,
			false);
	if (status == PUBLISHER_OK && !context->target_resolved)
		status = save_transaction_target(context, error);
#ifdef PL_PIGGLE_SESSION
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		const auto *dest = &context->destinations[i];
		if ((!context->options->skip_install_piggs ||
		     context->options->legacy_install) &&
		    dest->archive && dest->count &&
		    dest->checkpoint.phase < PL_TXN_READY) {
			status = discover_piggs(context, error);
			break;
		}
	}
#endif
	if (status == PUBLISHER_OK)
		prepare_early_ranges(&plan);
	if (plan.early) {
		status = prune_staging(context, error);
		if (status == PUBLISHER_OK)
			status = pl_fs_mkdirs(context->private_fs, "stage",
				error);
		if (status == PUBLISHER_OK)
			start_early_ranges(&plan);
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		report_install_work(context, i);
		if (dest->checkpoint.kind)
			continue;
		if (pl_transaction_committed(context->transaction) &&
		    !dest->resume_replace) {
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Committed update is missing a destination");
			break;
		}
		int kind = 0;
		status = inspect_path(context, dest->path, &kind, error);
#ifdef PL_PIGGLE_RETENTION
		if (status == PUBLISHER_OK && !kind && dest->archive &&
		    context->share_channels) {
			status = restore_inactive_archive(context, dest, error);
			if (status != PUBLISHER_OK || dest->checkpoint.kind)
				continue;
		}
#endif
		if (status == PUBLISHER_OK && kind != 1 && !dest->archive)
			mark_rejected_payload(context, dest,
				dest->files[0].info, true);
		if (status == PUBLISHER_OK && kind == 1)
			status = observe_archive(context->install, dest->path,
				&dest->original, error);
		if (status == PUBLISHER_OK && kind == 1 &&
		    !dest->resume_replace) {
			status = dest->archive ?
				plan_archive_update(context, dest, error) :
				verify_destination(context, dest, error);
			if (status == PUBLISHER_OK && !dest->edit &&
			    !dest->checkpoint.kind) {
				dest->retained = 1;
				status = checkpoint_destination(context, dest,
					error);
				continue;
			}
			if (status == PUBLISHER_INTEGRITY ||
				status == PUBLISHER_NOT_FOUND) {
				if (!dest->archive)
					mark_rejected_payload(context, dest,
						dest->files[0].info, true);
				px_clear(error);
				status = PUBLISHER_OK;
			}
		}
	}
	if (status == PUBLISHER_OK)
		report_install_work(context, context->count);
#ifdef PL_PIGGLE_SESSION
	if (status == PUBLISHER_OK)
		select_direct_archives(context);
	if (status == PUBLISHER_OK)
		status = preflight_archive_checkpoints(context, error);
#endif
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		if (dest->edit && !dest->direct && !dest->edit->rebuild &&
		    !dest->edit->entries.write_count)
			status = checkpoint_destination(context, dest, error);
	}
	if (status == PUBLISHER_OK && !plan.early)
		status = prune_staging(context, error);
	if (status == PUBLISHER_OK && !plan.early)
		status = pl_fs_mkdirs(context->private_fs, "stage", error);
	if (status == PUBLISHER_OK) {
		refresh_rejected_payloads(context);
		status = stage_relocated_archives(context, error);
	}
	for (size_t i = 0; context->share_channels && status == PUBLISHER_OK &&
	     i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		if (dest->archive || dest->retained || dest->checkpoint.kind)
			continue;
		status = pl_restore_loose(context->retention,
			context->private_fs, dest->staged,
			dest->files[0].info, context->options, error);
		if (status == PUBLISHER_OK)
			status = checkpoint_destination(context, dest, error);
		else if (status == PUBLISHER_NOT_FOUND ||
			 (status == PUBLISHER_INTEGRITY &&
			  !context->options->offline)) {
			px_clear(error);
			status = PUBLISHER_OK;
		}
	}
	if (status == PUBLISHER_OK)
		status = build_stage_plan(&plan, error);
	if (status == PUBLISHER_OK && plan.pending)
		status = pl_fs_mkdirs(context->private_fs, "stage", error);
	if (status == PUBLISHER_OK && plan.pending)
		status = execute_stage_plan(&plan, error);
	publisher_status cleaned = clear_early_staging(&plan,
		status == PUBLISHER_OK ? error : NULL);
	if (status == PUBLISHER_OK)
		status = cleaned;
#ifdef PL_PIGGLE_SESSION
	if (status == PUBLISHER_CANCELLED && plan.destinations) {
		/* Workers have stopped. Save each session, including those
		 * interrupted between consecutive batches of entries. */
		for (size_t i = 0; i < context->count; ++i) {
			auto *session = plan.destinations[i].session;
			if (!session)
				continue;
			publisher_status saved = pl_archive_session_checkpoint(
				session, status == PUBLISHER_CANCELLED ?
				error : NULL);
			if (status == PUBLISHER_CANCELLED &&
			    saved != PUBLISHER_OK)
				status = saved;
		}
	}
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		auto *job = &plan.destinations[i];
		if (job->session) {
			if (context->options->repair && job->fresh_session)
				observe_repair_write(job, false);
			status = pl_archive_session_prepare(&job->session,
				error);
			if (status == PUBLISHER_OK && job->fresh_session)
				remember_fresh_session(job);
			if (status == PUBLISHER_OK)
				status = checkpoint_destination(context,
					job->target, error);
		}
	}
#endif
	if (context->transaction &&
	    (status == PUBLISHER_OK || status == PUBLISHER_CANCELLED)) {
		publisher_status synced = checkpoint_staging(context, error);
		if (synced != PUBLISHER_OK)
			status = synced;
	}
	free_stage_plan(&plan);
#ifdef PL_PIGGLE_SESSION
	/* Release donor read handles before publishing destinations. A PIGG
	 * in the destination tree can itself be replaced by the release. */
	for (size_t i = 0; i < context->pigg_count; ++i)
		pl_archive_source_close(&context->piggs[i], NULL);
	free(context->piggs);
	for (size_t i = 0; i < context->pigg_entry_count; ++i)
		free(context->pigg_entries[i].name);
	free(context->pigg_entries);
	pl_fs_close(&context->legacy_install);
#endif
	status = close_saved_archives(context, status, error);
	if (status == PUBLISHER_OK)
		report_install_work(context, context->work_completed + 1);
	return status;
}

struct cleanup_visit {
	pl_fs *fs;
	const char *parent;
	publisher_status status;
	publisher_error *error;
};

static publisher_status clear_directory(
	pl_fs *fs, const char *path, publisher_error *error);

static int clear_child(const char *name, int kind, void *opaque)
{
	cleanup_visit *visit = (cleanup_visit *)opaque;
	char *path = px_join(visit->parent, name);
	if (!path) {
		visit->status = px_fail(visit->error, PUBLISHER_MEMORY,
			"Staging cleanup allocation failed");
		return 0;
	}
	if (kind == 2)
		visit->status = clear_directory(visit->fs, path, visit->error);
	else if (kind != 1)
		visit->status = px_fail(visit->error, PUBLISHER_CONFLICT,
			"Unsafe file in private staging");
	if (visit->status == PUBLISHER_OK)
		visit->status =
			pl_fs_remove(visit->fs, path, kind == 2, visit->error);
	free(path);
	return visit->status == PUBLISHER_OK;
}

static publisher_status clear_directory(
	pl_fs *fs, const char *path, publisher_error *error)
{
	int kind = 0;
	publisher_status status = pl_fs_stat(fs, path, &kind, NULL, error);
	if (status != PUBLISHER_OK || !kind)
		return status;
	if (kind != 2)
		return px_fail(error, PUBLISHER_CONFLICT,
			"Staging path is not a directory");
	cleanup_visit visit = {fs, path, PUBLISHER_OK, error};
	status = pl_fs_list(fs, path, clear_child, &visit, error);
	return visit.status == PUBLISHER_OK ? status : visit.status;
}

static publisher_status observe_stream(FILE *file, char identity[128],
	archive_observation *observation, publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
#ifdef _WIN32
	BY_HANDLE_FILE_INFORMATION info{};
	HANDLE handle = (HANDLE)_get_osfhandle(_fileno(file));
	if (!GetFileInformationByHandle(handle, &info))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot inspect staged file identity");
	else
		snprintf(identity, 128, "file:%lu:%lu:%lu",
			(unsigned long)info.dwVolumeSerialNumber,
			(unsigned long)info.nFileIndexHigh,
			(unsigned long)info.nFileIndexLow);
	if (observation && status == PUBLISHER_OK) {
		FILE_BASIC_INFO basic = {};
		if (!GetFileInformationByHandleEx(handle, FileBasicInfo,
			&basic, sizeof(basic)))
			status = px_fail(error, PUBLISHER_IO,
				"Cannot observe archive file timestamps");
		observation->size = ((uint64_t)info.nFileSizeHigh << 32) |
			info.nFileSizeLow;
		observation->links = info.nNumberOfLinks;
		observation->times[0] = basic.LastWriteTime.QuadPart;
		observation->times[2] = basic.ChangeTime.QuadPart;
		observation->writable =
			!(info.dwFileAttributes & FILE_ATTRIBUTE_READONLY);
	}
#else
	struct stat info;
	if (fstat(fileno(file), &info))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot inspect staged file identity");
	else
		snprintf(identity, 128, "file:%ju:%ju",
			(uintmax_t)info.st_dev, (uintmax_t)info.st_ino);
	if (observation && status == PUBLISHER_OK) {
		observation->size = info.st_size;
		observation->links = info.st_nlink;
#ifdef __APPLE__
		struct timespec modified = info.st_mtimespec;
		struct timespec changed = info.st_ctimespec;
#else
		struct timespec modified = info.st_mtim;
		struct timespec changed = info.st_ctim;
#endif
		observation->times[0] = modified.tv_sec;
		observation->times[1] = modified.tv_nsec;
		observation->times[2] = changed.tv_sec;
		observation->times[3] = changed.tv_nsec;
		observation->writable =
			(info.st_mode & (S_IWUSR | S_IWGRP | S_IWOTH)) != 0;
	}
#endif
	return status;
}

static publisher_status observe_file(pl_fs *fs, const char *path,
	char identity[128], archive_observation *observation,
	publisher_error *error)
{
	FILE *file = NULL;
	publisher_status status = pl_fs_read(fs, path, &file, error);
	if (status != PUBLISHER_OK)
		return status;
	status = observe_stream(file, identity, observation, error);
	if (fclose(file) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close staged identity file");
	return status;
}

static publisher_status file_identity(pl_fs *fs, const char *path,
	char out[128], publisher_error *error)
{
	return observe_file(fs, path, out, NULL, error);
}

static publisher_status observe_archive(pl_fs *fs, const char *path,
	archive_observation *out, publisher_error *error)
{
	*out = {};
	return observe_file(fs, path, out->identity, out, error);
}

static publisher_status recover_attempts(
	install_context *context, publisher_error *error)
{
	for (size_t i = 0; i < context->saved.attempt_count; ++i) {
		const pl_attempt *attempt = &context->saved.attempts[i];
		int kind = 0;
		publisher_status status =
			inspect_path(context, attempt->path, &kind, error);
		if (status != PUBLISHER_OK)
			return status;
		if (kind != 1)
			continue;
		char identity[128];
		status = file_identity(
			context->install, attempt->path, identity, error);
		if (status == PUBLISHER_OK &&
			!strcmp(identity, attempt->identity))
			status = strings_add(
				&context->saved.owned, attempt->path, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	return PUBLISHER_OK;
}

static int longest_first(const void *left, const void *right)
{
	size_t a = strlen(*(const char *const *)left);
	size_t b = strlen(*(const char *const *)right);
	return a > b ? -1 : a < b ? 1 : 0;
}

#ifdef PL_PIGGLE_RETENTION
static publisher_status stash_inactive_archive(install_context *context,
	const char *path, const pl_verified_destination *saved, bool *moved,
	publisher_error *error)
{
	const auto *release =
		publisher_release_info_get(context->saved.release);
	if (!release || !saved || !context->share_channels)
		return PUBLISHER_OK;
	size_t i = 0;
	while (i < release->archive_count && strcmp(path,
	       pl_destination_path(&context->saved, release->archives[i])))
		++i;
	if (i == release->archive_count)
		return PUBLISHER_OK;
	archive_observation current = {};
	auto status = observe_archive(context->install, path, &current, error);
	if (status != PUBLISHER_OK || !same_archive(&current, &saved->file))
		return status;
	char key[160];
	status = archive_cache_key(context, path, false, "hogg", key, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_mkdirs(context->private_fs, "hogg-cache", error);
	int marker = 0;
	bool forgotten;
	if (status == PUBLISHER_OK)
		status = check_view_marker(context, path, &marker, error);
	if (status == PUBLISHER_OK && marker)
		status = pl_archive_view(context->install, path, NULL, NULL,
			PL_VIEW_FORGET, NULL, &forgotten, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_replace(context->install, path,
			context->private_fs, key, error);
	*moved = status == PUBLISHER_OK;
	return status;
}
#endif

static publisher_status remove_obsolete(
	install_context *context, publisher_error *error)
{
	for (size_t i = 0; i < context->saved.owned.count; ++i) {
		const char *path = context->saved.owned.items[i];
		if (find_destination(context, path))
			continue;
		publisher_status status = px_progress(
			context->options->progress, context->options->state,
			"remove", path, i, context->saved.owned.count, error);
		if (status != PUBLISHER_OK)
			return status;
		int kind = 0;
		status = inspect_path(context, path, &kind, error);
		if (status == PUBLISHER_OK && kind == 1) {
			const auto *saved = inventory_destination(context,
				path);
			if (saved && saved->relocating)
				return px_fail(error, PUBLISHER_CONFLICT,
					"A file appeared at the old "
					"archive path");
#ifdef PL_PIGGLE_RETENTION
			bool moved = false;
			status = stash_inactive_archive(context, path, saved,
				&moved, error);
			if (status != PUBLISHER_OK)
				return status;
			if (moved)
				continue;
#endif
			status = pl_fs_remove(context->install, path, 0, error);
		}
		if (status != PUBLISHER_OK)
			return status;
	}
	if (context->saved.directories.count > 1)
		qsort(context->saved.directories.items,
			context->saved.directories.count, sizeof(char *),
			longest_first);
	for (size_t i = 0; i < context->saved.directories.count; ++i) {
		const char *path = context->saved.directories.items[i];
		int kind = 0;
		publisher_status status =
			inspect_path(context, path, &kind, error);
		if (status != PUBLISHER_OK)
			return status;
		if (kind != 2)
			continue;
		int empty = 0;
		status = pl_fs_empty(context->install, path, &empty, error);
		if (status == PUBLISHER_OK && empty &&
			strings_has(&context->target.directories, path))
			continue;
		if (status == PUBLISHER_OK && empty)
			status = pl_fs_remove(context->install, path, 1, error);
		if (status != PUBLISHER_OK)
			return status;
		if (!empty) {
			status = strings_add(
				&context->target.directories, path, error);
			if (status != PUBLISHER_OK)
				return status;
		}
	}
	return PUBLISHER_OK;
}

static publisher_status make_parents(install_context *context,
	const char *path, publisher_error *error)
{
	char *copy = px_strdup(path);
	if (!copy)
		return px_fail(
			error, PUBLISHER_MEMORY, "Parent allocation failed");
	publisher_status status = PUBLISHER_OK;
	for (char *slash = strchr(copy, '/'); slash;
		slash = strchr(slash + 1, '/')) {
		*slash = 0;
		int created = 0;
		status = pl_fs_mkdir(context->install, copy, &created, error);
		if (status == PUBLISHER_OK && created)
			status = strings_add(
				&context->target.directories, copy, error);
		if (status == PUBLISHER_OK && created) {
			pl_transaction_operation op = {};
			op.kind = PL_TXN_CREATE_DIRECTORY;
			op.phase = PL_TXN_APPLIED;
			op.path = copy;
			status = pl_transaction_add(context->transaction, &op,
				error);
			if (status == PUBLISHER_OK)
				status = pl_transaction_checkpoint(
					context->transaction, error);
		}
		*slash = '/';
		if (status != PUBLISHER_OK)
			break;
	}
	free(copy);
	return status;
}

struct archive_edit_guard {
	pl_fs *fs;
	const destination *dest;
};

static publisher_status validate_edit_source(void *state, size_t completed,
	publisher_error *error)
{
	const auto *guard = (const archive_edit_guard *)state;
	const auto *dest = guard->dest;
	archive_observation current = {};
	publisher_status status = observe_archive(guard->fs, dest->path,
		&current, error);
	if (status != PUBLISHER_OK)
		return status;
	const auto *old = &dest->edit->old;
	if (strcmp(old->identity, current.identity) || current.links != 1 ||
		!current.writable ||
		(!completed && !same_archive(old, &current)))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Archive changed before applying edits");
	return PUBLISHER_OK;
}

static publisher_status validate_archive_original(install_context *context,
	const destination *dest, publisher_error *error)
{
	archive_observation observed = {};
	publisher_status status = observe_archive(context->install, dest->path,
		&observed, error);
	if (status == PUBLISHER_OK || status == PUBLISHER_NOT_FOUND)
		status = match_archive_original(dest, &observed, error);
	return status;
}

static publisher_status activate_staged(install_context *context,
	const destination *dest, const char *path, int kind,
	publisher_error *error)
{
	if (dest->checkpoint.kind == PL_TXN_RELOCATE) {
		const auto *source = inventory_destination(context,
			dest->checkpoint.staged);
		archive_observation held = {};
		auto status = observe_archive(context->private_fs, path, &held,
			error);
		if (status != PUBLISHER_OK)
			return status;
		if (!matches_renamed_file(source->file, held))
			return px_fail(error, PUBLISHER_CONFLICT,
				"Relocated archive changed before activation");
	}
	if (replaces_archive(dest)) {
		publisher_status status = validate_archive_original(context,
			dest, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	return kind == 1 ? pl_fs_replace(context->private_fs, path,
		context->install, dest->path, error) :
		pl_fs_move(context->private_fs, path, context->install,
			dest->path, error);
}

/* Reuse a durable inventory serialization only while its file observation
 * matches the one made by this process after saving it. */
static publisher_status save_transaction_target(install_context *context,
	publisher_error *error)
{
	pl_fs *fs = pl_transaction_target(context->transaction);
	archive_observation current = {};

	if (*context->checkpoint_digest &&
	    (observe_archive(fs, "state.json", &current, NULL) !=
	     PUBLISHER_OK ||
	     !same_archive(&current, &context->target_saved)))
		*context->checkpoint_digest = 0;
	publisher_status status = pl_checkpoint_save(fs, context->identity,
		pl_transaction_token(context->transaction),
		&context->target, context->checkpoint_digest, error,
		&context->checkpoint_validation);

	if (status == PUBLISHER_OK &&
	    (observe_archive(fs, "state.json", &context->target_saved, NULL) !=
	     PUBLISHER_OK || (!context->target_saved.times[2] &&
	     !context->target_saved.times[3])))
		*context->checkpoint_digest = 0;
	return status;
}

static void invalidate_stage_verification(install_context *context,
	destination *dest)
{
	if (dest->fresh_stage_verified && dest->archive)
		mark_entry_verification(context, dest, NULL);
	dest->fresh_stage_verified = false;
}

static bool matches_fresh_stage(const destination *dest, pl_fs *fs,
	const char *path, archive_observation *observed)
{
	if (!dest->fresh_stage_verified ||
	    observe_archive(fs, path, observed, NULL) != PUBLISHER_OK ||
	    !observed_single_file(*observed))
		return false;
	if (dest->archive)
		return same_archive(observed, &dest->prepared_file);
	char stamp[160];
	format_observation(*observed, stamp);
	return !strcmp(observed->identity, dest->checkpoint.identity) &&
		!strcmp(stamp, dest->checkpoint.stamp);
}

/* Rename can change ctime. Exclude writers across that interval and check
 * the full pre-rename observation on the guard's own file handle. */
static FILE *guard_verified_rename(pl_fs *fs, const char *path,
	const archive_observation &expected)
{
	if (!observed_single_file(expected) ||
	    (!expected.times[0] && !expected.times[1]))
		return NULL;
	FILE *guard = pl_fs_guard_rename(fs, path);
	if (!guard)
		return NULL;
	archive_observation observed = {};
	if (observe_stream(guard, observed.identity, &observed, NULL) ==
	    PUBLISHER_OK && same_archive(&expected, &observed))
		return guard;
	fclose(guard);
	return NULL;
}

/* Move each donor through the private stage after commit. This also handles
 * layouts where the old filename must become a parent directory. Recovery
 * can find the same physical file at the old, staged or installed name. */
static publisher_status prepare_relocations(install_context *context,
	bool committed, publisher_error *error)
{
	for (size_t i = 0; i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		const auto &op = dest->checkpoint;
		if (op.kind != PL_TXN_RELOCATE || dest->activated)
			continue;
		const auto *source = inventory_destination(context, op.staged);
		archive_observation held = {};
		if (committed) {
			auto status = observe_archive(context->private_fs,
				dest->staged, &held, error);
			if (status != PUBLISHER_NOT_FOUND &&
			    status != PUBLISHER_OK)
				return status;
			px_clear(error);
		}
		if (!*held.identity) {
			if (!relocation_source_matches(context, source))
				return px_fail(error, PUBLISHER_CONFLICT,
					"Source archive changed before "
					"relocation");
			if (!committed)
				continue;
			/* Keep the guard across both renames. Windows change
			 * time can miss a write between the moves. */
			if (context->reuse_staged_verification &&
			    !context->options->repair)
				dest->relocation_guard = guard_verified_rename(
					context->install, op.staged,
					source->file);
			auto status = pl_fs_move(context->install, op.staged,
				context->private_fs, dest->staged, error);
			if (status == PUBLISHER_OK)
				status = observe_archive(context->private_fs,
					dest->staged, &held, error);
			if (status != PUBLISHER_OK)
				return status;
			if (strcmp(held.identity, source->file.identity)) {
				/* A replacement raced the rename. Put it back
				 * without overwriting a new public file. */
				status = pl_fs_move(context->private_fs,
					dest->staged, context->install,
					op.staged, error);
				if (status != PUBLISHER_OK)
					return status;
			}
		}
		if (!matches_renamed_file(source->file, held))
			return px_fail(error, PUBLISHER_CONFLICT,
				"Relocated archive changed in staging");
		if (dest->relocation_guard) {
			dest->prepared_file = held;
			dest->fresh_stage_verified = true;
			for (size_t j = 0; j < dest->count; ++j)
				dest->files[j].payload_verified = true;
		}
	}
	return PUBLISHER_OK;
}

/* A retry can see a parent created just before its journal entry. */
static bool target_needs_directory(const install_context *context,
	const char *path)
{
	size_t length = strlen(path);
	for (size_t i = 0; i < context->count; ++i) {
		const char *file = context->destinations[i].path;
		if (!strncmp(file, path, length) && file[length] == '/')
			return true;
	}
	return false;
}

#ifdef PL_PIGGLE_RETENTION
static publisher_status verify_pending_view(install_context *context,
	destination *dest, publisher_error *error)
{
	archive_observation before = {}, after = {};
	auto status = observe_archive(context->install, dest->path, &before,
		error);
	if (status != PUBLISHER_OK)
		return status;
	/* Only a fresh prepare checked both the release/path binding and
	 * Piggle's retention epoch. The saved table refers to previously
	 * verified extents. Check the archive around the whole metadata
	 * scan instead of reopening each payload for verification. */
	bool reuse = context->reuse_staged_verification &&
		dest->fresh_stage_verified && observed_single_file(before);
	if (reuse && !same_archive(&before, &dest->prepared_file))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Archive changed after preparing retained view");
	bool retained = false;
	auto *options = context->options;
	status = pl_archive_verify_prepared(context->install, dest->path,
		dest->checkpoint.prepare_id, dest->files, dest->count,
		options->progress, options->state, &retained, error, reuse);
	if (status == PUBLISHER_INTEGRITY && retained) {
		char key[160];
		if (archive_cache_key(context, dest->path, true, "view.sha256",
		    key, NULL) == PUBLISHER_OK)
			pl_fs_remove(context->private_fs, key, 0, NULL);
	}
	if (status != PUBLISHER_OK || !retained)
		return status;
	status = observe_archive(context->install, dest->path, &after, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!same_archive(&before, &after))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Archive changed during retained payload verification");
	dest->prepared_file = after;
	dest->fresh_stage_verified = true;
	for (size_t i = 0; i < dest->count; ++i)
		dest->files[i].payload_verified = true;
	return PUBLISHER_OK;
}
#endif

/* The client opens every PIGG alongside assets.hogg. Retire those
 * archives and superseded loose files only once staging has succeeded.
 * Journal the moves in the commit frame so discard never touches them. */
static bool legacy_pigg(const char *path)
{
	const char *ext = strrchr(path, '.');
	return !strncmp(path, "piggs/", 6) && !strchr(path + 6, '/') &&
		ext && curl_strequal(ext, ".pigg");
}

static publisher_status plan_legacy_move(install_context *context,
	const char *path, publisher_error *error)
{
	archive_observation file = {};
	auto status = observe_archive(context->install, path, &file, error);
	if (status != PUBLISHER_OK)
		return status;
	if (!legacy_pigg(path)) {
		for (size_t i = 0; i < context->count; ++i) {
			const auto &dest = context->destinations[i];
#ifdef _WIN32
			if (!curl_strequal(dest.path, path))
#else
			if (strcmp(dest.path, path))
#endif
				continue;
			if (strcmp(file.identity, dest.checkpoint.old_identity))
				return px_fail(error, PUBLISHER_CONFLICT,
					"Game file changed during migration");
			/* Matching files become owned after verification. */
			if (dest.retained)
				return PUBLISHER_OK;
			break;
		}
	}
	char stamp[160];
	format_observation(file, stamp);
	pl_transaction_operation op = {};
	op.kind = PL_TXN_MIGRATE;
	op.phase = PL_TXN_READY;
	op.path = path;
	op.identity = file.identity;
	op.stamp = stamp;
	return pl_transaction_add(context->transaction, &op, error);
}

static publisher_status plan_migration(install_context *context,
	publisher_error *error)
{
	struct migration {
		install_context *context;
		publisher_error *error;
		publisher_status status;
		bool piggs;
	} plan = {context, error, PUBLISHER_OK, false};
	auto visit = [](const char *name, int kind, void *state) -> int {
		auto *plan = (migration *)state;
		if (kind != 1)
			return 1;
		if (!plan->piggs && !legacy_game_file(name))
			return 1;
		char *path = plan->piggs ? px_join("piggs", name) :
			px_strdup(name);
		if (!path)
			plan->status = plan_memory(plan->error);
		else if (!plan->piggs || legacy_pigg(path))
			plan->status = plan_legacy_move(plan->context, path,
				plan->error);
		free(path);
		return plan->status == PUBLISHER_OK;
	};
	publisher_error listed = {};
	auto status = pl_fs_list(context->install, "", visit, &plan, &listed);
	int kind = 0;
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(context->install, "piggs", &kind, NULL,
			&listed);
	if (status == PUBLISHER_OK && kind == 2) {
		plan.piggs = true;
		status = pl_fs_list(context->install, "piggs", visit, &plan,
			&listed);
	}
	if (plan.status != PUBLISHER_OK)
		return plan.status;
	if (status != PUBLISHER_OK && error)
		*error = listed;
	return status;
}

static publisher_status migrate_file(install_context *context,
	const pl_transaction_operation &op, const char *backup,
	publisher_error *error)
{
	int kind = 0;
	auto status = pl_fs_stat(context->private_fs, backup, &kind, NULL,
		error);
	archive_observation file = {};
	if (status == PUBLISHER_OK)
		status = observe_archive(kind ? context->private_fs :
			context->install, kind ? backup : op.path, &file,
			error);
	if (status != PUBLISHER_OK)
		return status;
	char stamp[160];
	format_observation(file, stamp);
	if (strcmp(file.identity, op.identity) ||
	    (!kind && strcmp(stamp, op.stamp)))
		return px_fail(error, PUBLISHER_CONFLICT,
			"Original game file or backup changed");
	if (kind)
		return PUBLISHER_OK;
	return pl_fs_move(context->install, op.path, context->private_fs,
		backup, error);
}

static publisher_status apply_migration(install_context *context,
	publisher_error *error)
{
	auto status = pl_fs_mkdirs(context->private_fs, "sweet-tea/piggs",
		error);
	size_t count = pl_transaction_precommit_count(context->transaction);
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const auto &op = *pl_transaction_operation_at(
			context->transaction, i);
		if (op.kind != PL_TXN_MIGRATE)
			continue;
		if (!legacy_game_file(op.path) && !legacy_pigg(op.path))
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid legacy game file");
		status = px_progress(context->options->progress,
			context->options->state, "migrate", op.path, i, count,
			error);
		if (status != PUBLISHER_OK)
			break;
		char *backup = px_join("sweet-tea", op.path);
		if (!backup)
			return plan_memory(error);
		status = migrate_file(context, op, backup, error);
		free(backup);
		if (status != PUBLISHER_OK)
			px_error_context(error, "Back up game file", op.path);
	}
	return status;
}

static publisher_status activate(
	install_context *context, publisher_error *error)
{
	auto status = check_target_bindings(context, error);
	if (status == PUBLISHER_OK &&
	    !pl_transaction_committed(context->transaction)) {
		status = prepare_relocations(context, false, error);
		for (size_t i = 0; status == PUBLISHER_OK && i < context->count;
		     ++i) {
			auto *dest = &context->destinations[i];
			if (replaces_archive(dest))
				status = validate_archive_original(context,
					dest, error);
			/* A legacy updater may still be writing files while
			 * we build the first archive. Verify before commit. */
			if (status == PUBLISHER_OK && context->migrating &&
			    dest->retained)
				status = verify_destination(context, dest,
					error);
#ifdef PL_PIGGLE_RETENTION
			if (status == PUBLISHER_OK && dest->check_prepared_view)
				status = verify_pending_view(context, dest,
					error);
#endif
		}
		if (status == PUBLISHER_OK)
			status = save_transaction_target(context, error);
		if (status == PUBLISHER_OK && context->migrating)
			status = plan_migration(context, error);
		if (status == PUBLISHER_OK)
			status = pl_transaction_commit(context->transaction,
				error);
	}
	if (status == PUBLISHER_OK)
		status = pl_fs_validate(context->install, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_validate(context->private_fs, error);
	if (status == PUBLISHER_OK)
		status = check_target_bindings(context, error);
	if (status == PUBLISHER_OK)
		status = prepare_relocations(context, true, error);
	if (status == PUBLISHER_OK && context->migrating)
		status = apply_migration(context, error);
	if (status == PUBLISHER_OK)
		status = remove_obsolete(context, error);
	uint64_t activation_start = context->work_completed;
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		destination *dest = &context->destinations[i];
		report_install_work(context, activation_start + i);
		status = px_progress(context->options->progress,
			context->options->state, "install", dest->path, i,
			context->count, error);
		if (status != PUBLISHER_OK || dest->retained || dest->activated)
			continue;
		status = pl_fs_validate(context->install, error);
		if (status == PUBLISHER_OK)
			status = make_parents(context, dest->path, error);
		int kind = 0;
		if (status == PUBLISHER_OK)
			status = pl_fs_stat(context->install, dest->path, &kind,
				NULL, error);
		if (status == PUBLISHER_OK && kind == 2)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"A nonempty directory blocks activation");
		if (status == PUBLISHER_OK && kind == 1 &&
		    !strings_has(&context->saved.owned, dest->path)) {
			archive_observation current = {};
			status = observe_archive(context->install, dest->path,
				&current, error);
			char stamp[160];
			format_observation(current, stamp);
			if (status == PUBLISHER_OK &&
			    (strcmp(current.identity,
				    dest->checkpoint.old_identity) ||
			     strcmp(stamp, dest->checkpoint.old_stamp)))
				status = px_fail(error, PUBLISHER_CONFLICT,
					"Unmanaged destination changed during "
					"staging");
		}
		archive_edit_guard guard = {context->install, dest};
		const bool in_place = dest->edit && !dest->edit->rebuild;
		archive_observation activation_source = {};
		bool moved = !in_place;
#ifdef PL_PIGGLE_SESSION
		if (status == PUBLISHER_OK && dest->direct) {
			const auto &op = dest->checkpoint;
			bool staged = *op.staged;
			auto *fs = staged ? context->private_fs :
				context->install;
			const char *path = staged ? op.staged : dest->path;
			moved = staged;
			if (!matches_fresh_stage(dest, fs, path,
					&activation_source))
				invalidate_stage_verification(context, dest);
			status = pl_archive_session_apply(fs, path,
				op.prepare_id, error);
			if (status == PUBLISHER_NOT_FOUND) {
				invalidate_stage_verification(context, dest);
				/* Verify after prepare retirement. */
				px_clear(error);
				status = staged ? pl_archive_verify(fs, path,
					dest->files, dest->count,
					context->options->progress,
					context->options->state, error) :
					verify_destination(context, dest,
						error);
			}
			if (status == PUBLISHER_OK && staged) {
				if (dest->fresh_stage_verified) {
					auto observed = observe_archive(
						fs, path, &activation_source,
						NULL);
					if (observed != PUBLISHER_OK ||
					    strcmp(activation_source.identity,
						dest->prepared_file.identity))
						invalidate_stage_verification(
							context, dest);
				}
				status = activate_staged(context, dest, path,
					kind, error);
			}
		} else
#endif
		if (status == PUBLISHER_OK && in_place) {
			status = pl_archive_apply_edits(context->install,
				dest->path, context->private_fs, dest->staged,
				&dest->edit->entries, validate_edit_source,
				&guard,
				context->options->progress,
				context->options->state, error);
		} else if (status == PUBLISHER_OK) {
			const char *path = dest->staged;
#ifdef PL_PIGGLE_RETENTION
			if (cached_whole_archive(dest))
				path = dest->checkpoint.staged;
#endif
			if (!matches_fresh_stage(dest, context->private_fs,
					path, &activation_source))
				invalidate_stage_verification(context, dest);
			status = activate_staged(context, dest, path,
				kind, error);
		}
		if (status == PUBLISHER_OK)
			dest->activated = 1;
		if (status == PUBLISHER_OK &&
		    (dest->archive || dest->fresh_stage_verified))
			status = observe_archive(context->install, dest->path,
				&dest->published_file, error);
		if (dest->relocation_guard) {
			fclose(dest->relocation_guard);
			dest->relocation_guard = NULL;
		}
		if (status == PUBLISHER_OK && dest->fresh_stage_verified &&
		    !(moved ? matches_renamed_file(activation_source,
						  dest->published_file) :
		      observed_single_file(dest->published_file) &&
		      !strcmp(activation_source.identity,
			      dest->published_file.identity)))
			invalidate_stage_verification(context, dest);
		if (status == PUBLISHER_OK)
			status = pl_fs_flush(context->install, error);
	}
	uint64_t verification_start = activation_start + context->count;
	for (size_t i = 0; status == PUBLISHER_OK && i < context->count; ++i) {
		report_install_work(context, verification_start + i);
		status = verify_destination(
			context, &context->destinations[i], error, true);
	}
	if (status == PUBLISHER_OK)
		report_install_work(context,
			verification_start + context->count);
	for (size_t i = 0;
		status == PUBLISHER_OK && i < context->saved.owned.count; ++i) {
		const char *path = context->saved.owned.items[i];
		if (find_destination(context, path))
			continue;
		int kind = 0;
		status = inspect_path(context, path, &kind, error);
		if (status == PUBLISHER_OK && (kind == 1 || (kind == 2 &&
		    !strings_has(&context->target.directories, path) &&
		    !target_needs_directory(context, path))))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"An obsolete owned destination remains");
	}
	if (status == PUBLISHER_OK)
		status = pl_fs_validate(context->install, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_validate(context->private_fs, error);
	if (status == PUBLISHER_OK)
		status = check_target_bindings(context, error);
	if (status == PUBLISHER_OK)
		status = record_verified_destinations(context, error);
	if (status == PUBLISHER_OK)
		status = pl_state_save(pl_transaction_target(context->transaction),
			context->identity, &context->target, error);
	if (status == PUBLISHER_OK)
		status = pl_transaction_complete(&context->transaction, error);
	return status;
}

static int known_control(const char *name, int kind, void *state)
{
	int *valid = (int *)state;
	if (kind != 1 || strcmp(name, "lock"))
		*valid = 0;
	return 1;
}

static publisher_status open_installation_handles(install_context *context,
	int create, publisher_error *error, bool lock = true)
{
	char *chosen = NULL;
	publisher_status status =
		px_absolute(context->options->install, &chosen, error);
	if (status != PUBLISHER_OK)
		return status;
	size_t length = strlen(chosen);
	if (!length || chosen[length - 1] == '/')
		status = px_fail(error, PUBLISHER_INVALID,
			"Installation must be a named local directory");
	else
		status = pl_fs_open_install(chosen, create, &context->install,
			error);
	free(chosen);
	if (status != PUBLISHER_OK)
		return status;
	const char *root = pl_fs_path(context->install);
	length = root ? strlen(root) : 0;
	if (!length || root[length - 1] == '/') {
		return px_fail(error, PUBLISHER_INVALID,
			"Installation must be a named local directory");
	}
	char *sidecar = px_join(root, pl_private_directory);
	if (!sidecar)
		return px_fail(error, PUBLISHER_MEMORY,
			"Installation state path allocation failed");
	status = pl_fs_identity(context->install, context->identity, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_open_sidecar(sidecar, create, &context->private_fs,
			error);
	if (status == PUBLISHER_OK)
		status = pl_fs_same_volume(
			context->install, context->private_fs, error);
	if (status == PUBLISHER_OK && lock)
		status = pl_fs_lock(context->private_fs, error, create);
	free(sidecar);
	return status;
}

static publisher_status load_installation(install_context *context,
	publisher_error *error)
{
	publisher_status status = pl_transaction_open(context->private_fs,
		context->identity, &context->transaction, error);
	pl_fs *inventory = context->transaction ?
		pl_transaction_base(context->transaction) : context->private_fs;
	int kind = 0;
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(inventory, "state.json", &kind, NULL,
			error);
	if (status == PUBLISHER_OK && !kind) {
		int known = 1;
		status = pl_fs_list(inventory, "", known_control, &known,
			error);
		if (status == PUBLISHER_OK && !known)
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Existing .launcher directory contains "
				"unrecognized files");
		if (status == PUBLISHER_OK)
			status = pl_state_save(inventory,
				context->identity, &context->saved, error);
	}
	if (status == PUBLISHER_OK)
		status = pl_state_load(inventory, context->identity,
			&context->saved, error);
	if (status == PUBLISHER_OK)
		context->trusted_private = 1;
	if (status == PUBLISHER_OK)
		status = recover_attempts(context, error);
	if (status == PUBLISHER_OK && !context->transaction)
		status = clear_directory(context->private_fs, "stage", error);
	return status;
}

/* Validate the source before creating an installation. Open an existing
	* installation first so its pending transaction can resume a pinned
	* target without fetching the channel or snapshot again. */
static publisher_status open_update_installation(install_context *context,
	publisher_error *error)
{
	publisher_status status = open_installation_handles(context, 0, error);
	if (status == PUBLISHER_NOT_FOUND && !context->options->offline) {
		pl_fs_close(&context->private_fs);
		pl_fs_close(&context->install);
		status = pl_overlay_target(&context->overlays, context->options,
			&context->target.release, error);
		if (status == PUBLISHER_OK)
			status = open_installation_handles(context, 1, error);
	}
	if (status == PUBLISHER_OK)
		status = load_installation(context, error);
	return status;
}

static publisher_status read_selected_release(install_context *context,
	const pl_options *options, const char *expected_digest,
	publisher_release **out, publisher_error *error)
{
	if (options->overlays && options->overlays->count)
		return pl_overlay_target(&context->overlays, options, out,
			error);
	publisher_error live = {};
	char required[65] = {}, snapshot[65] = {}, source[65];
	publisher_status original = PUBLISHER_OK;
	if (!options->offline) {
		original = pl_read_source(options, out, &live, required,
			context->retention, snapshot);
		if (original == PUBLISHER_OK)
			return original;
		if (!options->channel_cache ||
		    !pl_source_unavailable(original, &live)) {
			if (error)
				*error = live;
			return original;
		}
		auto status = pl_play_source_digest(options->source, source,
			error);
		if (status != PUBLISHER_OK)
			return status;
		expected_digest = source;
	}
	auto status = pl_retained_release(context->retention,
		options->retained_key, out, error, options->channel_cache,
		expected_digest, *snapshot ? snapshot : NULL);
	if (original != PUBLISHER_OK && (status == PUBLISHER_NOT_FOUND ||
	    (status == PUBLISHER_OK && *required &&
	     strcmp(publisher_release_info_get(*out)->name, required)))) {
		publisher_release_free(out);
		if (error)
			*error = live;
		return original;
	}
	if (status == PUBLISHER_OK) {
		context->cached_selection = true;
		const char *name = publisher_release_info_get(*out)->name;
		status = px_progress(options->progress, options->state,
			"cached-channel", name, 1, 1, error);
	}
	return status;
}

static publisher_status read_install_target(install_context *context,
	pl_options *options, const char *digest, publisher_error *error)
{
	if (!context->transaction)
		return context->target.release ? PUBLISHER_OK :
			read_selected_release(context, options, digest,
				&context->target.release, error);
	/* A concurrent installation may have created a transaction after the
		* initial no-create probe. Its pinned target wins. */
	publisher_release_free(&context->target.release);
	auto *pinned = pl_transaction_take_release(context->transaction);
	publisher_status status = pl_checkpoint_load(pl_transaction_target(
		context->transaction), context->identity,
		pl_transaction_token(context->transaction), &pinned,
		&context->saved, &context->target, error);
	if (status != PUBLISHER_OK || context->target.release) {
		bool full_inventory = pinned != NULL;
		publisher_release_free(&pinned);
		if (status == PUBLISHER_OK && full_inventory)
			status = pl_transaction_verify_release(
				context->transaction, context->target.release,
				error);
		context->target_resolved = status == PUBLISHER_OK;
		return status;
	}
	if (pl_transaction_committed(context->transaction)) {
		publisher_release_free(&pinned);
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Committed update has no target inventory");
	}
	context->target.release = pinned;
	return PUBLISHER_OK;
}

static void context_free(install_context *context)
{
	pl_overlay_clear(&context->overlays);
	for (size_t i = 0; context->destinations && i < context->count; ++i) {
		auto *dest = &context->destinations[i];
		if (dest->relocation_guard)
			fclose(dest->relocation_guard);
		if (dest->edit) {
			pl_archive_edits_free(&dest->edit->entries);
			free(dest->edit);
		}
		free(dest->path);
	}
	free(context->checkpoint_validation.loose);
	free(context->destination_files);
	free(context->destinations);
	free(context->index);
	free(context->objects);
	pl_inventory_free(&context->target);
	pl_inventory_free(&context->saved);
	publisher_buffer_free(&context->cached_manifest);
	pl_fs_close(&context->retention);
	pl_transaction_close(&context->transaction);
	pl_fs_close(&context->install);
	pl_fs_close(&context->private_fs);
}

static bool directory_contains_verified_file(const pl_inventory &saved,
	const char *directory)
{
	size_t length = strlen(directory);
	size_t low = 0, high = saved.verified_count;
	while (low < high) {
		size_t middle = low + (high - low) / 2;
		const char *path = saved.verified[middle].path;
		int order = strncmp(path, directory, length);
		if (!order)
			order = (unsigned char)path[length] - '/';
		if (order < 0)
			low = middle + 1;
		else
			high = middle;
	}
	if (low == saved.verified_count)
		return false;
	const char *path = saved.verified[low].path;
	return !strncmp(path, directory, length) && path[length] == '/';
}

static publisher_status recheck_installation(install_context *context,
	bool *unchanged, publisher_error *error)
{
	*unchanged = false;
	const auto &saved = context->saved;
	const auto *options = context->options;
	if (!saved.release || saved.incomplete || context->transaction ||
	    options->repair || saved.verified_count != saved.owned.count)
		return PUBLISHER_OK;
	const auto *old = publisher_release_info_get(saved.release);
	const auto *target =
		publisher_release_info_get(context->target.release);
	if (strcmp(old->name, target->name) ||
	    old->entry_count != target->entry_count ||
	    old->archive_count != target->archive_count)
		return PUBLISHER_OK;

	/* Canonical encoding compares placement and launch settings as well
	 * as file versions, regardless of the input document's ordering.
	 */
	publisher_buffer *before = NULL, *after = NULL;
	publisher_status status = publisher_release_encode(old, &before, error);
	if (status == PUBLISHER_OK)
		status = publisher_release_encode(target, &after, error);
	bool equal = status == PUBLISHER_OK &&
		publisher_buffer_size(before) == publisher_buffer_size(after) &&
		!memcmp(publisher_buffer_data(before),
			publisher_buffer_data(after),
			publisher_buffer_size(before));
	publisher_buffer_free(&before);
	if (equal && context->retention && !context->cached_selection) {
		context->cached_manifest = after;
		after = NULL;
	}
	publisher_buffer_free(&after);
	if (!equal)
		return status;
	bool match;
	status = check_bound_paths(context->install, saved, &match, error);
	if (status != PUBLISHER_OK || !match)
		return status;

	context->identical_release = true;
	/* An owned directory without a target file may need pruning. */
	for (size_t i = 0; i < saved.directories.count; ++i)
		if (!directory_contains_verified_file(saved,
				saved.directories.items[i]))
			return PUBLISHER_OK;
	for (size_t i = 0; i < saved.verified_count; ++i) {
		const auto &record = saved.verified[i];
		status = px_progress(options->progress, options->state,
			"recheck", record.path, i, saved.verified_count, error);
		if (status != PUBLISHER_OK)
			return status;
		archive_observation observed = {};
		status = observe_archive(context->install, record.path,
			&observed, error);
		if (status != PUBLISHER_OK ||
		    !same_archive(&record.file, &observed)) {
			px_clear(error);
			return PUBLISHER_OK;
		}
	}
	for (size_t i = 0; i < old->archive_count; ++i)
		if (!archive_redo_absent(context->install,
			pl_destination_path(&saved, old->archives[i])))
			return PUBLISHER_OK;
	status = pl_fs_validate(context->install, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_validate(context->private_fs, error);
	*unchanged = status == PUBLISHER_OK;
	return status;
}

static publisher_status install_target(install_context *context,
	publisher_error *error)
{
	const auto *old = context->saved.release ?
		publisher_release_info_get(context->saved.release) : NULL;
	const auto *target =
		publisher_release_info_get(context->target.release);
	context->reuse_staged_verification = !context->transaction &&
		!context->saved.incomplete;
	context->reuse_edit_verification = context->reuse_staged_verification &&
		(context->options->repair || !old ||
		 strcmp(old->name, target->name));
	index_archive_membership(context);
	publisher_status status = pl_packed_open(context->options,
		&context->packed, error, context->private_fs);
	if (status == PUBLISHER_OK)
		status = resolve_versions(context, error);
	if (status == PUBLISHER_OK) {
		pl_packed_finish_versions(context->packed);
		status = collect_destinations(context, error);
	}
	if (status == PUBLISHER_OK) {
		/* Check, activate and verify each destination, stage each
		 * entry, and reserve steps for staging and final cleanup. */
		context->work_total = 3 * (uint64_t)context->count +
			context->target.count + 2;
		report_install_work(context, 0);
	}
	if (status == PUBLISHER_OK && context->share_channels &&
	    !context->same_placements &&
	    (!context->transaction ||
	     !pl_transaction_committed(context->transaction)))
		status = pl_retain_departing(context->retention,
			context->install, &context->saved, &context->target,
			context->options, error);
	if (status == PUBLISHER_OK)
		status = stage_destinations(context, error);
	pl_packed_free(&context->packed);
	if (status == PUBLISHER_OK)
		status = activate(context, error);
	return status;
}

static publisher_status install_release(const pl_options *options,
	const char *channel, const char *display_name, const char *digest,
	pl_result *out, publisher_error *error, pl_play_record *play = NULL)
{
	px_clear(error);
	if (out)
		*out = {};
	if (!options || !out || !options->source || !*options->source ||
		!options->install || !*options->install ||
		(options->repository_count && !options->repositories))
		return px_fail(error, PUBLISHER_INVALID,
			"Source and installation directory are required");
	if (options->jobs > PL_MAX_JOBS)
		return px_fail(error, PUBLISHER_INVALID,
			"Too many installation workers");
	install_context context{};
	pl_options effective = *options;
	context.options = &effective;
	if (options->retain_channels) {
#ifndef PL_PIGGLE_RETENTION
		return px_fail(error, PUBLISHER_UNSUPPORTED,
			"Piggle has no retained HOGG view support");
#endif
		if (!px_digest_valid(options->retained_key, 64))
			return px_fail(error, PUBLISHER_INVALID,
				"Invalid retained channel key");
	}
	if (options->offline && (!options->retain_channels ||
	    options->repository_count))
		return px_fail(error, PUBLISHER_INVALID,
			"Offline selection requires a cached channel");
	const char *operation = options->repair ? "repair" :
		channel ? "update" : "install";
	px_log("info", operation, "started", PUBLISHER_OK, options->source,
		"publisher", 0, 0, options->install, NULL,
		options->repository_count);
	bool layered = options->overlays && options->overlays->count;
	char overlay_digest[65] = {};
	auto status = pl_overlay_resolve(&context.overlays, &effective, error);
	if (status == PUBLISHER_OK && channel)
		status = pl_overlay_digest(options->overlays, overlay_digest,
			error);
	if (status == PUBLISHER_OK)
		status = open_update_installation(&context, error);
	if (status == PUBLISHER_OK && options->retain_channels) {
		char *path = NULL;
		status = pl_fs_pin(context.private_fs, "retained/pending",
			!options->offline, &context.retention, &path, error);
		free(path);
	}
	bool resumed = status == PUBLISHER_OK && context.transaction;
	if (resumed)
		effective.repair |= pl_transaction_repair(context.transaction);
	if (status == PUBLISHER_OK)
		status = read_install_target(&context, &effective, digest,
			error);
	bool unchanged = false;
	if (status == PUBLISHER_OK)
		status = recheck_installation(&context, &unchanged, error);
	if (status == PUBLISHER_OK && !unchanged && context.retention) {
		/* A pending transaction pins a release independently of the
		 * alias used to resume it. Preserve its retained extents. */
		context.share_channels = resumed || !options->channel_cache ||
			options->offline || context.cached_selection;
		if (!context.share_channels && context.saved.release)
			status = pl_other_retained_channel(context.retention,
				layered ? "" : options->retained_key,
				&context.share_channels, error);
	}
	if (status == PUBLISHER_OK && !unchanged) {
		publisher_buffer_free(&context.cached_manifest);
		status = install_target(&context, error);
		if (resumed && status == PUBLISHER_NOT_FOUND &&
		    context.transaction &&
		    !pl_transaction_committed(context.transaction))
			px_error_context(error,
				"Resume the original channel or discard the "
				"pending update for",
				publisher_release_info_get(
					context.target.release)->name);
	}
	if (context.trusted_private && !context.transaction) {
		publisher_error cleanup{};
		publisher_status cleaned =
			clear_directory(context.private_fs, "stage", &cleanup);
		if (status == PUBLISHER_OK && cleaned != PUBLISHER_OK) {
			status = cleaned;
			if (error)
				*error = cleanup;
		}
	}
	if (status == PUBLISHER_OK && resumed &&
	    (channel || (options->retain_channels && !layered))) {
		/* The pinned transaction does not record its channel. */
		publisher_release *selected = NULL;
		status = read_selected_release(&context, &effective, digest,
			&selected, error);
		publisher_buffer *installed = NULL, *requested = NULL;
		const auto *pinned =
			publisher_release_info_get(context.target.release);
		if (status == PUBLISHER_OK)
			status = publisher_release_encode(pinned, &installed,
				error);
		if (status == PUBLISHER_OK)
			status = publisher_release_encode(
				publisher_release_info_get(selected),
				&requested, error);
		if (status == PUBLISHER_OK &&
		    (publisher_buffer_size(installed) !=
			    publisher_buffer_size(requested) ||
		     memcmp(publisher_buffer_data(installed),
			     publisher_buffer_data(requested),
			     publisher_buffer_size(installed))))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Pending update completed; update the selected "
				"channel again");
		publisher_buffer_free(&installed);
		publisher_buffer_free(&requested);
		publisher_release_free(&selected);
	}
	if (status == PUBLISHER_OK && context.share_channels &&
	    !context.same_placements && !unchanged)
		status = pl_release_active_loose(context.retention,
			&context.target, error);
	if (status == PUBLISHER_OK && context.retention && !layered &&
	    !context.cached_selection)
		status = pl_remember_release(context.retention,
			options->retained_key, context.target.release, error,
			options->channel_cache, options->source,
			context.cached_manifest);
	if (status == PUBLISHER_OK && !channel)
		status = pl_fs_remove(context.private_fs, "play.json", 0,
			error);
	if (status == PUBLISHER_OK && channel) {
		status = pl_play_record_save(context.private_fs, channel,
			display_name, digest, overlay_digest, error, play);
		if (status != PUBLISHER_OK)
			px_error_context(error, "Save Play record for",
				channel);
	}
	if (status == PUBLISHER_OK) {
		const publisher_release_info *release =
			publisher_release_info_get(context.target.release);
		snprintf(out->release, sizeof(out->release), "%s",
			release->name);
		out->files = release->entry_count;
		out->archives = release->archive_count;
		out->cached = context.cached_selection;
		if (play) {
			strcpy(play->release, release->name);
			play->has_entrypoint = release->entrypoint != NULL;
		}
		px_clear(error);
	}
	const char *outcome = status == PUBLISHER_OK ? "completed" :
		status == PUBLISHER_CANCELLED ? "cancelled" : "failed";
	const char *level = status == PUBLISHER_OK ||
		status == PUBLISHER_CANCELLED ? "info" : "error";
	px_log(level, operation, outcome, status, options->source,
		"publisher", 0, 0, options->install, NULL,
		options->repository_count);
	context_free(&context);
	if (status == PUBLISHER_OK && context.work_total)
		report_install_work(&context, context.work_total);
	return status;
}

publisher_status pl_discard_pending(const pl_options *options,
	publisher_error *error)
{
	px_clear(error);
	if (!options || !options->install || !*options->install)
		return px_fail(error, PUBLISHER_INVALID,
			"Installation directory is required");
	install_context context = {};
	context.options = options;
	publisher_status status = open_installation_handles(&context, 0, error);
	if (status == PUBLISHER_OK)
		status = load_installation(&context, error);
	if (status == PUBLISHER_OK && context.transaction) {
		if (pl_transaction_committed(context.transaction))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Committed update must finish");
		for (size_t i = 0; status == PUBLISHER_OK &&
		     i < pl_transaction_operation_count(context.transaction);
		     ++i) {
			const auto &op = *pl_transaction_operation_at(
				context.transaction, i);
			if (op.kind != PL_TXN_ARCHIVE)
				continue;
#ifdef PL_PIGGLE_SESSION
			bool staged = *op.staged;
			status = pl_archive_session_discard(staged ?
				context.private_fs : context.install, staged ?
				op.staged : op.path, op.prepare_id, error);
#else
			status = px_fail(error, PUBLISHER_UNSUPPORTED,
				"Launcher cannot discard HOGG checkpoints");
#endif
		}
		if (status == PUBLISHER_OK)
			status = clear_directory(context.private_fs, "stage",
				error);
		if (status == PUBLISHER_OK)
			status = pl_transaction_discard(&context.transaction,
				error);
	}
	context_free(&context);
	return status;
}

publisher_status pl_install(const pl_options *options, pl_result *out,
	publisher_error *error)
{
	return install_release(options, NULL, NULL, NULL, out, error);
}

publisher_status pl_play_source_digest(const char *source, char out[65],
	publisher_error *error)
{
	px_clear(error);
	if (!source || !*source || !out)
		return px_fail(error, PUBLISHER_INVALID,
			"A channel source is required");
	return px_hash(source, strlen(source), out, error);
}

publisher_status pl_update(const pl_options *options, const char *channel,
	const char *display_name, pl_result *out, publisher_error *error,
	pl_play_record *play)
{
	if (play)
		*play = {};
	px_clear(error);
	if (out)
		*out = {};
	if (!options || !px_identifier(channel))
		return px_fail(error, PUBLISHER_INVALID,
			"A channel is required");
	char digest[65] = {};
	publisher_status status = PUBLISHER_OK;
	if (options->offline && options->channel_cache) {
		if (!px_digest_valid(options->source, 64))
			return px_fail(error, PUBLISHER_INVALID,
				"Invalid cached channel source digest");
		memcpy(digest, options->source, sizeof(digest));
	} else {
		status = pl_play_source_digest(options->source, digest, error);
	}
	if (status != PUBLISHER_OK)
		return status;
	pl_options selected = *options;
	selected.source_kind = PL_SOURCE_CHANNEL;
	return install_release(&selected, channel,
		display_name && *display_name ? display_name : channel,
		digest, out, error, play);
}

publisher_status pl_read_retained_channels(const char *install,
	const char *const *indexes, size_t count, pl_index *out,
	publisher_error *error)
{
	if (!out || !install || !*install || !indexes || !count)
		return px_fail(error, PUBLISHER_INVALID,
			"Installation and channel indexes are required");
	*out = {};
	char scope[65];
	auto status = pl_retention_key(indexes, count, "", NULL, scope, error);
	pl_options options = {};
	options.install = install;
	install_context context = {};
	context.options = &options;
	if (status == PUBLISHER_OK)
		status = open_installation_handles(&context, 0, error, false);
	if (status == PUBLISHER_OK)
		status = pl_retained_list(context.private_fs, scope, out,
			error);
	context_free(&context);
	return status;
}

static publisher_status load_play_installation(install_context *context,
	pl_play_record *out, publisher_error *error,
	bool *has_pending = nullptr)
{
	publisher_status status = open_installation_handles(context, 0, error);
	const char *pending[] = {"transaction", "transaction.next",
		"transaction.done"};
	for (const char *path : pending) {
		if (status != PUBLISHER_OK)
			break;
		int kind = 0;
		status = pl_fs_stat(context->private_fs, path, &kind, NULL,
			error);
		if (status == PUBLISHER_OK && kind) {
			if (has_pending)
				*has_pending = true;
			status = PUBLISHER_NOT_FOUND;
		}
	}
	char generation[256];
	if (status == PUBLISHER_OK)
		status = pl_state_load(context->private_fs, context->identity,
			&context->saved, generation, error);
	const publisher_release_info *release =
		publisher_release_info_get(context->saved.release);
	if (status == PUBLISHER_OK && (context->saved.incomplete || !release))
		status = PUBLISHER_NOT_FOUND;
	if (status == PUBLISHER_OK)
		status = pl_play_record_load(context->private_fs, generation,
			out, error);
	if (status == PUBLISHER_NOT_FOUND)
		return px_fail(error, PUBLISHER_NOT_FOUND,
			"Update a channel before playing");
	if (status == PUBLISHER_OK) {
		strcpy(out->release, release->name);
		out->has_entrypoint = release->entrypoint != NULL;
	}
	return status;
}

publisher_status pl_read_play(const char *install, pl_play_record *out,
	publisher_error *error, bool *pending)
{
	px_clear(error);
	if (pending)
		*pending = false;
	if (out)
		*out = {};
	if (!install || !*install || !out)
		return px_fail(error, PUBLISHER_INVALID,
			"An installation directory is required");
	pl_options options{};
	options.install = install;
	install_context context{};
	context.options = &options;
	auto status = load_play_installation(&context, out, error, pending);
	context_free(&context);
	return status;
}

static const pl_record *play_entrypoint(const pl_inventory *saved,
	const char *entrypoint)
{
	for (size_t i = 0; i < saved->count; ++i) {
		const pl_record *record = &saved->records[i];
		const publisher_file_info *file =
			publisher_version_info(record->version);
		if (!record->archive && !strcmp(file->name, entrypoint))
			return record;
	}
	return NULL;
}

static publisher_status confirm_entrypoint(pl_fs *install, const char *path,
	const char *verified_observation, publisher_error *error)
{
	char observed[256];
	FILE *current = NULL;
	publisher_status status = pl_fs_read(install, path, &current, error);
	if (status == PUBLISHER_OK)
		status = px_observe_file(current, observed, NULL, error);
	if (current)
		fclose(current);
	if (status == PUBLISHER_OK && strcmp(verified_observation, observed))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"The entrypoint changed before launch");
	return status;
}

static publisher_status launch_installed(install_context *context,
	const char *const *arguments, size_t argument_count,
	const char *wine_runner, publisher_error *error)
{
	const publisher_release_info *release =
		publisher_release_info_get(context->saved.release);
	const char *entrypoint = release->entrypoint;
	if (!entrypoint)
		return px_fail(error, PUBLISHER_INVALID,
			"The installed release has no launch command");
	const pl_record *file = play_entrypoint(&context->saved, entrypoint);
	if (!file)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"The installed entrypoint has no verified metadata");
#if defined(__linux__)
	size_t length = strlen(entrypoint);
	if (length < 4 || strcasecmp(entrypoint + length - 4, ".exe"))
		wine_runner = NULL;
	else if (!wine_runner || !*wine_runner)
		return px_fail(error, PUBLISHER_INVALID,
			"Set a Wine runner to play this Windows release");
#else
	wine_runner = NULL;
#endif
	size_t count = release->run_argument_count + argument_count;
	const char **launch_args = (const char **)calloc(count + 3,
		sizeof(*launch_args));
	if (!launch_args)
		return px_fail(error, PUBLISHER_MEMORY,
			"Launch argument allocation failed");
	const pl_options *options = context->options;
	FILE *verified = NULL;
	pl_fs *parent = NULL;
	char *executable = NULL;
	char verified_observation[256];
	publisher_status status = px_progress(options->progress, options->state,
		"play", entrypoint, 0, 0, error);
	const char *recorded = record_path(context->saved, file);
	char *path = NULL;
	if (status == PUBLISHER_OK)
		status = pl_fs_resolve_destination(context->install, entrypoint,
			&path, error);
	if (status == PUBLISHER_OK && strcmp(recorded, path))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"The entrypoint link changed after installation");
	if (status == PUBLISHER_OK)
		status = verify_loose(context->install, recorded, file,
			options->progress, options->state, &verified, error,
			LOOSE_EXECUTABLE, verified_observation);
	if (status == PUBLISHER_OK)
		status = pl_fs_pin(context->install, recorded, 0, &parent,
			&executable, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_validate(context->install, error);
	if (status == PUBLISHER_OK)
		status = pl_fs_validate(parent, error);
	if (status == PUBLISHER_OK)
		status = confirm_entrypoint(context->install, recorded,
			verified_observation, error);
	if (status == PUBLISHER_OK) {
		size_t next = 0;
		if (wine_runner)
			launch_args[next++] = wine_runner;
		launch_args[next++] = executable;
		for (size_t i = 0; i < release->run_argument_count; ++i)
			launch_args[next++] = release->run_arguments[i];
		for (size_t i = 0; i < argument_count; ++i)
			launch_args[next++] = arguments[i];
		status = pl_spawn(context->install, executable, verified,
			launch_args, wine_runner, error);
	}
	if (verified)
		fclose(verified);
	free(path);
	free(executable);
	pl_fs_close(&parent);
	free(launch_args);
	return status;
}

publisher_status pl_play(const char *install, const pl_play_record *expected,
	const char *const *arguments, size_t argument_count,
	const char *wine_runner, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	px_clear(error);
	if (!install || !*install || !expected ||
	    !px_identifier(expected->channel) ||
	    !px_digest_valid(expected->source_digest, 64) ||
	    !*expected->generation || argument_count > PX_ARGUMENT_LIMIT ||
	    (argument_count && !arguments))
		return px_fail(error, PUBLISHER_INVALID,
			"Choose an installed channel and valid arguments");
	for (size_t i = 0; i < argument_count; ++i) {
		size_t length = arguments[i] ? strlen(arguments[i]) : 0;
		if (!arguments[i] || length > 65535 ||
		    px_utf8_prefix(arguments[i], length) != length)
			return px_fail(error, PUBLISHER_INVALID,
				"Invalid extra run argument");
	}
	pl_options options{};
	options.install = install;
	options.progress = progress;
	options.state = state;
	install_context context{};
	context.options = &options;
	pl_play_record actual{};
	publisher_status status = load_play_installation(&context, &actual,
		error);
	if (status == PUBLISHER_OK &&
	    (strcmp(expected->channel, actual.channel) ||
	     strcmp(expected->source_digest, actual.source_digest) ||
	     strcmp(expected->overlay_digest, actual.overlay_digest) ||
	     strcmp(expected->generation, actual.generation)))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Installed channel changed. Select it again to play");
	if (status == PUBLISHER_OK)
		status = launch_installed(&context, arguments, argument_count,
			wine_runner, error);
	pl_play_record_free(&actual);
	context_free(&context);
	return status;
}
