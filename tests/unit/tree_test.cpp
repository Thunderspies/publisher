#include "../support.hpp"
#include <publisher/publisher.h>
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <cstring>
#include <vector>

namespace fs = std::filesystem;
using publisher_test::read;
using publisher_test::write;

namespace {

class TreeTest : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "assets";
	fs::path repository = temporary.path / "files";
	publisher_tree *tree = nullptr;
	publisher_error error{};

	void SetUp() override
	{
		fs::create_directories(root);
		ASSERT_EQ(publisher_tree_init(root.string().c_str(),
			repository.string().c_str(), &tree, &error),
			PUBLISHER_OK)
			<< error.message;
	}

	void TearDown() override
	{
		publisher_tree_close(&tree);
	}

	publisher_ingestions *add(const char *path, int no_cache = 0,
		const publisher_header_recipe *recipe = nullptr,
		publisher_compression_policy compression =
			PUBLISHER_COMPRESSION_DEFAULT)
	{
		publisher_tree_request request{path, recipe, compression};
		publisher_ingestions *result = nullptr;
		EXPECT_EQ(publisher_tree_add(tree, &request, 1, no_cache,
			nullptr, nullptr, &result, &error), PUBLISHER_OK)
			<< error.message;
		return result;
	}

	void replace_memo_version(const char *version)
	{
		sqlite3 *db = nullptr;
		ASSERT_EQ(sqlite3_open((root / ".publisher/cache.sqlite3")
			.string().c_str(), &db), SQLITE_OK);
		sqlite3_stmt *statement = nullptr;
		ASSERT_EQ(sqlite3_prepare_v2(db,
			"UPDATE memo SET version=? WHERE path='file'", -1,
			&statement, nullptr), SQLITE_OK);
		ASSERT_EQ(sqlite3_bind_text(statement, 1, version, -1,
			SQLITE_TRANSIENT), SQLITE_OK);
		EXPECT_EQ(sqlite3_step(statement), SQLITE_DONE);
		sqlite3_finalize(statement);
		sqlite3_close(db);
	}
};

TEST_F(TreeTest, StoresExplicitAssetImmediatelyWithoutReleaseSelection)
{
	write(root / "Bin/Costume.bin", "first bytes");
	auto *result = add("Bin/Costume.bin");
	ASSERT_EQ(publisher_ingestions_count(result), 1u);
	const auto &item = publisher_ingestions_data(result)[0];
	EXPECT_STREQ(item.name, "bin/costume.bin");
	EXPECT_EQ(strlen(item.version), 128u);
	EXPECT_EQ(item.cached, 0);
	EXPECT_TRUE(fs::exists(repository / "versions" /
		(std::string(item.version) + ".json")));
	EXPECT_FALSE(fs::exists(root / "releases"));
	EXPECT_FALSE(fs::exists(root / ".publisher/state.sqlite3"));
	publisher_ingestions_free(&result);
}

TEST_F(TreeTest, ReusesUnchangedExplicitRequestAndRecomputesWithNoCache)
{
	write(root / "file", "content");
	auto *first = add("file");
	auto *second = add("file");
	auto *forced = add("file", 1);
	ASSERT_NE(first, nullptr);
	ASSERT_NE(second, nullptr);
	ASSERT_NE(forced, nullptr);
	EXPECT_STREQ(publisher_ingestions_data(first)[0].version,
		publisher_ingestions_data(second)[0].version);
	EXPECT_EQ(publisher_ingestions_data(second)[0].cached, 1);
	EXPECT_EQ(publisher_ingestions_data(forced)[0].cached, 0);
	publisher_ingestions_free(&first);
	publisher_ingestions_free(&second);
	publisher_ingestions_free(&forced);
}

