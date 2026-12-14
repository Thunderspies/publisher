#include "../support.hpp"
#include "../fingerprint_support.hpp"
#include "../../src/workspace.h"
#include "../../src/pack_authoring.hpp"
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <cstring>
#include <map>
#include <vector>

namespace fs = std::filesystem;

namespace {

class GuiWorkspaceReset : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Workspace";
	fs::path repository = temporary.path / "Shared Files";
	fs::path manifest = temporary.path / "Downloads/base.snapshot";
	publisher_workspace *workspace = nullptr;
	publisher_error error{};
	std::string base_asset = publisher_test::empty_fingerprint("new.bin");
	std::string base_game = publisher_test::empty_fingerprint("base.exe");

	void SetUp() override
	{
		std::string files = repository.u8string();
		publisher_init_options options{};
		options.file_repository = files.c_str();
		ASSERT_EQ(publisher_workspace_init(root.u8string().c_str(),
			&options, nullptr, nullptr, &workspace, &error),
			PUBLISHER_OK) << error.message;
		ASSERT_NO_FATAL_FAILURE(select("old.bin", capture("old.bin",
			"original", PUBLISHER_ASSET), "piggs/old.hogg"));
		ASSERT_NO_FATAL_FAILURE(select("game.exe", capture("game.exe",
			"game", PUBLISHER_LOOSE), nullptr, PUBLISHER_LOOSE));
		const char *arguments[] = {"published"};
		ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe",
			arguments, 1, &error), PUBLISHER_OK) << error.message;
		publisher_release *published = nullptr;
		ASSERT_EQ(publisher_workspace_commit(workspace, "published",
			nullptr, nullptr, &published, &error), PUBLISHER_OK)
			<< error.message;
		publisher_release_free(&published);
		ASSERT_EQ(publisher_workspace_channel_set(workspace, "stable",
			"published", &error), PUBLISHER_OK) << error.message;
		ASSERT_NO_FATAL_FAILURE(select("old.bin", capture("old.bin",
			"replacement", PUBLISHER_ASSET), "piggs/changed.hogg"));
		ASSERT_NO_FATAL_FAILURE(select("removed.bin",
			publisher_test::empty_fingerprint("removed.bin"),
			"piggs/empty-old.hogg"));
		ASSERT_EQ(publisher_workspace_remove(workspace, "removed.bin",
			&error), PUBLISHER_OK) << error.message;
		const char *dirty_arguments[] = {"", "dirty settings"};
		ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe",
			dirty_arguments, 2, &error), PUBLISHER_OK)
			<< error.message;
		publisher_release_entry entries[] = {
			{"new.bin", base_asset.c_str(), PUBLISHER_ASSET,
			 "piggs/base.hogg"},
			{"base.exe", base_game.c_str(), PUBLISHER_LOOSE,
			 nullptr}
		};
		const char *archives[] = {
			"piggs/base.hogg", "piggs/empty.hogg"};
		const char *base_arguments[] = {"", "-project", "Base Mod"};
		publisher_release_info info{};
		info.name = "downloaded";
		info.entries = entries;
		info.entry_count = 2;
		info.archives = archives;
		info.archive_count = 2;
		info.entrypoint = "base.exe";
		info.run_arguments = base_arguments;
		info.run_argument_count = 3;
		publisher_buffer *bytes = nullptr;
		ASSERT_EQ(publisher_release_encode(&info, &bytes, &error),
			PUBLISHER_OK) << error.message;
		publisher_test::write(manifest,
			std::string((const char *)publisher_buffer_data(bytes),
				publisher_buffer_size(bytes)));
		publisher_buffer_free(&bytes);
	}

	void TearDown() override
	{
		publisher_workspace_close(&workspace);
	}

	std::string capture(const char *name, const char *content,
		publisher_file_kind kind)
	{
		fs::path source = temporary.path / "Source" / name;
		publisher_test::write(source, content);
		publisher_version *version = nullptr;
		publisher_header_recipe recipe{PUBLISHER_HEADER_NONE, 0, 0};
		std::string files = repository.u8string();
		EXPECT_EQ(publisher_capture_version(files.c_str(),
			source.u8string().c_str(), name, &recipe,
			PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr, &version,
			&error), PUBLISHER_OK) << error.message;
		std::string identity = version
			? publisher_version_info(version)->version : "";
		publisher_version_free(&version);
		return identity;
	}

	void select(const char *name, const std::string &version,
		const char *archive, publisher_file_kind kind = PUBLISHER_ASSET)
	{
		publisher_select_options options{kind, archive};
		ASSERT_EQ(publisher_workspace_select(workspace, name,
			version.c_str(), &options, nullptr, nullptr, &error),
			PUBLISHER_OK) << error.message;
	}

	void sql(const char *query)
	{
		sqlite3 *database = nullptr;
		ASSERT_EQ(sqlite3_open((root / ".publisher/state.sqlite3")
			.u8string().c_str(), &database), SQLITE_OK);
		EXPECT_EQ(sqlite3_exec(database, query, nullptr, nullptr,
			nullptr),
			SQLITE_OK) << sqlite3_errmsg(database);
		sqlite3_close(database);
	}

	std::vector<std::string> draft_state()
	{
		sqlite3 *database = nullptr;
		EXPECT_EQ(sqlite3_open((root / ".publisher/state.sqlite3")
			.u8string().c_str(), &database), SQLITE_OK);
		std::vector<std::string> rows;
		auto collect = [](void *state, int, char **values, char **) {
			static_cast<std::vector<std::string> *>(state)
				->push_back(values[0]);
			return 0;
		};
		const char *query =
			"SELECT 'w|'||name||'|'||version||'|'||kind||'|'||"
			"coalesce(archive,'') FROM working UNION ALL "
			"SELECT 'b|'||name||'|'||version||'|'||kind||'|'||"
			"coalesce(archive,'') FROM baseline UNION ALL "
			"SELECT 'e|'||name FROM edited UNION ALL "
			"SELECT 's|'||key||'|'||value FROM settings ORDER BY 1";
		EXPECT_EQ(sqlite3_exec(database, query, collect, &rows,
			nullptr),
			SQLITE_OK) << sqlite3_errmsg(database);
		sqlite3_close(database);
		return rows;
	}

	std::map<std::string, std::string> public_state()
	{
		std::map<std::string, std::string> files;
		for (const auto &directory : {root / "releases", repository}) {
			for (const auto &entry :
			     fs::recursive_directory_iterator(directory)) {
				if (!entry.is_regular_file())
					continue;
				files[entry.path().u8string()] =
					publisher_test::read(entry.path());
			}
		}
		return files;
	}

	void clean_baseline()
	{
		publisher_changes *changes = nullptr;
		ASSERT_EQ(publisher_workspace_status(workspace, nullptr,
			nullptr, &changes, &error), PUBLISHER_OK)
			<< error.message;
		EXPECT_EQ(publisher_changes_count(changes), 0u);
		publisher_changes_free(&changes);
	}

	void reopen()
	{
		publisher_workspace_close(&workspace);
		ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(),
			&workspace, &error), PUBLISHER_OK) << error.message;
		EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
			repository);
	}

	std::string default_base(const char *fallback = nullptr)
	{
		char *chosen = nullptr;
		EXPECT_EQ(px_workspace_default_base(workspace, fallback,
			&chosen, &error), PUBLISHER_OK) << error.message;
		std::string result = chosen ? chosen : "<missing result>";
		free(chosen);
		return result;
	}

	void local_release(const char *name)
	{
		publisher_release_info info{};
		info.name = name;
		ASSERT_EQ(publisher_write_release(
			(root / "releases").u8string().c_str(), &info,
			nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
	}
};

TEST_F(GuiWorkspaceReset, EmptyDraftClearsAllPrivateStateAndSurvivesReopen)
{
	auto files = public_state();
	ASSERT_EQ(px_workspace_reset(workspace, nullptr, nullptr, nullptr,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(reopen());
	ASSERT_NO_FATAL_FAILURE(clean_baseline());
	EXPECT_EQ(public_state(), files);
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_selections_count(selected), 0u);
	publisher_selections_free(&selected);
	publisher_launch_settings *settings = nullptr;
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &settings,
		&error), PUBLISHER_OK) << error.message;
	const auto *launch = publisher_launch_settings_info(settings);
	ASSERT_NE(launch, nullptr);
	EXPECT_EQ(launch->entrypoint, nullptr);
	EXPECT_EQ(launch->run_argument_count, 0u);
	publisher_launch_settings_free(&settings);
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_workspace_commit(workspace, "empty", nullptr,
		nullptr, &release, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_release_info_get(release)->archive_count, 0u);
	EXPECT_EQ(publisher_release_info_get(release)->entry_count, 0u);
	publisher_release_free(&release);
}

