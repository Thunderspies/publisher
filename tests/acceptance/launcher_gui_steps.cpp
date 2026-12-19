#include "../launcher_support.hpp"
#include "../../gui/arguments.h"
#include "../../gui/launcher.h"
#include "../../gui/launcher_menu.h"
#include "../../cli/log.h"
#include "../../gui/launcher_actions.h"
#include "../../launcher/catalog.h"
#include <nuklear.h>
#include <gtest/gtest.h>
#include <cucumber-cpp/autodetect.hpp>
#include <cstring>
#include <memory>
#include <sstream>
#ifdef _WIN32
#include <windows.h>
#endif

using cucumber::ScenarioScope;
namespace fs = std::filesystem;

namespace launcher_gui_acceptance {
namespace {

struct LogScenario {
	publisher_test::TemporaryDirectory directory;
	fs::path path = directory.path / "launcher diagnostics.log";
	bool requested = false;
};

struct AboutScenario {
	publisher_test::TemporaryDirectory directory;
	std::string path = (directory.path / "about-version").u8string();
};

struct LauncherGuiScenario {
	publisher_launcher_test::Fixture fixture;
	launcher_settings settings{};
	pl_catalog catalog{};
	pl_play_record installed{};
	publisher_error error{};
	std::unique_ptr<publisher_test::HttpServer> documents;
	std::unique_ptr<publisher_test::HttpServer> files;
	fs::path preferences = fixture.temporary.path / "launcher.json";
	fs::path game_output = fixture.install / "launcher-game-output";
	std::vector<const char *> release_arguments = {
		"-game", "", "published \\\\\" quote", "end slash \\\\"
	};
	std::vector<const char *> extra_arguments = {
		"-local", "two words", u8"caf\u00e9", "", "$HOME"
	};
#ifdef _WIN32
	const char *first_game = "bin/game.exe";
#else
	const char *first_game = "bin/game";
#endif
	const char *other_game = "bin/preview.exe";
	std::string first_source;
	std::string other_source;
	std::string game_fixture;
	std::vector<std::pair<uint64_t, uint64_t>> work_progress;
#ifdef _WIN32
	std::wstring registry_path;
	HKEY registry_root = nullptr;
	bool registry_overridden = false;
	fs::path legacy;
	fs::path legacy_pigg;
	std::string pigg_bytes;
	std::string legacy_object;
	std::string legacy_payload;
	bool in_place = false;
	size_t legacy_requests = 0;
	std::string migration_path =
		(fixture.temporary.path / "sweet-tea-migration").u8string();

	publisher_status check_migration(bool manual, char **source,
		bool *prompt)
	{
		return launcher_check_legacy_migration(migration_path.c_str(),
			manual, source, prompt, &error, settings.install_path,
			&in_place);
	}
#endif

	~LauncherGuiScenario()
	{
#ifdef _WIN32
		if (registry_overridden)
			RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
		if (registry_root) {
			RegCloseKey(registry_root);
			RegDeleteTreeW(HKEY_CURRENT_USER,
				registry_path.c_str());
		}
#endif
		pl_play_record_free(&installed);
		pl_catalog_free(&catalog);
		launcher_settings_clear(&settings);
	}

	void serve()
	{
		documents = std::make_unique<publisher_test::HttpServer>(
			fixture.releases);
		files = std::make_unique<publisher_test::HttpServer>(
			fixture.repository);
		first_source = documents->url + "/channels/stable.json";
		other_source = documents->url + "/channels/preview.json";
		documents->respond("/index-first.json", 200,
			"{\"schema\":\"publisher.launcher-index/2\","
			"\"file_repositories\":[\"" + files->url + "\"],"
			"\"channels\":{\"stable\":\"channels/stable.json\"}}");
		documents->respond("/index-other.json", 200,
			"{\"schema\":\"publisher.launcher-index/2\","
			"\"channels\":{\"stable\":\"channels/shadowed.json\","
			"\"preview\":\"channels/preview.json\"}}");
	}

	void set_indexes()
	{
		for (auto file : {"/index-first.json", "/index-other.json"}) {
			auto url = documents->url + file;
			ASSERT_EQ(launcher_settings_add(&settings, url.c_str(),
				&error), PUBLISHER_OK) << error.message;
		}
	}

	void read_installed(const char *alias, const char *release,
		bool has_entrypoint = true)
	{
		pl_play_record_free(&installed);
		ASSERT_EQ(pl_read_play(settings.install_path, &installed,
			&error), PUBLISHER_OK) << error.message;
		EXPECT_STREQ(installed.channel, alias);
		EXPECT_STREQ(installed.release, release);
		EXPECT_EQ(installed.has_entrypoint, has_entrypoint);
	}
};

struct ListFrame {
	bool scrollbar = false;
	bool last_visible = false;
	nk_uint offset = 0;
};

struct LauncherListScenario {
	nk_context context{};
	nk_user_font font{};
	bool initialized = false;
	ListFrame channels;
	ListFrame indexes;

	~LauncherListScenario()
	{
		if (initialized)
			nk_free(&context);
	}

