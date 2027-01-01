#include "../../gui/main.cpp"
#include "frame_support.hpp"
#include "../support.hpp"
#include "../fingerprint_support.hpp"

#include <gtest/gtest.h>
#include <algorithm>
#include <vector>

class GuiRepositoryUi : public testing::Test
{
protected:
	void SetUp() override
	{
		app = (gui_app *)calloc(1, sizeof(*app));
		ASSERT_NE(app, nullptr);
		app->editor_target = app->editor_cursor = -1;
		app->draft_all = 1;
		publisher_error error = {};
		ASSERT_EQ(gui_controller_create(&app->controller, &error),
			PUBLISHER_OK) << error.message;
		source = (temporary.path / "game").u8string();
		workspace = (temporary.path / "workspace").generic_u8string();
		publisher_test::write(temporary.path / "game/one.bin", "first");
		publisher_test::write(temporary.path / "game/two.bin",
			"second");
		publisher_workspace *opened = nullptr;
		ASSERT_EQ(publisher_workspace_init(workspace.c_str(), nullptr,
			nullptr, nullptr, &opened, &error), PUBLISHER_OK)
			<< error.message;
		publisher_workspace_close(&opened);
		gui_request request = {};
		request.command = GUI_OPEN;
		request.source = source.c_str();
		request.path = workspace.c_str();
		ASSERT_NO_FATAL_FAILURE(run(request));
		const gui_add_request additions[] = {
			{"one.bin",
			 PUBLISHER_COMPRESSION_AUTO},
			{"two.bin",
			 PUBLISHER_COMPRESSION_AUTO}
		};
		request = {};
		request.command = GUI_ADD;
		request.additions = additions;
		request.addition_count = 2;
		ASSERT_NO_FATAL_FAILURE(run(request));
		first = app->snapshot->captures[0].version;
		publisher_test::write(temporary.path / "game/one.bin", "newer");
		request.addition_count = 1;
		ASSERT_NO_FATAL_FAILURE(run(request));
		latest = app->snapshot->captures[2].version;
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
		ASSERT_TRUE(publisher_gui_renderer_open(&app->render));
	}

	void TearDown() override
	{
		if (!app)
			return;
		gui_controller_free(&app->controller);
		gui_snapshot_free(&app->snapshot);
		gui_release_inspector_clear(&app->release_inspector);
		gui_channel_display_clear(app);
		arguments_clear(app);
		picker_clear(app);
		gui_keys_clear(&app->repository_expanded);
		gui_additions_clear(&app->pending_files);
		table_clear(&app->added_table);
		table_clear(&app->draft_table);
		table_clear(&app->releases_table);
		table_clear(&app->channels_table);
		gui_review_clear(&app->review);
		gui_publish_review_clear(app);
		gui_draft_ui_clear(app);
		gui_activity_clear(&app->activity);
		free(app->inspector_key);
		publisher_gui_renderer_close(&app->render);
		free(app);
	}

	void run(const gui_request &request)
	{
		ASSERT_TRUE(submit(app, &request));
		finish();
	}

	void finish()
	{
		ASSERT_NO_FATAL_FAILURE(finish_ui());
	}

	void frame()
	{
		publisher_gui_renderer_begin(&app->render);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	}

	void finish_review()
	{
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(5);
		while (app->busy &&
			std::chrono::steady_clock::now() < deadline) {
			poll_controller(app);
			SDL_Delay(1);
		}
		ASSERT_FALSE(app->busy);
		ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
			<< app->snapshot->error.message;
	}

