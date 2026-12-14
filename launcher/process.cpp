#include "internal.h"
#include "../src/internal.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <wchar.h>
#include <windows.h>

enum { WINDOWS_COMMAND_LIMIT = 32767 };

static wchar_t *wide_text(const char *text)
{
	int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text,
		-1, NULL, 0);
	wchar_t *wide = count > 0 ?
		(wchar_t *)malloc((size_t)count * sizeof(*wide)) : NULL;
	if (wide && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text,
	    -1, wide, count)) {
		free(wide);
		wide = NULL;
	}
	return wide;
}

static wchar_t *wide_path(const char *path, int extended = 0)
{
	wchar_t *wide = wide_text(path);
	for (wchar_t *p = wide; p && *p; ++p) {
		if (*p == L'/')
			*p = L'\\';
	}
	if (wide && extended && wcslen(wide) >= MAX_PATH) {
		size_t length = wcslen(wide) + 1;
		wchar_t *prefixed = (wchar_t *)malloc((length + 4) *
			sizeof(*prefixed));
		if (prefixed) {
			wmemcpy(prefixed, L"\\\\?\\", 4);
			wmemcpy(prefixed + 4, wide, length);
		}
		free(wide);
		wide = prefixed;
	}
	return wide;
}

static int command_repeat(wchar_t **out, const wchar_t *end, wchar_t value,
	size_t count)
{
	if (count > (size_t)(end - *out))
		return 0;
	for (size_t i = 0; i < count; ++i)
		*(*out)++ = value;
	return 1;
}

static int quote_argument(wchar_t **out, const wchar_t *end,
	const wchar_t *argument)
{
	if (!command_repeat(out, end, L'"', 1))
		return 0;
	for (const wchar_t *p = argument;; ++p) {
		size_t slashes = 0;
		while (*p == L'\\') {
			++slashes;
			++p;
		}
		/* Double backslashes before quotes and the delimiter. */
		if (*p == L'"' || !*p)
			slashes *= 2;
		if (*p == L'"')
			++slashes;
		if (!command_repeat(out, end, L'\\', slashes))
			return 0;
		if (!*p)
			return command_repeat(out, end, L'"', 1);
		if (!command_repeat(out, end, *p, 1))
			return 0;
	}
}

static publisher_status make_command(const char *const *arguments,
	wchar_t *command, publisher_error *error)
{
	wchar_t *out = command;
	const wchar_t *end = command + WINDOWS_COMMAND_LIMIT - 1;
	for (size_t i = 0; arguments[i]; ++i) {
		wchar_t *argument = i ? wide_text(arguments[i]) :
			wide_path(arguments[i]);
		if (!argument)
			return px_fail(error, PUBLISHER_MEMORY,
				"Cannot encode launch arguments");
		int ok = (!i || command_repeat(&out, end, L' ', 1)) &&
			quote_argument(&out, end, argument);
		free(argument);
		if (!ok)
			return px_fail(error, PUBLISHER_CAPACITY,
				"Launch arguments exceed the Windows limit");
	}
	*out = 0;
	return PUBLISHER_OK;
}

publisher_status pl_spawn(pl_fs *root, const char *executable, FILE *,
	const char *const *arguments, const char *, publisher_error *error)
{
	wchar_t *application = wide_path(executable, 1);
	wchar_t *directory = wide_path(pl_fs_path(root), 1);
	wchar_t *command = (wchar_t *)malloc(WINDOWS_COMMAND_LIMIT *
		sizeof(*command));
	publisher_status status = application && directory && command ?
		make_command(arguments, command, error) :
		px_fail(error, PUBLISHER_MEMORY,
			"Launch command allocation failed");
	if (status == PUBLISHER_OK) {
		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		if (CreateProcessW(application, command, NULL, NULL, FALSE,
		    DETACHED_PROCESS, NULL, directory, &startup, &process)) {
			CloseHandle(process.hThread);
			CloseHandle(process.hProcess);
		} else {
			DWORD code = GetLastError();
			char message[96];
			snprintf(message, sizeof(message),
				"Cannot start the game (Windows error %lu)",
				(unsigned long)code);
			status = px_fail(error, PUBLISHER_IO, message);
			if (error)
				error->native_code = (int)code;
		}
	}
	free(command);
	free(directory);
	free(application);
	return status;
}

