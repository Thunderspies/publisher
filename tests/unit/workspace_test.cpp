#include "../support.hpp"
#include "../fingerprint_support.hpp"
#include <publisher/publisher.h>
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <cstdlib>
#include <cstring>
#include <vector>
#ifdef _WIN32
#include <process.h>
#endif

namespace fs = std::filesystem;

namespace {

class WorkspaceTest : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "workspace";
	fs::path repository = temporary.path / "objects";
	publisher_workspace *workspace = nullptr;
	publisher_error error{};

	void SetUp() override
	{
		publisher_init_options options{};
		std::string primary = repository.string();
		options.file_repository = primary.c_str();
		ASSERT_EQ(publisher_workspace_init(root.string().c_str(),
			&options, nullptr, nullptr, &workspace, &error),
			PUBLISHER_OK) << error.message;
	}

	void TearDown() override
	{
		publisher_workspace_close(&workspace);
	}

	std::string ingest(const char *name, const char *content = "content",
		publisher_file_kind kind = PUBLISHER_ASSET)
	{
		auto source = temporary.path / "sources" / name;
		publisher_test::write(source, content);
		publisher_version *version = nullptr;
		publisher_header_recipe recipe{PUBLISHER_HEADER_NONE, 0, 0};
		const auto compression = kind == PUBLISHER_LOOSE
			? PUBLISHER_COMPRESSION_NEVER
			: PUBLISHER_COMPRESSION_AUTO;
		EXPECT_EQ(publisher_capture_version(repository.string().c_str(),
			source.string().c_str(), name, &recipe, compression,
			nullptr, nullptr, &version,
			&error), PUBLISHER_OK) << error.message;
		std::string identity = version
			? publisher_version_info(version)->version : "";
		publisher_version_free(&version);
		return identity;
	}

	void select(const char *name, const std::string &version,
		const char *archive = nullptr,
		publisher_file_kind kind = PUBLISHER_ASSET)
	{
		publisher_select_options options{kind, archive};
		ASSERT_EQ(publisher_workspace_select(workspace, name,
			version.c_str(), &options, nullptr, nullptr, &error),
			PUBLISHER_OK) << error.message;
	}

	publisher_release *commit(const char *name)
	{
		publisher_release *release = nullptr;
		EXPECT_EQ(publisher_workspace_commit(workspace, name, nullptr,
			nullptr, &release, &error), PUBLISHER_OK)
			<< error.message;
		return release;
	}

	void sql(const std::string &query)
	{
		sqlite3 *database = nullptr;
		ASSERT_EQ(sqlite3_open((root / ".publisher/state.sqlite3")
			.string().c_str(), &database), SQLITE_OK);
		EXPECT_EQ(sqlite3_exec(database, query.c_str(), nullptr,
			nullptr, nullptr), SQLITE_OK)
			<< sqlite3_errmsg(database);
		sqlite3_close(database);
	}

	std::vector<std::string> changes()
	{
		publisher_changes *result = nullptr;
		EXPECT_EQ(publisher_workspace_status(workspace, nullptr,
			nullptr, &result, &error), PUBLISHER_OK)
			<< error.message;
		std::vector<std::string> names;
		for (size_t i = 0; i < publisher_changes_count(result); ++i)
			names.push_back(publisher_changes_data(result)[i].name);
		publisher_changes_free(&result);
		return names;
	}
};

TEST_F(WorkspaceTest, ExternalRepositoryDoesNotCreateUnusedFilesRoot)
{
	EXPECT_FALSE(fs::exists(root / "files"));
	EXPECT_TRUE(fs::is_directory(repository / "objects"));
	EXPECT_TRUE(fs::is_directory(root / "releases/snapshots"));
}

TEST_F(WorkspaceTest, RepositoryAccessorPreservesExternalRootAfterReopen)
{
	const char *borrowed = publisher_workspace_repository(workspace);
	ASSERT_NE(borrowed, nullptr);
	EXPECT_EQ(fs::u8path(borrowed), fs::absolute(repository));
	std::string retained = borrowed;
	publisher_workspace_close(&workspace);
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_STREQ(publisher_workspace_repository(workspace),
		retained.c_str());
}

TEST(WorkspaceRepository, DefaultRootIsAbsoluteAndNullReturnsNull)
{
	EXPECT_EQ(publisher_workspace_repository(nullptr), nullptr);
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "default-workspace";
	publisher_workspace *workspace = nullptr;
	publisher_error error{};
	ASSERT_EQ(publisher_workspace_init(root.u8string().c_str(), nullptr,
		nullptr, nullptr, &workspace, &error), PUBLISHER_OK)
		<< error.message;
	const char *borrowed = publisher_workspace_repository(workspace);
	ASSERT_NE(borrowed, nullptr);
	EXPECT_EQ(fs::u8path(borrowed), fs::absolute(root / "files"));
	publisher_workspace_close(&workspace);
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(root / "files"));
	publisher_workspace_close(&workspace);
}

TEST_F(WorkspaceTest, IngestingAloneDoesNotSelectAnything)
{
	ingest("bin/costume.bin");
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_count(selected), 0u);
	EXPECT_TRUE(changes().empty());
	publisher_selections_free(&selected);
}

TEST_F(WorkspaceTest, SelectionAndCommitNeverReadSourceFiles)
{
	auto version = ingest("bin/costume.bin", "first");
	select("BIN\\COSTUME.BIN", version);
	fs::remove_all(temporary.path / "sources");
	EXPECT_EQ(changes(), std::vector<std::string>{"bin/costume.bin"});
	auto *release = commit("base");
	ASSERT_NE(release, nullptr);
	auto *info = publisher_release_info_get(release);
	ASSERT_EQ(info->entry_count, 1u);
	EXPECT_STREQ(info->entries[0].version, version.c_str());
	EXPECT_TRUE(changes().empty());
	publisher_release_free(&release);
}

TEST_F(WorkspaceTest, SourceEditsAndNewIngestionDoNotChangeExactSelection)
{
	auto first = ingest("bin/costume.bin", "first");
	select("bin/costume.bin", first);
	publisher_release *release = commit("first");
	publisher_release_free(&release);
	auto second = ingest("bin/costume.bin", "second");
	ASSERT_NE(first, second);
	EXPECT_TRUE(changes().empty());
	release = commit("unchanged");
	EXPECT_STREQ(publisher_release_info_get(release)->entries[0].version,
		first.c_str());
	publisher_release_free(&release);
	select("bin/costume.bin", second);
	EXPECT_EQ(changes(), std::vector<std::string>{"bin/costume.bin"});
}

TEST_F(WorkspaceTest, OfflineSelectionDoesNotRequirePublicMetadata)
{
	auto version = publisher_test::empty_fingerprint("bin/external.bin");
	select("bin/external.bin", version);
	auto *release = commit("offline");
	EXPECT_EQ(publisher_release_info_get(release)->entry_count, 1u);
	publisher_release_free(&release);
}

