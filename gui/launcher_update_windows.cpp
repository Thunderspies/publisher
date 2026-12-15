#include "launcher_update_windows.h"
#include "../src/internal.h"
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <wchar.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>

static publisher_status windows_error(const char *message, DWORD code,
	publisher_error *error)
{
	char detail[128];
	snprintf(detail, sizeof(detail), "%s (Windows error %lu).", message,
		(unsigned long)code);
	publisher_status status = px_fail(error, PUBLISHER_IO, detail);
	if (error)
		error->native_code = (int)code;
	return status;
}

void launcher_update_discard(launcher_update_file *file)
{
	if (*file->path) {
		DeleteFileW(file->path);
		*file->path = 0;
	}
}

publisher_status launcher_update_stage(launcher_update_file *file,
	FILE **stream, publisher_error *error)
{
	px_clear(error);
	*stream = nullptr;
	DWORD length = GetModuleFileNameW(nullptr, file->application,
		ARRAYSIZE(file->application));
	if (!length)
		return windows_error("Cannot locate the launcher",
			GetLastError(), error);
	wchar_t path[ARRAYSIZE(file->path)];
	if (length + ARRAYSIZE(file->token) + 5 > ARRAYSIZE(path))
		return px_fail(error, PUBLISHER_CAPACITY,
			"The launcher path is too long to update.");
	ULONGLONG nonce;
	if (BCryptGenRandom(nullptr, (BYTE *)&nonce, sizeof(nonce),
	    BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
		return px_fail(error, PUBLISHER_IO,
			"Cannot generate a temporary file name.");
	swprintf(file->token, ARRAYSIZE(file->token), L"%016llx", nonce);
	swprintf(path, ARRAYSIZE(path), L"%ls.%ls.tmp",
		file->application, file->token);
	HANDLE handle = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0,
		NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
	if (handle == INVALID_HANDLE_VALUE)
		return windows_error("Cannot create the launcher update",
			GetLastError(), error);
	int fd = _open_osfhandle((intptr_t)handle, _O_RDWR | _O_BINARY);
	if (fd >= 0)
		*stream = _fdopen(fd, "w+b");
	if (!*stream) {
		int code = errno;
		if (fd >= 0)
			_close(fd);
		else
			CloseHandle(handle);
		DeleteFileW(path);
		publisher_status status = px_fail(error, PUBLISHER_IO,
			"Cannot open the launcher update for download.");
		if (error)
			error->native_code = code;
		return status;
	}
	wmemcpy(file->path, path, wcslen(path) + 1);
	return PUBLISHER_OK;
}

static const wchar_t backup_token[] = L"PUBLISHER_LAUNCHER_BACKUP_TOKEN";

/* Windows keeps the previous image mapped until the old process exits. */
void launcher_update_cleanup()
{
	wchar_t token[17];
	DWORD size = GetEnvironmentVariableW(backup_token, token,
		ARRAYSIZE(token));
	if (!size)
		return;
	SetEnvironmentVariableW(backup_token, nullptr);
	if (size != 16 || wcsspn(token, L"0123456789abcdef") != size)
		return;
	wchar_t path[MAX_PATH];
	DWORD length = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
	if (!length || length + size + 6 > ARRAYSIZE(path))
		return;
	swprintf(path + length, ARRAYSIZE(path) - length, L".%ls.old", token);
	for (int i = 0; i < 50; i++) {
		if (DeleteFileW(path))
			break;
		DWORD code = GetLastError();
		if (code != ERROR_SHARING_VIOLATION &&
		    code != ERROR_ACCESS_DENIED)
			break;
		Sleep(50);
	}
}

publisher_status launcher_update_run(launcher_update_file *file,
	publisher_error *error)
{
	px_clear(error);
	const wchar_t *target = file->application;
	wchar_t backup[MAX_PATH];
	swprintf(backup, ARRAYSIZE(backup), L"%ls.%ls.old", target,
		file->token);
	wchar_t command[MAX_PATH + 2];
	swprintf(command, ARRAYSIZE(command), L"\"%ls\"", target);

	/* Never overwrite an existing backup or a concurrent replacement. */
	if (!MoveFileW(target, backup))
		return windows_error("Cannot move the current launcher",
			GetLastError(), error);
	bool replaced = MoveFileW(file->path, target);
	STARTUPINFOW startup = {};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process = {};
	bool started = replaced &&
		SetEnvironmentVariableW(backup_token, file->token) &&
		CreateProcessW(target, command, nullptr, nullptr, FALSE, 0,
			nullptr, nullptr, &startup, &process);
	DWORD code = GetLastError();
	SetEnvironmentVariableW(backup_token, nullptr);
	if (!started) {
		if ((replaced && !MoveFileW(target, file->path)) ||
		    !MoveFileW(backup, target))
			return windows_error("Restore the launcher from its "
				".old backup", GetLastError(), error);
		return windows_error("Cannot replace or restart the launcher",
			code, error);
	}
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	*file->path = 0;
	return PUBLISHER_OK;
}