	ListFrame frame(const char *id, float height, bool scroll)
	{
		ListFrame result;
		context.style.scrollv.userdata =
			nk_handle_ptr(&result.scrollbar);
		nk_input_begin(&context);
		nk_input_motion(&context, 20, 20);
		if (scroll)
			nk_input_scroll(&context, nk_vec2(0, -10));
		nk_input_end(&context);
		if (nk_begin(&context, "List", nk_rect(0, 0, 240, 180),
			NK_WINDOW_NO_SCROLLBAR)) {
			float scrollbar_height;
			if (launcher_list_begin(&context, id, height, 20, 3,
				&scrollbar_height)) {
				struct nk_rect last{};
				for (int i = 0; i < 3; ++i) {
					nk_layout_row_dynamic(&context, 20, 1);
					nk_widget(&last, &context);
				}
				auto clip = nk_window_get_content_region(
					&context);
				result.last_visible = last.y >= clip.y &&
					last.y + last.h <= clip.y + clip.h;
				launcher_list_end(&context, scrollbar_height);
			} else {
				ADD_FAILURE() << "Cannot draw the " << id;
			}
			nk_group_get_scroll(&context, id, nullptr,
				&result.offset);
		}
		nk_end(&context);
		nk_clear(&context);
		return result;
	}
};

std::string read_value(std::istream &stream)
{
	size_t size = 0;
	if (!(stream >> size) || stream.get() != ':')
		throw std::runtime_error("Malformed launcher game output");
	std::string value(size, '\0');
	stream.read(value.data(), static_cast<std::streamsize>(size));
	if (!stream || stream.get() != '\n')
		throw std::runtime_error("Truncated launcher game output");
	return value;
}

}

GIVEN("^the launcher has written a diagnostic log$")
{
	ScenarioScope<LogScenario> scenario;
	publisher_test::write(scenario->path, "{\"reason\":\"failed\"}\n");
}

WHEN("^I choose View Log in the desktop launcher$")
{
	ScenarioScope<LogScenario> scenario;
	const char *previous = getenv("PUBLISHER_LOG");
	std::string saved = previous ? previous : "";
#ifdef _WIN32
	_putenv_s("PUBLISHER_LOG", scenario->path.string().c_str());
#else
	setenv("PUBLISHER_LOG", scenario->path.c_str(), 1);
#endif
	char *path = cli_log_path();
#ifdef _WIN32
	_putenv_s("PUBLISHER_LOG", saved.c_str());
#else
	if (saved.empty())
		unsetenv("PUBLISHER_LOG");
	else
		setenv("PUBLISHER_LOG", saved.c_str(), 1);
#endif
	ASSERT_NE(path, nullptr);
	EXPECT_EQ(fs::u8path(path), scenario->path);
	scenario->requested = launcher_open_log(path, [](const char *file) {
		return publisher_test::read(fs::u8path(file)) ==
			"{\"reason\":\"failed\"}\n";
	});
	free(path);
}

THEN("^the launcher requests opening that log file$")
{
	ScenarioScope<LogScenario> scenario;
	EXPECT_TRUE(scenario->requested);
}

GIVEN("^I have not opened the desktop launcher before$")
{
	ScenarioScope<AboutScenario> scenario;
	ASSERT_FALSE(fs::exists(fs::u8path(scenario->path)));
}

THEN("^About is due for launcher version \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, version);
	ScenarioScope<AboutScenario> scenario;
	EXPECT_TRUE(launcher_about_due(scenario->path.c_str(),
		version.c_str()));
}

WHEN("^the launcher shows About for version \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, version);
	ScenarioScope<AboutScenario> scenario;
	publisher_error error = {};
	ASSERT_EQ(launcher_about_seen(scenario->path.c_str(), version.c_str(),
		&error), PUBLISHER_OK) << error.message;
}

THEN("^About is skipped on reopening version \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, version);
	ScenarioScope<AboutScenario> scenario;
	EXPECT_FALSE(launcher_about_due(scenario->path.c_str(),
		version.c_str()));
}

GIVEN("^a desktop launcher with a default index and no saved options$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->serve();
}

WHEN("^I open the desktop launcher$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	auto url = scenario->documents->url + "/index-first.json";
	pl_catalog_free(&scenario->catalog);
	ASSERT_EQ(launcher_settings_load_or_default(
		scenario->preferences.u8string().c_str(), url.c_str(),
		&scenario->settings, &scenario->error), PUBLISHER_OK)
		<< scenario->error.message;
}

THEN("^the default index supplies the stable channel$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	bool cached = false;
	ASSERT_EQ(launcher_read_catalog(&scenario->settings, nullptr, nullptr,
		&scenario->catalog, &cached, &scenario->error), PUBLISHER_OK)
		<< scenario->error.message;
	ASSERT_EQ(scenario->catalog.index.channel_count, 1u);
	EXPECT_STREQ(scenario->catalog.index.channels[0].name, "stable");
}

WHEN("^I remove the index and save a game folder$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	launcher_settings_remove(&scenario->settings, 0);
	auto path = scenario->fixture.temporary.path / "different game";
	ASSERT_EQ(launcher_settings_set_options(&scenario->settings,
		path.u8string().c_str(), "", "", &scenario->error), PUBLISHER_OK)
		<< scenario->error.message;
	ASSERT_EQ(launcher_settings_save(
		scenario->preferences.u8string().c_str(), &scenario->settings,
		&scenario->error), PUBLISHER_OK) << scenario->error.message;
}

THEN("^the launcher uses the saved game folder$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	ASSERT_NE(scenario->settings.install_path, nullptr);
	EXPECT_EQ(fs::u8path(scenario->settings.install_path),
		scenario->fixture.temporary.path / "different game");
}

GIVEN("^two desktop launcher indexes with an overlapping channel alias$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->serve();
	scenario->set_indexes();
	auto &documents = *scenario->documents;
	documents.respond("/channels/stable.json", 200,
		"{\"schema\":\"publisher.channel/1\",\"release\":\"first\","
		"\"display\":{\"name\":{\"url\":\"" + documents.url +
		"/stable.txt\",\"refresh_seconds\":1},\"icon\":{\"url\":\"" +
		documents.url + "/stable.png\"}}}");
	documents.respond("/channels/preview.json", 200,
		"{\"schema\":\"publisher.channel/1\",\"release\":\"second\","
		"\"display\":{\"name\":\"Preview client\"}}");
	documents.respond("/stable.txt", 200, "Stable client\n");
	static const unsigned char png[] = {
		0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
		0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1,
		8, 6, 0, 0, 0, 0x1f, 0x15, 0xc4, 0x89,
		0, 0, 0, 13, 'I', 'D', 'A', 'T', 0x78, 0x9c, 0x63, 0x60,
		0x60, 0x60, 0xf8, 0x0f, 0, 1, 4, 1, 0, 0x5f, 0xe5, 0xc3,
		0x4b, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xae, 0x42, 0x60,
		0x82
	};
	documents.respond("/stable.png", 200,
		std::string(reinterpret_cast<const char *>(png), sizeof(png)));
}

WHEN("^I load the desktop launcher catalog$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	auto &settings = scenario->settings;
	bool cached = true;
	ASSERT_EQ(launcher_read_catalog(&settings, nullptr, nullptr,
		&scenario->catalog, &cached, &scenario->error),
		PUBLISHER_OK) << scenario->error.message;
	EXPECT_FALSE(cached);
}

THEN("^the first index supplies the overlapping channel's name and icon$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	auto &catalog = scenario->catalog;
	ASSERT_EQ(catalog.index.channel_count, 2u);
	EXPECT_STREQ(catalog.index.channels[1].name, "stable");
	EXPECT_EQ(catalog.index.channels[1].location, scenario->first_source);
	auto *display = catalog.channels[1].display;
	ASSERT_NE(display, nullptr);
	EXPECT_EQ(display->name.refresh_seconds, 1u);
	publisher_buffer *name = nullptr;
	publisher_buffer *icon = nullptr;
	auto status = pl_read_display_name(display->name.url, nullptr, nullptr,
		&name, &scenario->error);
	EXPECT_EQ(status, PUBLISHER_OK) << scenario->error.message;
	if (name)
		EXPECT_STREQ(static_cast<const char *>(
			publisher_buffer_data(name)), "Stable client");
	status = pl_read_display_icon(display->icon.url, nullptr, nullptr,
		&icon, &scenario->error);
	EXPECT_EQ(status, PUBLISHER_OK) << scenario->error.message;
	EXPECT_GT(publisher_buffer_size(icon), 33u);
	publisher_buffer_free(&name);
	publisher_buffer_free(&icon);
	EXPECT_EQ(scenario->documents->requests("/channels/shadowed.json"), 0u);
}

THEN("^the other channel has its own row and a fallback icon$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	auto &catalog = scenario->catalog;
	ASSERT_EQ(catalog.index.channel_count, 2u);
	EXPECT_STREQ(catalog.index.channels[0].name, "preview");
	auto *display = catalog.channels[0].display;
	ASSERT_NE(display, nullptr);
	EXPECT_STREQ(display->name.text, "Preview client");
	EXPECT_EQ(display->icon.url, nullptr);
}

THEN("^discovery has not downloaded a release snapshot$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	EXPECT_EQ(scenario->documents->requests("/snapshots/first.bin"), 0u);
	EXPECT_EQ(scenario->documents->requests("/snapshots/second.bin"), 0u);
	EXPECT_EQ(scenario->files->requests(), 0u);
}

GIVEN("^three rows in each desktop launcher list$")
{
	ScenarioScope<LauncherListScenario> scenario;
	scenario->font.height = 16;
	scenario->font.width = [](nk_handle, float, const char *, int length) {
		return 8.0f * length;
	};
	scenario->initialized = nk_init_default(&scenario->context,
		&scenario->font);
	ASSERT_TRUE(scenario->initialized);
	auto &style = scenario->context.style;
	style.window.group_border = 1;
	style.window.group_padding.y = 4;
	style.window.spacing.y = 4;
	style.scrollv.draw_end = [](nk_command_buffer *, nk_handle data) {
		*static_cast<bool *>(data.ptr) = true;
	};
}

WHEN("^both launcher lists have room for exactly three rows$")
{
	ScenarioScope<LauncherListScenario> scenario;
	// Three 20px rows, two 4px gaps, 4px top padding and 2px borders.
	scenario->channels = scenario->frame("Channels", 74, false);
	scenario->indexes = scenario->frame("Index list", 74, false);
}

THEN("^both launcher lists show all three rows without scrollbars$")
{
	ScenarioScope<LauncherListScenario> scenario;
	for (const auto &list : {scenario->channels, scenario->indexes}) {
		EXPECT_FALSE(list.scrollbar);
		EXPECT_TRUE(list.last_visible);
		EXPECT_EQ(list.offset, 0u);
	}
}

WHEN("^both launcher lists are shortened and scrolled$")
{
	ScenarioScope<LauncherListScenario> scenario;
	for (auto id : {"Channels", "Index list"}) {
		auto clipped = scenario->frame(id, 73, false);
		EXPECT_TRUE(clipped.scrollbar);
		EXPECT_FALSE(clipped.last_visible);
		scenario->frame(id, 73, true);
	}
	scenario->channels = scenario->frame("Channels", 73, false);
	scenario->indexes = scenario->frame("Index list", 73, false);
}

THEN("^both launcher lists have scrollbars and show their last row$")
{
	ScenarioScope<LauncherListScenario> scenario;
	for (const auto &list : {scenario->channels, scenario->indexes}) {
		EXPECT_TRUE(list.scrollbar);
		EXPECT_TRUE(list.last_visible);
		EXPECT_GT(list.offset, 0u);
	}
}

GIVEN("^two desktop launcher channels with playable releases$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	const char *child = std::getenv("PUBLISHER_TEST_GAME_FIXTURE");
	ASSERT_NE(child, nullptr);
	scenario->game_fixture = child;
	auto bytes = publisher_test::read(fs::u8path(child));
	auto &fixture = scenario->fixture;
	fixture.add(scenario->first_game, bytes);
	fixture.publish("first", {}, scenario->first_game);
	fixture.channel("stable", "first");
	fixture.add(scenario->other_game, bytes);
	fixture.publish("second", {}, scenario->other_game,
		scenario->release_arguments);
	fixture.channel("preview", "second");
	scenario->serve();
	scenario->set_indexes();
}

GIVEN("^two enabled overlay channels from separate indexes$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	auto &fixture = scenario->fixture;
	auto &settings = scenario->settings;
	auto &error = scenario->error;
	for (std::string name : {"red", "blue"}) {
		for (auto &entry : fixture.entries)
			publisher_version_free(&entry.version);
		fixture.entries.clear();
		fixture.add("theme.txt", name);
		fixture.publish(name, {}, "theme.txt", {"ignored"});
		fixture.channel(name, name);
		auto path = "/" + name + ".json";
		auto url = scenario->documents->url + path;
		scenario->documents->respond(path, 200,
			R"({"schema":"publisher.launcher-index/2",)"
			R"("channels":{"theme":"channels/)" + name +
			R"(.json"}})");
		auto &set = settings.overlays;
		ASSERT_EQ(launcher_subscribe(&set, url.c_str(), &error),
			PUBLISHER_OK);
		auto row = set.index_count - 1;
		pl_index index{};
		ASSERT_EQ(pl_read_indexes(set.indexes + row, 1, nullptr,
			nullptr, &index, &error), PUBLISHER_OK);
		ASSERT_EQ(index.channel_count, 1u);
		EXPECT_EQ(launcher_add_overlay(&set, row, index.channels,
			&error), PUBLISHER_OK);
		pl_index_free(&index);
		EXPECT_EQ(scenario->documents->requests("/snapshots/" + name +
			".bin"), 0u);
	}
	bool cached = false;
	ASSERT_EQ(launcher_read_catalog(&settings, nullptr, nullptr,
		&scenario->catalog, &cached, &error), PUBLISHER_OK);
	EXPECT_EQ(scenario->catalog.index.channel_count, 2u);
}

