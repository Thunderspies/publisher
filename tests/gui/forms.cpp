#include "../../gui/main.cpp"
#include "frame_support.hpp"
#include "../fingerprint_support.hpp"

#include <gtest/gtest.h>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sqlite3.h>
#include <string>
#include <vector>

class GuiArgumentsCodec : public testing::Test
{
protected:
	void TearDown() override
	{
		gui_arguments_free(&items, &count);
		free(formatted);
	}

	void parses(const char *text, const std::vector<std::string> &expected)
	{
		gui_arguments_free(&items, &count);
		offset = 99;
		ASSERT_EQ(gui_arguments_parse(text, &items, &count, &offset,
			&error), PUBLISHER_OK) << error.message;
		ASSERT_EQ(count, expected.size());
		EXPECT_EQ(offset, 0u);
		for (size_t i = 0; i < count; ++i)
			EXPECT_STREQ(items[i], expected[i].c_str()) << i;
	}

	void round_trip(const std::vector<std::string> &values)
	{
		std::vector<const char *> pointers;
		for (const auto &value : values)
			pointers.push_back(value.c_str());
		free(formatted);
		formatted = nullptr;
		ASSERT_EQ(gui_arguments_format(pointers.data(), pointers.size(),
			&formatted, &error), PUBLISHER_OK) << error.message;
		ASSERT_NE(formatted, nullptr);
		ASSERT_NO_FATAL_FAILURE(parses(formatted, values));
	}

	char **items = nullptr;
	size_t count = 0;
	size_t offset = 0;
	char *formatted = nullptr;
	publisher_error error = {};
};

TEST_F(GuiArgumentsCodec, EmptyTextAndExplicitEmptyArgumentsDiffer)
{
	ASSERT_NO_FATAL_FAILURE(parses("", {}));
	EXPECT_EQ(items, nullptr);
	ASSERT_NO_FATAL_FAILURE(parses(" \t ", {}));
	ASSERT_NO_FATAL_FAILURE(parses("\"\"", {""}));
	ASSERT_NO_FATAL_FAILURE(parses("\"\" \"\"", {"", ""}));
	ASSERT_NO_FATAL_FAILURE(round_trip({}));
	EXPECT_STREQ(formatted, "");
}

