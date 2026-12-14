#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <errno.h>
#include <msiquery.h>
#include <winhttp.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static const wchar_t staged_name[] = L"\\publisher-launcher.download";
static const wchar_t stage_prefix[] = L"Publisher-";

static UINT error_message(MSIHANDLE install, const wchar_t *message)
{
	MSIHANDLE record = MsiCreateRecord(0);
	if (record) {
		MsiRecordSetStringW(record, 0, message);
		MsiProcessMessage(install, INSTALLMESSAGE_ERROR, record);
		MsiCloseHandle(record);
	}
	return ERROR_INSTALL_FAILURE;
}

static UINT error_code(MSIHANDLE install, const wchar_t *message, DWORD code)
{
	wchar_t text[256];
	swprintf(text, ARRAYSIZE(text), L"%ls (%lu).", message,
		(unsigned long)code);
	return error_message(install, text);
}

static int hex_digit(wchar_t value)
{
	if (value >= L'0' && value <= L'9')
		return value - L'0';
	if (value >= L'a' && value <= L'f')
		return value - L'a' + 10;
	if (value >= L'A' && value <= L'F')
		return value - L'A' + 10;
	return -1;
}

static BOOL parse_digest(const wchar_t *value, BYTE digest[32])
{
	if (wcslen(value) != 64)
		return FALSE;
	for (size_t i = 0; i < 32; ++i) {
		int high = hex_digit(value[2 * i]);
		int low = hex_digit(value[2 * i + 1]);
		if (high < 0 || low < 0)
			return FALSE;
		digest[i] = (BYTE)(high * 16 + low);
	}
	return TRUE;
}

static BOOL staged_path(const wchar_t *directory, wchar_t path[MAX_PATH])
{
	size_t length = wcslen(directory);
	if (length + ARRAYSIZE(staged_name) > MAX_PATH)
		return FALSE;
	memcpy(path, directory, length * sizeof(*path));
	memcpy(path + length, staged_name, sizeof(staged_name));
	return TRUE;
}

