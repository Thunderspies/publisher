#include "../support.hpp"
#include "../fingerprint_support.hpp"
#include <publisher/publisher.h>
#include <gtest/gtest.h>
#include <sqlite3.h>
#include <memory>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using StateDatabase = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

static StateDatabase open_state(const fs::path &root)
{
	sqlite3 *database = nullptr;
	auto path = (root / ".publisher/state.sqlite3").string();
	EXPECT_EQ(sqlite3_open_v2(path.c_str(), &database,
		SQLITE_OPEN_READWRITE, nullptr), SQLITE_OK);
	return StateDatabase(database, sqlite3_close);
}

class WorkspaceState : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	fs::path root = temporary.path / "workspace";
	publisher_workspace *workspace = nullptr;
	publisher_error error{};

	void SetUp() override
	{
		ASSERT_EQ(publisher_workspace_init(root.string().c_str(),
			nullptr, nullptr, nullptr, &workspace, &error),
			PUBLISHER_OK);
		publisher_workspace_close(&workspace);
	}

	void TearDown() override
	{
		publisher_workspace_close(&workspace);
	}

	void sql(const std::string &query)
	{
		auto database = open_state(root);
		ASSERT_EQ(sqlite3_exec(database.get(), query.c_str(), nullptr,
			nullptr, nullptr), SQLITE_OK)
			<< sqlite3_errmsg(database.get());
	}

	void unchanged_rejection(publisher_status expected)
	{
		auto path = root / ".publisher/state.sqlite3";
		auto before = publisher_test::read(path);
		for (int attempt = 0; attempt < 2; ++attempt) {
			EXPECT_EQ(publisher_workspace_open(
				root.string().c_str(), &workspace, &error),
				expected) << error.message;
			EXPECT_EQ(workspace, nullptr);
			EXPECT_EQ(publisher_test::read(path), before);
		}
	}
};

TEST_F(WorkspaceState, NewSchemaOmitsTrackingAndProviderTables)
{
	auto database = open_state(root);
	sqlite3_stmt *statement = nullptr;
	ASSERT_EQ(sqlite3_prepare_v2(database.get(),
		"SELECT count(*) FROM sqlite_master WHERE type='table' "
		"AND name IN ('bindings','captures','heads','descriptors',"
		"'providers')",
		-1, &statement, nullptr), SQLITE_OK);
	ASSERT_EQ(sqlite3_step(statement), SQLITE_ROW);
	EXPECT_EQ(sqlite3_column_int(statement, 0), 0);
	sqlite3_finalize(statement);
	EXPECT_TRUE(fs::is_directory(root / "files/objects"));
}

TEST_F(WorkspaceState, LegacyTrackingSchemasAreRejectedWithoutChanges)
{
	publisher_test::write(root / "files/objects/preserved", "public data");
	sql("PRAGMA application_id=1347764785; PRAGMA user_version=3");
	unchanged_rejection(PUBLISHER_UNSUPPORTED);
	EXPECT_NE(std::string(error.message).find("preserve"),
		std::string::npos);
	EXPECT_EQ(publisher_test::read(root / "files/objects/preserved"),
		"public data");
}

TEST_F(WorkspaceState, PreviousPrivateSchemaIsRejectedWithoutChanges)
{
	sql("PRAGMA user_version=1");
	unchanged_rejection(PUBLISHER_UNSUPPORTED);
}

TEST_F(WorkspaceState, UnsupportedVersionsAreRejectedWithoutChanges)
{
	sql("PRAGMA user_version=999");
	unchanged_rejection(PUBLISHER_UNSUPPORTED);
}

TEST_F(WorkspaceState, ForeignPrivateStateIsNeverReinitialized)
{
	sql("PRAGMA application_id=1234");
	unchanged_rejection(PUBLISHER_UNSUPPORTED);
}

