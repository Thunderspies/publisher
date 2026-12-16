#ifndef PUBLISHER_LOW_LEVEL_HPP
#define PUBLISHER_LOW_LEVEL_HPP

#include <publisher/publisher.h>
#include <stdio.h>
#include <yyjson.h>

struct publisher_version {
	publisher_file_info info;
	char identity[PUBLISHER_FINGERPRINT_TEXT_CAPACITY];
	char sha256[65];
	char logical_md5[33];
	char logical_sha256[65];
	/* The name and optional cached-header digest follow this struct. */
};

struct publisher_release {
	publisher_release_info info;
	char *name_digests;
	yyjson_doc *document;
	char *binary_strings;
};

/* Encode the ordered selections of a decoded canonical JSON release. */
publisher_status px_snapshot_encode(const publisher_release *release,
	publisher_buffer **out, publisher_error *error);
bool px_snapshot_binary(const void *data, size_t size);

/* Canonical bytes of an exact decoded v1 descriptor. */
publisher_status px_version_serialize(const publisher_version *version,
	publisher_buffer **out, publisher_error *error);
/* Validate a nested descriptor and its fingerprint as canonical JSON with
 * a trailing LF. The result owns its strings independently of the document. */
publisher_status px_version_decode_node(yyjson_val *metadata,
	const char *expected_version, publisher_version **out,
	publisher_error *error);

publisher_status px_buffer_take(char *data, size_t size, publisher_buffer **out,
	publisher_error *error);
/* Consume bytes and optionally compress their body. The header's final byte
 * is the compression flag. Unpack returns a body only when compressed.
 */
publisher_status px_binary_pack(unsigned char *bytes, size_t size,
	size_t header, publisher_buffer **out, publisher_error *error,
	bool dense = false);
struct px_http_timing {
	uint64_t startup_us;
	uint64_t body_us;
};
publisher_status px_fetch_prefix(const char *root, const char *relative,
	size_t size, size_t limit, publisher_buffer **out, uint64_t *total,
	publisher_progress_fn progress, void *state, publisher_error *error,
	px_http_timing *timing);
publisher_status px_binary_unpack(const unsigned char *data, size_t size,
	size_t header, size_t limit, publisher_buffer **out,
	publisher_error *error);
publisher_status px_open_source(const char *path, FILE **out,
	char observation[256], uint64_t *size, publisher_error *error);
publisher_status px_observe_file(FILE *file, char observation[256],
	uint64_t *size, publisher_error *error);
publisher_status px_write_stream(
	const char *path, FILE *source, int replace,
	publisher_progress_fn progress, void *state, publisher_error *error);
publisher_status px_fetch_stream(const char *root, const char *relative,
	FILE *output, uint64_t limit, uint64_t total,
	publisher_progress_fn progress,
	void *state, publisher_error *error);
/* Append exactly size bytes from one verified transport range. The caller
	* owns output and discards it on failure. The pack size is known up front. */
publisher_status px_fetch_range(const char *root, const char *relative,
	FILE *output, uint64_t offset, uint64_t size, uint64_t full_size,
	publisher_progress_fn progress, void *state, publisher_error *error);
/* Fetch an exact transport range into size writable bytes. Discard all
 * bytes in output on error, as the transfer may have written a prefix.
 */
publisher_status px_fetch_range_into(const char *root, const char *relative,
	unsigned char *output, uint64_t offset, size_t size, uint64_t full_size,
	publisher_progress_fn progress, void *state, publisher_error *error);
/* A single HTTP range, consumed in bounded parts by serialized callers.
 * Each read appends exactly size bytes on success. Discard its output
 * on error and close the range. Closing an incomplete range aborts it.
 */
struct px_http_range_reader;
publisher_status px_http_range_open(const char *root, const char *relative,
	uint64_t offset, uint64_t size, uint64_t full_size,
	px_http_range_reader **out, publisher_error *error);
publisher_status px_http_range_read(px_http_range_reader *reader,
	FILE *output, uint64_t size, publisher_progress_fn progress,
	void *state, publisher_error *error);