static BOOL create_stage(wchar_t directory[MAX_PATH])
{
	static const wchar_t hex[] = L"0123456789abcdef";
	BYTE random[16];
	DWORD length = GetTempPathW(MAX_PATH, directory);
	if (!length || length + ARRAYSIZE(stage_prefix) + sizeof(random) * 2 +
		ARRAYSIZE(staged_name) > MAX_PATH)
		return FALSE;
	if (BCryptGenRandom(NULL, random, sizeof(random),
		BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
		return FALSE;
	memcpy(directory + length, stage_prefix,
		sizeof(stage_prefix) - sizeof(wchar_t));
	size_t offset = length + ARRAYSIZE(stage_prefix) - 1;
	for (size_t i = 0; i < sizeof(random); ++i) {
		directory[offset++] = hex[random[i] >> 4];
		directory[offset++] = hex[random[i] & 15];
	}
	directory[offset] = L'\0';
	return CreateDirectoryW(directory, NULL);
}

static void discard_stage(const wchar_t *directory)
{
	const wchar_t *leaf = wcsrchr(directory, L'\\');
	if (!leaf || wcsncmp(leaf + 1, stage_prefix,
		ARRAYSIZE(stage_prefix) - 1) != 0)
		return;
	const wchar_t *suffix = leaf + ARRAYSIZE(stage_prefix);
	if (wcslen(suffix) != 32)
		return;
	for (; *suffix; ++suffix)
		if (hex_digit(*suffix) < 0)
			return;
	wchar_t path[MAX_PATH];
	if (staged_path(directory, path)) {
		DeleteFileW(path);
		RemoveDirectoryW(directory);
	}
}

static BOOL read_auth_header(wchar_t *header, DWORD capacity)
{
	static const wchar_t prefix[] = L"Authorization: Bearer ";
	const DWORD offset = ARRAYSIZE(prefix) - 1;
	memcpy(header, prefix, sizeof(prefix));
	SetLastError(ERROR_SUCCESS);
	DWORD count = GetEnvironmentVariableW(L"GH_TOKEN", header + offset,
		capacity - offset);
	if (!count && GetLastError() == ERROR_ENVVAR_NOT_FOUND) {
		HKEY user;
		LSTATUS result = RegOpenCurrentUser(KEY_QUERY_VALUE, &user);
		if (result == ERROR_SUCCESS) {
			DWORD bytes = (capacity - offset) * sizeof(*header);
			result = RegGetValueW(user, L"Environment", L"GH_TOKEN",
				RRF_RT_REG_SZ, NULL, header + offset, &bytes);
			RegCloseKey(user);
			if (result == ERROR_SUCCESS)
				count = (DWORD)wcslen(header + offset);
			else if (result != ERROR_FILE_NOT_FOUND &&
				result != ERROR_PATH_NOT_FOUND)
				return FALSE;
		}
	}
	if (!count) {
		header[0] = L'\0';
		return TRUE;
	}
	if (count >= capacity - offset)
		return FALSE;
	return wcsspn(header + offset,
		L"ABCDEFGHIJKLMNOPQRSTUVWXYZ"
		L"abcdefghijklmnopqrstuvwxyz0123456789_-.") == count;
}

static BOOL read_asset(HINTERNET request, HANDLE file, ULONGLONG size,
	const BYTE expected[32])
{
	BCRYPT_ALG_HANDLE algorithm = NULL;
	BCRYPT_HASH_HANDLE hash = NULL;
	BOOL verified = FALSE;
	if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
		NULL, 0) < 0)
		return FALSE;
	if (BCryptCreateHash(algorithm, &hash, NULL, 0, NULL, 0, 0) >= 0) {
		BYTE data[16384];
		DWORD count;
		ULONGLONG received = 0;
		while (WinHttpReadData(request, data, sizeof(data), &count)) {
			if (!count) {
				BYTE digest[32];
				size_t digest_size = sizeof(digest);
				verified = received == size &&
					BCryptFinishHash(hash, digest,
						(ULONG)digest_size, 0) >= 0 &&
					!memcmp(digest, expected, digest_size);
				break;
			}
			DWORD written;
			if (count > size - received ||
				BCryptHashData(hash, data, count, 0) < 0 ||
				!WriteFile(file, data, count, &written, NULL) ||
				count != written)
				break;
			received += count;
		}
		BCryptDestroyHash(hash);
	}
	BCryptCloseAlgorithmProvider(algorithm, 0);
	return verified;
}

static HINTERNET connect_url(HINTERNET session, const wchar_t *url,
	BOOL initial, const wchar_t **path)
{
	URL_COMPONENTS parts = {0};
	wchar_t host[256];
	parts.dwStructSize = sizeof(parts);
	parts.lpszHostName = host;
	parts.dwHostNameLength = ARRAYSIZE(host);
	parts.dwUrlPathLength = (DWORD)-1;
	parts.dwUserNameLength = (DWORD)-1;
	parts.dwPasswordLength = (DWORD)-1;
	if (!WinHttpCrackUrl(url, 0, 0, &parts))
		return NULL;
	if (parts.nScheme != INTERNET_SCHEME_HTTPS ||
		parts.nPort != INTERNET_DEFAULT_HTTPS_PORT ||
		parts.dwUserNameLength || parts.dwPasswordLength ||
		!parts.dwUrlPathLength || parts.lpszUrlPath[0] != L'/' ||
		(initial && (_wcsicmp(host, L"api.github.com") != 0 ||
			wcsncmp(parts.lpszUrlPath, L"/repos/", 7) != 0 ||
			!wcsstr(parts.lpszUrlPath, L"/releases/assets/")))) {
		SetLastError(ERROR_WINHTTP_INVALID_URL);
		return NULL;
	}
	*path = parts.lpszUrlPath;
	return WinHttpConnect(session, host, parts.nPort, 0);
}

