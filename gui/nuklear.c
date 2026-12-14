#define NK_IMPLEMENTATION
#include <nuklear.h>

static size_t font_table_value(const unsigned char *value)
{
	return (size_t)value[0] << 24 | (size_t)value[1] << 16 |
		(size_t)value[2] << 8 | value[3];
}

int publisher_gui_font_is_usable(const void *data, size_t size)
{
	const unsigned char *bytes = data;
	if (size < 12 || font_table_value(bytes) != 0x00010000)
		return 0;
	size_t tables = (size_t)bytes[4] << 8 | bytes[5];
	if (tables > (size - 12) / 16)
		return 0;
	for (size_t i = 0; i < tables; ++i) {
		const unsigned char *entry = bytes + 12 + i * 16;
		size_t offset = font_table_value(entry + 8);
		size_t length = font_table_value(entry + 12);
		if (offset > size || length > size - offset)
			return 0;
	}
	stbtt_fontinfo font;
	if (!stbtt_InitFont(&font, bytes, 0))
		return 0;
	for (int rune = ' '; rune <= '~'; ++rune)
		if (!stbtt_FindGlyphIndex(&font, rune))
			return 0;
	return 1;
}

/* Query the selected TrueType character map before displaying a codepoint.
	* data borrows a valid font blob through the call. */
int publisher_gui_font_has_glyph(const void *data, unsigned int codepoint)
{
	stbtt_fontinfo font;
	if (!stbtt_InitFont(&font, (const unsigned char *)data, 0))
		return 0;
	return stbtt_FindGlyphIndex(&font, (int)codepoint) != 0;
}