	bool find_text(const char *value, struct nk_rect *bounds = nullptr,
		bool last = false)
	{
		bool found = false;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			std::string drawn(text->string, (size_t)text->length);
			if (drawn == value) {
				if (bounds)
					*bounds = nk_rect(text->x, text->y,
						text->w, text->h);
				if (!last)
					return true;
				found = true;
			}
		}
		return found;
	}

	bool inline_action(const char *row, size_t from_right,
		struct nk_rect *bounds)
	{
		struct nk_rect name = {};
		if (!find_text(row, &name))
			return false;
		return inline_action(name, from_right, bounds);
	}

	bool inline_action(const struct nk_rect &name, size_t from_right,
		struct nk_rect *bounds)
	{
		std::vector<struct nk_rect> buttons;
		const struct nk_command *command = nullptr;
		float center = name.y + name.h / 2;
		float unit = row_height(app);
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_RECT_FILLED)
				continue;
			const auto *rect =
				(const struct nk_command_rect_filled *)command;
			if (rect->x <= name.x || center < rect->y ||
				center >= rect->y + rect->h ||
				rect->h < unit - 4 ||
				rect->h > unit + 2 || rect->w + 2 < rect->h ||
				rect->w > rect->h + 2)
				continue;
			float x = rect->x + rect->w / 2.0f;
			bool duplicate = false;
			for (const auto &button : buttons) {
				float other = button.x + button.w / 2;
				if (x > other - 2 && x < other + 2)
					duplicate = true;
			}
			if (!duplicate)
				buttons.push_back(nk_rect(rect->x, rect->y,
					rect->w, rect->h));
		}
		std::sort(buttons.begin(), buttons.end(),
			[](const struct nk_rect &a, const struct nk_rect &b) {
				return a.x > b.x;
			});
		if (from_right >= buttons.size())
			return false;
		*bounds = buttons[from_right];
		return true;
	}

	void click_inline(const char *row, size_t from_right = 0)
	{
		struct nk_rect bounds = {};
		ASSERT_TRUE(inline_action(row, from_right, &bounds)) << row;
		ASSERT_NO_FATAL_FAILURE(click_bounds(bounds));
	}

	void click(const char *value, bool last = false)
	{
		struct nk_rect bounds = {};
		ASSERT_TRUE(find_text(value, &bounds, last)) << value;
		ASSERT_NO_FATAL_FAILURE(click_bounds(bounds));
	}

	void click_bounds(const struct nk_rect &bounds)
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
			SDL_EVENT_MOUSE_BUTTON_UP}) {
			publisher_gui_renderer_begin(&app->render);
			float x = bounds.x + bounds.w / 2;
			float y = bounds.y + bounds.h / 2;
			ASSERT_TRUE(SDL_RenderCoordinatesToWindow(
				app->render.renderer, x, y, &x, &y));
			SDL_Event motion = {};
			motion.type = SDL_EVENT_MOUSE_MOTION;
			motion.motion.x = x;
			motion.motion.y = y;
			publisher_gui_renderer_event(&app->render, &motion);
			SDL_Event event = {};
			event.type = type;
			event.button.button = SDL_BUTTON_LEFT;
			event.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
			event.button.x = x;
			event.button.y = y;
			publisher_gui_renderer_event(&app->render, &event);
			publisher_gui_renderer_end(&app->render);
			draw_test_frame(app);
			if (type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
				bool rendered = publisher_gui_renderer_draw(
					&app->render);
				ASSERT_TRUE(rendered);
			}
		}
	}

	void hover_inline(const char *row, size_t from_right = 0)
	{
		struct nk_rect bounds = {};
		ASSERT_TRUE(inline_action(row, from_right, &bounds)) << row;
		ASSERT_NO_FATAL_FAILURE(hover_bounds(bounds));
	}

	void hover_bounds(const struct nk_rect &bounds)
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		float x = bounds.x + bounds.w / 2;
		float y = bounds.y + bounds.h / 2;
		ASSERT_TRUE(SDL_RenderCoordinatesToWindow(app->render.renderer,
			x, y, &x, &y));
		SDL_Event event = {};
		event.type = SDL_EVENT_MOUSE_MOTION;
		event.motion.x = x;
		event.motion.y = y;
		publisher_gui_renderer_event(&app->render, &event);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	}

	void stage_fixture_files(publisher_file_kind kind = PUBLISHER_AUTO)
	{
		if (kind == PUBLISHER_AUTO)
			open_file_picker(app);
		else
			open_destination_picker(app, kind, nullptr);
		ASSERT_EQ(gui_keys_add(&app->picker_table.selected, "one.bin"),
			PUBLISHER_OK);
		ASSERT_EQ(gui_keys_add(&app->picker_table.selected, "two.bin"),
			PUBLISHER_OK);
	}

	void external_asset(const char *name, const char *archive)
	{
		auto version = publisher_test::empty_fingerprint(name);
		gui_request request = {};
		request.command = GUI_SELECT;
		request.name = name;
		request.version = version.c_str();
		request.kind = PUBLISHER_ASSET;
		request.archive = archive;
		ASSERT_NO_FATAL_FAILURE(run(request));
	}

	void inspect_header(const publisher_header_recipe &recipe,
		const std::string &bytes)
	{
		auto path = temporary.path / "game/header.bin";
		publisher_test::write(path, bytes);
		publisher_version *captured = nullptr;
		publisher_error error = {};
		ASSERT_EQ(publisher_capture_version(app->snapshot->repository,
			path.u8string().c_str(), "header.bin",
			&recipe, PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr,
			&captured, &error), PUBLISHER_OK) << error.message;
		std::string version = publisher_version_info(captured)->version;
		publisher_version_free(&captured);
		gui_request request = {};
		request.command = GUI_VERSION;
		request.name = "header.bin";
		request.version = version.c_str();
		ASSERT_NO_FATAL_FAILURE(run(request));
		free(app->added_table.focus);
		app->added_table.focus = SDL_strdup("header.bin");
		app->inspector_region = REGION_ADDED;
		open_modal(app, MODAL_DETAILS);
		frame();
	}

	void settle()
	{
		for (int i = 0; i < 4; ++i) {
			ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
			frame();
			auto deadline = std::chrono::steady_clock::now() +
				std::chrono::seconds(5);
			while (app->busy &&
				std::chrono::steady_clock::now() < deadline) {
				poll_controller(app);
				SDL_Delay(1);
			}
			ASSERT_FALSE(app->busy);
		}
	}

	void finish_ui(publisher_status expected = PUBLISHER_OK)
	{
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(5);
		while (app->busy &&
			std::chrono::steady_clock::now() < deadline) {
			poll_controller(app);
			SDL_Delay(1);
		}
		ASSERT_FALSE(app->busy);
		ASSERT_EQ(app->snapshot->status, expected)
			<< app->snapshot->error.message;
	}

	const char *channel_target(const char *name)
	{
		const auto *items = publisher_channels_data(
			app->snapshot->channels);
		for (size_t i = 0; i < publisher_channels_count(
			app->snapshot->channels); ++i)
			if (!strcmp(items[i].name, name))
				return items[i].release;
		return nullptr;
	}

	const publisher_channel_display *channel_display(const char *name)
	{
		const auto *channels = app->snapshot->channels;
		const auto *items = publisher_channels_data(channels);
		for (size_t i = 0; i < publisher_channels_count(channels); ++i)
			if (!strcmp(items[i].name, name))
				return publisher_channels_display(channels, i);
		return nullptr;
	}

	void display_field(size_t index, gui_display_mode mode,
		const char *value, const char *seconds = "")
	{
		auto &field = app->channel_display[index];
		field.mode = mode;
		nk_str_clear(&field.value.string);
		nk_str_clear(&field.refresh.string);
		if (*value)
			nk_str_append_text_char(&field.value.string, value,
				(int)strlen(value));
		if (*seconds)
			nk_str_append_text_char(&field.refresh.string, seconds,
				(int)strlen(seconds));
	}

	static std::string display_text(const struct nk_text_edit &editor)
	{
		int length = nk_str_len_char(&editor.string);
		return length ? std::string(nk_str_get_const(&editor.string),
			length) : std::string{};
	}

	void open_channel_display(const char *channel)
	{
		focus_channel(channel);
		ASSERT_NO_FATAL_FAILURE(settle());
		ASSERT_NO_FATAL_FAILURE(click("Edit display..."));
		ASSERT_EQ(app->modal, MODAL_CHANNEL_DISPLAY);
		ASSERT_TRUE(app->channel_display_ready);
		ASSERT_NO_FATAL_FAILURE(settle());
	}

	void channel_fixture()
	{
		ASSERT_NO_FATAL_FAILURE(select_exact(first));
		ASSERT_NO_FATAL_FAILURE(publish("alpha"));
		ASSERT_NO_FATAL_FAILURE(select_exact(latest));
		ASSERT_NO_FATAL_FAILURE(publish("beta"));
		const char *arguments[] = {"--safe", "client.cfg"};
		gui_request request = {};
		request.command = GUI_LAUNCH;
		request.name = "one.bin";
		request.items = arguments;
		request.count = 2;
		ASSERT_NO_FATAL_FAILURE(run(request));
		app->tab = GUI_TAB_PUBLISHED;
	}

	void focus_release(const char *name)
	{
		if (name) {
			ASSERT_TRUE(gui_release_select(app, name));
			return;
		}
		free(app->releases_table.focus);
		app->releases_table.focus = nullptr;
		gui_release_inspector_clear(&app->release_inspector);
	}

	void focus_channel(const char *name)
	{
		free(app->channels_table.focus);
		app->channels_table.focus = name ? SDL_strdup(name) : nullptr;
	}

	bool channel_release_cell(const char *channel, struct nk_rect *bounds)
	{
		struct nk_rect name = {};
		if (!find_text(channel, &name))
			return false;
		bool found = false;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			if (!text->length || text->x <= name.x ||
				text->y < name.y - name.h / 2 ||
				text->y > name.y + name.h / 2 ||
				(found && text->x >= bounds->x))
				continue;
			*bounds = nk_rect(text->x, text->y, text->w, text->h);
			found = true;
		}
		return found;
	}

	void open_channel_release(const char *channel)
	{
		struct nk_rect cell = {};
		ASSERT_TRUE(channel_release_cell(channel, &cell)) << channel;
		ASSERT_NO_FATAL_FAILURE(click_bounds(cell));
	}

	void assign_channel_release(const char *channel, const char *release)
	{
		ASSERT_NO_FATAL_FAILURE(open_channel_release(channel));
		ASSERT_NO_FATAL_FAILURE(click(release, true));
	}

	void choose(const char *before, const char *after)
	{
		ASSERT_NO_FATAL_FAILURE(click(before, true));
		ASSERT_NO_FATAL_FAILURE(click(after, true));
		ASSERT_NO_FATAL_FAILURE(settle());
	}

	bool readable_text(const std::string &value,
		const char *after = nullptr)
	{
		size_t offset = 0;
		bool ready = !after;
		const struct nk_user_font *font =
			app->render.context.style.font;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			size_t size = (size_t)text->length;
			if (!ready) {
				ready = size == strlen(after) &&
					!memcmp(text->string, after, size);
				continue;
			}
			if (size == value.size() &&
				!value.compare(0, size, text->string, size)) {
				float width = font->width(font->userdata,
					font->height, text->string,
					text->length);
				if (width <= text->w + 1)
					return true;
			}
			if (!size)
				continue;
			if (size > value.size() - offset ||
				value.compare(offset, size, text->string, size))
				offset = 0;
			if (size > value.size() - offset ||
				value.compare(offset, size, text->string, size))
				continue;
			float width = font->width(font->userdata, font->height,
				text->string, text->length);
			if (width > text->w + 1) {
				offset = 0;
				continue;
			}
			offset += size;
			if (offset == value.size())
				return true;
		}
		return false;
	}

	std::string release_field(gui_release_line_kind kind, size_t index)
	{
		std::string value;
		const auto &state = app->release_inspector;
		for (size_t i = 0; i < state.count; ++i)
			if (state.lines[i].kind == kind &&
				state.lines[i].index == index)
				value += state.lines[i].text;
		return value;
	}

	bool release_text(const char *value, struct nk_rect *bounds)
	{
		struct nk_rect clip = {};
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type == NK_COMMAND_SCISSOR) {
				const auto *scissor = (const
					struct nk_command_scissor *)command;
				clip = nk_rect(scissor->x, scissor->y,
					scissor->w, scissor->h);
				continue;
			}
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			float center = text->y + text->h / 2.0f;
			float half = row_height(app) / 2;
			if ((size_t)text->length != strlen(value) ||
				memcmp(text->string, value, strlen(value)) ||
				center - half < clip.y ||
				center + half > clip.y + clip.h)
				continue;
			*bounds = nk_rect(text->x, text->y, text->w, text->h);
			return true;
		}
		return false;
	}

	void release_line_bounds(gui_release_line_kind kind, size_t index,
		struct nk_rect *bounds)
	{
		const auto &state = app->release_inspector;
		for (size_t i = 0; i < state.count; ++i) {
			const auto &line = state.lines[i];
			if (line.kind == kind && line.index == index &&
				release_text(line.text, bounds))
				return;
		}
		FAIL() << "Release field is outside the visible rows";
	}

	void scroll_bounds(const struct nk_rect &bounds, float delta)
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		float x = bounds.x + bounds.w / 2;
		float y = bounds.y + bounds.h / 2;
		ASSERT_TRUE(SDL_RenderCoordinatesToWindow(app->render.renderer,
			x, y, &x, &y));
		SDL_Event motion = {};
		motion.type = SDL_EVENT_MOUSE_MOTION;
		motion.motion.x = x;
		motion.motion.y = y;
		publisher_gui_renderer_event(&app->render, &motion);
		SDL_Event wheel = {};
		wheel.type = SDL_EVENT_MOUSE_WHEEL;
		wheel.wheel.y = delta;
		publisher_gui_renderer_event(&app->render, &wheel);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
		ASSERT_NO_FATAL_FAILURE(settle());
	}

	void copy_release_field(gui_release_line_kind kind, size_t index,
		const char *expected)
	{
		ASSERT_NO_FATAL_FAILURE(reveal_release_field(kind, index));
		struct nk_rect text = {};
		ASSERT_NO_FATAL_FAILURE(
			release_line_bounds(kind, index, &text));
		const auto &state = app->release_inspector;
		for (size_t i = 0; i < state.count; ++i) {
			const auto &line = state.lines[i];
			if (line.kind != kind || line.index != index ||
				!release_text(line.text, &text))
				continue;
			struct nk_rect button = {};
			ASSERT_TRUE(inline_action(text, 0, &button));
			ASSERT_NO_FATAL_FAILURE(click_bounds(button));
			char *copied = SDL_GetClipboardText();
			ASSERT_NE(copied, nullptr);
			EXPECT_STREQ(copied, expected);
			SDL_free(copied);
			return;
		}
	}

	void reveal_release_field(gui_release_line_kind kind, size_t index)
	{
		for (int attempt = 0; attempt < 128; ++attempt) {
			struct nk_rect anchor = {};
			bool visible = false;
			const auto &state = app->release_inspector;
			for (size_t i = 0; i < state.count; ++i) {
				const auto &line = state.lines[i];
				struct nk_rect bounds = {};
				if (!release_text(line.text, &bounds))
					continue;
				if (line.kind == kind && line.index == index)
					return;
				anchor = bounds;
				visible = true;
			}
			ASSERT_TRUE(visible)
				<< "Release contents must be visible";
			ASSERT_NO_FATAL_FAILURE(scroll_bounds(anchor, -2));
		}
		FAIL() << "Release field was not reachable by scrolling";
	}

	void select_exact(const std::string &version)
	{
		gui_request request = {};
		request.command = GUI_SELECT;
		request.name = "one.bin";
		request.version = version.c_str();
		request.kind = PUBLISHER_LOOSE;
		ASSERT_NO_FATAL_FAILURE(run(request));
	}

	void publish(const char *name)
	{
		gui_request request = {};
		request.command = GUI_COMMIT;
		request.name = name;
		ASSERT_NO_FATAL_FAILURE(run(request));
	}

	publisher_test::TemporaryDirectory temporary;
	gui_app *app = nullptr;
	std::string source;
	std::string workspace;
	std::string first;
	std::string latest;
};

TEST_F(GuiRepositoryUi, RepositoryGroupsPersistentVersionsWithoutDraftActions)
{
	frame();
	EXPECT_EQ(app->added_table.count, 2u);
	EXPECT_TRUE(find_text("one.bin"));
	EXPECT_TRUE(find_text("two.bin"));
	EXPECT_FALSE(find_text("Clear selection"));
	EXPECT_FALSE(find_text("Select versions for current draft"));
	app->focus_region = REGION_ADDED;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_A;
	key.mod = SDL_KMOD_CTRL;
	gui_ui_key(app, &key);
	EXPECT_EQ(app->added_table.selected.count, 0u);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
}

TEST_F(GuiRepositoryUi, PackedHistoryAndPickerFollowExactVersionAvailability)
{
	const gui_add_request addition = {"one.bin",
		PUBLISHER_COMPRESSION_AUTO};
	gui_request request = {};
	request.command = GUI_REPOSITORY_CREATE;
	request.name = "packed";
	request.additions = &addition;
	request.addition_count = 1;
	ASSERT_NO_FATAL_FAILURE(run(request));

	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	frame();
	EXPECT_TRUE(find_text("Pack pending versions"));
	EXPECT_TRUE(find_text("Consolidate"));
	open_file_picker(app);
	frame();
	EXPECT_EQ(app->picker_table.count, 0u);
	app->modal = MODAL_NONE;

	open_pack_review(app, PX_PACK_SEAL);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->pack_result.versions_added, 1u);
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Pack versions"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->snapshot->pending_pack_count, 0u);

	publisher_test::write(temporary.path / "game/one.bin", "new patch");
	request = {};
	request.command = GUI_ADD;
	request.additions = &addition;
	request.addition_count = 1;
	ASSERT_NO_FATAL_FAILURE(run(request));
	std::string patch = app->snapshot->captures[
		app->snapshot->capture_count - 1].version;
	request = {};
	request.command = GUI_PACK_REPOSITORY;
	request.pack_action = PX_PACK_SEAL;
	ASSERT_NO_FATAL_FAILURE(run(request));
	std::string revision = app->snapshot->pack_result.revision;
	request.pack_apply = true;
	request.review_token = revision.c_str();
	ASSERT_NO_FATAL_FAILURE(run(request));
	request.pack_action = PX_PACK_RETIRE;
	request.review_token = nullptr;
	request.version = patch.c_str();
	ASSERT_NO_FATAL_FAILURE(run(request));

	ASSERT_EQ(gui_keys_add(&app->repository_expanded, "one.bin"),
		PUBLISHER_OK);
	frame();
	bool retired = false;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *entry = (const struct nk_command_text *)command;
		std::string text(entry->string, (size_t)entry->length);
		if (text.find("Retired  ") == 0) {
			retired = true;
			EXPECT_GT(entry->foreground.r, entry->foreground.g);
		}
	}
	EXPECT_TRUE(retired);
	request = {};
	request.command = GUI_VERSION;
	request.name = "one.bin";
	request.version = patch.c_str();
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_NE(app->snapshot->inspected_version, nullptr);

	open_file_picker(app);
	ASSERT_EQ(gui_keys_add(&app->picker_table.selected, "one.bin"),
		PUBLISHER_OK);
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_STREQ(publisher_selections_data(app->snapshot->selections)
		[0].version, latest.c_str());

	open_pack_review(app, PX_PACK_CONSOLIDATE);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->pack_result.layers_removed, 1u);
	EXPECT_EQ(app->snapshot->pack_result.layers_written, 0u);
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Apply consolidation"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->modal, MODAL_NONE);

	open_pack_review(app, PX_PACK_RESTORE, patch.c_str());
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Restore version"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(app->snapshot->pack_result.restore_pending);
	EXPECT_EQ(app->snapshot->pending_pack_count, 1u);
}