static BOOL receive_response(HINTERNET request, const wchar_t *auth,
	DWORD *response)
{
	static const wchar_t headers[] = L"Accept: application/octet-stream\r\n"
		L"X-GitHub-Api-Version: 2022-11-28";
	DWORD length = sizeof(*response);
	if (auth && (!WinHttpAddRequestHeaders(request, headers, (DWORD)-1,
		WINHTTP_ADDREQ_FLAG_ADD) || (*auth &&
		!WinHttpAddRequestHeaders(request, auth, (DWORD)-1,
			WINHTTP_ADDREQ_FLAG_ADD))))
		return FALSE;
	return WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
		WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
		WinHttpReceiveResponse(request, NULL) &&
		WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE |
			WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
			response, &length, WINHTTP_NO_HEADER_INDEX);
}

static BOOL is_redirect(DWORD response)
{
	return response == 301 || response == 302 || response == 303 ||
		response == 307 || response == 308;
}

static UINT fetch_asset(MSIHANDLE install, const wchar_t *asset, HANDLE file,
	ULONGLONG size, const BYTE digest[32])
{
	wchar_t auth[1024] = {0};
	if (!read_auth_header(auth, ARRAYSIZE(auth))) {
		SecureZeroMemory(auth, sizeof(auth));
		return error_message(install,
			L"GH_TOKEN is not a valid GitHub access token.");
	}
	BOOL authenticated = *auth != L'\0';
	HINTERNET session = WinHttpOpen(L"Sweet Tea Installer",
		WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
		WINHTTP_NO_PROXY_BYPASS, 0);
	if (!session) {
		SecureZeroMemory(auth, sizeof(auth));
		return error_code(install, L"Cannot open an HTTPS session",
			GetLastError());
	}

	DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
	UINT result = ERROR_INSTALL_FAILURE;
	if (!WinHttpSetTimeouts(session, 10000, 10000, 30000, 30000) ||
		!WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY,
			&policy, sizeof(policy))) {
		result = error_code(install,
			L"Cannot configure the HTTPS session", GetLastError());
		goto close_session;
	}

	wchar_t redirect[4096];
	for (int hop = 0; hop < 5; ++hop) {
		const wchar_t *path = NULL;
		HINTERNET connection = connect_url(session,
			hop ? redirect : asset, hop == 0, &path);
		if (!connection) {
			result = error_code(install,
				L"Cannot open the GitHub URL", GetLastError());
			break;
		}
		HINTERNET request = WinHttpOpenRequest(connection, L"GET", path,
			NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
			WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE);
		BOOL follow = FALSE;
		DWORD response = 0;
		if (!request || !receive_response(request, hop ? NULL : auth,
			&response)) {
			result = error_code(install,
				L"Cannot download the launcher from GitHub",
				GetLastError());
		} else if (response == 200) {
			if (read_asset(request, file, size, digest))
				result = ERROR_SUCCESS;
			else
				result = error_message(install,
					L"The launcher download failed size "
					L"or SHA-256 verification.");
		} else if (is_redirect(response)) {
			DWORD length = sizeof(redirect);
			if (!WinHttpQueryHeaders(request,
				WINHTTP_QUERY_LOCATION,
				WINHTTP_HEADER_NAME_BY_INDEX, redirect, &length,
				WINHTTP_NO_HEADER_INDEX))
				result = error_code(install,
					L"Cannot read the GitHub redirect",
					GetLastError());
			else if (hop == 4)
				result = error_message(install,
					L"Too many GitHub download redirects.");
			else
				follow = TRUE;
		} else if (response == 401 || response == 403 ||
			response == 404) {
			const wchar_t *message = authenticated
				? L"GitHub denied access to the launcher attachment. "
				  L"Check that GH_TOKEN has read access"
				: L"Cannot access the launcher attachment. For private "
				  L"releases, set GH_TOKEN in your Windows user environment";
			result = error_code(install, message, response);
		} else {
			result = error_code(install,
				L"GitHub declined the download", response);
		}
		if (!hop)
			SecureZeroMemory(auth, sizeof(auth));
		if (request)
			WinHttpCloseHandle(request);
		WinHttpCloseHandle(connection);
		if (!follow)
			break;
	}