TEST_F(TreeTest, MemoHitsRecordTheMostRecentRepositoryAddition)
{
	write(root / "file", "first");
	auto *first = add("file");
	ASSERT_NE(first, nullptr);
	std::string original = publisher_ingestions_data(first)[0].version;
	fs::path other = temporary.path / "other-source";
	write(other / "file", "second");
	publisher_tree *second_tree = nullptr;
	ASSERT_EQ(publisher_tree_init(other.u8string().c_str(),
		repository.u8string().c_str(), &second_tree, &error),
		PUBLISHER_OK) << error.message;
	publisher_tree_request request{"file", nullptr,
		PUBLISHER_COMPRESSION_DEFAULT};
	publisher_ingestions *second = nullptr;
	EXPECT_EQ(publisher_tree_add(second_tree, &request, 1, 0, nullptr,
		nullptr, &second, &error), PUBLISHER_OK) << error.message;
	publisher_ingestions_free(&second);
	publisher_tree_close(&second_tree);
	auto *cached = add("file");
	ASSERT_NE(cached, nullptr);
	EXPECT_EQ(publisher_ingestions_data(cached)[0].cached, 1);
	publisher_repository_versions *versions = nullptr;
	ASSERT_EQ(publisher_list_versions(repository.u8string().c_str(),
		&versions, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_repository_versions_count(versions), 2u);
	EXPECT_STREQ(publisher_repository_versions_data(versions)[0].version,
		original.c_str());
	publisher_repository_versions_free(&versions);
	publisher_ingestions_free(&first);
	publisher_ingestions_free(&cached);
}

TEST_F(TreeTest, NoCacheDoesNotCreateDatabase)
{
	write(root / "file", "content");
	auto *result = add("file", 1);
	EXPECT_FALSE(fs::exists(root / ".publisher/cache.sqlite3"));
	publisher_ingestions_free(&result);
}


TEST_F(TreeTest, ReaddingModifiedFileCreatesVersionWithoutCheckingOtherFiles)
{
	write(root / "file", "first");
	write(root / "other", "unrelated");
	auto *first = add("file");
	auto *other = add("other");
	fs::remove(root / "other");
	write(root / "file", "second bytes");
	auto *second = add("file");
	ASSERT_NE(first, nullptr);
	ASSERT_NE(second, nullptr);
	EXPECT_STRNE(publisher_ingestions_data(first)[0].version,
		publisher_ingestions_data(second)[0].version);
	EXPECT_TRUE(fs::exists(repository / "versions" /
		(std::string(publisher_ingestions_data(other)[0].version) +
			".json")));
	publisher_ingestions_free(&first);
	publisher_ingestions_free(&second);
	publisher_ingestions_free(&other);
}

TEST_F(TreeTest, OmittedCapturePoliciesResetToAutomatic)
{
	write(root / "file", std::string(4096, 'x'));
	publisher_header_recipe full{PUBLISHER_HEADER_FULL, 0, 0};
	auto *ordinary = add("file");
	auto *special = add("file", 0, &full, PUBLISHER_COMPRESSION_NEVER);
	auto *reset = add("file");
	ASSERT_NE(ordinary, nullptr);
	ASSERT_NE(special, nullptr);
	ASSERT_NE(reset, nullptr);
	EXPECT_STRNE(publisher_ingestions_data(ordinary)[0].version,
		publisher_ingestions_data(special)[0].version);
	EXPECT_STREQ(publisher_ingestions_data(ordinary)[0].version,
		publisher_ingestions_data(reset)[0].version);
	EXPECT_EQ(publisher_ingestions_data(reset)[0].cached, 0);
	publisher_ingestions_free(&ordinary);
	publisher_ingestions_free(&special);
	publisher_ingestions_free(&reset);
}

TEST_F(TreeTest, AcceptsContainedAbsolutePathAndSurvivesMovingTree)
{
	write(root / "File.bin", "content");
	std::string path = (root / "File.bin").string();
	auto *first = add(path.c_str());
	ASSERT_NE(first, nullptr);
	publisher_tree_close(&tree);
	fs::path moved = temporary.path / "moved";
	fs::rename(root, moved);
	root = moved;
	ASSERT_EQ(publisher_tree_open(root.string().c_str(), &tree, &error),
		PUBLISHER_OK) << error.message;
	auto *second = add("File.bin");
	ASSERT_NE(second, nullptr);
	EXPECT_STREQ(publisher_ingestions_data(first)[0].version,
		publisher_ingestions_data(second)[0].version);
	EXPECT_STREQ(publisher_ingestions_data(second)[0].source, "File.bin");
	publisher_ingestions_free(&first);
	publisher_ingestions_free(&second);
}

TEST_F(TreeTest, RejectsMissingDirectoryOutsideAndPrivateInputs)
{
	write(temporary.path / "outside", "outside");
	fs::create_directories(root / "directory");
	const std::string paths[] = {"missing", "directory", "../outside",
		".publisher/tree.json"};
	for (const auto &path : paths) {
		publisher_tree_request request{path.c_str(), nullptr, 0};
		publisher_ingestions *result = nullptr;
		EXPECT_NE(publisher_tree_add(tree, &request, 1, 0, nullptr,
			nullptr, &result, &error), PUBLISHER_OK) << path;
		EXPECT_EQ(result, nullptr);
	}
	EXPECT_FALSE(fs::exists(root / ".publisher/cache.sqlite3"));
	EXPECT_TRUE(fs::is_empty(repository / "versions"));
}

TEST_F(TreeTest, PreflightsEveryInputBeforePublishingAnyVersion)
{
	write(root / "first", "content");
	publisher_tree_request requests[] = {{"first", nullptr, 0},
		{"missing", nullptr, 0}};
	publisher_ingestions *result = nullptr;
	EXPECT_EQ(publisher_tree_add(tree, requests, 2, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(result, nullptr);
	EXPECT_FALSE(fs::exists(root / ".publisher/cache.sqlite3"));
	EXPECT_TRUE(fs::is_empty(repository / "versions"));
	EXPECT_NE(strstr(error.message, "No public versions written"), nullptr);
	EXPECT_EQ(strstr(error.message, "output may remain"), nullptr);
}

TEST_F(TreeTest, RejectsDuplicateDerivedNamesInsteadOfChoosingLastFile)
{
	write(root / "File", "content");
	publisher_tree_request requests[] = {{"File", nullptr, 0},
		{"./File", nullptr, 0}};
	publisher_ingestions *result = nullptr;
	EXPECT_EQ(publisher_tree_add(tree, requests, 2, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_INVALID);
	EXPECT_EQ(result, nullptr);
	EXPECT_TRUE(fs::is_empty(repository / "versions"));
}

TEST_F(TreeTest, RejectsSymbolicLinks)
{
	write(root / "file", "content");
	std::error_code failure;
	fs::create_symlink(root / "file", root / "link", failure);
	if (failure)
		GTEST_SKIP() << "Creating link fixture: " << failure.message();
	publisher_tree_request request{"link", nullptr, 0};
	publisher_ingestions *result = nullptr;
	EXPECT_NE(publisher_tree_add(tree, &request, 1, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_OK);
	EXPECT_EQ(result, nullptr);
}

TEST_F(TreeTest, RejectsInvalidPoliciesWithoutPublishing)
{
	write(root / "file", "content");
	publisher_header_recipe recipe{PUBLISHER_HEADER_AUTO, 1, 0};
	publisher_tree_request requests[] = {{"file", &recipe, 0},
		{"file", nullptr, 99}};
	for (const auto &request : requests) {
		publisher_ingestions *result = nullptr;
		EXPECT_EQ(publisher_tree_add(tree, &request, 1, 0, nullptr,
			nullptr, &result, &error), PUBLISHER_INVALID);
		EXPECT_EQ(result, nullptr);
	}
	EXPECT_TRUE(fs::is_empty(repository / "versions"));
}

TEST_F(TreeTest, DeletingMemoizationDoesNotDeleteStoredVersions)
{
	write(root / "file", "content");
	auto *first = add("file");
	fs::remove(root / ".publisher/cache.sqlite3");
	auto *second = add("file");
	ASSERT_NE(first, nullptr);
	ASSERT_NE(second, nullptr);
	EXPECT_STREQ(publisher_ingestions_data(first)[0].version,
		publisher_ingestions_data(second)[0].version);
	EXPECT_EQ(publisher_ingestions_data(second)[0].cached, 0);
	publisher_ingestions_free(&first);
	publisher_ingestions_free(&second);
}

TEST_F(TreeTest, NoCacheBypassesUnreadableMemoizationAndPreservesIt)
{
	write(root / "file", "content");
	fs::path cache = root / ".publisher/cache.sqlite3";
	write(cache, "not a sqlite database");
	const auto original = read(cache);
	auto *result = add("file", 1);
	EXPECT_EQ(read(cache), original);
	publisher_ingestions_free(&result);
	publisher_tree_close(&tree);
	ASSERT_EQ(publisher_tree_open(root.string().c_str(), &tree, &error),
		PUBLISHER_OK) << error.message;
	publisher_tree_request request{"file", nullptr, 0};
	publisher_diagnostic event{};
	auto old = publisher_set_thread_logger({
		[](const publisher_diagnostic *e, void *state) {
			if (!strcmp(e->domain, "sqlite"))
				*(publisher_diagnostic *)state = *e;
		}, &event});
	EXPECT_EQ(publisher_tree_add(tree, &request, 1, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_INTEGRITY);
	publisher_set_thread_logger(old);
	EXPECT_STREQ(event.reason, "invalid_database");
	EXPECT_EQ(event.native_code, SQLITE_NOTADB);
	EXPECT_EQ(read(cache), original);
	EXPECT_EQ(result, nullptr);
	EXPECT_EQ(error.native_code, SQLITE_NOTADB);
	EXPECT_NE(strstr(error.message, "No public versions written"), nullptr);
	EXPECT_EQ(strstr(error.message, "output may remain"), nullptr);
}

TEST_F(TreeTest, MissingMetadataIsRepairedInsteadOfReturningFalseCacheHit)
{
	write(root / "file", "content");
	auto *first = add("file");
	ASSERT_NE(first, nullptr);
	std::string version = publisher_ingestions_data(first)[0].version;
	fs::path descriptor = repository / "versions" / (version + ".json");
	fs::remove(descriptor);
	auto *second = add("file");
	ASSERT_NE(second, nullptr);
	EXPECT_EQ(publisher_ingestions_data(second)[0].cached, 0);
	EXPECT_STREQ(publisher_ingestions_data(second)[0].version,
		version.c_str());
	EXPECT_TRUE(fs::exists(descriptor));
	publisher_ingestions_free(&first);
	publisher_ingestions_free(&second);
}

TEST_F(TreeTest, MissingPayloadIsRepairedButCorruptExistingMetadataFails)
{
	write(root / "file", "content");
	auto *first = add("file");
	ASSERT_NE(first, nullptr);
	std::string version = publisher_ingestions_data(first)[0].version;
	fs::remove_all(repository / "objects");
	auto *second = add("file");
	ASSERT_NE(second, nullptr);
	EXPECT_EQ(publisher_ingestions_data(second)[0].cached, 0);
	EXPECT_FALSE(fs::is_empty(repository / "objects"));
	fs::path descriptor = repository / "versions" / (version + ".json");
	write(descriptor, "{}");
	publisher_tree_request request{"file", nullptr, 0};
	publisher_ingestions *bad = nullptr;
	EXPECT_EQ(publisher_tree_add(tree, &request, 1, 0, nullptr, nullptr,
		&bad, &error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(bad, nullptr);
	publisher_ingestions_free(&first);
	publisher_ingestions_free(&second);
}

static int cancel_save(const publisher_progress *event, void *)
{
	return strcmp(event->phase, "save") != 0;
}

TEST_F(TreeTest, CancellationRollsBackMemoizationAndRetryReusesPublicOutput)
{
	write(root / "first", "first");
	write(root / "second", "second");
	publisher_tree_request requests[] = {{"first", nullptr, 0},
		{"second", nullptr, 0}};
	publisher_ingestions *result = nullptr;
	ASSERT_EQ(publisher_tree_add(tree, requests, 2, 0, cancel_save,
		nullptr, &result, &error), PUBLISHER_CANCELLED);
	EXPECT_EQ(result, nullptr);
	EXPECT_FALSE(fs::is_empty(repository / "versions"));
	EXPECT_NE(strstr(error.message, "Cache rolled back"), nullptr);
	EXPECT_NE(strstr(error.message, "immutable output may remain"),
		nullptr);
	publisher_repository_versions *versions = nullptr;
	ASSERT_EQ(publisher_list_versions(repository.u8string().c_str(),
		&versions, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_repository_versions_count(versions), 2u);
	publisher_repository_versions_free(&versions);
	ASSERT_EQ(publisher_tree_add(tree, requests, 2, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_ingestions_count(result), 2u);
	EXPECT_EQ(publisher_ingestions_data(result)[0].cached, 0);
	EXPECT_EQ(publisher_ingestions_data(result)[1].cached, 0);
	publisher_ingestions_free(&result);
	ASSERT_EQ(publisher_tree_add(tree, requests, 2, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_ingestions_data(result)[0].cached, 1);
	EXPECT_EQ(publisher_ingestions_data(result)[1].cached, 1);
	publisher_ingestions_free(&result);
}

TEST_F(TreeTest, CachedCancellationReportsNoNewPublicVersions)
{
	write(root / "file", "content");
	auto *result = add("file");
	publisher_ingestions_free(&result);
	publisher_tree_request request{"file", nullptr, 0};
	EXPECT_EQ(publisher_tree_add(tree, &request, 1, 0, cancel_save,
		nullptr, &result, &error), PUBLISHER_CANCELLED);
	EXPECT_EQ(result, nullptr);
	EXPECT_NE(strstr(error.message, "Cache rolled back"), nullptr);
	EXPECT_NE(strstr(error.message, "No public versions written"), nullptr);
	EXPECT_EQ(strstr(error.message, "output may remain"), nullptr);
}

TEST_F(TreeTest, CacheDoesNotValidateUnrequestedRows)
{
	write(root / "file", "content");
	auto *first = add("file");
	publisher_ingestions_free(&first);
	sqlite3 *db = nullptr;
	ASSERT_EQ(sqlite3_open((root / ".publisher/cache.sqlite3").string()
		.c_str(), &db), SQLITE_OK);
	ASSERT_EQ(sqlite3_exec(db, "INSERT INTO memo VALUES"
		"('unrelated','bad repository',5,0,0,1,'bad','bad')",
		nullptr, nullptr, nullptr), SQLITE_OK);
	sqlite3_close(db);
	auto *second = add("file");
	ASSERT_NE(second, nullptr);
	EXPECT_EQ(publisher_ingestions_data(second)[0].cached, 1);
	publisher_ingestions_free(&second);
}

TEST_F(TreeTest, SameNameInIndependentTreesRetainsBothVersions)
{
	write(root / "file", "first tree");
	auto *first = add("file");
	fs::path other_root = temporary.path / "other";
	fs::create_directories(other_root);
	write(other_root / "file", "second tree");
	publisher_tree *other = nullptr;
	ASSERT_EQ(publisher_tree_init(other_root.string().c_str(),
		repository.string().c_str(), &other, &error), PUBLISHER_OK)
		<< error.message;
	publisher_tree_request request{"file", nullptr, 0};
	publisher_ingestions *second = nullptr;
	ASSERT_EQ(publisher_tree_add(other, &request, 1, 0, nullptr, nullptr,
		&second, &error), PUBLISHER_OK) << error.message;
	ASSERT_NE(first, nullptr);
	EXPECT_STRNE(publisher_ingestions_data(first)[0].version,
		publisher_ingestions_data(second)[0].version);
	EXPECT_TRUE(fs::exists(repository / "versions" /
		(std::string(publisher_ingestions_data(first)[0].version) +
			".json")));
	publisher_tree_close(&other);
	publisher_ingestions_free(&first);
	publisher_ingestions_free(&second);
}

TEST(TreeSetup, RejectsMissingAndOverlappingRootsWithoutCreatingTreeState)
{
	publisher_test::TemporaryDirectory temporary;
	publisher_error error{};
	publisher_tree *tree = nullptr;
	fs::path root = temporary.path / "assets";
	EXPECT_EQ(publisher_tree_init(root.string().c_str(),
		(temporary.path / "files").string().c_str(), &tree, &error),
		PUBLISHER_NOT_FOUND);
	EXPECT_FALSE(fs::exists(root));
	fs::create_directories(root);
	const fs::path repositories[] = {root, root / "files", temporary.path};
	for (const auto &repository : repositories) {
		EXPECT_EQ(publisher_tree_init(root.string().c_str(),
			repository.string().c_str(), &tree, &error),
			PUBLISHER_INVALID);
		EXPECT_EQ(tree, nullptr);
	}
	EXPECT_FALSE(fs::exists(root / ".publisher"));
}

TEST(TreeSetup, LeavesExistingWorkspaceStateUntouched)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "assets";
	write(root / ".publisher/state.sqlite3", "legacy state");
	publisher_tree *tree = nullptr;
	publisher_error error{};
	EXPECT_EQ(publisher_tree_open(root.string().c_str(), &tree, &error),
		PUBLISHER_UNSUPPORTED);
	EXPECT_EQ(tree, nullptr);
	EXPECT_EQ(publisher_tree_init(root.string().c_str(),
		(temporary.path / "files").string().c_str(), &tree, &error),
		PUBLISHER_UNSUPPORTED);
	EXPECT_EQ(read(root / ".publisher/state.sqlite3"), "legacy state");
}


TEST_F(TreeTest, RejectsMalformedRequestedMemoVersion)
{
	write(root / "file", "content");
	auto *first = add("file");
	publisher_ingestions_free(&first);
	replace_memo_version("not a version");
	publisher_tree_request request{"file", nullptr, 0};
	publisher_ingestions *result = nullptr;
	EXPECT_EQ(publisher_tree_add(tree, &request, 1, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(result, nullptr);
}

TEST_F(TreeTest, StaleVersionOneMemoIsRejectedUntilRebuilt)
{
	write(root / "file", "content");
	auto *first = add("file");
	ASSERT_NE(first, nullptr);
	const std::string original =
		publisher_ingestions_data(first)[0].version;
	publisher_ingestions_free(&first);
	const auto cache = root / ".publisher/cache.sqlite3";
	sqlite3 *db = nullptr;
	ASSERT_EQ(sqlite3_open(cache.string().c_str(), &db), SQLITE_OK);
	ASSERT_EQ(sqlite3_exec(db, "PRAGMA user_version=1", nullptr, nullptr,
		nullptr), SQLITE_OK);
	sqlite3_close(db);
	const auto before = read(cache);
	publisher_tree_request request{"file", nullptr, 0};
	publisher_ingestions *result = nullptr;
	EXPECT_EQ(publisher_tree_add(tree, &request, 1, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_UNSUPPORTED);
	EXPECT_EQ(result, nullptr);
	EXPECT_EQ(read(cache), before);
	ASSERT_TRUE(fs::remove(cache));
	result = add("file");
	ASSERT_NE(result, nullptr);
	EXPECT_EQ(publisher_ingestions_data(result)[0].cached, 0);
	EXPECT_STREQ(publisher_ingestions_data(result)[0].version,
		original.c_str());
	publisher_ingestions_free(&result);
}

TEST_F(TreeTest, DirectAndTreeCaptureSharePlacementIndependentVersions)
{
	write(root / "file", "content");
	auto *first = add("file");
	ASSERT_NE(first, nullptr);
	const std::string expected =
		publisher_ingestions_data(first)[0].version;
	publisher_ingestions_free(&first);
	publisher_version *direct = nullptr;
	ASSERT_EQ(publisher_capture_version(repository.string().c_str(),
		(root / "file").string().c_str(), "file", nullptr,
		PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr, &direct,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_STREQ(publisher_version_info(direct)->version, expected.c_str());
	auto *result = add("file");
	ASSERT_NE(result, nullptr);
	EXPECT_EQ(publisher_ingestions_data(result)[0].cached, 1);
	EXPECT_STREQ(publisher_ingestions_data(result)[0].version,
		expected.c_str());
	publisher_ingestions_free(&result);
	publisher_version_free(&direct);
}

static int remove_second_source(const publisher_progress *event, void *opaque)
{
	if (!strcmp(event->phase, "add") && event->completed == 1)
		fs::remove(*static_cast<fs::path *>(opaque));
	return 1;
}

TEST_F(TreeTest, SecondSourceFailureRollsBackFirstMemoWithoutDeletingOutput)
{
	write(root / "first", "first");
	write(root / "second", "second");
	publisher_tree_request requests[] = {{"first", nullptr, 0},
		{"second", nullptr, 0}};
	publisher_ingestions *result = nullptr;
	fs::path second = root / "second";
	EXPECT_EQ(publisher_tree_add(tree, requests, 2, 0,
		remove_second_source, &second, &result, &error),
		PUBLISHER_NOT_FOUND);
	EXPECT_EQ(result, nullptr);
	EXPECT_FALSE(fs::is_empty(repository / "versions"));
	write(second, "second");
	ASSERT_EQ(publisher_tree_add(tree, requests, 2, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_ingestions_data(result)[0].cached, 0);
	EXPECT_EQ(publisher_ingestions_data(result)[1].cached, 0);
	publisher_ingestions_free(&result);
}

struct LockedMemo {
	publisher_tree *other;
	publisher_status cached = PUBLISHER_OK;
	publisher_status uncached = PUBLISHER_BUSY;
	bool attempted = false;
};

static int attempt_locked_memo(const publisher_progress *event, void *opaque)
{
	auto *attempt = static_cast<LockedMemo *>(opaque);
	if (!strcmp(event->phase, "add") && !attempt->attempted) {
		attempt->attempted = true;
		publisher_tree_request request{"file", nullptr, 0};
		publisher_ingestions *result = nullptr;
		attempt->cached = publisher_tree_add(attempt->other, &request,
			1, 0, nullptr, nullptr, &result, nullptr);
		publisher_ingestions_free(&result);
		attempt->uncached = publisher_tree_add(attempt->other, &request,
			1, 1, nullptr, nullptr, &result, nullptr);
		publisher_ingestions_free(&result);
	}
	return 1;
}

TEST_F(TreeTest, NoCacheWorksWhileMemoizationIsLocked)
{
	write(root / "file", "content");
	publisher_tree *other = nullptr;
	ASSERT_EQ(publisher_tree_open(root.string().c_str(), &other, &error),
		PUBLISHER_OK) << error.message;
	LockedMemo attempt{other};
	publisher_tree_request request{"file", nullptr, 0};
	publisher_ingestions *result = nullptr;
	ASSERT_EQ(publisher_tree_add(tree, &request, 1, 0, attempt_locked_memo,
		&attempt, &result, &error), PUBLISHER_OK) << error.message;
	EXPECT_TRUE(attempt.attempted);
	EXPECT_EQ(attempt.cached, PUBLISHER_BUSY);
	EXPECT_EQ(attempt.uncached, PUBLISHER_OK);
	publisher_ingestions_free(&result);
	publisher_tree_close(&other);
}

struct Reentry {
	publisher_tree *tree;
	publisher_status status = PUBLISHER_OK;
	bool called = false;
};

static int reenter_tree(const publisher_progress *, void *opaque)
{
	auto *attempt = static_cast<Reentry *>(opaque);
	if (!attempt->called) {
		attempt->called = true;
		publisher_tree_request request{"file", nullptr, 0};
		publisher_ingestions *result = nullptr;
		attempt->status = publisher_tree_add(attempt->tree, &request,
			1, 0, nullptr, nullptr, &result, nullptr);
		publisher_ingestions_free(&result);
	}
	return 1;
}

TEST_F(TreeTest, CallbackReentryIsBusyAndOuterIngestionStillSucceeds)
{
	write(root / "file", "content");
	publisher_tree_request request{"file", nullptr, 0};
	publisher_ingestions *result = nullptr;
	Reentry attempt{tree};
	ASSERT_EQ(publisher_tree_add(tree, &request, 1, 0, reenter_tree,
		&attempt, &result, &error), PUBLISHER_OK) << error.message;
	EXPECT_TRUE(attempt.called);
	EXPECT_EQ(attempt.status, PUBLISHER_BUSY);
	publisher_ingestions_free(&result);
}


TEST_F(TreeTest, UnchangedReaddDoesNotRewriteMemoization)
{
	write(root / "file", "content");
	auto *first = add("file");
	publisher_ingestions_free(&first);
	fs::path cache = root / ".publisher/cache.sqlite3";
	const auto bytes = read(cache);
	const auto timestamp = fs::last_write_time(cache);
	auto *second = add("file");
	ASSERT_NE(second, nullptr);
	EXPECT_EQ(publisher_ingestions_data(second)[0].cached, 1);
	EXPECT_EQ(read(cache), bytes);
	EXPECT_EQ(fs::last_write_time(cache), timestamp);
	publisher_ingestions_free(&second);
}


static int close_active_tree(const publisher_progress *, void *opaque)
{
	publisher_tree_close(static_cast<publisher_tree **>(opaque));
	return 1;
}

TEST_F(TreeTest, ClosingFromCallbackDoesNotInvalidateActiveTree)
{
	write(root / "file", "content");
	publisher_tree_request request{"file", nullptr, 0};
	publisher_ingestions *result = nullptr;
	ASSERT_EQ(publisher_tree_add(tree, &request, 1, 0, close_active_tree,
		&tree, &result, &error), PUBLISHER_OK) << error.message;
	EXPECT_NE(tree, nullptr);
	publisher_ingestions_free(&result);
}

static int modify_during_metadata(const publisher_progress *event,
	void *opaque)
{
	if (!strcmp(event->phase, "metadata"))
		write(*static_cast<fs::path *>(opaque),
			"changed after observation");
	return 1;
}

TEST_F(TreeTest, CachedAddRejectsSourceChangedDuringMetadataRead)
{
	write(root / "file", "content");
	auto *first = add("file");
	publisher_ingestions_free(&first);
	publisher_tree_request request{"file", nullptr, 0};
	publisher_ingestions *result = nullptr;
	fs::path path = root / "file";
	EXPECT_EQ(publisher_tree_add(tree, &request, 1, 0,
		modify_during_metadata, &path, &result, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(result, nullptr);
}


#ifndef _WIN32
TEST_F(TreeTest, BackslashPrefixSiblingIsOutsideNativeRoot)
{
	fs::path sibling(root.string() + "\\other");
	write(sibling / "file", "outside tree");
	const auto source = (sibling / "file").string();
	publisher_tree_request request{source.c_str(), nullptr, 0};
	publisher_ingestions *result = nullptr;
	EXPECT_EQ(publisher_tree_add(tree, &request, 1, 0, nullptr, nullptr,
		&result, &error), PUBLISHER_INVALID);
	publisher_ingestions_free(&result);
}

TEST(TreeSetup, BackslashPrefixSiblingRepositoryDoesNotOverlapNativeRoot)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "assets";
	fs::create_directories(root);
	fs::path repository(root.string() + "\\files");
	publisher_tree *tree = nullptr;
	publisher_error error{};
	EXPECT_EQ(publisher_tree_init(root.string().c_str(),
		repository.string().c_str(), &tree, &error), PUBLISHER_OK)
		<< error.message;
	publisher_tree_close(&tree);
}
#endif

}

#ifndef _WIN32
TEST(TreeSetup, TrailingBackslashInNativeRootKeepsStateInsideTree)
{
	publisher_test::TemporaryDirectory temporary;
	auto root = temporary.path / "assets\\";
	auto repository = temporary.path / "store";
	std::filesystem::create_directories(root);
	publisher_test::write(root / "file.bin", "asset bytes");
	publisher_tree *tree = nullptr;
	publisher_error error{};
	ASSERT_EQ(PUBLISHER_OK, publisher_tree_init(root.string().c_str(),
		repository.string().c_str(), &tree, &error)) << error.message;
	EXPECT_TRUE(std::filesystem::exists(root / ".publisher/tree.json"));
	publisher_tree_request request = {"file.bin", nullptr, 0};
	publisher_ingestions *result = nullptr;
	EXPECT_EQ(PUBLISHER_OK, publisher_tree_add(tree, &request, 1, 0,
		nullptr, nullptr, &result, &error)) << error.message;
	publisher_ingestions_free(&result);
	publisher_tree_close(&tree);
}
#endif
#ifdef _WIN32
static std::filesystem::path short_alias(const std::filesystem::path &path)
{
	DWORD capacity = GetShortPathNameW(path.c_str(), nullptr, 0);
	if (!capacity)
		return {};
	std::wstring shortened(capacity, L'\0');
	DWORD length = GetShortPathNameW(path.c_str(), shortened.data(),
		capacity);
	if (!length || length >= capacity)
		return {};
	shortened.resize(length);
	return std::filesystem::path(shortened);
}

TEST(TreeSetup, RejectsMissingChildStoreThroughShortAlias)
{
	publisher_test::TemporaryDirectory temporary;
	auto root = temporary.path / "Long Asset Tree With Short Alias";
	std::filesystem::create_directories(root);
	auto alias = short_alias(root);
	if (alias.empty() || alias == root)
		GTEST_SKIP() << "Filesystem has no short alias";
	auto repository = alias / "New Missing Store" / "Nested Store";
	publisher_tree *tree = nullptr;
	publisher_error error{};
	EXPECT_EQ(publisher_tree_init(root.u8string().c_str(),
		repository.u8string().c_str(), &tree, &error),
		PUBLISHER_INVALID) << error.message;
	EXPECT_EQ(tree, nullptr);
	publisher_tree_close(&tree);
	EXPECT_FALSE(std::filesystem::exists(root / ".publisher"));
	EXPECT_FALSE(std::filesystem::exists(root / "New Missing Store"));
}

TEST(TreeSetup, AcceptsExternalMissingStoreThroughShortAlias)
{
	publisher_test::TemporaryDirectory temporary;
	auto root = temporary.path / "Long Asset Tree With Separate Store";
	auto parent = temporary.path / "Long External Repository Parent";
	std::filesystem::create_directories(root);
	std::filesystem::create_directories(parent);
	auto alias = short_alias(parent);
	if (alias.empty() || alias == parent)
		GTEST_SKIP() << "Filesystem has no short alias";
	auto repository = alias / "New Missing Store" / "Nested Store";
	publisher_tree *tree = nullptr;
	publisher_error error{};
	EXPECT_EQ(publisher_tree_init(root.u8string().c_str(),
		repository.u8string().c_str(), &tree, &error), PUBLISHER_OK)
		<< error.message;
	publisher_tree_close(&tree);
	EXPECT_TRUE(std::filesystem::exists(root / ".publisher/tree.json"));
	EXPECT_TRUE(std::filesystem::is_directory(parent /
		"New Missing Store/Nested Store/objects"));
	EXPECT_TRUE(std::filesystem::is_directory(parent /
		"New Missing Store/Nested Store/versions"));
}
#endif
