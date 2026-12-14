#include "../../gui/main.cpp"
#include "frame_support.hpp"
#include "../support.hpp"
#include "../fingerprint_support.hpp"

#include <gtest/gtest.h>
#include <algorithm>
#include <vector>

class GuiWorkflow : public testing::Test
{
protected:
	void SetUp() override
	{
		app = (gui_app *)calloc(1, sizeof(*app));
		ASSERT_NE(app, nullptr);
		app->editor_target = app->editor_cursor = -1;
		source = (temporary.path / "game").generic_u8string();
		workspace = (temporary.path / "workspace").generic_u8string();
		publisher_test::write(temporary.path / "game/first.bin", "one");
		publisher_test::write(temporary.path / "game/second.bin",
			"two");
		publisher_error error = {};
		ASSERT_EQ(gui_controller_create(&app->controller, &error),
			PUBLISHER_OK) << error.message;
		publisher_workspace *opened = nullptr;
		ASSERT_EQ(publisher_workspace_init(workspace.c_str(), nullptr,
			nullptr, nullptr, &opened, &error), PUBLISHER_OK)
			<< error.message;
		publisher_workspace_close(&opened);
		gui_request request = {};
		request.command = GUI_OPEN;
		request.source = source.c_str();
		request.path = workspace.c_str();
		ASSERT_TRUE(submit(app, &request));
		ASSERT_NO_FATAL_FAILURE(finish());
		ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
			<< app->snapshot->error.message;
	}

	void TearDown() override
	{
		if (!app)
			return;
		gui_controller_free(&app->controller);
		gui_snapshot_free(&app->snapshot);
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
		if (rendering)
			publisher_gui_renderer_close(&app->render);
		free(app);
	}

	void finish(std::chrono::seconds timeout = std::chrono::seconds(5))
	{
		auto deadline = std::chrono::steady_clock::now() + timeout;
		while (app->busy &&
			std::chrono::steady_clock::now() < deadline) {
			poll_controller(app);
			SDL_Delay(1);
		}
		ASSERT_FALSE(app->busy);
		ASSERT_NE(app->snapshot, nullptr);
	}

	void pending_pair()
	{
		ASSERT_EQ(gui_additions_add(&app->pending_files, "first.bin",
		PUBLISHER_COMPRESSION_AUTO),
			PUBLISHER_OK);
		ASSERT_EQ(gui_additions_add(&app->pending_files, "second.bin",
		PUBLISHER_COMPRESSION_AUTO),
			PUBLISHER_OK);
		app->modal = MODAL_BASKET;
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

	bool has_text(const char *value)
	{
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			std::string content(text->string, (size_t)text->length);
			if (content.find(value) != std::string::npos)
				return true;
		}
		return false;
	}

	size_t text_count(const char *value)
	{
		size_t count = 0;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			if ((size_t)text->length == strlen(value) &&
				!memcmp(text->string, value, text->length))
				++count;
		}
		return count;
	}

	void frame()
	{
		publisher_gui_renderer_begin(&app->render);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	}

	void redraw()
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		frame();
	}

	bool inline_action(const char *row, size_t from_right,
		struct nk_rect *bounds)
	{
		struct nk_rect name = {};
		if (!find_text(row, &name))
			return false;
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

	void hover_inline(const char *row, size_t from_right = 0)
	{
		struct nk_rect bounds = {};
		ASSERT_TRUE(inline_action(row, from_right, &bounds)) << row;
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			bounds));
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	}

	void hover_text(const char *value)
	{
		struct nk_rect bounds = {};
		ASSERT_TRUE(find_text(value, &bounds)) << value;
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			bounds));
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	}

	void readable_actions(const char *const *actions, size_t count)
	{
		const struct nk_user_font *font =
			app->render.context.style.font;
		int width = 0, height = 0;
		ASSERT_TRUE(SDL_GetRenderOutputSize(app->render.renderer,
			&width, &height));
		for (size_t i = 0; i < count; ++i) {
			struct nk_rect bounds = {};
			const char *action = actions[i];
			ASSERT_TRUE(find_text(action, &bounds)) << action;
			float text_width = font->width(font->userdata,
				font->height, action, (int)strlen(action));
			EXPECT_GE(bounds.w + 1, text_width) << action;
			EXPECT_GE(bounds.x, 0) << action;
			EXPECT_GE(bounds.y, 0) << action;
			EXPECT_LE(bounds.x + bounds.w, width) << action;
			EXPECT_LE(bounds.y + bounds.h, height) << action;
		}
	}

	void click_text(const char *value, bool last = false)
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
			ASSERT_NO_FATAL_FAILURE(pointer_event(
				SDL_EVENT_MOUSE_MOTION, bounds));
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, bounds));
			publisher_gui_renderer_end(&app->render);
			draw_test_frame(app);
			if (type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
				bool rendered = publisher_gui_renderer_draw(
					&app->render);
				ASSERT_TRUE(rendered);
			}
		}
	}

	void pointer_event(Uint32 type, const struct nk_rect &bounds)
	{
		float x = bounds.x + bounds.w / 2;
		float y = bounds.y + bounds.h / 2;
		ASSERT_TRUE(SDL_RenderCoordinatesToWindow(
			app->render.renderer, x, y, &x, &y));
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

	void type_text(const char *value)
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		SDL_Event event = {};
		event.type = SDL_EVENT_TEXT_INPUT;
		event.text.text = value;
		publisher_gui_renderer_event(&app->render, &event);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	}

	std::string run_text()
	{
		if (!app->launch_text_ready)
			return {};
		const char *text = nk_str_get_const(&app->launch_text.string);
		return text ? std::string(text, (size_t)nk_str_len_char(
			&app->launch_text.string)) : std::string();
	}

	void replace_focused_text(const char *value)
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		nk_input_key(&app->render.context, NK_KEY_TEXT_SELECT_ALL, 1);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		nk_input_key(&app->render.context, NK_KEY_TEXT_SELECT_ALL, 0);
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
		ASSERT_NO_FATAL_FAILURE(type_text(value));
		for (int frame = 0; app->render.pending_size && frame < 100;
			++frame)
			ASSERT_NO_FATAL_FAILURE(redraw());
		ASSERT_EQ(app->render.pending_size, 0u);
	}

	void replace_run_text(const char *value)
	{
		focus_run_command(app);
		ASSERT_NO_FATAL_FAILURE(redraw());
		ASSERT_TRUE(app->launch_text_active);
		ASSERT_NO_FATAL_FAILURE(replace_focused_text(value));
	}

	void select_external(const char *name, publisher_file_kind kind,
		const char *archive = nullptr)
	{
		auto version = publisher_test::empty_fingerprint(name);
		gui_request request = {};
		request.command = GUI_SELECT;
		request.name = name;
		request.version = version.c_str();
		request.kind = kind;
		request.archive = archive;
		ASSERT_TRUE(submit(app, &request));
		ASSERT_NO_FATAL_FAILURE(finish());
		ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
			<< app->snapshot->error.message;
	}

	void original_draft()
	{
		auto version = publisher_test::empty_fingerprint("first.bin");
		gui_request request = {};
		request.command = GUI_SELECT;
		request.name = "first.bin";
		request.version = version.c_str();
		request.kind = PUBLISHER_LOOSE;
		ASSERT_TRUE(submit(app, &request));
		ASSERT_NO_FATAL_FAILURE(finish());
		ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
			<< app->snapshot->error.message;
		ASSERT_EQ(publisher_selections_count(app->snapshot->selections),
			1u);
	}

	void published_pair()
	{
		ASSERT_NO_FATAL_FAILURE(original_draft());
		ASSERT_NO_FATAL_FAILURE(select_external("asset.bin",
			PUBLISHER_ASSET, "piggs/assets.hogg"));
		gui_request request = {};
		request.command = GUI_COMMIT;
		request.name = "alpha";
		ASSERT_TRUE(submit(app, &request));
		ASSERT_NO_FATAL_FAILURE(finish());
		ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
		const char *arguments[] = {"--beta", "two words"};
		request = {};
		request.command = GUI_LAUNCH;
		request.name = "first.bin";
		request.items = arguments;
		request.count = 2;
		ASSERT_TRUE(submit(app, &request));
		ASSERT_NO_FATAL_FAILURE(finish());
		request = {};
		request.command = GUI_COMMIT;
		request.name = "beta";
		ASSERT_TRUE(submit(app, &request));
		ASSERT_NO_FATAL_FAILURE(finish());
		ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	}

	const publisher_release_info *inspected_release()
	{
		return publisher_release_info_get(
			app->release_inspector.manifest);
	}

	void begin_new_release()
	{
		app->tab = GUI_TAB_DRAFT;
		frame();
		ASSERT_NO_FATAL_FAILURE(click_text("New release..."));
		ASSERT_EQ(app->modal, MODAL_NEW_RELEASE);
		ASSERT_EQ(app->new_release_page, 0);
	}

	void empty_release_summary()
	{
		ASSERT_NO_FATAL_FAILURE(begin_new_release());
		app->base_file[0] = 0;
		ASSERT_NO_FATAL_FAILURE(redraw());
		ASSERT_NO_FATAL_FAILURE(click_text("Next"));
		ASSERT_EQ(app->new_release_page, 1);
	}

	void downloaded_base()
	{
		auto directory = (temporary.path / "downloaded").u8string();
		base_version = publisher_test::empty_fingerprint("base.bin");
		publisher_release_entry entry = {"base.bin",
			base_version.c_str(), PUBLISHER_LOOSE, nullptr};
		const char *arguments[] = {"--base"};
		publisher_release_info info = {};
		info.name = "downloaded";
		info.entries = &entry;
		info.entry_count = 1;
		info.entrypoint = "base.bin";
		info.run_arguments = arguments;
		info.run_argument_count = 1;
		publisher_error error = {};
		ASSERT_EQ(publisher_write_release(directory.c_str(), &info,
			nullptr, nullptr, &error), PUBLISHER_OK)
			<< error.message;
		base_path = (temporary.path /
			"downloaded/snapshots/downloaded.json").u8string();
	}

	void dirty_empty_draft_requires_ack(int launch, int placement)
	{
		ASSERT_NO_FATAL_FAILURE(open_renderer());
		app->launch_dirty = launch;
		app->placement_dirty = placement;
		if (launch) {
			SDL_strlcpy(app->launch_name, "unsaved.exe",
				sizeof(app->launch_name));
			ASSERT_TRUE(argument_add(app, "--unsaved"));
		}
		SDL_strlcpy(app->selected_archive, "piggs/unsaved.hogg",
			sizeof(app->selected_archive));
		ASSERT_NO_FATAL_FAILURE(empty_release_summary());
		EXPECT_TRUE(find_text("Replace current draft"));
		ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
		EXPECT_FALSE(app->busy);
		ASSERT_NO_FATAL_FAILURE(click_text("Cancel", true));
		EXPECT_EQ(app->launch_dirty, launch);
		EXPECT_EQ(app->placement_dirty, placement);
		EXPECT_STREQ(app->launch_name, launch ? "unsaved.exe" : "");
		EXPECT_STREQ(app->selected_archive, "piggs/unsaved.hogg");
		ASSERT_EQ(app->argument_count, launch ? 1u : 0u);
		if (launch)
			EXPECT_STREQ(app->arguments[0], "--unsaved");
	}

	void refresh_after_run_focus_loss(bool modal, bool dirty)
	{
		ASSERT_NO_FATAL_FAILURE(original_draft());
		const char *before[] = {"--old"};
		gui_request request = {};
		request.command = GUI_LAUNCH;
		request.name = "first.bin";
		request.items = before;
		request.count = 1;
		ASSERT_TRUE(submit(app, &request));
		ASSERT_NO_FATAL_FAILURE(finish());
		ASSERT_NO_FATAL_FAILURE(open_renderer());
		focus_run_command(app);
		frame();
		ASSERT_TRUE(app->launch_text_active);
		ASSERT_FALSE(app->launch_dirty);
		if (dirty)
			ASSERT_NO_FATAL_FAILURE(replace_run_text("--pending"));
		publisher_workspace *other = nullptr;
		publisher_error error = {};
		ASSERT_EQ(publisher_workspace_open(workspace.c_str(), &other,
			&error), PUBLISHER_OK) << error.message;
		const char *after[] = {"--new"};
		publisher_status status = publisher_workspace_entrypoint(other,
			"first.bin", after, 1, &error);
		publisher_workspace_close(&other);
		ASSERT_EQ(status, PUBLISHER_OK) << error.message;
		if (modal) {
			app->workspace_mode = GUI_WORKSPACE_CURRENT;
			open_modal(app, MODAL_WORKSPACE);
			ASSERT_NO_FATAL_FAILURE(redraw());
		} else {
			ASSERT_NO_FATAL_FAILURE(click_text("File repository"));
			ASSERT_EQ(app->tab, GUI_TAB_FILES);
		}
		request = {};
		request.command = GUI_REFRESH;
		ASSERT_TRUE(submit(app, &request));
		ASSERT_NO_FATAL_FAILURE(finish());
		const auto *saved = publisher_launch_settings_info(
			app->snapshot->launch);
		ASSERT_NE(saved, nullptr);
		ASSERT_EQ(saved->run_argument_count, 1u);
		EXPECT_STREQ(saved->run_arguments[0], "--new");
		EXPECT_EQ(run_text(), dirty ? "--pending" : "--new");
		EXPECT_EQ(app->launch_dirty != 0, dirty);
		ASSERT_EQ(app->argument_count, 1u);
		EXPECT_STREQ(app->arguments[0], dirty ? "--pending" : "--new");
	}

	void pending_workspace_edits()
	{
		ASSERT_NO_FATAL_FAILURE(original_draft());
		gui_request request = {};
		request.command = GUI_LAUNCH;
		request.name = "first.bin";
		ASSERT_TRUE(submit(app, &request));
		ASSERT_NO_FATAL_FAILURE(finish());
		ASSERT_NO_FATAL_FAILURE(open_renderer());
		ASSERT_NO_FATAL_FAILURE(replace_run_text("--pending"));
		app->placement_dirty = 1;
		SDL_strlcpy(app->selected_name, "first.bin",
			sizeof(app->selected_name));
		SDL_strlcpy(app->selected_archive, "piggs/unsaved.hogg",
			sizeof(app->selected_archive));
	}

	publisher_test::TemporaryDirectory temporary;
	gui_app *app = nullptr;
	std::string source;
	std::string workspace;
	std::string base_path;
	std::string base_version;
	bool rendering = false;
};

