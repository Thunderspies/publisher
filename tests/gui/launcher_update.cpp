#include "../../gui/launcher_update_windows.h"
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

int main(int argc, char **argv)
{
	if (argc != 2 || strcmp(argv[1], "test-update"))
		return 2;
	launcher_update_file file = {};
	publisher_error error = {};
	FILE *output = nullptr;
	if (launcher_update_stage(&file, &output, &error) != PUBLISHER_OK) {
		fprintf(stderr, "%s\n", error.message);
		return 1;
	}
	if (fclose(output))
		return 1;

	/* An empty image cannot start. Roll back before trying a real one. */
	SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
	if (launcher_update_run(&file, &error) != PUBLISHER_IO ||
	    !CopyFileW(L"release.exe", file.path, FALSE)) {
		fprintf(stderr, "Rollback failed: %s\n", error.message);
		return 1;
	}
	if (launcher_update_run(&file, &error) != PUBLISHER_OK) {
		fprintf(stderr, "%s\n", error.message);
		launcher_update_discard(&file);
		return 1;
	}
	return 0;
}
