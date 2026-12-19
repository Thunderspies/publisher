/* Included by platform.cpp; all native paths stay beneath retained parents. */
static publisher_status pl_stream_error(publisher_error *error, int code,
	const char *operation, const char *path)
{
	px_log_file(PUBLISHER_IO, operation, path, code);
	pl_fail(error, PUBLISHER_IO, "%s '%s' failed (%d)", operation,
		path, code);
	if (error)
		error->native_code = code;
	return PUBLISHER_IO;
}

static wchar_t *pl_wide(const char *text)
{
	int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1,
		NULL, 0);
	if (!n)
		return NULL;
	wchar_t *out = (wchar_t *)malloc((size_t)n * sizeof(*out));
	if (out && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text,
					-1, out, n)) {
		free(out);
		out = NULL;
	}
	return out;
}

static char *pl_utf8(const wchar_t *text)
{
	int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1,
		NULL, 0, NULL, NULL);
	if (!n)
		return NULL;
	char *out = (char *)malloc((size_t)n);
	if (out && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text,
					-1, out, n, NULL, NULL)) {
		free(out);
		out = NULL;
	}
	return out;
}

static wchar_t *pl_win_name(const char *text)
{
	wchar_t *plain = pl_wide(text);
	if (!plain)
		return NULL;
	for (wchar_t *p = plain; *p; ++p) {
		if (*p == '/')
			*p = L'\\';
	}
	if (!wcsncmp(plain, L"\\\\?\\", 4))
		return plain;
	size_t n = wcslen(plain);
	wchar_t *out = (wchar_t *)malloc((n + 5) * sizeof(*out));
	if (out) {
		memcpy(out, L"\\\\?\\", 4 * sizeof(*out));
		memcpy(out + 4, plain, (n + 1) * sizeof(*out));
	}
	free(plain);
	return out;
}

static int pl_win_missing(DWORD code)
{
	return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
}