TEST_F(GuiWorkflow, WorkspaceButtonOpensUnifiedCurrentView)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	frame();
	ASSERT_TRUE(find_text("Workspace..."));
	EXPECT_FALSE(find_text("Workspace"));
	ASSERT_NO_FATAL_FAILURE(click_text("Workspace..."));
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CURRENT);
	EXPECT_TRUE(find_text("Active workspace"));
	EXPECT_TRUE(find_text("Manage repositories..."));
	EXPECT_TRUE(find_text("Refresh workspace"));
	EXPECT_FALSE(find_text("Change workspace..."));
	EXPECT_FALSE(find_text("Settings..."));
	const char *views[] = {"Current workspace", "Open or create", "Close"};
	ASSERT_NO_FATAL_FAILURE(readable_actions(views, 3));
	EXPECT_STREQ(app->source, source.c_str());
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, UnifiedWorkspaceUsesOneChooser)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Workspace..."));
	ASSERT_EQ(app->workspace_mode, GUI_WORKSPACE_CURRENT);
	EXPECT_EQ(text_count("Open or create"), 1u);
	ASSERT_NO_FATAL_FAILURE(click_text("Open or create"));
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_EQ(text_count("Open or create workspace"), 1u);
	EXPECT_FALSE(find_text("Active workspace"));
	EXPECT_STREQ(app->workspace, workspace.c_str());
	SDL_strlcpy(app->source, "unsaved-source-candidate",
		sizeof(app->source));
	ASSERT_NO_FATAL_FAILURE(click_text("Current workspace"));
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CURRENT);
	EXPECT_TRUE(find_text("Active workspace"));
	EXPECT_STREQ(app->source, source.c_str());
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, UnifiedWorkspaceSwitchGuardAndCancelKeepPendingEdits)
{
	ASSERT_NO_FATAL_FAILURE(pending_workspace_edits());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Workspace..."));
	ASSERT_EQ(app->workspace_mode, GUI_WORKSPACE_CURRENT);
	EXPECT_FALSE(find_text("Discard unsaved edits after switching"));
	ASSERT_NO_FATAL_FAILURE(click_text("Open or create"));
	ASSERT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_TRUE(find_text("Discard unsaved edits after switching"));
	auto target = (temporary.path / "other-workspace").u8string();
	auto next_source = (temporary.path / "other-source").u8string();
	std::filesystem::create_directories(next_source);
	publisher_workspace *other = nullptr;
	publisher_error error = {};
	ASSERT_EQ(publisher_workspace_init(target.c_str(), nullptr, nullptr,
		nullptr, &other, &error), PUBLISHER_OK) << error.message;
	publisher_workspace_close(&other);
	SDL_strlcpy(app->workspace, target.c_str(), sizeof(app->workspace));
	SDL_strlcpy(app->source, next_source.c_str(), sizeof(app->source));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Open or create workspace", true));
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->modal, MODAL_WORKSPACE);
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	EXPECT_STREQ(app->snapshot->source, source.c_str());
	EXPECT_TRUE(has_text("Save pending edits"));
	ASSERT_NO_FATAL_FAILURE(click_text("Cancel", true));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	EXPECT_STREQ(app->snapshot->source, source.c_str());
	EXPECT_EQ(run_text(), "--pending");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_STREQ(app->selected_archive, "piggs/unsaved.hogg");
	ASSERT_NO_FATAL_FAILURE(click_text("Workspace..."));
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CURRENT);
	EXPECT_STREQ(app->source, source.c_str());
	EXPECT_EQ(run_text(), "--pending");
}

TEST_F(GuiWorkflow, UnifiedCurrentSourceChangePreservesPendingDraftEdits)
{
	ASSERT_NO_FATAL_FAILURE(pending_workspace_edits());
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Workspace..."));
	ASSERT_EQ(app->workspace_mode, GUI_WORKSPACE_CURRENT);
	EXPECT_FALSE(find_text("Discard unsaved edits after switching"));
	auto next_source = (temporary.path / "new-source").generic_u8string();
	std::filesystem::create_directories(next_source);
	SDL_strlcpy(app->source, next_source.c_str(), sizeof(app->source));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Use source directory"));
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_SOURCE);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_STREQ(app->snapshot->source, next_source.c_str());
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	EXPECT_EQ(run_text(), "--pending");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_STREQ(app->selected_archive, "piggs/unsaved.hogg");
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
}

TEST_F(GuiWorkflow, PublishActionIsProminentAndOpensReview)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->tab = GUI_TAB_DRAFT;
	frame();
	struct nk_rect publish = {}, edit = {};
	ASSERT_TRUE(find_text("Publish release...", &publish));
	ASSERT_TRUE(inline_action("Loose files", 0, &edit));
	EXPECT_LT(publish.y, edit.y);
	ASSERT_NO_FATAL_FAILURE(click_text("Publish release..."));
	EXPECT_EQ(app->modal, MODAL_REVIEW);
	EXPECT_TRUE(find_text("Verify and publish"));
	EXPECT_FALSE(find_text("Preview release"));
}

TEST_F(GuiWorkflow, OnePublishActionCompletesAnEmptyDraftWithoutPreview)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Publish release..."));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NE(app->reviewed_release, nullptr);
	ASSERT_NE(app->reviewed_changes, nullptr);
	ASSERT_NE(*app->publish_review_token, 0);
	std::string token = app->publish_review_token;
	SDL_strlcpy(app->release_name, "first-name",
		sizeof(app->release_name));
	frame();
	SDL_strlcpy(app->release_name, "published",
		sizeof(app->release_name));
	frame();
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(token, app->publish_review_token);
	struct nk_rect primary = {}, close = {};
	ASSERT_TRUE(find_text("Verify and publish", &primary));
	ASSERT_TRUE(find_text("Close", &close, true));
	EXPECT_LE(primary.y + primary.h, 540);
	EXPECT_LE(close.y + close.h, 540);
	ASSERT_NO_FATAL_FAILURE(click_text("Verify and publish"));
	EXPECT_EQ(app->submitted.command, GUI_PUBLISH);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->tab, GUI_TAB_PUBLISHED);
	EXPECT_STREQ(app->releases_table.focus, "published");
	EXPECT_TRUE(app->snapshot->has_draft);
	EXPECT_TRUE(app->snapshot->draft_empty);
	EXPECT_EQ(publisher_changes_count(app->snapshot->changes), 0u);
	EXPECT_EQ(publisher_channels_count(app->snapshot->channels), 0u);
}

TEST_F(GuiWorkflow, PublishReviewBlocksUnsavedEditsAndKeepsFooterVisible)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->tab = GUI_TAB_DRAFT;
	open_modal(app, MODAL_REVIEW);
	ASSERT_NO_FATAL_FAILURE(finish());
	SDL_strlcpy(app->release_name, "dirty", sizeof(app->release_name));
	app->launch_dirty = 1;
	app->placement_dirty = 1;
	SDL_strlcpy(app->launch_name, "unsaved.exe",
		sizeof(app->launch_name));
	SDL_strlcpy(app->selected_archive, "piggs/unsaved.hogg",
		sizeof(app->selected_archive));
	ASSERT_TRUE(argument_add(app, "--unsaved"));
	app->publish_error.status = PUBLISHER_INTEGRITY;
	std::string diagnostic(700, 'x');
	SDL_strlcpy(app->publish_error.message, diagnostic.c_str(),
		sizeof(app->publish_error.message));
	app->publish_review_refreshed = 1;
	for (int page = 0; page < 3; ++page) {
		SCOPED_TRACE(page);
		app->review_page = page;
		frame();
		struct nk_rect publish = {}, close = {};
		ASSERT_TRUE(find_text("Verify and publish", &publish));
		ASSERT_TRUE(find_text("Close", &close, true));
		EXPECT_LE(publish.y + publish.h, 540);
		EXPECT_LE(close.y + close.h, 540);
		ASSERT_NO_FATAL_FAILURE(click_text("Verify and publish"));
		EXPECT_FALSE(app->busy);
		EXPECT_TRUE(app->launch_dirty);
		EXPECT_TRUE(app->placement_dirty);
		EXPECT_STREQ(app->launch_name, "unsaved.exe");
		EXPECT_STREQ(app->selected_archive, "piggs/unsaved.hogg");
	}
	ASSERT_NO_FATAL_FAILURE(click_text("Edit launch settings"));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_TRUE(app->launch_text_active);
	EXPECT_STREQ(app->arguments[0], "--unsaved");
}

TEST_F(GuiWorkflow, FrozenReviewSurvivesRefreshAndRequiresClickAfterConflict)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	add_basket(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	std::string replacement = app->snapshot->captures[0].version;
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	open_modal(app, MODAL_REVIEW);
	ASSERT_NO_FATAL_FAILURE(finish());
	SDL_strlcpy(app->release_name, "reviewed", sizeof(app->release_name));
	app->review_page = 1;
	const auto *frozen = publisher_release_info_get(app->reviewed_release);
	ASSERT_NE(frozen, nullptr);
	std::string original = frozen->entries[0].version;
	publisher_workspace *opened = nullptr;
	publisher_error error{};
	ASSERT_EQ(publisher_workspace_open(workspace.c_str(), &opened, &error),
		PUBLISHER_OK) << error.message;
	publisher_select_options options = {PUBLISHER_LOOSE, nullptr};
	ASSERT_EQ(publisher_workspace_select(opened, "first.bin",
		replacement.c_str(), &options, nullptr, nullptr, &error),
		PUBLISHER_OK) << error.message;
	publisher_workspace_close(&opened);
	command(app, GUI_REFRESH);
	ASSERT_NO_FATAL_FAILURE(finish());
	frozen = publisher_release_info_get(app->reviewed_release);
	ASSERT_NE(frozen, nullptr);
	EXPECT_STREQ(frozen->entries[0].version, original.c_str());
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Verify and publish"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->publish_error.status, PUBLISHER_CONFLICT);
	EXPECT_TRUE(app->publish_review_refreshed);
	EXPECT_EQ(app->modal, MODAL_REVIEW);
	EXPECT_EQ(app->review_page, 1);
	EXPECT_STREQ(app->release_name, "reviewed");
	EXPECT_FALSE(std::filesystem::exists(
		temporary.path / "workspace/releases/snapshots/reviewed.json"));
	frozen = publisher_release_info_get(app->reviewed_release);
	ASSERT_NE(frozen, nullptr);
	EXPECT_STREQ(frozen->entries[0].version, replacement.c_str());
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Verify and publish"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_EQ(app->tab, GUI_TAB_PUBLISHED);
}

TEST_F(GuiWorkflow, VerificationFailurePreservesReviewForAnExplicitRetry)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	add_basket(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	std::string version = app->snapshot->captures[0].version;
	gui_request request = {};
	request.command = GUI_SELECT;
	request.name = "first.bin";
	request.version = version.c_str();
	request.kind = PUBLISHER_LOOSE;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	const char *roots[] = {app->snapshot->repository};
	publisher_version *metadata = nullptr;
	publisher_error error{};
	ASSERT_EQ(publisher_read_version(roots, 1, "first.bin", version.c_str(),
		nullptr, nullptr, &metadata, &error), PUBLISHER_OK)
		<< error.message;
	std::string checksum = publisher_version_info(metadata)->sha256;
	publisher_version_free(&metadata);
	std::filesystem::path object =
		std::filesystem::u8path(roots[0]) / "objects" / checksum;
	std::string original = publisher_test::read(object);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	open_modal(app, MODAL_REVIEW);
	ASSERT_NO_FATAL_FAILURE(finish());
	SDL_strlcpy(app->release_name, "repair", sizeof(app->release_name));
	app->review_page = 2;
	std::string token = app->publish_review_token;
	publisher_test::write(object, "corrupt object");
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Verify and publish"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->publish_error.status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(app->modal, MODAL_REVIEW);
	EXPECT_EQ(app->review_page, 2);
	EXPECT_STREQ(app->release_name, "repair");
	EXPECT_EQ(token, app->publish_review_token);
	EXPECT_FALSE(app->publication_completed);
	EXPECT_FALSE(std::filesystem::exists(
		temporary.path / "workspace/releases/snapshots/repair.json"));
	publisher_test::write(object, original);
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Verify and publish"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_EQ(app->snapshot->verified_local_count, 1u);
	EXPECT_EQ(app->snapshot->verified_external_count, 0u);
	EXPECT_EQ(app->tab, GUI_TAB_PUBLISHED);
}

TEST_F(GuiWorkflow, CompletedPublicationOffersViewInsteadOfRetry)
{
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "consumed";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->tab = GUI_TAB_DRAFT;
	open_modal(app, MODAL_REVIEW);
	ASSERT_NO_FATAL_FAILURE(finish());
	app->publication_completed = 1;
	SDL_strlcpy(app->completed_release, "consumed",
		sizeof(app->completed_release));
	SDL_strlcpy(app->release_name, "different-name",
		sizeof(app->release_name));
	app->publish_error.status = PUBLISHER_IO;
	std::string diagnostic = "Published consumed. " + std::string(700, 'x');
	SDL_strlcpy(app->publish_error.message, diagnostic.c_str(),
		sizeof(app->publish_error.message));
	frame();
	EXPECT_TRUE(find_text("consumed"));
	EXPECT_FALSE(find_text("Verify and publish"));
	struct nk_rect view = {}, close = {};
	ASSERT_TRUE(find_text("View published release", &view));
	ASSERT_TRUE(find_text("Close", &close, true));
	EXPECT_LE(view.y + view.h, 540);
	EXPECT_LE(close.y + close.h, 540);
	ASSERT_NO_FATAL_FAILURE(click_text("View published release"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->tab, GUI_TAB_PUBLISHED);
	EXPECT_STREQ(app->releases_table.focus, "consumed");
	const auto *info = publisher_release_info_get(
		app->release_inspector.manifest);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, "consumed");
}

TEST_F(GuiWorkflow, FreshWorkspaceExplainsRepositoryAndDraftCreation)
{
	std::string next = (temporary.path / "empty-workspace").u8string();
	gui_request request = {};
	request.command = GUI_CREATE;
	request.source = source.c_str();
	request.path = next.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_EQ(publisher_repository_connections_count(
		app->snapshot->repositories), 0u);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	frame();
	EXPECT_TRUE(find_text("Create file repo"));
	EXPECT_FALSE(find_text("Add files..."));
	ASSERT_NO_FATAL_FAILURE(click_text("Draft release"));
	EXPECT_TRUE(find_text("Create release"));
	EXPECT_FALSE(find_text("Loose files"));
	ASSERT_NO_FATAL_FAILURE(click_text("Published releases"));
	EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
	EXPECT_FALSE(std::filesystem::exists(
		temporary.path / "empty-workspace/files"));
}

TEST_F(GuiWorkflow, RepositoryWizardKeepsChoicesUntilCreatingInitialFiles)
{
	std::string next = (temporary.path / "fresh").u8string();
	gui_request request = {};
	request.command = GUI_CREATE;
	request.source = source.c_str();
	request.path = next.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Create file repo"));
	EXPECT_STREQ(app->new_repository_name, "repo-1");
	SDL_strlcpy(app->new_repository_name, "private",
		sizeof(app->new_repository_name));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Next", true));
	ASSERT_EQ(gui_additions_add(&app->pending_files, "first.bin",
		PUBLISHER_COMPRESSION_NEVER,
		GUI_HEADER_NEVER), PUBLISHER_OK);
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Back", true));
	EXPECT_STREQ(app->new_repository_name, "private");
	ASSERT_EQ(app->pending_files.count, 1u);
	EXPECT_EQ(app->pending_files.items[0].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_FALSE(std::filesystem::exists(temporary.path / "fresh/files"));
	ASSERT_NO_FATAL_FAILURE(click_text("Next", true));
	ASSERT_NO_FATAL_FAILURE(click_text("Create repository", true));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_TRUE(app->snapshot->repository_created);
	EXPECT_FALSE(app->snapshot->has_draft);
	EXPECT_STREQ(app->snapshot->repository,
		(temporary.path / "fresh/files/private")
			.generic_u8string().c_str());
	EXPECT_EQ(publisher_repository_versions_count(
		app->snapshot->inventory), 1u);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->tab, GUI_TAB_FILES);
}

TEST_F(GuiWorkflow, InitialHoggCanBeCreatedBeforeAnyRepositoryAndReopened)
{
	std::string next = (temporary.path / "fresh").u8string();
	gui_request request = {};
	request.command = GUI_CREATE;
	request.source = source.c_str();
	request.path = next.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Create release"));
	EXPECT_EQ(app->new_release_latest, 0);
	app->base_file[0] = 0;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Next", true));
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft", true));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_TRUE(app->snapshot->has_draft);
	EXPECT_FALSE(app->snapshot->draft_empty);
	ASSERT_EQ(publisher_strings_count(app->snapshot->archives), 1u);
	EXPECT_STREQ(publisher_strings_data(app->snapshot->archives)[0],
		"piggs/assets.hogg");
	frame();
	struct nk_rect action = {};
	EXPECT_TRUE(inline_action("Loose files", 0, &action));
	EXPECT_FALSE(find_text("Create release"));
	request = {};
	request.command = GUI_OPEN;
	request.path = next.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(app->snapshot->has_draft);
	EXPECT_FALSE(app->snapshot->draft_empty);
	ASSERT_EQ(publisher_strings_count(app->snapshot->archives), 1u);
	EXPECT_STREQ(publisher_strings_data(app->snapshot->archives)[0],
		"piggs/assets.hogg");
	EXPECT_EQ(app->snapshot->repository, nullptr);
}