THEN("^matching overlay display names show their distinct index paths$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	const auto &set = scenario->settings.overlays;
	auto &server = *scenario->documents;
	auto host = server.url.substr(server.url.find("://") + 3);
	server.respond("/channels/red.json", 200,
		R"({"schema":"publisher.channel/1","release":"red",)"
		R"("display":{"name":"Theme pack"}})");
	server.respond("/channels/blue.json", 200,
		R"({"schema":"publisher.channel/1","release":"blue",)"
		R"("display":{"name":{"url":")" + server.url +
		R"(/theme.txt"}}})");
	server.respond("/theme.txt", 200, "Theme pack\n");
	launcher_overlay_index indexes[2]{};
	launcher_overlay_name name{};
	indexes[1].names = &name;
	for (size_t i = 0; i < 2; ++i) {
		auto &catalog = indexes[i].catalog;
		ASSERT_EQ(pl_catalog_read(set.indexes + i, 1, nullptr, nullptr,
			&catalog, &scenario->error), PUBLISHER_OK);
		ASSERT_EQ(catalog.index.channel_count, 1u);
		ASSERT_NE(catalog.channels[0].display, nullptr);
	}
	char label[OVERLAY_LABEL_SIZE];
	launcher_overlay_label(set, indexes, 0, set.items[0].alias, label);
	EXPECT_STREQ("Theme pack", label);
	launcher_overlay_label(set, indexes, 1, set.items[1].alias, label);
	EXPECT_STREQ("theme", label);
	auto url = indexes[1].catalog.channels[0].display->name.url;
	EXPECT_EQ(pl_read_display_name(url, nullptr, nullptr, &name.fetched,
		&scenario->error), PUBLISHER_OK);
	launcher_overlay_label(set, indexes, 0, set.items[0].alias, label);
	EXPECT_EQ("Theme pack (" + host + "/red.json)", label);
	launcher_overlay_label(set, indexes, 1, set.items[1].alias, label);
	EXPECT_EQ("Theme pack (" + host + "/blue.json)", label);
	publisher_buffer_free(&name.fetched);
	for (auto &index : indexes)
		pl_catalog_free(&index.catalog);
}

