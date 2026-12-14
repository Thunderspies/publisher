#include "launcher_settings.h"
#include "arguments.h"
#include "../src/internal.h"
#include <SDL3/SDL.h>
#ifdef _WIN32
#include <windows.h>
#endif

static const size_t settings_limit = 1024 * 1024;

static const char *text(const char *value)
{
	return value ? value : "";
}

static bool setting_text(const char *value)
{
	size_t length = strlen(value);
	return length < LAUNCHER_SETTING_CAPACITY &&
		px_utf8_prefix(value, length) == length;
}

static publisher_status allocation_failed(publisher_error *error)
{
	return px_fail(error, PUBLISHER_MEMORY, "Cannot allocate settings.");
}

static publisher_status native_setting(const char *input, char **out,
	publisher_error *error)
{
	publisher_status status = px_absolute(input, out, error);
	if (status == PUBLISHER_OK && !setting_text(*out)) {
		free(*out);
		*out = nullptr;
		return px_fail(error, PUBLISHER_INVALID,
			"The absolute path is too long or invalid.");
	}
	return status;
}

static publisher_status install_setting(const char *input, char **out,
	publisher_error *error)
{
	publisher_status status = native_setting(input, out, error);
	if (status != PUBLISHER_OK)
		return status;
	char *path = *out;
	size_t length = strlen(path);
	while (length > 1 && path[length - 1] == '/' &&
		!(length == 3 && path[1] == ':'))
		path[--length] = 0;
	bool root = path[length - 1] == '/';
#ifdef _WIN32
	root = root || !strncmp(path, "//", 2);
#endif
	if (root) {
		free(*out);
		*out = nullptr;
		return px_fail(error, PUBLISHER_INVALID,
			"Choose a named directory on a local drive.");
	}
	return PUBLISHER_OK;
}

void launcher_settings_clear(launcher_settings *settings)
{
	if (!settings)
		return;
	for (size_t i = 0; i < settings->index_count; ++i)
		free(settings->indexes[i]);
	free(settings->indexes);
	free(settings->install_path);
	free(settings->arguments);
	free(settings->wine_runner);
	*settings = {};
}

publisher_status launcher_settings_load(const char *path,
	launcher_settings *out, publisher_error *error)
{
	px_clear(error);
	if (!out || !path || !*path)
		return px_fail(error, PUBLISHER_INVALID,
			"A preferences path and output are required.");
	launcher_settings_clear(out);
	publisher_buffer *bytes = nullptr;
	publisher_status status = px_read_file(path, settings_limit,
		nullptr, nullptr, &bytes, error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_read_err read_error = {};
	yyjson_doc *document = yyjson_read_opts(
		(char *)publisher_buffer_data(bytes),
		publisher_buffer_size(bytes), 0, nullptr, &read_error);
	yyjson_val *root = yyjson_doc_get_root(document);
	yyjson_val *schema = yyjson_obj_get(root, "schema");
	yyjson_val *indexes = yyjson_obj_get(root, "indexes");
	yyjson_val *install = yyjson_obj_get(root, "install_path");
	yyjson_val *arguments = yyjson_obj_get(root, "arguments");
	yyjson_val *wine = yyjson_obj_get(root, "wine_runner");
	auto plain_text = [](yyjson_val *value) {
		const char *string = yyjson_get_str(value);
		return string && strlen(string) == yyjson_get_len(value) &&
			setting_text(string);
	};
	if (!document && read_error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION)
		status = allocation_failed(error);
	else if (yyjson_is_uint(schema) && yyjson_get_uint(schema) != 1)
		status = px_fail(error, PUBLISHER_UNSUPPORTED,
			"Unsupported launcher preferences schema.");
	else if (!yyjson_is_uint(schema) || yyjson_obj_size(root) != 5 ||
		!yyjson_is_arr(indexes) || !plain_text(install) ||
		!plain_text(arguments) || !plain_text(wine))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid launcher preferences.");
	if (status == PUBLISHER_OK)
		status = launcher_settings_set_options(out,
			yyjson_get_str(install), yyjson_get_str(arguments),
			yyjson_get_str(wine), error);
	size_t position, count;
	yyjson_val *location;
	yyjson_arr_foreach(indexes, position, count, location) {
		if (status != PUBLISHER_OK)
			break;
		if (!plain_text(location))
			status = PUBLISHER_INVALID;
		else
			status = launcher_settings_add(out,
				yyjson_get_str(location), error);
	}
	if (status == PUBLISHER_INVALID)
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid launcher preferences.");
	if (status != PUBLISHER_OK)
		launcher_settings_clear(out);
	yyjson_doc_free(document);
	publisher_buffer_free(&bytes);
	return status;
}

char *launcher_settings_installer_path()
{
#ifdef _WIN32
	const wchar_t *key = L"Software\\Publisher\\Launcher";
	const wchar_t *name = L"GameDirectory";
	DWORD size = 0;
	if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ,
	    nullptr, nullptr, &size) != ERROR_SUCCESS || !size ||
	    size > LAUNCHER_SETTING_CAPACITY * sizeof(wchar_t))
		return nullptr;

	auto *wide = (wchar_t *)malloc(size);
	if (!wide)
		return nullptr;
	char *path = nullptr;
	if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_SZ,
	    nullptr, wide, &size) == ERROR_SUCCESS && *wide)
		path = SDL_iconv_wchar_utf8(wide);
	free(wide);
	return path;
