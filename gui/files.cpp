#include "files.h"
#include "../src/util.h"

#include <stdio.h>

static void trim_path(char *path)
{
	size_t length = strlen(path);
	while (length > 1 && path[length - 1] == '/' &&
		!(length == 3 && path[1] == ':'))
		path[--length] = 0;
}

static int private_component(const char *text, size_t length)
{
	const char *reserved = ".publisher";
	if (length != strlen(reserved))
		return 0;
	for (size_t i = 0; i < length; ++i) {
		unsigned char value = (unsigned char)text[i];
		if (value >= 'A' && value <= 'Z')
			value += 'a' - 'A';
		if (value != (unsigned char)reserved[i])
			return 0;
	}
	return 1;
}

static int relative_safe(const char *path)
{
	if (!path || !*path || *path == '/' ||
		strchr(path, '\\') || strchr(path, ':'))
		return 0;
	const char *start = path;
	for (const char *at = path;; ++at) {
		if (*at && *at != '/')
			continue;
		size_t size = (size_t)(at - start);
		if (!size || (size == 1 && *start == '.') ||
			(size == 2 && !memcmp(start, "..", 2)) ||
			private_component(start, size))
			return 0;
		if (!*at)
			return 1;
		start = at + 1;
	}
}

static int data_path(const char *relative)
{
#ifdef _WIN32
	const char *prefix = "data/";
	for (size_t i = 0; i < 5; ++i) {
		unsigned char value = (unsigned char)relative[i];
		if (value >= 'A' && value <= 'Z')
			value += 'a' - 'A';
		if (value != (unsigned char)prefix[i])
			return 0;
	}
	return 1;
#else
	return !strncmp(relative, "data/", 5);
#endif
}

publisher_status gui_files_name(const char *relative,
	char **out, publisher_error *error,
	const char *reviewed_name)
{
	px_clear(error);
	if (out)
		*out = nullptr;
	if (!out || !relative_safe(relative))
		return px_fail(error, PUBLISHER_INVALID,
			"A safe source path is required");
	const char *logical = data_path(relative)
		? relative + 5 : relative;
	return px_normalize_owned(reviewed_name ? reviewed_name : logical,
		out, error);
}

publisher_status gui_files_capture_source(const char *root,
	const char *relative, char **path,
	char **name, publisher_error *error, const char *reviewed_name)
{
	px_clear(error);
	if (path)
		*path = nullptr;
	if (name)
		*name = nullptr;
	if (!path || !name)
		return px_fail(error, PUBLISHER_INVALID,
			"Source path and logical name outputs are required");
	publisher_status status = gui_files_name(relative, name, error,
		reviewed_name);
	char *base = nullptr;
	if (status == PUBLISHER_OK)
		status = gui_files_root(root, &base, error);
	if (status == PUBLISHER_OK) {
		*path = px_join(base, relative);
		status = *path ? px_inspect(*path, 0, error)
			: px_fail(error, PUBLISHER_MEMORY, "Allocation failed");
	}
	free(base);
	if (status != PUBLISHER_OK) {
		free(*path);
		free(*name);
		*path = nullptr;
		*name = nullptr;
	}
	return status;
}

publisher_status gui_files_root(const char *path, char **out,
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = nullptr;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	publisher_status status = px_directory_path(path, out, error);
	if (status == PUBLISHER_OK) {
		trim_path(*out);
		status = px_inspect(*out, 1, error);
	}
	if (status != PUBLISHER_OK) {
		free(*out);
		*out = nullptr;
	}
	return status;
}

publisher_status gui_files_separate(const char *source, const char *path,
	char **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = nullptr;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	char *root = nullptr;
	publisher_status status = px_directory_path(source, &root, error);
	if (status == PUBLISHER_OK)
		status = px_absolute(path, out, error);
	if (status == PUBLISHER_OK) {
		trim_path(root);
		trim_path(*out);
		status = px_inspect(*out, 1, error);
		if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			status = PUBLISHER_OK;
		}
	}
	char *relative = nullptr;
	if (status == PUBLISHER_OK)
		status = px_relative_path(*out, root, &relative, error);
	int overlap = relative != nullptr;
	free(relative);
	relative = nullptr;
	if (status == PUBLISHER_OK && !overlap)
		status = px_relative_path(root, *out, &relative, error);
	overlap |= relative != nullptr;
	free(relative);
	free(root);
	if (status == PUBLISHER_OK && overlap)
		status = px_fail(error, PUBLISHER_INVALID,
			"Game source and output directories must not overlap");
	if (status != PUBLISHER_OK) {
		free(*out);
		*out = nullptr;
	}
	return status;
}

