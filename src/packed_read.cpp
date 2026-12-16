#include "packed_read.hpp"
#include "internal.h"
#include "util.h"
#include <stdlib.h>
#include <string.h>

static int compare_versions(const void *a, const void *b)
{
	return strcmp(((const pack_version *)a)->id,
		((const pack_version *)b)->id);
}

static int compare_objects(const void *a, const void *b)
{
	return strcmp(((const pack_object *)a)->digest,
		((const pack_object *)b)->digest);
}

static const pack_version *find_version(pack_repository *repo, const char *id)
{
	pack_version key{id, NULL, 0};
	return repo->version_count ? (const pack_version *)bsearch(&key,
		repo->versions, repo->version_count, sizeof(key),
		compare_versions) : NULL;
}

bool px_packed_is_retired(const pack_repository *repo, const char *version)
{
	return repo->retired_count && bsearch(&version, repo->retired,
		repo->retired_count, sizeof(*repo->retired), px_string_compare);
}

static publisher_status catalog_error(publisher_error *error)
{
	return px_fail(error, PUBLISHER_INTEGRITY, "Invalid file pack catalog");
}

static const unsigned char catalog_magic[] =
	{0x89, 'P', 'C', 'A', 'T', '\r', '\n', 1};
static constexpr size_t catalog_header = sizeof(catalog_magic) + 16 + 1;

struct catalog_writer {
	unsigned char *next;
	uint64_t size;
};

static void catalog_write(catalog_writer *writer, const void *data,
	size_t size)
{
	if (writer->next) {
		memcpy(writer->next, data, size);
		writer->next += size;
	}
	writer->size += size;
}

static void write_count(catalog_writer *writer, uint32_t count)
{
	unsigned char bytes[4];
	for (unsigned int i = 0; i < sizeof(bytes); ++i)
		bytes[i] = (unsigned char)(count >> (i * 8));
	catalog_write(writer, bytes, sizeof(bytes));
}

static void write_number(catalog_writer *writer, uint64_t value)
{
	unsigned char bytes[10];
	size_t size = 0;
	do {
		unsigned char low = (unsigned char)(value & 127);
		value >>= 7;
		bytes[size++] = low | (value ? 128 : 0);
	} while (value);
	catalog_write(writer, bytes, size);
}

static void write_digest(catalog_writer *writer, const char *hex,
	size_t size)
{
	unsigned char digest[64];
	if (writer->next) {
		if (size == 32) {
			px_digest_decode(hex, digest);
		} else {
			publisher_fingerprint_info fingerprint;
			publisher_fingerprint_decode(hex, &fingerprint, NULL);
			memcpy(digest, fingerprint.name_sha256, 32);
			memcpy(digest + 32, fingerprint.metadata_sha256, 32);
		}
	}
	catalog_write(writer, digest, size);
}

/* The directory precedes packs, 256 object buckets, 256 version buckets
 * and retired fingerprints. Each slot pins the exact stored block bytes.
 */
static constexpr size_t slots = 514;
static constexpr size_t directory_size = catalog_header + slots * 44;
static constexpr size_t primary_probe = 32768;
static constexpr size_t cached_block_limit = 128 * 1024;
static constexpr size_t default_gap_cost = 32 * 1024;
static constexpr size_t max_gap_cost = 256 * 1024;

static unsigned bucket(const char *hex)
{
	char pair[] = {hex[0], hex[1], 0};
	return (unsigned)strtoul(pair, NULL, 16);
}

struct block_layout {
	uint32_t count[slots];
	uint32_t size[slots];
};

static void record_size(block_layout *layout, size_t slot, size_t size)
{
	if (layout) {
		++layout->count[slot];
		layout->size[slot] += (uint32_t)size;
	}
}

static publisher_status block_hash(const unsigned char *data, size_t size,
	unsigned char digest[32], publisher_error *error)
{
	char hex[65];
	auto status = px_hash(data, size, hex, error);
	if (status == PUBLISHER_OK)
		px_digest_decode(hex, digest);
	return status;
}

static publisher_status encode_blocks(unsigned char *raw, size_t size,
	const block_layout *layout, unsigned char flag, publisher_buffer **out,
	publisher_error *error)
{
	auto *bytes = (unsigned char *)malloc(size + directory_size + slots);
	if (!bytes)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate indexed catalog");
	memcpy(bytes, raw, catalog_header);
	bytes[24] = flag;
	catalog_writer table = {bytes + catalog_header, 0};
	catalog_writer body = {bytes + directory_size, directory_size};
	raw += catalog_header;
	for (size_t i = 0; i < slots; ++i) {
		size_t n = layout->size[i];
		publisher_buffer *block = NULL;
		unsigned char hash[32] = {};
		if (n) {
			auto *input = (unsigned char *)malloc(n + 1);
			if (!input) {
				free(bytes);
				return px_fail(error, PUBLISHER_MEMORY,
					"Cannot allocate catalog block");
			}
			memcpy(input + 1, raw, n);
			raw += n;
			auto status = px_binary_pack(input, n + 1, 1, &block,
				error, true);
			if (status == PUBLISHER_OK)
				status = block_hash(block->data, block->size,
					hash, error);
			if (status != PUBLISHER_OK) {
				publisher_buffer_free(&block);
				free(bytes);
				return status;
			}
			catalog_write(&body, block->data, block->size);
		}
		write_count(&table, layout->count[i]);
		write_count(&table, (uint32_t)n);
		write_count(&table, block ? (uint32_t)block->size : 0);
		catalog_write(&table, hash, sizeof(hash));
		publisher_buffer_free(&block);
	}
	return px_buffer_take((char *)bytes, (size_t)body.size, out, error);
}

