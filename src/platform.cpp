#include "internal.h"
#include "low_level.hpp"
#include "util.h"

#include <curl/curl.h>
#include <mbedtls/sha256.h>
#include <zlib-ng.h>
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#include <wchar.h>
#define px_fileno _fileno
#define px_seek _fseeki64
#else
#include <dirent.h>
#include <fcntl.h>
#ifndef PUBLISHER_SHARED
#include <pthread.h>
#endif
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/types.h>
#include <unistd.h>
#define px_fileno fileno
#define px_seek fseeko
#endif

publisher_status px_fail(
	publisher_error *error, publisher_status status, const char *message)
{
	if (error) {
		memset(error, 0, sizeof(*error));
		error->status = status;
		snprintf(error->message, sizeof(error->message), "%s",
			message ? message : "Operation failed");
	}
	return status;
}

void px_clear(publisher_error *error)
{
	if (error)
		memset(error, 0, sizeof(*error));
}

size_t px_utf8_prefix(const char *text, size_t limit)
{
	if (!text)
		return 0;
	size_t used = 0;
	while (used < limit && text[used]) {
		unsigned char first = (unsigned char)text[used];
		size_t length = first < 0x80 ? 1 :
			first >= 0xc2 && first <= 0xdf ? 2 :
			first >= 0xe0 && first <= 0xef ? 3 :
			first >= 0xf0 && first <= 0xf4 ? 4 : 0;
		if (!length || length > limit - used)
			break;
		int valid = 1;
		for (size_t i = 1; i < length; ++i) {
			unsigned char next = (unsigned char)text[used + i];
			if ((next & 0xc0) != 0x80) {
				valid = 0;
				break;
			}
		}
		unsigned char second = length > 1 ?
			(unsigned char)text[used + 1] : 0;
		if (!valid || (first == 0xe0 && second < 0xa0) ||
			(first == 0xed && second >= 0xa0) ||
			(first == 0xf0 && second < 0x90) ||
			(first == 0xf4 && second >= 0x90))
			break;
		used += length;
	}
	return used;
}

static size_t diagnostic_append(char *out, size_t capacity, size_t used,
	const char *text, size_t length)
{
	if (length > capacity - used - 1)
		length = capacity - used - 1;
	length = px_utf8_prefix(text, length);
	memcpy(out + used, text, length);
	for (size_t i = 0; i < length; ++i) {
		unsigned char byte = (unsigned char)out[used + i];
		if (byte < 0x20 || byte == 0x7f)
			out[used + i] = '?';
	}
	out[used + length] = 0;
	return used + length;
}

void px_diagnostic_location(const char *location, char out[193])
{
	out[0] = 0;
	if (!location)
		return;
	const char *scheme = strstr(location, "://");
	if (!scheme) {
		diagnostic_append(out, 193, 0, location, strlen(location));
		return;
	}
	const char *authority = scheme + 3;
	const char *end = authority + strcspn(authority, "?#");
	const char *authority_end = authority;
	while (authority_end < end && *authority_end != '/')
		++authority_end;
	const char *host = authority;
	for (const char *p = authority; p < authority_end; ++p) {
		if (*p == '@')
			host = p + 1;
	}
	size_t used = diagnostic_append(out, 193, 0, location,
		(size_t)(authority - location));
	diagnostic_append(out, 193, used, host, (size_t)(end - host));
}

static thread_local publisher_logger logger;

publisher_logger publisher_set_thread_logger(publisher_logger next)
{
	publisher_logger previous = logger;
	logger = next;
	return previous;
}

bool px_logging()
{
	return logger.write != NULL;
}

void px_deliver(const publisher_diagnostic *event)
{
	if (!px_logging())
		return;
	int saved = errno;
#ifdef _WIN32
	DWORD last = GetLastError();
#endif
	publisher_logger active = publisher_set_thread_logger({});
	active.write(event, active.state);
	publisher_set_thread_logger(active);
	errno = saved;
#ifdef _WIN32
	SetLastError(last);
#endif
}

void px_log(const char *level, const char *operation, const char *reason,
	publisher_status status, const char *location, const char *domain,
	int code, long http, const char *resource, const char *version,
	size_t repositories)
{
	if (!px_logging())
		return;
	publisher_diagnostic event = {};
	event.level = level;
	event.operation = operation;
	event.reason = reason;
	event.domain = domain;
	event.status = status;
	event.native_code = code;
	event.http_status = http;
	event.repositories = repositories;
	px_diagnostic_location(location, event.location);
	px_diagnostic_location(resource, event.resource);
	if (version)
		memcpy(event.version, version,
			px_utf8_prefix(version, sizeof(event.version) - 1));
	px_deliver(&event);
}

void px_error_context(publisher_error *error, const char *operation,
	const char *location)
{
	if (!error)
		return;
	char cause[sizeof(error->message)];
	memcpy(cause, error->message, sizeof(cause));
	cause[sizeof(cause) - 1] = 0;
	char safe[193];
	px_diagnostic_location(location, safe);
	size_t operation_size = px_utf8_prefix(operation, 64);
	size_t location_size = strlen(safe);
	size_t cause_size = sizeof(error->message) -
		operation_size - location_size - 6;
	cause_size = px_utf8_prefix(cause, cause_size);
	snprintf(error->message, sizeof(error->message),
		"%.*s '%s': %.*s", (int)operation_size,
		operation ? operation : "", safe, (int)cause_size, cause);
}

publisher_status px_progress(publisher_progress_fn callback, void *state,
	const char *phase, const char *path, uint64_t completed,
	uint64_t total, publisher_error *error)
{
	publisher_progress event = {phase, path, completed, total};
	if (!callback || callback(&event, state))
		return PUBLISHER_OK;
	px_fail(error, PUBLISHER_CANCELLED, "Operation cancelled");
	px_error_context(error, phase, path);
	return PUBLISHER_CANCELLED;
}

void px_log_file(publisher_status status, const char *operation,
	const char *path, int code, bool win32)
{
	if (!px_logging())
		return;
	const char *reason = "io_failed";
#ifdef _WIN32
	if (win32) {
		if (code == ERROR_ACCESS_DENIED ||
		    code == ERROR_PRIVILEGE_NOT_HELD)
			reason = "permission_denied";
		else if (code == ERROR_DISK_FULL ||
			 code == ERROR_HANDLE_DISK_FULL)
			reason = "disk_full";
		else if (code == ERROR_SHARING_VIOLATION)
			reason = "sharing_violation";
	} else
#endif
	{
		if (code == EACCES || code == EPERM)
			reason = "permission_denied";
		else if (code == ENOSPC)
			reason = "disk_full";
#ifdef EDQUOT
		else if (code == EDQUOT)
			reason = "quota_exceeded";
#endif
	}
	if (status == PUBLISHER_NOT_FOUND)
		reason = "not_found";
	else if (status == PUBLISHER_CONFLICT)
		reason = "conflict";
	px_log(status == PUBLISHER_IO ? "error" : "debug", "filesystem",
		reason, status, path, win32 ? "win32" : "errno", code, 0,
		operation);
}

static publisher_status native_error(publisher_error *error,
	const char *operation, const char *path, int code)
{
	publisher_status status =
		code == ENOENT
			? PUBLISHER_NOT_FOUND
			: (code == EEXIST || code == ELOOP || code == ENOTDIR
					  ? PUBLISHER_CONFLICT
					  : PUBLISHER_IO);
	px_log_file(status, operation, path, code);
	px_fail(error, status, strerror(code));
	if (error)
		error->native_code = code;
	px_error_context(error, operation, path);
	return status;
}

char *px_strdup(const char *text)
{
	if (!text)
		return NULL;
	size_t size = strlen(text) + 1;
	char *copy = (char *)malloc(size);
	if (copy)
		memcpy(copy, text, size);
	return copy;
}

char *px_join(const char *left, const char *right)
{
	if (!left || !right)
		return NULL;
	size_t a = strlen(left), b = strlen(right);
	if (a > SIZE_MAX - b - 2)
		return NULL;
	char *joined = (char *)malloc(a + b + 2);
	if (!joined)
		return NULL;
	memcpy(joined, left, a);
	const char *separators = "/";
#ifdef _WIN32
	separators = "/\\";
#endif
	if (a && !strchr(separators, left[a - 1]))
		joined[a++] = '/';
	memcpy(joined + a, right, b + 1);
	return joined;
}

#ifdef _WIN32
static wchar_t *wide(const char *text)
{
	if (!text)
		return NULL;
	int count = MultiByteToWideChar(
		CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
	if (!count)
		return NULL;
	wchar_t *result = (wchar_t *)malloc((size_t)count * sizeof(*result));
	if (result && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text,
			      -1, result, count)) {
		free(result);
		result = NULL;
	}
	return result;
}

static wchar_t *wide_absolute(const char *path)
{
	wchar_t *input = wide(path);
	if (!input)
		return NULL;
	DWORD count = GetFullPathNameW(input, 0, NULL, NULL);
	wchar_t *full =
		count ? (wchar_t *)malloc((size_t)count * sizeof(*full)) : NULL;
	DWORD length = full ? GetFullPathNameW(input, count, full, NULL) : 0;
	free(input);
	if (!length || length >= count) {
		free(full);
		return NULL;
	}
	return full;
}

/* Normalize before disabling Win32 parsing; expose ordinary UTF-8 paths. */
static wchar_t *wide_path(const char *path)
{
	wchar_t *full = wide_absolute(path);
	if (!full)
		return NULL;
	for (wchar_t *at = full; *at; ++at)
		if (*at == L'/')
			*at = L'\\';
	if (!wcsncmp(full, L"\\\\?\\", 4) ||
		!wcsncmp(full, L"\\\\.\\", 4))
		return full;
	int unc = full[0] == L'\\' && full[1] == L'\\';
	size_t length = wcslen(full), skip = unc ? 2 : 0;
	size_t prefix = unc ? 8 : 4;
	if (length > SIZE_MAX / sizeof(*full) - prefix - 1) {
		free(full);
		return NULL;
	}
	wchar_t *out = (wchar_t *)malloc(
		(length - skip + prefix + 1) * sizeof(*out));
	if (out) {
		memcpy(out, unc ? L"\\\\?\\UNC\\" : L"\\\\?\\",
			prefix * sizeof(*out));
		memcpy(out + prefix, full + skip,
			(length - skip + 1) * sizeof(*out));
	}
	free(full);
	return out;
}

static char *utf8(const wchar_t *text)
{
	int count = WideCharToMultiByte(
		CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
	if (!count)
		return NULL;
	char *result = (char *)malloc((size_t)count);
	if (result && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text,
			      -1, result, count, NULL, NULL)) {
		free(result);
		result = NULL;
	}
	return result;
}

typedef wchar_t *(__cdecl *wine_dos_path_fn)(const char *);

static wine_dos_path_fn wine_dos_path(void)
{
	FARPROC symbol = GetProcAddress(GetModuleHandleW(L"kernel32.dll"),
		"wine_get_dos_file_name");
	wine_dos_path_fn convert;
	static_assert(sizeof(convert) == sizeof(symbol));
	memcpy(&convert, &symbol, sizeof(convert));
	return convert;
}

bool px_wine_host_paths(void)
{
	return wine_dos_path() != NULL;
}

publisher_status px_wine_host_path(const char *path, char **out,
	publisher_error *error)
{
	*out = NULL;
	if (path[0] != '/' || path[1] == '/')
		return PUBLISHER_OK;
	auto convert = wine_dos_path();
	if (!convert)
		return PUBLISHER_OK;
	wchar_t *mapped = convert(path);
	if (!mapped)
		return px_fail(error, PUBLISHER_IO,
			"Wine cannot map the saved repository path");
	*out = utf8(mapped);
	HeapFree(GetProcessHeap(), 0, mapped);
	if (!*out)
		return px_fail(error, PUBLISHER_MEMORY, "Path allocation failed");
	for (char *p = *out; *p; ++p)
		if (*p == '\\')
			*p = '/';
	return PUBLISHER_OK;
}

