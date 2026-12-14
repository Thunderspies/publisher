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
	static const wchar_t prefix[] = L"Sweet-Tea-update-";
	static const wchar_t suffix[] = L".msi";
	static const wchar_t hex[] = L"0123456789abcdef";
	px_clear(error);
	*stream = NULL;
	wchar_t path[ARRAYSIZE(file->path)];
	DWORD length = GetTempPathW(ARRAYSIZE(path), path);
	if (!length)
		return windows_error("Cannot find the temporary folder",
			GetLastError(), error);
	BYTE random[16];
	if (length >= ARRAYSIZE(path) || length + ARRAYSIZE(prefix) - 1 +
	    sizeof(random) * 2 + ARRAYSIZE(suffix) > ARRAYSIZE(path))
		return px_fail(error, PUBLISHER_CAPACITY,
			"The temporary folder path is too long.");
	if (BCryptGenRandom(NULL, random, sizeof(random),
	    BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
		return px_fail(error, PUBLISHER_IO,
			"Cannot generate a temporary installer name.");
	wmemcpy(path + length, prefix, ARRAYSIZE(prefix) - 1);
	wchar_t *out = path + length + ARRAYSIZE(prefix) - 1;
	for (size_t i = 0; i < sizeof(random); ++i) {
		*out++ = hex[random[i] >> 4];
		*out++ = hex[random[i] & 15];
	}
	wmemcpy(out, suffix, ARRAYSIZE(suffix));
	HANDLE handle = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0,
		NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, NULL);
	if (handle == INVALID_HANDLE_VALUE)
		return windows_error("Cannot create the temporary installer",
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
			"Cannot open the temporary installer for download.");
		if (error)
			error->native_code = code;
		return status;
	}
	wmemcpy(file->path, path, (size_t)(out - path) + ARRAYSIZE(suffix));
	return PUBLISHER_OK;
}

publisher_status launcher_update_run(launcher_update_file *file,
	publisher_error *error)
{
	static const wchar_t program[] = L"\\msiexec.exe";
	px_clear(error);
	wchar_t directory[MAX_PATH];
	UINT length = GetSystemDirectoryW(directory, ARRAYSIZE(directory));
	if (!length)
		return windows_error("Cannot find Windows Installer",
			GetLastError(), error);
	if (length > ARRAYSIZE(directory) - ARRAYSIZE(program))
		return px_fail(error, PUBLISHER_CAPACITY,
			"The Windows Installer path is too long.");
	wchar_t application[MAX_PATH];
	wmemcpy(application, directory, length);
	wmemcpy(application + length, program, ARRAYSIZE(program));
	wchar_t command[ARRAYSIZE(application) + ARRAYSIZE(file->path) + 32];
	if (swprintf(command, ARRAYSIZE(command),
	    L"\"%ls\" /i \"%ls\" /norestart", application, file->path) < 0)
		return px_fail(error, PUBLISHER_CAPACITY,
			"The launcher update command is too long.");
	STARTUPINFOW startup = {};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process = {};
	if (!CreateProcessW(application, command, NULL, NULL, FALSE, 0, NULL,
	    directory, &startup, &process))
		return windows_error("Cannot start Windows Installer",
			GetLastError(), error);
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	/* Windows Installer needs the source after the launcher exits. */
	*file->path = 0;
	return PUBLISHER_OK;
}