static void write_catalog(const pack_repository *repo, catalog_writer *writer,
	block_layout *layout = NULL)
{
	catalog_write(writer, catalog_magic, sizeof(catalog_magic));
	write_count(writer, (uint32_t)repo->file_count);
	write_count(writer, (uint32_t)repo->object_count);
	write_count(writer, (uint32_t)repo->version_count);
	write_count(writer, (uint32_t)repo->retired_count);
	const unsigned char flags = 0;
	catalog_write(writer, &flags, 1);
	for (size_t i = 0; i < repo->file_count; ++i) {
		size_t start = (size_t)writer->size;
		const pack_file *file = &repo->files[i];
		write_digest(writer, file->id, 32);
		write_number(writer, file->size);
		write_number(writer, file->base);
		if (layout)
			record_size(layout, 0,
				(size_t)writer->size - start);
	}
	for (size_t i = 0; i < repo->object_count; ++i) {
		size_t start = (size_t)writer->size;
		const pack_object *object = &repo->objects[i];
		write_digest(writer, object->digest, 32);
		write_number(writer, (size_t)(object->pack - repo->files));
		write_number(writer, object->offset);
		write_number(writer, object->size);
		if (layout)
			record_size(layout, 1 + bucket(object->digest),
				(size_t)writer->size - start);
	}
	for (size_t i = 0; i < repo->version_count; ++i) {
		size_t start = (size_t)writer->size;
		const pack_version *version = &repo->versions[i];
		write_digest(writer, version->id, 64);
		write_number(writer, version->size);
		catalog_write(writer, version->metadata, version->size);
		if (version->route_size)
			catalog_write(writer, version->routes,
				version->route_size);
		if (layout)
			record_size(layout, 257 + bucket(version->id),
				(size_t)writer->size - start);
	}
	for (size_t i = 0; i < repo->retired_count; ++i) {
		write_digest(writer, repo->retired[i], 64);
		record_size(layout, 513, 64);
	}
}

/* A route is a one-based pack index and an offset. Index zero omits the
 * route. The length and digest remain part of the exact descriptor.
 */
static publisher_status encode_routes(pack_repository *repo,
	unsigned char *routes, publisher_error *error)
{
	for (size_t i = 0; i < repo->version_count; ++i) {
		auto &row = repo->versions[i];
		publisher_version *version = NULL;
		auto status = publisher_version_decode(row.metadata, row.size,
			row.id, &version, error);
		if (status != PUBLISHER_OK)
			return status;
		const auto *info = publisher_version_info(version);
		const char *digests[] = {info->sha256, info->header_sha256};
		catalog_writer writer = {routes, 0};
		for (const char *digest : digests) {
			const auto *obj = digest ?
				px_packed_find_object(repo, digest) : NULL;
			size_t index = obj ? obj->pack - repo->files + 1 : 0;
			write_number(&writer, index);
			if (obj)
				write_number(&writer, obj->offset);
		}
		publisher_version_free(&version);
		row.routes = routes;
		row.route_size = (uint8_t)writer.size;
		routes += writer.size;
	}
	return PUBLISHER_OK;
}

publisher_status px_catalog_encode(pack_repository *repo,
	publisher_buffer **out, publisher_error *error, bool inline_routes)
{
	*out = NULL;
	if (repo->file_count > UINT32_MAX || repo->object_count > UINT32_MAX ||
	    repo->version_count > UINT32_MAX || repo->retired_count > UINT32_MAX)
		return px_fail(error, PUBLISHER_CAPACITY,
			"Pack catalog exceeds its record budget");
	catalog_writer writer = {};
	write_catalog(repo, &writer);
	if (writer.size > px_catalog_limit)
		return px_fail(error, PUBLISHER_CAPACITY,
			"Pack catalog exceeds its byte budget");
	size_t size = (size_t)writer.size;
	char *bytes = (char *)malloc(size);
	if (!bytes)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate pack catalog");
	writer = {(unsigned char *)bytes, 0};
	if (size >= 512 * 1024 && size + directory_size + slots <=
	    px_catalog_limit) {
		if (repo->object_count > 1)
			qsort(repo->objects, repo->object_count,
				sizeof(pack_object), compare_objects);
		if (repo->version_count > 1)
			qsort(repo->versions, repo->version_count,
				sizeof(pack_version), compare_versions);
		unsigned char *routes = NULL;
		auto status = PUBLISHER_OK;
		const size_t max_routes = px_catalog_limit - size -
			directory_size - slots;
		if (inline_routes && repo->version_count &&
		    repo->version_count <= max_routes / 40) {
			routes = (unsigned char *)malloc(
				repo->version_count * 40);
			status = routes ? encode_routes(repo, routes, error) :
				px_fail(error, PUBLISHER_MEMORY,
					"Cannot allocate inline pack routes");
			if (status == PUBLISHER_OK) {
				catalog_writer measured = {};
				write_catalog(repo, &measured);
				if (measured.size > size) {
					free(bytes);
					size = (size_t)measured.size;
					bytes = (char *)malloc(size);
					if (!bytes)
						status = px_fail(error,
							PUBLISHER_MEMORY,
							"Out of memory");
				}
			}
		}
		if (status == PUBLISHER_OK) {
			writer = {(unsigned char *)bytes, 0};
			block_layout layout = {};
			write_catalog(repo, &writer, &layout);
			status = encode_blocks((unsigned char *)bytes, size,
				&layout, routes ? 3 : 2, out, error);
		}
		for (size_t i = 0; routes && i < repo->version_count; ++i) {
			repo->versions[i].routes = NULL;
			repo->versions[i].route_size = 0;
		}
		free(routes);
		free(bytes);
		return status;
	}
	write_catalog(repo, &writer);
	return px_binary_pack((unsigned char *)bytes, size, catalog_header,
		out, error);
}