TEST_F(GuiWorkflow, RepositoryWizardCancelKeepsStorageUntouched)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	open_modal(app, MODAL_NEW_REPOSITORY);
	frame();
	EXPECT_STREQ(app->new_repository_name, "repo-1");
	ASSERT_NO_FATAL_FAILURE(click_text("Next", true));
	ASSERT_EQ(gui_additions_add(&app->pending_files, "first.bin",
		PUBLISHER_COMPRESSION_AUTO), PUBLISHER_OK);
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Cancel", true));
	EXPECT_EQ(app->pending_files.count, 0u);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(publisher_repository_connections_count(
		app->snapshot->repositories), 1u);
	EXPECT_FALSE(std::filesystem::exists(
		temporary.path / "workspace/files/repo-1"));
}

TEST_F(GuiWorkflow, RepositoryWizardSuggestsUnusedAliasAndDirectory)
{
	publisher_workspace *opened = nullptr;
	publisher_error error = {};
	ASSERT_EQ(publisher_workspace_open(workspace.c_str(), &opened, &error),
		PUBLISHER_OK) << error.message;
	std::string other = (temporary.path / "external").u8string();
	ASSERT_EQ(publisher_workspace_repository_add(opened, "repo-1",
		other.c_str(), &error), PUBLISHER_OK) << error.message;
	publisher_workspace_close(&opened);
	std::filesystem::create_directories(
		temporary.path / "workspace/files/repo-2");
	command(app, GUI_REFRESH);
	ASSERT_NO_FATAL_FAILURE(finish());
	open_modal(app, MODAL_NEW_REPOSITORY);
	EXPECT_STREQ(app->new_repository_name, "repo-3");
	EXPECT_FALSE(std::filesystem::exists(
		temporary.path / "workspace/files/repo-3"));
}

TEST_F(GuiWorkflow, InitialCaptureFailureStillShowsTheCreatedRepository)
{
	publisher_test::write(temporary.path / "game/bad.texture",
		std::string(4, '\xff'));
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	open_modal(app, MODAL_NEW_REPOSITORY);
	app->new_repository_page = 1;
	ASSERT_EQ(gui_additions_add(&app->pending_files, "first.bin",
		PUBLISHER_COMPRESSION_AUTO), PUBLISHER_OK);
	ASSERT_EQ(gui_additions_add(&app->pending_files, "bad.texture",
		PUBLISHER_COMPRESSION_AUTO), PUBLISHER_OK);
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Create repository", true));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_NE(app->snapshot->status, PUBLISHER_OK);
	EXPECT_TRUE(app->snapshot->repository_created);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->tab, GUI_TAB_FILES);
	EXPECT_EQ(publisher_repository_versions_count(
		app->snapshot->inventory), 1u);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
	ASSERT_GT(app->activity.count, 0u);
	EXPECT_TRUE(gui_activity_can_retry(
		app->activity.records + app->activity.count - 1,
		app->snapshot->source, app->snapshot->workspace,
		app->snapshot->repository));
}

TEST_F(GuiWorkflow, VersionDetailsFollowLatestFocusAndRetryOnlyOnRequest)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	add_basket(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	const auto *versions =
		publisher_repository_versions_data(app->snapshot->inventory);
	std::string version = versions[0].version;
	std::filesystem::path repository =
		std::filesystem::u8path(app->snapshot->repository);
	std::filesystem::path path =
		repository / "versions" / (version + ".json");
	std::string metadata = publisher_test::read(path);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->focus_region = REGION_ADDED;
	frame();
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	EXPECT_TRUE(app->version_loading);
	frame();
	EXPECT_TRUE(find_text("Loading version details..."));
	gui_ui_key(app, &key);
	EXPECT_STREQ(app->added_table.focus, "second.bin");
	ASSERT_NO_FATAL_FAILURE(finish());
	const auto *info =
		publisher_version_info(app->snapshot->inspected_version);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, "second.bin");
	frame();
	publisher_test::write(path, "corrupt metadata");
	key.key = SDLK_UP;
	gui_ui_key(app, &key);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_NE(app->version_error.status, PUBLISHER_OK);
	EXPECT_FALSE(app->busy);
	frame();
	frame();
	EXPECT_FALSE(app->busy);
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 1180, 820));
	frame();
	publisher_test::write(path, metadata);
	ASSERT_NO_FATAL_FAILURE(click_text("Retry version details"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->version_error.status, PUBLISHER_OK);
	info = publisher_version_info(app->snapshot->inspected_version);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, "first.bin");
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
}

TEST_F(GuiWorkflow, UnknownDraftStateShowsRefreshInsteadOfOnboarding)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	app->snapshot->has_draft = -1;
	frame();
	EXPECT_FALSE(find_text("Create release"));
	EXPECT_TRUE(find_text("Draft view unavailable. Refresh to retry."));
}

TEST_F(GuiWorkflow, ReviewAddsOneBatchWithoutSelectingDraftVersions)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_TRUE(find_text("Destination"));
	EXPECT_TRUE(find_text("Copy repository path"));
	EXPECT_TRUE(find_text("first.bin"));
	EXPECT_TRUE(find_text("second.bin"));
	struct nk_rect first_row = {};
	struct nk_rect second_row = {};
	ASSERT_TRUE(find_text("first.bin", &first_row));
	ASSERT_TRUE(find_text("second.bin", &second_row));
	float unit = row_height(app) +
		app->render.context.style.window.spacing.y;
	EXPECT_FLOAT_EQ(second_row.y - first_row.y, unit * 4);
	struct nk_rect add = {};
	ASSERT_TRUE(find_text("Add selected files (2)", &add));
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->snapshot->capture_count, 0u);
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, add));
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_BUTTON_DOWN,
		add));
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_ADD);
	EXPECT_EQ(app->submitted.addition_count, 2u);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->pending_files.count, 0u);
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_EQ(app->snapshot->capture_count, 2u);
	EXPECT_EQ(app->snapshot->requested_count, 2u);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
}

TEST_F(GuiWorkflow, BusyOrRejectedBatchRetainsReview)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	app->busy = 1;
	add_basket(app);
	EXPECT_EQ(app->modal, MODAL_BASKET);
	EXPECT_EQ(app->pending_files.count, 2u);
	app->busy = 0;
	gui_controller_free(&app->controller);
	add_basket(app);
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->modal, MODAL_BASKET);
	EXPECT_EQ(app->pending_files.count, 2u);
}

TEST_F(GuiWorkflow, RepositoryShowsCaptureAndRefreshActions)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	EXPECT_TRUE(find_text("Add files..."));
	EXPECT_TRUE(find_text("Refresh file repository"));
	EXPECT_FALSE(find_text("Select versions for current draft"));
	EXPECT_FALSE(find_text("Clear selection"));
	EXPECT_FALSE(find_text("Source files"));
	EXPECT_FALSE(find_text("Source root"));
	EXPECT_TRUE(publisher_gui_renderer_draw(&app->render));
}

TEST_F(GuiWorkflow, RepositorySwitchPreservesDraftEditorsAndReleaseReview)
{
	gui_request request = {};
	std::string other = (temporary.path / "public").generic_u8string();
	request.command = GUI_REPOSITORY_ADD;
	request.name = "public";
	request.path = other.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	app->modal = MODAL_NONE;
	app->tab = GUI_TAB_DRAFT;
	app->launch_dirty = 1;
	SDL_strlcpy(app->launch_name, "unsaved.exe", sizeof(app->launch_name));
	app->placement_dirty = 1;
	SDL_strlcpy(app->selected_name, "first.bin",
		sizeof(app->selected_name));
	SDL_strlcpy(app->selected_archive, "piggs/unsaved.hogg",
		sizeof(app->selected_archive));
	SDL_strlcpy(app->release_name, "reviewed", sizeof(app->release_name));
	uint64_t revision = app->snapshot->draft_revision;
	ASSERT_EQ(gui_review_set(&app->review, workspace.c_str(), "reviewed",
		revision), PUBLISHER_OK);
	ASSERT_EQ(gui_keys_add(&app->repository_expanded, "old.bin"),
		PUBLISHER_OK);
	request = {};
	request.command = GUI_REPOSITORY_USE;
	request.name = "public";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_STREQ(app->snapshot->repository, other.c_str());
	EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
	EXPECT_EQ(app->launch_dirty, 1);
	EXPECT_STREQ(app->launch_name, "unsaved.exe");
	EXPECT_EQ(app->placement_dirty, 1);
	EXPECT_STREQ(app->selected_name, "first.bin");
	EXPECT_STREQ(app->selected_archive, "piggs/unsaved.hogg");
	EXPECT_STREQ(app->release_name, "reviewed");
	EXPECT_TRUE(gui_review_matches(&app->review, workspace.c_str(),
		"reviewed", revision));
	EXPECT_EQ(app->pending_files.count, 0u);
	EXPECT_EQ(app->repository_expanded.count, 0u);
}

TEST_F(GuiWorkflow, RepositoryControlsConnectRenameUseAndRemoveAtMinimumSize)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->workspace_mode = GUI_WORKSPACE_CURRENT;
	open_modal(app, MODAL_WORKSPACE);
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Manage repositories...", true));
	ASSERT_EQ(app->modal, MODAL_REPOSITORIES);
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("New connection", true));
	SDL_strlcpy(app->connection_rename, "public",
		sizeof(app->connection_rename));
	std::string other = (temporary.path / "public").generic_u8string();
	SDL_strlcpy(app->connection_path, other.c_str(),
		sizeof(app->connection_path));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Connect repository", true));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_EQ(publisher_repository_connections_count(
		app->snapshot->repositories), 2u);
	EXPECT_STREQ(app->snapshot->repository,
		(temporary.path / "workspace/files")
			.generic_u8string().c_str());
	SDL_strlcpy(app->connection_rename, "shared",
		sizeof(app->connection_rename));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Rename connection", true));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_STREQ(app->connection_name, "shared");
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Use repository", true));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_STREQ(app->snapshot->repository, other.c_str());
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Close", true));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("shared"));
	ASSERT_NO_FATAL_FAILURE(click_text("default", true));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	ASSERT_STREQ(app->snapshot->repository,
		(temporary.path / "workspace/files")
			.generic_u8string().c_str());
	app->tab = GUI_TAB_DRAFT;
	open_modal(app, MODAL_REPOSITORIES);
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("default"));
	ASSERT_NO_FATAL_FAILURE(click_text("shared", true));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Remove connection", true));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_EQ(publisher_repository_connections_count(
		app->snapshot->repositories), 1u);
	EXPECT_FALSE(std::filesystem::exists(temporary.path / "public"));
}

TEST_F(GuiWorkflow, RejectedAddActivityKeepsItsReviewedPrivateDestination)
{
	std::string expected = app->snapshot->repository;
	std::string other = (temporary.path / "public").generic_u8string();
	publisher_workspace *opened = nullptr;
	publisher_error error{};
	ASSERT_EQ(publisher_workspace_open(workspace.c_str(), &opened, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_repository_add(opened, "public",
		other.c_str(), &error), PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_repository_use(opened, "public", &error),
		PUBLISHER_OK) << error.message;
	publisher_workspace_close(&opened);
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	add_basket(app);
	EXPECT_STREQ(app->submitted.repository, expected.c_str());
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_CONFLICT);
	EXPECT_STREQ(app->snapshot->repository, other.c_str());
	ASSERT_GT(app->activity.count, 0u);
	EXPECT_STREQ(app->activity.records[app->activity.count - 1].repository,
		expected.c_str());
	EXPECT_FALSE(std::filesystem::exists(temporary.path / "public"));
}

TEST_F(GuiWorkflow, EscapeCancelsFileReviewWithoutAdding)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_ESCAPE;
	gui_ui_key(app, &key);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->pending_files.count, 0u);
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->snapshot->capture_count, 0u);
}

TEST_F(GuiWorkflow, DraftAndPublishedViewsHaveSeparateTopLevelTabs)
{
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "published";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	frame();
	EXPECT_TRUE(find_text("File repository"));
	EXPECT_TRUE(find_text("Draft release"));
	EXPECT_TRUE(find_text("Published releases"));
	EXPECT_FALSE(find_text("Current draft"));
	EXPECT_TRUE(find_text("Changes only"));
	ASSERT_NO_FATAL_FAILURE(click_text("Published releases"));
	EXPECT_EQ(app->tab, GUI_TAB_PUBLISHED);
	EXPECT_EQ(app->focus_region, REGION_RELEASES);
	EXPECT_FALSE(find_text("Changes only"));
	ASSERT_NO_FATAL_FAILURE(click_text("Draft release"));
	EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
	EXPECT_EQ(app->focus_region, REGION_DRAFT);
	EXPECT_TRUE(find_text("Changes only"));
}

TEST_F(GuiWorkflow, MinimumWindowFitsLabeledFileActions)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	publisher_gui_renderer_begin(&app->render);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	const char *actions[] = {"Add files...", "New file repo...",
		"Refresh file repository"};
	ASSERT_NO_FATAL_FAILURE(readable_actions(actions, 3));
	EXPECT_TRUE(publisher_gui_renderer_draw(&app->render));
}