TEST_F(GuiRepositoryUi, PackedReviewRejectsAnInterveningCapture)
{
	const gui_add_request additions[] = {
		{"one.bin", PUBLISHER_COMPRESSION_AUTO},
		{"two.bin", PUBLISHER_COMPRESSION_AUTO}
	};
	gui_request request = {};
	request.command = GUI_REPOSITORY_CREATE;
	request.name = "packed";
	request.additions = additions;
	request.addition_count = 1;
	ASSERT_NO_FATAL_FAILURE(run(request));

	open_pack_review(app, PX_PACK_SEAL);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	ASSERT_EQ(app->modal, MODAL_PACK_REPOSITORY);
	ASSERT_TRUE(app->pack_review_ready);
	publisher_version *added = nullptr;
	publisher_error error = {};
	std::string path = (temporary.path / "game/two.bin").u8string();
	ASSERT_EQ(publisher_capture_version(app->snapshot->repository,
		path.c_str(), additions[1].source, nullptr,
		additions[1].compression, nullptr, nullptr, &added, &error),
		PUBLISHER_OK) << error.message;
	publisher_version_free(&added);

	frame();
	ASSERT_NO_FATAL_FAILURE(click("Pack versions"));
	ASSERT_NO_FATAL_FAILURE(finish_ui(PUBLISHER_CONFLICT));
	EXPECT_EQ(app->modal, MODAL_PACK_REPOSITORY);
	EXPECT_EQ(app->pack_error.status, PUBLISHER_CONFLICT);
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Review again"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->pack_result.versions_added, 2u);
	EXPECT_EQ(app->snapshot->pending_pack_count, 2u);
}

TEST_F(GuiRepositoryUi, FrozenReviewShowsFullChangesAndOnePublishAction)
{
	ASSERT_NO_FATAL_FAILURE(select_exact(first));
	ASSERT_NO_FATAL_FAILURE(publish("baseline"));
	ASSERT_NO_FATAL_FAILURE(select_exact(latest));
	SDL_strlcpy(app->release_name, "reviewed", sizeof(app->release_name));
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		open_modal(app, MODAL_REVIEW);
		ASSERT_NO_FATAL_FAILURE(finish_review());
		app->review_page = 0;
		ASSERT_NO_FATAL_FAILURE(settle());
		EXPECT_TRUE(find_text("Before"));
		EXPECT_TRUE(find_text("After"));
		EXPECT_TRUE(readable_text(first));
		EXPECT_TRUE(readable_text(latest));
		EXPECT_TRUE(find_text("Verify and publish"));
		EXPECT_FALSE(find_text("Preview release"));
		EXPECT_FALSE(app->busy);
	}
	ASSERT_NO_FATAL_FAILURE(click("Verify and publish"));
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_PUBLISH);
	ASSERT_NO_FATAL_FAILURE(finish_review());
}

TEST_F(GuiRepositoryUi, PublishedListsShowFullTargetsAndNamedActions)
{
	ASSERT_NO_FATAL_FAILURE(select_exact(first));
	std::string release = "release-" + std::string(56, 'r');
	std::string channel = "stable-" + std::string(57, 's');
	ASSERT_NO_FATAL_FAILURE(publish(release.c_str()));
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = channel.c_str();
	request.release = release.c_str();
	ASSERT_NO_FATAL_FAILURE(run(request));
	app->tab = GUI_TAB_PUBLISHED;
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		ASSERT_NO_FATAL_FAILURE(settle());
		EXPECT_TRUE(find_text("Channels"));
		EXPECT_FALSE(find_text("Version"));
		EXPECT_FALSE(find_text("State"));
		EXPECT_TRUE(readable_text(release));
		EXPECT_TRUE(readable_text(release, "Channels"));
		EXPECT_TRUE(readable_text(channel));
		EXPECT_FALSE(find_text("Inspect release"));
		EXPECT_TRUE(find_text("Release contents"));
		EXPECT_TRUE(find_text("Verify content"));
		EXPECT_TRUE(find_text("Create channel..."));
		EXPECT_TRUE(find_text("Edit display..."));
		EXPECT_TRUE(find_text("Remove channel"));
		EXPECT_FALSE(find_text("Assign release..."));
		EXPECT_TRUE(find_text("Refresh"));
	}
	app->focus_region = REGION_RELEASES;
	app->editor_active = 0;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	ASSERT_STREQ(app->releases_table.focus, release.c_str());
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NE(app->release_inspector.manifest, nullptr);
	EXPECT_STREQ(publisher_release_info_get(
		app->release_inspector.manifest)->name, release.c_str());
	EXPECT_EQ(app->modal, MODAL_NONE);
	ASSERT_NO_FATAL_FAILURE(click("Verify content"));
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_VERIFY);
	EXPECT_STREQ(app->submitted.release, release.c_str());
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(settle());
	focus_channel(channel.c_str());
	ASSERT_NO_FATAL_FAILURE(settle());
	EXPECT_TRUE(find_text("Remove channel"));
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiRepositoryUi, InlineReleaseContentsWrapAndCopyExactIds)
{
	ASSERT_NO_FATAL_FAILURE(select_exact(first));
	ASSERT_NO_FATAL_FAILURE(publish("inspectable"));
	app->tab = GUI_TAB_PUBLISHED;
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		ASSERT_NO_FATAL_FAILURE(settle());
		EXPECT_TRUE(find_text("Release contents"));
		EXPECT_FALSE(find_text("Inspect release"));
		EXPECT_EQ(app->modal, MODAL_NONE);
		EXPECT_FALSE(find_text("one.bin"));
		EXPECT_EQ(release_field(GUI_RELEASE_LINE_DESTINATION, 0),
			"Loose file");
		EXPECT_EQ(release_field(GUI_RELEASE_LINE_VERSION, 0), first);
		const auto &state = app->release_inspector;
		const auto *font = app->render.context.style.font;
		for (size_t i = 0; i < state.count; ++i)
			EXPECT_LE(font->width(font->userdata, font->height,
				state.lines[i].text,
				(int)strlen(state.lines[i].text)),
				state.lines_width + 1);
		ASSERT_NO_FATAL_FAILURE(copy_release_field(
			GUI_RELEASE_LINE_VERSION, 0, first.c_str()));
		ASSERT_NO_FATAL_FAILURE(click("Copy full manifest JSON"));
		publisher_buffer *encoded = nullptr;
		publisher_error error = {};
		ASSERT_EQ(publisher_release_encode(publisher_release_info_get(
			state.manifest), &encoded, &error), PUBLISHER_OK)
			<< error.message;
		char *copied = SDL_GetClipboardText();
		ASSERT_NE(copied, nullptr);
		EXPECT_EQ(std::string(copied), std::string(
			(const char *)publisher_buffer_data(encoded),
			publisher_buffer_size(encoded)));
		SDL_free(copied);
		publisher_buffer_free(&encoded);
		ASSERT_NO_FATAL_FAILURE(settle());
	}
}

TEST_F(GuiRepositoryUi, InlineContentsPreserveLongPathsAndLiteralArguments)
{
	std::string name = "data/" + std::string(120, 'n') + "/asset.bin";
	std::string archive = "piggs/" + std::string(100, 'a') + ".hogg";
	ASSERT_NO_FATAL_FAILURE(external_asset(name.c_str(), archive.c_str()));
	ASSERT_NO_FATAL_FAILURE(select_exact(first));
	const char *arguments[] = {"", "two words", "\"quoted\"",
		"line\nbreak", u8"snowman ☃"};
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "one.bin";
	request.items = arguments;
	request.count = sizeof(arguments) / sizeof(*arguments);
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_NO_FATAL_FAILURE(publish("literal"));
	app->tab = GUI_TAB_PUBLISHED;
	app->activity_expanded = 1;
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		ASSERT_NO_FATAL_FAILURE(settle());
		struct nk_rect refresh = {};
		if (find_text("Refresh", &refresh))
			ASSERT_NO_FATAL_FAILURE(scroll_bounds(refresh, -1000));
		ASSERT_NO_FATAL_FAILURE(click("Files"));
		ASSERT_NO_FATAL_FAILURE(settle());
		EXPECT_FALSE(find_text(name.c_str()));
		EXPECT_EQ(release_field(GUI_RELEASE_LINE_DESTINATION, 0),
			archive);
		ASSERT_NO_FATAL_FAILURE(copy_release_field(
			GUI_RELEASE_LINE_DESTINATION, 0, archive.c_str()));
		ASSERT_NO_FATAL_FAILURE(click("Launch"));
		ASSERT_NO_FATAL_FAILURE(settle());
		EXPECT_EQ(release_field(GUI_RELEASE_LINE_ENTRYPOINT, 0),
			"one.bin");
		ASSERT_NO_FATAL_FAILURE(copy_release_field(
			GUI_RELEASE_LINE_ENTRYPOINT, 0, "one.bin"));
		for (size_t i = 0; i < request.count; ++i) {
			std::string shown = "[" + std::to_string(i + 1) + "] " +
				(*arguments[i] ? arguments[i] : "\"\" (empty)");
			char *display = publisher_gui_display_text(&app->render,
				shown.c_str());
			ASSERT_NE(display, nullptr);
			EXPECT_EQ(release_field(GUI_RELEASE_LINE_ARGUMENT, i),
				display);
			SDL_free(display);
			ASSERT_NO_FATAL_FAILURE(copy_release_field(
				GUI_RELEASE_LINE_ARGUMENT, i, arguments[i]));
		}
		EXPECT_EQ(app->modal, MODAL_NONE);
		EXPECT_FALSE(app->busy);
		EXPECT_TRUE(app->activity_expanded);
	}
}