publisher_status gui_files_relative(const char *root, const char *chosen,
	char **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = nullptr;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	char *base = nullptr;
	char *absolute = nullptr;
	char *relative = nullptr;
	publisher_status status = gui_files_root(root, &base, error);
	if (status == PUBLISHER_OK)
		status = px_absolute(chosen, &absolute, error);
	if (status == PUBLISHER_OK)
		status = px_inspect(absolute, 0, error);
	if (status == PUBLISHER_OK)
		status = px_relative_path(absolute, base, &relative, error);
	if (status == PUBLISHER_OK && (!relative || !*relative))
		status = px_fail(error, PUBLISHER_INVALID,
			"Choose files inside the source directory");
	char *path = nullptr;
	char *name = nullptr;
	if (status == PUBLISHER_OK)
		status = gui_files_capture_source(base, relative, &path, &name,
			error);
	free(base);
	free(absolute);
	free(path);
	free(name);
	if (status == PUBLISHER_OK)
		*out = relative;
	else
		free(relative);
	return status;
}

publisher_status gui_files_default_workspace(const char *documents,
	const char *source, char **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = nullptr;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID, "Output is required");
	if (!documents || !*documents || strstr(documents, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"Documents folder unavailable. "
			"Enter a workspace path.");
	char *base = nullptr;
	char *folder = nullptr;
	publisher_status status = gui_files_root(source, &base, error);
	if (status == PUBLISHER_OK)
		status = px_directory_path(documents, &folder, error);
	char *parent = folder ? px_join(folder, "Publisher Workspaces")
		: nullptr;
	if (status == PUBLISHER_OK && !parent)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Workspace path allocation failed");
	if (status == PUBLISHER_OK) {
		status = px_inspect(parent, 1, error);
		if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			status = PUBLISHER_OK;
		}
	}
	const char *stem = base ? strrchr(base, '/') : nullptr;
	stem = stem ? stem + 1 : base;
	if (!stem || !*stem)
		stem = "workspace";
	size_t length = strlen(stem);
	char *name = nullptr;
	if (status == PUBLISHER_OK) {
		name = (char *)malloc(length + 32);
		if (!name)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Workspace path allocation failed");
	}
	uint64_t suffix = 1;
	while (status == PUBLISHER_OK && !*out) {
		if (suffix == 1)
			memcpy(name, stem, length + 1);
		else
			snprintf(name, length + 32, "%s-%llu", stem,
				(unsigned long long)suffix);
		char *candidate = px_join(parent, name);
		status = candidate ? px_inspect(candidate, 1, error)
			: px_fail(error, PUBLISHER_MEMORY,
				"Workspace path allocation failed");
		if (status == PUBLISHER_NOT_FOUND) {
			px_clear(error);
			status = gui_files_separate(base, candidate, out,
				error);
		} else if (status == PUBLISHER_OK ||
			status == PUBLISHER_CONFLICT) {
			px_clear(error);
			status = PUBLISHER_OK;
			if (suffix == UINT64_MAX)
				status = px_fail(error, PUBLISHER_CONFLICT,
					"Enter an unused workspace path");
			else
				++suffix;
		}
		free(candidate);
	}
	free(base);
	free(folder);
	free(parent);
	free(name);
	return status;
}

publisher_status gui_files_repository_name(const char *workspace,
	const publisher_repository_connections *connections, char out[65],
	publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = 0;
	if (!workspace || !*workspace || !out)
		return px_fail(error, PUBLISHER_INVALID,
			"A workspace and name output are required");
	char *files = px_join(workspace, "files");
	if (!files)
		return px_fail(error, PUBLISHER_MEMORY, "Allocation failed");
	publisher_status status = px_inspect(files, 1, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	}
	if (status != PUBLISHER_OK) {
		free(files);
		return status;
	}
	const publisher_repository_connection *items =
		publisher_repository_connections_data(connections);
	size_t count = publisher_repository_connections_count(connections);
	for (uint64_t number = 1; status == PUBLISHER_OK; ++number) {
		char name[65];
		snprintf(name, sizeof(name), "repo-%llu",
			(unsigned long long)number);
		int occupied = 0;
		for (size_t i = 0; !occupied && i < count; ++i)
			occupied = !strcmp(items[i].name, name);
		char *path = occupied ? nullptr : px_join(files, name);
		if (!occupied) {
			status = path ? px_inspect(path, 1, error)
				: px_fail(error, PUBLISHER_MEMORY,
					"Allocation failed");
			if (status == PUBLISHER_NOT_FOUND) {
				strcpy(out, name);
				px_clear(error);
				status = PUBLISHER_OK;
			} else if (status == PUBLISHER_OK ||
				status == PUBLISHER_CONFLICT) {
				occupied = 1;
				px_clear(error);
				status = PUBLISHER_OK;
			}
		}
		free(path);
		if (*out || status != PUBLISHER_OK)
			break;
		if (number == UINT64_MAX) {
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Choose an unused repository name");
			break;
		}
	}
	free(files);
	return status;
}