TEST_F(WorkspaceTest, SelectingWrongNameDoesNotChangeDraft)
{
	auto version = ingest("bin/costume.bin");
	EXPECT_EQ(publisher_workspace_select(workspace, "bin/other.bin",
		version.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_TRUE(changes().empty());
}

TEST_F(WorkspaceTest, SelectionPreservesPlacementUnlessExplicitlyChanged)
{
	auto first = ingest("file", "first");
	auto second = ingest("file", "second");
	select("file", first, "piggs/custom.hogg");
	ASSERT_EQ(publisher_workspace_select(workspace, "file", second.c_str(),
		nullptr, nullptr, nullptr, &error), PUBLISHER_OK);
	auto *release = commit("placed");
	EXPECT_STREQ(publisher_release_info_get(release)->entries[0].archive,
		"piggs/custom.hogg");
	publisher_release_free(&release);
}

TEST_F(WorkspaceTest, PlacementOnlyChangeAppearsInStatusAndDiff)
{
	auto version = ingest("file");
	select("file", version, "piggs/first.hogg");
	auto *release = commit("first");
	publisher_release_free(&release);
	select("file", version, "piggs/second.hogg");
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
	release = commit("second");
	publisher_release_free(&release);
	publisher_changes *diff = nullptr;
	ASSERT_EQ(publisher_workspace_diff(workspace, "first", "second",
		&diff, &error), PUBLISHER_OK);
	ASSERT_EQ(publisher_changes_count(diff), 1u);
	EXPECT_EQ(version.substr(0, 64),
		publisher_changes_data(diff)[0].name);
	publisher_changes_free(&diff);
}

TEST_F(WorkspaceTest, RemovalChangesDraftWithoutDeletingStoredVersion)
{
	auto version = ingest("file");
	select("file", version);
	auto *release = commit("before");
	publisher_release_free(&release);
	ASSERT_EQ(publisher_workspace_remove(workspace, "FILE", &error),
		PUBLISHER_OK);
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
	EXPECT_TRUE(fs::exists(repository / "versions" / (version + ".json")));
	release = commit("after");
	EXPECT_EQ(publisher_release_info_get(release)->entry_count, 0u);
	publisher_release_free(&release);
}

TEST_F(WorkspaceTest, ImportedSnapshotCommitsOfflineAndStartsClean)
{
	auto version = publisher_test::empty_fingerprint("file");
	select("file", version);
	auto *release = commit("base");
	publisher_release_free(&release);
	publisher_workspace *other = nullptr;
	publisher_init_options options{};
	auto release_root = (root / "releases").string();
	options.release_repository = release_root.c_str();
	options.release = "base";
	ASSERT_EQ(publisher_workspace_init((temporary.path / "import").string()
		.c_str(), &options, nullptr, nullptr, &other, &error),
		PUBLISHER_OK) << error.message;
	publisher_changes *status = nullptr;
	ASSERT_EQ(publisher_workspace_status(other, nullptr, nullptr, &status,
		&error), PUBLISHER_OK);
	EXPECT_EQ(publisher_changes_count(status), 0u);
	publisher_changes_free(&status);
	ASSERT_EQ(publisher_workspace_commit(other, "next", nullptr, nullptr,
		&release, &error), PUBLISHER_OK);
	EXPECT_STREQ(publisher_release_info_get(release)->entries[0].version,
		version.c_str());
	publisher_release_free(&release);
	publisher_workspace_close(&other);
}

class WorkspaceReleaseFile : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "workspace";
	fs::path manifest = temporary.path /
		fs::u8path(u8"Downloaded \u00e9/base.json");
	publisher_workspace *workspace = nullptr;
	publisher_error error{};
	std::string asset = publisher_test::empty_fingerprint("file");
	std::string loose = publisher_test::empty_fingerprint("game.exe");

	void SetUp() override
	{
		publisher_release_entry entries[] = {
			{"file", asset.c_str(), PUBLISHER_ASSET,
			 "piggs/base.hogg"},
			{"game.exe", loose.c_str(), PUBLISHER_LOOSE, nullptr}
		};
		const char *archives[] = {
			"piggs/base.hogg", "piggs/empty.hogg"
		};
		const char *arguments[] = {"", "literal value", "\"quoted\""};
		publisher_release_info info{};
		info.name = "original";
		info.entries = entries;
		info.entry_count = 2;
		info.archives = archives;
		info.archive_count = 2;
		info.entrypoint = "game.exe";
		info.run_arguments = arguments;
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

	publisher_status initialize(const std::string &path,
		publisher_progress_fn progress = nullptr, void *state = nullptr)
	{
		publisher_init_options options{};
		options.release_file = path.c_str();
		return publisher_workspace_init(root.u8string().c_str(),
			&options, progress, state, &workspace, &error);
	}
};

TEST_F(WorkspaceReleaseFile, ImportedDigestKeysRemainEditableOffline)
{
	ASSERT_EQ(initialize(manifest.u8string()), PUBLISHER_OK)
		<< error.message;
	publisher_select_options placement = {PUBLISHER_ASSET,
		"piggs/moved.hogg"};
	auto next = asset;
	next.back() = next.back() == '0' ? '1' : '0';
	ASSERT_EQ(PUBLISHER_OK, publisher_workspace_select(workspace, "file",
		next.c_str(), &placement, nullptr, nullptr, &error))
		<< error.message;
	publisher_selections *selected = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_workspace_selections(workspace,
		&selected, &error)) << error.message;
	EXPECT_EQ(2u, publisher_selections_count(selected));
	publisher_selections_free(&selected);
	publisher_workspace_close(&workspace);
	ASSERT_EQ(PUBLISHER_OK, publisher_workspace_open(root.u8string()
		.c_str(), &workspace, &error)) << error.message;
	ASSERT_EQ(PUBLISHER_OK, publisher_workspace_remove(workspace,
		"game.exe", &error)) << error.message;
	publisher_launch_settings *launch = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_workspace_launch_settings(workspace,
		&launch, &error)) << error.message;
	EXPECT_EQ(nullptr, publisher_launch_settings_info(launch)->entrypoint);
	publisher_launch_settings_free(&launch);
	auto digest = next.substr(0, 64);
	ASSERT_EQ(PUBLISHER_OK, publisher_workspace_remove(workspace,
		digest.c_str(), &error)) << error.message;
	publisher_release *release = nullptr;
	ASSERT_EQ(PUBLISHER_OK, publisher_workspace_commit(workspace,
		"empty", nullptr, nullptr, &release, &error)) << error.message;
	EXPECT_EQ(0u, publisher_release_info_get(release)->entry_count);
	publisher_release_free(&release);
}

TEST_F(WorkspaceReleaseFile, RenamedLocalManifestImportsCompleteCleanBaseline)
{
	ASSERT_EQ(initialize(manifest.u8string()), PUBLISHER_OK)
		<< error.message;
	EXPECT_TRUE(fs::is_empty(root / "files/objects"));
	EXPECT_TRUE(fs::is_empty(root / "files/versions"));
	EXPECT_TRUE(fs::is_empty(root / "releases/snapshots"));
	EXPECT_TRUE(fs::is_empty(root / "releases/channels"));
	publisher_changes *changes = nullptr;
	ASSERT_EQ(publisher_workspace_status(workspace, nullptr, nullptr,
		&changes, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_changes_count(changes), 0u);
	publisher_changes_free(&changes);
	fs::remove_all(manifest.parent_path());
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_workspace_commit(workspace, "derived", nullptr,
		nullptr, &release, &error), PUBLISHER_OK) << error.message;
	const auto *info = publisher_release_info_get(release);
	ASSERT_NE(info, nullptr);
	ASSERT_EQ(info->entry_count, 2u);
	EXPECT_STREQ(info->entries[0].version, asset.c_str());
	EXPECT_STREQ(info->entries[0].archive, "piggs/base.hogg");
	EXPECT_STREQ(info->entries[1].version, loose.c_str());
	EXPECT_EQ(info->entries[1].archive, nullptr);
	ASSERT_EQ(info->archive_count, 2u);
	EXPECT_STREQ(info->archives[1], "piggs/empty.hogg");
	EXPECT_STREQ(info->entrypoint, "game.exe");
	ASSERT_EQ(info->run_argument_count, 3u);
	EXPECT_STREQ(info->run_arguments[0], "");
	EXPECT_STREQ(info->run_arguments[1], "literal value");
	EXPECT_STREQ(info->run_arguments[2], "\"quoted\"");
	publisher_release_free(&release);
}

TEST_F(WorkspaceReleaseFile, RelativeNativePathResolvesAtInitialization)
{
	const auto relative = manifest.lexically_relative(temporary.path)
		.u8string();
	const auto original = fs::current_path();
	fs::current_path(temporary.path);
	const auto status = initialize(relative);
	fs::current_path(original);
	ASSERT_EQ(status, PUBLISHER_OK) << error.message;
	publisher_selections *selections = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selections,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_selections_count(selections), 2u);
	publisher_selections_free(&selections);
}