TEST_F(GuiRepositoryUi, ChannelsCreateAndAssignExistingReleasesAtBothSizes)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	uint64_t revision = app->snapshot->draft_revision;
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		focus_release("alpha");
		SDL_strlcpy(app->channel_name, "stale",
			sizeof(app->channel_name));
		SDL_strlcpy(app->channel_release, "missing",
			sizeof(app->channel_release));
		ASSERT_NO_FATAL_FAILURE(settle());
		ASSERT_NO_FATAL_FAILURE(click("Create channel..."));
		EXPECT_TRUE(app->channel_create);
		EXPECT_STREQ(app->channel_name, "");
		EXPECT_STREQ(app->channel_release, "alpha");
		ASSERT_NO_FATAL_FAILURE(settle());
		EXPECT_TRUE(find_text("New channel name"));
		EXPECT_TRUE(find_text("Release"));
		EXPECT_TRUE(find_text("Create channel"));
		const char *channel = width == 760 ? "stable-small"
			: "stable-wide";
		SDL_strlcpy(app->channel_name, channel,
			sizeof(app->channel_name));
		ASSERT_NO_FATAL_FAILURE(choose("alpha", "beta"));
		ASSERT_NO_FATAL_FAILURE(click("Create channel", true));
		ASSERT_TRUE(app->busy);
		EXPECT_EQ(app->submitted.command, GUI_CHANNEL_DISPLAY);
		ASSERT_NO_FATAL_FAILURE(finish_ui());
		EXPECT_EQ(app->modal, MODAL_NONE);
		ASSERT_STREQ(channel_target(channel), "beta");
		EXPECT_STREQ(app->channels_table.focus, channel);
		EXPECT_EQ(app->focus_region, REGION_CHANNELS);
		EXPECT_EQ(app->tab, GUI_TAB_PUBLISHED);
		focus_channel(channel);
		focus_release("alpha");
		ASSERT_NO_FATAL_FAILURE(settle());
		ASSERT_NO_FATAL_FAILURE(assign_channel_release(channel,
			"alpha"));
		ASSERT_TRUE(app->busy);
		EXPECT_EQ(app->modal, MODAL_NONE);
		EXPECT_EQ(app->submitted.command, GUI_CHANNEL_SET);
		EXPECT_STREQ(app->submitted.name, channel);
		EXPECT_STREQ(app->submitted.release, "alpha");
		ASSERT_NO_FATAL_FAILURE(finish_ui());
		EXPECT_STREQ(channel_target(channel), "alpha");
		EXPECT_EQ(app->snapshot->draft_revision, revision);
		EXPECT_EQ(publisher_strings_count(app->snapshot->releases), 2u);
		ASSERT_EQ(publisher_selections_count(
			app->snapshot->selections), 1u);
		EXPECT_STREQ(publisher_selections_data(
			app->snapshot->selections)[0].version, latest.c_str());
		const auto *launch = publisher_launch_settings_info(
			app->snapshot->launch);
		ASSERT_NE(launch, nullptr);
		EXPECT_STREQ(launch->entrypoint, "one.bin");
		ASSERT_EQ(launch->run_argument_count, 2u);
		EXPECT_STREQ(launch->run_arguments[0], "--safe");
		EXPECT_STREQ(launch->run_arguments[1], "client.cfg");
	}
}

TEST_F(GuiRepositoryUi, ChannelDisplayCreateReopenUpdateAndClear)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 1180, 820));
	focus_release("alpha");
	const uint64_t revision = app->snapshot->draft_revision;
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Create channel..."));
	ASSERT_TRUE(app->channel_display_ready);
	SDL_strlcpy(app->channel_name, "stable", sizeof(app->channel_name));
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Text"));
	ASSERT_EQ(app->channel_display[0].mode, GUI_DISPLAY_TEXT);
	display_field(0, GUI_DISPLAY_TEXT, "Stable");
	display_field(1, GUI_DISPLAY_URL, "https://example.invalid/info.txt");
	display_field(2, GUI_DISPLAY_URL, "https://example.invalid/icon.png",
		"0");
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Create channel", true));
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_CHANNEL_DISPLAY);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	ASSERT_STREQ(channel_target("stable"), "alpha");

	ASSERT_NO_FATAL_FAILURE(open_channel_display("stable"));
	EXPECT_EQ(app->channel_display[0].mode, GUI_DISPLAY_TEXT);
	EXPECT_EQ(display_text(app->channel_display[0].value), "Stable");
	EXPECT_EQ(app->channel_display[1].mode, GUI_DISPLAY_URL);
	EXPECT_EQ(display_text(app->channel_display[1].value),
		"https://example.invalid/info.txt");
	EXPECT_TRUE(display_text(app->channel_display[1].refresh).empty());
	EXPECT_EQ(app->channel_display[2].mode, GUI_DISPLAY_URL);
	EXPECT_EQ(display_text(app->channel_display[2].refresh), "0");
	display_field(1, GUI_DISPLAY_TEXT, "First line\nSecond line");
	display_field(2, GUI_DISPLAY_URL, "https://example.invalid/icon.png",
		"45");
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Save display"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_STREQ(app->channels_table.focus, "stable");
	EXPECT_STREQ(channel_target("stable"), "alpha");
	const auto *saved = channel_display("stable");
	ASSERT_NE(saved, nullptr);
	EXPECT_STREQ(saved->name.text, "Stable");
	EXPECT_STREQ(saved->description.text, "First line\nSecond line");
	EXPECT_EQ(saved->icon.has_refresh_seconds, 1);
	EXPECT_EQ(saved->icon.refresh_seconds, 45u);

	ASSERT_NO_FATAL_FAILURE(open_channel_display("stable"));
	for (auto &field : app->channel_display)
		field.mode = GUI_DISPLAY_UNSET;
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Save display"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_EQ(channel_display("stable"), nullptr);
	EXPECT_STREQ(channel_target("stable"), "alpha");
	EXPECT_EQ(app->snapshot->draft_revision, revision);
}

TEST_F(GuiRepositoryUi, ChannelDescriptionScrollbarPreservesEditableText)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "stable";
	request.release = "alpha";
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_NO_FATAL_FAILURE(open_channel_display("stable"));

	std::string description = "First description line\n";
	for (int i = 0; i < 100; ++i)
		description += "Another line\n";
	description += "Last description line";
	display_field(1, GUI_DISPLAY_TEXT, description.c_str());
	const struct nk_color rail_color = nk_rgb(13, 49, 82);
	const struct nk_color thumb_color = nk_rgb(212, 181, 93);
	auto &ctx = app->render.context;
	auto &scroll = ctx.style.scrollv;
	scroll.normal = scroll.hover = scroll.active =
		nk_style_item_color(rail_color);
	scroll.cursor_normal = scroll.cursor_hover = scroll.cursor_active =
		nk_style_item_color(thumb_color);
	ASSERT_NO_FATAL_FAILURE(settle());

	struct nk_rect first = {}, field = {};
	ASSERT_TRUE(find_text("First description line", &first));
	ASSERT_TRUE(find_text("Description", &field));
	EXPECT_FALSE(find_text("Last description line"));
	struct nk_rect rail = {}, thumb = {};
	const struct nk_command *command = nullptr;
	nk_foreach(command, &ctx) {
		if (command->type != NK_COMMAND_RECT_FILLED)
			continue;
		const auto *rect =
			(const struct nk_command_rect_filled *)command;
		if (rect->x <= first.x + first.w ||
			rect->y <= field.y || rect->y > first.y)
			continue;
		if (nk_color_u32(rect->color) == nk_color_u32(rail_color))
			rail = nk_rect(rect->x, rect->y, rect->w, rect->h);
		if (nk_color_u32(rect->color) == nk_color_u32(thumb_color))
			thumb = nk_rect(rect->x, rect->y, rect->w, rect->h);
	}
	ASSERT_GT(rail.h, 0);
	ASSERT_GE(thumb.h + 1, 24 * app->render.scale);
	ASSERT_NO_FATAL_FAILURE(click_bounds(first));
	ASSERT_TRUE(app->editor_active);

	auto pointer_frame = [&](float x, float y, nk_bool down) {
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		nk_input_motion(&ctx, (int)x, (int)y);
		nk_input_button(&ctx, NK_BUTTON_LEFT, (int)x, (int)y, down);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	};
	float x = thumb.x + thumb.w / 2;
	float bottom = rail.y + rail.h;
	ASSERT_NO_FATAL_FAILURE(pointer_frame(x, thumb.y + thumb.h * .75f,
		nk_true));
	ASSERT_NO_FATAL_FAILURE(pointer_frame(x, bottom, nk_true));
	ASSERT_NO_FATAL_FAILURE(pointer_frame(x, bottom, nk_false));
	EXPECT_TRUE(find_text("Last description line"));
	EXPECT_FALSE(find_text("First description line"));
	EXPECT_TRUE(app->editor_active);
	EXPECT_EQ(display_text(app->channel_display[1].value), description);

	ASSERT_NO_FATAL_FAILURE(click("Save display"));
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	const auto *saved = channel_display("stable");
	ASSERT_NE(saved, nullptr);
	EXPECT_STREQ(saved->description.text, description.c_str());
}

TEST_F(GuiRepositoryUi, ChannelDisplayInvalidRefreshPreservesEditorAndFile)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 1180, 820));
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "stable";
	request.release = "alpha";
	ASSERT_NO_FATAL_FAILURE(run(request));
	const auto path = std::filesystem::u8path(workspace) /
		"releases/channels/stable.json";
	const auto original = publisher_test::read(path);
	ASSERT_NO_FATAL_FAILURE(open_channel_display("stable"));
	display_field(0, GUI_DISPLAY_TEXT, "Edited title");
	display_field(2, GUI_DISPLAY_URL, "https://example.invalid/icon.png",
		"18446744073709551616");
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Save display"));
	if (app->busy)
		ASSERT_NO_FATAL_FAILURE(finish_ui(PUBLISHER_INVALID));
	EXPECT_EQ(app->modal, MODAL_CHANNEL_DISPLAY);
	EXPECT_EQ(app->channel_error.status, PUBLISHER_INVALID);
	EXPECT_EQ(display_text(app->channel_display[0].value), "Edited title");
	EXPECT_EQ(publisher_test::read(path), original);
	display_field(2, GUI_DISPLAY_URL, "https://example.invalid/icon.png",
		"15");
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Save display"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	const auto corrected = publisher_test::read(path);
	EXPECT_NE(corrected, original);
	ASSERT_NO_FATAL_FAILURE(open_channel_display("stable"));
	display_field(0, GUI_DISPLAY_TEXT, "Unsaved title");
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Cancel"));
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(publisher_test::read(path), corrected);
}

TEST_F(GuiRepositoryUi, ChannelChoiceChangesTargetAndRemovalKeepsOtherChannels)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "stable";
	request.release = "alpha";
	ASSERT_NO_FATAL_FAILURE(run(request));
	request.name = "preview";
	request.release = "beta";
	ASSERT_NO_FATAL_FAILURE(run(request));
	focus_release(nullptr);
	focus_channel("stable");
	ASSERT_NO_FATAL_FAILURE(settle());
	app->focus_region = REGION_CHANNELS;
	app->editor_active = 0;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_RETURN;
	gui_ui_key(app, &key);
	EXPECT_EQ(app->modal, MODAL_CHANNEL);
	ASSERT_NO_FATAL_FAILURE(settle());
	EXPECT_STREQ(app->channel_release, "alpha");
	ASSERT_NO_FATAL_FAILURE(choose("stable", "preview"));
	EXPECT_STREQ(app->channel_name, "preview");
	EXPECT_STREQ(app->channel_release, "beta");
	ASSERT_NO_FATAL_FAILURE(choose("beta", "alpha"));
	ASSERT_NO_FATAL_FAILURE(click("Assign release", true));
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_STREQ(channel_target("stable"), "alpha");
	EXPECT_STREQ(channel_target("preview"), "alpha");
	focus_channel("preview");
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Remove channel"));
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_CHANNEL_REMOVE);
	EXPECT_STREQ(app->submitted.name, "preview");
	EXPECT_EQ(app->modal, MODAL_NONE);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_EQ(channel_target("preview"), nullptr);
	EXPECT_STREQ(channel_target("stable"), "alpha");
	EXPECT_EQ(app->channels_table.focus, nullptr);
}

