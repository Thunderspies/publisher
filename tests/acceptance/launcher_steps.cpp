#include "../launcher_support.hpp"
#include <chrono>
#include <sstream>
#include <gtest/gtest.h>
#include <cucumber-cpp/autodetect.hpp>
#include <piggle/piggle.h>

using cucumber::ScenarioScope;
using publisher_launcher_test::Archive;

namespace launcher_acceptance {

namespace {

struct LauncherScenario {
	publisher_launcher_test::Fixture fixture;
	std::filesystem::path snapshot;
	std::filesystem::path channel;
	std::filesystem::path packed;
	std::filesystem::path inventory;
	std::filesystem::file_time_type inventory_time;
	std::string loose_sha256;
	std::string index;
	bool display = false;
	publisher_acceptance::CliResult result;
};

struct OverlayScenario {
	publisher_launcher_test::Fixture first, last;
	std::vector<std::string> arguments;
};

void link_directory(const std::filesystem::path &target,
	const std::filesystem::path &link)
{
#ifdef _WIN32
	const auto chosen = link.wstring();
	const auto physical = target.wstring();
	ASSERT_EQ(chosen.find_first_of(L"%!\""), std::wstring::npos);
	ASSERT_EQ(physical.find_first_of(L"%!\""), std::wstring::npos);
	const auto command = L"mklink /j \"" + chosen + L"\" \"" +
		physical + L"\"";
	ASSERT_EQ(_wsystem(command.c_str()), 0);
#else
	std::filesystem::create_directory_symlink(target, link);
#endif
}

}

GIVEN("^a launcher release containing a loose file and an archived asset$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto *loose = scenario->fixture.add("bin/game.exe", "game executable");
	scenario->loose_sha256 = loose->sha256;
	scenario->fixture.add("data/example.bin", "archived asset",
		"piggs/assets.hogg");
	scenario->snapshot = scenario->fixture.publish("first",
		{"piggs/empty.hogg"});
	scenario->channel = scenario->fixture.channel();
}

GIVEN("^I have installed two indexed channels using the default options$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	publisher_test::HttpServer releases(fixture.releases);
	publisher_test::HttpServer files(fixture.repository);
	scenario->index = releases.url + "/index.json";
	releases.respond("/index.json", 200,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"" + files.url + "\"],\"channels\":{"
		"\"one\":\"channels/live.json\","
		"\"two\":\"channels/other.json\"}}");
	for (auto &entry : fixture.entries)
		publisher_version_free(&entry.version);
	fixture.entries.clear();
	fixture.add("bin/game.exe", "other game");
	fixture.add("data/example.bin", "other asset", "piggs/assets.hogg");
	fixture.publish("second");
	fixture.channel("other", "second");
	for (const auto *name : {"one", "two"}) {
		auto result = fixture.run({"install", "--index",
			scenario->index, "--channel", name, "--install",
			fixture.install.u8string()});
		ASSERT_EQ(result.exit_code, 0) << result.error;
	}
	EXPECT_EQ(publisher_test::read(fixture.install / "bin/game.exe"),
		"other game");
}

WHEN("^I switch back to the first channel after disconnecting the servers$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	scenario->result = fixture.install_index(scenario->index, "--channel",
		"one");
}

GIVEN("^I restored the first channel's HOGG over the second channel's HOGG$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	const auto index = fixture.releases / "index.json";
	scenario->index = index.u8string();
	publisher_test::write(index,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"../File Repository\"],\"channels\":{"
		"\"one\":\"channels/live.json\","
		"\"two\":\"channels/other.json\"}}");
	fixture.add("data/new.bin", "additional asset", "piggs/assets.hogg");
	fixture.publish("extended", {"piggs/empty.hogg"});
	fixture.channel("other", "extended");
	const auto archive = fixture.install / "piggs/assets.hogg";
	const auto backup = fixture.temporary.path / "backup.hogg";
	auto first = fixture.install_index(scenario->index, "--channel", "one");
	ASSERT_EQ(first.exit_code, 0) << first.error;
	ASSERT_TRUE(std::filesystem::copy_file(archive, backup));
	auto next = fixture.install_index(scenario->index, "--channel", "two");
	ASSERT_EQ(next.exit_code, 0) << next.error;
	ASSERT_TRUE(std::filesystem::is_regular_file(
		fixture.install / "piggs/assets.hogg.piggle-views"));
	std::filesystem::rename(backup, archive);
}