#else

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static publisher_status find_runner(const char *runner, char **out,
	publisher_error *error)
{
	if (strchr(runner, '/'))
		return px_absolute(runner, out, error);
	const char *path = getenv("PATH");
	if (!path)
		path = "/usr/bin:/bin";
	for (;;) {
		size_t length = strcspn(path, ":");
		size_t name = strlen(runner);
		if (length > SIZE_MAX - name - 2)
			return px_fail(error, PUBLISHER_CAPACITY,
				"Wine runner path is too long");
		char *candidate = (char *)malloc(length + name + 2);
		if (!candidate)
			return px_fail(error, PUBLISHER_MEMORY,
				"Wine runner path allocation failed");
		memcpy(candidate, path, length);
		size_t offset = length;
		if (offset)
			candidate[offset++] = '/';
		memcpy(candidate + offset, runner, name + 1);
		struct stat info;
		int found = !stat(candidate, &info) && S_ISREG(info.st_mode) &&
			!access(candidate, X_OK);
		publisher_status status = found ? px_absolute(candidate, out,
			error) : PUBLISHER_NOT_FOUND;
		free(candidate);
		if (found)
			return status;
		if (!path[length])
			return px_fail(error, PUBLISHER_NOT_FOUND,
				"Cannot find the configured Wine runner");
		path += length + 1;
	}
}

static publisher_status spawn_error(int code, publisher_error *error)
{
	char message[256];
	snprintf(message, sizeof(message), "Cannot start the game: %s",
		strerror(code));
	publisher_status status = px_fail(error, PUBLISHER_IO, message);
	if (error)
		error->native_code = code;
	return status;
}

static publisher_status allow_execute(int descriptor, publisher_error *error)
{
	struct stat info;
	if (fstat(descriptor, &info))
		return spawn_error(errno, error);
	if (info.st_mode & S_IXUSR)
		return PUBLISHER_OK;
	if (info.st_nlink != 1)
		return px_fail(error, PUBLISHER_CONFLICT,
			"Cannot enable execution on a hard-linked entrypoint");
	if (fchmod(descriptor, (info.st_mode & 07777) | S_IXUSR))
		return spawn_error(errno, error);
	return PUBLISHER_OK;
}

static int exec_detached(int directory, int file, const char *runner,
	const char *const *arguments)
{
	if (setsid() < 0)
		return errno;
	pid_t child = fork();
	if (child < 0)
		return errno;
	if (child > 0)
		_exit(0);
	if (fchdir(directory))
		return errno;
	char *const *argv = const_cast<char *const *>(arguments);
	if (runner) {
		execve(runner, argv, environ);
	} else {
		fexecve(file, argv, environ);
		/* A script interpreter needs a descriptor across exec. */
		if (errno == ENOENT) {
			int script = fcntl(file, F_DUPFD, 3);
			if (script >= 0)
				fexecve(script, argv, environ);
		}
	}
	return errno;
}

static publisher_status spawn_posix(int directory, int executable,
	const char *runner, const char *const *arguments,
	publisher_error *error)
{
	int report[2];
#ifdef __linux__
	if (pipe2(report, O_CLOEXEC))
		return spawn_error(errno, error);
#else
	if (pipe(report))
		return spawn_error(errno, error);
	if (fcntl(report[0], F_SETFD, FD_CLOEXEC) ||
	    fcntl(report[1], F_SETFD, FD_CLOEXEC)) {
		int code = errno;
		close(report[0]);
		close(report[1]);
		return spawn_error(code, error);
	}
#endif
	pid_t child = fork();
	if (!child) {
		close(report[0]);
		int code = exec_detached(directory, executable, runner,
			arguments);
		ssize_t sent;
		do {
			sent = write(report[1], &code, sizeof(code));
		} while (sent < 0 && errno == EINTR);
		_exit(1);
	}
	int code = errno;
	close(report[1]);
	if (child < 0) {
		close(report[0]);
		return spawn_error(code, error);
	}
	ssize_t length;
	do {
		length = read(report[0], &code, sizeof(code));
	} while (length < 0 && errno == EINTR);
	int read_error = errno;
	close(report[0]);
	int exit_status;
	pid_t finished;
	do {
		finished = waitpid(child, &exit_status, 0);
	} while (finished < 0 && errno == EINTR);
	if (length == sizeof(code))
		return spawn_error(code, error);
	if (length < 0)
		return spawn_error(read_error, error);
	if (finished < 0)
		return spawn_error(errno, error);
	if (length || !WIFEXITED(exit_status) || WEXITSTATUS(exit_status))
		return spawn_error(EIO, error);
	return PUBLISHER_OK;
}

publisher_status pl_spawn(pl_fs *root, const char *, FILE *verified,
	const char *const *arguments, const char *wine_runner,
	publisher_error *error)
{
	int descriptor = fileno(verified);
	char *runner = NULL;
	publisher_status status = wine_runner ?
		find_runner(wine_runner, &runner, error) :
		allow_execute(descriptor, error);
	if (status == PUBLISHER_OK)
		status = spawn_posix(pl_fs_descriptor(root), descriptor, runner,
			arguments, error);
	free(runner);
	return status;
}

#endif