TEST_F(WorkspaceState, MissingRequiredSettingsAreIntegrityErrors)
{
	const char *keys[] = {"file_repository", "archives", "arguments",
		"entrypoint", "baseline_archives", "baseline_arguments",
		"baseline_entrypoint"};
	for (const char *key : keys) {
		SCOPED_TRACE(key);
		auto database = open_state(root);
		sqlite3_stmt *statement = nullptr;
		ASSERT_EQ(sqlite3_prepare_v2(database.get(),
			"SELECT value FROM settings WHERE key=?", -1,
			&statement, nullptr), SQLITE_OK);
		ASSERT_EQ(sqlite3_bind_text(statement, 1, key, -1,
			SQLITE_STATIC), SQLITE_OK);
		ASSERT_EQ(sqlite3_step(statement), SQLITE_ROW);
		std::string value((const char *)sqlite3_column_text(
			statement, 0));
		sqlite3_finalize(statement);
		sql(std::string("DELETE FROM settings WHERE key='") + key +
			"'");
		unchanged_rejection(PUBLISHER_INTEGRITY);
		ASSERT_EQ(sqlite3_prepare_v2(database.get(),
			"INSERT INTO settings VALUES(?,?)", -1, &statement,
			nullptr), SQLITE_OK);
		ASSERT_EQ(sqlite3_bind_text(statement, 1, key, -1,
			SQLITE_STATIC), SQLITE_OK);
		ASSERT_EQ(sqlite3_bind_text(statement, 2, value.c_str(), -1,
			SQLITE_TRANSIENT), SQLITE_OK);
		ASSERT_EQ(sqlite3_step(statement), SQLITE_DONE);
		sqlite3_finalize(statement);
	}
}

TEST_F(WorkspaceState, ReferenceCorruptionDoesNotBlockOpenOrChannels)
{
	for (const char *table : {"working", "baseline"}) {
		SCOPED_TRACE(table);
		sql(std::string("INSERT INTO ") + table +
			" VALUES('file','invalid',1,'piggs/assets.hogg')");
		auto path = root / ".publisher/state.sqlite3";
		auto before = publisher_test::read(path);
		ASSERT_EQ(publisher_workspace_open(root.string().c_str(),
			&workspace, &error), PUBLISHER_OK) << error.message;
		publisher_channels *channels = nullptr;
		EXPECT_EQ(publisher_workspace_channels(workspace, &channels,
			&error), PUBLISHER_OK) << error.message;
		publisher_channels_free(&channels);
		publisher_workspace_close(&workspace);
		EXPECT_EQ(publisher_test::read(path), before);
		sql(std::string("DELETE FROM ") + table);
	}
}

TEST_F(WorkspaceState, EmbeddedNulAndBlobFingerprintsFailWhenRead)
{
	auto version = publisher_test::empty_fingerprint("file");
	for (bool blob : {false, true}) {
		auto database = open_state(root);
		sqlite3_stmt *statement = nullptr;
		ASSERT_EQ(sqlite3_prepare_v2(database.get(),
			"INSERT INTO working VALUES('file',?,1,"
			"'piggs/assets.hogg')",
			-1, &statement, nullptr), SQLITE_OK);
		std::string value = version;
		if (!blob)
			value.append("\0ignored", 8);
		int result = blob ? sqlite3_bind_blob(statement, 1,
			value.data(), (int)value.size(), SQLITE_TRANSIENT)
			: sqlite3_bind_text(statement, 1, value.data(),
				(int)value.size(), SQLITE_TRANSIENT);
		ASSERT_EQ(result, SQLITE_OK);
		ASSERT_EQ(sqlite3_step(statement), SQLITE_DONE);
		sqlite3_finalize(statement);
		ASSERT_EQ(publisher_workspace_open(root.string().c_str(),
			&workspace, &error), PUBLISHER_OK) << error.message;
		publisher_selections *selected = nullptr;
		EXPECT_EQ(publisher_workspace_selections(workspace, &selected,
			&error), PUBLISHER_INTEGRITY) << error.message;
		EXPECT_EQ(selected, nullptr);
		publisher_selections_free(&selected);
		publisher_workspace_close(&workspace);
		sql("DELETE FROM working");
	}
}