static publisher_status wine_resolve_host_alias(wchar_t **path,
	publisher_error *error)
{
	auto to_dos = wine_dos_path();
	if (!to_dos)
		return PUBLISHER_OK;
	FARPROC symbol = GetProcAddress(GetModuleHandleW(L"kernel32.dll"),
		"wine_get_unix_file_name");
	char *(__cdecl *to_unix)(const wchar_t *);
	static_assert(sizeof(to_unix) == sizeof(symbol));
	memcpy(&to_unix, &symbol, sizeof(to_unix));
	char *host = to_unix ? to_unix(*path) : NULL;
	if (!host)
		return PUBLISHER_OK;
	wchar_t *dos = to_dos(host);
	HeapFree(GetProcessHeap(), 0, host);
	if (!dos)
		return px_fail(error, PUBLISHER_IO,
			"Wine cannot map the resolved directory path");
	char *text = utf8(dos);
	HeapFree(GetProcessHeap(), 0, dos);
	wchar_t *resolved = text ? wide_path(text) : NULL;
	free(text);
	if (!resolved)
		return px_fail(error, PUBLISHER_MEMORY, "Path allocation failed");
	free(*path);
	*path = resolved;
	return PUBLISHER_OK;
}
#endif
static char *absolute_path(const char *path)
{
	if (!path || !*path)
		return NULL;
#ifdef _WIN32
	wchar_t *full = wide_absolute(path);
	char *out = full ? utf8(full) : NULL;
	free(full);
	if (out)
		for (char *p = out; *p; ++p)
			if (*p == '\\')
				*p = '/';
	return out;
#else
	char *input;
	if (*path == '/') {
		input = px_strdup(path);
	} else {
		char *cwd = getcwd(NULL, 0);
		input = cwd ? px_join(cwd, path) : NULL;
		free(cwd);
	}
	if (!input)
		return NULL;
	char *out = (char *)malloc(strlen(input) + 2);
	if (!out) {
		free(input);
		return NULL;
	}
	size_t used = 1;
	out[0] = '/';
	char *cursor = input;
	while (*cursor) {
		while (*cursor == '/')
			++cursor;
		char *start = cursor;
		while (*cursor && *cursor != '/')
			++cursor;
		size_t count = (size_t)(cursor - start);
		if (!count || (count == 1 && *start == '.'))
			continue;
		if (count == 2 && start[0] == '.' && start[1] == '.') {
			while (used > 1 && out[used - 1] != '/')
				--used;
			if (used > 1)
				--used;
			continue;
		}
		if (used > 1)
			out[used++] = '/';
		memcpy(out + used, start, count);
		used += count;
	}
	out[used] = 0;
	free(input);
	return out;
#endif
}

#ifdef _WIN32
/* Wine reports host mount boundaries as mount-point attributes without
 * Windows reparse data. Real junctions carry a reparse record. */