TEST_F(GuiRepositoryUi, EmptyPublishedTabStaysDisabledAndExplainsWhy)
{
	app->tab = GUI_TAB_PUBLISHED;
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		ASSERT_NO_FATAL_FAILURE(settle());
		EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
		ASSERT_NO_FATAL_FAILURE(click("Published releases"));
		EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
		EXPECT_TRUE(find_text("There are no published releases yet."));
		EXPECT_EQ(app->modal, MODAL_NONE);
		EXPECT_FALSE(app->busy);
	}
}

TEST_F(GuiRepositoryUi, ChannelCreationRejectsDuplicatesAndKeepsErrorsVisible)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "stable";
	request.release = "alpha";
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Create channel..."));
	SDL_strlcpy(app->channel_name, "stable", sizeof(app->channel_name));
	ASSERT_NO_FATAL_FAILURE(settle());
	EXPECT_TRUE(find_text("This channel already exists."));
	ASSERT_NO_FATAL_FAILURE(click("Create channel", true));
	EXPECT_FALSE(app->busy);
	EXPECT_STREQ(channel_target("stable"), "alpha");
	SDL_strlcpy(app->channel_name, "INVALID", sizeof(app->channel_name));
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Create channel", true));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish_ui(PUBLISHER_INVALID));
	EXPECT_EQ(app->modal, MODAL_CHANNEL);
	EXPECT_EQ(app->channel_error.status, PUBLISHER_INVALID);
	ASSERT_NO_FATAL_FAILURE(settle());
	EXPECT_TRUE(find_text("Could not update channel"));
	EXPECT_TRUE(readable_text(app->channel_error.message,
		"Could not update channel"));
	ASSERT_NO_FATAL_FAILURE(click("Copy error text"));
	char *copied = SDL_GetClipboardText();
	ASSERT_NE(copied, nullptr);
	EXPECT_STREQ(copied, app->channel_error.message);
	SDL_free(copied);
	ASSERT_NO_FATAL_FAILURE(click("Cancel"));
	SDL_strlcpy(app->channel_name, "stale", sizeof(app->channel_name));
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Create channel..."));
	EXPECT_STREQ(app->channel_name, "");
	EXPECT_EQ(app->channel_error.status, PUBLISHER_OK);
}

TEST_F(GuiRepositoryUi, ExplicitPickerChoicesDefaultToTheLatestVersion)
{
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files());
	EXPECT_EQ(app->modal, MODAL_REFERENCE);
	EXPECT_EQ(app->picker_table.selected.count, 2u);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
	select_added(app);
	EXPECT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.selection_count, 2u);
	EXPECT_EQ(app->modal, MODAL_NONE);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 2u);
	const auto *selected = publisher_selections_data(
		app->snapshot->selections);
	EXPECT_STREQ(selected[0].name, "one.bin");
	EXPECT_STREQ(selected[0].version, latest.c_str());
}

TEST_F(GuiRepositoryUi, PickerCanReplaceLatestWithAnOlderExactVersion)
{
	open_file_picker(app);
	ASSERT_EQ(gui_keys_add(&app->picker_table.selected, "one.bin"),
		PUBLISHER_OK);
	char *key = gui_version_key("one.bin", first.c_str());
	ASSERT_NE(key, nullptr);
	ASSERT_EQ(gui_keys_add(&app->picker_versions, key), PUBLISHER_OK);
	free(key);
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_STREQ(publisher_selections_data(app->snapshot->selections)
		[0].version, first.c_str());
}

TEST_F(GuiRepositoryUi, DraftGroupsLooseFilesWithoutFingerprintRows)
{
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files());
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	app->tab = GUI_TAB_DRAFT;
	frame();
	EXPECT_TRUE(find_text("Loose files"));
	EXPECT_TRUE(find_text("one.bin"));
	EXPECT_TRUE(find_text("two.bin"));
	EXPECT_FALSE(readable_text(latest));
	EXPECT_FALSE(readable_text(first));
	EXPECT_TRUE(find_text("Add HOGG..."));
}

TEST_F(GuiRepositoryUi, DraftAllRowsMarkChangesAndChangesOnlyShowsRemovals)
{
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files());
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "baseline";
	ASSERT_NO_FATAL_FAILURE(run(request));
	request = {};
	request.command = GUI_SELECT;
	request.name = "one.bin";
	request.version = first.c_str();
	request.kind = PUBLISHER_LOOSE;
	ASSERT_NO_FATAL_FAILURE(run(request));
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_EQ(app->draft_table.count, 2u);
	EXPECT_STREQ(app->draft_table.rows[0].detail, "Modified");
	EXPECT_STREQ(app->draft_table.rows[1].detail, "Unchanged");
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	request = {};
	request.command = GUI_REMOVE;
	request.name = "two.bin";
	ASSERT_NO_FATAL_FAILURE(run(request));
	app->draft_all = 0;
	frame();
	ASSERT_EQ(app->draft_table.count, 2u);
	EXPECT_STREQ(app->draft_table.rows[1].name, "two.bin");
	EXPECT_TRUE(app->draft_table.rows[1].removed);
}

TEST_F(GuiRepositoryUi, KnownManualFingerprintResolvesItsLogicalName)
{
	open_file_picker(app);
	app->picker_manual = 1;
	SDL_strlcpy(app->manual_version, first.c_str(),
		sizeof(app->manual_version));
	frame();
	EXPECT_TRUE(find_text("one.bin"));
	EXPECT_TRUE(find_text("Keep or use default"));
	EXPECT_FALSE(find_text("File name"));
	ASSERT_NO_FATAL_FAILURE(click("Add or replace file"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	const auto *selected = publisher_selections_data(
		app->snapshot->selections);
	EXPECT_STREQ(selected[0].name, "one.bin");
	EXPECT_EQ(selected[0].kind, PUBLISHER_ASSET);
	EXPECT_STREQ(selected[0].archive, "piggs/assets.hogg");
}

TEST_F(GuiRepositoryUi, UnknownFingerprintUsesExplicitOfflineNameAndKind)
{
	open_file_picker(app);
	app->picker_manual = 1;
	auto version = publisher_test::empty_fingerprint("external.bin");
	SDL_strlcpy(app->manual_version, version.c_str(),
		sizeof(app->manual_version));
	SDL_strlcpy(app->manual_name, "external.bin", sizeof(app->manual_name));
	app->manual_kind = PUBLISHER_LOOSE;
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Add or replace file"));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	const auto *selected = publisher_selections_data(
		app->snapshot->selections);
	EXPECT_STREQ(selected[0].name, "external.bin");
	EXPECT_STREQ(selected[0].version, version.c_str());
	EXPECT_EQ(selected[0].kind, PUBLISHER_LOOSE);
}

TEST_F(GuiRepositoryUi, ManualFingerprintRecognizesInheritedOfflineReference)
{
	auto version = publisher_test::empty_fingerprint("external.bin");
	gui_request request = {};
	request.command = GUI_SELECT;
	request.name = "external.bin";
	request.version = version.c_str();
	request.kind = PUBLISHER_ASSET;
	request.archive = "piggs/inherited.hogg";
	ASSERT_NO_FATAL_FAILURE(run(request));
	open_file_picker(app);
	app->picker_manual = 1;
	SDL_strlcpy(app->manual_version, version.c_str(),
		sizeof(app->manual_version));
	frame();
	EXPECT_TRUE(find_text("external.bin"));
	EXPECT_TRUE(find_text("Keep or use default"));
	EXPECT_FALSE(find_text("File name"));
	ASSERT_NO_FATAL_FAILURE(click("Add or replace file"));
	ASSERT_NO_FATAL_FAILURE(finish());
	const auto *selected = publisher_selections_data(
		app->snapshot->selections);
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_STREQ(selected[0].archive, "piggs/inherited.hogg");
}

TEST_F(GuiRepositoryUi, ExpandedVersionsShowFullFingerprintsAndCopy)
{
	ASSERT_EQ(gui_keys_add(&app->repository_expanded, "one.bin"),
		PUBLISHER_OK);
	frame();
	EXPECT_EQ(app->added_table.count, 8u);
	EXPECT_TRUE(find_text(first.substr(0, 64).c_str()));
	EXPECT_TRUE(find_text(first.substr(64).c_str()));
	EXPECT_TRUE(find_text(latest.substr(64).c_str()));
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	app->focus_region = REGION_ADDED;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Copy full version ID"));
	char *copied = SDL_GetClipboardText();
	ASSERT_NE(copied, nullptr);
	EXPECT_STREQ(copied, latest.c_str());
	SDL_free(copied);
}

TEST_F(GuiRepositoryUi, UnifiedWorkspaceCopiesCurrentPathsAndSwitchesViews)
{
	app->workspace_mode = GUI_WORKSPACE_CURRENT;
	open_modal(app, MODAL_WORKSPACE);
	frame();
	EXPECT_TRUE(find_text("Active workspace"));
	EXPECT_TRUE(find_text("File repository"));
	ASSERT_NO_FATAL_FAILURE(click("Copy full path"));
	char *copied = SDL_GetClipboardText();
	ASSERT_NE(copied, nullptr);
	EXPECT_STREQ(copied, workspace.c_str());
	SDL_free(copied);
	EXPECT_FALSE(find_text("Change workspace..."));
	EXPECT_TRUE(find_text("Manage repositories..."));
	ASSERT_NO_FATAL_FAILURE(click("Open or create"));
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_STREQ(app->workspace, workspace.c_str());
	ASSERT_NO_FATAL_FAILURE(click("Current workspace"));
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CURRENT);
	EXPECT_TRUE(find_text("Active workspace"));
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiRepositoryUi, RepositoryFocusPreservesPendingDraftPlacement)
{
	auto version = publisher_test::empty_fingerprint("external.bin");
	gui_request request = {};
	request.command = GUI_SELECT;
	request.name = "external.bin";
	request.version = version.c_str();
	request.kind = PUBLISHER_ASSET;
	ASSERT_NO_FATAL_FAILURE(run(request));
	app->tab = GUI_TAB_DRAFT;
	app->focus_region = REGION_DRAFT;
	app->inspector_region = REGION_DRAFT;
	frame();
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	SDL_strlcpy(app->selected_archive, "piggs/pending.hogg",
		sizeof(app->selected_archive));
	app->placement_dirty = 1;
	frame();
	ASSERT_NO_FATAL_FAILURE(click("File repository"));
	EXPECT_FALSE(find_text("Apply placement"));
	EXPECT_TRUE(app->placement_dirty);
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	gui_ui_key(app, &key);
	frame();
	EXPECT_FALSE(find_text("Apply placement"));
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_STREQ(app->selected_archive, "piggs/pending.hogg");
	ASSERT_NO_FATAL_FAILURE(click("Draft release"));
	EXPECT_TRUE(find_text("Apply placement"));
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_STREQ(app->selected_archive, "piggs/pending.hogg");
}

TEST_F(GuiRepositoryUi, VersionArrowsSkipFingerprintContinuationRows)
{
	ASSERT_EQ(gui_keys_add(&app->repository_expanded, "one.bin"),
		PUBLISHER_OK);
	frame();
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	app->added_table.focus = gui_version_key("one.bin", first.c_str());
	app->focus_region = REGION_ADDED;
	app->editor_active = 0;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_UP;
	gui_ui_key(app, &key);
	char *expected = gui_version_key("one.bin", latest.c_str());
	ASSERT_NE(expected, nullptr);
	EXPECT_STREQ(app->added_table.focus, expected);
	free(expected);
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	expected = gui_version_key("one.bin", first.c_str());
	ASSERT_NE(expected, nullptr);
	EXPECT_STREQ(app->added_table.focus, expected);
	free(expected);
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	EXPECT_STREQ(app->added_table.focus, "two.bin");
}

