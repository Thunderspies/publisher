#include "../../gui/widgets.cpp"
#include "../support.hpp"

#include <gtest/gtest.h>
#include <thread>

namespace {

class GuiPicker : public testing::Test {
protected:
	publisher_test::TemporaryDirectory temporary;
	gui_app *app = nullptr;
	gui_snapshot snapshot{};
	std::string source;
	std::string workspace;
	bool rendering = false;

	void SetUp() override
	{
		source = (temporary.path / "Game").u8string();
		workspace = (temporary.path / "Workspace").u8string();
		publisher_test::write(std::filesystem::u8path(source) /
			"data/first.txt", "first");
		publisher_test::write(std::filesystem::u8path(source) /
			"second.exe", "second");
		app = (gui_app *)calloc(1, sizeof(*app));
		ASSERT_NE(app, nullptr);
		snapshot.source = source.data();
		snapshot.workspace = workspace.data();
		app->snapshot = &snapshot;
	}

	void TearDown() override
	{
		abandon_dialog(app);
		gui_release_inspector_clear(&app->release_inspector);
		gui_draft_ui_clear(app);
		gui_additions_clear(&app->pending_files);
		if (rendering)
			publisher_gui_renderer_close(&app->render);
		free(app);
	}

	void frame()
	{
		publisher_gui_renderer_begin(&app->render);
		publisher_gui_renderer_end(&app->render);
		draw_dialog(app);
	}

	void open_review(int width, int height)
	{
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
		ASSERT_TRUE(publisher_gui_renderer_open(&app->render));
		rendering = true;
		ASSERT_TRUE(SDL_SetWindowSize(app->render.window, width,
			height));
		app->modal = MODAL_BASKET;
		for (int i = 0; i < 3; ++i) {
			frame();
			ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		}
		frame();
	}

	bool text_bounds(const char *value, struct nk_rect *bounds = nullptr)
	{
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			if (std::string(text->string, text->length) != value)
				continue;
			if (bounds)
				*bounds = nk_rect(text->x, text->y, text->w,
					text->h);
			return true;
		}
		return false;
	}

	void pointer(const struct nk_rect &bounds, Uint32 type)
	{
		float x = bounds.x + bounds.w / 2;
		float y = bounds.y + bounds.h / 2;
		ASSERT_TRUE(SDL_RenderCoordinatesToWindow(app->render.renderer,
			x, y, &x, &y));
		SDL_Event motion = {};
		motion.type = SDL_EVENT_MOUSE_MOTION;
		motion.motion.x = x;
		motion.motion.y = y;
		publisher_gui_renderer_event(&app->render, &motion);
		SDL_Event event = {};
		event.type = type;
		if (type == SDL_EVENT_MOUSE_WHEEL) {
			event.wheel.y = -20;
		} else {
			event.button.button = SDL_BUTTON_LEFT;
			event.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
			event.button.x = x;
			event.button.y = y;
		}
		publisher_gui_renderer_event(&app->render, &event);
	}

	void click(const char *value)
	{
		struct nk_rect bounds = {};
		ASSERT_TRUE(text_bounds(value, &bounds)) << value;
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
		for (Uint32 type : {SDL_EVENT_MOUSE_BUTTON_DOWN,
			SDL_EVENT_MOUSE_BUTTON_UP}) {
			publisher_gui_renderer_begin(&app->render);
			ASSERT_NO_FATAL_FAILURE(pointer(bounds, type));
			publisher_gui_renderer_end(&app->render);
			draw_dialog(app);
			if (type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
				ASSERT_TRUE(publisher_gui_renderer_draw(
					&app->render));
			}
		}
	}

	path_dialog *prepare()
	{
		path_dialog *dialog =
			(path_dialog *)SDL_calloc(1, sizeof(*dialog));
		dialog->mutex = SDL_CreateMutex();
		dialog->target = PATH_ADD_FILES;
		dialog->modal = app->modal;
		dialog->source = SDL_strdup(snapshot.source);
		dialog->workspace = SDL_strdup(snapshot.workspace);
		dialog->repository = snapshot.repository
			? SDL_strdup(snapshot.repository) : nullptr;
		app->dialog = dialog;
		return dialog;
	}
};

TEST_F(GuiPicker, SuggestedRepositoryNameRejectsAnUnsafeFilesParent)
{
	std::filesystem::path parent = temporary.path / "New Workspace";
	publisher_test::write(parent / "files", "occupied");
	char name[65] = "unchanged";
	publisher_error error{};
	EXPECT_NE(gui_files_repository_name(parent.u8string().c_str(), nullptr,
		name, &error), PUBLISHER_OK);
	EXPECT_STREQ(name, "");
	ASSERT_TRUE(std::filesystem::remove(parent / "files"));
	std::filesystem::path other = temporary.path / "Other Files";
	std::filesystem::create_directory(other);
	std::error_code linked;
	std::filesystem::create_directory_symlink(other, parent / "files",
		linked);
	if (!linked) {
		EXPECT_NE(gui_files_repository_name(parent.u8string().c_str(),
			nullptr, name, &error), PUBLISHER_OK);
		EXPECT_STREQ(name, "");
	}
}