TEST_F(WorkspaceState, NoncanonicalSavedReferencesFailWhenRead)
{
	auto version = publisher_test::empty_fingerprint("file");
	sql("INSERT INTO working VALUES('FILE','" + version +
		"',1,'piggs/assets.hogg')");
	ASSERT_EQ(publisher_workspace_open(root.string().c_str(), &workspace,
		&error), PUBLISHER_OK);
	publisher_selections *result = nullptr;
	EXPECT_EQ(publisher_workspace_selections(workspace, &result, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(result, nullptr);
}

TEST_F(WorkspaceState, InvalidSavedKindAndPlacementAreRejectedOnRead)
{
	auto version = publisher_test::empty_fingerprint("file");
	for (const char *suffix : {"3,NULL", "1,NULL",
		"2,'piggs/assets.hogg'"}) {
		sql("INSERT INTO working VALUES('file','" + version + "'," +
			suffix + ")");
		ASSERT_EQ(publisher_workspace_open(root.string().c_str(),
			&workspace, &error), PUBLISHER_OK);
		publisher_selections *result = nullptr;
		EXPECT_EQ(publisher_workspace_selections(workspace, &result,
			&error), PUBLISHER_INTEGRITY);
		EXPECT_EQ(result, nullptr);
		publisher_workspace_close(&workspace);
		sql("DELETE FROM working");
	}
}

TEST_F(WorkspaceState, RequiredReferenceTableLayoutsAreCheckedAtOpen)
{
	const char *tables[] = {"working", "baseline", "edited"};
	for (const char *table : tables) {
		SCOPED_TRACE(table);
		sql(std::string("ALTER TABLE ") + table + " RENAME TO saved");
		unchanged_rejection(PUBLISHER_INTEGRITY);
		sql(std::string("CREATE TABLE ") + table +
			"(name BLOB PRIMARY KEY,version TEXT)");
		unchanged_rejection(PUBLISHER_INTEGRITY);
		sql(std::string("DROP TABLE ") + table +
			"; ALTER TABLE saved RENAME TO " + table);
	}
}

TEST_F(WorkspaceState, InvalidBaselineSettingsStillFailAtOpen)
{
	for (const char *key : {"baseline_archives", "baseline_arguments"}) {
		SCOPED_TRACE(key);
		sql(std::string("UPDATE settings SET value='{}' WHERE key='") +
			key + "'");
		unchanged_rejection(PUBLISHER_INTEGRITY);
		sql(std::string("UPDATE settings SET value='[]' WHERE key='") +
			key + "'");
	}
	sql("UPDATE settings SET value='GAME.EXE' "
		"WHERE key='baseline_entrypoint'");
	unchanged_rejection(PUBLISHER_INTEGRITY);
}

TEST_F(WorkspaceState, LegacyProviderTableIsIgnoredWithoutChanges)
{
	sql("DROP TABLE IF EXISTS providers; CREATE TABLE providers("
		"position INTEGER PRIMARY KEY,location TEXT NOT NULL UNIQUE);"
		"INSERT INTO providers VALUES(0,'https://example.org/old')");
	auto path = root / ".publisher/state.sqlite3";
	auto before = publisher_test::read(path);
	ASSERT_EQ(publisher_workspace_open(root.string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	publisher_workspace_close(&workspace);
	EXPECT_EQ(publisher_test::read(path), before);
}

TEST_F(WorkspaceState, WorkingReferencesRejectCoercionAndTruncation)
{
	auto version = publisher_test::empty_fingerprint("file");
	std::vector<std::string> values = {
		"CAST('file' AS BLOB),'" + version + "',1,'piggs/a.hogg'",
		"'file'||char(0)||'extra','" + version +
			"',1,'piggs/a.hogg'",
		"'file','" + version + "',1.5,'piggs/a.hogg'",
		"'file','" + version + "',4294967297,'piggs/a.hogg'",
		"'file','" + version + "',1,CAST('piggs/a.hogg' AS BLOB)",
		"'file','" + version + "',1,'piggs/a.hogg'||char(0)",
		"'file','" + publisher_test::empty_fingerprint("other") +
			"',1,'piggs/a.hogg'"
	};
	ASSERT_EQ(publisher_workspace_open(root.string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	for (const auto &value : values) {
		SCOPED_TRACE(value);
		sql("INSERT INTO working VALUES(" + value + ")");
		auto before = publisher_test::read(
			root / ".publisher/state.sqlite3");
		publisher_selections *selected = nullptr;
		EXPECT_EQ(publisher_workspace_selections(workspace, &selected,
			&error), PUBLISHER_INTEGRITY) << error.message;
		EXPECT_EQ(selected, nullptr);
		publisher_selections_free(&selected);
		publisher_changes *preview = nullptr;
		EXPECT_EQ(publisher_workspace_preview(workspace, "invalid",
			nullptr, nullptr, &preview, &error),
			PUBLISHER_INTEGRITY) << error.message;
		EXPECT_EQ(preview, nullptr);
		publisher_changes_free(&preview);
		EXPECT_FALSE(fs::exists(root /
			"releases/snapshots/invalid.json"));
		EXPECT_EQ(publisher_test::read(
			root / ".publisher/state.sqlite3"), before);
		sql("DELETE FROM working");
	}
}

TEST_F(WorkspaceState, StatusValidatesConsumedBaselineReferences)
{
	auto version = publisher_test::empty_fingerprint("file");
	std::vector<std::string> values = {
		"'invalid',1,'piggs/a.hogg'",
		"CAST('" + version + "' AS BLOB),1,'piggs/a.hogg'",
		"'" + version + "'||char(0),1,'piggs/a.hogg'",
		"'" + version + "',1.5,'piggs/a.hogg'",
		"'" + version + "',4294967297,'piggs/a.hogg'",
		"'" + version + "',1,CAST('piggs/a.hogg' AS BLOB)",
		"'" + version + "',1,'piggs/a.hogg'||char(0)",
		"'" + version + "',1,NULL",
		"'" + version + "',2,'piggs/a.hogg'"
	};
	sql("INSERT INTO edited VALUES('file')");
	ASSERT_EQ(publisher_workspace_open(root.string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	for (const auto &value : values) {
		SCOPED_TRACE(value);
		sql("INSERT INTO baseline VALUES('file'," + value + ")");
		auto before = publisher_test::read(
			root / ".publisher/state.sqlite3");
		publisher_changes *changes = nullptr;
		EXPECT_EQ(publisher_workspace_status(workspace, nullptr,
			nullptr, &changes, &error), PUBLISHER_INTEGRITY)
			<< error.message;
		EXPECT_EQ(changes, nullptr);
		publisher_changes_free(&changes);
		EXPECT_EQ(publisher_test::read(
			root / ".publisher/state.sqlite3"), before);
		sql("DELETE FROM baseline");
	}
}

TEST_F(WorkspaceState, EditedKeysAreValidatedBeforeStatusAndPublication)
{
	ASSERT_EQ(publisher_workspace_open(root.string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	for (const char *value : {"CAST('file' AS BLOB)", "'FILE'",
		"'file'||char(0)||'extra'", "NULL"}) {
		SCOPED_TRACE(value);
		sql(std::string("INSERT INTO edited VALUES(") + value + ")");
		auto before = publisher_test::read(
			root / ".publisher/state.sqlite3");
		publisher_changes *changes = nullptr;
		EXPECT_EQ(publisher_workspace_status(workspace, nullptr,
			nullptr, &changes, &error), PUBLISHER_INTEGRITY)
			<< error.message;
		EXPECT_EQ(changes, nullptr);
		publisher_changes_free(&changes);
		publisher_release *release = nullptr;
		EXPECT_EQ(publisher_workspace_commit(workspace, "invalid",
			nullptr, nullptr, &release, &error),
			PUBLISHER_INTEGRITY) << error.message;
		EXPECT_EQ(release, nullptr);
		publisher_release_free(&release);
		EXPECT_FALSE(fs::exists(root /
			"releases/snapshots/invalid.json"));
		EXPECT_EQ(publisher_test::read(
			root / ".publisher/state.sqlite3"), before);
		sql("DELETE FROM edited");
	}
}

TEST_F(WorkspaceState, LaunchSettingsValidateSelectedExecutableReference)
{
	auto version = publisher_test::empty_fingerprint("game.exe");
	std::vector<std::string> values = {
		"'invalid',2,NULL",
		"CAST('" + version + "' AS BLOB),2,NULL",
		"'" + version + "'||char(0),2,NULL",
		"'" + version + "',2.5,NULL"
	};
	sql("UPDATE settings SET value='game.exe' WHERE key='entrypoint'");
	ASSERT_EQ(publisher_workspace_open(root.string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	for (const auto &value : values) {
		SCOPED_TRACE(value);
		sql("INSERT INTO working VALUES('game.exe'," + value + ")");
		auto before = publisher_test::read(
			root / ".publisher/state.sqlite3");
		publisher_launch_settings *settings = nullptr;
		EXPECT_EQ(publisher_workspace_launch_settings(workspace,
			&settings, &error), PUBLISHER_INTEGRITY)
			<< error.message;
		EXPECT_EQ(settings, nullptr);
		publisher_launch_settings_free(&settings);
		EXPECT_EQ(publisher_test::read(
			root / ".publisher/state.sqlite3"), before);
		sql("DELETE FROM working");
	}
}

TEST_F(WorkspaceState, ExplicitRemovalCanRepairMalformedReference)
{
	sql("INSERT INTO working VALUES('file','invalid',1,NULL)");
	ASSERT_EQ(publisher_workspace_open(root.string().c_str(), &workspace,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_remove(workspace, "file", &error),
		PUBLISHER_OK) << error.message;
	publisher_selections *selected = nullptr;
	ASSERT_EQ(publisher_workspace_selections(workspace, &selected, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_EQ(publisher_selections_count(selected), 0u);
	publisher_selections_free(&selected);
}
