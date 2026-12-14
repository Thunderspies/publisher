#include "../support.hpp"
#include "../fingerprint_support.hpp"
#include "../../gui/controller.h"
#include "../../gui/files.h"
#include "../../gui/session.h"
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <vector>

namespace fs = std::filesystem;

namespace {

class GuiControllerTest : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path source = temporary.path / "Game Source";
	fs::path workspace = temporary.path / "Release Workspace";
	fs::path repository = temporary.path / "File Repository";
	gui_controller *controller = nullptr;
	publisher_error error{};
	std::vector<gui_snapshot *> snapshots;

	void SetUp() override
	{
		fs::create_directories(source / "data");
		ASSERT_EQ(gui_controller_create(&controller, &error),
			PUBLISHER_OK) << error.message;
	}

	void TearDown() override
	{
		gui_controller_free(&controller);
		for (auto *snapshot : snapshots)
			gui_snapshot_free(&snapshot);
	}

	gui_snapshot *wait()
	{
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(10);
		gui_snapshot *snapshot = nullptr;
		while (!gui_controller_poll(controller, &snapshot) &&
		       std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(
				std::chrono::milliseconds(1));
		EXPECT_NE(snapshot, nullptr) << "GUI operation timed out";
		if (snapshot)
			snapshots.push_back(snapshot);
		return snapshot;
	}

	gui_snapshot *run(gui_request request)
	{
		EXPECT_EQ(gui_controller_submit(controller, &request, &error),
			PUBLISHER_OK) << error.message;
		return wait();
	}

	gui_snapshot *setup(bool external = true)
	{
		std::string path = source.u8string();
		gui_request request{};
		request.command = GUI_SOURCE;
		request.path = path.c_str();
		gui_snapshot *snapshot = run(request);
		if (!snapshot || snapshot->status != PUBLISHER_OK)
			return snapshot;
		path = workspace.u8string();
		request = {};
		request.command = GUI_CREATE;
		request.path = path.c_str();
		snapshot = run(request);
		if (!snapshot || snapshot->status != PUBLISHER_OK)
			return snapshot;
		fs::path root = external ? repository : workspace / "files";
		fs::create_directories(root / "versions");
		fs::create_directories(root / "objects");
		std::string files = root.u8string();
		request = {};
		request.command = GUI_REPOSITORY_ADD;
		request.name = "default";
		request.path = files.c_str();
		snapshot = run(request);
		if (!snapshot || snapshot->status != PUBLISHER_OK)
			return snapshot;
		request = {};
		request.command = GUI_NEW_DRAFT;
		snapshot = run(request);
		if (!snapshot || snapshot->status != PUBLISHER_OK)
			return snapshot;
		request = {};
		request.command = GUI_OPEN;
		request.path = path.c_str();
		return run(request);
	}

	gui_snapshot *create_empty()
	{
		std::string path = workspace.u8string();
		std::string game = source.u8string();
		gui_request request{};
		request.command = GUI_CREATE;
		request.source = game.c_str();
		request.path = path.c_str();
		return run(request);
	}

	gui_snapshot *add(const std::vector<const char *> &items)
	{
		std::vector<gui_add_request> additions;
		for (const char *source : items)
			additions.push_back({source,
				PUBLISHER_COMPRESSION_AUTO});
		return add_reviewed(additions);
	}

	gui_snapshot *add_reviewed(const std::vector<gui_add_request> &items)
	{
		gui_request request{};
		request.command = GUI_ADD;
		request.additions = items.data();
		request.addition_count = items.size();
		return run(request);
	}

	gui_snapshot *select_game()
	{
		publisher_test::write(source / "Game.exe", "game executable");
		gui_snapshot *snapshot = add({"Game.exe"});
		if (!snapshot || snapshot->status != PUBLISHER_OK)
			return snapshot;
		std::string version = snapshot->captures[0].version;
		gui_request request{};
		request.command = GUI_SELECT;
		request.name = "game.exe";
		request.version = version.c_str();
		request.kind = PUBLISHER_LOOSE;
		return run(request);
	}

	gui_snapshot *review()
	{
		gui_request request{};
		request.command = GUI_REVIEW;
		return run(request);
	}

	gui_snapshot *publish(const char *name, const char *token)
	{
		gui_request request{};
		request.command = GUI_PUBLISH;
		request.name = name;
		request.review_token = token;
		return run(request);
	}

	void sql(const char *query)
	{
		sqlite3 *database = nullptr;
		std::string path =
			(workspace / ".publisher/state.sqlite3").u8string();
		ASSERT_EQ(sqlite3_open(path.c_str(), &database), SQLITE_OK);
		int code = sqlite3_exec(database, query, nullptr, nullptr,
			nullptr);
		std::string diagnostic = sqlite3_errmsg(database);
		sqlite3_close(database);
		ASSERT_EQ(code, SQLITE_OK) << diagnostic;
	}

	std::vector<std::string> archive_names(const gui_snapshot *snapshot)
	{
		std::vector<std::string> result;
		const char *const *items =
			publisher_strings_data(snapshot->archives);
		for (size_t i = 0; i <
			publisher_strings_count(snapshot->archives); ++i)
			result.emplace_back(items[i]);
		std::sort(result.begin(), result.end());
		return result;
	}

	gui_snapshot *add_archive(const char *archive)
	{
		gui_request request{};
		request.command = GUI_ARCHIVE_ADD;
		request.archive = archive;
		return run(request);
	}

	gui_snapshot *destination(publisher_file_kind kind, const char *archive,
		const std::vector<gui_selection_request> &items)
	{
		gui_request request{};
		request.command = GUI_SELECT_DESTINATION;
		request.kind = kind;
		request.archive = archive;
		request.selections = items.data();
		request.selection_count = items.size();
		return run(request);
	}
};

class GuiSessionTest : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path file = temporary.path / "Preferences/gui-session.json";
	std::string workspace = (temporary.path / u8"Draft \u03b1")
		.generic_u8string();
	std::string source = (temporary.path / u8"Game \u03b2")
		.generic_u8string();
	publisher_error error{};
	gui_session loaded{};

	void TearDown() override
	{
		gui_session_clear(&loaded);
	}

	std::string record(const std::string &schema = "1",
		const std::string &saved_source = "")
	{
		return "{\"schema\":" + schema + ",\"workspace\":\"" +
			workspace +
			"\",\"source\":\"" +
			(saved_source.empty() ? source : saved_source) + "\"}";
	}

	publisher_status load()
	{
		return gui_session_load(file.u8string().c_str(), &loaded,
			&error);
	}

	publisher_status save(const char *saved_source = nullptr)
	{
		gui_session session{workspace.data(), saved_source
			? const_cast<char *>(saved_source) : source.data()};
		return gui_session_save(file.u8string().c_str(), &session,
			&error);
	}
};

TEST_F(GuiControllerTest, ReviewedNameAndCaptureAreIndependentOfStorageRoot)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	publisher_test::write(source / "data/first.txt",
		std::string(1024, 'a'));
	const gui_add_request addition = {"data/first.txt",
		PUBLISHER_COMPRESSION_AUTO, GUI_HEADER_NEVER, "mod/first.txt"};
	snapshot = add_reviewed({addition});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 1u);
	EXPECT_STREQ(snapshot->captures[0].name, "mod/first.txt");
	std::string version = snapshot->captures[0].version;

	gui_request request = {};
	request.command = GUI_REPOSITORY_CREATE;
	request.name = "packed";
	request.additions = &addition;
	request.addition_count = 1;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->pending_pack_count, 1u);
	ASSERT_EQ(snapshot->capture_count, 1u);
	EXPECT_STREQ(snapshot->captures[0].version, version.c_str());
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
}

TEST_F(GuiControllerTest, NewWorkspaceHasNoRepositoriesOrDraft)
{
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->repository, nullptr);
	EXPECT_EQ(publisher_repository_connections_count(
		snapshot->repositories), 0u);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_EQ(publisher_strings_count(snapshot->releases), 0u);
	EXPECT_EQ(snapshot->capture_count, 0u);
	EXPECT_EQ(snapshot->has_draft, 0);
	EXPECT_FALSE(fs::exists(workspace / "files"));
	EXPECT_FALSE(fs::exists(source / ".publisher"));
}

TEST_F(GuiControllerTest, WorkspaceCreationRejectsImplicitRepository)
{
	std::string path = workspace.u8string();
	std::string game = source.u8string();
	std::string files = repository.u8string();
	gui_request request{};
	request.command = GUI_CREATE;
	request.source = game.c_str();
	request.path = path.c_str();
	request.repository = files.c_str();
	gui_snapshot *snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_FALSE(fs::exists(workspace));
	EXPECT_FALSE(fs::exists(repository));
}

TEST_F(GuiControllerTest, WorkspaceCreationRejectsImplicitBaseImport)
{
	std::string path = workspace.u8string();
	std::string game = source.u8string();
	std::string base = (temporary.path / "base.json").u8string();
	gui_request request{};
	request.command = GUI_CREATE;
	request.source = game.c_str();
	request.path = path.c_str();
	request.base_file = base.c_str();
	gui_snapshot *snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_FALSE(fs::exists(workspace));
}

TEST_F(GuiControllerTest, ManagedRepositoryCreatesWithoutAnImplicitDraft)
{
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_request request{};
	request.command = GUI_REPOSITORY_CREATE;
	request.name = "private";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->repository_created, 1);
	EXPECT_EQ(snapshot->has_draft, 0);
	EXPECT_EQ(fs::u8path(snapshot->repository),
		workspace / "files/private");
	EXPECT_TRUE(fs::is_directory(workspace / "files/private"));
	EXPECT_EQ(publisher_repository_connections_count(
		snapshot->repositories), 1u);
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 0u);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	publisher_test::write(source / "Game.exe", "game");
	publisher_test::write(source / "data/public.bin", "public asset");
	gui_add_request files[] = {
		{"Game.exe", PUBLISHER_COMPRESSION_AUTO},
		{"data/public.bin",
		 PUBLISHER_COMPRESSION_NEVER}
	};
	request.name = "public";
	request.additions = files;
	request.addition_count = 2;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->repository_created, 1);
	EXPECT_EQ(snapshot->has_draft, 0);
	EXPECT_EQ(fs::u8path(snapshot->repository), workspace / "files/public");
	EXPECT_EQ(snapshot->added_count, 2u);
	EXPECT_EQ(snapshot->capture_count, 2u);
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 2u);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_EQ(publisher_strings_count(snapshot->releases), 0u);
	EXPECT_FALSE(fs::exists(source / ".publisher"));
}

TEST_F(GuiControllerTest, InvalidManagedNamesCreateNoRepositoryState)
{
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	for (const char *name : {"", "../escape", "two words", "Public",
	     "con"}) {
		gui_request request{};
		request.command = GUI_REPOSITORY_CREATE;
		request.name = name;
		snapshot = run(request);
		ASSERT_NE(snapshot, nullptr);
		EXPECT_EQ(snapshot->status, PUBLISHER_INVALID) << name;
		EXPECT_EQ(snapshot->repository_created, 0);
		EXPECT_EQ(snapshot->repository, nullptr);
		EXPECT_EQ(snapshot->has_draft, 0);
		EXPECT_EQ(publisher_repository_connections_count(
			snapshot->repositories), 0u);
		EXPECT_FALSE(fs::exists(workspace / "files"));
	}
}

TEST_F(GuiControllerTest, InvalidInitialCapturePreflightCreatesNoRepository)
{
	publisher_test::write(source / "data/valid.bin", "valid source");
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_add_request file = {"data/valid.bin",
		PUBLISHER_COMPRESSION_AUTO, 99};
	gui_request request{};
	request.command = GUI_REPOSITORY_CREATE;
	request.name = "private";
	request.additions = &file;
	request.addition_count = 1;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_EQ(snapshot->repository_created, 0);
	EXPECT_EQ(snapshot->repository, nullptr);
	EXPECT_EQ(snapshot->has_draft, 0);
	EXPECT_EQ(snapshot->added_count, 0u);
	EXPECT_EQ(publisher_repository_connections_count(
		snapshot->repositories), 0u);
	EXPECT_FALSE(fs::exists(workspace / "files"));
	EXPECT_EQ(publisher_test::read(source / "data/valid.bin"),
		"valid source");
}

TEST_F(GuiControllerTest, AddWithoutAnActiveRepositoryCreatesNoOutput)
{
	publisher_test::write(source / "Game.exe", "game executable");
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_EQ(snapshot->repository, nullptr);
	EXPECT_EQ(snapshot->has_draft, 0);
	EXPECT_EQ(snapshot->added_count, 0u);
	EXPECT_FALSE(fs::exists(workspace / "files"));
	EXPECT_FALSE(fs::exists(repository));
}

TEST_F(GuiControllerTest, FailedDraftLoadingKeepsPresenceUnknown)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->has_draft, 1);
	sqlite3 *database = nullptr;
	std::string path = (workspace / ".publisher/state.sqlite3").u8string();
	ASSERT_EQ(sqlite3_open(path.c_str(), &database), SQLITE_OK);
	int code = sqlite3_exec(database,
		"INSERT INTO working VALUES('external.bin','broken',1,"
		"'piggs/assets.hogg')", nullptr, nullptr, nullptr);
	sqlite3_close(database);
	ASSERT_EQ(code, SQLITE_OK);
	gui_request request{};
	request.command = GUI_REFRESH;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(snapshot->refresh_error.status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(snapshot->has_draft, -1);
}

TEST_F(GuiControllerTest, FailedFallbackLoadingPreservesTaskErrorAndContext)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	sqlite3 *database = nullptr;
	std::string path = (workspace / ".publisher/state.sqlite3").u8string();
	ASSERT_EQ(sqlite3_open(path.c_str(), &database), SQLITE_OK);
	int code = sqlite3_exec(database,
		"UPDATE settings SET value='{}' WHERE key='baseline_archives'",
		nullptr, nullptr, nullptr);
	sqlite3_close(database);
	ASSERT_EQ(code, SQLITE_OK);
	std::string missing = (temporary.path / "Missing Workspace").u8string();
	gui_request request{};
	request.command = GUI_OPEN;
	request.path = missing.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_NOT_FOUND);
	EXPECT_EQ(snapshot->error.status, PUBLISHER_NOT_FOUND);
	EXPECT_EQ(snapshot->refresh_error.status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(snapshot->has_draft, -1);
	EXPECT_EQ(fs::u8path(snapshot->source), source);
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
	EXPECT_EQ(fs::u8path(snapshot->repository), repository);
}

TEST_F(GuiControllerTest, DisconnectedReviewedTargetRejectsAddBeforeWrites)
{
	publisher_test::write(source / "Game.exe", "game executable");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string expected = snapshot->repository;
	gui_request request{};
	request.command = GUI_REPOSITORY_REMOVE;
	request.name = "default";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->repository, nullptr);
	gui_add_request file = {"Game.exe",
		PUBLISHER_COMPRESSION_AUTO};
	request = {};
	request.command = GUI_ADD;
	request.repository = expected.c_str();
	request.additions = &file;
	request.addition_count = 1;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CONFLICT);
	EXPECT_EQ(snapshot->repository, nullptr);
	EXPECT_EQ(snapshot->has_draft, 1);
	EXPECT_EQ(snapshot->added_count, 0u);
	EXPECT_TRUE(fs::is_empty(repository / "versions"));
	EXPECT_TRUE(fs::is_empty(repository / "objects"));
}