THEN("^the second overlay supplies the shared file$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	EXPECT_EQ(publisher_test::read(scenario->fixture.install / "theme.txt"),
		"blue");
}

WHEN("^I reverse the saved overlay order$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	launcher_swap_overlays(&scenario->settings.overlays, 0, 1);
	auto path = scenario->preferences.u8string();
	ASSERT_EQ(launcher_settings_save(path.c_str(),
		&scenario->settings, &scenario->error), PUBLISHER_OK);
}

THEN("^the launcher requires an update before playing$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	EXPECT_EQ(launcher_play_installed(&scenario->settings,
		&scenario->installed, nullptr, nullptr, &scenario->error),
		PUBLISHER_CONFLICT);
	EXPECT_FALSE(fs::exists(scenario->game_output));
}

THEN("^the first overlay supplies the shared file$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	EXPECT_EQ(publisher_test::read(scenario->fixture.install / "theme.txt"),
		"red");
}

WHEN("^I save the desktop launcher options and update the first channel$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	auto path = scenario->fixture.install.u8string();
	auto preferences = scenario->preferences.u8string();
	auto &settings = scenario->settings;
	auto &error = scenario->error;
	const auto &extra = scenario->extra_arguments;
	char *arguments = nullptr;
	ASSERT_EQ(gui_arguments_format(extra.data(), extra.size(), &arguments,
		&error), PUBLISHER_OK) << error.message;
	auto status = launcher_settings_set_options(&settings, path.c_str(),
		arguments, scenario->game_fixture.c_str(), &error);
	free(arguments);
	ASSERT_EQ(status, PUBLISHER_OK) << error.message;
	ASSERT_EQ(launcher_settings_save(preferences.c_str(), &settings,
		&error), PUBLISHER_OK) << error.message;
	auto report = [](uint64_t completed, uint64_t total, void *state) {
		auto *s = static_cast<LauncherGuiScenario *>(state);
		s->work_progress.emplace_back(completed, total);
	};
	ASSERT_EQ(launcher_update_channel(&settings, "stable",
		scenario->first_source.c_str(), "Stable client", nullptr,
		&*scenario, &error, false, nullptr, false, report),
		PUBLISHER_OK) << error.message;
}

