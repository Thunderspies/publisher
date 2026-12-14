#ifndef PUBLISHER_LAUNCHER_ARCHIVE_LAYOUT_H
#define PUBLISHER_LAUNCHER_ARCHIVE_LAYOUT_H

#include "internal.h"
#include "../src/internal.h"

static inline uint16_t pl_hogg_le16(const unsigned char *bytes)
{
	return (uint16_t)(bytes[0] | (bytes[1] << 8));
}

static inline uint32_t pl_hogg_le32(const unsigned char *bytes)
{
	return pl_hogg_le16(bytes) | ((uint32_t)pl_hogg_le16(bytes + 2) << 16);
}

static inline bool pl_hogg_tables(const unsigned char header[24],
	uint64_t *table, uint32_t *slots, uint32_t *eas)
{
	const uint32_t file_bytes = pl_hogg_le32(header + 8);
	const uint32_t ea_bytes = pl_hogg_le32(header + 12);
	*table = 24u + pl_hogg_le16(header + 6) + pl_hogg_le16(header + 20);
	*slots = file_bytes / 32;
	*eas = ea_bytes / 16;
	return pl_hogg_le32(header) == 0xdeadf00d &&
		pl_hogg_le16(header + 4) == 10 && !(file_bytes % 32) &&
		!(ea_bytes % 16);
}

static inline publisher_status pl_hogg_read(FILE *file, void *bytes,
	size_t size, publisher_error *error)
{
	if (fread(bytes, 1, size, file) == size)
		return PUBLISHER_OK;
	if (ferror(file))
		return px_fail(error, PUBLISHER_IO, "Cannot read HOGG layout");
	return px_fail(error, PUBLISHER_INTEGRITY, "Truncated HOGG layout");
}

static inline publisher_status pl_hogg_seek(FILE *file, int64_t offset,
	publisher_error *error)
{
#ifdef _WIN32
	int status = _fseeki64(file, offset, SEEK_SET);
#else
	int status = fseeko(file, offset, SEEK_SET);
#endif
	return status ? px_fail(error, PUBLISHER_IO, "Cannot seek HOGG layout")
		: PUBLISHER_OK;
}

static inline publisher_status pl_hogg_check_tables(FILE *file,
	size_t visible_count, bool removes, bool writes, publisher_error *error)
{
	unsigned char header[24];
	publisher_status status = pl_hogg_read(file, header, sizeof(header),
		error);
	if (status != PUBLISHER_OK)
		return status;

	const uint16_t operation = pl_hogg_le16(header + 6);
	const uint16_t datalist_journal = pl_hogg_le16(header + 20);
	const uint32_t datalist_slot = pl_hogg_le32(header + 16);
	uint64_t table = 0;
	uint32_t slots = 0, eas = 0;
	/* Include the length and terminator in the ADD and DELETE reservations. */
	const uint16_t journal_min = writes ? 72 : removes ? 20 : 8;
	if (!pl_hogg_tables(header, &table, &slots, &eas) ||
		operation < journal_min || datalist_journal < 12 ||
		(datalist_slot != UINT32_MAX && datalist_slot >= slots) ||
		(writes && (slots != eas || datalist_slot == UINT32_MAX)))
		return px_fail(error, PUBLISHER_INTEGRITY,
			"HOGG layout does not support the planned edits");

	uint32_t datalist_ea = UINT32_MAX;
	if (datalist_slot != UINT32_MAX) {
		unsigned char row[32];
		status = pl_hogg_seek(file, table + 32LL * datalist_slot, error);
		if (status == PUBLISHER_OK)
			status = pl_hogg_read(file, row, sizeof(row), error);
		if (status != PUBLISHER_OK)
			return status;
		datalist_ea = pl_hogg_le32(row + 28);
		if (pl_hogg_le32(row + 8) == UINT32_MAX ||
			pl_hogg_le16(row + 24) != 0xfffe || datalist_ea >= eas)
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Invalid HOGG DataList record");
	}
	status = pl_hogg_seek(file, table, error);
	uint32_t slot = 0;
	size_t live = 0;
	while (status == PUBLISHER_OK && slot < slots) {
		unsigned char rows[256][32];
		uint32_t count = slots - slot;
		if (count > 256)
			count = 256;
		status = pl_hogg_read(file, rows, count * sizeof(rows[0]),
			error);
		if (status != PUBLISHER_OK)
			return status;
		for (uint32_t i = 0; i < count; ++i) {
			if (slot + i == datalist_slot ||
				pl_hogg_le32(rows[i] + 8) == UINT32_MAX)
				continue;
			if (pl_hogg_le16(rows[i] + 24) == 0xfffe &&
				pl_hogg_le32(rows[i] + 28) == datalist_ea &&
				datalist_ea != UINT32_MAX)
				return px_fail(error, PUBLISHER_INTEGRITY,
					"A HOGG entry shares the DataList EA");
			++live;
		}
		slot += count;
	}
	if (status == PUBLISHER_OK && live != visible_count)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"HOGG contains hidden archive entries");
	return status;
}

/* Piggle validates the archive and supplies the visible count first. */
static inline publisher_status pl_archive_check_edit_layout(pl_fs *fs,
	const char *path, size_t visible_count, bool removes, bool writes,
	publisher_error *error)
{
	FILE *file = NULL;
	publisher_status status = pl_fs_read(fs, path, &file, error);
	if (status != PUBLISHER_OK)
		return status;
	status = pl_hogg_check_tables(file, visible_count, removes, writes,
		error);
	if (fclose(file) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO, "Cannot close HOGG layout");
	return status;
}

#endif