struct catalog_reader {
	const unsigned char *next;
	size_t left;
	char *key;
};

static const unsigned char *catalog_read(catalog_reader *reader, size_t size)
{
	if (size > reader->left)
		return NULL;
	const unsigned char *bytes = reader->next;
	reader->next += size;
	reader->left -= size;
	return bytes;
}

static uint32_t read_count(catalog_reader *reader)
{
	const unsigned char *bytes = catalog_read(reader, 4);
	uint32_t count = 0;
	for (unsigned int i = 0; i < 4; ++i)
		count |= (uint32_t)bytes[i] << (i * 8);
	return count;
}

static bool read_number(catalog_reader *reader, uint64_t *out)
{
	*out = 0;
	for (unsigned int shift = 0; shift <= 63; shift += 7) {
		const unsigned char *byte = catalog_read(reader, 1);
		if (!byte || (shift == 63 && *byte > 1))
			return false;
		*out |= (uint64_t)(*byte & 127) << shift;
		if (*byte < 128)
			return *byte || !shift;
	}
	return false;
}

static const char *read_digest(catalog_reader *reader, size_t size)
{
	const unsigned char *digest = catalog_read(reader, size);
	if (!digest)
		return NULL;
	char *key = reader->key;
	px_hex_encode(digest, size, key);
	reader->key += 2 * size + 1;
	return key;
}

static bool read_inline_route(catalog_reader *reader,
	const pack_repository *repo, const pack_file **pack, uint64_t *offset)
{
	uint64_t index;
	*pack = NULL;
	*offset = 0;
	if (!read_number(reader, &index) || index > repo->file_count)
		return false;
	if (!index)
		return true;
	*pack = &repo->files[index - 1];
	return read_number(reader, offset) && *offset <= (*pack)->size;
}

static publisher_status allocate_catalog(pack_repository *repo,
	size_t key_bytes, publisher_error *error)
{
	repo->keys = key_bytes ? (char *)malloc(key_bytes) : NULL;
	if (repo->file_count)
		repo->files = (pack_file *)calloc(repo->file_count,
			sizeof(*repo->files));
	if (repo->object_count)
		repo->objects = (pack_object *)calloc(repo->object_count,
			sizeof(*repo->objects));
	if (repo->version_count)
		repo->versions = (pack_version *)calloc(repo->version_count,
			sizeof(*repo->versions));
	if (repo->retired_count)
		repo->retired = (const char **)calloc(repo->retired_count,
			sizeof(*repo->retired));
	if ((key_bytes && !repo->keys) ||
	    (repo->file_count && !repo->files) ||
	    (repo->object_count && !repo->objects) ||
	    (repo->version_count && !repo->versions) ||
	    (repo->retired_count && !repo->retired))
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate pack catalog index");
	return PUBLISHER_OK;
}

static bool read_catalog_records(catalog_reader *reader, pack_repository *repo,
	size_t provider, bool skip_files = false, bool inline_routes = false)
{
	for (size_t i = 0; !skip_files && i < repo->file_count; ++i) {
		const char *id = read_digest(reader, 32);
		uint64_t size, base;
		if (!id || !read_number(reader, &size) || !size ||
		    size > INT64_MAX || !read_number(reader, &base) || base > 1)
			return false;
		repo->files[i] = {id, size, base != 0};
	}
	for (size_t i = 0; i < repo->object_count; ++i) {
		const char *digest = read_digest(reader, 32);
		uint64_t index, offset, size;
		if (!digest || !read_number(reader, &index) ||
		    index >= repo->file_count || !read_number(reader, &offset) ||
		    !read_number(reader, &size))
			return false;
		const pack_file *file = &repo->files[index];
		if (offset > file->size || size > file->size - offset)
			return false;
		repo->objects[i] = {digest, file, provider, offset, size, i};
	}
	for (size_t i = 0; i < repo->version_count; ++i) {
		const char *id = read_digest(reader, 64);
		uint64_t size;
		if (!id || !read_number(reader, &size) || !size ||
		    size > PX_METADATA_LIMIT)
			return false;
		const auto *metadata = (const char *)catalog_read(reader,
			(size_t)size);
		if (!metadata)
			return false;
		auto &row = repo->versions[i];
		row = {id, metadata, (size_t)size};
		if (inline_routes) {
			row.routes = reader->next;
			for (unsigned n = 0; n < 2; ++n) {
				const pack_file *pack;
				uint64_t offset;
				if (!read_inline_route(reader, repo, &pack,
						&offset))
					return false;
			}
			row.route_size = (uint8_t)(reader->next - row.routes);
		}
	}
	for (size_t i = 0; i < repo->retired_count; ++i) {
		repo->retired[i] = read_digest(reader, 64);
		if (!repo->retired[i])
			return false;
	}
	return !reader->left;
}