TEST_F(GuiRepositoryUi, MinimumPickerShowsCompleteFingerprintLines)
{
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files());
	ASSERT_EQ(gui_keys_add(&app->picker_expanded, "one.bin"),
		PUBLISHER_OK);
	frame();
	const struct nk_user_font *font = app->render.context.style.font;
	size_t lines = 0;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *text = (const struct nk_command_text *)command;
		if (text->length != 64)
			continue;
		float width = font->width(font->userdata, font->height,
			text->string, text->length);
		EXPECT_GE(text->w + 1, width);
		lines++;
	}
	EXPECT_GE(lines, 2u);
	EXPECT_TRUE(find_text("Apply selected files (2)"));
}

TEST_F(GuiRepositoryUi, ExpandedVersionRowsMatchTheirVirtualRowStride)
{
	ASSERT_EQ(gui_keys_add(&app->repository_expanded, "one.bin"),
		PUBLISHER_OK);
	frame();
	struct nk_rect first_half = {};
	struct nk_rect second_half = {};
	struct nk_rect group = {};
	struct nk_rect next_group = {};
	ASSERT_TRUE(find_text(latest.substr(0, 64).c_str(), &first_half));
	ASSERT_TRUE(find_text(latest.substr(64).c_str(), &second_half));
	ASSERT_TRUE(find_text("one.bin", &group));
	ASSERT_TRUE(find_text("two.bin", &next_group));
	float stride = row_height(app) +
		app->render.context.style.window.spacing.y;
	EXPECT_FLOAT_EQ(second_half.y - first_half.y, stride);
	EXPECT_FLOAT_EQ(next_group.y - group.y, stride * 7);
	std::vector<float> dates;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *text = (const struct nk_command_text *)command;
		if (text->length >= 12 &&
			!memcmp(text->string, "Last added: ", 12))
			dates.push_back(text->y);
	}
	ASSERT_EQ(dates.size(), 2u);
	EXPECT_FLOAT_EQ(dates[1] - dates[0], stride * 3);
}

TEST_F(GuiRepositoryUi, VisibleKeyboardFocusKeepsRepositoryScrollPosition)
{
	ASSERT_EQ(gui_keys_add(&app->repository_expanded, "one.bin"),
		PUBLISHER_OK);
	frame();
	struct nk_rect before = {};
	ASSERT_TRUE(find_text("one.bin", &before));
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	app->focus_region = REGION_ADDED;
	app->added_table.focus = SDL_strdup("one.bin");
	app->editor_active = 0;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	frame();
	struct nk_rect after = {};
	ASSERT_TRUE(find_text("one.bin", &after));
	EXPECT_FLOAT_EQ(after.y, before.y);
}

TEST_F(GuiRepositoryUi, ManyExpandedVersionsScrollToTheActualLastRows)
{
	const gui_add_request addition = {"one.bin",
		PUBLISHER_COMPRESSION_AUTO};
	for (unsigned i = 0; i < 24; ++i) {
		publisher_test::write(temporary.path / "game/one.bin",
			"version-" + std::to_string(i));
		gui_request request = {};
		request.command = GUI_ADD;
		request.additions = &addition;
		request.addition_count = 1;
		ASSERT_NO_FATAL_FAILURE(run(request));
	}
	ASSERT_EQ(gui_keys_add(&app->repository_expanded, "one.bin"),
		PUBLISHER_OK);
	frame();
	ASSERT_EQ(app->added_table.count, 80u);
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	app->added_table.focus = gui_version_key("one.bin", latest.c_str());
	app->focus_region = REGION_ADDED;
	app->editor_active = 0;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	gui_ui_key(app, &key);
	ASSERT_STREQ(app->added_table.focus, "two.bin");
	frame();
	struct nk_rect final_half = {};
	struct nk_rect final_group = {};
	ASSERT_TRUE(find_text(first.substr(64).c_str(), &final_half));
	ASSERT_TRUE(find_text("two.bin", &final_group));
	float stride = row_height(app) +
		app->render.context.style.window.spacing.y;
	EXPECT_FLOAT_EQ(final_group.y - final_half.y, stride);
}

TEST_F(GuiRepositoryUi, DraftSettingsFollowFilesInTheirOwnSection)
{
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files(PUBLISHER_LOOSE));
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "baseline";
	ASSERT_NO_FATAL_FAILURE(run(request));
	request = {};
	request.command = GUI_LAUNCH;
	request.name = "one.bin";
	ASSERT_NO_FATAL_FAILURE(run(request));
	request = {};
	request.command = GUI_SELECT;
	request.name = "one.bin";
	request.version = first.c_str();
	request.kind = PUBLISHER_LOOSE;
	ASSERT_NO_FATAL_FAILURE(run(request));
	app->tab = GUI_TAB_DRAFT;
	app->draft_all = 0;
	frame();
	struct nk_rect metadata = {};
	struct nk_rect file = {};
	ASSERT_TRUE(find_text("(launch settings)", &metadata));
	ASSERT_TRUE(find_text("one.bin", &file, true));
	float stride = row_height(app) +
		app->render.context.style.window.spacing.y;
	EXPECT_FLOAT_EQ(metadata.y - file.y, stride * 2);
	EXPECT_TRUE(find_text("Release settings"));
	EXPECT_TRUE(find_text("Loose files"));
}

TEST_F(GuiRepositoryUi, UnloadedMetadataDoesNotClaimTheHeaderIsAbsent)
{
	app->added_table.focus = SDL_strdup("one.bin");
	app->inspector_region = REGION_ADDED;
	frame();
	EXPECT_TRUE(find_text("Load version details"));
	EXPECT_FALSE(find_text("No cached header"));
	EXPECT_FALSE(find_text("Cached header: 0 bytes"));
}

TEST_F(GuiRepositoryUi, VersionDetailsDistinguishNoHeaderAndCachedEmptyHeader)
{
	publisher_header_recipe recipe = {};
	recipe.mode = PUBLISHER_HEADER_NONE;
	ASSERT_NO_FATAL_FAILURE(inspect_header(recipe, ""));
	EXPECT_TRUE(find_text("No cached header"));
	EXPECT_FALSE(find_text("Cached header: 0 bytes"));
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	recipe.mode = PUBLISHER_HEADER_FULL;
	ASSERT_NO_FATAL_FAILURE(inspect_header(recipe, ""));
	EXPECT_FALSE(find_text("No cached header"));
	EXPECT_TRUE(find_text("Cached header: 0 bytes"));
	EXPECT_TRUE(find_text("Header recipe: Full"));
	EXPECT_TRUE(find_text("Cached header SHA256"));
	ASSERT_NO_FATAL_FAILURE(click("Copy cached header SHA256", true));
	char *copied = SDL_GetClipboardText();
	ASSERT_NE(copied, nullptr);
	EXPECT_STREQ(copied, publisher_version_info(
		app->snapshot->inspected_version)->header_sha256);
	EXPECT_EQ(strlen(copied), 64u);
	SDL_free(copied);
}

TEST_F(GuiRepositoryUi, VersionDetailsShowPrefixAndSignedEndianRecipes)
{
	publisher_header_recipe recipe = {};
	recipe.mode = PUBLISHER_HEADER_PREFIX;
	recipe.prefix_size = 3;
	ASSERT_NO_FATAL_FAILURE(inspect_header(recipe, "payload"));
	EXPECT_TRUE(find_text("Cached header: 3 bytes"));
	EXPECT_TRUE(find_text("Header recipe: Prefix"));
	EXPECT_TRUE(find_text("Prefix length: 3 bytes"));
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	recipe = {};
	recipe.mode = PUBLISHER_HEADER_U32LE;
	recipe.adjustment = -2;
	ASSERT_NO_FATAL_FAILURE(inspect_header(recipe,
		std::string("\x06\0\0\0payload", 11)));
	EXPECT_TRUE(find_text("Cached header: 4 bytes"));
	EXPECT_TRUE(find_text("Header recipe: U32 little-endian"));
	EXPECT_TRUE(find_text("Adjustment: -2 bytes"));
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	recipe.mode = PUBLISHER_HEADER_U32BE;
	recipe.adjustment = 1;
	ASSERT_NO_FATAL_FAILURE(inspect_header(recipe,
		std::string("\0\0\0\x04payload", 11)));
	EXPECT_TRUE(find_text("Cached header: 5 bytes"));
	EXPECT_TRUE(find_text("Header recipe: U32 big-endian"));
	EXPECT_TRUE(find_text("Adjustment: +1 bytes"));
}

TEST_F(GuiRepositoryUi, DraftDestinationsSortAndKeepEmptyHoggsInChangesOnly)
{
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files());
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(external_asset("zeta.bin", "piggs/z.hogg"));
	ASSERT_NO_FATAL_FAILURE(external_asset("alpha.bin", "piggs/a.hogg"));
	gui_request request = {};
	request.command = GUI_ARCHIVE_ADD;
	request.archive = "piggs/empty.hogg";
	ASSERT_NO_FATAL_FAILURE(run(request));
	request = {};
	request.command = GUI_COMMIT;
	request.name = "baseline";
	ASSERT_NO_FATAL_FAILURE(run(request));
	app->tab = GUI_TAB_DRAFT;
	app->draft_all = 0;
	frame();
	ASSERT_EQ(app->draft_table.count, 0u);
	ASSERT_GE(app->draft_groups.count, 5u);
	EXPECT_STREQ(app->draft_groups.rows[0].name, "Loose files");
	EXPECT_NE(app->draft_groups.rows[1].group, 0);
	EXPECT_STREQ(app->draft_groups.rows[1].name, "");
	EXPECT_TRUE(find_text("piggs/a.hogg"));
	EXPECT_TRUE(find_text("piggs/empty.hogg"));
	EXPECT_TRUE(find_text("piggs/z.hogg"));
	std::string previous;
	for (size_t i = 0; i < app->draft_groups.count; ++i) {
		const auto &row = app->draft_groups.rows[i];
		if (!row.group || !row.archive)
			continue;
		EXPECT_LT(previous, std::string(row.name));
		previous = row.name;
	}
}

TEST_F(GuiRepositoryUi, CollapsedHoggHidesOnlyItsMembersAndSearchRevealsThem)
{
	ASSERT_NO_FATAL_FAILURE(external_asset("alpha.bin", "piggs/a.hogg"));
	ASSERT_NO_FATAL_FAILURE(external_asset("beta.bin", "piggs/a.hogg"));
	ASSERT_NO_FATAL_FAILURE(external_asset("other.bin", "piggs/z.hogg"));
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_TRUE(find_text("alpha.bin"));
	ASSERT_EQ(gui_keys_add(&app->draft_collapsed, "piggs/a.hogg"),
		PUBLISHER_OK);
	app->draft_groups.dirty = 1;
	frame();
	EXPECT_FALSE(find_text("alpha.bin"));
	EXPECT_TRUE(find_text("piggs/a.hogg"));
	EXPECT_TRUE(find_text("other.bin"));
	SDL_strlcpy(app->draft_table.filter, "alpha",
		sizeof(app->draft_table.filter));
	frame();
	EXPECT_TRUE(find_text("alpha.bin"));
	EXPECT_FALSE(find_text("beta.bin"));
	EXPECT_FALSE(find_text("piggs/z.hogg"));
}