THEN("^update progress increases against a fixed total until it is complete$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	const auto &events = scenario->work_progress;
	ASSERT_FALSE(events.empty());
	const auto total = events.front().second;
	// One loose file requires inspection, staging, staging finalization,
	// activation, verification and cleanup.
	ASSERT_EQ(total, 6u);
	uint64_t last = 0;
	EXPECT_EQ(events.front().first, 0u);
	for (const auto &[completed, expected] : events) {
		EXPECT_EQ(expected, total);
		EXPECT_GE(completed, last);
		EXPECT_LE(completed, last + 1);
		last = completed;
	}
	EXPECT_EQ(last, total);
}

THEN("^the first channel is installed and the game has not started$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->read_installed("stable", "first");
	EXPECT_TRUE(fs::exists(scenario->fixture.install /
		scenario->first_game));
	EXPECT_FALSE(fs::exists(scenario->game_output));
}

WHEN("^I damage the installed game and repair the first channel$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	publisher_test::write(scenario->fixture.install / scenario->first_game,
		"damaged");
	ASSERT_EQ(launcher_update_channel(&scenario->settings, "stable",
		scenario->first_source.c_str(), "Stable client", nullptr,
		nullptr, &scenario->error, false, nullptr, true), PUBLISHER_OK)
		<< scenario->error.message;
}

THEN("^the original game is restored without starting it$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->read_installed("stable", "first");
	auto game = scenario->fixture.install / scenario->first_game;
	EXPECT_EQ(publisher_test::read(game),
		publisher_test::read(fs::u8path(scenario->game_fixture)));
	EXPECT_FALSE(fs::exists(scenario->game_output));
}

WHEN("^I interrupt the switch to the second channel before activation$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	auto stop = [](const publisher_progress *progress, void *) -> int {
		return !progress->phase || strcmp(progress->phase, "copy");
	};
	ASSERT_EQ(launcher_update_channel(&scenario->settings, "preview",
		scenario->other_source.c_str(), "Preview client", stop, nullptr,
		&scenario->error), PUBLISHER_CANCELLED)
		<< scenario->error.message;
	bool pending = false;
	ASSERT_EQ(pl_read_play(scenario->settings.install_path,
		&scenario->installed, &scenario->error, &pending),
		PUBLISHER_NOT_FOUND);
	ASSERT_TRUE(pending);
}

WHEN("^I discard the pending desktop launcher update$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	pl_options options = {};
	options.install = scenario->settings.install_path;
	ASSERT_EQ(pl_discard_pending(&options, &scenario->error), PUBLISHER_OK)
		<< scenario->error.message;
}

THEN("^the pending switch is gone and the original files remain$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	bool pending = true;
	auto status = pl_read_play(scenario->settings.install_path,
		&scenario->installed, &scenario->error, &pending);
	ASSERT_TRUE(status == PUBLISHER_OK || status == PUBLISHER_NOT_FOUND)
		<< scenario->error.message;
	EXPECT_FALSE(pending);
	auto game = scenario->fixture.install / scenario->first_game;
	EXPECT_EQ(publisher_test::read(game),
		publisher_test::read(fs::u8path(scenario->game_fixture)));
	EXPECT_FALSE(fs::exists(scenario->fixture.install /
		scenario->other_game));
}

WHEN("^the first channel's snapshot changes its executable and launch setup$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	const auto &replacement = scenario->fixture.entries.back();
	const auto *file = publisher_version_info(replacement.version);
	publisher_release_entry entry{file->name, file->version,
		PUBLISHER_LOOSE, nullptr};
	publisher_release_info info{};
	info.name = "first";
	info.entries = &entry;
	info.entry_count = 1;
	publisher_buffer *bytes = nullptr;
	ASSERT_EQ(publisher_release_encode(&info, &bytes, &scenario->error),
		PUBLISHER_OK) << scenario->error.message;
	std::string manifest((const char *)publisher_buffer_data(bytes),
		publisher_buffer_size(bytes));
	publisher_buffer_free(&bytes);
	scenario->documents->respond("/snapshots/first.bin", 200, manifest);
}

WHEN("^I update the same desktop launcher channel$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	ASSERT_EQ(launcher_update_channel(&scenario->settings, "stable",
		scenario->first_source.c_str(), "Stable client", nullptr,
		nullptr, &scenario->error), PUBLISHER_OK)
		<< scenario->error.message;
}