void px_http_range_close(px_http_range_reader **reader);
/* Private consumer helpers retain verified, rewound streams for installers.
	* Outputs belong to the caller and are cleared/closed on failure. */
publisher_status px_hash_stream(FILE *file, uint64_t expected,
	const char *digest, publisher_progress_fn progress, void *state,
	publisher_error *error);
publisher_status px_verify_payload(FILE *file,
	const publisher_file_info *info, publisher_progress_fn progress,
	void *state, publisher_error *error);
/* Read forward from the start of a stored payload, with success and zero
	* bytes indicating EOF. Verify stored and logical digests in one pass.
	* The caller owns the reader and closes it after return. Optional prefix
	* storage holds info->header_size bytes of the logical beginning. Its
	* contents are accepted only on successful verification. */
typedef publisher_status (*px_payload_read_fn)(void *reader,
	unsigned char *bytes, size_t capacity, size_t *length,
	publisher_error *error);
publisher_status px_verify_payload_reader(px_payload_read_fn read,
	void *reader, const publisher_file_info *info,
	publisher_progress_fn progress, void *state, publisher_error *error,
	unsigned char *prefix = NULL);
/* Verify a trusted zlib payload's stored bytes. If requested, try to
 * extract only the decoded prefix. The caller verifies the header hash. */
publisher_status px_verify_stored_zlib_reader(px_payload_read_fn read,
	void *reader, const publisher_file_info *info,
	publisher_progress_fn progress, void *state, publisher_error *error,
	unsigned char *prefix, bool *prefix_ready);
/* Decode verified stored bytes into staging. Discard output on failure. */
publisher_status px_decode_payload(FILE *file,
	const publisher_file_info *info, FILE *output,
	publisher_progress_fn progress, void *state, publisher_error *error);
/* Verify the entire stored and logical payload while decoding to output.
	* Discard output on error. */
publisher_status px_decode_payload_reader(px_payload_read_fn read, void *reader,
	const publisher_file_info *info, FILE *output,
	publisher_progress_fn progress, void *state, publisher_error *error);
/* A private provider can supply the stored bytes for one exact digest.
	* Set handled=false on success to let the caller try the loose layout.
	* The caller validates the size and hash of all supplied bytes. */
struct px_object_fetch {
	publisher_status (*read)(void *state, size_t repository,
		const char *digest, uint64_t size, FILE *output, bool *handled,
		publisher_error *error);
	void *state;
};
/* Acquire exact stored bytes, checked against the descriptor's stored SHA. */
publisher_status px_acquire_payload(const char *const *repositories,
	size_t count, const publisher_file_info *info, FILE **payload,
	publisher_progress_fn progress, void *state, publisher_error *error,
	const px_object_fetch *fetch = NULL);
/* Borrow an accepted stored payload; verify its logical bytes while deriving
	* the target header, or fetch only an opaque header. Never close payload;
	* rewind it on success. Owned header is NULL/closed on failure. */
publisher_status px_acquire_header(const char *const *repositories,
	size_t count, const publisher_file_info *info, FILE *payload,
	FILE **header, publisher_progress_fn progress, void *state,
	publisher_error *error, const px_object_fetch *fetch = NULL);
publisher_status px_acquire_objects(const char *const *repositories,
	size_t count, const publisher_file_info *info, FILE **payload,
	FILE **header, publisher_progress_fn progress, void *state,
	publisher_error *error, const px_object_fetch *fetch = NULL);
publisher_status px_read_document(const char *location, size_t limit,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	publisher_error *error);
/* The optional effective location is owned and supplied only on success. */
publisher_status px_read_document(const char *location, size_t limit,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	char **effective_location, publisher_error *error,
	bool metadata = true);
publisher_status px_decode_channel(const void *data, size_t size,
	publisher_buffer **out, publisher_error *error, char digest[65] = NULL);
/* Validate a full channel document and copy its optional display fields. */
publisher_status px_decode_channel_display(const void *data, size_t size,
	publisher_channel_display **out, publisher_error *error);
int px_digest_valid(const char *digest, size_t size);
publisher_status px_check_release(
	const publisher_release_info *info, publisher_error *error);

#endif
