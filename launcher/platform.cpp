#include "internal.h"
#include "../src/internal.h"

#include <curl/curl.h>
#include <stdarg.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <wchar.h>
#ifdef _MSC_VER
#define strdup _strdup
#endif
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>
#endif

struct pl_fs {
	char *path;
#ifdef _WIN32
	HANDLE *ancestors;
	size_t count;
	HANDLE directory;
	HANDLE lock;
#else
	int directory;
	int lock;
#endif
};

static publisher_status pl_fail(publisher_error *error,
	publisher_status status, const char *format, ...)
{
	if (error) {
		error->status = status;
		error->native_code = 0;
		error->http_status = 0;
		va_list arguments;
		va_start(arguments, format);
		vsnprintf(error->message, sizeof(error->message), format,
			arguments);
		va_end(arguments);
	}
	return status;
}

static publisher_status pl_native(publisher_error *error, int code,
	const char *operation, const char *path)
{
	publisher_status status = PUBLISHER_IO;
#ifdef _WIN32
	if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)
		status = PUBLISHER_NOT_FOUND;
	if (code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS ||
		code == ERROR_CANT_ACCESS_FILE || code == ERROR_DIRECTORY)
#else
	if (code == ENOENT)
		status = PUBLISHER_NOT_FOUND;
	if (code == EEXIST || code == ELOOP || code == ENOTDIR)
#endif
		status = PUBLISHER_CONFLICT;
#ifdef _WIN32
	px_log_file(status, operation, path, code, true);
#else
	px_log_file(status, operation, path, code);
#endif
	pl_fail(error, status, "%s '%s' failed (%d)", operation,
		path ? path : "", code);
	if (error)
		error->native_code = code;
	return status;
}

int pl_relative(const char *path)
{
	if (!path || !*path || *path == '/' || *path == '\\')
		return 0;
	const char *begin = path;
	for (const char *p = path;; ++p) {
		if (*p == '\\' || *p == ':')
			return 0;
		if (*p && *p != '/')
			continue;
		size_t n = (size_t)(p - begin);
		/* Private files are accessed only through their own root. */
		if (begin == path && n == sizeof(pl_private_directory) - 1 &&
		    curl_strnequal(begin, pl_private_directory, n))
			return 0;
		if (!n || (n == 1 && *begin == '.') ||
			(n == 2 && begin[0] == '.' && begin[1] == '.'))
			return 0;
		if (!*p)
			return 1;
		begin = p + 1;
	}
}

static char *pl_join(const char *base, const char *path)
{
	size_t a = strlen(base), b = strlen(path);
	if (a > SIZE_MAX - b - 2)
		return NULL;
	char *result = (char *)malloc(a + b + 2);
	if (!result)
		return NULL;
	memcpy(result, base, a);
	if (a && base[a - 1] != '/')
		result[a++] = '/';
	memcpy(result + a, path, b + 1);
	return result;
}

#ifndef _WIN32

static publisher_status pl_link_target(const char *path, char **resolved,
	bool *directory, publisher_error *error)
{
	struct stat info;
	if (lstat(path, &info)) {
		int code = errno;
		return code == ENOENT || code == ENOTDIR ? PUBLISHER_OK :
			pl_native(error, code, "Inspect destination", path);
	}
	*directory = S_ISDIR(info.st_mode);
	if (!S_ISLNK(info.st_mode))
		return PUBLISHER_OK;
	*resolved = realpath(path, NULL);
	if (!*resolved)
		return pl_fail(error, PUBLISHER_CONFLICT,
			"Cannot resolve destination link '%s'", path);
	if (stat(*resolved, &info))
		return pl_native(error, errno, "Inspect link target", path);
	*directory = S_ISDIR(info.st_mode);
	return PUBLISHER_OK;
}

static int pl_dir_error(int parent, const char *name, int code)
{
	struct stat info;
	if (!fstatat(parent, name, &info, AT_SYMLINK_NOFOLLOW) &&
		!S_ISDIR(info.st_mode))
		return ELOOP;
	return code;
}