TEST_F(GuiWorkflow, PublishedInspectorWaitsWithoutDuplicateControls)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "published";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	request = {};
	request.command = GUI_REFRESH;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	table_clear(&app->releases_table);
	gui_release_inspector_clear(&app->release_inspector);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_PUBLISHED;
	frame();
	EXPECT_FALSE(find_text("Inspect release"));
	EXPECT_TRUE(find_text("Release contents"));
	EXPECT_TRUE(find_text("Select a release to view its contents."));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, PublishedMouseAndKeyboardSelectionLoadInline)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	uint64_t revision = app->snapshot->draft_revision;
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_PUBLISHED;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("alpha"));
	EXPECT_EQ(app->submitted.command, GUI_RELEASE);
	EXPECT_TRUE(gui_background_read(app));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_FALSE(find_text("Processing"));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NE(inspected_release(), nullptr);
	EXPECT_STREQ(inspected_release()->name, "alpha");
	EXPECT_EQ(app->snapshot->inspected, nullptr);
	EXPECT_EQ(app->snapshot->draft_revision, revision);
	ASSERT_NO_FATAL_FAILURE(redraw());
	app->focus_region = REGION_RELEASES;
	app->editor_active = 0;
	SDL_KeyboardEvent key = {};
	key.down = true;
	key.key = SDLK_DOWN;
	gui_ui_key(app, &key);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NE(inspected_release(), nullptr);
	EXPECT_STREQ(inspected_release()->name, "beta");
	EXPECT_STREQ(inspected_release()->entrypoint, "first.bin");
	ASSERT_EQ(inspected_release()->run_argument_count, 2u);
	EXPECT_STREQ(inspected_release()->run_arguments[1], "two words");
	key.key = SDLK_RETURN;
	gui_ui_key(app, &key);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, PublishedInspectionSurvivesSameWorkspaceOperations)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	app->tab = GUI_TAB_PUBLISHED;
	ASSERT_TRUE(gui_release_select(app, "alpha"));
	ASSERT_NO_FATAL_FAILURE(finish());
	publisher_release *owned = app->release_inspector.manifest;
	ASSERT_NE(owned, nullptr);
	gui_request request = {};
	request.command = GUI_VERIFY;
	request.release = "alpha";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->release_inspector.manifest, owned);
	request = {};
	request.command = GUI_CHANNEL_SET;
	request.name = "live";
	request.release = "beta";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->release_inspector.manifest, owned);
	EXPECT_STREQ(app->releases_table.focus, "alpha");
	request = {};
	std::string public_repo = (temporary.path / "public").u8string();
	request.command = GUI_REPOSITORY_ADD;
	request.name = "public";
	request.path = public_repo.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(app->release_inspector.manifest, owned);
	request = {};
	request.command = GUI_REPOSITORY_USE;
	request.name = "public";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(app->release_inspector.manifest, owned);
	request = {};
	request.command = GUI_SOURCE;
	request.path = source.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->release_inspector.manifest, owned);
	request = {};
	request.command = GUI_NEW_DRAFT;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->release_inspector.manifest, owned);
	EXPECT_STREQ(app->releases_table.focus, "alpha");
	request = {};
	request.command = GUI_OPEN;
	request.path = workspace.c_str();
	request.source = source.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->release_inspector.manifest, owned);
	EXPECT_STREQ(app->releases_table.focus, "alpha");
	app->tab = GUI_TAB_PUBLISHED;
	uint64_t generation = app->release_inspector.generation;
	request = {};
	request.command = GUI_REFRESH;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NE(inspected_release(), nullptr);
	EXPECT_STREQ(inspected_release()->name, "alpha");
	EXPECT_GT(app->release_inspector.generation, generation);
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiWorkflow, PublishedSelectionPreservesPendingDraftAndQueuedInput)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_PUBLISHED;
	const auto *items = publisher_selections_data(
		app->snapshot->selections);
	const publisher_selection *asset = nullptr;
	for (size_t i = 0; i < publisher_selections_count(
		app->snapshot->selections); ++i)
		if (items[i].kind == PUBLISHER_ASSET)
			asset = items + i;
	ASSERT_NE(asset, nullptr);
	SDL_strlcpy(app->selected_name, asset->name,
		sizeof(app->selected_name));
	SDL_strlcpy(app->selected_version, asset->version,
		sizeof(app->selected_version));
	SDL_strlcpy(app->bound_version, asset->version,
		sizeof(app->bound_version));
	SDL_strlcpy(app->bound_archive, asset->archive,
		sizeof(app->bound_archive));
	SDL_strlcpy(app->selected_archive, "piggs/pending.hogg",
		sizeof(app->selected_archive));
	app->selected_kind = PUBLISHER_ASSET;
	app->placement_dirty = 1;
	ASSERT_TRUE(argument_add(app, "--pending"));
	app->launch_dirty = 1;
	uint64_t revision = app->snapshot->draft_revision;
	publisher_gui_renderer_begin(&app->render);
	std::string queued(NK_INPUT_MAX + 100, 'x');
	SDL_Event input = {};
	input.type = SDL_EVENT_TEXT_INPUT;
	input.text.text = queued.c_str();
	EXPECT_EQ(gui_process_event(app, &input), 0);
	publisher_gui_renderer_end(&app->render);
	size_t pending = app->render.pending_size;
	int text_length = app->render.context.input.keyboard.text_len;
	ASSERT_GT(pending, 0u);
	app->editor_target = 13;
	app->focus_filter = 1;
	ASSERT_TRUE(gui_release_select(app, "alpha"));
	EXPECT_EQ(app->render.pending_size, pending);
	EXPECT_EQ(app->render.context.input.keyboard.text_len, text_length);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->render.pending_size, pending);
	EXPECT_EQ(app->render.context.input.keyboard.text_len, text_length);
	EXPECT_EQ(app->editor_target, 13);
	EXPECT_TRUE(app->focus_filter);
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_STREQ(app->selected_name, "asset.bin");
	EXPECT_STREQ(app->selected_archive, "piggs/pending.hogg");
	ASSERT_EQ(app->argument_count, 3u);
	EXPECT_STREQ(app->arguments[2], "--pending");
	EXPECT_EQ(app->snapshot->draft_revision, revision);
}

TEST_F(GuiWorkflow, PublishedRapidSelectionCoalescesToTheLatestGeneration)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	app->tab = GUI_TAB_PUBLISHED;
	ASSERT_TRUE(gui_release_select(app, "alpha"));
	ASSERT_TRUE(app->busy);
	uint64_t first = app->release_inspector.inflight_generation;
	ASSERT_TRUE(gui_release_select(app, "beta"));
	ASSERT_TRUE(gui_release_select(app, "alpha"));
	EXPECT_GT(app->release_inspector.generation, first);
	EXPECT_TRUE(app->release_inspector.pending);
	EXPECT_EQ(app->release_inspector.manifest, nullptr);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NE(inspected_release(), nullptr);
	EXPECT_STREQ(inspected_release()->name, "alpha");
	EXPECT_EQ(app->release_inspector.loaded_generation,
		app->release_inspector.generation);
	EXPECT_FALSE(app->release_inspector.pending);
	EXPECT_FALSE(app->release_inspector.loading);
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiWorkflow, PublishedQueuedSelectionResumesWhenReturningToItsTab)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_PUBLISHED;
	ASSERT_TRUE(gui_release_select(app, "alpha"));
	ASSERT_TRUE(gui_release_select(app, "beta"));
	app->tab = GUI_TAB_DRAFT;
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_TRUE(app->release_inspector.pending);
	EXPECT_FALSE(app->release_inspector.loading);
	EXPECT_EQ(app->release_inspector.manifest, nullptr);
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Published releases"));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NE(inspected_release(), nullptr);
	EXPECT_STREQ(inspected_release()->name, "beta");
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiWorkflow, PublishedQueuedSelectionResumesAfterClosingADialog)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_PUBLISHED;
	ASSERT_TRUE(gui_release_select(app, "alpha"));
	ASSERT_TRUE(gui_release_select(app, "beta"));
	app->workspace_mode = GUI_WORKSPACE_CURRENT;
	open_modal(app, MODAL_WORKSPACE);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_TRUE(app->release_inspector.pending);
	EXPECT_FALSE(app->release_inspector.loading);
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Close", true));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NE(inspected_release(), nullptr);
	EXPECT_STREQ(inspected_release()->name, "beta");
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiWorkflow, PublishedReadKeepsContextWhenMetadataRefreshRunsOutOfMemory)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	app->tab = GUI_TAB_PUBLISHED;
	publisher_error error = {};
	ASSERT_EQ(gui_release_inspector_select(&app->release_inspector,
		workspace.c_str(), "alpha", 0, &error), PUBLISHER_OK);
	ASSERT_NE(gui_release_inspector_started(&app->release_inspector), 0u);
	app->placement_dirty = 1;
	SDL_strlcpy(app->selected_name, "pending.bin",
		sizeof(app->selected_name));
	ASSERT_TRUE(argument_add(app, "--pending"));
	app->launch_dirty = 1;
	gui_snapshot *original = app->snapshot;
	uint64_t revision = original->draft_revision;
	gui_snapshot *partial = (gui_snapshot *)calloc(1, sizeof(*partial));
	ASSERT_NE(partial, nullptr);
	partial->command = GUI_RELEASE;
	partial->status = PUBLISHER_OK;
	partial->refresh_error.status = PUBLISHER_MEMORY;
	std::string releases = (temporary.path / "workspace/releases")
		.u8string();
	ASSERT_EQ(publisher_read_release(releases.c_str(), "alpha", nullptr,
		nullptr, &partial->inspected, &error), PUBLISHER_OK)
		<< error.message;
	app->busy = 1;
	app->submitted.command = GUI_RELEASE;
	app->submitted.name = "alpha";
	complete_controller_snapshot(app, partial);
	ASSERT_EQ(app->snapshot, original);
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	ASSERT_NE(inspected_release(), nullptr);
	EXPECT_STREQ(inspected_release()->name, "alpha");
	EXPECT_EQ(app->snapshot->draft_revision, revision);
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_STREQ(app->selected_name, "pending.bin");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_STREQ(app->arguments[app->argument_count - 1], "--pending");
	EXPECT_FALSE(app->busy);
	EXPECT_FALSE(app->activity_expanded);
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiWorkflow, PublishedFailedReadKeepsCacheWhenContextRefreshFails)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	app->tab = GUI_TAB_PUBLISHED;
	ASSERT_TRUE(gui_release_select(app, "alpha"));
	ASSERT_NO_FATAL_FAILURE(finish());
	gui_snapshot *original = app->snapshot;
	publisher_release *cached = app->release_inspector.manifest;
	ASSERT_NE(cached, nullptr);
	publisher_error error = {};
	ASSERT_EQ(gui_release_inspector_select(&app->release_inspector,
		workspace.c_str(), "alpha", 1, &error), PUBLISHER_OK);
	ASSERT_NE(gui_release_inspector_started(&app->release_inspector), 0u);
	gui_snapshot *partial = (gui_snapshot *)calloc(1, sizeof(*partial));
	ASSERT_NE(partial, nullptr);
	partial->command = GUI_RELEASE;
	partial->status = PUBLISHER_NOT_FOUND;
	partial->error.status = PUBLISHER_NOT_FOUND;
	SDL_strlcpy(partial->error.message, "Manifest is unavailable.",
		sizeof(partial->error.message));
	partial->refresh_error.status = PUBLISHER_MEMORY;
	app->busy = 1;
	app->submitted.command = GUI_RELEASE;
	app->submitted.name = "alpha";
	complete_controller_snapshot(app, partial);
	ASSERT_EQ(app->snapshot, original);
	EXPECT_EQ(app->release_inspector.manifest, cached);
	EXPECT_EQ(app->release_inspector.error.status, PUBLISHER_NOT_FOUND);
	EXPECT_STREQ(app->release_inspector.error.message,
		"Manifest is unavailable.");
	EXPECT_FALSE(app->release_inspector.pending);
	EXPECT_FALSE(app->release_inspector.loading);
	EXPECT_FALSE(app->activity_expanded);
	EXPECT_EQ(app->modal, MODAL_NONE);
	gui_release_pump(app);
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, PublishedLoadFailureWaitsForRetryAndRemovalClearsSelection)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_PUBLISHED;
	auto manifest = temporary.path /
		"workspace/releases/snapshots/alpha.json";
	std::string bytes = publisher_test::read(manifest);
	publisher_test::write(manifest, "broken manifest");
	ASSERT_TRUE(gui_release_select(app, "alpha"));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_NE(app->release_inspector.error.status, PUBLISHER_OK);
	EXPECT_EQ(app->release_inspector.manifest, nullptr);
	EXPECT_EQ(app->modal, MODAL_NONE);
	uint64_t generation = app->release_inspector.generation;
	for (int i = 0; i < 3; ++i) {
		frame();
		EXPECT_FALSE(app->busy);
		EXPECT_TRUE(find_text("Retry"));
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	}
	EXPECT_EQ(app->release_inspector.generation, generation);
	publisher_test::write(manifest, bytes);
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Retry"));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NE(inspected_release(), nullptr);
	EXPECT_STREQ(inspected_release()->name, "alpha");
	ASSERT_TRUE(std::filesystem::remove(manifest));
	gui_request request = {};
	request.command = GUI_REFRESH;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->release_inspector.name, nullptr);
	EXPECT_EQ(app->release_inspector.manifest, nullptr);
	EXPECT_EQ(app->releases_table.focus, nullptr);
	frame();
	EXPECT_TRUE(find_text("Select a release to view its contents."));
}