WHEN("^I update the second channel$")
{
	ScenarioScope<LauncherScenario> scenario;
	scenario->result = scenario->fixture.install_index(scenario->index,
		"--channel", "two");
}

WHEN("^I update the second channel with view recovery disabled$")
{
	ScenarioScope<LauncherScenario> scenario;
	scenario->result = scenario->fixture.install_index(scenario->index,
		"--channel", "two", {"--no-view-recovery"});
}

THEN("^the launcher reports a conflict and preserves the restored HOGG$")
{
	ScenarioScope<LauncherScenario> scenario;
	const auto &install = scenario->fixture.install;
	const auto &result = scenario->result;
	ASSERT_EQ(result.exit_code, 1) << result.error;
	EXPECT_NE(result.error.find("\"error\":\"conflict\""),
		std::string::npos) << result.error;
	EXPECT_NE(result.error.find("view_recovery_disabled"),
		std::string::npos) << result.error;
	EXPECT_NE(result.error.find("piggs/assets.hogg"), std::string::npos);
	EXPECT_FALSE(std::filesystem::exists(
		install / ".launcher/transaction"));
	EXPECT_TRUE(std::filesystem::is_regular_file(
		install / "piggs/assets.hogg.piggle-views"));
	Archive archive(install / "piggs/assets.hogg");
	EXPECT_EQ(archive.read("data/example.bin"), "archived asset");
	EXPECT_EQ(archive.count(), 1u);
}

WHEN("^I switch to the first channel online$")
{
	ScenarioScope<LauncherScenario> scenario;
	scenario->result = scenario->fixture.install_index(scenario->index,
		"--channel", "one");
}

WHEN("^I return to the second channel offline$")
{
	ScenarioScope<LauncherScenario> scenario;
	scenario->result = scenario->fixture.install_index(scenario->index,
		"--channel", "two", {"--offline"});
}

WHEN("^I install two overlays replacing the same archived asset$")
{
	ScenarioScope<LauncherScenario> scenario;
	ScenarioScope<OverlayScenario> patch;
	patch->first.add("data/example.bin", "first");
	patch->last.add("data/example.bin", "last", "patch.hogg");
	patch->last.add("bonus.txt", "bonus");
	patch->first.publish();
	patch->arguments = {"--overlay", patch->first.channel().u8string(),
		"--overlay", patch->last.publish().u8string(),
		"--file-repository", patch->last.repository.u8string()};
	scenario->result = scenario->fixture.launch(
		scenario->snapshot.u8string(), patch->arguments);
}

THEN("^the last overlay wins inside the original archive$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	auto game = scenario->fixture.install;
	Archive archive(game / "piggs/assets.hogg");
	EXPECT_EQ(archive.read("data/example.bin"), "last");
	EXPECT_EQ(archive.count(), 1u);
	EXPECT_EQ(publisher_test::read(game / "bonus.txt"), "bonus");
	EXPECT_FALSE(std::filesystem::exists(game / "patch.hogg"));
}

WHEN("^I damage the overlay addition and repair with both overlays$")
{
	ScenarioScope<LauncherScenario> scenario;
	ScenarioScope<OverlayScenario> patch;
	auto &base = scenario->fixture;
	publisher_test::write(base.install / "bonus.txt", "damaged");
	std::vector<std::string> args = {
		"repair", scenario->snapshot.u8string(),
		"--install", base.install.u8string(), "--file-repository",
		base.repository.u8string()};
	args.insert(args.end(), patch->arguments.begin(),
		patch->arguments.end());
	scenario->result = base.run(args);
}

THEN("^the overlay addition is removed$")
{
	ScenarioScope<LauncherScenario> scenario;
	EXPECT_FALSE(std::filesystem::exists(scenario->fixture.install /
		"bonus.txt"));
}

