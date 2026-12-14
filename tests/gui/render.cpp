#include "renderer.h"
#include "../support.hpp"

#include <gtest/gtest.h>
#include <string>

class GuiRenderer : public testing::Test {
protected:
	void SetUp() override
	{
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
		ASSERT_TRUE(publisher_gui_renderer_open(&renderer))
			<< renderer.error;
	}

	void TearDown() override
	{
		publisher_gui_renderer_close(&renderer);
	}

	publisher_gui_renderer renderer = {};
};

TEST_F(GuiRenderer, DisplayKeepsCoveredTextAndEscapesMissingGlyphs)
{
	const char *original = "caf\xc3\xa9/\xce\xa9/\xd0\x96/"
		"\xe4\xb8\xad/\\u{4E2D}";
	char *display = publisher_gui_display_text(&renderer, original);
	ASSERT_NE(display, nullptr);
	EXPECT_STREQ(display, "caf\xc3\xa9/\xce\xa9/\xd0\x96/"
		"\\u{4E2D}/\\\\u{4E2D}");
	EXPECT_STREQ(original, "caf\xc3\xa9/\xce\xa9/\xd0\x96/"
		"\xe4\xb8\xad/\\u{4E2D}");
	SDL_free(display);
}

TEST_F(GuiRenderer, FontDiscoveryPrefersCompletePairAndFallsBackToRegular)
{
	publisher_test::TemporaryDirectory temporary;
	auto first = temporary.path / "first";
	auto second = temporary.path / "second";
	std::string first_path = first.u8string();
	std::string second_path = second.u8string();
	const char *directories[] = {first_path.c_str(), second_path.c_str()};
	const gui_font_file_pair files[] = {{"regular.ttf", "bold.ttf"}};
	gui_fonts found = {};
	EXPECT_FALSE(publisher_gui_find_fonts(&found, directories, 2, files, 1));
	EXPECT_EQ(found.regular.bytes, nullptr);
	EXPECT_EQ(found.bold.bytes, nullptr);

	const std::string regular((const char *)renderer.fonts.regular.bytes,
		renderer.fonts.regular.size);
	publisher_test::write(first / "regular.ttf", regular);
	const char truncated_collection[] = "ttcf\0\1\0\0\0\0\0\1";
	publisher_test::write(first / "bold.ttf", std::string(
		truncated_collection, sizeof(truncated_collection) - 1));
	publisher_test::write(second / "regular.ttf", regular + "second");
	EXPECT_TRUE(publisher_gui_find_fonts(&found, directories, 2, files, 1));
	EXPECT_EQ(found.regular.size, regular.size());
	EXPECT_EQ(found.bold.bytes, nullptr);
	SDL_free(found.regular.bytes);
	SDL_free(found.bold.bytes);
	found = {};

	publisher_test::write(second / "bold.ttf", regular);
	EXPECT_TRUE(publisher_gui_find_fonts(&found, directories, 2, files, 1));
	EXPECT_EQ(found.regular.size, regular.size() + sizeof("second") - 1);
	EXPECT_EQ(found.bold.size, regular.size());
	SDL_free(found.regular.bytes);
	SDL_free(found.bold.bytes);
}