#ifdef _WIN32
GIVEN("^Sweet Tea uses (a separate folder|the selected folder) with "
	"(datadir|oldDir|no path) in the registry$")
{
	REGEX_PARAM(std::string, location);
	REGEX_PARAM(std::string, setting);
	ScenarioScope<LauncherGuiScenario> scenario;
	auto &fixture = scenario->fixture;
	scenario->legacy = location == "the selected folder" ? fixture.install :
		fixture.temporary.path / L"Sweet Tea \u00e9";
	const char *asset = "data/legacy.bin";
	const std::string content = "Sweet Tea asset";
	const auto *info = fixture.add(asset, content, "piggs/assets.hogg");
	scenario->legacy_object = std::string("/objects/") + info->sha256;
	fixture.add("cg.dll", "updated DLL");
	fixture.publish();
	fixture.channel("stable");
	const auto object = fixture.repository / "objects" / info->sha256;
	scenario->legacy_payload = publisher_test::read(object);
	ASSERT_TRUE(fs::remove(object));
	scenario->legacy_pigg = scenario->legacy / "piggs/base.PIGG";
	fs::create_directories(scenario->legacy_pigg.parent_path());
	const auto path = scenario->legacy_pigg.u8string();
	pg_context *context = nullptr;
	pg_archive_builder *builder = nullptr;
	pg_error detail = {};
	ASSERT_EQ(pg_context_open(&context, &detail), PG_OK);
	ASSERT_EQ(pg_archive_builder_create(context, path.c_str(), PG_PIGG2,
		0, &builder, &detail), PG_OK) << detail.message;
	ASSERT_EQ(pg_archive_builder_write_all(builder, asset, content.data(),
		content.size(), nullptr, &detail), PG_OK) << detail.message;
	ASSERT_EQ(pg_archive_builder_finish(builder, &detail), PG_OK)
		<< detail.message;
	ASSERT_EQ(pg_archive_builder_close(&builder, &detail), PG_OK);
	ASSERT_EQ(pg_context_close(&context, &detail), PG_OK);
	scenario->pigg_bytes = publisher_test::read(scenario->legacy_pigg);

	scenario->serve();
	scenario->set_indexes();
	ASSERT_EQ(launcher_settings_set_options(&scenario->settings,
		fixture.install.u8string().c_str(), "", "", &scenario->error),
		PUBLISHER_OK) << scenario->error.message;
	scenario->registry_path = L"Software\\Publisher-Legacy-Test-" +
		fixture.temporary.path.filename().wstring();
	ASSERT_EQ(RegCreateKeyExW(HKEY_CURRENT_USER,
		scenario->registry_path.c_str(), 0, nullptr,
		REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr,
		&scenario->registry_root, nullptr),
		ERROR_SUCCESS);
	ASSERT_EQ(RegOverridePredefKey(HKEY_CURRENT_USER,
		scenario->registry_root), ERROR_SUCCESS);
	scenario->registry_overridden = true;
	if (setting == "no path")
		return;
	HKEY settings = nullptr;
	ASSERT_EQ(RegCreateKeyExW(scenario->registry_root,
		L"Software\\Thunderspy Gaming\\Sweet Tea", 0, nullptr,
		REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr, &settings,
		nullptr),
		ERROR_SUCCESS);
	const auto value = scenario->legacy.wstring();
	const auto *key = setting == "datadir" ? L"datadir" : L"oldDir";
	auto written = RegSetValueExW(settings, key, 0, REG_SZ,
		(const BYTE *)value.c_str(),
		(DWORD)((value.size() + 1) * sizeof(wchar_t)));
	RegCloseKey(settings);
	ASSERT_EQ(written, ERROR_SUCCESS);
}

GIVEN("^the Sweet Tea folder contains old game files and a screenshot$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	const auto &legacy = scenario->legacy;
	publisher_test::write(legacy / "cg.dll", "original DLL");
	publisher_test::write(legacy / "Thunderspy.exe", "original game");
	publisher_test::write(legacy / "screenshots/photo.jpg", "photo");
}

WHEN("^I (accept the Sweet Tea migration offer|manually check for Sweet Tea "
	"files and accept the offer)$")
{
	REGEX_PARAM(std::string, choice);
	ScenarioScope<LauncherGuiScenario> scenario;
	char *source = nullptr;
	bool prompt = false;
	const char *preferences = scenario->migration_path.c_str();
	ASSERT_EQ(scenario->check_migration(choice.front() == 'm', &source,
		&prompt), PUBLISHER_OK) << scenario->error.message;
	ASSERT_TRUE(prompt);
	ASSERT_NE(source, nullptr);
	EXPECT_TRUE(launcher_same_install(source,
		scenario->legacy.u8string().c_str()));
	auto saved = launcher_save_legacy_migration(preferences, source,
		&scenario->error, scenario->in_place);
	free(source);
	ASSERT_EQ(saved, PUBLISHER_OK) << scenario->error.message;
}

WHEN("^I skip Sweet Tea migration and choose not to be asked again$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	const char *preferences = scenario->migration_path.c_str();
	ASSERT_EQ(launcher_save_legacy_migration(preferences,
		"", &scenario->error), PUBLISHER_OK) << scenario->error.message;
}

WHEN("^the selected channel changes before migration can start$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	char *source = nullptr;
	bool prompt = true;
	const char *preferences = scenario->migration_path.c_str();
	ASSERT_EQ(scenario->check_migration(false, &source, &prompt),
		PUBLISHER_OK) << scenario->error.message;
	ASSERT_NE(source, nullptr);
	EXPECT_FALSE(prompt);
	const launcher_legacy_migration migration = {preferences, source,
		scenario->in_place};
	EXPECT_EQ(launcher_update_channel(&scenario->settings, "stable",
		scenario->other_source.c_str(), "Stable client", nullptr,
		nullptr, &scenario->error, false, nullptr, false, nullptr,
		nullptr, &migration), PUBLISHER_CONFLICT)
		<< scenario->error.message;
	free(source);
}

