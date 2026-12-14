#include "arguments.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static publisher_status arguments_error(publisher_error *error,
	publisher_status status, const char *message)
{
	if (error) {
		memset(error, 0, sizeof(*error));
		error->status = status;
		snprintf(error->message, sizeof(error->message), "%s", message);
	}
	return status;
}

static int arguments_utf8(const char *text, size_t size, size_t *invalid)
{
	for (size_t i = 0; i < size;) {
		unsigned char first = (unsigned char)text[i];
		if (first < 128) {
			i++;
			continue;
		}
		size_t bytes = first >= 0xc2 && first <= 0xdf ? 2 :
			first >= 0xe0 && first <= 0xef ? 3 :
			first >= 0xf0 && first <= 0xf4 ? 4 : 0;
		unsigned int value = first & (bytes == 2 ? 31 :
			bytes == 3 ? 15 : 7);
		int valid = bytes && bytes <= size - i;
		for (size_t j = 1; valid && j < bytes; ++j) {
			unsigned char next = (unsigned char)text[i + j];
			valid = next >= 0x80 && next <= 0xbf;
			value = (value << 6) | (next & 63);
		}
		if (!valid || (bytes == 2 && value < 0x80) ||
			(bytes == 3 && value < 0x800) ||
			(bytes == 4 && value < 0x10000) ||
			(value >= 0xd800 && value <= 0xdfff) ||
			value > 0x10ffff) {
			*invalid = i;
			return 0;
		}
		i += bytes;
	}
	return 1;
}

static int argument_separator(char value)
{
	return value == ' ' || value == '\t';
}

static publisher_status argument_append(char *out, size_t *size, char value,
	size_t count, size_t position, size_t *error_offset,
	publisher_error *error)
{
	if (count > 65535 - *size) {
		*error_offset = position;
		return arguments_error(error, PUBLISHER_INVALID,
			"A launch argument exceeds 65,535 bytes");
	}
	if (out)
		memset(out + *size, value, count);
	*size += count;
	return PUBLISHER_OK;
}

static publisher_status argument_scan(const char *text, size_t *position,
	char *out, size_t *length, size_t *error_offset, publisher_error *error)
{
	size_t size = 0;
	int quoted = 0;
	for (;;) {
		size_t slashes = 0;
		while (text[*position] == '\\') {
			slashes++;
			(*position)++;
		}
		int quote = text[*position] == '"';
		int literal = 1;
		if (quote && !(slashes % 2)) {
			if (quoted && text[*position + 1] == '"')
				(*position)++;
			else {
				quoted = !quoted;
				literal = 0;
			}
		}
		publisher_status status = argument_append(out, &size, '\\',
			quote ? slashes / 2 : slashes, *position, error_offset,
			error);
		if (status != PUBLISHER_OK)
			return status;
		if (quote) {
			if (literal)
				status = argument_append(out, &size, '"', 1,
					*position, error_offset, error);
			(*position)++;
		} else {
			char value = text[*position];
			if (!value || (!quoted && argument_separator(value)))
				break;
			status = argument_append(out, &size, value, 1,
				*position, error_offset, error);
			(*position)++;
		}
		if (status != PUBLISHER_OK)
			return status;
	}
	if (quoted) {
		*error_offset = *position;
		return arguments_error(error, PUBLISHER_INVALID,
			"Close the double quote in the launch arguments");
	}
	if (out)
		out[size] = 0;
	*length = size;
	return PUBLISHER_OK;
}