WHEN("^I install the launcher snapshot from a local file$")
{
	ScenarioScope<LauncherScenario> scenario;
	scenario->result = scenario->fixture.launch(
		scenario->snapshot.u8string());
}

WHEN("^I install the launcher snapshot through a linked install path$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	auto link = fixture.temporary.path / "linked-install";
	std::filesystem::create_directory(fixture.install);
	ASSERT_NO_FATAL_FAILURE(link_directory(fixture.install, link));
	scenario->result = fixture.run({"install", scenario->snapshot.u8string(),
		"--install", link.u8string(), "--file-repository",
		fixture.repository.u8string(), "--json"});
}

THEN("^the launcher can update the same installation by its resolved path$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto result = scenario->fixture.launch(scenario->snapshot.u8string());
	EXPECT_EQ(result.exit_code, 0) << result.error;
}

GIVEN("^the launcher archive directory is linked inside the installation$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto root = scenario->fixture.install;
	std::filesystem::create_directories(root / "local-archives");
	link_directory(root / "local-archives", root / "piggs");
}

THEN("^the archive directory still links to the selected target$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto root = scenario->fixture.install;
	EXPECT_EQ(std::filesystem::canonical(root / "piggs"),
		std::filesystem::canonical(root / "local-archives"));
	EXPECT_TRUE(std::filesystem::exists(root / "local-archives/assets.hogg"));
}

GIVEN("^an unmanaged game executable in the installation folder$")
{
	ScenarioScope<LauncherScenario> scenario;
	publisher_test::write(scenario->fixture.install / "bin/game.exe",
		"legacy game");
}

WHEN("^I install another channel with its own file repository$")
{
	ScenarioScope<LauncherScenario> scenario;
	publisher_launcher_test::Fixture other;
	other.install = scenario->fixture.install;
	other.add("bin/other.exe", "other game");
	other.publish("second");
	scenario->result = other.launch(
		other.channel("other", "second").u8string());
}

THEN("^the other channel replaces the adopted installation$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	const auto &install = scenario->fixture.install;
	EXPECT_EQ(publisher_test::read(install / "bin/other.exe"),
		"other game");
	EXPECT_FALSE(std::filesystem::exists(install / "bin/game.exe"));
}

WHEN("^I install with logging and two empty file repositories$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	auto root = fixture.temporary.path;
	auto path = root / "events.jsonl";
	std::filesystem::create_directory(root / "first");
	std::filesystem::create_directory(root / "second");
	const char *previous = getenv("PUBLISHER_LOG");
	std::string saved = previous ? previous : "";
#ifdef _WIN32
	_putenv_s("PUBLISHER_LOG", path.string().c_str());
#else
	setenv("PUBLISHER_LOG", path.c_str(), 1);
#endif
	scenario->result = fixture.launch(scenario->snapshot.u8string(),
		{"--file-repository", (root / "first").u8string(),
		 "--file-repository", (root / "second").u8string()}, false);
#ifdef _WIN32
	_putenv_s("PUBLISHER_LOG", saved.c_str());
#else
	if (previous)
		setenv("PUBLISHER_LOG", saved.c_str(), 1);
	else
		unsetenv("PUBLISHER_LOG");
#endif
}

WHEN("^I start the launcher twice with its default log$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	auto root = fixture.temporary.path;
#ifdef _WIN32
	const char *data = "APPDATA";
#else
	const char *data = "XDG_DATA_HOME";
#endif
	const char *old_data = getenv(data);
	std::string saved_data = old_data ? old_data : "";
	const char *old_log = getenv("PUBLISHER_LOG");
	std::string saved_log = old_log ? old_log : "";
#ifdef _WIN32
	_putenv_s(data, root.string().c_str());
	_putenv_s("PUBLISHER_LOG", "");
#else
	setenv(data, root.c_str(), 1);
	unsetenv("PUBLISHER_LOG");
#endif
	auto path = root / "Publisher/launcher.log";
	auto first = fixture.launch((root / "missing-first.bin").u8string());
	bool first_logged = std::filesystem::exists(path) &&
		publisher_test::read(path).find("missing-first.bin") !=
			std::string::npos;
	scenario->result = fixture.launch(
		(root / "missing-second.bin").u8string());
#ifdef _WIN32
	_putenv_s(data, saved_data.c_str());
	_putenv_s("PUBLISHER_LOG", saved_log.c_str());
#else
	if (saved_data.empty())
		unsetenv(data);
	else
		setenv(data, saved_data.c_str(), 1);
	if (saved_log.empty())
		unsetenv("PUBLISHER_LOG");
	else
		setenv("PUBLISHER_LOG", saved_log.c_str(), 1);
#endif
	EXPECT_EQ(first.exit_code, 1);
	EXPECT_TRUE(first_logged);
}