static bool wine_mount_boundary(const wchar_t *path)
{
	if (!px_wine_host_paths())
		return false;
	HANDLE directory = CreateFileW(path, FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
		OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS |
		FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	if (directory == INVALID_HANDLE_VALUE)
		return false;
	FILE_ATTRIBUTE_TAG_INFO info;
	bool mount = GetFileInformationByHandleEx(directory, FileAttributeTagInfo,
		&info, sizeof(info)) && info.ReparseTag == IO_REPARSE_TAG_MOUNT_POINT;
	if (mount) {
		unsigned char data[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
		DWORD size;
		mount = !DeviceIoControl(directory, FSCTL_GET_REPARSE_POINT,
			NULL, 0, data, sizeof(data), &size, NULL) &&
			GetLastError() == ERROR_NOT_A_REPARSE_POINT;
	}
	CloseHandle(directory);
	return mount;
}
#endif

static publisher_status check_path(
	const char *path, int directory, int create, publisher_error *error)
{
	char *absolute = absolute_path(path);
	if (!absolute)
		return px_fail(error, PUBLISHER_INVALID, "Invalid native path");
	size_t length = strlen(absolute);
	if (!directory && path[strlen(path) - 1] == '/') {
		free(absolute);
		return px_fail(error, PUBLISHER_CONFLICT,
			"Source requires a regular file");
	}
	publisher_status status = PUBLISHER_OK;
	size_t first = 1;
#ifdef _WIN32
	if (!strncmp(absolute, "//", 2)) {
		const char *share = strchr(absolute + 2, '/');
		const char *end = share ? strchr(share + 1, '/') : NULL;
		first = end ? (size_t)(end - absolute) : length;
	}
#endif
	for (size_t i = first; i <= length; ++i) {
		if (absolute[i] && absolute[i] != '/')
			continue;
#ifdef _WIN32
		if (i == 2 && absolute[1] == ':')
			continue;
#endif
		char saved = absolute[i];
		absolute[i] = 0;
		int last = i == length;
#ifdef _WIN32
		wchar_t *name = wide_path(absolute);
		DWORD attributes = name ? GetFileAttributesW(name)
					: INVALID_FILE_ATTRIBUTES;
		DWORD code = GetLastError();
		int missing = code == ERROR_FILE_NOT_FOUND ||
			      code == ERROR_PATH_NOT_FOUND;
		if (attributes == INVALID_FILE_ATTRIBUTES && missing &&
			create && (!last || directory) && name) {
			if (CreateDirectoryW(name, NULL) ||
				GetLastError() == ERROR_ALREADY_EXISTS)
				attributes = GetFileAttributesW(name);
			code = GetLastError();
		}
		if (attributes == INVALID_FILE_ATTRIBUTES) {
			status = px_fail(error,
				code == ERROR_FILE_NOT_FOUND ||
						code == ERROR_PATH_NOT_FOUND
					? PUBLISHER_NOT_FOUND
					: PUBLISHER_IO,
				"Cannot inspect native path");
			px_log_file(status, "Inspect path", absolute, code,
				true);
			if (error)
				error->native_code = (int)code;
		} else if (((attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
			   !wine_mount_boundary(name)) ||
			   ((!last || directory) &&
				   !(attributes & FILE_ATTRIBUTE_DIRECTORY)) ||
			   (last && !directory &&
				   (attributes & FILE_ATTRIBUTE_DIRECTORY))) {
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Unsafe native path type");
		}
		free(name);
#else
		struct stat info;
		int result = lstat(absolute, &info);
		if (result && errno == ENOENT && create &&
			(!last || directory)) {
			if (mkdir(absolute, 0755) && errno != EEXIST) {
				status = native_error(error, "Create directory",
					absolute, errno);
			} else if (lstat(absolute, &info)) {
				status = native_error(error,
					"Inspect directory", absolute, errno);
			}
		} else if (result) {
			status = native_error(
				error, "Inspect path", absolute, errno);
		}
		if (status == PUBLISHER_OK &&
			(S_ISLNK(info.st_mode) ||
				((!last || directory) &&
					!S_ISDIR(info.st_mode)) ||
				(last && !directory && !S_ISREG(info.st_mode))))
			status = px_fail(error, PUBLISHER_CONFLICT,
				"Unsafe native path type");
#endif
		absolute[i] = saved;
		if (status != PUBLISHER_OK)
			break;
	}
	free(absolute);
	return status;
}

/* Lock a stable directory identity, not the pointer replaced by rename.
	* No lock files are added to a public release collection.
	*/
publisher_status px_lock_releases(const char *root, px_release_lock *lock,
	publisher_error *error)
{
	auto status = px_inspect(root, 1, error);
	if (status != PUBLISHER_OK)
		return status;
#ifdef _WIN32
	wchar_t *path = wide_path(root);
	if (!path)
		return px_fail(error, PUBLISHER_MEMORY,
			"Cannot allocate release collection path");
	HANDLE dir = CreateFileW(path, FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS |
		FILE_FLAG_OPEN_REPARSE_POINT, NULL);
	DWORD code = GetLastError();
	free(path);
	BY_HANDLE_FILE_INFORMATION info = {};
	if (dir == INVALID_HANDLE_VALUE)
		status = PUBLISHER_IO;
	else if (!GetFileInformationByHandle(dir, &info)) {
		code = GetLastError();
		status = PUBLISHER_IO;
	}
	if (dir != INVALID_HANDLE_VALUE)
		CloseHandle(dir);
	if (status == PUBLISHER_OK) {
		char key[96];
		snprintf(key, sizeof(key), "Global\\Publisher-%lu-%lu-%lu",
			info.dwVolumeSerialNumber, info.nFileIndexHigh,
			info.nFileIndexLow);
		SetLastError(ERROR_SUCCESS);
		HANDLE mutex = CreateMutexA(NULL, TRUE, key);
		code = GetLastError();
		if (!mutex)
			status = PUBLISHER_IO;
		else if (code == ERROR_ALREADY_EXISTS) {
			CloseHandle(mutex);
			status = PUBLISHER_BUSY;
		} else {
			lock->handle = (intptr_t)mutex;
		}
	}
	const char *domain = "win32";
#else
	int fd = open(root, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
	int code = errno;
	if (fd < 0)
		status = PUBLISHER_IO;
	else if (flock(fd, LOCK_EX | LOCK_NB)) {
		code = errno;
		close(fd);
		status = code == EWOULDBLOCK ? PUBLISHER_BUSY : PUBLISHER_IO;
	} else {
		lock->handle = fd;
	}
	const char *domain = "errno";
#endif
	if (status != PUBLISHER_OK) {
		px_log("error", "lock_releases", status == PUBLISHER_BUSY ?
			"busy" : "io_failed", status, root, domain, (int)code);
		px_fail(error, status, status == PUBLISHER_BUSY ?
			"Release collection is busy, retry after the writer" :
			"Cannot lock release collection");
		if (error)
			error->native_code = (int)code;
		return status;
	}
	lock->held = true;
	return PUBLISHER_OK;
}

void px_unlock_releases(px_release_lock *lock)
{
	if (!lock->held)
		return;
#ifdef _WIN32
	ReleaseMutex((HANDLE)lock->handle);
	CloseHandle((HANDLE)lock->handle);
#else
	close((int)lock->handle);
#endif
	lock->held = false;
}

publisher_status px_mkdirs(const char *path, publisher_error *error)
{
	px_clear(error);
	char *absolute = NULL;
	publisher_status status = px_absolute(path, &absolute, error);
	if (status == PUBLISHER_OK)
		status = check_path(absolute, 1, 1, error);
	free(absolute);
	return status;
}

publisher_status px_inspect(const char *path, int directory,
	publisher_error *error)
{
	char *absolute = NULL;
	publisher_status status = px_absolute(path, &absolute, error);
	if (status == PUBLISHER_OK)
		status = check_path(absolute, directory, 0, error);
	free(absolute);
	return status;
}

publisher_status px_absolute(const char *path, char **out,
	publisher_error *error)
{
	*out = NULL;
	if (!path || !*path)
		return px_fail(error, PUBLISHER_INVALID, "Invalid native path");
	char *input = px_strdup(path);
	if (!input)
		return px_fail(error, PUBLISHER_MEMORY,
			"Path allocation failed");
#ifdef _WIN32
	for (char *p = input; *p; ++p)
		if (*p == '\\')
			*p = '/';
#endif
	publisher_status status = PUBLISHER_OK;
	int traversal = !strncmp(input, "../", 3) || !strcmp(input, "..") ||
		strstr(input, "/../") || strstr(input, "/./") ||
		(strlen(input) >= 2 && !strcmp(input + strlen(input) - 2,
			"/.")) ||
		(strlen(input) >= 3 && !strcmp(input + strlen(input) - 3,
			"/.."));
	for (char *p = input; traversal && *p; ++p) {
		if (*p != '/' || !p[1] || p == input)
			continue;
#ifdef _WIN32
		if (p == input + 2 && input[1] == ':')
			continue;
		if (!strncmp(input, "//", 2)) {
			const char *share = strchr(input + 2, '/');
			const char *end = share ? strchr(share + 1, '/') : NULL;
			if (!end || p < end)
				continue;
		}
#endif
		*p = 0;
		status = check_path(input, 1, 0, error);
		*p = '/';
		if (status == PUBLISHER_NOT_FOUND) {
			const char *rest = p + 1;
			size_t remaining = strlen(rest);
			if (!strcmp(rest, "..") || !strncmp(rest, "../", 3) ||
				strstr(rest, "/../") || (remaining >= 3 &&
					!strcmp(rest + remaining - 3, "/..")))
				break;
			px_clear(error);
			status = PUBLISHER_OK;
		} else if (status != PUBLISHER_OK) {
			break;
		}
	}
	if (status == PUBLISHER_OK) {
		errno = 0;
		*out = absolute_path(input);
		if (!*out)
			status = errno && errno != ENOMEM
				? native_error(error, "Resolve path", input,
					errno)
				: px_fail(error, PUBLISHER_MEMORY,
					"Path allocation failed");
	}
	if (status == PUBLISHER_OK && (input[strlen(input) - 1] == '/' ||
		(strlen(input) >= 2 && !strcmp(input + strlen(input) - 2,
			"/."))) &&
		(*out)[strlen(*out) - 1] != '/') {
		size_t length = strlen(*out);
		char *with_slash = (char *)realloc(*out, length + 2);
		if (!with_slash) {
			free(*out);
			*out = NULL;
			status = px_fail(error, PUBLISHER_MEMORY,
				"Path allocation failed");
		} else {
			*out = with_slash;
			strcpy(*out + length, "/");
		}
	}
	free(input);
	return status;
}

#ifdef _WIN32
static publisher_status expand_native_aliases(const wchar_t *path,
	wchar_t **out, publisher_error *error)
{
	/* Final paths may retain 8.3 spellings; use actual entry names. */
	*out = NULL;
	if (wcslen(path) < 7)
		return px_fail(error, PUBLISHER_IO, "Invalid resolved path");
	size_t prefix = 7;
	if (!wcsncmp(path, L"\\\\?\\UNC\\", 8)) {
		const wchar_t *server = wcschr(path + 8, L'\\');
		const wchar_t *share =
			server ? wcschr(server + 1, L'\\') : NULL;
		prefix = share ? (size_t)(share - path) + 1 : wcslen(path);
	}
	size_t used = prefix, cursor = prefix;
	wchar_t *expanded = (wchar_t *)malloc((prefix + 1) * sizeof(*expanded));
	if (!expanded)
		return px_fail(error, PUBLISHER_MEMORY,
			"Native-path allocation failed");
	memcpy(expanded, path, prefix * sizeof(*expanded));
	expanded[prefix] = 0;
	publisher_status status = PUBLISHER_OK;
	while (path[cursor] && status == PUBLISHER_OK) {
		while (path[cursor] == L'\\')
			++cursor;
		size_t start = cursor;
		while (path[cursor] && path[cursor] != L'\\')
			++cursor;
		size_t count = cursor - start;
		if (!count)
			break;
		size_t slash = used && expanded[used - 1] != L'\\';
		if (used > SIZE_MAX / sizeof(*expanded) - count - slash - 1) {
			status = px_fail(error, PUBLISHER_MEMORY,
				"Native-path allocation overflow");
			break;
		}
		wchar_t *candidate = (wchar_t *)realloc(expanded,
			(used + slash + count + 1) * sizeof(*expanded));
		if (!candidate) {
			status = px_fail(error, PUBLISHER_MEMORY,
				"Native-path allocation failed");
			break;
		}
		expanded = candidate;
		if (slash)
			expanded[used++] = L'\\';
		memcpy(expanded + used, path + start,
			count * sizeof(*expanded));
		expanded[used + count] = 0;
		WIN32_FIND_DATAW found;
		HANDLE search = FindFirstFileW(expanded, &found);
		if (search == INVALID_HANDLE_VALUE) {
			DWORD code = GetLastError();
			status = px_fail(error, PUBLISHER_IO,
				"Cannot resolve native path aliases");
			if (error)
				error->native_code = (int)code;
			break;
		}
		FindClose(search);
		count = wcslen(found.cFileName);
		if (used > SIZE_MAX / sizeof(*expanded) - count - 1) {
			status = px_fail(error, PUBLISHER_MEMORY,
				"Native-path allocation overflow");
			break;
		}
		candidate = (wchar_t *)realloc(expanded,
			(used + count + 1) * sizeof(*expanded));
		if (!candidate) {
			status = px_fail(error, PUBLISHER_MEMORY,
				"Native-path allocation failed");
			break;
		}
		expanded = candidate;
		memcpy(expanded + used, found.cFileName,
			(count + 1) * sizeof(*expanded));
		used += count;
	}
	if (status == PUBLISHER_OK)
		*out = expanded;
	else
		free(expanded);
	return status;
}

static publisher_status final_native_path(const char *path, wchar_t **out,
	publisher_error *error, bool follow_host_links = false)
{
	*out = NULL;
	size_t size = strlen(path);
	if (size && (path[size - 1] == '/' || path[size - 1] == '\\')) {
		publisher_status status = px_inspect(path, 1, error);
		if (status != PUBLISHER_OK && status != PUBLISHER_NOT_FOUND)
			return status;
		if (status == PUBLISHER_NOT_FOUND)
			px_clear(error);
	}
	wchar_t *input = wide_path(path);
	if (!input)
		return px_fail(error, PUBLISHER_MEMORY,
			"Native-path allocation failed");
	size_t prefix = wcslen(input);
	wchar_t *candidate = (wchar_t *)malloc(
		(prefix + 1) * sizeof(*candidate));
	if (!candidate) {
		free(input);
		return px_fail(error, PUBLISHER_MEMORY,
			"Native-path allocation failed");
	}
	memcpy(candidate, input, (prefix + 1) * sizeof(*candidate));
	HANDLE file;
	DWORD code = 0;
	for (;;) {
		file = CreateFileW(candidate, FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
		if (file != INVALID_HANDLE_VALUE)
			break;
		code = GetLastError();
		if (code != ERROR_FILE_NOT_FOUND &&
			code != ERROR_PATH_NOT_FOUND)
			break;
		/* Resolve the existing ancestor before appending children.
		 * Keeping an unresolved short prefix can hide root overlap.
		 */
		wchar_t *slash = wcsrchr(candidate, L'\\');
		size_t parent = slash ? (size_t)(slash - candidate) : 0;
		if (parent == 6 && candidate[5] == L':')
			parent = 7;
		if (parent < 7 || parent >= prefix)
			break;
		prefix = parent;
		candidate[prefix] = 0;
	}
	free(candidate);
	if (file == INVALID_HANDLE_VALUE) {
		free(input);
		px_fail(error, PUBLISHER_IO, "Cannot inspect native path");
		if (error)
			error->native_code = (int)code;
		px_log_file(PUBLISHER_IO, "Resolve path", path, code, true);
		px_error_context(error, "Resolve path", path);
		return PUBLISHER_IO;
	}
	DWORD required = GetFinalPathNameByHandleW(file, NULL, 0,
		FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
	code = GetLastError();
	wchar_t *resolved = required && required < UINT32_MAX &&
		(size_t)required + 1 <= SIZE_MAX / sizeof(*resolved)
		? (wchar_t *)malloc(((size_t)required + 1) * sizeof(*resolved))
		: NULL;
	DWORD length = resolved ? GetFinalPathNameByHandleW(file, resolved,
		required + 1, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS) : 0;
	if (resolved && !length)
		code = GetLastError();
	CloseHandle(file);
	if (!resolved || !length || length > required) {
		free(input);
		free(resolved);
		publisher_status status = required && !resolved
			? PUBLISHER_MEMORY : PUBLISHER_IO;
		px_fail(error, status, "Cannot resolve native path");
		if (error)
			error->native_code = status == PUBLISHER_MEMORY
				? ERROR_NOT_ENOUGH_MEMORY : (int)code;
		px_error_context(error, "Resolve path", path);
		return status;
	}
	/* Wine's final DOS path can retain a host symlink. Resolve the existing
	 * prefix for a directory the caller explicitly chose. */
	publisher_status status = follow_host_links ?
		wine_resolve_host_alias(&resolved, error) : PUBLISHER_OK;
	if (status == PUBLISHER_OK)
		status = expand_native_aliases(resolved, out, error);
	free(resolved);
	const wchar_t *suffix = input + prefix;
	while (*suffix == L'\\')
		++suffix;
	if (status == PUBLISHER_OK && *suffix) {
		size_t base = wcslen(*out), tail = wcslen(suffix);
		size_t slash = base && (*out)[base - 1] != L'\\';
		if (base > SIZE_MAX / sizeof(**out) - tail - slash - 1) {
			status = px_fail(error, PUBLISHER_MEMORY,
				"Native-path allocation overflow");
		} else {
			wchar_t *joined = (wchar_t *)realloc(*out,
				(base + slash + tail + 1) * sizeof(*joined));
			if (!joined)
				status = px_fail(error, PUBLISHER_MEMORY,
					"Native-path allocation failed");
			else {
				*out = joined;
				if (slash)
					joined[base++] = L'\\';
				memcpy(joined + base, suffix,
					(tail + 1) * sizeof(*joined));
			}
		}
	}
	free(input);
	if (status != PUBLISHER_OK) {
		free(*out);
		*out = NULL;
	}
	return status;
}
#endif

publisher_status px_directory_path(const char *path, char **out,
	publisher_error *error)
{
	*out = NULL;
	if (!path || !*path)
		return px_fail(error, PUBLISHER_INVALID, "Invalid directory path");
#ifdef _WIN32
	char *absolute = absolute_path(path);
#else
	char *cwd = *path == '/' ? NULL : getcwd(NULL, 0);
	char *absolute = *path == '/' ? px_strdup(path) : px_join(cwd, path);
	free(cwd);
#endif
	if (!absolute)
		return px_fail(error, PUBLISHER_MEMORY, "Path allocation failed");
	size_t length = strlen(absolute);
	while (length > 1 && absolute[length - 1] == '/' &&
	       !(length == 3 && absolute[1] == ':'))
		absolute[--length] = 0;
	publisher_status status = PUBLISHER_OK;
#ifdef _WIN32
	wchar_t *native = NULL;
	status = final_native_path(absolute, &native, error, true);
	if (status == PUBLISHER_OK) {
		bool unc = !wcsncmp(native, L"\\\\?\\UNC\\", 8);
		if (unc)
			native[6] = L'\\';
		*out = utf8(native + (unc ? 6 : 4));
		for (char *p = *out; p && *p; ++p)
			if (*p == '\\')
				*p = '/';
	}
	free(native);
#else
	/* Resolve the existing ancestor of a workspace that may be new. */
	size_t prefix = length;
	char *resolved = NULL;
	while (!resolved) {
		char saved = absolute[prefix];
		absolute[prefix] = 0;
		resolved = realpath(absolute, NULL);
		int code = errno;
		absolute[prefix] = saved;
		if (resolved)
			break;
		if (code != ENOENT || prefix <= 1) {
			status = native_error(error, "Resolve directory", path, code);
			break;
		}
		while (prefix > 1 && absolute[--prefix] != '/')
			;
	}
	if (resolved) {
		const char *suffix = absolute + prefix;
		while (*suffix == '/')
			++suffix;
		if (*suffix) {
			char *joined = px_join(resolved, suffix);
			status = joined ? px_absolute(joined, out, error) :
				px_fail(error, PUBLISHER_MEMORY, "Path allocation failed");
			free(joined);
			free(resolved);
		} else {
			*out = resolved;
		}
	}
#endif
	free(absolute);
	if (status == PUBLISHER_OK && !*out)
		status = px_fail(error, PUBLISHER_MEMORY, "Path allocation failed");
	return status;
}

publisher_status px_relative_path(const char *path, const char *root,
	char **out, publisher_error *error)
{
	*out = NULL;
#ifdef _WIN32
	wchar_t *input = NULL, *base = NULL;
	publisher_status status = final_native_path(path, &input, error);
	if (status == PUBLISHER_OK)
		status = final_native_path(root, &base, error);
	if (status == PUBLISHER_OK) {
		size_t length = wcslen(base), size = wcslen(input);
		int comparison = CSTR_LESS_THAN;
		while (length && (base[length - 1] == L'\\' ||
			base[length - 1] == L'/'))
			--length;
		if (length > INT_MAX)
			status = px_fail(error, PUBLISHER_INVALID,
				"Native path exceeds Windows comparison range");
		else if (size >= length) {
			comparison = CompareStringOrdinal(input, (int)length,
				base, (int)length, TRUE);
			if (!comparison) {
				DWORD code = GetLastError();
				status = px_fail(error, PUBLISHER_IO,
					"Cannot compare native paths");
				if (error)
					error->native_code = (int)code;
			}
		}
		if (status == PUBLISHER_OK && comparison == CSTR_EQUAL &&
			(!input[length] || input[length] == L'\\' ||
				input[length] == L'/')) {
			const wchar_t *relative = input + length;
			while (*relative == L'\\' || *relative == L'/')
				++relative;
			*out = utf8(relative);
			if (!*out)
				status = px_fail(error, PUBLISHER_MEMORY,
					"Relative-path allocation failed");
			else
				for (char *at = *out; *at; ++at)
					if (*at == '\\')
						*at = '/';
		}
	}
	free(base);
	free(input);
	return status;
#else
	size_t length = strlen(root);
	for (size_t i = 0; i < length; ++i)
		if (!path[i] || path[i] != root[i])
			return PUBLISHER_OK;
	if (path[length] && path[length] != '/' &&
		(!length || root[length - 1] != '/'))
		return PUBLISHER_OK;
	const char *relative = path + length;
	while (*relative == '/')
		++relative;
	*out = px_strdup(relative);
	return *out ? PUBLISHER_OK : px_fail(error, PUBLISHER_MEMORY,
		"Relative-path allocation failed");
#endif
}

publisher_status px_observe_file(FILE *file, char observation[256],
	uint64_t *size, publisher_error *error)
{
	if (!file || !observation)
		return px_fail(
			error, PUBLISHER_INVALID, "Missing source stream");
#ifdef _WIN32
	HANDLE handle = (HANDLE)_get_osfhandle(px_fileno(file));
	BY_HANDLE_FILE_INFORMATION info;
	FILE_BASIC_INFO basic;
	if (!GetFileInformationByHandle(handle, &info) ||
		!GetFileInformationByHandleEx(
			handle, FileBasicInfo, &basic, sizeof(basic)) ||
		(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY |
						 FILE_ATTRIBUTE_REPARSE_POINT)))
		return px_fail(
			error, PUBLISHER_IO, "Cannot inspect regular source");
	uint64_t length =
		((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
	snprintf(observation, 256,
		"%lu:%lu:%lu:%" PRIu64 ":%" PRIu64 ":%" PRIu64,
		(unsigned long)info.dwVolumeSerialNumber,
		(unsigned long)info.nFileIndexHigh,
		(unsigned long)info.nFileIndexLow, length,
		(uint64_t)basic.LastWriteTime.QuadPart,
		(uint64_t)basic.ChangeTime.QuadPart);
#else
	struct stat info;
	if (fstat(px_fileno(file), &info))
		return native_error(error, "Inspect source", "", errno);
	if (!S_ISREG(info.st_mode) || info.st_size < 0)
		return px_fail(error, PUBLISHER_CONFLICT,
			"Source must be a regular file");
	uint64_t length = (uint64_t)info.st_size;
	snprintf(observation, 256,
		"%" PRIu64 ":%" PRIu64 ":%" PRIu64 ":%" PRId64 ":%ld:%" PRId64
		":%ld",
		(uint64_t)info.st_dev, (uint64_t)info.st_ino, length,
		(int64_t)info.st_mtim.tv_sec, info.st_mtim.tv_nsec,
		(int64_t)info.st_ctim.tv_sec, info.st_ctim.tv_nsec);
#endif
	if (size)
		*size = length;
	return PUBLISHER_OK;
}

static publisher_status open_source(const char *path, FILE **out,
	char observation[256], uint64_t *size, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out || !path || !observation)
		return px_fail(error, PUBLISHER_INVALID, "Missing source path");
	publisher_status status = check_path(path, 0, 0, error);
	if (status != PUBLISHER_OK)
		return status;
#ifdef _WIN32
	wchar_t *name = wide_path(path);
	HANDLE handle = name ? CreateFileW(name, GENERIC_READ,
				       FILE_SHARE_READ | FILE_SHARE_WRITE |
					       FILE_SHARE_DELETE,
				       NULL, OPEN_EXISTING,
				       FILE_FLAG_OPEN_REPARSE_POINT |
					       FILE_FLAG_SEQUENTIAL_SCAN,
				       NULL)
			     : INVALID_HANDLE_VALUE;
	DWORD open_code = GetLastError();
	free(name);
	if (handle == INVALID_HANDLE_VALUE) {
		px_log_file(PUBLISHER_IO, "Open source", path, open_code, true);
		return px_fail(error, PUBLISHER_IO, "Cannot open source");
	}
	int descriptor =
		_open_osfhandle((intptr_t)handle, _O_RDONLY | _O_BINARY);
	if (descriptor < 0) {
		CloseHandle(handle);
		return native_error(error, "Open source", path, errno);
	}
	FILE *file = _fdopen(descriptor, "rb");
#else
	int descriptor =
		open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0)
		return native_error(error, "Open source", path, errno);
	FILE *file = fdopen(descriptor, "rb");
#endif
	if (!file) {
#ifdef _WIN32
		_close(descriptor);
#else
		close(descriptor);
#endif
		return native_error(error, "Open source stream", path, errno);
	}
	status = px_observe_file(file, observation, size, error);
	if (status == PUBLISHER_OK)
		*out = file;
	else
		fclose(file);
	return status;
}

publisher_status px_open_source(const char *path, FILE **out,
	char observation[256], uint64_t *size, publisher_error *error)
{
	if (out)
		*out = NULL;
	char *absolute = NULL;
	publisher_status status = px_absolute(path, &absolute, error);
	if (status == PUBLISHER_OK)
		status = open_source(absolute, out, observation, size, error);
	free(absolute);
	return status;
}

publisher_status px_source_stat(
	const char *path, char observation[256], publisher_error *error)
{
	px_clear(error);
	FILE *file = NULL;
	publisher_status status =
		px_open_source(path, &file, observation, NULL, error);
	if (file)
		fclose(file);
	return status;
}

#ifdef _WIN32
static const uint64_t unix_epoch_ticks = UINT64_C(116444736000000000);

static uint64_t filetime_ticks(FILETIME timestamp)
{
	return ((uint64_t)timestamp.dwHighDateTime << 32) |
		timestamp.dwLowDateTime;
}
#endif

int px_unix_time_ms(int64_t *milliseconds)
{
#ifdef __MINGW32__
	/* Older MinGW CRT headers omit timespec_get. */
	FILETIME now;
	GetSystemTimeAsFileTime(&now);
	uint64_t ticks = filetime_ticks(now);
	if (ticks < unix_epoch_ticks)
		return 0;
	*milliseconds = (int64_t)((ticks - unix_epoch_ticks) / 10000);
#else
	struct timespec now = {};
	if (timespec_get(&now, TIME_UTC) != TIME_UTC || now.tv_sec < 0 ||
		(uint64_t)now.tv_sec > (uint64_t)(INT64_MAX - 999) / 1000)
		return 0;
	*milliseconds = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
#endif
	return 1;
}

publisher_status px_file_mtime(const char *path, int64_t *seconds,
	uint32_t *nanoseconds, publisher_error *error)
{
	px_clear(error);
	if (seconds)
		*seconds = 0;
	if (nanoseconds)
		*nanoseconds = 0;
	if (!seconds || !nanoseconds)
		return px_fail(error, PUBLISHER_INVALID,
			"Modification time outputs are required");
	FILE *file = NULL;
	char observation[256];
	publisher_status status = px_open_source(path, &file, observation, NULL,
		error);
	if (status != PUBLISHER_OK)
		return status;
#ifdef _WIN32
	FILETIME modified;
	HANDLE handle = (HANDLE)_get_osfhandle(px_fileno(file));
	if (!GetFileTime(handle, NULL, NULL, &modified)) {
		DWORD code = GetLastError();
		status = px_fail(error, PUBLISHER_IO,
			"Cannot read native modification time");
		px_log_file(status, "Read timestamp", path, code, true);
		if (error)
			error->native_code = (int)code;
	} else {
		uint64_t ticks = filetime_ticks(modified);
		const uint64_t unit = UINT64_C(10000000);
		uint64_t elapsed = ticks >= unix_epoch_ticks
			? ticks - unix_epoch_ticks : unix_epoch_ticks - ticks;
		*seconds = (int64_t)(elapsed / unit);
		uint64_t remainder = elapsed % unit;
		if (ticks < unix_epoch_ticks) {
			*seconds = -*seconds;
			if (remainder) {
				--*seconds;
				remainder = unit - remainder;
			}
		}
		*nanoseconds = (uint32_t)(remainder * 100);
	}
#else
	struct stat info;
	if (fstat(px_fileno(file), &info))
		status = native_error(error, "Read modification time", path,
			errno);
	else {
		*seconds = (int64_t)info.st_mtim.tv_sec;
		*nanoseconds = (uint32_t)info.st_mtim.tv_nsec;
	}
#endif
	if (fclose(file) && status == PUBLISHER_OK)
		status = native_error(error, "Close timestamp input", path,
			errno);
	return status;
}

publisher_status px_hash(
	const void *data, size_t size, char out[65], publisher_error *error)
{
	if ((!data && size) || !out)
		return px_fail(error, PUBLISHER_INVALID, "Invalid hash input");
	unsigned char digest[32];
	if (mbedtls_sha256((const unsigned char *)data, size, digest, 0))
		return px_fail(error, PUBLISHER_IO, "SHA256 failed");
	px_hex_encode(digest, sizeof(digest), out);
	return PUBLISHER_OK;
}

publisher_status px_buffer_take(
	char *data, size_t size, publisher_buffer **out, publisher_error *error)
{
	if (out)
		*out = NULL;
	if (!out) {
		free(data);
		return px_fail(error, PUBLISHER_INVALID, "Missing output");
	}
	publisher_buffer *buffer =
		(publisher_buffer *)calloc(1, sizeof(*buffer));
	if (!buffer) {
		free(data);
		return px_fail(error, PUBLISHER_MEMORY, "Allocation failed");
	}
	buffer->data = (unsigned char *)data;
	buffer->size = size;
	*out = buffer;
	return PUBLISHER_OK;
}

static publisher_status parent_path(
	const char *path, char **out, publisher_error *error)
{
	publisher_status status = px_absolute(path, out, error);
	if (status != PUBLISHER_OK)
		return status;
	char *slash = strrchr(*out, '/');
	if (!slash || !slash[1]) {
		free(*out);
		*out = NULL;
		return px_fail(error, PUBLISHER_INVALID, "Invalid output leaf");
	}
	char *end = slash;
#ifdef _WIN32
	if (slash == *out + 2 && (*out)[1] == ':')
		++end;
#endif
	char saved = *end;
	*end = 0;
	status = px_mkdirs(**out ? *out : "/", error);
	*end = saved;
	if (status != PUBLISHER_OK) {
		free(*out);
		*out = NULL;
	}
	return status;
}

enum write_kind { WRITE_STREAM, WRITE_MEMORY };
struct write_source {
	write_kind kind;
	FILE *stream;
	const unsigned char *bytes;
	size_t size;
};
struct atomic_output {
	char *absolute;
	char *temporary;
	FILE *stream;
	int created;
};

static inline publisher_status prepare_output(const char *path, int replace,
	atomic_output *output, publisher_error *error)
{
	publisher_status status = parent_path(path, &output->absolute, error);
	if (status != PUBLISHER_OK)
		return status;
	status = px_inspect(output->absolute, 0, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		status = PUBLISHER_OK;
	} else if (status == PUBLISHER_OK && !replace) {
		status = px_fail(error, PUBLISHER_CONFLICT,
			"Output already exists");
	}
	if (status != PUBLISHER_OK)
		return status;
	size_t capacity = strlen(output->absolute) + 24;
	output->temporary = (char *)malloc(capacity);
	if (!output->temporary)
		return px_fail(error, PUBLISHER_MEMORY,
			"Temporary path allocation failed");
	snprintf(output->temporary, capacity, "%s.tmp-XXXXXX",
		output->absolute);
	return PUBLISHER_OK;
}

static inline publisher_status create_temporary(const char *path,
	atomic_output *output, publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
#ifdef _WIN32
	wchar_t *name = wide_path(output->temporary);
	if (!name || _wmktemp_s(name, wcslen(name) + 1)) {
		status = native_error(error, "Create temporary name",
			output->absolute, errno);
	} else {
		size_t wide_length = wcslen(name);
		size_t length = strlen(output->temporary);
		/* The generated suffix is ASCII in both UTF-8 and UTF-16. */
		for (size_t i = 0; i < 6; ++i)
			output->temporary[length - 6 + i] =
				(char)name[wide_length - 6 + i];
		int descriptor = -1;
		if (_wsopen_s(&descriptor, name,
				_O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY,
				_SH_DENYRW, _S_IREAD | _S_IWRITE)) {
			status = native_error(error, "Create temporary",
				output->absolute, errno);
		} else {
			output->created = 1;
			output->stream = _fdopen(descriptor, "wb");
			if (!output->stream)
				_close(descriptor);
		}
	}
	free(name);
#else
	int descriptor = mkstemp(output->temporary);
	if (descriptor >= 0) {
		output->created = 1;
		output->stream = fdopen(descriptor, "wb");
		if (!output->stream)
			close(descriptor);
	}
#endif
	if (!output->stream && status == PUBLISHER_OK)
		status = native_error(error, "Create output", path, errno);
	return status;
}

static inline publisher_status copy_output(const char *path,
	const write_source *source, FILE *output, uint64_t total,
	publisher_progress_fn progress, void *state, uint64_t *completed,
	publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	unsigned char bytes[PX_CHUNK_SIZE];
	while (status == PUBLISHER_OK) {
		size_t count;
		if (source->kind == WRITE_STREAM) {
			count = fread(bytes, 1, sizeof(bytes), source->stream);
		} else {
			count = source->size - (size_t)*completed;
			if (count > sizeof(bytes))
				count = sizeof(bytes);
			if (count)
				memcpy(bytes, source->bytes + *completed,
					count);
		}
		if (count && fwrite(bytes, 1, count, output) != count) {
			status = native_error(
				error, "Write output", path, errno);
			break;
		}
		*completed += count;
		status = px_progress(progress, state, "copy", path,
			*completed, total, error);
		if (count < sizeof(bytes)) {
			if (status == PUBLISHER_OK &&
				source->kind == WRITE_STREAM &&
				ferror(source->stream))
				status = native_error(error,
					"Read staged content", path, errno);
			break;
		}
	}
	return status;
}

static inline publisher_status publish_output(const char *path,
	const atomic_output *output, int replace, publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
#ifdef _WIN32
	wchar_t *from = wide_path(output->temporary);
	wchar_t *to = wide_path(output->absolute);
	if (!from || !to) {
		status = px_fail(error, PUBLISHER_MEMORY,
			"Output path allocation failed");
	} else if (!MoveFileExW(from, to,
		replace ? MOVEFILE_REPLACE_EXISTING : 0)) {
		DWORD code = GetLastError();
		status = px_fail(error, code == ERROR_ALREADY_EXISTS ||
			code == ERROR_FILE_EXISTS ? PUBLISHER_CONFLICT
			: PUBLISHER_IO,
			"Cannot publish completed output");
		if (error)
			error->native_code = (int)code;
		px_log_file(status, "Publish output", path, code, true);
		px_error_context(error, "Publish output", path);
	}
	free(from);
	free(to);
#else
	if (replace ? rename(output->temporary, output->absolute)
		    : link(output->temporary, output->absolute))
		status = native_error(error, "Publish output", path, errno);
#endif
	return status;
}

static inline void discard_output(atomic_output *output)
{
	if (output->created) {
#ifdef _WIN32
		wchar_t *name = wide_path(output->temporary);
		if (name)
			DeleteFileW(name);
		free(name);
#else
		unlink(output->temporary);
#endif
	}
	free(output->temporary);
	free(output->absolute);
}

static publisher_status write_atomic(const char *path,
	const write_source *source, int replace, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	if (!path || !source)
		return px_fail(error, PUBLISHER_INVALID, "Invalid write input");
	publisher_status status = px_progress(
		progress, state, "copy", path, 0, 0, error);
	if (status != PUBLISHER_OK)
		return status;
	if (source->kind == WRITE_STREAM &&
		px_seek(source->stream, 0, SEEK_SET))
		return native_error(
			error, "Rewind staged content", path, errno);
	char observation[256];
	uint64_t total = 0;
	if (source->kind == WRITE_STREAM)
		status = px_observe_file(source->stream, observation, &total,
			error);
	else
		total = source->size;
	if (status == PUBLISHER_OK)
		status = px_progress(
			progress, state, "copy", path, 0, total, error);
	if (status != PUBLISHER_OK)
		return status;
	atomic_output output = {};
	status = prepare_output(path, replace, &output, error);
	if (status == PUBLISHER_OK)
		status = create_temporary(path, &output, error);
	uint64_t completed = 0;
	if (status == PUBLISHER_OK)
		status = copy_output(path, source, output.stream, total,
			progress, state, &completed, error);
	if (output.stream && fclose(output.stream) && status == PUBLISHER_OK)
		status = native_error(error, "Close output", path, errno);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "copy", path,
			completed, total, error);
	if (status == PUBLISHER_OK)
		status = publish_output(path, &output, replace, error);
	discard_output(&output);
	return status;
}

publisher_status px_write_stream(const char *path, FILE *stream,
	int replace, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	if (!stream)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing source stream");
	write_source source = {WRITE_STREAM, stream, NULL, 0};
	return write_atomic(path, &source, replace, progress, state, error);
}

publisher_status px_write(const char *path, const void *data, size_t size,
	int replace, publisher_progress_fn progress, void *state,
	publisher_error *error)
{
	px_clear(error);
	if ((!data && size) || !path)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid output bytes");
	write_source source = {WRITE_MEMORY, NULL,
		(const unsigned char *)data, size};
	return write_atomic(path, &source, replace, progress, state, error);
}

static publisher_status remove_file(const char *path, publisher_error *error)
{
	px_clear(error);
	if (!path)
		return px_fail(
			error, PUBLISHER_INVALID, "Missing removal path");
	publisher_status status = px_inspect(path, 0, error);
	if (status == PUBLISHER_NOT_FOUND) {
		px_clear(error);
		return PUBLISHER_OK;
	}
	if (status != PUBLISHER_OK)
		return status;
#ifdef _WIN32
	wchar_t *name = wide_path(path);
	int removed = name && DeleteFileW(name);
	free(name);
	return removed ? PUBLISHER_OK
		       : px_fail(error, PUBLISHER_IO, "Cannot remove file");
#else
	return unlink(path) ? native_error(error, "Remove file", path, errno)
			    : PUBLISHER_OK;
#endif
}

publisher_status px_remove(const char *path, publisher_error *error)
{
	char *absolute = NULL;
	publisher_status status = px_absolute(path, &absolute, error);
	if (status == PUBLISHER_OK)
		status = remove_file(absolute, error);
	free(absolute);
	return status;
}


size_t publisher_strings_count(const publisher_strings *r)
{
	return r ? r->count : 0;
}

const char *const *publisher_strings_data(const publisher_strings *r)
{
	return r ? r->items : NULL;
}

void publisher_strings_free(publisher_strings **out)
{
	if (!out || !*out)
		return;
	publisher_strings *r = *out;
	for (size_t i = 0; i < r->count; ++i)
		free(r->items[i]);
	free(r->items);
	free(r);
	*out = NULL;
}

static publisher_status list_take(publisher_strings *out,
	size_t *capacity, char *name, publisher_error *error)
{
	if (out->count == *capacity) {
		size_t limit = SIZE_MAX / sizeof(*out->items);
		if (out->count == limit)
			return px_fail(error, PUBLISHER_MEMORY,
				"Too many directory entries");
		size_t grown = *capacity > limit / 2 ? limit
			: *capacity ? *capacity * 2 : 32;
		if (grown > limit)
			grown = limit;
		char **items = (char **)realloc(out->items,
			grown * sizeof(*items));
		if (!items)
			return px_fail(error, PUBLISHER_MEMORY,
				"Directory allocation failed");
		out->items = items;
		*capacity = grown;
	}
	out->items[out->count++] = name;
	return PUBLISHER_OK;
}

static publisher_status list_append(publisher_strings *out,
	size_t *capacity, const char *name, publisher_error *error)
{
	char *copy = px_strdup(name);
	if (!copy)
		return px_fail(error, PUBLISHER_MEMORY,
			"Entry allocation failed");
	publisher_status status = list_take(out, capacity, copy, error);
	if (status != PUBLISHER_OK)
		free(copy);
	return status;
}

static publisher_status list_directory(const char *path,
	publisher_strings **out, int missing_empty, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || !path)
		return px_fail(
			error, PUBLISHER_INVALID, "Invalid directory output");
	publisher_strings *result =
		(publisher_strings *)calloc(1, sizeof(*result));
	if (!result)
		return px_fail(
			error, PUBLISHER_MEMORY, "Directory allocation failed");
	publisher_status status = check_path(path, 1, 0, error);
	if (status == PUBLISHER_NOT_FOUND && missing_empty) {
		px_clear(error);
		*out = result;
		return PUBLISHER_OK;
	}
	size_t capacity = 0;
#ifdef _WIN32
	char *pattern = status == PUBLISHER_OK ? px_join(path, "*") : NULL;
	wchar_t *name = pattern ? wide_path(pattern) : NULL;
	if (status == PUBLISHER_OK && !name)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Directory pattern allocation failed");
	WIN32_FIND_DATAW entry;
	HANDLE directory = status == PUBLISHER_OK
		? FindFirstFileW(name, &entry) : INVALID_HANDLE_VALUE;
	DWORD code = GetLastError();
	free(name);
	free(pattern);
	if (directory != INVALID_HANDLE_VALUE) {
		do {
			if (entry.cFileName[0] == L'.' &&
				(!entry.cFileName[1] ||
					(entry.cFileName[1] == L'.' &&
						!entry.cFileName[2])))
				continue;
			char *text = utf8(entry.cFileName);
			if (!text) {
				status = px_fail(error, PUBLISHER_MEMORY,
					"Directory name allocation failed");
				break;
			}
			status = list_append(result, &capacity, text, error);
			free(text);
		} while (status == PUBLISHER_OK &&
			 FindNextFileW(directory, &entry));
		code = GetLastError();
		FindClose(directory);
		if (status == PUBLISHER_OK && code != ERROR_NO_MORE_FILES) {
			status = px_fail(error, PUBLISHER_IO,
				"Cannot finish listing directory");
			px_log_file(status, "List directory", path, code, true);
			if (error)
				error->native_code = (int)code;
		}
	} else if (status == PUBLISHER_OK && code != ERROR_FILE_NOT_FOUND &&
		   code != ERROR_NO_MORE_FILES) {
		status = px_fail(error, PUBLISHER_IO, "Cannot list directory");
		px_log_file(status, "List directory", path, code, true);
		if (error)
			error->native_code = (int)code;
	}
#else
	DIR *directory = status == PUBLISHER_OK ? opendir(path) : NULL;
	if (!directory && status == PUBLISHER_OK)
		status = native_error(error, "List directory", path, errno);
	if (directory) {
		for (;;) {
			errno = 0;
			struct dirent *entry = readdir(directory);
			if (!entry) {
				if (errno)
					status = native_error(error,
						"Read directory", path, errno);
				break;
			}
			if (!strcmp(entry->d_name, ".") ||
				!strcmp(entry->d_name, ".."))
				continue;
			status = list_append(result, &capacity, entry->d_name,
				error);
			if (status != PUBLISHER_OK)
				break;
		}
		closedir(directory);
	}
#endif
	if (status != PUBLISHER_OK) {
		publisher_strings_free(&result);
		return status;
	}
	if (result->count > 1)
		qsort(result->items, result->count, sizeof(*result->items),
			px_string_compare);
	*out = result;
	return PUBLISHER_OK;
}

publisher_status px_list(const char *path, publisher_strings **out,
	publisher_error *error)
{
	if (out)
		*out = NULL;
	char *absolute = NULL;
	publisher_status status = px_absolute(path, &absolute, error);
	if (status == PUBLISHER_OK)
		status = list_directory(absolute, out, 1, error);
	free(absolute);
	return status;
}

typedef publisher_status (*transfer_sink)(void *context,
	const unsigned char *bytes, size_t size);
struct transfer_range {
	uint64_t offset;
	uint64_t full_size;
	char request[48];
	char response[80];
	uint64_t *prefix_total;
	px_http_timing *timing;
};

struct transfer {
	transfer_sink sink;
	void *sink_state;
	uint64_t count;
	uint64_t limit;
	uint64_t total;
	publisher_progress_fn progress;
	void *state;
	const char *path;
	publisher_status status;
	zng_stream zstream;
	int encoded;
	int started;
	int finished;
	long response;
	const transfer_range *range;
	int range_match;
	bool metadata;
};

static int transfer_write(
	transfer *state, const unsigned char *bytes, size_t size)
{
	if (size > state->limit - state->count) {
		state->status = PUBLISHER_INTEGRITY;
		return 0;
	}
	state->status = state->sink(state->sink_state, bytes, size);
	if (state->status != PUBLISHER_OK)
		return 0;
	state->count += size;
	state->status = px_progress(state->progress, state->state,
		"transfer", state->path, state->count, state->total, NULL);
	return state->status == PUBLISHER_OK;
}

static int transfer_inflate(transfer *state, const unsigned char *bytes,
	size_t length, int window_bits)
{
	if (!state->started) {
		if (zng_inflateInit2(&state->zstream, window_bits) != Z_OK) {
			state->status = PUBLISHER_MEMORY;
			return 0;
		}
		state->started = 1;
	}
	if (length > UINT32_MAX) {
		state->status = PUBLISHER_INTEGRITY;
		return 0;
	}
	state->zstream.next_in = (unsigned char *)bytes;
	state->zstream.avail_in = (uint32_t)length;
	unsigned char output[PX_CHUNK_SIZE];
	do {
		state->zstream.next_out = output;
		state->zstream.avail_out = sizeof(output);
		int code = zng_inflate(&state->zstream, Z_NO_FLUSH);
		/* An empty-input probe may need another chunk. */
		if (code == Z_BUF_ERROR && !state->zstream.avail_in &&
		    state->zstream.avail_out == sizeof(output))
			break;
		if (code != Z_OK && code != Z_STREAM_END) {
			state->status = PUBLISHER_INTEGRITY;
			return 0;
		}
		size_t produced = sizeof(output) - state->zstream.avail_out;
		if (!transfer_write(state, output, produced))
			return 0;
		if (code == Z_STREAM_END) {
			state->finished = 1;
			if (state->zstream.avail_in) {
				state->status = PUBLISHER_INTEGRITY;
				return 0;
			}
			break;
		}
	} while (state->zstream.avail_in || !state->zstream.avail_out);
	return 1;
}

static size_t transfer_data(
	char *bytes, size_t size, size_t count, void *context)
{
	transfer *state = (transfer *)context;
	if (size && count > SIZE_MAX / size)
		return 0;
	size_t length = size * count;
	if (state->response &&
		(state->response < 200 || state->response >= 300))
		return length;
	if (state->range && (state->response != 206 ||
			state->range_match != 1 || state->encoded)) {
		state->status = PUBLISHER_INTEGRITY;
		return 0;
	}
	if (!state->encoded)
		return transfer_write(state, (unsigned char *)bytes, length)
			       ? length
			       : 0;
	if (state->finished || state->encoded < 0) {
		state->status = PUBLISHER_INTEGRITY;
		return 0;
	}
	return transfer_inflate(state, (const unsigned char *)bytes,
		length, 31) ? length : 0;
}

static int ascii_equal(const char *left, const char *right, size_t count)
{
	for (size_t i = 0; i < count; ++i) {
		unsigned char a = (unsigned char)left[i];
		unsigned char b = (unsigned char)right[i];
		if (a >= 'A' && a <= 'Z')
			a += 'a' - 'A';
		if (b >= 'A' && b <= 'Z')
			b += 'a' - 'A';
		if (a != b)
			return 0;
	}
	return 1;
}

static size_t header_value(const char *bytes, size_t *begin, size_t end)
{
	while (*begin < end && (bytes[*begin] == ' ' || bytes[*begin] == '\t'))
		++*begin;
	while (end > *begin && (bytes[end - 1] == '\r' ||
			bytes[end - 1] == '\n' || bytes[end - 1] == ' ' ||
			bytes[end - 1] == '\t'))
		--end;
	return end - *begin;
}

static size_t transfer_header(
	char *bytes, size_t size, size_t count, void *context)
{
	if (size && count > SIZE_MAX / size)
		return 0;
	size_t length = size * count;
	transfer *state = (transfer *)context;
	if (length >= 5 && !memcmp(bytes, "HTTP/", 5)) {
		state->encoded = 0;
		state->range_match = 0;
		if (state->range && state->range->prefix_total)
			*state->range->prefix_total = 0;
		state->response = 0;
		const char *space = (const char *)memchr(bytes, ' ', length);
		if (space && space + 3 < bytes + length && space[1] >= '0' &&
			space[1] <= '9' && space[2] >= '0' && space[2] <= '9' &&
			space[3] >= '0' && space[3] <= '9')
			state->response = (space[1] - '0') * 100 +
					  (space[2] - '0') * 10 + space[3] -
					  '0';
	}
	/* A full response to a prefix probe is also usable. */
	if (state->range && state->range->prefix_total &&
	    state->response == 200)
		state->range = NULL;
	if (length > 17 && ascii_equal(bytes, "Content-Encoding:", 17)) {
		size_t begin = 17;
		size_t value_size = header_value(bytes, &begin, length);
		state->encoded =
			value_size == 4 &&
					ascii_equal(bytes + begin, "gzip", 4)
				? 1
				: (value_size == 8 && ascii_equal(
							       bytes + begin,
							       "identity", 8)
						  ? 0
						  : -1);
	}
	if (state->range && length >= 14 &&
		ascii_equal(bytes, "Content-Range:", 14)) {
		size_t begin = 14;
		size_t value_size = header_value(bytes, &begin, length);
		const char *expected = state->range->response;
		if (state->range->prefix_total) {
			uint64_t total = 0;
			size_t slash = value_size;
			while (slash && bytes[begin + slash - 1] != '/')
				--slash;
			bool ok = slash && !state->range_match;
			for (size_t i = slash; ok && i < value_size; ++i) {
				unsigned digit = bytes[begin + i] - '0';
				ok = digit < 10 && total <=
					(UINT64_MAX - digit) / 10;
				total = total * 10 + digit;
			}
			*state->range->prefix_total = total;
			uint64_t size = state->range->full_size;
			if (total < size)
				size = total;
			char value[80];
			snprintf(value, sizeof(value),
				"bytes 0-%" PRIu64 "/%" PRIu64, size - 1,
				total);
			state->range_match = ok && size &&
				strlen(value) == value_size &&
				ascii_equal(bytes + begin, value, value_size)
				? 1 : -1;
			if (state->range_match == 1)
				state->limit = size;
			return length;
		}
		state->range_match = state->range_match == 0 &&
			value_size == strlen(expected) &&
			ascii_equal(bytes + begin, expected, value_size) ? 1 : -1;
	}
	return length;
}

static int transfer_progress(
	void *context, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
	transfer *state = (transfer *)context;
	if (state->status == PUBLISHER_OK)
		state->status = px_progress(state->progress, state->state,
			"transfer", state->path, state->count, state->total,
			NULL);
	return state->status != PUBLISHER_OK;
}

static int relative_path(const char *path)
{
	if (!path || !*path || *path == '/' || *path == '\\')
		return 0;
	const char *start = path;
	for (const char *p = path;; ++p) {
		if (*p == '\\' || *p == ':')
			return 0;
		if (*p && *p != '/')
			continue;
		size_t count = (size_t)(p - start);
		if (!count || (count == 1 && *start == '.') ||
			(count == 2 && start[0] == '.' && start[1] == '.'))
			return 0;
		if (!*p)
			return 1;
		start = p + 1;
	}
}

static inline void configure_http(CURL *curl, const char *path,
	transfer *transfer_state)
{
	curl_easy_setopt(curl, CURLOPT_URL, path);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "Publisher/0.1.0");
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, transfer_data);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, transfer_state);
	curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, transfer_header);
	curl_easy_setopt(curl, CURLOPT_HEADERDATA, transfer_state);
	curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, transfer_progress);
	curl_easy_setopt(curl, CURLOPT_XFERINFODATA, transfer_state);
	curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
	/* transfer_data validates and decodes the wire representation. */
	curl_easy_setopt(curl, CURLOPT_HTTP_CONTENT_DECODING, 0L);
	if (transfer_state->range) {
		curl_easy_setopt(curl, CURLOPT_RANGE,
			transfer_state->range->request);
		curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "identity");
	} else if (transfer_state->metadata) {
		curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "gzip");
	}
}