TEST_F(GuiRepositoryUi, HoggRemovalConfirmsAllMembersDespiteDraftFilter)
{
	ASSERT_NO_FATAL_FAILURE(external_asset("shown.bin", "piggs/a.hogg"));
	ASSERT_NO_FATAL_FAILURE(external_asset("hidden.bin", "piggs/a.hogg"));
	app->tab = GUI_TAB_DRAFT;
	SDL_strlcpy(app->draft_table.filter, "shown",
		sizeof(app->draft_table.filter));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_inline("piggs/a.hogg"));
	ASSERT_EQ(app->modal, MODAL_REMOVE_HOGG);
	ASSERT_EQ(app->archive_removal.count, 2u);
	frame();
	EXPECT_TRUE(find_text("shown.bin"));
	EXPECT_TRUE(find_text("hidden.bin"));
	ASSERT_NO_FATAL_FAILURE(click("Remove HOGG", true));
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
	EXPECT_EQ(app->archive_removal.archive, nullptr);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->activity.records[app->activity.count - 1].command,
		GUI_ARCHIVE_REMOVE);
	EXPECT_STREQ(app->activity.records[app->activity.count - 1].target,
		"piggs/a.hogg");
}

TEST_F(GuiRepositoryUi, ChangedDraftNamesUseAvailableBoldAndWorkspaceDetails)
{
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files());
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	auto other = (temporary.path / "other-repo").u8string();
	gui_request request = {};
	request.command = GUI_REPOSITORY_ADD;
	request.name = "other";
	request.path = other.c_str();
	ASSERT_NO_FATAL_FAILURE(run(request));
	request = {};
	request.command = GUI_REPOSITORY_USE;
	request.name = "other";
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_EQ(publisher_repository_versions_count(
		app->snapshot->inventory), 0u);
	app->tab = GUI_TAB_DRAFT;
	frame();
	const struct nk_user_font *name_font = app->render.bold_font
		? &app->render.bold_font->handle : &app->render.font->handle;
	bool expected_face = false;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *text = (const struct nk_command_text *)command;
		if (std::string(text->string, text->length) == "one.bin")
			expected_face = text->font == name_font;
	}
	EXPECT_TRUE(expected_face);
	ASSERT_NO_FATAL_FAILURE(click("one.bin"));
	EXPECT_EQ(app->submitted.command, GUI_VERSION);
	EXPECT_EQ(app->submitted.version_scope, GUI_VERSION_WORKSPACE);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	frame();
	EXPECT_TRUE(readable_text(latest));
	EXPECT_TRUE(find_text("Encoding: zlib") || find_text("Encoding: raw"));
}

TEST_F(GuiRepositoryUi, DraftCanMoveAnExactVersionBetweenDestinations)
{
	ASSERT_NO_FATAL_FAILURE(select_exact(first));
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "one.bin";
	ASSERT_NO_FATAL_FAILURE(run(request));

	app->tab = GUI_TAB_DRAFT;
	app->inspector_region = REGION_DRAFT;
	free(app->draft_table.focus);
	app->draft_table.focus = SDL_strdup("one.bin");
	open_modal(app, MODAL_DETAILS);
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Install in HOGG", true));
	ASSERT_EQ(app->selected_kind, PUBLISHER_ASSET);
	ASSERT_NO_FATAL_FAILURE(click("Apply placement", true));
	ASSERT_NO_FATAL_FAILURE(finish());

	const auto *items = publisher_selections_data(
		app->snapshot->selections);
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_STREQ(items[0].version, first.c_str());
	EXPECT_STREQ(items[0].archive, "piggs/assets.hogg");
	EXPECT_EQ(items[0].kind, PUBLISHER_ASSET);
	const auto *launch = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_EQ(launch->entrypoint, nullptr);

	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Install loose", true));
	ASSERT_EQ(app->selected_kind, PUBLISHER_LOOSE);
	ASSERT_NO_FATAL_FAILURE(click("Apply placement", true));
	ASSERT_NO_FATAL_FAILURE(finish());
	items = publisher_selections_data(app->snapshot->selections);
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_STREQ(items[0].version, first.c_str());
	EXPECT_EQ(items[0].archive, nullptr);
	EXPECT_EQ(items[0].kind, PUBLISHER_LOOSE);
}

TEST_F(GuiRepositoryUi, GenericPickerReplacementKeepsTheDraftDestination)
{
	gui_request request = {};
	request.command = GUI_SELECT;
	request.name = "one.bin";
	request.version = first.c_str();
	request.kind = PUBLISHER_ASSET;
	request.archive = "piggs/custom.hogg";
	ASSERT_NO_FATAL_FAILURE(run(request));

	open_file_picker(app);
	ASSERT_EQ(gui_keys_add(&app->picker_table.selected, "one.bin"),
		PUBLISHER_OK);
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	const auto *item = publisher_selections_data(
		app->snapshot->selections);
	EXPECT_STREQ(item->version, latest.c_str());
	EXPECT_STREQ(item->archive, "piggs/custom.hogg");
}

TEST_F(GuiRepositoryUi, DraftMetadataRemainsAvailableAcrossPlacements)
{
	gui_row row = {};
	row.name = "one.bin";
	row.version = first.c_str();
	row.kind = PUBLISHER_LOOSE;
	load_version_details(app, &row, GUI_VERSION_WORKSPACE);
	if (app->busy)
		ASSERT_NO_FATAL_FAILURE(finish_ui());
	ASSERT_NE(app->snapshot->inspected_version, nullptr);
	row.kind = PUBLISHER_ASSET;
	load_version_details(app, &row, GUI_VERSION_WORKSPACE);
	if (app->busy)
		ASSERT_NO_FATAL_FAILURE(finish_ui());
	const auto *info = publisher_version_info(
		app->snapshot->inspected_version);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->version, first.c_str());
}

TEST_F(GuiRepositoryUi, DestinationPickerKeepsItsTargetAndOfflineEntryOnSwitch)
{
	ASSERT_NO_FATAL_FAILURE(external_asset("external.bin", "piggs/a.hogg"));
	open_destination_picker(app, PUBLISHER_ASSET, "piggs/a.hogg");
	app->picker_manual = 1;
	auto version = publisher_test::empty_fingerprint("manual.bin");
	SDL_strlcpy(app->manual_name, "manual.bin", sizeof(app->manual_name));
	SDL_strlcpy(app->manual_version, version.c_str(),
		sizeof(app->manual_version));
	auto next = (temporary.path / "private").u8string();
	gui_request request = {};
	request.command = GUI_REPOSITORY_ADD;
	request.name = "private";
	request.path = next.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	request = {};
	request.command = GUI_REPOSITORY_USE;
	request.name = "private";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_EQ(app->picker_kind, PUBLISHER_ASSET);
	EXPECT_STREQ(app->picker_archive, "piggs/a.hogg");
	EXPECT_TRUE(app->picker_manual);
	EXPECT_STREQ(app->manual_name, "manual.bin");
	EXPECT_STREQ(app->manual_version, version.c_str());
	frame();
	EXPECT_FALSE(find_text("Archive (optional)"));
	ASSERT_NO_FATAL_FAILURE(click("Add or replace file"));
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	const auto *items = publisher_selections_data(
		app->snapshot->selections);
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 2u);
	EXPECT_STREQ(items[1].name, "manual.bin");
	EXPECT_STREQ(items[1].archive, "piggs/a.hogg");
}

TEST_F(GuiRepositoryUi, BoundPickerShowsAllAvailableVersions)
{
	open_destination_picker(app, PUBLISHER_ASSET, "piggs/assets.hogg");
	frame();
	EXPECT_EQ(app->picker_table.count, 2u);
	app->picker_manual = 1;
	SDL_strlcpy(app->manual_version, first.c_str(),
		sizeof(app->manual_version));
	frame();
	EXPECT_FALSE(find_text(
		"This version does not match this destination."));
}

TEST_F(GuiRepositoryUi, AddHoggSuggestsAnUnusedNameAndCancelKeepsTheDraft)
{
	gui_request request = {};
	request.command = GUI_ARCHIVE_ADD;
	request.archive = "piggs/archive-1.hogg";
	ASSERT_NO_FATAL_FAILURE(run(request));
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Add HOGG..."));
	EXPECT_STREQ(app->hogg_name, "piggs/archive-2.hogg");
	ASSERT_NO_FATAL_FAILURE(click("Cancel", true));
	EXPECT_EQ(publisher_strings_count(app->snapshot->archives), 1u);
	ASSERT_NO_FATAL_FAILURE(click("Add HOGG..."));
	ASSERT_NO_FATAL_FAILURE(click("Add HOGG", true));
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_EQ(app->modal, MODAL_NONE);
	ASSERT_EQ(publisher_strings_count(app->snapshot->archives), 2u);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
	frame();
	EXPECT_TRUE(find_text("piggs/archive-2.hogg"));
	EXPECT_FALSE(app->snapshot->draft_empty);
}

TEST_F(GuiRepositoryUi, PerFileRemoveKeepsTheOtherFilesInItsDestination)
{
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files());
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_NO_FATAL_FAILURE(hover_inline("one.bin"));
	EXPECT_TRUE(find_text("Remove one.bin from draft"));
	ASSERT_NO_FATAL_FAILURE(click_inline("one.bin"));
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_STREQ(publisher_selections_data(app->snapshot->selections)
		[0].name, "two.bin");
	EXPECT_EQ(publisher_repository_versions_count(app->snapshot->inventory),
		3u);
}

TEST_F(GuiRepositoryUi, BoundPickerMovesAnExactStoredAssetToItsDestination)
{
	auto path = (temporary.path / "game/asset.bin").u8string();
	publisher_test::write(std::filesystem::u8path(path), "asset");
	publisher_header_recipe recipe = {};
	recipe.mode = PUBLISHER_HEADER_NONE;
	publisher_version *stored = nullptr;
	publisher_error error = {};
	ASSERT_EQ(publisher_capture_version(app->snapshot->repository,
		path.c_str(), "asset.bin", &recipe,
		PUBLISHER_COMPRESSION_NEVER, nullptr, nullptr, &stored, &error),
		PUBLISHER_OK) << error.message;
	std::string version = publisher_version_info(stored)->version;
	publisher_version_free(&stored);
	gui_request request = {};
	request.command = GUI_SELECT;
	request.name = "asset.bin";
	request.version = version.c_str();
	request.kind = PUBLISHER_ASSET;
	request.archive = "piggs/old.hogg";
	ASSERT_NO_FATAL_FAILURE(run(request));
	request = {};
	request.command = GUI_ARCHIVE_ADD;
	request.archive = "piggs/new.hogg";
	ASSERT_NO_FATAL_FAILURE(run(request));
	open_destination_picker(app, PUBLISHER_ASSET, "piggs/new.hogg");
	frame();
	ASSERT_EQ(app->picker_table.count, 3u);
	EXPECT_STREQ(app->picker_table.rows[0].name, "asset.bin");
	ASSERT_EQ(gui_keys_add(&app->picker_table.selected, "asset.bin"),
		PUBLISHER_OK);
	select_added(app);
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->modal, MODAL_REFERENCE);
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_EQ(app->modal, MODAL_NONE);
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	const auto &selected = publisher_selections_data(
		app->snapshot->selections)[0];
	EXPECT_STREQ(selected.name, "asset.bin");
	EXPECT_STREQ(selected.version, version.c_str());
	EXPECT_STREQ(selected.archive, "piggs/new.hogg");
}