TEST_F(GuiRenderer, InstalledFacesRenderAndSurviveAtlasRebuild)
{
	ASSERT_NE(renderer.font, nullptr);
	bool has_bold = renderer.fonts.bold.bytes != nullptr;
	ASSERT_EQ(renderer.bold_font != nullptr, has_bold);
	if (has_bold) {
		EXPECT_NE(renderer.bold_font, renderer.font);
		EXPECT_EQ(renderer.bold_font->handle.height,
			renderer.font->handle.height);
	}
	publisher_gui_renderer_begin(&renderer);
	publisher_gui_renderer_end(&renderer);
	if (nk_begin(&renderer.context, "font", nk_rect(0, 0, 300, 200),
		NK_WINDOW_BORDER)) {
		if (has_bold)
			nk_style_push_font(&renderer.context,
				&renderer.bold_font->handle);
		char *display = publisher_gui_display_text(&renderer,
			"caf\xc3\xa9/\xe4\xb8\xad");
		ASSERT_NE(display, nullptr);
		EXPECT_STREQ(display, "caf\xc3\xa9/\\u{4E2D}");
		nk_layout_row_dynamic(&renderer.context, 30, 1);
		nk_label(&renderer.context, display, NK_TEXT_LEFT);
		SDL_free(display);
		if (has_bold)
			nk_style_pop_font(&renderer.context);
	}
	nk_end(&renderer.context);
	renderer.scale = 2.0f;
	ASSERT_TRUE(publisher_gui_renderer_draw(&renderer)) << renderer.error;
	ASSERT_NE(renderer.font, nullptr);
	ASSERT_EQ(renderer.bold_font != nullptr, has_bold);
	if (has_bold) {
		EXPECT_NE(renderer.bold_font, renderer.font);
		EXPECT_EQ(renderer.bold_font->handle.height,
			renderer.font->handle.height);
	}
}

TEST_F(GuiRenderer, TextEventsRetainEveryCodepointAcrossInputFrames)
{
	std::string input;
	for (int i = 0; i < NK_INPUT_MAX; ++i)
		input += "\xc3\xa9\xd0\x96";
	SDL_Event event = {};
	event.type = SDL_EVENT_TEXT_INPUT;
	event.text.text = input.c_str();
	publisher_gui_renderer_begin(&renderer);
	publisher_gui_renderer_event(&renderer, &event);
	publisher_gui_renderer_end(&renderer);
	std::string output(renderer.context.input.keyboard.text,
		(size_t)renderer.context.input.keyboard.text_len);
	for (int frame = 0; renderer.pending_size && frame < 100; ++frame) {
		publisher_gui_renderer_begin(&renderer);
		publisher_gui_renderer_end(&renderer);
		output.append(renderer.context.input.keyboard.text,
			(size_t)renderer.context.input.keyboard.text_len);
	}
	EXPECT_EQ(output, input);
	EXPECT_EQ(renderer.pending_size, 0u);
}

TEST_F(GuiRenderer, ClipboardPreservesUnicodeSelections)
{
	if (!SDL_SetClipboardText("\xd0\x96\xc3\xa9"))
		GTEST_SKIP() << "The dummy display has no clipboard";
	struct nk_text_edit edit = {};
	nk_textedit_init_default(&edit);
	edit.mode = NK_TEXT_EDIT_MODE_INSERT;
	nk_textedit_text(&edit, "a\xc3\xa9z", 4);
	edit.select_start = 1;
	edit.select_end = 2;
	edit.cursor = 2;
	renderer.context.clip.paste(renderer.context.clip.userdata, &edit);
	EXPECT_EQ(std::string(nk_str_get_const(&edit.string),
		(size_t)nk_str_len_char(&edit.string)), "a\xd0\x96\xc3\xa9z");
	renderer.context.clip.copy(renderer.context.clip.userdata,
		"\xd0\x96\xc3\xa9rest", 2);
	char *copied = SDL_GetClipboardText();
	ASSERT_NE(copied, nullptr);
	EXPECT_STREQ(copied, "\xd0\x96\xc3\xa9");
	SDL_free(copied);
	nk_textedit_free(&edit);
}

TEST_F(GuiRenderer, SoftwareRendererDrawsAWidgetFrame)
{
	publisher_gui_renderer_begin(&renderer);
	publisher_gui_renderer_end(&renderer);
	if (nk_begin(&renderer.context, "frame", nk_rect(0, 0, 300, 200),
		NK_WINDOW_BORDER)) {
		nk_layout_row_dynamic(&renderer.context, 30, 1);
		nk_label(&renderer.context, "Publisher", NK_TEXT_LEFT);
		nk_button_label(&renderer.context, "Create workspace");
	}
	nk_end(&renderer.context);
	EXPECT_TRUE(publisher_gui_renderer_draw(&renderer)) << renderer.error;
}