TEST_F(GuiWorkspaceReset, BaseReplacesCompleteDraftWithoutAcquiringObjects)
{
	auto files = public_state();
	ASSERT_EQ(px_workspace_reset(workspace, manifest.u8string().c_str(),
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(public_state(), files);
	fs::remove_all(manifest.parent_path());
	fs::remove_all(temporary.path / "Source");
	ASSERT_NO_FATAL_FAILURE(reopen());
	ASSERT_NO_FATAL_FAILURE(clean_baseline());
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_workspace_commit(workspace, "derived", nullptr,
		nullptr, &release, &error), PUBLISHER_OK) << error.message;
	const auto *info = publisher_release_info_get(release);
	ASSERT_NE(info, nullptr);
	ASSERT_EQ(info->entry_count, 2u);
	EXPECT_EQ(base_asset.substr(0, 64), info->entries[0].name);
	EXPECT_STREQ(info->entries[0].version, base_asset.c_str());
	EXPECT_EQ(info->entries[0].kind, PUBLISHER_ASSET);
	EXPECT_STREQ(info->entries[0].archive, "piggs/base.hogg");
	EXPECT_EQ(base_game.substr(0, 64), info->entries[1].name);
	EXPECT_STREQ(info->entries[1].version, base_game.c_str());
	EXPECT_EQ(info->entries[1].kind, PUBLISHER_LOOSE);
	EXPECT_EQ(info->entries[1].archive, nullptr);
	ASSERT_EQ(info->archive_count, 2u);
	EXPECT_STREQ(info->archives[1], "piggs/empty.hogg");
	EXPECT_STREQ(info->entrypoint, "base.exe");
	ASSERT_EQ(info->run_argument_count, 3u);
	EXPECT_STREQ(info->run_arguments[0], "");
	EXPECT_STREQ(info->run_arguments[1], "-project");
	EXPECT_STREQ(info->run_arguments[2], "Base Mod");
	publisher_release_free(&release);
}

TEST_F(GuiWorkspaceReset, InvalidBasesPreserveDraftBaselineAndPublicStorage)
{
	auto before = draft_state();
	auto files = public_state();
	fs::path malformed = temporary.path / "malformed.json";
	fs::path channel = temporary.path / "channel.json";
	publisher_test::write(malformed, "not json");
	publisher_test::write(channel,
		"{\"schema\":\"publisher.channel/1\","
		"\"release\":\"published\"}");
	struct invalid_input {
		std::string path;
		publisher_status status;
	} cases[] = {
		{"", PUBLISHER_INVALID},
		{"https://example.invalid/base.json", PUBLISHER_INVALID},
		{(temporary.path / "absent.json").u8string(),
		 PUBLISHER_NOT_FOUND},
		{malformed.u8string(), PUBLISHER_INTEGRITY},
		{channel.u8string(), PUBLISHER_UNSUPPORTED}
	};
	for (const auto &input : cases) {
		SCOPED_TRACE(input.path);
		EXPECT_EQ(px_workspace_reset(workspace, input.path.c_str(),
			nullptr, nullptr, &error), input.status)
			<< error.message;
		EXPECT_EQ(draft_state(), before);
		EXPECT_EQ(public_state(), files);
	}
}

TEST_F(GuiWorkspaceReset, CancellationRollsBackEarlyImportAndFinalSettings)
{
	auto before = draft_state();
	auto files = public_state();
	struct cancellation {
		publisher_workspace *workspace;
		int phase;
		bool called;
	};
	auto cancel = [](const publisher_progress *event, void *opaque) {
		auto *state = static_cast<cancellation *>(opaque);
		publisher_changes *changes = nullptr;
		EXPECT_EQ(publisher_workspace_status(state->workspace, nullptr,
			nullptr, &changes, nullptr), PUBLISHER_BUSY);
		EXPECT_EQ(changes, nullptr);
		EXPECT_EQ(px_workspace_reset(state->workspace, nullptr, nullptr,
			nullptr, nullptr), PUBLISHER_BUSY);
		const char *phases[] = {
			"", "transfer", "initialize", "reset draft"};
		bool matching = !strcmp(event->phase, phases[state->phase]);
		bool stop = state->phase == 0 || (matching &&
			(state->phase != 3 || event->completed == 1));
		state->called |= stop;
		return stop ? 0 : 1;
	};
	for (int phase = 0; phase < 4; ++phase) {
		SCOPED_TRACE(phase);
		cancellation state{workspace, phase, false};
		EXPECT_EQ(px_workspace_reset(workspace,
			manifest.u8string().c_str(), cancel, &state, &error),
			PUBLISHER_CANCELLED) << error.message;
		EXPECT_TRUE(state.called);
		EXPECT_EQ(draft_state(), before);
		EXPECT_EQ(public_state(), files);
	}
}

TEST_F(GuiWorkspaceReset, DatabaseFailureRollsBackReplacementAndRemainsUsable)
{
	auto before = draft_state();
	auto files = public_state();
	ASSERT_NO_FATAL_FAILURE(sql(
		"CREATE TRIGGER reject_launch BEFORE UPDATE ON settings "
		"WHEN NEW.key='arguments' BEGIN "
		"SELECT RAISE(ABORT,'test reset failure'); END"));
	EXPECT_EQ(px_workspace_reset(workspace, manifest.u8string().c_str(),
		nullptr, nullptr, &error), PUBLISHER_IO) << error.message;
	EXPECT_EQ(draft_state(), before);
	EXPECT_EQ(public_state(), files);
	ASSERT_NO_FATAL_FAILURE(sql("DROP TRIGGER reject_launch"));
	ASSERT_EQ(px_workspace_reset(workspace, manifest.u8string().c_str(),
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(clean_baseline());
}

TEST(GuiWorkspaceResetInput, MissingWorkspaceIsInvalid)
{
	publisher_error error{};
	EXPECT_EQ(px_workspace_reset(nullptr, nullptr, nullptr, nullptr,
		&error),
		PUBLISHER_INVALID);
}

TEST_F(GuiWorkspaceReset, WizardOverlaysNewestAdditionsOnCopiedBaseline)
{
	std::string first = capture("new.bin", "first", PUBLISHER_ASSET);
	capture("new.bin", "second", PUBLISHER_ASSET);
	EXPECT_EQ(capture("new.bin", "first", PUBLISHER_ASSET), first);
	auto files = public_state();
	ASSERT_EQ(px_workspace_create_draft(workspace,
		manifest.u8string().c_str(), 1, nullptr, nullptr, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(public_state(), files);
	publisher_changes *changes = nullptr;
	ASSERT_EQ(publisher_workspace_status(workspace, nullptr, nullptr,
		&changes, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_changes_count(changes), 3u);
	const auto *edits = publisher_changes_data(changes);
	EXPECT_EQ(base_asset.substr(0, 64), edits[0].name);
	EXPECT_EQ(edits[0].kind, PUBLISHER_MODIFIED);
	EXPECT_STREQ(edits[0].before_version, base_asset.c_str());
	EXPECT_STREQ(edits[0].after_version, first.c_str());
	EXPECT_STREQ(edits[1].name, "game.exe");
	EXPECT_EQ(edits[1].kind, PUBLISHER_ADDED);
	EXPECT_STREQ(edits[2].name, "old.bin");
	publisher_changes_free(&changes);
	ASSERT_NO_FATAL_FAILURE(reopen());
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_workspace_commit(workspace, "overlaid", nullptr,
		nullptr, &release, &error), PUBLISHER_OK) << error.message;
	const auto *info = publisher_release_info_get(release);
	ASSERT_EQ(info->entry_count, 4u);
	EXPECT_STREQ(info->entries[0].archive, "piggs/assets.hogg");
	EXPECT_EQ(info->entries[1].kind, PUBLISHER_ASSET);
	EXPECT_STREQ(info->entries[1].archive, "piggs/assets.hogg");
	EXPECT_STREQ(info->entries[2].version, first.c_str());
	EXPECT_STREQ(info->entries[2].archive, "piggs/base.hogg");
	EXPECT_STREQ(info->entries[3].version, base_game.c_str());
	EXPECT_EQ(info->entries[3].archive, nullptr);
	ASSERT_EQ(info->archive_count, 3u);
	EXPECT_STREQ(info->archives[2], "piggs/empty.hogg");
	EXPECT_STREQ(info->entrypoint, "base.exe");
	ASSERT_EQ(info->run_argument_count, 3u);
	EXPECT_STREQ(info->run_arguments[0], "");
	EXPECT_STREQ(info->run_arguments[2], "Base Mod");
	publisher_release_free(&release);
}

TEST_F(GuiWorkspaceReset, WizardResolvesWorkspaceNamesBeforeNativePaths)
{
	ASSERT_EQ(px_workspace_create_draft(workspace, "published", 0,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(clean_baseline());
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_selections_count(selected), 2u);
	EXPECT_STREQ(publisher_selections_data(selected)[1].archive,
		"piggs/old.hogg");
	publisher_selections_free(&selected);
	auto before = draft_state();
	for (const char *base : {"stable", "not-published",
	     "ftp://example.invalid/base.json"}) {
		EXPECT_NE(px_workspace_create_draft(workspace, base, 0,
			nullptr, nullptr, &error), PUBLISHER_OK);
		EXPECT_EQ(draft_state(), before);
	}
	EXPECT_EQ(px_workspace_create_draft(workspace, nullptr, 2,
		nullptr, nullptr, &error), PUBLISHER_INVALID);
	EXPECT_EQ(draft_state(), before);
}

TEST_F(GuiWorkspaceReset, MissingCatalogIsEmptyButCorruptionBlocksOnlyLatest)
{
	fs::path catalog = repository / ".publisher/repository.sqlite3";
	ASSERT_TRUE(fs::remove(catalog));
	ASSERT_EQ(px_workspace_create_draft(workspace, "published", 1,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(clean_baseline());
	EXPECT_FALSE(fs::exists(catalog));
	publisher_test::write(catalog, "invalid catalog");
	auto before = draft_state();
	EXPECT_EQ(px_workspace_create_draft(workspace, nullptr, 1,
		nullptr, nullptr, &error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(draft_state(), before);
	ASSERT_EQ(px_workspace_create_draft(workspace,
		manifest.u8string().c_str(), 0, nullptr, nullptr, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(clean_baseline());
}

TEST_F(GuiWorkspaceReset, LatestWithoutBaseStartsFromAnEmptyBaseline)
{
	ASSERT_EQ(px_workspace_create_draft(workspace, "", 1, nullptr, nullptr,
		&error), PUBLISHER_OK) << error.message;
	publisher_changes *changes = nullptr;
	ASSERT_EQ(publisher_workspace_status(workspace, nullptr, nullptr,
		&changes, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_changes_count(changes), 2u);
	for (size_t i = 0; i < publisher_changes_count(changes); ++i)
		EXPECT_EQ(publisher_changes_data(changes)[i].kind,
			PUBLISHER_ADDED);
	publisher_changes_free(&changes);
	ASSERT_EQ(px_workspace_create_draft(workspace, nullptr, 0, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_status(workspace, nullptr, nullptr,
		&changes, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_changes_count(changes), 1u);
	EXPECT_STREQ(publisher_changes_data(changes)[0].name,
		"(archive layout)");
	publisher_changes_free(&changes);
	bool empty_baseline_archives = false;
	for (const auto &row : draft_state()) {
		EXPECT_NE(row.rfind("w|", 0), 0u);
		EXPECT_NE(row.rfind("b|", 0), 0u);
		empty_baseline_archives |= row == "s|baseline_archives|[]";
	}
	EXPECT_TRUE(empty_baseline_archives);
}

TEST_F(GuiWorkspaceReset, LatestPreservesTheCopiedEntrypointPlacement)
{
	auto latest = capture("base.exe", "asset metadata", PUBLISHER_ASSET);
	auto files = public_state();
	ASSERT_EQ(px_workspace_create_draft(workspace,
		manifest.u8string().c_str(), 1, nullptr, nullptr, &error),
		PUBLISHER_OK) << error.message;
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK) << error.message;
	const auto *items = publisher_selections_data(selected);
	const publisher_selection *entry = nullptr;
	for (size_t i = 0; i < publisher_selections_count(selected); ++i)
		if (latest == items[i].version)
			entry = items + i;
	ASSERT_NE(entry, nullptr);
	EXPECT_EQ(latest.substr(0, 64), entry->name);
	EXPECT_EQ(entry->kind, PUBLISHER_LOOSE);
	publisher_selections_free(&selected);
	publisher_launch_settings *launch = nullptr;
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &launch,
		&error), PUBLISHER_OK);
	EXPECT_STREQ(publisher_launch_settings_info(launch)->entrypoint,
		"base.exe");
	publisher_launch_settings_free(&launch);
	EXPECT_EQ(public_state(), files);
}

TEST_F(GuiWorkspaceReset, OverlayCancellationRollsBackTheEntireReplacement)
{
	auto before = draft_state();
	auto files = public_state();
	bool called = false;
	auto cancel = [](const publisher_progress *event, void *state) {
		if (strcmp(event->phase, "select") ||
			strcmp(event->path, "old.bin"))
			return 1;
		*static_cast<bool *>(state) = true;
		return 0;
	};
	EXPECT_EQ(px_workspace_create_draft(workspace,
		manifest.u8string().c_str(), 1, cancel, &called, &error),
		PUBLISHER_CANCELLED) << error.message;
	EXPECT_TRUE(called);
	EXPECT_EQ(draft_state(), before);
	EXPECT_EQ(public_state(), files);
}

TEST_F(GuiWorkspaceReset, CorruptLatestMetadataRollsBackEarlierOverlayRows)
{
	std::string version = capture("old.bin", "latest", PUBLISHER_ASSET);
	publisher_test::write(repository / "versions" / (version + ".json"),
		"invalid descriptor");
	auto before = draft_state();
	auto files = public_state();
	EXPECT_EQ(px_workspace_create_draft(workspace, "published", 1,
		nullptr, nullptr, &error), PUBLISHER_INTEGRITY)
		<< error.message;
	EXPECT_EQ(draft_state(), before);
	EXPECT_EQ(public_state(), files);
}

TEST_F(GuiWorkspaceReset, LatestUsesOneCatalogSnapshotBeforeReplacement)
{
	fs::path source = temporary.path / "Source/late.bin";
	publisher_test::write(source, "added during the overlay");
	struct concurrent_addition {
		std::string repository;
		std::string source;
		bool called;
	} state{repository.u8string(), source.u8string(), false};
	auto add_later = [](const publisher_progress *event, void *opaque) {
		auto *state = static_cast<concurrent_addition *>(opaque);
		if (state->called || strcmp(event->phase, "select"))
			return 1;
		state->called = true;
		publisher_version *version = nullptr;
		publisher_header_recipe recipe{PUBLISHER_HEADER_NONE, 0, 0};
		EXPECT_EQ(publisher_capture_version(state->repository.c_str(),
			state->source.c_str(), "late.bin",
			&recipe, PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr,
			&version, nullptr), PUBLISHER_OK);
		publisher_version_free(&version);
		return 1;
	};
	ASSERT_EQ(px_workspace_create_draft(workspace, "published", 1,
		add_later, &state, &error), PUBLISHER_OK) << error.message;
	EXPECT_TRUE(state.called);
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_selections_count(selected), 2u);
	publisher_selections_free(&selected);
	publisher_repository_versions *catalog = nullptr;
	ASSERT_EQ(publisher_list_versions(repository.u8string().c_str(),
		&catalog, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_repository_versions_count(catalog), 4u);
	publisher_repository_versions_free(&catalog);
}

TEST_F(GuiWorkspaceReset, DefaultsPreferRecordedCompletionAndPreserveItOnReset)
{
	ASSERT_NO_FATAL_FAILURE(local_release("newer-file"));
	auto now = fs::file_time_type::clock::now();
	fs::last_write_time(root / "releases/snapshots/newer-file.json",
		now + std::chrono::hours(1));
	EXPECT_EQ(default_base("compiled"), "published");
	ASSERT_EQ(px_workspace_reset(workspace, nullptr, nullptr, nullptr,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(default_base("compiled"), "published");
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_workspace_commit(workspace, "completed", nullptr,
		nullptr, &release, &error), PUBLISHER_OK) << error.message;
	publisher_release_free(&release);
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(default_base("compiled"), "completed");
}

TEST_F(GuiWorkspaceReset, UntrackedDefaultsUseNativeMtimeThenAscendingName)
{
	ASSERT_NO_FATAL_FAILURE(sql(
		"DELETE FROM settings WHERE key='last_completed_release'"));
	ASSERT_NO_FATAL_FAILURE(local_release("alpha"));
	ASSERT_NO_FATAL_FAILURE(local_release("zeta"));
	auto now = fs::file_time_type::clock::now();
	fs::last_write_time(root / "releases/snapshots/published.json",
		now - std::chrono::hours(2));
	for (const char *name : {"alpha.json", "zeta.json"})
		fs::last_write_time(root / "releases/snapshots" / name, now);
	EXPECT_EQ(default_base("compiled"), "alpha");
	fs::last_write_time(root / "releases/snapshots/zeta.json",
		now + std::chrono::hours(1));
	EXPECT_EQ(default_base("compiled"), "zeta");
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(default_base("compiled"), "zeta");
}

TEST_F(GuiWorkspaceReset, MissingRecordedReleaseFallsBackToConfiguredOrEmpty)
{
	fs::remove_all(root / "releases/snapshots");
	EXPECT_EQ(default_base("compiled"), "compiled");
	EXPECT_EQ(default_base(manifest.u8string().c_str()),
		manifest.u8string());
	EXPECT_EQ(default_base(), "");
	char *chosen = nullptr;
	std::string huge(65536u, 'x');
	EXPECT_EQ(px_workspace_default_base(workspace, huge.c_str(), &chosen,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(chosen, nullptr);
	EXPECT_EQ(px_workspace_default_base(workspace, "https://invalid/base",
		&chosen, &error), PUBLISHER_INVALID);
	EXPECT_EQ(chosen, nullptr);
}

TEST_F(GuiWorkspaceReset, FailedCommitDoesNotAdvanceRecordedCompletion)
{
	ASSERT_NO_FATAL_FAILURE(sql(
		"CREATE TRIGGER reject_completion BEFORE UPDATE ON settings "
		"WHEN NEW.key='last_completed_release' BEGIN "
		"SELECT RAISE(ABORT,'completion failure'); END"));
	auto before = draft_state();
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_workspace_commit(workspace, "incomplete", nullptr,
		nullptr, &release, &error), PUBLISHER_IO);
	EXPECT_EQ(release, nullptr);
	EXPECT_TRUE(fs::exists(root / "releases/snapshots/incomplete.json"));
	EXPECT_EQ(draft_state(), before);
	EXPECT_EQ(default_base(), "published");
}

class GuiWorkspaceDeferred : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "Deferred Workspace";
	publisher_workspace *workspace = nullptr;
	publisher_error error{};

	void SetUp() override
	{
		ASSERT_EQ(px_workspace_init_deferred(root.u8string().c_str(),
			nullptr, nullptr, &workspace, &error), PUBLISHER_OK)
			<< error.message;
	}

	void TearDown() override
	{
		publisher_workspace_close(&workspace);
	}

	void add_loose_repository(const char *name)
	{
		auto path = root / "files" / name;
		fs::create_directories(path / "objects");
		fs::create_directories(path / "versions");
		ASSERT_EQ(publisher_workspace_repository_add(workspace, name,
			path.u8string().c_str(), &error), PUBLISHER_OK)
			<< error.message;
		ASSERT_EQ(publisher_workspace_repository_use(workspace, name,
			&error), PUBLISHER_OK) << error.message;
	}

	int present()
	{
		int result = 0;
		EXPECT_EQ(px_workspace_has_draft(workspace, &result, &error),
			PUBLISHER_OK) << error.message;
		return result;
	}

	void reopen()
	{
		publisher_workspace_close(&workspace);
		ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(),
			&workspace, &error), PUBLISHER_OK) << error.message;
	}

	void sql(const char *query)
	{
		sqlite3 *db = nullptr;
		ASSERT_EQ(sqlite3_open((root / ".publisher/state.sqlite3")
			.u8string().c_str(), &db), SQLITE_OK);
		EXPECT_EQ(sqlite3_exec(db, query, nullptr, nullptr, nullptr),
			SQLITE_OK) << sqlite3_errmsg(db);
		sqlite3_close(db);
	}
};

TEST_F(GuiWorkspaceDeferred, StartsWithoutRepositoriesOrDraftAndReopens)
{
	EXPECT_EQ(present(), 0);
	EXPECT_EQ(publisher_workspace_repository(workspace), nullptr);
	EXPECT_FALSE(fs::exists(root / "files"));
	EXPECT_TRUE(fs::is_directory(root / "releases/snapshots"));
	publisher_repository_connections *connections = nullptr;
	ASSERT_EQ(publisher_workspace_repositories(workspace, &connections,
		&error), PUBLISHER_OK);
	EXPECT_EQ(publisher_repository_connections_count(connections), 0u);
	publisher_repository_connections_free(&connections);
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(present(), 0);
	EXPECT_EQ(publisher_workspace_repository(workspace), nullptr);
	EXPECT_FALSE(fs::exists(root / "files"));
}

TEST_F(GuiWorkspaceDeferred, ExplicitEmptyDraftIsPersistent)
{
	ASSERT_EQ(px_workspace_create_draft(workspace, nullptr, 0, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(present(), 1);
	int empty = 0;
	ASSERT_EQ(px_workspace_draft_empty(workspace, &empty, &error),
		PUBLISHER_OK);
	EXPECT_EQ(empty, 0);
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(present(), 1);
}

TEST_F(GuiWorkspaceDeferred, EmptyCreationSeedsOneHoggAboveAnEmptyBaseline)
{
	ASSERT_EQ(px_workspace_create_draft(workspace, nullptr, 0, nullptr,
		nullptr, &error), PUBLISHER_OK);
	publisher_release *draft = nullptr;
	publisher_changes *changes = nullptr;
	char token[65]{};
	ASSERT_EQ(px_workspace_review(workspace, nullptr, nullptr, &draft,
		&changes, token, &error), PUBLISHER_OK);
	const auto *info = publisher_release_info_get(draft);
	ASSERT_EQ(info->archive_count, 1u);
	EXPECT_STREQ(info->archives[0], "piggs/assets.hogg");
	EXPECT_EQ(info->entry_count, 0u);
	EXPECT_EQ(publisher_changes_count(changes), 1u);
	EXPECT_STREQ(publisher_changes_data(changes)[0].name,
		"(archive layout)");
	publisher_release_free(&draft);
	publisher_changes_free(&changes);
}

TEST_F(GuiWorkspaceDeferred, LayoutOwnsEmptyDraftGroups)
{
	ASSERT_EQ(px_workspace_create_draft(workspace, nullptr, 0, nullptr,
		nullptr, &error), PUBLISHER_OK);
	publisher_selections *files = nullptr;
	publisher_strings *archives = nullptr;
	ASSERT_EQ(px_workspace_layout(workspace, &files, &archives, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_selections_count(files), 0u);
	ASSERT_EQ(publisher_strings_count(archives), 1u);
	publisher_workspace_close(&workspace);
	EXPECT_STREQ(publisher_strings_data(archives)[0], "piggs/assets.hogg");
	publisher_selections_free(&files);
	publisher_strings_free(&archives);
}

TEST_F(GuiWorkspaceDeferred, ReadOnlyCallsAndCancelledCreationKeepDraftAbsent)
{
	publisher_changes *changes = nullptr;
	ASSERT_EQ(publisher_workspace_preview(workspace, "preview", nullptr,
		nullptr, &changes, &error), PUBLISHER_OK);
	publisher_changes_free(&changes);
	ASSERT_EQ(publisher_workspace_verify(workspace, nullptr, nullptr,
		nullptr, &error), PUBLISHER_OK);
	EXPECT_EQ(present(), 0);
	auto progress = [](const publisher_progress *event, void *) {
		return strcmp(event->phase, "reset draft") ||
			event->completed != 1 ? 1 : 0;
	};
	EXPECT_EQ(px_workspace_create_draft(workspace, nullptr, 0, progress,
		nullptr, &error), PUBLISHER_CANCELLED);
	EXPECT_EQ(present(), 0);
	EXPECT_EQ(px_workspace_create_draft(workspace, nullptr, 1, nullptr,
		nullptr, &error), PUBLISHER_INVALID);
	EXPECT_NE(std::string(error.message).find("repository"),
		std::string::npos);
	EXPECT_EQ(present(), 0);
}

TEST_F(GuiWorkspaceDeferred, PublicSelectionAndCommitExposeDraftPresence)
{
	auto version = publisher_test::empty_fingerprint("external.bin");
	ASSERT_EQ(publisher_workspace_select(workspace, "external.bin",
		version.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(present(), 1);
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_workspace_commit(workspace, "selected", nullptr,
		nullptr, &release, &error), PUBLISHER_OK);
	publisher_release_free(&release);
	EXPECT_EQ(present(), 1);
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(present(), 1);
}

TEST_F(GuiWorkspaceDeferred, EmptyPublicCommitCreatesPersistentDraft)
{
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_workspace_commit(workspace, "empty", nullptr,
		nullptr, &release, &error), PUBLISHER_OK);
	publisher_release_free(&release);
	EXPECT_EQ(present(), 1);
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(present(), 1);
}

TEST_F(GuiWorkspaceDeferred, ImportedEmptyManifestCreatesPersistentDraft)
{
	publisher_release_info info{};
	info.name = "empty-base";
	publisher_buffer *bytes = nullptr;
	ASSERT_EQ(publisher_release_encode(&info, &bytes, &error),
		PUBLISHER_OK);
	auto manifest = temporary.path / "base.json";
	publisher_test::write(manifest,
		std::string((const char *)publisher_buffer_data(bytes),
			publisher_buffer_size(bytes)));
	publisher_buffer_free(&bytes);
	ASSERT_EQ(px_workspace_reset(workspace, manifest.u8string().c_str(),
		nullptr, nullptr, &error), PUBLISHER_OK);
	EXPECT_EQ(present(), 1);
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(present(), 1);
	EXPECT_FALSE(fs::exists(root / "files"));
}

TEST_F(GuiWorkspaceDeferred, MarkerFailureDoesNotPublishAnEmptyRelease)
{
	sql("CREATE TRIGGER reject_draft_marker BEFORE INSERT ON settings "
		"WHEN NEW.key='draft_present' BEGIN "
		"SELECT RAISE(ABORT,'marker failure'); END");
	publisher_release *release = nullptr;
	EXPECT_NE(publisher_workspace_commit(workspace, "blocked", nullptr,
		nullptr, &release, &error), PUBLISHER_OK);
	EXPECT_EQ(release, nullptr);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/blocked.json"));
	EXPECT_EQ(present(), 0);
}

TEST_F(GuiWorkspaceDeferred, MarkerFailureRollsBackPublicSelection)
{
	sql("CREATE TRIGGER reject_draft_marker BEFORE INSERT ON settings "
		"WHEN NEW.key='draft_present' BEGIN "
		"SELECT RAISE(ABORT,'marker failure'); END");
	auto version = publisher_test::empty_fingerprint("external.bin");
	EXPECT_NE(publisher_workspace_select(workspace, "external.bin",
		version.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_OK);
	EXPECT_EQ(present(), 0);
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_count(selected), 0u);
	publisher_selections_free(&selected);
}

TEST_F(GuiWorkspaceDeferred, LegacyMarkerDefaultsPresentWithoutWrites)
{
	sql("DELETE FROM settings WHERE key='draft_present'; "
		"CREATE TRIGGER reject_settings BEFORE INSERT ON settings "
		"BEGIN SELECT RAISE(ABORT,'read must not write'); END");
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(present(), 1);
}

TEST_F(GuiWorkspaceDeferred, InvalidMarkerPreventsOpening)
{
	for (const char *value : {"'2'", "''", "x'30'", "'0'||char(0)"}) {
		std::string query = "UPDATE settings SET value=";
		query += value;
		query += " WHERE key='draft_present'";
		sql(query.c_str());
		int result = 1;
		EXPECT_EQ(px_workspace_has_draft(workspace, &result, &error),
			PUBLISHER_INTEGRITY);
		EXPECT_EQ(result, 0);
		publisher_workspace_close(&workspace);
		EXPECT_EQ(publisher_workspace_open(root.u8string().c_str(),
			&workspace, &error), PUBLISHER_INTEGRITY);
		EXPECT_EQ(workspace, nullptr);
		sql("UPDATE settings SET value='0' WHERE key='draft_present'");
		ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(),
			&workspace, &error), PUBLISHER_OK);
	}
}

TEST_F(GuiWorkspaceDeferred, ManagedCreationInitializesAndActivatesWithoutDraft)
{
	ASSERT_EQ(px_workspace_repository_create(workspace, "repo-1", &error),
		PUBLISHER_OK) << error.message;
	auto first = root / "files/repo-1";
	bool packed = false;
	ASSERT_EQ(px_pack_managed(first.u8string().c_str(), &packed, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_TRUE(packed);
	EXPECT_TRUE(fs::is_directory(first / "packs"));
	EXPECT_FALSE(fs::exists(first / "objects"));
	EXPECT_FALSE(fs::exists(first / "versions"));
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(first));
	ASSERT_EQ(px_workspace_repository_create(workspace, "repo-2", &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(root / "files/repo-2"));
	EXPECT_EQ(present(), 0);
	ASSERT_NO_FATAL_FAILURE(reopen());
	EXPECT_EQ(present(), 0);
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(root / "files/repo-2"));
}

TEST_F(GuiWorkspaceDeferred, ManagedCreationRejectsUsedNamesAndDirectories)
{
	ASSERT_EQ(px_workspace_repository_create(workspace, "repo-1", &error),
		PUBLISHER_OK);
	EXPECT_EQ(px_workspace_repository_create(workspace, "repo-1", &error),
		PUBLISHER_CONFLICT);
	fs::create_directories(root / "files/existing");
	EXPECT_EQ(px_workspace_repository_create(workspace, "existing", &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(px_workspace_repository_create(workspace, "../invalid",
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(root / "files/repo-1"));
}

TEST_F(GuiWorkspaceDeferred, ManagedCreationFailureKeepsConfigurationUnchanged)
{
	sql("CREATE TRIGGER reject_connection BEFORE INSERT ON settings "
		"WHEN NEW.key='file_repositories' BEGIN "
		"SELECT RAISE(ABORT,'configuration failure'); END");
	EXPECT_NE(px_workspace_repository_create(workspace, "repo-1", &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_workspace_repository(workspace), nullptr);
	publisher_repository_connections *connections = nullptr;
	ASSERT_EQ(publisher_workspace_repositories(workspace, &connections,
		&error), PUBLISHER_OK);
	EXPECT_EQ(publisher_repository_connections_count(connections), 0u);
	publisher_repository_connections_free(&connections);
	EXPECT_EQ(present(), 0);
}

TEST_F(GuiWorkspaceDeferred, LoadedConnectionsKeepTheReviewedDestination)
{
	ASSERT_EQ(px_workspace_repository_create(workspace, "repo-1", &error),
		PUBLISHER_OK);
	ASSERT_EQ(px_workspace_repository_create(workspace, "repo-2", &error),
		PUBLISHER_OK);
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &other,
		&error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_repository_use(other, "repo-1", &error),
		PUBLISHER_OK);
	publisher_workspace_close(&other);
	publisher_repository_connections *loaded = nullptr;
	ASSERT_EQ(px_workspace_repositories(workspace, &loaded, &error),
		PUBLISHER_OK);
	ASSERT_EQ(publisher_repository_connections_count(loaded), 2u);
	const auto *items = publisher_repository_connections_data(loaded);
	EXPECT_EQ(items[0].active, 0);
	EXPECT_EQ(items[1].active, 1);
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(root / "files/repo-2"));
	publisher_repository_connections *refreshed = nullptr;
	ASSERT_EQ(publisher_workspace_repositories(workspace, &refreshed,
		&error), PUBLISHER_OK);
	EXPECT_EQ(publisher_repository_connections_data(refreshed)[0].active,
		1);
	EXPECT_EQ(items[1].active, 1);
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(root / "files/repo-1"));
	publisher_repository_connections_free(&loaded);
	publisher_repository_connections_free(&refreshed);
}

class GuiWorkspacePublish : public GuiWorkspaceDeferred {
protected:
	publisher_release *reviewed = nullptr;
	publisher_changes *review_changes = nullptr;
	publisher_release *result = nullptr;
	char token[65]{};
	uint64_t verified = 0, external = 0;
	int published = 0;
	std::string version;
	fs::path payload;

	void SetUp() override
	{
		ASSERT_NO_FATAL_FAILURE(GuiWorkspaceDeferred::SetUp());
		ASSERT_NO_FATAL_FAILURE(add_loose_repository("local"));
		auto source = temporary.path / "Source/local.bin";
		publisher_test::write(source, "local bytes");
		auto files = root / "files/local";
		publisher_header_recipe recipe{PUBLISHER_HEADER_NONE, 0, 0};
		publisher_version *captured = nullptr;
		ASSERT_EQ(publisher_capture_version(files.u8string().c_str(),
			source.u8string().c_str(), "local.bin",
			&recipe, PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr,
			&captured, &error), PUBLISHER_OK) << error.message;
		version = publisher_version_info(captured)->version;
		payload = files / "objects" /
			publisher_version_info(captured)->sha256;
		publisher_version_free(&captured);
		ASSERT_EQ(publisher_workspace_select(workspace, "local.bin",
			version.c_str(), nullptr, nullptr, nullptr, &error),
			PUBLISHER_OK) << error.message;
	}

	void TearDown() override
	{
		publisher_release_free(&reviewed);
		publisher_changes_free(&review_changes);
		publisher_release_free(&result);
		GuiWorkspaceDeferred::TearDown();
	}

	void review()
	{
		publisher_release_free(&reviewed);
		publisher_changes_free(&review_changes);
		ASSERT_EQ(px_workspace_review(workspace, nullptr, nullptr,
			&reviewed, &review_changes, token, &error),
			PUBLISHER_OK)
			<< error.message;
	}

	publisher_status publish(const char *name,
		publisher_progress_fn progress = nullptr, void *state = nullptr)
	{
		publisher_release_free(&result);
		return px_workspace_publish(workspace, name, token, progress,
			state, &result, &verified, &external, &published,
			&error);
	}

	void select_external(const char *name)
	{
		auto identity = publisher_test::empty_fingerprint(name);
		ASSERT_EQ(publisher_workspace_select(workspace, name,
			identity.c_str(), nullptr, nullptr, nullptr, &error),
			PUBLISHER_OK) << error.message;
	}
};

TEST_F(GuiWorkspacePublish, ReviewProducesOwnedDraftAndStableContentToken)
{
	ASSERT_NO_FATAL_FAILURE(review());
	ASSERT_NE(reviewed, nullptr);
	ASSERT_NE(review_changes, nullptr);
	EXPECT_STREQ(publisher_release_info_get(reviewed)->name, "draft");
	EXPECT_EQ(publisher_release_info_get(reviewed)->entry_count, 1u);
	EXPECT_EQ(publisher_changes_count(review_changes), 1u);
	ASSERT_EQ(strlen(token), 64u);
	std::string first = token;
	ASSERT_NO_FATAL_FAILURE(review());
	EXPECT_EQ(first, token);
	publisher_workspace_close(&workspace);
	EXPECT_STREQ(publisher_release_info_get(reviewed)->entries[0].version,
		version.c_str());
}

TEST_F(GuiWorkspacePublish, PublishesVerifiedAndExternalReferencesTogether)
{
	ASSERT_NO_FATAL_FAILURE(select_external("external.bin"));
	ASSERT_NO_FATAL_FAILURE(review());
	ASSERT_EQ(publish("published"), PUBLISHER_OK) << error.message;
	EXPECT_EQ(verified, 1u);
	EXPECT_EQ(external, 1u);
	EXPECT_EQ(published, 1);
	ASSERT_NE(result, nullptr);
	EXPECT_STREQ(publisher_release_info_get(result)->name, "published");
	EXPECT_EQ(publisher_release_info_get(result)->entry_count, 2u);
	EXPECT_EQ(present(), 1);
	publisher_changes *changes = nullptr;
	ASSERT_EQ(publisher_workspace_status(workspace, nullptr, nullptr,
		&changes, &error), PUBLISHER_OK);
	EXPECT_EQ(publisher_changes_count(changes), 0u);
	publisher_changes_free(&changes);
}

TEST_F(GuiWorkspacePublish, CorruptionBlocksPublicationAndRepairAllowsRetry)
{
	ASSERT_NO_FATAL_FAILURE(select_external("a-external.bin"));
	ASSERT_NO_FATAL_FAILURE(review());
	publisher_test::write(payload, "corrupt bytes");
	EXPECT_EQ(publish("repaired"), PUBLISHER_INTEGRITY);
	EXPECT_EQ(result, nullptr);
	EXPECT_EQ(published, 0);
	EXPECT_EQ(verified, 0u);
	EXPECT_EQ(external, 0u);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/repaired.json"));
	publisher_test::write(payload, "local bytes");
	EXPECT_EQ(publish("repaired"), PUBLISHER_OK) << error.message;
	EXPECT_EQ(verified, 1u);
	EXPECT_EQ(external, 1u);
	EXPECT_EQ(published, 1);
}

TEST_F(GuiWorkspacePublish, MissingObjectBlocksPublicationAndRepairAllowsRetry)
{
	ASSERT_NO_FATAL_FAILURE(review());
	fs::remove(payload);
	EXPECT_EQ(publish("missing"), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(result, nullptr);
	EXPECT_EQ(published, 0);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/missing.json"));
	publisher_test::write(payload, "local bytes");
	EXPECT_EQ(publish("missing"), PUBLISHER_OK) << error.message;
	EXPECT_EQ(published, 1);
}

TEST_F(GuiWorkspacePublish,
	ExternalDraftEditsInvalidateReviewBeforeVerification)
{
	ASSERT_NO_FATAL_FAILURE(review());
	std::string old_token = token;
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &other,
		&error), PUBLISHER_OK);
	auto identity = publisher_test::empty_fingerprint("external.bin");
	ASSERT_EQ(publisher_workspace_select(other, "external.bin",
		identity.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_OK);
	publisher_workspace_close(&other);
	int callbacks = 0;
	auto progress = [](const publisher_progress *event, void *state) {
		if (!strncmp(event->phase, "verify", 6))
			++*static_cast<int *>(state);
		return 1;
	};
	EXPECT_EQ(publish("stale", progress, &callbacks), PUBLISHER_CONFLICT);
	EXPECT_EQ(callbacks, 0);
	EXPECT_EQ(published, 0);
	EXPECT_EQ(verified, 0u);
	EXPECT_EQ(external, 0u);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/stale.json"));
	ASSERT_NO_FATAL_FAILURE(review());
	EXPECT_NE(old_token, token);
	EXPECT_EQ(publish("stale"), PUBLISHER_OK) << error.message;
}

TEST_F(GuiWorkspacePublish, WriterLockProtectsTheVerifiedAndPublishedManifest)
{
	ASSERT_NO_FATAL_FAILURE(review());
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &other,
		&error), PUBLISHER_OK);
	struct State {
		publisher_workspace *other;
		std::string identity;
		publisher_status status = PUBLISHER_OK;
		int attempted = 0;
	} state{other, publisher_test::empty_fingerprint("concurrent.bin")};
	auto progress = [](const publisher_progress *event, void *opaque) {
		auto *state = static_cast<State *>(opaque);
		if (!state->attempted &&
			!strcmp(event->phase, "verify-local")) {
			publisher_error error{};
			state->attempted = 1;
			state->status = publisher_workspace_select(state->other,
				"concurrent.bin", state->identity.c_str(),
				nullptr, nullptr, nullptr, &error);
		}
		return 1;
	};
	ASSERT_EQ(publish("locked", progress, &state), PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(state.attempted, 1);
	EXPECT_EQ(state.status, PUBLISHER_BUSY);
	publisher_workspace_close(&other);
	publisher_release *stored = nullptr;
	auto releases = root / "releases";
	ASSERT_EQ(publisher_read_release(releases.u8string().c_str(), "locked",
		nullptr, nullptr, &stored, &error), PUBLISHER_OK);
	ASSERT_EQ(publisher_release_info_get(stored)->entry_count, 1u);
	EXPECT_STREQ(publisher_release_info_get(stored)->entries[0].version,
		publisher_release_info_get(reviewed)->entries[0].version);
	publisher_release_free(&stored);
}

TEST_F(GuiWorkspacePublish, ReviewKeepsSnapshotAndChangesInOneReadTransaction)
{
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &other,
		&error), PUBLISHER_OK);
	struct State {
		publisher_workspace *other;
		std::string identity;
		publisher_status status = PUBLISHER_OK;
		int attempted = 0;
	} state{other, publisher_test::empty_fingerprint("concurrent.bin")};
	auto progress = [](const publisher_progress *event, void *opaque) {
		auto *state = static_cast<State *>(opaque);
		if (!state->attempted && !strcmp(event->phase, "status")) {
			publisher_error error{};
			state->attempted = 1;
			state->status = publisher_workspace_select(state->other,
				"concurrent.bin", state->identity.c_str(),
				nullptr, nullptr, nullptr, &error);
		}
		return 1;
	};
	ASSERT_EQ(px_workspace_review(workspace, progress, &state, &reviewed,
		&review_changes, token, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(state.attempted, 1);
	EXPECT_EQ(state.status, PUBLISHER_BUSY);
	EXPECT_EQ(publisher_release_info_get(reviewed)->entry_count, 1u);
	EXPECT_EQ(publisher_changes_count(review_changes), 1u);
	publisher_workspace_close(&other);
	ASSERT_EQ(publish("coherent"), PUBLISHER_OK) << error.message;
}

TEST_F(GuiWorkspacePublish, TokenTracksArchivePlacementAndLaunchSettings)
{
	auto game = publisher_test::empty_fingerprint("game.exe");
	publisher_select_options loose{PUBLISHER_LOOSE, nullptr};
	ASSERT_EQ(publisher_workspace_select(workspace, "game.exe",
		game.c_str(), &loose, nullptr, nullptr, &error), PUBLISHER_OK);
	const char *before[] = {"before"};
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe", before,
		1, &error), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(review());
	std::string first = token;
	const char *after[] = {"after"};
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe", after,
		1, &error), PUBLISHER_OK);
	EXPECT_EQ(publish("launch-stale"), PUBLISHER_CONFLICT);
	EXPECT_EQ(published, 0);
	ASSERT_NO_FATAL_FAILURE(review());
	EXPECT_NE(first, token);
	std::string second = token;
	publisher_select_options placed{PUBLISHER_ASSET, "piggs/changed.hogg"};
	ASSERT_EQ(publisher_workspace_select(workspace, "local.bin",
		version.c_str(), &placed, nullptr, nullptr, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publish("archive-stale"), PUBLISHER_CONFLICT);
	EXPECT_EQ(published, 0);
	ASSERT_NO_FATAL_FAILURE(review());
	EXPECT_NE(second, token);
	EXPECT_EQ(publish("current"), PUBLISHER_OK) << error.message;
}

TEST_F(GuiWorkspacePublish, FreshConnectionsCannotHideAnotherBrokenCopy)
{
	ASSERT_NO_FATAL_FAILURE(review());
	auto broken = temporary.path / "Broken Copy";
	std::string metadata_name = version + ".json";
	publisher_test::write(broken / "versions" / metadata_name,
		publisher_test::read(root / "files/local/versions" /
			metadata_name));
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &other,
		&error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_repository_add(other, "broken",
		broken.u8string().c_str(), &error), PUBLISHER_OK);
	publisher_workspace_close(&other);
	EXPECT_EQ(publish("copies"), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(published, 0);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/copies.json"));
	publisher_test::write(broken / "objects" / payload.filename(),
		publisher_test::read(payload));
	ASSERT_EQ(publish("copies"), PUBLISHER_OK) << error.message;
	EXPECT_EQ(verified, 1u);
	EXPECT_EQ(external, 0u);
}

TEST_F(GuiWorkspacePublish, InvalidOrOccupiedNamesFailBeforeVerification)
{
	ASSERT_NO_FATAL_FAILURE(review());
	int callbacks = 0;
	auto progress = [](const publisher_progress *event, void *state) {
		if (!strncmp(event->phase, "verify", 6))
			++*static_cast<int *>(state);
		return 1;
	};
	EXPECT_EQ(publish("BAD NAME", progress, &callbacks), PUBLISHER_INVALID);
	EXPECT_EQ(callbacks, 0);
	ASSERT_EQ(publish("occupied"), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publish("occupied", progress, &callbacks),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(callbacks, 0);
	EXPECT_EQ(published, 0);
}

TEST_F(GuiWorkspacePublish, CancellationStopsBeforeThePublicationBoundary)
{
	ASSERT_NO_FATAL_FAILURE(review());
	auto cancel_verification = [](const publisher_progress *, void *) {
		return 0;
	};
	EXPECT_EQ(publish("cancelled", cancel_verification),
		PUBLISHER_CANCELLED);
	EXPECT_EQ(published, 0);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/cancelled.json"));
	auto cancel_publication = [](const publisher_progress *event, void *) {
		return strcmp(event->phase, "publish") ? 1 : 0;
	};
	EXPECT_EQ(publish("cancelled", cancel_publication),
		PUBLISHER_CANCELLED);
	EXPECT_EQ(verified, 1u);
	EXPECT_EQ(published, 0);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/cancelled.json"));
	struct State { int publish = 0, after = 0; } state;
	auto accept_publication = [](const publisher_progress *event,
		void *opaque) {
		auto *state = static_cast<State *>(opaque);
		if (state->publish) {
			++state->after;
			return 0;
		}
		if (!strcmp(event->phase, "publish"))
			++state->publish;
		return 1;
	};
	ASSERT_EQ(publish("cancelled", accept_publication, &state),
		PUBLISHER_OK)
		<< error.message;
	EXPECT_EQ(state.publish, 1);
	EXPECT_EQ(state.after, 0);
	EXPECT_EQ(published, 1);
}

TEST_F(GuiWorkspacePublish, LateDatabaseFailureReportsVisibleManifest)
{
	ASSERT_NO_FATAL_FAILURE(review());
	sql("CREATE TRIGGER reject_completion BEFORE INSERT ON settings "
		"WHEN NEW.key='last_completed_release' BEGIN "
		"SELECT RAISE(ABORT,'completion failure'); END");
	EXPECT_EQ(publish("late"), PUBLISHER_IO);
	EXPECT_EQ(result, nullptr);
	EXPECT_EQ(published, 1);
	EXPECT_EQ(verified, 1u);
	EXPECT_TRUE(fs::exists(root / "releases/snapshots/late.json"));
	EXPECT_NE(std::string(error.message).find("name is consumed"),
		std::string::npos);
	publisher_changes *changes = nullptr;
	ASSERT_EQ(publisher_workspace_status(workspace, nullptr, nullptr,
		&changes, &error), PUBLISHER_OK);
	EXPECT_EQ(publisher_changes_count(changes), 1u);
	publisher_changes_free(&changes);
}

TEST_F(GuiWorkspacePublish, DeliberatelyEmptyDraftCanBePublished)
{
	ASSERT_EQ(px_workspace_create_draft(workspace, nullptr, 0, nullptr,
		nullptr, &error), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(review());
	EXPECT_EQ(publisher_release_info_get(reviewed)->entry_count, 0u);
	ASSERT_EQ(publish("empty"), PUBLISHER_OK) << error.message;
	EXPECT_EQ(verified, 0u);
	EXPECT_EQ(external, 0u);
	EXPECT_EQ(published, 1);
	EXPECT_EQ(present(), 1);
}

TEST_F(GuiWorkspacePublish, CancelledReviewClearsOutputsAndPreservesDraft)
{
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	strcpy(token, "old-token");
	EXPECT_EQ(px_workspace_review(workspace, cancel, nullptr, &reviewed,
		&review_changes, token, &error), PUBLISHER_CANCELLED);
	EXPECT_EQ(reviewed, nullptr);
	EXPECT_EQ(review_changes, nullptr);
	EXPECT_STREQ(token, "");
	EXPECT_EQ(present(), 1);
	ASSERT_NO_FATAL_FAILURE(review());
	EXPECT_EQ(publisher_release_info_get(reviewed)->entry_count, 1u);
}

TEST_F(GuiWorkspaceDeferred, ReviewAndPublishRejectAbsentDraftAndBadOutputs)
{
	publisher_release *release = nullptr;
	publisher_changes *changes = nullptr;
	char token[65] = "old-token";
	EXPECT_EQ(px_workspace_review(workspace, nullptr, nullptr, &release,
		&changes, token, &error), PUBLISHER_INVALID);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(changes, nullptr);
	EXPECT_STREQ(token, "");
	std::string expected(64, 'a');
	uint64_t verified = 99, external = 99;
	int published = 99;
	EXPECT_EQ(px_workspace_publish(workspace, "absent", expected.c_str(),
		nullptr, nullptr, &release, &verified, &external, &published,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(verified, 0u);
	EXPECT_EQ(external, 0u);
	EXPECT_EQ(published, 0);
	EXPECT_EQ(px_workspace_review(workspace, nullptr, nullptr, nullptr,
		&changes, token, &error), PUBLISHER_INVALID);
	EXPECT_EQ(px_workspace_publish(workspace, "absent", expected.c_str(),
		nullptr, nullptr, &release, nullptr, &external, &published,
		&error), PUBLISHER_INVALID);
}

class GuiWorkspaceGroups : public GuiWorkspaceDeferred {
protected:
	publisher_selections *files = nullptr;
	publisher_strings *archives = nullptr;

	void SetUp() override
	{
		ASSERT_NO_FATAL_FAILURE(GuiWorkspaceDeferred::SetUp());
		ASSERT_NO_FATAL_FAILURE(add_loose_repository("local"));
		ASSERT_EQ(px_workspace_create_draft(workspace, nullptr, 0,
			nullptr, nullptr, &error), PUBLISHER_OK);
	}

	void TearDown() override
	{
		publisher_selections_free(&files);
		publisher_strings_free(&archives);
		GuiWorkspaceDeferred::TearDown();
	}

	void read()
	{
		publisher_selections_free(&files);
		publisher_strings_free(&archives);
		ASSERT_EQ(px_workspace_layout(workspace, &files, &archives,
			&error), PUBLISHER_OK) << error.message;
	}

	std::string capture(const char *name, const char *content,
		publisher_file_kind kind = PUBLISHER_ASSET)
	{
		auto source = temporary.path / "Sources" / name;
		publisher_test::write(source, content);
		auto repository = root / "files/local";
		publisher_version *version = nullptr;
		publisher_header_recipe recipe{PUBLISHER_HEADER_NONE, 0, 0};
		EXPECT_EQ(publisher_capture_version(
			repository.u8string().c_str(),
			source.u8string().c_str(),
			name, &recipe, PUBLISHER_COMPRESSION_NEVER,
			nullptr, nullptr, &version, &error), PUBLISHER_OK)
			<< error.message;
		std::string result = version
			? publisher_version_info(version)->version : "";
		publisher_version_free(&version);
		return result;
	}

	void select(const char *name, const std::string &version,
		const char *archive = "piggs/assets.hogg",
		publisher_file_kind kind = PUBLISHER_ASSET)
	{
		publisher_select_options options{kind, archive};
		ASSERT_EQ(publisher_workspace_select(workspace, name,
			version.c_str(), &options, nullptr, nullptr, &error),
			PUBLISHER_OK) << error.message;
	}

	std::vector<publisher_selection> members(const char *archive)
	{
		std::vector<publisher_selection> result;
		const auto *items = publisher_selections_data(files);
		for (size_t i = 0; i < publisher_selections_count(files); ++i)
			if (items[i].archive &&
				!strcmp(items[i].archive, archive))
				result.push_back(items[i]);
		return result;
	}
};

TEST_F(GuiWorkspaceGroups, LayoutIncludesDeclaredEmptyAndEffectiveHoggs)
{
	ASSERT_EQ(px_workspace_archive_add(workspace, "piggs/empty.hogg",
		&error), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(select("a.bin", capture("a.bin", "a")));
	ASSERT_NO_FATAL_FAILURE(select("b.bin", capture("b.bin", "b"),
		"piggs/extra.hogg"));
	sql("UPDATE settings SET value='[\"piggs/empty.hogg\"]' "
		"WHERE key='archives'");
	ASSERT_NO_FATAL_FAILURE(read());
	ASSERT_EQ(publisher_strings_count(archives), 3u);
	const auto *groups = publisher_strings_data(archives);
	EXPECT_STREQ(groups[0], "piggs/assets.hogg");
	EXPECT_STREQ(groups[1], "piggs/empty.hogg");
	EXPECT_STREQ(groups[2], "piggs/extra.hogg");
	EXPECT_EQ(publisher_selections_count(files), 2u);
}

TEST_F(GuiWorkspaceGroups, EmptyGroupAddAndRemovePersistWithoutPublicWrites)
{
	ASSERT_EQ(px_workspace_archive_add(workspace, "PIGGS\\custom.hogg",
		&error), PUBLISHER_OK);
	EXPECT_EQ(px_workspace_archive_add(workspace, "piggs/custom.hogg",
		&error), PUBLISHER_CONFLICT);
	EXPECT_EQ(px_workspace_archive_add(workspace, "../bad.hogg", &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(px_workspace_archive_add(workspace, "piggs/bad.zip", &error),
		PUBLISHER_INVALID);
	ASSERT_EQ(px_workspace_archive_remove(workspace, "piggs/custom.hogg",
		nullptr, 0, &error), PUBLISHER_OK);
	ASSERT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		nullptr, 0, &error), PUBLISHER_OK);
	EXPECT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		nullptr, 0, &error), PUBLISHER_CONFLICT);
	ASSERT_NO_FATAL_FAILURE(reopen());
	ASSERT_NO_FATAL_FAILURE(read());
	EXPECT_EQ(publisher_strings_count(archives), 0u);
	EXPECT_EQ(publisher_selections_count(files), 0u);
	EXPECT_EQ(present(), 1);
	EXPECT_FALSE(fs::exists(root / "piggs"));
}

TEST_F(GuiWorkspaceGroups, ConfirmedRemovalDeletesOnlyGroupReferences)
{
	auto a = capture("a.bin", "a");
	auto b = capture("b.bin", "b");
	ASSERT_NO_FATAL_FAILURE(select("a.bin", a));
	ASSERT_NO_FATAL_FAILURE(select("b.bin", b));
	ASSERT_NO_FATAL_FAILURE(select("other.bin", capture("other.bin", "o"),
		"piggs/other.hogg"));
	auto game = capture("game.exe", "game", PUBLISHER_LOOSE);
	ASSERT_NO_FATAL_FAILURE(select("game.exe", game, nullptr,
		PUBLISHER_LOOSE));
	const char *arguments[] = {"unchanged"};
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe",
		arguments, 1, &error), PUBLISHER_OK);
	publisher_release *baseline = nullptr;
	ASSERT_EQ(publisher_workspace_commit(workspace, "baseline", nullptr,
		nullptr, &baseline, &error), PUBLISHER_OK);
	publisher_release_free(&baseline);
	std::vector<fs::path> objects;
	auto object_root = root / "files/local/objects";
	for (const auto &entry : fs::directory_iterator(object_root))
		objects.push_back(entry.path());
	ASSERT_NO_FATAL_FAILURE(read());
	auto expected = members("piggs/assets.hogg");
	ASSERT_EQ(expected.size(), 2u);
	std::swap(expected[0], expected[1]);
	ASSERT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		expected.data(), expected.size(), &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_NO_FATAL_FAILURE(read());
	ASSERT_EQ(publisher_strings_count(archives), 1u);
	EXPECT_STREQ(publisher_strings_data(archives)[0], "piggs/other.hogg");
	EXPECT_EQ(publisher_selections_count(files), 2u);
	EXPECT_TRUE(fs::exists(root / "files/local/versions" / (a + ".json")));
	EXPECT_TRUE(fs::exists(root / "files/local/versions" / (b + ".json")));
	for (const auto &object : objects)
		EXPECT_TRUE(fs::exists(object));
	publisher_changes *changes = nullptr;
	ASSERT_EQ(publisher_workspace_status(workspace, nullptr, nullptr,
		&changes, &error), PUBLISHER_OK);
	size_t removed = 0;
	const auto *changed = publisher_changes_data(changes);
	for (size_t i = 0; i < publisher_changes_count(changes); ++i)
		if (!strcmp(changed[i].name, "a.bin") ||
			!strcmp(changed[i].name, "b.bin")) {
			EXPECT_EQ(changed[i].kind, PUBLISHER_REMOVED);
			++removed;
		}
	EXPECT_EQ(removed, 2u);
	publisher_changes_free(&changes);
	publisher_launch_settings *launch = nullptr;
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &launch,
		&error), PUBLISHER_OK);
	EXPECT_STREQ(publisher_launch_settings_info(launch)->entrypoint,
		"game.exe");
	EXPECT_STREQ(publisher_launch_settings_info(launch)->run_arguments[0],
		"unchanged");
	publisher_launch_settings_free(&launch);
}

TEST_F(GuiWorkspaceGroups, ChangedMembershipRejectsStaleConfirmation)
{
	auto a = capture("a.bin", "a");
	ASSERT_NO_FATAL_FAILURE(select("a.bin", a));
	ASSERT_NO_FATAL_FAILURE(read());
	auto expected = members("piggs/assets.hogg");
	auto b = capture("b.bin", "b");
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &other,
		&error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_select(other, "b.bin", b.c_str(),
		nullptr, nullptr, nullptr, &error), PUBLISHER_OK);
	publisher_workspace_close(&other);
	EXPECT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		expected.data(), expected.size(), &error), PUBLISHER_CONFLICT);
	ASSERT_EQ(publisher_workspace_remove(workspace, "b.bin", &error),
		PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(select("a.bin", a, "piggs/other.hogg"));
	EXPECT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		expected.data(), expected.size(), &error), PUBLISHER_CONFLICT);
	auto replacement = capture("a.bin", "new-a");
	ASSERT_NO_FATAL_FAILURE(select("a.bin", replacement));
	EXPECT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		expected.data(), expected.size(), &error), PUBLISHER_CONFLICT);
	ASSERT_NO_FATAL_FAILURE(read());
	ASSERT_EQ(publisher_selections_count(files), 1u);
	EXPECT_STREQ(publisher_selections_data(files)[0].version,
		replacement.c_str());
}

TEST_F(GuiWorkspaceGroups, UnrelatedGroupEditsDoNotInvalidateConfirmation)
{
	ASSERT_NO_FATAL_FAILURE(select("a.bin", capture("a.bin", "a")));
	ASSERT_NO_FATAL_FAILURE(read());
	auto expected = members("piggs/assets.hogg");
	ASSERT_NO_FATAL_FAILURE(select("other.bin", capture("other.bin", "o"),
		"piggs/other.hogg"));
	ASSERT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		expected.data(), expected.size(), &error), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(read());
	EXPECT_EQ(publisher_selections_count(files), 1u);
	EXPECT_STREQ(publisher_selections_data(files)[0].name, "other.bin");
}

TEST_F(GuiWorkspaceGroups, GroupRemovalFailureRollsBackEveryReference)
{
	ASSERT_NO_FATAL_FAILURE(select("a.bin", capture("a.bin", "a")));
	ASSERT_NO_FATAL_FAILURE(select("b.bin", capture("b.bin", "b")));
	ASSERT_NO_FATAL_FAILURE(read());
	auto expected = members("piggs/assets.hogg");
	sql("CREATE TRIGGER reject_archive BEFORE INSERT ON settings "
		"WHEN NEW.key='archives' BEGIN "
		"SELECT RAISE(ABORT,'archive failure'); END");
	EXPECT_NE(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		expected.data(), expected.size(), &error), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(read());
	EXPECT_EQ(publisher_selections_count(files), 2u);
	EXPECT_EQ(publisher_strings_count(archives), 1u);
}

TEST_F(GuiWorkspaceGroups, DestinationSelectionKeepsGlobalNamesUnique)
{
	auto a = capture("a.bin", "a");
	ASSERT_NO_FATAL_FAILURE(select("a.bin", a));
	ASSERT_EQ(px_workspace_archive_add(workspace, "piggs/other.hogg",
		&error), PUBLISHER_OK);
	publisher_selection request{"A.BIN", a.c_str(), PUBLISHER_LOOSE,
		"ignored"};
	ASSERT_EQ(px_workspace_select_into(workspace, PUBLISHER_ASSET,
		"piggs/other.hogg", &request, 1, nullptr, nullptr, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(read());
	ASSERT_EQ(publisher_selections_count(files), 1u);
	EXPECT_STREQ(publisher_selections_data(files)[0].name, "a.bin");
	EXPECT_STREQ(publisher_selections_data(files)[0].archive,
		"piggs/other.hogg");
	EXPECT_EQ(publisher_strings_count(archives), 2u);
	ASSERT_EQ(publisher_workspace_remove(workspace, "a.bin", &error),
		PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(read());
	EXPECT_EQ(publisher_strings_count(archives), 2u);
}

TEST_F(GuiWorkspaceGroups, DestinationBatchRejectsDuplicatesAndMissingGroup)
{
	auto a = capture("a.bin", "a");
	publisher_selection request[] = {
		{"a.bin", a.c_str(), PUBLISHER_AUTO, nullptr},
		{"A.BIN", a.c_str(), PUBLISHER_AUTO, nullptr}
	};
	EXPECT_EQ(px_workspace_select_into(workspace, PUBLISHER_ASSET,
		"piggs/missing.hogg", request, 1, nullptr, nullptr, &error),
		PUBLISHER_CONFLICT);
	EXPECT_EQ(px_workspace_select_into(workspace, PUBLISHER_ASSET,
		"piggs/assets.hogg", request, 2, nullptr, nullptr, &error),
		PUBLISHER_INVALID);
	ASSERT_NO_FATAL_FAILURE(read());
	EXPECT_EQ(publisher_selections_count(files), 0u);
	EXPECT_EQ(publisher_strings_count(archives), 1u);
}

TEST_F(GuiWorkspaceGroups, StoredLooseVersionCanBePlacedInHogg)
{
	auto a = capture("a.bin", "a");
	auto game = capture("game.exe", "game", PUBLISHER_LOOSE);
	publisher_selection request[] = {
		{"a.bin", a.c_str(), PUBLISHER_AUTO, nullptr},
		{"game.exe", game.c_str(), PUBLISHER_AUTO, nullptr}
	};
	EXPECT_EQ(px_workspace_select_into(workspace, PUBLISHER_ASSET,
		"piggs/assets.hogg", request, 2, nullptr, nullptr, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(read());
	ASSERT_EQ(publisher_selections_count(files), 2u);
	const auto *items = publisher_selections_data(files);
	EXPECT_STREQ(items[1].name, "game.exe");
	EXPECT_STREQ(items[1].version, game.c_str());
	EXPECT_STREQ(items[1].archive, "piggs/assets.hogg");
}

TEST_F(GuiWorkspaceGroups, LooseReplacementsRetainLaunchAssetSelectionClearsIt)
{
	auto game = capture("game.exe", "game", PUBLISHER_LOOSE);
	ASSERT_NO_FATAL_FAILURE(select("game.exe", game, nullptr,
		PUBLISHER_LOOSE));
	const char *arguments[] = {"", "literal argument"};
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe",
		arguments, 2, &error), PUBLISHER_OK);
	auto newer = capture("game.exe", "newer game", PUBLISHER_LOOSE);
	publisher_selection request{"game.exe", newer.c_str(),
		PUBLISHER_ASSET, "ignored"};
	ASSERT_EQ(px_workspace_select_into(workspace, PUBLISHER_LOOSE, nullptr,
		&request, 1, nullptr, nullptr, &error), PUBLISHER_OK);
	publisher_launch_settings *launch = nullptr;
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &launch,
		&error), PUBLISHER_OK);
	EXPECT_STREQ(publisher_launch_settings_info(launch)->entrypoint,
		"game.exe");
	EXPECT_EQ(publisher_launch_settings_info(launch)->run_argument_count,
		2u);
	publisher_launch_settings_free(&launch);
	auto asset = capture("game.exe", "asset game", PUBLISHER_ASSET);
	request.version = asset.c_str();
	ASSERT_EQ(px_workspace_select_into(workspace, PUBLISHER_ASSET,
		"piggs/assets.hogg", &request, 1, nullptr, nullptr, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &launch,
		&error), PUBLISHER_OK);
	EXPECT_EQ(publisher_launch_settings_info(launch)->entrypoint, nullptr);
	EXPECT_EQ(publisher_launch_settings_info(launch)->run_argument_count,
		0u);
	publisher_launch_settings_free(&launch);
}

TEST_F(GuiWorkspaceGroups, CancellationRestoresEarlierDestinationEdits)
{
	auto a = capture("a.bin", "a");
	auto b = capture("b.bin", "b");
	publisher_selection request[] = {
		{"a.bin", a.c_str(), PUBLISHER_AUTO, nullptr},
		{"b.bin", b.c_str(), PUBLISHER_AUTO, nullptr}
	};
	auto cancel = [](const publisher_progress *event, void *) {
		return strcmp(event->phase, "select") ||
			strcmp(event->path, "b.bin") ? 1 : 0;
	};
	EXPECT_EQ(px_workspace_select_into(workspace, PUBLISHER_ASSET,
		"piggs/assets.hogg", request, 2, cancel, nullptr, &error),
		PUBLISHER_CANCELLED);
	ASSERT_NO_FATAL_FAILURE(read());
	EXPECT_EQ(publisher_selections_count(files), 0u);
	EXPECT_EQ(publisher_strings_count(archives), 1u);
}

TEST_F(GuiWorkspaceGroups, MalformedConfirmationCannotDeleteAGroup)
{
	auto a = capture("a.bin", "a");
	ASSERT_NO_FATAL_FAILURE(select("a.bin", a));
	ASSERT_NO_FATAL_FAILURE(read());
	auto expected = members("piggs/assets.hogg");
	publisher_selection bad = expected[0];
	bad.version = "malformed";
	EXPECT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		&bad, 1, &error), PUBLISHER_INVALID);
	bad = expected[0];
	bad.name = "A.BIN";
	EXPECT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		&bad, 1, &error), PUBLISHER_INVALID);
	publisher_selection duplicates[] = {expected[0], expected[0]};
	EXPECT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		duplicates, 2, &error), PUBLISHER_INVALID);
	EXPECT_EQ(px_workspace_archive_remove(workspace, "piggs/assets.hogg",
		nullptr, 1, &error), PUBLISHER_INVALID);
	EXPECT_EQ(px_workspace_archive_remove(workspace, "../bad.hogg",
		expected.data(), expected.size(), &error), PUBLISHER_INVALID);
	ASSERT_NO_FATAL_FAILURE(read());
	EXPECT_EQ(publisher_selections_count(files), 1u);
	EXPECT_EQ(publisher_strings_count(archives), 1u);
}