static const char *http_reason(publisher_status status, CURLcode code,
	long response)
{
	if (status == PUBLISHER_CANCELLED)
		return "cancelled";
	if (response && response / 100 != 2)
		return "http_status";
	if (status == PUBLISHER_INTEGRITY)
		return "invalid_response";
	if (status != PUBLISHER_NETWORK)
		return "transfer_failed";
	switch (code) {
	case CURLE_COULDNT_RESOLVE_PROXY:
	case CURLE_COULDNT_RESOLVE_HOST:
		return "dns_failed";
	case CURLE_OPERATION_TIMEDOUT:
		return "timeout";
	case CURLE_COULDNT_CONNECT:
		return "connection_failed";
	case CURLE_SSL_CONNECT_ERROR:
	case CURLE_PEER_FAILED_VERIFICATION:
	case CURLE_SSL_CACERT_BADFILE:
		return "tls_failed";
	default:
		return "transport_failed";
	}
}

static inline publisher_status http_result(transfer *transfer_state,
	CURLcode result, long response, const char *path, publisher_error *error)
{
	publisher_status status = PUBLISHER_OK;
	char message[128];
	if (transfer_state->status == PUBLISHER_CANCELLED) {
		status = px_fail(error, PUBLISHER_CANCELLED,
			"Transfer cancelled");
	} else if (response == 404 || response == 410) {
		snprintf(message, sizeof(message),
			"HTTP %ld: exact repository entry is missing",
			response);
		status = px_fail(error, PUBLISHER_NOT_FOUND, message);
	} else if (response && (response < 200 || response >= 300)) {
		snprintf(message, sizeof(message),
			"HTTP %ld: repository returned an unsuccessful "
			"status", response);
		status = px_fail(error, PUBLISHER_NETWORK, message);
	} else if (transfer_state->range && response == 200) {
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Host ignored the HTTP byte-range request "
			"(expected 206 Partial Content, got 200 OK).");
	} else if (transfer_state->status != PUBLISHER_OK) {
		status = px_fail(error, transfer_state->status,
			"Transfer cancelled, oversized, or invalid");
	} else if (transfer_state->range && response &&
		(response != 206 || transfer_state->range_match != 1 ||
		 transfer_state->encoded ||
		 transfer_state->count != transfer_state->limit)) {
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"HTTP response differs from the requested pack range");
	} else if (result != CURLE_OK) {
		status = px_fail(error, PUBLISHER_NETWORK,
			curl_easy_strerror(result));
	} else if (transfer_state->encoded && !transfer_state->finished) {
		status = px_fail(error, PUBLISHER_INTEGRITY,
			"Truncated or unsupported HTTP content "
			"encoding");
	}
	if (status != PUBLISHER_OK) {
		const char *level = status == PUBLISHER_NOT_FOUND ||
			status == PUBLISHER_CANCELLED ? "debug" : "error";
		px_log(level, "http", http_reason(status, result, response),
			status, path, "curl", (int)result, response);
	}
	if (error && status != PUBLISHER_OK) {
		error->native_code = (int)result;
		error->http_status = response;
	}
	return status;
}

