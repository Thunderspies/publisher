#include "../support.hpp"
#include <publisher/publisher.h>
#include <gtest/gtest.h>

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

class Storage : public ::testing::Test
{
protected:
	publisher_test::TemporaryDirectory temporary;
	std::filesystem::path root = temporary.path;
	publisher_workspace *workspace = nullptr;
	publisher_error error = {};
	std::string input;
	std::string logical_name;
	publisher_header_recipe recipe = {PUBLISHER_HEADER_AUTO, 0, 0};
	publisher_compression_policy policy = PUBLISHER_COMPRESSION_AUTO;
	void SetUp() override
	{
		publisher_init_options options = {};
		ASSERT_EQ(PUBLISHER_OK,
			publisher_workspace_init(
				(root / "workspace").string().c_str(), &options,
				nullptr, nullptr, &workspace, &error))
			<< error.message;
	}
	void TearDown() override
	{
		publisher_workspace_close(&workspace);
	}
	void source(const std::string &bytes, const char *name,
		publisher_file_kind placement,
		const publisher_header_recipe *header = nullptr,
		publisher_compression_policy compression =
			PUBLISHER_COMPRESSION_DEFAULT)
	{
		input = (root / "source").string();
		publisher_test::write(input, bytes);
		logical_name = name;
		recipe = header ? *header : publisher_header_recipe{
			placement == PUBLISHER_LOOSE ? PUBLISHER_HEADER_NONE :
				PUBLISHER_HEADER_AUTO, 0, 0};
		const auto fallback = placement == PUBLISHER_LOOSE
			? PUBLISHER_COMPRESSION_NEVER
			: PUBLISHER_COMPRESSION_AUTO;
		policy = compression == PUBLISHER_COMPRESSION_DEFAULT
			? fallback : compression;
	}
	publisher_status capture(publisher_version **out,
		publisher_progress_fn progress = nullptr, void *state = nullptr)
	{
		std::string files = (root / "workspace/files").string();
		return publisher_capture_version(files.c_str(), input.c_str(),
			logical_name.c_str(), &recipe, policy,
			progress, state, out, &error);
	}
	std::string identity_for(const char *name)
	{
		const char *sha = "00000000000000000000000000000000"
			"00000000000000000000000000000000";
		publisher_file_info info{};
		info.name = name;
		info.encoding = PUBLISHER_RAW;
		info.sha256 = sha;
		info.logical_sha256 = sha;
		info.logical_md5 = "00000000000000000000000000000000";
		publisher_buffer *bytes = nullptr;
		EXPECT_EQ(publisher_version_encode(&info, &bytes, &error),
			PUBLISHER_OK) << error.message;
		publisher_version *version = nullptr;
		EXPECT_EQ(publisher_version_decode(
			publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), nullptr,
			&version, &error),
			PUBLISHER_OK) << error.message;
		std::string identity = version
			? publisher_version_info(version)->version : "";
		publisher_version_free(&version);
		publisher_buffer_free(&bytes);
		return identity;
	}
};

TEST_F(Storage, FingerprintOnlyLookupAuthenticatesMetadata)
{
	source("payload", "game.exe", PUBLISHER_LOOSE);
	publisher_version *captured = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&captured)) << error.message;
	std::string identity = publisher_version_info(captured)->version;
	publisher_version_free(&captured);
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	publisher_version *resolved = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_read_version(providers, 1, nullptr,
		identity.c_str(), nullptr, nullptr, &resolved, &error))
		<< error.message;
	EXPECT_STREQ("game.exe", publisher_version_info(resolved)->name);
	publisher_version_free(&resolved);
	publisher_test::write(std::filesystem::path(files) / "versions" /
		(identity + ".json"), "corrupt metadata");
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_read_version(providers, 1,
		nullptr, identity.c_str(), nullptr, nullptr, &resolved,
		&error));
	EXPECT_EQ(nullptr, resolved);
	std::filesystem::remove(std::filesystem::path(files) / "versions" /
		(identity + ".json"));
	EXPECT_EQ(PUBLISHER_NOT_FOUND, publisher_read_version(providers, 1,
		nullptr, identity.c_str(), nullptr, nullptr, &resolved,
		&error));
	EXPECT_NE(nullptr, strstr(error.message, identity.c_str()));
}

TEST_F(Storage, CaptureAndVerifyCompressedAsset)
{
	publisher_header_recipe recipe = {PUBLISHER_HEADER_PREFIX, 8, 0};
	source(std::string(65536, 'a'), "bin/test.bin", PUBLISHER_ASSET,
		&recipe);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	const auto *info = publisher_version_info(version);
	ASSERT_NE(nullptr, info);
	EXPECT_EQ(PUBLISHER_ZLIB, info->encoding);
	EXPECT_LT(info->stored_size, info->size);
	EXPECT_EQ(8u, info->header_size);
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	EXPECT_EQ(PUBLISHER_OK, publisher_verify_version(providers, 1, version,
		nullptr, nullptr, &error))
		<< error.message;
	publisher_version_free(&version);
}

TEST_F(Storage, CaptureKeepsLogicalHashAndHeaderWithCompression)
{
	std::string bytes(65536, 'x');
	bytes[0] = 4;
	bytes[1] = bytes[2] = bytes[3] = 0;
	const char *name = "textures/test.texture";
	const char *logical = "330ba3937cad2a5cb9944f42f7d86203a"
		"cffe1c10341e905482f306cb0481527";
	source(bytes, name, PUBLISHER_AUTO);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	const auto *info = publisher_version_info(version);
	ASSERT_NE(nullptr, info);
	EXPECT_EQ(PUBLISHER_ZLIB, info->encoding);
	EXPECT_EQ(PUBLISHER_HEADER_U32LE, info->header_recipe.mode);
	EXPECT_EQ(4u, info->header_size);
	EXPECT_STREQ(logical, info->logical_sha256);
	EXPECT_STRNE(logical, info->sha256);
	const std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	publisher_version *resolved = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_read_version(providers, 1, name,
		info->version, nullptr, nullptr, &resolved, &error))
		<< error.message;
	EXPECT_EQ(PUBLISHER_OK, publisher_verify_version(providers, 1,
		resolved, nullptr, nullptr, &error)) << error.message;
	publisher_repository_versions *inventory = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_list_versions(files.c_str(),
		&inventory, &error)) << error.message;
	ASSERT_EQ(1u, publisher_repository_versions_count(inventory));
	const auto &item = publisher_repository_versions_data(inventory)[0];
	EXPECT_STREQ(info->version, item.version);
	publisher_repository_versions_free(&inventory);
	publisher_version_free(&resolved);
	publisher_version_free(&version);
}

TEST_F(Storage, DirectCaptureRecordsInventoryWithoutChangingWorkspaceState)
{
	std::string files = (root / "standalone/files").string();
	std::string input = (root / "standalone-source").string();
	publisher_test::write(input, std::string(32768, 'x'));
	std::string database = publisher_test::read(
		root / "workspace/.publisher/state.sqlite3");
	publisher_header_recipe recipe = {PUBLISHER_HEADER_PREFIX, 8, 0};
	publisher_version *version = nullptr;
	ASSERT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"bin/test.bin", &recipe,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &version, &error),
		PUBLISHER_OK) << error.message;
	const auto *info = publisher_version_info(version);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, "bin/test.bin");
	EXPECT_EQ(info->encoding, PUBLISHER_ZLIB);
	EXPECT_EQ(info->header_size, 8u);
	const char *providers[] = {files.c_str()};
	EXPECT_EQ(publisher_verify_version(providers, 1, version, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_FALSE(std::filesystem::exists(root / "standalone/.publisher"));
	EXPECT_TRUE(std::filesystem::is_regular_file(
		std::filesystem::u8path(files) /
		".publisher/repository.sqlite3"));
	EXPECT_EQ(publisher_test::read(
		root / "workspace/.publisher/state.sqlite3"), database);
	publisher_selections *selections = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selections,
		&error), PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_count(selections), 0u);
	publisher_selections_free(&selections);
	publisher_version_free(&version);
}

namespace {

struct StreamInput {
	std::string bytes;
	publisher_status terminal = PUBLISHER_OK;
	size_t offset = 0;
	bool eof = false;
};

static publisher_status read_stream_input(void *state, void *data,
	size_t capacity, size_t *count)
{
	auto *input = static_cast<StreamInput *>(state);
	/* Split the first length word, then return short chunks. */
	const size_t limit = input->offset ? 131 : 1;
	*count = input->bytes.copy(static_cast<char *>(data),
		capacity < limit ? capacity : limit, input->offset);
	input->offset += *count;
	if (*count)
		return PUBLISHER_OK;
	input->eof = true;
	return input->terminal;
}

}