TEST_F(GuiPicker, NativeBatchIsCopiedAndReviewedBeforeCapture)
{
	auto *dialog = prepare();
	std::string first = source + "/data/first.txt";
	std::string second = source + "/second.exe";
	const char *paths[] = {first.c_str(), second.c_str(), nullptr};
	std::thread callback([&] { dialog_result(dialog, paths, -1); });
	callback.join();
	first.assign("invalidated callback storage");
	second.clear();
	poll_dialog(app);
	EXPECT_EQ(app->dialog, nullptr);
	EXPECT_EQ(app->modal, MODAL_BASKET);
	EXPECT_FALSE(app->busy);
	ASSERT_EQ(app->pending_files.count, 2u);
	EXPECT_TRUE(gui_additions_contains(&app->pending_files,
		"data/first.txt"));
	EXPECT_TRUE(gui_additions_contains(&app->pending_files, "second.exe"));
	EXPECT_EQ(app->pending_files.items[0].compression,
		PUBLISHER_COMPRESSION_AUTO);
	EXPECT_EQ(app->pending_files.items[0].header_policy, GUI_HEADER_AUTO);
	EXPECT_FALSE(std::filesystem::exists(workspace));
}

TEST_F(GuiPicker, InitialFilesKeepRepositoryWizardAndReviewedOptions)
{
	app->modal = MODAL_NEW_REPOSITORY;
	app->new_repository_page = 1;
	ASSERT_EQ(gui_additions_add(&app->pending_files, "second.exe",
		PUBLISHER_COMPRESSION_NEVER,
		GUI_HEADER_NEVER), PUBLISHER_OK);
	std::string first = source + "/data/first.txt";
	std::string second = source + "/second.exe";
	const char *paths[] = {first.c_str(), second.c_str(), nullptr};
	dialog_result(prepare(), paths, -1);
	poll_dialog(app);
	EXPECT_EQ(app->modal, MODAL_NEW_REPOSITORY);
	EXPECT_EQ(app->new_repository_page, 1);
	ASSERT_EQ(app->pending_files.count, 2u);
	EXPECT_STREQ(app->pending_files.items[0].source, "second.exe");
	EXPECT_EQ(app->pending_files.items[0].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(app->pending_files.items[0].header_policy, GUI_HEADER_NEVER);
	EXPECT_FALSE(std::filesystem::exists(workspace));
}

TEST_F(GuiPicker, CancelAndErrorPreservePendingSelection)
{
	ASSERT_EQ(gui_additions_add(&app->pending_files, "second.exe",
		PUBLISHER_COMPRESSION_AUTO),
		PUBLISHER_OK);
	const char *cancelled[] = {nullptr};
	dialog_result(prepare(), cancelled, -1);
	poll_dialog(app);
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->pending_files.count, 1u);
	SDL_SetError("Native dialog unavailable");
	dialog_result(prepare(), nullptr, -1);
	poll_dialog(app);
	EXPECT_TRUE(app->error);
	EXPECT_NE(strstr(app->message, "Native dialog unavailable"), nullptr);
	EXPECT_EQ(app->pending_files.count, 1u);
}

TEST_F(GuiPicker, NewReviewDoesNotInheritEarlierPolicies)
{
	ASSERT_EQ(gui_additions_add(&app->pending_files, "data/first.txt",
		PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_NEVER),
		PUBLISHER_OK);
	std::string first = source + "/data/first.txt";
	const char *paths[] = {first.c_str(), nullptr};
	dialog_result(prepare(), paths, -1);
	poll_dialog(app);
	ASSERT_EQ(app->pending_files.count, 1u);
	EXPECT_STREQ(app->pending_files.items[0].source, "data/first.txt");
	EXPECT_EQ(app->pending_files.items[0].compression,
		PUBLISHER_COMPRESSION_AUTO);
	EXPECT_EQ(app->pending_files.items[0].header_policy, GUI_HEADER_AUTO);
}

TEST_F(GuiPicker, InvalidSelectionRejectsTheWholeBatch)
{
	ASSERT_EQ(gui_additions_add(&app->pending_files, "second.exe",
		PUBLISHER_COMPRESSION_AUTO),
		PUBLISHER_OK);
	std::string first = source + "/data/first.txt";
	std::string outside = (temporary.path / "outside.txt").u8string();
	publisher_test::write(std::filesystem::u8path(outside), "outside");
	const char *paths[] = {first.c_str(), outside.c_str(), nullptr};
	dialog_result(prepare(), paths, -1);
	poll_dialog(app);
	EXPECT_TRUE(app->error);
	EXPECT_EQ(app->modal, MODAL_NONE);
	ASSERT_EQ(app->pending_files.count, 1u);
	EXPECT_STREQ(app->pending_files.items[0].source, "second.exe");
	EXPECT_FALSE(std::filesystem::exists(workspace));
}

