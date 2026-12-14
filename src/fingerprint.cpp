#include "internal.h"
#include "low_level.hpp"
#include "util.h"

#include <stdlib.h>
#include <string.h>

int px_digest_decode(const char *text, unsigned char out[32])
{
	if (!out || !px_digest_valid(text, 64))
		return 0;
	for (size_t i = 0; i < 32; ++i) {
		unsigned a = (unsigned char)text[i * 2];
		unsigned b = (unsigned char)text[i * 2 + 1];
		a = a <= '9' ? a - '0' : a - 'a' + 10;
		b = b <= '9' ? b - '0' : b - 'a' + 10;
		out[i] = (unsigned char)((a << 4) | b);
	}
	return 1;
}

/* Validate caller storage, then serialize the two independent digests. */
publisher_status publisher_fingerprint_encode_into(
	const publisher_fingerprint_info *info, char *buffer, size_t capacity,
	size_t *required, publisher_error *error)
{
	px_clear(error);
	if (required)
		*required = 0;
	if (!info || !required || (!buffer && capacity))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid fingerprint output buffer");
	*required = PUBLISHER_FINGERPRINT_TEXT_CAPACITY;
	if (capacity < *required)
		return px_fail(error, PUBLISHER_CAPACITY,
			"Fingerprint output buffer is too small");
	px_hex_encode(info->name_sha256, 32, buffer);
	px_hex_encode(info->metadata_sha256, 32, buffer + 64);
	return PUBLISHER_OK;
}

publisher_status publisher_fingerprint_encode(
	const publisher_fingerprint_info *info, publisher_buffer **out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing fingerprint output");
	char encoded[PUBLISHER_FINGERPRINT_TEXT_CAPACITY];
	size_t required = 0;
	publisher_status status = publisher_fingerprint_encode_into(info,
		encoded, sizeof(encoded), &required, error);
	if (status != PUBLISHER_OK)
		return status;
	char *copy = (char *)malloc(required);
	if (!copy)
		return px_fail(error, PUBLISHER_MEMORY,
			"Fingerprint allocation failed");
	memcpy(copy, encoded, required);
	return px_buffer_take(copy, required - 1, out, error);
}

/* Reject alternate spellings before interpreting either digest. */
publisher_status publisher_fingerprint_decode(const char *text,
	publisher_fingerprint_info *out, publisher_error *error)
{
	px_clear(error);
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing fingerprint output");
	memset(out, 0, sizeof(*out));
	if (!text)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing fingerprint");
	size_t length = 0;
	while (length <= PUBLISHER_FINGERPRINT_TEXT_MAX && text[length])
		++length;
	if (length != PUBLISHER_FINGERPRINT_TEXT_MAX)
		return px_fail(error, PUBLISHER_INVALID,
			"Fingerprint must contain 128 lowercase hex digits");
	for (size_t i = 0; i < length; ++i)
		if (!((text[i] >= '0' && text[i] <= '9') ||
			(text[i] >= 'a' && text[i] <= 'f')))
			return px_fail(error, PUBLISHER_INVALID,
				"Invalid fingerprint alphabet");
	char digest[65];
	memcpy(digest, text, 64);
	digest[64] = 0;
	px_digest_decode(digest, out->name_sha256);
	px_digest_decode(text + 64, out->metadata_sha256);
	return PUBLISHER_OK;
}

/* Check the name independently of metadata availability or interpretation. */
publisher_status publisher_fingerprint_validate_name(const char *name,
	const publisher_fingerprint_info *info, publisher_error *error)
{
	px_clear(error);
	if (!info || !px_canonical_name(name))
		return px_fail(error, PUBLISHER_INVALID,
			"A fingerprint and canonical name are required");
	char actual[65];
	unsigned char digest[32];
	publisher_status status = px_hash(name, strlen(name), actual, error);
	if (status != PUBLISHER_OK)
		return status;
	px_digest_decode(actual, digest);
	return memcmp(digest, info->name_sha256, 32) ?
		px_fail(error, PUBLISHER_INTEGRITY,
			"Fingerprint belongs to another canonical name") :
		PUBLISHER_OK;
}