TEST_F(GuiControllerTest, PartialInitialCaptureKeepsTheCreatedRepository)
{
	publisher_test::write(source / "data/first.bin", "first");
	publisher_test::write(source / "data/bad.texture",
		std::string(4, '\xff'));
	publisher_test::write(source / "data/last.bin", "last");
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_add_request files[] = {
		{"data/first.bin", PUBLISHER_COMPRESSION_AUTO},
		{"data/bad.texture",
		 PUBLISHER_COMPRESSION_AUTO},
		{"data/last.bin", PUBLISHER_COMPRESSION_AUTO}
	};
	gui_request request{};
	request.command = GUI_REPOSITORY_CREATE;
	request.name = "private";
	request.additions = files;
	request.addition_count = 3;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(snapshot->repository_created, 1);
	EXPECT_EQ(snapshot->has_draft, 0);
	ASSERT_NE(snapshot->repository, nullptr);
	EXPECT_EQ(fs::u8path(snapshot->repository),
		workspace / "files/private");
	EXPECT_EQ(publisher_repository_connections_count(
		snapshot->repositories), 1u);
	EXPECT_EQ(snapshot->added_count, 1u);
	ASSERT_EQ(snapshot->add_result_count, 3u);
	EXPECT_EQ(snapshot->add_results[0].state, GUI_ADD_SUCCEEDED);
	EXPECT_EQ(snapshot->add_results[1].state, GUI_ADD_FAILED);
	EXPECT_EQ(snapshot->add_results[2].state, GUI_ADD_UNATTEMPTED);
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 1u);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	request = {};
	request.command = GUI_REFRESH;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->repository_created, 0);
	EXPECT_EQ(snapshot->has_draft, 0);
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 1u);
}

TEST_F(GuiControllerTest, FirstConnectionActivatesAndLastCanDisconnect)
{
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string files = repository.generic_u8string();
	gui_request request{};
	request.command = GUI_REPOSITORY_ADD;
	request.name = "private";
	request.path = files.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->has_draft, 0);
	EXPECT_STREQ(snapshot->repository, files.c_str());
	EXPECT_FALSE(fs::exists(repository));
	std::string other = (temporary.path / "Other Repository").u8string();
	request.name = "public";
	request.path = other.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->repository, files.c_str());
	request = {};
	request.command = GUI_REPOSITORY_REMOVE;
	request.name = "private";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CONFLICT);
	request.name = "public";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	request.name = "private";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->repository, nullptr);
	EXPECT_EQ(snapshot->has_draft, 0);
	EXPECT_EQ(publisher_repository_connections_count(
		snapshot->repositories), 0u);
}

TEST_F(GuiControllerTest, EmptyDraftPresenceSurvivesReopenAndPublication)
{
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_request request{};
	request.command = GUI_NEW_DRAFT;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->has_draft, 1);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	gui_controller_free(&controller);
	ASSERT_EQ(gui_controller_create(&controller, &error), PUBLISHER_OK);
	std::string path = workspace.u8string();
	std::string game = source.u8string();
	request = {};
	request.command = GUI_OPEN;
	request.source = game.c_str();
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->has_draft, 1);
	request = {};
	request.command = GUI_COMMIT;
	request.name = "empty";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->has_draft, 1);
	ASSERT_NE(snapshot->inspected, nullptr);
	EXPECT_EQ(publisher_release_info_get(snapshot->inspected)->entry_count,
		0u);
}

TEST_F(GuiControllerTest, ReviewIsUnnamedCoherentAndReadOnly)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = select_game();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = publisher_selections_data(
		snapshot->selections)[0].version;
	const char *arguments[] = {"--literal", ""};
	gui_request request{};
	request.command = GUI_LAUNCH;
	request.name = "game.exe";
	request.items = arguments;
	request.count = 2;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string state = publisher_test::read(workspace /
		".publisher/state.sqlite3");
	uint64_t revision = snapshot->draft_revision;
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_NE(snapshot->reviewed, nullptr);
	const auto *info = publisher_release_info_get(snapshot->reviewed);
	EXPECT_STREQ(info->name, "draft");
	ASSERT_EQ(info->entry_count, 1u);
	EXPECT_EQ(version.substr(0, 64), info->entries[0].name);
	EXPECT_STREQ(info->entries[0].version, version.c_str());
	EXPECT_STREQ(info->entrypoint, "game.exe");
	ASSERT_EQ(info->run_argument_count, 2u);
	EXPECT_STREQ(info->run_arguments[0], "--literal");
	EXPECT_STREQ(info->run_arguments[1], "");
	EXPECT_EQ(publisher_changes_count(snapshot->review_changes), 3u);
	ASSERT_EQ(strlen(snapshot->review_token), 64u);
	for (const char *at = snapshot->review_token; *at; ++at)
		EXPECT_TRUE((*at >= '0' && *at <= '9') ||
			(*at >= 'a' && *at <= 'f'));
	EXPECT_EQ(snapshot->publication_completed, 0);
	EXPECT_EQ(snapshot->draft_revision, revision);
	EXPECT_EQ(publisher_test::read(workspace /
		".publisher/state.sqlite3"), state);
	EXPECT_EQ(publisher_strings_count(snapshot->releases), 0u);
	EXPECT_FALSE(fs::exists(workspace / "releases/snapshots/draft.json"));
}

TEST_F(GuiControllerTest, PublishVerifiesAndCommitsWithoutCallerPreview)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = select_game();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string token = snapshot->review_token;
	snapshot = publish("verified", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->publication_completed, 1);
	ASSERT_NE(snapshot->inspected, nullptr);
	EXPECT_STREQ(publisher_release_info_get(snapshot->inspected)->name,
		"verified");
	EXPECT_EQ(snapshot->verified_local_count, 1u);
	EXPECT_EQ(snapshot->verified_external_count, 0u);
	EXPECT_EQ(publisher_changes_count(snapshot->changes), 0u);
	EXPECT_EQ(publisher_strings_count(snapshot->releases), 1u);
	EXPECT_EQ(publisher_channels_count(snapshot->channels), 0u);
	EXPECT_EQ(snapshot->has_draft, 1);
}

TEST_F(GuiControllerTest, PublishReportsExternalReferencesWithNoRepositories)
{
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_request request{};
	request.command = GUI_NEW_DRAFT;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = publisher_test::empty_fingerprint("external.bin");
	request = {};
	request.command = GUI_SELECT;
	request.name = "external.bin";
	request.version = version.c_str();
	request.kind = PUBLISHER_ASSET;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string token = snapshot->review_token;
	snapshot = publish("offline", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->publication_completed, 1);
	EXPECT_EQ(snapshot->verified_local_count, 0u);
	EXPECT_EQ(snapshot->verified_external_count, 1u);
	EXPECT_EQ(snapshot->repository, nullptr);
	ASSERT_NE(snapshot->inspected, nullptr);
	EXPECT_STREQ(publisher_release_info_get(snapshot->inspected)
		->entries[0].version, version.c_str());
}

TEST_F(GuiControllerTest, CorruptPublishCanRepairAndRetryTheSameName)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = select_game();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = publisher_selections_data(
		snapshot->selections)[0].version;
	std::string root = repository.u8string();
	const char *roots[] = {root.c_str()};
	publisher_version *stored = nullptr;
	ASSERT_EQ(publisher_read_version(roots, 1, "game.exe", version.c_str(),
		nullptr, nullptr, &stored, &error), PUBLISHER_OK);
	fs::path object = repository / "objects" /
		publisher_version_info(stored)->sha256;
	publisher_version_free(&stored);
	publisher_test::write(object, "corrupt payload");
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string token = snapshot->review_token;
	snapshot = publish("repaired", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(snapshot->publication_completed, 0);
	EXPECT_FALSE(fs::exists(workspace /
		"releases/snapshots/repaired.json"));
	EXPECT_GT(publisher_changes_count(snapshot->changes), 0u);
	publisher_test::write(object,
		publisher_test::read(source / "Game.exe"));
	snapshot = publish("repaired", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->publication_completed, 1);
	EXPECT_EQ(snapshot->verified_local_count, 1u);
	EXPECT_TRUE(fs::is_regular_file(workspace /
		"releases/snapshots/repaired.json"));
}

TEST_F(GuiControllerTest, ChangedDraftRejectsPublishUntilTheReviewIsRefreshed)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = select_game();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_snapshot *reviewed = review();
	ASSERT_NE(reviewed, nullptr);
	ASSERT_EQ(reviewed->status, PUBLISHER_OK) << reviewed->error.message;
	std::string token = reviewed->review_token;
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_open(workspace.u8string().c_str(),
		&other, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_remove(other, "game.exe", &error),
		PUBLISHER_OK) << error.message;
	publisher_workspace_close(&other);
	snapshot = publish("current", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CONFLICT);
	EXPECT_EQ(snapshot->publication_completed, 0);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_FALSE(fs::exists(workspace /
		"releases/snapshots/current.json"));
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STRNE(snapshot->review_token, token.c_str());
	EXPECT_EQ(publisher_release_info_get(snapshot->reviewed)->entry_count,
		0u);
	EXPECT_EQ(publisher_release_info_get(reviewed->reviewed)->entry_count,
		1u);
	token = snapshot->review_token;
	snapshot = publish("current", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->publication_completed, 1);
}

TEST_F(GuiControllerTest, InvalidAndReusedPublishNamesStopBeforeVerification)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = select_game();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string token = snapshot->review_token;
	snapshot = publish("existing", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	fs::path release = workspace / "releases/snapshots/existing.json";
	std::string bytes = publisher_test::read(release);
	std::string version = publisher_selections_data(
		snapshot->selections)[0].version;
	std::string root = repository.u8string();
	const char *roots[] = {root.c_str()};
	publisher_version *stored = nullptr;
	ASSERT_EQ(publisher_read_version(roots, 1, "game.exe", version.c_str(),
		nullptr, nullptr, &stored, &error), PUBLISHER_OK);
	publisher_test::write(repository / "objects" /
		publisher_version_info(stored)->sha256, "corrupt payload");
	publisher_version_free(&stored);
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	token = snapshot->review_token;
	snapshot = publish("Invalid", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_EQ(snapshot->verified_local_count, 0u);
	EXPECT_EQ(snapshot->verified_external_count, 0u);
	EXPECT_EQ(snapshot->publication_completed, 0);
	snapshot = publish("existing", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CONFLICT);
	EXPECT_EQ(snapshot->verified_local_count, 0u);
	EXPECT_EQ(snapshot->verified_external_count, 0u);
	EXPECT_EQ(snapshot->publication_completed, 0);
	EXPECT_EQ(publisher_test::read(release), bytes);
}

TEST_F(GuiControllerTest, SubmittedPublishOwnsItsReviewToken)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = select_game();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_snapshot *reviewed = review();
	ASSERT_NE(reviewed, nullptr);
	ASSERT_EQ(reviewed->status, PUBLISHER_OK) << reviewed->error.message;
	char token[65];
	memcpy(token, reviewed->review_token, sizeof(token));
	gui_request request{};
	request.command = GUI_PUBLISH;
	request.name = "owned";
	request.review_token = token;
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	memset(token, 'g', 64);
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->publication_completed, 1);
	EXPECT_EQ(publisher_release_info_get(reviewed->reviewed)->entry_count,
		1u);
}

TEST_F(GuiControllerTest, MalformedReviewTokensNeverPublish)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string uppercase(64, 'A'), nonhex(64, 'g'), overlong(65, 'a');
	const char *tokens[] = {nullptr, "", "short", uppercase.c_str(),
		nonhex.c_str(), overlong.c_str()};
	for (const char *token : tokens) {
		gui_request request{};
		request.command = GUI_PUBLISH;
		request.name = "invalid-token";
		request.review_token = token;
		publisher_status status = gui_controller_submit(controller,
			&request, &error);
		if (status == PUBLISHER_OK) {
			snapshot = wait();
			ASSERT_NE(snapshot, nullptr);
			EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
			EXPECT_EQ(snapshot->publication_completed, 0);
			EXPECT_EQ(snapshot->verified_local_count, 0u);
			EXPECT_EQ(snapshot->verified_external_count, 0u);
		} else {
			EXPECT_EQ(status, PUBLISHER_INVALID) << error.message;
		}
		EXPECT_FALSE(fs::exists(workspace /
			"releases/snapshots/invalid-token.json"));
	}
}

TEST_F(GuiControllerTest, LatePublishFailureReportsVisiblePublication)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = select_game();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string token = snapshot->review_token;
	ASSERT_NO_FATAL_FAILURE(sql("CREATE TRIGGER reject_publish_baseline "
		"BEFORE INSERT ON baseline BEGIN SELECT RAISE(ABORT,"
		"'test baseline failure'); END"));
	snapshot = publish("visible", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(snapshot->publication_completed, 1);
	EXPECT_TRUE(fs::is_regular_file(workspace /
		"releases/snapshots/visible.json"));
	EXPECT_GT(publisher_changes_count(snapshot->changes), 0u);
}

TEST_F(GuiControllerTest, EmptyPublishRetainsDraftAndExistingChannelTargets)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string token = snapshot->review_token;
	snapshot = publish("previous", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_request request{};
	request.command = GUI_CHANNEL_SET;
	request.name = "live";
	request.release = "previous";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	token = snapshot->review_token;
	snapshot = publish("empty", token.c_str());
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->publication_completed, 1);
	EXPECT_EQ(snapshot->has_draft, 1);
	ASSERT_NE(snapshot->inspected, nullptr);
	EXPECT_EQ(publisher_release_info_get(snapshot->inspected)->entry_count,
		0u);
	EXPECT_EQ(snapshot->verified_local_count, 0u);
	EXPECT_EQ(snapshot->verified_external_count, 0u);
	ASSERT_EQ(publisher_channels_count(snapshot->channels), 1u);
	EXPECT_STREQ(publisher_channels_data(snapshot->channels)[0].release,
		"previous");
}

TEST_F(GuiControllerTest, ChannelDisplayAuthoringKeepsReleaseAssignment)
{
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const uint64_t revision = snapshot->draft_revision;
	const auto releases = workspace / "releases";
	const auto channel = releases / "channels/live.json";
	publisher_release_info release{};
	release.name = "first";
	ASSERT_EQ(publisher_write_release(releases.u8string().c_str(),
		&release, nullptr, nullptr, &error), PUBLISHER_OK)
		<< error.message;
	publisher_channel_display display{};
	display.name.text = "Live channel";
	display.description.url = "https://example.invalid/description.txt";
	display.description.refresh_seconds = 120;
	display.description.has_refresh_seconds = 1;
	display.icon.url = "https://example.invalid/icon.png";
	gui_request request{};
	request.command = GUI_CHANNEL_DISPLAY;
	request.name = "live";
	request.release = "first";
	request.channel_display = &display;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const auto created = publisher_test::read(channel);
	EXPECT_NE(created.find("\"name\":\"Live channel\""), std::string::npos);
	EXPECT_NE(created.find("\"refresh_seconds\":120"), std::string::npos);
	EXPECT_NE(created.find("https://example.invalid/icon.png"),
		std::string::npos);
	EXPECT_EQ(snapshot->draft_revision, revision);

	request.release = nullptr;
	display.name.text = "Renamed presentation";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(publisher_channels_count(snapshot->channels), 1u);
	EXPECT_STREQ(publisher_channels_data(snapshot->channels)[0].release,
		"first");
	EXPECT_NE(publisher_test::read(channel).find("Renamed presentation"),
		std::string::npos);
	EXPECT_EQ(snapshot->draft_revision, revision);

	request.channel_display = nullptr;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(publisher_test::read(channel),
		"{\"release\":\"first\",\"schema\":\"publisher.channel/1\"}\n");
	EXPECT_EQ(snapshot->draft_revision, revision);
}

