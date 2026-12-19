#include "log.h"
#include "../src/internal.h"
#include <publisher/publisher.h>
#include <yyjson.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif

static char *launcher_log_path;

static FILE *open_log(const char *path)
{
#ifdef _WIN32
	if (!path || !*path)
		return NULL;
	int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		path, -1, NULL, 0);
	wchar_t *wide = count ? (wchar_t *)malloc(
		(size_t)count * sizeof(*wide)) : NULL;
	FILE *file = NULL;
	if (wide && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		path, -1, wide, count))
		file = _wfopen(wide, L"ab");
	free(wide);
	return file;
#else
	return path && *path ? fopen(path, "ab") : NULL;
#endif
}

static void append_record(const char *record, size_t size)
{
	FILE *file = launcher_log_path ? open_log(launcher_log_path) : NULL;
	if (!launcher_log_path) {
#ifdef _WIN32
		const wchar_t *path = _wgetenv(L"PUBLISHER_LOG");
		file = path && *path ? _wfopen(path, L"ab") : NULL;
#else
		file = open_log(getenv("PUBLISHER_LOG"));
#endif
	}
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
	bool file = launcher_log_path || (path && *path);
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

#ifdef _WIN32
static char *utf8_environment(const wchar_t *name)
{
	const wchar_t *value = _wgetenv(name);
	if (!value || !*value)
		return NULL;
	int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
		value, -1, NULL, 0, NULL, NULL);
	char *utf8 = count ? (char *)malloc((size_t)count) : NULL;
	if (!utf8 || !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
		value, -1, utf8, count, NULL, NULL)) {
		free(utf8);
		return NULL;
	}
	return utf8;
}
#endif

char *cli_log_path()
{
	if (launcher_log_path)
		return px_strdup(launcher_log_path);
#ifdef _WIN32
	char *configured = utf8_environment(L"PUBLISHER_LOG");
#else
	char *configured = px_strdup(getenv("PUBLISHER_LOG"));
#endif
	char *absolute = NULL;
	if (configured && *configured)
		px_absolute(configured, &absolute, NULL);
	free(configured);
	return absolute;
}

static char *data_directory()
{
#ifdef _WIN32
	char *base = utf8_environment(L"APPDATA");
	char *directory = base ? px_join(base, "Publisher") : NULL;
	free(base);
	return directory;
#else
	const char *base = getenv("XDG_DATA_HOME");
	if (base && *base == '/')
		return px_join(base, "Publisher");
	base = getenv("HOME");
	return base && *base == '/' ?
		px_join(base, ".local/share/Publisher") : NULL;
#endif
}

static void clear_launcher_log()
{
	free(launcher_log_path);
	launcher_log_path = NULL;
}

void cli_start_launcher_log()
{
	cli_enable_logging();
	const char *override = getenv("PUBLISHER_LOG");
	if (override && *override) {
		/* Open the configured file even before the first event. */
		char *path = cli_log_path();
		FILE *file = open_log(path);
		if (file) {
			fclose(file);
			launcher_log_path = path;
			atexit(clear_launcher_log);
		} else {
			free(path);
		}
		return;
	}
	char *directory = data_directory();
	if (!directory)
		return;
	if (px_mkdirs(directory, NULL) == PUBLISHER_OK) {
		char *path = px_join(directory, "launcher.log");
		if (path && px_write(path, "", 0, 1, NULL, NULL, NULL) ==
		    PUBLISHER_OK) {
			launcher_log_path = path;
			atexit(clear_launcher_log);
		} else {
			free(path);
		}
	}
	free(directory);
}
