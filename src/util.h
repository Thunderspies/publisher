#ifndef PUBLISHER_UTIL_H
#define PUBLISHER_UTIL_H

#include "internal.h"
#include <stdlib.h>
#include <string.h>

static inline void px_hex_encode(const unsigned char *bytes, size_t count,
	char *out)
{
	static const char hex[] = "0123456789abcdef";
	for (size_t i = 0; i < count; ++i) {
		out[i * 2] = hex[bytes[i] >> 4];
		out[i * 2 + 1] = hex[bytes[i] & 15];
	}
	out[count * 2] = 0;
}

static inline int px_device_name(const char *name, size_t count)
{
	size_t stem = 0;
	while (stem < count && name[stem] != '.')
		++stem;
	while (stem && name[stem - 1] == ' ')
		--stem;
	if (stem == 3 && (!memcmp(name, "con", 3) ||
		!memcmp(name, "prn", 3) || !memcmp(name, "aux", 3) ||
		!memcmp(name, "nul", 3)))
		return 1;
	return stem == 4 && name[3] >= '1' && name[3] <= '9' &&
		(!memcmp(name, "com", 3) || !memcmp(name, "lpt", 3));
}

static inline int px_name_component(const char *name, size_t length)
{
	return length && length <= 255 && name[length - 1] != '.' &&
		name[length - 1] != ' ' && !px_device_name(name, length);
}

static inline int px_canonical_name(const char *name)
{
	if (!name || !*name)
		return 0;
	size_t length = 0;
	while (length <= 1024 && name[length])
		++length;
	if (length > 1024 || px_utf8_prefix(name, length) != length)
		return 0;
	size_t start = 0;
	for (size_t i = 0; i <= length; ++i) {
		unsigned char value = (unsigned char)name[i];
		if (!value || value == '/') {
			if (!px_name_component(name + start, i - start))
				return 0;
			start = i + 1;
		} else if (value < 32 || value == 127 ||
			(value >= 'A' && value <= 'Z') ||
			strchr("\\<>:\"|?*", value)) {
			return 0;
		}
	}
	return 1;
}

static inline int px_string_compare(const void *left, const void *right)
{
	return strcmp(*(const char *const *)left, *(const char *const *)right);
}

static inline int px_release_entry_compare(const void *left, const void *right)
{
	const publisher_release_entry *a =
		(const publisher_release_entry *)left;
	const publisher_release_entry *b =
		(const publisher_release_entry *)right;
	return strncmp(a->version, b->version, 64);
}

/* Imported references use the fingerprint's name digest as their key. */
static inline int px_reference_digest(const char *name, const char *version)
{
	return name && version && strlen(name) == 64 &&
		!strncmp(name, version, 64);
}

static inline int px_reference_name(const char *name, const char *version)
{
	if (!name || !version)
		return 0;
	if (px_reference_digest(name, version))
		return 1;
	publisher_fingerprint_info fingerprint = {};
	return publisher_fingerprint_decode(version, &fingerprint, NULL) ==
		PUBLISHER_OK && publisher_fingerprint_validate_name(name,
			&fingerprint, NULL) == PUBLISHER_OK;
}

static inline publisher_status px_normalize_owned(const char *name, char **out,
	publisher_error *error,
	const char *allocation_message = "Allocation failed")
{
	*out = NULL;
	publisher_buffer *buffer = NULL;
	publisher_status status =
		publisher_normalize_name(name, &buffer, error);
	if (status == PUBLISHER_OK) {
		*out = px_strdup((const char *)publisher_buffer_data(buffer));
		if (!*out)
			status = px_fail(error, PUBLISHER_MEMORY,
				allocation_message);
	}
	publisher_buffer_free(&buffer);
	return status;
}

#endif