publisher_status gui_arguments_parse(const char *text, char ***out,
	size_t *count, size_t *error_offset, publisher_error *error)
{
	if (error)
		memset(error, 0, sizeof(*error));
	if (out)
		*out = nullptr;
	if (count)
		*count = 0;
	if (error_offset)
		*error_offset = 0;
	if (!text || !out || !count || !error_offset)
		return arguments_error(error, PUBLISHER_INVALID,
			"Launch argument text and outputs are required");
	if (!arguments_utf8(text, strlen(text), error_offset))
		return arguments_error(error, PUBLISHER_INVALID,
			"Launch arguments must be valid UTF-8");
	/* Validate and measure before allocating any result strings. */
	size_t lengths[4096];
	size_t total = 0;
	size_t position = 0;
	while (text[position]) {
		while (argument_separator(text[position]))
			position++;
		if (!text[position])
			break;
		if (total == 4096) {
			*error_offset = position;
			return arguments_error(error, PUBLISHER_INVALID,
				"At most 4,096 launch arguments are supported");
		}
		publisher_status status = argument_scan(text, &position,
			nullptr, lengths + total, error_offset, error);
		if (status != PUBLISHER_OK)
			return status;
		total++;
	}
	if (!total)
		return PUBLISHER_OK;
	char **items = (char **)calloc(total, sizeof(*items));
	if (!items)
		return arguments_error(error, PUBLISHER_MEMORY,
			"Cannot allocate launch arguments");
	publisher_status status = PUBLISHER_OK;
	position = 0;
	for (size_t i = 0; i < total; ++i) {
		while (argument_separator(text[position]))
			position++;
		items[i] = (char *)malloc(lengths[i] + 1);
		if (!items[i]) {
			status = arguments_error(error, PUBLISHER_MEMORY,
				"Cannot allocate a launch argument");
			break;
		}
		status = argument_scan(text, &position, items[i], lengths + i,
			error_offset, error);
		if (status != PUBLISHER_OK)
			break;
	}
	if (status == PUBLISHER_OK) {
		*out = items;
		*count = total;
	} else {
		gui_arguments_free(&items, &total);
	}
	return status;
}

static size_t argument_encode(const char *value, int quoted, char *out)
{
	size_t position = 0;
	if (quoted) {
		if (out)
			out[position] = '"';
		position++;
	}
	for (size_t i = 0; value[i];) {
		size_t slashes = 0;
		while (value[i] == '\\') {
			slashes++;
			i++;
		}
		size_t copies = slashes;
		if (quoted && (value[i] == '"' || !value[i]))
			copies *= 2;
		if (value[i] == '"')
			copies++;
		if (out)
			memset(out + position, '\\', copies);
		position += copies;
		if (!value[i])
			break;
		if (out)
			out[position] = value[i];
		position++;
		i++;
	}
	if (quoted) {
		if (out)
			out[position] = '"';
		position++;
	}
	return position;
}

publisher_status gui_arguments_format(const char *const *items, size_t count,
	char **out, publisher_error *error)
{
	if (error)
		memset(error, 0, sizeof(*error));
	if (out)
		*out = nullptr;
	if (!out || (count && !items) || count > 4096)
		return arguments_error(error, PUBLISHER_INVALID,
			"Invalid launch argument array or output");
	size_t size = count ? count - 1 : 0;
	for (size_t i = 0; i < count; ++i) {
		if (!items[i])
			return arguments_error(error, PUBLISHER_INVALID,
				"A launch argument must not be NULL");
		size_t length = strlen(items[i]);
		size_t invalid = 0;
		if (length > 65535 ||
			!arguments_utf8(items[i], length, &invalid))
			return arguments_error(error, PUBLISHER_INVALID,
				"Invalid launch argument length or UTF-8");
		int quoted = !length || strpbrk(items[i], " \t\"");
		size_t encoded = argument_encode(items[i], quoted, nullptr);
		if (encoded >= SIZE_MAX - size)
			return arguments_error(error, PUBLISHER_MEMORY,
				"Launch argument text is too large");
		size += encoded;
	}
	char *text = (char *)malloc(size + 1);
	if (!text)
		return arguments_error(error, PUBLISHER_MEMORY,
			"Cannot allocate launch argument text");
	size_t position = 0;
	for (size_t i = 0; i < count; ++i) {
		if (i)
			text[position++] = ' ';
		int quoted = !*items[i] || strpbrk(items[i], " \t\"");
		position += argument_encode(items[i], quoted, text + position);
	}
	text[position] = 0;
	*out = text;
	return PUBLISHER_OK;
}

void gui_arguments_free(char ***items, size_t *count)
{
	if (!items || !count)
		return;
	for (size_t i = 0; *items && i < *count; ++i)
		free((*items)[i]);
	free(*items);
	*items = nullptr;
	*count = 0;
}

int gui_arguments_exact(const char *const *items, size_t count)
{
	for (size_t i = 0; items && i < count; ++i)
		for (const unsigned char *value =
			(const unsigned char *)items[i];
			value && *value; ++value)
			if (*value < 32 || *value == 127)
				return 1;
	return 0;
}
