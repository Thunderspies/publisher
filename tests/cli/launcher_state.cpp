#include "../support.hpp"
#include "../../launcher/state.h"
#include "../../src/internal.h"
#include <gtest/gtest.h>
#include <cstdlib>
#include <cstring>

namespace {

class LauncherState : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	pl_fs *root = nullptr;
	publisher_error error{};
	pl_inventory base{};

	static char *copy(const char *text)
	{
		size_t length = strlen(text) + 1;
		char *out = static_cast<char *>(malloc(length));
		if (out)
			memcpy(out, text, length);
		return out;
	}

	publisher_version *version(const char *name, bool header)
	{
		publisher_file_info info{};
		info.name = name;
		info.sha256 = "e3b0c44298fc1c149afbf4c8996fb92427"
			"ae41e4649b934ca495991b7852b855";
		info.logical_sha256 = info.sha256;
		info.logical_md5 = "d41d8cd98f00b204e9800998ecf8427e";
		if (header) {
			info.header_recipe.mode = PUBLISHER_HEADER_PREFIX;
			info.header_sha256 = info.sha256;
		}
		publisher_buffer *bytes = nullptr;
		publisher_version *result = nullptr;
		EXPECT_EQ(publisher_version_encode(&info, &bytes, &error),
			PUBLISHER_OK) << error.message;
		if (bytes) {
			EXPECT_EQ(publisher_version_decode(
				publisher_buffer_data(bytes),
				publisher_buffer_size(bytes), nullptr, &result,
				&error), PUBLISHER_OK) << error.message;
		}
		publisher_buffer_free(&bytes);
		return result;
	}

	void populate()
	{
		base.records = static_cast<pl_record *>(calloc(2,
			sizeof(*base.records)));
		ASSERT_NE(base.records, nullptr);
		base.count = 2;
		base.records[0].version = version("bin/example.bin", true);
		base.records[0].archive = copy("piggs/assets.hogg");
		base.records[1].version = version("game.exe", false);
		ASSERT_NE(base.records[0].version, nullptr);
		ASSERT_NE(base.records[1].version, nullptr);
		const auto *asset =
			publisher_version_info(base.records[0].version);
		const auto *loose =
			publisher_version_info(base.records[1].version);
		publisher_release_entry entries[] = {
			{nullptr, asset->version, PUBLISHER_ASSET,
				"piggs/assets.hogg"},
			{nullptr, loose->version, PUBLISHER_LOOSE, nullptr}
		};
		const char *archives[] = {"piggs/assets.hogg",
			"piggs/empty.hogg"};
		const char *arguments[] = {"", "--literal", "a b"};
		publisher_release_info release{};
		release.name = "base";
		release.entries = entries;
		release.entry_count = 2;
		release.archives = archives;
		release.archive_count = 2;
		release.entrypoint = "game.exe";
		release.run_arguments = arguments;
		release.run_argument_count = 3;
		publisher_buffer *bytes = nullptr;
		ASSERT_EQ(publisher_release_encode(&release, &bytes, &error),
			PUBLISHER_OK) << error.message;
		ASSERT_EQ(publisher_release_decode(publisher_buffer_data(bytes),
			publisher_buffer_size(bytes), &base.release, &error),
			PUBLISHER_OK) << error.message;
		publisher_buffer_free(&bytes);
		base.owned.items = static_cast<char **>(calloc(3,
			sizeof(*base.owned.items)));
		ASSERT_NE(base.owned.items, nullptr);
		base.owned.count = 3;
		base.owned.items[0] = copy("piggs/assets.hogg");
		base.owned.items[1] = copy("piggs/empty.hogg");
		base.owned.items[2] = copy("game.exe");
		base.directories.items = static_cast<char **>(calloc(2,
			sizeof(*base.directories.items)));
		ASSERT_NE(base.directories.items, nullptr);
		base.directories.count = 2;
		base.directories.items[0] = copy("piggs");
		base.directories.items[1] = copy("obsolete");
	}

	std::string saved()
	{
		EXPECT_EQ(pl_state_save(root, "test-root", &base, &error),
			PUBLISHER_OK) << error.message;
		return publisher_test::read(temporary.path / "state.json");
	}