THEN("^the default launcher log contains only the latest session$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto path = scenario->fixture.temporary.path / "Publisher/launcher.log";
	ASSERT_TRUE(std::filesystem::exists(path));
	auto log = publisher_test::read(path);
	EXPECT_NE(log.find("missing-second.bin"), std::string::npos);
	EXPECT_EQ(log.find("missing-first.bin"), std::string::npos);
	EXPECT_EQ(scenario->result.exit_code, 1);
}

THEN("^the launcher log identifies the missing version after both probes$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	auto log = publisher_test::read(fixture.temporary.path / "events.jsonl");
	auto first = log.find("provider_miss");
	ASSERT_NE(first, std::string::npos);
	auto second = log.find("provider_miss", first + 1);
	ASSERT_NE(second, std::string::npos);
	auto failure = log.find("version_not_found");
	ASSERT_NE(failure, std::string::npos);
	EXPECT_GT(failure, second);
	auto line = log.substr(failure, log.find('\n', failure) - failure);
	EXPECT_NE(line.find("\"repositories\":2"), std::string::npos);
	bool identified = false;
	for (const auto &entry : fixture.entries)
		if (line.find(publisher_version_info(entry.version)->version) !=
		    std::string::npos)
			identified = true;
	EXPECT_TRUE(identified);
	EXPECT_NE(log.find("\"reason\":\"failed\"", failure),
		std::string::npos);
}

THEN("^the launcher reports the failure separately on stderr$")
{
	ScenarioScope<LauncherScenario> scenario;
	EXPECT_EQ(scenario->result.exit_code, 1);
	EXPECT_TRUE(scenario->result.output.empty());
	EXPECT_NE(scenario->result.error.find("not-found"), std::string::npos);
	EXPECT_NE(scenario->result.error.find(
		"\"reason\":\"version_not_found\""), std::string::npos);
	EXPECT_EQ(scenario->result.error.find("provider_miss"),
		std::string::npos);
}

WHEN("^I install the launcher channel over HTTP$")
{
	ScenarioScope<LauncherScenario> scenario;
	publisher_test::HttpServer documents(scenario->fixture.releases);
	publisher_test::HttpServer files(scenario->fixture.repository);
	if (scenario->display) {
		publisher_test::write(scenario->channel,
			"{\"schema\":\"publisher.channel/1\","
			"\"release\":\"first\",\"display\":{"
			"\"name\":\"Channel presentation title\","
			"\"description\":{\"url\":\"" + documents.url +
			"/display/about.txt\",\"refresh_seconds\":1},"
			"\"icon\":{\"url\":\"" + documents.url +
			"/display/icon.png\"}}}");
	}
	scenario->result = scenario->fixture.launch(
		documents.url + "/channels/live.json",
		{"--file-repository", files.url}, false);
	EXPECT_EQ(documents.requests("/channels/live.json"), 1u);
	EXPECT_EQ(documents.requests("/snapshots/first.bin"), 1u);
	EXPECT_EQ(documents.requests("/display/about.txt"), 0u);
	EXPECT_EQ(documents.requests("/display/icon.png"), 0u);
}

WHEN("^I install the indexed launcher snapshot from a local index$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	auto index = fixture.temporary.path / "catalog/index.json";
	publisher_test::write(index,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"../missing\",\"../File Repository\"],"
		"\"snapshots\":{\"pinned\":"
		"\"../Release Repository/snapshots/first.bin\"}}");
	scenario->result = fixture.install_index(index.u8string(),
		"--snapshot", "pinned");
}

