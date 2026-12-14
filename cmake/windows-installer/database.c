#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <msiquery.h>
#include <stdio.h>
#include <stdlib.h>

static UINT absolute_path(const wchar_t *name, wchar_t **path)
{
	DWORD capacity = GetFullPathNameW(name, 0, NULL, NULL);
	if (!capacity)
		return GetLastError();

	wchar_t *buffer = malloc((size_t)capacity * sizeof(*buffer));
	if (!buffer)
		return ERROR_NOT_ENOUGH_MEMORY;
	DWORD length = GetFullPathNameW(name, capacity, buffer, NULL);
	if (!length || length >= capacity) {
		UINT status = length ? ERROR_INSUFFICIENT_BUFFER : GetLastError();
		free(buffer);
		return status;
	}
	*path = buffer;
	return ERROR_SUCCESS;
}

static UINT execute_query(MSIHANDLE database, const wchar_t *query,
	const wchar_t *path)
{
	MSIHANDLE view = 0;
	UINT status = MsiDatabaseOpenViewW(database, query, &view);
	if (status != ERROR_SUCCESS)
		return status;

	MSIHANDLE record = 0;
	if (path) {
		record = MsiCreateRecord(1);
		status = record ? MsiRecordSetStreamW(record, 1, path) :
			ERROR_NOT_ENOUGH_MEMORY;
	}
	if (status == ERROR_SUCCESS)
		status = MsiViewExecute(view, record);
	if (record)
		MsiCloseHandle(record);
	MsiCloseHandle(view);
	return status;
}

int wmain(int argc, wchar_t **argv)
{
	wchar_t *directory = NULL;
	wchar_t *payload = NULL;
	wchar_t *downloader = NULL;
	MSIHANDLE database = 0;
	const wchar_t *action = L"resolve table directory";
	UINT status = absolute_path(L".", &directory);
	if (status == ERROR_SUCCESS) {
		action = L"resolve payload path";
		status = absolute_path(L"payload.cab", &payload);
	}
	if (status == ERROR_SUCCESS) {
		action = L"resolve downloader path";
		status = absolute_path(L"Download.dll", &downloader);
	}
	if (status == ERROR_SUCCESS) {
		action = L"create database";
		status = MsiOpenDatabaseW(L"launcher.msi", MSIDBOPEN_CREATE,
			&database);
	}
	for (int i = 1; status == ERROR_SUCCESS && i < argc; ++i) {
		action = argv[i];
		status = MsiDatabaseImportW(database, directory, argv[i]);
	}
	if (status == ERROR_SUCCESS) {
		action = L"embed payload";
		status = execute_query(database,
			L"INSERT INTO `_Streams` (`Name`, `Data`) "
			L"VALUES ('payload.cab', ?)", payload);
	}
	if (status == ERROR_SUCCESS) {
		action = L"create Binary table";
		status = execute_query(database,
			L"CREATE TABLE `Binary` (`Name` CHAR(72) NOT NULL, "
			L"`Data` OBJECT NOT NULL PRIMARY KEY `Name`)", NULL);
	}
	if (status == ERROR_SUCCESS) {
		action = L"embed downloader";
		status = execute_query(database,
			L"INSERT INTO `Binary` (`Name`, `Data`) "
			L"VALUES ('LauncherDownloader', ?)", downloader);
	}
	if (status == ERROR_SUCCESS) {
		action = L"commit database";
		status = MsiDatabaseCommit(database);
	}
	if (database)
		MsiCloseHandle(database);
	free(downloader);
	free(payload);
	free(directory);
	if (status != ERROR_SUCCESS)
		fwprintf(stderr, L"MSI authoring failed (%ls) with error %u\n",
			action, status);
	return status != ERROR_SUCCESS;
}
