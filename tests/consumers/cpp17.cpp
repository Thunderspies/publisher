#include <publisher/publisher.hpp>
#include <string.h>

static_assert(sizeof(publisher::publisher_fingerprint_info) == 64,
	"identity ABI");
static_assert(&publisher::publisher_fingerprint_encode_into ==
	&::publisher_fingerprint_encode_into, "Exact C API import");
static_assert(&publisher::publisher_fingerprint_validate_name ==
	&::publisher_fingerprint_validate_name, "Exact C API import");
static_assert(&publisher::publisher_workspace_launch_settings ==
	&::publisher_workspace_launch_settings, "Exact C API import");
static_assert(&publisher::publisher_capture_version ==
	&::publisher_capture_version, "Exact C API import");
static_assert(&publisher::publisher_write_release ==
	&::publisher_write_release, "Exact C API import");
static_assert(&publisher::publisher_write_channel ==
	&::publisher_write_channel, "Exact C API import");
static_assert(&publisher::publisher_list_channels ==
	&::publisher_list_channels, "Exact C API import");
static_assert(&publisher::publisher_workspace_repositories ==
	&::publisher_workspace_repositories, "Exact C API import");
static_assert(&publisher::publisher_workspace_repository_add ==
	&::publisher_workspace_repository_add, "Exact C API import");
static_assert(&publisher::publisher_workspace_repository_use ==
	&::publisher_workspace_repository_use, "Exact C API import");
static_assert(&publisher::publisher_workspace_repository_remove ==
	&::publisher_workspace_repository_remove, "Exact C API import");
static_assert(&publisher::publisher_workspace_repository_rename ==
	&::publisher_workspace_repository_rename, "Exact C API import");

static_assert(&publisher::publisher_tree_add ==
	&::publisher_tree_add, "Exact C API import");
static_assert(&publisher::publisher_ingestions_free ==
	&::publisher_ingestions_free, "Exact C API import");

static int cancel(const publisher::publisher_progress *event, void *state)
{
	(void)event;
	++*(int *)state;
	return 0;
}

int main()
{
	publisher::publisher_repository_connections *connections = nullptr;
	publisher::publisher_error repository_error{};
	if (publisher::publisher_workspace_repositories(nullptr, &connections,
		&repository_error) != publisher::PUBLISHER_INVALID ||
		connections != nullptr ||
		publisher::publisher_repository_connections_count(nullptr) ||
		publisher::publisher_repository_connections_data(nullptr) !=
			nullptr)
		return 1;
	publisher::publisher_repository_connections_free(&connections);
	publisher::publisher_tree_request request = {"file.bin", nullptr, 0};
	publisher::publisher_buffer *name = nullptr;
	publisher::publisher_error error{};
	publisher::publisher_ingestions *ingested = nullptr;
	if (publisher::publisher_tree_add(nullptr, &request, 1, 0, nullptr,
		nullptr, &ingested, &error) != publisher::PUBLISHER_INVALID ||
		ingested != nullptr)
		return 1;
	publisher::publisher_launch_settings *launch = nullptr;
	const publisher::publisher_launch_info *launch_info =
		publisher::publisher_launch_settings_info(launch);
	if (launch_info != nullptr ||
		publisher::publisher_workspace_launch_settings(nullptr, &launch,
			&error) != publisher::PUBLISHER_INVALID ||
		launch != nullptr)
		return 1;
	publisher::publisher_launch_settings_free(&launch);
	const char expected[] = "bin/costume.bin";
	publisher::publisher_status status =
		publisher::publisher_normalize_name("BIN\\COSTUME.BIN", &name,
			&error);

	if (status != publisher::PUBLISHER_OK)
		return 1;
	int mismatch = publisher::publisher_buffer_size(name) !=
		sizeof(expected) - 1 ||
		memcmp(publisher::publisher_buffer_data(name), expected,
			sizeof(expected) - 1);
	publisher::publisher_buffer_free(&name);
	if (mismatch || name != nullptr)
		return 1;
	publisher::publisher_fingerprint_info fingerprint{};
	fingerprint.name_sha256[0] = 17;
	fingerprint.metadata_sha256[31] = 255;
	publisher::publisher_buffer *encoded = nullptr;
	status = publisher::publisher_fingerprint_encode(&fingerprint,
		&encoded, &error);
	if (status != publisher::PUBLISHER_OK)
		return 1;
	publisher::publisher_fingerprint_info decoded{};
	status = publisher::publisher_fingerprint_decode(
		(const char *)publisher::publisher_buffer_data(encoded),
		&decoded, &error);
	publisher::publisher_buffer_free(&encoded);
	if (status != publisher::PUBLISHER_OK || encoded != nullptr ||
		memcmp(&decoded, &fingerprint, sizeof(decoded)))
		return 1;
	int calls = 0;
	publisher::publisher_release *release = nullptr;
	status = publisher::publisher_read_release(".", "consumer", cancel,
		&calls, &release, &error);
	return status != publisher::PUBLISHER_CANCELLED || release != nullptr ||
		!calls;
}