TEST_F(GuiWorkflow, PublishedCancellationRequiresRetryAndWorkspaceSwitchClears)
{
	ASSERT_NO_FATAL_FAILURE(published_pair());
	app->tab = GUI_TAB_PUBLISHED;
	ASSERT_TRUE(gui_release_select(app, "alpha"));
	ASSERT_TRUE(app->busy);
	gui_release_cancel(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(app->release_inspector.cancelled);
	EXPECT_FALSE(app->release_inspector.pending);
	EXPECT_EQ(app->release_inspector.manifest, nullptr);
	gui_release_pump(app);
	EXPECT_FALSE(app->busy);
	gui_release_retry(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NE(inspected_release(), nullptr);
	EXPECT_STREQ(inspected_release()->name, "alpha");
	std::string next = (temporary.path / "other-workspace").u8string();
	gui_request request = {};
	request.command = GUI_CREATE;
	request.path = next.c_str();
	request.source = source.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_EQ(app->release_inspector.manifest, nullptr);
	EXPECT_EQ(app->release_inspector.name, nullptr);
	EXPECT_EQ(app->release_inspector.workspace, nullptr);
}

TEST_F(GuiWorkflow, MinimumPublishedToolbarExplainsUnavailableSelections)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "published";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	table_clear(&app->releases_table);
	gui_release_inspector_clear(&app->release_inspector);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->tab = GUI_TAB_PUBLISHED;
	frame();
	const char *actions[] = {"Verify content",
		"Create channel...", "Remove channel", "Refresh"};
	ASSERT_NO_FATAL_FAILURE(readable_actions(actions, 4));
	EXPECT_FALSE(find_text("Inspect release"));
	const char *disabled[] = {"Verify content", "Remove channel"};
	for (size_t i = 0; i < 2; ++i) {
		SCOPED_TRACE(disabled[i]);
		ASSERT_NO_FATAL_FAILURE(hover_text(disabled[i]));
		EXPECT_TRUE(find_text(i == 1 ? "Select a channel to remove."
			: "Select a published release first."));
		ASSERT_NO_FATAL_FAILURE(click_text(disabled[i]));
		EXPECT_FALSE(app->busy);
		EXPECT_EQ(app->modal, MODAL_NONE);
	}
	EXPECT_TRUE(find_text("published"));
}

TEST_F(GuiWorkflow, ReviewedOptionsAreSubmittedAsOneTypedBatch)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	app->pending_files.items[0].compression = PUBLISHER_COMPRESSION_NEVER;
	app->pending_files.items[0].header_policy = GUI_HEADER_NEVER;
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Add selected files (2)"));
	EXPECT_EQ(app->pending_files.count, 0u);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	ASSERT_EQ(app->snapshot->add_result_count, 2u);
	EXPECT_EQ(app->snapshot->add_results[0].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(app->snapshot->add_results[0].header_policy,
		GUI_HEADER_NEVER);
	EXPECT_EQ(app->snapshot->add_results[1].compression,
		PUBLISHER_COMPRESSION_AUTO);
	EXPECT_EQ(app->snapshot->add_results[1].header_policy, GUI_HEADER_AUTO);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
}

TEST_F(GuiWorkflow, BatchPoliciesApplyToAllRowsAndPermitRowOverrides)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	app->pending_files.items[0].compression = PUBLISHER_COMPRESSION_NEVER;
	app->pending_files.items[0].header_policy = GUI_HEADER_NEVER;
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	frame();
	EXPECT_TRUE(find_text("Compression: Mixed"));
	EXPECT_TRUE(find_text("Cached header: Mixed"));
	ASSERT_NO_FATAL_FAILURE(click_text("Cached header: Mixed"));
	ASSERT_NO_FATAL_FAILURE(click_text("Cached header: Never", true));
	EXPECT_EQ(app->pending_files.items[0].header_policy, GUI_HEADER_NEVER);
	EXPECT_EQ(app->pending_files.items[1].header_policy, GUI_HEADER_NEVER);
	ASSERT_NO_FATAL_FAILURE(click_text("Compression: Mixed"));
	ASSERT_NO_FATAL_FAILURE(click_text("Compression: Never", true));
	EXPECT_EQ(app->pending_files.items[0].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(app->pending_files.items[1].compression,
		PUBLISHER_COMPRESSION_NEVER);
	ASSERT_NO_FATAL_FAILURE(click_text("Never compress"));
	ASSERT_NO_FATAL_FAILURE(click_text("Auto compression", true));
	EXPECT_EQ(app->pending_files.items[0].compression,
		PUBLISHER_COMPRESSION_AUTO);
	EXPECT_EQ(app->pending_files.items[1].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_TRUE(find_text("Compression: Mixed"));
	EXPECT_EQ(app->pending_files.items[0].header_policy, GUI_HEADER_NEVER);
	EXPECT_EQ(app->pending_files.items[1].header_policy, GUI_HEADER_NEVER);
	ASSERT_NO_FATAL_FAILURE(click_text("Header: Never"));
	ASSERT_NO_FATAL_FAILURE(click_text("Header: Auto", true));
	EXPECT_EQ(app->pending_files.items[0].header_policy, GUI_HEADER_AUTO);
	EXPECT_EQ(app->pending_files.items[1].header_policy, GUI_HEADER_NEVER);
	EXPECT_TRUE(find_text("Cached header: Mixed"));
}

TEST_F(GuiWorkflow, RemovingReviewedRowPreservesOtherPolicies)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	app->pending_files.items[1].compression = PUBLISHER_COMPRESSION_NEVER;
	app->pending_files.items[1].header_policy = GUI_HEADER_NEVER;
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	frame();
	ASSERT_NO_FATAL_FAILURE(hover_inline("first.bin"));
	EXPECT_TRUE(find_text("Remove first.bin from capture review"));
	ASSERT_NO_FATAL_FAILURE(click_inline("first.bin"));
	ASSERT_EQ(app->pending_files.count, 1u);
	EXPECT_STREQ(app->pending_files.items[0].source, "second.bin");
	EXPECT_EQ(app->pending_files.items[0].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(app->pending_files.items[0].header_policy, GUI_HEADER_NEVER);
	EXPECT_TRUE(find_text("Add selected files (1)"));
	ASSERT_NO_FATAL_FAILURE(click_text("Cancel"));
	EXPECT_EQ(app->pending_files.count, 0u);
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, MinimumReviewShowsPoliciesLogicalNamesAndAddAction)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	ASSERT_EQ(gui_additions_add(&app->pending_files, "data/first.bin",
		PUBLISHER_COMPRESSION_AUTO), PUBLISHER_OK);
	app->modal = MODAL_BASKET;
	frame();
	EXPECT_TRUE(find_text("data/first.bin"));
	EXPECT_TRUE(find_text("Logical name"));
	EXPECT_TRUE(find_text("first.bin"));
	EXPECT_TRUE(find_text("Compression: Auto"));
	EXPECT_TRUE(find_text("Auto compression"));
	EXPECT_TRUE(find_text("Cached header: Auto"));
	EXPECT_TRUE(find_text("Header: Auto"));
	EXPECT_TRUE(find_text("Add selected files (1)"));
	const char *labels[] = {"Compression: Auto",
		"Cached header: Auto", "Auto compression",
		"Header: Auto", "Add selected files (1)", "Cancel"};
	const struct nk_user_font *font = app->render.context.style.font;
	for (const char *text : labels) {
		struct nk_rect bounds = {};
		ASSERT_TRUE(find_text(text, &bounds)) << text;
		float width = font->width(font->userdata, font->height,
			text, (int)strlen(text));
		EXPECT_GE(bounds.w + 1, width) << text;
		EXPECT_GE(bounds.y, 0) << text;
		EXPECT_LE(bounds.y + bounds.h, 540) << text;
	}
	struct nk_rect remove = {};
	ASSERT_TRUE(inline_action("first.bin", 0, &remove));
	EXPECT_GE(remove.y, 0);
	EXPECT_LE(remove.y + remove.h, 540);
	ASSERT_NO_FATAL_FAILURE(click_text("first.bin", true));
	ASSERT_NO_FATAL_FAILURE(replace_focused_text("local/first.bin"));
	EXPECT_STREQ(app->pending_files.items[0].name, "local/first.bin");
	EXPECT_TRUE(find_text("local/first.bin"));
}

TEST_F(GuiWorkflow, NewReleaseMenuKeepsActivePathsAndCancelPreservesDraft)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	SDL_strlcpy(app->workspace, "stale-workspace", sizeof(app->workspace));
	SDL_strlcpy(app->base_file, "stale-base.json", sizeof(app->base_file));
	SDL_strlcpy(app->source, "stale-source", sizeof(app->source));
	SDL_strlcpy(app->repository, "stale-repository",
		sizeof(app->repository));
	app->workspace_mode = GUI_WORKSPACE_CHOOSE;
	app->discard_edits = 1;
	app->launch_dirty = 1;
	app->placement_dirty = 1;
	SDL_strlcpy(app->launch_name, "unsaved.exe", sizeof(app->launch_name));
	SDL_strlcpy(app->selected_archive, "piggs/unsaved.hogg",
		sizeof(app->selected_archive));
	ASSERT_TRUE(argument_add(app, "--unsaved"));
	ASSERT_EQ(gui_review_set(&app->review, workspace.c_str(), "reviewed",
		app->snapshot->draft_revision), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(empty_release_summary());
	EXPECT_EQ(app->new_release_page, 1);
	EXPECT_EQ(app->workspace_mode, GUI_WORKSPACE_CHOOSE);
	EXPECT_EQ(app->discard_edits, 0);
	EXPECT_STREQ(app->workspace, "stale-workspace");
	EXPECT_STREQ(app->base_file, "");
	EXPECT_STREQ(app->source, "stale-source");
	EXPECT_STREQ(app->repository, "stale-repository");
	EXPECT_FALSE(find_text("Active workspace"));
	EXPECT_FALSE(find_text("Copy full path"));
	EXPECT_FALSE(find_text(workspace.c_str()));
	EXPECT_TRUE(find_text("Replace current draft"));
	EXPECT_TRUE(has_text("This replaces the current draft."));
	EXPECT_TRUE(has_text("Published releases"));
	EXPECT_FALSE(find_text("stale-workspace"));
	EXPECT_FALSE(find_text("stale-source"));
	EXPECT_FALSE(find_text("stale-repository"));
	EXPECT_FALSE(find_text("Automatic workspace location:"));
	EXPECT_TRUE(find_text("Create draft"));
	EXPECT_FALSE(find_text("Open or create workspace"));
	EXPECT_FALSE(find_text("Base release file"));
	ASSERT_NO_FATAL_FAILURE(click_text("Cancel", true));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_FALSE(app->busy);
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_STREQ(app->launch_name, "unsaved.exe");
	EXPECT_STREQ(app->selected_archive, "piggs/unsaved.hogg");
	ASSERT_EQ(app->argument_count, 1u);
	EXPECT_STREQ(app->arguments[0], "--unsaved");
	EXPECT_TRUE(gui_review_matches(&app->review, workspace.c_str(),
		"reviewed", app->snapshot->draft_revision));
}

TEST_F(GuiWorkflow, ImportedNewDraftReplacesActiveDraftAndKeepsRepository)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	add_basket(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(original_draft());
	app->launch_dirty = 1;
	app->placement_dirty = 1;
	SDL_strlcpy(app->launch_name, "unsaved.exe", sizeof(app->launch_name));
	SDL_strlcpy(app->selected_archive, "piggs/unsaved.hogg",
		sizeof(app->selected_archive));
	ASSERT_TRUE(argument_add(app, "--unsaved"));
	ASSERT_EQ(gui_keys_add(&app->draft_table.selected, "first.bin"),
		PUBLISHER_OK);
	ASSERT_EQ(gui_review_set(&app->review, workspace.c_str(), "reviewed",
		app->snapshot->draft_revision), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(downloaded_base());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	std::string repository = app->snapshot->repository;
	ASSERT_NO_FATAL_FAILURE(begin_new_release());
	EXPECT_STREQ(app->base_file, "");
	EXPECT_TRUE(find_text("Release to copy (optional)"));
	SDL_strlcpy(app->base_file, base_path.c_str(), sizeof(app->base_file));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Next"));
	EXPECT_STREQ(app->base_file, base_path.c_str());
	EXPECT_FALSE(has_text("downloaded.json"));
	ASSERT_NO_FATAL_FAILURE(click_text("Replace current draft"));
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_NEW_DRAFT);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	EXPECT_STREQ(app->snapshot->source, source.c_str());
	EXPECT_STREQ(app->snapshot->repository, repository.c_str());
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 3u);
	EXPECT_EQ(publisher_changes_count(app->snapshot->changes), 2u);
	const auto *selected = publisher_selections_data(
		app->snapshot->selections);
	EXPECT_EQ(base_version.substr(0, 64), selected[0].name);
	EXPECT_STREQ(selected[0].version, base_version.c_str());
	const auto *launch = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_STREQ(launch->entrypoint, "base.bin");
	ASSERT_EQ(launch->run_argument_count, 1u);
	EXPECT_STREQ(launch->run_arguments[0], "--base");
	EXPECT_EQ(app->snapshot->capture_count, 2u);
	EXPECT_EQ(publisher_repository_versions_count(app->snapshot->inventory),
		2u);
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_FALSE(app->placement_dirty);
	EXPECT_STREQ(app->selected_archive, "");
	EXPECT_STREQ(app->launch_name, "base.bin");
	ASSERT_EQ(app->argument_count, 1u);
	EXPECT_STREQ(app->arguments[0], "--base");
	EXPECT_EQ(app->draft_table.selected.count, 0u);
	EXPECT_FALSE(app->review.valid);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
	EXPECT_EQ(app->focus_region, REGION_DRAFT);
	EXPECT_EQ(app->inspector_region, REGION_DRAFT);
}

TEST_F(GuiWorkflow, NoBaseWizardReplacesCurrentDraftWithoutChangingContext)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	const char *arguments[] = {"--old"};
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	request.items = arguments;
	request.count = 1;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	app->launch_dirty = 1;
	app->placement_dirty = 1;
	ASSERT_EQ(gui_review_set(&app->review, workspace.c_str(), "reviewed",
		app->snapshot->draft_revision), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	std::string repository = app->snapshot->repository;
	ASSERT_NO_FATAL_FAILURE(empty_release_summary());
	EXPECT_TRUE(find_text("Replace current draft"));
	EXPECT_STREQ(app->base_file, "");
	EXPECT_FALSE(find_text("No base release"));
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	EXPECT_FALSE(app->busy);
	ASSERT_NO_FATAL_FAILURE(click_text("Replace current draft"));
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	EXPECT_STREQ(app->snapshot->source, source.c_str());
	EXPECT_STREQ(app->snapshot->repository, repository.c_str());
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
	ASSERT_EQ(publisher_changes_count(app->snapshot->changes), 1u);
	EXPECT_STREQ(publisher_changes_data(app->snapshot->changes)[0].name,
		"(archive layout)");
	ASSERT_EQ(publisher_strings_count(app->snapshot->archives), 1u);
	EXPECT_STREQ(publisher_strings_data(app->snapshot->archives)[0],
		"piggs/assets.hogg");
	const auto *launch = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_EQ(launch->entrypoint, nullptr);
	EXPECT_EQ(launch->run_argument_count, 0u);
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_FALSE(app->placement_dirty);
	EXPECT_STREQ(app->launch_name, "");
	EXPECT_EQ(app->argument_count, 0u);
	EXPECT_FALSE(app->review.valid);
	EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiWorkflow, OptionalNoBaseWizardFitsTheMinimumWindowSize)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	ASSERT_NO_FATAL_FAILURE(begin_new_release());
	EXPECT_TRUE(has_text("Choose a release to copy"));
	EXPECT_TRUE(has_text("A release records"));
	EXPECT_TRUE(find_text("Release to copy (optional)"));
	EXPECT_FALSE(find_text("Choose workspace release"));
	EXPECT_FALSE(find_text("Active workspace"));
	EXPECT_FALSE(find_text("Copy full path"));
	EXPECT_STREQ(app->base_file, "");
	ASSERT_NO_FATAL_FAILURE(click_text("Next"));
	ASSERT_EQ(app->new_release_page, 1);
	EXPECT_TRUE(find_text("Choose file versions for the release"));
	EXPECT_TRUE(has_text("Adding a file includes"));
	EXPECT_TRUE(has_text("This option selects"));
	EXPECT_TRUE(has_text("Leave it off"));
	EXPECT_FALSE(find_text("Release to copy"));
	EXPECT_FALSE(find_text("No base release"));
	EXPECT_FALSE(find_text("Active workspace"));
	EXPECT_FALSE(find_text("Copy full path"));
	EXPECT_FALSE(find_text("Open or create workspace"));
	const char *labels[] = {
		"Add or replace with latest versions of every repository "
		"file", "Replace current draft", "Create draft", "Cancel",
		"Back"
	};
	const struct nk_user_font *font = app->render.context.style.font;
	for (const char *label : labels) {
		struct nk_rect bounds = {};
		ASSERT_TRUE(find_text(label, &bounds, true));
		float width = font->width(font->userdata, font->height,
			label, (int)strlen(label));
		EXPECT_GE(bounds.w + 1, width) << label;
		EXPECT_GE(bounds.y, 0) << label;
		EXPECT_LE(bounds.y + bounds.h, 540) << label;
	}
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	EXPECT_FALSE(app->busy);
	ASSERT_NO_FATAL_FAILURE(click_text("Replace current draft"));
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
	EXPECT_EQ(app->editor_total, 0);
	EXPECT_FALSE(find_text("Workspace (optional)"));
	EXPECT_FALSE(find_text("Source directory"));
}

TEST_F(GuiWorkflow, FailedImportKeepsCurrentDraftAndRetainsCorrectionFields)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	app->launch_dirty = 1;
	app->placement_dirty = 1;
	SDL_strlcpy(app->launch_name, "unsaved.exe", sizeof(app->launch_name));
	SDL_strlcpy(app->selected_archive, "piggs/unsaved.hogg",
		sizeof(app->selected_archive));
	ASSERT_TRUE(argument_add(app, "--unsaved"));
	ASSERT_EQ(gui_review_set(&app->review, workspace.c_str(), "reviewed",
		app->snapshot->draft_revision), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_NO_FATAL_FAILURE(begin_new_release());
	std::string invalid = (temporary.path / "invalid.json").u8string();
	publisher_test::write(std::filesystem::u8path(invalid), "invalid");
	SDL_strlcpy(app->base_file, invalid.c_str(), sizeof(app->base_file));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Next"));
	ASSERT_NO_FATAL_FAILURE(click_text("Replace current draft"));
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_NE(app->snapshot->status, PUBLISHER_OK);
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_EQ(app->modal, MODAL_NEW_RELEASE);
	EXPECT_EQ(app->new_release_page, 1);
	EXPECT_STREQ(app->base_file, invalid.c_str());
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_STREQ(app->launch_name, "unsaved.exe");
	EXPECT_STREQ(app->selected_archive, "piggs/unsaved.hogg");
	ASSERT_EQ(app->argument_count, 1u);
	EXPECT_STREQ(app->arguments[0], "--unsaved");
	EXPECT_TRUE(gui_review_matches(&app->review, workspace.c_str(),
		"reviewed", app->snapshot->draft_revision));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Cancel", true));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
}

TEST_F(GuiWorkflow, EmptyDraftWithUnsavedLaunchRequiresAcknowledgement)
{
	ASSERT_NO_FATAL_FAILURE(dirty_empty_draft_requires_ack(1, 0));
}

TEST_F(GuiWorkflow, EmptyDraftWithUnsavedPlacementRequiresAcknowledgement)
{
	ASSERT_NO_FATAL_FAILURE(dirty_empty_draft_requires_ack(0, 1));
}

TEST_F(GuiWorkflow, CleanEmptyDraftCanBeCreatedWithoutAcknowledgement)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_NO_FATAL_FAILURE(empty_release_summary());
	EXPECT_FALSE(find_text("Replace current draft"));
	EXPECT_EQ(app->editor_total, 0);
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_NEW_DRAFT);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK);
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
}

TEST_F(GuiWorkflow, CleanArchiveOnlyBaseRequiresReplacementAcknowledgement)
{
	const char *archives[] = {"piggs/empty.hogg"};
	publisher_release_info base = {};
	base.name = "base";
	base.archives = archives;
	base.archive_count = 1;
	std::string directory = (temporary.path / "archive-base").u8string();
	publisher_error error = {};
	ASSERT_EQ(publisher_write_release(directory.c_str(), &base,
		nullptr, nullptr, &error), PUBLISHER_OK) << error.message;
	std::string manifest = (temporary.path /
		"archive-base/snapshots/base.json").u8string();
	gui_request request = {};
	request.command = GUI_NEW_DRAFT;
	request.base_file = manifest.c_str();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	request = {};
	request.command = GUI_COMMIT;
	request.name = "archives";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	const auto *published = publisher_release_info_get(
		app->release_inspector.manifest);
	ASSERT_NE(published, nullptr);
	ASSERT_EQ(published->archive_count, 1u);
	EXPECT_STREQ(published->archives[0], "piggs/empty.hogg");
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
	ASSERT_EQ(publisher_changes_count(app->snapshot->changes), 0u);
	ASSERT_FALSE(app->launch_dirty);
	ASSERT_FALSE(app->placement_dirty);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_NO_FATAL_FAILURE(empty_release_summary());
	ASSERT_TRUE(find_text("Replace current draft"));
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	EXPECT_FALSE(app->busy);
	ASSERT_NO_FATAL_FAILURE(click_text("Cancel", true));
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
}

