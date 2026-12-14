#include "common.h"
#include <signal.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#endif

static volatile sig_atomic_t interrupted;

static void interrupt_handler(int number)
{
	(void)number;
	interrupted = 1;
}

void maintainer_begin(void)
{
	interrupted = 0;
	signal(SIGINT, interrupt_handler);
}

int maintainer_cancelled(void)
{
	return interrupted != 0;
}

int maintainer_progress(const publisher_progress *event, void *state)
{
	(void)event;
	(void)state;
	return !interrupted;
}

int maintainer_error(publisher_status status, const publisher_error *error)
{
	fprintf(stderr, "maintainer: %s: %s\n", publisher_status_name(status),
		error->message);
	return status == PUBLISHER_CANCELLED ? 130 : 1;
}

#ifdef _WIN32
static wchar_t *wide_path(const char *path)
{
	int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		path, -1, NULL, 0);
	if (!size)
		return NULL;
	wchar_t *wide = malloc((size_t)size * sizeof(*wide));
	if (wide && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		path, -1, wide, size)) {
		free(wide);
		return NULL;
	}
	return wide;
}

int maintainer_wmain(int argc, wchar_t **arguments,
	int (*run)(int, char **))
{
	char **utf8 = calloc((size_t)argc + 1, sizeof(*utf8));
	if (!utf8)
		return 1;
	int result = 1;
	for (int i = 0; i < argc; ++i) {
		int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
			arguments[i], -1, NULL, 0, NULL, NULL);
		if (!size)
			goto done;
		utf8[i] = malloc((size_t)size);
		if (!utf8[i] || !WideCharToMultiByte(CP_UTF8,
			WC_ERR_INVALID_CHARS, arguments[i], -1, utf8[i], size,
			NULL, NULL))
			goto done;
	}
	result = run(argc, utf8);
done:
	for (int i = 0; i < argc; ++i)
		free(utf8[i]);
	free(utf8);
	return result;
}
#endif

FILE *maintainer_open(const char *path)
{
#ifdef _WIN32
	wchar_t *wide = wide_path(path);
	FILE *file = wide ? _wfopen(wide, L"rb") : NULL;
	free(wide);
	return file;
#else
	return fopen(path, "rb");
#endif
}