TEST_F(GuiControllerTest, NewDraftSeedsAnEmptyDefaultHoggAndRetainsIt)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(archive_names(snapshot),
		std::vector<std::string>{"piggs/assets.hogg"});
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_EQ(publisher_changes_count(snapshot->changes), 1u);
	gui_request request{};
	std::string path = workspace.u8string();
	request.command = GUI_OPEN;
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(archive_names(snapshot),
		std::vector<std::string>{"piggs/assets.hogg"});
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const auto *info = publisher_release_info_get(snapshot->reviewed);
	ASSERT_NE(info, nullptr);
	ASSERT_EQ(info->archive_count, 1u);
	EXPECT_STREQ(info->archives[0], "piggs/assets.hogg");
	EXPECT_EQ(info->entry_count, 0u);
}

TEST_F(GuiControllerTest, AddHoggPreservesAnExplicitEmptyGroup)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add_archive("piggs/custom.hogg");
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(archive_names(snapshot), (std::vector<std::string>{
		"piggs/assets.hogg", "piggs/custom.hogg"}));
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const auto *info = publisher_release_info_get(snapshot->reviewed);
	ASSERT_NE(info, nullptr);
	EXPECT_EQ(info->entry_count, 0u);
	EXPECT_EQ(info->archive_count, 2u);
}