WHEN("^I list and install the indexed launcher channel over HTTP$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	publisher_test::HttpServer documents(fixture.releases);
	publisher_test::HttpServer files(fixture.repository);
	const char *alias = "/entry/deeper/index.json";
	const char *path = "/catalog/index.json";
	documents.redirect(alias, path);
	documents.respond(path, 200,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"../missing\",\"" + files.url + "\"],"
		"\"channels\":{\"play\":\"../channels/live.json\"},"
		"\"snapshots\":{\"pinned\":\"../snapshots/first.bin\"}}");
	auto index = documents.url + alias;
	auto listed = fixture.run({"list", index, "--json"});
	ASSERT_EQ(listed.exit_code, 0) << listed.error;
	EXPECT_NE(listed.output.find(documents.url + "/channels/live.json"),
		std::string::npos);
	EXPECT_NE(listed.output.find(documents.url + "/snapshots/first.bin"),
		std::string::npos);
	EXPECT_NE(listed.output.find(files.url), std::string::npos);
	EXPECT_EQ(documents.requests(), 2u);
	EXPECT_EQ(files.requests(), 0u);
	scenario->result = fixture.install_index(index, "--channel", "play");
	EXPECT_EQ(documents.requests(alias), 2u);
	EXPECT_EQ(documents.requests(path), 2u);
	EXPECT_EQ(documents.requests("/channels/live.json"), 1u);
	EXPECT_EQ(documents.requests("/snapshots/first.bin"), 1u);
	auto missing = "/missing/objects/" + scenario->loose_sha256;
	EXPECT_EQ(documents.requests(missing), 1u);
	EXPECT_GT(files.requests(), 0u);
}

WHEN("^I install the first indexed channel using a second index's repository$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	auto first = fixture.temporary.path / "catalog/index.json";
	auto second = fixture.temporary.path / "catalog/extra/index.json";
	publisher_test::write(first,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"../absent\"],"
		"\"channels\":{\"play\":"
		"\"../Release Repository/channels/live.json\"}}");
	publisher_test::write(second,
		"{\"schema\":\"publisher.launcher-index/2\","
		"\"file_repositories\":[\"../../File Repository\"],"
		"\"channels\":{\"play\":\"channels/other.json\"}}");
	scenario->result = fixture.install_index(first.u8string(),
		"--channel", "play", {"--index=" + second.u8string()});
}

GIVEN("^the launcher channel declares literal and remote display content$")
{
	ScenarioScope<LauncherScenario> scenario;
	scenario->display = true;
}

THEN("^the launcher does not display channel presentation content$")
{
	ScenarioScope<LauncherScenario> scenario;
	EXPECT_EQ(scenario->result.output.find("Channel presentation title"),
		std::string::npos);
	EXPECT_EQ(scenario->result.error.find("Channel presentation title"),
		std::string::npos);
}

WHEN("^I install a renamed copy of the launcher snapshot$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto renamed = scenario->fixture.temporary.path / "download.snapshot";
	std::filesystem::copy_file(scenario->snapshot, renamed);
	scenario->result = scenario->fixture.launch(renamed.u8string());
}

WHEN("^I install that launcher snapshot again without repository roots$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	scenario->inventory = scenario->fixture.install;
	scenario->inventory /= ".launcher";
	scenario->inventory /= "state.json";
	const auto time = std::filesystem::last_write_time(scenario->inventory);
	std::filesystem::last_write_time(scenario->inventory,
		time - std::chrono::seconds(15));
	scenario->inventory_time =
		std::filesystem::last_write_time(scenario->inventory);
	scenario->result = scenario->fixture.launch(
		scenario->snapshot.u8string(), {}, false);
}

THEN("^the launcher leaves the accepted inventory untouched$")
{
	ScenarioScope<LauncherScenario> scenario;
	EXPECT_EQ(std::filesystem::last_write_time(scenario->inventory),
		scenario->inventory_time);
}