#else
	return nullptr;
#endif
}

publisher_status launcher_settings_load_or_default(const char *path,
	const char *index, const char *install_path, launcher_settings *out,
	publisher_error *error)
{
	publisher_status status = launcher_settings_load(path, out, error);
	if (status != PUBLISHER_NOT_FOUND)
		return status;
	if (install_path && *install_path) {
		status = launcher_settings_set_options(out, install_path,
			"", "", error);
		if (status != PUBLISHER_OK)
			return status;
	}
	if (index && *index)
		status = launcher_settings_add(out, index, error);
	return status;
}

publisher_status launcher_settings_save(const char *path,
	const launcher_settings *settings, publisher_error *error)
{
	px_clear(error);
	if (!path || !*path || !settings)
		return px_fail(error, PUBLISHER_INVALID,
			"A launcher preferences path is required.");
	yyjson_mut_doc *document = yyjson_mut_doc_new(nullptr);
	yyjson_mut_val *root = document ? yyjson_mut_obj(document) : nullptr;
	yyjson_mut_val *indexes = root ? yyjson_mut_arr(document) : nullptr;
	bool encoded = indexes && yyjson_mut_obj_add_uint(document, root,
		"schema", 1) && yyjson_mut_obj_add_val(document, root,
		"indexes", indexes) && yyjson_mut_obj_add_strcpy(document, root,
		"install_path", text(settings->install_path)) &&
		yyjson_mut_obj_add_strcpy(document, root, "arguments",
			text(settings->arguments)) &&
		yyjson_mut_obj_add_strcpy(document, root, "wine_runner",
			text(settings->wine_runner));
	for (size_t i = 0; encoded && i < settings->index_count; i++)
		encoded = yyjson_mut_arr_add_strcpy(document, indexes,
			settings->indexes[i]);
	if (root)
		yyjson_mut_doc_set_root(document, root);
	size_t size = 0;
	char *json = encoded ? yyjson_mut_write(document, 0, &size) : nullptr;
	publisher_status status;
	if (!json)
		status = allocation_failed(error);
	else if (size > settings_limit)
		status = px_fail(error, PUBLISHER_CAPACITY,
			"Launcher preferences exceed their size limit.");
	else
		status = px_write(path, json, size, 1, nullptr, nullptr, error);
	free(json);
	yyjson_mut_doc_free(document);
	return status;
}

publisher_status launcher_settings_default_path(char **out,
	publisher_error *error)
{
	px_clear(error);
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"A preferences path output is required.");
	*out = nullptr;
	char *directory = SDL_GetPrefPath(nullptr, "Publisher");
	if (!directory)
		return px_fail(error, PUBLISHER_IO,
			"Cannot find the launcher preferences directory.");
	*out = px_join(directory, "launcher-settings.json");
	SDL_free(directory);
	return *out ? PUBLISHER_OK : allocation_failed(error);
}

publisher_status launcher_settings_copy(const launcher_settings *settings,
	launcher_settings *out, publisher_error *error)
{
	px_clear(error);
	if (!settings || !out)
		return px_fail(error, PUBLISHER_INVALID,
			"Settings are required.");
	if (settings == out)
		return PUBLISHER_OK;
	launcher_settings copy = {};
	copy.install_path = px_strdup(text(settings->install_path));
	copy.arguments = px_strdup(text(settings->arguments));
	copy.wine_runner = px_strdup(text(settings->wine_runner));
	if (settings->index_count)
		copy.indexes = (char **)calloc(settings->index_count,
			sizeof(*copy.indexes));
	bool copied = copy.install_path && copy.arguments && copy.wine_runner &&
		(!settings->index_count || copy.indexes);
	while (copied && copy.index_count < settings->index_count) {
		size_t i = copy.index_count;
		copy.indexes[i] = px_strdup(settings->indexes[i]);
		copied = copy.indexes[i] != nullptr;
		copy.index_count += copied;
	}
	if (!copied) {
		launcher_settings_clear(&copy);
		return allocation_failed(error);
	}
	launcher_settings_clear(out);
	*out = copy;
	return PUBLISHER_OK;
}

