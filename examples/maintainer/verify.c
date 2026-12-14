#include "common.h"
#include <string.h>

static int run(int argc, char **argv)
{
	if (argc != 4) {
		fputs("Usage: maintainer-verify FILE_ROOT RELEASE_ROOT "
			"RELEASE_NAME\n", stderr);
		return 2;
	}
	maintainer_begin();
	publisher_error error = {0};
	publisher_release *release = NULL;
	publisher_status status = publisher_read_release(argv[2], argv[3],
		maintainer_progress, NULL, &release, &error);
	if (status != PUBLISHER_OK)
		return maintainer_error(status, &error);
	const publisher_release_info *info =
		publisher_release_info_get(release);
	const char *repositories[] = {argv[1]};
	int result = 0;
	for (size_t i = 0; i < info->entry_count; ++i) {
		const publisher_release_entry *entry = &info->entries[i];
		publisher_version *version = NULL;
		status = publisher_read_version(repositories, 1, NULL,
			entry->version, maintainer_progress, NULL, &version,
			&error);
		if (status == PUBLISHER_OK)
			status = publisher_verify_version(repositories, 1,
				version,
				maintainer_progress, NULL, &error);
		publisher_version_free(&version);
		if (status != PUBLISHER_OK) {
			result = maintainer_error(status, &error);
			break;
		}
		if ((i + 1) % 1000 == 0 || i + 1 == info->entry_count)
			fprintf(stderr, "Verified %zu / %zu versions\n", i + 1,
				info->entry_count);
	}
	if (!result)
		printf("Verified %s (%zu versions).\n", argv[3],
			info->entry_count);
	publisher_release_free(&release);
	return result;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
	return maintainer_wmain(argc, argv, run);
}
#else
int main(int argc, char **argv)
{
	return run(argc, argv);
}
#endif
