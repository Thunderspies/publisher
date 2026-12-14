#include "../support.hpp"
#include <publisher/publisher.hpp>
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <cstring>
#include <vector>

namespace fs = std::filesystem;

static_assert(&publisher::publisher_list_versions ==
	&::publisher_list_versions, "Exact C API import");

namespace {

class Repository : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "files";
	publisher_error error{};

	std::string add(const char *name, const char *content)
	{
		fs::path source = temporary.path / "source";
		publisher_test::write(source, content);
		publisher_version *version = nullptr;
		EXPECT_EQ(publisher_capture_version(root.u8string().c_str(),
			source.u8string().c_str(), name,
			nullptr, PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr,
			&version, &error), PUBLISHER_OK) << error.message;
		std::string id = version
			? publisher_version_info(version)->version : "";
		publisher_version_free(&version);
		return id;
	}

	void sql(const std::string &query)
	{
		sqlite3 *db = nullptr;
		ASSERT_EQ(sqlite3_open((root /
			".publisher/repository.sqlite3").u8string().c_str(),
			&db), SQLITE_OK);
		EXPECT_EQ(sqlite3_exec(db, query.c_str(), nullptr, nullptr,
			nullptr), SQLITE_OK) << sqlite3_errmsg(db);
		sqlite3_close(db);
	}
};

TEST_F(Repository, MissingInventoryIsEmptyAndDoesNotCreateState)
{
	for (bool existing : {false, true}) {
		if (existing)
			fs::create_directory(root);
		publisher_repository_versions *versions = nullptr;
		ASSERT_EQ(publisher_list_versions(root.u8string().c_str(),
			&versions, &error), PUBLISHER_OK) << error.message;
		ASSERT_NE(versions, nullptr);
		EXPECT_EQ(publisher_repository_versions_count(versions), 0u);
		EXPECT_EQ(publisher_repository_versions_data(versions),
			nullptr);
		EXPECT_FALSE(fs::exists(root / ".publisher"));
		EXPECT_EQ(fs::exists(root), existing);
		publisher_repository_versions_free(&versions);
		EXPECT_EQ(versions, nullptr);
	}
}

