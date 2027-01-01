#include "internal.h"
#include "low_level.hpp"
#include "pack_authoring.hpp"
#include "util.h"

#include <mbedtls/md5.h>
#include <mbedtls/sha256.h>
#include <piggle/header_cache.h>
#include <zlib-ng.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

static publisher_status object_path(const char *root, const char *digest,
	char **out, publisher_error *error)
{
	char relative[80];
	snprintf(relative, sizeof(relative), "objects/%s", digest);
	*out = px_join(root, relative);
	return *out ? PUBLISHER_OK
		    : px_fail(error, PUBLISHER_MEMORY,
			      "Object path allocation failed");
}

static publisher_status publish_object(const char *root, const char *digest,
	uint64_t size, FILE *stage, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	char *path = NULL;
	publisher_status status = object_path(root, digest, &path, error);
	if (status != PUBLISHER_OK)
		return status;
	status = px_progress(
		progress, state, "publish", path, 0, 1, error);
	if (status == PUBLISHER_OK)
		status = px_inspect(path, 0, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = px_write_stream(
			path, stage, 0, progress, state, error);
		if (status != PUBLISHER_CONFLICT) {
			free(path);
			return status;
		}
		/* Another tree may have published this immutable object. */
		px_clear(error);
		status = px_inspect(path, 0, error);
	}
	if (status == PUBLISHER_OK) {
		FILE *existing = NULL;
		char observation[256];
		status = px_open_source(
			path, &existing, observation, NULL, error);
		if (status == PUBLISHER_OK)
			status = px_hash_stream(
				existing, size, digest, progress, state, error);
		if (existing)
			fclose(existing);
	}
	free(path);
	return status;
}

static publisher_status publish_descriptor(const char *root,
	const char *relative, const publisher_buffer *descriptor,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	char *path = px_join(root, relative);
	if (!path)
		return px_fail(error, PUBLISHER_MEMORY,
			"Descriptor path allocation failed");
	publisher_status status = px_inspect(path, 0, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = px_write(path, publisher_buffer_data(descriptor),
			publisher_buffer_size(descriptor), 0, progress, state,
			error);
		if (status != PUBLISHER_CONFLICT) {
			free(path);
			return status;
		}
		px_clear(error);
		status = px_inspect(path, 0, error);
	}
	free(path);
	publisher_buffer *existing = NULL;
	if (status == PUBLISHER_OK)
		status = px_read_location(root, relative, PX_METADATA_LIMIT,
			progress, state, &existing, error);
	if (status == PUBLISHER_OK &&
		(publisher_buffer_size(existing) !=
			publisher_buffer_size(descriptor) ||
		 memcmp(publisher_buffer_data(existing),
			publisher_buffer_data(descriptor),
			publisher_buffer_size(descriptor))))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Existing version descriptor is corrupt");
	publisher_buffer_free(&existing);
	return status;
}

static publisher_status compress_part(zng_stream *stream,
	mbedtls_sha256_context *hash, FILE *file, uint64_t *size,
	const unsigned char *input, size_t length, int finish,
	publisher_error *error)
{
	stream->next_in = (unsigned char *)input;
	stream->avail_in = (uint32_t)length;
	unsigned char output[PX_CHUNK_SIZE];
	int code;
	do {
		stream->next_out = output;
		stream->avail_out = sizeof(output);
		code = zng_deflate(stream, finish ? Z_FINISH : Z_NO_FLUSH);
		if (code != Z_OK && code != Z_STREAM_END)
			return px_fail(
				error, PUBLISHER_IO, "Compression failed");
		size_t count = sizeof(output) - stream->avail_out;
		if (count > UINT64_MAX - *size ||
			mbedtls_sha256_update(hash, output, count))
			return px_fail(
				error, PUBLISHER_IO, "Stored hash failed");
		if (file && count && fwrite(output, 1, count, file) != count)
			return px_fail(error, PUBLISHER_IO,
				"Cannot stage compressed content");
		*size += count;
	} while (stream->avail_in || !stream->avail_out ||
		 (finish && code != Z_STREAM_END));
	return PUBLISHER_OK;
}

