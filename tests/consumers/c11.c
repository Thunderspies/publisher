#include <publisher/publisher.h>
#include <string.h>

_Static_assert(sizeof(publisher_fingerprint_info) == 64, "identity ABI");

static int cancel(const publisher_progress *event, void *state)
{
	(void)event;
	++*(int *)state;
	return 0;
}

int main(void)
{
	publisher_repository_versions *inventory = NULL;
	publisher_error inventory_error = {0};
	if (publisher_list_versions(NULL, &inventory, &inventory_error) !=
		PUBLISHER_INVALID || inventory != NULL ||
		publisher_repository_versions_count(NULL) != 0 ||
		publisher_repository_versions_data(NULL) != NULL)
		return 1;
	publisher_repository_versions_free(&inventory);
	publisher_repository_connections *connections = NULL;
	if (publisher_workspace_repositories(NULL, &connections,
		&inventory_error) != PUBLISHER_INVALID || connections != NULL ||
		publisher_repository_connections_count(NULL) != 0 ||
		publisher_repository_connections_data(NULL) != NULL ||
		publisher_workspace_repository_add(NULL, "private", ".",
			&inventory_error) != PUBLISHER_INVALID ||
		publisher_workspace_repository_use(NULL, "private",
			&inventory_error) != PUBLISHER_INVALID ||
		publisher_workspace_repository_remove(NULL, "private",
			&inventory_error) != PUBLISHER_INVALID ||
		publisher_workspace_repository_rename(NULL, "private", "public",
			&inventory_error) != PUBLISHER_INVALID)
		return 1;
	publisher_repository_connections_free(&connections);
	publisher_init_options init = {0};
	init.release_file = "";
	publisher_workspace *workspace = NULL;
	publisher_error init_error = {0};
	if (publisher_workspace_init("unused", &init, NULL, NULL, &workspace,
		&init_error) != PUBLISHER_INVALID || workspace != NULL)
		return 1;
	publisher_tree_request request = {"file.bin", NULL, 0};
	publisher_buffer *name = NULL;
	publisher_error error = {0};
	publisher_channels *channels = NULL;
	if (publisher_list_channels(NULL, &channels, &error) !=
		PUBLISHER_INVALID || channels != NULL)
		return 1;
	publisher_version *stateless = NULL;
	if (publisher_capture_version(NULL, NULL, NULL,
		NULL, PUBLISHER_COMPRESSION_AUTO, NULL, NULL, &stateless,
		&error) != PUBLISHER_INVALID || stateless != NULL ||
		publisher_write_release(NULL, NULL, NULL, NULL, &error) !=
			PUBLISHER_INVALID ||
		publisher_write_channel(NULL, "test", "base001", NULL, NULL,
			&error) != PUBLISHER_INVALID)
		return 1;
	publisher_ingestions *ingested = NULL;
	if (publisher_tree_add(NULL, &request, 1, 0, NULL, NULL,
		&ingested, &error) != PUBLISHER_INVALID ||
		ingested != NULL)
		return 1;
	publisher_launch_settings *launch = NULL;
	const publisher_launch_info *launch_info =
		publisher_launch_settings_info(launch);
	if (launch_info != NULL ||
		publisher_workspace_launch_settings(NULL, &launch, &error) !=
			PUBLISHER_INVALID || launch != NULL)
		return 1;
	publisher_launch_settings_free(&launch);
	const char expected[] = "bin/costume.bin";
	publisher_status status = publisher_normalize_name("BIN\\COSTUME.BIN",
		&name, &error);

	if (status != PUBLISHER_OK)
		return 1;
	int mismatch = publisher_buffer_size(name) != sizeof(expected) - 1 ||
		memcmp(publisher_buffer_data(name), expected,
			sizeof(expected) - 1);
	publisher_buffer_free(&name);
	if (mismatch || name != NULL)
		return 1;
	publisher_fingerprint_info fingerprint = {0};
	fingerprint.name_sha256[0] = 17;
	fingerprint.metadata_sha256[31] = 255;
	publisher_buffer *encoded = NULL;
	status = publisher_fingerprint_encode(&fingerprint, &encoded, &error);
	if (status != PUBLISHER_OK)
		return 1;
	publisher_fingerprint_info decoded = {0};
	status = publisher_fingerprint_decode(
		(const char *)publisher_buffer_data(encoded), &decoded, &error);
	publisher_buffer_free(&encoded);
	if (status != PUBLISHER_OK || encoded != NULL ||
		memcmp(&decoded, &fingerprint, sizeof(decoded)))
		return 1;
	publisher_file_info info = {0};
	info.name = "bin/test";
	info.sha256 = "e3b0c44298fc1c149afbf4c8996fb92427"
		"ae41e4649b934ca495991b7852b855";
	info.logical_sha256 = info.sha256;
	info.logical_md5 = "d41d8cd98f00b204e9800998ecf8427e";
	publisher_version *version = NULL;
	status = publisher_version_encode(&info, &encoded, &error);
	if (status == PUBLISHER_OK)
		status = publisher_version_decode(
			publisher_buffer_data(encoded),
			publisher_buffer_size(encoded), NULL, &version, &error);
	publisher_buffer_free(&encoded);
	if (status != PUBLISHER_OK)
		return 1;
	mismatch = strlen(publisher_version_info(version)->version) != 128;
	publisher_version_free(&version);
	if (mismatch)
		return 1;
	int calls = 0;
	publisher_release *release = NULL;
	status = publisher_read_release(".", "consumer", cancel, &calls,
		&release, &error);
	return status != PUBLISHER_CANCELLED || release != NULL || !calls;
}
