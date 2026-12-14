#include "common.h"
#include <stdlib.h>
#include <string.h>

/* Example policy: every input is an asset in the supplied archive. A root
	* maintainer can choose different capture and placement options here.
	* Publication records no source tracking or local capture history. */
struct input {
	char *source;
	char *name;
	char *version;
};

static char *copy_string(const char *text)
{
	size_t size = strlen(text) + 1;
	char *copy = malloc(size);
	if (copy)
		memcpy(copy, text, size);
	return copy;
}

static char *join_path(const char *root, const char *relative)
{
	size_t a = strlen(root), b = strlen(relative);
	if (a > SIZE_MAX - 2 || b > SIZE_MAX - a - 2)
		return NULL;
	char *path = malloc(a + b + 2);
	if (!path)
		return NULL;
	memcpy(path, root, a);
	if (a && root[a - 1] != '/' && root[a - 1] != '\\')
		path[a++] = '/';
	memcpy(path + a, relative, b + 1);
	return path;
}

static int input_compare(const void *left, const void *right)
{
	const struct input *a = left, *b = right;
	return strcmp(a->name, b->name);
}

static void free_inputs(struct input *items, size_t count)
{
	for (size_t i = 0; i < count; ++i) {
		free(items[i].source);
		free(items[i].name);
		free(items[i].version);
	}
	free(items);
}

static int read_line(FILE *file, char **buffer, size_t *capacity)
{
	size_t length = 0;
	int byte;
	while ((byte = fgetc(file)) != EOF && byte != '\n') {
		if (!byte || length >= 65536)
			return -1;
		if (length + 1 >= *capacity) {
			size_t size = *capacity ? *capacity * 2 : 256;
			char *grown = realloc(*buffer, size);
			if (!grown)
				return -1;
			*buffer = grown;
			*capacity = size;
		}
		(*buffer)[length++] = (char)byte;
	}
	if (ferror(file))
		return -1;
	if (!length && byte == EOF)
		return 0;
	if (!*buffer) {
		*buffer = malloc(1);
		if (!*buffer)
			return -1;
		*capacity = 1;
	}
	if (length && (*buffer)[length - 1] == '\r')
		--length;
	(*buffer)[length] = 0;
	return 1;
}

static int read_inputs(const char *path, struct input **out, size_t *count)
{
	FILE *file = maintainer_open(path);
	if (!file) {
		fprintf(stderr, "maintainer: cannot open path list '%s'\n",
			path);
		return 1;
	}
	char *line = NULL;
	size_t capacity = 0, allocated = 0, line_number = 0;
	int result = 0, read;
	while ((read = read_line(file, &line, &capacity)) > 0) {
		++line_number;
		char *relative = line;
		if (line_number == 1 && strlen(line) >= 3 &&
			!memcmp(line, "\xef\xbb\xbf", 3))
			relative += 3;
		if (!*relative)
			continue;
		if (relative[0] == '/' || relative[0] == '\\' ||
			(strlen(relative) > 1 && relative[1] == ':')) {
			fputs("maintainer: list paths must be relative\n",
				stderr);
			result = 1;
			break;
		}
		publisher_buffer *canonical = NULL;
		publisher_error error = {0};
		publisher_status status = publisher_normalize_name(relative,
			&canonical, &error);
		if (status != PUBLISHER_OK) {
			result = maintainer_error(status, &error);
			break;
		}
		if (*count == allocated) {
			size_t grown = allocated ? allocated * 2 : 256;
			if (grown < allocated ||
				grown > SIZE_MAX / sizeof(**out)) {
				publisher_buffer_free(&canonical);
				result = 1;
				break;
			}
			struct input *items = realloc(*out,
				grown * sizeof(**out));
			if (!items) {
				publisher_buffer_free(&canonical);
				result = 1;
				break;
			}
			*out = items;
			allocated = grown;
		}
		struct input item = {copy_string(relative),
			copy_string(publisher_buffer_data(canonical)), NULL};
		publisher_buffer_free(&canonical);
		if (!item.source || !item.name) {
			free(item.source);
			free(item.name);
			result = 1;
			break;
		}
		(*out)[(*count)++] = item;
	}
	if (read < 0) {
		fputs("maintainer: invalid or unreadable path list\n", stderr);
		result = 1;
	}
	free(line);
	fclose(file);
	if (!*count) {
		fprintf(stderr, "maintainer: path list contains no files\n");
		return 1;
	}
	if (result)
		return result;
	qsort(*out, *count, sizeof(**out), input_compare);
	for (size_t i = 1; i < *count; ++i) {
		if (!strcmp((*out)[i - 1].name, (*out)[i].name)) {
			fprintf(stderr, "maintainer: duplicate canonical name "
				"'%s'\n",
				(*out)[i].name);
			return 1;
		}
	}
	return 0;
}