#ifndef PUBLISHER_SHARED
#ifdef _WIN32
static void CALLBACK close_http_thread(void *value)
#else
static void close_http_thread(void *value)
#endif
{
	curl_easy_cleanup((CURL *)value);
}

static CURL *http_thread_handle()
{
#ifdef _WIN32
	static const DWORD slot = FlsAlloc(close_http_thread);
	if (slot == FLS_OUT_OF_INDEXES)
		return NULL;
	CURL *curl = (CURL *)FlsGetValue(slot);
#else
	struct http_key {
		pthread_key_t slot;
		bool available;
	};
	static const http_key key = [] {
		http_key result{};
		result.available = pthread_key_create(&result.slot,
			close_http_thread) == 0;
		return result;
	}();
	if (!key.available)
		return NULL;
	CURL *curl = (CURL *)pthread_getspecific(key.slot);
#endif
	if (curl)
		return curl;
	curl = curl_easy_init();
	if (!curl)
		return NULL;
#ifdef _WIN32
	bool saved = FlsSetValue(slot, curl) != 0;
#else
	bool saved = pthread_setspecific(key.slot, curl) == 0;
#endif
	if (saved)
		return curl;
	curl_easy_cleanup(curl);
	return NULL;
}
#endif

static CURLcode http_initialize()
{
	static const CURLcode initialized = curl_global_init(CURL_GLOBAL_DEFAULT);
	return initialized;
}

