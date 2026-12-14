#include "session.h"
#include "../src/util.h"
#include <SDL3/SDL.h>

/* Preferences describe a GUI binding, never workspace or source state. */

static int absolute_path(const char *path)
{
	if (!path || !*path)
		return 0;
#ifdef _WIN32
	int drive = (path[0] >= 'a' && path[0] <= 'z') ||
		(path[0] >= 'A' && path[0] <= 'Z');
	return (drive && path[1] == ':' &&
		(path[2] == '/' || path[2] == '\\')) ||
		((path[0] == '/' || path[0] == '\\') &&
		(path[1] == '/' || path[1] == '\\') && path[2]);
#else
	return path[0] == '/';
#endif
}

static int valid_path(const char *path)
{
	if (!absolute_path(path))
		return 0;
	size_t length = strlen(path);
	return length < GUI_SESSION_PATH_CAPACITY &&
		px_utf8_prefix(path, length) == length;
}

static const char *path_value(yyjson_val *value)
{
	const char *path = yyjson_get_str(value);
	return path && strlen(path) == yyjson_get_len(value) &&
		valid_path(path) ? path : nullptr;
}

void gui_session_clear(gui_session *session)
{
	if (!session)
		return;
	free(session->workspace);
	free(session->source);
	memset(session, 0, sizeof(*session));
}

publisher_status gui_session_load(const char *path, gui_session *out,
	publisher_error *error)
{
	px_clear(error);
	gui_session_clear(out);
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Session output is required");
	publisher_buffer *bytes = nullptr;
	publisher_status status = px_read_file(path, 1024u * 1024u,
		nullptr, nullptr, &bytes, error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_read_err parse_error = {};
	yyjson_doc *doc = yyjson_read_opts((char *)publisher_buffer_data(bytes),
		publisher_buffer_size(bytes), 0, nullptr, &parse_error);
	if (!doc)
		status = px_fail(error, parse_error.code ==
			YYJSON_READ_ERROR_MEMORY_ALLOCATION ? PUBLISHER_MEMORY
			: PUBLISHER_INTEGRITY, "Invalid GUI session JSON");
	yyjson_val *root = yyjson_doc_get_root(doc);
	yyjson_val *schema = yyjson_obj_get(root, "schema");
	const char *workspace = path_value(yyjson_obj_get(root, "workspace"));
	const char *source = path_value(yyjson_obj_get(root, "source"));
	if (status == PUBLISHER_OK && (!yyjson_is_obj(root) ||
		!yyjson_is_int(schema)))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid GUI session schema");
	if (status == PUBLISHER_OK && (!yyjson_is_uint(schema) ||
		yyjson_get_uint(schema) != 1))
		status = px_fail(error, PUBLISHER_UNSUPPORTED,
			"Unsupported GUI session schema");
	if (status == PUBLISHER_OK && (!workspace || !source ||
		yyjson_obj_size(root) != 3))
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid GUI session paths");
	if (status == PUBLISHER_OK) {
		out->workspace = px_strdup(workspace);
		out->source = px_strdup(source);
		if (!out->workspace || !out->source)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Session allocation failed");
	}
	yyjson_doc_free(doc);
	publisher_buffer_free(&bytes);
	if (status != PUBLISHER_OK)
		gui_session_clear(out);
	return status;
}

static publisher_status settings_outside_source(const char *path,
	const char *source, publisher_error *error)
{
	char *settings = nullptr, *root = nullptr, *relative = nullptr;
	publisher_status status = px_absolute(path, &settings, error);
	if (status == PUBLISHER_OK)
		status = px_absolute(source, &root, error);
	if (status == PUBLISHER_OK)
		status = px_relative_path(settings, root, &relative, error);
	if (status == PUBLISHER_OK && relative)
		status = px_fail(error, PUBLISHER_INVALID,
			"GUI preferences must be outside the game source");
	free(settings);
	free(root);
	free(relative);
	return status;
}

publisher_status gui_session_save(const char *path,
	const gui_session *session, publisher_error *error)
{
	px_clear(error);
	if (!path || !*path || !session || !valid_path(session->workspace) ||
		!valid_path(session->source))
		return px_fail(error, PUBLISHER_INVALID,
			"Absolute GUI session paths are required");
	publisher_status status = settings_outside_source(path,
		session->source, error);
	if (status != PUBLISHER_OK)
		return status;
	yyjson_mut_doc *doc = yyjson_mut_doc_new(nullptr);
	yyjson_mut_val *root = doc ? yyjson_mut_obj(doc) : nullptr;
	if (!root || !yyjson_mut_obj_add_uint(doc, root, "schema", 1) ||
		!yyjson_mut_obj_add_strcpy(doc, root, "workspace",
			session->workspace) ||
		!yyjson_mut_obj_add_strcpy(doc, root, "source",
			session->source))
		status = px_fail(error, PUBLISHER_MEMORY,
			"Session JSON allocation failed");
	if (root)
		yyjson_mut_doc_set_root(doc, root);
	size_t size = 0;
	char *encoded = status == PUBLISHER_OK
		? yyjson_mut_write(doc, 0, &size) : nullptr;
	if (status == PUBLISHER_OK && !encoded)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Session JSON encoding failed");
	if (status == PUBLISHER_OK)
		status = px_write(path, encoded, size, 1, nullptr, nullptr,
			error);
	free(encoded);
	yyjson_mut_doc_free(doc);
	return status;
}

publisher_status gui_session_default_path(char **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = nullptr;
	if (!out)
		return px_fail(error, PUBLISHER_INVALID,
			"Preferences path output is required");
	char *directory = SDL_GetPrefPath(nullptr, "Publisher");
	if (!directory)
		return px_fail(error, PUBLISHER_IO,
			"Cannot find the Publisher preferences directory");
	*out = px_join(directory, "gui-session.json");
	SDL_free(directory);
	return *out ? PUBLISHER_OK : px_fail(error, PUBLISHER_MEMORY,
		"Preferences path allocation failed");
}