WHEN("^I manually check and skip without suppressing the Sweet Tea offer$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	const char *preferences = scenario->migration_path.c_str();
	char *source = nullptr;
	bool prompt = false;
	ASSERT_EQ(scenario->check_migration(true, &source, &prompt),
		PUBLISHER_OK) << scenario->error.message;
	EXPECT_TRUE(prompt);
	EXPECT_NE(source, nullptr);
	free(source);
	ASSERT_EQ(launcher_save_legacy_migration(preferences, nullptr,
		&scenario->error), PUBLISHER_OK) << scenario->error.message;
}

THEN("^the launcher offers Sweet Tea migration automatically again$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	char *source = nullptr;
	bool prompt = false;
	ASSERT_EQ(scenario->check_migration(false, &source, &prompt),
		PUBLISHER_OK) << scenario->error.message;
	EXPECT_TRUE(prompt);
	EXPECT_NE(source, nullptr);
	free(source);
}

WHEN("^I update the channel with the saved migration choice$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	char *source = nullptr;
	bool prompt = true;
	const char *preferences = scenario->migration_path.c_str();
	ASSERT_EQ(scenario->check_migration(false, &source, &prompt),
		PUBLISHER_OK) << scenario->error.message;
	ASSERT_NE(source, nullptr);
	EXPECT_FALSE(prompt);
	const launcher_legacy_migration migration = {preferences, source,
		scenario->in_place};
	scenario->legacy_requests = scenario->files->requests(
		scenario->legacy_object);
	auto status = launcher_update_channel(&scenario->settings, "stable",
		scenario->first_source.c_str(), "Stable client", nullptr,
		nullptr, &scenario->error, false, nullptr, false, nullptr,
		nullptr, &migration);
	free(source);
	ASSERT_EQ(status, PUBLISHER_OK) << scenario->error.message;
}

THEN("^the launcher no longer offers or uses Sweet Tea migration "
	"automatically$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	char *source = nullptr;
	bool prompt = true;
	ASSERT_EQ(scenario->check_migration(false, &source, &prompt),
		PUBLISHER_OK) << scenario->error.message;
	EXPECT_FALSE(prompt);
	EXPECT_EQ(source, nullptr);
	free(source);
}

THEN("^the desktop update cannot use the Sweet Tea PIGG without consent$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	EXPECT_EQ(launcher_update_channel(&scenario->settings, "stable",
		scenario->first_source.c_str(), "Stable client", nullptr,
		nullptr, &scenario->error), PUBLISHER_NOT_FOUND)
		<< scenario->error.message;
}

THEN("^the desktop update preserves old game files when content is missing$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	EXPECT_EQ(launcher_update_channel(&scenario->settings, "stable",
		scenario->first_source.c_str(), "Stable client", nullptr,
		nullptr, &scenario->error), PUBLISHER_NOT_FOUND)
		<< scenario->error.message;
	const auto &legacy = scenario->legacy;
	EXPECT_EQ(publisher_test::read(legacy / "cg.dll"), "original DLL");
	EXPECT_EQ(publisher_test::read(legacy / "Thunderspy.exe"),
		"original game");
	EXPECT_EQ(publisher_test::read(scenario->legacy_pigg),
		scenario->pigg_bytes);
	EXPECT_FALSE(fs::exists(legacy / ".launcher/sweet-tea"));
}

WHEN("^the repository supplies the missing game content$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->files->respond(scenario->legacy_object, 200,
		scenario->legacy_payload);
}

THEN("^the desktop update replaces the conflicting game files$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	ASSERT_EQ(launcher_update_channel(&scenario->settings, "stable",
		scenario->first_source.c_str(), "Stable client", nullptr,
		nullptr, &scenario->error), PUBLISHER_OK)
		<< scenario->error.message;
	const auto &legacy = scenario->legacy;
	EXPECT_EQ(publisher_test::read(legacy / "cg.dll"), "updated DLL");
	EXPECT_EQ(publisher_test::read(legacy / "Thunderspy.exe"),
		"original game");
	EXPECT_EQ(publisher_test::read(legacy / "screenshots/photo.jpg"),
		"photo");
	EXPECT_FALSE(fs::exists(legacy / ".launcher/sweet-tea"));
}

THEN("^the desktop launcher has installed the asset from the PIGG$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	publisher_launcher_test::Archive archive(
		scenario->fixture.install / "piggs/assets.hogg");
	EXPECT_EQ(archive.read("data/legacy.bin"), "Sweet Tea asset");
	auto pigg = scenario->legacy_pigg;
	if (scenario->legacy == scenario->fixture.install) {
		EXPECT_FALSE(fs::exists(pigg));
		pigg = scenario->legacy / ".launcher/sweet-tea/piggs" /
			pigg.filename();
	}
	EXPECT_EQ(publisher_test::read(pigg), scenario->pigg_bytes);
	EXPECT_EQ(scenario->files->requests(scenario->legacy_object),
		scenario->legacy_requests);
}

THEN("^the launcher has installed the new DLL and preserved the originals$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	const auto &install = scenario->fixture.install;
	const auto &legacy = scenario->legacy;
	EXPECT_EQ(publisher_test::read(install / "cg.dll"), "updated DLL");
	EXPECT_EQ(publisher_test::read(legacy / "screenshots/photo.jpg"),
		"photo");
	EXPECT_FALSE(fs::exists(install / "Thunderspy.exe"));
	const auto backup = install / ".launcher/sweet-tea";
	const auto &originals = legacy == install ? backup : legacy;
	EXPECT_EQ(publisher_test::read(originals / "cg.dll"), "original DLL");
	EXPECT_EQ(publisher_test::read(originals / "Thunderspy.exe"),
		"original game");
	if (legacy != install) {
		EXPECT_FALSE(fs::exists(backup));
		EXPECT_FALSE(fs::exists(legacy / ".launcher"));
	}
}
#endif