static publisher_status validate_catalog(pack_repository *repo,
	publisher_error *error)
{
	if (repo->file_count > 1) {
		auto **keys = (const char **)malloc(repo->file_count *
			sizeof(const char *));
		if (!keys)
			return px_fail(error, PUBLISHER_MEMORY,
				"Cannot validate pack catalog keys");
		for (size_t i = 0; i < repo->file_count; ++i)
			keys[i] = repo->files[i].id;
		qsort(keys, repo->file_count, sizeof(*keys), px_string_compare);
		bool unique = true;
		for (size_t i = 1; unique && i < repo->file_count; ++i)
			unique = strcmp(keys[i - 1], keys[i]) != 0;
		free(keys);
		if (!unique)
			return catalog_error(error);
	}
	if (repo->object_count > 1)
		qsort(repo->objects, repo->object_count, sizeof(*repo->objects),
			compare_objects);
	if (repo->version_count > 1)
		qsort(repo->versions, repo->version_count,
			sizeof(pack_version), compare_versions);
	if (repo->retired_count > 1)
		qsort(repo->retired, repo->retired_count, sizeof(*repo->retired),
			px_string_compare);
	for (size_t i = 1; i < repo->object_count; ++i)
		if (!compare_objects(&repo->objects[i - 1], &repo->objects[i]))
			return catalog_error(error);
	for (size_t i = 1; i < repo->version_count; ++i)
		if (!compare_versions(&repo->versions[i - 1], &repo->versions[i]))
			return catalog_error(error);
	for (size_t i = 0; i < repo->retired_count; ++i)
		if ((i && !strcmp(repo->retired[i - 1], repo->retired[i])) ||
		    find_version(repo, repo->retired[i]))
			return catalog_error(error);
	return PUBLISHER_OK;
}

struct catalog_block {
	uint32_t count, size, stored, offset;
	unsigned char hash[32];
};

struct catalog_index {
	catalog_block blocks[slots];
	uint64_t total;
	size_t gap_cost;
	const char *root;
	size_t provider;
	publisher_progress_fn progress;
	void *state;
	publisher_buffer *prefix;
	const pack_repository *owner;
	const pack_block_cache *cache;
	bool inline_routes;
	pack_repository *objects[256];
	pack_repository selected_objects;
	bool selected[256];
};

static bool read_directory(catalog_index *index, const unsigned char *data)
{
	if (memcmp(data, catalog_magic, 8) ||
	    (data[24] != 2 && data[24] != 3) ||
	    index->total > px_catalog_limit)
		return false;
	index->inline_routes = data[24] == 3;
	catalog_reader header = {data + 8, 16, NULL};
	catalog_reader table = {data + catalog_header, slots * 44, NULL};
	uint64_t stored = directory_size, decoded = directory_size;
	uint64_t counts[4] = {};
	const unsigned char empty[32] = {};
	for (size_t i = 0; i < slots; ++i) {
		auto &b = index->blocks[i];
		b.offset = (uint32_t)stored;
		b.count = read_count(&table);
		b.size = read_count(&table);
		b.stored = read_count(&table);
		memcpy(b.hash, catalog_read(&table, 32), 32);
		size_t section = !i ? 0 : i <= 256 ? 1 : i <= 512 ? 2 : 3;
		const uint64_t minimum[] = {34, 35, 66, 64};
		if ((!b.count && (b.size || b.stored ||
		     memcmp(b.hash, empty, 32))) ||
		    (b.count && (b.size < b.count * minimum[section] ||
		     b.stored < 2)))
			return false;
		counts[section] += b.count;
		stored += b.stored;
		decoded += b.size;
	}
	for (uint64_t count : counts)
		if (count != read_count(&header))
			return false;
	return stored == index->total && decoded <= px_catalog_limit;
}

static publisher_status expand_block(const catalog_block &block,
	const unsigned char *data, unsigned char *dest, publisher_error *error)
{
	unsigned char hash[32];
	auto status = block_hash(data, block.stored, hash, error);
	if (status != PUBLISHER_OK)
		return status;
	if (memcmp(hash, block.hash, 32))
		return catalog_error(error);
	publisher_buffer *body = NULL;
	status = px_binary_unpack(data, block.stored, 1, block.size + 1,
		&body, error);
	if (status != PUBLISHER_OK)
		return status;
	if ((body ? body->size : block.stored - 1) != block.size)
		status = catalog_error(error);
	else
		memcpy(dest, body ? body->data : data + 1, block.size);
	publisher_buffer_free(&body);
	return status;
}