TEST_F(WorkspaceReleaseFile, InvalidModesFailWithoutCreatingWorkspace)
{
	std::string file = manifest.u8string();
	for (int mode = 0; mode < 5; ++mode) {
		SCOPED_TRACE(mode);
		publisher_init_options options{};
		options.release_file = file.c_str();
		if (mode == 0)
			options.release_repository = "collection";
		if (mode == 1)
			options.release = "base";
		if (mode == 2)
			options.channel = "live";
		if (mode == 3)
			options.release_file = "";
		if (mode == 4)
			options.release_file =
				"https://example.invalid/base.json";
		EXPECT_EQ(publisher_workspace_init(root.u8string().c_str(),
			&options, nullptr, nullptr, &workspace, &error),
			PUBLISHER_INVALID) << error.message;
		EXPECT_EQ(workspace, nullptr);
		EXPECT_FALSE(fs::exists(root));
		publisher_workspace_close(&workspace);
	}
}

TEST_F(WorkspaceReleaseFile, InvalidInputsFailBeforeCreatingWorkspace)
{
	for (int mode = 0; mode < 5; ++mode) {
		SCOPED_TRACE(mode);
		fs::path input = manifest;
		if (mode == 0)
			input = manifest.parent_path() / "missing.json";
		if (mode == 1)
			input = manifest.parent_path();
		if (mode == 2)
			publisher_test::write(input, "invalid json");
		if (mode == 3)
			publisher_test::write(input,
				"{\"schema\":\"publisher.channel/1\"}");
		if (mode == 4)
			fs::resize_file(input, 256u * 1024u * 1024u + 1u);
		EXPECT_NE(initialize(input.u8string()), PUBLISHER_OK);
		EXPECT_EQ(workspace, nullptr);
		EXPECT_FALSE(fs::exists(root));
		publisher_workspace_close(&workspace);
	}
}

TEST_F(WorkspaceReleaseFile, CancellationDuringReadCreatesNoWorkspace)
{
	bool read = false;
	auto cancel = [](const publisher_progress *event, void *opaque) {
		if (strcmp(event->phase, "transfer"))
			return 1;
		*static_cast<bool *>(opaque) = true;
		return 0;
	};
	EXPECT_EQ(initialize(manifest.u8string(), cancel, &read),
		PUBLISHER_CANCELLED);
	EXPECT_TRUE(read);
	EXPECT_EQ(workspace, nullptr);
	EXPECT_FALSE(fs::exists(root));
}

TEST_F(WorkspaceReleaseFile, LinkedManifestIsRejectedWithoutCreatingWorkspace)
{
	std::error_code code;
	fs::path link = manifest.parent_path() / "linked.json";
	fs::create_symlink(manifest, link, code);
	if (code)
		GTEST_SKIP() << "Cannot create native symlink: "
			<< code.message();
	EXPECT_NE(initialize(link.u8string()), PUBLISHER_OK);
	EXPECT_EQ(workspace, nullptr);
	EXPECT_FALSE(fs::exists(root));
}