static publisher_status pl_win_final(HANDLE handle, const char *path,
	char **out, publisher_error *error)
{
	DWORD needed = GetFinalPathNameByHandleW(handle, NULL, 0,
		FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
	wchar_t *canonical = needed ? (wchar_t *)malloc(((size_t)needed + 1) *
		sizeof(*canonical)) : NULL;
	if (!needed)
		return pl_native(error, (int)GetLastError(), "Canonical path",
			path);
	if (!canonical)
		return pl_fail(error, PUBLISHER_MEMORY, "Path allocation failed");
	DWORD length = GetFinalPathNameByHandleW(handle, canonical, needed + 1,
		FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
	DWORD code = GetLastError();
	char *spelling = length && length <= needed ?
		pl_utf8(!wcsncmp(canonical, L"\\\\?\\", 4) ?
			canonical + 4 : canonical) : NULL;
	free(canonical);
	if (!length || length > needed)
		return pl_native(error, (int)code, "Canonical path", path);
	if (!spelling)
		return pl_fail(error, PUBLISHER_MEMORY, "Path allocation failed");
	for (char *p = spelling; *p; ++p)
		if (*p == '\\')
			*p = '/';
	if (spelling[0] >= 'a' && spelling[0] <= 'z')
		spelling[0] -= 'a' - 'A';
	*out = spelling;
	return PUBLISHER_OK;
}

static publisher_status pl_link_target(const char *path, char **resolved,
	bool *directory, publisher_error *error)
{
	wchar_t *name = pl_win_name(path);
	if (!name)
		return pl_fail(error, PUBLISHER_MEMORY, "Path allocation failed");
	DWORD attributes = GetFileAttributesW(name);
	DWORD code = GetLastError();
	publisher_status status = PUBLISHER_OK;
	if (attributes == INVALID_FILE_ATTRIBUTES) {
		if (!pl_win_missing(code) && code != ERROR_DIRECTORY)
			status = pl_native(error, (int)code, "Inspect destination",
				path);
	} else if (attributes & FILE_ATTRIBUTE_REPARSE_POINT) {
		HANDLE file = CreateFileW(name, FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
		BY_HANDLE_FILE_INFORMATION info;
		if (file == INVALID_HANDLE_VALUE ||
		    !GetFileInformationByHandle(file, &info)) {
			status = pl_fail(error, PUBLISHER_CONFLICT,
				"Cannot resolve destination link '%s'", path);
		} else {
			*directory = info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
			status = pl_win_final(file, path, resolved, error);
		}
		if (file != INVALID_HANDLE_VALUE)
			CloseHandle(file);
	} else {
		*directory = attributes & FILE_ATTRIBUTE_DIRECTORY;
	}
	free(name);
	return status;
}

static publisher_status pl_win_hold(pl_fs *fs, const char *path,
	int create, publisher_error *error, bool follow = false)
{
	wchar_t *name = pl_win_name(path);
	if (!name)
		return pl_fail(error, PUBLISHER_MEMORY, "Native path failed");
	DWORD flags = FILE_FLAG_BACKUP_SEMANTICS;
	if (!follow)
		flags |= FILE_FLAG_OPEN_REPARSE_POINT;
	HANDLE handle = CreateFileW(name, GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
		flags, NULL);
	DWORD code = GetLastError();
	if (handle == INVALID_HANDLE_VALUE && pl_win_missing(code) && create) {
		if (CreateDirectoryW(name, NULL) ||
			GetLastError() == ERROR_ALREADY_EXISTS)
			handle = CreateFileW(name, GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
				OPEN_EXISTING, flags, NULL);
		code = GetLastError();
	}
	free(name);
	if (handle == INVALID_HANDLE_VALUE)
		return pl_native(error, (int)code, "Open directory", path);
	BY_HANDLE_FILE_INFORMATION info;
	if (!GetFileInformationByHandle(handle, &info)) {
		code = GetLastError();
		CloseHandle(handle);
		return pl_native(error, (int)code, "Inspect directory", path);
	}
	if ((!follow && (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) ||
		!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
		CloseHandle(handle);
		return pl_fail(error, PUBLISHER_CONFLICT,
			"Unsafe directory component '%s'", path);
	}
	HANDLE *items = (HANDLE *)realloc(fs->ancestors,
		(fs->count + 1) * sizeof(*items));
	if (!items) {
		CloseHandle(handle);
		return pl_fail(error, PUBLISHER_MEMORY,
			"Directory retention allocation failed");
	}
	fs->ancestors = items;
	fs->ancestors[fs->count++] = handle;
	fs->directory = handle;
	return PUBLISHER_OK;
}

void pl_fs_close(pl_fs **fs)
{
	if (!fs || !*fs)
		return;
	if ((*fs)->lock != INVALID_HANDLE_VALUE)
		CloseHandle((*fs)->lock);
	for (size_t i = (*fs)->count; i > 0; --i)
		CloseHandle((*fs)->ancestors[i - 1]);
	free((*fs)->ancestors);
	free((*fs)->path);
	free(*fs);
	*fs = NULL;
}

static publisher_status pl_open_root(const char *path, int create,
	bool follow, pl_fs **out, publisher_error *error,
	bool follow_parents = false)
{
	if (!path || !*path || !out || *out)
		return pl_fail(error, PUBLISHER_INVALID,
			"Invalid directory output");
	wchar_t *input = pl_wide(path);
	if (!input)
		return pl_fail(error, PUBLISHER_INVALID, "Invalid UTF-8 path");
	DWORD n = GetFullPathNameW(input, 0, NULL, NULL);
	wchar_t *native = (wchar_t *)malloc(((size_t)n + 1) * sizeof(*native));
	if (!n || !native || !GetFullPathNameW(input, n + 1, native, NULL)) {
		free(input);
		free(native);
		return pl_native(error, (int)GetLastError(), "Absolute path",
			path);
	}
	free(input);
	if (wcslen(native) < 3 || native[1] != L':' || native[2] != L'\\') {
		free(native);
		return pl_fail(error, PUBLISHER_UNSUPPORTED,
			"Installation must use a local Windows drive");
	}
	char *absolute = pl_utf8(native);
	free(native);
	if (!absolute)
		return pl_fail(error, PUBLISHER_MEMORY,
			"Path allocation failed");
	for (char *p = absolute; *p; ++p) {
		if (*p == '\\')
			*p = '/';
	}
	size_t length = strlen(absolute);
	while (length > 3 && absolute[length - 1] == '/')
		absolute[--length] = 0;
	pl_fs *fs = (pl_fs *)calloc(1, sizeof(*fs));
	if (!fs) {
		free(absolute);
		return pl_fail(error, PUBLISHER_MEMORY,
			"Directory allocation failed");
	}
	fs->lock = INVALID_HANDLE_VALUE;
	fs->path = absolute;
	char *copy = strdup(absolute);
	if (!copy) {
		pl_fs_close(&fs);
		return pl_fail(error, PUBLISHER_MEMORY,
			"Path allocation failed");
	}
	char saved = copy[3];
	copy[3] = 0;
	/* The drive mapping establishes the root of this native path. */
	publisher_status status = pl_win_hold(fs, copy, 0, error, true);
	copy[3] = saved;
	char *p = copy + 3;
	while (status == PUBLISHER_OK && *p) {
		char *slash = strchr(p, '/');
		if (slash)
			*slash = 0;
		status = pl_win_hold(fs, copy, create, error,
			follow || (slash && follow_parents));
		if (!slash)
			break;
		*slash = '/';
		p = slash + 1;
	}
	free(copy);
	if (status != PUBLISHER_OK) {
		pl_fs_close(&fs);
		return status;
	}
	char *spelling = NULL;
	status = pl_win_final(fs->directory, fs->path, &spelling, error);
	if (status != PUBLISHER_OK) {
		pl_fs_close(&fs);
		return status;
	}
	if (strlen(spelling) < 3 || spelling[1] != ':' || spelling[2] != '/') {
		free(spelling);
		pl_fs_close(&fs);
		return pl_fail(error, PUBLISHER_UNSUPPORTED,
			"Installation must use a local Windows drive");
	}
	free(fs->path);
	fs->path = spelling;
	*out = fs;
	return PUBLISHER_OK;
}

static publisher_status pl_win_parent(pl_fs *fs, const char *path,
	int create, pl_fs **out, char **leaf, publisher_error *error)
{
	*out = NULL;
	*leaf = NULL;
	if (!fs || !pl_relative(path))
		return pl_fail(error, PUBLISHER_INVALID,
			"Unsafe relative path");
	pl_fs *parent = (pl_fs *)calloc(1, sizeof(*parent));
	if (!parent)
		return pl_fail(error, PUBLISHER_MEMORY,
			"Parent allocation failed");
	parent->lock = INVALID_HANDLE_VALUE;
	parent->path = strdup(fs->path);
	parent->ancestors = (HANDLE *)calloc(fs->count, sizeof(HANDLE));
	if (!parent->path || !parent->ancestors) {
		pl_fs_close(&parent);
		return pl_fail(error, PUBLISHER_MEMORY,
			"Parent allocation failed");
	}
	for (size_t i = 0; i < fs->count; ++i) {
		if (!DuplicateHandle(GetCurrentProcess(), fs->ancestors[i],
			GetCurrentProcess(), &parent->ancestors[i], 0, FALSE,
			DUPLICATE_SAME_ACCESS)) {
			publisher_status status = pl_native(error,
				(int)GetLastError(), "Retain parent", path);
			pl_fs_close(&parent);
			return status;
		}
		++parent->count;
	}
	parent->directory = parent->ancestors[parent->count - 1];
	char *copy = strdup(path);
	if (!copy) {
		pl_fs_close(&parent);
		return pl_fail(error, PUBLISHER_MEMORY,
			"Path allocation failed");
	}
	char *part = copy, *slash;
	publisher_status status = PUBLISHER_OK;
	while ((slash = strchr(part, '/'))) {
		*slash = 0;
		char *next = pl_join(parent->path, part);
		if (!next) {
			status = pl_fail(error, PUBLISHER_MEMORY,
				"Parent allocation failed");
			break;
		}
		status = pl_win_hold(parent, next, create, error);
		if (status != PUBLISHER_OK) {
			free(next);
			break;
		}
		free(parent->path);
		parent->path = next;
		part = slash + 1;
	}
	if (status != PUBLISHER_OK) {
		free(copy);
		pl_fs_close(&parent);
		return status;
	}
	if (part != copy)
		memmove(copy, part, strlen(part) + 1);
	*leaf = copy;
	*out = parent;
	return PUBLISHER_OK;
}

static publisher_status pl_win_file(pl_fs *parent, const char *leaf,
	DWORD access, DWORD disposition, HANDLE *out, publisher_error *error,
	DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE)
{
	*out = INVALID_HANDLE_VALUE;
	char *full = pl_join(parent->path, leaf);
	wchar_t *native = full ? pl_win_name(full) : NULL;
	if (!native) {
		free(full);
		return pl_fail(error, PUBLISHER_MEMORY, "Native path failed");
	}
	HANDLE handle = CreateFileW(native, access, sharing, NULL, disposition,
		FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS,
			NULL);
	DWORD code = GetLastError();
	free(native);
	if (handle == INVALID_HANDLE_VALUE) {
		publisher_status status = pl_native(error, (int)code,
			"Open file",
			full);
		free(full);
		return status;
	}
	free(full);
	BY_HANDLE_FILE_INFORMATION info;
	if (!GetFileInformationByHandle(handle, &info)) {
		code = GetLastError();
		CloseHandle(handle);
		return pl_native(error, (int)code, "Inspect file", leaf);
	}
	if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
		CloseHandle(handle);
		return pl_fail(error, PUBLISHER_CONFLICT,
			"Reparse point is not allowed '%s'", leaf);
	}
	*out = handle;
	return PUBLISHER_OK;
}

publisher_status pl_fs_same_volume(pl_fs *a, pl_fs *b,
	publisher_error *error)
{
	if (!a || !b)
		return pl_fail(error, PUBLISHER_INVALID, "Missing directories");
	BY_HANDLE_FILE_INFORMATION first, second;
	if (!GetFileInformationByHandle(a->directory, &first) ||
		!GetFileInformationByHandle(b->directory, &second))
		return pl_native(error, (int)GetLastError(), "Inspect volume",
			"");
	if (first.dwVolumeSerialNumber != second.dwVolumeSerialNumber)
		return pl_fail(error, PUBLISHER_CONFLICT,
			"Installation and state must share a filesystem");
	return PUBLISHER_OK;
}

publisher_status pl_fs_validate(pl_fs *fs, publisher_error *error)
{
	if (!fs)
		return pl_fail(error, PUBLISHER_INVALID, "Missing directory");
	/* The original handles still pin every ancestor without delete
	 * sharing. Reopen the stored absolute path to check its identity. */
	wchar_t *name = pl_win_name(fs->path);
	if (!name)
		return pl_fail(error, PUBLISHER_MEMORY, "Native path failed");
	HANDLE current = CreateFileW(name, GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
		FILE_FLAG_BACKUP_SEMANTICS, NULL);
	DWORD code = GetLastError();
	free(name);
	if (current == INVALID_HANDLE_VALUE)
		return pl_native(error, (int)code, "Open directory", fs->path);

	BY_HANDLE_FILE_INFORMATION before, after;
	publisher_status status = PUBLISHER_OK;
	if (!GetFileInformationByHandle(fs->directory, &before) ||
	    !GetFileInformationByHandle(current, &after))
		status = pl_native(error, (int)GetLastError(),
			"Validate directory", fs->path);
	else if (!(after.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
		 before.dwVolumeSerialNumber != after.dwVolumeSerialNumber ||
		 before.nFileIndexHigh != after.nFileIndexHigh ||
		 before.nFileIndexLow != after.nFileIndexLow)
		status = pl_fail(error, PUBLISHER_CONFLICT,
			"Directory was substituted '%s'", fs->path);
	CloseHandle(current);
	return status;
}

publisher_status pl_fs_identity(pl_fs *fs, char out[128],
	publisher_error *error)
{
	if (out)
		*out = 0;
	if (!fs || !out)
		return pl_fail(error, PUBLISHER_INVALID,
			"Invalid identity output");
	BY_HANDLE_FILE_INFORMATION info;
	if (!GetFileInformationByHandle(fs->directory, &info))
		return pl_native(error, (int)GetLastError(),
			"Directory identity", fs->path);
	snprintf(out, 128, "win32:%lu:%lu:%lu",
		(unsigned long)info.dwVolumeSerialNumber,
		(unsigned long)info.nFileIndexHigh,
		(unsigned long)info.nFileIndexLow);
	return PUBLISHER_OK;
}

publisher_status pl_fs_lock(pl_fs *fs, publisher_error *error, int create)
{
	if (!fs)
		return pl_fail(error, PUBLISHER_INVALID, "Missing directory");
	if (fs->lock != INVALID_HANDLE_VALUE)
		return PUBLISHER_OK;
	HANDLE handle;
	publisher_status status = pl_win_file(fs, "lock", GENERIC_READ |
		GENERIC_WRITE, create ? OPEN_ALWAYS : OPEN_EXISTING, &handle,
		error);
	if (status != PUBLISHER_OK)
		return status;
	OVERLAPPED position = {};
	if (!LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK |
		LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &position)) {
		DWORD code = GetLastError();
		CloseHandle(handle);
		if (code == ERROR_LOCK_VIOLATION)
			return pl_fail(error, PUBLISHER_BUSY,
				"Installation is already locked");
		return pl_native(error, (int)code, "Lock", fs->path);
	}
	fs->lock = handle;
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
	pl_fs *parent;
	char *leaf;
	publisher_error native = {};
	publisher_status status = pl_win_parent(fs, path, 0, &parent, &leaf,
		&native);
	HANDLE handle = INVALID_HANDLE_VALUE;
	if (status == PUBLISHER_OK)
		status = pl_win_file(parent, leaf, FILE_READ_ATTRIBUTES,
			OPEN_EXISTING, &handle, &native);
	free(leaf);
	pl_fs_close(&parent);
	if (status != PUBLISHER_OK) {
		if (pl_win_missing((DWORD)native.native_code))
			return PUBLISHER_OK;
		if (error)
			*error = native;
		return status;
	}
	BY_HANDLE_FILE_INFORMATION info;
	if (!GetFileInformationByHandle(handle, &info)) {
		status = pl_native(error, (int)GetLastError(), "Inspect file",
			path);
	} else {
		*kind = info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY
			? 2 : 1;
		if (size && *kind == 1)
			*size = ((uint64_t)info.nFileSizeHigh << 32) |
				info.nFileSizeLow;
	}
	CloseHandle(handle);
	return status;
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
	pl_fs *parent;
	char *leaf;
	publisher_status status = pl_win_parent(fs, sentinel, 1, &parent, &leaf,
		error);
	pl_fs_close(&parent);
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
	pl_fs *parent = NULL;
	char *leaf = NULL;
	if (status == PUBLISHER_OK)
		status = pl_win_parent(fs, path, 0, &parent, &leaf, error);
	char *full = parent && leaf ? pl_join(parent->path, leaf) : NULL;
	wchar_t *name = full ? pl_win_name(full) : NULL;
	if (status == PUBLISHER_OK && !name)
		status = pl_fail(error, PUBLISHER_MEMORY,
			"Directory path allocation failed");
	if (status == PUBLISHER_OK) {
		if (CreateDirectoryW(name, NULL))
			*created = 1;
		else if (GetLastError() != ERROR_ALREADY_EXISTS)
			status = pl_native(error, (int)GetLastError(),
				"Create directory", path);
	}
	if (status == PUBLISHER_OK)
		status = pl_win_hold(parent, full, 0, error);
	if (status == PUBLISHER_OK) {
		free(parent->path);
		parent->path = full;
		full = NULL;
		status = pl_fs_validate(parent, error);
	}
	free(name);
	free(full);
	free(leaf);
	pl_fs_close(&parent);
	return status;
}

static publisher_status pl_stream(pl_fs *fs, const char *path,
	int write, int exclusive, FILE **out, publisher_error *error,
	const char *expected = NULL, uint64_t *size = NULL,
	DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE)
{
	if (!out)
		return pl_fail(error, PUBLISHER_INVALID, "Missing file output");
	*out = NULL;
	pl_fs *parent;
	char *leaf;
	publisher_status status = pl_win_parent(fs, path, 0, &parent, &leaf,
		error);
	if (status != PUBLISHER_OK)
		return status;
	HANDLE handle;
	/* OPEN_ALWAYS validates reparse points before truncation. */
	DWORD access = write ? GENERIC_WRITE : GENERIC_READ;
	if (expected)
		access |= GENERIC_READ;
	DWORD disposition = write && !expected
		? (exclusive ? CREATE_NEW : OPEN_ALWAYS) : OPEN_EXISTING;
	status = pl_win_file(parent, leaf, access, disposition, &handle, error,
		sharing);
	free(leaf);
	pl_fs_close(&parent);
	if (status != PUBLISHER_OK)
		return status;
	BY_HANDLE_FILE_INFORMATION info;
	if (!GetFileInformationByHandle(handle, &info) ||
		(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
		CloseHandle(handle);
		return pl_fail(error, PUBLISHER_CONFLICT,
			"Expected regular file");
	}
	if (expected) {
		char identity[128];
		snprintf(identity, sizeof(identity), "file:%lu:%lu:%lu",
			(unsigned long)info.dwVolumeSerialNumber,
			(unsigned long)info.nFileIndexHigh,
			(unsigned long)info.nFileIndexLow);
		if (strcmp(expected, identity) || info.nNumberOfLinks != 1) {
			CloseHandle(handle);
			return pl_fail(error, PUBLISHER_CONFLICT,
				"Reserved update file changed '%s'", path);
		}
	}
	if (write && !expected && !SetEndOfFile(handle)) {
		DWORD code = GetLastError();
		CloseHandle(handle);
		return pl_native(error, (int)code, "Truncate file", path);
	}
	int flags = expected ? _O_RDWR : write ? _O_WRONLY : _O_RDONLY;
	int descriptor = _open_osfhandle((intptr_t)handle, flags | _O_BINARY);
	if (descriptor < 0) {
		CloseHandle(handle);
		return pl_stream_error(error, errno, "Open descriptor", path);
	}
	FILE *stream = _fdopen(descriptor, expected ? "r+b" :
		write ? "wb" : "rb");
	if (!stream) {
		_close(descriptor);
		return pl_stream_error(error, errno, "Open stream", path);
	}
	if (size)
		*size = ((uint64_t)info.nFileSizeHigh << 32) |
			info.nFileSizeLow;
	*out = stream;
	return PUBLISHER_OK;
}

static publisher_status pl_move(pl_fs *from, const char *source,
	pl_fs *to, const char *dest, int replace, publisher_error *error)
{
	pl_fs *a = NULL, *b = NULL;
	char *leaf_a = NULL, *leaf_b = NULL;
	publisher_status status = pl_win_parent(from, source, 0, &a, &leaf_a,
		error);
	if (status == PUBLISHER_OK)
		status = pl_win_parent(to, dest, 0, &b, &leaf_b, error);
	int kind;
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(from, source, &kind, NULL, error);
	if (status == PUBLISHER_OK && !kind)
		status = pl_native(error, ERROR_FILE_NOT_FOUND, "Move source",
			source);
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(to, dest, &kind, NULL, error);
	if (status == PUBLISHER_OK && kind && !replace)
		status = pl_fail(error, PUBLISHER_CONFLICT,
			"Move destination exists '%s'", dest);
	char *full_a = a && leaf_a ? pl_join(a->path, leaf_a) : NULL;
	char *full_b = b && leaf_b ? pl_join(b->path, leaf_b) : NULL;
	wchar_t *name_a = full_a ? pl_win_name(full_a) : NULL;
	wchar_t *name_b = full_b ? pl_win_name(full_b) : NULL;
	if (status == PUBLISHER_OK && (!name_a || !name_b))
		status = pl_fail(error, PUBLISHER_MEMORY,
			"Move allocation failed");
	if (status == PUBLISHER_OK && !MoveFileExW(name_a, name_b,
		MOVEFILE_WRITE_THROUGH |
			(replace ? MOVEFILE_REPLACE_EXISTING : 0)))
		status = pl_native(error, (int)GetLastError(), "Move", dest);
	free(name_a);
	free(name_b);
	free(full_a);
	free(full_b);
	free(leaf_a);
	free(leaf_b);
	pl_fs_close(&a);
	pl_fs_close(&b);
	return status;
}

publisher_status pl_fs_pin(pl_fs *fs, const char *path, int createparents,
	pl_fs **out, char **absolute, publisher_error *error)
{
	if (!out || *out || !absolute)
		return pl_fail(error, PUBLISHER_INVALID, "Invalid pin outputs");
	*absolute = NULL;
	pl_fs *parent;
	char *leaf;
	publisher_status status = pl_win_parent(fs, path, createparents,
		&parent, &leaf, error);
	int kind;
	if (status == PUBLISHER_OK)
		status = pl_fs_stat(fs, path, &kind, NULL, error);
	if (status == PUBLISHER_OK && kind == 2)
		status = pl_fail(error, PUBLISHER_CONFLICT,
			"Pinned file is directory");
	char *full = parent && leaf ? pl_join(parent->path, leaf) : NULL;
	free(leaf);
	if (status == PUBLISHER_OK && !full)
		status = pl_fail(error, PUBLISHER_MEMORY,
			"Pin allocation failed");
	if (status != PUBLISHER_OK) {
		free(full);
		pl_fs_close(&parent);
		return status;
	}
	*out = parent;
	*absolute = full;
	return PUBLISHER_OK;
}

publisher_status pl_fs_remove(pl_fs *fs, const char *path, int directory,
	publisher_error *error)
{
	int kind;
	publisher_status status = pl_fs_stat(fs, path, &kind, NULL, error);
	if (status != PUBLISHER_OK || !kind)
		return status;
	if (kind != (directory ? 2 : 1))
		return pl_fail(error, PUBLISHER_CONFLICT,
			"Unexpected removal type");
	pl_fs *parent;
	char *leaf;
	status = pl_win_parent(fs, path, 0, &parent, &leaf, error);
	if (status != PUBLISHER_OK)
		return status;
	char *full = pl_join(parent->path, leaf);
	wchar_t *name = full ? pl_win_name(full) : NULL;
	if (!name)
		status = pl_fail(error, PUBLISHER_MEMORY,
			"Removal allocation failed");
	else if (!(directory ? RemoveDirectoryW(name) : DeleteFileW(name)))
		status = pl_native(error, (int)GetLastError(), "Remove", path);
	free(name);
	free(full);
	free(leaf);
	pl_fs_close(&parent);
	return status;
}

publisher_status pl_fs_flush(pl_fs *fs, publisher_error *error)
{
	if (!fs)
		return pl_fail(error, PUBLISHER_INVALID, "Missing directory");
	/* Win32 does not expose POSIX directory fsync. Published file renames
		* use WRITE_THROUGH and each file's data is explicitly
		* flushed. */
	if (!FlushFileBuffers(fs->directory)) {
		DWORD code = GetLastError();
		if (code != ERROR_INVALID_HANDLE && code != ERROR_ACCESS_DENIED)
			return pl_native(error, (int)code, "Flush directory",
				fs->path);
	}
	return PUBLISHER_OK;
}

publisher_status pl_file_flush(FILE *file, publisher_error *error)
{
	if (!file)
		return pl_fail(error, PUBLISHER_INVALID, "Missing stream");
	if (fflush(file))
		return pl_stream_error(error, errno, "Flush stream", "");
	HANDLE handle = (HANDLE)_get_osfhandle(_fileno(file));
	if (!FlushFileBuffers(handle))
		return pl_native(error, (int)GetLastError(), "Flush file", "");
	return PUBLISHER_OK;
}

publisher_status pl_fs_empty(pl_fs *fs, const char *path, int *empty,
	publisher_error *error)
{
	if (!empty)
		return pl_fail(error, PUBLISHER_INVALID,
			"Missing empty output");
	*empty = 0;
	char *sentinel = path && !*path ? strdup("*") :
		pl_join(path ? path : "", "*");
	if (!sentinel)
		return pl_fail(error, PUBLISHER_MEMORY,
			"Path allocation failed");
	pl_fs *parent;
	char *leaf;
	publisher_status status = pl_win_parent(fs, sentinel, 0, &parent, &leaf,
		error);
	free(sentinel);
	free(leaf);
	if (status != PUBLISHER_OK)
		return status;
	char *pattern = pl_join(parent->path, "*");
	wchar_t *name = pattern ? pl_win_name(pattern) : NULL;
	if (!name) {
		free(pattern);
		pl_fs_close(&parent);
		return pl_fail(error, PUBLISHER_MEMORY,
			"Directory allocation failed");
	}
	WIN32_FIND_DATAW entry;
	HANDLE find = FindFirstFileW(name, &entry);
	DWORD code = GetLastError();
	free(name);
	free(pattern);
	if (find == INVALID_HANDLE_VALUE) {
		if (code == ERROR_FILE_NOT_FOUND)
			*empty = 1;
		else
			status = pl_native(error, (int)code, "List directory",
				path);
	} else {
		*empty = 1;
		do {
			if (wcscmp(entry.cFileName, L".") &&
				wcscmp(entry.cFileName, L"..")) {
				*empty = 0;
				break;
			}
		} while (FindNextFileW(find, &entry));
		code = GetLastError();
		if (*empty && code != ERROR_NO_MORE_FILES)
			status = pl_native(error, (int)code, "List directory",
				path);
		FindClose(find);
	}
	pl_fs_close(&parent);
	return status;
}

publisher_status pl_fs_spell(pl_fs *fs, const char *path, char **out,
	publisher_error *error)
{
	if (!out)
		return pl_fail(error, PUBLISHER_INVALID,
			"Missing spelling output");
	*out = NULL;
	if (!fs || !pl_relative(path))
		return pl_fail(error, PUBLISHER_INVALID,
			"Unsafe spelling path");
	int kind;
	publisher_status status = pl_fs_stat(fs, path, &kind, NULL, error);
	if (status != PUBLISHER_OK)
		return status;
	char *result = strdup(path);
	char *full = strdup(fs->path);
	if (!result || !full) {
		free(result);
		free(full);
		return pl_fail(error, PUBLISHER_MEMORY,
			"Spelling allocation failed");
	}
	/* FindFirstFile returns preserved spelling for existing components. */
	char *part = result;
	while (*part) {
		char *slash = strchr(part, '/');
		if (slash)
			*slash = 0;
		char *next = pl_join(full, part);
		wchar_t *native = next ? pl_win_name(next) : NULL;
		WIN32_FIND_DATAW entry;
		HANDLE find = native ? FindFirstFileW(native, &entry) :
			INVALID_HANDLE_VALUE;
		free(native);
		if (find != INVALID_HANDLE_VALUE) {
			char *actual = pl_utf8(entry.cFileName);
			FindClose(find);
			/* Portable names use ASCII case folding, which
				* leaves byte lengths unchanged on Windows. */
			if (actual && strlen(actual) == strlen(part))
				memcpy(part, actual, strlen(part));
			free(actual);
		}
		free(full);
		full = next;
		if (!full) {
			status = pl_fail(error, PUBLISHER_MEMORY,
				"Spelling allocation failed");
			break;
		}
		if (!slash)
			break;
		*slash = '/';
		part = slash + 1;
	}
	free(full);
	if (status != PUBLISHER_OK) {
		free(result);
		return status;
	}
	*out = result;
	return PUBLISHER_OK;
}

publisher_status pl_fs_list(pl_fs *fs, const char *path,
	int (*visit)(const char *name, int kind, void *state), void *state,
	publisher_error *error)
{
	if (!fs || !path || !visit)
		return pl_fail(error, PUBLISHER_INVALID,
			"Invalid list arguments");
	char *sentinel = !*path ? strdup("*") : pl_join(path, "*");
	if (!sentinel)
		return pl_fail(error, PUBLISHER_MEMORY,
			"List allocation failed");
	pl_fs *parent;
	char *leaf;
	publisher_status status = pl_win_parent(fs, sentinel, 0, &parent, &leaf,
		error);
	free(sentinel);
	free(leaf);
	if (status != PUBLISHER_OK)
		return status;
	char *pattern = pl_join(parent->path, "*");
	wchar_t *native = pattern ? pl_win_name(pattern) : NULL;
	free(pattern);
	if (!native) {
		pl_fs_close(&parent);
		return pl_fail(error, PUBLISHER_MEMORY,
			"List allocation failed");
	}
	WIN32_FIND_DATAW entry;
	HANDLE find = FindFirstFileW(native, &entry);
	free(native);
	DWORD code = GetLastError();
	if (find == INVALID_HANDLE_VALUE) {
		if (code != ERROR_FILE_NOT_FOUND)
			status = pl_native(error, (int)code, "List directory",
				path);
	} else {
		for (;;) {
			if (wcscmp(entry.cFileName, L".") &&
				wcscmp(entry.cFileName, L"..")) {
				char *name = pl_utf8(entry.cFileName);
				int kind = entry.dwFileAttributes &
					FILE_ATTRIBUTE_REPARSE_POINT ? 3 :
					(entry.dwFileAttributes &
						FILE_ATTRIBUTE_DIRECTORY ?
						2 : 1);
				if (!name)
					status = pl_fail(error, PUBLISHER_IO,
						"Invalid directory filename");
				else if (!visit(name, kind, state))
					status = pl_fail(error,
						PUBLISHER_CONFLICT,
						"Visitation stopped at '%s'",
						name);
				free(name);
				if (status != PUBLISHER_OK)
					break;
			}
			if (!FindNextFileW(find, &entry)) {
				code = GetLastError();
				if (code != ERROR_NO_MORE_FILES)
					status = pl_native(error, (int)code,
						"List directory", path);
				break;
			}
		}
		FindClose(find);
	}
	pl_fs_close(&parent);
	return status;
}