TEST_F(GuiPicker, StaleResultDoesNotEnterAnotherWorkspace)
{
	std::string first = source + "/data/first.txt";
	const char *paths[] = {first.c_str(), nullptr};
	dialog_result(prepare(), paths, -1);
	snapshot.workspace = (char *)"different-workspace";
	poll_dialog(app);
	EXPECT_EQ(app->dialog, nullptr);
	EXPECT_EQ(app->pending_files.count, 0u);
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiPicker, StaleResultDoesNotEnterAnotherRepository)
{
	std::string first = source + "/data/first.txt";
	const char *paths[] = {first.c_str(), nullptr};
	snapshot.repository = (char *)"private-repository";
	dialog_result(prepare(), paths, -1);
	snapshot.repository = (char *)"public-repository";
	poll_dialog(app);
	EXPECT_EQ(app->dialog, nullptr);
	EXPECT_EQ(app->pending_files.count, 0u);
	EXPECT_EQ(app->modal, MODAL_NONE);
}

TEST_F(GuiPicker, ClosingBeforeCallbackAbandonsOwnedState)
{
	auto *dialog = prepare();
	abandon_dialog(app);
	EXPECT_EQ(app->dialog, nullptr);
	const char *cancelled[] = {nullptr};
	std::thread callback([&] { dialog_result(dialog, cancelled, -1); });
	callback.join();
}

TEST_F(GuiPicker, ReviewShowsDistinctNamesAndCopiesCompletePaths)
{
	const char *prefix = "data/textures/environment/warehouse/interiors/"
		"wall_panels/northern_loading_bay/";
	std::string first = std::string(prefix) + "diffuse_v12.texture";
	std::string second = std::string(prefix) + "normal_v12.texture";
	for (const std::string &path : {first, second})
		ASSERT_EQ(gui_additions_add(&app->pending_files, path.c_str(),
		PUBLISHER_COMPRESSION_NEVER,
			GUI_HEADER_NEVER), PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(open_review(760, 540));
	EXPECT_TRUE(text_bounds("diffuse_v12.texture"));
	EXPECT_TRUE(text_bounds("normal_v12.texture"));
	ASSERT_NO_FATAL_FAILURE(click("Copy source path"));
	char *copied = SDL_GetClipboardText();
	ASSERT_NE(copied, nullptr);
	EXPECT_EQ(std::filesystem::u8path(copied),
		std::filesystem::u8path(source) / first);
	SDL_free(copied);
	ASSERT_NO_FATAL_FAILURE(click("Copy logical name"));
	copied = SDL_GetClipboardText();
	ASSERT_NE(copied, nullptr);
	EXPECT_STREQ(copied, first.c_str() + strlen("data/"));
	SDL_free(copied);
	ASSERT_EQ(app->pending_files.count, 2u);
	EXPECT_EQ(app->pending_files.items[0].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(app->pending_files.items[0].header_policy, GUI_HEADER_NEVER);
}

TEST_F(GuiPicker, MinimumReviewKeepsFooterOutsideItsOnlyScrollRegion)
{
	for (const char *name : {"data/first.texture", "data/second.texture",
	     "data/third.texture", "fourth.exe"})
		ASSERT_EQ(gui_additions_add(&app->pending_files, name,
		PUBLISHER_COMPRESSION_AUTO),
			PUBLISHER_OK);
	ASSERT_NO_FATAL_FAILURE(open_review(760, 540));
	struct nk_rect before = {};
	ASSERT_TRUE(text_bounds("Add selected files (4)", &before));
	EXPECT_LE(before.y + before.h, 540);
	ASSERT_TRUE(publisher_gui_renderer_draw(&app->render));
	publisher_gui_renderer_begin(&app->render);
	ASSERT_NO_FATAL_FAILURE(pointer(before, SDL_EVENT_MOUSE_WHEEL));
	publisher_gui_renderer_end(&app->render);
	draw_dialog(app);
	const struct nk_window *window = nk_window_find(&app->render.context,
		"Review selected files");
	ASSERT_NE(window, nullptr);
	EXPECT_EQ(window->scrollbar.y, 0u);
	struct nk_rect after = {};
	ASSERT_TRUE(text_bounds("Add selected files (4)", &after));
	EXPECT_FLOAT_EQ(after.y, before.y);
	ASSERT_NO_FATAL_FAILURE(click("Cancel"));
	EXPECT_EQ(app->modal, MODAL_NONE);
	EXPECT_EQ(app->pending_files.count, 0u);
}

} // namespace
