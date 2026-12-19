#include "../../gui/launcher_settings.h"
#include "../../gui/launcher_actions.h"
#include "../support.hpp"
#include "../../gui/launcher.h"
#include "../../gui/launcher_menu.h"
#include "../../gui/renderer.h"
#include "../../launcher/catalog.h"

#include <gtest/gtest.h>
#include <cstdlib>
#include <cstring>

namespace {

class LauncherSettings : public testing::Test {
protected:
	void TearDown() override
	{
		launcher_settings_clear(&saved);
		launcher_settings_clear(&loaded);
	}

	publisher_test::TemporaryDirectory directory;
	std::string path = (directory.path /
		"launcher settings.json").u8string();
	launcher_settings saved = {};
	launcher_settings loaded = {};
	publisher_error error = {};
};

TEST_F(LauncherSettings, BorrowingFilesRequiresNewConsentToMigrateInPlace)
{
	const auto game = directory.path / "game";
	publisher_test::write(game / "piggs/base.pigg", "old archive");
	auto root = game.u8string();
	auto alias = (game / ".").u8string();
	ASSERT_EQ(launcher_save_legacy_migration(path.c_str(), root.c_str(),
		&error), PUBLISHER_OK);
	char *source = nullptr;
	bool prompt = false, same = false;
	ASSERT_EQ(launcher_check_legacy_migration(path.c_str(), false,
		&source, &prompt, &error, alias.c_str(), &same), PUBLISHER_OK);
	EXPECT_TRUE(prompt);
	EXPECT_TRUE(same);
	free(source);

	ASSERT_EQ(launcher_save_legacy_migration(path.c_str(), root.c_str(),
		&error, true), PUBLISHER_OK);
	ASSERT_EQ(launcher_check_legacy_migration(path.c_str(), false,
		&source, &prompt, &error, alias.c_str(), &same), PUBLISHER_OK);
	EXPECT_FALSE(prompt);
	EXPECT_TRUE(same);
	free(source);
}

TEST_F(LauncherSettings, RoundTripsOrderNativePathsAndLiteralArguments)
{
	const char *first = "https://example.org/index.json?key=value#position";
	const char *arguments = "--flag \"quoted value\" \"\" $HOME";
	std::string local = (directory.path / "local index.json").u8string();
	std::string install = (directory.path / "my game").u8string();
	ASSERT_EQ(launcher_settings_add(&saved, first, &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_EQ(launcher_settings_add(&saved, local.c_str(), &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(launcher_settings_set_options(&saved, install.c_str(),
		arguments, "custom-wine", &error), PUBLISHER_OK)
		<< error.message;
	ASSERT_EQ(launcher_settings_save(path.c_str(), &saved, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(launcher_settings_load(path.c_str(), &loaded, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(loaded.index_count, 2u);
	EXPECT_STREQ(loaded.indexes[0], first);
	EXPECT_EQ(publisher_test::fs::u8path(loaded.indexes[1]),
		publisher_test::fs::u8path(local));
	EXPECT_EQ(publisher_test::fs::u8path(loaded.install_path),
		publisher_test::fs::u8path(install));
	EXPECT_STREQ(loaded.arguments, arguments);
	EXPECT_STREQ(loaded.wine_runner, "custom-wine");

	launcher_settings_remove(&loaded, 0);
	ASSERT_EQ(launcher_settings_save(path.c_str(), &loaded, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(launcher_settings_load(path.c_str(), &saved, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(saved.index_count, 1u);
	EXPECT_STREQ(saved.indexes[0], loaded.indexes[0]);
}

TEST_F(LauncherSettings, DefaultIndexOnlyFillsAnEmptyList)
{
	const char *index = "https://example.org/default.json";
	const char *custom = "https://example.org/custom.json";
	ASSERT_EQ(launcher_settings_default_index(&saved, "", &error),
		PUBLISHER_OK);
	EXPECT_EQ(saved.index_count, 0u);
	ASSERT_EQ(launcher_settings_default_index(&saved, index, &error),
		PUBLISHER_OK);
	ASSERT_EQ(saved.index_count, 1u);
	EXPECT_STREQ(saved.indexes[0], index);
	launcher_settings_remove(&saved, 0);
	ASSERT_EQ(launcher_settings_add(&saved, custom, &error), PUBLISHER_OK);
	ASSERT_EQ(launcher_settings_default_index(&saved, index, &error),
		PUBLISHER_OK);
	ASSERT_EQ(launcher_settings_save(path.c_str(), &saved, &error),
		PUBLISHER_OK);
	ASSERT_EQ(launcher_settings_load_or_default(path.c_str(), index,
		&loaded, &error), PUBLISHER_OK);
	ASSERT_EQ(loaded.index_count, 1u);
	EXPECT_STREQ(loaded.indexes[0], custom);
}

TEST_F(LauncherSettings, InvalidEditsPreserveExistingSettings)
{
	ASSERT_EQ(launcher_settings_set_options(&saved, "", "--old", "",
		&error), PUBLISHER_OK);
	ASSERT_EQ(launcher_settings_copy(&saved, &loaded, &error),
		PUBLISHER_OK);
	EXPECT_EQ(launcher_settings_add(&loaded, "ftp://example.org/index",
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(launcher_settings_set_options(&loaded, "", "\"unclosed",
		"", &error), PUBLISHER_INVALID);
	EXPECT_EQ(loaded.index_count, 0u);
	EXPECT_STREQ(loaded.arguments, "--old");
	EXPECT_STREQ(saved.arguments, "--old");
}

TEST_F(LauncherSettings, MissingAndMalformedFilesHaveDistinctResults)
{
	EXPECT_EQ(launcher_settings_load(path.c_str(), &loaded, &error),
		PUBLISHER_NOT_FOUND);
	publisher_test::write(directory.path / "launcher settings.json", "{}");
	EXPECT_EQ(launcher_settings_load(path.c_str(), &loaded, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(loaded.index_count, 0u);
	EXPECT_EQ(loaded.install_path, nullptr);
	EXPECT_EQ(launcher_settings_load_or_default(path.c_str(),
		"https://example.org/default.json", &loaded, &error),
		PUBLISHER_INTEGRITY);
	EXPECT_EQ(loaded.index_count, 0u);
}

TEST(LauncherPresentation, ChoosesDisplayNamesAndRequiresExactInstalledSource)
{
	char alias[] = "example";
	char location[] = "https://example.org/channels/example.json?token=one";
	pl_index_entry entries[] = {{alias, location, 0}};
	publisher_channel_display display = {};
	display.name.text = "Example server";
	pl_channel_card cards[] = {{&display, {}}};
	pl_catalog catalog = {};
	catalog.index.channels = entries;
	catalog.index.channel_count = 1;
	catalog.channels = cards;
	EXPECT_STREQ(launcher_channel_title(&catalog, 0, nullptr),
		"Example server");
	display.name.text = "";
	EXPECT_STREQ(launcher_channel_title(&catalog, 0, nullptr), alias);
	publisher_buffer *name = nullptr;
	publisher_error error = {};
	ASSERT_EQ(publisher_normalize_name("remote-name", &name, &error),
		PUBLISHER_OK) << error.message;
	EXPECT_STREQ(launcher_channel_title(&catalog, 0, name), "remote-name");
	publisher_buffer_free(&name);

	pl_play_record installed = {};
	installed.channel = alias;
	ASSERT_EQ(pl_play_source_digest(location, installed.source_digest,
		&error), PUBLISHER_OK) << error.message;
	EXPECT_EQ(launcher_installed_channel_row(&catalog, &installed), 0u);
	location[strlen(location) - 1] = '2';
	EXPECT_EQ(launcher_installed_channel_row(&catalog, &installed),
		SIZE_MAX);
	entries[0].location = nullptr;
	EXPECT_EQ(launcher_installed_channel_row(&catalog, &installed),
		SIZE_MAX);
	memcpy(entries[0].source_digest, installed.source_digest,
		sizeof(entries[0].source_digest));
	EXPECT_EQ(launcher_installed_channel_row(&catalog, &installed), 0u);
}

TEST(LauncherPresentation, SchedulesOnlyPositiveDisplayIntervals)
{
	EXPECT_EQ(launcher_display_refresh_due(1234, 0), UINT64_MAX);
	EXPECT_EQ(launcher_display_refresh_due(1234, 5), 6234u);
	EXPECT_EQ(launcher_display_refresh_due(1234, UINT64_MAX), UINT64_MAX);
}

class LauncherRenderer : public testing::Test {
protected:
	void SetUp() override
	{
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
		ASSERT_TRUE(publisher_gui_renderer_open_named(&renderer,
			"Publisher Launcher", 720, 560, 480, 360))
			<< renderer.error;
	}

	void TearDown() override
	{
		SDL_DestroyTexture(icon);
		publisher_buffer_free(&bytes);
		publisher_gui_renderer_close(&renderer);
	}

	publisher_gui_renderer renderer = {};
	SDL_Texture *icon = nullptr;
	publisher_buffer *bytes = nullptr;
	launcher_controls controls{};
	launcher_command selected = LAUNCHER_NONE;
	bool about = false;

	void frame(int x, int y, bool down)
	{
		auto *ctx = &renderer.context;
		publisher_gui_renderer_begin(&renderer);
		nk_input_motion(ctx, x, y);
		nk_input_button(ctx, NK_BUTTON_LEFT, x, y, down);
		publisher_gui_renderer_end(&renderer);
		if (nk_begin(ctx, "Launcher", nk_rect(0, 0, 480, 360),
		    NK_WINDOW_NO_SCROLLBAR)) {
			auto action = launcher_menu(&renderer, 32, controls);
			if (action != LAUNCHER_NONE)
				selected = action;
			if (about)
				about = launcher_about(&renderer, false);
			else if (action == LAUNCHER_ABOUT)
				about = true;
		}
		nk_end(ctx);
		ASSERT_TRUE(publisher_gui_renderer_draw(&renderer))
			<< renderer.error;
	}

	launcher_command click(int x, int y)
	{
		selected = LAUNCHER_NONE;
		frame(x, y, true);
		frame(x, y, false);
		return selected;
	}
};

TEST_F(LauncherRenderer, MenusDispatchOnlyAvailableActions)
{
	controls.refresh = true;
	controls.preferences = true;
	frame(0, 0, false);
	click(25, 18);
	EXPECT_EQ(click(35, 54), LAUNCHER_REFRESH);
	click(150, 18);
	EXPECT_EQ(click(155, 54), LAUNCHER_PREFERENCES);
	click(86, 18);
	EXPECT_EQ(click(90, 126), LAUNCHER_NONE);
	controls.repair = true;
	EXPECT_EQ(click(90, 126), LAUNCHER_REPAIR);
	controls.migrate = true;
	click(86, 18);
	EXPECT_EQ(click(90, 162), LAUNCHER_MIGRATE);
	controls.discard = true;
	click(86, 18);
	EXPECT_EQ(click(90, 198), LAUNCHER_DISCARD);
}

TEST(LauncherPresentation, ViewLogRequiresARegularFile)
{
	publisher_test::TemporaryDirectory directory;
	auto open = [](const char *) {
		ADD_FAILURE() << "Unexpected file opening request";
		return true;
	};
	auto folder = directory.path.u8string();
	auto missing = (directory.path / "missing.log").u8string();
	EXPECT_FALSE(launcher_open_log(nullptr, open));
	EXPECT_FALSE(launcher_open_log(folder.c_str(), open));
	EXPECT_FALSE(launcher_open_log(missing.c_str(), open));
}

TEST_F(LauncherRenderer, HelpMenuDispatchesViewLog)
{
	frame(0, 0, false);
	click(230, 18);
	EXPECT_EQ(click(230, 162), LAUNCHER_VIEW_LOG);
}

TEST_F(LauncherRenderer, HelpMenuReopensAboutAfterDismissal)
{
	about = true;
	frame(0, 0, false);
	click(430, 334);
	EXPECT_FALSE(about);
	click(230, 18);
	EXPECT_FALSE(about);
	click(230, 270);
	EXPECT_TRUE(about);
	click(430, 334);
	EXPECT_FALSE(about);
}

TEST_F(LauncherRenderer, ProducesADrawablePngTexture)
{
	publisher_test::TemporaryDirectory directory;
	auto path = directory.path / "icon.png";
	SDL_Surface *surface = SDL_CreateSurface(8, 4, SDL_PIXELFORMAT_RGBA32);
	ASSERT_NE(surface, nullptr) << SDL_GetError();
	SDL_FillSurfaceRect(surface, nullptr, SDL_MapSurfaceRGBA(surface,
		100, 200, 170, 255));
	bool saved = SDL_SavePNG(surface, path.u8string().c_str());
	SDL_DestroySurface(surface);
	ASSERT_TRUE(saved) << SDL_GetError();
	std::string png = publisher_test::read(path);
	auto *data = (char *)malloc(png.size() + 1);
	ASSERT_NE(data, nullptr);
	memcpy(data, png.c_str(), png.size() + 1);
	publisher_error error = {};
	ASSERT_EQ(px_buffer_take(data, png.size(), &bytes, &error),
		PUBLISHER_OK) << error.message;
	icon = launcher_channel_texture(renderer.renderer, bytes);
	ASSERT_NE(icon, nullptr) << SDL_GetError();
	EXPECT_EQ(icon->w, 8);
	EXPECT_EQ(icon->h, 4);
	publisher_gui_renderer_begin(&renderer);
	publisher_gui_renderer_end(&renderer);
	struct nk_rect bounds = nk_rect(0, 0, 400, 200);
	if (nk_begin(&renderer.context, "Channel", bounds, 0)) {
		nk_layout_row_dynamic(&renderer.context, 32, 1);
		nk_image(&renderer.context, nk_image_ptr(icon));
	}
	nk_end(&renderer.context);
	EXPECT_TRUE(publisher_gui_renderer_draw(&renderer)) << renderer.error;
}

}