TEST_F(GuiWorkflow, WorkspaceCreationOmitsStaleBaseImportSettings)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->workspace_mode = GUI_WORKSPACE_CHOOSE;
	app->new_release_page = 1;
	app->new_release_latest = 1;
	open_modal(app, MODAL_WORKSPACE);
	std::string next =
		(temporary.path / "new-workspace").generic_u8string();
	SDL_strlcpy(app->workspace, next.c_str(), sizeof(app->workspace));
	SDL_strlcpy(app->base_file, "missing-stale-base.json",
		sizeof(app->base_file));
	frame();
	EXPECT_FALSE(find_text("Import base (optional)"));
	EXPECT_FALSE(find_text("Base release file"));
	ASSERT_NO_FATAL_FAILURE(click_text("Open or create workspace", true));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	EXPECT_STREQ(app->snapshot->workspace, next.c_str());
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
}

TEST_F(GuiWorkflow, NewReleaseButtonOpensCopyStepWithoutChangingDraft)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("New release..."));
	EXPECT_EQ(app->modal, MODAL_NEW_RELEASE);
	EXPECT_EQ(app->new_release_page, 0);
	EXPECT_EQ(app->new_release_latest, 1);
	EXPECT_TRUE(has_text("Choose a release to copy"));
	EXPECT_TRUE(has_text("A release records"));
	EXPECT_FALSE(find_text("1. Copy a release"));
	EXPECT_TRUE(find_text("Release to copy (optional)"));
	EXPECT_FALSE(find_text("Choose workspace release"));
	EXPECT_FALSE(find_text("Active workspace"));
	EXPECT_FALSE(find_text("Copy full path"));
	EXPECT_FALSE(find_text("Empty draft..."));
	EXPECT_FALSE(find_text("Import base..."));
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, WizardPrefillsPublishedBaseAndPreservesBackChoices)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "published";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	ASSERT_STREQ(app->snapshot->default_base, "published");
	uint64_t revision = app->snapshot->draft_revision;
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_NO_FATAL_FAILURE(begin_new_release());
	EXPECT_STREQ(app->base_file, "published");
	app->base_file[0] = 0;
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_STREQ(app->base_file, "");
	ASSERT_NO_FATAL_FAILURE(click_text("Next"));
	ASSERT_EQ(app->new_release_page, 1);
	EXPECT_FALSE(find_text("No base release"));
	EXPECT_EQ(app->new_release_latest, 1);
	ASSERT_NO_FATAL_FAILURE(click_text("Replace current draft"));
	EXPECT_EQ(app->discard_edits, 1);
	ASSERT_NO_FATAL_FAILURE(click_text(
		"Add or replace with latest versions of every repository "
		"file"));
	EXPECT_EQ(app->new_release_latest, 0);
	EXPECT_EQ(app->discard_edits, 0);
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	EXPECT_FALSE(app->busy);
	ASSERT_NO_FATAL_FAILURE(click_text("Back"));
	EXPECT_EQ(app->new_release_page, 0);
	EXPECT_STREQ(app->base_file, "");
	EXPECT_EQ(app->new_release_latest, 0);
	SDL_strlcpy(app->base_file, "published", sizeof(app->base_file));
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_STREQ(app->base_file, "published");
	ASSERT_NO_FATAL_FAILURE(click_text("Next"));
	EXPECT_EQ(app->new_release_page, 1);
	EXPECT_STREQ(app->base_file, "published");
	EXPECT_FALSE(find_text("published"));
	EXPECT_EQ(app->new_release_latest, 0);
	EXPECT_EQ(app->discard_edits, 0);
	ASSERT_NO_FATAL_FAILURE(click_text("Cancel", true));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->snapshot->draft_revision, revision);
	EXPECT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_STREQ(app->snapshot->default_base, "published");
}

TEST_F(GuiWorkflow, WizardCreatesFromTypedWorkspaceReleaseWithoutLatest)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	std::string expected = publisher_selections_data(
		app->snapshot->selections)[0].version;
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "published";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	request = {};
	request.command = GUI_REMOVE;
	request.name = "first.bin";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_NO_FATAL_FAILURE(begin_new_release());
	SDL_strlcpy(app->base_file, "published", sizeof(app->base_file));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Next"));
	ASSERT_NO_FATAL_FAILURE(click_text(
		"Add or replace with latest versions of every repository "
		"file"));
	ASSERT_NO_FATAL_FAILURE(click_text("Replace current draft"));
	ASSERT_NO_FATAL_FAILURE(click_text("Create draft"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 1u);
	EXPECT_EQ(expected.substr(0, 64), publisher_selections_data(
		app->snapshot->selections)[0].name);
	EXPECT_EQ(publisher_changes_count(app->snapshot->changes), 0u);
	EXPECT_STREQ(app->snapshot->workspace, workspace.c_str());
}

TEST_F(GuiWorkflow, DefaultLookupWarningAllowsManualBaseAndKeepsOtherErrors)
{
	ASSERT_NO_FATAL_FAILURE(downloaded_base());
	app->snapshot->default_base_error.status = PUBLISHER_IO;
	SDL_strlcpy(app->snapshot->default_base_error.message,
		"Default base is unavailable",
		sizeof(app->snapshot->default_base_error.message));
	app->error = 1;
	SDL_strlcpy(app->message, "Previous operation error",
		sizeof(app->message));
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_NO_FATAL_FAILURE(begin_new_release());
	EXPECT_TRUE(has_text("Default base is unavailable"));
	SDL_strlcpy(app->base_file, base_path.c_str(), sizeof(app->base_file));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Next"));
	EXPECT_EQ(app->new_release_page, 1);
	EXPECT_STREQ(app->base_file, base_path.c_str());
	EXPECT_FALSE(app->busy);
	EXPECT_STREQ(app->message, "Previous operation error");
	ASSERT_NO_FATAL_FAILURE(click_text("Cancel", true));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_STREQ(app->message, "Previous operation error");
}

TEST_F(GuiWorkflow, WorkspaceHeaderFitsInsideTheMinimumWindow)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	frame();
	const char *header[] = {"Workspace...", "workspace", "File repository",
		"Draft release", "Published releases"};
	ASSERT_NO_FATAL_FAILURE(readable_actions(header, 5));
	EXPECT_FALSE(find_text("Help"));
}

TEST_F(GuiWorkflow, ActivityShowsSelectableRecordedOperations)
{
	command(app, GUI_REFRESH);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->activity.count, 2u);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->activity_expanded = 1;
	frame();
	ASSERT_NO_FATAL_FAILURE(redraw());
	std::string first;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *text = (const struct nk_command_text *)command;
		std::string drawn(text->string, text->length);
		if (drawn.find("Open workspace:") == 0)
			first = drawn;
	}
	ASSERT_FALSE(first.empty());
	ASSERT_NO_FATAL_FAILURE(click_text(first.c_str()));
	EXPECT_EQ(app->activity_index, 0u);
}

TEST_F(GuiWorkflow, CompactDraftKeepsDirectActionsAndFileRowsAccessible)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	add_basket(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	gui_request request = {};
	request.command = GUI_NEW_DRAFT;
	request.include_latest = 1;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->tab = GUI_TAB_DRAFT;
	app->draft_all = 1;
	app->activity_expanded = 1;
	frame();
	ASSERT_NO_FATAL_FAILURE(redraw());
	const char *actions[] = {"Publish release...", "New release...",
		"Add HOGG..."};
	ASSERT_NO_FATAL_FAILURE(readable_actions(actions, 3));
	EXPECT_TRUE(find_text("first.bin"));
	EXPECT_TRUE(find_text("second.bin"));
	const char *obsolete[] = {"More...", "Remove selected files",
		"Verify draft content", "Launch settings",
		"Show selected file details"};
	for (const char *label : obsolete)
		EXPECT_FALSE(find_text(label)) << label;
	EXPECT_TRUE(find_text("Run command"));
	ASSERT_NO_FATAL_FAILURE(click_text("Arguments"));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_TRUE(app->launch_text_active);
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, DraftInventoryScrollbarDragsToBothEnds)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	std::vector<std::string> names, versions;
	for (int i = 0; i < 256; ++i)
		names.push_back("inventory/file-" + std::to_string(i) + ".bin");
	names.emplace_back("zz-tail.bin");
	std::vector<gui_selection_request> selections;
	versions.reserve(names.size());
	for (const auto &name : names) {
		versions.push_back(publisher_test::empty_fingerprint(
			name.c_str()));
		selections.push_back({name.c_str(), versions.back().c_str(),
			PUBLISHER_LOOSE, nullptr});
	}
	gui_request request = {};
	request.command = GUI_SELECT_BATCH;
	request.selections = selections.data();
	request.selection_count = selections.size();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish(std::chrono::seconds(30)));
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(app->render.window, 760, 540));
	app->tab = GUI_TAB_DRAFT;
	app->draft_all = 1;
	const struct nk_color rail_color = nk_rgb(13, 49, 82);
	const struct nk_color thumb_color = nk_rgb(212, 181, 93);
	auto &scroll = app->render.context.style.scrollv;
	scroll.normal = scroll.hover = scroll.active =
		nk_style_item_color(rail_color);
	scroll.cursor_normal = scroll.cursor_hover = scroll.cursor_active =
		nk_style_item_color(thumb_color);
	frame();

	struct nk_rect first = {}, rail = {}, thumb = {};
	ASSERT_TRUE(find_text("first.bin", &first));
	EXPECT_FALSE(find_text("zz-tail.bin"));
	auto find_part = [&](struct nk_color color, struct nk_rect *out) {
		bool track = nk_color_u32(color) == nk_color_u32(rail_color);
		bool found = false;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_RECT_FILLED)
				continue;
			const auto *rect =
				(const struct nk_command_rect_filled *)command;
			if (nk_color_u32(rect->color) != nk_color_u32(color))
				continue;
			if (track) {
				float row = first.y + first.h / 2;
				if (rect->x <= first.x || rect->y > row ||
					rect->y + rect->h <= row ||
					(found && rect->x >= out->x))
					continue;
			} else if (rect->x < rail.x || rect->y < rail.y ||
				rect->x + rect->w > rail.x + rail.w ||
				rect->y + rect->h > rail.y + rail.h + 1) {
				continue;
			}
			*out = nk_rect(rect->x, rect->y, rect->w, rect->h);
			found = true;
		}
		return found;
	};
	auto pointer_frame = [&](Uint32 type, struct nk_rect bounds) {
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			bounds));
		if (type != SDL_EVENT_MOUSE_MOTION)
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, bounds));
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	};
	ASSERT_TRUE(find_part(rail_color, &rail));
	ASSERT_TRUE(find_part(thumb_color, &thumb));
	EXPECT_NEAR(rail.w, 16 * app->render.scale, 1);
	ASSERT_GE(thumb.h + 1, 24 * app->render.scale);

	struct nk_rect bottom = nk_rect(rail.x, rail.y + rail.h, rail.w, 0);
	struct nk_rect grab = nk_rect(thumb.x, thumb.y + thumb.h * .8f,
		thumb.w, 0);
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_BUTTON_DOWN,
		grab));
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_MOTION, bottom));
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_FALSE(find_text("first.bin"));
	struct nk_rect last = {};
	ASSERT_TRUE(find_text("zz-tail.bin", &last));
	ASSERT_TRUE(find_part(thumb_color, &thumb));
	EXPECT_NEAR(thumb.y + thumb.h, rail.y + rail.h, 1);
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_BUTTON_UP, last));
	EXPECT_EQ(app->draft_table.selected.count, 0u);
	ASSERT_TRUE(find_part(thumb_color, &thumb));

	struct nk_rect top = nk_rect(rail.x, rail.y, rail.w, 0);
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_BUTTON_DOWN,
		thumb));
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_MOTION, top));
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_BUTTON_UP, top));
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_TRUE(find_text("first.bin"));
	EXPECT_FALSE(find_text("zz-tail.bin"));
	EXPECT_EQ(app->draft_table.selected.count, 0u);
	ASSERT_TRUE(find_part(thumb_color, &thumb));
	EXPECT_NEAR(thumb.y, rail.y, 1);
}

TEST_F(GuiWorkflow, TopLevelTabsPreservePendingDraftEditsAndShowDistinctViews)
{
	ASSERT_NO_FATAL_FAILURE(pending_pair());
	add_basket(app);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(original_draft());
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "published";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->launch_dirty = 1;
	app->placement_dirty = 1;
	SDL_strlcpy(app->launch_name, "unsaved.exe", sizeof(app->launch_name));
	SDL_strlcpy(app->selected_archive, "piggs/unsaved.hogg",
		sizeof(app->selected_archive));
	ASSERT_TRUE(argument_add(app, "--pending"));
	SDL_strlcpy(app->draft_table.filter, "first",
		sizeof(app->draft_table.filter));
	ASSERT_EQ(gui_keys_add(&app->draft_table.selected, "first.bin"),
		PUBLISHER_OK);
	uint64_t revision = app->snapshot->draft_revision;
	const int sizes[][2] = {{1180, 820}, {760, 540}};
	for (const auto &size : sizes) {
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window,
			size[0], size[1]));
		frame();
		ASSERT_NO_FATAL_FAILURE(click_text("File repository"));
		EXPECT_EQ(app->tab, GUI_TAB_FILES);
		EXPECT_TRUE(find_text("Add files..."));
		EXPECT_FALSE(find_text("Publish release..."));
		ASSERT_NO_FATAL_FAILURE(click_text("Draft release"));
		EXPECT_EQ(app->tab, GUI_TAB_DRAFT);
		EXPECT_TRUE(find_text("New release..."));
		EXPECT_TRUE(find_text("Publish release..."));
		EXPECT_FALSE(find_text("Current draft"));
		EXPECT_FALSE(find_text("Create channel..."));
		ASSERT_NO_FATAL_FAILURE(click_text("Published releases"));
		EXPECT_EQ(app->tab, GUI_TAB_PUBLISHED);
		EXPECT_TRUE(find_text("published"));
		EXPECT_FALSE(find_text("New release..."));
		EXPECT_FALSE(find_text("Publish release..."));
		EXPECT_FALSE(find_text("Add files..."));
		EXPECT_EQ(app->snapshot->draft_revision, revision);
		EXPECT_STREQ(app->draft_table.filter, "first");
		EXPECT_TRUE(gui_keys_contains(&app->draft_table.selected,
			"first.bin"));
		EXPECT_TRUE(app->launch_dirty);
		EXPECT_TRUE(app->placement_dirty);
		EXPECT_STREQ(app->launch_name, "unsaved.exe");
		EXPECT_STREQ(app->selected_archive, "piggs/unsaved.hogg");
		ASSERT_EQ(app->argument_count, 1u);
		EXPECT_STREQ(app->arguments[0], "--pending");
	}
}

TEST_F(GuiWorkflow, RemovingDirtySelectedFileLeavesPublishAvailable)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	SDL_strlcpy(app->selected_name, "first.bin",
		sizeof(app->selected_name));
	SDL_strlcpy(app->selected_archive, "piggs/pending.hogg",
		sizeof(app->selected_archive));
	app->placement_dirty = 1;
	app->placement_stale = 1;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_inline("first.bin"));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	ASSERT_EQ(publisher_selections_count(app->snapshot->selections), 0u);
	EXPECT_FALSE(app->placement_dirty);
	EXPECT_FALSE(app->placement_stale);
	EXPECT_STREQ(app->selected_name, "");
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Publish release..."));
	ASSERT_NO_FATAL_FAILURE(finish());
	SDL_strlcpy(app->release_name, "after-remove",
		sizeof(app->release_name));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Verify and publish"));
	EXPECT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_PUBLISH);
	ASSERT_NO_FATAL_FAILURE(finish());
}