TEST_F(Storage, StreamCaptureMatchesCompressedFileAcrossShortReads)
{
	StreamInput stream{std::string(600000, 'x')};
	stream.bytes[0] = 4;
	stream.bytes[1] = stream.bytes[2] = stream.bytes[3] = 0;
	const char *name = "textures/test.texture";
	source(stream.bytes, name, PUBLISHER_ASSET);
	publisher_version *from_file = nullptr;
	ASSERT_EQ(capture(&from_file), PUBLISHER_OK) << error.message;
	const auto *original = publisher_version_info(from_file);
	std::string digest = original->logical_sha256;
	std::string version = original->version;
	publisher_version_free(&from_file);

	const auto files = (root / "streamed").u8string();
	publisher_version *captured = nullptr;
	ASSERT_EQ(publisher_capture_stream(files.c_str(), read_stream_input,
		&stream, stream.bytes.size(), digest.c_str(), name, nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &captured,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_TRUE(stream.eof);
	const auto *info = publisher_version_info(captured);
	ASSERT_NE(info, nullptr);
	EXPECT_EQ(version, info->version);
	EXPECT_EQ(info->encoding, PUBLISHER_ZLIB);
	EXPECT_EQ(info->header_recipe.mode, PUBLISHER_HEADER_U32LE);
	EXPECT_EQ(info->header_size, 4u);
	const char *providers[] = {files.c_str()};
	EXPECT_EQ(publisher_verify_version(providers, 1, captured, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	publisher_version_free(&captured);

	publisher_repository_versions *inventory = nullptr;
	ASSERT_EQ(publisher_list_versions(files.c_str(), &inventory, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_repository_versions_count(inventory), 1u);
	const auto *row = publisher_repository_versions_data(inventory);
	EXPECT_STREQ(row->name, name);
	EXPECT_EQ(row->version, version);
	EXPECT_GT(row->last_added_unix_ms, 0);
	publisher_repository_versions_free(&inventory);
}

TEST_F(Storage, StreamCaptureChecksEofEvenForEmptyInput)
{
	const auto files = (root / "streamed").u8string();
	const char *empty = "e3b0c44298fc1c149afbf4c8996fb924"
		"27ae41e4649b934ca495991b7852b855";
	StreamInput stream{};
	publisher_version *captured = nullptr;
	ASSERT_EQ(publisher_capture_stream(files.c_str(), read_stream_input,
		&stream, 0, empty, "empty.txt", nullptr,
		PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr, &captured,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_TRUE(stream.eof);
	const auto *info = publisher_version_info(captured);
	ASSERT_NE(info, nullptr);
	EXPECT_EQ(info->size, 0u);
	EXPECT_EQ(info->encoding, PUBLISHER_RAW);
	EXPECT_STREQ(info->logical_sha256, empty);
	const char *providers[] = {files.c_str()};
	EXPECT_EQ(publisher_verify_version(providers, 1, captured, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	publisher_version_free(&captured);
}

TEST_F(Storage, StreamFailuresLogContextBeforePublishingAnyContent)
{
	const auto files = (root / "streamed").u8string();
	const char *name = "manual/en.txt";
	const char *abc = "ba7816bf8f01cfea414140de5dae2223"
		"b00361a396177a9cb410ff61f20015ad";
	auto reject = [&](StreamInput stream, publisher_status expected,
		const char *reason, publisher_read_fn reader,
		publisher_error *detail) {
		SCOPED_TRACE(reason);
		publisher_diagnostic event{};
		auto old = publisher_set_thread_logger({
			[](const publisher_diagnostic *e, void *state) {
				if (!strcmp(e->operation, "capture_stream"))
					*(publisher_diagnostic *)state = *e;
			}, &event});
		publisher_version *captured = nullptr;
		auto result = publisher_capture_stream(files.c_str(), reader,
			&stream, 3, abc, name, nullptr,
			PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr,
			&captured, detail);
		publisher_set_thread_logger(old);
		EXPECT_EQ(result, expected);
		EXPECT_EQ(captured, nullptr);
		publisher_version_free(&captured);
		if (detail) {
			EXPECT_EQ(detail->status, expected);
			EXPECT_NE(detail->message[0], 0);
		}
		EXPECT_STREQ(event.level, "error");
		EXPECT_STREQ(event.domain, "publisher");
		EXPECT_STREQ(event.reason, reason);
		EXPECT_EQ(event.status, expected);
		EXPECT_EQ(files, event.location);
		EXPECT_STREQ(name, event.resource);
	};
	reject({"abd"}, PUBLISHER_INTEGRITY, "checksum_mismatch",
		read_stream_input, nullptr);
	reject({"ab"}, PUBLISHER_CONFLICT, "length_mismatch",
		read_stream_input, &error);
	reject({"abcd"}, PUBLISHER_CONFLICT, "length_mismatch",
		read_stream_input, &error);
	/* The producer can fail after returning all declared bytes. */
	reject({"abc", PUBLISHER_IO}, PUBLISHER_IO, "read_failed",
		read_stream_input, &error);
	reject({"a", PUBLISHER_CANCELLED}, PUBLISHER_CANCELLED, "cancelled",
		read_stream_input, &error);
	auto overflow = [](void *, void *, size_t capacity, size_t *count) {
		*count = capacity + 1;
		return PUBLISHER_OK;
	};
	reject({"abc"}, PUBLISHER_INVALID, "invalid_count", overflow, &error);
	reject({"abc"}, PUBLISHER_INVALID, "invalid_request", nullptr, &error);
	for (const char *dir : {"objects", "versions"}) {
		auto path = root / "streamed" / dir;
		EXPECT_TRUE(!std::filesystem::exists(path) ||
			std::filesystem::is_empty(path));
	}
	publisher_repository_versions *inventory = nullptr;
	ASSERT_EQ(publisher_list_versions(files.c_str(), &inventory, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_repository_versions_count(inventory), 0u);
	publisher_repository_versions_free(&inventory);
}

TEST_F(Storage, StatelessCaptureReusesIdenticalVersionsAndRetainsOldOnes)
{
	std::string files = (root / "standalone/files").string();
	std::string input = (root / "standalone-source").string();
	publisher_test::write(input, "first payload");
	publisher_version *original = nullptr, *same = nullptr;
	publisher_version *changed = nullptr;
	ASSERT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"bin/test.bin", nullptr,
		PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr, &original,
		&error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"bin/test.bin", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &same, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_STREQ(publisher_version_info(original)->version,
		publisher_version_info(same)->version);
	publisher_header_recipe recipe = {PUBLISHER_HEADER_PREFIX, 4, 0};
	ASSERT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"bin/test.bin", &recipe,
		PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr, &changed,
		&error),
		PUBLISHER_OK) << error.message;
	EXPECT_STRNE(publisher_version_info(original)->version,
		publisher_version_info(changed)->version);
	const char *providers[] = {files.c_str()};
	for (const auto *version : {original, same, changed})
		EXPECT_EQ(publisher_verify_version(providers, 1, version,
			nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
	publisher_version_free(&original);
	publisher_version_free(&same);
	publisher_version_free(&changed);
}

TEST_F(Storage, StatelessCaptureRejectsInvalidRequestsWithoutOutput)
{
	std::string files = (root / "standalone/files").string();
	std::string input = (root / "standalone-source").string();
	publisher_test::write(input, "payload");
	publisher_version *version = nullptr;
	const char *repositories[] = {nullptr, "", "https://invalid/files"};
	for (const char *repository : repositories) {
		EXPECT_EQ(publisher_capture_version(repository, input.c_str(),
			"bin/test.bin", nullptr,
			PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &version,
			&error), PUBLISHER_INVALID);
		EXPECT_EQ(version, nullptr);
	}
	EXPECT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"BIN/test.bin", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &version, &error),
		PUBLISHER_INVALID);
	const publisher_header_recipe invalid_header{
		PUBLISHER_HEADER_AUTO, 1, 0};
	EXPECT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"bin/test.bin", &invalid_header, PUBLISHER_COMPRESSION_AUTO,
		nullptr, nullptr, &version, &error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"bin/test.bin", nullptr,
		PUBLISHER_COMPRESSION_DEFAULT, nullptr, nullptr, &version,
		&error),
		PUBLISHER_INVALID);
	EXPECT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"bin/test.bin", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, nullptr, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(version, nullptr);
	EXPECT_FALSE(std::filesystem::exists(files));
}

TEST_F(Storage, StatelessCaptureRejectsSourcesInsideItsOutputRoot)
{
	std::string files = (root / "standalone/files").string();
	std::string input = (std::filesystem::path(files) / "input").string();
	publisher_test::write(input, "payload");
	publisher_version *version = nullptr;
	EXPECT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"bin/test.bin", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &version, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(version, nullptr);
	EXPECT_EQ(publisher_test::read(input), "payload");
	EXPECT_FALSE(std::filesystem::exists(
		std::filesystem::path(files) / "versions"));
}

TEST_F(Storage, StatelessCaptureRejectsCorruptReusedObjectsAndMetadata)
{
	std::string files = (root / "standalone/files").string();
	std::string input = (root / "standalone-source").string();
	publisher_test::write(input, "payload");
	publisher_version *original = nullptr, *result = nullptr;
	ASSERT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"game.exe", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &original,
		&error),
		PUBLISHER_OK) << error.message;
	const auto *info = publisher_version_info(original);
	auto object = std::filesystem::path(files) / "objects" / info->sha256;
	publisher_test::write(object, "corrupt");
	EXPECT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"game.exe", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &result, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(result, nullptr);
	EXPECT_EQ(publisher_test::read(object), "corrupt");
	publisher_test::write(object, "payload");
	auto descriptor = std::filesystem::path(files) / "versions" /
		(std::string(info->version) + ".json");
	publisher_test::write(descriptor, "corrupt metadata");
	EXPECT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"game.exe", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &result, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(result, nullptr);
	EXPECT_EQ(publisher_test::read(descriptor), "corrupt metadata");
	publisher_version_free(&original);
}

TEST_F(Storage, StatelessCaptureCanCancelAfterPublishingOnlyObjects)
{
	std::string files = (root / "standalone/files").string();
	std::string input = (root / "standalone-source").string();
	publisher_test::write(input, "payload");
	auto cancel = [](const publisher_progress *event, void *) -> int {
		return strcmp(event->phase, "publish") ||
			strncmp(event->path, "versions/", 9);
	};
	publisher_version *result = nullptr;
	EXPECT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"game.exe", nullptr,
		PUBLISHER_COMPRESSION_AUTO, cancel, nullptr, &result, &error),
		PUBLISHER_CANCELLED);
	EXPECT_EQ(result, nullptr);
	EXPECT_FALSE(std::filesystem::is_empty(
		std::filesystem::path(files) / "objects"));
	auto versions = std::filesystem::path(files) / "versions";
	EXPECT_TRUE(!std::filesystem::exists(versions) ||
		std::filesystem::is_empty(versions));
}

TEST_F(Storage, StatelessCaptureRejectsChangingSources)
{
	std::string files = (root / "standalone/files").string();
	std::string input = (root / "standalone-source").string();
	publisher_test::write(input, std::string(1024 * 1024, 'x'));
	bool changed = false;
	struct Context {
		std::string *path;
		bool *changed;
	} context{&input, &changed};
	auto mutate = [](const publisher_progress *event, void *opaque) {
		auto *context = static_cast<Context *>(opaque);
		if (!strcmp(event->phase, "capture") && event->completed &&
			!*context->changed) {
			publisher_test::write(*context->path, "changed");
			*context->changed = true;
		}
		return 1;
	};
	publisher_version *result = nullptr;
	EXPECT_EQ(publisher_capture_version(files.c_str(), input.c_str(),
		"game.exe", nullptr,
		PUBLISHER_COMPRESSION_AUTO, mutate, &context, &result, &error),
		PUBLISHER_CONFLICT);
	EXPECT_TRUE(changed);
	EXPECT_EQ(result, nullptr);
}

#ifndef _WIN32
TEST_F(Storage, StatelessCaptureRejectsSymbolicSourceAndRepositoryPaths)
{
	std::string files = (root / "standalone/files").string();
	auto input = root / "standalone-source";
	publisher_test::write(input, "payload");
	auto link = root / "source-link";
	std::filesystem::create_symlink(input, link);
	publisher_version *result = nullptr;
	EXPECT_EQ(publisher_capture_version(files.c_str(),
		link.string().c_str(), "game.exe", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &result, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(result, nullptr);
	std::filesystem::create_directories(files);
	auto output_link = root / "output-link";
	std::filesystem::create_directory_symlink(files, output_link);
	EXPECT_EQ(publisher_capture_version(output_link.string().c_str(),
		input.string().c_str(), "game.exe", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &result, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(result, nullptr);
	EXPECT_TRUE(std::filesystem::is_empty(files));
}
#endif

#ifdef _WIN32
TEST_F(Storage, StatelessCaptureRejectsUnicodeCaseAliasInsideRepository)
{
	auto directory = root / std::filesystem::u8path("\xc3\x84 Files");
	auto alias = root / std::filesystem::u8path("\xc3\xa4 Files");
	publisher_test::write(directory / "source.bin", "payload");
	std::string files = directory.u8string();
	std::string source = (alias / "source.bin").u8string();
	publisher_version *result = nullptr;
	EXPECT_EQ(publisher_capture_version(files.c_str(), source.c_str(),
		"bin/test.bin", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &result, &error),
		PUBLISHER_INVALID) << error.message;
	publisher_version_free(&result);
	EXPECT_FALSE(std::filesystem::exists(directory / "objects"));
}

TEST_F(Storage, StatelessCaptureRejectsShortAliasInsideRepository)
{
	auto directory = root / "Long Repository Files";
	publisher_test::write(directory / "source.bin", "payload");
	DWORD size = GetShortPathNameW(directory.c_str(), nullptr, 0);
	if (!size)
		GTEST_SKIP() << "Short names unavailable";
	std::wstring shortened(size, L'\0');
	DWORD length = GetShortPathNameW(directory.c_str(), shortened.data(),
		size);
	ASSERT_GT(length, 0u);
	ASSERT_LT(length, size);
	shortened.resize(length);
	if (shortened == directory.wstring())
		GTEST_SKIP() << "Filesystem has no short alias";
	std::string files = std::filesystem::path(shortened).u8string();
	std::string source = (directory / "source.bin").u8string();
	publisher_version *result = nullptr;
	EXPECT_EQ(publisher_capture_version(files.c_str(), source.c_str(),
		"bin/test.bin", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &result, &error),
		PUBLISHER_INVALID) << error.message;
	publisher_version_free(&result);
	EXPECT_FALSE(std::filesystem::exists(directory / "objects"));
}
#endif

TEST_F(Storage, StatelessReleaseWritesCanonicalUnresolvedReferences)
{
	std::string releases = (root / "standalone/releases").string();
	std::string identity = identity_for("bin/unavailable.bin");
	publisher_release_entry entry = {"bin/unavailable.bin",
		identity.c_str(), PUBLISHER_ASSET, "piggs/base.hogg"};
	publisher_release_info info{};
	info.name = "base001";
	info.entries = &entry;
	info.entry_count = 1;
	ASSERT_EQ(publisher_write_release(releases.c_str(), &info, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	publisher_buffer *canonical = nullptr;
	ASSERT_EQ(publisher_release_encode(&info, &canonical, &error),
		PUBLISHER_OK);
	std::string expected((const char *)publisher_buffer_data(canonical),
		publisher_buffer_size(canonical));
	const auto path = std::filesystem::path(releases) /
		"snapshots/base001.bin";
	const auto binary = publisher_test::read(path);
	EXPECT_LT(binary.size(), expected.size());
	EXPECT_EQ(binary.find(identity), std::string::npos);
	ASSERT_GT(binary.size(), 20u);
	EXPECT_EQ(binary[20], 0);
	publisher_buffer_free(&canonical);
	publisher_release *read = nullptr;
	ASSERT_EQ(publisher_read_release(releases.c_str(), "base001", nullptr,
		nullptr, &read, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_release_info_get(read)->entry_count, 1u);
	ASSERT_EQ(publisher_release_encode(publisher_release_info_get(read),
		&canonical, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(std::string((const char *)publisher_buffer_data(canonical),
		publisher_buffer_size(canonical)), expected);
	publisher_buffer_free(&canonical);
	EXPECT_FALSE(std::filesystem::exists(root / "standalone/.publisher"));
	EXPECT_FALSE(std::filesystem::exists(root / "standalone/files"));
	publisher_release_free(&read);
	EXPECT_EQ(publisher_write_release(releases.c_str(), &info, nullptr,
		nullptr, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(path), binary);

	const std::string invalid[] = {binary.substr(0, binary.size() - 1),
		binary + 'x', binary.substr(0, 8) + std::string(4, '\xff') +
		binary.substr(12)};
	for (const auto &bytes : invalid) {
		publisher_test::write(path, bytes);
		EXPECT_EQ(publisher_read_release(releases.c_str(), "base001",
			nullptr, nullptr, &read, &error), PUBLISHER_INTEGRITY);
		EXPECT_EQ(read, nullptr);
	}
}

TEST_F(Storage, CompressesSnapshotOnlyWhenItSavesSpace)
{
	const std::string releases = (root / "releases").u8string();
	const std::string identity = identity_for("game.exe");
	publisher_release_entry entry = {"game.exe", identity.c_str(),
		PUBLISHER_LOOSE, nullptr};
	const std::string argument(4096, 'x');
	const char *arguments[] = {argument.c_str()};
	publisher_release_info info{};
	info.name = "compressible";
	info.entries = &entry;
	info.entry_count = 1;
	info.entrypoint = "game.exe";
	info.run_arguments = arguments;
	info.run_argument_count = 1;
	ASSERT_EQ(publisher_write_release(releases.c_str(), &info, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	const auto path = root / "releases/snapshots/compressible.bin";
	const auto binary = publisher_test::read(path);
	ASSERT_GT(binary.size(), 20u);
	EXPECT_EQ(binary[20], 1);
	EXPECT_LT(binary.size(), argument.size());
	publisher_release *read = nullptr;
	ASSERT_EQ(publisher_read_release(releases.c_str(), info.name, nullptr,
		nullptr, &read, &error), PUBLISHER_OK) << error.message;
	const auto *actual = publisher_release_info_get(read);
	EXPECT_STREQ(actual->entrypoint, info.entrypoint);
	ASSERT_EQ(actual->run_argument_count, 1u);
	EXPECT_STREQ(actual->run_arguments[0], argument.c_str());
	publisher_release_free(&read);

	std::string invalid_flags = binary;
	invalid_flags[20] = 2;
	const std::string invalid[] = {binary.substr(0, binary.size() - 1),
		binary + 'x', invalid_flags};
	for (const auto &bytes : invalid) {
		publisher_test::write(path, bytes);
		EXPECT_EQ(publisher_read_release(releases.c_str(), info.name,
			nullptr, nullptr, &read, &error), PUBLISHER_INTEGRITY);
		EXPECT_EQ(read, nullptr);
	}
}

TEST_F(Storage, StatelessReleaseRejectsInvalidRootsFieldsAndCancellation)
{
	std::string releases = (root / "standalone/releases").string();
	publisher_release_info info{};
	info.name = "base001";
	const char *repositories[] = {nullptr, "", "https://invalid/releases"};
	for (const char *repository : repositories)
		EXPECT_EQ(publisher_write_release(repository, &info, nullptr,
			nullptr, &error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_write_release(releases.c_str(), nullptr, nullptr,
		nullptr, &error), PUBLISHER_INVALID);
	info.name = "Bad.Name";
	EXPECT_EQ(publisher_write_release(releases.c_str(), &info, nullptr,
		nullptr, &error), PUBLISHER_INVALID);
	info.name = "base001";
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	EXPECT_EQ(publisher_write_release(releases.c_str(), &info, cancel,
		nullptr, &error), PUBLISHER_CANCELLED);
	EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(releases) /
		"snapshots/base001.bin"));
}

TEST_F(Storage, StatelessChannelValidatesTargetAndPreservesPreviousPointer)
{
	std::string releases = (root / "standalone/releases").string();
	publisher_release_info info{};
	info.name = "base001";
	ASSERT_EQ(publisher_write_release(releases.c_str(), &info, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_write_channel(releases.c_str(), "live", "base001",
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	auto pointer = std::filesystem::path(releases) / "channels/live.json";
	std::string original = publisher_test::read(pointer);
	EXPECT_EQ(original,
		"{\"release\":\"base001\","
		"\"schema\":\"publisher.channel/1\"}\n");
	EXPECT_EQ(publisher_write_channel(releases.c_str(), "live", "absent",
		nullptr, nullptr, &error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(publisher_test::read(pointer), original);
	publisher_test::write(std::filesystem::path(releases) /
		"snapshots/corrupt.bin", "corrupt");
	EXPECT_EQ(publisher_write_channel(releases.c_str(), "live", "corrupt",
		nullptr, nullptr, &error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(publisher_test::read(pointer), original);
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	EXPECT_EQ(publisher_write_channel(releases.c_str(), "live", "base001",
		cancel, nullptr, &error), PUBLISHER_CANCELLED);
	EXPECT_EQ(publisher_test::read(pointer), original);
	publisher_test::write(pointer, "broken old pointer");
	EXPECT_EQ(publisher_write_channel(releases.c_str(), "live", "base001",
		nullptr, nullptr, &error), PUBLISHER_OK);
	EXPECT_EQ(publisher_test::read(pointer), original);
}

TEST_F(Storage, ReassigningPinnedChannelRefreshesStaleSnapshotDigest)
{
	auto releases = (root / "workspace/releases").string();
	auto pointer = root / "workspace/releases/channels/live.json";
	publisher_release_info info{};
	info.name = "second";
	ASSERT_EQ(publisher_write_release(releases.c_str(), &info, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	const std::string prefix = R"({"release":"second",)"
		R"("schema":"publisher.channel/2","snapshot_sha256":")";
	auto stale = prefix + std::string(64, '0') + "\"}\n";
	publisher_test::write(pointer, stale);
	EXPECT_EQ(publisher_workspace_channel_set(workspace, "live", "missing",
		&error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(publisher_test::read(pointer), stale);
	ASSERT_EQ(publisher_workspace_channel_set(workspace, "live", "second",
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(pointer), prefix +
		"670e0dfb2aea84853de9d800380eac0f"
		"358474984fb64d4bcf91df57bf658f53\"}\n");
}

TEST_F(Storage, GuardedPromotionRequiresTheReviewedChannelAndSnapshot)
{
	const auto root_path = root / "workspace/releases";
	auto releases = root_path.u8string();
	for (const auto *name : {"base", "patch"}) {
		publisher_release_info info{};
		info.name = name;
		ASSERT_EQ(publisher_write_release(releases.c_str(), &info,
			nullptr, nullptr, &error), PUBLISHER_OK);
	}
	auto set = [&](const char *name) {
		return publisher_workspace_channel_set(workspace, "live",
			name, &error);
	};
	ASSERT_EQ(set("base"), PUBLISHER_OK);
	const auto channel = root_path / "channels/live.json";
	const auto snapshot = root_path / "snapshots/base.bin";
	const auto original = publisher_test::read(channel);
	const auto bytes = publisher_test::read(snapshot);
	char revision[65] = {};
	auto review = [&]() {
		publisher_release *base = nullptr;
		ASSERT_EQ(publisher_read_channel_revision(releases.c_str(),
			"live", nullptr, nullptr, &base, revision, &error),
			PUBLISHER_OK) << error.message;
		EXPECT_STREQ(publisher_release_info_get(base)->name, "base");
		publisher_release_free(&base);
	};
	auto promote = [&]() {
		return publisher_write_channel_if_revision(releases.c_str(),
			"live", "patch", revision, nullptr, nullptr, &error);
	};
	ASSERT_NO_FATAL_FAILURE(review());
	EXPECT_EQ(publisher_write_channel_if_revision(releases.c_str(),
		"live", "patch", "broken", nullptr, nullptr, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(publisher_write_channel_if_revision(releases.c_str(),
		"live", "missing", revision, nullptr, nullptr, &error),
		PUBLISHER_NOT_FOUND);
	const auto sibling = root_path / "channels/other.json";
	std::error_code ec;
	std::filesystem::create_hard_link(channel, sibling, ec);
	if (!ec) {
		ASSERT_NO_FATAL_FAILURE(review());
		EXPECT_EQ(publisher_write_channel_if_revision(releases.c_str(),
			"other", "patch", revision, nullptr, nullptr, &error),
			PUBLISHER_CONFLICT);
		std::filesystem::remove(sibling);
		ASSERT_NO_FATAL_FAILURE(review());
	}
	ASSERT_EQ(set("patch"), PUBLISHER_OK);
	ASSERT_EQ(set("base"), PUBLISHER_OK);
	EXPECT_EQ(promote(), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(channel), original);

	ASSERT_NO_FATAL_FAILURE(review());
	publisher_test::write(snapshot,
		R"({"archives":{"new.hogg":[]},"entrypoint":null,)"
		R"("loose":[],"name":"base","run_arguments":[],)"
		R"("schema":"publisher.release/1"})" "\n");
	EXPECT_EQ(promote(), PUBLISHER_CONFLICT) << error.message;
	EXPECT_EQ(publisher_test::read(channel), original);
	publisher_test::write(snapshot, bytes);
	ASSERT_NO_FATAL_FAILURE(review());
	auto cancel = [](const publisher_progress *, void *state) {
		auto w = (publisher_workspace *)state;
		EXPECT_EQ(publisher_workspace_channel_set(w, "live", "patch",
			nullptr), PUBLISHER_BUSY);
		EXPECT_EQ(publisher_workspace_channel_remove(w, "live",
			nullptr), PUBLISHER_BUSY);
		return 0;
	};
	EXPECT_EQ(publisher_write_channel_if_revision(releases.c_str(),
		"live", "patch", revision, cancel, workspace, &error),
		PUBLISHER_CANCELLED);
	EXPECT_EQ(publisher_test::read(channel), original);
	EXPECT_EQ(promote(), PUBLISHER_OK) << error.message;
	EXPECT_NE(publisher_test::read(channel).find("patch"),
		std::string::npos);
	EXPECT_EQ(promote(), PUBLISHER_CONFLICT);
	ASSERT_EQ(publisher_workspace_channel_remove(workspace, "live", &error),
		PUBLISHER_OK);
	EXPECT_EQ(promote(), PUBLISHER_CONFLICT);
	EXPECT_FALSE(std::filesystem::exists(channel));

	publisher_test::write(channel,
		R"({"schema":"publisher.channel/2","release":"base",)"
		R"("snapshot_sha256":")" + std::string(64, '0') + "\"}\n");
	publisher_release *base = nullptr;
	publisher_diagnostic event{};
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *e, void *state) {
			if (!strcmp(e->operation, "channel_revision"))
				*(publisher_diagnostic *)state = *e;
		}, &event});
	EXPECT_EQ(publisher_read_channel_revision(releases.c_str(), "live",
		nullptr, nullptr, &base, revision, nullptr),
		PUBLISHER_INTEGRITY);
	publisher_set_thread_logger(old);
	EXPECT_STREQ(event.reason, "pin_mismatch");
	EXPECT_STREQ(event.resource, "base");
	EXPECT_NE(std::string(event.location).find("live.json"),
		std::string::npos);
	EXPECT_EQ(base, nullptr);
	EXPECT_STREQ(revision, "");
	publisher_release_free(&base);
}

TEST_F(Storage, StatelessChannelRejectsInvalidRootsAndUnsafeDestination)
{
	std::string releases = (root / "standalone/releases").string();
	publisher_release_info info{};
	info.name = "base001";
	ASSERT_EQ(publisher_write_release(releases.c_str(), &info, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	const char *repositories[] = {nullptr, "", "https://invalid/releases"};
	for (const char *repository : repositories)
		EXPECT_EQ(publisher_write_channel(repository, "live", "base001",
			nullptr, nullptr, &error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_write_channel(releases.c_str(), "Bad.Name",
		"base001", nullptr, nullptr, &error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_write_channel(releases.c_str(), "live", "Bad.Name",
		nullptr, nullptr, &error), PUBLISHER_INVALID);
	auto pointer = std::filesystem::path(releases) / "channels/live.json";
	std::filesystem::create_directories(pointer);
	publisher_test::write(pointer / "keep", "retained");
	EXPECT_EQ(publisher_write_channel(releases.c_str(), "live", "base001",
		nullptr, nullptr, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(pointer / "keep"), "retained");
}

TEST_F(Storage, StatelessChannelCancellationBeforeReplacementKeepsPointer)
{
	std::string releases = (root / "standalone/releases").string();
	publisher_release_info info{};
	info.name = "base001";
	ASSERT_EQ(publisher_write_release(releases.c_str(), &info, nullptr,
		nullptr, &error), PUBLISHER_OK);
	ASSERT_EQ(publisher_write_channel(releases.c_str(), "live", "base001",
		nullptr, nullptr, &error), PUBLISHER_OK);
	auto path = std::filesystem::path(releases) / "channels/live.json";
	std::string original = publisher_test::read(path);
	info.name = "base002";
	ASSERT_EQ(publisher_write_release(releases.c_str(), &info, nullptr,
		nullptr, &error), PUBLISHER_OK);
	bool cancelled = false;
	auto cancel = [](const publisher_progress *event, void *opaque) {
		if (!strcmp(event->phase, "copy")) {
			*static_cast<bool *>(opaque) = true;
			return 0;
		}
		return 1;
	};
	EXPECT_EQ(publisher_write_channel(releases.c_str(), "live", "base002",
		cancel, &cancelled, &error), PUBLISHER_CANCELLED);
	EXPECT_TRUE(cancelled);
	EXPECT_EQ(publisher_test::read(path), original);
}

TEST_F(Storage, StatelessChannelListingReturnsOwnedEmptyResults)
{
	std::string releases = (root / "standalone/releases").string();
	publisher_channels *owned = nullptr;
	ASSERT_EQ(publisher_list_channels(releases.c_str(), &owned, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_NE(owned, nullptr);
	EXPECT_EQ(publisher_channels_count(owned), 0u);
	EXPECT_FALSE(std::filesystem::exists(root / "standalone"));
	for (const char *repository : {(const char *)nullptr, "",
		"https://invalid/releases"}) {
		publisher_channels *result = owned;
		EXPECT_EQ(publisher_list_channels(repository, &result, &error),
			PUBLISHER_INVALID);
		EXPECT_EQ(result, nullptr);
	}
	EXPECT_EQ(publisher_list_channels(releases.c_str(), nullptr, &error),
		PUBLISHER_INVALID);
	publisher_channels_free(&owned);
}

TEST_F(Storage, StatelessChannelListingFiltersSortsAndCopiesPointers)
{
	std::string releases = (root / "standalone/releases").string();
	auto directory = std::filesystem::path(releases) / "channels";
	publisher_test::write(directory / "zeta.json",
		"{\"release\":\"absent\","
		"\"schema\":\"publisher.channel/1\"}\n");
	publisher_test::write(directory / "alpha.json",
		"{\"release\":\"base001\","
		"\"schema\":\"publisher.channel/1\"}\n");
	publisher_test::write(directory / "alpha-1.json",
		"{\"release\":\"base002\","
		"\"schema\":\"publisher.channel/1\"}\n");
	for (const char *name : {"notes.txt", "Bad.json", "bad.name.json"})
		publisher_test::write(directory / name, "not a channel");
	publisher_channels *result = nullptr;
	ASSERT_EQ(publisher_list_channels(releases.c_str(), &result, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_channels_count(result), 3u);
	const publisher_channel *items = publisher_channels_data(result);
	EXPECT_STREQ(items[0].name, "alpha");
	EXPECT_STREQ(items[0].release, "base001");
	EXPECT_STREQ(items[1].name, "alpha-1");
	EXPECT_STREQ(items[1].release, "base002");
	EXPECT_STREQ(items[2].name, "zeta");
	EXPECT_STREQ(items[2].release, "absent");
	std::filesystem::remove_all(releases);
	EXPECT_STREQ(items[0].name, "alpha");
	EXPECT_STREQ(items[2].release, "absent");
	publisher_channels_free(&result);
	EXPECT_EQ(result, nullptr);
}

TEST_F(Storage, StatelessChannelListingRejectsCorruptNamedPointers)
{
	std::string releases = (root / "standalone/releases").string();
	publisher_test::write(std::filesystem::path(releases) /
		"channels/live.json", "broken channel");
	publisher_channels *result = nullptr;
	EXPECT_EQ(publisher_list_channels(releases.c_str(), &result, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(result, nullptr);
	EXPECT_EQ(error.status, PUBLISHER_INTEGRITY);
}

TEST_F(Storage, ColdVerificationReadsMetadataAndSharedRawObjects)
{
	const std::string content = "header and payload";
	publisher_header_recipe recipe = {PUBLISHER_HEADER_PREFIX, 6, 0};
	source(content, "bin/test.bin", PUBLISHER_ASSET, &recipe,
		PUBLISHER_COMPRESSION_NEVER);
	publisher_version *captured = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&captured)) << error.message;
	const auto *info = publisher_version_info(captured);
	publisher_buffer *metadata = nullptr;
	ASSERT_EQ(PUBLISHER_OK,
		publisher_version_encode(info, &metadata, &error));
	publisher_test::HttpServer server(root);
	server.respond(std::string("/versions/") + info->version + ".json",
		200, std::string((const char *)publisher_buffer_data(metadata),
			publisher_buffer_size(metadata)));
	server.respond(std::string("/objects/") + info->sha256, 200, content);
	server.respond(std::string("/objects/") + info->header_sha256, 200,
		content.substr(0, 6));
	publisher_buffer_free(&metadata);
	const char *providers[] = {server.url.c_str()};
	publisher_version *downloaded = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_read_version(providers, 1,
		info->name, info->version, nullptr, nullptr, &downloaded,
		&error))
		<< error.message;
	EXPECT_EQ(PUBLISHER_OK, publisher_verify_version(providers, 1,
		downloaded, nullptr, nullptr, &error)) << error.message;
	EXPECT_EQ(2u, server.requests("/catalog.bin"));
	EXPECT_EQ(1u, server.requests(std::string("/versions/") +
		info->version + ".json"));
	EXPECT_EQ(1u, server.requests(std::string("/objects/") + info->sha256));
	EXPECT_EQ(1u, server.requests(std::string("/objects/") +
		info->header_sha256));
	publisher_version_free(&downloaded);
	publisher_version_free(&captured);
}

TEST_F(Storage, DifferentNamesHaveDifferentMetadataAndSharedObjects)
{
	publisher_header_recipe recipe = {PUBLISHER_HEADER_PREFIX, 4, 0};
	source("same bytes", "first.bin", PUBLISHER_ASSET, &recipe,
		PUBLISHER_COMPRESSION_NEVER);
	publisher_version *first = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&first)) << error.message;
	source("same bytes", "second.bin", PUBLISHER_ASSET, &recipe,
		PUBLISHER_COMPRESSION_NEVER);
	publisher_version *second = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&second)) << error.message;
	const auto *left = publisher_version_info(first);
	const auto *right = publisher_version_info(second);
	EXPECT_STREQ(left->sha256, right->sha256);
	EXPECT_STREQ(left->header_sha256, right->header_sha256);
	EXPECT_STRNE(left->version, right->version);
	for (const auto *info : {left, right})
		EXPECT_TRUE(std::filesystem::is_regular_file(
			root / "workspace/files/versions" /
				(std::string(info->version) + ".json")));
	size_t object_count = 0;
	for (const auto &object : std::filesystem::directory_iterator(
		root / "workspace/files/objects")) {
		EXPECT_EQ(64u, object.path().filename().string().size());
		++object_count;
	}
	EXPECT_EQ(2u, object_count);
	publisher_version_free(&first);
	publisher_version_free(&second);
}

TEST_F(Storage, NeverCompressPreservesCompressiblePayloadAndHeader)
{
	const std::string bytes(65536, 'a');
	publisher_header_recipe recipe = {PUBLISHER_HEADER_PREFIX, 8, 0};
	source(bytes, "bin/test.bin", PUBLISHER_ASSET, &recipe,
		PUBLISHER_COMPRESSION_NEVER);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	const auto *info = publisher_version_info(version);
	ASSERT_NE(info, nullptr);
	EXPECT_EQ(info->encoding, PUBLISHER_RAW);
	EXPECT_EQ(info->stored_size, bytes.size());
	EXPECT_EQ(info->size, bytes.size());
	EXPECT_NE(info->sha256, nullptr);
	EXPECT_EQ(info->header_size, 8u);
	EXPECT_EQ(info->header_recipe.mode, PUBLISHER_HEADER_PREFIX);
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	EXPECT_EQ(publisher_verify_version(providers, 1, version, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	std::ifstream payload(root / "workspace/files/objects" / info->sha256,
		std::ios::binary);
	std::string stored((std::istreambuf_iterator<char>(payload)), {});
	EXPECT_EQ(stored, bytes);
	publisher_buffer *descriptor = nullptr;
	ASSERT_EQ(publisher_version_encode(info, &descriptor, &error),
		PUBLISHER_OK) << error.message;
	std::string json((const char *)publisher_buffer_data(descriptor),
		publisher_buffer_size(descriptor));
	EXPECT_NE(json.find("\"encoding\":\"raw\""), std::string::npos);
	EXPECT_EQ(json.find("compression"), std::string::npos);
	EXPECT_NE(json.find("logical_sha256"), std::string::npos);
	EXPECT_STREQ(info->logical_sha256, info->sha256);
	publisher_buffer_free(&descriptor);
	publisher_version_free(&version);
}

TEST_F(Storage, RawIdentityDoesNotIncludePrivateCompressionPolicy)
{
	for (const char *bytes : {"", "abc"}) {
		source(bytes, "bin/test.bin", PUBLISHER_ASSET, nullptr,
			PUBLISHER_COMPRESSION_AUTO);
		publisher_version *automatic = nullptr;
		ASSERT_EQ(capture(&automatic), PUBLISHER_OK) << error.message;
		ASSERT_EQ(publisher_version_info(automatic)->encoding,
			PUBLISHER_RAW);
		std::string id = publisher_version_info(automatic)->version;
		publisher_version_free(&automatic);
		source(bytes, "bin/test.bin", PUBLISHER_ASSET, nullptr,
			PUBLISHER_COMPRESSION_NEVER);
		publisher_version *raw = nullptr;
		ASSERT_EQ(capture(&raw), PUBLISHER_OK) << error.message;
		EXPECT_STREQ(publisher_version_info(raw)->version, id.c_str());
		publisher_version_free(&raw);
	}
}

TEST_F(Storage, ExecutableCanBeCompressedOrRawByPolicy)
{
	for (auto policy : {PUBLISHER_COMPRESSION_AUTO,
		PUBLISHER_COMPRESSION_NEVER}) {
		source(std::string(65536, 'a'), "game.exe", PUBLISHER_LOOSE,
			nullptr, policy);
		publisher_version *version = nullptr;
		ASSERT_EQ(capture(&version), PUBLISHER_OK) << error.message;
		const auto *info = publisher_version_info(version);
		EXPECT_EQ(info->encoding, policy == PUBLISHER_COMPRESSION_AUTO ?
			PUBLISHER_ZLIB : PUBLISHER_RAW);
		publisher_version_free(&version);
	}
}

TEST_F(Storage, CompressedVerificationChecksLogicalMd5)
{
	source(std::string(65536, 'a'), "bin/test.bin", PUBLISHER_ASSET);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	publisher_file_info invalid = *publisher_version_info(version);
	ASSERT_EQ(PUBLISHER_ZLIB, invalid.encoding);
	invalid.logical_md5 = "00000000000000000000000000000000";
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_version_encode(&invalid, &encoded,
		&error)) << error.message;
	publisher_version *wrong_md5 = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(
		publisher_buffer_data(encoded), publisher_buffer_size(encoded),
		nullptr, &wrong_md5, &error)) << error.message;
	publisher_buffer_free(&encoded);
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_verify_version(providers, 1,
		wrong_md5, nullptr, nullptr, &error));
	EXPECT_EQ(PUBLISHER_INTEGRITY, error.status);
	publisher_version_free(&wrong_md5);
	publisher_version_free(&version);
}

TEST_F(Storage, VerificationChecksDecodedSha256)
{
	source(std::string(65536, 'a'), "bin/test.bin", PUBLISHER_AUTO);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	const publisher_file_info *info = publisher_version_info(version);
	ASSERT_EQ(PUBLISHER_ZLIB, info->encoding);
	const std::string wrong_logical(64, '0');
	publisher_buffer *encoded = nullptr;
	auto invalid_info = *info;
	invalid_info.logical_sha256 = wrong_logical.c_str();
	ASSERT_EQ(PUBLISHER_OK, publisher_version_encode(&invalid_info,
		&encoded, &error)) << error.message;
	publisher_version *invalid = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(
		publisher_buffer_data(encoded), publisher_buffer_size(encoded),
		nullptr, &invalid, &error)) << error.message;
	const std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	publisher_diagnostic event{};
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *e, void *state) {
			if (!strcmp(e->operation, "verify_content"))
				*(publisher_diagnostic *)state = *e;
		}, &event});
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_verify_version(providers, 1,
		invalid, nullptr, nullptr, &error));
	publisher_set_thread_logger(old);
	EXPECT_STREQ(event.reason, "sha256_mismatch");
	EXPECT_STREQ(event.resource, "bin/test.bin");
	EXPECT_STREQ(event.version, publisher_version_info(invalid)->version);
	publisher_buffer_free(&encoded);
	publisher_version_free(&invalid);
	publisher_version_free(&version);
}

TEST_F(Storage, EmptyLooseFileAndIndependentExactLookup)
{
	source("", "game.exe", PUBLISHER_LOOSE);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	EXPECT_EQ(0u, publisher_version_info(version)->size);
	EXPECT_EQ(PUBLISHER_RAW, publisher_version_info(version)->encoding);
	publisher_version_free(&version);
}

TEST_F(Storage, AutomaticHeadersUseTheCanonicalExtension)
{
	struct example {
		const char *name;
		publisher_header_mode mode;
		uint64_t size;
	};
	const example examples[] = {
		{"models/test.anm", PUBLISHER_HEADER_U32LE, 8},
		{"models/test.geo", PUBLISHER_HEADER_U32LE, 8},
		{"models/test.geolm", PUBLISHER_HEADER_U32LE, 8},
		{"models/test.lgeo", PUBLISHER_HEADER_U32LE, 8},
		{"models/test.bgeo", PUBLISHER_HEADER_U32BE, 8},
		{"textures/test.texture", PUBLISHER_HEADER_U32LE, 4},
		{"animations/test.anim", PUBLISHER_HEADER_U32LE, 4},
		{"maps/test.lm2", PUBLISHER_HEADER_PREFIX, 29},
		{"textures/test.wtex", PUBLISHER_HEADER_NONE, 0},
		{"cache/test.dcache", PUBLISHER_HEADER_NONE, 0},
		{"bin/test.bin", PUBLISHER_HEADER_NONE, 0},
		{"textures/test.tex", PUBLISHER_HEADER_NONE, 0}
	};
	for (const auto &example : examples) {
		SCOPED_TRACE(example.name);
		std::string bytes(64, 'x');
		bytes[0] = bytes[1] = bytes[2] = bytes[3] = 0;
		bytes[example.mode == PUBLISHER_HEADER_U32BE ? 3 : 0] = 4;
		source(bytes, example.name, PUBLISHER_ASSET);
		publisher_version *version = nullptr;
		ASSERT_EQ(capture(&version), PUBLISHER_OK) << error.message;
		const auto *info = publisher_version_info(version);
		EXPECT_EQ(info->header_recipe.mode, example.mode);
		EXPECT_EQ(info->header_size, example.size);
		std::string files = (root / "workspace/files").string();
		const char *providers[] = {files.c_str()};
		EXPECT_EQ(publisher_verify_version(providers, 1, version,
			nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
		publisher_version_free(&version);
	}
}

TEST_F(Storage, AutomaticHeadersReevaluateLogicalSourceBytes)
{
	const char *name = "textures/test.texture";
	for (uint32_t length : {0u, 8u, 0u, 12u}) {
		SCOPED_TRACE(length);
		std::string bytes(64, 'x');
		bytes[0] = (char)length;
		bytes[1] = bytes[2] = bytes[3] = 0;
		source(bytes, name, PUBLISHER_ASSET);
		publisher_version *version = nullptr;
		ASSERT_EQ(capture(&version), PUBLISHER_OK) << error.message;
		const auto *info = publisher_version_info(version);
		EXPECT_EQ(info->header_size, length);
		EXPECT_EQ(info->header_recipe.mode, length
			? PUBLISHER_HEADER_U32LE : PUBLISHER_HEADER_NONE);
		publisher_version_free(&version);

	}
}

TEST_F(Storage, AutomaticHeadersGateShortAndZeroLengthWords)
{
	for (const char *name : {"textures/test.texture", "maps/test.lm2"}) {
		for (const auto &bytes : {std::string(), std::string("abc"),
			std::string(64, '\0')}) {
			SCOPED_TRACE(name);
			SCOPED_TRACE(bytes.size());
			source(bytes, name, PUBLISHER_ASSET);
			publisher_version *version = nullptr;
			ASSERT_EQ(capture(&version), PUBLISHER_OK)
				<< error.message;
			EXPECT_EQ(publisher_version_info(version)->header_size,
				0u);
			const auto *info = publisher_version_info(version);
			EXPECT_EQ(info->header_recipe.mode,
				PUBLISHER_HEADER_NONE);
			publisher_version_free(&version);
		}
	}
}

TEST_F(Storage, AutomaticHeadersRetainSourceLengthBounds)
{
	std::string bytes("\xff\xff\xff\xff", 4);
	source(bytes, "textures/test.texture", PUBLISHER_ASSET);
	publisher_version *version = nullptr;
	EXPECT_EQ(capture(&version), PUBLISHER_INVALID);
	EXPECT_EQ(version, nullptr);
	publisher_header_recipe none = {PUBLISHER_HEADER_NONE, 0, 0};
	source(bytes, "textures/test.texture", PUBLISHER_ASSET, &none);
	ASSERT_EQ(capture(&version), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_version_info(version)->header_size, 0u);
	publisher_version_free(&version);
}

TEST_F(Storage, HeaderDiagnosticNamesLogicalAndPhysicalSource)
{
	std::string bytes("\x40\0\0\0short", 9);
	source(bytes, "textures/malformed.texture", PUBLISHER_ASSET);
	publisher_version *version = nullptr;
	EXPECT_EQ(capture(&version), PUBLISHER_INVALID);
	EXPECT_EQ(version, nullptr);
	EXPECT_NE(strstr(error.message, "textures/malformed.texture"), nullptr);
	EXPECT_NE(strstr(error.message,
		(root / "source").generic_u8string().c_str()),
		nullptr);
	EXPECT_NE(strstr(error.message, "u32le"), nullptr);
	EXPECT_NE(strstr(error.message, "64"), nullptr);
	EXPECT_NE(strstr(error.message, "9"), nullptr);
	EXPECT_EQ(error.native_code, 0);
	EXPECT_EQ(error.http_status, 0);
}

TEST_F(Storage, HeaderDiagnosticExplainsEndianAndFixedPrefixLengths)
{
	struct example {
		const char *name;
		const char *recipe;
		const char *claimed;
	};
	const example cases[] = {
		{"models/broken.geo", "u32le", "68"},
		{"models/broken.bgeo", "u32be", "68"},
		{"maps/broken.lm2", "prefix", "29"}
	};
	for (const auto &item : cases) {
		SCOPED_TRACE(item.name);
		std::string bytes(9, 'x');
		bytes[0] = bytes[1] = bytes[2] = bytes[3] = 0;
		bytes[strstr(item.name, ".bgeo") ? 3 : 0] = 64;
		source(bytes, item.name, PUBLISHER_ASSET);
		publisher_version *version = nullptr;
		EXPECT_EQ(capture(&version), PUBLISHER_INVALID);
		EXPECT_EQ(version, nullptr);
		EXPECT_NE(strstr(error.message, item.name), nullptr);
		EXPECT_NE(strstr(error.message, item.recipe), nullptr);
		EXPECT_NE(strstr(error.message, item.claimed), nullptr);
		EXPECT_NE(strstr(error.message, "9"), nullptr);
	}
}

TEST_F(Storage, ExplicitHeaderDiagnosticRetainsRecipeAndSourceBounds)
{
	publisher_header_recipe prefix = {PUBLISHER_HEADER_PREFIX, 12, 0};
	source("123456789", "bin/explicit.bin", PUBLISHER_ASSET, &prefix);
	publisher_version *version = nullptr;
	EXPECT_EQ(capture(&version), PUBLISHER_INVALID);
	EXPECT_NE(strstr(error.message, "bin/explicit.bin"), nullptr);
	EXPECT_NE(strstr(error.message, "prefix"), nullptr);
	EXPECT_NE(strstr(error.message, "12"), nullptr);
	EXPECT_NE(strstr(error.message, "9"), nullptr);
	publisher_header_recipe word = {PUBLISHER_HEADER_U32LE, 0, 0};
	source("bad", "bin/explicit.bin", PUBLISHER_ASSET, &word);
	EXPECT_EQ(capture(&version), PUBLISHER_INVALID);
	EXPECT_NE(strstr(error.message, "u32le"), nullptr);
	EXPECT_NE(strstr(error.message, "4"), nullptr);
	EXPECT_NE(strstr(error.message, "3"), nullptr);
}

TEST_F(Storage, HeaderDiagnosticKeepsLongUnicodeContextAndCauseValid)
{
	std::string component;
	for (size_t i = 0; i < 80; ++i)
		component += "\xe9\x9b\xaa";
	std::string name = "textures/" + component + ".texture";
	const auto file = root / std::filesystem::u8path(component) /
		"native-source.bin";
	publisher_test::write(file, std::string("\x40\0\0\0short", 9));
	input = file.u8string();
	logical_name = name;
	publisher_version *version = nullptr;
	EXPECT_EQ(capture(&version), PUBLISHER_INVALID);
	EXPECT_NE(strstr(error.message, "textures/\xe9\x9b\xaa"), nullptr);
	EXPECT_NE(strstr(error.message, "u32le"), nullptr);
	EXPECT_NE(strstr(error.message, "64"), nullptr);
	EXPECT_NE(strstr(error.message, "9"), nullptr);
	EXPECT_LT(strlen(error.message), sizeof(error.message));
	const auto *text = reinterpret_cast<const unsigned char *>(
		error.message);
	while (*text) {
		if (*text < 128) {
			++text;
			continue;
		}
		ASSERT_EQ(*text++, 0xe9);
		ASSERT_EQ(*text++, 0x9b);
		ASSERT_EQ(*text++, 0xaa);
	}
}

TEST_F(Storage, HeaderAdjustmentDiagnosticAvoidsOverflowClaims)
{
	for (int64_t adjustment : {INT64_MAX, INT64_MIN}) {
		SCOPED_TRACE(adjustment);
		publisher_header_recipe word = {
			PUBLISHER_HEADER_U32LE, 0, adjustment};
		source(std::string("\x01\0\0\0short", 9),
			"bin/adjusted.bin", PUBLISHER_ASSET, &word);
		publisher_version *version = nullptr;
		EXPECT_EQ(capture(&version), PUBLISHER_INVALID);
		EXPECT_EQ(version, nullptr);
		EXPECT_NE(strstr(error.message, "bin/adjusted.bin"), nullptr);
		EXPECT_NE(strstr(error.message, "u32le"), nullptr);
		EXPECT_NE(strstr(error.message,
			std::to_string(adjustment).c_str()), nullptr);
		EXPECT_EQ(strstr(error.message, "claims"), nullptr);
	}
}

TEST_F(Storage, AutomaticHeadersPreservePrefixesAcrossReads)
{
	const uint32_t size = 300 * 1024;
	std::string bytes(size + 17, 'x');
	for (size_t i = 4; i < bytes.size(); ++i)
		bytes[i] = (char)(i % 251);
	uint32_t word = size - 4;
	for (unsigned int i = 0; i < 4; ++i)
		bytes[i] = (char)(word >> (8 * i));
	for (auto compression : {PUBLISHER_COMPRESSION_AUTO,
		PUBLISHER_COMPRESSION_NEVER}) {
		SCOPED_TRACE(compression);
		source(bytes, "models/test.geo", PUBLISHER_ASSET, nullptr,
			compression);
		publisher_version *version = nullptr;
		ASSERT_EQ(capture(&version), PUBLISHER_OK) << error.message;
		const auto *info = publisher_version_info(version);
		EXPECT_EQ(info->header_recipe.mode, PUBLISHER_HEADER_U32LE);
		EXPECT_EQ(info->header_recipe.adjustment, 4);
		EXPECT_EQ(info->header_size, size);
		EXPECT_EQ(info->size, bytes.size());
		ASSERT_NE(info->header_sha256, nullptr);
		std::ifstream header(root / "workspace/files/objects" /
			info->header_sha256, std::ios::binary);
		ASSERT_TRUE(header.is_open());
		std::string cached(
			(std::istreambuf_iterator<char>(header)), {});
		EXPECT_EQ(cached, bytes.substr(0, size));
		std::string files = (root / "workspace/files").string();
		const char *providers[] = {files.c_str()};
		EXPECT_EQ(publisher_verify_version(providers, 1, version,
			nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
		publisher_version_free(&version);
	}
}

TEST_F(Storage, AutomaticHeadersRejectIncompletePrefixes)
{
	for (const char *name : {"models/test.geo", "models/test.bgeo",
		"textures/test.texture", "maps/test.lm2"}) {
		SCOPED_TRACE(name);
		std::string bytes(28, 'x');
		bytes[0] = bytes[1] = bytes[2] = bytes[3] = 0;
		bytes[strstr(name, ".bgeo") ? 3 : 0] = 29;
		source(bytes, name, PUBLISHER_ASSET);
		publisher_version *version = nullptr;
		EXPECT_EQ(capture(&version), PUBLISHER_INVALID);
		EXPECT_EQ(version, nullptr);
	}
}

TEST_F(Storage, AutomaticHeadersRetainThePublisherSizeLimit)
{
	const uint32_t size = 16 * 1024 * 1024 + 1;
	std::string bytes(4, '\0');
	for (unsigned int i = 0; i < 4; ++i)
		bytes[i] = (char)(size >> (8 * i));
	source(bytes, "textures/test.texture", PUBLISHER_ASSET);
	std::fstream file(root / "source",
		std::ios::binary | std::ios::in | std::ios::out);
	ASSERT_TRUE(file.is_open());
	file.seekp(size - 1);
	file.put('x');
	file.close();
	ASSERT_EQ(std::filesystem::file_size(root / "source"), size);
	publisher_version *version = nullptr;
	EXPECT_EQ(capture(&version), PUBLISHER_INVALID);
	EXPECT_EQ(version, nullptr);
	EXPECT_NE(strstr(error.message, "textures/test.texture"), nullptr);
	EXPECT_NE(strstr(error.message, "u32le"), nullptr);
	EXPECT_NE(strstr(error.message, "16777217"), nullptr);
	EXPECT_NE(strstr(error.message, "16777216"), nullptr);
}

TEST_F(Storage, ExplicitHeaderNoneDoesNotInferCachedHeaders)
{
	for (const char *name : {"textures/test.texture", "maps/test.lm2"}) {
		SCOPED_TRACE(name);
		std::string bytes(64, 'x');
		bytes[0] = 8;
		bytes[1] = bytes[2] = bytes[3] = 0;
		source(bytes, name, PUBLISHER_LOOSE);
		publisher_version *version = nullptr;
		ASSERT_EQ(capture(&version), PUBLISHER_OK) << error.message;
		const auto *info = publisher_version_info(version);
		EXPECT_EQ(info->header_recipe.mode, PUBLISHER_HEADER_NONE);
		EXPECT_EQ(info->header_size, 0u);
		EXPECT_EQ(info->header_sha256, nullptr);
		EXPECT_EQ(info->encoding, PUBLISHER_RAW);
		publisher_version_free(&version);
	}
}

TEST_F(Storage, EmptyHeaderRecipesRetainDistinctFingerprints)
{
	const publisher_header_recipe recipes[] = {
		{PUBLISHER_HEADER_NONE, 0, 0},
		{PUBLISHER_HEADER_FULL, 0, 0},
		{PUBLISHER_HEADER_PREFIX, 0, 0}
	};
	std::string prior;
	for (const auto &recipe : recipes) {
		source("", "bin/empty.bin", PUBLISHER_ASSET, &recipe);
		publisher_version *version = nullptr;
		ASSERT_EQ(capture(&version), PUBLISHER_OK) << error.message;
		const auto *info = publisher_version_info(version);
		EXPECT_EQ(info->header_size, 0u);
		if (recipe.mode == PUBLISHER_HEADER_NONE)
			EXPECT_EQ(info->header_sha256, nullptr);
		else
			EXPECT_STREQ(info->header_sha256,
				"e3b0c44298fc1c149afbf4c8996fb92427"
				"ae41e4649b934ca495991b7852b855");
		EXPECT_EQ(info->header_recipe.mode, recipe.mode);
		EXPECT_NE(info->version, prior);
		prior = info->version;
		std::string files = (root / "workspace/files").string();
		const char *providers[] = {files.c_str()};
		EXPECT_EQ(publisher_verify_version(providers, 1, version,
			nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
		publisher_version_free(&version);
	}
}

TEST_F(Storage, RawVerificationChecksLogicalMd5)
{
	const size_t sizes[] = {0, 1024 * 1024};
	for (size_t size : sizes) {
		SCOPED_TRACE(size);
		source(std::string(size, 'a'), "game.exe", PUBLISHER_LOOSE);
		publisher_version *version = nullptr;
		ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
		const auto *info = publisher_version_info(version);
		ASSERT_EQ(PUBLISHER_RAW, info->encoding);
		std::string files = (root / "workspace/files").string();
		const char *providers[] = {files.c_str()};
		EXPECT_EQ(PUBLISHER_OK, publisher_verify_version(providers, 1,
			version, nullptr, nullptr, &error)) << error.message;
		publisher_file_info invalid = *info;
		invalid.logical_md5 = "00000000000000000000000000000000";
		publisher_buffer *encoded = nullptr;
		ASSERT_EQ(PUBLISHER_OK, publisher_version_encode(&invalid,
			&encoded, &error)) << error.message;
		publisher_version *wrong_md5 = nullptr;
		ASSERT_EQ(PUBLISHER_OK, publisher_version_decode(
			publisher_buffer_data(encoded),
			publisher_buffer_size(encoded), nullptr, &wrong_md5,
			&error)) << error.message;
		publisher_buffer_free(&encoded);
		EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_verify_version(
			providers, 1, wrong_md5, nullptr, nullptr, &error));
		EXPECT_EQ(PUBLISHER_INTEGRITY, error.status);
		publisher_version_free(&wrong_md5);
		publisher_version_free(&version);
	}
}

TEST_F(Storage, RawVerificationChecksStoredBytesBeforeLogicalContent)
{
	const size_t size = 1024 * 1024;
	source(std::string(size, 'a'), "game.exe", PUBLISHER_LOOSE);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	auto object = root / "workspace/files/objects" /
		publisher_version_info(version)->sha256;
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	const size_t lengths[] = {size - 1, size, size + 1};
	for (size_t length : lengths) {
		SCOPED_TRACE(length);
		publisher_test::write(object, std::string(length, 'b'));
		bool logical_seen = false;
		auto report = [](const publisher_progress *event, void *state) {
			if (!strcmp(event->phase, "verify"))
				*static_cast<bool *>(state) = true;
			return 1;
		};
		EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_verify_version(
			providers, 1, version, report, &logical_seen, &error));
		EXPECT_FALSE(logical_seen);
	}
	publisher_version_free(&version);
}

TEST_F(Storage, CorruptExistingObjectIsNotAccepted)
{
	source("some content", "file", PUBLISHER_LOOSE);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	auto object = root / "workspace/files/objects" /
		      publisher_version_info(version)->sha256;
	std::ofstream(object, std::ios::binary) << "corrupt";
	publisher_version_free(&version);
	EXPECT_EQ(PUBLISHER_INTEGRITY, capture(&version));
	EXPECT_EQ(nullptr, version);
}

TEST_F(Storage, RecaptureRejectsChangedDeferredMetadata)
{
	source("content", "bin/test.bin", PUBLISHER_ASSET);
	publisher_version *version = nullptr;
	ASSERT_EQ(capture(&version), PUBLISHER_OK) << error.message;
	const auto *info = publisher_version_info(version);
	ASSERT_EQ(info->encoding, PUBLISHER_RAW);
	publisher_buffer *original = nullptr;
	ASSERT_EQ(publisher_version_encode(info, &original, &error),
		PUBLISHER_OK);
	std::string saved((const char *)publisher_buffer_data(original),
		publisher_buffer_size(original));
	publisher_buffer_free(&original);
	auto directory = root / "workspace/files/versions";
	auto entry = std::filesystem::directory_iterator(directory);
	ASSERT_NE(entry, std::filesystem::directory_iterator());
	auto path = entry->path();
	ASSERT_EQ(++entry, std::filesystem::directory_iterator());
	for (bool change_md5 : {true, false}) {
		SCOPED_TRACE(change_md5);
		publisher_file_info modified = *info;
		if (change_md5) {
			modified.logical_md5 =
				"00000000000000000000000000000000";
		} else {
			++modified.size;
			++modified.stored_size;
		}
		publisher_buffer *encoded = nullptr;
		ASSERT_EQ(publisher_version_encode(&modified, &encoded, &error),
			PUBLISHER_OK);
		publisher_version *decoded = nullptr;
		ASSERT_EQ(publisher_version_decode(
			publisher_buffer_data(encoded),
			publisher_buffer_size(encoded), info->version,
			&decoded, &error), PUBLISHER_INTEGRITY)
			<< error.message;
		publisher_version_free(&decoded);
		publisher_test::write(path, std::string(
			(const char *)publisher_buffer_data(encoded),
			publisher_buffer_size(encoded)));
		publisher_buffer_free(&encoded);
		publisher_version *recaptured = nullptr;
		EXPECT_EQ(capture(&recaptured), PUBLISHER_INTEGRITY);
		EXPECT_EQ(recaptured, nullptr);
		publisher_test::write(path, saved);
	}
	publisher_version_free(&version);
}

TEST_F(Storage, CancelBeforePublication)
{
	source(std::string(65536, 'a'), "bin/test.bin", PUBLISHER_ASSET);
	publisher_version *captured = nullptr;
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	EXPECT_EQ(PUBLISHER_CANCELLED,
		capture(&captured, cancel));
	EXPECT_EQ(nullptr, captured);
}

TEST_F(Storage, ChangingSourceIsRejected)
{
	source(std::string(1024 * 1024, 'a'), "mutable", PUBLISHER_LOOSE);
	std::string path = (root / "source").string();
	bool changed = false;
	struct context {
		std::string *path;
		bool *changed;
	} state = {&path, &changed};
	auto mutate = [](const publisher_progress *progress, void *opaque) {
		auto *state = static_cast<context *>(opaque);
		if (progress->completed && !*state->changed) {
			std::ofstream file(*state->path, std::ios::binary);
			file << "changed";
			*state->changed = true;
		}
		return 1;
	};
	publisher_version *captured = nullptr;
	EXPECT_EQ(PUBLISHER_CONFLICT,
		capture(&captured, mutate, &state));
	EXPECT_TRUE(changed);
	EXPECT_EQ(nullptr, captured);
}

TEST_F(Storage, LengthPrefixedHeaderAndFallback)
{
	std::string content("\x08\0\0\0abcdefgh", 12);
	publisher_header_recipe recipe = {PUBLISHER_HEADER_U32LE, 0, 4};
	source(content, "bin/test.bin", PUBLISHER_ASSET, &recipe);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	EXPECT_EQ(12u, publisher_version_info(version)->header_size);
	std::string absent = (root / "absent").string();
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {absent.c_str(), files.c_str()};
	publisher_version *read = nullptr;
	EXPECT_EQ(PUBLISHER_OK,
		publisher_read_version(providers, 2, "bin/test.bin",
			publisher_version_info(version)->version,
			nullptr, nullptr, &read, &error))
		<< error.message;
	EXPECT_EQ(PUBLISHER_OK, publisher_verify_version(providers, 2, version,
		nullptr, nullptr, &error))
		<< error.message;
	EXPECT_EQ(PUBLISHER_OK, error.status);
	EXPECT_EQ(0, error.native_code);
	EXPECT_EQ(0, error.http_status);
	EXPECT_STREQ("", error.message);
	publisher_version_free(&read);
	publisher_version_free(&version);
}

TEST_F(Storage, ChannelRejectsEmbeddedNulSchema)
{
	auto channels = root / "repository/channels";
	std::filesystem::create_directories(channels);
	std::ofstream(channels / "live.json")
		<< "{\"release\":\"release1\",\"schema\":"
		   "\"publisher.channel/1\\u0000suffix\"}\n";
	publisher_buffer *name = nullptr;
	EXPECT_EQ(PUBLISHER_INTEGRITY,
		publisher_read_channel((root / "repository").string().c_str(),
			"live", nullptr, nullptr, &name, &error));
	EXPECT_EQ(nullptr, name);
	publisher_buffer_free(&name);
}

TEST_F(Storage, ChannelDisplayAcceptsDeclarationsWithoutFetching)
{
	const char *displays[] = {
		"{}",
		R"({"name":"","description":"Plain text \u2603"})",
		R"({"name":{"url":"https://example.invalid/name"}})",
		R"({"description":{"url":"http://127.0.0.1:1/text",)"
		R"("refresh_seconds":0}})",
		R"({"icon":{"url":"https://example.invalid/icon.png",)"
		R"("refresh_seconds":18446744073709551615}})"
	};
	auto channels = root / "repository/channels";
	std::filesystem::create_directories(channels);
	for (const char *display : displays) {
		SCOPED_TRACE(display);
		publisher_test::write(channels / "live.json",
			std::string("{\"release\":\"first\","
			"\"schema\":\"publisher.channel/1\",\"display\":") +
			display + "}");
		publisher_buffer *name = nullptr;
		ASSERT_EQ(publisher_read_channel(
			(root / "repository").string().c_str(), "live",
			nullptr, nullptr, &name, &error), PUBLISHER_OK)
			<< error.message;
		EXPECT_EQ(std::string((const char *)
			publisher_buffer_data(name)), "first");
		publisher_buffer_free(&name);
		publisher_channels *list = nullptr;
		ASSERT_EQ(publisher_list_channels(
			(root / "repository").string().c_str(), &list,
			&error), PUBLISHER_OK) << error.message;
		ASSERT_EQ(publisher_channels_count(list), 1u);
		EXPECT_STREQ(publisher_channels_data(list)[0].release,
			"first");
		publisher_channels_free(&list);
	}
}

TEST_F(Storage, ChannelDisplayRejectsMalformedDeclarations)
{
	const char *displays[] = {
		"null", "[]", R"("text")",
		R"({"other":"unknown"})",
		R"({"name":"one","name":"two"})",
		R"({"name\u0000":"bad"})",
		R"({"name":"bad\u0000text"})",
		R"({"description":null})",
		R"({"name":42})",
		R"({"icon":"https://example.org/icon.png"})",
		R"({"icon":{}})",
		R"({"name":{"refresh_seconds":1}})",
		R"({"name":{"url":null}})",
		R"({"name":{"url":""}})",
		R"({"name":{"url":"not a URL"}})",
		R"({"name":{"url":"file:///tmp/text"}})",
		R"({"name":{"url":"https://"}})",
		R"({"name":{"url":"https://example.org/\u0000hidden"}})",
		R"({"name":{"url":"https://example.org","extra":1}})",
		R"({"name":{"url":"https://a.org","url":"https://b.org"}})",
		R"({"name":{"url":"https://a.org","refresh_seconds":-1}})",
		R"({"name":{"url":"https://a.org","refresh_seconds":1.5}})",
		R"({"name":{"url":"https://a.org","refresh_seconds":true}})",
		R"({"name":{"url":"https://a.org","refresh_seconds":"1"}})",
		R"({"name":{"url":"https://a.org","refresh_seconds":null}})",
		R"({"name":{"url":"https://a.org",)"
		R"("refresh_seconds":18446744073709551616}})",
		R"({"name":{"url":"https://a.org",)"
		R"("refresh_seconds":0,"refresh_seconds":1}})",
		R"({"refresh_seconds":1})"
	};
	auto channels = root / "repository/channels";
	std::filesystem::create_directories(channels);
	for (const char *display : displays) {
		SCOPED_TRACE(display);
		publisher_test::write(channels / "live.json",
			std::string("{\"release\":\"first\","
			"\"schema\":\"publisher.channel/1\",\"display\":") +
			display + "}");
		publisher_buffer *name = nullptr;
		EXPECT_EQ(publisher_read_channel(
			(root / "repository").string().c_str(), "live",
			nullptr, nullptr, &name, &error),
			PUBLISHER_INTEGRITY) << error.message;
		EXPECT_EQ(name, nullptr);
		publisher_buffer_free(&name);
	}
}

TEST_F(Storage, ChannelPointerUpdatePreservesDisplayAndCancellation)
{
	auto repository = root / "repository";
	auto pointer = repository / "channels/live.json";
	publisher_release_info info{};
	info.name = "first";
	ASSERT_EQ(publisher_write_release(repository.string().c_str(),
		&info, nullptr, nullptr, &error), PUBLISHER_OK);
	info.name = "second";
	ASSERT_EQ(publisher_write_release(repository.string().c_str(),
		&info, nullptr, nullptr, &error), PUBLISHER_OK);
	std::filesystem::create_directories(pointer.parent_path());
	const std::string display =
		R"({"name":"Display name","description":)"
		R"({"url":"http://127.0.0.1:1/about","refresh_seconds":3},)"
		R"("icon":{"url":"https://example.invalid/icon"}})";
	const std::string original =
		R"({"release":"first","schema":"publisher.channel/1","display":)"
		+ display + "}\n";
	publisher_test::write(pointer, original);
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	EXPECT_EQ(publisher_write_channel(repository.string().c_str(),
		"live", "second", cancel, nullptr, &error),
		PUBLISHER_CANCELLED);
	EXPECT_EQ(publisher_test::read(pointer), original);
	ASSERT_EQ(publisher_write_channel(repository.string().c_str(),
		"live", "second", nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(pointer), "{\"display\":" + display +
		",\"release\":\"second\",\"schema\":\"publisher.channel/1\"}\n");
}

TEST_F(Storage, ChannelDisplayRejectsDuplicateOrUnknownEnvelopeMembers)
{
	auto channels = root / "repository/channels";
	std::filesystem::create_directories(channels);
	for (const char *suffix : {
		R"("display":{},"display":{})", R"("other":{})"}) {
		publisher_test::write(channels / "live.json",
			std::string("{\"schema\":\"publisher.channel/1\","
			"\"release\":\"first\",") + suffix + "}");
		publisher_buffer *name = nullptr;
		EXPECT_EQ(publisher_read_channel(
			(root / "repository").string().c_str(), "live",
			nullptr, nullptr, &name, &error),
			PUBLISHER_INTEGRITY);
		EXPECT_EQ(name, nullptr);
	}
}

TEST_F(Storage, ChannelDisplayUpdateCannotExceedMetadataBudget)
{
	auto repository = root / "repository";
	auto pointer = repository / "channels/live.json";
	publisher_release_info info{};
	info.name = "longer";
	ASSERT_EQ(publisher_write_release(repository.string().c_str(),
		&info, nullptr, nullptr, &error), PUBLISHER_OK);
	std::filesystem::create_directories(pointer.parent_path());
	const std::string prefix = R"({"display":{"description":")";
	const std::string suffix =
		"\"},\"release\":\"a\",\"schema\":\"publisher.channel/1\"}\n";
	const size_t budget = 16u * 1024u * 1024u;
	const std::string original = prefix +
		std::string(budget - prefix.size() - suffix.size(), 'x') +
		suffix;
	publisher_test::write(pointer, original);
	publisher_buffer *name = nullptr;
	ASSERT_EQ(publisher_read_channel(repository.string().c_str(),
		"live", nullptr, nullptr, &name, &error), PUBLISHER_OK)
		<< error.message;
	publisher_buffer_free(&name);
	EXPECT_EQ(publisher_write_channel(repository.string().c_str(),
		"live", "longer", nullptr, nullptr, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(publisher_test::read(pointer), original);
}

TEST_F(Storage, ChannelDisplayDecodeRetainsEmptyTextAndOptionalRates)
{
	const char json[] =
		R"({"name":"","description":{"url":"https://example.org/d",)"
		R"("refresh_seconds":0},"icon":{"url":"https://example.org/i"}})";
	publisher_channel_display *display = nullptr;
	ASSERT_EQ(publisher_channel_display_decode(json, sizeof(json) - 1,
		&display, &error), PUBLISHER_OK) << error.message;
	ASSERT_NE(display, nullptr);
	EXPECT_STREQ(display->name.text, "");
	EXPECT_EQ(display->name.url, nullptr);
	EXPECT_STREQ(display->description.url, "https://example.org/d");
	EXPECT_EQ(display->description.has_refresh_seconds, 1);
	EXPECT_EQ(display->description.refresh_seconds, 0u);
	EXPECT_STREQ(display->icon.url, "https://example.org/i");
	EXPECT_EQ(display->icon.has_refresh_seconds, 0);
	publisher_channel_display_free(&display);
	EXPECT_EQ(display, nullptr);
	const char invalid[] = R"({"icon":"text"})";
	EXPECT_EQ(publisher_channel_display_decode(invalid,
		sizeof(invalid) - 1, &display, &error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(display, nullptr);
}

TEST_F(Storage, ChannelDisplayCreateEditAndClear)
{
	auto repository = root / "repository";
	auto pointer = repository / "channels/live.json";
	const auto path = repository.string();
	publisher_release_info info{};
	info.name = "first";
	ASSERT_EQ(publisher_write_release(path.c_str(), &info, nullptr, nullptr,
		&error), PUBLISHER_OK) << error.message;
	publisher_channel_display display{};
	display.name.text = "A name";
	display.icon = {nullptr, "https://example.org/icon", UINT64_MAX, 1};
	ASSERT_EQ(publisher_write_channel_display(path.c_str(), "live", "first",
		&display, nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	const auto original = publisher_test::read(pointer);
	EXPECT_EQ(publisher_write_channel_display(path.c_str(), "live", "first",
		nullptr, nullptr, nullptr, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(pointer), original);
	ASSERT_TRUE(std::filesystem::remove(repository / "snapshots/first.bin"));
	publisher_channel_display edited{};
	edited.description.text = "A new description";
	ASSERT_EQ(publisher_write_channel_display(path.c_str(), "live", nullptr,
		&edited, nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	publisher_channels *channels = nullptr;
	ASSERT_EQ(publisher_list_channels(path.c_str(), &channels, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_channels_count(channels), 1u);
	EXPECT_STREQ(publisher_channels_data(channels)[0].release, "first");
	const auto *saved = publisher_channels_display(channels, 0);
	ASSERT_NE(saved, nullptr);
	EXPECT_EQ(saved->name.text, nullptr);
	EXPECT_EQ(saved->icon.url, nullptr);
	EXPECT_STREQ(saved->description.text, "A new description");
	EXPECT_EQ(publisher_channels_display(channels, 1), nullptr);
	publisher_channels_free(&channels);
	ASSERT_EQ(publisher_write_channel_display(path.c_str(), "live", nullptr,
		nullptr, nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_test::read(pointer),
		"{\"release\":\"first\",\"schema\":\"publisher.channel/1\"}\n");
	EXPECT_EQ(publisher_write_channel_display(path.c_str(), "absent",
		nullptr, &display, nullptr, nullptr, &error),
		PUBLISHER_NOT_FOUND);
	EXPECT_FALSE(std::filesystem::exists(
		repository / "channels/absent.json"));
}

TEST_F(Storage, ChannelDisplayEditRejectsInvalidAndCancelledChanges)
{
	auto path = (root / "workspace/releases").string();
	auto pointer = root / "workspace/releases/channels/live.json";
	publisher_release_info info{};
	info.name = "first";
	ASSERT_EQ(publisher_write_release(path.c_str(), &info, nullptr, nullptr,
		&error), PUBLISHER_OK) << error.message;
	publisher_channel_display display{};
	ASSERT_EQ(publisher_workspace_channel_display_set(workspace, "live",
		"first", &display, nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	const auto original = publisher_test::read(pointer);
	EXPECT_NE(original.find("\"display\":{}"), std::string::npos);
	display.icon.text = "invalid";
	EXPECT_EQ(publisher_workspace_channel_display_set(workspace, "live",
		nullptr, &display, nullptr, nullptr, &error),
		PUBLISHER_INVALID);
	display.icon = {};
	display.name = {"literal", "https://example.org", 0, 0};
	EXPECT_EQ(publisher_workspace_channel_display_set(workspace, "live",
		nullptr, &display, nullptr, nullptr, &error),
		PUBLISHER_INVALID);
	display.name = {nullptr, "ftp://example.org", 0, 0};
	EXPECT_EQ(publisher_workspace_channel_display_set(workspace, "live",
		nullptr, &display, nullptr, nullptr, &error),
		PUBLISHER_INVALID);
	display.name = {"good", nullptr, 0, 0};
	auto cancel = [](const publisher_progress *event, void *) -> int {
		return strcmp(event->phase, "copy") != 0;
	};
	EXPECT_EQ(publisher_workspace_channel_display_set(workspace, "live",
		nullptr, &display, cancel, nullptr, &error),
		PUBLISHER_CANCELLED);
	EXPECT_EQ(publisher_test::read(pointer), original);
	publisher_test::write(pointer, "corrupt pointer");
	EXPECT_EQ(publisher_workspace_channel_display_set(workspace, "live",
		nullptr, &display, nullptr, nullptr, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(publisher_test::read(pointer), "corrupt pointer");
}

TEST_F(Storage, RequestedNamesExplainTheIdentifierRules)
{
	const std::string names[] = {"Halloween Patch #1", "v1.2.3",
		"_first", "con", std::string(65, 'x')};
	for (const auto &name : names) {
		SCOPED_TRACE(name);
		publisher_release *release = nullptr;
		EXPECT_EQ(publisher_read_release(root.string().c_str(),
			name.c_str(), nullptr, nullptr, &release, &error),
			PUBLISHER_INVALID);
		EXPECT_EQ(release, nullptr);
		EXPECT_NE(strstr(error.message, "release"), nullptr);
		EXPECT_NE(strstr(error.message, "64"), nullptr);
		EXPECT_NE(strstr(error.message, "a-z"), nullptr);
		EXPECT_NE(strstr(error.message, "0-9"), nullptr);
		EXPECT_NE(strstr(error.message, "reserved"), nullptr);
		publisher_buffer *channel = nullptr;
		EXPECT_EQ(publisher_read_channel(root.string().c_str(),
			name.c_str(), nullptr, nullptr, &channel, &error),
			PUBLISHER_INVALID);
		EXPECT_EQ(channel, nullptr);
		EXPECT_NE(strstr(error.message, "channel"), nullptr);
		EXPECT_NE(strstr(error.message, "64"), nullptr);
		EXPECT_NE(strstr(error.message, "a-z"), nullptr);
		EXPECT_NE(strstr(error.message, "0-9"), nullptr);
		EXPECT_NE(strstr(error.message, "reserved"), nullptr);
	}
}

TEST_F(Storage, MetadataReadsCanCancelBeforeRepositoryAccess)
{
	std::string missing = (root / "missing").string();
	std::string identity = identity_for("bin/test.bin");
	const char *providers[] = {missing.c_str()};
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	publisher_release *release = nullptr;
	EXPECT_EQ(PUBLISHER_CANCELLED, publisher_read_release(missing.c_str(),
		"base", cancel, nullptr, &release, &error));
	EXPECT_EQ(nullptr, release);
	publisher_buffer *channel = nullptr;
	EXPECT_EQ(PUBLISHER_CANCELLED, publisher_read_channel(missing.c_str(),
		"live", cancel, nullptr, &channel, &error));
	EXPECT_EQ(nullptr, channel);
	publisher_version *version = nullptr;
	EXPECT_EQ(PUBLISHER_CANCELLED, publisher_read_version(providers, 1,
		"bin/test.bin", identity.c_str(), cancel, nullptr, &version,
		&error));
	EXPECT_EQ(nullptr, version);
}

TEST_F(Storage, CancellationAfterMetadataDecodeSuppressesOutput)
{
	source("metadata", "bin/test.bin", PUBLISHER_ASSET);
	publisher_version *captured = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&captured)) << error.message;
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	bool cancelled = false;
	auto cancel = [](const publisher_progress *event, void *opaque) {
		auto *seen = static_cast<bool *>(opaque);
		if (!strcmp(event->phase, "metadata") && event->completed) {
			*seen = true;
			return 0;
		}
		return 1;
	};
	publisher_version *read = nullptr;
	EXPECT_EQ(PUBLISHER_CANCELLED, publisher_read_version(providers, 1,
		"bin/test.bin", publisher_version_info(captured)->version,
		cancel, &cancelled, &read, &error));
	EXPECT_TRUE(cancelled);
	EXPECT_EQ(nullptr, read);
	publisher_version_free(&read);
	publisher_version_free(&captured);
}

TEST_F(Storage, StoredObjectHashingCanCancelBetweenChunks)
{
	source(std::string(1024 * 1024, 'a'), "game.exe", PUBLISHER_LOOSE);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	bool cancelled = false;
	auto cancel = [](const publisher_progress *event, void *opaque) {
		auto *seen = static_cast<bool *>(opaque);
		if (!strcmp(event->phase, "hash") && event->completed &&
			event->completed < event->total) {
			*seen = true;
			return 0;
		}
		return 1;
	};
	EXPECT_EQ(PUBLISHER_CANCELLED, publisher_verify_version(providers, 1,
		version, cancel, &cancelled, &error));
	EXPECT_TRUE(cancelled);
	EXPECT_EQ(error.status, PUBLISHER_CANCELLED);
	publisher_version_free(&version);
}

TEST_F(Storage, CompressedLogicalVerificationCanCancelBetweenChunks)
{
	source(std::string(1024 * 1024, 'a'), "bin/test.bin", PUBLISHER_ASSET);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	ASSERT_EQ(PUBLISHER_ZLIB, publisher_version_info(version)->encoding);
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	bool cancelled = false;
	auto cancel = [](const publisher_progress *event, void *opaque) {
		auto *seen = static_cast<bool *>(opaque);
		if (!strcmp(event->phase, "verify") && event->completed &&
			event->completed < event->total) {
			*seen = true;
			EXPECT_LE(event->completed, 256u * 1024u);
			return 0;
		}
		return 1;
	};
	EXPECT_EQ(PUBLISHER_CANCELLED, publisher_verify_version(providers, 1,
		version, cancel, &cancelled, &error));
	EXPECT_TRUE(cancelled);
	publisher_version_free(&version);
}

TEST_F(Storage, RawLogicalVerificationCanCancelBetweenChunks)
{
	source(std::string(1024 * 1024, 'a'), "game.exe", PUBLISHER_LOOSE);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	struct context {
		bool stored_verified;
		bool cancelled;
	} state{};
	auto cancel = [](const publisher_progress *event, void *opaque) {
		auto *state = static_cast<context *>(opaque);
		if (!strcmp(event->phase, "hash") &&
			event->completed == event->total)
			state->stored_verified = true;
		if (!strcmp(event->phase, "verify") && event->completed &&
			event->completed < event->total) {
			EXPECT_TRUE(state->stored_verified);
			EXPECT_LE(event->completed, 256u * 1024u);
			state->cancelled = true;
			return 0;
		}
		return 1;
	};
	EXPECT_EQ(PUBLISHER_CANCELLED, publisher_verify_version(providers, 1,
		version, cancel, &state, &error));
	EXPECT_TRUE(state.cancelled);
	EXPECT_EQ(PUBLISHER_CANCELLED, error.status);
	publisher_version_free(&version);
}

TEST_F(Storage, CancelCopyDoesNotPublishDescriptor)
{
	source(std::string(1024 * 1024, 'a'), "game.exe", PUBLISHER_LOOSE);
	bool cancelled = false;
	auto cancel = [](const publisher_progress *event, void *opaque) {
		auto *seen = static_cast<bool *>(opaque);
		if (!strcmp(event->phase, "copy") && event->completed) {
			*seen = true;
			return 0;
		}
		return 1;
	};
	publisher_version *captured = nullptr;
	EXPECT_EQ(PUBLISHER_CANCELLED, capture(&captured, cancel, &cancelled));
	EXPECT_TRUE(cancelled);
	EXPECT_EQ(nullptr, captured);
	publisher_version_free(&captured);
	auto versions = root / "workspace/files/versions";
	if (std::filesystem::exists(versions))
		EXPECT_TRUE(std::filesystem::is_empty(versions));
}

TEST_F(Storage, CancelDeduplicationHashKeepsPriorVersion)
{
	source(std::string(1024 * 1024, 'a'), "game.exe", PUBLISHER_LOOSE);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	publisher_version_free(&version);
	bool cancelled = false;
	auto cancel = [](const publisher_progress *event, void *opaque) {
		auto *seen = static_cast<bool *>(opaque);
		if (!strcmp(event->phase, "hash") && event->completed) {
			*seen = true;
			return 0;
		}
		return 1;
	};
	publisher_version *captured = nullptr;
	EXPECT_EQ(PUBLISHER_CANCELLED, capture(&captured, cancel, &cancelled));
	EXPECT_TRUE(cancelled);
	EXPECT_EQ(nullptr, captured);
	publisher_version_free(&captured);
}

TEST_F(Storage, MissingVersionDiagnosticNamesIdentityAndProviders)
{
	std::string first = (root / "first").string();
	std::string second = (root / "second").string();
	const char *providers[] = {first.c_str(), second.c_str()};
	std::string identity = identity_for("bin/test.bin");
	publisher_version *version = nullptr;
	EXPECT_EQ(PUBLISHER_NOT_FOUND, publisher_read_version(providers, 2,
		"Bin/Test.bin", identity.c_str(), nullptr, nullptr, &version,
		&error));
	EXPECT_EQ(nullptr, version);
	EXPECT_NE(nullptr, strstr(error.message, "bin/test.bin"));
	EXPECT_NE(nullptr, strstr(error.message, identity.c_str()));
	EXPECT_NE(nullptr, strstr(error.message, "2 file repositories"));
	EXPECT_NE(nullptr, strstr(error.message, "upstream"));
}

TEST_F(Storage, LogsMismatchedStoredDigest)
{
	source("content", "game.exe", PUBLISHER_LOOSE);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	const auto *info = publisher_version_info(version);
	std::string files = (root / "workspace/files").string();
	publisher_test::write(root / "workspace/files/objects" / info->sha256,
		"changed");
	const char *providers[] = {files.c_str()};
	publisher_diagnostic event{};
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *e, void *state) {
			if (!strcmp(e->operation, "verify_object"))
				*(publisher_diagnostic *)state = *e;
		}, &event});
	auto status = publisher_verify_version(providers, 1, version, nullptr,
		nullptr, &error);
	publisher_set_thread_logger(old);
	EXPECT_EQ(status, PUBLISHER_INTEGRITY);
	EXPECT_STREQ(event.reason, "checksum_mismatch");
	EXPECT_STREQ(event.location, info->sha256);
	EXPECT_EQ(strlen(event.resource), 64u);
	EXPECT_STRNE(event.resource, info->sha256);
	publisher_version_free(&version);
}

TEST_F(Storage, MissingPayloadDiagnosticNamesFileVersionAndObject)
{
	source("content", "game.exe", PUBLISHER_LOOSE);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	const auto *info = publisher_version_info(version);
	std::filesystem::remove(root / "workspace/files/objects" /
		info->sha256);
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	publisher_diagnostic event{};
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *e, void *state) {
			if (!strcmp(e->operation, "fetch_object"))
				*(publisher_diagnostic *)state = *e;
		}, &event});
	EXPECT_EQ(PUBLISHER_NOT_FOUND, publisher_verify_version(providers, 1,
		version, nullptr, nullptr, &error));
	publisher_set_thread_logger(old);
	EXPECT_STREQ(event.reason, "object_not_found");
	EXPECT_STREQ(event.location, info->sha256);
	EXPECT_STREQ(event.version, info->version);
	EXPECT_STREQ(event.resource, "game.exe");
	EXPECT_NE(nullptr, strstr(error.message, "payload"));
	EXPECT_NE(nullptr, strstr(error.message, "game.exe"));
	EXPECT_NE(nullptr, strstr(error.message, info->version));
	EXPECT_NE(nullptr, strstr(error.message, info->sha256));
	EXPECT_NE(nullptr, strstr(error.message, "1 file repositories"));
	EXPECT_NE(nullptr, strstr(error.message, "upstream"));
	EXPECT_EQ(ENOENT, error.native_code);
	EXPECT_EQ(0, error.http_status);
	publisher_version_free(&version);
}

TEST_F(Storage, MissingHeaderDiagnosticIdentifiesCachedHeader)
{
	publisher_header_recipe recipe = {PUBLISHER_HEADER_PREFIX, 4, 0};
	source("header and payload", "bin/test.bin", PUBLISHER_ASSET,
		&recipe);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	const auto *info = publisher_version_info(version);
	std::filesystem::remove(root / "workspace/files/objects" /
		info->header_sha256);
	std::string files = (root / "workspace/files").string();
	const char *providers[] = {files.c_str()};
	EXPECT_EQ(PUBLISHER_NOT_FOUND, publisher_verify_version(providers, 1,
		version, nullptr, nullptr, &error));
	EXPECT_NE(nullptr, strstr(error.message, "cached header"));
	EXPECT_NE(nullptr, strstr(error.message, "bin/test.bin"));
	EXPECT_NE(nullptr, strstr(error.message, info->version));
	EXPECT_NE(nullptr, strstr(error.message, info->header_sha256));
	publisher_version_free(&version);
}

TEST_F(Storage, CancelBeforeDescriptorPublicationLeavesNoDescriptor)
{
	source("content", "game.exe", PUBLISHER_LOOSE);
	bool cancelled = false;
	auto cancel = [](const publisher_progress *event, void *opaque) {
		auto *seen = static_cast<bool *>(opaque);
		if (!strcmp(event->phase, "publish") &&
			!strncmp(event->path, "versions/", 9)) {
			*seen = true;
			return 0;
		}
		return 1;
	};
	publisher_version *captured = nullptr;
	EXPECT_EQ(PUBLISHER_CANCELLED, capture(&captured, cancel, &cancelled));
	EXPECT_TRUE(cancelled);
	EXPECT_EQ(nullptr, captured);
	publisher_version_free(&captured);
	auto versions = root / "workspace/files/versions";
	if (std::filesystem::exists(versions))
		EXPECT_TRUE(std::filesystem::is_empty(versions));
}

TEST_F(Storage, MissingVersionDiagnosticClipsNamesAtUtf8Boundaries)
{
	std::string name = "bin/";
	for (size_t i = 0; i < 80; ++i)
		name += "\xe9\x9b\xaa";
	name += ".bin";
	publisher_buffer *canonical = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_normalize_name(name.c_str(),
		&canonical, &error));
	publisher_buffer_free(&canonical);
	std::string identity = identity_for(name.c_str());
	publisher_version *version = nullptr;
	EXPECT_EQ(PUBLISHER_NOT_FOUND, publisher_read_version(nullptr, 0,
		name.c_str(), identity.c_str(), nullptr, nullptr, &version,
		&error));
	EXPECT_EQ(nullptr, version);
	EXPECT_NE(nullptr, strstr(error.message, "bin/\xe9\x9b\xaa"));
	EXPECT_NE(nullptr, strstr(error.message, identity.c_str()));
	EXPECT_NE(nullptr, strstr(error.message, "0 file repositories"));
	EXPECT_NE(nullptr, strstr(error.message, "upstream"));
	EXPECT_EQ(0, error.native_code);
	EXPECT_EQ(0, error.http_status);
	const auto *text = reinterpret_cast<const unsigned char *>(
		error.message);
	while (*text) {
		if (*text < 128) {
			++text;
			continue;
		}
		ASSERT_EQ(*text++, 0xe9);
		ASSERT_EQ(*text++, 0x9b);
		ASSERT_EQ(*text++, 0xaa);
	}
}

TEST_F(Storage, MissingPathLogsNativeProbe)
{
	std::string missing = (root / "missing").string();
	publisher_diagnostic event{};
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *e, void *state) {
			if (!strcmp(e->operation, "filesystem"))
				*(publisher_diagnostic *)state = *e;
		}, &event});
	publisher_release *release = nullptr;
	auto status = publisher_read_release(missing.c_str(), "absent",
		nullptr, nullptr, &release, nullptr);
	publisher_set_thread_logger(old);
	EXPECT_EQ(status, PUBLISHER_NOT_FOUND);
	EXPECT_STREQ(event.reason, "not_found");
	EXPECT_STREQ(event.level, "debug");
	EXPECT_NE(event.native_code, 0);
	EXPECT_NE(strstr(event.location, "missing"), nullptr);
	publisher_release_free(&release);
}

TEST_F(Storage, MissingNativeVersionRetainsNativeErrorCode)
{
	std::string missing = (root / "missing").string();
	const char *providers[] = {missing.c_str()};
	std::string identity = identity_for("bin/test.bin");
	publisher_version *version = nullptr;
	EXPECT_EQ(PUBLISHER_NOT_FOUND, publisher_read_version(providers, 1,
		"bin/test.bin", identity.c_str(), nullptr, nullptr, &version,
		&error));
	EXPECT_EQ(nullptr, version);
	EXPECT_EQ(PUBLISHER_NOT_FOUND, error.status);
	EXPECT_EQ(ENOENT, error.native_code);
	EXPECT_EQ(0, error.http_status);
}

TEST_F(Storage, LogsVersionAbsenceOnlyAfterAllRootsMiss)
{
	std::string first = (root / "missing").string();
	std::string second = (root / "also-missing").string();
	const char *providers[] = {first.c_str(), second.c_str()};
	std::string id = identity_for("bin/test.bin");
	publisher_version *version = nullptr;
	std::vector<publisher_diagnostic> events;
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *e, void *state) {
			using Events = std::vector<publisher_diagnostic>;
			if (!strcmp(e->operation, "read_version"))
				static_cast<Events *>(state)->push_back(*e);
		}, &events});
	auto status = publisher_read_version(providers, 2, "bin/test.bin",
		id.c_str(), nullptr, nullptr, &version, nullptr);
	publisher_set_thread_logger(old);
	EXPECT_EQ(status, PUBLISHER_NOT_FOUND);
	ASSERT_EQ(events.size(), 3u);
	EXPECT_STREQ(events[0].level, "debug");
	EXPECT_STREQ(events[1].level, "debug");
	EXPECT_STREQ(events[2].reason, "version_not_found");
	EXPECT_EQ(events[2].repositories, 2u);
	EXPECT_EQ(events[2].version, id);
	EXPECT_STREQ(events[2].resource, "bin/test.bin");
}

TEST_F(Storage, MissingHttpVersionRetainsResponseStatus)
{
	publisher_test::HttpServer server(root);
	std::string identity = identity_for("bin/test.bin");
	const char *providers[] = {server.url.c_str()};
	publisher_version *version = nullptr;
	EXPECT_EQ(PUBLISHER_NOT_FOUND, publisher_read_version(providers, 1,
		"bin/test.bin", identity.c_str(), nullptr, nullptr, &version,
		&error));
	EXPECT_EQ(nullptr, version);
	EXPECT_EQ(PUBLISHER_NOT_FOUND, error.status);
	EXPECT_EQ(404, error.http_status);
}

TEST_F(Storage, MissingHttpPayloadRetainsResponseStatus)
{
	source("content", "game.exe", PUBLISHER_LOOSE);
	publisher_version *version = nullptr;
	ASSERT_EQ(PUBLISHER_OK, capture(&version)) << error.message;
	const auto *info = publisher_version_info(version);
	publisher_test::HttpServer server(root);
	server.respond(std::string("/objects/") + info->sha256, 404,
		"missing");
	const char *providers[] = {server.url.c_str()};
	EXPECT_EQ(PUBLISHER_NOT_FOUND, publisher_verify_version(providers, 1,
		version, nullptr, nullptr, &error));
	EXPECT_EQ(PUBLISHER_NOT_FOUND, error.status);
	EXPECT_EQ(404, error.http_status);
	publisher_version_free(&version);
}

TEST_F(Storage, ConcurrentPublicationAcceptsIdenticalWinningBytes)
{
	for (bool descriptor : {false, true}) {
		SCOPED_TRACE(descriptor);
		std::string files = (root / (descriptor ? "metadata-race"
			: "object-race")).string();
		std::string input = (root / "race-source").string();
		publisher_test::write(input, "concurrent immutable content");
		if (descriptor) {
			publisher_version *first = nullptr;
			ASSERT_EQ(PUBLISHER_OK, publisher_capture_version(
				files.c_str(), input.c_str(), "bin/race.bin",
				nullptr,
				PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr,
				&first, &error)) << error.message;
			std::string id = publisher_version_info(first)->version;
			std::filesystem::remove(std::filesystem::path(files) /
				"versions" / (id + ".json"));
			publisher_version_free(&first);
		}
		struct context {
			const char *files;
			const char *input;
			const char *target;
			bool raced;
			publisher_status status;
		} state = {files.c_str(), input.c_str(), descriptor
			? "/versions/" : "/objects/", false, PUBLISHER_IO};
		auto race = [](const publisher_progress *event, void *opaque) {
			auto *state = static_cast<context *>(opaque);
			if (state->raced || strcmp(event->phase, "copy") ||
				!strstr(event->path, state->target))
				return 1;
			state->raced = true;
			publisher_version *winner = nullptr;
			publisher_error error{};
			state->status = publisher_capture_version(state->files,
				state->input, "bin/race.bin",
				nullptr, PUBLISHER_COMPRESSION_AUTO, nullptr,
				nullptr, &winner, &error);
			publisher_version_free(&winner);
			return 1;
		};
		publisher_version *version = nullptr;
		EXPECT_EQ(PUBLISHER_OK, publisher_capture_version(files.c_str(),
			input.c_str(), "bin/race.bin", nullptr,
			PUBLISHER_COMPRESSION_AUTO, race, &state, &version,
			&error)) << error.message;
		EXPECT_TRUE(state.raced);
		EXPECT_EQ(PUBLISHER_OK, state.status);
		ASSERT_NE(nullptr, version);
		const char *providers[] = {files.c_str()};
		EXPECT_EQ(PUBLISHER_OK, publisher_verify_version(providers, 1,
			version, nullptr, nullptr, &error)) << error.message;
		publisher_version_free(&version);
	}
}

TEST_F(Storage, ConcurrentPublicationRejectsCorruptWinningBytes)
{
	std::string files = (root / "corrupt-race").string();
	std::string input = (root / "race-source").string();
	publisher_test::write(input, "concurrent immutable content");
	bool raced = false;
	auto race = [](const publisher_progress *event, void *opaque) {
		auto *raced = static_cast<bool *>(opaque);
		if (!*raced && !strcmp(event->phase, "copy") &&
			strstr(event->path, "/objects/")) {
			*raced = true;
			publisher_test::write(event->path, "corrupt");
		}
		return 1;
	};
	publisher_version *version = nullptr;
	EXPECT_EQ(PUBLISHER_INTEGRITY, publisher_capture_version(files.c_str(),
		input.c_str(), "bin/race.bin", nullptr,
		PUBLISHER_COMPRESSION_AUTO, race, &raced, &version, &error));
	EXPECT_TRUE(raced);
	EXPECT_EQ(nullptr, version);
}
