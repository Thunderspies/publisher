#include "overlay.h"
#include "../src/util.h"
#include <mbedtls/sha256.h>

/* Hash locations so reordering subscriptions keeps the same selection. */
publisher_status pl_overlay_digest(const pl_overlay_set *set, char out[65],
	publisher_error *error)
{
	*out = 0;
	if (!set || !set->count)
		return PUBLISHER_OK;
	mbedtls_sha256_context hash;
	mbedtls_sha256_init(&hash);
	int result = mbedtls_sha256_starts(&hash, 0);
	auto add = [&](const char *text) {
		if (!result)
			result = mbedtls_sha256_update(&hash,
				(const unsigned char *)text, strlen(text) + 1);
	};
	for (size_t i = 0; i < set->count; ++i) {
		const auto &item = set->items[i];
		if (!item.index || item.index > set->index_count ||
		    item.kind != PL_SOURCE_CHANNEL ||
		    !px_identifier(item.alias) ||
		    !px_digest_valid(item.source_digest, 64)) {
			mbedtls_sha256_free(&hash);
			return px_fail(error, PUBLISHER_INVALID,
				"Invalid desktop overlay selection");
		}
		add(set->indexes[item.index - 1]);
		add(item.alias);
		add(item.source_digest);
	}
	unsigned char digest[32];
	if (!result)
		result = mbedtls_sha256_finish(&hash, digest);
	mbedtls_sha256_free(&hash);
	if (result)
		return px_fail(error, PUBLISHER_IO, "Cannot hash overlays");
	px_hex_encode(digest, sizeof(digest), out);
	return PUBLISHER_OK;
}

void pl_overlay_clear(pl_overlay_context *context)
{
	for (size_t i = 0; i < context->count; ++i)
		pl_index_free(context->indexes + i);
	free(context->indexes);
	free(context->selected);
	free(context->roots);
	*context = {};
}

static publisher_status select_overlay(const pl_overlay_context *context,
	const pl_overlay &item, pl_overlay_selection *selection,
	publisher_error *error)
{
	if (item.kind == PL_SOURCE_AUTO)
		return item.source && *item.source ? PUBLISHER_OK :
			px_fail(error, PUBLISHER_INVALID,
				"Missing overlay source");
	for (size_t i = 0; i < context->count; ++i) {
		if (item.index && i + 1 != item.index)
			continue;
		const auto &index = context->indexes[i];
		bool channel = item.kind == PL_SOURCE_CHANNEL;
		auto *entries = channel ? index.channels : index.snapshots;
		size_t count = channel ? index.channel_count :
			index.snapshot_count;
		for (size_t j = 0; j < count; ++j) {
			if (strcmp(item.alias, entries[j].name))
				continue;
			if (selection->entry)
				return px_fail(error, PUBLISHER_CONFLICT,
					"Ambiguous overlay. Use N:NAME");
			*selection = {entries + j, i};
			break;
		}
	}
	if (!selection->entry)
		return px_fail(error, PUBLISHER_NOT_FOUND,
			"Overlay alias missing. Check overlay subscriptions");
	if (*item.source_digest) {
		char actual[65];
		auto status = pl_play_source_digest(selection->entry->location,
			actual, error);
		if (status != PUBLISHER_OK)
			return status;
		if (strcmp(actual, item.source_digest))
			return px_fail(error, PUBLISHER_CONFLICT,
				"Overlay source changed. Remove and add the "
				"channel again");
	}
	return PUBLISHER_OK;
}

static publisher_status combine_roots(pl_overlay_context *context,
	pl_options *options, publisher_error *error)
{
	const auto &set = *options->overlays;
	size_t shared = options->shared_repository_count;
	if (shared > options->repository_count)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid shared root count");
	size_t first = options->repository_count - shared;
	size_t total = 0;
	/* Count first, then fill the same groups in subscription order. */
	auto collect = [&]() {
		total = 0;
		auto add = [&](const char *const *roots, size_t count) {
			if (count > SIZE_MAX / sizeof(*roots) - total)
				return false;
			if (count && context->roots)
				memcpy(context->roots + total, roots,
					count * sizeof(*roots));
			total += count;
			return true;
		};
		if (!add(options->repositories, first))
			return false;
		for (size_t i = 0; i < context->count; ++i) {
			for (size_t j = 0; j < set.count; ++j) {
				const auto &s = context->selected[j];
				if (s.entry && s.index == i &&
				    !add(s.entry->repositories,
					s.entry->repository_count))
					return false;
			}
		}
		if (shared && !add(options->repositories + first, shared))
			return false;
		for (size_t i = 0; i < context->count; ++i) {
			const auto &index = context->indexes[i];
			if (!add(index.repositories, index.repository_count))
				return false;
		}
		return true;
	};
	if (!collect())
		return px_fail(error, PUBLISHER_CAPACITY,
			"Too many overlay repositories");
	if (total == options->repository_count)
		return PUBLISHER_OK;
	context->roots = (const char **)calloc(total, sizeof(const char *));
	if (!context->roots)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate overlay roots");
	collect();
	options->repositories = context->roots;
	options->repository_count = total;
	return PUBLISHER_OK;
}