static inline publisher_status fetch_http(const char *path,
	transfer *transfer_state, char **effective_location,
	publisher_error *error)
{
	CURLcode initialized = http_initialize();
	CURL *cached = NULL;
#ifndef PUBLISHER_SHARED
	static thread_local bool borrowed;
	static const bool reuse = [] {
		const char *value = getenv("PUBLISHER_EXPERIMENT_REUSE_HTTP");
		return value && !strcmp(value, "1");
	}();
	if (initialized == CURLE_OK && reuse && !borrowed)
		cached = http_thread_handle();
#endif
	CURL *curl = cached ? cached :
		initialized == CURLE_OK ? curl_easy_init() : NULL;
	if (!curl) {
		publisher_status status = px_fail(error, PUBLISHER_NETWORK,
			"Cannot initialize HTTP transport");
		px_log("error", "http", "initialization_failed", status,
			path, "curl", (int)initialized);
		if (error)
			error->native_code = (int)initialized;
		return status;
	}
#ifndef PUBLISHER_SHARED
	if (cached)
		borrowed = true;
#endif
	configure_http(curl, path, transfer_state);
	CURLcode result = curl_easy_perform(curl);
	long response = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response);
	publisher_status status = http_result(transfer_state, result, response,
		path, error);
	if (status == PUBLISHER_OK && transfer_state->range &&
	    transfer_state->range->timing) {
		curl_off_t first = 0, total = 0;
		curl_easy_getinfo(curl, CURLINFO_STARTTRANSFER_TIME_T, &first);
		curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME_T, &total);
		if (first > 0 && total >= first)
			*transfer_state->range->timing = {
				(uint64_t)first, (uint64_t)(total - first)};
	}
	if (status == PUBLISHER_OK && effective_location) {
		char *url = NULL;
		CURLcode info = curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL,
			&url);
		if (info == CURLE_OK && url && *url &&
			!(*effective_location = px_strdup(url)))
			info = CURLE_OUT_OF_MEMORY;
		if (info == CURLE_OUT_OF_MEMORY)
			status = px_fail(error, PUBLISHER_MEMORY,
				"Document location allocation failed");
		else if (info != CURLE_OK || !url || !*url)
			status = px_fail(error, PUBLISHER_NETWORK,
				"Cannot determine effective document URL");
	}
	if (transfer_state->started)
		zng_inflateEnd(&transfer_state->zstream);
	if (cached) {
		/* Clear request options and callbacks. Keep cached connections. */
		curl_easy_reset(curl);
#ifndef PUBLISHER_SHARED
		borrowed = false;
#endif
	} else {
		curl_easy_cleanup(curl);
	}
	return status;
}

