#include "log.h"
#include <publisher/publisher.h>
#include <yyjson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void append_record(const char *record, size_t size)
{
#ifdef _WIN32
	const wchar_t *path = _wgetenv(L"PUBLISHER_LOG");
	FILE *file = path && *path ? _wfopen(path, L"ab") : NULL;
#else
	const char *path = getenv("PUBLISHER_LOG");
	FILE *file = path && *path ? fopen(path, "ab") : NULL;
#endif
	if (!file)
		return;
	/* Bound growth without truncating a user-selected file. */
	if (!fseek(file, 0, SEEK_END)) {
		long end = ftell(file);
		if (end >= 0 && (size_t)end + size <= 8 * 1024 * 1024)
			fwrite(record, 1, size, file);
	}
	fclose(file);
}

static void write_event(const publisher_diagnostic *event, void *state)
{
	bool error = !strcmp(event->level, "error");
	const char *path = getenv("PUBLISHER_LOG");
	bool file = path && *path;
	if (!error && !file)
		return;
	yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
	if (!doc)
		return;
	yyjson_mut_val *obj = yyjson_mut_obj(doc);
	if (obj) {
		yyjson_mut_doc_set_root(doc, obj);
		yyjson_mut_obj_add_int(doc, obj, "timestamp", time(NULL));
		yyjson_mut_obj_add_str(doc, obj, "level", event->level);
		yyjson_mut_obj_add_str(doc, obj, "operation", event->operation);
		yyjson_mut_obj_add_str(doc, obj, "reason", event->reason);
		yyjson_mut_obj_add_str(doc, obj, "domain", event->domain);
		yyjson_mut_obj_add_str(doc, obj, "status",
			publisher_status_name(event->status));
		yyjson_mut_obj_add_int(doc, obj, "native_code",
			event->native_code);
		yyjson_mut_obj_add_int(doc, obj, "http_status",
			event->http_status);
		yyjson_mut_obj_add_str(doc, obj, "location", event->location);
		yyjson_mut_obj_add_str(doc, obj, "resource", event->resource);
		yyjson_mut_obj_add_str(doc, obj, "version", event->version);
		yyjson_mut_obj_add_uint(doc, obj, "repositories",
			event->repositories);
		if (event->required_bytes) {
			yyjson_mut_obj_add_uint(doc, obj, "required_bytes",
				event->required_bytes);
			yyjson_mut_obj_add_uint(doc, obj, "available_bytes",
				event->available_bytes);
		}
		size_t size = 0;
		char *line = yyjson_mut_write(doc, YYJSON_WRITE_NEWLINE_AT_END,
			&size);
		if (line && error) {
			auto *output = (cli_log_output *)state;
			if (output && output->before_error)
				output->before_error(output->state);
			fwrite(line, 1, size, stderr);
			fflush(stderr);
		}
		if (line && file)
			append_record(line, size);
		free(line);
	}
	yyjson_mut_doc_free(doc);
}

void cli_enable_logging(cli_log_output *output)
{
	publisher_set_thread_logger({write_event, output});
}