TEST_F(GuiArgumentsCodec, QuotedFragmentsDoNotExpandLiteralSyntax)
{
	ASSERT_NO_FATAL_FAILURE(parses(
		R"(--flag "two words" mid"dle part"tail C:\game\file)"
		R"( '%PATH%' $HOME ^caret)",
		{"--flag", "two words", "middle parttail", R"(C:\game\file)",
		 "'%PATH%'", "$HOME", "^caret"}));
	ASSERT_NO_FATAL_FAILURE(parses(R"("say ""hello""" d"e f"g)",
		{"say \"hello\"", "de fg"}));
}

TEST_F(GuiArgumentsCodec, BackslashParityMatchesNonExecutableMsvcRules)
{
	const char *quoted = R"("ab\"c" "\\" d)";
	ASSERT_NO_FATAL_FAILURE(parses(quoted, {"ab\"c", "\\", "d"}));
	ASSERT_NO_FATAL_FAILURE(parses(R"(a\\\b d"e f"g h)",
		{R"(a\\\b)", "de fg", "h"}));
	ASSERT_NO_FATAL_FAILURE(parses(R"(a\\\"b c d)",
		{R"(a\"b)", "c", "d"}));
	ASSERT_NO_FATAL_FAILURE(parses(R"(a\\\\"b c" d e)",
		{R"(a\\b c)", "d", "e"}));
}

TEST_F(GuiArgumentsCodec, FormattingIsCanonicalAndReversible)
{
	ASSERT_NO_FATAL_FAILURE(round_trip({"simple", "two words", "",
		R"(C:\space dir\)", R"(say "hello")"}));
	const char *expected =
		R"args(simple "two words" "" "C:\space dir\\" )args"
		R"args("say \"hello\"")args";
	EXPECT_STREQ(formatted, expected);
	char *again = nullptr;
	ASSERT_EQ(gui_arguments_format((const char *const *)items, count,
		&again, &error), PUBLISHER_OK) << error.message;
	ASSERT_NE(again, nullptr);
	EXPECT_STREQ(again, formatted);
	free(again);
}

TEST_F(GuiArgumentsCodec, UnicodeControlsAndLargeCombinedTextRoundTrip)
{
	ASSERT_NO_FATAL_FAILURE(round_trip({"", "a\tb", "line\nnext",
		"return\rnext", "\x01\x7f", u8"雪 😀", R"(C:\quotes\"tail\)",
		"\"", "\\", std::string(65535, 'x'),
		std::string(65535, 'y')}));
	EXPECT_GT(strlen(formatted), 65536u);
	EXPECT_TRUE(gui_arguments_exact((const char *const *)items, count));
}

TEST_F(GuiArgumentsCodec, EveryControlByteRequiresTheExactEditor)
{
	for (int byte = 1; byte <= 127; ++byte) {
		if (byte >= 32 && byte != 127)
			continue;
		SCOPED_TRACE(byte);
		char control[] = {(char)byte, 0};
		const char *values[] = {control};
		EXPECT_TRUE(gui_arguments_exact(values, 1));
	}
	const char *ordinary[] = {"", " ", "\"quote\"", R"(C:\temp)", u8"雪"};
	EXPECT_FALSE(gui_arguments_exact(ordinary, 5));
	EXPECT_FALSE(gui_arguments_exact(nullptr, 0));
}

TEST_F(GuiArgumentsCodec, MalformedInputClearsPartialOutputs)
{
	const char *invalid[] = {R"("unfinished)", R"(first prefix"unfinished)",
		R"(first "b\"c)", "good \xc0\x80", "\xed\xa0\x80",
		"\xf4\x90\x80\x80", "\xe2\x82"};
	for (const char *text : invalid) {
		SCOPED_TRACE(text);
		items = (char **)(uintptr_t)1;
		count = 7;
		offset = 99;
		EXPECT_EQ(gui_arguments_parse(text, &items, &count, &offset,
			&error), PUBLISHER_INVALID);
		EXPECT_EQ(items, nullptr);
		EXPECT_EQ(count, 0u);
		EXPECT_LE(offset, strlen(text));
		EXPECT_EQ(error.status, PUBLISHER_INVALID);
	}
	const char *unfinished = R"(first "unfinished)";
	EXPECT_EQ(gui_arguments_parse(unfinished, &items, &count, &offset,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(offset, strlen(unfinished));
}

TEST_F(GuiArgumentsCodec, NativeLimitsRejectWithoutTruncation)
{
	std::string many;
	for (size_t i = 0; i < 4096; ++i)
		many += "x ";
	ASSERT_NO_FATAL_FAILURE(parses(many.c_str(),
		std::vector<std::string>(4096, "x")));
	gui_arguments_free(&items, &count);
	many += "extra";
	EXPECT_EQ(gui_arguments_parse(many.c_str(), &items, &count, &offset,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(items, nullptr);
	EXPECT_EQ(count, 0u);
	std::string too_long(65536, 'x');
	EXPECT_EQ(gui_arguments_parse(too_long.c_str(), &items, &count,
		&offset, &error), PUBLISHER_INVALID);
	EXPECT_EQ(items, nullptr);
	EXPECT_EQ(count, 0u);
	const char *oversized[] = {too_long.c_str()};
	EXPECT_EQ(gui_arguments_format(oversized, 1, &formatted, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(formatted, nullptr);
	std::vector<const char *> too_many(4097, "");
	EXPECT_EQ(gui_arguments_format(too_many.data(), too_many.size(),
		&formatted, &error), PUBLISHER_INVALID);
	EXPECT_EQ(formatted, nullptr);
}

TEST_F(GuiArgumentsCodec, InvalidApiInputsAndCleanupHaveDefinedOutputs)
{
	EXPECT_EQ(gui_arguments_parse(nullptr, &items, &count, &offset,
		&error), PUBLISHER_INVALID);
	EXPECT_EQ(items, nullptr);
	EXPECT_EQ(count, 0u);
	EXPECT_EQ(offset, 0u);
	EXPECT_EQ(gui_arguments_parse("x", nullptr, &count, &offset, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(gui_arguments_parse("x", &items, nullptr, &offset, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(gui_arguments_parse("x", &items, &count, nullptr, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(gui_arguments_format(nullptr, 1, &formatted, &error),
		PUBLISHER_INVALID);
	const char *bad[] = {nullptr};
	EXPECT_EQ(gui_arguments_format(bad, 1, &formatted, &error),
		PUBLISHER_INVALID);
	bad[0] = "\xc0\x80";
	EXPECT_EQ(gui_arguments_format(bad, 1, &formatted, &error),
		PUBLISHER_INVALID);
	EXPECT_EQ(formatted, nullptr);
	EXPECT_EQ(gui_arguments_format(nullptr, 0, nullptr, &error),
		PUBLISHER_INVALID);
	ASSERT_NO_FATAL_FAILURE(parses("one two", {"one", "two"}));
	gui_arguments_free(&items, &count);
	EXPECT_EQ(items, nullptr);
	EXPECT_EQ(count, 0u);
	gui_arguments_free(&items, &count);
	EXPECT_EQ(items, nullptr);
}

class GuiLaunchForm : public testing::Test
{
protected:
	void SetUp() override
	{
		auto stamp = std::chrono::steady_clock::now()
				     .time_since_epoch()
				     .count();
		auto temp = std::filesystem::temp_directory_path();
		root = std::filesystem::canonical(temp) /
			("publisher-gui-forms-" + std::to_string(stamp));
		std::filesystem::create_directories(root);
		workspace_path = (root / "workspace").generic_u8string();
		auto source = (root / "game.exe").u8string();
		std::ofstream(source, std::ios::binary) << "game";
		publisher_error error = {};
		ASSERT_EQ(publisher_workspace_init(workspace_path.c_str(), NULL,
				  NULL, NULL, &workspace, &error),
			PUBLISHER_OK)
			<< error.message;
		auto files = (root / "workspace" / "files").u8string();
		ASSERT_EQ(publisher_capture_version(files.c_str(),
				  source.c_str(), "game.exe",
				  NULL, PUBLISHER_COMPRESSION_NEVER, NULL, NULL,
				  &version, &error),
			PUBLISHER_OK)
			<< error.message;
		ASSERT_EQ(publisher_list_versions(files.c_str(),
			&snapshot.inventory, &error), PUBLISHER_OK)
			<< error.message;
		const publisher_file_info *info =
			publisher_version_info(version);
		publisher_select_options options = {PUBLISHER_LOOSE, NULL};
		ASSERT_EQ(publisher_workspace_select(workspace, "game.exe",
				  info->version, &options, NULL, NULL, &error),
			PUBLISHER_OK)
			<< error.message;
		app = (struct gui_app *)calloc(1, sizeof(*app));
		ASSERT_NE(app, nullptr);
		app->editor_target = -1;
		app->editor_cursor = -1;
		snapshot.workspace = workspace_path.data();
		snapshot.has_draft = 1;
		app->snapshot = &snapshot;
	}

	void TearDown() override
	{
		if (app) {
			gui_controller_free(&app->controller);
			gui_session_clear(&app->startup_session);
			if (app->snapshot != &snapshot)
				gui_snapshot_free(&app->snapshot);
			if (rendering)
				publisher_gui_renderer_close(&app->render);
			gui_release_inspector_clear(&app->release_inspector);
			arguments_clear(app);
			gui_additions_clear(&app->pending_files);
			picker_clear(app);
			gui_keys_clear(&app->repository_expanded);
			table_clear(&app->added_table);
			table_clear(&app->draft_table);
			table_clear(&app->releases_table);
			table_clear(&app->channels_table);
			gui_review_clear(&app->review);
			gui_publish_review_clear(app);
			gui_draft_ui_clear(app);
			gui_activity_clear(&app->activity);
			free(app->inspector_key);
			free(app);
		}
		publisher_launch_settings_free(&snapshot.launch);
		publisher_repository_versions_free(&snapshot.inventory);
		publisher_version_free(&version);
		publisher_workspace_close(&workspace);
		std::error_code ignored;
		std::filesystem::remove_all(root, ignored);
	}

	void open_renderer()
	{
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
		rendering = true;
		ASSERT_TRUE(publisher_gui_renderer_open(&app->render))
			<< app->render.error;
	}

	bool find_text(const char *value, struct nk_rect *bounds = nullptr,
		bool last = false)
	{
		bool found = false;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context)
		{
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			std::string drawn(text->string, (size_t)text->length);
			if (drawn != value)
				continue;
			if (bounds)
				*bounds = nk_rect(
					text->x, text->y, text->w, text->h);
			if (!last)
				return true;
			found = true;
		}
		return found;
	}

	void draw_field(const char *placeholder, const char *help,
		const struct nk_rect *area = nullptr)
	{
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		struct nk_rect bounds = area ? *area : nk_rect(0, 0, 600, 300);
		if (nk_begin(ctx, "Field regression", bounds, NK_WINDOW_BORDER))
			field(app, placeholder, help, app->source,
				sizeof(app->source));
		nk_end(ctx);
	}

	void render_frame()
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render))
			<< app->render.error;
	}

	int draw_icon(gui_icon icon, const char *tooltip, int enabled,
		struct nk_rect *button = nullptr,
		const struct nk_rect *area = nullptr,
		const char *disabled_reason = nullptr)
	{
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		struct nk_rect bounds = area ? *area : nk_rect(0, 0, 600, 300);
		int activated = 0;
		if (nk_begin(ctx, "Icon regression", bounds,
			NK_WINDOW_BORDER)) {
			int background = app->modal != MODAL_NONE &&
				!app->in_dialog;
			if (background)
				nk_widget_disable_begin(ctx);
			gui_icon_row(app, 1);
			if (button)
				*button = nk_widget_bounds(ctx);
			activated = gui_icon_button(app, icon, tooltip,
				enabled, disabled_reason);
			if (background)
				nk_widget_disable_end(ctx);
		}
		nk_end(ctx);
		return activated;
	}

	int draw_toolbar(int enabled, const char *reason,
		struct nk_rect *button = nullptr)
	{
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		int activated = 0;
		if (nk_begin(ctx, "Toolbar regression", nk_rect(0, 0, 600, 300),
			NK_WINDOW_BORDER)) {
			const char *labels[] = {"Add files..."};
			gui_toolbar_row(app, labels, 1);
			if (button)
				*button = nk_widget_bounds(ctx);
			struct nk_style_button saved = ctx->style.button;
			activated = gui_toolbar_button(app, GUI_ICON_PLUS,
				labels[0], GUI_ACTION_NORMAL, enabled, reason);
			EXPECT_EQ(memcmp(&saved, &ctx->style.button,
				sizeof(saved)), 0);
			nk_spacing(ctx, 1);
		}
		nk_end(ctx);
		return activated;
	}

	int draw_button(int variant, int enabled, const char *reason,
		struct nk_rect *button = nullptr, int scope = 0,
		bool clipped = false)
	{
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		int activated = 0;
		if (nk_begin(ctx, "Button regression", nk_rect(0, 0, 600, 300),
			NK_WINDOW_BORDER)) {
			rows(app, 1);
			if (button)
				*button = nk_widget_bounds(ctx);
			struct nk_window *window = ctx->current;
			nk_flags flags = window->layout->flags;
			if (scope == 1)
				nk_widget_disable_begin(ctx);
			if (scope == 2)
				window->layout->flags |= NK_WINDOW_ROM;
			int disabled = window->widgets_disabled;
			struct nk_style_button saved = ctx->style.button;
			struct nk_command_buffer *canvas =
				nk_window_get_canvas(ctx);
			struct nk_rect previous_clip = canvas->clip;
			struct nk_rect hidden = nk_rect(100, 100, 100, 100);
			if (clipped)
				nk_push_scissor(canvas, hidden);
			const char *title = "Publish selected files";
			if (variant == 1)
				activated = gui_primary_button(app, title,
					enabled, reason);
			else if (variant == 2) {
				struct nk_style_button style = saved;
				struct nk_color color = nk_rgb(40, 80, 120);
				style.normal = nk_style_item_color(color);
				activated = gui_button_styled(app, &style,
					title, enabled, reason);
			} else
				activated =
					gui_button(app, title, enabled, reason);
			EXPECT_EQ(ctx->current, window);
			EXPECT_EQ(window->widgets_disabled, disabled);
			EXPECT_EQ((window->layout->flags & NK_WINDOW_ROM) != 0,
				scope == 2 || (flags & NK_WINDOW_ROM) != 0);
			EXPECT_EQ(memcmp(&saved, &ctx->style.button,
				sizeof(saved)), 0);
			if (clipped)
				nk_push_scissor(canvas, previous_clip);
			if (scope == 1)
				nk_widget_disable_end(ctx);
			window->layout->flags = flags;
		}
		nk_end(ctx);
		return activated;
	}

	int draw_modal_background(const struct nk_rect &target)
	{
		publisher_gui_renderer_end(&app->render);
		int width = 0;
		int height = 0;
		SDL_GetRenderOutputSize(app->render.renderer, &width, &height);
		struct nk_context *ctx = &app->render.context;
		int activated = 0;
		if (nk_begin(ctx, "Modal background", nk_rect(0, 0,
			(float)width, (float)height), NK_WINDOW_NO_SCROLLBAR)) {
			nk_widget_disable_begin(ctx);
			nk_layout_space_begin(ctx, NK_STATIC, (float)height, 1);
			struct nk_vec2 position = nk_layout_space_to_local(ctx,
				nk_vec2(target.x, target.y));
			struct nk_rect local = nk_rect(position.x, position.y,
				target.w, target.h);
			nk_layout_space_push(ctx, local);
			activated = gui_button(app, "Background action", 1,
				"Select a file before publishing.");
			nk_layout_space_end(ctx);
			nk_widget_disable_end(ctx);
		}
		nk_end(ctx);
		draw_dialog(app);
		return activated;
	}

	int draw_trigger(int variant, int scope,
		struct nk_rect *button = nullptr)
	{
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		int activated = 0;
		if (nk_begin(ctx, "Trigger regression", nk_rect(0, 0, 600, 300),
			NK_WINDOW_BORDER)) {
			rows(app, 1);
			if (button)
				*button = nk_widget_bounds(ctx);
			struct nk_window *window = ctx->current;
			nk_flags flags = window->layout->flags;
			if (scope == 1)
				nk_widget_disable_begin(ctx);
			if (scope == 2)
				window->layout->flags |= NK_WINDOW_ROM;
			int disabled = window->widgets_disabled;
			struct nk_style_button saved = ctx->style.menu_button;
			struct nk_style_combo combo = ctx->style.combo;
			struct nk_vec2 popup = nk_vec2(240, 160);
			if (variant == 0) {
				activated = gui_menu_begin_label(app,
					"Choose action", NK_TEXT_LEFT, popup);
				if (activated)
					nk_menu_end(ctx);
			} else if (variant == 1) {
				activated = gui_combo_begin_label(app,
					"Choose version", popup);
				if (activated)
					nk_combo_end(ctx);
			} else {
				const char *items[] = {"Version one",
					"Version two"};
				int selected = gui_combo(app, items, 2, 1,
					(int)row_height(app), popup);
				activated = selected != 1;
			}
			EXPECT_EQ(ctx->current, window);
			EXPECT_EQ(window->widgets_disabled, disabled);
			EXPECT_EQ((window->layout->flags & NK_WINDOW_ROM) != 0,
				scope == 2 || (flags & NK_WINDOW_ROM) != 0);
			EXPECT_EQ(memcmp(&saved, &ctx->style.menu_button,
				sizeof(saved)), 0);
			EXPECT_EQ(memcmp(&combo, &ctx->style.combo,
				sizeof(combo)), 0);
			if (scope == 1)
				nk_widget_disable_end(ctx);
			window->layout->flags = flags;
		}
		nk_end(ctx);
		return activated;
	}

	int draw_checkbox(int *value, int enabled = 1,
		struct nk_rect *bounds = nullptr, int clipped = 0)
	{
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		int changed = 0;
		if (nk_begin(ctx, "Checkbox regression",
			nk_rect(0, 0, 600, 300), NK_WINDOW_BORDER)) {
			rows(app, 1);
			if (clipped)
				for (int i = 0; i < 20; ++i)
					nk_spacing(ctx, 1);
			if (bounds)
				*bounds = nk_widget_bounds(ctx);
			nk_flags flags = ctx->current->layout->flags;
			if (enabled < 0)
				ctx->current->layout->flags |= NK_WINDOW_ROM;
			if (!enabled)
				nk_widget_disable_begin(ctx);
			changed = gui_checkbox(app, "Include selected files",
				value);
			if (!enabled)
				nk_widget_disable_end(ctx);
			ctx->current->layout->flags = flags;
		}
		nk_end(ctx);
		return changed;
	}

	bool checkbox_outline(const struct nk_rect &area,
		struct nk_rect *bounds)
	{
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_RECT)
				continue;
			const auto *rect =
				(const struct nk_command_rect *)command;
			if (rect->x < area.x || rect->y < area.y ||
				rect->x + rect->w > area.x + area.w ||
				rect->y + rect->h > area.y + area.h)
				continue;
			*bounds = nk_rect(rect->x, rect->y, rect->w, rect->h);
			return true;
		}
		return false;
	}

	size_t text_commands()
	{
		size_t count = 0;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context)
			if (command->type == NK_COMMAND_TEXT)
				++count;
		return count;
	}

	std::vector<struct nk_rect> square_buttons()
	{
		std::vector<struct nk_rect> result;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_RECT_FILLED)
				continue;
			const auto *rect =
				(const struct nk_command_rect_filled *)command;
			if (rect->w == (unsigned short)row_height(app) &&
				rect->h == (unsigned short)row_height(app))
				result.push_back(nk_rect(rect->x, rect->y,
					rect->w, rect->h));
		}
		return result;
	}

	void pointer_event(Uint32 type, const struct nk_rect &bounds)
	{
		float x = bounds.x + bounds.w / 2;
		float y = bounds.y + bounds.h / 2;
		ASSERT_TRUE(SDL_RenderCoordinatesToWindow(
			app->render.renderer, x, y, &x, &y))
			<< SDL_GetError();
		SDL_Event event = {};
		event.type = type;
		if (type == SDL_EVENT_MOUSE_MOTION) {
			event.motion.x = x;
			event.motion.y = y;
		} else {
			event.button.button = SDL_BUTTON_LEFT;
			event.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
			event.button.x = x;
			event.button.y = y;
		}
		publisher_gui_renderer_event(&app->render, &event);
	}

	void click_text(const char *value, bool last = false)
	{
		struct nk_rect bounds = {};
		ASSERT_TRUE(find_text(value, &bounds, last)) << value;
		ASSERT_NO_FATAL_FAILURE(render_frame());
		for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
			SDL_EVENT_MOUSE_BUTTON_UP}) {
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer_event(
				SDL_EVENT_MOUSE_MOTION, bounds));
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, bounds));
			publisher_gui_renderer_end(&app->render);
			draw_test_frame(app);
			if (type == SDL_EVENT_MOUSE_BUTTON_DOWN)
				ASSERT_NO_FATAL_FAILURE(render_frame());
		}
	}

	void saved_session(const std::string &path, const std::string &source,
		const std::string &saved_workspace, unsigned schema = 1)
	{
		std::ofstream file(std::filesystem::u8path(path),
			std::ios::binary);
		file << "{\"schema\":" << schema << ",\"workspace\":"
			<< std::quoted(saved_workspace) << ",\"source\":"
			<< std::quoted(source) << "}\n";
		ASSERT_TRUE(file.good());
	}

	void startup_controller(const std::string &preferences)
	{
		app->snapshot = nullptr;
		publisher_error error = {};
		ASSERT_EQ(gui_controller_create(&app->controller, &error,
			preferences.c_str()), PUBLISHER_OK) << error.message;
	}

	void finish_operation()
	{
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(5);
		while (app->busy &&
			std::chrono::steady_clock::now() < deadline) {
			poll_controller(app);
			SDL_Delay(1);
		}
		ASSERT_FALSE(app->busy);
	}

	std::string read_bytes(const std::string &path)
	{
		std::ifstream file(std::filesystem::u8path(path),
			std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(file), {});
	}

	void failed_saved_session(const std::string &source,
		const std::string &saved_workspace)
	{
		std::string preferences =
			(root / "preferences.json").u8string();
		ASSERT_NO_FATAL_FAILURE(saved_session(preferences, source,
			saved_workspace));
		std::string previous = read_bytes(preferences);
		ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
		restore_workspace(app, preferences.c_str());
		ASSERT_TRUE(app->busy);
		EXPECT_EQ(app->modal, MODAL_NONE);
		ASSERT_NO_FATAL_FAILURE(finish_operation());
		ASSERT_NE(app->snapshot, nullptr);
		EXPECT_EQ(app->snapshot->command, GUI_OPEN);
		EXPECT_NE(app->snapshot->status, PUBLISHER_OK);
		EXPECT_EQ(app->modal, MODAL_WORKSPACE);
		EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
		EXPECT_STREQ(app->source, source.c_str());
		EXPECT_STREQ(app->workspace, saved_workspace.c_str());
		EXPECT_EQ(app->restoring_workspace, 0);
		EXPECT_EQ(app->startup_session.workspace, nullptr);
		EXPECT_EQ(app->startup_session.source, nullptr);
		EXPECT_TRUE(app->error);
		EXPECT_EQ(read_bytes(preferences), previous);
	}

	std::filesystem::path root;
	std::string workspace_path;
	publisher_workspace *workspace = nullptr;
	publisher_version *version = nullptr;
	gui_snapshot snapshot = {};
	gui_app *app = nullptr;
	bool rendering = false;
};

TEST_F(GuiLaunchForm, SavedSessionRestoresAsynchronouslyIntoFileRepository)
{
	std::filesystem::create_directories(root / "source");
	std::string source = (root / "source").generic_u8string();
	std::string preferences = (root / "preferences.json").u8string();
	ASSERT_NO_FATAL_FAILURE(saved_session(preferences, source,
		workspace_path));
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	app->tab = GUI_TAB_PUBLISHED;
	restore_workspace(app, preferences.c_str());
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_OPEN);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->restoring_workspace, 1);
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_NE(app->snapshot, nullptr);
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_STREQ(app->snapshot->workspace, workspace_path.c_str());
	EXPECT_STREQ(app->snapshot->source, source.c_str());
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->tab, GUI_TAB_FILES);
	EXPECT_EQ(app->restoring_workspace, 0);
	EXPECT_EQ(app->startup_session.workspace, nullptr);
	EXPECT_EQ(app->startup_session.source, nullptr);
}

TEST_F(GuiLaunchForm, MissingPreferencesKeepTheInitialWorkspaceDialog)
{
	std::string preferences = (root / "absent.json").u8string();
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	restore_workspace(app, preferences.c_str());
	EXPECT_FALSE(app->busy);
	EXPECT_FALSE(app->error);
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_EQ(app->snapshot, nullptr);
	EXPECT_FALSE(std::filesystem::exists(preferences));
	EXPECT_EQ(app->restoring_workspace, 0);
}

TEST_F(GuiLaunchForm, InvalidPreferencesOpenBlankRecoveryWithoutRewriting)
{
	std::string preferences = (root / "invalid.json").u8string();
	std::ofstream(std::filesystem::u8path(preferences), std::ios::binary)
		<< "invalid preferences";
	std::string previous = read_bytes(preferences);
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	SDL_strlcpy(app->source, "stale source", sizeof(app->source));
	SDL_strlcpy(app->workspace, "stale workspace", sizeof(app->workspace));
	restore_workspace(app, preferences.c_str());
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(app->error);
	EXPECT_NE(app->message[0], 0);
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_STREQ(app->source, "");
	EXPECT_STREQ(app->workspace, "");
	EXPECT_EQ(app->snapshot, nullptr);
	EXPECT_NE(app->submitted.command, GUI_CREATE);
	EXPECT_EQ(read_bytes(preferences), previous);
}

TEST_F(GuiLaunchForm, UnsupportedPreferencesOpenRecoverableOpenMode)
{
	std::string preferences = (root / "future.json").u8string();
	std::string source = (root / "source").u8string();
	ASSERT_NO_FATAL_FAILURE(saved_session(preferences, source,
		workspace_path, 2));
	std::string previous = read_bytes(preferences);
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	restore_workspace(app, preferences.c_str());
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(app->error);
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_STREQ(app->source, "");
	EXPECT_STREQ(app->workspace, "");
	EXPECT_EQ(app->snapshot, nullptr);
	EXPECT_EQ(read_bytes(preferences), previous);
}

TEST_F(GuiLaunchForm, UnreadablePreferencesAreRecoverableWithoutCreatingWork)
{
	std::string preferences = (root / "preferences-directory").u8string();
	std::filesystem::create_directories(preferences);
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	restore_workspace(app, preferences.c_str());
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(app->error);
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_STREQ(app->source, "");
	EXPECT_STREQ(app->workspace, "");
	EXPECT_EQ(app->snapshot, nullptr);
	EXPECT_TRUE(std::filesystem::is_empty(preferences));
}

TEST_F(GuiLaunchForm, MissingSavedWorkspaceKeepsItsPathsForCorrection)
{
	std::filesystem::create_directories(root / "source");
	std::string source = (root / "source").u8string();
	std::string missing = (root / "missing-workspace").u8string();
	ASSERT_NO_FATAL_FAILURE(failed_saved_session(source, missing));
	EXPECT_FALSE(std::filesystem::exists(missing));
	EXPECT_TRUE(std::filesystem::is_empty(source));
}

TEST_F(GuiLaunchForm, MissingSavedSourceKeepsItsPathsForCorrection)
{
	std::string missing = (root / "missing-source").u8string();
	ASSERT_NO_FATAL_FAILURE(failed_saved_session(missing, workspace_path));
	EXPECT_FALSE(std::filesystem::exists(missing));
}

TEST_F(GuiLaunchForm, FailedRestoreSubmissionRetainsSavedPathsAndRecord)
{
	std::filesystem::create_directories(root / "source");
	std::string source = (root / "source").u8string();
	std::string preferences = (root / "preferences.json").u8string();
	ASSERT_NO_FATAL_FAILURE(saved_session(preferences, source,
		workspace_path));
	std::string previous = read_bytes(preferences);
	app->snapshot = nullptr;
	restore_workspace(app, preferences.c_str());
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(app->error);
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_STREQ(app->source, source.c_str());
	EXPECT_STREQ(app->workspace, workspace_path.c_str());
	EXPECT_EQ(app->restoring_workspace, 0);
	EXPECT_EQ(app->startup_session.workspace, nullptr);
	EXPECT_EQ(app->startup_session.source, nullptr);
	EXPECT_EQ(read_bytes(preferences), previous);
}

TEST_F(GuiLaunchForm, OpenedWorkspaceRestoresAfterControllerRestart)
{
	std::filesystem::create_directories(root / "source");
	std::string source = (root / "source").generic_u8string();
	std::string preferences = (root / "preferences.json").u8string();
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	gui_request request = {};
	request.command = GUI_OPEN;
	request.path = workspace_path.c_str();
	request.source = source.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	ASSERT_TRUE(std::filesystem::is_regular_file(preferences));
	gui_controller_free(&app->controller);
	gui_snapshot_free(&app->snapshot);
	arguments_clear(app);
	reset_context(app);
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	restore_workspace(app, preferences.c_str());
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_STREQ(app->snapshot->workspace, workspace_path.c_str());
	EXPECT_STREQ(app->snapshot->source, source.c_str());
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->tab, GUI_TAB_FILES);
}

TEST_F(GuiLaunchForm, PreferenceSaveWarningKeepsSuccessfulWorkspaceActive)
{
	std::filesystem::create_directories(root / "source");
	std::string source = (root / "source").u8string();
	std::string preferences = (root / "preferences-directory").u8string();
	std::filesystem::create_directories(preferences);
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	app->modal = MODAL_WORKSPACE;
	gui_request request = {};
	request.command = GUI_OPEN;
	request.path = workspace_path.c_str();
	request.source = source.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_NE(app->snapshot->preference_error.status, PUBLISHER_OK);
	EXPECT_STREQ(app->snapshot->workspace, workspace_path.c_str());
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_NE(strstr(app->message, "could not remember"), nullptr);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
}

TEST_F(GuiLaunchForm, PreferenceWarningDoesNotMaskInventoryFailure)
{
	std::filesystem::create_directories(root / "source");
	std::string source = (root / "source").u8string();
	std::string preferences = (root / "preferences-directory").u8string();
	std::filesystem::create_directories(preferences);
	std::ofstream(root / "workspace/files/.publisher/repository.sqlite3",
		std::ios::binary) << "corrupt inventory";
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	gui_request request = {};
	request.command = GUI_OPEN;
	request.path = workspace_path.c_str();
	request.source = source.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_NE(app->snapshot->preference_error.status, PUBLISHER_OK);
	EXPECT_NE(app->snapshot->inventory_error.status, PUBLISHER_OK);
	EXPECT_NE(strstr(app->message, "Repository inventory unavailable"),
		nullptr);
	EXPECT_EQ(strstr(app->message, "could not remember"), nullptr);
}

TEST_F(GuiLaunchForm, PreferenceWarningDoesNotMaskViewRefreshFailure)
{
	std::filesystem::create_directories(root / "source");
	std::string source = (root / "source").u8string();
	std::string preferences = (root / "preferences-directory").u8string();
	std::filesystem::create_directories(preferences);
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	gui_request request = {};
	request.command = GUI_OPEN;
	request.path = workspace_path.c_str();
	request.source = source.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	std::filesystem::create_directories(
		root / "workspace/releases/channels");
	std::ofstream(root / "workspace/releases/channels/broken.json",
		std::ios::binary) << "invalid channel";
	app->launch_dirty = 1;
	request = {};
	request.command = GUI_SOURCE;
	request.path = source.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_NE(app->snapshot->preference_error.status, PUBLISHER_OK);
	EXPECT_NE(app->snapshot->refresh_error.status, PUBLISHER_OK);
	EXPECT_NE(strstr(app->message, "view refresh failed"), nullptr);
	EXPECT_EQ(strstr(app->message, "could not remember"), nullptr);
}

TEST_F(GuiLaunchForm, PreferenceWarningDoesNotMaskLaunchSettingsFailure)
{
	sqlite3 *db = nullptr;
	auto state = root / "workspace/.publisher/state.sqlite3";
	ASSERT_EQ(sqlite3_open(state.u8string().c_str(), &db), SQLITE_OK);
	int result = sqlite3_exec(db,
		"UPDATE settings SET value='missing.exe' "
		"WHERE key='entrypoint'", nullptr, nullptr, nullptr);
	sqlite3_close(db);
	ASSERT_EQ(result, SQLITE_OK);
	std::filesystem::create_directories(root / "source");
	std::string source = (root / "source").u8string();
	std::string preferences = (root / "preferences-directory").u8string();
	std::filesystem::create_directories(preferences);
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	gui_request request = {};
	request.command = GUI_OPEN;
	request.path = workspace_path.c_str();
	request.source = source.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_NE(app->snapshot->preference_error.status, PUBLISHER_OK);
	EXPECT_EQ(app->snapshot->launch, nullptr);
	EXPECT_NE(strstr(app->message, "Launch settings could not load"),
		nullptr);
	EXPECT_EQ(strstr(app->message, "could not remember"), nullptr);
}

TEST_F(GuiLaunchForm, LoadsEveryArgumentIncludingEmptyAndMaximumLength)
{
	std::vector<std::string> values(1025, "literal argument");
	values.emplace_back("");
	values.emplace_back(65535, 'x');
	std::vector<const char *> arguments;
	for (const auto &value : values)
		arguments.push_back(value.c_str());
	publisher_error error = {};
	ASSERT_EQ(publisher_workspace_entrypoint(workspace, "game.exe",
			  arguments.data(), arguments.size(), &error),
		PUBLISHER_OK)
		<< error.message;
	ASSERT_EQ(publisher_workspace_launch_settings(
			  workspace, &snapshot.launch, &error),
		PUBLISHER_OK)
		<< error.message;
	ASSERT_TRUE(launch_load(app));
	ASSERT_EQ(app->argument_count, values.size());
	for (size_t i = 0; i < values.size(); ++i)
		EXPECT_STREQ(app->arguments[i], values[i].c_str()) << i;
	EXPECT_TRUE(app->launch_complete);
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_STREQ(app->launch_name, "game.exe");
}

TEST_F(GuiLaunchForm, IncompleteRefreshRetainsEditsAndDisablesSaving)
{
	ASSERT_TRUE(argument_add(app, "unsaved literal"));
	app->launch_dirty = 1;
	app->launch_complete = 1;
	ASSERT_FALSE(launch_load(app));
	ASSERT_EQ(app->argument_count, 1u);
	EXPECT_STREQ(app->arguments[0], "unsaved literal");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_FALSE(app->launch_complete);
}

TEST_F(GuiLaunchForm, SourceFieldAcceptsMouseFocusAndTextInput)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->snapshot = nullptr;
	open_modal(app, MODAL_WORKSPACE);
	auto draw_frame = [&]() {
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	};
	publisher_gui_renderer_begin(&app->render);
	draw_frame();
	struct nk_rect source_bounds = {};
	ASSERT_TRUE(find_text("Source directory", &source_bounds));
	source_bounds.x += source_bounds.w + 12 * app->render.scale;
	source_bounds.w = 60 * app->render.scale;
	EXPECT_STREQ(app->source, "");
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(
		pointer_event(SDL_EVENT_MOUSE_MOTION, source_bounds));
	ASSERT_NO_FATAL_FAILURE(
		pointer_event(SDL_EVENT_MOUSE_BUTTON_DOWN, source_bounds));
	draw_frame();
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(
		pointer_event(SDL_EVENT_MOUSE_BUTTON_UP, source_bounds));
	draw_frame();
	EXPECT_TRUE(find_text("Source directory"));
	EXPECT_STREQ(app->source, "");
	ASSERT_NO_FATAL_FAILURE(render_frame());
	EXPECT_TRUE(app->render.text_active);
	SDL_Event event = {};
	event.type = SDL_EVENT_TEXT_INPUT;
	event.text.text = "/tmp/game";
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_event(&app->render, &event);
	draw_frame();
	EXPECT_STREQ(app->source, "/tmp/game");
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, FieldLabelsPreserveEmptyAndExistingValues)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	publisher_gui_renderer_begin(&app->render);
	draw_field("Optional source folder", "Choose a folder to browse.");
	EXPECT_TRUE(find_text("Optional source folder"));
	EXPECT_STREQ(app->source, "");
	ASSERT_NO_FATAL_FAILURE(render_frame());
	const char *value = "/tmp/caf\xc3\xa9/\xe4\xb8\xad";
	SDL_strlcpy(app->source, value, sizeof(app->source));
	publisher_gui_renderer_begin(&app->render);
	draw_field("Optional source folder", "Choose a folder to browse.");
	EXPECT_TRUE(find_text("Optional source folder"));
	EXPECT_STREQ(app->source, value);
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, HoverHelpLeavesTheInputValueUntouched)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *help = "Choose a folder to browse.";
	publisher_gui_renderer_begin(&app->render);
	draw_field("Optional source folder", help);
	struct nk_rect help_bounds = {};
	ASSERT_TRUE(find_text("?", &help_bounds));
	EXPECT_FALSE(find_text(help));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(
		pointer_event(SDL_EVENT_MOUSE_MOTION, help_bounds));
	draw_field("Optional source folder", help);
	EXPECT_TRUE(find_text(help));
	EXPECT_STREQ(app->source, "");
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, HelpAtViewportCornerStaysFullyVisible)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	int width = 0;
	int height = 0;
	ASSERT_TRUE(
		SDL_GetRenderOutputSize(app->render.renderer, &width, &height))
		<< SDL_GetError();
	float form_height = row_height(app) * 2;
	struct nk_rect area =
		nk_rect(0, height - form_height, (float)width, form_height);
	const char *help = "Choose a folder to browse.";
	publisher_gui_renderer_begin(&app->render);
	draw_field("Optional source folder", help, &area);
	struct nk_rect help_bounds = {};
	ASSERT_TRUE(find_text("?", &help_bounds));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(
		pointer_event(SDL_EVENT_MOUSE_MOTION, help_bounds));
	draw_field("Optional source folder", help, &area);
	struct nk_rect text_bounds = {};
	ASSERT_TRUE(find_text(help, &text_bounds));
	EXPECT_GE(text_bounds.x, 0);
	EXPECT_GE(text_bounds.y, 0);
	EXPECT_LE(text_bounds.x + text_bounds.w, width);
	EXPECT_LE(text_bounds.y + text_bounds.h, height);
	const struct nk_window *window =
		nk_window_find(&app->render.context, "Field regression");
	ASSERT_NE(window, nullptr);
	ASSERT_NE(window->popup.win, nullptr);
	const struct nk_rect &popup = window->popup.win->bounds;
	struct nk_rect panel = {};
	bool found_border = false;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &app->render.context)
	{
		if (command->type != NK_COMMAND_RECT)
			continue;
		const auto *border = (const struct nk_command_rect *)command;
		if (border->x != (short)popup.x ||
			border->y != (short)popup.y ||
			border->w != (unsigned short)popup.w)
			continue;
		panel = nk_rect(border->x, border->y, border->w, border->h);
		found_border = true;
	}
	ASSERT_TRUE(found_border);
	EXPECT_GE(panel.x, 0);
	EXPECT_GE(panel.y, 0);
	EXPECT_LE(panel.x + panel.w, width);
	EXPECT_LE(panel.y + panel.h, height);
	EXPECT_STREQ(app->source, "");
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, InventoryVirtualizesPersistentRepositoryGroups)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	auto repository = (root / "workspace/files").u8string();
	auto source = (root / "game.exe").u8string();
	publisher_error error = {};
	for (unsigned i = 0; i < 200; ++i) {
		char name[40];
		SDL_snprintf(name, sizeof(name), "file-%05u.bin", i);
		publisher_version *captured = nullptr;
		ASSERT_EQ(publisher_capture_version(repository.c_str(),
			source.c_str(), name, nullptr,
			PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr,
			&captured, &error), PUBLISHER_OK) << error.message;
		publisher_version_free(&captured);
	}
	publisher_repository_versions_free(&snapshot.inventory);
	ASSERT_EQ(publisher_list_versions(repository.c_str(),
		&snapshot.inventory, &error), PUBLISHER_OK) << error.message;
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_EQ(app->added_table.count, 201u);
	EXPECT_TRUE(find_text("file-00000.bin"));
	EXPECT_FALSE(find_text("file-00199.bin"));
	size_t drawn = 0;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *text = (const struct nk_command_text *)command;
		if (text->length >= 5 && !memcmp(text->string, "file-", 5))
			drawn++;
	}
	EXPECT_LT(drawn, 100u);
	ASSERT_NO_FATAL_FAILURE(render_frame());
	app->added_table.focus = SDL_strdup("file-00198.bin");
	app->focus_region = REGION_ADDED;
	app->editor_active = 0;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	EXPECT_STREQ(app->added_table.focus, "file-00199.bin");
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_TRUE(find_text("file-00199.bin"));
	EXPECT_FALSE(find_text("file-00000.bin"));
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, FilePickerStartsWithoutStagedSelections)
{
	open_file_picker(app);
	EXPECT_EQ(app->modal, MODAL_REFERENCE);
	EXPECT_EQ(app->picker_table.selected.count, 0u);
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiLaunchForm, TabFocusMovesBetweenWorkspaceFields)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->snapshot = nullptr;
	open_modal(app, MODAL_WORKSPACE);
	auto frame = [&]() {
		publisher_gui_renderer_begin(&app->render);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
		EXPECT_TRUE(publisher_gui_renderer_draw(&app->render));
	};
	frame();
	SDL_KeyboardEvent tab = {};
	tab.down = true;
	tab.key = SDLK_TAB;
	gui_ui_key(app, &tab);
	frame();
	EXPECT_EQ(app->editor_cursor, 0);
	gui_ui_key(app, &tab);
	frame();
	EXPECT_EQ(app->editor_cursor, 1);
	EXPECT_STREQ(app->source, "");
	EXPECT_STREQ(app->workspace, "");
}

TEST_F(GuiLaunchForm, NewReleaseRequiresAnActiveWorkspace)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->snapshot = nullptr;
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(click_text("Draft release"));
	EXPECT_FALSE(find_text("New release..."));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_FALSE(find_text("Release to copy (optional)"));
	EXPECT_FALSE(find_text("Choose file versions for the release"));
	EXPECT_FALSE(find_text("Create draft"));
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->snapshot, nullptr);
	EXPECT_TRUE(find_text("Open or create workspace"));
}

TEST_F(GuiLaunchForm, WorkspaceFormRetainsEnteredPathWhenSourceIsMissing)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->workspace_mode = GUI_WORKSPACE_CHOOSE;
	open_modal(app, MODAL_WORKSPACE);
	EXPECT_STREQ(app->workspace, workspace_path.c_str());
	SDL_strlcpy(app->workspace, "/custom/workspace/path",
		sizeof(app->workspace));
	app->source[0] = 0;
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(click_text("Open or create workspace", true));
	EXPECT_TRUE(app->error);
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_STREQ(app->workspace, "/custom/workspace/path");
}

TEST_F(GuiLaunchForm, InvalidManualReferenceRetainsInputsForCorrection)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	std::filesystem::create_directories(root / "source");
	std::string source = (root / "source").u8string();
	publisher_error error = {};
	ASSERT_EQ(gui_controller_create(&app->controller, &error),
		PUBLISHER_OK);
	app->snapshot = nullptr;
	gui_request request = {};
	request.command = GUI_OPEN;
	request.source = source.c_str();
	request.path = workspace_path.c_str();
	ASSERT_TRUE(submit(app, &request));
	auto finish = [&]() {
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(5);
		while (app->busy &&
			std::chrono::steady_clock::now() < deadline) {
			poll_controller(app);
			SDL_Delay(1);
		}
		ASSERT_FALSE(app->busy);
	};
	ASSERT_NO_FATAL_FAILURE(finish());
	open_file_picker(app);
	app->picker_manual = 1;
	SDL_strlcpy(app->manual_name, "external.bin",
		sizeof(app->manual_name));
	SDL_strlcpy(app->manual_version, "invalid",
		sizeof(app->manual_version));
	SDL_strlcpy(app->manual_archive, "piggs/custom.hogg",
		sizeof(app->manual_archive));
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(click_text("Add or replace file"));
	EXPECT_EQ(app->modal, MODAL_REFERENCE);
	EXPECT_STREQ(app->manual_version, "invalid");
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_NE(app->snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(app->modal, MODAL_REFERENCE);
	EXPECT_EQ(app->picker_manual, 1);
	EXPECT_STREQ(app->manual_name, "external.bin");
	EXPECT_STREQ(app->manual_version, "invalid");
	EXPECT_STREQ(app->manual_archive, "piggs/custom.hogg");
	auto version = publisher_test::empty_fingerprint("external.bin");
	SDL_strlcpy(app->manual_version, version.c_str(),
		sizeof(app->manual_version));
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(click_text("Add or replace file"));
	EXPECT_EQ(app->modal, MODAL_REFERENCE);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_STREQ(app->manual_version, "");
}

TEST_F(GuiLaunchForm, BusyOperationBlocksTabsAndRejectsMutation)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->busy = 1;
	app->submitted.command = GUI_REFRESH;
	ASSERT_EQ(gui_additions_add(&app->pending_files, "game.exe",
		PUBLISHER_COMPRESSION_AUTO),
		PUBLISHER_OK);
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	struct nk_rect releases = {};
	ASSERT_TRUE(find_text("Draft release", &releases));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
		releases));
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_BUTTON_DOWN,
		releases));
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_EQ(app->tab, GUI_TAB_FILES);
	add_basket(app);
	EXPECT_EQ(app->submitted.command, GUI_REFRESH);
	EXPECT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, WorkspaceResetClearsReviewedPolicies)
{
	ASSERT_EQ(gui_additions_add(&app->pending_files, "data/file.bin",
		PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_NEVER),
		PUBLISHER_OK);
	reset_context(app);
	EXPECT_EQ(app->pending_files.count, 0u);
	EXPECT_EQ(app->pending_files.capacity, 0u);
	EXPECT_EQ(app->pending_files.items, nullptr);
}

TEST_F(GuiLaunchForm, PendingPickerBlocksEscapeAndEditorTraversal)
{
	path_dialog pending = {};
	app->dialog = &pending;
	app->modal = MODAL_WORKSPACE;
	app->editor_cursor = 1;
	app->editor_target = -1;
	app->editor_total = 3;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_ESCAPE;
	gui_ui_key(app, &key);
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	key.key = SDLK_TAB;
	gui_ui_key(app, &key);
	EXPECT_EQ(app->editor_target, -1);
	app->dialog = nullptr;
}

TEST_F(GuiLaunchForm, PendingPickerBlocksWorkspaceRefreshShortcut)
{
	publisher_error error = {};
	ASSERT_EQ(gui_controller_create(&app->controller, &error),
		PUBLISHER_OK) << error.message;
	path_dialog pending = {};
	app->dialog = &pending;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_F5;
	gui_ui_key(app, &key);
	EXPECT_FALSE(app->busy);
	EXPECT_NE(app->submitted.command, GUI_REFRESH);
	app->dialog = nullptr;
}

TEST_F(GuiLaunchForm, PublishedReleaseNavigationMovesKeyboardFocus)
{
	publisher_error error = {};
	ASSERT_EQ(gui_controller_create(&app->controller, &error),
		PUBLISHER_OK) << error.message;
	app->snapshot = nullptr;
	auto finish = [&]() {
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(5);
		while (app->busy &&
			std::chrono::steady_clock::now() < deadline) {
			poll_controller(app);
			SDL_Delay(1);
		}
		ASSERT_FALSE(app->busy);
		ASSERT_NE(app->snapshot, nullptr);
		ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
			<< app->snapshot->error.message;
	};
	std::string source = (root / "source").u8string();
	std::filesystem::create_directory(source);
	gui_request request = {};
	request.command = GUI_OPEN;
	request.source = source.c_str();
	request.path = workspace_path.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	app->tab = GUI_TAB_DRAFT;
	app->focus_region = REGION_DRAFT;
	request = {};
	request.command = GUI_COMMIT;
	request.name = "published";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->tab, GUI_TAB_PUBLISHED);
	EXPECT_EQ(app->focus_region, REGION_RELEASES);
	EXPECT_STREQ(app->releases_table.focus, "published");
	EXPECT_TRUE(gui_keys_contains(&app->releases_table.selected,
		"published"));
	EXPECT_TRUE(app->releases_table.scroll_focus);
}

TEST_F(GuiLaunchForm, IncompleteReviewCannotCreateRelease)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	SDL_strlcpy(app->release_name, "review-one", sizeof(app->release_name));
	SDL_strlcpy(app->message, "untouched", sizeof(app->message));
	ASSERT_EQ(gui_review_set(&app->review, snapshot.workspace,
		app->release_name, snapshot.draft_revision), PUBLISHER_OK);
	open_modal(app, MODAL_REVIEW);
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	struct nk_rect create = {};
	ASSERT_TRUE(find_text("Verify and publish", &create));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, create));
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_BUTTON_DOWN,
		create));
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_FALSE(app->busy);
	EXPECT_STREQ(app->message, "untouched");
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, LargeActivityResultsRemainScrollableAndDiagnosticVisible)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	std::vector<std::string> names;
	names.reserve(10000);
	std::vector<gui_add_result> outcomes(10000);
	for (size_t i = 0; i < outcomes.size(); ++i) {
		char name[40];
		SDL_snprintf(name, sizeof(name), "outcome-%05u.bin",
			(unsigned)i);
		names.emplace_back(name);
		outcomes[i].source = names.back().data();
		outcomes[i].state = GUI_ADD_UNATTEMPTED;
	}
	outcomes[0].state = GUI_ADD_FAILED;
	outcomes[0].error.status = PUBLISHER_IO;
	SDL_strlcpy(outcomes[0].error.message, "Useful diagnostic",
		sizeof(outcomes[0].error.message));
	gui_snapshot result = {};
	result.command = GUI_ADD;
	result.status = PUBLISHER_IO;
	result.add_results = outcomes.data();
	result.add_result_count = outcomes.size();
	gui_request request = {};
	request.command = GUI_ADD;
	ASSERT_EQ(gui_activity_append(&app->activity, &request, &result),
		PUBLISHER_OK);
	auto draw_results = [&](bool end,
		const struct nk_rect *pointer = nullptr,
		Uint32 event = SDL_EVENT_MOUSE_MOTION) {
		publisher_gui_renderer_begin(&app->render);
		if (pointer)
			pointer_event(event, *pointer);
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		if (nk_begin(ctx, "Activity regression",
			nk_rect(0, 0, 1100, 600),
			NK_WINDOW_BORDER)) {
			if (end) {
				int row = (int)(row_height(app) * 3 +
					ctx->style.window.spacing.y * 2);
				nk_group_set_scroll(ctx,
					"activity-result-rows", 0,
					(nk_uint)((outcomes.size() - 1) * row));
			}
			draw_activity(app, 450);
		}
		nk_end(ctx);
	};
	draw_results(false);
	EXPECT_TRUE(find_text("outcome-00000.bin"));
	EXPECT_FALSE(find_text("outcome-09999.bin"));
	EXPECT_TRUE(find_text("Useful diagnostic"));
	auto buttons = square_buttons();
	ASSERT_NO_FATAL_FAILURE(render_frame());
	struct nk_rect copy = {};
	bool found_copy = false;
	for (const auto &button : buttons) {
		draw_results(false, &button);
		found_copy = find_text("Copy error");
		ASSERT_NO_FATAL_FAILURE(render_frame());
		if (found_copy) {
			copy = button;
			break;
		}
	}
	ASSERT_TRUE(found_copy);
	ASSERT_TRUE(SDL_SetClipboardText("before error copy"));
	draw_results(false, &copy, SDL_EVENT_MOUSE_BUTTON_DOWN);
	ASSERT_NO_FATAL_FAILURE(render_frame());
	draw_results(false, &copy, SDL_EVENT_MOUSE_BUTTON_UP);
	char *copied = SDL_GetClipboardText();
	ASSERT_NE(copied, nullptr);
	EXPECT_STREQ(copied, "Useful diagnostic");
	SDL_free(copied);
	ASSERT_NO_FATAL_FAILURE(render_frame());
	draw_results(true);
	EXPECT_TRUE(find_text("outcome-09999.bin"));
	EXPECT_FALSE(find_text("outcome-00000.bin"));
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, FirstArrowFocusesFirstInventoryRow)
{
	gui_row *items = (gui_row *)calloc(2, sizeof(*items));
	ASSERT_NE(items, nullptr);
	items[0].key = SDL_strdup("a.bin");
	items[1].key = SDL_strdup("b.bin");
	items[0].name = "a.bin";
	items[1].name = "b.bin";
	app->added_table.rows = items;
	app->added_table.count = 2;
	app->focus_region = REGION_ADDED;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	ASSERT_NE(app->added_table.focus, nullptr);
	EXPECT_STREQ(app->added_table.focus, "a.bin");
}

TEST_F(GuiLaunchForm, CheckboxUsesOutlinedEmptyBoxAndVectorCheck)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	for (int value : {0, 1}) {
		SCOPED_TRACE(value);
		publisher_gui_renderer_begin(&app->render);
		struct nk_rect bounds = {};
		EXPECT_FALSE(draw_checkbox(&value, 1, &bounds));
		EXPECT_TRUE(find_text("Include selected files"));
		size_t outlines = 0;
		size_t strokes = 0;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type == NK_COMMAND_RECT) {
				const auto *rect =
					(const struct nk_command_rect *)command;
				float right = bounds.x + bounds.w;
				float bottom = bounds.y + bounds.h;
				int inside = rect->x >= bounds.x &&
					rect->y >= bounds.y &&
					rect->x + rect->w <= right &&
					rect->y + rect->h <= bottom;
				if (inside)
					++outlines;
			} else if (command->type == NK_COMMAND_LINE) {
				++strokes;
			} else if (command->type == NK_COMMAND_POLYLINE) {
				const auto *line =
					(const nk_command_polyline *)command;
				if (line->point_count)
					strokes += line->point_count - 1;
			}
		}
		EXPECT_GT(outlines, 0u);
		if (value)
			EXPECT_GE(strokes, 2u);
		else
			EXPECT_EQ(strokes, 0u);
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, CheckboxLabelClickReportsEachStateChangeOnce)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	int value = 0;
	publisher_gui_renderer_begin(&app->render);
	EXPECT_FALSE(draw_checkbox(&value));
	struct nk_rect text = {};
	ASSERT_TRUE(find_text("Include selected files", &text));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	for (int expected : {1, 0}) {
		int changes = 0;
		for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
			SDL_EVENT_MOUSE_BUTTON_UP}) {
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer_event(
				SDL_EVENT_MOUSE_MOTION, text));
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, text));
			int previous = value;
			int changed = draw_checkbox(&value);
			EXPECT_EQ(changed != 0, previous != value);
			changes += changed != 0;
			ASSERT_NO_FATAL_FAILURE(render_frame());
		}
		EXPECT_EQ(changes, 1);
		EXPECT_EQ(value, expected);
		publisher_gui_renderer_begin(&app->render);
		EXPECT_FALSE(draw_checkbox(&value));
		EXPECT_EQ(value, expected);
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, CheckboxSquareClickReportsItsStateChange)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	int value = 0;
	publisher_gui_renderer_begin(&app->render);
	struct nk_rect area = {};
	EXPECT_FALSE(draw_checkbox(&value, 1, &area));
	struct nk_rect box = {};
	ASSERT_TRUE(checkbox_outline(area, &box));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	int changes = 0;
	for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
		SDL_EVENT_MOUSE_BUTTON_UP}) {
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			box));
		ASSERT_NO_FATAL_FAILURE(pointer_event(type, box));
		int previous = value;
		int changed = draw_checkbox(&value);
		EXPECT_EQ(changed != 0, previous != value);
		changes += changed != 0;
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
	EXPECT_EQ(changes, 1);
	EXPECT_EQ(value, 1);
}

TEST_F(GuiLaunchForm, CheckboxOutlineScalesWithItsFontAndRow)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	struct nk_context *ctx = &app->render.context;
	float original_scale = app->render.scale;
	float previous_size = 0;
	for (float scale : {1.0f, 2.0f}) {
		SCOPED_TRACE(scale);
		struct nk_user_font font = *ctx->style.font;
		font.height *= scale;
		app->render.scale = original_scale * scale;
		publisher_gui_renderer_begin(&app->render);
		ASSERT_TRUE(nk_style_push_font(ctx, &font));
		int value = 1;
		struct nk_rect area = {};
		EXPECT_FALSE(draw_checkbox(&value, 1, &area));
		ASSERT_TRUE(nk_style_pop_font(ctx));
		struct nk_rect box = {};
		ASSERT_TRUE(checkbox_outline(area, &box));
		EXPECT_GT(box.w, previous_size);
		EXPECT_LE(box.w, area.h);
		EXPECT_LE(box.h, area.h);
		previous_size = box.w;
		app->render.scale = original_scale;
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, DisabledCheckboxRetainsItsValueAndLabel)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	for (int mode = 0; mode < 4; ++mode) {
		SCOPED_TRACE(mode);
		int blocked = mode < 2 ? 0 : -1;
		int value = mode % 2;
		int expected = value;
		publisher_gui_renderer_begin(&app->render);
		EXPECT_FALSE(draw_checkbox(&value, blocked));
		struct nk_rect text = {};
		ASSERT_TRUE(find_text("Include selected files", &text));
		ASSERT_NO_FATAL_FAILURE(render_frame());
		for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
			SDL_EVENT_MOUSE_BUTTON_UP}) {
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer_event(
				SDL_EVENT_MOUSE_MOTION, text));
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, text));
			EXPECT_FALSE(draw_checkbox(&value, blocked));
			EXPECT_EQ(value, expected);
			ASSERT_NO_FATAL_FAILURE(render_frame());
		}
	}
}

TEST_F(GuiLaunchForm, ClippedCheckboxCannotDrawOrActivate)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	int value = 1;
	publisher_gui_renderer_begin(&app->render);
	struct nk_rect bounds = {};
	EXPECT_FALSE(draw_checkbox(&value, 1, &bounds, 1));
	EXPECT_FALSE(find_text("Include selected files"));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
		SDL_EVENT_MOUSE_BUTTON_UP}) {
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			bounds));
		ASSERT_NO_FATAL_FAILURE(pointer_event(type, bounds));
		EXPECT_FALSE(draw_checkbox(&value, 1, nullptr, 1));
		EXPECT_EQ(value, 1);
		EXPECT_FALSE(find_text("Include selected files"));
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, CheckIconUsesVectorStrokesInsideScaledBounds)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	float previous_span = 0;
	for (float scale : {1.0f, 2.0f}) {
		SCOPED_TRACE(scale);
		app->render.scale = scale;
		publisher_gui_renderer_begin(&app->render);
		struct nk_rect bounds = {};
		EXPECT_FALSE(draw_icon(GUI_ICON_CHECK, "Apply changes", 1,
			&bounds));
		EXPECT_EQ(text_commands(), 0u);
		float first_x = bounds.x + bounds.w;
		float last_x = bounds.x;
		size_t strokes = 0;
		std::vector<struct nk_vec2i> points;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type == NK_COMMAND_LINE) {
				const auto *line =
					(const struct nk_command_line *)command;
				++strokes;
				points.push_back(line->begin);
				points.push_back(line->end);
			} else if (command->type == NK_COMMAND_POLYLINE) {
				const auto *line =
					(const nk_command_polyline *)command;
				if (line->point_count)
					strokes += line->point_count - 1;
				for (unsigned i = 0; i < line->point_count; ++i)
					points.push_back(line->points[i]);
			}
		}
		for (const auto &point : points) {
			EXPECT_GE(point.x, bounds.x);
			EXPECT_GE(point.y, bounds.y);
			EXPECT_LE(point.x, bounds.x + bounds.w);
			EXPECT_LE(point.y, bounds.y + bounds.h);
			first_x = std::min(first_x, (float)point.x);
			last_x = std::max(last_x, (float)point.x);
		}
		EXPECT_GE(strokes, 2u);
		float span = last_x - first_x;
		EXPECT_GT(span, previous_span);
		previous_span = span;
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, EnabledIconActivatesOnceWithoutTextLabel)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	publisher_gui_renderer_begin(&app->render);
	struct nk_rect button = {};
	EXPECT_FALSE(draw_icon(GUI_ICON_REFRESH, "Refresh current folder", 1,
		&button));
	EXPECT_EQ(text_commands(), 0u);
	EXPECT_GT(button.w, 0);
	EXPECT_GT(button.h, 0);
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, button));
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_BUTTON_DOWN,
		button));
	int on_press = draw_icon(GUI_ICON_REFRESH, "Refresh current folder", 1);
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_BUTTON_UP,
		button));
	int on_release = draw_icon(GUI_ICON_REFRESH,
		"Refresh current folder", 1);
	EXPECT_TRUE(on_press || on_release);
	EXPECT_FALSE(on_press && on_release);
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, DisabledAndModalBlockedIconsCannotActivate)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	for (int modal = 0; modal < 2; ++modal) {
		SCOPED_TRACE(modal);
		app->modal = modal ? MODAL_LAUNCH : MODAL_NONE;
		int enabled = modal;
		publisher_gui_renderer_begin(&app->render);
		struct nk_rect button = {};
		EXPECT_FALSE(draw_icon(GUI_ICON_REMOVE_FILE, "Remove selected",
			enabled, &button));
		ASSERT_NO_FATAL_FAILURE(render_frame());
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			button));
		ASSERT_NO_FATAL_FAILURE(pointer_event(
			SDL_EVENT_MOUSE_BUTTON_DOWN, button));
		EXPECT_FALSE(draw_icon(GUI_ICON_REMOVE_FILE, "Remove selected",
			enabled));
		ASSERT_NO_FATAL_FAILURE(render_frame());
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_BUTTON_UP,
			button));
		EXPECT_FALSE(draw_icon(GUI_ICON_REMOVE_FILE, "Remove selected",
			enabled));
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, IconTooltipAppearsOnHoverAndStaysWithinViewport)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	int width = 0;
	int height = 0;
	ASSERT_TRUE(SDL_GetRenderOutputSize(app->render.renderer, &width,
		&height)) << SDL_GetError();
	struct nk_rect area = nk_rect((float)width - 80, (float)height - 80,
		80, 80);
	const char *tooltip = "Refresh current folder";
	publisher_gui_renderer_begin(&app->render);
	struct nk_rect button = {};
	draw_icon(GUI_ICON_REFRESH, tooltip, 1, &button, &area);
	EXPECT_EQ(text_commands(), 0u);
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, button));
	draw_icon(GUI_ICON_REFRESH, tooltip, 1, nullptr, &area);
	struct nk_rect text = {};
	ASSERT_TRUE(find_text(tooltip, &text));
	EXPECT_GE(text.x, 0);
	EXPECT_GE(text.y, 0);
	EXPECT_LE(text.x + text.w, width);
	EXPECT_LE(text.y + text.h, height);
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, ToolbarIconAndLabelActivateTheSameActionOnce)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	publisher_gui_renderer_begin(&app->render);
	struct nk_rect button = {};
	EXPECT_FALSE(draw_toolbar(1, nullptr, &button));
	struct nk_rect text = {};
	ASSERT_TRUE(find_text("Add files...", &text));
	const struct nk_user_font *font = app->render.context.style.font;
	float text_width = font->width(font->userdata, font->height,
		"Add files...", 12);
	EXPECT_GT(gui_toolbar_width(app, "Add files..."), text_width);
	EXPECT_GE(text.w + 1, text_width);
	size_t strokes = 0;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &app->render.context)
		if (command->type == NK_COMMAND_LINE ||
			command->type == NK_COMMAND_POLYLINE)
			++strokes;
	EXPECT_GT(strokes, 0u);
	ASSERT_GT(text.x, button.x);
	struct nk_rect icon = nk_rect(button.x, button.y,
		text.x - button.x, button.h);
	ASSERT_NO_FATAL_FAILURE(render_frame());
	for (const auto &region : {icon, text}) {
		int activations = 0;
		for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
			SDL_EVENT_MOUSE_BUTTON_UP}) {
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer_event(
				SDL_EVENT_MOUSE_MOTION, region));
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, region));
			activations += draw_toolbar(1, nullptr) != 0;
			ASSERT_NO_FATAL_FAILURE(render_frame());
		}
		EXPECT_EQ(activations, 1);
	}
}

TEST_F(GuiLaunchForm, DisabledToolbarIconAndLabelExplainWithoutActivating)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *reason = "Select a file first.";
	publisher_gui_renderer_begin(&app->render);
	struct nk_rect button = {};
	EXPECT_FALSE(draw_toolbar(0, reason, &button));
	struct nk_rect text = {};
	ASSERT_TRUE(find_text("Add files...", &text));
	ASSERT_GT(text.x, button.x);
	struct nk_rect icon = nk_rect(button.x, button.y,
		text.x - button.x, button.h);
	ASSERT_NO_FATAL_FAILURE(render_frame());
	for (const auto &region : {icon, text}) {
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			region));
		EXPECT_FALSE(draw_toolbar(0, reason));
		EXPECT_TRUE(find_text(reason));
		ASSERT_NO_FATAL_FAILURE(render_frame());
		for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
			SDL_EVENT_MOUSE_BUTTON_UP}) {
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, region));
			EXPECT_FALSE(draw_toolbar(0, reason));
			ASSERT_NO_FATAL_FAILURE(render_frame());
		}
	}
}

TEST_F(GuiLaunchForm, DisabledTextButtonsExplainWhyWithoutActivating)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *reason = "Select a file before publishing.";
	for (int variant : {0, 1, 2}) {
		SCOPED_TRACE(variant);
		publisher_gui_renderer_begin(&app->render);
		struct nk_rect button = {};
		EXPECT_FALSE(draw_button(variant, 0, reason, &button));
		ASSERT_NO_FATAL_FAILURE(render_frame());
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			button));
		EXPECT_FALSE(draw_button(variant, 0, reason));
		EXPECT_TRUE(find_text(reason));
		ASSERT_NO_FATAL_FAILURE(render_frame());
		for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
			SDL_EVENT_MOUSE_BUTTON_UP}) {
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, button));
			EXPECT_FALSE(draw_button(variant, 0, reason));
			ASSERT_NO_FATAL_FAILURE(render_frame());
		}
		publisher_gui_renderer_begin(&app->render);
		EXPECT_FALSE(draw_button(variant, 1, reason));
		EXPECT_FALSE(find_text(reason));
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, DisabledIconExplainsWhyInsteadOfItsAction)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *tooltip = "Remove selected draft files";
	const char *reason = "Select a draft file before removing it.";
	publisher_gui_renderer_begin(&app->render);
	struct nk_rect button = {};
	EXPECT_FALSE(draw_icon(GUI_ICON_REMOVE_FILE, tooltip, 0, &button,
		nullptr, reason));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, button));
	EXPECT_FALSE(draw_icon(GUI_ICON_REMOVE_FILE, tooltip, 0, nullptr,
		nullptr, reason));
	EXPECT_TRUE(find_text(reason));
	EXPECT_FALSE(find_text(tooltip));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
		SDL_EVENT_MOUSE_BUTTON_UP}) {
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(type, button));
		EXPECT_FALSE(draw_icon(GUI_ICON_REMOVE_FILE, tooltip, 0,
			nullptr, nullptr, reason));
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
	publisher_gui_renderer_begin(&app->render);
	EXPECT_FALSE(draw_icon(GUI_ICON_REMOVE_FILE, tooltip, 1, nullptr,
		nullptr, reason));
	EXPECT_TRUE(find_text(tooltip));
	EXPECT_FALSE(find_text(reason));
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, InheritedDisabledButtonsExplainAndRestoreTheirScope)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *reason = "Choose a release before inspecting it.";
	for (int scope : {1, 2}) {
		SCOPED_TRACE(scope);
		for (int variant : {0, 1, 2}) {
			SCOPED_TRACE(variant);
			publisher_gui_renderer_begin(&app->render);
			struct nk_rect button = {};
			EXPECT_FALSE(draw_button(variant, 1, reason, &button,
				scope));
			ASSERT_NO_FATAL_FAILURE(render_frame());
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer_event(
				SDL_EVENT_MOUSE_MOTION, button));
			EXPECT_FALSE(draw_button(variant, 1, reason, nullptr,
				scope));
			EXPECT_TRUE(find_text(reason));
			ASSERT_NO_FATAL_FAILURE(render_frame());
			for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
				SDL_EVENT_MOUSE_BUTTON_UP}) {
				publisher_gui_renderer_begin(&app->render);
				ASSERT_NO_FATAL_FAILURE(
					pointer_event(type, button));
				EXPECT_FALSE(draw_button(variant, 1, reason,
					nullptr, scope));
				ASSERT_NO_FATAL_FAILURE(render_frame());
			}
			publisher_gui_renderer_begin(&app->render);
			EXPECT_FALSE(draw_button(variant, 1, reason));
			EXPECT_FALSE(find_text(reason));
			ASSERT_NO_FATAL_FAILURE(render_frame());
		}
	}
}

TEST_F(GuiLaunchForm, ClippedDisabledTextButtonsDoNotShowTheirReason)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *reason = "Select a file before publishing.";
	for (int variant : {0, 1, 2}) {
		SCOPED_TRACE(variant);
		publisher_gui_renderer_begin(&app->render);
		struct nk_rect button = {};
		EXPECT_FALSE(draw_button(variant, 0, reason, &button, 0, true));
		ASSERT_NO_FATAL_FAILURE(render_frame());
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			button));
		EXPECT_FALSE(draw_button(variant, 0, reason, nullptr, 0, true));
		EXPECT_FALSE(find_text(reason));
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, DisabledButtonsPreferGlobalBusyReason)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->busy = 1;
	const char *reason = "Wait for the current operation to finish.";
	const char *validation = "Select a file before publishing.";
	for (int variant : {0, 1, 2}) {
		SCOPED_TRACE(variant);
		publisher_gui_renderer_begin(&app->render);
		struct nk_rect button = {};
		EXPECT_FALSE(draw_button(variant, variant == 1, validation,
			&button));
		ASSERT_NO_FATAL_FAILURE(render_frame());
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			button));
		EXPECT_FALSE(draw_button(variant, variant == 1, validation));
		EXPECT_TRUE(find_text(reason));
		EXPECT_FALSE(find_text(validation));
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
	publisher_gui_renderer_begin(&app->render);
	struct nk_rect button = {};
	const char *action = "Remove selected draft files";
	EXPECT_FALSE(draw_icon(GUI_ICON_REMOVE_FILE, action, 0, &button,
		nullptr, validation));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, button));
	EXPECT_FALSE(draw_icon(GUI_ICON_REMOVE_FILE, action, 0, nullptr,
		nullptr, validation));
	EXPECT_TRUE(find_text(reason));
	EXPECT_FALSE(find_text(validation));
	EXPECT_FALSE(find_text(action));
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, DisabledButtonsExplainOpenChooserAndDialog)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *validation = "Select a file before publishing.";
	const char *reasons[] = {
		"Close the file chooser to use this action.",
		"Close the open dialog to use this action."
	};
	path_dialog chooser = {};
	for (int mode : {0, 1}) {
		SCOPED_TRACE(mode);
		app->modal = MODAL_LAUNCH;
		auto draw = [&](struct nk_rect *button = nullptr) {
			app->dialog = mode == 0 ? &chooser : nullptr;
			int activated = draw_button(0, 0, validation, button);
			app->dialog = nullptr;
			return activated;
		};
		publisher_gui_renderer_begin(&app->render);
		struct nk_rect button = {};
		EXPECT_FALSE(draw(&button));
		ASSERT_NO_FATAL_FAILURE(render_frame());
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			button));
		EXPECT_FALSE(draw());
		EXPECT_TRUE(find_text(reasons[mode]));
		EXPECT_FALSE(find_text(validation));
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, PlainEnabledButtonRemainsAvailableWhileBusy)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->busy = 1;
	publisher_gui_renderer_begin(&app->render);
	struct nk_rect button = {};
	EXPECT_FALSE(draw_button(0, 1, nullptr, &button));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	int activated = 0;
	for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
		SDL_EVENT_MOUSE_BUTTON_UP}) {
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			button));
		ASSERT_NO_FATAL_FAILURE(pointer_event(type, button));
		activated += draw_button(0, 1, nullptr) != 0;
		EXPECT_FALSE(find_text("Wait for the current operation "
			"to finish."));
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
	EXPECT_EQ(activated, 1);
}

TEST_F(GuiLaunchForm, DisabledBackgroundExplainsModalOutsideItsBounds)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->modal = MODAL_LAUNCH;
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		struct nk_rect button = nk_rect(20, 12, 220, 28);
		struct nk_rect dialog = gui_dialog_bounds(app);
		EXPECT_LT(button.y + button.h / 2, dialog.y);
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			button));
		EXPECT_FALSE(draw_modal_background(button));
		EXPECT_TRUE(find_text("Close the open dialog "
			"to use this action."));
		EXPECT_EQ(app->modal, MODAL_LAUNCH);
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, DisabledBackgroundDoesNotExplainThroughDialog)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->modal = MODAL_LAUNCH;
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		struct nk_rect dialog = gui_dialog_bounds(app);
		struct nk_rect button = nk_rect(dialog.x + 20, dialog.y + 20,
			220, 28);
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			button));
		EXPECT_FALSE(draw_modal_background(button));
		EXPECT_FALSE(find_text("Close the open dialog "
			"to use this action."));
		EXPECT_EQ(app->modal, MODAL_LAUNCH);
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, DisabledTooltipPreservesNestedGroupReadOnlyState)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *reason = "Select a file before publishing.";
	struct nk_rect button = {};
	auto draw_inner = [&]() {
		struct nk_context *ctx = &app->render.context;
		std::vector<struct nk_panel *> parents;
		std::vector<nk_flags> readonly;
		nk_flags mask = NK_WINDOW_ROM | NK_WINDOW_REMOVE_ROM;
		for (auto *panel = ctx->current->layout; panel;
			panel = panel->parent) {
			parents.push_back(panel);
			readonly.push_back(panel->flags & mask);
			EXPECT_NE(panel->flags & NK_WINDOW_ROM, 0u);
		}
		EXPECT_GE(parents.size(), 3u);
		rows(app, 1);
		button = nk_widget_bounds(ctx);
		EXPECT_FALSE(gui_button(app, "Inspect file", 1, reason));
		for (size_t i = 0; i < parents.size(); ++i)
			EXPECT_EQ(parents[i]->flags & mask, readonly[i]);
		EXPECT_FALSE(gui_button(app, "Later action", 1, reason));
	};
	auto draw = [&]() {
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		if (nk_begin(ctx, "Read-only parent", nk_rect(0, 0, 600, 300),
			NK_WINDOW_BORDER)) {
			nk_flags flags = ctx->current->layout->flags;
			ctx->current->layout->flags |= NK_WINDOW_ROM;
			nk_layout_row_dynamic(ctx, 240, 1);
			if (nk_group_begin(ctx, "outer",
				NK_WINDOW_BORDER | NK_WINDOW_ROM)) {
				nk_layout_row_dynamic(ctx, 180, 1);
				if (nk_group_begin(ctx, "inner",
					NK_WINDOW_BORDER | NK_WINDOW_ROM)) {
					draw_inner();
					nk_group_end(ctx);
				}
				nk_group_end(ctx);
			}
			ctx->current->layout->flags = flags;
		}
		nk_end(ctx);
	};
	publisher_gui_renderer_begin(&app->render);
	draw();
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, button));
	draw();
	EXPECT_TRUE(find_text(reason));
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, DisabledMenuAndComboTriggersExplainWithoutOpening)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	for (int mode : {0, 1, 2}) {
		SCOPED_TRACE(mode);
		app->busy = mode == 2;
		int scope = mode == 1 ? 2 : 1;
		const char *reason = app->busy
			? "Wait for the current operation to finish."
			: "This view is read-only.";
		for (int variant : {0, 1, 2}) {
			SCOPED_TRACE(variant);
			publisher_gui_renderer_begin(&app->render);
			struct nk_rect button = {};
			EXPECT_FALSE(draw_trigger(variant, scope, &button));
			ASSERT_NO_FATAL_FAILURE(render_frame());
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer_event(
				SDL_EVENT_MOUSE_MOTION, button));
			EXPECT_FALSE(draw_trigger(variant, scope));
			EXPECT_TRUE(find_text(reason));
			ASSERT_NO_FATAL_FAILURE(render_frame());
			for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
				SDL_EVENT_MOUSE_BUTTON_UP}) {
				publisher_gui_renderer_begin(&app->render);
				ASSERT_NO_FATAL_FAILURE(
					pointer_event(type, button));
				EXPECT_FALSE(draw_trigger(variant, scope));
				EXPECT_TRUE(find_text(reason));
				ASSERT_NO_FATAL_FAILURE(render_frame());
			}
		}
	}
}

TEST_F(GuiLaunchForm, ClippedIconDoesNotShowItsTooltip)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	struct nk_rect button = {};
	auto draw_clipped = [&]() {
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		if (nk_begin(ctx, "Clipped icon", nk_rect(0, 0, 600, 300),
			NK_WINDOW_BORDER)) {
			gui_icon_row(app, 1);
			button = nk_widget_bounds(ctx);
			struct nk_command_buffer *canvas =
				nk_window_get_canvas(ctx);
			struct nk_rect previous = canvas->clip;
			nk_push_scissor(canvas, nk_rect(100, 100, 100, 100));
			gui_icon_button(app, GUI_ICON_REFRESH,
				"Refresh clipped folder", 1);
			nk_push_scissor(canvas, previous);
		}
		nk_end(ctx);
	};
	publisher_gui_renderer_begin(&app->render);
	draw_clipped();
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, button));
	draw_clipped();
	EXPECT_FALSE(find_text("Refresh clipped folder"));
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, ProcessingProtectsPendingFormAndCommit)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	SDL_strlcpy(app->launch_name, "unsaved.exe", sizeof(app->launch_name));
	app->launch_dirty = 1;
	open_modal(app, MODAL_LAUNCH);
	app->busy = 1;
	app->submitted.command = GUI_COMMIT;
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_TRUE(find_text("Processing"));
	EXPECT_FALSE(find_text("Cancel"));
	EXPECT_FALSE(find_text("Cancel operation"));
	EXPECT_EQ(app->modal, MODAL_LAUNCH);
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_STREQ(app->launch_name, "unsaved.exe");
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, OnlyExplicitlySafeOperationsOfferCancellation)
{
	const gui_command safe[] = {GUI_ADD, GUI_SELECT, GUI_SELECT_BATCH,
		GUI_REMOVE_BATCH, GUI_PREVIEW, GUI_VERIFY, GUI_RELEASE,
		GUI_VERSION, GUI_NEW_DRAFT};
	for (gui_command command : safe)
		EXPECT_TRUE(gui_operation_cancellable(command)) << command;
	const gui_command protected_commands[] = {GUI_SOURCE, GUI_CREATE,
		GUI_OPEN, GUI_REMOVE, GUI_LAUNCH, GUI_COMMIT, GUI_CHANNEL_SET,
		GUI_CHANNEL_REMOVE, GUI_REFRESH, (gui_command)999};
	for (gui_command command : protected_commands)
		EXPECT_FALSE(gui_operation_cancellable(command)) << command;
}

TEST_F(GuiLaunchForm, SafeCancellationKeepsProcessingUntilWorkerCompletes)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->busy = 1;
	app->submitted.command = GUI_ADD;
	app->modal = MODAL_BASKET;
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	struct nk_rect cancel = {};
	ASSERT_TRUE(find_text("Cancel", &cancel, true));
	ASSERT_TRUE(find_text("Processing"));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	for (int click = 0; click < 2; ++click) {
		for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
			SDL_EVENT_MOUSE_BUTTON_UP}) {
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer_event(
				SDL_EVENT_MOUSE_MOTION, cancel));
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, cancel));
			publisher_gui_renderer_end(&app->render);
			draw_test_frame(app);
			ASSERT_NO_FATAL_FAILURE(render_frame());
		}
		EXPECT_TRUE(app->cancel_requested);
		EXPECT_TRUE(app->busy);
		EXPECT_EQ(app->modal, MODAL_BASKET);
		EXPECT_EQ(app->submitted.command, GUI_ADD);
	}
}

TEST_F(GuiLaunchForm, ProgressBarFillsOrBouncesWithinTheTrack)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	auto frame = [&](uint64_t completed, uint64_t total, uint64_t ticks) {
		publisher_gui_renderer_begin(&app->render);
		publisher_gui_renderer_end(&app->render);
		struct nk_context *ctx = &app->render.context;
		ctx->style.progress.normal =
			nk_style_item_color(nk_rgb(1, 2, 3));
		ctx->style.progress.cursor_normal =
			nk_style_item_color(nk_rgb(4, 5, 6));
		if (nk_begin(ctx, "Progress", nk_rect(0, 0, 300, 200), 0)) {
			nk_layout_row_static(ctx, 20, 200, 1);
			publisher_gui_progress_bar(&app->render, 10, completed,
				total, ticks);
		}
		nk_end(ctx);
		std::vector<std::pair<int, int>> rectangles;
		const struct nk_command *command = nullptr;
		nk_foreach(command, ctx) {
			if (command->type != NK_COMMAND_RECT_FILLED)
				continue;
			const auto *rect =
				(const struct nk_command_rect_filled *)command;
			if (rect->color.r == 1 || rect->color.r == 4)
				rectangles.emplace_back(rect->x, rect->w);
		}
		EXPECT_TRUE(publisher_gui_renderer_draw(&app->render));
		return rectangles;
	};
	const auto empty = frame(0, 4, 0);
	ASSERT_EQ(empty.size(), 1u);
	auto [left, width] = empty.front();
	ASSERT_EQ(width, 200);

	const auto partial = frame(1, 4, 300);
	ASSERT_EQ(partial.size(), 2u);
	EXPECT_EQ(partial.back(), std::make_pair(left, 50));
	EXPECT_EQ(partial, frame(1, 4, 800));
	const auto full = frame(5, 4, 0);
	ASSERT_EQ(full.size(), 2u);
	EXPECT_EQ(full.front(), full.back());

	const auto start = frame(0, 0, 0);
	const auto turn = frame(0, 0, 800);
	ASSERT_EQ(start.size(), 2u);
	ASSERT_EQ(turn.size(), 2u);
	EXPECT_EQ(start.back(), std::make_pair(left, 50));
	EXPECT_EQ(turn.back(), std::make_pair(left + width - 50, 50));
	EXPECT_EQ(frame(0, 0, 400), frame(0, 0, 1200));
	EXPECT_EQ(start, frame(0, 0, 1600));
}

TEST_F(GuiLaunchForm, ProcessingRejectsInputAndDefersWindowClose)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->busy = 1;
	app->submitted.command = GUI_COMMIT;
	app->modal = MODAL_LAUNCH;
	app->editor_cursor = 1;
	app->editor_target = -1;
	app->editor_total = 3;
	app->launch_dirty = 1;
	SDL_strlcpy(app->launch_name, "pending.exe", sizeof(app->launch_name));
	SDL_strlcpy(app->draft_table.filter, "costume",
		sizeof(app->draft_table.filter));
	publisher_gui_renderer_begin(&app->render);
	for (SDL_Keycode key : {SDLK_ESCAPE, SDLK_TAB, SDLK_F}) {
		SDL_Event event = {};
		event.type = SDL_EVENT_KEY_DOWN;
		event.key.down = true;
		event.key.key = key;
		event.key.mod = SDL_KMOD_CTRL;
		EXPECT_EQ(gui_process_event(app, &event), 0);
	}
	SDL_Event text = {};
	text.type = SDL_EVENT_TEXT_INPUT;
	text.text.text = "unwanted";
	EXPECT_EQ(gui_process_event(app, &text), 0);
	SDL_Event wheel = {};
	wheel.type = SDL_EVENT_MOUSE_WHEEL;
	wheel.wheel.y = 5;
	EXPECT_EQ(gui_process_event(app, &wheel), 0);
	publisher_gui_renderer_end(&app->render);
	EXPECT_EQ(app->modal, MODAL_LAUNCH);
	EXPECT_EQ(app->editor_target, -1);
	EXPECT_FALSE(app->focus_filter);
	EXPECT_STREQ(app->launch_name, "pending.exe");
	EXPECT_STREQ(app->draft_table.filter, "costume");
	EXPECT_EQ(app->render.pending_size, 0u);
	EXPECT_EQ(app->render.context.input.keyboard.text_len, 0);
	EXPECT_EQ(app->render.context.input.mouse.scroll_delta.y, 0);
	for (Uint32 type : {SDL_EVENT_QUIT, SDL_EVENT_WINDOW_CLOSE_REQUESTED}) {
		SDL_Event close = {};
		close.type = type;
		EXPECT_EQ(gui_process_event(app, &close), 0);
		EXPECT_TRUE(app->close_requested);
		EXPECT_TRUE(app->busy);
		EXPECT_FALSE(app->cancel_requested);
	}
	app->busy = 0;
	SDL_Event close = {};
	close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
	EXPECT_EQ(gui_process_event(app, &close), 1);
}

TEST_F(GuiLaunchForm, WorkerCompletionUnlocksAndRetainsPendingEdits)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	publisher_error error = {};
	ASSERT_EQ(gui_controller_create(&app->controller, &error), PUBLISHER_OK)
		<< error.message;
	app->snapshot = nullptr;
	auto finish = [&]() {
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(5);
		while (app->busy &&
			std::chrono::steady_clock::now() < deadline) {
			poll_controller(app);
			SDL_Delay(1);
		}
		ASSERT_FALSE(app->busy);
		ASSERT_NE(app->snapshot, nullptr);
	};
	gui_request request = {};
	std::string source_path = (root / "source").u8string();
	std::filesystem::create_directory(source_path);
	request.command = GUI_OPEN;
	request.source = source_path.c_str();
	request.path = workspace_path.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	app->modal = MODAL_LAUNCH;
	app->launch_dirty = 1;
	SDL_strlcpy(app->launch_name, "pending.exe", sizeof(app->launch_name));
	ASSERT_TRUE(argument_add(app, "literal value"));
	publisher_gui_renderer_begin(&app->render);
	std::string queued(NK_INPUT_MAX + 100, 'x');
	SDL_Event text = {};
	text.type = SDL_EVENT_TEXT_INPUT;
	text.text.text = queued.c_str();
	ASSERT_EQ(gui_process_event(app, &text), 0);
	SDL_Event key = {};
	key.type = SDL_EVENT_KEY_DOWN;
	key.key.down = true;
	key.key.key = SDLK_DELETE;
	ASSERT_EQ(gui_process_event(app, &key), 0);
	publisher_gui_renderer_end(&app->render);
	ASSERT_GT(app->render.context.input.keyboard.text_len, 0);
	ASSERT_GT(app->render.pending_size, 0u);
	ASSERT_TRUE(nk_input_is_key_down(&app->render.context.input,
		NK_KEY_DEL));
	request = {};
	request.command = GUI_REFRESH;
	ASSERT_TRUE(submit(app, &request));
	EXPECT_EQ(app->render.pending_size, 0u);
	EXPECT_EQ(app->render.context.input.keyboard.text_len, 0);
	EXPECT_FALSE(nk_input_is_key_down(&app->render.context.input,
		NK_KEY_DEL));
	gui_request rejected = {};
	rejected.command = GUI_COMMIT;
	rejected.name = "must-not-submit";
	EXPECT_FALSE(submit(app, &rejected));
	EXPECT_EQ(app->submitted.command, GUI_REFRESH);
	EXPECT_STREQ(app->message, "Working");
	EXPECT_FALSE(app->error);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_FALSE(app->cancel_requested);
	EXPECT_EQ(app->modal, MODAL_LAUNCH);
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_STREQ(app->launch_name, "pending.exe");
	ASSERT_EQ(app->argument_count, 1u);
	EXPECT_STREQ(app->arguments[0], "literal value");
	request = {};
	request.command = GUI_RELEASE;
	request.name = "missing-release";
	ASSERT_TRUE(submit(app, &request));
	gui_controller *pending_controller = app->controller;
	SDL_Event close = {};
	close.type = SDL_EVENT_QUIT;
	EXPECT_EQ(gui_process_event(app, &close), 0);
	EXPECT_EQ(app->controller, pending_controller);
	EXPECT_TRUE(app->busy);
	EXPECT_FALSE(app->cancel_requested);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(app->close_requested);
	EXPECT_EQ(app->snapshot->status, PUBLISHER_NOT_FOUND);
	EXPECT_FALSE(app->cancel_requested);
	EXPECT_EQ(app->modal, MODAL_LAUNCH);
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_STREQ(app->launch_name, "pending.exe");
	EXPECT_STREQ(app->arguments[0], "literal value");
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_FALSE(find_text("Processing"));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	app->modal = MODAL_NONE;
	app->tab = GUI_TAB_FILES;
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	struct nk_rect releases = {};
	ASSERT_TRUE(find_text("Draft release", &releases));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	ASSERT_TRUE(submit(app, &request));
	auto deadline = std::chrono::steady_clock::now() +
		std::chrono::seconds(5);
	while (gui_controller_busy(app->controller) &&
		std::chrono::steady_clock::now() < deadline)
		SDL_Delay(1);
	ASSERT_FALSE(gui_controller_busy(app->controller));
	ASSERT_TRUE(app->busy);
	float x = releases.x + releases.w / 2;
	float y = releases.y + releases.h / 2;
	ASSERT_TRUE(SDL_RenderCoordinatesToWindow(app->render.renderer,
		x, y, &x, &y));
	publisher_gui_renderer_begin(&app->render);
	SDL_Event mouse = {};
	mouse.type = SDL_EVENT_MOUSE_MOTION;
	mouse.motion.x = x;
	mouse.motion.y = y;
	ASSERT_EQ(gui_process_event(app, &mouse), 0);
	mouse = {};
	mouse.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
	mouse.button.button = SDL_BUTTON_LEFT;
	mouse.button.down = true;
	mouse.button.x = x;
	mouse.button.y = y;
	ASSERT_EQ(gui_process_event(app, &mouse), 0);
	publisher_gui_renderer_end(&app->render);
	poll_controller(app);
	ASSERT_FALSE(app->busy);
	draw_test_frame(app);
	EXPECT_EQ(app->tab, GUI_TAB_FILES);
	EXPECT_FALSE(app->render.context.input.mouse.buttons[
		NK_BUTTON_LEFT].down);
	EXPECT_EQ(app->render.context.input.mouse.buttons[
		NK_BUTTON_LEFT].clicked, 0u);
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, FilledWorkspacePathsRemainLabeled)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	std::string source = (root / "source").u8string();
	std::filesystem::create_directories(source);
	snapshot.source = source.data();
	auto repository = (root / "workspace/files").u8string();
	snapshot.repository = repository.data();
	const int sizes[][2] = {{1180, 820}, {760, 540}};
	for (const auto &size : sizes) {
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window,
			size[0], size[1]));
		app->workspace_mode = GUI_WORKSPACE_CHOOSE;
		open_modal(app, MODAL_WORKSPACE);
		publisher_gui_renderer_begin(&app->render);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
		EXPECT_TRUE(find_text("Source directory"));
		EXPECT_STREQ(app->source, source.c_str());
		EXPECT_STREQ(app->workspace, workspace_path.c_str());
		ASSERT_NO_FATAL_FAILURE(render_frame());
		app->workspace_mode = GUI_WORKSPACE_CURRENT;
		open_modal(app, MODAL_WORKSPACE);
		publisher_gui_renderer_begin(&app->render);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
		EXPECT_TRUE(find_text("Source directory"));
		EXPECT_STREQ(app->source, source.c_str());
		EXPECT_STREQ(snapshot.repository, repository.c_str());
		struct nk_rect close = {};
		ASSERT_TRUE(find_text("Close", &close));
		EXPECT_LE(close.y + close.h, size[1]);
		ASSERT_NO_FATAL_FAILURE(render_frame());
	}
}

TEST_F(GuiLaunchForm, WorkspaceButtonShowsChooserWithoutActiveWorkspace)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->snapshot = nullptr;
	app->workspace_mode = GUI_WORKSPACE_CHOOSE;
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(click_text("Workspace..."));
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_TRUE(find_text("Current workspace"));
	EXPECT_TRUE(find_text("Open or create"));
	EXPECT_TRUE(find_text("Open or create workspace"));
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiLaunchForm, UnifiedCurrentViewExplainsWhyItNeedsAWorkspace)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->snapshot = nullptr;
	app->workspace_mode = GUI_WORKSPACE_CHOOSE;
	open_modal(app, MODAL_WORKSPACE);
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(click_text("Current workspace"));
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(find_text("Open or create a workspace "
		"to edit its settings."));
	EXPECT_FALSE(find_text("Active workspace"));
}

TEST_F(GuiLaunchForm, EmptyWorkspaceCreateExplainsTheRequiredSource)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->snapshot = nullptr;
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	open_modal(app, MODAL_WORKSPACE);
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(click_text("Open or create workspace", true));
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_STREQ(app->source, "");
	EXPECT_STREQ(app->workspace, "");
	ASSERT_NO_FATAL_FAILURE(render_frame());
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_TRUE(find_text("Choose a source directory."));
	struct nk_rect create = {};
	ASSERT_TRUE(find_text("Open or create workspace", &create, true));
	EXPECT_LT(create.y + create.h, 540);
	ASSERT_NO_FATAL_FAILURE(render_frame());
}

TEST_F(GuiLaunchForm, MissingWorkspaceErrorStaysVisibleUntilCorrectionSucceeds)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	std::string source = (root / "source").generic_u8string();
	std::filesystem::create_directories(source);
	std::string missing = (root / "missing-workspace").u8string();
	std::string preferences = (root / "settings/session.json").u8string();
	std::filesystem::create_directories(root / "settings");
	ASSERT_NO_FATAL_FAILURE(saved_session(preferences, source, missing));
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	restore_workspace(app, preferences.c_str());
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_error.status, PUBLISHER_NOT_FOUND);
	EXPECT_STREQ(app->workspace, missing.c_str());
	EXPECT_STREQ(app->source, source.c_str());
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_TRUE(find_text("Could not open or create workspace"));
	EXPECT_TRUE(find_text("Source directory"));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	SDL_strlcpy(app->workspace, workspace_path.c_str(),
		sizeof(app->workspace));
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_TRUE(find_text("Could not open or create workspace"));
	ASSERT_NO_FATAL_FAILURE(click_text("Open or create workspace", true));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_NE(app->snapshot, nullptr);
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(app->workspace_error.status, PUBLISHER_OK);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_STREQ(app->snapshot->workspace, workspace_path.c_str());
	EXPECT_STREQ(app->snapshot->source, source.c_str());
}

TEST_F(GuiLaunchForm, CurrentWorkspaceSourceFailureRetainsPathForCorrection)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	std::string source = (root / "source").generic_u8string();
	std::filesystem::create_directories(source);
	std::string preferences = (root / "settings/session.json").u8string();
	ASSERT_NO_FATAL_FAILURE(startup_controller(preferences));
	gui_request request = {};
	request.command = GUI_OPEN;
	request.source = source.c_str();
	request.path = workspace_path.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	app->workspace_mode = GUI_WORKSPACE_CURRENT;
	open_modal(app, MODAL_WORKSPACE);
	std::string missing = (root / "missing-source").u8string();
	SDL_strlcpy(app->source, missing.c_str(), sizeof(app->source));
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(click_text("Use source directory"));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CURRENT);
	EXPECT_EQ(app->workspace_error.status, PUBLISHER_NOT_FOUND);
	EXPECT_STREQ(app->source, missing.c_str());
	EXPECT_STREQ(app->snapshot->source, source.c_str());
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_TRUE(find_text("Could not change source directory"));
	ASSERT_NO_FATAL_FAILURE(render_frame());
	SDL_strlcpy(app->source, source.c_str(), sizeof(app->source));
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(click_text("Use source directory"));
	ASSERT_NO_FATAL_FAILURE(finish_operation());
	EXPECT_EQ(app->workspace_error.status, PUBLISHER_OK);
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_STREQ(app->snapshot->workspace, workspace_path.c_str());
}