static size_t block_end(const catalog_block &block)
{
	return (size_t)block.offset + block.stored;
}

static size_t range_end(const catalog_index *index, const bool *selected,
	size_t first, size_t limit, bool full)
{
	size_t end = first + 1;
	for (size_t next = end; next < slots; ++next) {
		if (!selected[next])
			continue;
		size_t stop = block_end(index->blocks[end - 1]);
		size_t offset = index->blocks[next].offset;
		if (offset - stop > limit ||
		    (!full && stop <= index->prefix->size &&
		     block_end(index->blocks[next]) > index->prefix->size))
			break;
		end = next + 1;
	}
	return end;
}

/* Include cheap gaps in one transfer, but validate and decode only
 * selected blocks. Cached blocks are verified against the pinned digest.
 */
static publisher_status read_blocks(catalog_index *index, size_t begin,
	size_t end, const bool *missing, unsigned char *const *dest,
	const unsigned char *full, publisher_error *error)
{
	auto *blocks = index->blocks;
	const auto &last = blocks[end - 1];
	size_t start = blocks[begin].offset;
	size_t stop = last.offset + last.stored;
	unsigned char *buffer = NULL;
	const unsigned char *source = full ? full : index->prefix->data;
	publisher_status status = PUBLISHER_OK;
	if (!full && stop > index->prefix->size) {
		buffer = (unsigned char *)malloc(stop - start);
		if (!buffer)
			return px_fail(error, PUBLISHER_MEMORY,
				"Cannot allocate catalog range");
		status = px_fetch_range_into(index->root, px_catalog_path,
			buffer, start, stop - start, index->total,
			index->progress, index->state, error);
		if (status == PUBLISHER_NOT_FOUND)
			status = catalog_error(error);
		source = buffer;
	} else {
		source += start;
	}
	for (size_t i = begin; status == PUBLISHER_OK && i < end; ++i) {
		const auto &b = blocks[i];
		if (missing[i]) {
			status = expand_block(b, source, dest[i], error);
			if (status == PUBLISHER_OK && buffer && index->cache)
				index->cache->write(index->cache->state, b.hash,
					source, b.stored);
		}
		source += b.stored;
	}
	free(buffer);
	return status;
}

static bool parse_bucket(catalog_reader *reader, pack_repository *repo,
	const catalog_block &block, size_t slot, catalog_index *index)
{
	pack_repository part = {};
	const auto *packs = index->owner ? index->owner : repo;
	part.files = packs->files;
	part.file_count = packs->file_count;
	if (slot && slot <= 256) {
		part.objects = repo->objects + repo->object_count;
		part.object_count = block.count;
	} else if (slot && slot <= 512) {
		part.versions = repo->versions + repo->version_count;
		part.version_count = block.count;
	} else if (slot) {
		part.retired = repo->retired;
		part.retired_count = block.count;
	}
	reader->left = block.size;
	if (!read_catalog_records(reader, &part, index->provider,
			slot != 0, index->inline_routes))
		return false;
	for (size_t i = 0; i < part.object_count; ++i) {
		auto &o = part.objects[i];
		o.order = repo->object_count + i;
		if (bucket(o.digest) != slot - 1)
			return false;
	}
	for (size_t i = 0; i < part.version_count; ++i)
		if (bucket(part.versions[i].id) != slot - 257)
			return false;
	repo->object_count += part.object_count;
	repo->version_count += part.version_count;
	return true;
}

/* A full read validates every section. Sparse reads materialize just the
 * requested versions or objects, with the same record and size checks.
 */