GIVEN("^an installed launcher release whose asset HOGG is empty$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	const auto result = fixture.launch(scenario->snapshot.u8string());
	ASSERT_EQ(result.exit_code, 0) << result.error;
	ASSERT_TRUE(std::filesystem::copy_file(
		fixture.install / "piggs/empty.hogg",
		fixture.install / "piggs/assets.hogg",
		std::filesystem::copy_options::overwrite_existing));
}

WHEN("^I update the installation with an additional archived asset$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	auto &fixture = scenario->fixture;
	fixture.add("data/new.bin", "additional asset", "piggs/assets.hogg");
	auto snapshot = fixture.publish("extended", {"piggs/empty.hogg"});
	scenario->result = fixture.run({"install", snapshot.u8string(),
		"--install", fixture.install.u8string(), "--file-repository",
		fixture.repository.u8string(), "--json", "--progress",
		"always"});
}

WHEN("^I update with a new asset available only in a nested PIGG$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	auto &fixture = scenario->fixture;
	const char *asset = "data/new.bin";
	const std::string content = "additional asset";
	const auto *info = fixture.add(asset, content, "piggs/assets.hogg");
	const auto path = fixture.install / "legacy/subdir/base.pigg";
	std::filesystem::create_directories(path.parent_path());
	const std::string native = path.u8string();
	pg_error detail{};
	pg_context *context = nullptr;
	pg_archive_builder *builder = nullptr;
	ASSERT_EQ(pg_context_open(&context, &detail), PG_OK);
	ASSERT_EQ(pg_archive_builder_create(context, native.c_str(), PG_PIGG2,
		0, &builder, &detail), PG_OK) << detail.message;
	ASSERT_EQ(pg_archive_builder_write_all(builder, asset, content.data(),
		content.size(), nullptr, &detail), PG_OK) << detail.message;
	ASSERT_EQ(pg_archive_builder_finish(builder, &detail), PG_OK)
		<< detail.message;
	ASSERT_EQ(pg_archive_builder_close(&builder, &detail), PG_OK);
	ASSERT_EQ(pg_context_close(&context, &detail), PG_OK);
	ASSERT_TRUE(std::filesystem::remove(
		fixture.repository / "objects" / info->sha256));
	auto snapshot = fixture.publish("pigg-update", {"piggs/empty.hogg"});
	scenario->result = fixture.launch(snapshot.u8string(), {}, true);
}

THEN("^the launcher preserves the source PIGG$")
{
	ScenarioScope<LauncherScenario> scenario;
	EXPECT_TRUE(std::filesystem::is_regular_file(
		scenario->fixture.install / "legacy/subdir/base.pigg"));
}

WHEN("^I update offline to a release that moves the asset HOGG$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	auto &fixture = scenario->fixture;
	for (auto &entry : fixture.entries)
		if (entry.archive == "piggs/assets.hogg")
			entry.archive = "content/assets.hogg";
	auto snapshot = fixture.publish("moved", {"piggs/empty.hogg"});
	scenario->result = fixture.launch(snapshot.u8string(), {}, false);
}

THEN("^the archived asset is available at the new HOGG path only$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	const auto &install = scenario->fixture.install;
	EXPECT_FALSE(std::filesystem::exists(install / "piggs/assets.hogg"));
	Archive archive(install / "content/assets.hogg");
	EXPECT_EQ(archive.count(), 1u);
	EXPECT_EQ(archive.read("data/example.bin"), "archived asset");
	EXPECT_EQ(publisher_test::read(install / "bin/game.exe"),
		"game executable");
}

THEN("^the HOGG contains the original and appended assets$")
{
	ScenarioScope<LauncherScenario> scenario;
	const auto &result = scenario->result;
	ASSERT_EQ(result.exit_code, 0) << result.error;
	Archive archive(scenario->fixture.install / "piggs/assets.hogg");
	EXPECT_EQ(archive.count(), 2u);
	EXPECT_EQ(archive.read("data/example.bin"), "archived asset");
	EXPECT_EQ(archive.read("data/new.bin"), "additional asset");
}