static int run(int argc, char **argv)
{
	if (argc != 7) {
		fputs("Usage: maintainer-import SOURCE_ROOT FILE_ROOT "
			"RELEASE_ROOT RELEASE_NAME ARCHIVE PATH_LIST\n",
			stderr);
		return 2;
	}
	maintainer_begin();
	for (int i = 1; i <= 3; ++i) {
		if (!*argv[i] || strstr(argv[i], "://")) {
			fputs("maintainer: roots must be native paths\n",
				stderr);
			return 2;
		}
	}
	publisher_error error = {0};
	const char *archive = argv[5];
	publisher_release_info info = {0};
	info.name = argv[4];
	info.archives = &archive;
	info.archive_count = 1;
	/* Validate names and archive placement before file writes. */
	publisher_buffer *encoded = NULL;
	publisher_status status = publisher_release_encode(&info, &encoded,
		&error);
	publisher_buffer_free(&encoded);
	if (status != PUBLISHER_OK)
		return maintainer_error(status, &error);
	publisher_release *existing = NULL;
	status = publisher_read_release(argv[3], argv[4], maintainer_progress,
		NULL, &existing, &error);
	publisher_release_free(&existing);
	if (status == PUBLISHER_OK) {
		fprintf(stderr, "maintainer: release '%s' already exists\n",
			argv[4]);
		return 1;
	}
	if (status != PUBLISHER_NOT_FOUND)
		return maintainer_error(status, &error);
	struct input *inputs = NULL;
	size_t count = 0;
	int result = read_inputs(argv[6], &inputs, &count);
	if (result) {
		free_inputs(inputs, count);
		return result;
	}
	for (size_t i = 0; i < count; ++i) {
		if (maintainer_cancelled()) {
			result = 130;
			break;
		}
		char *path = join_path(argv[1], inputs[i].source);
		if (!path) {
			result = 1;
			break;
		}
		publisher_version *version = NULL;
		status = publisher_capture_version(argv[2], path,
			inputs[i].name,
			NULL, PUBLISHER_COMPRESSION_AUTO,
			maintainer_progress, NULL, &version, &error);
		free(path);
		if (status == PUBLISHER_OK)
			inputs[i].version = copy_string(
				publisher_version_info(version)->version);
		publisher_version_free(&version);
		if (status != PUBLISHER_OK) {
			result = maintainer_error(status, &error);
			break;
		}
		if (!inputs[i].version) {
			result = 1;
			break;
		}
		if ((i + 1) % 1000 == 0 || i + 1 == count)
			fprintf(stderr, "Captured %zu / %zu files\n", i + 1,
				count);
	}
	publisher_release_entry *entries = NULL;
	if (!result) {
		if (count <= SIZE_MAX / sizeof(*entries))
			entries = calloc(count, sizeof(*entries));
		if (!entries)
			result = 1;
	}
	for (size_t i = 0; !result && i < count; ++i) {
		entries[i].name = inputs[i].name;
		entries[i].version = inputs[i].version;
		entries[i].kind = PUBLISHER_ASSET;
		entries[i].archive = archive;
	}
	if (!result) {
		info.entries = entries;
		info.entry_count = count;
		status = publisher_write_release(argv[3], &info,
			maintainer_progress, NULL, &error);
		if (status != PUBLISHER_OK)
			result = maintainer_error(status, &error);
		else
			printf("Published %s (%zu files).\n", argv[4], count);
	}
	free(entries);
	free_inputs(inputs, count);
	return result;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
	return maintainer_wmain(argc, argv, run);
}
#else
int main(int argc, char **argv)
{
	return run(argc, argv);
}
#endif