static uint32_t header_word(const unsigned char bytes[4], int big_endian);

static const char *header_mode_name(publisher_header_mode mode)
{
	switch (mode) {
	case PUBLISHER_HEADER_NONE:
		return "none";
	case PUBLISHER_HEADER_FULL:
		return "full";
	case PUBLISHER_HEADER_PREFIX:
		return "prefix";
	case PUBLISHER_HEADER_U32LE:
		return "u32le";
	case PUBLISHER_HEADER_U32BE:
		return "u32be";
	default:
		return "auto";
	}
}

static publisher_status header_length_error(const char *recipe,
	uint64_t header_size, uint64_t logical_size, publisher_error *error)
{
	char message[192];
	snprintf(message, sizeof(message),
		"Invalid cached header (%s): claims %" PRIu64
		" bytes; source has %" PRIu64 " bytes; limit is %u bytes",
		recipe, header_size, logical_size, PX_HEADER_LIMIT);
	return px_fail(error, PUBLISHER_INVALID, message);
}

static publisher_status automatic_header_error(const char *name,
	const unsigned char *bytes, size_t length, uint64_t logical_size,
	publisher_error *error)
{
	/* Failed probes clear their output. Classify independently before
	 * explaining a length; the successful probe remains authoritative.
	 */
	pg_header_recipe recipe = {};
	if (pg_header_cache_classify(name, &recipe, NULL) != PG_OK)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid automatic cached header");
	if (recipe.mode == PG_HEADER_RECIPE_PREFIX)
		return header_length_error("prefix", recipe.prefix_size,
			logical_size, error);
	if (length >= 4 && (recipe.mode == PG_HEADER_RECIPE_U32LE ||
		recipe.mode == PG_HEADER_RECIPE_U32BE)) {
		int big_endian = recipe.mode == PG_HEADER_RECIPE_U32BE;
		int64_t size = (int64_t)header_word(bytes, big_endian) +
			recipe.adjustment;
		if (size >= 0)
			return header_length_error(big_endian ? "u32be" :
				"u32le", (uint64_t)size, logical_size, error);
	}
	return px_fail(error, PUBLISHER_INVALID,
		"Invalid automatic cached header");
}

static publisher_status automatic_header(const char *name,
	const unsigned char *bytes, size_t length, uint64_t logical_size,
	publisher_header_recipe *recipe, uint64_t *size,
	publisher_error *error)
{
	pg_header_cache_info info = {};
	pg_status status = pg_header_cache_probe(name, bytes, length,
		logical_size, &info, NULL);
	if (status == PG_CAPACITY)
		return px_fail(error, PUBLISHER_CONFLICT,
			"Source changed during capture");
	if (status == PG_CORRUPT)
		return automatic_header_error(name, bytes, length,
			logical_size, error);
	if (status != PG_OK)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid automatic cached header");
	switch (info.recipe.mode) {
	case PG_HEADER_RECIPE_NONE:
		recipe->mode = PUBLISHER_HEADER_NONE;
		break;
	case PG_HEADER_RECIPE_PREFIX:
		recipe->mode = PUBLISHER_HEADER_PREFIX;
		break;
	case PG_HEADER_RECIPE_U32LE:
		recipe->mode = PUBLISHER_HEADER_U32LE;
		break;
	case PG_HEADER_RECIPE_U32BE:
		recipe->mode = PUBLISHER_HEADER_U32BE;
		break;
	default:
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid automatic cached-header recipe");
	}
	recipe->prefix_size = info.recipe.prefix_size;
	recipe->adjustment = info.recipe.adjustment;
	*size = info.size;
	return PUBLISHER_OK;
}