GIVEN("^the launcher snapshot also contains an obsolete archived asset$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	fixture.add("data/obsolete.bin", "obsolete asset", "piggs/assets.hogg");
	scenario->snapshot = fixture.publish("with-obsolete",
		{"piggs/empty.hogg"});
}

WHEN("^I update the installation with a replacement and removal$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	auto &fixture = scenario->fixture;
	while (!fixture.entries.empty() &&
		!fixture.entries.back().archive.empty()) {
		publisher_version_free(&fixture.entries.back().version);
		fixture.entries.pop_back();
	}
	fixture.add("data/example.bin", "replacement asset",
		"piggs/assets.hogg");
	auto snapshot = fixture.publish("edited", {"piggs/empty.hogg"});
	scenario->result = fixture.run({"install", snapshot.u8string(),
		"--install", fixture.install.u8string(), "--file-repository",
		fixture.repository.u8string(), "--json", "--progress",
		"always"});
}

THEN("^the HOGG contains only the updated asset$")
{
	ScenarioScope<LauncherScenario> scenario;
	const auto &result = scenario->result;
	ASSERT_EQ(result.exit_code, 0) << result.error;
	Archive archive(scenario->fixture.install / "piggs/assets.hogg");
	EXPECT_EQ(archive.count(), 1u);
	EXPECT_EQ(archive.read("data/example.bin"), "replacement asset");
}

GIVEN("^the launcher snapshot also contains a compressed loose file$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	const auto *info = fixture.add("data/compressed.dat",
		std::string(4096, 'z'), "", nullptr,
		PUBLISHER_COMPRESSION_AUTO);
	ASSERT_EQ(info->encoding, PUBLISHER_ZLIB);
	scenario->snapshot = fixture.publish("compressed", {"piggs/empty.hogg"});
}

THEN("^the compressed loose file is installed as its decoded bytes$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	EXPECT_EQ(publisher_test::read(scenario->fixture.install /
		"data/compressed.dat"), std::string(4096, 'z'));
}

GIVEN("^the launcher release is available in multiple source HOGGs$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto &fixture = scenario->fixture;
	scenario->packed = fixture.temporary.path / "Packed Repository";
	const auto packed = scenario->packed.u8string();
	auto sealed = publisher_acceptance::run_cli({"pack", "seal",
		"--repository", fixture.repository.u8string(), "--output",
		packed, "--max-pack-bytes", "1"}, fixture.temporary.path);
	ASSERT_EQ(sealed.exit_code, 0) << sealed.error;
	size_t archives = 0;
	for (const auto &entry : std::filesystem::directory_iterator(
		scenario->packed / "packs"))
		archives += entry.path().extension() == ".hogg";
	ASSERT_GE(archives, 2u);
}

WHEN("^I install the launcher snapshot from those HOGGs with two workers$")
{
	ScenarioScope<LauncherScenario> scenario;
	const auto packed = scenario->packed.u8string();
	scenario->result = scenario->fixture.launch(
		scenario->snapshot.u8string(), {"--jobs", "2",
			"--file-repository", packed}, false);
}

WHEN("^I install from a host that ignores HOGG ranges with (text|JSON) output$")
{
	REGEX_PARAM(std::string, format);
	ScenarioScope<LauncherScenario> scenario;
	publisher_test::HttpServer server(scenario->packed);
	for (const auto &entry : std::filesystem::directory_iterator(
		scenario->packed / "packs")) {
		const auto path =
			"/packs/" + entry.path().filename().u8string();
		server.respond(path, 200, publisher_test::read(entry.path()),
			"", "", "Range: bytes=");
	}
	std::vector<std::string> args{"install", scenario->snapshot.u8string(),
		"--install", scenario->fixture.install.u8string(), "--progress",
		"never", "--file-repository", server.url};
	if (format == "JSON")
		args.push_back("--json");
	scenario->result = scenario->fixture.run(args);
}

