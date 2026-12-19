#include "catalog.h"
#include "../src/internal.h"
#include <curl/curl.h>
#include <stdlib.h>
#include <string.h>

static constexpr size_t PL_DISPLAY_NAME_LIMIT = 4096;
static constexpr size_t PL_DISPLAY_ICON_LIMIT = 2u * 1024u * 1024u;
static constexpr uint32_t PL_DISPLAY_ICON_EDGE = 1024;

void pl_catalog_free(pl_catalog *catalog)
{
	if (!catalog)
		return;
	for (size_t i = 0;
	     catalog->channels && i < catalog->index.channel_count; ++i)
		publisher_channel_display_free(&catalog->channels[i].display);
	free(catalog->channels);
	pl_index_free(&catalog->index);
	*catalog = {};
}

static publisher_status read_channel_card(const char *location,
	publisher_progress_fn progress, void *state, pl_channel_card *card)
{
	publisher_buffer *bytes = NULL;
	publisher_status status = px_read_document(location, PX_METADATA_LIMIT,
		progress, state, &bytes, &card->error);
	if (status == PUBLISHER_OK)
		status = px_decode_channel_display(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), &card->display,
			&card->error);
	if (status != PUBLISHER_OK)
		px_error_context(&card->error, "Read channel", location);
	publisher_buffer_free(&bytes);
	return status;
}

publisher_status pl_catalog_read(const char *const *locations, size_t count,
	publisher_progress_fn progress, void *state, pl_catalog *out,
	publisher_error *error, bool *unavailable,
	pl_work_progress_fn work_progress)
{
	if (unavailable)
		*unavailable = false;
	px_clear(error);
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Catalog output required");
	*out = {};
	if (!count)
		return PUBLISHER_OK;
	publisher_status status = pl_read_indexes(locations, count, progress,
		state, &out->index, error, unavailable);
	if (status != PUBLISHER_OK)
		return status;
	return pl_catalog_read_cards(out, progress, state, error, work_progress);
}

publisher_status pl_catalog_read_cards(pl_catalog *out,
	publisher_progress_fn progress, void *state, publisher_error *error,
	pl_work_progress_fn work_progress)
{
	if (!out->index.channel_count)
		return PUBLISHER_OK;
	out->channels = (pl_channel_card *)calloc(out->index.channel_count,
		sizeof(*out->channels));
	if (!out->channels) {
		pl_catalog_free(out);
		return px_fail(error, PUBLISHER_MEMORY,
			"Channel catalog allocation failed");
	}
	if (work_progress)
		work_progress(0, out->index.channel_count, state);
	for (size_t i = 0; i < out->index.channel_count; ++i) {
		pl_channel_card *card = &out->channels[i];
		auto status = read_channel_card(
			out->index.channels[i].location,
			progress, state, card);
		if (status == PUBLISHER_CANCELLED ||
		    status == PUBLISHER_MEMORY) {
			if (error)
				*error = card->error;
			pl_catalog_free(out);
			return status;
		}
		if (work_progress)
			work_progress(i + 1, out->index.channel_count, state);
	}
	return PUBLISHER_OK;
}

static publisher_status read_display(const char *location, size_t limit,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || !location || !*location)
		return px_fail(error, PUBLISHER_INVALID,
			"An HTTP display URL and output are required");
	CURLU *url = curl_url();
	if (!url)
		return px_fail(error, PUBLISHER_MEMORY,
			"URL allocation failed");
	char *request = NULL;
	CURLUcode code = curl_url_set(url, CURLUPART_URL, location, 0);
	if (code == CURLUE_OK)
		code = curl_url_get(url, CURLUPART_URL, &request,
			CURLU_GET_EMPTY);
	publisher_status status;
	if (code == CURLUE_OUT_OF_MEMORY)
		status = px_fail(error, PUBLISHER_MEMORY,
			"URL allocation failed");
	else if (code != CURLUE_OK ||
		 (strncmp(request, "http://", 7) &&
		  strncmp(request, "https://", 8)))
		status = px_fail(error, PUBLISHER_INVALID,
			"Display URL must use HTTP or HTTPS");
	else
		status = px_read_document(request, limit, progress, state, out,
			NULL, error, false);
	curl_free(request);
	curl_url_cleanup(url);
	return status;
}

static int name_space(unsigned char byte)
{
	return byte == ' ' || byte == '\t' || byte == '\r' || byte == '\n';
}

static int normalize_display_name(publisher_buffer *name)
{
	size_t start = 0, end = name->size;
	while (start < end && name_space(name->data[start]))
		++start;
	while (start < end && name_space(name->data[end - 1]))
		--end;
	const char *text = (const char *)name->data + start;
	size_t size = end - start;
	if (px_utf8_prefix(text, size) != size)
		return 0;
	for (size_t i = start; i < end; ++i)
		if (name->data[i] < ' ' || name->data[i] == 0x7f)
			return 0;
	memmove(name->data, text, size);
	name->data[size] = 0;
	name->size = size;
	return 1;
}

publisher_status pl_read_display_name(const char *url,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	publisher_error *error)
{
	publisher_status status = read_display(url, PL_DISPLAY_NAME_LIMIT,
		progress, state, out, error);
	if (status != PUBLISHER_OK || normalize_display_name(*out))
		return status;
	publisher_buffer_free(out);
	return px_fail(error, PUBLISHER_INTEGRITY,
		"Channel display name must be a line of UTF-8 text");
}

static uint32_t png_uint(const unsigned char *bytes)
{
	return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
		(uint32_t)bytes[2] << 8 | bytes[3];
}

static int bounded_png(const publisher_buffer *icon)
{
	const unsigned char header[] = {
		0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n',
		0, 0, 0, 13, 'I', 'H', 'D', 'R',
	};
	if (icon->size < 33 || memcmp(icon->data, header, sizeof(header)))
		return 0;
	uint32_t width = png_uint(icon->data + sizeof(header));
	uint32_t height = png_uint(icon->data + sizeof(header) + 4);
	return width && height && width <= PL_DISPLAY_ICON_EDGE &&
		height <= PL_DISPLAY_ICON_EDGE;
}

publisher_status pl_read_display_icon(const char *url,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	publisher_error *error)
{
	publisher_status status = read_display(url, PL_DISPLAY_ICON_LIMIT,
		progress, state, out, error);
	if (status != PUBLISHER_OK || bounded_png(*out))
		return status;
	publisher_buffer_free(out);
	return px_fail(error, PUBLISHER_INTEGRITY,
		"Channel icon must be a PNG up to 1024 by 1024 pixels");
}