static publisher_status select_blocks(catalog_index *index,
	pack_repository *repo, const unsigned char *full, const bool *versions,
	const bool *objects, publisher_error *error)
{
	bool take[slots] = {};
	size_t bytes = 0;
	for (size_t i = 0; i < slots; ++i) {
		if (full)
			take[i] = true;
		else if (!i)
			take[i] = !index->owner;
		else if (i <= 256)
			take[i] = objects && objects[i - 1];
		else if (i <= 512 && versions)
			take[i] = versions[i - 257];
		if (!take[i] || !index->blocks[i].count) {
			take[i] = false;
			continue;
		}
		auto &b = index->blocks[i];
		bytes += b.size;
		if (!i)
			repo->file_count = b.count;
		else if (i <= 256)
			repo->object_count += b.count;
		else if (i <= 512)
			repo->version_count += b.count;
		else
			repo->retired_count = b.count;
	}
	size_t keys = (repo->file_count + repo->object_count) * 65 +
		(repo->version_count + repo->retired_count) * 129;
	auto status = allocate_catalog(repo, keys, error);
	if (status != PUBLISHER_OK)
		return status;
	auto *raw = (unsigned char *)malloc(bytes ? bytes : 1);
	if (!raw)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot expand catalog blocks");
	unsigned char *dest[slots] = {};
	bool missing[slots] = {};
	size_t at = 0, remote = 0;
	for (size_t i = 0; i < slots; ++i) {
		if (!take[i])
			continue;
		const auto &block = index->blocks[i];
		dest[i] = raw + at;
		at += block.size;
		missing[i] = true;
		if (full || block.offset + block.stored <= index->prefix->size)
			continue;
		if (index->cache && block.stored <= cached_block_limit) {
			auto *stored = (unsigned char *)malloc(block.stored);
			if (stored && index->cache->read(index->cache->state,
					block.hash, stored, block.stored) &&
			    expand_block(block, stored, dest[i], NULL) ==
					PUBLISHER_OK)
				missing[i] = false;
			free(stored);
		}
		remote += missing[i];
	}
	size_t limit = full ? 0 : remote < 8 ? default_gap_cost :
		index->gap_cost;
	for (size_t i = 0; i < slots && status == PUBLISHER_OK;) {
		if (!missing[i]) {
			++i;
			continue;
		}
		size_t end = range_end(index, missing, i, limit, full != NULL);
		status = read_blocks(index, i, end, missing, dest, full, error);
		i = end;
	}
	repo->object_count = repo->version_count = 0;
	catalog_reader reader = {raw, 0, repo->keys};
	for (size_t i = 0; i < slots && status == PUBLISHER_OK; ++i) {
		if (take[i] && !parse_bucket(&reader, repo, index->blocks[i],
				i, index))
			status = catalog_error(error);
	}
	if (status == PUBLISHER_OK)
		status = validate_catalog(repo, error);
	if (status != PUBLISHER_OK) {
		free(raw);
		return status;
	}
	publisher_buffer_free(&repo->catalog);
	return px_buffer_take((char *)raw, bytes, &repo->catalog, error);
}

static publisher_status indexed_catalog(pack_repository *repo,
	size_t provider, publisher_error *error)
{
	if (repo->catalog->size < directory_size)
		return catalog_error(error);
	auto *index = (catalog_index *)calloc(1, sizeof(catalog_index));
	if (!index)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate catalog directory");
	index->total = repo->catalog->size;
	index->provider = provider;
	auto *data = repo->catalog->data;
	auto status = read_directory(index, data) ?
		select_blocks(index, repo, data, NULL, NULL, error) :
		catalog_error(error);
	free(index);
	return status;
}

static bool sparse_versions(const catalog_index *index, const bool *wanted)
{
	bool selected[slots] = {};
	selected[0] = index->blocks[0].count;
	size_t remote = block_end(index->blocks[0]) > index->prefix->size;
	for (size_t i = 0; i < 256; ++i) {
		const auto &block = index->blocks[257 + i];
		selected[257 + i] = wanted[i] && block.count;
		remote += selected[257 + i];
	}
	size_t gap = remote < 8 ? default_gap_cost : index->gap_cost;
	uint64_t cost = 0;
	for (size_t i = 0; i < slots;) {
		if (!selected[i]) {
			++i;
			continue;
		}
		size_t end = range_end(index, selected, i, gap, false);
		size_t stop = block_end(index->blocks[end - 1]);
		if (stop > index->prefix->size)
			cost += stop - index->blocks[i].offset + gap;
		i = end;
	}
	return cost < index->total + gap;
}

static pack_repository *cached_bucket(catalog_index *index, unsigned key)
{
	return index->selected[key] ? &index->selected_objects :
		index->objects[key];
}

publisher_status px_packed_select_objects(pack_repository *repo,
	const bool *wanted, publisher_error *error)
{
	auto *index = repo->index;
	if (!index || index->selected_objects.catalog)
		return PUBLISHER_OK;
	bool any = false;
	for (size_t i = 0; i < 256; ++i) {
		index->selected[i] = wanted[i] && !cached_bucket(index, i) &&
			index->blocks[i + 1].count;
		any |= index->selected[i];
	}
	if (!any)
		return PUBLISHER_OK;
	return select_blocks(index, &index->selected_objects, NULL, NULL,
		index->selected, error);
}

publisher_status px_packed_objects(pack_repository *repo, const char *digest,
	publisher_error *error)
{
	auto *index = repo->index;
	if (!index)
		return PUBLISHER_OK;
	unsigned key = bucket(digest);
	if (cached_bucket(index, key) || !index->blocks[key + 1].count)
		return PUBLISHER_OK;
	auto *part = (pack_repository *)calloc(1, sizeof(pack_repository));
	if (!part)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate object catalog bucket");
	bool wanted[256] = {};
	wanted[key] = true;
	auto status = select_blocks(index, part, NULL, NULL, wanted, error);
	if (status == PUBLISHER_OK)
		index->objects[key] = part;
	else {
		px_packed_clear(part);
		free(part);
	}
	return status;
}

pack_object *px_packed_find_object(pack_repository *repo, const char *digest)
{
	if (repo->index) {
		repo = cached_bucket(repo->index, (int)bucket(digest));
		if (!repo)
			return NULL;
	}
	pack_object key{};
	key.digest = digest;
	return repo->object_count ? (pack_object *)bsearch(&key, repo->objects,
		repo->object_count, sizeof(key), compare_objects) : NULL;
}