WHEN("^the index changes the selected channel's location$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->documents->respond("/index-first.json", 200,
		"{\"schema\":\"publisher.launcher-index/2\",\"channels\":{"
		"\"stable\":\"channels/preview.json\"}}");
}

THEN("^the desktop launcher requires a refresh before updating the channel$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	EXPECT_EQ(launcher_update_channel(&scenario->settings, "stable",
		scenario->first_source.c_str(), "Stable client", nullptr,
		nullptr, &scenario->error), PUBLISHER_CONFLICT);
	scenario->read_installed("stable", "first");
}

THEN("^the installed channel keeps its release name and uses the revised "
	"content$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->read_installed("stable", "first", false);
	const auto &install = scenario->fixture.install;
	EXPECT_FALSE(fs::exists(install / scenario->first_game));
	ASSERT_TRUE(fs::exists(install / scenario->other_game));
	EXPECT_EQ(publisher_test::read(install / scenario->other_game),
		publisher_test::read(fs::u8path(scenario->game_fixture)));
}

WHEN("^I update the other desktop launcher channel$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	fs::remove(scenario->game_output);
	ASSERT_EQ(launcher_update_channel(&scenario->settings, "preview",
		scenario->other_source.c_str(), "Preview client", nullptr,
		nullptr, &scenario->error), PUBLISHER_OK)
		<< scenario->error.message;
}

THEN("^the other channel is installed at the same path$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->read_installed("preview", "second");
	EXPECT_TRUE(fs::exists(scenario->fixture.install /
		scenario->other_game));
	EXPECT_FALSE(fs::exists(scenario->game_output));
}

WHEN("^I reopen the desktop launcher while both indexes are unreachable$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->documents.reset();
	scenario->files.reset();
	pl_play_record_free(&scenario->installed);
	launcher_settings_clear(&scenario->settings);
	auto path = scenario->preferences.u8string();
	auto &settings = scenario->settings;
	auto &error = scenario->error;
	ASSERT_EQ(launcher_settings_load(path.c_str(), &settings,
		&error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(settings.index_count, 2u);
	ASSERT_NE(pl_catalog_read(settings.indexes, settings.index_count,
		nullptr, nullptr, &scenario->catalog, &error), PUBLISHER_OK);
	scenario->read_installed("preview", "second");
	EXPECT_STREQ(scenario->installed.display_name, "Preview client");
}

WHEN("^I play the installed desktop launcher channel$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	ASSERT_EQ(launcher_play_installed(&scenario->settings,
		&scenario->installed, nullptr, nullptr, &scenario->error),
		PUBLISHER_OK) << scenario->error.message;
}

WHEN("^I switch back to the first channel from the offline channel list$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	auto &settings = scenario->settings;
	auto &catalog = scenario->catalog;
	pl_catalog_free(&catalog);
	bool cached = false;
	ASSERT_EQ(launcher_read_catalog(&settings, nullptr, nullptr,
		&catalog, &cached, &scenario->error), PUBLISHER_OK)
		<< scenario->error.message;
	ASSERT_TRUE(cached);
	ASSERT_EQ(catalog.index.channel_count, 2u);
	auto active = launcher_installed_channel_row(&catalog,
		&scenario->installed);
	ASSERT_LT(active, catalog.index.channel_count);
	ASSERT_STREQ(catalog.index.channels[active].name, "preview");
	const auto &first = catalog.index.channels[1 - active];
	ASSERT_STREQ(first.name, "stable");
	ASSERT_EQ(first.location, nullptr);
	bool used_cache = false;
	ASSERT_EQ(launcher_update_channel(&settings, first.name,
		first.source_digest, first.name, nullptr, nullptr,
		&scenario->error, cached, &used_cache), PUBLISHER_OK)
		<< scenario->error.message;
	EXPECT_TRUE(used_cache);
	scenario->read_installed("stable", "first");
	EXPECT_EQ(launcher_installed_channel_row(&catalog,
		&scenario->installed), 1 - active);
	EXPECT_FALSE(fs::exists(scenario->fixture.install /
		scenario->other_game));
}

WHEN("^the subscriptions go offline before I update the first channel$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	scenario->documents.reset();
	scenario->files.reset();
	bool used_cache = false;
	ASSERT_EQ(launcher_update_channel(&scenario->settings, "stable",
		scenario->first_source.c_str(), "Stable client", nullptr,
		nullptr, &scenario->error, false, &used_cache), PUBLISHER_OK)
		<< scenario->error.message;
	EXPECT_TRUE(used_cache);
}

THEN("^the game starts in the installation with the saved literal arguments$")
{
	ScenarioScope<LauncherGuiScenario> scenario;
	auto deadline = std::chrono::steady_clock::now() +
		std::chrono::seconds(5);
	while (!fs::exists(scenario->game_output) &&
		std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	ASSERT_TRUE(fs::exists(scenario->game_output));
	std::istringstream output(publisher_test::read(scenario->game_output));
	EXPECT_TRUE(fs::equivalent(fs::u8path(read_value(output)),
		scenario->fixture.install));
#if defined(__linux__)
	if (!strcmp(scenario->installed.channel, "preview"))
		EXPECT_TRUE(fs::equivalent(fs::u8path(read_value(output)),
			scenario->fixture.install / scenario->other_game));
#endif
	if (!strcmp(scenario->installed.channel, "preview"))
		for (auto argument : scenario->release_arguments)
			EXPECT_EQ(read_value(output), argument);
	for (auto argument : scenario->extra_arguments)
		EXPECT_EQ(read_value(output), argument);
	EXPECT_EQ(output.peek(), EOF);
}

}