TEST_F(GuiControllerTest, DestinationSelectionMovesUniqueNamesAcrossHoggs)
{
	publisher_test::write(source / "data/one.bin", "one");
	publisher_test::write(source / "data/two.bin", "two");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/one.bin", "data/two.bin"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string one = snapshot->captures[0].version;
	std::string two = snapshot->captures[1].version;
	snapshot = add_archive("piggs/custom.hogg");
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = destination(PUBLISHER_ASSET, "piggs/assets.hogg", {
		{"one.bin", one.c_str(), PUBLISHER_ASSET, nullptr}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = destination(PUBLISHER_ASSET, "piggs/custom.hogg", {
		{"two.bin", two.c_str(), PUBLISHER_ASSET, nullptr}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = destination(PUBLISHER_ASSET, "piggs/custom.hogg", {
		{"one.bin", one.c_str(), PUBLISHER_ASSET,
		 "piggs/assets.hogg"}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 2u);
	const auto *items = publisher_selections_data(snapshot->selections);
	EXPECT_STREQ(items[0].name, "one.bin");
	EXPECT_STREQ(items[0].version, one.c_str());
	EXPECT_STREQ(items[1].name, "two.bin");
	EXPECT_STREQ(items[1].version, two.c_str());
	for (size_t i = 0; i < 2; ++i)
		EXPECT_STREQ(items[i].archive, "piggs/custom.hogg");
	EXPECT_EQ(archive_names(snapshot), (std::vector<std::string>{
		"piggs/assets.hogg", "piggs/custom.hogg"}));
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 2u);
}

TEST_F(GuiControllerTest, DestinationBatchRollsBackRuntimeAndTargetFailures)
{
	publisher_test::write(source / "data/one.bin", "one");
	publisher_test::write(source / "Game.exe", "game");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/one.bin", "Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string asset = snapshot->captures[0].version;
	std::string game = snapshot->captures[1].version;
	snapshot = destination(PUBLISHER_ASSET, "piggs/missing.hogg", {
		{"one.bin", asset.c_str(), PUBLISHER_ASSET, nullptr}});
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	auto descriptor = repository / "versions" / (game + ".json");
	auto original = publisher_test::read(descriptor);
	publisher_test::write(descriptor, "corrupt stored descriptor");
	snapshot = destination(PUBLISHER_ASSET, "piggs/assets.hogg", {
		{"one.bin", asset.c_str(), PUBLISHER_ASSET, nullptr},
		{"game.exe", game.c_str(), PUBLISHER_LOOSE, nullptr}});
	publisher_test::write(descriptor, original);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_EQ(archive_names(snapshot),
		std::vector<std::string>{"piggs/assets.hogg"});
	snapshot = destination(PUBLISHER_LOOSE, "piggs/assets.hogg", {
		{"game.exe", game.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	snapshot = destination(PUBLISHER_LOOSE, nullptr, {
		{"game.exe", game.c_str(), PUBLISHER_LOOSE, nullptr}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 1u);
	EXPECT_EQ(publisher_selections_data(snapshot->selections)[0].archive,
		nullptr);
}

TEST_F(GuiControllerTest, AssetReplacementClearsLooseLaunchSettings)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = select_game();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const char *arguments[] = {"--launch", ""};
	gui_request request{};
	request.command = GUI_LAUNCH;
	request.name = "game.exe";
	request.items = arguments;
	request.count = 2;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add_reviewed({{"Game.exe",
		PUBLISHER_COMPRESSION_AUTO}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 1u);
	std::string asset = snapshot->captures[0].version;
	snapshot = destination(PUBLISHER_ASSET, "piggs/assets.hogg", {
		{"game.exe", asset.c_str(), PUBLISHER_ASSET, nullptr}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 1u);
	const auto *item = publisher_selections_data(snapshot->selections);
	EXPECT_EQ(item->kind, PUBLISHER_ASSET);
	EXPECT_STREQ(item->version, asset.c_str());
	EXPECT_STREQ(item->archive, "piggs/assets.hogg");
	const auto *launch = publisher_launch_settings_info(snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_EQ(launch->entrypoint, nullptr);
	EXPECT_EQ(launch->run_argument_count, 0u);
}

TEST_F(GuiControllerTest, RemoveHoggRequiresItsConfirmedExactMembers)
{
	publisher_test::write(source / "data/one.bin", "one");
	publisher_test::write(source / "data/two.bin", "two");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/one.bin", "data/two.bin"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string one = snapshot->captures[0].version;
	std::string two = snapshot->captures[1].version;
	snapshot = destination(PUBLISHER_ASSET, "piggs/assets.hogg", {
		{"one.bin", one.c_str(), PUBLISHER_ASSET, nullptr},
		{"two.bin", two.c_str(), PUBLISHER_ASSET, nullptr}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_selection_request members[] = {
		{"one.bin", one.c_str(), PUBLISHER_ASSET, "piggs/assets.hogg"},
		{"two.bin", two.c_str(), PUBLISHER_ASSET, "piggs/assets.hogg"}
	};
	gui_request request{};
	request.command = GUI_ARCHIVE_REMOVE;
	request.archive = "piggs/assets.hogg";
	request.selections = members;
	request.selection_count = 1;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 2u);
	std::string stale = publisher_test::empty_fingerprint("two.bin");
	members[1].version = stale.c_str();
	request.selection_count = 2;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 2u);
	members[1].version = two.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_EQ(publisher_strings_count(snapshot->archives), 0u);
	EXPECT_TRUE(fs::is_regular_file(repository / "versions" /
		(one + ".json")));
	EXPECT_TRUE(fs::is_regular_file(repository / "versions" /
		(two + ".json")));
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 2u);
}

TEST_F(GuiControllerTest, RemovingEmptyDefaultDoesNotRegrowItOnReopen)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_request request{};
	request.command = GUI_ARCHIVE_REMOVE;
	request.archive = "piggs/assets.hogg";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(publisher_strings_count(snapshot->archives), 0u);
	EXPECT_EQ(snapshot->has_draft, 1);
	std::string path = workspace.u8string();
	request = {};
	request.command = GUI_OPEN;
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(publisher_strings_count(snapshot->archives), 0u);
	snapshot = review();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(publisher_release_info_get(snapshot->reviewed)->archive_count,
		0u);
}

TEST_F(GuiControllerTest, WorkspaceMetadataScopeFindsAnInactiveRepository)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = select_game();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = publisher_selections_data(
		snapshot->selections)[0].version;
	std::string other =
		(temporary.path / "Public Repository").generic_u8string();
	gui_request request{};
	request.command = GUI_REPOSITORY_ADD;
	request.name = "public";
	request.path = other.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	request.command = GUI_REPOSITORY_USE;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	uint64_t revision = snapshot->draft_revision;
	request = {};
	request.command = GUI_VERSION;
	request.name = "game.exe";
	request.version = version.c_str();
	request.version_scope = GUI_VERSION_ACTIVE;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_NOT_FOUND);
	EXPECT_EQ(snapshot->version_scope, GUI_VERSION_ACTIVE);
	request.version_scope = GUI_VERSION_WORKSPACE;
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	request.version_scope = GUI_VERSION_ACTIVE;
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->version_scope, GUI_VERSION_WORKSPACE);
	ASSERT_NE(snapshot->inspected_version, nullptr);
	const auto *info = publisher_version_info(snapshot->inspected_version);
	EXPECT_STREQ(info->version, version.c_str());
	EXPECT_STREQ(snapshot->repository, other.c_str());
	EXPECT_EQ(snapshot->draft_revision, revision);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 1u);
	request.version_scope = GUI_VERSION_WORKSPACE;
	request.kind = PUBLISHER_ASSET;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->version_scope, GUI_VERSION_WORKSPACE);
	ASSERT_NE(snapshot->inspected_version, nullptr);
	info = publisher_version_info(snapshot->inspected_version);
	EXPECT_STREQ(info->version, version.c_str());
	std::string missing = publisher_test::empty_fingerprint("game.exe");
	request.version_scope = GUI_VERSION_WORKSPACE;
	request.version = missing.c_str();
	request.kind = PUBLISHER_AUTO;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_NOT_FOUND);
	EXPECT_EQ(snapshot->version_scope, GUI_VERSION_WORKSPACE);
	EXPECT_EQ(snapshot->inspected_version, nullptr);
	EXPECT_STREQ(snapshot->inspected_version_id, missing.c_str());
}

TEST_F(GuiControllerTest, WorkspaceMetadataWithNoRepositoriesIsAbsent)
{
	gui_snapshot *snapshot = create_empty();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = publisher_test::empty_fingerprint("external.bin");
	gui_request request{};
	request.command = GUI_VERSION;
	request.name = "external.bin";
	request.version = version.c_str();
	request.version_scope = GUI_VERSION_WORKSPACE;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_NOT_FOUND);
	EXPECT_EQ(snapshot->version_scope, GUI_VERSION_WORKSPACE);
	EXPECT_EQ(snapshot->repository, nullptr);
	EXPECT_EQ(snapshot->inspected_version, nullptr);
	EXPECT_EQ(snapshot->has_draft, 0);
}

TEST_F(GuiSessionTest, UnicodeRoundTripDoesNotCreateSourceOrWorkspace)
{
	ASSERT_EQ(save(), PUBLISHER_OK) << error.message;
	ASSERT_EQ(load(), PUBLISHER_OK) << error.message;
	EXPECT_STREQ(loaded.workspace, workspace.c_str());
	EXPECT_STREQ(loaded.source, source.c_str());
	EXPECT_FALSE(fs::exists(fs::u8path(workspace)));
	EXPECT_FALSE(fs::exists(fs::u8path(source)));
	EXPECT_TRUE(fs::is_regular_file(file));
	gui_session_clear(&loaded);
	EXPECT_EQ(loaded.workspace, nullptr);
	EXPECT_EQ(loaded.source, nullptr);
	gui_session_clear(&loaded);
}

TEST_F(GuiSessionTest, MissingAndCorruptRecordsClearLoadedValues)
{
	EXPECT_EQ(load(), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(loaded.workspace, nullptr);
	EXPECT_EQ(loaded.source, nullptr);
	for (const std::string &bytes : {std::string("not json"),
	     std::string("[]"), std::string("{}"), record("\"1\""),
	     record("1", "relative/path"), record("1", "/bad\\u0000path"),
	     record("1", std::string("/bad") + char(0xff)),
	     std::string("{\"schema\":1,\"workspace\":null,\"source\":42}")}) {
		SCOPED_TRACE(bytes);
		publisher_test::write(file, bytes);
		EXPECT_EQ(load(), PUBLISHER_INTEGRITY) << error.message;
		EXPECT_EQ(loaded.workspace, nullptr);
		EXPECT_EQ(loaded.source, nullptr);
	}
	ASSERT_EQ(save(), PUBLISHER_OK) << error.message;
	ASSERT_EQ(load(), PUBLISHER_OK) << error.message;
	publisher_test::write(file, "invalid replacement");
	EXPECT_EQ(load(), PUBLISHER_INTEGRITY);
	EXPECT_EQ(loaded.workspace, nullptr);
	EXPECT_EQ(loaded.source, nullptr);
}

TEST_F(GuiSessionTest, BoundsAndUnsupportedSchemasAreRejected)
{
	publisher_test::write(file, record("2"));
	EXPECT_EQ(load(), PUBLISHER_UNSUPPORTED) << error.message;
	std::string overlong(GUI_SESSION_PATH_CAPACITY, 'x');
	overlong[0] = '/';
	publisher_test::write(file, record("1", overlong));
	EXPECT_EQ(load(), PUBLISHER_INTEGRITY) << error.message;
	publisher_test::write(file, std::string(1024u * 1024u + 1u, ' '));
	EXPECT_NE(load(), PUBLISHER_OK);
	EXPECT_EQ(loaded.source, nullptr);
	EXPECT_EQ(loaded.workspace, nullptr);
}

TEST_F(GuiSessionTest, RejectedSavePreservesThePreviousRecord)
{
	ASSERT_EQ(save(), PUBLISHER_OK) << error.message;
	std::string original = publisher_test::read(file);
	std::string overlong(GUI_SESSION_PATH_CAPACITY, 'x');
	for (const char *invalid : {"", "relative/path", overlong.c_str()}) {
		EXPECT_EQ(save(invalid), PUBLISHER_INVALID) << error.message;
		EXPECT_EQ(publisher_test::read(file), original);
	}
	fs::path elsewhere = temporary.path / "Moved Source";
	ASSERT_EQ(save(elsewhere.generic_u8string().c_str()), PUBLISHER_OK)
		<< error.message;
	ASSERT_EQ(load(), PUBLISHER_OK) << error.message;
	EXPECT_EQ(fs::u8path(loaded.source), elsewhere);
	for (const auto &entry : fs::directory_iterator(file.parent_path()))
		EXPECT_EQ(entry.path(), file);
}

TEST_F(GuiSessionTest, SettingsInsideSourceAreRejectedBeforeCreatingParents)
{
	file = fs::u8path(source) / "Preferences/gui-session.json";
	EXPECT_EQ(save(), PUBLISHER_INVALID) << error.message;
	EXPECT_FALSE(fs::exists(fs::u8path(source)));
}

TEST(GuiFiles, ReviewedNameOverridesDefaultWithoutFilesystemReads)
{
	struct mapping {
		const char *source;
		const char *reviewed;
		const char *name;
	} cases[] = {
		{"data/Bin/File.bin", nullptr, "bin/file.bin"},
		{"data/Bin/File.bin", "data/bin/file.bin", "data/bin/file.bin"},
		{"extras/Bin/File.bin", nullptr, "extras/bin/file.bin"},
		{"Game.EXE", nullptr, "game.exe"}
	};
	for (const auto &item : cases) {
		char *name = nullptr;
		publisher_error error{};
		ASSERT_EQ(gui_files_name(item.source, &name, &error,
			item.reviewed),
			PUBLISHER_OK) << error.message;
		EXPECT_STREQ(name, item.name);
		free(name);
	}
	char *name = nullptr;
	EXPECT_EQ(gui_files_name("data/file", &name, nullptr, "../bad"),
		PUBLISHER_INVALID);
	EXPECT_EQ(name, nullptr);
	EXPECT_EQ(gui_files_name("../file", &name, nullptr),
		PUBLISHER_INVALID);
}

TEST(GuiFiles, SourceMappingPreservesInstallationPathsAndCanonicalNames)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	publisher_test::write(root / "data/Bin/COSTUME.TXT", "asset");
	publisher_test::write(root / "plugins/Helper.DLL", "library");
	publisher_error error{};
	char *path = nullptr;
	char *name = nullptr;
	ASSERT_EQ(gui_files_capture_source(root.u8string().c_str(),
		"data/Bin/COSTUME.TXT", &path, &name, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(fs::u8path(path), root / "data/Bin/COSTUME.TXT");
	EXPECT_STREQ(name, "bin/costume.txt");
	free(path);
	free(name);
	ASSERT_EQ(gui_files_capture_source(root.u8string().c_str(),
		"plugins/Helper.DLL", &path, &name, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_STREQ(name, "plugins/helper.dll");
	free(path);
	free(name);
}

TEST(GuiFiles, OutputContainmentIsRejectedWithoutCreatingDirectories)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	fs::create_directories(root);
	publisher_error error{};
	for (const fs::path &output : {root, root / "new/output",
	     temporary.path}) {
		char *resolved = nullptr;
		EXPECT_NE(gui_files_separate(root.u8string().c_str(),
			output.u8string().c_str(), &resolved, &error),
			PUBLISHER_OK);
		EXPECT_EQ(resolved, nullptr);
		free(resolved);
	}
	EXPECT_FALSE(fs::exists(root / "new"));
	char *resolved = nullptr;
	fs::path output = temporary.path / "Sibling Repository";
	ASSERT_EQ(gui_files_separate(root.u8string().c_str(),
		output.u8string().c_str(), &resolved, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(fs::u8path(resolved), output);
	EXPECT_FALSE(fs::exists(output));
	free(resolved);
}

TEST(GuiFiles, ExplicitInputsRejectDirectoriesPrivateFilesAndTraversal)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	publisher_test::write(root / "data/.publisher/cache.sqlite3",
		"private");
	publisher_test::write(temporary.path / "outside.txt", "outside");
	publisher_error error{};
	for (const char *relative : {"data", "../outside.txt",
	     "data/.publisher/cache.sqlite3"}) {
		char *path = nullptr;
		char *name = nullptr;
		EXPECT_NE(gui_files_capture_source(root.u8string().c_str(),
			relative, &path, &name, &error), PUBLISHER_OK);
		EXPECT_EQ(path, nullptr);
		EXPECT_EQ(name, nullptr);
		free(path);
		free(name);
	}
}

TEST(GuiFiles, SourceRootCanBeLinkedButSourceContentsCannot)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	fs::path outside = temporary.path / "Outside";
	publisher_test::write(root / "data/actual.txt", "inside");
	publisher_test::write(outside / "external.txt", "outside");
	std::error_code link_error;
	fs::create_symlink(outside / "external.txt", root / "data/link.txt",
		link_error);
	if (link_error)
		GTEST_SKIP() << "Native links unavailable: " << link_error;
	fs::create_directory_symlink(outside, root / "data/linked-directory");
	fs::create_directory_symlink(root, temporary.path / "Source Alias");
	publisher_error error{};
	for (const char *relative : {"data/link.txt",
	     "data/linked-directory/external.txt"}) {
		char *path = nullptr;
		char *name = nullptr;
		EXPECT_NE(gui_files_capture_source(root.u8string().c_str(),
			relative, &path, &name, &error), PUBLISHER_OK);
		EXPECT_EQ(path, nullptr);
		EXPECT_EQ(name, nullptr);
		free(path);
		free(name);
	}
	char *resolved = nullptr;
	ASSERT_EQ(gui_files_root((temporary.path / "Source Alias")
		.u8string().c_str(), &resolved, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(fs::u8path(resolved), root);
	free(resolved);
	resolved = nullptr;
	EXPECT_NE(gui_files_separate(root.u8string().c_str(),
		(root / "data/linked-directory/new output").u8string().c_str(),
		&resolved, &error), PUBLISHER_OK);
	EXPECT_EQ(resolved, nullptr);
	EXPECT_FALSE(fs::exists(outside / "new output"));
}

TEST_F(GuiControllerTest, WorkspaceChooserCreatesAndOpensThroughLinkedRoots)
{
	auto storage = temporary.path / "Storage";
	auto selected = temporary.path / "Workspace Alias";
	auto game = temporary.path / "Source Alias";
	fs::create_directory(storage);
	std::error_code failed;
	fs::create_directory_symlink(storage, selected, failed);
	if (failed)
		GTEST_SKIP() << "Native links unavailable: " << failed;
	fs::create_directory_symlink(source, game);
	std::string chosen_path = (selected / "New Workspace").u8string();
	std::string chosen_source = game.u8string();
	gui_request request{};
	request.command = GUI_WORKSPACE_SELECT;
	request.path = chosen_path.c_str();
	request.source = chosen_source.c_str();
	for (int i = 0; i < 2; ++i) {
		auto *snapshot = run(request);
		ASSERT_NE(snapshot, nullptr);
		ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
		EXPECT_EQ(fs::u8path(snapshot->workspace), storage / "New Workspace");
		EXPECT_EQ(fs::u8path(snapshot->source), source);
	}
	EXPECT_TRUE(fs::is_regular_file(storage / "New Workspace" /
		".publisher/state.sqlite3"));
	EXPECT_FALSE(fs::exists(source / ".publisher"));
}

#ifdef _WIN32
TEST(GuiFiles, AssetRootUsesWindowsNativeCaseRules)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	publisher_test::write(root / "data/file.txt", "asset");
	publisher_error error{};
	char *path = nullptr;
	char *name = nullptr;
	ASSERT_EQ(gui_files_capture_source(root.u8string().c_str(),
		"DATA/FILE.TXT", &path, &name, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(name, "file.txt");
	free(path);
	free(name);
}
#endif

TEST_F(GuiControllerTest, DirectMixedCaptureLeavesSourceAndDraftUntouched)
{
	publisher_test::write(source / "data/Bin/Example.TXT", "asset");
	publisher_test::write(source / "plugins/Helper.DLL", "library");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(fs::u8path(snapshot->repository), repository);
	snapshot = add({"data/Bin/Example.TXT", "plugins/Helper.DLL"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 2u);
	EXPECT_STREQ(snapshot->captures[0].name, "bin/example.txt");
	EXPECT_STREQ(snapshot->captures[1].name, "plugins/helper.dll");
	EXPECT_EQ(strlen(snapshot->captures[0].version), 128u);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_EQ(publisher_changes_count(snapshot->changes), 1u);
	EXPECT_EQ(archive_names(snapshot),
		std::vector<std::string>{"piggs/assets.hogg"});
	EXPECT_FALSE(fs::exists(source / ".publisher"));
	EXPECT_FALSE(fs::exists(source / "data/.publisher"));
	EXPECT_EQ(publisher_test::read(source / "data/Bin/Example.TXT"),
		"asset");
}

TEST_F(GuiControllerTest, CanonicalCollisionRejectsWholeAddBeforeCapture)
{
	publisher_test::write(source / "data/shared.txt", "asset");
	publisher_test::write(source / "Shared.TXT", "loose");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/shared.txt", "Shared.TXT"});
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(snapshot->capture_count, 0u);
	ASSERT_EQ(snapshot->add_result_count, 2u);
	for (size_t i = 0; i < snapshot->add_result_count; ++i)
		EXPECT_EQ(snapshot->add_results[i].attempted, 0);
	EXPECT_TRUE(fs::is_empty(repository / "versions"));
	EXPECT_TRUE(fs::is_empty(repository / "objects"));
}

TEST_F(GuiControllerTest, ExistingSourceSettingsAndCacheAreNeverConsulted)
{
	publisher_test::write(source / "data/file.txt", "asset");
	publisher_test::write(source / "data/.publisher/tree.json",
		"deliberately unsupported source settings");
	publisher_test::write(source / "data/.publisher/cache.sqlite3",
		"deliberately invalid cache");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/file.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->capture_count, 1u);
	EXPECT_EQ(publisher_test::read(source / "data/.publisher/tree.json"),
		"deliberately unsupported source settings");
	EXPECT_EQ(publisher_test::read(
		source / "data/.publisher/cache.sqlite3"),
		"deliberately invalid cache");
}

TEST_F(GuiControllerTest, FailedLaterCapturePreservesPriorSuccess)
{
	publisher_test::write(source / "data/good.txt", "first complete");
	publisher_test::write(source / "data/bad.texture",
		std::string(4, '\xff'));
	publisher_test::write(source / "never.exe", "not attempted");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/good.txt", "data/bad.texture", "never.exe"});
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(snapshot->requested_count, 3u);
	EXPECT_EQ(snapshot->added_count, 1u);
	ASSERT_EQ(snapshot->capture_count, 1u);
	EXPECT_STREQ(snapshot->captures[0].name, "good.txt");
	ASSERT_EQ(snapshot->add_result_count, 3u);
	EXPECT_EQ(snapshot->add_results[0].state, GUI_ADD_SUCCEEDED);
	EXPECT_EQ(snapshot->add_results[0].attempted, 1);
	EXPECT_EQ(snapshot->add_results[0].capture_index, 0u);
	EXPECT_EQ(snapshot->add_results[1].state, GUI_ADD_FAILED);
	EXPECT_EQ(snapshot->add_results[1].attempted, 1);
	EXPECT_EQ(snapshot->add_results[1].status, snapshot->status);
	EXPECT_EQ(snapshot->add_results[2].state, GUI_ADD_UNATTEMPTED);
	EXPECT_EQ(snapshot->add_results[2].attempted, 0);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
}

TEST_F(GuiControllerTest, ReviewedCapturePoliciesControlNamesAndCompression)
{
	publisher_test::write(source / "data/auto.bin", std::string(8192, 'a'));
	publisher_test::write(source / "data/never.bin",
		std::string(8192, 'a'));
	publisher_test::write(source / "data/loose.texture",
		std::string(4, '\xff'));
	publisher_test::write(source / "extras/asset.bin", "outside data");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add_reviewed({
		{"data/auto.bin", PUBLISHER_COMPRESSION_AUTO},
		{"data/never.bin",
		 PUBLISHER_COMPRESSION_NEVER},
		{"data/loose.texture", PUBLISHER_COMPRESSION_NEVER,
		 GUI_HEADER_NEVER, "data/loose.texture"},
		{"extras/asset.bin",
		 PUBLISHER_COMPRESSION_NEVER}
	});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 4u);
	EXPECT_STREQ(snapshot->captures[2].name, "data/loose.texture");
	EXPECT_STREQ(snapshot->captures[3].name, "extras/asset.bin");
	std::string files = repository.u8string();
	const char *roots[] = {files.c_str()};
	for (size_t i = 0; i < snapshot->capture_count; ++i) {
		publisher_version *version = nullptr;
		const auto &capture = snapshot->captures[i];
		ASSERT_EQ(publisher_read_version(roots, 1, capture.name,
			capture.version, nullptr, nullptr, &version, &error),
			PUBLISHER_OK) << error.message;
		const auto *info = publisher_version_info(version);
		EXPECT_EQ(info->encoding,
			i == 0 ? PUBLISHER_ZLIB : PUBLISHER_RAW);
		if (i == 2) {
			EXPECT_EQ(info->header_recipe.mode,
				PUBLISHER_HEADER_NONE);
		}
		publisher_version_free(&version);
	}
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_FALSE(fs::exists(source / ".publisher"));
}

TEST_F(GuiControllerTest, HeaderNeverCreatesAnAlternateImmutableVersion)
{
	std::string content("\x08\0\0\0meta", 8);
	content.append(8192, 'a');
	publisher_test::write(source / "data/cached.texture", content);
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add_reviewed({{"data/cached.texture",
		PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_AUTO}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 1u);
	std::string cached = snapshot->captures[0].version;
	gui_request select{};
	select.command = GUI_SELECT;
	select.name = "cached.texture";
	select.version = cached.c_str();
	select.kind = PUBLISHER_ASSET;
	select.archive = "piggs/original.hogg";
	snapshot = run(select);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add_reviewed({{"data/cached.texture",
		PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_NEVER}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 2u);
	std::string never = snapshot->captures[1].version;
	EXPECT_NE(cached, never);
	ASSERT_EQ(snapshot->add_result_count, 1u);
	EXPECT_EQ(snapshot->add_results[0].header_policy, GUI_HEADER_NEVER);
	std::string files = repository.u8string();
	const char *roots[] = {files.c_str()};
	publisher_version *with_header = nullptr, *without_header = nullptr;
	ASSERT_EQ(publisher_read_version(roots, 1, "cached.texture",
		cached.c_str(), nullptr, nullptr, &with_header, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_read_version(roots, 1, "cached.texture",
		never.c_str(), nullptr, nullptr, &without_header, &error),
		PUBLISHER_OK) << error.message;
	const auto *before = publisher_version_info(with_header);
	const auto *after = publisher_version_info(without_header);
	EXPECT_EQ(before->header_size, 8u);
	EXPECT_EQ(before->header_recipe.mode, PUBLISHER_HEADER_U32LE);
	EXPECT_NE(before->header_sha256, nullptr);
	EXPECT_EQ(after->header_size, 0u);
	EXPECT_EQ(after->header_recipe.mode, PUBLISHER_HEADER_NONE);
	EXPECT_EQ(after->header_sha256, nullptr);
	EXPECT_EQ(before->encoding, PUBLISHER_RAW);
	EXPECT_EQ(after->encoding, PUBLISHER_RAW);
	EXPECT_EQ(before->size, after->size);
	EXPECT_STREQ(before->sha256, after->sha256);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 1u);
	EXPECT_STREQ(publisher_selections_data(snapshot->selections)
		[0].version, cached.c_str());
	EXPECT_STREQ(publisher_selections_data(snapshot->selections)
		[0].archive, "piggs/original.hogg");
	EXPECT_EQ(publisher_test::read(source / "data/cached.texture"),
		content);
	publisher_version_free(&with_header);
	publisher_version_free(&without_header);
}

TEST_F(GuiControllerTest, AutoCanResolveToNoHeaderForAnySource)
{
	publisher_test::write(source / "data/plain.bin", "no known extractor");
	publisher_test::write(source / "loose.texture", std::string(4, '\0'));
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add_reviewed({
		{"data/plain.bin", PUBLISHER_COMPRESSION_AUTO,
		 GUI_HEADER_AUTO},
		{"loose.texture", PUBLISHER_COMPRESSION_AUTO,
		 GUI_HEADER_AUTO}
	});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 2u);
	std::string original = snapshot->captures[1].version;
	std::string files = repository.u8string();
	const char *roots[] = {files.c_str()};
	for (size_t i = 0; i < 2; ++i) {
		publisher_version *version = nullptr;
		ASSERT_EQ(publisher_read_version(roots, 1,
			snapshot->captures[i].name,
			snapshot->captures[i].version, nullptr, nullptr,
			&version, &error), PUBLISHER_OK)
			<< error.message;
		const auto *info = publisher_version_info(version);
		EXPECT_EQ(info->header_recipe.mode, PUBLISHER_HEADER_NONE);
		EXPECT_EQ(info->header_sha256, nullptr);
		publisher_version_free(&version);
	}
	snapshot = add_reviewed({{"loose.texture",
		PUBLISHER_COMPRESSION_AUTO, GUI_HEADER_NEVER}});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 2u);
	EXPECT_STREQ(snapshot->captures[1].version, original.c_str());
	ASSERT_EQ(snapshot->add_result_count, 1u);
	EXPECT_EQ(snapshot->add_results[0].header_policy, GUI_HEADER_NEVER);
}

TEST_F(GuiControllerTest, InvalidHeaderPoliciesPreflightEveryReviewedRow)
{
	publisher_test::write(source / "data/good.bin", "valid source");
	publisher_test::write(source / "second.bin", "valid source");
	publisher_test::write(source / "third.bin", "valid source");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	for (gui_header_policy invalid : {2, -1, 99}) {
		snapshot = add_reviewed({
			{"data/good.bin",
			 PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_AUTO},
			{"second.bin",
			 PUBLISHER_COMPRESSION_AUTO, invalid},
			{"third.bin",
			 PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_NEVER}
		});
		ASSERT_NE(snapshot, nullptr);
		EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
		EXPECT_EQ(snapshot->capture_count, 0u);
		EXPECT_EQ(snapshot->added_count, 0u);
		ASSERT_EQ(snapshot->add_result_count, 3u);
		EXPECT_EQ(snapshot->add_results[1].header_policy, invalid);
		EXPECT_EQ(snapshot->add_results[1].attempted, 0);
		EXPECT_EQ(snapshot->add_results[2].header_policy,
			GUI_HEADER_NEVER);
		EXPECT_EQ(snapshot->add_results[2].state, GUI_ADD_UNATTEMPTED);
		EXPECT_TRUE(fs::is_empty(repository / "versions"));
	}
}

TEST_F(GuiControllerTest, ReviewedNameControlsCanonicalCollisionPreflight)
{
	publisher_test::write(source / "data/shared.txt", "data file");
	publisher_test::write(source / "Shared.TXT", "root file");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add_reviewed({
		{"data/shared.txt", PUBLISHER_COMPRESSION_NEVER,
		 GUI_HEADER_AUTO, "data/shared.txt"},
		{"Shared.TXT", PUBLISHER_COMPRESSION_AUTO}
	});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 2u);
	EXPECT_STREQ(snapshot->captures[0].name, "data/shared.txt");
	EXPECT_STREQ(snapshot->captures[1].name, "shared.txt");
	snapshot = add_reviewed({
		{"data/shared.txt",
		 PUBLISHER_COMPRESSION_NEVER},
		{"Shared.TXT", PUBLISHER_COMPRESSION_AUTO}
	});
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_EQ(snapshot->added_count, 0u);
	EXPECT_EQ(snapshot->capture_count, 2u);
	ASSERT_EQ(snapshot->add_result_count, 2u);
	for (size_t i = 0; i < snapshot->add_result_count; ++i)
		EXPECT_EQ(snapshot->add_results[i].attempted, 0);
}

TEST_F(GuiControllerTest, InvalidReviewedOptionsRejectTheWholeBatch)
{
	publisher_test::write(source / "data/good.bin", "valid source");
	publisher_test::write(source / "second.bin", "valid source");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_add_request invalid[] = {
		{"second.bin", PUBLISHER_COMPRESSION_DEFAULT},
		{"second.bin",
		 (publisher_compression_policy)3}
	};
	for (const auto &bad : invalid) {
		snapshot = add_reviewed({
			{"data/good.bin",
			 PUBLISHER_COMPRESSION_NEVER}, bad
		});
		ASSERT_NE(snapshot, nullptr);
		EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
		EXPECT_EQ(snapshot->capture_count, 0u);
		EXPECT_EQ(snapshot->added_count, 0u);
		ASSERT_EQ(snapshot->add_result_count, 2u);
		EXPECT_EQ(snapshot->add_results[0].compression,
			PUBLISHER_COMPRESSION_NEVER);
		EXPECT_EQ(snapshot->add_results[1].compression,
			bad.compression);
		EXPECT_EQ(snapshot->add_results[1].attempted, 0);
		EXPECT_TRUE(fs::is_empty(repository / "versions"));
		EXPECT_TRUE(fs::is_empty(repository / "objects"));
	}
}

TEST_F(GuiControllerTest, FailedAndUnattemptedRowsKeepReviewedPolicies)
{
	publisher_test::write(source / "data/good.bin", "first complete");
	publisher_test::write(source / "data/bad.texture",
		std::string(4, '\xff'));
	publisher_test::write(source / "data/loose.bin", "not attempted");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add_reviewed({
		{"data/good.bin", PUBLISHER_COMPRESSION_AUTO},
		{"data/bad.texture",
		 PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_AUTO},
		{"data/loose.bin", PUBLISHER_COMPRESSION_NEVER,
		 GUI_HEADER_NEVER}
	});
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	ASSERT_EQ(snapshot->add_result_count, 3u);
	EXPECT_EQ(snapshot->added_count, 1u);
	EXPECT_EQ(snapshot->add_results[1].state, GUI_ADD_FAILED);
	EXPECT_EQ(snapshot->add_results[1].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(snapshot->add_results[1].header_policy, GUI_HEADER_AUTO);
	EXPECT_EQ(snapshot->add_results[2].state, GUI_ADD_UNATTEMPTED);
	EXPECT_EQ(snapshot->add_results[2].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(snapshot->add_results[2].header_policy, GUI_HEADER_NEVER);
}

TEST_F(GuiControllerTest, ExactSelectionSurvivesRecaptureAndSourceRemoval)
{
	publisher_test::write(source / "data/example.txt", "first");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/example.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string first = snapshot->captures[0].version;
	gui_request request{};
	request.command = GUI_SELECT;
	request.name = "example.txt";
	request.version = first.c_str();
	request.kind = PUBLISHER_ASSET;
	request.archive = "piggs/mod.hogg";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	publisher_test::write(source / "data/example.txt", "second");
	snapshot = add({"data/example.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_NE(first, snapshot->captures[1].version);
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 1u);
	EXPECT_STREQ(publisher_selections_data(snapshot->selections)[0].version,
		first.c_str());
	fs::remove_all(source);
	request = {};
	request.command = GUI_PREVIEW;
	request.name = "release1";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_FALSE(fs::exists(
		workspace / "releases/snapshots/release1.json"));
	request.command = GUI_COMMIT;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_NE(snapshot->inspected, nullptr);
	const auto *info = publisher_release_info_get(snapshot->inspected);
	ASSERT_EQ(info->entry_count, 1u);
	EXPECT_STREQ(info->entries[0].version, first.c_str());
	EXPECT_STREQ(info->entries[0].archive, "piggs/mod.hogg");
	EXPECT_EQ(publisher_channels_count(snapshot->channels), 0u);
	request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "test";
	request.release = "release1";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(publisher_channels_count(snapshot->channels), 1u);
	EXPECT_STREQ(publisher_channels_data(snapshot->channels)[0].release,
		"release1");
}

TEST_F(GuiControllerTest, LocalConnectionReopensAndSnapshotsOutliveController)
{
	gui_snapshot *created = setup(false);
	ASSERT_NE(created, nullptr);
	ASSERT_EQ(created->status, PUBLISHER_OK) << created->error.message;
	EXPECT_EQ(fs::u8path(created->repository), workspace / "files");
	gui_controller_free(&controller);
	ASSERT_EQ(gui_controller_create(&controller, &error), PUBLISHER_OK);
	std::string source_path = source.u8string();
	gui_request request{};
	request.command = GUI_SOURCE;
	request.path = source_path.c_str();
	gui_snapshot *snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string workspace_path = workspace.u8string();
	request.command = GUI_OPEN;
	request.path = workspace_path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_controller_free(&controller);
	EXPECT_EQ(fs::u8path(snapshot->repository), workspace / "files");
	EXPECT_EQ(fs::u8path(created->repository), workspace / "files");
}

TEST_F(GuiControllerTest, SubmittedInputsAreCopiedAndPendingResultIsBusy)
{
	publisher_test::write(source / "data/file.txt", "asset");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string path = "data/file.txt";
	gui_add_request items[] = {{path.c_str(),
		PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_NEVER}};
	gui_request request{};
	request.command = GUI_ADD;
	request.additions = items;
	request.addition_count = 1;
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	path.assign("../outside!!");
	items[0] = {"../different.txt",
		PUBLISHER_COMPRESSION_AUTO};
	request.command = GUI_REFRESH;
	EXPECT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_BUSY);
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 1u);
	EXPECT_STREQ(snapshot->captures[0].name, "file.txt");
	ASSERT_EQ(snapshot->add_result_count, 1u);
	EXPECT_EQ(snapshot->add_results[0].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(snapshot->add_results[0].header_policy, GUI_HEADER_NEVER);
}

TEST_F(GuiControllerTest, CancellationLeavesWorkspaceUsable)
{
	publisher_test::write(source / "data/large.txt", "large");
	fs::resize_file(source / "data/large.txt", 128u * 1024u * 1024u);
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_add_request items[] = {{"data/large.txt",
		PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_NEVER}};
	gui_request request{};
	request.command = GUI_ADD;
	request.additions = items;
	request.addition_count = 1;
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	gui_controller_cancel(controller);
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CANCELLED);
	EXPECT_EQ(snapshot->capture_count, 0u);
	ASSERT_EQ(snapshot->add_result_count, 1u);
	EXPECT_EQ(snapshot->add_results[0].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(snapshot->add_results[0].header_policy, GUI_HEADER_NEVER);
	request = {};
	request.command = GUI_REFRESH;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
}

TEST_F(GuiControllerTest, CloseDuringCaptureJoinsAndClearsTheController)
{
	publisher_test::write(source / "data/large.txt", "large");
	fs::resize_file(source / "data/large.txt", 128u * 1024u * 1024u);
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	gui_add_request items[] = {{"data/large.txt",
		PUBLISHER_COMPRESSION_AUTO}};
	gui_request request{};
	request.command = GUI_ADD;
	request.additions = items;
	request.addition_count = 1;
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	gui_controller_free(&controller);
	EXPECT_EQ(controller, nullptr);
	EXPECT_FALSE(fs::exists(source / "data/.publisher"));
	publisher_workspace *reopened = nullptr;
	ASSERT_EQ(publisher_workspace_open(workspace.u8string().c_str(),
		&reopened, &error), PUBLISHER_OK) << error.message;
	publisher_workspace_close(&reopened);
}

TEST_F(GuiControllerTest, MissingRequestedSourceDoesNotCaptureOtherFiles)
{
	publisher_test::write(source / "first.exe", "valid");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"first.exe", "missing.exe"});
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(snapshot->capture_count, 0u);
	ASSERT_EQ(snapshot->add_result_count, 2u);
	EXPECT_EQ(snapshot->add_results[0].state, GUI_ADD_UNATTEMPTED);
	EXPECT_EQ(snapshot->add_results[0].attempted, 0);
	EXPECT_EQ(snapshot->add_results[1].state, GUI_ADD_FAILED);
	EXPECT_EQ(snapshot->add_results[1].attempted, 0);
	EXPECT_TRUE(fs::is_empty(repository / "versions"));
	EXPECT_TRUE(fs::is_empty(repository / "objects"));
}

TEST_F(GuiControllerTest, VerificationReportsCheckedAndExternalReferences)
{
	publisher_test::write(source / "data/local.txt", "local");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/local.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string local = snapshot->captures[0].version;
	std::string external =
		publisher_test::empty_fingerprint("external.txt");
	gui_request request{};
	request.command = GUI_SELECT;
	request.kind = PUBLISHER_ASSET;
	request.name = "local.txt";
	request.version = local.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	request.name = "external.txt";
	request.version = external.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	request = {};
	request.command = GUI_VERIFY;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->verified_local_count, 1u);
	EXPECT_EQ(snapshot->verified_external_count, 1u);
}

TEST_F(GuiControllerTest, LaunchArgumentsDistinguishEmptyItemNoneAndClear)
{
	publisher_test::write(source / "Game.exe", "executable");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = snapshot->captures[0].version;
	gui_request request{};
	request.command = GUI_SELECT;
	request.kind = PUBLISHER_LOOSE;
	request.name = "game.exe";
	request.version = version.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const char *arguments[] = {"", "two words", "--literal=value"};
	request = {};
	request.command = GUI_LAUNCH;
	request.name = "game.exe";
	request.items = arguments;
	request.count = 3;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const auto *launch = publisher_launch_settings_info(snapshot->launch);
	ASSERT_NE(launch, nullptr);
	ASSERT_EQ(launch->run_argument_count, 3u);
	EXPECT_STREQ(launch->run_arguments[0], "");
	EXPECT_STREQ(launch->run_arguments[1], "two words");
	EXPECT_STREQ(launch->run_arguments[2], "--literal=value");
	request.items = nullptr;
	request.count = 0;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	launch = publisher_launch_settings_info(snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_STREQ(launch->entrypoint, "game.exe");
	EXPECT_EQ(launch->run_argument_count, 0u);
	request.name = nullptr;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	launch = publisher_launch_settings_info(snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_EQ(launch->entrypoint, nullptr);
	EXPECT_EQ(launch->run_argument_count, 0u);
}

TEST_F(GuiControllerTest, RefreshFailureCannotReclassifySuccessfulPublication)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	publisher_test::write(workspace / "releases/channels/broken.json",
		"invalid channel document");
	gui_request request{};
	request.command = GUI_COMMIT;
	request.name = "published";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_TRUE(fs::is_regular_file(
		workspace / "releases/snapshots/published.json"));
	ASSERT_NE(snapshot->inspected, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->refresh_error.status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(snapshot->error.status, PUBLISHER_OK);
}

TEST_F(GuiControllerTest, SourceOverlapIsRejectedBeforeWorkspaceCreation)
{
	std::string path = source.u8string();
	gui_request request{};
	request.command = GUI_SOURCE;
	request.path = path.c_str();
	gui_snapshot *snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	path = (source / "nested-workspace").u8string();
	request.command = GUI_CREATE;
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_FALSE(fs::exists(source / "nested-workspace"));
}

TEST_F(GuiControllerTest, CombinedCreateActivatesSourceAndWorkspaceTogether)
{
	std::string game = source.u8string();
	std::string path = workspace.u8string();
	gui_request request{};
	request.command = GUI_CREATE;
	request.source = game.c_str();
	request.path = path.c_str();
	gui_snapshot *snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(fs::u8path(snapshot->source), source);
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
	EXPECT_EQ(snapshot->repository, nullptr);
	EXPECT_EQ(snapshot->has_draft, 0);
	EXPECT_EQ(publisher_repository_connections_count(
		snapshot->repositories), 0u);
	EXPECT_FALSE(fs::exists(source / ".publisher"));
	EXPECT_GT(snapshot->draft_revision, 0u);
}

TEST_F(GuiControllerTest, PreferencesRememberCreateOpenAndChangedSource)
{
	fs::path file = temporary.path / "Preferences/session.json";
	std::string filename = file.u8string();
	gui_controller_free(&controller);
	ASSERT_EQ(gui_controller_create(&controller, &error, filename.c_str()),
		PUBLISHER_OK);
	filename.assign("constructor input is no longer alive");
	auto *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->preference_error.status, PUBLISHER_OK);
	gui_session saved{};
	ASSERT_EQ(gui_session_load(file.u8string().c_str(), &saved, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(fs::u8path(saved.workspace), workspace);
	EXPECT_EQ(fs::u8path(saved.source), source);
	gui_session_clear(&saved);
	fs::path other = temporary.path / "Another Workspace";
	publisher_workspace *created = nullptr;
	ASSERT_EQ(publisher_workspace_init(other.u8string().c_str(), nullptr,
		nullptr, nullptr, &created, &error), PUBLISHER_OK);
	publisher_workspace_close(&created);
	std::string path = other.u8string();
	gui_request request{};
	request.command = GUI_OPEN;
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(gui_session_load(file.u8string().c_str(), &saved, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(fs::u8path(saved.workspace), other);
	gui_session_clear(&saved);
	fs::path changed = temporary.path / "Other Game";
	fs::create_directories(changed);
	path = changed.u8string();
	request.command = GUI_SOURCE;
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(gui_session_load(file.u8string().c_str(), &saved, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(fs::u8path(saved.workspace), other);
	EXPECT_EQ(fs::u8path(saved.source), changed);
	gui_session_clear(&saved);
}

TEST_F(GuiControllerTest, RejectedSwitchAndCancelledDraftKeepRememberedSession)
{
	fs::path file = temporary.path / "Preferences/session.json";
	gui_controller_free(&controller);
	ASSERT_EQ(gui_controller_create(&controller, &error,
		file.u8string().c_str()), PUBLISHER_OK);
	auto *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK);
	ASSERT_TRUE(fs::is_regular_file(file));
	std::string original = publisher_test::read(file);
	std::string missing = (temporary.path / "Missing Workspace").u8string();
	gui_request request{};
	request.command = GUI_OPEN;
	request.path = missing.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(publisher_test::read(file), original);
	fs::path manifest = temporary.path / "large-base.json";
	publisher_test::write(manifest, "{");
	fs::resize_file(manifest, 128u * 1024u * 1024u);
	std::string base = manifest.u8string();
	request = {};
	request.command = GUI_NEW_DRAFT;
	request.base_file = base.c_str();
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	gui_controller_cancel(controller);
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CANCELLED);
	EXPECT_EQ(snapshot->preference_error.status, PUBLISHER_OK);
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
	EXPECT_EQ(publisher_test::read(file), original);
	EXPECT_FALSE(fs::exists(fs::u8path(missing)));
}

TEST_F(GuiControllerTest, PreferenceFailureDoesNotRejectWorkspaceOrSource)
{
	fs::path blocked = temporary.path / "Preferences";
	publisher_test::write(blocked, "not a directory");
	gui_controller_free(&controller);
	ASSERT_EQ(gui_controller_create(&controller, &error,
		(blocked / "session.json").u8string().c_str()), PUBLISHER_OK);
	auto *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->error.status, PUBLISHER_OK);
	EXPECT_NE(snapshot->preference_error.status, PUBLISHER_OK);
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
	EXPECT_NE(snapshot->selections, nullptr);
	EXPECT_EQ(publisher_test::read(blocked), "not a directory");
	fs::path changed = temporary.path / "Other Source";
	fs::create_directories(changed);
	std::string path = changed.u8string();
	gui_request request{};
	request.command = GUI_SOURCE;
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_NE(snapshot->preference_error.status, PUBLISHER_OK);
	EXPECT_EQ(fs::u8path(snapshot->source), changed);
}

TEST_F(GuiControllerTest, PreferencesNeverWriteIntoGameSource)
{
	fs::path file = source / "Preferences/session.json";
	gui_controller_free(&controller);
	ASSERT_EQ(gui_controller_create(&controller, &error,
		file.u8string().c_str()), PUBLISHER_OK);
	auto *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->preference_error.status, PUBLISHER_INVALID);
	EXPECT_FALSE(fs::exists(file.parent_path()));
}

TEST_F(GuiControllerTest, RejectedCombinedOpenRetainsTheWholeExistingContext)
{
	publisher_test::write(source / "data/file.txt", "original");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/file.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	uint64_t revision = snapshot->draft_revision;
	std::string version = snapshot->captures[0].version;
	fs::path other = temporary.path / "Other Workspace";
	publisher_workspace *candidate = nullptr;
	ASSERT_EQ(publisher_workspace_init(other.u8string().c_str(), nullptr,
		nullptr, nullptr, &candidate, &error), PUBLISHER_OK)
		<< error.message;
	publisher_workspace_close(&candidate);
	fs::path nested_source = other / "Game Subtree";
	fs::create_directories(nested_source);
	std::string game = nested_source.u8string();
	std::string path = other.u8string();
	gui_request request{};
	request.command = GUI_OPEN;
	request.source = game.c_str();
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(fs::u8path(snapshot->source), source);
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
	EXPECT_EQ(fs::u8path(snapshot->repository), repository);
	EXPECT_EQ(snapshot->draft_revision, revision);
	ASSERT_EQ(snapshot->capture_count, 1u);
	EXPECT_STREQ(snapshot->captures[0].version, version.c_str());
	request = {};
	request.command = GUI_REFRESH;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
}

TEST_F(GuiControllerTest, IdenticalRecaptureReusesInventoryWithoutSelecting)
{
	publisher_test::write(source / "data/file.txt", "unchanged");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	uint64_t revision = snapshot->draft_revision;
	snapshot = add({"data/file.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 1u);
	std::string version = snapshot->captures[0].version;
	snapshot = add({"data/file.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 1u);
	EXPECT_STREQ(snapshot->captures[0].version, version.c_str());
	EXPECT_EQ(snapshot->added_count, 1u);
	ASSERT_EQ(snapshot->add_result_count, 1u);
	EXPECT_EQ(snapshot->add_results[0].state, GUI_ADD_SUCCEEDED);
	EXPECT_EQ(snapshot->add_results[0].capture_index, 0u);
	EXPECT_EQ(snapshot->draft_revision, revision);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
}

TEST_F(GuiControllerTest, DuplicateCanonicalBatchReferencesRejectBeforeEdits)
{
	publisher_test::write(source / "data/file.txt", "first");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/file.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string first = snapshot->captures[0].version;
	publisher_test::write(source / "data/file.txt", "second");
	snapshot = add({"data/file.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->capture_count, 2u);
	std::string second = snapshot->captures[1].version;
	uint64_t revision = snapshot->draft_revision;
	gui_selection_request selections[] = {
		{"file.txt", first.c_str(), PUBLISHER_ASSET, nullptr},
		{"FILE.TXT", second.c_str(), PUBLISHER_ASSET, nullptr}
	};
	gui_request request{};
	request.command = GUI_SELECT_BATCH;
	request.selections = selections;
	request.selection_count = 2;
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_EQ(snapshot->selection_succeeded_count, 0u);
	ASSERT_EQ(snapshot->selection_result_count, 2u);
	for (size_t i = 0; i < snapshot->selection_result_count; ++i)
		EXPECT_EQ(snapshot->selection_results[i].attempted, 0);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_EQ(snapshot->draft_revision, revision);
}

TEST_F(GuiControllerTest, BatchInputsAreCopiedAndRemovalReportsEachEdit)
{
	publisher_test::write(source / "data/file.txt", "asset");
	publisher_test::write(source / "Game.exe", "executable");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/file.txt", "Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string name = "FILE.TXT";
	std::string version = snapshot->captures[0].version;
	std::string archive = "piggs/custom.hogg";
	gui_selection_request selected[] = {
		{name.c_str(), version.c_str(), PUBLISHER_ASSET,
		 archive.c_str()},
		{"game.exe", snapshot->captures[1].version, PUBLISHER_LOOSE,
		 nullptr}
	};
	gui_request request{};
	request.command = GUI_SELECT_BATCH;
	request.selections = selected;
	request.selection_count = 2;
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	name.assign("bad/name");
	version.assign(128, '0');
	archive.assign("../invalid.hogg");
	selected[1].name = "missing.exe";
	selected[1].version = nullptr;
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(snapshot->selection_succeeded_count, 2u);
	ASSERT_EQ(snapshot->selection_result_count, 2u);
	for (size_t i = 0; i < snapshot->selection_result_count; ++i) {
		EXPECT_EQ(snapshot->selection_results[i].state,
			GUI_ITEM_SUCCEEDED);
		EXPECT_EQ(snapshot->selection_results[i].attempted, 1);
	}
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 2u);
	const auto *entries = publisher_selections_data(snapshot->selections);
	EXPECT_STREQ(entries[0].name, "file.txt");
	EXPECT_STREQ(entries[0].archive, "piggs/custom.hogg");
	EXPECT_STREQ(entries[1].name, "game.exe");
	gui_selection_request removed[] = {
		{"FILE.TXT", nullptr, PUBLISHER_AUTO, nullptr},
		{"game.exe", nullptr, PUBLISHER_AUTO, nullptr}
	};
	uint64_t revision = snapshot->draft_revision;
	request = {};
	request.command = GUI_REMOVE_BATCH;
	request.selections = removed;
	request.selection_count = 2;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->selection_succeeded_count, 2u);
	ASSERT_EQ(snapshot->selection_result_count, 2u);
	EXPECT_EQ(snapshot->selection_results[0].state, GUI_ITEM_SUCCEEDED);
	EXPECT_EQ(snapshot->selection_results[1].state, GUI_ITEM_SUCCEEDED);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_GT(snapshot->draft_revision, revision);
}

TEST_F(GuiControllerTest, InvalidBatchBindingsAndOptionsPreflightAllEdits)
{
	publisher_test::write(source / "data/file.txt", "asset");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/file.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = snapshot->captures[0].version;
	std::string other = publisher_test::empty_fingerprint("other.txt");
	uint64_t revision = snapshot->draft_revision;
	for (int invalid = 0; invalid < 4; ++invalid) {
		SCOPED_TRACE(invalid);
		gui_selection_request selected[] = {
			{"file.txt", version.c_str(), PUBLISHER_ASSET, nullptr},
			{"other.txt", other.c_str(), PUBLISHER_ASSET, nullptr}
		};
		if (invalid == 0)
			selected[1].version = version.c_str();
		else if (invalid == 1)
			selected[1].kind = (publisher_file_kind)99;
		else if (invalid == 2)
			selected[1].archive = "../invalid.hogg";
		else {
			selected[1].kind = PUBLISHER_LOOSE;
			selected[1].archive = "piggs/invalid.hogg";
		}
		gui_request request{};
		request.command = GUI_SELECT_BATCH;
		request.selections = selected;
		request.selection_count = 2;
		snapshot = run(request);
		ASSERT_NE(snapshot, nullptr);
		EXPECT_NE(snapshot->status, PUBLISHER_OK);
		EXPECT_EQ(snapshot->selection_succeeded_count, 0u);
		ASSERT_EQ(snapshot->selection_result_count, 2u);
		EXPECT_EQ(snapshot->selection_results[0].attempted, 0);
		EXPECT_EQ(snapshot->selection_results[1].attempted, 0);
		EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
		EXPECT_EQ(snapshot->draft_revision, revision);
	}
}

TEST_F(GuiControllerTest, BatchRuntimeFailureRetainsAppliedPrefixAndOutcomes)
{
	publisher_test::write(source / "data/one.txt", "one");
	publisher_test::write(source / "data/two.txt", "two");
	publisher_test::write(source / "data/three.txt", "three");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/one.txt", "data/two.txt", "data/three.txt"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	uint64_t revision = snapshot->draft_revision;
	std::string versions[] = {snapshot->captures[0].version,
		snapshot->captures[1].version, snapshot->captures[2].version};
	fs::path descriptor = repository / "versions" / (versions[1] + ".json");
	std::string original = publisher_test::read(descriptor);
	publisher_test::write(descriptor, "corrupt stored descriptor");
	gui_selection_request selected[] = {
		{"one.txt", versions[0].c_str(), PUBLISHER_AUTO, nullptr},
		{"two.txt", versions[1].c_str(), PUBLISHER_AUTO, nullptr},
		{"three.txt", versions[2].c_str(), PUBLISHER_AUTO, nullptr}
	};
	gui_request request{};
	request.command = GUI_SELECT_BATCH;
	request.selections = selected;
	request.selection_count = 3;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(snapshot->selection_succeeded_count, 1u);
	ASSERT_EQ(snapshot->selection_result_count, 3u);
	EXPECT_EQ(snapshot->selection_results[0].state, GUI_ITEM_SUCCEEDED);
	EXPECT_EQ(snapshot->selection_results[0].attempted, 1);
	EXPECT_EQ(snapshot->selection_results[1].state, GUI_ITEM_FAILED);
	EXPECT_EQ(snapshot->selection_results[1].attempted, 1);
	EXPECT_EQ(snapshot->selection_results[2].state, GUI_ITEM_UNATTEMPTED);
	EXPECT_EQ(snapshot->selection_results[2].attempted, 0);
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 1u);
	EXPECT_STREQ(publisher_selections_data(snapshot->selections)[0].name,
		"one.txt");
	EXPECT_GT(snapshot->draft_revision, revision);
	publisher_test::write(descriptor, original);
	request.selections = selected + 1;
	request.selection_count = 2;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->selection_succeeded_count, 2u);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 3u);
}

TEST_F(GuiControllerTest, CancelledBatchReportsAppliedAndUnattemptedRows)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	constexpr size_t count = 4096;
	std::vector<std::string> names;
	std::vector<std::string> versions;
	names.reserve(count);
	versions.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		names.push_back("file-" + std::to_string(i) + ".txt");
		versions.push_back(publisher_test::empty_fingerprint(
			names.back().c_str()));
	}
	std::vector<gui_selection_request> selected;
	for (size_t i = 0; i < count; ++i)
		selected.push_back({names[i].c_str(), versions[i].c_str(),
			PUBLISHER_ASSET, nullptr});
	gui_request request{};
	request.command = GUI_SELECT_BATCH;
	request.selections = selected.data();
	request.selection_count = selected.size();
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	gui_controller_cancel(controller);
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CANCELLED);
	ASSERT_EQ(snapshot->selection_result_count, count);
	size_t applied = 0;
	for (size_t i = 0; i < count; ++i) {
		const auto &row = snapshot->selection_results[i];
		if (row.state == GUI_ITEM_SUCCEEDED) {
			++applied;
			EXPECT_EQ(row.attempted, 1);
		} else if (row.state == GUI_ITEM_FAILED) {
			EXPECT_EQ(row.status, PUBLISHER_CANCELLED);
		} else {
			EXPECT_EQ(row.attempted, 0);
		}
	}
	EXPECT_EQ(snapshot->selection_succeeded_count, applied);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), applied);
}

}

TEST(GuiFiles, NativeSelectionsRequireSafeFilesInsideSource)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	publisher_test::write(root / "data/Bin/Costume.txt", "asset");
	publisher_test::write(root / ".publisher/state", "private");
	publisher_test::write(temporary.path / "Game-other/file", "outside");
	publisher_error error{};
	char *relative = nullptr;
	ASSERT_EQ(gui_files_relative(root.u8string().c_str(),
		(root / "data/Bin/Costume.txt").u8string().c_str(), &relative,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_STREQ(relative, "data/Bin/Costume.txt");
	free(relative);
	for (const auto &path : {root / "data", root / ".publisher/state",
	     temporary.path / "Game-other/file", root / "missing"}) {
		EXPECT_NE(gui_files_relative(root.u8string().c_str(),
			path.u8string().c_str(), &relative, &error),
			PUBLISHER_OK);
		EXPECT_EQ(relative, nullptr);
	}
}

TEST(GuiFiles, AutomaticWorkspaceIsVisibleUniqueAndDoesNotCreateState)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path source = temporary.path / "Game";
	fs::create_directories(source);
	fs::path documents = temporary.path / "Documents";
	fs::path first = documents / "Publisher Workspaces/Game";
	publisher_error error{};
	char *path = nullptr;
	ASSERT_EQ(gui_files_default_workspace(documents.u8string().c_str(),
		source.u8string().c_str(), &path, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(fs::u8path(path), first);
	EXPECT_FALSE(fs::exists(documents));
	free(path);
	fs::create_directories(first);
	publisher_test::write(documents / "Publisher Workspaces/Game-2",
		"file");
	ASSERT_EQ(gui_files_default_workspace(documents.u8string().c_str(),
		source.u8string().c_str(), &path, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(fs::u8path(path), documents / "Publisher Workspaces/Game-3");
	EXPECT_FALSE(fs::exists(fs::u8path(path)));
	free(path);
	EXPECT_EQ(gui_files_default_workspace(nullptr,
		source.u8string().c_str(), &path, &error), PUBLISHER_INVALID);
	EXPECT_EQ(path, nullptr);
}

TEST(GuiFiles, NativeSelectionsPreserveUtf8AndRejectLinks)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	fs::path file = root / fs::u8path(u8"data/Costume Ω.txt");
	publisher_test::write(file, "asset");
	publisher_error error{};
	char *relative = nullptr;
	ASSERT_EQ(gui_files_relative(root.u8string().c_str(),
		file.u8string().c_str(), &relative, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_STREQ(relative, u8"data/Costume Ω.txt");
	free(relative);
	std::error_code link_error;
	fs::create_symlink(file, root / "data/linked.txt", link_error);
	if (link_error)
		GTEST_SKIP() << "Native links unavailable: " << link_error;
	fs::create_directory_symlink(root / "data", root / "linked-directory");
	for (const fs::path &chosen : {root / "data/linked.txt",
	     root / "linked-directory" / file.filename()}) {
		EXPECT_NE(gui_files_relative(root.u8string().c_str(),
			chosen.u8string().c_str(), &relative, &error),
			PUBLISHER_OK);
		EXPECT_EQ(relative, nullptr);
	}
}

TEST(GuiFiles, AutomaticWorkspaceRejectsOverlapAndLinkedParents)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	fs::create_directories(root);
	publisher_error error{};
	char *path = nullptr;
	EXPECT_NE(gui_files_default_workspace((root / "Documents")
		.u8string().c_str(), root.u8string().c_str(), &path, &error),
		PUBLISHER_OK);
	EXPECT_EQ(path, nullptr);
	EXPECT_FALSE(fs::exists(root / "Documents"));
	fs::path documents = temporary.path / "Documents";
	fs::path outside = temporary.path / "Outside";
	fs::create_directories(documents);
	fs::create_directories(outside);
	std::error_code link_error;
	fs::create_directory_symlink(outside,
		documents / "Publisher Workspaces", link_error);
	if (link_error)
		GTEST_SKIP() << "Native links unavailable: " << link_error;
	EXPECT_NE(gui_files_default_workspace(documents.u8string().c_str(),
		root.u8string().c_str(), &path, &error), PUBLISHER_OK);
	EXPECT_EQ(path, nullptr);
	EXPECT_TRUE(fs::is_empty(outside));
}

TEST(GuiFiles, AutomaticWorkspaceSkipsLinkedCandidateWithoutFollowingIt)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	fs::path documents = temporary.path / "Documents";
	fs::path parent = documents / "Publisher Workspaces";
	fs::path outside = temporary.path / "Outside";
	fs::create_directories(root);
	fs::create_directories(parent);
	fs::create_directories(outside);
	std::error_code link_error;
	fs::create_directory_symlink(outside, parent / "Game", link_error);
	if (link_error)
		GTEST_SKIP() << "Native links unavailable: " << link_error;
	publisher_error error{};
	char *path = nullptr;
	ASSERT_EQ(gui_files_default_workspace(documents.u8string().c_str(),
		root.u8string().c_str(), &path, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(fs::u8path(path), parent / "Game-2");
	EXPECT_FALSE(fs::exists(fs::u8path(path)));
	EXPECT_TRUE(fs::is_empty(outside));
	free(path);
}

TEST(GuiFiles, NativePathHelpersRejectMissingRequiredInputs)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Game";
	publisher_test::write(root / "file.txt", "file");
	std::string source = root.u8string();
	std::string file = (root / "file.txt").u8string();
	std::string documents = (temporary.path / "Documents").u8string();
	publisher_error error{};
	char *path = nullptr;
	EXPECT_EQ(gui_files_relative(source.c_str(), file.c_str(), nullptr,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(gui_files_relative(source.c_str(), nullptr, &path, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(path, nullptr);
	EXPECT_EQ(gui_files_relative(nullptr, file.c_str(), &path, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(path, nullptr);
	EXPECT_EQ(gui_files_default_workspace(documents.c_str(),
		source.c_str(), nullptr, &error), PUBLISHER_INVALID);
	EXPECT_EQ(gui_files_default_workspace(documents.c_str(), nullptr,
		&path, &error), PUBLISHER_INVALID);
	EXPECT_EQ(path, nullptr);
	EXPECT_EQ(gui_files_default_workspace("", source.c_str(), &path,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(path, nullptr);
	EXPECT_NE(std::string(error.message).find("workspace path"),
		std::string::npos);
	EXPECT_FALSE(fs::exists(fs::u8path(documents)));
}

TEST_F(GuiControllerTest, RepositoryInventorySurvivesSessionsAndReordersReadds)
{
	publisher_test::write(source / "Game.exe", "first version");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string first = snapshot->captures[0].version;
	publisher_test::write(source / "Game.exe", "second version");
	snapshot = add({"Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string second = snapshot->captures[1].version;
	ASSERT_EQ(publisher_repository_versions_count(snapshot->inventory), 2u);
	const auto *entries =
		publisher_repository_versions_data(snapshot->inventory);
	EXPECT_STREQ(entries[0].version, second.c_str());
	EXPECT_GT(entries[0].last_added_unix_ms, 0);
	gui_controller_free(&controller);
	ASSERT_EQ(gui_controller_create(&controller, &error), PUBLISHER_OK);
	gui_request request{};
	std::string game = source.u8string();
	std::string path = workspace.u8string();
	request.command = GUI_OPEN;
	request.source = game.c_str();
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->capture_count, 0u);
	ASSERT_EQ(publisher_repository_versions_count(snapshot->inventory), 2u);
	publisher_test::write(source / "Game.exe", "first version");
	snapshot = add({"Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	entries = publisher_repository_versions_data(snapshot->inventory);
	ASSERT_EQ(publisher_repository_versions_count(snapshot->inventory), 2u);
	EXPECT_STREQ(entries[0].version, first.c_str());
	EXPECT_STREQ(entries[1].version, second.c_str());
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	std::string other = (temporary.path /
		"Another installation").u8string();
	fs::create_directories(fs::u8path(other));
	request = {};
	request.command = GUI_SOURCE;
	request.path = other.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->capture_count, 0u);
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 2u);
}

TEST_F(GuiControllerTest, RepositorySwitchKeepsMixedDraftAndSeparateCatalogs)
{
	publisher_test::write(source / "Game.exe", "private executable");
	publisher_test::write(source / "data/public.bin", "public asset");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string game = snapshot->captures[0].version;
	gui_request request{};
	request.command = GUI_SELECT;
	request.name = "game.exe";
	request.version = game.c_str();
	request.kind = PUBLISHER_LOOSE;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	uint64_t revision = snapshot->draft_revision;
	std::string public_root =
		(temporary.path / "Public Files").generic_u8string();
	request = {};
	request.command = GUI_REPOSITORY_ADD;
	request.name = "public";
	request.path = public_root.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->repository,
		repository.generic_u8string().c_str());
	EXPECT_EQ(publisher_repository_connections_count(
		snapshot->repositories),
		2u);
	request.command = GUI_REPOSITORY_USE;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->repository, public_root.c_str());
	EXPECT_EQ(snapshot->capture_count, 0u);
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 0u);
	EXPECT_EQ(snapshot->draft_revision, revision);
	snapshot = add({"data/public.bin"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string asset = snapshot->captures[0].version;
	EXPECT_FALSE(fs::exists(repository / "versions" / (asset + ".json")));
	EXPECT_FALSE(fs::exists(fs::u8path(public_root) / "versions" /
		(game + ".json")));
	request = {};
	request.command = GUI_SELECT;
	request.name = "public.bin";
	request.version = asset.c_str();
	request.kind = PUBLISHER_ASSET;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 2u);
	request = {};
	request.command = GUI_OPEN;
	std::string path = workspace.u8string();
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->repository, public_root.c_str());
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 2u);
	request = {};
	request.command = GUI_REPOSITORY_USE;
	request.name = "default";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const auto *items =
		publisher_repository_versions_data(snapshot->inventory);
	ASSERT_EQ(publisher_repository_versions_count(snapshot->inventory), 1u);
	EXPECT_STREQ(items[0].version, game.c_str());
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 2u);
}

TEST_F(GuiControllerTest, ChangedRepositoryRejectsReviewedCaptureBeforeWrites)
{
	publisher_test::write(source / "Game.exe", "private executable");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string expected = snapshot->repository;
	std::string other =
		(temporary.path / "Public Files").generic_u8string();
	publisher_workspace *opened = nullptr;
	ASSERT_EQ(publisher_workspace_open(workspace.u8string().c_str(),
		&opened, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_repository_add(opened, "public",
		other.c_str(), &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_repository_use(opened, "public", &error),
		PUBLISHER_OK) << error.message;
	publisher_workspace_close(&opened);
	gui_add_request addition = {"Game.exe",
		PUBLISHER_COMPRESSION_AUTO};
	gui_request request{};
	request.command = GUI_ADD;
	request.repository = expected.c_str();
	request.additions = &addition;
	request.addition_count = 1;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_CONFLICT);
	EXPECT_EQ(snapshot->added_count, 0u);
	EXPECT_STREQ(snapshot->repository, other.c_str());
	EXPECT_FALSE(fs::exists(fs::u8path(other) / "versions"));
	EXPECT_TRUE(fs::is_empty(repository / "versions"));
}

TEST_F(GuiControllerTest, LatestOverlayUsesOnlyTheActiveRepository)
{
	publisher_test::write(source / "data/private.bin", "private");
	publisher_test::write(source / "data/shared.bin", "private shared");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/private.bin", "data/shared.bin"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string other =
		(temporary.path / "Public Files").generic_u8string();
	gui_request request{};
	request.command = GUI_REPOSITORY_ADD;
	request.name = "public";
	request.path = other.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	request.command = GUI_REPOSITORY_USE;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	publisher_test::write(source / "data/public.bin", "public");
	publisher_test::write(source / "data/shared.bin", "public shared");
	snapshot = add({"data/public.bin", "data/shared.bin"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string shared = snapshot->captures[1].version;
	request = {};
	request.command = GUI_NEW_DRAFT;
	request.include_latest = 1;
	request.repository = other.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const auto *items = publisher_selections_data(snapshot->selections);
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 2u);
	EXPECT_STREQ(items[0].name, "public.bin");
	EXPECT_STREQ(items[1].name, "shared.bin");
	EXPECT_STREQ(items[1].version, shared.c_str());
}

TEST_F(GuiControllerTest, RepositoryNamesCanChangeWithoutChangingDraftRevision)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	uint64_t revision = snapshot->draft_revision;
	gui_request request{};
	request.command = GUI_REPOSITORY_RENAME;
	request.name = "default";
	request.version = "private";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const auto *items =
		publisher_repository_connections_data(snapshot->repositories);
	ASSERT_EQ(publisher_repository_connections_count(
		snapshot->repositories),
		1u);
	EXPECT_STREQ(items[0].name, "private");
	EXPECT_EQ(items[0].active, 1);
	EXPECT_STREQ(items[0].path, repository.generic_u8string().c_str());
	EXPECT_EQ(snapshot->draft_revision, revision);
	request.command = GUI_REPOSITORY_REMOVE;
	request.name = "private";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->repository, nullptr);
	EXPECT_EQ(snapshot->has_draft, 1);
	EXPECT_EQ(snapshot->draft_revision, revision);
}

TEST_F(GuiControllerTest, InactiveRepositoryCannotOverlapChangedSource)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	fs::path next = temporary.path / "Another Source";
	fs::create_directories(next);
	std::string other = (next / "Published Files").u8string();
	gui_request request{};
	request.command = GUI_REPOSITORY_ADD;
	request.name = "public";
	request.path = other.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string next_source = next.u8string();
	request = {};
	request.command = GUI_SOURCE;
	request.path = next_source.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_STREQ(snapshot->source, source.generic_u8string().c_str());
	EXPECT_STREQ(snapshot->repository,
		repository.generic_u8string().c_str());
	request = {};
	request.command = GUI_REPOSITORY_ADD;
	request.name = "overlap";
	std::string overlap = (source / "Published Files").u8string();
	request.path = overlap.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_INVALID);
	EXPECT_EQ(publisher_repository_connections_count(
		snapshot->repositories),
		2u);
	EXPECT_FALSE(fs::exists(fs::u8path(overlap)));
}

TEST_F(GuiControllerTest, VersionInspectionReadsMetadataWithoutEditingDraft)
{
	publisher_test::write(source / "Game.exe", "game executable");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = snapshot->captures[0].version;
	uint64_t revision = snapshot->draft_revision;
	gui_request request{};
	request.command = GUI_VERSION;
	request.name = "game.exe";
	request.version = version.c_str();
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const auto *info = publisher_version_info(snapshot->inspected_version);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, "game.exe");
	EXPECT_STREQ(info->version, version.c_str());
	EXPECT_STREQ(snapshot->inspected_name, "game.exe");
	EXPECT_STREQ(snapshot->inspected_version_id, version.c_str());
	EXPECT_EQ(info->size, 15u);
	EXPECT_EQ(snapshot->draft_revision, revision);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
}

TEST_F(GuiControllerTest, MissingVersionInspectionRetainsRequestedIdentity)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = publisher_test::empty_fingerprint("external.bin");
	uint64_t revision = snapshot->draft_revision;
	gui_request request{};
	request.command = GUI_VERSION;
	request.name = "external.bin";
	request.version = version.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_NOT_FOUND);
	EXPECT_EQ(snapshot->inspected_version, nullptr);
	EXPECT_STREQ(snapshot->inspected_name, "external.bin");
	EXPECT_STREQ(snapshot->inspected_version_id, version.c_str());
	EXPECT_EQ(snapshot->draft_revision, revision);
	EXPECT_EQ(snapshot->has_draft, 1);
}

TEST_F(GuiControllerTest, CorruptInventoryDoesNotDisableExactDraftEdits)
{
	publisher_test::write(source / "Game.exe", "executable");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = snapshot->captures[0].version;
	publisher_test::write(repository / ".publisher/repository.sqlite3",
		"corrupt inventory");
	gui_request request{};
	request.command = GUI_REFRESH;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->inventory_error.status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(snapshot->inventory, nullptr);
	ASSERT_NE(snapshot->selections, nullptr);
	request.command = GUI_SELECT;
	request.name = "game.exe";
	request.version = version.c_str();
	request.kind = PUBLISHER_LOOSE;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(snapshot->inventory_error.status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 1u);
}

TEST_F(GuiControllerTest, NewEmptyDraftKeepsContextPublishedFilesAndPreferences)
{
	fs::path preferences = temporary.path / "preferences.json";
	std::string preference_path = preferences.u8string();
	gui_controller_free(&controller);
	ASSERT_EQ(gui_controller_create(&controller, &error,
		preference_path.c_str()), PUBLISHER_OK) << error.message;
	publisher_test::write(source / "data/file.txt", "asset");
	publisher_test::write(source / "Game.exe", "executable");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/file.txt", "Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string asset = snapshot->captures[0].version;
	std::string executable = snapshot->captures[1].version;
	gui_selection_request selections[] = {
		{"file.txt", asset.c_str(), PUBLISHER_ASSET,
		 "piggs/custom.hogg"},
		{"game.exe", executable.c_str(), PUBLISHER_LOOSE, nullptr}
	};
	gui_request request{};
	request.command = GUI_SELECT_BATCH;
	request.selections = selections;
	request.selection_count = 2;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	const char *arguments[] = {"--original", ""};
	request = {};
	request.command = GUI_LAUNCH;
	request.name = "game.exe";
	request.items = arguments;
	request.count = 2;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	request = {};
	request.command = GUI_COMMIT;
	request.name = "published";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	uint64_t revision = snapshot->draft_revision;
	fs::path manifest = workspace / "releases/snapshots/published.json";
	std::string published = publisher_test::read(manifest);
	std::string remembered = publisher_test::read(preferences);
	fs::path metadata = repository / "versions" / (asset + ".json");
	std::string descriptor = publisher_test::read(metadata);
	request = {};
	request.command = GUI_NEW_DRAFT;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
	EXPECT_EQ(fs::u8path(snapshot->source), source);
	EXPECT_EQ(fs::u8path(snapshot->repository), repository);
	EXPECT_GT(snapshot->draft_revision, revision);
	EXPECT_EQ(publisher_selections_count(snapshot->selections), 0u);
	EXPECT_EQ(publisher_changes_count(snapshot->changes), 1u);
	EXPECT_EQ(archive_names(snapshot),
		std::vector<std::string>{"piggs/assets.hogg"});
	const auto *launch = publisher_launch_settings_info(snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_EQ(launch->entrypoint, nullptr);
	EXPECT_EQ(launch->run_argument_count, 0u);
	EXPECT_EQ(snapshot->capture_count, 2u);
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 2u);
	ASSERT_EQ(publisher_strings_count(snapshot->releases), 1u);
	EXPECT_STREQ(publisher_strings_data(snapshot->releases)[0],
		"published");
	EXPECT_EQ(publisher_test::read(manifest), published);
	EXPECT_EQ(publisher_test::read(metadata), descriptor);
	EXPECT_EQ(publisher_test::read(preferences), remembered);
	std::string root = repository.u8string();
	const char *roots[] = {root.c_str()};
	publisher_version *retained = nullptr;
	ASSERT_EQ(publisher_read_version(roots, 1, "file.txt", asset.c_str(),
		nullptr, nullptr, &retained, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(publisher_verify_version(roots, 1, retained, nullptr, nullptr,
		&error), PUBLISHER_OK) << error.message;
	publisher_version_free(&retained);
	EXPECT_FALSE(fs::exists(source / ".publisher"));
}

TEST_F(GuiControllerTest, NewImportedDraftKeepsCatalogAndLoadsCompleteBase)
{
	publisher_test::write(source / "data/local.bin", "local");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/local.bin"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string captured = snapshot->captures[0].version;
	std::string asset = publisher_test::empty_fingerprint("external.bin");
	std::string executable = publisher_test::empty_fingerprint(
		"launch.exe");
	publisher_release_entry entries[] = {
		{"external.bin", asset.c_str(), PUBLISHER_ASSET,
		 "piggs/base.hogg"},
		{"launch.exe", executable.c_str(), PUBLISHER_LOOSE, nullptr}
	};
	const char *arguments[] = {"--imported", ""};
	const char *archives[] = {"piggs/base.hogg", "piggs/empty.hogg"};
	publisher_release_info base{};
	base.name = "base";
	base.entries = entries;
	base.entry_count = 2;
	base.archives = archives;
	base.archive_count = 2;
	base.entrypoint = "launch.exe";
	base.run_arguments = arguments;
	base.run_argument_count = 2;
	std::string downloaded = (temporary.path / "downloaded").u8string();
	ASSERT_EQ(publisher_write_release(downloaded.c_str(), &base,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	std::string manifest = (temporary.path /
		"downloaded/snapshots/base.json").u8string();
	uint64_t revision = snapshot->draft_revision;
	gui_request request{};
	request.command = GUI_NEW_DRAFT;
	request.base_file = manifest.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
	EXPECT_EQ(fs::u8path(snapshot->source), source);
	EXPECT_EQ(fs::u8path(snapshot->repository), repository);
	EXPECT_GT(snapshot->draft_revision, revision);
	ASSERT_EQ(snapshot->capture_count, 1u);
	EXPECT_STREQ(snapshot->captures[0].version, captured.c_str());
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 1u);
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 2u);
	const auto *selected = publisher_selections_data(snapshot->selections);
	EXPECT_EQ(asset.substr(0, 64), selected[0].name);
	EXPECT_STREQ(selected[0].version, asset.c_str());
	EXPECT_STREQ(selected[0].archive, "piggs/base.hogg");
	EXPECT_EQ(executable.substr(0, 64), selected[1].name);
	const auto *launch = publisher_launch_settings_info(snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_STREQ(launch->entrypoint, "launch.exe");
	ASSERT_EQ(launch->run_argument_count, 2u);
	EXPECT_STREQ(launch->run_arguments[0], "--imported");
	EXPECT_STREQ(launch->run_arguments[1], "");
	EXPECT_EQ(publisher_changes_count(snapshot->changes), 0u);
	EXPECT_EQ(archive_names(snapshot), (std::vector<std::string>{
		"piggs/base.hogg", "piggs/empty.hogg"}));
	EXPECT_EQ(publisher_strings_count(snapshot->releases), 0u);
}

TEST_F(GuiControllerTest, FailedNewDraftPreservesReferencesAndRevision)
{
	publisher_test::write(source / "Game.exe", "executable");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"Game.exe"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string version = snapshot->captures[0].version;
	gui_request request{};
	request.command = GUI_SELECT;
	request.name = "game.exe";
	request.version = version.c_str();
	request.kind = PUBLISHER_LOOSE;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	request = {};
	request.command = GUI_LAUNCH;
	request.name = "game.exe";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	uint64_t revision = snapshot->draft_revision;
	fs::path invalid = temporary.path / "invalid.json";
	publisher_test::write(invalid, "invalid release");
	std::string filename = invalid.u8string();
	request = {};
	request.command = GUI_NEW_DRAFT;
	request.base_file = filename.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(snapshot->draft_revision, revision);
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
	EXPECT_EQ(fs::u8path(snapshot->source), source);
	EXPECT_EQ(fs::u8path(snapshot->repository), repository);
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 1u);
	EXPECT_STREQ(publisher_selections_data(snapshot->selections)[0].version,
		version.c_str());
	const auto *launch = publisher_launch_settings_info(snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_STREQ(launch->entrypoint, "game.exe");
	EXPECT_EQ(snapshot->capture_count, 1u);
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 1u);
}

TEST_F(GuiControllerTest, NewDraftRequiresAnAlreadyOpenWorkspace)
{
	gui_request request{};
	request.command = GUI_NEW_DRAFT;
	gui_snapshot *snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(snapshot->workspace, nullptr);
	EXPECT_EQ(snapshot->draft_revision, 0u);
	EXPECT_FALSE(fs::exists(workspace));
	EXPECT_FALSE(fs::exists(repository));
}

TEST_F(GuiControllerTest, NewDraftLatestOverlaysCopiedBaseAtomically)
{
	publisher_test::write(source / "data/file.bin", "old asset");
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	snapshot = add({"data/file.bin"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string original = snapshot->captures[0].version;
	publisher_test::write(source / "data/file.bin", "new asset");
	publisher_test::write(source / "data/added.bin", "added asset");
	snapshot = add({"data/file.bin", "data/added.bin"});
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	std::string latest = snapshot->captures[1].version;
	std::string added = snapshot->captures[2].version;
	std::string inherited = publisher_test::empty_fingerprint(
		"external.exe");
	publisher_release_entry entries[] = {
		{"external.exe", inherited.c_str(), PUBLISHER_LOOSE, nullptr},
		{"file.bin", original.c_str(), PUBLISHER_ASSET,
		 "piggs/custom.hogg"}
	};
	const char *arguments[] = {"--inherited"};
	publisher_release_info base{};
	base.name = "downloaded";
	base.entries = entries;
	base.entry_count = 2;
	base.entrypoint = "external.exe";
	base.run_arguments = arguments;
	base.run_argument_count = 1;
	std::string directory = (temporary.path / "downloaded").u8string();
	ASSERT_EQ(publisher_write_release(directory.c_str(), &base,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	std::string manifest = (temporary.path /
		"downloaded/snapshots/downloaded.json").u8string();
	gui_request request{};
	request.command = GUI_NEW_DRAFT;
	request.base_file = manifest.c_str();
	request.include_latest = 1;
	ASSERT_EQ(gui_controller_submit(controller, &request, &error),
		PUBLISHER_OK) << error.message;
	request.include_latest = 0;
	snapshot = wait();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_EQ(fs::u8path(snapshot->workspace), workspace);
	EXPECT_EQ(fs::u8path(snapshot->source), source);
	EXPECT_EQ(fs::u8path(snapshot->repository), repository);
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 3u);
	const auto *selected = publisher_selections_data(snapshot->selections);
	EXPECT_EQ(latest.substr(0, 64), selected[0].name);
	EXPECT_STREQ(selected[0].version, latest.c_str());
	EXPECT_STREQ(selected[0].archive, "piggs/custom.hogg");
	EXPECT_EQ(inherited.substr(0, 64), selected[1].name);
	EXPECT_STREQ(selected[1].version, inherited.c_str());
	EXPECT_STREQ(selected[2].name, "added.bin");
	EXPECT_STREQ(selected[2].version, added.c_str());
	ASSERT_EQ(publisher_changes_count(snapshot->changes), 2u);
	const auto *changes = publisher_changes_data(snapshot->changes);
	EXPECT_EQ(latest.substr(0, 64), changes[0].name);
	EXPECT_EQ(changes[0].kind, PUBLISHER_MODIFIED);
	EXPECT_STREQ(changes[0].before_version, original.c_str());
	EXPECT_STREQ(changes[0].after_version, latest.c_str());
	EXPECT_STREQ(changes[1].name, "added.bin");
	EXPECT_EQ(changes[1].kind, PUBLISHER_ADDED);
	EXPECT_STREQ(changes[1].after_version, added.c_str());
	const auto *launch = publisher_launch_settings_info(snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_STREQ(launch->entrypoint, "external.exe");
	ASSERT_EQ(launch->run_argument_count, 1u);
	EXPECT_STREQ(launch->run_arguments[0], "--inherited");
	EXPECT_EQ(snapshot->capture_count, 3u);
	EXPECT_EQ(publisher_repository_versions_count(snapshot->inventory), 3u);
	EXPECT_STREQ(snapshot->default_base, "");
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_EQ(publisher_selections_count(snapshot->selections), 2u);
	selected = publisher_selections_data(snapshot->selections);
	EXPECT_STREQ(selected[0].version, original.c_str());
	EXPECT_EQ(publisher_changes_count(snapshot->changes), 0u);
}

TEST_F(GuiControllerTest, NewDraftDefaultPrefersCompletedChoiceAcrossRestart)
{
	gui_snapshot *snapshot = setup();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	ASSERT_STREQ(snapshot->default_base, "");
	std::string releases = (workspace / "releases").u8string();
	publisher_release_info published{};
	for (const char *name : {"a-first", "z-last"}) {
		published.name = name;
		ASSERT_EQ(publisher_write_release(releases.c_str(), &published,
			nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
	}
	fs::path first = workspace / "releases/snapshots/a-first.json";
	fs::path last = workspace / "releases/snapshots/z-last.json";
	auto now = fs::file_time_type::clock::now();
	fs::last_write_time(first, now - std::chrono::seconds(2));
	fs::last_write_time(last, now);
	gui_request request{};
	request.command = GUI_REFRESH;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->default_base, "z-last");
	fs::last_write_time(first, now + std::chrono::seconds(2));
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->default_base, "a-first");
	request.command = GUI_COMMIT;
	request.name = "completed";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->default_base, "completed");
	request = {};
	request.command = GUI_NEW_DRAFT;
	request.base_file = "a-first";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->default_base, "completed");
	uint64_t revision = snapshot->draft_revision;
	request.base_file = "missing-release";
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	EXPECT_NE(snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(snapshot->draft_revision, revision);
	EXPECT_STREQ(snapshot->default_base, "completed");
	request.base_file = nullptr;
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->default_base, "completed");
	gui_controller_free(&controller);
	ASSERT_EQ(gui_controller_create(&controller, &error), PUBLISHER_OK)
		<< error.message;
	std::string game = source.u8string();
	std::string path = workspace.u8string();
	request = {};
	request.command = GUI_OPEN;
	request.source = game.c_str();
	request.path = path.c_str();
	snapshot = run(request);
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(snapshot->status, PUBLISHER_OK) << snapshot->error.message;
	EXPECT_STREQ(snapshot->default_base, "completed");
	EXPECT_EQ(publisher_strings_count(snapshot->releases), 3u);
}

TEST_F(GuiControllerTest, NewDraftRejectsInvalidLatestOptionBeforeSubmission)
{
	gui_request request{};
	request.command = GUI_NEW_DRAFT;
	for (int invalid : {-1, 2}) {
		request.include_latest = invalid;
		EXPECT_EQ(gui_controller_submit(controller, &request, &error),
			PUBLISHER_INVALID);
	}
	EXPECT_FALSE(gui_controller_busy(controller));
	EXPECT_FALSE(fs::exists(workspace));
}