TEST_F(GuiWorkflow, RemovalPreservesOtherPlacementAndLaunchEdits)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	auto version = publisher_test::empty_fingerprint("second.bin");
	gui_request request = {};
	request.command = GUI_SELECT;
	request.name = "second.bin";
	request.version = version.c_str();
	request.kind = PUBLISHER_LOOSE;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	SDL_strlcpy(app->selected_name, "first.bin",
		sizeof(app->selected_name));
	SDL_strlcpy(app->selected_archive, "piggs/pending.hogg",
		sizeof(app->selected_archive));
	app->placement_dirty = app->launch_dirty = 1;
	SDL_strlcpy(app->launch_name, "unsaved.exe",
		sizeof(app->launch_name));
	request = {};
	request.command = GUI_REMOVE;
	request.name = "second.bin";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_STREQ(app->selected_name, "first.bin");
	EXPECT_STREQ(app->selected_archive, "piggs/pending.hogg");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_STREQ(app->launch_name, "unsaved.exe");
	publisher_workspace *opened = nullptr;
	publisher_error error = {};
	ASSERT_EQ(publisher_workspace_open(workspace.c_str(), &opened, &error),
		PUBLISHER_OK) << error.message;
	ASSERT_EQ(publisher_workspace_remove(opened, "first.bin", &error),
		PUBLISHER_OK) << error.message;
	publisher_workspace_close(&opened);
	request = {};
	request.command = GUI_REFRESH;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(app->placement_dirty);
	EXPECT_STREQ(app->selected_name, "first.bin");
	EXPECT_STREQ(app->selected_archive, "piggs/pending.hogg");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_STREQ(app->launch_name, "unsaved.exe");
}

TEST_F(GuiWorkflow, RemovingHoggClearsItsRemovedPlacementAndKeepsLaunchEdits)
{
	auto version = publisher_test::empty_fingerprint("asset.bin");
	gui_request request = {};
	request.command = GUI_SELECT;
	request.name = "asset.bin";
	request.version = version.c_str();
	request.kind = PUBLISHER_ASSET;
	request.archive = "piggs/a.hogg";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	SDL_strlcpy(app->selected_name, "asset.bin",
		sizeof(app->selected_name));
	SDL_strlcpy(app->selected_archive, "piggs/pending.hogg",
		sizeof(app->selected_archive));
	app->placement_dirty = app->launch_dirty = 1;
	SDL_strlcpy(app->launch_name, "unsaved.exe",
		sizeof(app->launch_name));
	remove_hogg(app, "piggs/a.hogg");
	ASSERT_EQ(app->archive_removal.count, 1u);
	request = {};
	request.command = GUI_ARCHIVE_REMOVE;
	request.archive = app->archive_removal.archive;
	request.selections = app->archive_removal.members;
	request.selection_count = app->archive_removal.count;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_FALSE(app->placement_dirty);
	EXPECT_STREQ(app->selected_name, "");
	EXPECT_STREQ(app->selected_archive, "");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_STREQ(app->launch_name, "unsaved.exe");
}

TEST_F(GuiWorkflow, RepositoryNextExplainsItsMissingName)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	open_modal(app, MODAL_NEW_REPOSITORY);
	app->new_repository_name[0] = 0;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Next", true));
	EXPECT_EQ(app->new_repository_page, 0);
	EXPECT_TRUE(find_text("Enter a repository name to continue."));
	SDL_strlcpy(app->new_repository_name, "private",
		sizeof(app->new_repository_name));
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Next", true));
	EXPECT_EQ(app->new_repository_page, 1);
	EXPECT_FALSE(find_text("Enter a repository name to continue."));
}

TEST_F(GuiWorkflow, PublishButtonExplainsMissingNameAndPendingEdits)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	open_modal(app, MODAL_REVIEW);
	ASSERT_NO_FATAL_FAILURE(finish());
	app->release_name[0] = 0;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Verify and publish"));
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(find_text("Enter a release name before publishing."));
	SDL_strlcpy(app->release_name, "release", sizeof(app->release_name));
	app->launch_dirty = app->placement_dirty = 1;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Verify and publish"));
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(find_text("Apply launch and placement edits before "
		"publishing."));
}

TEST_F(GuiWorkflow, ArgumentMoveIconsExplainTheirListBoundaries)
{
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	open_modal(app, MODAL_LAUNCH);
	ASSERT_TRUE(argument_add(app, ""));
	frame();
	ASSERT_NO_FATAL_FAILURE(hover_inline("Argument (empty allowed)", 2));
	EXPECT_TRUE(find_text("This is already the first argument."));
	ASSERT_NO_FATAL_FAILURE(click_inline("Argument (empty allowed)", 2));
	EXPECT_EQ(app->argument_count, 1u);
	ASSERT_NO_FATAL_FAILURE(hover_inline("Argument (empty allowed)", 1));
	EXPECT_TRUE(find_text("This is already the last argument."));
	ASSERT_NO_FATAL_FAILURE(click_inline("Argument (empty allowed)", 1));
	EXPECT_EQ(app->argument_count, 1u);
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, RunCommandShowsApplyAndDiscardOnlyForPendingEdits)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	frame();
	EXPECT_FALSE(find_text("Save launch"));
	EXPECT_FALSE(find_text("Clear launch"));
	EXPECT_FALSE(find_text("Apply"));
	EXPECT_FALSE(find_text("Discard"));
	ASSERT_NO_FATAL_FAILURE(click_text("No executable"));
	ASSERT_NO_FATAL_FAILURE(click_text("first.bin", true));
	ASSERT_TRUE(app->launch_dirty);
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_TRUE(find_text("Apply"));
	EXPECT_TRUE(find_text("Discard"));
	EXPECT_FALSE(find_text("Save launch"));
	EXPECT_FALSE(find_text("Clear launch"));
}

TEST_F(GuiWorkflow, RunCommandAppearsAboveTheDraftFilesAtBothWidths)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		frame();
		struct nk_rect run = {}, files = {}, executable = {}, text = {};
		ASSERT_TRUE(find_text("Run command", &run));
		ASSERT_TRUE(find_text("Loose files", &files));
		ASSERT_TRUE(find_text("No executable", &executable));
		ASSERT_TRUE(find_text("Arguments", &text));
		EXPECT_LT(run.y, files.y);
		EXPECT_NEAR(executable.y, text.y, 1);
		EXPECT_GT(text.x, executable.x + executable.w);
		EXPECT_FALSE(find_text("Save launch"));
		EXPECT_FALSE(find_text("Clear launch"));
		EXPECT_FALSE(find_text("Apply"));
		EXPECT_FALSE(find_text("Discard"));
		EXPECT_FALSE(find_text("Arguments preview"));
		EXPECT_STREQ(app->launch_name, "");
		EXPECT_FALSE(app->launch_dirty);
		EXPECT_FALSE(app->busy);
		ASSERT_NO_FATAL_FAILURE(redraw());
	}
}

TEST_F(GuiWorkflow, RunCommandSearchesSelectedLooseFilesWithoutImplicitSave)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(
		select_external("tools/launcher", PUBLISHER_LOOSE));
	ASSERT_NO_FATAL_FAILURE(select_external("asset.bin", PUBLISHER_ASSET,
		"piggs/assets.hogg"));
	gui_add_request addition = {"second.bin",
		PUBLISHER_COMPRESSION_NEVER};
	gui_request request = {};
	request.command = GUI_ADD;
	request.additions = &addition;
	request.addition_count = 1;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	frame();
	size_t first = text_count("first.bin");
	size_t launcher = text_count("tools/launcher");
	size_t asset = text_count("asset.bin");
	ASSERT_NO_FATAL_FAILURE(click_text("No executable"));
	EXPECT_EQ(text_count("first.bin"), first + 1);
	EXPECT_EQ(text_count("tools/launcher"), launcher + 1);
	EXPECT_EQ(text_count("asset.bin"), asset);
	EXPECT_FALSE(find_text("second.bin"));
	EXPECT_TRUE(find_text("Filter by name"));
	ASSERT_TRUE(SDL_TextInputActive(app->render.window));
	ASSERT_NO_FATAL_FAILURE(type_text("LAUNCHER"));
	EXPECT_STREQ(app->launch_search, "LAUNCHER");
	EXPECT_EQ(text_count("first.bin"), first);
	EXPECT_EQ(text_count("tools/launcher"), launcher + 1);
	ASSERT_NO_FATAL_FAILURE(click_text("Run command"));
	EXPECT_FALSE(find_text("Filter by name"));
	ASSERT_NO_FATAL_FAILURE(click_text("No executable"));
	EXPECT_STREQ(app->launch_search, "");
	EXPECT_EQ(text_count("first.bin"), first + 1);
	ASSERT_NO_FATAL_FAILURE(type_text("LAUNCHER"));
	ASSERT_NO_FATAL_FAILURE(click_text("tools/launcher", true));
	EXPECT_STREQ(app->launch_name, "tools/launcher");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(app->modal, MODAL_NONE);
	const auto *saved = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(saved, nullptr);
	EXPECT_EQ(saved->entrypoint, nullptr);
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_FALSE(SDL_TextInputActive(app->render.window));
	ASSERT_NO_FATAL_FAILURE(click_text("tools/launcher"));
	EXPECT_STREQ(app->launch_search, "");
	EXPECT_EQ(text_count("first.bin"), first + 1);
	EXPECT_TRUE(SDL_TextInputActive(app->render.window));
}

TEST_F(GuiWorkflow, RunCommandScrollbarDragsThroughLargeDrafts)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	std::vector<std::string> names, versions;
	std::vector<gui_selection_request> selections;
	for (int i = 0; i < 256; ++i)
		names.push_back("tools/launcher-builds/" + std::to_string(i) +
			"/windows/release/launcher.exe");
	names.emplace_back("zz-last.exe");
	for (const auto &name : names)
		versions.push_back(publisher_test::empty_fingerprint(
			name.c_str()));
	for (size_t i = 0; i < names.size(); ++i)
		selections.push_back({names[i].c_str(), versions[i].c_str(),
			PUBLISHER_LOOSE, nullptr});
	gui_request request = {};
	request.command = GUI_SELECT_BATCH;
	request.selections = selections.data();
	request.selection_count = selections.size();
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish(std::chrono::seconds(30)));
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const struct nk_color rail_color = nk_rgb(13, 49, 82);
	const struct nk_color thumb_color = nk_rgb(212, 181, 93);
	auto &scroll = app->render.context.style.scrollv;
	scroll.normal = scroll.hover = scroll.active =
		nk_style_item_color(rail_color);
	scroll.cursor_normal = scroll.cursor_hover = scroll.cursor_active =
		nk_style_item_color(thumb_color);
	app->tab = GUI_TAB_DRAFT;
	frame();
	size_t first_count = text_count("first.bin");
	ASSERT_NO_FATAL_FAILURE(click_text("No executable"));
	struct nk_rect search = {};
	ASSERT_TRUE(find_text("Filter by name", &search));
	const auto *window = app->render.context.active->popup.win;
	ASSERT_NE(window, nullptr);
	struct nk_rect popup = window->bounds;
	EXPECT_EQ(text_count("first.bin"), first_count + 1);
	EXPECT_FALSE(find_text("zz-last.exe"));

	auto scrollbar_part = [&](struct nk_color color, struct nk_rect *out) {
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_RECT_FILLED)
				continue;
			const auto *rect =
				(const struct nk_command_rect_filled *)command;
			if (nk_color_u32(rect->color) != nk_color_u32(color) ||
				rect->x < popup.x ||
				rect->x > popup.x + popup.w ||
				rect->y < search.y + search.h)
				continue;
			*out = nk_rect(rect->x, rect->y, rect->w, rect->h);
			return true;
		}
		return false;
	};
	auto pointer_frame = [&](Uint32 type, struct nk_rect bounds) {
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		publisher_gui_renderer_begin(&app->render);
		ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION,
			bounds));
		if (type != SDL_EVENT_MOUSE_MOTION)
			ASSERT_NO_FATAL_FAILURE(pointer_event(type, bounds));
		publisher_gui_renderer_end(&app->render);
		draw_test_frame(app);
	};

	struct nk_rect rail = {}, thumb = {};
	ASSERT_TRUE(scrollbar_part(rail_color, &rail));
	ASSERT_TRUE(scrollbar_part(thumb_color, &thumb));
	EXPECT_NEAR(rail.w, 16 * app->render.scale, 1);
	ASSERT_GE(thumb.h + 1, 24 * app->render.scale);
	struct nk_rect bottom = nk_rect(rail.x, rail.y + rail.h, rail.w, 0);
	struct nk_rect grab = nk_rect(thumb.x, thumb.y + thumb.h * .75f,
		thumb.w, 0);
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_BUTTON_DOWN,
		grab));
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_MOTION, bottom));
	struct nk_rect last = {};
	ASSERT_TRUE(find_text("zz-last.exe", &last, true));
	ASSERT_TRUE(scrollbar_part(thumb_color, &thumb));
	EXPECT_NEAR(thumb.y + thumb.h, rail.y + rail.h, 1);
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_BUTTON_UP, last));
	EXPECT_STREQ(app->launch_name, "");
	EXPECT_FALSE(app->launch_dirty);
	ASSERT_TRUE(scrollbar_part(thumb_color, &thumb));

	struct nk_rect top = nk_rect(rail.x, rail.y, rail.w, 0);
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_BUTTON_DOWN,
		thumb));
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_MOTION, top));
	struct nk_rect first = {};
	ASSERT_TRUE(find_text("first.bin", &first, true));
	ASSERT_NO_FATAL_FAILURE(pointer_frame(SDL_EVENT_MOUSE_BUTTON_UP, top));
	EXPECT_STREQ(app->launch_name, "");
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_EQ(text_count("first.bin"), first_count + 1);
	EXPECT_FALSE(find_text("zz-last.exe"));
	ASSERT_TRUE(scrollbar_part(thumb_color, &thumb));
	EXPECT_NEAR(thumb.y, rail.y, 1);

	ASSERT_NO_FATAL_FAILURE(click_bounds(nk_rect(rail.x,
		rail.y + rail.h * .75f, rail.w, 0)));
	EXPECT_EQ(text_count("first.bin"), first_count);
	EXPECT_FALSE(find_text("zz-last.exe"));

	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, first));
	SDL_Event wheel = {};
	wheel.type = SDL_EVENT_MOUSE_WHEEL;
	wheel.wheel.y = -100000;
	publisher_gui_renderer_event(&app->render, &wheel);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_TRUE(find_text("zz-last.exe"));
	ASSERT_NO_FATAL_FAILURE(click_text("Filter by name"));
	ASSERT_NO_FATAL_FAILURE(type_text("FIRST.BIN"));
	EXPECT_FALSE(scrollbar_part(rail_color, &rail));
	EXPECT_EQ(text_count("first.bin"), first_count + 1);
	ASSERT_NO_FATAL_FAILURE(click_text("first.bin", true));
	EXPECT_STREQ(app->launch_name, "first.bin");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_FALSE(app->busy);
}

TEST_F(GuiWorkflow, RunCommandAppliesWindowsQuotedLiteralArguments)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *raw = R"cmd("a b\"c\"" "" "  tail  ")cmd";
	ASSERT_NO_FATAL_FAILURE(replace_run_text(raw));
	EXPECT_EQ(run_text(), raw);
	ASSERT_TRUE(app->launch_parse_valid);
	ASSERT_EQ(app->argument_count, 3u);
	EXPECT_STREQ(app->arguments[0], "a b\"c\"");
	EXPECT_STREQ(app->arguments[1], "");
	EXPECT_STREQ(app->arguments[2], "  tail  ");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_FALSE(app->busy);
	ASSERT_NO_FATAL_FAILURE(click_text("Apply"));
	ASSERT_TRUE(app->busy);
	EXPECT_EQ(app->submitted.command, GUI_LAUNCH);
	EXPECT_EQ(app->submitted.count, 3u);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	const auto *saved = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(saved, nullptr);
	EXPECT_STREQ(saved->entrypoint, "first.bin");
	ASSERT_EQ(saved->run_argument_count, 3u);
	EXPECT_STREQ(saved->run_arguments[0], "a b\"c\"");
	EXPECT_STREQ(saved->run_arguments[1], "");
	EXPECT_STREQ(saved->run_arguments[2], "  tail  ");
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_TRUE(app->launch_complete);
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_FALSE(find_text("Apply"));
	EXPECT_FALSE(find_text("Discard"));
}