	void reject(const std::string &text,
		publisher_status expected = PUBLISHER_INTEGRITY)
	{
		publisher_test::write(temporary.path / "state.json", text);
		pl_inventory result{};
		result.incomplete = 17;
		EXPECT_EQ(pl_state_load(root, "test-root", &result, &error),
			expected) << error.message;
		EXPECT_EQ(result.release, nullptr);
		EXPECT_EQ(result.records, nullptr);
		EXPECT_EQ(result.count, 0u);
		EXPECT_EQ(result.owned.count, 0u);
		EXPECT_EQ(result.attempt_count, 0u);
		EXPECT_EQ(result.incomplete, 0);
		EXPECT_EQ(publisher_test::read(temporary.path / "state.json"),
			text);
		pl_inventory_free(&result);
	}

	void SetUp() override
	{
		ASSERT_EQ(pl_fs_open(temporary.path.u8string().c_str(), 0,
			&root, &error), PUBLISHER_OK) << error.message;
	}

	void TearDown() override
	{
		pl_inventory_free(&base);
		pl_fs_close(&root);
	}
};

TEST_F(LauncherState, MissingStateIsAnEmptyInventory)
{
	pl_inventory inventory{};
	EXPECT_EQ(pl_state_load(root, "test-root", &inventory, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(inventory.release, nullptr);
	EXPECT_EQ(inventory.records, nullptr);
	EXPECT_EQ(inventory.count, 0u);
	EXPECT_EQ(inventory.owned.count, 0u);
	EXPECT_EQ(inventory.incomplete, 0);
	pl_inventory_free(&inventory);
}

TEST_F(LauncherState, CompleteStateRoundTripsVerifiedDestinations)
{
	populate();
	base.verified = static_cast<pl_verified_destination *>(calloc(
		1, sizeof(*base.verified)));
	ASSERT_NE(base.verified, nullptr);
	base.verified_count = 1;
	auto &verified = base.verified[0];
	verified.path = copy("piggs/assets.hogg");
	strcpy(verified.file.identity, "file:8:23");
	verified.file.size = 1234;
	verified.file.links = 1;
	verified.file.times[0] = 444;
	verified.file.times[1] = 5;
	verified.file.times[2] = 445;
	verified.file.times[3] = 6;
	verified.file.writable = true;
	ASSERT_FALSE(saved().empty());

	pl_inventory result{};
	ASSERT_EQ(pl_state_load(root, "test-root", &result, &error),
		PUBLISHER_OK) << error.message;
	if (result.verified_count == 1) {
		const auto &loaded = result.verified[0];
		EXPECT_STREQ(loaded.path, verified.path);
		EXPECT_STREQ(loaded.file.identity, verified.file.identity);
		EXPECT_EQ(loaded.file.size, verified.file.size);
		EXPECT_EQ(loaded.file.links, verified.file.links);
		for (size_t i = 0; i < 4; ++i)
			EXPECT_EQ(loaded.file.times[i], verified.file.times[i]);
		EXPECT_TRUE(loaded.file.writable);
	}
	EXPECT_EQ(result.verified_count, 1u);
	pl_inventory_free(&result);
}

TEST_F(LauncherState, CompleteStateRoundTripsExactMetadataAndLaunchSettings)
{
	populate();
	const std::string original = saved();
	const std::string size_field = "\"stored_size\":0";
	const size_t size_position = original.find(size_field);
	ASSERT_NE(size_position, std::string::npos);
	std::string reformatted = original;
	reformatted.replace(size_position, size_field.size(),
		"\"stored_size\" : -0");
	publisher_test::write(temporary.path / "state.json", reformatted);
	EXPECT_FALSE(publisher_test::fs::exists(temporary.path / "state.next"));
	pl_inventory result{};
	ASSERT_EQ(pl_state_load(root, "test-root", &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(result.count, 2u);
	EXPECT_EQ(result.owned.count, 3u);
	EXPECT_EQ(result.directories.count, 2u);
	ASSERT_NE(result.release, nullptr);
	const auto *release = publisher_release_info_get(result.release);
	EXPECT_STREQ(release->name, "base");
	EXPECT_STREQ(release->entrypoint, "game.exe");
	ASSERT_EQ(release->run_argument_count, 3u);
	EXPECT_STREQ(release->run_arguments[0], "");
	EXPECT_STREQ(release->run_arguments[1], "--literal");
	EXPECT_STREQ(release->run_arguments[2], "a b");
	EXPECT_EQ(release->archive_count, 2u);
	EXPECT_EQ(result.incomplete, 0);
	for (size_t i = 0; i < 2; ++i) {
		const auto *before =
			publisher_version_info(base.records[i].version);
		const auto *after =
			publisher_version_info(result.records[i].version);
		EXPECT_STREQ(before->version, after->version);
		EXPECT_STREQ(before->name, after->name);
		EXPECT_EQ(before->header_recipe.mode,
			after->header_recipe.mode);
	}
	EXPECT_EQ(pl_state_save(root, "test-root", &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(temporary.path / "state.json"), original);
	pl_inventory_free(&result);
	EXPECT_EQ(result.records, nullptr);
}

TEST_F(LauncherState, UnchangedCheckpointNeedsNoTemporaryFile)
{
	populate();
	char digest[65] = {};
	ASSERT_EQ(pl_state_save(root, "test-root", &base, &error, digest),
		PUBLISHER_OK) << error.message;
	const auto state = temporary.path / "state.json";
	const auto next = temporary.path / "state.next";
	const auto original = publisher_test::read(state);
	ASSERT_FALSE(original.empty());
	ASSERT_EQ(original.back(), '\n');
	char expected[65];
	ASSERT_EQ(px_hash(original.data(), original.size() - 1, expected,
		&error), PUBLISHER_OK);
	ASSERT_STREQ(digest, expected);

	ASSERT_TRUE(publisher_test::fs::create_directory(next));
	EXPECT_EQ(pl_state_save(root, "test-root", &base, &error, digest),
		PUBLISHER_OK) << error.message;
	base.incomplete = 1;
	EXPECT_NE(pl_state_save(root, "test-root", &base, &error, digest),
		PUBLISHER_OK);
	EXPECT_STREQ(digest, expected);
	EXPECT_EQ(publisher_test::read(state), original);
	ASSERT_TRUE(publisher_test::fs::remove(next));
	ASSERT_EQ(pl_state_save(root, "test-root", &base, &error, digest),
		PUBLISHER_OK) << error.message;
	EXPECT_STRNE(digest, expected);
}

TEST_F(LauncherState, FixedSnapshotTracksMutableCheckpointFields)
{
	populate();
	const auto state = temporary.path / "state.json";
	const auto next = temporary.path / "state.next";
	const auto original = saved();
	char digest[65] = {};
	auto checkpoint = [&]() {
		return pl_state_save(root, "test-root", &base, &error, digest,
			true);
	};
	ASSERT_EQ(checkpoint(), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(state), original);
	const std::string first = digest;
	ASSERT_TRUE(publisher_test::fs::create_directory(next));
	EXPECT_EQ(checkpoint(), PUBLISHER_OK) << error.message;
	free(base.directories.items[1]);
	base.directories.items[1] = copy("changed");
	EXPECT_NE(checkpoint(), PUBLISHER_OK);
	EXPECT_EQ(first, digest);
	EXPECT_EQ(publisher_test::read(state), original);
	ASSERT_TRUE(publisher_test::fs::remove(next));
	ASSERT_EQ(checkpoint(), PUBLISHER_OK) << error.message;
	EXPECT_NE(first, digest);
	const auto changed = publisher_test::read(state);
	EXPECT_NE(changed, original);
	EXPECT_EQ(changed, saved());
	const std::string second = digest;
	base.incomplete = 1;
	ASSERT_EQ(checkpoint(), PUBLISHER_OK) << error.message;
	EXPECT_NE(second, digest);
	const auto incomplete = publisher_test::read(state);
	EXPECT_EQ(incomplete, saved());
}

TEST_F(LauncherState, LoadsLegacyPendingInventory)
{
	populate();
	ASSERT_FALSE(saved().empty());
	auto *pinned = base.release;
	pl_inventory restored{};
	ASSERT_EQ(pl_checkpoint_load(root, "test-root", "test-transaction",
		&pinned, &base, &restored, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(pinned, base.release);
	EXPECT_STREQ(publisher_release_info_get(restored.release)->name, "base");
	EXPECT_EQ(restored.count, base.count);
	pl_inventory_free(&restored);
}

TEST_F(LauncherState, LargeInventoryPreservesOrderAndRejectsBadMetadata)
{
	const size_t count = 4099;
	base.incomplete = 1;
	base.records = static_cast<pl_record *>(calloc(count,
		sizeof(*base.records)));
	ASSERT_NE(base.records, nullptr);
	base.count = count;
	for (size_t i = 0; i < count; ++i) {
		auto name = "file" + std::to_string(i);
		base.records[i].version = version(name.c_str(), i % 2);
		ASSERT_NE(base.records[i].version, nullptr);
	}
	auto bytes = saved();
	pl_inventory result{};
	ASSERT_EQ(pl_state_load(root, "test-root", &result, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(result.count, count);
	for (size_t i = 0; i < count; ++i)
		EXPECT_STREQ(publisher_version_info(result.records[i].version)
			->name, ("file" + std::to_string(i)).c_str());
	pl_inventory_free(&result);
	auto last = bytes.find("file4098");
	ASSERT_NE(last, std::string::npos);
	bytes[last] = 'x';
	reject(bytes);
}

TEST_F(LauncherState, EmptyBoundStateRoundTrips)
{
	ASSERT_FALSE(saved().empty());
	pl_inventory result{};
	ASSERT_EQ(pl_state_load(root, "test-root", &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(result.release, nullptr);
	EXPECT_EQ(result.count, 0u);
	pl_inventory_free(&result);
}

TEST_F(LauncherState, RejectsMismatchedIdentityAndUnknownSchema)
{
	std::string bytes = saved();
	pl_inventory result{};
	EXPECT_EQ(pl_state_load(root, "different-root", &result, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(result.records, nullptr);
	const char *obsolete[] = {"publisher.launcher/1",
		"publisher.launcher/2", "publisher.launcher/3",
		"publisher.launcher/99"};
	for (const char *schema : obsolete) {
		std::string copy = bytes;
		copy.replace(copy.find("publisher.launcher/4"),
			strlen("publisher.launcher/4"), schema);
		reject(copy, PUBLISHER_UNSUPPORTED);
	}
}

TEST_F(LauncherState, RejectsUnknownDuplicateAndMalformedRootFields)
{
	std::string bytes = saved();
	std::string unknown = bytes;
	unknown.insert(unknown.find_last_of('}'), ",\"extra\":true");
	reject(unknown);
	std::string duplicate = bytes;
	duplicate.replace(duplicate.find("\"directories\""),
		strlen("\"directories\""), "\"schema\"");
	reject(duplicate);
	reject("{");
	reject("");
	reject("[]");
	bytes.replace(bytes.find("\"incomplete\":false"),
		strlen("\"incomplete\":false"), "\"incomplete\":0");
	reject(bytes);
}

TEST_F(LauncherState, RejectsUnsafePathsAndContradictoryPlacement)
{
	populate();
	std::string bytes = saved();
	std::string unsafe = bytes;
	unsafe.replace(unsafe.find("\"owned\":[\"piggs/assets.hogg\""),
		strlen("\"owned\":[\"piggs/assets.hogg\""),
		"\"owned\":[\"../escape\"");
	reject(unsafe);
	std::string misplaced = bytes;
	misplaced.replace(misplaced.find("\"archive\":\"piggs/assets.hogg\""),
		strlen("\"archive\":\"piggs/assets.hogg\""),
		"\"archive\":null");
	reject(misplaced);
	std::string missing = bytes;
	missing.replace(missing.find("\"owned\":[\"piggs/assets.hogg\""),
		strlen("\"owned\":[\"piggs/assets.hogg\""),
		"\"owned\":[\"piggs/other.hogg\"");
	reject(missing);
}

TEST_F(LauncherState, RejectsUnauthenticatedMetadata)
{
	populate();
	std::string bytes = saved();
	size_t offset = bytes.find("\"logical_md5\":\"") +
		strlen("\"logical_md5\":\"");
	ASSERT_GT(offset, strlen("\"logical_md5\":\""));
	bytes[offset] = bytes[offset] == '0' ? '1' : '0';
	reject(bytes);
}

TEST_F(LauncherState, RejectsObsoleteMetadataAndLearnedDigests)
{
	populate();
	const std::string original = saved();
	const std::string schema = "publisher.file-version/1";
	const std::string field = "\"metadata\":";
	const std::string last = "\"stored_size\":0}";
	const size_t offset = original.find(schema);
	const size_t begin = original.find(field) + field.size();
	const size_t end = original.find(last, begin) + last.size();
	ASSERT_NE(offset, std::string::npos);
	ASSERT_GT(begin, field.size());
	ASSERT_GT(end, begin);
	const std::string identity =
		publisher_version_info(base.records[0].version)->version;
	const size_t version = original.find("\"version\":\"" + identity);
	ASSERT_NE(version, std::string::npos);
	for (const char *obsolete : {"publisher.file-version/2",
		"publisher.file-version/3"}) {
		std::string bytes = original;
		bytes.replace(offset, schema.size(), obsolete);
		const std::string metadata = bytes.substr(begin, end - begin)
			+ '\n';
		char digest[65];
		ASSERT_EQ(px_hash(metadata.data(), metadata.size(), digest,
			&error), PUBLISHER_OK) << error.message;
		bytes.replace(version + strlen("\"version\":\"") + 64, 64,
			digest);
		reject(bytes, PUBLISHER_UNSUPPORTED);
	}
	std::string legacy = original;
	legacy.insert(end, ",\"logical_sha256\":null");
	reject(legacy);
}

TEST_F(LauncherState, RejectsReorderedMetadataWithMatchingDigest)
{
	populate();
	std::string bytes = saved();
	const std::string keys = "\"size\":0,\"stored_size\":0}";
	const size_t end = bytes.find(keys);
	const size_t field = bytes.find("\"metadata\":");
	ASSERT_NE(end, std::string::npos);
	ASSERT_NE(field, std::string::npos);
	bytes.replace(end, keys.size(), "\"stored_size\":0,\"size\":0}");
	const size_t begin = field + strlen("\"metadata\":");
	ASSERT_GT(end, begin);
	const std::string metadata = bytes.substr(begin,
		end + keys.size() - begin) + '\n';
	char digest[65];
	ASSERT_EQ(px_hash(metadata.data(), metadata.size(), digest, &error),
		PUBLISHER_OK) << error.message;
	const std::string identity =
		publisher_version_info(base.records[0].version)->version;
	const std::string record = "\"version\":\"" + identity;
	const size_t offset = bytes.find(record);
	ASSERT_NE(offset, std::string::npos);
	bytes.replace(offset + record.size() - 64, 64, digest);
	reject(bytes);
	EXPECT_STREQ(error.message, "File-version bytes are not canonical");
}

TEST_F(LauncherState, IncompleteStateRetainsMovedArchiveCopies)
{
	populate();
	base.incomplete = 1;
	base.records = static_cast<pl_record *>(realloc(base.records,
		3 * sizeof(*base.records)));
	ASSERT_NE(base.records, nullptr);
	base.records[2] = {};
	base.records[2].version = version("bin/example.bin", true);
	base.records[2].archive = copy("piggs/moved.hogg");
	base.count = 3;
	ASSERT_FALSE(saved().empty());
	pl_inventory result{};
	ASSERT_EQ(pl_state_load(root, "test-root", &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(result.incomplete, 1);
	EXPECT_EQ(result.count, 3u);
	EXPECT_STREQ(result.records[2].archive, "piggs/moved.hogg");
	pl_inventory_free(&result);
	std::string previous = publisher_test::read(temporary.path /
		"state.json");
	free(base.records[2].archive);
	base.records[2].archive = copy("piggs/assets.hogg");
	EXPECT_EQ(pl_state_save(root, "test-root", &base, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(publisher_test::read(temporary.path / "state.json"),
		previous);
}

TEST_F(LauncherState, FailedPublicationPreservesPreviousState)
{
	std::string previous = saved();
	publisher_test::fs::create_directory(temporary.path / "state.next");
	EXPECT_NE(pl_state_save(root, "test-root", &base, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_test::read(temporary.path / "state.json"),
		previous);
}

TEST_F(LauncherState, StaleTemporaryHardlinkDoesNotModifyExternalFile)
{
	ASSERT_FALSE(saved().empty());
	publisher_test::TemporaryDirectory outside;
	const std::string original = "unmanaged external bytes";
	publisher_test::write(outside.path / "external", original);
	publisher_test::fs::create_hard_link(outside.path / "external",
		temporary.path / "state.next");
	EXPECT_EQ(pl_state_save(root, "test-root", &base, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_test::read(outside.path / "external"), original);
	EXPECT_FALSE(publisher_test::fs::exists(temporary.path / "state.next"));
}

#ifndef _WIN32
TEST_F(LauncherState, StaleTemporarySymlinkIsPreservedAndRejected)
{
	std::string previous = saved();
	publisher_test::TemporaryDirectory outside;
	const std::string original = "unmanaged external bytes";
	publisher_test::write(outside.path / "external", original);
	publisher_test::fs::create_symlink(outside.path / "external",
		temporary.path / "state.next");
	EXPECT_EQ(pl_state_save(root, "test-root", &base, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_test::read(outside.path / "external"), original);
	EXPECT_TRUE(publisher_test::fs::is_symlink(temporary.path /
		"state.next"));
	EXPECT_EQ(publisher_test::read(temporary.path / "state.json"),
		previous);
}
#endif

TEST_F(LauncherState, IncompleteAttemptsRoundTripWithoutPreclaimingOwnership)
{
	base.incomplete = 1;
	base.attempts = static_cast<pl_attempt *>(calloc(1,
		sizeof(*base.attempts)));
	ASSERT_NE(base.attempts, nullptr);
	base.attempt_count = 1;
	base.attempts[0].path = copy("new.exe");
	strcpy(base.attempts[0].identity, "posix:1:2");
	ASSERT_FALSE(saved().empty());
	pl_inventory result{};
	ASSERT_EQ(pl_state_load(root, "test-root", &result, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(result.owned.count, 0u);
	ASSERT_EQ(result.attempt_count, 1u);
	EXPECT_STREQ(result.attempts[0].path, "new.exe");
	EXPECT_STREQ(result.attempts[0].identity, "posix:1:2");
	pl_inventory_free(&result);
	EXPECT_EQ(result.attempts, nullptr);
	base.incomplete = 0;
	EXPECT_EQ(pl_state_save(root, "test-root", &base, &error),
		PUBLISHER_INTEGRITY);
}

TEST_F(LauncherState, RejectsUnsafeDuplicateAndInvalidAttemptIdentities)
{
	base.incomplete = 1;
	base.attempts = static_cast<pl_attempt *>(calloc(1,
		sizeof(*base.attempts)));
	ASSERT_NE(base.attempts, nullptr);
	base.attempt_count = 1;
	base.attempts[0].path = copy("new.exe");
	strcpy(base.attempts[0].identity, "posix:1:2");
	std::string bytes = saved();
	std::string unsafe = bytes;
	unsafe.replace(unsafe.find("\"path\":\"new.exe\""),
		strlen("\"path\":\"new.exe\""), "\"path\":\"../escape\"");
	reject(unsafe);
	std::string empty = bytes;
	empty.replace(empty.find("\"identity\":\"posix:1:2\""),
		strlen("\"identity\":\"posix:1:2\""), "\"identity\":\"\"");
	reject(empty);
	std::string long_identity = bytes;
	long_identity.replace(long_identity.find("posix:1:2"),
		strlen("posix:1:2"), std::string(128, 'a'));
	reject(long_identity);
	std::string duplicate = bytes;
	std::string attempt = "{\"path\":\"new.exe\","
		"\"identity\":\"posix:1:2\"}";
	duplicate.replace(duplicate.find(attempt), attempt.size(),
		attempt + "," + attempt);
	reject(duplicate);
}

} /* namespace */