publisher_status px_catalog_decode(pack_repository *repo, size_t provider,
	publisher_error *error)
{
	const unsigned char *data = repo->catalog->data;
	size_t size = repo->catalog->size;
	if (size < catalog_header ||
	    memcmp(data, catalog_magic, sizeof(catalog_magic)))
		return catalog_error(error);
	if (data[24] == 2 || data[24] == 3)
		return indexed_catalog(repo, provider, error);
	catalog_reader header = {data + sizeof(catalog_magic), 16, NULL};
	repo->file_count = read_count(&header);
	repo->object_count = read_count(&header);
	repo->version_count = read_count(&header);
	repo->retired_count = read_count(&header);
	publisher_buffer *expanded = NULL;
	publisher_status status = px_binary_unpack(data, size, catalog_header,
		px_catalog_limit, &expanded, error);
	if (status != PUBLISHER_OK)
		return status;
	catalog_reader reader = {data + catalog_header, size - catalog_header,
		NULL};
	if (expanded) {
		publisher_buffer_free(&repo->catalog);
		repo->catalog = expanded;
		reader = {expanded->data, expanded->size, NULL};
	}
	uint64_t files = repo->file_count, objects = repo->object_count;
	uint64_t versions = repo->version_count, retired = repo->retired_count;
	if (files * 34 + objects * 35 + versions * 66 + retired * 64 >
	    reader.left)
		return catalog_error(error);
	uint64_t keys = (files + objects) * 65 + (versions + retired) * 129;
	status = allocate_catalog(repo, (size_t)keys, error);
	reader.key = repo->keys;
	if (status == PUBLISHER_OK && !read_catalog_records(&reader, repo,
		provider))
		status = catalog_error(error);
	return status == PUBLISHER_OK ? validate_catalog(repo, error) : status;
}