static publisher_status pl_parent(pl_fs *fs, const char *path, int create,
	int missing, int *out, char **leaf, publisher_error *error)
{
	*out = -1;
	*leaf = NULL;
	if (!fs || !pl_relative(path))
		return pl_fail(error, PUBLISHER_INVALID,
			"Unsafe relative path");
	char *copy = strdup(path);
	if (!copy)
		return pl_fail(error, PUBLISHER_MEMORY,
			"Path allocation failed");
	int directory = fcntl(fs->directory, F_DUPFD_CLOEXEC, 0);
	if (directory < 0) {
		free(copy);
		return pl_native(error, errno, "Retain directory", path);
	}
	char *part = copy;
	char *slash;
	while ((slash = strchr(part, '/'))) {
		*slash = 0;
		int child = openat(directory, part,
			O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (child < 0 && errno == ENOENT && create) {
			if (mkdirat(directory, part, 0700) && errno != EEXIST) {
				int code = errno;
				close(directory);
				free(copy);
				return pl_native(error, code,
					"Create directory",
					path);
			}
			if (fsync(directory)) {
				int code = errno;
				close(directory);
				free(copy);
				return pl_native(error, code, "Flush directory",
					path);
			}
			child = openat(directory, part,
				O_RDONLY | O_DIRECTORY | O_NOFOLLOW |
					O_CLOEXEC);
		}
		if (child < 0) {
			int code = pl_dir_error(directory, part, errno);
			close(directory);
			free(copy);
			if (missing && code == ENOENT)
				return PUBLISHER_OK;
			return pl_native(error, code, "Open parent", path);
		}
		close(directory);
		directory = child;
		part = slash + 1;
	}
	if (part != copy)
		memmove(copy, part, strlen(part) + 1);
	*leaf = copy;
	*out = directory;
	return PUBLISHER_OK;
}

static char *pl_absolute(const char *path)
{
	if (!path || !*path)
		return NULL;
	char *input;
	if (*path == '/') {
		input = strdup(path);
	} else {
		char *cwd = getcwd(NULL, 0);
		if (!cwd)
			return NULL;
		input = pl_join(cwd, path);
		free(cwd);
	}
	if (!input)
		return NULL;
	char *result = (char *)malloc(strlen(input) + 2);
	if (!result) {
		free(input);
		return NULL;
	}
	size_t used = 1;
	result[0] = '/';
	char *cursor = input;
	while (*cursor) {
		while (*cursor == '/')
			++cursor;
		char *begin = cursor;
		while (*cursor && *cursor != '/')
			++cursor;
		size_t n = (size_t)(cursor - begin);
		if (!n || (n == 1 && begin[0] == '.'))
			continue;
		if (n == 2 && begin[0] == '.' && begin[1] == '.') {
			while (used > 1 && result[used - 1] != '/')
				--used;
			if (used > 1)
				--used;
			continue;
		}
		if (used > 1)
			result[used++] = '/';
		memcpy(result + used, begin, n);
		used += n;
	}
	result[used] = 0;
	free(input);
	return result;
}

static publisher_status pl_open_root(const char *path, int create,
	bool follow, pl_fs **out, publisher_error *error)
{
	if (!out || *out || !path || !*path)
		return pl_fail(error, PUBLISHER_INVALID,
			"Invalid directory output");
	char *absolute = pl_absolute(path);
	if (!absolute)
		return pl_fail(error, PUBLISHER_MEMORY, "Absolute path failed");
	int directory = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	char *copy = strdup(absolute + 1);
	if (directory < 0 || !copy) {
		int code = errno;
		if (directory >= 0)
			close(directory);
		free(absolute);
		free(copy);
		return pl_native(error, code, "Open root", path);
	}
	char *part = copy;
	int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
	if (!follow)
		flags |= O_NOFOLLOW;
	while (*part) {
		char *slash = strchr(part, '/');
		if (slash)
			*slash = 0;
		int child = openat(directory, part, flags);
		if (child < 0 && errno == ENOENT && create) {
			if (!mkdirat(directory, part, 0700) ||
				errno == EEXIST) {
				if (!fsync(directory))
					child = openat(directory, part, flags);
			}
		}
		if (child < 0) {
			int code = pl_dir_error(directory, part, errno);
			close(directory);
			free(absolute);
			free(copy);
			return pl_native(error, code, "Open directory", path);
		}
		close(directory);
		directory = child;
		if (!slash)
			break;
		part = slash + 1;
	}
	free(copy);
	if (follow) {
		char *resolved = realpath(absolute, NULL);
		int code = errno;
		free(absolute);
		if (!resolved) {
			close(directory);
			return pl_native(error, code, "Resolve directory", path);
		}
		absolute = resolved;
	}
	pl_fs *fs = (pl_fs *)calloc(1, sizeof(*fs));
	if (!fs) {
		close(directory);
		free(absolute);
		return pl_fail(error, PUBLISHER_MEMORY,
			"Directory allocation failed");
	}
	fs->path = absolute;
	fs->directory = directory;
	fs->lock = -1;
	*out = fs;
	return PUBLISHER_OK;
}

void pl_fs_close(pl_fs **fs)
{
	if (!fs || !*fs)
		return;
	if ((*fs)->lock >= 0)
		close((*fs)->lock);
	close((*fs)->directory);
	free((*fs)->path);
	free(*fs);
	*fs = NULL;
}

publisher_status pl_fs_same_volume(pl_fs *a, pl_fs *b,
	publisher_error *error)
{
	struct stat first, second;
	if (!a || !b)
		return pl_fail(error, PUBLISHER_INVALID, "Missing directories");
	if (fstat(a->directory, &first) || fstat(b->directory, &second))
		return pl_native(error, errno, "Inspect volume", "");
	if (first.st_dev != second.st_dev)
		return pl_fail(error, PUBLISHER_CONFLICT,
			"Installation and state must share a filesystem");
	return PUBLISHER_OK;
}

publisher_status pl_fs_identity(pl_fs *fs, char out[128],
	publisher_error *error)
{
	if (out)
		*out = 0;
	if (!fs || !out)
		return pl_fail(error, PUBLISHER_INVALID,
			"Invalid identity output");
	struct stat info;
	if (fstat(fs->directory, &info))
		return pl_native(error, errno, "Directory identity", fs->path);
	snprintf(out, 128, "posix:%llu:%llu",
		(unsigned long long)info.st_dev,
			(unsigned long long)info.st_ino);
	return PUBLISHER_OK;
}

publisher_status pl_fs_validate(pl_fs *fs, publisher_error *error)
{
	if (!fs)
		return pl_fail(error, PUBLISHER_INVALID, "Missing directory");
	pl_fs *current = NULL;
	publisher_status status = pl_fs_open(fs->path, 0, &current, error);
	struct stat before, after;
	if (status == PUBLISHER_OK) {
		if (fstat(fs->directory, &before) ||
			fstat(current->directory, &after))
			status = pl_native(error, errno, "Validate directory",
				fs->path);
		else if (before.st_dev != after.st_dev ||
				before.st_ino != after.st_ino)
			status = pl_fail(error, PUBLISHER_CONFLICT,
				"Directory was substituted '%s'", fs->path);
	}
	pl_fs_close(&current);
	return status;
}

publisher_status pl_fs_lock(pl_fs *fs, publisher_error *error, int create)
{
	if (!fs)
		return pl_fail(error, PUBLISHER_INVALID, "Missing directory");
	if (fs->lock >= 0)
		return PUBLISHER_OK;
	int flags = O_RDWR | O_NOFOLLOW | O_CLOEXEC | (create ? O_CREAT : 0);
	int descriptor = openat(fs->directory, "lock", flags, 0600);
	if (descriptor < 0)
		return pl_native(error, errno, "Open lock", fs->path);
	struct stat info;
	if (fstat(descriptor, &info) || !S_ISREG(info.st_mode)) {
		close(descriptor);
		return pl_fail(error, PUBLISHER_CONFLICT, "Unsafe lock file");
	}
	if (flock(descriptor, LOCK_EX | LOCK_NB)) {
		int code = errno;
		close(descriptor);
		if (code == EWOULDBLOCK)
			return pl_fail(error, PUBLISHER_BUSY,
				"Installation is already locked");
		return pl_native(error, code, "Lock", fs->path);
	}
	fs->lock = descriptor;
	return PUBLISHER_OK;
}

publisher_status pl_fs_stat(pl_fs *fs, const char *path, int *kind,
	uint64_t *size, publisher_error *error)
{
	if (!kind)
		return pl_fail(error, PUBLISHER_INVALID, "Missing stat output");
	*kind = 0;
	if (size)
		*size = 0;
	int parent;
	char *leaf;
	publisher_status status = pl_parent(fs, path, 0, 1, &parent, &leaf,
		error);
	if (status != PUBLISHER_OK || parent < 0)
		return status;
	struct stat info;
	int result = fstatat(parent, leaf, &info, AT_SYMLINK_NOFOLLOW);
	int code = errno;
	close(parent);
	free(leaf);
	if (result)
		return code == ENOENT ? PUBLISHER_OK :
			pl_native(error, code, "Inspect file", path);
	if (S_ISREG(info.st_mode)) {
		*kind = 1;
		if (size)
			*size = (uint64_t)info.st_size;
	} else if (S_ISDIR(info.st_mode)) {
		*kind = 2;
	} else {
		return pl_fail(error, PUBLISHER_CONFLICT,
			"Unsafe file type at '%s'", path);
	}
	return PUBLISHER_OK;
}

publisher_status pl_fs_mkdirs(pl_fs *fs, const char *path,
	publisher_error *error)
{
	if (!fs || !path)
		return pl_fail(error, PUBLISHER_INVALID,
			"Missing directory path");
	if (!*path)
		return PUBLISHER_OK;
	char *sentinel = pl_join(path, "directory-sentinel");
	if (!sentinel)
		return pl_fail(error, PUBLISHER_MEMORY,
			"Path allocation failed");
	int parent;
	char *leaf;
	publisher_status status = pl_parent(fs, sentinel, 1, 0, &parent,
		&leaf, error);
	if (parent >= 0)
		close(parent);
	free(leaf);
	free(sentinel);
	return status;
}

publisher_status pl_fs_mkdir(pl_fs *fs, const char *path, int *created,
	publisher_error *error)
{
	if (!created)
		return pl_fail(error, PUBLISHER_INVALID,
			"Missing directory creation output");
	*created = 0;
	publisher_status status = pl_fs_validate(fs, error);
	int parent = -1;
	char *leaf = NULL;
	if (status == PUBLISHER_OK)
		status = pl_parent(fs, path, 0, 0, &parent, &leaf, error);
	if (status == PUBLISHER_OK) {
		if (!mkdirat(parent, leaf, 0700))
			*created = 1;
		else if (errno != EEXIST)
			status = pl_native(error, errno, "Create directory",
				path);
	}
	if (status == PUBLISHER_OK) {
		int directory = openat(parent, leaf, O_RDONLY | O_DIRECTORY |
			O_NOFOLLOW | O_CLOEXEC);
		if (directory < 0)
			status = pl_native(error, pl_dir_error(parent, leaf,
				errno), "Retain created directory", path);
		else
			close(directory);
	}
	if (status == PUBLISHER_OK && *created && fsync(parent))
		status = pl_native(error, errno, "Flush directory", path);
	if (parent >= 0)
		close(parent);
	free(leaf);
	if (status == PUBLISHER_OK)
		status = pl_fs_validate(fs, error);
	return status;
}

static publisher_status pl_stream(pl_fs *fs, const char *path,
	int write, int exclusive, FILE **out, publisher_error *error,
	const char *expected = NULL, uint64_t *size = NULL)
{
	if (!out)
		return pl_fail(error, PUBLISHER_INVALID, "Missing file output");
	*out = NULL;
	int parent;
	char *leaf;
	publisher_status status = pl_parent(fs, path, 0, 0, &parent, &leaf,
		error);
	if (status != PUBLISHER_OK)
		return status;
	int flags = O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK |
		(expected ? O_RDWR : write ? O_WRONLY : O_RDONLY);
	if (write && !expected)
		flags |= O_CREAT | (exclusive ? O_EXCL : O_TRUNC);
	int descriptor = openat(parent, leaf, flags, 0600);
	int code = errno;
	close(parent);
	free(leaf);
	if (descriptor < 0)
		return pl_native(error, code, "Open file", path);
	struct stat info;
	if (fstat(descriptor, &info) || !S_ISREG(info.st_mode)) {
		close(descriptor);
		return pl_fail(error, PUBLISHER_CONFLICT,
			"Expected regular file at '%s'", path);
	}
	if (expected) {
		char identity[128];
		snprintf(identity, sizeof(identity), "file:%ju:%ju",
			(uintmax_t)info.st_dev, (uintmax_t)info.st_ino);
		if (strcmp(expected, identity) || info.st_nlink != 1 ||
		    info.st_size < 0) {
			close(descriptor);
			return pl_fail(error, PUBLISHER_CONFLICT,
				"Reserved update file changed '%s'", path);
		}
	}
	FILE *stream = fdopen(descriptor, expected ? "r+b" :
		write ? "wb" : "rb");
	if (!stream) {
		code = errno;
		close(descriptor);
		return pl_native(error, code, "Open stream", path);
	}
	if (size)
		*size = (uint64_t)info.st_size;
	*out = stream;
	return PUBLISHER_OK;
}

static publisher_status pl_move(pl_fs *from, const char *source,
	pl_fs *to, const char *dest, int replace, publisher_error *error)
{
	int a = -1, b = -1;
	char *name_a = NULL, *name_b = NULL;
	publisher_status status = pl_parent(from, source, 0, 0, &a, &name_a,
		error);
	if (status == PUBLISHER_OK)
		status = pl_parent(to, dest, 0, 0, &b, &name_b, error);
	struct stat info;
	if (status == PUBLISHER_OK) {
		if (fstatat(a, name_a, &info, AT_SYMLINK_NOFOLLOW))
			status = pl_native(error, errno, "Inspect source",
				source);
		else if (!S_ISREG(info.st_mode) && !S_ISDIR(info.st_mode))
			status = pl_fail(error, PUBLISHER_CONFLICT,
				"Unsafe move source '%s'", source);
	}
	if (status == PUBLISHER_OK) {
		if (!fstatat(b, name_b, &info, AT_SYMLINK_NOFOLLOW)) {
			if (!replace || (!S_ISREG(info.st_mode) &&
						!S_ISDIR(info.st_mode)))
				status = pl_fail(error, PUBLISHER_CONFLICT,
					"Move destination exists '%s'", dest);
		} else if (errno != ENOENT) {
			status = pl_native(error, errno, "Inspect destination",
				dest);
		}
	}
	int same_parent = 0;

	if (status == PUBLISHER_OK) {
		struct stat first, second;

		if (fstat(a, &first) || fstat(b, &second))
			status = pl_native(error, errno, "Inspect move parents",
				dest);
		else
			same_parent = first.st_dev == second.st_dev &&
				first.st_ino == second.st_ino;
	}
	if (status == PUBLISHER_OK) {
		int result;
		if (replace)
			result = renameat(a, name_a, b, name_b);
		else
			result = (int)syscall(SYS_renameat2, a, name_a, b,
				name_b, 1 /* RENAME_NOREPLACE */);
		if (result)
			status = pl_native(error, errno, "Move", dest);
		else if (fsync(a) || (!same_parent && fsync(b)))
			status = pl_native(error, errno, "Flush move", dest);
	}
	if (a >= 0)
		close(a);
	if (b >= 0)
		close(b);
	free(name_a);
	free(name_b);
	return status;
}

publisher_status pl_fs_pin(pl_fs *fs, const char *path, int createparents,
	pl_fs **out, char **absolute, publisher_error *error)
{
	if (!out || *out || !absolute)
		return pl_fail(error, PUBLISHER_INVALID, "Invalid pin outputs");
	*absolute = NULL;
	int directory;
	char *leaf;
	publisher_status status = pl_parent(fs, path, createparents, 0,
		&directory, &leaf, error);
	if (status != PUBLISHER_OK)
		return status;
	struct stat info;
	if (!fstatat(directory, leaf, &info, AT_SYMLINK_NOFOLLOW)) {
		if (!S_ISREG(info.st_mode))
			status = pl_fail(error, PUBLISHER_CONFLICT,
				"Unsafe pinned file '%s'", path);
	} else if (errno != ENOENT) {
		status = pl_native(error, errno, "Inspect pinned file", path);
	}
	pl_fs *parent = (pl_fs *)calloc(1, sizeof(*parent));
	char *native = pl_join(fs->path, path);
	free(leaf);
	if (status == PUBLISHER_OK && (!parent || !native))
		status = pl_fail(error, PUBLISHER_MEMORY,
			"Pin allocation failed");
	if (status != PUBLISHER_OK) {
		free(parent);
		free(native);
		close(directory);
		return status;
	}
	parent->directory = directory;
	parent->lock = -1;
	parent->path = native ? strdup(native) : NULL;
	if (parent->path) {
		char *slash = strrchr(parent->path, '/');
		if (slash == parent->path)
			slash[1] = 0;
		else if (slash)
			*slash = 0;
	}
	if (!parent->path) {
		pl_fs_close(&parent);
		free(native);
		return pl_fail(error, PUBLISHER_MEMORY,
			"Pin allocation failed");
	}
	*out = parent;
	*absolute = native;
	return PUBLISHER_OK;
}

publisher_status pl_fs_remove(pl_fs *fs, const char *path, int directory,
	publisher_error *error)
{
	int parent;
	char *leaf;
	publisher_status status = pl_parent(fs, path, 0, 1, &parent, &leaf,
		error);
	if (status != PUBLISHER_OK || parent < 0)
		return status;
	struct stat info;
	if (fstatat(parent, leaf, &info, AT_SYMLINK_NOFOLLOW)) {
		if (errno != ENOENT)
			status = pl_native(error, errno, "Inspect removal",
				path);
	} else if ((directory && !S_ISDIR(info.st_mode)) ||
			(!directory && !S_ISREG(info.st_mode))) {
		status = pl_fail(error, PUBLISHER_CONFLICT,
			"Unsafe removal type at '%s'", path);
	} else if (unlinkat(parent, leaf, directory ? AT_REMOVEDIR : 0)) {
		status = pl_native(error, errno, "Remove", path);
	} else if (fsync(parent)) {
		status = pl_native(error, errno, "Flush removal", path);
	}
	close(parent);
	free(leaf);
	return status;
}

publisher_status pl_fs_flush(pl_fs *fs, publisher_error *error)
{
	if (!fs)
		return pl_fail(error, PUBLISHER_INVALID, "Missing directory");
	if (fsync(fs->directory))
		return pl_native(error, errno, "Flush directory", fs->path);
	return PUBLISHER_OK;
}

publisher_status pl_file_flush(FILE *file, publisher_error *error)
{
	if (!file)
		return pl_fail(error, PUBLISHER_INVALID, "Missing stream");
	if (fflush(file) || fsync(fileno(file)))
		return pl_native(error, errno, "Flush file", "");
	return PUBLISHER_OK;
}

publisher_status pl_fs_empty(pl_fs *fs, const char *path, int *empty,
	publisher_error *error)
{
	if (!empty)
		return pl_fail(error, PUBLISHER_INVALID,
			"Missing empty output");
	*empty = 0;
	int parent;
	char *leaf;
	publisher_status status;
	if (fs && path && !*path) {
		parent = fcntl(fs->directory, F_DUPFD_CLOEXEC, 0);
		leaf = strdup(".");
		status = parent >= 0 && leaf ? PUBLISHER_OK :
			pl_fail(error, PUBLISHER_MEMORY,
				"Root retention failed");
	} else {
		status = pl_parent(fs, path, 0, 0, &parent, &leaf, error);
	}
	if (status != PUBLISHER_OK) {
		if (parent >= 0)
			close(parent);
		free(leaf);
		return status;
	}
	int descriptor = openat(parent, leaf,
		O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	int code = descriptor < 0 ? pl_dir_error(parent, leaf, errno) : 0;
	close(parent);
	free(leaf);
	if (descriptor < 0)
		return pl_native(error, code, "Open directory", path);
	DIR *directory = fdopendir(descriptor);
	if (!directory) {
		code = errno;
		close(descriptor);
		return pl_native(error, code, "Read directory", path);
	}
	*empty = 1;
	errno = 0;
	struct dirent *entry;
	while ((entry = readdir(directory))) {
		if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
			*empty = 0;
			break;
		}
	}
	code = errno;
	closedir(directory);
	if (code)
		return pl_native(error, code, "Read directory", path);
	return PUBLISHER_OK;
}

publisher_status pl_fs_spell(pl_fs *fs, const char *path, char **out,
	publisher_error *error)
{
	if (!out)
		return pl_fail(error, PUBLISHER_INVALID,
			"Missing spelling output");
	*out = NULL;
	int kind;
	publisher_status status = pl_fs_stat(fs, path, &kind, NULL, error);
	if (status != PUBLISHER_OK)
		return status;
	*out = strdup(path);
	return *out ? PUBLISHER_OK :
		pl_fail(error, PUBLISHER_MEMORY, "Spelling allocation failed");
}

publisher_status pl_fs_list(pl_fs *fs, const char *path,
	int (*visit)(const char *name, int kind, void *state), void *state,
	publisher_error *error)
{
	if (!fs || !path || !visit)
		return pl_fail(error, PUBLISHER_INVALID,
			"Invalid list arguments");
	int descriptor = -1;
	publisher_status status = PUBLISHER_OK;
	if (!*path) {
		descriptor = openat(fs->directory, ".", O_RDONLY | O_DIRECTORY |
			O_CLOEXEC);
	} else {
		int parent;
		char *leaf;
		status = pl_parent(fs, path, 0, 0, &parent, &leaf, error);
		if (status != PUBLISHER_OK)
			return status;
		descriptor = openat(parent, leaf, O_RDONLY | O_DIRECTORY |
			O_NOFOLLOW | O_CLOEXEC);
		int code = errno;
		close(parent);
		free(leaf);
		if (descriptor < 0)
			return pl_native(error, code, "List directory", path);
	}
	if (descriptor < 0)
		return pl_native(error, errno, "List root", path);
	DIR *directory = fdopendir(descriptor);
	if (!directory) {
		int code = errno;
		close(descriptor);
		return pl_native(error, code, "List directory", path);
	}
	for (;;) {
		errno = 0;
		struct dirent *entry = readdir(directory);
		if (!entry) {
			if (errno)
				status = pl_native(error, errno,
					"List directory",
					path);
			break;
		}
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		struct stat info;
		if (fstatat(descriptor, entry->d_name, &info,
			AT_SYMLINK_NOFOLLOW)) {
			status = pl_native(error, errno, "Inspect listed file",
				entry->d_name);
			break;
		}
		int kind = S_ISREG(info.st_mode) ? 1 :
			(S_ISDIR(info.st_mode) ? 2 : 3);
		if (!visit(entry->d_name, kind, state)) {
			status = pl_fail(error, PUBLISHER_CONFLICT,
				"Directory visitation stopped at '%s'",
					entry->d_name);
			break;
		}
	}
	closedir(directory);
	return status;
}

#else
#include "platform_windows.h"
#endif

publisher_status pl_fs_open(const char *path, int create, pl_fs **out,
	publisher_error *error)
{
	return pl_open_root(path, create, false, out, error);
}

publisher_status pl_fs_open_sidecar(const char *path, int create, pl_fs **out,
	publisher_error *error)
{
#ifdef _WIN32
	return pl_open_root(path, create, false, out, error, true);
#else
	return pl_fs_open(path, create, out, error);
#endif
}

publisher_status pl_fs_open_install(const char *path, int create, pl_fs **out,
	publisher_error *error)
{
	pl_fs *chosen = NULL;
	publisher_status status = pl_open_root(path, create, true, &chosen,
		error);
	char selected[128], resolved[128];
	if (status == PUBLISHER_OK)
		status = pl_fs_identity(chosen, selected, error);
	if (status == PUBLISHER_OK) {
#ifdef _WIN32
		status = pl_open_root(chosen->path, 0, true, out, error);
#else
		status = pl_fs_open(chosen->path, 0, out, error);
#endif
	}
	if (status == PUBLISHER_OK) {
		status = pl_fs_identity(*out, resolved, error);
		if (status == PUBLISHER_OK && strcmp(selected, resolved))
			status = pl_fail(error, PUBLISHER_CONFLICT,
				"Installation directory changed '%s'", path);
		if (status != PUBLISHER_OK)
			pl_fs_close(out);
	}
	pl_fs_close(&chosen);
	return status;
}

const char *pl_fs_path(pl_fs *fs)
{
	return fs ? fs->path : NULL;
}

/* Resolve links for planning only. Writes use the resulting relative path
 * through the normal no-follow operations. */
publisher_status pl_fs_resolve_destination(pl_fs *fs, const char *path,
	char **out, publisher_error *error)
{
	*out = NULL;
	if (!fs || !pl_relative(path))
		return pl_fail(error, PUBLISHER_INVALID, "Invalid destination");
	char *absolute = strdup(fs->path);
	if (!absolute)
		return pl_fail(error, PUBLISHER_MEMORY, "Path allocation failed");
	size_t root = strlen(fs->path);
	publisher_status status = PUBLISHER_OK;
	const char *part = path;
	while (*part && status == PUBLISHER_OK) {
		const char *slash = strchr(part, '/');
		size_t length = slash ? (size_t)(slash - part) : strlen(part);
		char *prefix = pl_join(absolute, part);
		char *resolved = NULL;
		if (!prefix) {
			status = pl_fail(error, PUBLISHER_MEMORY,
				"Path allocation failed");
			break;
		}
		char *end = prefix + strlen(prefix) - strlen(part) + length;
		char saved = *end;
		*end = 0;
		bool directory = false;
		status = pl_link_target(prefix, &resolved, &directory, error);
		if (status == PUBLISHER_OK && resolved &&
		    (strncmp(resolved, fs->path, root) ||
		     (resolved[root] && resolved[root] != '/')))
			status = pl_fail(error, PUBLISHER_CONFLICT,
				"Destination link escapes installation '%s'", path);
		if (!directory)
			*end = saved;
		free(absolute);
		absolute = resolved ? resolved : prefix;
		if (resolved) {
			free(prefix);
			if (status == PUBLISHER_OK && !directory && slash)
				status = pl_fail(error, PUBLISHER_CONFLICT,
					"Destination link is not a directory '%s'",
					path);
		}
		if (!slash || !directory)
			break;
		part = slash + 1;
	}
	if (status == PUBLISHER_OK &&
	    (absolute[root] != '/' || !pl_relative(absolute + root + 1)))
		status = pl_fail(error, PUBLISHER_CONFLICT,
			"Invalid resolved destination '%s'", path);
	if (status == PUBLISHER_OK) {
		*out = strdup(absolute + root + 1);
		if (!*out)
			status = pl_fail(error, PUBLISHER_MEMORY,
				"Path allocation failed");
	}
	free(absolute);
	return status;
}

#ifndef _WIN32
int pl_fs_descriptor(pl_fs *fs)
{
	return fs->directory;
}
#endif

publisher_status pl_fs_read(pl_fs *fs, const char *path, FILE **out,
	publisher_error *error)
{
	return pl_stream(fs, path, 0, 0, out, error);
}

publisher_status pl_fs_read_stable(pl_fs *fs, const char *path, FILE **out,
	publisher_error *error)
{
#ifdef _WIN32
	return pl_stream(fs, path, 0, 0, out, error, NULL, NULL,
		FILE_SHARE_READ);
#else
	return pl_fs_read(fs, path, out, error);
#endif
}

FILE *pl_fs_guard_rename(pl_fs *fs, const char *path)
{
#ifdef _WIN32
	FILE *guard = NULL;
	pl_stream(fs, path, 0, 0, &guard, NULL, NULL, NULL,
		FILE_SHARE_READ | FILE_SHARE_DELETE);
	return guard;
#else
	(void)fs;
	(void)path;
	return NULL;
#endif
}

publisher_status pl_fs_write(pl_fs *fs, const char *path, int exclusive,
	FILE **out, publisher_error *error)
{
	return pl_stream(fs, path, 1, exclusive, out, error);
}

publisher_status pl_fs_update(pl_fs *fs, const char *path,
	const char *identity, FILE **out, uint64_t *size,
	publisher_error *error)
{
	if (out)
		*out = NULL;
	if (size)
		*size = 0;
	if (!identity || !*identity)
		return pl_fail(error, PUBLISHER_INVALID,
			"Missing reserved file identity");
	return pl_stream(fs, path, 1, 0, out, error, identity, size);
}

publisher_status pl_fs_move(pl_fs *from, const char *source, pl_fs *to,
	const char *dest, publisher_error *error)
{
	return pl_move(from, source, to, dest, 0, error);
}

publisher_status pl_fs_replace(pl_fs *from, const char *source, pl_fs *to,
	const char *dest, publisher_error *error)
{
	return pl_move(from, source, to, dest, 1, error);
}