TEST_F(GuiWorkspaceGroups, FailedLaunchClearRollsBackEverySelectedVersion)
{
	auto game = capture("game.exe", "game", PUBLISHER_LOOSE);
	ASSERT_NO_FATAL_FAILURE(select("game.exe", game, nullptr,
		PUBLISHER_LOOSE));
	const char *arguments[] = {"retained"};
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe",
		arguments, 1, &error), PUBLISHER_OK);
	auto asset = capture("game.exe", "asset game");
	auto other = capture("other.bin", "other");
	publisher_selection request[] = {
		{"game.exe", asset.c_str(), PUBLISHER_AUTO, nullptr},
		{"other.bin", other.c_str(), PUBLISHER_AUTO, nullptr}
	};
	sql("CREATE TRIGGER reject_launch_clear BEFORE INSERT ON settings "
		"WHEN NEW.key='arguments' BEGIN "
		"SELECT RAISE(ABORT,'launch failure'); END");
	EXPECT_EQ(px_workspace_select_into(workspace, PUBLISHER_ASSET,
		"piggs/assets.hogg", request, 2, nullptr, nullptr, &error),
		PUBLISHER_IO);
	ASSERT_NO_FATAL_FAILURE(read());
	ASSERT_EQ(publisher_selections_count(files), 1u);
	EXPECT_STREQ(publisher_selections_data(files)[0].version, game.c_str());
	EXPECT_EQ(publisher_selections_data(files)[0].kind, PUBLISHER_LOOSE);
	publisher_launch_settings *launch = nullptr;
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &launch,
		&error), PUBLISHER_OK);
	EXPECT_STREQ(publisher_launch_settings_info(launch)->entrypoint,
		"game.exe");
	EXPECT_STREQ(publisher_launch_settings_info(launch)->run_arguments[0],
		"retained");
	publisher_launch_settings_free(&launch);
}