static uint32_t header_word(const unsigned char bytes[4], int big_endian)
{
	if (big_endian)
		return ((uint32_t)bytes[0] << 24) |
			((uint32_t)bytes[1] << 16) |
			((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
		((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

struct capture_header {
	publisher_header_recipe recipe;
	unsigned char *bytes;
	uint64_t size;
	int automatic;
	int length_prefixed;
};

struct stream_source {
	publisher_read_fn read;
	void *state;
	uint64_t size;
	const char *sha256;
	const char *reason;
	int eof;
};

struct capture_stream {
	stream_source *source;
	FILE *input;
	FILE *raw;
	FILE *compressed;
	mbedtls_sha256_context raw_hash;
	mbedtls_sha256_context stored_hash;
	mbedtls_md5_context logical_md5;
	zng_stream encoder;
	uint64_t logical_size;
	uint64_t count;
	uint64_t stored_size;
	int compress;
	int encoding_started;
};

struct capture_digests {
	char sha[65];
	char md5[33];
	char stored_sha[65];
	char header_sha[65];
};

static inline publisher_status prepare_capture_header(capture_header *header,
	uint64_t logical_size, publisher_error *error)
{
	if (header->automatic)
		header->recipe = publisher_header_recipe{};
	else if (header->recipe.mode == PUBLISHER_HEADER_FULL)
		header->size = logical_size;
	else if (header->recipe.mode == PUBLISHER_HEADER_PREFIX)
		header->size = header->recipe.prefix_size;
	header->length_prefixed =
		header->recipe.mode == PUBLISHER_HEADER_U32LE ||
		header->recipe.mode == PUBLISHER_HEADER_U32BE;
	if (header->size > PX_HEADER_LIMIT || header->size > logical_size)
		return header_length_error(
			header_mode_name(header->recipe.mode), header->size,
			logical_size, error);
	if (header->length_prefixed && logical_size < 4) {
		char message[160];
		snprintf(message, sizeof(message),
			"Invalid cached header (%s): needs 4 prefix bytes; "
			"source has %" PRIu64 " bytes",
			header_mode_name(header->recipe.mode), logical_size);
		return px_fail(error, PUBLISHER_INVALID, message);
	}
	header->bytes = header->size
		? (unsigned char *)malloc((size_t)header->size) : NULL;
	return header->size && !header->bytes
		? px_fail(error, PUBLISHER_MEMORY,
			"Cached-header allocation failed") : PUBLISHER_OK;
}

static inline publisher_status resolve_capture_header(capture_header *header,
	const char *name, const unsigned char *bytes, size_t length,
	uint64_t logical_size, publisher_error *error)
{
	if (header->automatic) {
		publisher_status status = automatic_header(name, bytes, length,
			logical_size, &header->recipe, &header->size, error);
		if (status != PUBLISHER_OK)
			return status;
	} else {
		if (length < 4)
			return px_fail(error, PUBLISHER_CONFLICT,
				"Source changed during capture");
		uint64_t word = header_word(bytes,
			header->recipe.mode == PUBLISHER_HEADER_U32BE);
		int64_t adjustment = header->recipe.adjustment;
		if (adjustment > INT64_MAX - (int64_t)word ||
			adjustment < -(int64_t)word) {
			char message[160];
			snprintf(message, sizeof(message),
				"Invalid cached header "
				"(%s): word %" PRIu64
				" plus adjustment %" PRId64
				" gives invalid length",
				header_mode_name(header->recipe.mode),
				word, adjustment);
			return px_fail(error, PUBLISHER_INVALID, message);
		}
		header->size = (uint64_t)((int64_t)word + adjustment);
	}
	if (header->size > PX_HEADER_LIMIT || header->size > logical_size)
		return header_length_error(
			header_mode_name(header->recipe.mode), header->size,
			logical_size, error);
	header->bytes = header->size
		? (unsigned char *)malloc((size_t)header->size) : NULL;
	return header->size && !header->bytes
		? px_fail(error, PUBLISHER_MEMORY,
			"Cached-header allocation failed") : PUBLISHER_OK;
}

static inline publisher_status start_capture_stream(capture_stream *stream,
	const char *files_root, publisher_status status, publisher_error *error)
{
	stream->raw = files_root && status == PUBLISHER_OK ? tmpfile() : NULL;
	stream->compressed =
		files_root && stream->compress && status == PUBLISHER_OK
		? tmpfile() : NULL;
	if (status == PUBLISHER_OK && files_root &&
		(!stream->raw ||
			(stream->compress && !stream->compressed)))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot stage source content");
	mbedtls_sha256_init(&stream->raw_hash);
	mbedtls_sha256_init(&stream->stored_hash);
	mbedtls_md5_init(&stream->logical_md5);
	if (status == PUBLISHER_OK &&
		(mbedtls_sha256_starts(&stream->raw_hash, 0) ||
			mbedtls_sha256_starts(&stream->stored_hash, 0) ||
			mbedtls_md5_starts(&stream->logical_md5)))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot initialize hashes");
	if (status == PUBLISHER_OK && stream->compress) {
		if (zng_deflateInit2(&stream->encoder, 6, Z_DEFLATED, MAX_WBITS,
			8, Z_DEFAULT_STRATEGY) != Z_OK)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Cannot initialize compression");
		else
			stream->encoding_started = 1;
	}
	return status;
}

static inline publisher_status stage_capture_chunk(capture_stream *stream,
	capture_header *header, const unsigned char *bytes, size_t length,
	publisher_error *error)
{
	if (stream->count < header->size) {
		size_t take = header->size - stream->count < length
			? (size_t)(header->size - stream->count) : length;
		memcpy(header->bytes + stream->count, bytes, take);
	}
	stream->count += length;
	if (mbedtls_sha256_update(&stream->raw_hash, bytes, length) ||
		mbedtls_md5_update(&stream->logical_md5, bytes, length) ||
		(stream->raw &&
			fwrite(bytes, 1, length, stream->raw) != length))
		return px_fail(error, PUBLISHER_IO,
			"Cannot hash or stage source content");
	return stream->encoding_started
		? compress_part(&stream->encoder, &stream->stored_hash,
			stream->compressed, &stream->stored_size, bytes, length,
			0, error) : PUBLISHER_OK;
}

/* Fill a whole chunk across short reads so header inference sees
	* the same prefix as file capture. Check the final producer status.
	*/
static publisher_status read_chunk(stream_source *source, uint64_t remaining,
	unsigned char *bytes, size_t capacity, size_t *length,
	publisher_error *error)
{
	*length = 0;
	while (*length < capacity && !source->eof) {
		size_t available = capacity - *length, count = 0;
		publisher_status status = source->read(source->state,
			bytes + *length, available, &count);
		if (status == PUBLISHER_CANCELLED)
			return px_fail(error, status,
				"Stream capture cancelled");
		if (status != PUBLISHER_OK) {
			source->reason = "read_failed";
			return px_fail(error, PUBLISHER_IO,
				"Cannot read source stream");
		}
		if (count > available) {
			source->reason = "invalid_count";
			return px_fail(error, PUBLISHER_INVALID,
				"Stream read exceeded buffer capacity");
		}
		*length += count;
		source->eof = !count;
		if (*length > remaining ||
			(source->eof && *length != remaining)) {
			source->reason = "length_mismatch";
			return px_fail(error, PUBLISHER_CONFLICT,
				"Source stream length mismatch");
		}
	}
	return PUBLISHER_OK;
}

static inline publisher_status read_capture_stream(capture_stream *stream,
	capture_header *header, const char *name,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	publisher_status status = px_progress(progress, state, "capture", name,
		0, stream->logical_size, error);
	unsigned char bytes[PX_CHUNK_SIZE];
	while (status == PUBLISHER_OK) {
		size_t length;
		if (stream->source) {
			status = read_chunk(stream->source,
				stream->logical_size - stream->count,
				bytes, sizeof(bytes), &length, error);
			if (status != PUBLISHER_OK)
				return status;
		} else
			length = fread(bytes, 1, sizeof(bytes), stream->input);
		if (length > stream->logical_size - stream->count)
			return px_fail(error, PUBLISHER_CONFLICT,
				"Source changed during capture");
		if (!length) {
			if (stream->input && ferror(stream->input))
				return px_fail(error, PUBLISHER_IO,
					"Cannot read source content");
			return PUBLISHER_OK;
		}
		if (!stream->count &&
			(header->automatic || header->length_prefixed))
			status = resolve_capture_header(header, name, bytes,
				length, stream->logical_size, error);
		if (status == PUBLISHER_OK)
			status = stage_capture_chunk(stream, header, bytes,
				length, error);
		if (status == PUBLISHER_OK)
			status = px_progress(progress, state, "capture", name,
				stream->count, stream->logical_size, error);
	}
	return status;
}

static inline publisher_status check_capture_source(capture_stream *stream,
	const char *source, const char *before, publisher_error *error)
{
	char after[256], current[256];
	publisher_status status = px_observe_file(stream->input, after, NULL,
		error);
	if (status == PUBLISHER_OK)
		status = px_source_stat(source, current, error);
	if (status == PUBLISHER_OK &&
		(stream->count != stream->logical_size ||
			strcmp(before, after) || strcmp(after, current)))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Source changed during capture");
	return status;
}

static inline publisher_status finish_capture_hashes(capture_stream *stream,
	const capture_header *header, capture_digests *digests,
	publisher_error *error)
{
	unsigned char sha[32], md5[16], stored_sha[32];
	if (mbedtls_sha256_finish(&stream->raw_hash, sha) ||
		mbedtls_md5_finish(&stream->logical_md5, md5) ||
		mbedtls_sha256_finish(&stream->stored_hash, stored_sha))
		return px_fail(error, PUBLISHER_IO,
			"Cannot finish source hashes");
	px_hex_encode(sha, sizeof(sha), digests->sha);
	px_hex_encode(md5, sizeof(md5), digests->md5);
	px_hex_encode(stored_sha, sizeof(stored_sha), digests->stored_sha);
	return header->recipe.mode != PUBLISHER_HEADER_NONE
		? px_hash(header->bytes, (size_t)header->size,
			digests->header_sha, error) : PUBLISHER_OK;
}

static inline publisher_status publish_capture_header(const char *root,
	const capture_header *header, const char *digest,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	FILE *stage = tmpfile();
	publisher_status status;
	if (!stage || fwrite(header->bytes, 1, (size_t)header->size, stage) !=
		header->size || fflush(stage))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot stage cached header");
	else
		status = publish_object(root, digest, header->size, stage,
			progress, state, error);
	if (stage)
		fclose(stage);
	return status;
}

static inline publisher_status publish_capture(const char *root,
	const capture_stream *stream, const capture_header *header,
	const capture_digests *digests, const publisher_buffer *descriptor,
	const publisher_version *version, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	int compressed = stream->compress &&
		stream->stored_size < stream->logical_size;
	publisher_status status = publish_object(root,
		compressed ? digests->stored_sha : digests->sha,
		compressed ? stream->stored_size : stream->logical_size,
		compressed ? stream->compressed : stream->raw, progress, state,
		error);
	if (status == PUBLISHER_OK && header->size)
		status = publish_capture_header(root, header,
			digests->header_sha, progress, state, error);
	if (status == PUBLISHER_OK) {
		char relative[PUBLISHER_FINGERPRINT_TEXT_CAPACITY + 16];
		snprintf(relative, sizeof(relative), "versions/%s.json",
			publisher_version_info(version)->version);
		status = px_progress(progress, state, "publish", relative, 0, 1,
			error);
		if (status == PUBLISHER_OK)
			status = publish_descriptor(root, relative, descriptor,
				progress, state, error);
	}
	return status;
}

static publisher_status capture(const char *files_root, const char *source,
	stream_source *reader, const char *canonical_name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	capture_header header = {};
	header.recipe = recipe ? *recipe
		: publisher_header_recipe{PUBLISHER_HEADER_AUTO, 0, 0};
	publisher_buffer *name = NULL;
	publisher_status status =
		publisher_normalize_name(canonical_name, &name, error);
	if (status != PUBLISHER_OK)
		return status;
	int canonical = !strcmp(
		canonical_name, (const char *)publisher_buffer_data(name));
	publisher_buffer_free(&name);
	header.automatic = header.recipe.mode == PUBLISHER_HEADER_AUTO;
	int valid_policy = header.automatic
		? !header.recipe.prefix_size && !header.recipe.adjustment
		: px_recipe_valid(&header.recipe);
	if (!out || (!source && !reader) || !canonical || !valid_policy ||
		(compression != PUBLISHER_COMPRESSION_AUTO &&
			compression != PUBLISHER_COMPRESSION_NEVER) ||
		(files_root && !*files_root))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid capture options");
	capture_stream stream = {};
	char before[256];
	stream.source = reader;
	if (reader)
		stream.logical_size = reader->size;
	else
		status = px_open_source(source, &stream.input, before,
			&stream.logical_size, error);
	if (status != PUBLISHER_OK) {
		px_error_context(error, "Resource", canonical_name);
		return status;
	}
	status = prepare_capture_header(&header, stream.logical_size, error);
	stream.compress = compression == PUBLISHER_COMPRESSION_AUTO;
	status = start_capture_stream(&stream, files_root, status, error);
	if (status == PUBLISHER_OK)
		status = read_capture_stream(&stream, &header, canonical_name,
			progress, state, error);
	if (status == PUBLISHER_OK && stream.encoding_started)
		status = compress_part(&stream.encoder, &stream.stored_hash,
			stream.compressed, &stream.stored_size, NULL, 0, 1,
			error);
	if (stream.encoding_started)
		zng_deflateEnd(&stream.encoder);
	if (status == PUBLISHER_OK && !reader)
		status = check_capture_source(&stream, source, before, error);
	capture_digests digests;
	if (status == PUBLISHER_OK)
		status = finish_capture_hashes(&stream, &header, &digests,
			error);
	if (status == PUBLISHER_OK && reader &&
		strcmp(reader->sha256, digests.sha)) {
		reader->reason = "checksum_mismatch";
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Source stream SHA-256 mismatch");
	}
	mbedtls_sha256_free(&stream.raw_hash);
	mbedtls_sha256_free(&stream.stored_hash);
	mbedtls_md5_free(&stream.logical_md5);
	if (stream.input)
		fclose(stream.input);
	if (status == PUBLISHER_OK &&
		((stream.raw && fflush(stream.raw)) ||
			(stream.compressed && fflush(stream.compressed))))
		status = px_fail(error, PUBLISHER_IO,
			"Cannot finish staged content");
	publisher_buffer *descriptor = NULL;
	publisher_version *version = NULL;
	int compressed = stream.compress &&
		stream.stored_size < stream.logical_size;
	if (status == PUBLISHER_OK) {
		publisher_file_info info = {canonical_name, NULL,
			compressed ? PUBLISHER_ZLIB : PUBLISHER_RAW,
			stream.logical_size,
			compressed ? stream.stored_size : stream.logical_size,
			compressed ? digests.stored_sha : digests.sha,
			digests.md5, digests.sha,
			header.recipe.mode != PUBLISHER_HEADER_NONE
				? digests.header_sha : NULL,
			header.size, header.recipe};
		status = publisher_version_encode(&info, &descriptor, error);
		if (status == PUBLISHER_OK)
			status = publisher_version_decode(
				publisher_buffer_data(descriptor),
				publisher_buffer_size(descriptor), NULL,
				&version, error);
	}
	if (status == PUBLISHER_OK && files_root)
		status = publish_capture(files_root, &stream, &header, &digests,
			descriptor, version, progress, state, error);
	if (stream.raw)
		fclose(stream.raw);
	if (stream.compressed)
		fclose(stream.compressed);
	free(header.bytes);
	publisher_buffer_free(&descriptor);
	if (status == PUBLISHER_OK)
		*out = version;
	else {
		publisher_version_free(&version);
		if (source)
			px_error_context(error, "Capture", source);
		px_error_context(error, "Resource", canonical_name);
	}
	return status;
}

publisher_status px_capture(const char *files_root, const char *source,
	const char *canonical_name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error)
{
	return capture(files_root, source, NULL, canonical_name, recipe,
		compression, progress, state, out, error);
}

static publisher_status capture_version(bool wip, const char *files_root,
	const char *source, stream_source *reader, const char *canonical_name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || (!reader && (!source || !*source || strstr(source, "://"))))
		return px_fail(error, PUBLISHER_INVALID,
			"A native source and version output are required");
	char *files = NULL, *input = NULL, *relative = NULL, *staging = NULL;
	px_pack_capture *guard = NULL;
	publisher_status status = px_native_repository(files_root, &files, error);
	if (status == PUBLISHER_OK && !reader)
		status = px_absolute(source, &input, error);
	if (status == PUBLISHER_OK && !reader)
		status = px_relative_path(input, files, &relative, error);
	if (status == PUBLISHER_OK && relative)
		status = px_fail(error, PUBLISHER_INVALID,
			"Source must be outside the file repository");
	if (status == PUBLISHER_OK)
		status = px_pack_capture_open(files, wip, &staging, &guard,
			error);
	if (status == PUBLISHER_OK)
		status = capture(staging, input, reader, canonical_name,
			recipe, compression, progress, state, out, error);
	if (status == PUBLISHER_OK) {
		status = px_repository_record(staging, wip,
			publisher_version_info(*out), error);
		if (status != PUBLISHER_OK)
			px_error_context(error,
				"Immutable resources retained; retry addition",
				files);
	}
	if (status != PUBLISHER_OK)
		publisher_version_free(out);
	px_pack_capture_close(&guard);
	free(staging);
	free(relative);
	free(input);
	free(files);
	return status;
}

publisher_status publisher_capture_version(const char *files_root,
	const char *source, const char *canonical_name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error)
{
	return px_capture_file(false, files_root, source, canonical_name,
		recipe, compression, progress, state, out, error);
}

publisher_status px_capture_file(bool wip, const char *files_root,
	const char *source, const char *canonical_name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error)
{
	return capture_version(wip, files_root, source, NULL, canonical_name,
		recipe, compression, progress, state, out, error);
}

publisher_status publisher_capture_stream(const char *files_root,
	publisher_read_fn read, void *read_state, uint64_t size,
	const char *expected_sha256, const char *canonical_name,
	const publisher_header_recipe *recipe,
	publisher_compression_policy compression,
	publisher_progress_fn progress, void *state, publisher_version **out,
	publisher_error *error)
{
	stream_source reader = {read, read_state, size, expected_sha256,
		NULL, 0};
	publisher_status status;
	if (!read || !px_digest_valid(expected_sha256, 64) || !out) {
		if (out)
			*out = NULL;
		status = px_fail(error, PUBLISHER_INVALID,
			"Stream reader, SHA-256 and version output required");
	} else
		status = capture_version(false, files_root, NULL, &reader,
			canonical_name, recipe, compression, progress, state,
			out, error);
	if (status != PUBLISHER_OK) {
		const char *reason = reader.reason;
		if (!reason)
			reason = status == PUBLISHER_INVALID ? "invalid_request"
				: status == PUBLISHER_CANCELLED ? "cancelled"
				: "capture_failed";
		px_log("error", "capture_stream", reason, status, files_root,
			"publisher", 0, 0, canonical_name);
	}
	return status;
}