THEN("^the launcher reports one ignored range error in (text|JSON) output$")
{
	REGEX_PARAM(std::string, format);
	ScenarioScope<LauncherScenario> scenario;
	const auto &result = scenario->result;
	EXPECT_EQ(result.exit_code, 1);
	EXPECT_TRUE(result.output.empty());
	ASSERT_FALSE(result.error.empty());
	std::istringstream lines(result.error);
	std::string line;
	std::string terminal;
	size_t terminal_count = 0;
	bool range_failure = false;
	while (std::getline(lines, line)) {
		if (line.rfind("{\"error\":", 0) == 0 ||
		    line.rfind("publisher-launcher: ", 0) == 0) {
			++terminal_count;
			terminal = line;
			continue;
		}
		EXPECT_NE(line.find("\"level\":\"error\""), std::string::npos)
			<< line;
		if (line.find("\"reason\":\"invalid_response\"") !=
		    std::string::npos) {
			EXPECT_NE(line.find("\"http_status\":200"), std::string::npos);
			EXPECT_NE(line.find("/packs/"), std::string::npos);
			range_failure = true;
		}
	}
	EXPECT_TRUE(range_failure);
	EXPECT_EQ(terminal_count, 1u);
	EXPECT_NE(terminal.find("/packs/"), std::string::npos);
	EXPECT_NE(terminal.find("Host ignored the HTTP byte-range request "
		"(expected 206 Partial Content, got 200 OK)."),
		std::string::npos) << terminal;
	if (format == "JSON") {
		EXPECT_EQ(terminal.rfind("{\"error\":", 0), 0u);
		EXPECT_NE(terminal.find("\"http_status\":200"),
			std::string::npos);
	} else {
		EXPECT_EQ(terminal.find("publisher-launcher: "), 0u);
	}
}

THEN("^the launcher installs no game files$")
{
	ScenarioScope<LauncherScenario> scenario;
	const auto &install = scenario->fixture.install;
	if (!std::filesystem::exists(install))
		return;
	for (const auto &entry : std::filesystem::directory_iterator(install)) {
		EXPECT_EQ(entry.path().filename(), ".launcher");
		EXPECT_TRUE(entry.is_directory());
	}
}

THEN("^the launcher installs the selected loose and archived bytes$")
{
	ScenarioScope<LauncherScenario> scenario;
	ASSERT_EQ(scenario->result.exit_code, 0) << scenario->result.error;
	EXPECT_NE(scenario->result.output.find("\"release\":\"first\""),
		std::string::npos);
	EXPECT_EQ(publisher_test::read(scenario->fixture.install /
		"bin/game.exe"), "game executable");
	Archive archive(scenario->fixture.install / "piggs/assets.hogg");
	EXPECT_EQ(archive.read("data/example.bin"), "archived asset");
	EXPECT_EQ(archive.count(), 1u);
}

THEN("^the launcher keeps its state in [.]launcher inside the installation$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto install = scenario->fixture.install;
	EXPECT_TRUE(std::filesystem::is_regular_file(
		install / ".launcher/state.json"));
	install += ".publisher-launcher";
	EXPECT_FALSE(std::filesystem::exists(install));
}

THEN("^the launcher creates the declared empty archive$")
{
	ScenarioScope<LauncherScenario> scenario;
	Archive archive(scenario->fixture.install / "piggs/empty.hogg");
	EXPECT_EQ(archive.count(), 0u);
}

GIVEN("^the launcher release's loose object is corrupt$")
{
	ScenarioScope<LauncherScenario> scenario;
	auto object = scenario->fixture.repository / "objects" /
		scenario->loose_sha256;
	publisher_test::write(object, "corrupt executable");
}

THEN("^the launcher reports an integrity failure without success output$")
{
	ScenarioScope<LauncherScenario> scenario;
	EXPECT_EQ(scenario->result.exit_code, 1);
	EXPECT_TRUE(scenario->result.output.empty());
	EXPECT_NE(scenario->result.error.find("\"error\":\"integrity\""),
		std::string::npos) << scenario->result.error;
}

THEN("^the corrupt loose file has not been installed$")
{
	ScenarioScope<LauncherScenario> scenario;
	EXPECT_FALSE(std::filesystem::exists(scenario->fixture.install /
		"bin/game.exe"));
}

}