publisher_status px_pack_managed(const char *root, bool *out,
	publisher_error *error)
{
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing format output");
	*out = false;
	if (!root || !*root || strstr(root, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"A native file repository is required");
	char *path = px_join(root, px_managed_marker_path);
	publisher_buffer *bytes = NULL;
	publisher_status status = path ? px_read_file(path, 64, NULL, NULL,
		&bytes, error) :
		px_fail(error, PUBLISHER_MEMORY, "Cannot allocate pack catalog");
	if (status == PUBLISHER_OK) {
		if (publisher_buffer_size(bytes) !=
				sizeof(px_managed_marker) - 1 ||
			memcmp(publisher_buffer_data(bytes), px_managed_marker,
				sizeof(px_managed_marker) - 1))
			status = catalog_error(error);
		else
			*out = true;
	} else if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	publisher_buffer_free(&bytes);
	free(path);
	return status;
}

void px_packed_drop_versions(pack_repository *repo)
{
	if (!repo->catalog)
		return;
	/* Only pack names and object digests are still needed. Each is a
	 * validated 64-character key in the bounded catalog input. */
	size_t size = (repo->file_count + repo->object_count) * 65;
	auto *names = (unsigned char *)malloc(size ? size : 1);
	if (!names)
		return;
	char *next = (char *)names;
	for (size_t i = 0; i < repo->file_count; ++i) {
		memcpy(next, repo->files[i].id, 65);
		repo->files[i].id = next;
		next += 65;
	}
	for (size_t i = 0; i < repo->object_count; ++i) {
		memcpy(next, repo->objects[i].digest, 65);
		repo->objects[i].digest = next;
		next += 65;
	}
	free(repo->versions);
	repo->versions = NULL;
	repo->version_count = 0;
	free(repo->retired);
	repo->retired = NULL;
	repo->retired_count = 0;
	free(repo->keys);
	repo->keys = NULL;
	free(repo->catalog->data);
	repo->catalog->data = names;
	repo->catalog->size = size;
}

void px_packed_clear(pack_repository *repo)
{
	if (repo->index) {
		for (auto *part : repo->index->objects) {
			if (part)
				px_packed_clear(part);
			free(part);
		}
		px_packed_clear(&repo->index->selected_objects);
		publisher_buffer_free(&repo->index->prefix);
		free(repo->index);
	}
	publisher_buffer_free(&repo->catalog);
	free(repo->keys);
	free(repo->objects);
	free(repo->versions);
	free(repo->files);
	free(repo->retired);
	*repo = {};
}

publisher_status px_packed_load(pack_repository *repo, size_t provider,
	const char *root, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	if (repo->loaded)
		return PUBLISHER_OK;
	if (repo->wanted_versions && (!strncmp(root, "https://", 8) ||
	    !strncmp(root, "http://", 7))) {
		auto *index = (catalog_index *)calloc(1, sizeof(catalog_index));
		if (!index)
			return px_fail(error, PUBLISHER_MEMORY,
				"Cannot allocate catalog directory");
		px_http_timing timing = {};
		auto status = px_fetch_prefix(root, px_catalog_path,
			primary_probe,
			px_catalog_limit, &index->prefix, &index->total,
			progress, state, error, &timing);
		index->gap_cost = default_gap_cost;
		if (timing.startup_us) {
			/* The small probe gives a noisy throughput estimate.
			 * Bound extra bytes before applying it to many gaps. */
			uint64_t duration = timing.body_us ? timing.body_us : 1;
			double rate = (double)primary_probe / duration;
			double cost = rate * timing.startup_us;
			index->gap_cost = cost > max_gap_cost ? max_gap_cost :
				(size_t)cost;
		}
		if (status == PUBLISHER_OK &&
		    index->total == index->prefix->size) {
			repo->catalog = index->prefix;
			free(index);
			status = px_catalog_decode(repo, provider, error);
			if (status == PUBLISHER_OK)
				repo->loaded = true;
			else
				px_packed_clear(repo);
			return status;
		}
		if (status == PUBLISHER_OK &&
		    index->prefix->size >= directory_size &&
		    read_directory(index, index->prefix->data) &&
		    sparse_versions(index, repo->wanted_versions)) {
			index->root = root;
			index->cache = repo->block_cache;
			index->provider = provider;
			index->progress = progress;
			index->state = state;
			repo->index = index;
			status = select_blocks(index, repo, NULL,
				repo->wanted_versions, NULL, error);
			index->owner = repo;
			if (status == PUBLISHER_OK)
				repo->loaded = true;
			else
				px_packed_clear(repo);
			return status;
		}
		publisher_buffer_free(&index->prefix);
		free(index);
		if (status == PUBLISHER_NOT_FOUND) {
			repo->loaded = true;
			px_clear(error);
			return PUBLISHER_OK;
		}
		if (status != PUBLISHER_INTEGRITY && status != PUBLISHER_OK &&
		    !(status == PUBLISHER_NETWORK && error &&
		      error->http_status == 416))
			return status;
		/* Small, flat, or served without range support. */
		px_clear(error);
	}
	publisher_status status = px_read_location(root, px_catalog_path,
		px_catalog_limit, progress, state, &repo->catalog, error);
	if (status == PUBLISHER_NOT_FOUND) {
		bool managed = false;
		px_clear(error);
		status = strstr(root, "://") ? PUBLISHER_OK :
			px_pack_managed(root, &managed, error);
		if (status == PUBLISHER_OK && managed)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Packed repository is missing its catalog");
	} else if (status == PUBLISHER_OK) {
		status = px_catalog_decode(repo, provider, error);
	}
	if (status == PUBLISHER_OK)
		repo->loaded = true;
	else
		px_packed_clear(repo);
	return status;
}

publisher_status px_packed_find_version(pack_repository *repo,
	const char *version, publisher_version **out, size_t *size,
	publisher_error *error)
{
	const pack_version *entry = find_version(repo, version);
	if (!entry)
		return PUBLISHER_NOT_FOUND;
	*size = entry->size;
	return publisher_version_decode(entry->metadata, *size, version, out,
		error);
}

publisher_status px_packed_inline_routes(pack_repository *repo,
	const publisher_version *version, pack_object routes[2],
	publisher_error *error)
{
	if (!repo->index || !repo->index->inline_routes)
		return PUBLISHER_OK;
	const auto *info = publisher_version_info(version);
	const auto *row = find_version(repo, info->version);
	if (!row || !row->routes)
		return PUBLISHER_OK;
	catalog_reader reader = {row->routes, row->route_size, NULL};
	const char *digests[] = {info->sha256, info->header_sha256};
	uint64_t sizes[] = {info->stored_size, info->header_size};
	for (size_t i = 0; i < 2; ++i) {
		const pack_file *pack;
		uint64_t offset;
		if (!read_inline_route(&reader, repo, &pack, &offset) ||
		    (pack && (!digests[i] || sizes[i] > pack->size - offset)))
			return catalog_error(error);
		if (pack)
			routes[i] = {digests[i], pack, repo->index->provider,
				offset, sizes[i], 0};
	}
	return PUBLISHER_OK;
}

static publisher_status fetch_packed_range(const char *root,
	const pack_file *pack, FILE *stream, unsigned char *bytes,
	uint64_t offset, uint64_t size, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	if (!size)
		return PUBLISHER_OK;
	char relative[80];
	snprintf(relative, sizeof(relative), "packs/%s.hogg", pack->id);
	publisher_status status = bytes ?
		px_fetch_range_into(root, relative, bytes, offset, (size_t)size,
			pack->size, progress, state, error) :
		px_fetch_range(root, relative, stream, offset, size, pack->size,
			progress, state, error);
	if (status == PUBLISHER_NOT_FOUND)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"File pack referenced by catalog is missing");
	return status;
}

publisher_status px_packed_fetch_range(const char *root, const pack_file *pack,
	FILE *output, uint64_t offset, uint64_t size,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	return fetch_packed_range(root, pack, output, NULL, offset, size,
		progress, state, error);
}

publisher_status px_packed_fetch_range_into(const char *root,
	const pack_file *pack, unsigned char *output, uint64_t offset,
	size_t size, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	return fetch_packed_range(root, pack, NULL, output, offset, size,
		progress, state, error);
}