TEST_F(GuiWorkspaceGroups, InvalidStoredLayoutClearsBothOutputs)
{
	ASSERT_NO_FATAL_FAILURE(select("a.bin", capture("a.bin", "a")));
	sql("UPDATE settings SET value='{}' WHERE key='archives'");
	EXPECT_EQ(px_workspace_layout(workspace, &files, &archives, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(files, nullptr);
	EXPECT_EQ(archives, nullptr);
}

TEST_F(GuiWorkspaceDeferred, AbsentLayoutIsEmptyAndEditsRequireADraft)
{
	publisher_selections *files = nullptr;
	publisher_strings *archives = nullptr;
	ASSERT_EQ(px_workspace_layout(workspace, &files, &archives, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_count(files), 0u);
	EXPECT_EQ(publisher_strings_count(archives), 0u);
	publisher_selections_free(&files);
	publisher_strings_free(&archives);
	EXPECT_EQ(px_workspace_layout(workspace, nullptr, &archives, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(archives, nullptr);
	EXPECT_EQ(px_workspace_archive_add(workspace, "piggs/empty.hogg",
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(px_workspace_archive_remove(workspace, "piggs/empty.hogg",
		nullptr, 0, &error), PUBLISHER_INVALID);
	auto version = publisher_test::empty_fingerprint("loose.bin");
	publisher_selection file{"loose.bin", version.c_str(),
		PUBLISHER_AUTO, nullptr};
	EXPECT_EQ(px_workspace_select_into(workspace, PUBLISHER_LOOSE, nullptr,
		&file, 1, nullptr, nullptr, &error), PUBLISHER_INVALID);
	EXPECT_EQ(px_workspace_select_into(workspace, PUBLISHER_AUTO, nullptr,
		&file, 1, nullptr, nullptr, &error), PUBLISHER_INVALID);
	EXPECT_EQ(px_workspace_select_into(workspace, PUBLISHER_LOOSE,
		"piggs/invalid.hogg", &file, 1, nullptr, nullptr, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(px_workspace_select_into(workspace, PUBLISHER_LOOSE, nullptr,
		nullptr, 0, nullptr, nullptr, &error), PUBLISHER_INVALID);
	EXPECT_EQ(present(), 0);
	EXPECT_FALSE(fs::exists(root / "files"));
}

TEST_F(GuiWorkspaceDeferred, PublicInitializationResetAndImportDoNotSeedHoggs)
{
	auto public_root = temporary.path / "Public Workspace";
	publisher_workspace *ordinary = nullptr;
	ASSERT_EQ(publisher_workspace_init(public_root.u8string().c_str(),
		nullptr, nullptr, nullptr, &ordinary, &error), PUBLISHER_OK);
	publisher_selections *files = nullptr;
	publisher_strings *archives = nullptr;
	ASSERT_EQ(px_workspace_layout(ordinary, &files, &archives, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_strings_count(archives), 0u);
	publisher_selections_free(&files);
	publisher_strings_free(&archives);
	publisher_workspace_close(&ordinary);
	ASSERT_EQ(px_workspace_create_draft(workspace, nullptr, 0, nullptr,
		nullptr, &error), PUBLISHER_OK);
	ASSERT_EQ(px_workspace_reset(workspace, nullptr, nullptr, nullptr,
		&error), PUBLISHER_OK);
	ASSERT_EQ(px_workspace_layout(workspace, &files, &archives, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_strings_count(archives), 0u);
	publisher_selections_free(&files);
	publisher_strings_free(&archives);
	publisher_release_info info{};
	info.name = "empty-base";
	publisher_buffer *bytes = nullptr;
	ASSERT_EQ(publisher_release_encode(&info, &bytes, &error),
		PUBLISHER_OK);
	auto manifest = temporary.path / "empty-base.json";
	publisher_test::write(manifest,
		std::string((const char *)publisher_buffer_data(bytes),
			publisher_buffer_size(bytes)));
	publisher_buffer_free(&bytes);
	ASSERT_EQ(px_workspace_create_draft(workspace,
		manifest.u8string().c_str(), 0, nullptr, nullptr, &error),
		PUBLISHER_OK);
	ASSERT_EQ(px_workspace_layout(workspace, &files, &archives, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_strings_count(archives), 0u);
	publisher_selections_free(&files);
	publisher_strings_free(&archives);
}

}