TEST_F(WorkspaceTest, DuplicateReleaseNamesFailAndKeepBaseline)
{
	select("file", publisher_test::empty_fingerprint("file"));
	auto *release = commit("same");
	publisher_release_free(&release);
	ASSERT_EQ(publisher_workspace_remove(workspace, "file", &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_workspace_commit(workspace, "same", nullptr,
		nullptr, &release, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
}

TEST_F(WorkspaceTest, CommitAcquiresWriterLockBeforeReadingTheSnapshot)
{
	std::string database, signals;
	auto arguments = testing::internal::GetArgvs();
	for (const auto &argument : arguments) {
		const std::string db = "--publisher-lock-database=";
		const std::string ready = "--publisher-lock-signals=";
		if (argument.compare(0, db.size(), db) == 0)
			database = argument.substr(db.size());
		if (argument.compare(0, ready.size(), ready) == 0)
			signals = argument.substr(ready.size());
	}
	if (!database.empty()) {
		sqlite3 *writer = nullptr;
		ASSERT_EQ(sqlite3_open(database.c_str(), &writer), SQLITE_OK);
		ASSERT_EQ(sqlite3_exec(writer, "BEGIN IMMEDIATE", nullptr,
			nullptr, nullptr), SQLITE_OK);
		auto ready = fs::u8path(signals) / "ready";
		auto release = fs::u8path(signals) / "release";
		publisher_test::write(ready, "locked");
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(30);
		while (!fs::exists(release) &&
			std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(
				std::chrono::milliseconds(5));
		EXPECT_TRUE(fs::exists(release));
		EXPECT_EQ(sqlite3_exec(writer, "ROLLBACK", nullptr, nullptr,
			nullptr), SQLITE_OK);
		sqlite3_close(writer);
		return;
	}
	auto version = ingest("file.bin");
	select("file.bin", version);
	sql("UPDATE working SET version='malformed'");
	auto signal_root = temporary.path / "lock-signals";
	fs::create_directories(signal_root);
	std::string filter = "--gtest_filter=WorkspaceTest."
		"CommitAcquiresWriterLockBeforeReadingTheSnapshot";
	std::string db_argument = "--publisher-lock-database=" +
		(root / ".publisher/state.sqlite3").u8string();
	std::string signal_argument = "--publisher-lock-signals=" +
		signal_root.u8string();
	int child_result = -1;
	std::thread child([&] {
#ifdef _WIN32
		auto executable = fs::u8path(arguments[0]).native();
		auto wide_filter = fs::u8path(filter).native();
		auto wide_database = fs::u8path(db_argument).native();
		auto wide_signals = fs::u8path(signal_argument).native();
		const wchar_t *args[] = {executable.c_str(),
			wide_filter.c_str(), wide_database.c_str(),
			wide_signals.c_str(), nullptr};
		child_result = (int)_wspawnv(_P_WAIT, executable.c_str(), args);
#else
		auto quote = [](const std::string &value) {
			std::string result = "'";
			for (char byte : value)
				result += byte == '\'' ? "'\\''"
					: std::string(1, byte);
			return result + "'";
		};
		std::string command = quote(arguments[0]) + " " +
			quote(filter) + " " + quote(db_argument) + " " +
			quote(signal_argument);
		child_result = std::system(command.c_str());
#endif
	});
	auto deadline = std::chrono::steady_clock::now() +
		std::chrono::seconds(30);
	while (!fs::exists(signal_root / "ready") &&
		std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	EXPECT_TRUE(fs::exists(signal_root / "ready"));
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_workspace_commit(workspace, "locked", nullptr,
		nullptr, &release, &error), PUBLISHER_BUSY);
	EXPECT_EQ(release, nullptr);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/locked.json"));
	std::ofstream released(signal_root / "release");
	released << "release";
	released.close();
	child.join();
	EXPECT_EQ(child_result, 0);
	sql("UPDATE working SET version='" + version + "'");
	release = commit("locked");
	publisher_release_free(&release);
}

TEST_F(WorkspaceTest, PreviewDoesNotPublishOrAdvanceBaseline)
{
	select("file", publisher_test::empty_fingerprint("file"));
	publisher_changes *preview = nullptr;
	ASSERT_EQ(publisher_workspace_preview(workspace, "preview", nullptr,
		nullptr, &preview, &error), PUBLISHER_OK);
	EXPECT_EQ(publisher_changes_count(preview), 1u);
	publisher_changes_free(&preview);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/preview.json"));
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
}

TEST_F(WorkspaceTest, EditTargetPersistsAndOnlyItCanBeReplaced)
{
	auto *release = commit("first");
	publisher_release_free(&release);
	release = commit("second");
	publisher_release_free(&release);
	char editing[65];
	ASSERT_EQ(publisher_workspace_editing(workspace, editing, &error),
		PUBLISHER_OK);
	EXPECT_STREQ(editing, "");
	ASSERT_EQ(publisher_workspace_edit(workspace, "first", 0, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	publisher_workspace_close(&workspace);
	ASSERT_EQ(publisher_workspace_open(root.string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_editing(workspace, editing, &error),
		PUBLISHER_OK);
	EXPECT_STREQ(editing, "first");
	select("file", publisher_test::empty_fingerprint("file"));
	publisher_changes *preview = nullptr;
	ASSERT_EQ(publisher_workspace_preview(workspace, "first", nullptr,
		nullptr, &preview, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_changes_count(preview), 1u);
	publisher_changes_free(&preview);
	EXPECT_EQ(publisher_workspace_commit(workspace, "second", nullptr,
		nullptr, &release, &error), PUBLISHER_CONFLICT);
	ASSERT_EQ(release, nullptr);
	release = commit("first");
	ASSERT_NE(release, nullptr);
	EXPECT_EQ(publisher_release_info_get(release)->entry_count, 1u);
	publisher_release_free(&release);
	EXPECT_TRUE(changes().empty());
	ASSERT_EQ(publisher_workspace_editing(workspace, editing, &error),
		PUBLISHER_OK);
	EXPECT_STREQ(editing, "first");
	ASSERT_EQ(publisher_workspace_remove(workspace, "file", &error),
		PUBLISHER_OK);
	release = commit("first");
	ASSERT_NE(release, nullptr);
	EXPECT_EQ(publisher_release_info_get(release)->entry_count, 0u);
	publisher_release_free(&release);
	release = commit("third");
	publisher_release_free(&release);
	ASSERT_EQ(publisher_workspace_editing(workspace, editing, &error),
		PUBLISHER_OK);
	EXPECT_STREQ(editing, "");
}

TEST_F(WorkspaceTest, CancelledEditKeepsDraftBaselineAndEditTarget)
{
	auto *release = commit("first");
	publisher_release_free(&release);
	release = commit("second");
	publisher_release_free(&release);
	ASSERT_EQ(publisher_workspace_edit(workspace, "first", 0, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	select("file", publisher_test::empty_fingerprint("file"));
	auto cancel = [](const publisher_progress *event, void *) -> int {
		return strcmp(event->phase, "reset draft") != 0;
	};
	EXPECT_EQ(publisher_workspace_edit(workspace, "second", 1, cancel,
		nullptr, &error), PUBLISHER_CANCELLED) << error.message;
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
	char editing[65];
	ASSERT_EQ(publisher_workspace_editing(workspace, editing, &error),
		PUBLISHER_OK);
	EXPECT_STREQ(editing, "first");
}

TEST_F(WorkspaceTest, EditRefusesToOverwriteAChangedPublication)
{
	auto *release = commit("first");
	publisher_release_free(&release);
	ASSERT_EQ(publisher_workspace_edit(workspace, "first", 0, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	select("file", publisher_test::empty_fingerprint("file"));

	auto manifest = root / "releases/snapshots/first.json";
	auto original = publisher_test::read(manifest);
	publisher_release_info other{};
	other.name = "first";
	const char *archives[] = {"another.hogg"};
	other.archives = archives;
	other.archive_count = 1;
	publisher_buffer *encoded = nullptr;
	ASSERT_EQ(publisher_release_encode(&other, &encoded, &error),
		PUBLISHER_OK);
	std::string published(
		static_cast<const char *>(publisher_buffer_data(encoded)),
		publisher_buffer_size(encoded));
	publisher_buffer_free(&encoded);
	publisher_test::write(manifest, published);

	publisher_changes *preview = nullptr;
	EXPECT_EQ(publisher_workspace_preview(workspace, "first", nullptr,
		nullptr, &preview, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(preview, nullptr);
	publisher_test::write(manifest, original);
	struct ExternalWriter {
		const fs::path &manifest;
		const std::string &published;
	} writer{manifest, published};
	auto replace = [](const publisher_progress *event, void *opaque) {
		auto *writer = static_cast<ExternalWriter *>(opaque);
		if (!strcmp(event->phase, "publish"))
			publisher_test::write(writer->manifest,
				writer->published);
		return 1;
	};
	EXPECT_EQ(publisher_workspace_commit(workspace, "first", replace,
		&writer, &release, &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(publisher_test::read(manifest), published);
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
}

TEST_F(WorkspaceTest, CancelledReplacementLeavesPublishedManifestIntact)
{
	auto *release = commit("first");
	publisher_release_free(&release);
	ASSERT_EQ(publisher_workspace_edit(workspace, "first", 0, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	select("file", publisher_test::empty_fingerprint("file"));
	auto manifest = root / "releases/snapshots/first.json";
	auto before = publisher_test::read(manifest);
	auto cancel = [](const publisher_progress *event, void *) -> int {
		return strcmp(event->phase, "publish") != 0;
	};
	EXPECT_EQ(publisher_workspace_commit(workspace, "first", cancel,
		nullptr, &release, &error), PUBLISHER_CANCELLED);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(publisher_test::read(manifest), before);
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
}

TEST_F(WorkspaceTest, CanRetryReplacementAfterBaselineFailure)
{
	auto *release = commit("first");
	publisher_release_free(&release);
	ASSERT_EQ(publisher_workspace_edit(workspace, "first", 0, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	select("file", publisher_test::empty_fingerprint("file"));
	sql("CREATE TRIGGER reject_baseline BEFORE INSERT ON baseline "
		"BEGIN SELECT RAISE(ABORT,'test baseline failure'); END");
	EXPECT_EQ(publisher_workspace_commit(workspace, "first", nullptr,
		nullptr, &release, &error), PUBLISHER_IO);
	EXPECT_EQ(release, nullptr);
	EXPECT_NE(std::string(error.message).find("was updated"),
		std::string::npos);
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
	const auto releases = (root / "releases").string();
	ASSERT_EQ(publisher_read_release(releases.c_str(), "first", nullptr,
		nullptr, &release, &error), PUBLISHER_OK);
	ASSERT_NE(release, nullptr);
	EXPECT_EQ(publisher_release_info_get(release)->entry_count, 1u);
	publisher_release_free(&release);
	sql("DROP TRIGGER reject_baseline");
	release = commit("first");
	publisher_release_free(&release);
	EXPECT_TRUE(changes().empty());
}

TEST_F(WorkspaceTest, OpenRetainsConfiguredRepositoryAndExactDraft)
{
	auto version = ingest("file");
	select("file", version);
	publisher_workspace_close(&workspace);
	ASSERT_EQ(publisher_workspace_open(root.string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_verify(workspace, nullptr, nullptr,
		nullptr, &error), PUBLISHER_OK) << error.message;
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK);
	ASSERT_EQ(publisher_selections_count(selected), 1u);
	EXPECT_STREQ(publisher_selections_data(selected)[0].version,
		version.c_str());
	publisher_selections_free(&selected);
}

TEST_F(WorkspaceTest, VerifyChecksSharedRootAndReportsExternalReferences)
{
	auto version = ingest("local");
	select("local", version);
	select("external", publisher_test::empty_fingerprint("external"));
	uint64_t counts[2]{};
	auto progress = [](const publisher_progress *event, void *state) {
		auto *counts = static_cast<uint64_t *>(state);
		if (!strcmp(event->phase, "verify-local"))
			counts[0] = event->completed;
		if (!strcmp(event->phase, "verify-external"))
			counts[1] = event->completed;
		return 1;
	};
	ASSERT_EQ(publisher_workspace_verify(workspace, nullptr, progress,
		counts, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(counts[0], 1u);
	EXPECT_EQ(counts[1], 1u);
	fs::remove_all(repository / "objects");
	EXPECT_EQ(publisher_workspace_verify(workspace, nullptr, nullptr,
		nullptr, &error), PUBLISHER_NOT_FOUND);
}

TEST_F(WorkspaceTest, LaunchSettingsAreExactAndOwnedAcrossChanges)
{
	auto version = ingest("game.exe", "executable", PUBLISHER_LOOSE);
	select("game.exe", version, nullptr, PUBLISHER_LOOSE);
	const char *arguments[] = {"-test", "space argument"};
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, "GAME.EXE",
		arguments, 2, &error), PUBLISHER_OK);
	publisher_launch_settings *settings = nullptr;
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &settings,
		&error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_remove(workspace, "game.exe", &error),
		PUBLISHER_OK);
	publisher_workspace_close(&workspace);
	auto *info = publisher_launch_settings_info(settings);
	EXPECT_STREQ(info->entrypoint, "game.exe");
	ASSERT_EQ(info->run_argument_count, 2u);
	EXPECT_STREQ(info->run_arguments[1], "space argument");
	publisher_launch_settings_free(&settings);
}

TEST_F(WorkspaceTest, AssetCannotBeEntrypoint)
{
	select("asset", publisher_test::empty_fingerprint("asset"));
	EXPECT_EQ(publisher_workspace_entrypoint(workspace, "asset", nullptr,
		0, &error), PUBLISHER_INVALID);
}

TEST_F(WorkspaceTest, ChannelsStayExplicit)
{
	auto *release = commit("empty");
	publisher_release_free(&release);
	publisher_channels *channels = nullptr;
	ASSERT_EQ(publisher_workspace_channels(workspace, &channels, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_channels_count(channels), 0u);
	publisher_channels_free(&channels);
	ASSERT_EQ(publisher_workspace_channel_set(workspace, "live", "empty",
		&error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_channel_remove(workspace, "live", &error),
		PUBLISHER_OK);
}

TEST_F(WorkspaceTest, CancellationPreservesDraftAndDoesNotPublish)
{
	select("file", publisher_test::empty_fingerprint("file"));
	auto cancel = [](const publisher_progress *, void *) { return 0; };
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_workspace_commit(workspace, "cancelled", cancel,
		nullptr, &release, &error), PUBLISHER_CANCELLED);
	EXPECT_EQ(release, nullptr);
	EXPECT_FALSE(fs::exists(root / "releases/snapshots/cancelled.json"));
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
}

TEST_F(WorkspaceTest, ReentrantReadsReturnBusy)
{
	struct State {
		publisher_workspace *workspace;
		bool called;
	} state{workspace, false};
	auto progress = [](const publisher_progress *, void *opaque) {
		auto *state = static_cast<State *>(opaque);
		publisher_changes *result = nullptr;
		EXPECT_EQ(publisher_workspace_status(state->workspace, nullptr,
			nullptr, &result, nullptr), PUBLISHER_BUSY);
		EXPECT_EQ(result, nullptr);
		state->called = true;
		return 1;
	};
	publisher_changes *result = nullptr;
	EXPECT_EQ(publisher_workspace_status(workspace, progress, &state,
		&result, &error), PUBLISHER_OK);
	EXPECT_TRUE(state.called);
	publisher_changes_free(&result);
}

TEST_F(WorkspaceTest, FailedRemovalRollsBackSelectionAndLaunchChanges)
{
	select("file", publisher_test::empty_fingerprint("file"));
	sqlite3 *database = nullptr;
	ASSERT_EQ(sqlite3_open((root / ".publisher/state.sqlite3").string()
		.c_str(), &database), SQLITE_OK);
	ASSERT_EQ(sqlite3_exec(database,
		"CREATE TRIGGER reject_edit BEFORE INSERT ON edited "
		"BEGIN SELECT RAISE(ABORT,'test edit failure'); END",
		nullptr, nullptr, nullptr), SQLITE_OK);
	sqlite3_close(database);
	EXPECT_EQ(publisher_workspace_remove(workspace, "file", &error),
		PUBLISHER_IO);
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_count(selected), 1u);
	publisher_selections_free(&selected);
}

TEST_F(WorkspaceTest, PublishedReleaseSurvivesBaselineFailureWithDiagnostic)
{
	select("file", publisher_test::empty_fingerprint("file"));
	sqlite3 *database = nullptr;
	ASSERT_EQ(sqlite3_open((root / ".publisher/state.sqlite3").string()
		.c_str(), &database), SQLITE_OK);
	ASSERT_EQ(sqlite3_exec(database,
		"CREATE TRIGGER reject_baseline BEFORE INSERT ON baseline "
		"BEGIN SELECT RAISE(ABORT,'test baseline failure'); END",
		nullptr, nullptr, nullptr), SQLITE_OK);
	sqlite3_close(database);
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_workspace_commit(workspace, "published", nullptr,
		nullptr, &release, &error), PUBLISHER_IO);
	EXPECT_EQ(release, nullptr);
	EXPECT_EQ(error.native_code, SQLITE_CONSTRAINT);
	EXPECT_NE(std::string(error.message).find("was published"),
		std::string::npos);
	EXPECT_TRUE(fs::exists(root / "releases/snapshots/published.json"));
	EXPECT_EQ(changes(), std::vector<std::string>{"file"});
}

TEST_F(WorkspaceTest, EmptyArchiveLayoutSurvivesRemovalImportAndPublication)
{
	select("file", publisher_test::empty_fingerprint("file"));
	ASSERT_EQ(publisher_workspace_remove(workspace, "file", &error),
		PUBLISHER_OK);
	EXPECT_EQ(changes(), std::vector<std::string>{"(archive layout)"});
	auto *release = commit("empty-archive");
	ASSERT_NE(release, nullptr);
	auto *info = publisher_release_info_get(release);
	ASSERT_EQ(info->archive_count, 1u);
	EXPECT_STREQ(info->archives[0], "piggs/assets.hogg");
	EXPECT_EQ(info->entry_count, 0u);
	EXPECT_TRUE(changes().empty());
	publisher_release_free(&release);
	publisher_init_options options{};
	const auto release_root = (root / "releases").string();
	options.release_repository = release_root.c_str();
	options.release = "empty-archive";
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_init((temporary.path / "copy").string()
		.c_str(), &options, nullptr, nullptr, &other, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_commit(other, "copied", nullptr, nullptr,
		&release, &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_release_info_get(release)->archive_count, 1u);
	EXPECT_STREQ(publisher_release_info_get(release)->archives[0],
		"piggs/assets.hogg");
	publisher_release_free(&release);
	publisher_workspace_close(&other);

	publisher_release_info empty{};
	empty.name = "without-layout";
	ASSERT_EQ(publisher_write_release(release_root.c_str(), &empty,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	publisher_changes *diff = nullptr;
	ASSERT_EQ(publisher_workspace_diff(workspace, "without-layout",
		"empty-archive", &diff, &error), PUBLISHER_OK);
	ASSERT_EQ(publisher_changes_count(diff), 1u);
	EXPECT_STREQ(publisher_changes_data(diff)[0].name,
		"(archive layout)");
	EXPECT_EQ(publisher_changes_data(diff)[0].kind, PUBLISHER_MODIFIED);
	publisher_changes_free(&diff);
}

TEST_F(WorkspaceTest, MalformedPersistedLaunchSettingsClearOutputWithoutWrites)
{
	select("game.exe", publisher_test::empty_fingerprint("game.exe"),
		nullptr, PUBLISHER_LOOSE);
	select("asset.bin", publisher_test::empty_fingerprint("asset.bin"));
	std::vector<std::string> corruptions = {
		"UPDATE settings SET value='{}' WHERE key='arguments'",
		"UPDATE settings SET value='[1]' WHERE key='arguments'",
		"UPDATE settings SET value='[\"a\\u0000b\"]' "
			"WHERE key='arguments'",
		"UPDATE settings SET value='GAME.EXE' WHERE key='entrypoint'",
		"UPDATE settings SET value='missing.exe' "
			"WHERE key='entrypoint'",
		"UPDATE settings SET value='asset.bin' WHERE key='entrypoint'",
		"UPDATE settings SET value='' WHERE key='entrypoint'; "
			"UPDATE settings SET value='[\"orphan\"]' "
			"WHERE key='arguments'",
		"DELETE FROM settings WHERE key='entrypoint'"
	};
	std::string too_many = "[\"\"";
	for (size_t i = 0; i < 4096; ++i)
		too_many += ",\"\"";
	too_many += "]";
	const std::string too_long = "[\"" + std::string(65536, 'x') + "\"]";
	for (const auto &value : {too_many, too_long})
		corruptions.push_back("UPDATE settings SET value='" + value +
			"' WHERE key='arguments'");
	for (size_t i = 0; i < corruptions.size(); ++i) {
		SCOPED_TRACE(i);
		sql("INSERT OR REPLACE INTO settings VALUES"
			"('entrypoint','game.exe'),('arguments','[]')");
		publisher_launch_settings *owned = nullptr;
		ASSERT_EQ(publisher_workspace_launch_settings(workspace, &owned,
			&error), PUBLISHER_OK) << error.message;
		sql(corruptions[i]);
		const auto database = publisher_test::read(
			root / ".publisher/state.sqlite3");
		publisher_launch_settings *result = owned;
		EXPECT_EQ(publisher_workspace_launch_settings(workspace,
			&result, &error), PUBLISHER_INTEGRITY) << error.message;
		EXPECT_EQ(result, nullptr);
		EXPECT_EQ(error.status, PUBLISHER_INTEGRITY);
		EXPECT_EQ(publisher_test::read(
			root / ".publisher/state.sqlite3"), database);
		publisher_launch_settings_free(&owned);
	}
}

TEST_F(WorkspaceTest, CommitHasNoCancellableCallbacksAfterPublication)
{
	select("file", publisher_test::empty_fingerprint("file"));
	fs::path manifest = root / "releases/snapshots/completed.json";
	auto cancel_visible = [](const publisher_progress *, void *opaque) {
		return fs::exists(*static_cast<fs::path *>(opaque)) ? 0 : 1;
	};
	publisher_release *release = nullptr;
	ASSERT_EQ(publisher_workspace_commit(workspace, "completed",
		cancel_visible, &manifest, &release, &error), PUBLISHER_OK)
		<< error.message;
	EXPECT_NE(release, nullptr);
	EXPECT_TRUE(fs::is_regular_file(manifest));
	EXPECT_TRUE(changes().empty());
	publisher_release_free(&release);
}

TEST_F(WorkspaceTest, EntrypointClearAndRemovalClearCurrentArguments)
{
	select("game.exe", publisher_test::empty_fingerprint("game.exe"),
		nullptr, PUBLISHER_LOOSE);
	const char *arguments[] = {"--literal", "", "space argument"};
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe",
		arguments, 3, &error), PUBLISHER_OK);
	publisher_launch_settings *owned = nullptr;
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &owned,
		&error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, nullptr, nullptr, 0,
		&error), PUBLISHER_OK);
	publisher_launch_settings *cleared = nullptr;
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &cleared,
		&error), PUBLISHER_OK);
	EXPECT_EQ(publisher_launch_settings_info(cleared)->entrypoint, nullptr);
	EXPECT_EQ(publisher_launch_settings_info(cleared)->run_argument_count,
		0u);
	publisher_launch_settings_free(&cleared);
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe",
		arguments, 3, &error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_remove(workspace, "game.exe", &error),
		PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_launch_settings(workspace, &cleared,
		&error), PUBLISHER_OK);
	EXPECT_EQ(publisher_launch_settings_info(cleared)->entrypoint, nullptr);
	EXPECT_EQ(publisher_launch_settings_info(cleared)->run_argument_count,
		0u);
	EXPECT_STREQ(publisher_launch_settings_info(owned)->entrypoint,
		"game.exe");
	ASSERT_EQ(publisher_launch_settings_info(owned)->run_argument_count,
		3u);
	EXPECT_STREQ(publisher_launch_settings_info(owned)->run_arguments[1],
		"");
	EXPECT_STREQ(publisher_launch_settings_info(owned)->run_arguments[2],
		"space argument");
	publisher_launch_settings_free(&cleared);
	publisher_launch_settings_free(&owned);
}

TEST(WorkspaceArguments, InvalidOutputsAndHandlesAreRejected)
{
	publisher_error error{};
	publisher_changes *changes = nullptr;
	publisher_release *release = nullptr;
	EXPECT_EQ(publisher_workspace_status(nullptr, nullptr, nullptr,
		&changes, &error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_workspace_commit(nullptr, "name", nullptr, nullptr,
		&release, &error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_workspace_preview(nullptr, "name", nullptr,
		nullptr, &changes, &error), PUBLISHER_INVALID);
	EXPECT_EQ(changes, nullptr);
	EXPECT_EQ(release, nullptr);
	publisher_workspace_close(nullptr);
}

class WorkspaceConnections : public WorkspaceTest {
protected:
	fs::path public_root = temporary.path / "public";

	publisher_repository_connections *connections()
	{
		publisher_repository_connections *result = nullptr;
		EXPECT_EQ(publisher_workspace_repositories(workspace, &result,
			&error), PUBLISHER_OK) << error.message;
		return result;
	}

	void add(const char *name = "public")
	{
		ASSERT_EQ(publisher_workspace_repository_add(workspace, name,
			public_root.u8string().c_str(), &error), PUBLISHER_OK)
			<< error.message;
	}

	std::string public_version(const char *name, const char *content)
	{
		auto source = temporary.path / "public-sources" / name;
		publisher_test::write(source, content);
		publisher_header_recipe recipe{PUBLISHER_HEADER_NONE, 0, 0};
		publisher_version *version = nullptr;
		EXPECT_EQ(publisher_capture_version(
			public_root.u8string().c_str(),
			source.u8string().c_str(), name, &recipe,
			PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr, &version,
			&error), PUBLISHER_OK) << error.message;
		std::string identity = version
			? publisher_version_info(version)->version : "";
		publisher_version_free(&version);
		return identity;
	}
};

TEST_F(WorkspaceConnections, DefaultConnectionHasOwnedSnapshot)
{
	auto *snapshot = connections();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(publisher_repository_connections_count(snapshot), 1u);
	const auto *items = publisher_repository_connections_data(snapshot);
	EXPECT_STREQ(items[0].name, "default");
	EXPECT_EQ(fs::u8path(items[0].path), fs::absolute(repository));
	EXPECT_EQ(items[0].active, 1);
	publisher_workspace_close(&workspace);
	EXPECT_STREQ(items[0].name, "default");
	EXPECT_EQ(fs::u8path(items[0].path), fs::absolute(repository));
	publisher_repository_connections_free(&snapshot);
	EXPECT_EQ(snapshot, nullptr);
	EXPECT_EQ(publisher_repository_connections_count(nullptr), 0u);
	EXPECT_EQ(publisher_repository_connections_data(nullptr), nullptr);
	publisher_repository_connections_free(nullptr);
}

TEST_F(WorkspaceConnections, RegistrationSwitchRenameAndRemovalPersist)
{
	const char *borrowed = publisher_workspace_repository(workspace);
	std::string original = borrowed;
	add();
	EXPECT_FALSE(fs::exists(public_root));
	EXPECT_STREQ(publisher_workspace_repository(workspace),
		original.c_str());
	ASSERT_EQ(publisher_workspace_repository_use(workspace, "public",
		&error), PUBLISHER_OK) << error.message;
	const char *public_borrowed = publisher_workspace_repository(workspace);
	ASSERT_EQ(publisher_workspace_repository_rename(workspace, "public",
		"published", &error), PUBLISHER_OK) << error.message;
	EXPECT_STREQ(borrowed, original.c_str());
	EXPECT_EQ(fs::u8path(public_borrowed), fs::absolute(public_root));
	EXPECT_EQ(publisher_workspace_repository_remove(workspace, "published",
		&error), PUBLISHER_CONFLICT);
	ASSERT_EQ(publisher_workspace_repository_use(workspace, "default",
		&error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_repository_remove(workspace, "published",
		&error), PUBLISHER_OK);
	EXPECT_EQ(fs::u8path(public_borrowed), fs::absolute(public_root));
	EXPECT_STREQ(borrowed, original.c_str());
	add("public-again");
	ASSERT_EQ(publisher_workspace_repository_use(workspace, "public-again",
		&error), PUBLISHER_OK);
	publisher_workspace_close(&workspace);
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	auto *snapshot = connections();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(publisher_repository_connections_count(snapshot), 2u);
	const auto *items = publisher_repository_connections_data(snapshot);
	EXPECT_STREQ(items[0].name, "default");
	EXPECT_EQ(items[0].active, 0);
	EXPECT_STREQ(items[1].name, "public-again");
	EXPECT_EQ(items[1].active, 1);
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(public_root));
	publisher_repository_connections_free(&snapshot);
	EXPECT_TRUE(changes().empty());
}

TEST_F(WorkspaceConnections, RejectsInvalidDuplicateAndMissingConnections)
{
	add();
	for (const char *name : {"", "two words", "../public", "UPPER"})
		EXPECT_EQ(publisher_workspace_repository_add(workspace, name,
			(temporary.path / "other").u8string().c_str(), &error),
			PUBLISHER_INVALID) << name;
	EXPECT_EQ(publisher_workspace_repository_add(workspace, "public",
		(temporary.path / "other").u8string().c_str(), &error),
		PUBLISHER_CONFLICT);
	auto same = public_root.u8string() + "/";
	EXPECT_EQ(publisher_workspace_repository_add(workspace, "duplicate",
		same.c_str(), &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_workspace_repository_add(workspace, "remote",
		"https://example.invalid/files", &error), PUBLISHER_INVALID);
	auto file = temporary.path / "regular-file";
	publisher_test::write(file, "content");
	EXPECT_NE(publisher_workspace_repository_add(workspace, "file",
		file.u8string().c_str(), &error), PUBLISHER_OK);
	EXPECT_EQ(publisher_workspace_repository_use(workspace, "missing",
		&error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(publisher_workspace_repository_remove(workspace, "missing",
		&error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(publisher_workspace_repository_rename(workspace, "missing",
		"new", &error), PUBLISHER_NOT_FOUND);
	EXPECT_EQ(publisher_workspace_repository_rename(workspace, "public",
		"default", &error), PUBLISHER_CONFLICT);
	EXPECT_EQ(publisher_workspace_repository_use(workspace, "default",
		&error), PUBLISHER_OK);
	EXPECT_EQ(publisher_workspace_repository_rename(workspace, "default",
		"default", &error), PUBLISHER_OK);
}

TEST_F(WorkspaceConnections, ConcurrentHandlesDoNotLoseConnectionChanges)
{
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &other,
		&error), PUBLISHER_OK);
	add();
	auto third = temporary.path / "third";
	ASSERT_EQ(publisher_workspace_repository_add(other, "third",
		third.u8string().c_str(), &error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_repository_rename(workspace, "public",
		"published", &error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_repository_use(other, "third", &error),
		PUBLISHER_OK);
	auto *snapshot = connections();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(publisher_repository_connections_count(snapshot), 3u);
	const auto *items = publisher_repository_connections_data(snapshot);
	EXPECT_STREQ(items[1].name, "published");
	EXPECT_STREQ(items[2].name, "third");
	EXPECT_EQ(items[2].active, 1);
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(third));
	publisher_repository_connections_free(&snapshot);
	publisher_workspace_close(&other);
}

TEST_F(WorkspaceConnections, FailedWritePreservesLoadedAndSavedConnections)
{
	add();
	std::string before = publisher_workspace_repository(workspace);
	sql("CREATE TRIGGER reject_connection_update BEFORE INSERT ON settings "
		"WHEN NEW.key='file_repositories' BEGIN "
		"SELECT RAISE(ABORT,'fixture failure'); END");
	EXPECT_NE(publisher_workspace_repository_use(workspace, "public",
		&error), PUBLISHER_OK);
	EXPECT_STREQ(publisher_workspace_repository(workspace), before.c_str());
	sql("DROP TRIGGER reject_connection_update");
	auto *snapshot = connections();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(publisher_repository_connections_count(snapshot), 2u);
	EXPECT_EQ(publisher_repository_connections_data(snapshot)[0].active, 1);
	publisher_repository_connections_free(&snapshot);
}

TEST_F(WorkspaceConnections, LegacyConfigurationIsReadWithoutMigration)
{
	sql("DELETE FROM settings WHERE key='file_repositories'; "
		"CREATE TABLE providers(root TEXT); "
		"INSERT INTO providers VALUES('https://ignored.invalid'); "
		"CREATE TRIGGER reject_settings_insert "
		"BEFORE INSERT ON settings "
		"BEGIN SELECT RAISE(ABORT,'opening must not write'); END");
	publisher_workspace_close(&workspace);
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	auto *snapshot = connections();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(publisher_repository_connections_count(snapshot), 1u);
	EXPECT_STREQ(publisher_repository_connections_data(snapshot)[0].name,
		"default");
	publisher_repository_connections_free(&snapshot);
}

TEST_F(WorkspaceConnections, InvalidSavedConnectionsFailAndClearOutput)
{
	std::string path = repository.generic_u8string();
	std::string row = "{\"name\":\"default\",\"path\":\"" + path + "\"}";
	std::vector<std::string> invalid = {"[]", "{}", "[1]",
		"[{\"name\":\"default\",\"path\":\"relative\"}]",
		"[{\"name\":\"two words\",\"path\":\"/absolute\"}]",
		"[" + row + "," + row + "]",
		"[" + row + ",{\"name\":\"default\",\"path\":\"" + path +
			"/other\"}]",
		"[" + row + ",{\"name\":\"other\",\"path\":\"" + path + "/\"}]",
		"[{\"name\":\"other\",\"path\":\"" + path + "/missing\"}]",
		"[{\"name\":\"de\\u0000fault\",\"path\":\"" + path + "\"}]",
		"[{\"name\":\"default\",\"path\":\"" + path + "\\u0000x\"}]",
		"[{\"name\":\"default\",\"path\":\"" + path + "/../same\"}]",
		"[{\"name\":\"default\",\"path\":\"" + path + "/./same\"}]",
		"[{\"name\":\"default\",\"path\":\"" + path + "//same\"}]"};
	for (const auto &json : invalid) {
		sql("UPDATE settings SET value='" + json +
			"' WHERE key='file_repositories'");
		publisher_repository_connections *snapshot = nullptr;
		EXPECT_EQ(publisher_workspace_repositories(workspace, &snapshot,
			&error), PUBLISHER_INTEGRITY) << json;
		EXPECT_EQ(snapshot, nullptr);
		publisher_workspace_close(&workspace);
		EXPECT_EQ(publisher_workspace_open(root.u8string().c_str(),
			&workspace, &error), PUBLISHER_INTEGRITY) << json;
		EXPECT_EQ(workspace, nullptr);
		sql("UPDATE settings SET value='[" + row +
			"]' WHERE key='file_repositories'");
		ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(),
			&workspace, &error), PUBLISHER_OK) << error.message;
	}
	sql("UPDATE settings SET value=x'5b5d' "
		"WHERE key='file_repositories'");
	publisher_repository_connections *snapshot = nullptr;
	EXPECT_EQ(publisher_workspace_repositories(workspace, &snapshot,
		&error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(snapshot, nullptr);
	publisher_workspace_close(&workspace);
	EXPECT_EQ(publisher_workspace_open(root.u8string().c_str(), &workspace,
		&error), PUBLISHER_INTEGRITY);
	EXPECT_EQ(workspace, nullptr);
}

TEST_F(WorkspaceConnections, AutoKeepsPlacementRegardlessOfActiveRepository)
{
	add();
	auto version = public_version("game.exe", "public executable");
	ASSERT_EQ(publisher_workspace_select(workspace, "game.exe",
		version.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_OK);
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_data(selected)[0].kind, PUBLISHER_ASSET);
	publisher_selections_free(&selected);
	ASSERT_EQ(publisher_workspace_repository_use(workspace, "public",
		&error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_select(workspace, "game.exe",
		version.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_data(selected)[0].kind, PUBLISHER_ASSET);
	publisher_selections_free(&selected);
	ASSERT_EQ(publisher_workspace_remove(workspace, "game.exe", &error),
		PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_select(workspace, "game.exe",
		version.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_data(selected)[0].kind, PUBLISHER_ASSET);
	publisher_selections_free(&selected);
	select("game.exe", version, nullptr, PUBLISHER_LOOSE);
	ASSERT_EQ(publisher_workspace_select(workspace, "game.exe",
		version.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK);
	EXPECT_EQ(publisher_selections_data(selected)[0].kind, PUBLISHER_LOOSE);
	publisher_selections_free(&selected);
}

TEST_F(WorkspaceConnections, VerificationChecksAllPresentCopiesStrictly)
{
	add();
	auto private_version = ingest("private.bin", "private");
	auto shared_version = ingest("shared.bin", "shared");
	auto duplicate = public_version("shared.bin", "shared");
	ASSERT_EQ(duplicate, shared_version);
	auto published = public_version("public.bin", "public");
	select("private.bin", private_version);
	select("shared.bin", shared_version);
	select("public.bin", published);
	select("external.bin",
		publisher_test::empty_fingerprint("external.bin"));
	uint64_t counts[2]{};
	auto progress = [](const publisher_progress *event, void *state) {
		auto *counts = static_cast<uint64_t *>(state);
		if (!strcmp(event->phase, "verify-local"))
			counts[0] = event->completed;
		if (!strcmp(event->phase, "verify-external"))
			counts[1] = event->completed;
		return 1;
	};
	ASSERT_EQ(publisher_workspace_verify(workspace, nullptr, progress,
		counts, &error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(counts[0], 3u);
	EXPECT_EQ(counts[1], 1u);
	std::string public_path = public_root.u8string();
	const char *roots[] = {public_path.c_str()};
	publisher_version *metadata = nullptr;
	ASSERT_EQ(publisher_read_version(roots, 1, "shared.bin",
		shared_version.c_str(), nullptr, nullptr, &metadata, &error),
		PUBLISHER_OK);
	ASSERT_NE(metadata, nullptr);
	fs::remove(public_root / "objects" /
		publisher_version_info(metadata)->sha256);
	publisher_version_free(&metadata);
	EXPECT_EQ(publisher_workspace_verify(workspace, nullptr, nullptr,
		nullptr, &error), PUBLISHER_NOT_FOUND);
	std::string diagnostic = error.message;
	EXPECT_NE(diagnostic.find(public_root.generic_u8string()),
		std::string::npos);
	EXPECT_TRUE(fs::exists(repository / "objects"));
}

TEST_F(WorkspaceConnections, ConnectionSnapshotsSurviveLaterChanges)
{
	add();
	auto *snapshot = connections();
	ASSERT_NE(snapshot, nullptr);
	const auto *items = publisher_repository_connections_data(snapshot);
	ASSERT_EQ(publisher_repository_connections_count(snapshot), 2u);
	ASSERT_EQ(publisher_workspace_repository_rename(workspace, "public",
		"published", &error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_repository_use(workspace, "published",
		&error), PUBLISHER_OK);
	EXPECT_STREQ(items[1].name, "public");
	EXPECT_EQ(items[0].active, 1);
	EXPECT_EQ(items[1].active, 0);
	publisher_repository_connections_free(&snapshot);
}

TEST_F(WorkspaceConnections, LastRemovalAndFirstAdditionKeepBorrowedPathsValid)
{
	const char *borrowed = publisher_workspace_repository(workspace);
	std::string original = borrowed;
	ASSERT_EQ(publisher_workspace_repository_remove(workspace, "default",
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_workspace_repository(workspace), nullptr);
	EXPECT_STREQ(borrowed, original.c_str());
	auto *snapshot = connections();
	ASSERT_NE(snapshot, nullptr);
	EXPECT_EQ(publisher_repository_connections_count(snapshot), 0u);
	EXPECT_EQ(publisher_repository_connections_data(snapshot), nullptr);
	publisher_repository_connections_free(&snapshot);
	add();
	EXPECT_EQ(fs::u8path(publisher_workspace_repository(workspace)),
		fs::absolute(public_root));
	EXPECT_STREQ(borrowed, original.c_str());
	EXPECT_FALSE(fs::exists(public_root));
	EXPECT_TRUE(fs::exists(repository / "objects"));
}

TEST_F(WorkspaceConnections, ZeroRepositoriesCanSelectCommitAndReportUnchecked)
{
	ASSERT_EQ(publisher_workspace_repository_remove(workspace, "default",
		&error), PUBLISHER_OK);
	auto version = publisher_test::empty_fingerprint("external.bin");
	ASSERT_EQ(publisher_workspace_select(workspace, "external.bin",
		version.c_str(), nullptr, nullptr, nullptr, &error),
		PUBLISHER_OK)
		<< error.message;
	uint64_t counts[2]{};
	auto progress = [](const publisher_progress *event, void *state) {
		auto *counts = static_cast<uint64_t *>(state);
		if (!strcmp(event->phase, "verify-local"))
			counts[0] = event->completed;
		if (!strcmp(event->phase, "verify-external"))
			counts[1] = event->completed;
		return 1;
	};
	ASSERT_EQ(publisher_workspace_verify(workspace, nullptr, progress,
		counts, &error), PUBLISHER_OK);
	EXPECT_EQ(counts[0], 0u);
	EXPECT_EQ(counts[1], 1u);
	auto *release = commit("external-only");
	publisher_release_free(&release);
	publisher_workspace_close(&workspace);
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_workspace_repository(workspace), nullptr);
}

#ifdef _WIN32
TEST_F(WorkspaceConnections,
	DeviceNamespaceConfigurationLoadsWithoutRepositoryIo)
{
	std::string absolute = fs::absolute(public_root).generic_u8string();
	ASSERT_GE(absolute.size(), 3u);
	ASSERT_EQ(absolute[1], ':');
	std::string device = "//./" + absolute;
	std::string normal = repository.generic_u8string();
	std::string configured = "[{\"name\":\"default\",\"path\":\"" + normal +
		"\"},{\"name\":\"device\",\"path\":\"" + device + "\"}]";
	sql("UPDATE settings SET value='" + configured +
		"' WHERE key='file_repositories'; UPDATE settings SET value='" +
		device + "' WHERE key='file_repository'");
	EXPECT_FALSE(fs::exists(public_root));
	publisher_workspace_close(&workspace);
	ASSERT_EQ(publisher_workspace_open(root.u8string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_STREQ(publisher_workspace_repository(workspace), device.c_str());
	ASSERT_EQ(publisher_workspace_repository_use(workspace, "default",
		&error), PUBLISHER_OK);
	ASSERT_EQ(publisher_workspace_repository_use(workspace, "device",
		&error), PUBLISHER_OK) << error.message;
	auto *snapshot = connections();
	ASSERT_NE(snapshot, nullptr);
	ASSERT_EQ(publisher_repository_connections_count(snapshot), 2u);
	const auto *items = publisher_repository_connections_data(snapshot);
	EXPECT_STREQ(items[1].name, "device");
	EXPECT_STREQ(items[1].path, device.c_str());
	EXPECT_EQ(items[1].active, 1);
	publisher_repository_connections_free(&snapshot);
	EXPECT_FALSE(fs::exists(public_root));
}
#endif

TEST_F(WorkspaceConnections, ConnectionCallsRejectReentrancyAndBadArguments)
{
	publisher_repository_connections *snapshot = nullptr;
	EXPECT_EQ(publisher_workspace_repositories(nullptr, &snapshot, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(snapshot, nullptr);
	EXPECT_EQ(publisher_workspace_repositories(workspace, nullptr, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(publisher_workspace_repository_add(workspace, "new", nullptr,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_workspace_repository_use(workspace, nullptr,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_workspace_repository_remove(workspace, nullptr,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(publisher_workspace_repository_rename(workspace, "default",
		nullptr, &error), PUBLISHER_INVALID);
	auto progress = [](const publisher_progress *, void *state) {
		auto *workspace = static_cast<publisher_workspace *>(state);
		publisher_error error{};
		publisher_repository_connections *snapshot = nullptr;
		EXPECT_EQ(publisher_workspace_repositories(workspace, &snapshot,
			&error), PUBLISHER_BUSY);
		EXPECT_EQ(snapshot, nullptr);
		EXPECT_EQ(publisher_workspace_repository_use(workspace,
			"default", &error), PUBLISHER_BUSY);
		return 0;
	};
	EXPECT_EQ(publisher_workspace_verify(workspace, nullptr, progress,
		workspace, &error), PUBLISHER_CANCELLED);
}

} // namespace