static void log_overlay_read(const char *operation, const char *location,
	const char *alias, publisher_status status,
	const publisher_error *error)
{
	if (status == PUBLISHER_OK || status == PUBLISHER_CANCELLED)
		return;
	const char *reason = status == PUBLISHER_INTEGRITY ?
		"invalid_metadata" : "read_failed";
	bool http = error->http_status || status == PUBLISHER_NETWORK;
	if (error->http_status >= 400)
		reason = "http_status";
	px_log("error", operation, reason, status, location,
		http ? "curl" : "publisher", http ? error->native_code : 0,
		error->http_status, alias);
}

publisher_status pl_read_overlay_index(const char *location,
	publisher_progress_fn progress, void *state, pl_index *out,
	publisher_error *error)
{
	publisher_error detail = {};
	if (!error)
		error = &detail;
	auto status = pl_read_indexes(&location, 1, progress, state, out,
		error);
	log_overlay_read("overlay_index", location, NULL, status, error);
	return status;
}

publisher_status pl_overlay_resolve(pl_overlay_context *context,
	pl_options *options, publisher_error *error)
{
	const auto *set = options->overlays;
	if (!set)
		return PUBLISHER_OK;
	if ((set->count && (!set->items || options->offline)) ||
	    (set->index_count && !set->indexes))
		return px_fail(error, PUBLISHER_INVALID,
			"Overlays require live sources");
	if (options->offline)
		return PUBLISHER_OK;
	if (set->index_count)
		context->indexes = (pl_index *)calloc(set->index_count,
			sizeof(pl_index));
	if (set->count)
		context->selected = (pl_overlay_selection *)calloc(set->count,
			sizeof(pl_overlay_selection));
	if ((set->index_count && !context->indexes) ||
	    (set->count && !context->selected))
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate overlay selection");
	context->count = set->index_count;
	for (size_t i = 0; i < set->index_count; ++i) {
		auto status = pl_read_overlay_index(set->indexes[i],
			options->progress, options->state,
			context->indexes + i, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	for (size_t i = 0; i < set->count; ++i) {
		const auto &item = set->items[i];
		auto status = select_overlay(context, item,
			context->selected + i, error);
		if (status != PUBLISHER_OK) {
			const char *index = item.index &&
				item.index <= set->index_count ?
				set->indexes[item.index - 1] : NULL;
			px_log("error", "overlay", "selection_failed", status,
				index, "publisher", 0, 0, item.alias);
			px_error_context(error, "Select overlay", item.alias);
			return status;
		}
	}
	return combine_roots(context, options, error);
}

struct overlay_layer {
	const char *source;
	const char *root;
	pl_source_kind kind;
	publisher_release *release;
	bool borrowed;
};

struct overlay_entry {
	const publisher_release_entry *entry;
	size_t layer;
};

static int compare_entries(const void *left, const void *right)
{
	const auto &a = *(const overlay_entry *)left;
	const auto &b = *(const overlay_entry *)right;
	int order = strncmp(a.entry->version, b.entry->version, 64);
	return order ? order : (a.layer > b.layer) - (a.layer < b.layer);
}

static publisher_status merge_entries(const pl_options *options,
	const overlay_layer *layers, overlay_entry *entries, size_t count,
	publisher_release_info *target,
	publisher_release_entry *merged, publisher_error *error)
{
	char executable[65] = {};
	if (target->entrypoint) {
		const char *name = target->entrypoint;
		auto status = px_hash(name, strlen(name), executable, error);
		if (status != PUBLISHER_OK)
			return status;
	}
	if (count > 1)
		qsort(entries, count, sizeof(*entries), compare_entries);
	target->entries = merged;
	target->entry_count = 0;
	for (size_t i = 0; i < count; ++i) {
		if (i % 4096 == 0) {
			auto status = px_progress(options->progress,
				options->state, "overlay", target->name,
				i, count, error);
			if (status != PUBLISHER_OK)
				return status;
		}
		const auto &entry = *entries[i].entry;
		if (!i || strncmp(entries[i - 1].entry->version,
		    entry.version, 64)) {
			merged[target->entry_count++] = entry;
			continue;
		}
		auto &prior = merged[target->entry_count - 1];
		if (!strncmp(executable, entry.version, 64) &&
		    (entry.archive || strcmp(prior.version, entry.version))) {
			auto status = px_fail(error, PUBLISHER_CONFLICT,
				"Overlay cannot replace or move the base "
				"entrypoint");
			const char *source = layers[entries[i].layer].source;
			px_log("error", "overlay", "protected_entrypoint",
				status, source, "publisher", 0, 0,
				target->entrypoint, entry.version);
			px_error_context(error, "Apply overlay", source);
			return status;
		}
		prior.version = entry.version;
	}
	return PUBLISHER_OK;
}

static publisher_status compose(const pl_options *options,
	const overlay_layer *layers, size_t count, publisher_release **out,
	publisher_error *error)
{
	size_t files = 0, groups = 0;
	for (size_t i = 0; i < count; ++i) {
		const auto &info = layers[i].release->info;
		if (info.entry_count >
		    SIZE_MAX / sizeof(publisher_release_entry) - files ||
		    info.archive_count > SIZE_MAX / sizeof(char *) - groups)
			return px_fail(error, PUBLISHER_CAPACITY,
				"Overlay selection too large");
		files += info.entry_count;
		groups += info.archive_count;
	}
	auto *entries = (overlay_entry *)calloc(files, sizeof(overlay_entry));
	auto *merged = (publisher_release_entry *)calloc(files,
		sizeof(publisher_release_entry));
	auto **empty = (const char **)calloc(groups, sizeof(char *));
	publisher_status status = PUBLISHER_OK;
	if ((files && (!entries || !merged)) || (groups && !empty))
		status = px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate overlay files");
	auto target = layers[0].release->info;
	target.archives = empty;
	target.archive_count = 0;
	size_t used = 0;
	for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
		const auto &info = layers[i].release->info;
		/* Both decoders emit contiguous groups in archive order.
		 * The encoder infers nonempty groups from first placements. */
		size_t next = 0;
		for (size_t j = 0; j < info.archive_count; ++j) {
			const char *path = info.archives[j];
			size_t start = next;
			while (next < info.entry_count &&
			       info.entries[next].archive &&
			       !strcmp(info.entries[next].archive, path))
				++next;
			if (start == next)
				empty[target.archive_count++] = path;
		}
		for (size_t j = 0; j < info.entry_count; ++j)
			entries[used++] = {info.entries + j, i};
	}
	if (status == PUBLISHER_OK)
		status = merge_entries(options, layers, entries, used, &target,
			merged, error);
	free(entries);
	publisher_buffer *bytes = NULL;
	if (status == PUBLISHER_OK)
		status = publisher_release_encode(&target, &bytes, error);
	free(merged);
	free(empty);
	if (status == PUBLISHER_OK)
		status = publisher_release_decode(bytes->data, bytes->size,
			out, error);
	publisher_buffer_free(&bytes);
	return status;
}

/* Pin one observation when multiple aliases select the same channel. */
static publisher_status read_layer(overlay_layer *layers, size_t index,
	const pl_options *options, publisher_error *error)
{
	auto &layer = layers[index];
	for (size_t i = 0; i < index; ++i) {
		const auto &prior = layers[i];
		if (strcmp(layer.source, prior.source) ||
		    strcmp(layer.root ? layer.root : "",
			prior.root ? prior.root : ""))
			continue;
		if (layer.kind != PL_SOURCE_AUTO && layer.kind != prior.kind)
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Overlay source has the wrong document type");
		layer.kind = prior.kind;
		layer.release = prior.release;
		layer.borrowed = true;
		return PUBLISHER_OK;
	}
	pl_options read = {};
	read.source = layer.source;
	read.source_kind = layer.kind;
	read.release_root = layer.root;
	read.progress = options->progress;
	read.state = options->state;
	char selected[65];
	auto status = pl_read_source(&read, &layer.release, error, selected);
	if (status == PUBLISHER_OK)
		layer.kind = *selected ? PL_SOURCE_CHANNEL : PL_SOURCE_SNAPSHOT;
	return status;
}

publisher_status pl_overlay_target(const pl_overlay_context *context,
	const pl_options *options, publisher_release **out,
	publisher_error *error)
{
	const auto *set = options->overlays;
	if (!set || !set->count)
		return pl_read_source(options, out, error);
	publisher_error detail = {};
	if (!error)
		error = &detail;
	if (set->count >= SIZE_MAX / sizeof(overlay_layer))
		return px_fail(error, PUBLISHER_CAPACITY, "Too many overlays");
	size_t count = set->count + 1;
	auto *layers = (overlay_layer *)calloc(count, sizeof(overlay_layer));
	if (!layers)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate overlay snapshots");
	layers[0] = {options->source, options->release_root,
		options->source_kind, NULL, false};
	auto status = read_layer(layers, 0, options, error);
	for (size_t i = 0; status == PUBLISHER_OK && i < set->count; ++i) {
		const auto &item = set->items[i];
		const auto *entry = context->selected[i].entry;
		auto &layer = layers[i + 1];
		layer.source = entry ? entry->location : item.source;
		layer.kind = item.release_root ? PL_SOURCE_CHANNEL : item.kind;
		layer.root = item.release_root;
		status = read_layer(layers, i + 1, options, error);
		if (status != PUBLISHER_OK && status != PUBLISHER_CANCELLED) {
			log_overlay_read("overlay", layer.source, item.alias,
				status, error);
			px_error_context(error, "Read overlay", layer.source);
		}
	}
	if (status == PUBLISHER_OK)
		status = compose(options, layers, count, out, error);
	for (size_t i = 0; i < count; ++i)
		if (!layers[i].borrowed)
			publisher_release_free(&layers[i].release);
	free(layers);
	return status;
}