TEST_F(GuiWorkflow, InvalidRunTextBlocksApplyAndSurvivesRefreshUntilDiscard)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	const char *arguments[] = {"--persisted"};
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	request.items = arguments;
	request.count = 1;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *raw = "\"unfinished";
	ASSERT_NO_FATAL_FAILURE(replace_run_text(raw));
	EXPECT_EQ(run_text(), raw);
	EXPECT_FALSE(app->launch_parse_valid);
	EXPECT_EQ(app->launch_parse_error.status, PUBLISHER_INVALID);
	EXPECT_EQ(app->launch_parse_offset, strlen(raw));
	EXPECT_TRUE(app->launch_dirty);
	ASSERT_NO_FATAL_FAILURE(click_text("Apply"));
	EXPECT_FALSE(app->busy);
	EXPECT_EQ(run_text(), raw);
	EXPECT_TRUE(has_text("quote"));
	request = {};
	request.command = GUI_REFRESH;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(run_text(), raw);
	EXPECT_FALSE(app->launch_parse_valid);
	EXPECT_TRUE(app->launch_dirty);
	const auto *saved = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(saved, nullptr);
	ASSERT_EQ(saved->run_argument_count, 1u);
	EXPECT_STREQ(saved->run_arguments[0], "--persisted");
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Discard"));
	EXPECT_FALSE(app->busy);
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_TRUE(app->launch_parse_valid);
	EXPECT_EQ(run_text(), "--persisted");
	ASSERT_EQ(app->argument_count, 1u);
	EXPECT_STREQ(app->arguments[0], "--persisted");
}

TEST_F(GuiWorkflow, RunCommandFailureKeepsSavedSettingsAndPendingText)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(select_external("second.bin", PUBLISHER_LOOSE));
	const char *arguments[] = {"--persisted"};
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	request.items = arguments;
	request.count = 1;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("first.bin"));
	ASSERT_NO_FATAL_FAILURE(click_text("second.bin", true));
	const char *raw = R"cmd(--persisted "")cmd";
	ASSERT_NO_FATAL_FAILURE(replace_run_text(raw));
	publisher_workspace *other = nullptr;
	publisher_error error = {};
	ASSERT_EQ(publisher_workspace_open(workspace.c_str(), &other, &error),
		PUBLISHER_OK) << error.message;
	publisher_status removed = publisher_workspace_remove(other,
		"second.bin", &error);
	publisher_workspace_close(&other);
	ASSERT_EQ(removed, PUBLISHER_OK) << error.message;
	ASSERT_NO_FATAL_FAILURE(click_text("Apply"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_EQ(app->snapshot->status, PUBLISHER_INVALID);
	EXPECT_TRUE(app->error);
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_STREQ(app->launch_name, "second.bin");
	EXPECT_EQ(run_text(), raw);
	ASSERT_EQ(app->argument_count, 2u);
	EXPECT_STREQ(app->arguments[0], "--persisted");
	EXPECT_STREQ(app->arguments[1], "");
	const auto *saved = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(saved, nullptr);
	EXPECT_STREQ(saved->entrypoint, "first.bin");
	ASSERT_EQ(saved->run_argument_count, 1u);
	EXPECT_STREQ(saved->run_arguments[0], "--persisted");
}

TEST_F(GuiWorkflow, RunCommandGatesIncompleteLoadsAndBusyMetadataReads)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("No executable"));
	ASSERT_NO_FATAL_FAILURE(click_text("first.bin", true));
	app->launch_complete = 0;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Apply"));
	EXPECT_FALSE(app->busy);
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_TRUE(has_text("complete launch settings"));
	app->launch_complete = 1;
	ASSERT_NO_FATAL_FAILURE(replace_run_text("--keep"));
	ASSERT_STREQ(app->arguments[0], "--keep");
	app->busy = app->version_loading = 1;
	app->submitted.command = GUI_VERSION;
	frame();
	ASSERT_NO_FATAL_FAILURE(click_text("Apply"));
	EXPECT_TRUE(find_text("Wait for the current operation to finish."));
	EXPECT_EQ(app->submitted.command, GUI_VERSION);
	ASSERT_NO_FATAL_FAILURE(click_text("--keep"));
	ASSERT_NO_FATAL_FAILURE(type_text("unwanted"));
	EXPECT_EQ(run_text(), "--keep");
	EXPECT_EQ(app->argument_count, 1u);
	EXPECT_STREQ(app->launch_name, "first.bin");
	app->busy = app->version_loading = 0;
}

TEST_F(GuiWorkflow, NoExecutableClearsLocallyAndDiscardRestoresSavedCommand)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	const char *arguments[] = {"--keep", "", "two words"};
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	request.items = arguments;
	request.count = 3;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	frame();
	std::string before = run_text();
	ASSERT_NO_FATAL_FAILURE(click_text("first.bin"));
	ASSERT_NO_FATAL_FAILURE(click_text("No executable", true));
	EXPECT_STREQ(app->launch_name, "");
	EXPECT_EQ(app->argument_count, 0u);
	EXPECT_EQ(run_text(), "");
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_FALSE(app->busy);
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Discard"));
	EXPECT_STREQ(app->launch_name, "first.bin");
	EXPECT_EQ(run_text(), before);
	EXPECT_FALSE(app->launch_dirty);
	ASSERT_EQ(app->argument_count, 3u);
	EXPECT_STREQ(app->arguments[0], "--keep");
	EXPECT_STREQ(app->arguments[1], "");
	EXPECT_STREQ(app->arguments[2], "two words");
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("first.bin"));
	ASSERT_NO_FATAL_FAILURE(click_text("No executable", true));
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Apply"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	const auto *saved = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(saved, nullptr);
	EXPECT_EQ(saved->entrypoint, nullptr);
	EXPECT_EQ(saved->run_argument_count, 0u);
	EXPECT_FALSE(app->launch_dirty);
}

TEST_F(GuiWorkflow, QuotedRunTextGrowsAndKeepsItsValueOnResize)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	std::string argument(2048, 'x');
	ASSERT_NO_FATAL_FAILURE(replace_run_text(argument.c_str()));
	ASSERT_EQ(run_text(), argument);
	ASSERT_TRUE(app->launch_parse_valid);
	ASSERT_EQ(app->argument_count, 1u);
	EXPECT_STREQ(app->arguments[0], argument.c_str());
	for (int width : {1180, 760}) {
		SCOPED_TRACE(width);
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			width == 760 ? 540 : 820));
		frame();
		EXPECT_EQ(run_text(), argument);
		EXPECT_TRUE(app->launch_dirty);
		EXPECT_FALSE(app->busy);
		const auto *saved = publisher_launch_settings_info(
			app->snapshot->launch);
		ASSERT_NE(saved, nullptr);
		EXPECT_EQ(saved->run_argument_count, 0u);
		ASSERT_NO_FATAL_FAILURE(redraw());
	}
	ASSERT_NO_FATAL_FAILURE(click_text("Apply"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK)
		<< app->snapshot->error.message;
	const auto *saved = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(saved, nullptr);
	ASSERT_EQ(saved->run_argument_count, 1u);
	EXPECT_STREQ(saved->run_arguments[0], argument.c_str());
	EXPECT_FALSE(app->launch_dirty);
}

TEST_F(GuiWorkflow, RunTextPreviewFollowsFocusWithoutSavingOrNormalizing)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	const char *raw = "one   two  \"three words\" four five";
	ASSERT_NO_FATAL_FAILURE(replace_run_text(raw));
	EXPECT_TRUE(app->launch_text_active);
	EXPECT_TRUE(find_text("Arguments preview"));
	EXPECT_TRUE(find_text("[1] one"));
	struct nk_rect preview = {};
	ASSERT_TRUE(find_text("[2] two", &preview));
	EXPECT_FALSE(find_text("[3] \"three words\""));
	EXPECT_FALSE(find_text("[5] five"));
	EXPECT_EQ(run_text(), raw);
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer_event(SDL_EVENT_MOUSE_MOTION, preview));
	SDL_Event wheel = {};
	wheel.type = SDL_EVENT_MOUSE_WHEEL;
	wheel.wheel.y = -100;
	publisher_gui_renderer_event(&app->render, &wheel);
	publisher_gui_renderer_end(&app->render);
	draw_test_frame(app);
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_TRUE(find_text("[5] five"));
	EXPECT_EQ(run_text(), raw);
	ASSERT_NO_FATAL_FAILURE(click_text("Run command"));
	EXPECT_FALSE(app->launch_text_active);
	EXPECT_FALSE(find_text("Arguments preview"));
	EXPECT_EQ(run_text(), raw);
	request = {};
	request.command = GUI_REFRESH;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_EQ(run_text(), raw);
	EXPECT_EQ(app->argument_count, 5u);
	const auto *saved = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(saved, nullptr);
	EXPECT_EQ(saved->run_argument_count, 0u);
}

TEST_F(GuiWorkflow, FocusedCleanRunTextKeepsItsCursorAcrossUnrelatedPoll)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	const char *arguments[] = {"one", "two words"};
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	request.items = arguments;
	request.count = 2;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	focus_run_command(app);
	frame();
	ASSERT_TRUE(app->launch_text_active);
	ASSERT_FALSE(app->launch_dirty);
	std::string before = run_text();
	app->launch_text.cursor = 2;
	app->launch_text.select_start = app->launch_text.select_end = 2;
	uint64_t revision = app->snapshot->draft_revision;
	request = {};
	request.command = GUI_REFRESH;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(app->launch_text_active);
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_EQ(run_text(), before);
	EXPECT_EQ(app->launch_text.cursor, 2);
	EXPECT_EQ(app->launch_text.select_start, 2);
	EXPECT_EQ(app->launch_text.select_end, 2);
	EXPECT_EQ(app->snapshot->draft_revision, revision);
}

TEST_F(GuiWorkflow, CleanRunTextReloadsExternalChangesAfterLeavingDraft)
{
	ASSERT_NO_FATAL_FAILURE(refresh_after_run_focus_loss(false, false));
}

TEST_F(GuiWorkflow, CleanRunTextReloadsExternalChangesAfterModalCoversIt)
{
	ASSERT_NO_FATAL_FAILURE(refresh_after_run_focus_loss(true, false));
}

TEST_F(GuiWorkflow, DirtyRunTextSurvivesExternalChangesAfterLeavingDraft)
{
	ASSERT_NO_FATAL_FAILURE(refresh_after_run_focus_loss(false, true));
}

TEST_F(GuiWorkflow, DirtyRunTextSurvivesExternalChangesAfterModalCoversIt)
{
	ASSERT_NO_FATAL_FAILURE(refresh_after_run_focus_loss(true, true));
}

TEST_F(GuiWorkflow, SavedEquivalentRunCommandHidesActionsWithoutNormalizingText)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	ASSERT_NO_FATAL_FAILURE(select_external("second.bin", PUBLISHER_LOOSE));
	const char *arguments[] = {"two words", "", "plain"};
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	request.items = arguments;
	request.count = 3;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	ASSERT_NO_FATAL_FAILURE(replace_run_text("changed"));
	ASSERT_TRUE(app->launch_dirty);
	EXPECT_TRUE(find_text("Apply"));
	EXPECT_TRUE(find_text("Discard"));
	const char *equivalent = R"cmd(two" "words "" pl"ai"n)cmd";
	ASSERT_NO_FATAL_FAILURE(replace_run_text(equivalent));
	ASSERT_TRUE(app->launch_parse_valid);
	ASSERT_TRUE(app->launch_text_active);
	EXPECT_EQ(run_text(), equivalent);
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_FALSE(find_text("Apply"));
	EXPECT_FALSE(find_text("Discard"));
	ASSERT_EQ(app->argument_count, 3u);
	for (size_t i = 0; i < app->argument_count; ++i)
		EXPECT_STREQ(app->arguments[i], arguments[i]);
	ASSERT_NO_FATAL_FAILURE(click_text("first.bin"));
	ASSERT_NO_FATAL_FAILURE(click_text("second.bin", true));
	ASSERT_TRUE(app->launch_dirty);
	EXPECT_EQ(run_text(), equivalent);
	EXPECT_TRUE(find_text("Apply"));
	EXPECT_TRUE(find_text("Discard"));
	ASSERT_NO_FATAL_FAILURE(click_text("second.bin"));
	ASSERT_NO_FATAL_FAILURE(click_text("first.bin", true));
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_FALSE(find_text("Apply"));
	EXPECT_FALSE(find_text("Discard"));
	focus_run_command(app);
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_TRUE(app->launch_text_active);
	EXPECT_EQ(run_text(), equivalent);
	request = {};
	request.command = GUI_REFRESH;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	EXPECT_TRUE(app->launch_text_active);
	EXPECT_FALSE(app->launch_dirty);
	EXPECT_EQ(run_text(), equivalent);
	ASSERT_NO_FATAL_FAILURE(redraw());
	EXPECT_FALSE(find_text("Apply"));
	EXPECT_FALSE(find_text("Discard"));
}

TEST_F(GuiWorkflow, ExactArgumentFallbackEditsLocallyUntilInlineApply)
{
	ASSERT_NO_FATAL_FAILURE(original_draft());
	const char *arguments[] = {"--persisted", "line\nbreak", "\t"};
	gui_request request = {};
	request.command = GUI_LAUNCH;
	request.name = "first.bin";
	request.items = arguments;
	request.count = 3;
	ASSERT_TRUE(submit(app, &request));
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(open_renderer());
	app->tab = GUI_TAB_DRAFT;
	frame();
	EXPECT_TRUE(app->launch_exact);
	ASSERT_NO_FATAL_FAILURE(click_text("Exact arguments..."));
	ASSERT_EQ(app->modal, MODAL_LAUNCH);
	EXPECT_TRUE(find_text("Done"));
	EXPECT_FALSE(find_text("Save launch"));
	EXPECT_FALSE(find_text("Clear launch"));
	ASSERT_NO_FATAL_FAILURE(click_text("--persisted"));
	ASSERT_NO_FATAL_FAILURE(replace_focused_text("--edited"));
	EXPECT_TRUE(app->launch_dirty);
	EXPECT_FALSE(app->busy);
	ASSERT_NO_FATAL_FAILURE(click_text("Done"));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_FALSE(app->busy);
	ASSERT_EQ(app->argument_count, 3u);
	EXPECT_STREQ(app->arguments[0], "--edited");
	EXPECT_STREQ(app->arguments[1], "line\nbreak");
	EXPECT_STREQ(app->arguments[2], "\t");
	const auto *saved = publisher_launch_settings_info(
		app->snapshot->launch);
	ASSERT_NE(saved, nullptr);
	EXPECT_STREQ(saved->run_arguments[0], "--persisted");
	ASSERT_NO_FATAL_FAILURE(redraw());
	ASSERT_NO_FATAL_FAILURE(click_text("Apply"));
	ASSERT_TRUE(app->busy);
	ASSERT_NO_FATAL_FAILURE(finish());
	ASSERT_EQ(app->snapshot->status, PUBLISHER_OK);
	saved = publisher_launch_settings_info(app->snapshot->launch);
	ASSERT_NE(saved, nullptr);
	ASSERT_EQ(saved->run_argument_count, 3u);
	EXPECT_STREQ(saved->run_arguments[0], "--edited");
	EXPECT_STREQ(saved->run_arguments[1], "line\nbreak");
	EXPECT_STREQ(saved->run_arguments[2], "\t");
	EXPECT_FALSE(app->launch_dirty);
}