static inline publisher_status fetch_native(const char *path,
	transfer *transfer_state, publisher_error *error)
{
	FILE *input = NULL;
	char observation[256];
	uint64_t size;
	publisher_status status =
		px_open_source(path, &input, observation, &size, error);
	const transfer_range *range = transfer_state->range;
	if (status == PUBLISHER_OK) {
		if (range && (size != range->full_size ||
				px_seek(input, range->offset, SEEK_SET)))
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Local pack differs from the requested range");
		else if (!range && size > transfer_state->limit)
			status = px_fail(error, PUBLISHER_INTEGRITY,
				"Repository entry exceeds its size limit");
	}
	unsigned char bytes[PX_CHUNK_SIZE];
	while (status == PUBLISHER_OK) {
		size_t amount = sizeof(bytes);
		if (range) {
			uint64_t remaining = transfer_state->limit -
				transfer_state->count;
			if (!remaining)
				break;
			if (remaining < amount)
				amount = (size_t)remaining;
		}
		size_t count = fread(bytes, 1, amount, input);
		if (!transfer_write(transfer_state, bytes, count)) {
			status = px_fail(error, transfer_state->status,
				"Transfer cancelled or invalid");
			break;
		}
		if (count < amount) {
			if (ferror(input))
				status = native_error(error,
					"Read entry", path, errno);
			else if (range)
				status = px_fail(error, PUBLISHER_INTEGRITY,
					"Truncated local pack range");
			break;
		}
	}
	if (input)
		fclose(input);
	return status;
}

static publisher_status fetch(const char *root, const char *relative,
	transfer_sink sink, void *sink_state, uint64_t limit, uint64_t total,
	publisher_progress_fn progress, void *state, publisher_error *error,
	const transfer_range *range = NULL, bool metadata = false)
{
	if (!root || !*root || !sink || !relative_path(relative))
		return px_fail(
			error, PUBLISHER_INVALID, "Invalid repository path");
	publisher_status status = px_progress(
		progress, state, "transfer", relative, 0, total, error);
	if (status != PUBLISHER_OK)
		return status;
	char *path = px_join(root, relative);
	if (!path)
		return px_fail(
			error, PUBLISHER_MEMORY, "Path allocation failed");
	transfer transfer_state = {};
	transfer_state.sink = sink;
	transfer_state.sink_state = sink_state;
	transfer_state.limit = limit;
	transfer_state.total = total;
	transfer_state.progress = progress;
	transfer_state.state = state;
	transfer_state.path = relative;
	transfer_state.range = range;
	transfer_state.metadata = metadata;
	status = !strncmp(root, "https://", 8) || !strncmp(root, "http://", 7)
		? fetch_http(path, &transfer_state, NULL, error)
		: fetch_native(path, &transfer_state, error);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "transfer", relative,
			transfer_state.count, total, error);
	if (status != PUBLISHER_OK)
		px_error_context(error, "Read repository entry", path);
	free(path);
	return status;
}

static publisher_status stream_sink(void *context,
	const unsigned char *bytes, size_t size)
{
	if (!size || fwrite(bytes, 1, size, (FILE *)context) == size)
		return PUBLISHER_OK;
	px_log_file(PUBLISHER_IO, "Write transfer", NULL, errno);
	return PUBLISHER_IO;
}

struct px_http_range_reader {
	CURL *easy;
	CURLM *multi;
	char *path;
	char *relative;
	transfer_range range;
	transfer body;
	uint64_t target;
	size_t pending;
	bool paused;
	bool added;
	bool done;
	CURLcode result;
	long response;
	unsigned char tail[CURL_MAX_WRITE_SIZE];
};

static void init_transfer_range(transfer_range *range, uint64_t offset,
	uint64_t size, uint64_t full_size)
{
	range->offset = offset;
	range->full_size = full_size;
	uint64_t end = offset + size - 1;
	snprintf(range->request, sizeof(range->request),
		"%" PRIu64 "-%" PRIu64, offset, end);
	snprintf(range->response, sizeof(range->response),
		"bytes %" PRIu64 "-%" PRIu64 "/%" PRIu64,
		offset, end, full_size);
}

static size_t range_reader_data(char *data, size_t size, size_t count,
	void *opaque)
{
	auto *reader = (px_http_range_reader *)opaque;
	auto *body = &reader->body;
	if (size && count > SIZE_MAX / size)
		return 0;
	size_t length = size * count;
	if (body->response && (body->response < 200 || body->response >= 300))
		return length;
	if (body->response != 206 || body->range_match != 1 || body->encoded ||
	    length > sizeof(reader->tail) ||
	    length > body->limit - body->count) {
		body->status = PUBLISHER_INTEGRITY;
		return 0;
	}
	if (length && body->count == reader->target) {
		reader->paused = true;
		return CURL_WRITEFUNC_PAUSE;
	}
	uint64_t remaining = reader->target - body->count;
	size_t take = remaining < length ? (size_t)remaining : length;
	if (!transfer_write(body, (unsigned char *)data, take))
		return 0;
	reader->pending = length - take;
	if (reader->pending)
		memcpy(reader->tail, data + take, reader->pending);
	return length;
}

void px_http_range_close(px_http_range_reader **value)
{
	if (!value || !*value)
		return;
	auto *reader = *value;
	*value = NULL;
	if (reader->added)
		curl_multi_remove_handle(reader->multi, reader->easy);
	if (reader->easy)
		curl_easy_cleanup(reader->easy);
	if (reader->multi)
		curl_multi_cleanup(reader->multi);
	free(reader->path);
	free(reader->relative);
	free(reader);
}

publisher_status px_http_range_open(const char *root, const char *relative,
	uint64_t offset, uint64_t size, uint64_t full_size,
	px_http_range_reader **out, publisher_error *error)
{
	*out = NULL;
	if (!root || (strncmp(root, "http://", 7) &&
		     strncmp(root, "https://", 8)) || !relative_path(relative) ||
	    !size || full_size > INT64_MAX || offset > full_size ||
	    size > full_size - offset)
		return px_fail(error, PUBLISHER_INVALID, "Invalid HTTP range");
	auto *reader = (px_http_range_reader *)calloc(1,
		sizeof(px_http_range_reader));
	if (!reader)
		return px_fail(error, PUBLISHER_MEMORY, "Cannot allocate range");
	reader->path = px_join(root, relative);
	reader->relative = px_strdup(relative);
	if (!reader->path || !reader->relative) {
		px_http_range_close(&reader);
		return px_fail(error, PUBLISHER_MEMORY, "Cannot allocate URL");
	}
	if (http_initialize() == CURLE_OK) {
		reader->easy = curl_easy_init();
		reader->multi = curl_multi_init();
	}
	if (!reader->easy || !reader->multi) {
		px_http_range_close(&reader);
		return px_fail(error, PUBLISHER_NETWORK,
			"Cannot initialize HTTP range transport");
	}
	init_transfer_range(&reader->range, offset, size, full_size);
	auto *body = &reader->body;
	body->sink = stream_sink;
	body->limit = body->total = size;
	body->path = reader->relative;
	body->range = &reader->range;
	configure_http(reader->easy, reader->path, body);
	curl_easy_setopt(reader->easy, CURLOPT_WRITEFUNCTION, range_reader_data);
	curl_easy_setopt(reader->easy, CURLOPT_WRITEDATA, reader);
	CURLMcode code = curl_multi_add_handle(reader->multi, reader->easy);
	if (code != CURLM_OK) {
		px_http_range_close(&reader);
		return px_fail(error, PUBLISHER_NETWORK, curl_multi_strerror(code));
	}
	reader->added = true;
	*out = reader;
	return PUBLISHER_OK;
}

static publisher_status pump_http_range(px_http_range_reader *reader,
	publisher_error *error)
{
	auto *body = &reader->body;
	while (!reader->done && (body->count < reader->target ||
				 reader->target == body->limit)) {
		int active = 0;
		CURLMcode code = curl_multi_perform(reader->multi, &active);
		if (code == CURLM_OK && !active) {
			int left;
			auto *message = curl_multi_info_read(reader->multi, &left);
			if (!message || message->msg != CURLMSG_DONE)
				return px_fail(error, PUBLISHER_NETWORK,
					"HTTP range ended without a result");
			reader->done = true;
			reader->result = message->data.result;
			curl_easy_getinfo(reader->easy, CURLINFO_RESPONSE_CODE,
				&reader->response);
			break;
		}
		if (code == CURLM_OK && body->count == reader->target &&
		    reader->target < body->limit)
			break;
		if (code == CURLM_OK)
			code = curl_multi_poll(reader->multi, NULL, 0, 100, NULL);
		if (code != CURLM_OK)
			return px_fail(error, PUBLISHER_NETWORK,
				curl_multi_strerror(code));
	}
	/* libcurl can finish after handing off a tail for the next part. */
	if (reader->done && (reader->result != CURLE_OK ||
	    body->count != reader->target || reader->target == body->limit ||
	    reader->pending != body->limit - body->count))
		return http_result(body, reader->result, reader->response,
			reader->path, error);
	return PUBLISHER_OK;
}