TEST_F(GuiRepositoryUi, InlineDraftActionsUseIconsWithoutRepeatedLabels)
{
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files());
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(external_asset("asset.bin", "piggs/a.hogg"));
	app->tab = GUI_TAB_DRAFT;
	frame();
	EXPECT_TRUE(find_text("Loose files"));
	EXPECT_TRUE(find_text("one.bin"));
	EXPECT_TRUE(find_text("Add HOGG..."));
	EXPECT_FALSE(find_text("Add or replace..."));
	EXPECT_FALSE(find_text("Remove"));
}

TEST_F(GuiRepositoryUi, InlineDestinationIconsExplainAndKeepTheirTargets)
{
	ASSERT_NO_FATAL_FAILURE(external_asset("asset.bin", "piggs/a.hogg"));
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_NO_FATAL_FAILURE(hover_inline("piggs/a.hogg", 1));
	EXPECT_TRUE(find_text("Add or replace files in piggs/a.hogg"));
	ASSERT_NO_FATAL_FAILURE(click_inline("piggs/a.hogg", 1));
	EXPECT_EQ(app->modal, MODAL_REFERENCE);
	EXPECT_EQ(app->picker_kind, PUBLISHER_ASSET);
	EXPECT_STREQ(app->picker_archive, "piggs/a.hogg");
	ASSERT_NO_FATAL_FAILURE(click("Cancel", true));
	ASSERT_NO_FATAL_FAILURE(hover_inline("piggs/a.hogg"));
	EXPECT_TRUE(find_text("Remove HOGG piggs/a.hogg from draft"));
	ASSERT_NO_FATAL_FAILURE(click_inline("piggs/a.hogg"));
	EXPECT_EQ(app->modal, MODAL_REMOVE_HOGG);
	EXPECT_EQ(app->archive_removal.count, 1u);
	ASSERT_NO_FATAL_FAILURE(click("Cancel", true));
	ASSERT_NO_FATAL_FAILURE(hover_inline("Loose files"));
	EXPECT_TRUE(find_text("Add or replace files in Loose files"));
	ASSERT_NO_FATAL_FAILURE(click_inline("Loose files"));
	EXPECT_EQ(app->modal, MODAL_REFERENCE);
	EXPECT_EQ(app->picker_kind, PUBLISHER_LOOSE);
	EXPECT_STREQ(app->picker_archive, "");
}

TEST_F(GuiRepositoryUi, BusyMetadataReadBlocksInlineDraftMutationIcons)
{
	ASSERT_NO_FATAL_FAILURE(stage_fixture_files());
	select_added(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	app->tab = GUI_TAB_DRAFT;
	app->busy = app->version_loading = 1;
	app->submitted.command = GUI_VERSION;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_inline("one.bin"));
	EXPECT_EQ(app->submitted.command, GUI_VERSION);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 2u);
	app->busy = app->version_loading = 0;
}

TEST_F(GuiRepositoryUi, ConnectionButtonsExplainActiveAndUnchangedStates)
{
	open_modal(app, MODAL_REPOSITORIES);
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Use repository"));
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(find_text("This repository is already active."));
	ASSERT_NO_FATAL_FAILURE(click("Rename connection"));
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(find_text("Enter a different connection name."));
}

TEST_F(GuiRepositoryUi, EmptyPickerApplyExplainsTheMissingSelection)
{
	open_destination_picker(app, PUBLISHER_LOOSE, nullptr);
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Apply selected files (0)"));
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->modal, MODAL_REFERENCE);
	EXPECT_TRUE(find_text("Choose at least one file to apply."));
}

TEST_F(GuiRepositoryUi, ChannelReleaseCellExplainsItsImmediateAssignment)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "stable";
	request.release = "alpha";
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_NO_FATAL_FAILURE(settle());
	struct nk_rect cell = {};
	ASSERT_TRUE(channel_release_cell("stable", &cell));
	ASSERT_NO_FATAL_FAILURE(hover_bounds(cell));
	EXPECT_TRUE(readable_text("Choose the release this channel points to. "
		"Selecting a release updates the channel."));
	EXPECT_FALSE(find_text("Assign release..."));
	EXPECT_TRUE(find_text("Remove channel"));
}

TEST_F(GuiRepositoryUi, SortedChannelReleaseCellsUpdateTheirOwnRow)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "stable";
	request.release = "alpha";
	ASSERT_NO_FATAL_FAILURE(run(request));
	request.name = "preview";
	request.release = "beta";
	ASSERT_NO_FATAL_FAILURE(run(request));
	focus_channel("stable");
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(click("Release", true));
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_EQ(app->channels_table.count, 2u);
	EXPECT_STREQ(app->channels_table.rows[0].name, "stable");
	EXPECT_STREQ(app->channels_table.rows[1].name, "preview");
	uint64_t revision = app->snapshot->draft_revision;
	ASSERT_NO_FATAL_FAILURE(assign_channel_release("preview", "alpha"));
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_CHANNEL_SET);
	EXPECT_STREQ(app->submitted.name, "preview");
	EXPECT_STREQ(app->submitted.release, "alpha");
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_STREQ(channel_target("preview"), "alpha");
	EXPECT_STREQ(channel_target("stable"), "alpha");
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(assign_channel_release("stable", "beta"));
	ASSERT_TRUE(app->busy);
	EXPECT_STREQ(app->submitted.name, "stable");
	EXPECT_STREQ(app->submitted.release, "beta");
	ASSERT_NO_FATAL_FAILURE(finish_ui());
	EXPECT_STREQ(channel_target("stable"), "beta");
	EXPECT_STREQ(channel_target("preview"), "alpha");
	EXPECT_EQ(app->snapshot->draft_revision, revision);
}

TEST_F(GuiRepositoryUi, SameChannelReleaseAndCancelledChoiceLeaveItUnchanged)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "stable";
	request.release = "alpha";
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_NO_FATAL_FAILURE(settle());
	size_t activity = app->activity.count;
	ASSERT_NO_FATAL_FAILURE(assign_channel_release("stable", "alpha"));
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->activity.count, activity);
	EXPECT_STREQ(channel_target("stable"), "alpha");
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_NO_FATAL_FAILURE(open_channel_release("stable"));
	ASSERT_NO_FATAL_FAILURE(click("Channels"));
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->activity.count, activity);
	EXPECT_STREQ(channel_target("stable"), "alpha");
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiRepositoryUi, ChannelReleaseCellExplainsUnavailableListsAndBusyRead)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "stable";
	request.release = "alpha";
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_NO_FATAL_FAILURE(settle());
	struct nk_rect cell = {};
	ASSERT_TRUE(channel_release_cell("stable", &cell));
	publisher_strings *releases = app->snapshot->releases;
	app->snapshot->releases = nullptr;
	frame();
	hover_bounds(cell);
	bool reason = readable_text("Refresh the release list before assigning "
		"a channel.");
	click_bounds(cell);
	bool submitted = app->busy;
	app->snapshot->releases = releases;
	EXPECT_TRUE(reason);
	EXPECT_FALSE(submitted);
	EXPECT_STREQ(channel_target("stable"), "alpha");
	app->busy = app->version_loading = 1;
	app->submitted.command = GUI_VERSION;
	frame();
	hover_bounds(cell);
	reason = readable_text("Wait for the current operation to finish.");
	click_bounds(cell);
	gui_command command = app->submitted.command;
	app->busy = app->version_loading = 0;
	EXPECT_TRUE(reason);
	EXPECT_EQ(command, GUI_VERSION);
	EXPECT_STREQ(channel_target("stable"), "alpha");
}

TEST_F(GuiRepositoryUi, ReorderingAnOpenChannelPopupCannotChangeAnotherRow)
{
	ASSERT_NO_FATAL_FAILURE(channel_fixture());
	gui_request request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "stable";
	request.release = "alpha";
	ASSERT_NO_FATAL_FAILURE(run(request));
	request.name = "preview";
	request.release = "beta";
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_NO_FATAL_FAILURE(settle());
	ASSERT_EQ(app->channels_table.count, 2u);
	EXPECT_STREQ(app->channels_table.rows[0].name, "preview");
	ASSERT_NO_FATAL_FAILURE(open_channel_release("preview"));
	struct nk_rect option = {};
	ASSERT_TRUE(find_text("beta", &option, true));
	size_t copies = 0;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *text = (const struct nk_command_text *)command;
		if (std::string(text->string, text->length) == "beta")
			copies++;
	}
	ASSERT_GE(copies, 3u);
	size_t activity = app->activity.count;
	app->channels_table.sort = 1;
	app->channels_table.dirty = 1;
	frame();
	EXPECT_STREQ(app->channels_table.rows[0].name, "stable");
	EXPECT_FALSE(app->busy);
	ASSERT_NO_FATAL_FAILURE(click_bounds(option));
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->activity.count, activity);
	EXPECT_STREQ(channel_target("preview"), "beta");
	EXPECT_STREQ(channel_target("stable"), "alpha");
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiRepositoryUi, WipFilterTracksPromotionOfAnExactVersion)
{
	gui_add_request addition = {"one.bin", PUBLISHER_COMPRESSION_AUTO};
	gui_request request = {};
	request.command = GUI_REPOSITORY_CREATE;
	request.name = "packed";
	request.additions = &addition;
	request.addition_count = 1;
	ASSERT_NO_FATAL_FAILURE(run(request));
	auto pack = [&]() {
		open_pack_review(app, PX_PACK_SEAL);
		ASSERT_NO_FATAL_FAILURE(finish());
		frame();
		ASSERT_NO_FATAL_FAILURE(click("Pack versions"));
		ASSERT_NO_FATAL_FAILURE(finish());
	};
	ASSERT_NO_FATAL_FAILURE(pack());
	publisher_test::write(temporary.path / "game/one.bin", "experimental");
	addition.wip = 1;
	request.command = GUI_ADD;
	request.name = nullptr;
	ASSERT_NO_FATAL_FAILURE(run(request));
	ASSERT_NO_FATAL_FAILURE(pack());
	app->wip_only = 1;
	frame();
	ASSERT_EQ(app->added_table.count, 1u);
	auto *row = app->added_table.rows;
	ASSERT_TRUE(row->wip);
	ASSERT_EQ(row->pack_status, PX_PACK_AVAILABLE);
	std::string version = row->version;
	ASSERT_NO_FATAL_FAILURE(select_exact(version));
	ASSERT_NO_FATAL_FAILURE(publish("experiment"));
	app->tab = GUI_TAB_PUBLISHED;
	ASSERT_NO_FATAL_FAILURE(focus_release("experiment"));
	ASSERT_NO_FATAL_FAILURE(settle());
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Export WIP build..."));
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Export build"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(std::filesystem::exists(
		std::filesystem::u8path(app->export_path) / "index.json"));
	app->tab = GUI_TAB_FILES;
	open_pack_review(app, PX_PACK_PROMOTE, version.c_str());
	frame();
	ASSERT_NO_FATAL_FAILURE(click("Promote version"));
	ASSERT_NO_FATAL_FAILURE(finish());
	frame();
	EXPECT_EQ(app->added_table.count, 0u);
	app->wip_only = 0;
	frame();
	ASSERT_EQ(app->added_table.count, 1u);
	EXPECT_FALSE(app->added_table.rows->wip);
}