publisher_status launcher_settings_add(launcher_settings *settings,
	const char *location, publisher_error *error)
{
	px_clear(error);
	if (!settings || !location || !*location || !setting_text(location) ||
		strpbrk(location, "\r\n\t"))
		return px_fail(error, PUBLISHER_INVALID,
			"Enter an HTTP(S) index URL or a local index path.");
	const char *host = nullptr;
	if (!SDL_strncasecmp(location, "https://", 8))
		host = location + 8;
	else if (!SDL_strncasecmp(location, "http://", 7))
		host = location + 7;
	if ((host && (!*host || strchr("/?#", *host) ||
		strpbrk(host, " \\"))) || (!host && strstr(location, "://")))
		return px_fail(error, PUBLISHER_INVALID,
			"Enter an HTTP(S) index URL or a local index path.");
	if (settings->index_count == SIZE_MAX / sizeof(*settings->indexes))
		return px_fail(error, PUBLISHER_CAPACITY,
			"Too many launcher index locations.");
	char *stored = nullptr;
	publisher_status status = PUBLISHER_OK;
	if (host) {
		stored = px_strdup(location);
		if (!stored)
			status = allocation_failed(error);
	} else {
		status = native_setting(location, &stored, error);
	}
	if (status != PUBLISHER_OK)
		return status;
	auto *entries = (char **)realloc(settings->indexes,
		(settings->index_count + 1) * sizeof(*settings->indexes));
	if (!entries) {
		free(stored);
		return allocation_failed(error);
	}
	settings->indexes = entries;
	settings->indexes[settings->index_count++] = stored;
	return PUBLISHER_OK;
}

void launcher_settings_remove(launcher_settings *settings, size_t index)
{
	if (!settings || index >= settings->index_count)
		return;
	free(settings->indexes[index]);
	settings->index_count--;
	memmove(settings->indexes + index, settings->indexes + index + 1,
		(settings->index_count - index) * sizeof(*settings->indexes));
}

publisher_status launcher_settings_set_options(launcher_settings *settings,
	const char *install, const char *arguments, const char *wine_runner,
	publisher_error *error)
{
	px_clear(error);
	install = text(install);
	arguments = text(arguments);
	wine_runner = text(wine_runner);
	if (!settings || !setting_text(install) || !setting_text(arguments) ||
		!setting_text(wine_runner) || strpbrk(install, "\r\n\t") ||
		strpbrk(wine_runner, "\r\n\t") || strstr(install, "://"))
		return px_fail(error, PUBLISHER_INVALID,
			"Use valid paths and UTF-8 launcher options.");
	char **parsed = nullptr;
	size_t count = 0;
	size_t offset = 0;
	publisher_status status = gui_arguments_parse(arguments, &parsed,
		&count, &offset, error);
	gui_arguments_free(&parsed, &count);
	launcher_settings fields = {};
	if (status == PUBLISHER_OK && *install)
		status = install_setting(install, &fields.install_path, error);
#ifdef __linux__
	if (status == PUBLISHER_OK && strchr(wine_runner, '/'))
		status = native_setting(wine_runner, &fields.wine_runner,
			error);
#endif
	if (status == PUBLISHER_OK) {
		if (!fields.install_path)
			fields.install_path = px_strdup(install);
		if (!fields.wine_runner)
			fields.wine_runner = px_strdup(wine_runner);
		fields.arguments = px_strdup(arguments);
		if (!fields.install_path || !fields.wine_runner ||
			!fields.arguments)
			status = allocation_failed(error);
	}
	if (status != PUBLISHER_OK) {
		launcher_settings_clear(&fields);
		return status;
	}
	free(settings->install_path);
	free(settings->wine_runner);
	free(settings->arguments);
	settings->install_path = fields.install_path;
	settings->wine_runner = fields.wine_runner;
	settings->arguments = fields.arguments;
	return PUBLISHER_OK;
}