publisher_status px_http_range_read(px_http_range_reader *reader,
	FILE *output, uint64_t size, publisher_progress_fn progress,
	void *state, publisher_error *error)
{
	if (!reader || !output || !size ||
	    size > reader->body.limit - reader->body.count)
		return px_fail(error, PUBLISHER_INVALID, "Invalid HTTP range read");
	auto *body = &reader->body;
	body->sink_state = output;
	body->progress = progress;
	body->state = state;
	reader->target = body->count + size;
	publisher_status status = PUBLISHER_OK;
	if (reader->pending) {
		size_t take = size < reader->pending ?
			(size_t)size : reader->pending;
		if (transfer_write(body, reader->tail, take)) {
			reader->pending -= take;
			memmove(reader->tail, reader->tail + take, reader->pending);
		} else {
			status = px_fail(error, body->status,
				"Cannot write HTTP range part");
		}
	}
	if (status == PUBLISHER_OK && body->count < reader->target &&
	    reader->paused) {
		reader->paused = false;
		CURLcode code = curl_easy_pause(reader->easy, CURLPAUSE_CONT);
		if (code != CURLE_OK)
			status = px_fail(error,
				body->status == PUBLISHER_OK ?
					PUBLISHER_NETWORK : body->status,
				curl_easy_strerror(code));
	}
	if (status == PUBLISHER_OK)
		status = pump_http_range(reader, error);
	if (status != PUBLISHER_OK)
		px_error_context(error, "Read repository entry", reader->path);
	body->sink_state = NULL;
	body->progress = NULL;
	body->state = NULL;
	return status;
}

publisher_status px_fetch_stream(const char *root, const char *relative,
	FILE *output, uint64_t limit, uint64_t total,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	if (!output)
		return px_fail(error, PUBLISHER_INVALID,
			"Missing output stream");
	return fetch(root, relative, stream_sink, output, limit, total,
		progress, state, error);
}

static publisher_status fetch_range(const char *root, const char *relative,
	transfer_sink sink, void *output, uint64_t offset, uint64_t size,
	uint64_t full_size,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	px_clear(error);
	if (!output || !size || full_size > INT64_MAX || offset > full_size ||
		size > full_size - offset)
		return px_fail(error, PUBLISHER_INVALID, "Invalid pack range");

	transfer_range range{};
	init_transfer_range(&range, offset, size, full_size);
	return fetch(root, relative, sink, output, size, size,
		progress, state, error, &range);
}

publisher_status px_fetch_range(const char *root, const char *relative,
	FILE *output, uint64_t offset, uint64_t size, uint64_t full_size,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	return fetch_range(root, relative, stream_sink, output, offset, size,
		full_size, progress, state, error);
}

static publisher_status range_memory_sink(void *context,
	const unsigned char *bytes, size_t size)
{
	auto &output = *static_cast<unsigned char **>(context);
	memcpy(output, bytes, size);
	output += size;
	return PUBLISHER_OK;
}

publisher_status px_fetch_range_into(const char *root, const char *relative,
	unsigned char *output, uint64_t offset, size_t size, uint64_t full_size,
	publisher_progress_fn progress, void *state, publisher_error *error)
{
	if (!output)
		return px_fail(error, PUBLISHER_INVALID, "Invalid pack range");
	return fetch_range(root, relative, range_memory_sink, &output, offset,
		size, full_size, progress, state, error);
}

struct memory_sink_state {
	char *bytes;
	size_t size;
	size_t capacity;
	size_t limit;
};
static publisher_status memory_sink(void *context,
	const unsigned char *bytes, size_t size)
{
	memory_sink_state *sink = (memory_sink_state *)context;
	if (size > sink->limit - sink->size)
		return PUBLISHER_INTEGRITY;
	size_t needed = sink->size + size + 1;
	if (needed > sink->capacity) {
		size_t capacity = sink->capacity ? sink->capacity : 4096;
		while (capacity < needed && capacity <= sink->limit / 2)
			capacity *= 2;
		if (capacity < needed || capacity > sink->limit + 1)
			capacity = needed;
		char *grown = (char *)realloc(sink->bytes, capacity);
		if (!grown)
			return PUBLISHER_MEMORY;
		sink->bytes = grown;
		sink->capacity = capacity;
	}
	if (size)
		memcpy(sink->bytes + sink->size, bytes, size);
	sink->size += size;
	sink->bytes[sink->size] = 0;
	return PUBLISHER_OK;
}

publisher_status px_binary_pack(unsigned char *bytes, size_t size,
	size_t header, publisher_buffer **out, publisher_error *error,
	bool dense)
{
	size_t savings = size / 100 + (size % 100 != 0);
	if (savings < 256)
		savings = 256;
	bytes[header - 1] = 0;
	if (size - header > savings) {
		size_t capacity = size - savings;
		auto *compressed = (unsigned char *)malloc(capacity);
		if (compressed) {
			size_t body = capacity - header;
			int code = zng_compress2(compressed + header, &body,
				bytes + header, size - header,
				dense ? Z_DEFAULT_COMPRESSION : Z_BEST_SPEED);
			if (code == Z_OK) {
				memcpy(compressed, bytes, header);
				compressed[header - 1] = 1;
				free(bytes);
				bytes = compressed;
				size = header + body;
			} else {
				free(compressed);
			}
		}
	}
	return px_buffer_take((char *)bytes, size, out, error);
}

publisher_status px_binary_unpack(const unsigned char *data, size_t size,
	size_t header, size_t limit, publisher_buffer **out,
	publisher_error *error)
{
	*out = NULL;
	if (size < header || size > limit || data[header - 1] > 1)
		return px_fail(error, PUBLISHER_INTEGRITY,
			"Invalid binary document header");
	if (!data[header - 1])
		return PUBLISHER_OK;
	memory_sink_state sink = {NULL, 0, 0, limit - header};
	transfer inflater = {};
	inflater.sink = memory_sink;
	inflater.sink_state = &sink;
	inflater.limit = sink.limit;
	int decoded = transfer_inflate(&inflater, data + header, size - header,
		15);
	if (inflater.started)
		zng_inflateEnd(&inflater.zstream);
	if (!decoded || !inflater.finished) {
		free(sink.bytes);
		publisher_status status = inflater.status == PUBLISHER_MEMORY
			? PUBLISHER_MEMORY : PUBLISHER_INTEGRITY;
		return px_fail(error, status,
			"Cannot expand binary document body");
	}
	return px_buffer_take(sink.bytes, sink.size, out, error);
}

static publisher_status read_file(const char *path, size_t limit,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	char **effective_location, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || !path || !*path || strstr(path, "://") || limit == SIZE_MAX)
		return px_fail(error, PUBLISHER_INVALID, "Invalid native file");
	char *absolute = NULL;
	publisher_status status = px_absolute(path, &absolute, error);
	memory_sink_state sink = {NULL, 0, 0, limit};
	transfer transfer_state = {};
	transfer_state.sink = memory_sink;
	transfer_state.sink_state = &sink;
	transfer_state.limit = limit;
	transfer_state.progress = progress;
	transfer_state.state = state;
	transfer_state.path = absolute;
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "transfer", absolute,
			0, 0, error);
	if (status == PUBLISHER_OK)
		status = fetch_native(absolute, &transfer_state, error);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "transfer", absolute,
			transfer_state.count, transfer_state.count, error);
	if (status != PUBLISHER_OK)
		px_error_context(error, "Read native file", absolute);
	if (status == PUBLISHER_OK && memory_sink(&sink, NULL, 0) !=
		PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Byte allocation failed");
	if (status == PUBLISHER_OK)
		status = px_buffer_take(sink.bytes, sink.size, out, error);
	else
		free(sink.bytes);
	if (status == PUBLISHER_OK && effective_location)
		*effective_location = absolute;
	else
		free(absolute);
	return status;
}

publisher_status px_read_file(const char *path, size_t limit,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	publisher_error *error)
{
	return read_file(path, limit, progress, state, out, NULL, error);
}

publisher_status px_fetch_prefix(const char *root, const char *relative,
	size_t size, size_t limit, publisher_buffer **out, uint64_t *total,
	publisher_progress_fn progress, void *state, publisher_error *error,
	px_http_timing *timing)
{
	transfer_range range{};
	init_transfer_range(&range, 0, size, size);
	range.prefix_total = total;
	range.timing = timing;
	*total = 0;
	memory_sink_state sink = {NULL, 0, 0, limit};
	auto status = fetch(root, relative, memory_sink, &sink, limit, 0,
		progress, state, error, &range);
	if (status != PUBLISHER_OK) {
		free(sink.bytes);
		return status;
	}
	if (!*total)
		*total = sink.size;
	return px_buffer_take(sink.bytes, sink.size, out, error);
}

publisher_status px_read_location(const char *root, const char *relative,
	size_t limit, publisher_progress_fn progress, void *state,
	publisher_buffer **out, publisher_error *error)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (!out || limit == SIZE_MAX)
		return px_fail(error, PUBLISHER_INVALID, "Invalid byte output");
	memory_sink_state sink = {NULL, 0, 0, limit};
	publisher_status status = fetch(root, relative, memory_sink, &sink,
		limit, 0, progress, state, error, NULL, true);
	if (status == PUBLISHER_OK && memory_sink(&sink, NULL, 0) !=
		PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Byte allocation failed");
	if (status == PUBLISHER_OK)
		return px_buffer_take(sink.bytes, sink.size, out, error);
	free(sink.bytes);
	return status;
}

publisher_status px_read_document(const char *location, size_t limit,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	char **effective_location, publisher_error *error, bool metadata)
{
	px_clear(error);
	if (out)
		*out = NULL;
	if (effective_location)
		*effective_location = NULL;
	if (!location || !*location || !out || limit == SIZE_MAX)
		return px_fail(error, PUBLISHER_INVALID,
			"Invalid document location");
	if (strncmp(location, "http://", 7) &&
		strncmp(location, "https://", 8))
		return read_file(location, limit, progress, state, out,
			effective_location, error);
	memory_sink_state sink = {NULL, 0, 0, limit};
	char *effective = NULL;
	transfer transfer_state = {};
	transfer_state.sink = memory_sink;
	transfer_state.sink_state = &sink;
	transfer_state.limit = limit;
	transfer_state.progress = progress;
	transfer_state.state = state;
	transfer_state.path = location;
	transfer_state.metadata = metadata;
	publisher_status status = px_progress(progress, state, "transfer",
		location, 0, 0, error);
	if (status == PUBLISHER_OK)
		status = fetch_http(location, &transfer_state,
			effective_location ? &effective : NULL, error);
	if (status == PUBLISHER_OK)
		status = px_progress(progress, state, "transfer", location,
			transfer_state.count, transfer_state.count, error);
	if (status == PUBLISHER_OK && memory_sink(&sink, NULL, 0) !=
		PUBLISHER_OK)
		status = px_fail(error, PUBLISHER_MEMORY,
			"Document allocation failed");
	if (status == PUBLISHER_OK) {
		status = px_buffer_take(sink.bytes, sink.size, out, error);
	} else {
		free(sink.bytes);
		px_error_context(error, "Read document", location);
	}
	if (status == PUBLISHER_OK && effective_location)
		*effective_location = effective;
	else
		free(effective);
	return status;
}

publisher_status px_read_document(const char *location, size_t limit,
	publisher_progress_fn progress, void *state, publisher_buffer **out,
	publisher_error *error)
{
	return px_read_document(location, limit, progress, state, out, NULL,
		error);
}