TEST_F(Repository, ReaddingAStoredFingerprintMovesItsSingleRowFirst)
{
	std::string first = add("file", "first");
	ASSERT_FALSE(first.empty());
	std::string original = publisher_test::read(root / "versions" /
		(first + ".json"));
	std::string second = add("file", "second");
	ASSERT_FALSE(second.empty());
	publisher_repository_versions *before = nullptr;
	ASSERT_EQ(publisher_list_versions(root.u8string().c_str(), &before,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_repository_versions_count(before), 2u);
	const auto *old = publisher_repository_versions_data(before);
	EXPECT_STREQ(old[0].version, second.c_str());
	EXPECT_STREQ(old[1].version, first.c_str());
	EXPECT_GT(old[1].last_added_unix_ms, 0);
	EXPECT_EQ(add("file", "first"), first);
	publisher_repository_versions *after = nullptr;
	ASSERT_EQ(publisher_list_versions(root.u8string().c_str(), &after,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_repository_versions_count(after), 2u);
	const auto *now = publisher_repository_versions_data(after);
	EXPECT_STREQ(now[0].version, first.c_str());
	EXPECT_STREQ(now[1].version, second.c_str());
	EXPECT_GE(now[0].last_added_unix_ms, old[1].last_added_unix_ms);
	EXPECT_STREQ(old[0].version, second.c_str());
	EXPECT_EQ(publisher_test::read(root / "versions" /
		(first + ".json")), original);
	publisher_repository_versions_free(&before);
	publisher_repository_versions_free(&after);
}

TEST_F(Repository, ListsAllNamesWithoutSourcesOrDescriptorScanning)
{
	std::string zulu = add("zulu", "last name");
	std::string alpha = add("alpha", "first name");
	fs::remove(temporary.path / "source");
	publisher_test::write(root / "versions" / (zulu + ".json"),
		"not a descriptor");
	publisher_repository_versions *versions = nullptr;
	ASSERT_EQ(publisher_list_versions(root.u8string().c_str(), &versions,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_repository_versions_count(versions), 2u);
	const auto *items = publisher_repository_versions_data(versions);
	EXPECT_STREQ(items[0].name, "alpha");
	EXPECT_STREQ(items[0].version, alpha.c_str());
	EXPECT_STREQ(items[1].name, "zulu");
	publisher_repository_versions_free(&versions);
}

TEST_F(Repository, MalformedSavedRowsFailWithoutChangingTheCatalog)
{
	std::string id = add("file", "content");
	ASSERT_FALSE(id.empty());
	const char *changes[] = {"name='other'", "version='bad'",
		"last_added_unix_ms='bad'", "last_added_unix_ms=-1",
		"sequence=0", "name=cast(x'66696c650078' AS TEXT)"};
	for (const char *change : changes) {
		SCOPED_TRACE(change);
		ASSERT_NO_FATAL_FAILURE(sql(
			std::string("UPDATE versions SET ") + change));
		std::string saved = publisher_test::read(root /
			".publisher/repository.sqlite3");
		publisher_repository_versions *versions = nullptr;
		EXPECT_EQ(publisher_list_versions(root.u8string().c_str(),
			&versions, &error), PUBLISHER_INTEGRITY);
		EXPECT_EQ(versions, nullptr);
		EXPECT_EQ(publisher_test::read(root /
			".publisher/repository.sqlite3"), saved);
		publisher_repository_versions_free(&versions);
		ASSERT_NO_FATAL_FAILURE(sql("UPDATE versions SET name='file',"
			"version='" + id + "',last_added_unix_ms=1,"
			"sequence=1"));
	}
}

TEST_F(Repository, InventoryFailureClearsCaptureAndRetainsPublishedBytes)
{
	std::string first = add("file", "first");
	ASSERT_FALSE(first.empty());
	fs::path catalog = root / ".publisher/repository.sqlite3";
	ASSERT_TRUE(fs::exists(catalog));
	fs::rename(catalog, catalog.string() + ".saved");
	fs::create_directory(catalog);
	fs::path source = temporary.path / "source";
	publisher_test::write(source, "second");
	publisher_version *version = nullptr;
	EXPECT_NE(publisher_capture_version(root.u8string().c_str(),
		source.u8string().c_str(), "file", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &version, &error),
		PUBLISHER_OK);
	EXPECT_EQ(version, nullptr);
	EXPECT_EQ(std::distance(fs::directory_iterator(root / "versions"),
		fs::directory_iterator{}), 2);
	EXPECT_NE(strstr(error.message, "inventory"), nullptr);
	publisher_version_free(&version);
}

TEST_F(Repository, ConcurrentWritersKeepOneRowPerFingerprint)
{
	fs::path source = temporary.path / "source";
	publisher_test::write(source, "shared content");
	publisher_status statuses[4]{};
	std::vector<std::thread> writers;
	for (int i = 0; i < 4; ++i)
		writers.emplace_back([&, i]() {
			publisher_version *version = nullptr;
			publisher_error error{};
			statuses[i] = publisher_capture_version(
				root.u8string().c_str(),
				source.u8string().c_str(),
				"file", nullptr,
				PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr,
				&version, &error);
			publisher_version_free(&version);
		});
	for (auto &writer : writers)
		writer.join();
	for (auto status : statuses)
		ASSERT_EQ(status, PUBLISHER_OK);
	publisher_repository_versions *versions = nullptr;
	ASSERT_EQ(publisher_list_versions(root.u8string().c_str(), &versions,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_repository_versions_count(versions), 1u);
	publisher_repository_versions_free(&versions);
}

TEST_F(Repository, InvalidArgumentsAndUnknownSchemasDoNotCreateInventory)
{
	publisher_repository_versions *versions = nullptr;
	const char *invalid[] = {nullptr, "", "https://example.invalid/files"};
	for (const char *root : invalid)
		EXPECT_EQ(publisher_list_versions(root, &versions, &error),
			PUBLISHER_INVALID);
	EXPECT_EQ(versions, nullptr);
	EXPECT_EQ(publisher_list_versions(root.u8string().c_str(), nullptr,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_repository_versions_count(nullptr), 0u);
	EXPECT_EQ(publisher_repository_versions_data(nullptr), nullptr);
	publisher_repository_versions_free(nullptr);
	ASSERT_FALSE(add("file", "content").empty());
	ASSERT_NO_FATAL_FAILURE(sql("PRAGMA application_id=1"));
	EXPECT_EQ(publisher_list_versions(root.u8string().c_str(), &versions,
		&error), PUBLISHER_UNSUPPORTED);
	EXPECT_EQ(versions, nullptr);
}

TEST_F(Repository, PreviousInventorySchemaIsRejectedWithoutChanges)
{
	ASSERT_FALSE(add("file", "content").empty());
	ASSERT_NO_FATAL_FAILURE(sql("PRAGMA user_version=1"));
	const auto database = root / ".publisher/repository.sqlite3";
	const auto saved = publisher_test::read(database);
	publisher_repository_versions *versions = nullptr;
	EXPECT_EQ(publisher_list_versions(root.u8string().c_str(), &versions,
		&error), PUBLISHER_UNSUPPORTED);
	EXPECT_EQ(versions, nullptr);
	EXPECT_EQ(publisher_test::read(database), saved);
}

TEST_F(Repository, SequenceExhaustionKeepsTheLastSuccessfulDate)
{
	ASSERT_FALSE(add("file", "content").empty());
	ASSERT_NO_FATAL_FAILURE(sql(
		"UPDATE versions SET sequence=9223372036854775807,"
		"last_added_unix_ms=1"));
	fs::path source = temporary.path / "source";
	publisher_version *version = nullptr;
	EXPECT_EQ(publisher_capture_version(root.u8string().c_str(),
		source.u8string().c_str(), "file", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &version, &error),
		PUBLISHER_CAPACITY);
	EXPECT_EQ(version, nullptr);
	publisher_repository_versions *versions = nullptr;
	ASSERT_EQ(publisher_list_versions(root.u8string().c_str(), &versions,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_repository_versions_count(versions), 1u);
	EXPECT_EQ(publisher_repository_versions_data(versions)[0]
		.last_added_unix_ms, 1);
	publisher_repository_versions_free(&versions);
}

TEST_F(Repository, InventoryLinksAreRejectedWithoutFollowingTheirTargets)
{
	fs::path target = temporary.path / "private-target";
	fs::create_directories(target);
	fs::create_directory(root);
	std::error_code code;
	fs::create_directory_symlink(target, root / ".publisher", code);
	if (code)
		GTEST_SKIP() << "Cannot create native symlink: "
			<< code.message();
	publisher_repository_versions *versions = nullptr;
	EXPECT_NE(publisher_list_versions(root.u8string().c_str(), &versions,
		&error), PUBLISHER_OK);
	EXPECT_EQ(versions, nullptr);
	EXPECT_TRUE(fs::is_empty(target));
}

} // namespace
