#include "loose_resume.h"
#include "../src/util.h"
#include <errno.h>
#include <string.h>

#ifdef _WIN32
#define loose_seek _fseeki64
#else
#define loose_seek fseeko
#endif

static const char receipt_suffix[] = ".offset";
static const uint64_t checkpoint_bytes = UINT64_C(64) * 1024 * 1024;

bool pl_loose_checkpoint_file(const char *stage, const char *path)
{
	size_t length = strlen(stage);
	return strncmp(stage, path, length) == 0 &&
		!strcmp(path + length, receipt_suffix);
}

static bool receipt_path(const char *stage, char path[96], bool next)
{
	int size = snprintf(path, 96, "%s%s%s", stage, receipt_suffix,
		next ? ".next" : "");
	return size > 0 && size < 96;
}

publisher_status pl_loose_checkpoint_read(pl_fs *fs, const char *stage,
	uint64_t size, uint64_t *offset, publisher_error *error)
{
	*offset = 0;
	char path[96];
	if (!receipt_path(stage, path, false))
		return px_fail(error, PUBLISHER_CAPACITY,
			"Loose checkpoint path is too long");
	FILE *receipt = NULL;
	publisher_status status = pl_fs_read(fs, path, &receipt, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	if (status != PUBLISHER_OK)
		return status;
	unsigned char bytes[8];
	bool valid = fread(bytes, 1, sizeof(bytes), receipt) == sizeof(bytes) &&
		fgetc(receipt) == EOF;
	bool failed = ferror(receipt) != 0;
	if (fclose(receipt) || failed)
		return px_fail(error, PUBLISHER_IO,
			"Cannot read loose checkpoint");
	if (valid) {
		uint64_t length = 0;
		for (size_t i = 0; i < sizeof(bytes); ++i)
			length |= (uint64_t)bytes[i] << (8 * i);
		if (length <= size)
			*offset = length;
	}
	return PUBLISHER_OK;
}

struct loose_resume {
	pl_fs *fs;
	const char *stage;
	FILE *output;
	pl_fetch_reader input;
	uint64_t durable;
	uint64_t written;
	bool append_ready;
};

static publisher_status record_offset(loose_resume *resume, uint64_t offset,
	publisher_error *error)
{
	char path[96], next[96];
	if (!receipt_path(resume->stage, path, false) ||
	    !receipt_path(resume->stage, next, true))
		return px_fail(error, PUBLISHER_CAPACITY,
			"Loose checkpoint path is too long");
	publisher_status status = offset ? pl_file_flush(resume->output, error)
		: PUBLISHER_OK;
	FILE *receipt = NULL;
	if (status == PUBLISHER_OK)
		status = pl_fs_write(resume->fs, next, 0, &receipt, error);
	if (status == PUBLISHER_OK) {
		unsigned char bytes[8];
		for (size_t i = 0; i < sizeof(bytes); ++i)
			bytes[i] = (unsigned char)(offset >> (8 * i));
		if (fwrite(bytes, 1, sizeof(bytes), receipt) != sizeof(bytes)) {
			px_log_file(PUBLISHER_IO, "Write checkpoint", next,
				errno);
			status = px_fail(error, PUBLISHER_IO,
				"Cannot write loose checkpoint");
		}
	}
	if (status == PUBLISHER_OK)
		status = pl_file_flush(receipt, error);
	if (receipt && fclose(receipt) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close loose checkpoint");
	if (status == PUBLISHER_OK)
		status = pl_fs_replace(resume->fs, next, resume->fs, path,
			error);
	if (status == PUBLISHER_OK)
		resume->durable = offset;
	return status;
}

static publisher_status read_resumable_loose(void *opaque,
	unsigned char *bytes, size_t capacity, size_t *length,
	publisher_error *error)
{
	auto *resume = static_cast<loose_resume *>(opaque);
	if (resume->written < resume->durable) {
		uint64_t left = resume->durable - resume->written;
		if (capacity > left)
			capacity = (size_t)left;
		*length = fread(bytes, 1, capacity, resume->output);
		if (*length != capacity)
			return px_fail(error, PUBLISHER_INTEGRITY,
				"Cannot replay durable loose prefix");
		resume->written += *length;
		return PUBLISHER_OK;
	}
	if (!resume->append_ready &&
	    loose_seek(resume->output, (int64_t)resume->written, SEEK_SET))
		return px_fail(error, PUBLISHER_IO,
			"Cannot seek to durable loose prefix");
	resume->append_ready = true;
	publisher_status status = pl_fetch_reader_read(&resume->input,
		bytes, capacity, length, error);
	if (status != PUBLISHER_OK || !*length)
		return status;
	if (fwrite(bytes, 1, *length, resume->output) != *length) {
		px_log_file(PUBLISHER_IO, "Append payload", resume->stage,
			errno);
		return px_fail(error, PUBLISHER_IO,
			"Cannot append staged loose payload");
	}
	resume->written += *length;
	if (resume->written - resume->durable >= checkpoint_bytes)
		return record_offset(resume, resume->written, error);
	return PUBLISHER_OK;
}

publisher_status pl_loose_resume(pl_fs *fs, const char *stage,
	const char *identity, uint64_t offset,
	const publisher_file_info *info, const pl_fetch_route *route,
	pl_fetch_window *window, bool *absent, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	*absent = false;
	if (info->encoding != PUBLISHER_RAW || offset > info->size ||
	    info->size > INT64_MAX || (offset < info->size && !route))
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid resumable loose payload");
	loose_resume resume = {};
	resume.fs = fs;
	resume.stage = stage;
	resume.durable = offset;
	uint64_t size = 0;
	publisher_status status = pl_fs_update(fs, stage, identity,
		&resume.output, &size, error);
	if (status == PUBLISHER_OK && (size < offset || size > info->size))
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Reserved loose output has an unexpected size");
	if (status == PUBLISHER_OK && offset < info->size)
		status = pl_fetch_reader_open_memory(route, offset, progress,
			state, window, &resume.input, error);
	if (status == PUBLISHER_OK)
		status = px_verify_payload_reader(read_resumable_loose, &resume,
			info, progress, state, error);
	if (route && !route->pack && status == PUBLISHER_NOT_FOUND &&
	    resume.input.route.root && resume.input.offset == offset)
		*absent = true;
	if (status == PUBLISHER_OK && resume.durable < resume.written)
		status = record_offset(&resume, resume.written, error);
	else if (status == PUBLISHER_INTEGRITY && resume.output)
		record_offset(&resume, 0, NULL);
	else if (status == PUBLISHER_CANCELLED &&
		 resume.written > resume.durable)
		record_offset(&resume, resume.written, NULL);
	publisher_status closed = pl_fetch_reader_close(&resume.input,
		status == PUBLISHER_OK ? error : NULL);
	if (status == PUBLISHER_OK)
		status = closed;
	if (resume.output && fclose(resume.output) && status == PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_IO,
			"Cannot close resumed loose payload");
	return status;
}