close_session:
	SecureZeroMemory(auth, sizeof(auth));
	WinHttpCloseHandle(session);
	return result;
}

__declspec(dllexport) UINT WINAPI RestoreGameFolder(MSIHANDLE install)
{
	static const wchar_t key[] = L"Software\\Publisher\\Launcher";
	HKEY user;
	if (RegOpenCurrentUser(KEY_QUERY_VALUE, &user) != ERROR_SUCCESS)
		return ERROR_SUCCESS;

	DWORD bytes = 0;
	LSTATUS found = RegGetValueW(user, key, L"GameDirectory", RRF_RT_REG_SZ,
		NULL, NULL, &bytes);
	UINT status = ERROR_SUCCESS;
	if (found == ERROR_SUCCESS && bytes > sizeof(wchar_t)) {
		wchar_t *path = malloc(bytes);
		if (!path) {
			status = ERROR_INSTALL_FAILURE;
		} else {
			found = RegGetValueW(user, key, L"GameDirectory",
				RRF_RT_REG_SZ, NULL, path, &bytes);
			if (found == ERROR_SUCCESS && *path)
				status = MsiSetPropertyW(install, L"GAMEFOLDER", path);
			free(path);
		}
	}
	RegCloseKey(user);
	return status;
}

__declspec(dllexport) UINT WINAPI DownloadLauncher(MSIHANDLE install)
{
	wchar_t asset[1024], sha256[65], size[24], directory[MAX_PATH];
	DWORD asset_length = ARRAYSIZE(asset);
	DWORD digest_length = ARRAYSIZE(sha256);
	DWORD size_length = ARRAYSIZE(size);
	BYTE digest[32];
	if (MsiGetPropertyW(install, L"LauncherAssetUrl", asset,
		&asset_length) || MsiGetPropertyW(install, L"LauncherSha256",
		sha256, &digest_length) ||
		MsiGetPropertyW(install, L"LauncherSize", size, &size_length) ||
		!parse_digest(sha256, digest) ||
		wcsspn(size, L"0123456789") != size_length)
		return error_message(install,
			L"The MSI has invalid launcher download data.");
	errno = 0;
	ULONGLONG bytes = _wcstoui64(size, NULL, 10);
	if (!bytes || errno == ERANGE)
		return error_message(install,
			L"The MSI has an invalid launcher size.");
	if (!create_stage(directory))
		return error_message(install,
			L"Cannot create a temporary launcher download.");

	wchar_t path[MAX_PATH];
	if (!staged_path(directory, path)) {
		RemoveDirectoryW(directory);
		return error_message(install,
			L"The temporary launcher file path is too long.");
	}
	HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE) {
		DWORD code = GetLastError();
		discard_stage(directory);
		return error_code(install,
			L"Cannot create the temporary launcher file", code);
	}
	UINT result = fetch_asset(install, asset, file, bytes, digest);
	CloseHandle(file);
	if (result == ERROR_SUCCESS && MsiSetPropertyW(install,
		L"LauncherDownloadFolder", directory) != ERROR_SUCCESS)
		result = error_message(install,
			L"Cannot stage the launcher for installation.");
	if (result != ERROR_SUCCESS)
		discard_stage(directory);
	return result;
}

__declspec(dllexport) UINT WINAPI DiscardDownload(MSIHANDLE install)
{
	wchar_t directory[MAX_PATH];
	DWORD length = ARRAYSIZE(directory);
	if (!MsiGetPropertyW(install, L"CustomActionData", directory, &length))
		discard_stage(directory);
	return ERROR_SUCCESS;
}
