#include "../support.hpp"
#include "../fingerprint_support.hpp"
#include "../../gui/app.h"
#include <gtest/gtest.h>
#include <cucumber-cpp/autodetect.hpp>
#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

using cucumber::ScenarioScope;
namespace fs = std::filesystem;

namespace gui_acceptance {

namespace {

struct GuiScenario {
	publisher_test::TemporaryDirectory temporary;
	fs::path source = temporary.path / "Game Source";
	fs::path workspace = temporary.path / "Release Workspace";
	fs::path repository = temporary.path / "Shared File Repository";
	fs::path base_manifest = temporary.path / "Downloads" /
		"renamed base release.snapshot";
	std::unique_ptr<publisher_test::HttpServer> base_server;
	fs::path unrelated_workspace = temporary.path /
		"Imported Draft Workspace";
	fs::path preferences = temporary.path / "Settings" / "session.json";
	gui_controller *controller = nullptr;
	gui_app *app = nullptr;
	gui_snapshot *last = nullptr;
	const gui_snapshot *publication = nullptr;
	publisher_release *published = nullptr;
	std::vector<gui_snapshot *> snapshots;
	publisher_error error{};
	std::string asset_version;
	std::string game_version;
	std::string latest_asset_version;
	std::string inherited_asset_version;
	std::string inherited_game_version;
	std::vector<std::string> original_public_files;
	std::string original_release_bytes;
	std::string original_channel_bytes;
	std::string original_preferences_bytes;
	std::string original_asset_bytes;
	std::string original_game_bytes;
	std::string repair_object_bytes;
	fs::path repair_object;
	std::string reviewed_token;
	std::string selected_hogg;
	std::string release_name;
	std::string channel_name;
	std::string inspected_release_name;
	std::vector<std::string> remembered_releases;
	std::vector<std::string> remembered_release_bytes;
	gui_activity activity{};
	size_t failed_activity = 0;
	uint64_t prior_revision = 0;
	bool rendering = false;

	void close_app()
	{
		if (app) {
			auto recorded = std::find(snapshots.begin(),
				snapshots.end(), app->snapshot);
			if (app->snapshot && recorded == snapshots.end())
				gui_snapshot_free(&app->snapshot);
			abandon_dialog(app);
			gui_additions_clear(&app->pending_files);
			picker_clear(app);
			gui_draft_ui_clear(app);
			gui_keys_clear(&app->repository_expanded);
			table_clear(&app->added_table);
			table_clear(&app->draft_table);
			table_clear(&app->releases_table);
			table_clear(&app->channels_table);
			gui_review_clear(&app->review);
			gui_publish_review_clear(app);
			gui_activity_clear(&app->activity);
			gui_session_clear(&app->startup_session);
			gui_release_inspector_clear(&app->release_inspector);
			gui_channel_display_clear(app);
			arguments_clear(app);
			free(app->inspector_key);
			if (rendering)
				publisher_gui_renderer_close(&app->render);
			free(app);
			app = nullptr;
			rendering = false;
		}
	}

	~GuiScenario()
	{
		gui_controller_free(&controller);
		close_app();
		publisher_release_free(&published);
		gui_activity_clear(&activity);
		for (auto *snapshot : snapshots)
			gui_snapshot_free(&snapshot);
	}

	void run(const gui_request &request)
	{
		ASSERT_EQ(gui_controller_submit(controller, &request, &error),
			PUBLISHER_OK) << error.message;
		ASSERT_NO_FATAL_FAILURE(poll(request));
	}

	void poll(const gui_request &request)
	{
		last = nullptr;
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(10);
		while (!gui_controller_poll(controller, &last) &&
		       std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(
				std::chrono::milliseconds(1));
		ASSERT_NE(last, nullptr) << "GUI controller timed out";
		snapshots.push_back(last);
		ASSERT_EQ(gui_activity_append(&activity, &request, last),
			PUBLISHER_OK);
	}

	void finish_ui(bool successful = true)
	{
		ASSERT_NE(app, nullptr);
		ASSERT_TRUE(app->busy);
		auto previous = std::find(snapshots.begin(), snapshots.end(),
			app->snapshot);
		ASSERT_NE(previous, snapshots.end());
		snapshots.erase(previous);
		auto deadline = std::chrono::steady_clock::now() +
			std::chrono::seconds(10);
		while (app->busy &&
		       std::chrono::steady_clock::now() < deadline) {
			poll_controller(app);
			SDL_Delay(1);
		}
		ASSERT_FALSE(app->busy) << "GUI controller timed out";
		last = app->snapshot;
		ASSERT_NE(last, nullptr);
		snapshots.push_back(last);
		if (successful)
			ASSERT_EQ(last->status, PUBLISHER_OK)
				<< last->error.message;
		ASSERT_EQ(gui_activity_append(&activity, &app->submitted, last),
			PUBLISHER_OK);
	}

	void choose_source()
	{
		fs::create_directories(source / "data");
		ASSERT_EQ(gui_controller_create(&controller, &error),
			PUBLISHER_OK) << error.message;
		gui_request request{};
		std::string path = source.u8string();
		request.command = GUI_SOURCE;
		request.path = path.c_str();
		ASSERT_NO_FATAL_FAILURE(run(request));
		ASSERT_EQ(last->status, PUBLISHER_OK) << last->error.message;
	}

	void create_empty()
	{
		std::string path = workspace.u8string();
		std::string game = source.u8string();
		gui_request request{};
		request.command = GUI_CREATE;
		request.source = game.c_str();
		request.path = path.c_str();
		ASSERT_NO_FATAL_FAILURE(run(request));
		ASSERT_EQ(last->status, PUBLISHER_OK) << last->error.message;
	}

	void create(const char *base_file = nullptr, bool draft = true)
	{
		ASSERT_NO_FATAL_FAILURE(create_empty());
		fs::create_directories(repository / "versions");
		fs::create_directories(repository / "objects");
		std::string files = repository.u8string();
		gui_request request{};
		request.command = GUI_REPOSITORY_ADD;
		request.name = "default";
		request.path = files.c_str();
		ASSERT_NO_FATAL_FAILURE(run(request));
		ASSERT_EQ(last->status, PUBLISHER_OK) << last->error.message;
		if (!draft)
			return;
		request = {};
		request.command = GUI_NEW_DRAFT;
		request.base_file = base_file;
		ASSERT_NO_FATAL_FAILURE(run(request));
		ASSERT_EQ(last->status, PUBLISHER_OK) << last->error.message;
	}

	void editor()
	{
		if (!app) {
			app = (gui_app *)calloc(1, sizeof(*app));
			if (app)
				app->editor_target = app->editor_cursor = -1;
		}
		ASSERT_NE(app, nullptr);
		app->controller = controller;
		bool changed = app->snapshot != last;
		app->snapshot = last;
		app->busy = 0;
		int editing = app->launch_text_active &&
			app->tab == GUI_TAB_DRAFT && app->modal == MODAL_NONE;
		if (changed && last->launch && !app->launch_dirty && !editing)
			ASSERT_TRUE(launch_load(app));
	}

	void dialog_paths(const std::vector<std::string> &paths, int target)
	{
		ASSERT_NO_FATAL_FAILURE(editor());
		path_dialog *dialog = (path_dialog *)SDL_calloc(1,
			sizeof(*dialog));
		ASSERT_NE(dialog, nullptr);
		dialog->mutex = SDL_CreateMutex();
		ASSERT_NE(dialog->mutex, nullptr);
		app->dialog = dialog;
		dialog->source = SDL_strdup(last->source);
		dialog->workspace = SDL_strdup(last->workspace);
		dialog->repository = last->repository
			? SDL_strdup(last->repository) : nullptr;
		dialog->paths = (char **)SDL_calloc(paths.size(),
			sizeof(*dialog->paths));
		ASSERT_NE(dialog->source, nullptr);
		ASSERT_NE(dialog->workspace, nullptr);
		if (last->repository)
			ASSERT_NE(dialog->repository, nullptr);
		ASSERT_NE(dialog->paths, nullptr);
		dialog->count = paths.size();
		for (size_t i = 0; i < paths.size(); ++i) {
			dialog->paths[i] = SDL_strdup(paths[i].c_str());
			ASSERT_NE(dialog->paths[i], nullptr);
		}
		dialog->target = target;
		dialog->modal = app->modal;
		dialog->done = 1;
		poll_dialog(app);
		ASSERT_EQ(app->dialog, nullptr);
		ASSERT_FALSE(app->error) << app->message;
	}

	void choose(const std::vector<const char *> &relative)
	{
		std::vector<std::string> paths;
		for (const char *path : relative)
			paths.push_back((source / path).u8string());
		ASSERT_NO_FATAL_FAILURE(dialog_paths(paths, PATH_ADD_FILES));
	}

	void choose_release(const std::string &name)
	{
		if (name != app->channel_release) {
			const char *current = *app->channel_release
				? app->channel_release : "Choose a release";
			ASSERT_NO_FATAL_FAILURE(click(current, true));
			ASSERT_NO_FATAL_FAILURE(click(name.c_str(), true));
		}
		EXPECT_STREQ(app->channel_release, name.c_str());
	}

	void edit_display_field(size_t index, gui_display_mode mode,
		const char *value, const char *seconds = "")
	{
		ASSERT_TRUE(app->channel_display_ready);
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

	void stored(const char *name, publisher_encoding encoding)
	{
		const gui_capture *capture = nullptr;
		for (size_t i = 0; i < last->capture_count; ++i)
			if (!strcmp(last->captures[i].name, name))
				capture = last->captures + i;
		ASSERT_NE(capture, nullptr) << name;
		const char *roots[] = {last->repository};
		publisher_version *version = nullptr;
		ASSERT_EQ(publisher_read_version(roots, 1, name,
			capture->version, nullptr, nullptr, &version, &error),
			PUBLISHER_OK) << error.message;
		const auto *info = publisher_version_info(version);
		EXPECT_STREQ(info->name, name);
		EXPECT_EQ(info->encoding, encoding);
		publisher_version_free(&version);
	}

	void read_version(const char *name, const char *fingerprint,
		publisher_version **out)
	{
		const char *roots[] = {last->repository};
		ASSERT_EQ(publisher_read_version(roots, 1, name, fingerprint,
			nullptr, nullptr, out, &error), PUBLISHER_OK)
			<< error.message;
	}

	const publisher_selection *selected(const std::string &version)
	{
		const auto *items = publisher_selections_data(last->selections);
		for (size_t i = 0; i < publisher_selections_count(
			last->selections); ++i)
			if (version == items[i].version)
				return items + i;
		return nullptr;
	}

	void change(const char *name, publisher_change_kind kind,
		const char *before, const char *after)
	{
		const publisher_change *found = nullptr;
		const auto *items = publisher_changes_data(last->changes);
		size_t count = publisher_changes_count(last->changes);
		auto digest = publisher_test::empty_fingerprint(name)
			.substr(0, 64);
		for (size_t i = 0; i < count; ++i)
			if (!strcmp(items[i].name, name) ||
				digest == items[i].name)
				found = items + i;
		ASSERT_NE(found, nullptr) << name;
		EXPECT_EQ(found->kind, kind);
		EXPECT_STREQ(found->before_version, before);
		EXPECT_STREQ(found->after_version, after);
	}

	void base_release()
	{
		inherited_asset_version = publisher_test::empty_fingerprint(
			"bin/base.txt");
		inherited_game_version = publisher_test::empty_fingerprint(
			"game.exe");
		publisher_release_entry entries[] = {
			{"bin/base.txt", inherited_asset_version.c_str(),
			 PUBLISHER_ASSET, "piggs/base.hogg"},
			{"game.exe", inherited_game_version.c_str(),
			 PUBLISHER_LOOSE, nullptr}
		};
		const char *archives[] = {"piggs/base.hogg"};
		const char *arguments[] = {"", "-project", "Base Mod"};
		publisher_release_info info{};
		info.name = "base";
		info.entries = entries;
		info.entry_count = 2;
		info.archives = archives;
		info.archive_count = 1;
		info.entrypoint = "game.exe";
		info.run_arguments = arguments;
		info.run_argument_count = 3;
		publisher_buffer *encoded = nullptr;
		ASSERT_EQ(publisher_release_encode(&info, &encoded, &error),
			PUBLISHER_OK) << error.message;
		std::string bytes((const char *)publisher_buffer_data(encoded),
			publisher_buffer_size(encoded));
		publisher_test::write(base_manifest, bytes);
		publisher_buffer_free(&encoded);
	}

	std::vector<std::string> public_files()
	{
		std::vector<std::string> files;
		for (const char *child : {"objects", "versions"})
			for (const auto &entry :
			     fs::directory_iterator(repository / child))
				files.push_back(entry.path().u8string());
		std::sort(files.begin(), files.end());
		return files;
	}

	void open_renderer()
	{
		ASSERT_NO_FATAL_FAILURE(editor());
		if (rendering)
			return;
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
		SDL_SetHint(SDL_HINT_RENDER_DRIVER, "software");
		rendering = true;
		ASSERT_TRUE(publisher_gui_renderer_open(&app->render))
			<< app->render.error;
	}

	void frame()
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render))
			<< app->render.error;
		publisher_gui_renderer_begin(&app->render);
		publisher_gui_renderer_end(&app->render);
		draw_app(app);
	}

	bool has_text(const char *value, struct nk_rect *bounds = nullptr)
	{
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			if (std::string(text->string, text->length) == value) {
				if (bounds)
					*bounds = nk_rect(text->x, text->y,
						text->w, text->h);
				return true;
			}
		}
		return false;
	}

	bool has_wrapped_text(const char *value)
	{
		std::string drawn;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			for (int i = 0; i < text->length; ++i) {
				char c = text->string[i];
				if (c == '\n' || c == '\t' || c == '\r')
					c = ' ';
				if (c != ' ' || drawn.empty() ||
					drawn.back() != ' ')
					drawn.push_back(c);
			}
			if (!drawn.empty() && drawn.back() != ' ')
				drawn.push_back(' ');
		}
		return drawn.find(value) != std::string::npos;
	}

	void click(const char *value, bool last_match = false)
	{
		ASSERT_NO_FATAL_FAILURE(frame());
		struct nk_rect bounds = {};
		bool found = false;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			if (std::string(text->string, text->length) != value)
				continue;
			bounds = nk_rect(text->x, text->y, text->w, text->h);
			found = true;
			if (!last_match)
				break;
		}
		ASSERT_TRUE(found) << value;
		ASSERT_NO_FATAL_FAILURE(click_bounds(bounds));
	}

	void click_bounds(const struct nk_rect &bounds)
	{
		int x = (int)(bounds.x + bounds.w / 2);
		int y = (int)(bounds.y + bounds.h / 2);
		for (int down : {1, 0}) {
			ASSERT_TRUE(publisher_gui_renderer_draw(&app->render))
				<< app->render.error;
			nk_input_begin(&app->render.context);
			nk_input_motion(&app->render.context, x, y);
			nk_input_button(&app->render.context, NK_BUTTON_LEFT,
				x, y, down);
			nk_input_end(&app->render.context);
			draw_app(app);
		}
	}

	void hover_bounds(const struct nk_rect &bounds)
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render))
			<< app->render.error;
		nk_input_begin(&app->render.context);
		nk_input_motion(&app->render.context,
			(int)(bounds.x + bounds.w / 2),
			(int)(bounds.y + bounds.h / 2));
		nk_input_end(&app->render.context);
		draw_app(app);
	}

	void type_text(const char *value)
	{
		ASSERT_TRUE(publisher_gui_renderer_draw(&app->render))
			<< app->render.error;
		nk_input_begin(&app->render.context);
		for (const char *cursor = value; *cursor; ++cursor)
			nk_input_char(&app->render.context, *cursor);
		nk_input_end(&app->render.context);
		draw_app(app);
	}

	std::string run_text()
	{
		if (!app->launch_text_ready)
			return {};
		const char *text = nk_str_get_const(&app->launch_text.string);
		return text ? std::string(text, (size_t)nk_str_len_char(
			&app->launch_text.string)) : std::string();
	}

	void channel_release_cell(const std::string &channel,
		const std::string &release, struct nk_rect *bounds)
	{
		ASSERT_NO_FATAL_FAILURE(frame());
		struct nk_rect row = {};
		bool found = false;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			if (std::string(text->string, text->length) != channel)
				continue;
			row = nk_rect(text->x, text->y, text->w, text->h);
			found = true;
			break;
		}
		ASSERT_TRUE(found) << channel;
		found = false;
		float center = row.y + row.h / 2;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			std::string value(text->string, text->length);
			if (value != release ||
				text->x <= row.x || center < text->y ||
				center >= text->y + text->h)
				continue;
			*bounds = nk_rect(text->x, text->y, text->w, text->h);
			found = true;
			break;
		}
		ASSERT_TRUE(found) << channel << " -> " << release;
	}

	void click_inline(const char *name, size_t from_right = 0,
		bool before_text = false)
	{
		ASSERT_NO_FATAL_FAILURE(frame());
		if (app->busy && app->submitted.command == GUI_VERSION) {
			ASSERT_NO_FATAL_FAILURE(finish_ui(false));
			ASSERT_NO_FATAL_FAILURE(frame());
		}
		struct nk_rect text = {};
		bool found = false;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *drawn =
				(const struct nk_command_text *)command;
			if (std::string(drawn->string, drawn->length) != name)
				continue;
			text = nk_rect(drawn->x, drawn->y, drawn->w, drawn->h);
			found = true;
			break;
		}
		ASSERT_TRUE(found) << name;
		std::vector<struct nk_rect> buttons;
		float center = text.y + text.h / 2;
		float unit = row_height(app);
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_RECT_FILLED)
				continue;
			const auto *rect =
				(const struct nk_command_rect_filled *)command;
			bool side = before_text ? rect->x < text.x
				: rect->x > text.x;
			if (!side || center < rect->y ||
				center >= rect->y + rect->h ||
				rect->h < unit - 4 || rect->h > unit + 2 ||
				rect->w + 2 < rect->h || rect->w > rect->h + 2)
				continue;
			float x = rect->x + rect->w / 2.0f;
			bool duplicate = false;
			for (const auto &button : buttons) {
				float other = button.x + button.w / 2;
				duplicate |= x > other - 2 && x < other + 2;
			}
			if (!duplicate)
				buttons.push_back(nk_rect(rect->x, rect->y,
					rect->w, rect->h));
		}
		std::sort(buttons.begin(), buttons.end(),
			[](const struct nk_rect &a, const struct nk_rect &b) {
				return a.x > b.x;
			});
		ASSERT_LT(from_right, buttons.size()) << name;
		ASSERT_NO_FATAL_FAILURE(click_bounds(buttons[from_right]));
	}

	void open_publish()
	{
		ASSERT_NO_FATAL_FAILURE(open_renderer());
		app->modal = MODAL_NONE;
		app->tab = GUI_TAB_DRAFT;
		ASSERT_NO_FATAL_FAILURE(frame());
		if (app->busy && app->submitted.command == GUI_VERSION)
			ASSERT_NO_FATAL_FAILURE(finish_ui(false));
		ASSERT_NO_FATAL_FAILURE(click("Publish release..."));
		ASSERT_EQ(app->modal, MODAL_REVIEW);
		ASSERT_TRUE(app->busy) << app->message;
		EXPECT_EQ(app->submitted.command, GUI_REVIEW);
		ASSERT_NO_FATAL_FAILURE(finish_ui());
		ASSERT_NE(app->reviewed_release, nullptr);
		ASSERT_EQ(strlen(app->publish_review_token), 64u);
		reviewed_token = app->publish_review_token;
		if (!*app->release_name && !*last->editing_release) {
			ASSERT_NO_FATAL_FAILURE(click("Verify and publish"));
			EXPECT_FALSE(app->busy);
			EXPECT_FALSE(gui_controller_busy(controller));
			EXPECT_EQ(app->modal, MODAL_REVIEW);
			EXPECT_TRUE(has_text("Enter a release name "
				"before publishing."));
		}
	}

	void confirm_publish(const std::string &name, bool successful = true)
	{
		ASSERT_EQ(app->modal, MODAL_REVIEW);
		SDL_strlcpy(app->release_name, name.c_str(),
			sizeof(app->release_name));
		ASSERT_NO_FATAL_FAILURE(frame());
		bool notice = false;
		const struct nk_command *command = nullptr;
		nk_foreach(command, &app->render.context) {
			if (command->type != NK_COMMAND_TEXT)
				continue;
			const auto *text =
				(const struct nk_command_text *)command;
			std::string value(text->string, text->length);
			notice |= value.find("unverified") != std::string::npos;
		}
		EXPECT_TRUE(notice);
		ASSERT_NO_FATAL_FAILURE(click("Verify and publish"));
		ASSERT_TRUE(app->busy) << app->message;
		EXPECT_EQ(app->submitted.command, GUI_PUBLISH);
		ASSERT_NO_FATAL_FAILURE(finish_ui(successful));
		if (successful)
			ASSERT_EQ(last->publication_completed, 1);
		if (last->publication_completed) {
			release_name = name;
			publisher_release_free(&published);
			std::string releases = (fs::u8path(last->workspace) /
				"releases").u8string();
			ASSERT_EQ(publisher_read_release(releases.c_str(),
				name.c_str(), nullptr, nullptr, &published,
				&error),
				PUBLISHER_OK) << error.message;
			ASSERT_NE(published, nullptr);
		}
	}

	void ensure_archive(const char *archive)
	{
		const char *const *items =
			publisher_strings_data(last->archives);
		for (size_t i = 0;
			i < publisher_strings_count(last->archives); ++i)
			if (!strcmp(items[i], archive))
				return;
		gui_request request{};
		request.command = GUI_ARCHIVE_ADD;
		request.archive = archive;
		ASSERT_NO_FATAL_FAILURE(run(request));
		ASSERT_EQ(last->status, PUBLISHER_OK) << last->error.message;
	}

	std::string asset_destination()
	{
		const auto *items = publisher_selections_data(last->selections);
		for (size_t i = 0; i <
			publisher_selections_count(last->selections); ++i)
			if (!strcmp(items[i].name, "bin/example.txt") &&
				items[i].kind == PUBLISHER_ASSET)
				return items[i].archive;
		return "piggs/assets.hogg";
	}

	void stage_destination(publisher_file_kind kind, const char *archive,
		const char *name)
	{
		if (kind == PUBLISHER_ASSET)
			ASSERT_NO_FATAL_FAILURE(ensure_archive(archive));
		ASSERT_NO_FATAL_FAILURE(open_renderer());
		app->tab = GUI_TAB_DRAFT;
		ASSERT_NO_FATAL_FAILURE(click_inline(archive ? archive
			: "Loose files", kind == PUBLISHER_ASSET ? 1 : 0));
		ASSERT_EQ(app->modal, MODAL_REFERENCE);
		EXPECT_EQ(app->picker_kind, kind);
		EXPECT_STREQ(app->picker_archive, archive ? archive : "");
		ASSERT_EQ(app->picker_table.selected.count, 0u);
		SDL_strlcpy(app->picker_table.filter, name,
			sizeof(app->picker_table.filter));
		ASSERT_NO_FATAL_FAILURE(click(name, true));
		ASSERT_EQ(app->picker_table.selected.count, 1u);
		EXPECT_TRUE(gui_keys_contains(&app->picker_table.selected,
			name));
	}

	void apply_picker()
	{
		ASSERT_NE(app, nullptr);
		size_t count = app->picker_table.selected.count;
		std::string apply =
			"Apply selected files (" + std::to_string(count) + ")";
		ASSERT_NO_FATAL_FAILURE(click(apply.c_str(), true));
		ASSERT_TRUE(app->busy) << app->message;
		EXPECT_EQ(app->modal, MODAL_REFERENCE);
		EXPECT_EQ(app->submitted.command, GUI_SELECT_DESTINATION);
		ASSERT_NO_FATAL_FAILURE(finish_ui());
		EXPECT_EQ(app->modal, MODAL_NONE);
		EXPECT_EQ(last->selection_succeeded_count, count);
	}
};

}

GIVEN("^a GUI source directory$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->choose_source());
}

WHEN("^I choose the workspace with the Open or create form$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	ASSERT_NO_FATAL_FAILURE(s->click("Workspace..."));
	if (s->app->workspace_mode == GUI_WORKSPACE_CURRENT)
		ASSERT_NO_FATAL_FAILURE(s->click("Open or create"));
	std::string path = s->workspace.u8string();
	SDL_strlcpy(s->app->workspace, path.c_str(), sizeof(s->app->workspace));
	ASSERT_NO_FATAL_FAILURE(s->click("Open or create workspace", true));
	ASSERT_EQ(s->app->submitted.command, GUI_WORKSPACE_SELECT);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
	EXPECT_EQ(fs::u8path(s->last->workspace), s->workspace);
}

GIVEN("^a GUI session with a separate source and release workspace$")
{
	ScenarioScope<GuiScenario> s;
	fs::create_directories(s->source / "data");
	ASSERT_EQ(gui_controller_create(&s->controller, &s->error),
		PUBLISHER_OK) << s->error.message;
	ASSERT_NO_FATAL_FAILURE(s->create());
}

GIVEN("^a GUI session with private workspace preferences$")
{
	ScenarioScope<GuiScenario> s;
	fs::create_directories(s->source / "data");
	std::string preferences = s->preferences.u8string();
	ASSERT_EQ(gui_controller_create(&s->controller, &s->error,
		preferences.c_str()), PUBLISHER_OK) << s->error.message;
	ASSERT_NO_FATAL_FAILURE(s->create());
	ASSERT_NO_FATAL_FAILURE(s->editor());
}

GIVEN("^a GUI workspace with a connected repository and no draft$")
{
	ScenarioScope<GuiScenario> s;
	fs::create_directories(s->source / "data");
	ASSERT_EQ(gui_controller_create(&s->controller, &s->error),
		PUBLISHER_OK) << s->error.message;
	ASSERT_NO_FATAL_FAILURE(s->create(nullptr, false));
	EXPECT_EQ(s->last->has_draft, 0);
}

GIVEN("^an empty GUI workspace with private workspace preferences$")
{
	ScenarioScope<GuiScenario> s;
	fs::create_directories(s->source / "data");
	std::string preferences = s->preferences.u8string();
	ASSERT_EQ(gui_controller_create(&s->controller, &s->error,
		preferences.c_str()), PUBLISHER_OK) << s->error.message;
	ASSERT_NO_FATAL_FAILURE(s->create_empty());
	ASSERT_NO_FATAL_FAILURE(s->editor());
}

THEN("^the GUI workspace has no repository and no release draft$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->last->repository, nullptr);
	EXPECT_EQ(publisher_repository_connections_count(s->last->repositories),
		0u);
	EXPECT_EQ(s->last->has_draft, 0);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
	EXPECT_EQ(publisher_strings_count(s->last->releases), 0u);
	EXPECT_FALSE(fs::exists(s->workspace / "files"));
	EXPECT_FALSE(fs::exists(s->source / ".publisher"));
}

THEN("^the Published releases tab is (disabled|available)$")
{
	REGEX_PARAM(std::string, state);
	ScenarioScope<GuiScenario> s;
	if (!s->rendering)
		ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	else
		ASSERT_NO_FATAL_FAILURE(s->editor());
	s->app->tab = GUI_TAB_FILES;
	ASSERT_NO_FATAL_FAILURE(s->click("Published releases"));
	if (state == "available")
		EXPECT_EQ(s->app->tab, GUI_TAB_PUBLISHED);
	else {
		EXPECT_EQ(s->app->tab, GUI_TAB_FILES);
		EXPECT_TRUE(s->has_text("There are no published "
			"releases yet."));
	}
}

WHEN("^I create named file repo \"([^\"]+)\" (with|without) "
	"initial files using the wizard$")
{
	REGEX_PARAM(std::string, name);
	REGEX_PARAM(std::string, initial);
	ScenarioScope<GuiScenario> s;
	if (!s->rendering)
		ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	else
		ASSERT_NO_FATAL_FAILURE(s->editor());
	s->app->tab = GUI_TAB_FILES;
	ASSERT_NO_FATAL_FAILURE(s->click(s->last->repository
		? "New file repo..." : "Create file repo"));
	ASSERT_EQ(s->app->modal, MODAL_NEW_REPOSITORY);
	SDL_strlcpy(s->app->new_repository_name, name.c_str(),
		sizeof(s->app->new_repository_name));
	ASSERT_NO_FATAL_FAILURE(s->click("Next"));
	ASSERT_EQ(s->app->new_repository_page, 1);
	if (initial == "with")
		ASSERT_NO_FATAL_FAILURE(s->choose({"data/bin/example.txt",
			"Game.exe"}));
	EXPECT_FALSE(fs::exists(s->workspace / "files" / name));
	ASSERT_NO_FATAL_FAILURE(s->click("Create repository"));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_REPOSITORY_CREATE);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
	EXPECT_EQ(s->last->repository_created, 1);
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	s->repository = s->workspace / "files" / name;
	if (initial == "with") {
		ASSERT_EQ(s->last->capture_count, 2u);
		s->asset_version = s->last->captures[0].version;
		s->game_version = s->last->captures[1].version;
	}
}

THEN("^managed file repo \"([^\"]+)\" is active with ([0-9]+) "
	"stored versions and no draft$")
{
	REGEX_PARAM(std::string, name);
	REGEX_PARAM(int, count);
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->last->repository, nullptr);
	EXPECT_EQ(fs::u8path(s->last->repository),
		s->workspace / "files" / name);
	EXPECT_TRUE(fs::is_directory(s->workspace / "files" / name));
	EXPECT_EQ(publisher_repository_versions_count(s->last->inventory),
		(size_t)count);
	EXPECT_EQ(s->last->has_draft, 0);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
	EXPECT_EQ(publisher_strings_count(s->last->releases), 0u);
}

WHEN("^I explicitly create an empty release draft$")
{
	ScenarioScope<GuiScenario> s;
	gui_request request{};
	request.command = GUI_NEW_DRAFT;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^the empty release draft is present$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->last->has_draft, 1);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
	EXPECT_EQ(publisher_changes_count(s->last->changes), 1u);
	ASSERT_EQ(publisher_strings_count(s->last->archives), 1u);
	EXPECT_STREQ(publisher_strings_data(s->last->archives)[0],
		"piggs/assets.hogg");
}

THEN("^the published empty release retains the empty draft$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->last->has_draft, 1);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
	ASSERT_NE(s->published, nullptr);
	EXPECT_EQ(publisher_release_info_get(s->published)->entry_count,
		0u);
	EXPECT_EQ(publisher_strings_count(s->last->releases), 1u);
}

WHEN("^I restart the GUI using its remembered workspace$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_TRUE(fs::is_regular_file(s->preferences));
	gui_controller_free(&s->controller);
	s->close_app();
	s->last = nullptr;
	std::string preferences = s->preferences.u8string();
	ASSERT_EQ(gui_controller_create(&s->controller, &s->error,
		preferences.c_str()), PUBLISHER_OK) << s->error.message;
	ASSERT_NO_FATAL_FAILURE(s->editor());
	restore_workspace(s->app, preferences.c_str());
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_OPEN);
	ASSERT_NO_FATAL_FAILURE(s->poll(s->app->submitted));
	s->app->snapshot = s->last;
	s->app->busy = 0;
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	EXPECT_EQ(s->last->preference_error.status, PUBLISHER_OK);
}

THEN("^the remembered workspace restores its draft and launch settings$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(fs::u8path(s->last->workspace), s->workspace);
	EXPECT_EQ(fs::u8path(s->last->source), s->source);
	EXPECT_EQ(fs::u8path(s->last->repository), s->repository);
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	const auto *items = publisher_selections_data(s->last->selections);
	EXPECT_STREQ(items[0].name, "bin/example.txt");
	EXPECT_STREQ(items[0].version, s->asset_version.c_str());
	EXPECT_STREQ(items[0].archive, "piggs/mod.hogg");
	EXPECT_EQ(items[0].kind, PUBLISHER_ASSET);
	EXPECT_STREQ(items[1].name, "game.exe");
	EXPECT_STREQ(items[1].version, s->game_version.c_str());
	EXPECT_EQ(items[1].kind, PUBLISHER_LOOSE);
	EXPECT_EQ(items[1].archive, nullptr);
	const auto *launch = publisher_launch_settings_info(s->last->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_STREQ(launch->entrypoint, "game.exe");
	ASSERT_EQ(launch->run_argument_count, 3u);
	EXPECT_STREQ(launch->run_arguments[0], "");
	EXPECT_STREQ(launch->run_arguments[1], "-project");
	EXPECT_STREQ(launch->run_arguments[2], "My Mod");
}

THEN("^its configured repository inventory is available after restart$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->last->capture_count, 0u);
	ASSERT_EQ(s->last->inventory_error.status, PUBLISHER_OK);
	ASSERT_EQ(publisher_repository_versions_count(s->last->inventory), 2u);
	const auto *items = publisher_repository_versions_data(
		s->last->inventory);
	EXPECT_STREQ(items[0].name, "bin/example.txt");
	EXPECT_STREQ(items[0].version, s->asset_version.c_str());
	EXPECT_STREQ(items[1].name, "game.exe");
	EXPECT_STREQ(items[1].version, s->game_version.c_str());
}

GIVEN("^the game source has an asset and a loose executable$")
{
	ScenarioScope<GuiScenario> s;
	publisher_test::write(s->source / "data/bin/example.txt", "asset v1");
	publisher_test::write(s->source / "Game.exe", "executable");
}

WHEN("^I choose those two files in the native file picker$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->choose({"data/bin/example.txt",
		"Game.exe"}));
}

THEN("^the GUI reviews both files without storing versions$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->app, nullptr);
	EXPECT_EQ(s->app->modal, MODAL_BASKET);
	EXPECT_EQ(s->app->pending_files.count, 2u);
	EXPECT_TRUE(gui_additions_contains(&s->app->pending_files,
		"data/bin/example.txt"));
	EXPECT_TRUE(gui_additions_contains(&s->app->pending_files, "Game.exe"));
	EXPECT_EQ(s->last->capture_count, 0u);
	EXPECT_FALSE(gui_controller_busy(s->controller));
	EXPECT_TRUE(fs::is_empty(s->repository / "versions"));
	EXPECT_TRUE(fs::is_empty(s->repository / "objects"));
}

GIVEN("^source files for mixed capture policies$")
{
	ScenarioScope<GuiScenario> s;
	publisher_test::write(s->source / "data/plain.txt",
		std::string(65536, 'P'));
	publisher_test::write(s->source / "data/loose.txt", "loose under data");
	publisher_test::write(s->source / "packed.txt",
		std::string(65536, 'Q'));
	publisher_test::write(s->source / "Game.exe", "executable");
}

WHEN("^I choose the mixed files in the native file picker$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->choose({"data/plain.txt", "data/loose.txt",
		"packed.txt", "Game.exe"}));
}

THEN("^review suggests logical names and automatic storage policies$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->app, nullptr);
	ASSERT_EQ(s->app->pending_files.count, 4u);
	const auto *items = s->app->pending_files.items;
	const char *names[] = {"plain.txt", "loose.txt", "packed.txt",
		"game.exe"};
	for (size_t i = 0; i < 4; ++i) {
		EXPECT_EQ(items[i].compression, PUBLISHER_COMPRESSION_AUTO);
		EXPECT_EQ(items[i].header_policy, GUI_HEADER_AUTO);
		char *name = nullptr;
		ASSERT_EQ(gui_files_name(items[i].source,
			&name, &s->error, items[i].name), PUBLISHER_OK)
			<< s->error.message;
		EXPECT_STREQ(name, names[i]);
		free(name);
	}
	EXPECT_EQ(s->last->capture_count, 0u);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
	EXPECT_FALSE(gui_controller_busy(s->controller));
}

WHEN("^I review \"([^\"]+)\" with (Auto|Never) compression$")
{
	REGEX_PARAM(std::string, source);
	REGEX_PARAM(std::string, compression);
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->app, nullptr);
	gui_add_request *item = nullptr;
	for (size_t i = 0; i < s->app->pending_files.count; ++i)
		if (source == s->app->pending_files.items[i].source)
			item = s->app->pending_files.items + i;
	ASSERT_NE(item, nullptr);
	item->compression = compression == "Auto" ? PUBLISHER_COMPRESSION_AUTO
		: PUBLISHER_COMPRESSION_NEVER;
}

WHEN("^I set the logical name for \"([^\"]+)\" to \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, source);
	REGEX_PARAM(std::string, name);
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->app, nullptr);
	auto *files = &s->app->pending_files;
	size_t i = 0;
	while (i < files->count && source != files->items[i].source)
		++i;
	ASSERT_LT(i, files->count);
	ASSERT_EQ(gui_additions_set_name(files, i, name.c_str()), PUBLISHER_OK);
}

THEN("^each capture has its reviewed logical name and stored encoding$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->capture_count, 4u);
	EXPECT_EQ(s->last->requested_count, 4u);
	EXPECT_EQ(s->last->added_count, 4u);
	ASSERT_NO_FATAL_FAILURE(s->stored("plain.txt",
		PUBLISHER_RAW));
	ASSERT_NO_FATAL_FAILURE(s->stored("data/loose.txt",
		PUBLISHER_RAW));
	ASSERT_NO_FATAL_FAILURE(s->stored("packed.txt",
		PUBLISHER_ZLIB));
	ASSERT_NO_FATAL_FAILURE(s->stored("game.exe",
		PUBLISHER_RAW));
}

THEN("^reviewed captures leave sources and the draft unchanged$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
	EXPECT_FALSE(fs::exists(s->source / ".publisher"));
	EXPECT_FALSE(fs::exists(s->source / "data/.publisher"));
	EXPECT_EQ(publisher_test::read(s->source / "data/plain.txt"),
		std::string(65536, 'P'));
	EXPECT_EQ(publisher_test::read(s->source / "data/loose.txt"),
		"loose under data");
	EXPECT_EQ(publisher_test::read(s->source / "packed.txt"),
		std::string(65536, 'Q'));
	EXPECT_EQ(publisher_test::read(s->source / "Game.exe"), "executable");
}

GIVEN("^a valid texture source with a four-byte header$")
{
	ScenarioScope<GuiScenario> s;
	publisher_test::write(s->source / "data/bin/header.texture",
		std::string("\x04\x00\x00\x00", 4) + std::string(65536, 'T'));
}

WHEN("^I choose the valid texture in the native file picker$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->choose({"data/bin/header.texture"}));
}

THEN("^the reviewed header policy defaults to Auto$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->app, nullptr);
	ASSERT_EQ(s->app->pending_files.count, 1u);
	EXPECT_EQ(s->app->pending_files.items[0].header_policy,
		GUI_HEADER_AUTO);
}

WHEN("^I review \"([^\"]+)\" with (Auto|Never) header caching$")
{
	REGEX_PARAM(std::string, source);
	REGEX_PARAM(std::string, policy);
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->app, nullptr);
	gui_add_request *item = nullptr;
	for (size_t i = 0; i < s->app->pending_files.count; ++i)
		if (source == s->app->pending_files.items[i].source)
			item = s->app->pending_files.items + i;
	ASSERT_NE(item, nullptr);
	item->header_policy = policy == "Auto" ? GUI_HEADER_AUTO
		: GUI_HEADER_NEVER;
}

THEN("^the stored texture retains its automatic four-byte header$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->capture_count, 1u);
	publisher_version *version = nullptr;
	ASSERT_NO_FATAL_FAILURE(s->read_version("bin/header.texture",
		s->last->captures[0].version, &version));
	const auto *info = publisher_version_info(version);
	EXPECT_EQ(info->header_recipe.mode, PUBLISHER_HEADER_U32LE);
	EXPECT_EQ(info->header_size, 4u);
	EXPECT_NE(info->header_sha256, nullptr);
	publisher_version_free(&version);
}

WHEN("^I stage the texture in the draft file picker$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->stage_destination(PUBLISHER_ASSET,
		"piggs/assets.hogg", "bin/header.texture"));
	ASSERT_EQ(s->app->picker_table.selected.count, 1u);
	EXPECT_TRUE(gui_keys_contains(&s->app->picker_table.selected,
		"bin/header.texture"));
}

THEN("^the header-bearing texture is selected for the draft$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->capture_count, 1u);
	ASSERT_EQ(publisher_selections_count(s->last->selections), 1u);
	const auto *selected = publisher_selections_data(s->last->selections);
	EXPECT_STREQ(selected[0].version, s->last->captures[0].version);
	s->prior_revision = s->last->draft_revision;
}

THEN("^both texture versions retain the same payload and logical bytes$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->capture_count, 2u);
	EXPECT_STRNE(s->last->captures[0].version,
		s->last->captures[1].version);
	publisher_version *original = nullptr;
	publisher_version *latest = nullptr;
	ASSERT_NO_FATAL_FAILURE(s->read_version("bin/header.texture",
		s->last->captures[0].version, &original));
	ASSERT_NO_FATAL_FAILURE(s->read_version("bin/header.texture",
		s->last->captures[1].version, &latest));
	const auto *before = publisher_version_info(original);
	const auto *after = publisher_version_info(latest);
	EXPECT_EQ(before->encoding, after->encoding);
	EXPECT_EQ(before->size, after->size);
	EXPECT_EQ(before->stored_size, after->stored_size);
	EXPECT_STREQ(before->sha256, after->sha256);
	EXPECT_STREQ(before->logical_md5, after->logical_md5);
	EXPECT_EQ(after->header_recipe.mode, PUBLISHER_HEADER_NONE);
	EXPECT_EQ(after->header_size, 0u);
	EXPECT_EQ(after->header_sha256, nullptr);
	publisher_version_free(&original);
	publisher_version_free(&latest);
}

THEN("^the newest texture has no header while the draft retains the original$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->capture_count, 2u);
	ASSERT_EQ(publisher_repository_versions_count(s->last->inventory), 2u);
	const auto *items = publisher_repository_versions_data(
		s->last->inventory);
	EXPECT_STREQ(items[0].version, s->last->captures[1].version);
	EXPECT_STREQ(items[1].version, s->last->captures[0].version);
	ASSERT_EQ(publisher_selections_count(s->last->selections), 1u);
	const auto *selected = publisher_selections_data(s->last->selections);
	EXPECT_STREQ(selected[0].version, s->last->captures[0].version);
	EXPECT_EQ(s->last->draft_revision, s->prior_revision);
	EXPECT_EQ(publisher_test::read(s->source / "data/bin/header.texture"),
		std::string("\x04\x00\x00\x00", 4) + std::string(65536, 'T'));
	EXPECT_FALSE(fs::exists(s->source / ".publisher"));
}

WHEN("^I remove the asset from the file review$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->app, nullptr);
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	ASSERT_NO_FATAL_FAILURE(s->click_inline("example.txt"));
	ASSERT_EQ(s->app->pending_files.count, 1u);
	EXPECT_STREQ(s->app->pending_files.items[0].source, "Game.exe");
}

WHEN("^I confirm the reviewed files$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->app, nullptr);
	size_t count = s->app->pending_files.count;
	add_basket(s->app);
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	EXPECT_EQ(s->app->pending_files.count, 0u);
	EXPECT_EQ(s->app->submitted.command, GUI_ADD);
	EXPECT_EQ(s->app->submitted.addition_count, count);
	ASSERT_NO_FATAL_FAILURE(s->poll(s->app->submitted));
	s->app->snapshot = s->last;
	s->app->busy = 0;
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^only the reviewed executable is stored and the draft is empty$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->capture_count, 1u);
	EXPECT_EQ(s->last->requested_count, 1u);
	EXPECT_EQ(s->last->added_count, 1u);
	EXPECT_STREQ(s->last->captures[0].source, "Game.exe");
	EXPECT_STREQ(s->last->captures[0].name, "game.exe");
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
}

WHEN("^I add those two explicit files through the GUI controller$")
{
	ScenarioScope<GuiScenario> s;
	const gui_add_request items[] = {
		{"data/bin/example.txt",
		 PUBLISHER_COMPRESSION_AUTO},
		{"Game.exe", PUBLISHER_COMPRESSION_AUTO}
	};
	gui_request request{};
	request.command = GUI_ADD;
	request.additions = items;
	request.addition_count = 2;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	ASSERT_EQ(s->last->capture_count, 2u);
	s->asset_version = s->last->captures[0].version;
	s->game_version = s->last->captures[1].version;
}

THEN("^both exact versions are (available|pending pack) "
	"and the draft is empty$")
{
	REGEX_PARAM(std::string, availability);
	ScenarioScope<GuiScenario> s;
	bool pending = availability == "pending pack";
	ASSERT_EQ(s->last->capture_count, 2u);
	EXPECT_STREQ(s->last->captures[0].name, "bin/example.txt");
	EXPECT_STREQ(s->last->captures[1].name, "game.exe");
	EXPECT_EQ(s->asset_version.size(), 128u);
	EXPECT_EQ(s->game_version.size(), 128u);
	ASSERT_NE(s->last->pack_view, nullptr);
	EXPECT_EQ(s->last->pending_pack_count, pending ? 2u : 0u);
	for (size_t i = 0; i < s->last->capture_count; ++i) {
		const auto *entry = px_pack_find(s->last->pack_view,
			s->last->captures[i].version);
		ASSERT_NE(entry, nullptr);
		EXPECT_EQ(entry->status,
			pending ? PX_PACK_PENDING : PX_PACK_AVAILABLE);
	}
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
}

THEN("^the GUI has not changed the game source$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_FALSE(fs::exists(s->source / ".publisher"));
	EXPECT_FALSE(fs::exists(s->source / "data/.publisher"));
	EXPECT_EQ(publisher_test::read(s->source / "data/bin/example.txt"),
		"asset v1");
	EXPECT_EQ(publisher_test::read(s->source / "Game.exe"), "executable");
}

WHEN("^I explicitly select those captured versions$")
{
	ScenarioScope<GuiScenario> s;
	gui_selection_request selected[] = {
		{"bin/example.txt", s->asset_version.c_str(), PUBLISHER_ASSET,
		 "piggs/mod.hogg"},
		{"game.exe", s->game_version.c_str(), PUBLISHER_LOOSE, nullptr}
	};
	gui_request request{};
	request.command = GUI_SELECT_BATCH;
	request.selections = selected;
	request.selection_count = 2;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	ASSERT_EQ(s->last->selection_succeeded_count, 2u);
}

WHEN("^I set literal launch arguments including an empty argument$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	ASSERT_TRUE(launch_load(s->app));
	s->app->tab = GUI_TAB_DRAFT;
	ASSERT_NO_FATAL_FAILURE(s->frame());
	struct nk_rect command = {}, executable = {}, arguments = {};
	struct nk_rect files = {};
	ASSERT_TRUE(s->has_text("Run command", &command));
	ASSERT_TRUE(s->has_text("No executable", &executable));
	ASSERT_TRUE(s->has_text("Arguments", &arguments));
	ASSERT_TRUE(s->has_text("Loose files", &files));
	EXPECT_LT(command.y + command.h, files.y);
	EXPECT_NEAR(executable.y, arguments.y, 1);
	EXPECT_LT(executable.x + executable.w, arguments.x);
	EXPECT_FALSE(s->has_text("Apply"));
	EXPECT_FALSE(s->has_text("Discard"));
	EXPECT_FALSE(s->has_text("Save launch"));
	EXPECT_FALSE(s->has_text("Clear launch"));
	ASSERT_NO_FATAL_FAILURE(s->click("No executable"));
	ASSERT_NO_FATAL_FAILURE(s->click("game.exe", true));
	ASSERT_STREQ(s->app->launch_name, "game.exe");
	ASSERT_EQ(s->app->modal, MODAL_NONE);
	ASSERT_EQ(s->app->argument_count, 0u);
	focus_run_command(s->app);
	ASSERT_NO_FATAL_FAILURE(s->frame());
	ASSERT_TRUE(s->app->launch_text_active);
	const char *raw = R"cmd("" -project "My Mod")cmd";
	ASSERT_NO_FATAL_FAILURE(s->type_text(raw));
	EXPECT_EQ(s->run_text(), raw);
	ASSERT_TRUE(s->app->launch_parse_valid);
	ASSERT_EQ(s->app->argument_count, 3u);
	ASSERT_STREQ(s->app->arguments[0], "");
	ASSERT_STREQ(s->app->arguments[1], "-project");
	ASSERT_STREQ(s->app->arguments[2], "My Mod");
	ASSERT_TRUE(s->app->launch_dirty);
	struct nk_rect apply = {};
	ASSERT_TRUE(s->has_text("Apply", &apply));
	ASSERT_TRUE(s->has_text("Discard"));
	ASSERT_TRUE(s->has_text("Loose files", &files));
	EXPECT_LT(apply.y + apply.h, files.y);
	const auto *stored = publisher_launch_settings_info(s->last->launch);
	ASSERT_NE(stored, nullptr);
	EXPECT_EQ(stored->entrypoint, nullptr);
	EXPECT_EQ(stored->run_argument_count, 0u);
	ASSERT_NO_FATAL_FAILURE(s->click("Publish release..."));
	ASSERT_EQ(s->app->modal, MODAL_REVIEW);
	ASSERT_TRUE(s->app->busy);
	ASSERT_EQ(s->app->submitted.command, GUI_REVIEW);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
	EXPECT_EQ(s->run_text(), raw);
	std::string prior_name = s->app->release_name;
	SDL_strlcpy(s->app->release_name, "pending-launch",
		sizeof(s->app->release_name));
	ASSERT_NO_FATAL_FAILURE(s->click("Verify and publish"));
	EXPECT_FALSE(s->app->busy);
	EXPECT_TRUE(s->has_wrapped_text("Apply launch edits "
		"before publishing."));
	ASSERT_NO_FATAL_FAILURE(s->click("Close"));
	ASSERT_EQ(s->app->modal, MODAL_NONE);
	SDL_strlcpy(s->app->release_name, prior_name.c_str(),
		sizeof(s->app->release_name));
	ASSERT_NO_FATAL_FAILURE(s->click("Apply"));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_LAUNCH);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
	EXPECT_FALSE(s->app->launch_dirty);
	stored = publisher_launch_settings_info(s->last->launch);
	ASSERT_NE(stored, nullptr);
	EXPECT_STREQ(stored->entrypoint, "game.exe");
	ASSERT_EQ(stored->run_argument_count, 3u);
	EXPECT_STREQ(stored->run_arguments[0], "");
	EXPECT_STREQ(stored->run_arguments[1], "-project");
	EXPECT_STREQ(stored->run_arguments[2], "My Mod");
}

WHEN("^I publish the GUI release \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_publish());
	EXPECT_FALSE(fs::exists(s->workspace / "releases/snapshots" /
		(name + ".json")));
	ASSERT_NO_FATAL_FAILURE(s->confirm_publish(name));
}

WHEN("^I open the publish review for release \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_publish());
	s->release_name = name;
	EXPECT_FALSE(fs::exists(s->workspace / "releases/snapshots" /
		(name + ".json")));
}

WHEN("^I choose to edit the published GUI release \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, name);
	ScenarioScope<GuiScenario> s;
	s->release_name = name;
	s->original_release_bytes = publisher_test::read(s->workspace /
		"releases/snapshots" / (name + ".json"));
	s->original_channel_bytes = publisher_test::read(s->workspace /
		"releases/channels" / (s->channel_name + ".json"));
	ASSERT_TRUE(SDL_SetWindowSize(s->app->render.window, 760, 540));
	ASSERT_NO_FATAL_FAILURE(s->click("Published releases"));
	ASSERT_EQ(s->app->tab, GUI_TAB_PUBLISHED);
	ASSERT_NO_FATAL_FAILURE(s->click("Edit release..."));
	ASSERT_EQ(s->app->modal, MODAL_EDIT_RELEASE);
	EXPECT_STREQ(s->app->edit_release_name, name.c_str());
}

THEN("^opening it requires confirming the replacement draft$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->click("Edit release", true));
	EXPECT_FALSE(s->app->busy);
	EXPECT_EQ(s->app->modal, MODAL_EDIT_RELEASE);
	EXPECT_EQ(publisher_changes_count(s->last->changes), 1u);
}

WHEN("^I confirm opening that release for editing$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->click("Replace current draft"));
	ASSERT_TRUE(s->app->discard_edits);
	ASSERT_NO_FATAL_FAILURE(s->click("Edit release", true));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_EDIT_RELEASE);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	EXPECT_EQ(s->app->tab, GUI_TAB_DRAFT);
}

THEN("^the published release is the current draft and baseline$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_STREQ(s->last->editing_release, s->release_name.c_str());
	EXPECT_EQ(publisher_changes_count(s->last->changes), 0u);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 2u);
	EXPECT_EQ(publisher_test::read(s->workspace / "releases/snapshots" /
		(s->release_name + ".json")), s->original_release_bytes);
	ASSERT_NO_FATAL_FAILURE(s->frame());
	EXPECT_TRUE(s->has_text(("Editing " + s->release_name).c_str()));
}

WHEN("^I inspect the executable from the opened release$")
{
	ScenarioScope<GuiScenario> s;
	const auto *game = s->selected(s->game_version);
	ASSERT_NE(game, nullptr);
	const std::string key = s->game_version.substr(0, 64);
	ASSERT_STREQ(game->name, key.c_str());
	ASSERT_TRUE(SDL_SetWindowSize(s->app->render.window, 1180, 820));
	ASSERT_NO_FATAL_FAILURE(s->click("game.exe"));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_VERSION);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
}

THEN("^the draft inspector shows the executable's file details$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->app->version_error.status, PUBLISHER_OK);
	const auto *info = publisher_version_info(s->last->inspected_version);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, "game.exe");
	EXPECT_STREQ(info->version, s->game_version.c_str());
	ASSERT_NO_FATAL_FAILURE(s->frame());
	EXPECT_TRUE(s->has_text("No cached header"));
}

WHEN("^I publish changes to the open release$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_STREQ(s->last->editing_release, s->release_name.c_str());
	ASSERT_NO_FATAL_FAILURE(s->frame());
	const uint64_t generation =
		s->app->release_inspector.lines_generation;
	ASSERT_NE(generation, 0u);
	EXPECT_TRUE(s->has_text("piggs/mod.hogg"));
	ASSERT_NO_FATAL_FAILURE(s->open_publish());
	ASSERT_NO_FATAL_FAILURE(s->frame());
	EXPECT_TRUE(s->has_text(("Updating " + s->release_name).c_str()));
	EXPECT_FALSE(s->has_text("New release name"));
	EXPECT_TRUE(s->has_wrapped_text("Channels pointing to this release "
		"will serve the updated contents."));
	ASSERT_NO_FATAL_FAILURE(s->confirm_publish(s->release_name));
	EXPECT_GT(s->app->release_inspector.loaded_generation, generation);
}

THEN("^the same release serves the edited draft through its channel$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_STREQ(s->last->editing_release, s->release_name.c_str());
	EXPECT_EQ(publisher_changes_count(s->last->changes), 0u);
	EXPECT_EQ(publisher_strings_count(s->last->releases), 1u);
	EXPECT_EQ(publisher_test::read(s->workspace / "releases/channels" /
		(s->channel_name + ".json")), s->original_channel_bytes);
	const auto *info = publisher_release_info_get(
		s->app->release_inspector.manifest);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, s->release_name.c_str());
	ASSERT_EQ(info->entry_count, 2u);
	EXPECT_STREQ(info->entries[0].version, s->asset_version.c_str());
	EXPECT_STREQ(info->entries[0].archive, "piggs/revised.hogg");
	std::vector<std::string> archives(info->archives,
		info->archives + info->archive_count);
	EXPECT_EQ(std::count(archives.begin(), archives.end(),
		"piggs/revised.hogg"), 1);
	EXPECT_EQ(std::count(archives.begin(), archives.end(),
		"piggs/unpublished.hogg"), 0);
	ASSERT_NO_FATAL_FAILURE(s->frame());
	EXPECT_TRUE(s->has_text("piggs/revised.hogg"));
}

WHEN("^I corrupt the selected executable payload$")
{
	ScenarioScope<GuiScenario> s;
	const char *roots[] = {s->last->repository};
	publisher_version *version = nullptr;
	ASSERT_EQ(publisher_read_version(roots, 1, "game.exe",
		s->game_version.c_str(), nullptr, nullptr, &version, &s->error),
		PUBLISHER_OK) << s->error.message;
	s->repair_object = s->repository / "objects" /
		publisher_version_info(version)->sha256;
	publisher_version_free(&version);
	s->repair_object_bytes = publisher_test::read(s->repair_object);
	publisher_test::write(s->repair_object, "corrupt stored payload");
}

WHEN("^I verify and publish the reviewed release$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->confirm_publish(s->release_name, false));
}

THEN("^stored corruption prevents publication without consuming the name$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->last->status, PUBLISHER_INTEGRITY);
	EXPECT_EQ(s->last->publication_completed, 0);
	EXPECT_EQ(s->app->modal, MODAL_REVIEW);
	EXPECT_STREQ(s->app->publish_review_token, s->reviewed_token.c_str());
	EXPECT_FALSE(fs::exists(s->workspace / "releases/snapshots" /
		(s->release_name + ".json")));
	EXPECT_GT(publisher_changes_count(s->last->changes), 0u);
}

WHEN("^I repair the selected executable payload$")
{
	ScenarioScope<GuiScenario> s;
	publisher_test::write(s->repair_object, s->repair_object_bytes);
}

WHEN("^another publisher removes the selected asset$")
{
	ScenarioScope<GuiScenario> s;
	publisher_workspace *other = nullptr;
	ASSERT_EQ(publisher_workspace_open(s->workspace.u8string().c_str(),
		&other, &s->error), PUBLISHER_OK) << s->error.message;
	ASSERT_EQ(publisher_workspace_remove(other, "bin/example.txt",
		&s->error), PUBLISHER_OK) << s->error.message;
	publisher_workspace_close(&other);
	EXPECT_EQ(publisher_release_info_get(s->app->reviewed_release)
		->entry_count, 2u);
}

THEN("^the changed draft is reviewed again without publishing$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->app->publish_error.status, PUBLISHER_CONFLICT);
	EXPECT_EQ(s->app->publish_review_refreshed, 1);
	EXPECT_EQ(s->app->modal, MODAL_REVIEW);
	EXPECT_STRNE(s->app->publish_review_token, s->reviewed_token.c_str());
	ASSERT_NE(s->app->reviewed_release, nullptr);
	const auto *info = publisher_release_info_get(s->app->reviewed_release);
	ASSERT_EQ(info->entry_count, 1u);
	EXPECT_STREQ(info->entries[0].version, s->game_version.c_str());
	EXPECT_FALSE(fs::exists(s->workspace / "releases/snapshots" /
		(s->release_name + ".json")));
}

THEN("^the refreshed exact draft is published$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	EXPECT_EQ(s->last->publication_completed, 1);
	ASSERT_NE(s->published, nullptr);
	const auto *info = publisher_release_info_get(s->published);
	ASSERT_EQ(info->entry_count, 1u);
	EXPECT_STREQ(info->entries[0].version, s->game_version.c_str());
	EXPECT_STREQ(info->entries[0].version, s->game_version.c_str());
	EXPECT_EQ(publisher_changes_count(s->last->changes), 0u);
	EXPECT_EQ(s->app->tab, GUI_TAB_PUBLISHED);
}

THEN("^publication reports ([0-9]+) checked versions and ([0-9]+) "
	"unverified references$")
{
	REGEX_PARAM(int, checked);
	REGEX_PARAM(int, unverified);
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	EXPECT_EQ(s->last->publication_completed, 1);
	EXPECT_EQ(s->last->verified_local_count, (uint64_t)checked);
	EXPECT_EQ(s->last->verified_external_count, (uint64_t)unverified);
	EXPECT_EQ(s->last->has_draft, 1);
	EXPECT_EQ(s->app->tab, GUI_TAB_PUBLISHED);
}

THEN("^the release contains the selected versions and literal arguments$")
{
	ScenarioScope<GuiScenario> s;
	const auto *info = publisher_release_info_get(s->published);
	ASSERT_NE(info, nullptr);
	ASSERT_EQ(info->entry_count, 2u);
	EXPECT_STREQ(info->entries[0].version, s->asset_version.c_str());
	EXPECT_STREQ(info->entries[0].archive, "piggs/mod.hogg");
	EXPECT_STREQ(info->entries[1].version, s->game_version.c_str());
	EXPECT_STREQ(info->entrypoint, "game.exe");
	ASSERT_EQ(info->run_argument_count, 3u);
	EXPECT_STREQ(info->run_arguments[0], "");
	EXPECT_STREQ(info->run_arguments[1], "-project");
	EXPECT_STREQ(info->run_arguments[2], "My Mod");
}

THEN("^no release channel has moved$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(publisher_channels_count(s->last->channels), 0u);
}

WHEN("^I set the GUI channel \"([^\"]+)\" to \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, channel);
	REGEX_PARAM(std::string, release);
	ScenarioScope<GuiScenario> s;
	gui_request request{};
	request.command = GUI_CHANNEL_SET;
	request.name = channel.c_str();
	request.release = release.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	s->channel_name = channel;
}

THEN("^that channel points at the published GUI release$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_channels_count(s->last->channels), 1u);
	const auto *channel = publisher_channels_data(s->last->channels);
	EXPECT_STREQ(channel[0].name, s->channel_name.c_str());
	EXPECT_STREQ(channel[0].release, s->release_name.c_str());
}

WHEN("^I remember the current draft and published releases$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_changes_count(s->last->changes), 1u);
	s->prior_revision = s->last->draft_revision;
	s->original_public_files = s->public_files();
	s->original_asset_bytes = publisher_test::read(s->source /
		"data/bin/example.txt");
	s->original_game_bytes = publisher_test::read(s->source / "Game.exe");
	const char *const *names = publisher_strings_data(s->last->releases);
	size_t count = publisher_strings_count(s->last->releases);
	for (size_t i = 0; i < count; ++i) {
		s->remembered_releases.emplace_back(names[i]);
		s->remembered_release_bytes.push_back(publisher_test::read(
			s->workspace / "releases/snapshots" /
			(std::string(names[i]) + ".json")));
	}
	ASSERT_EQ(s->remembered_releases.size(), 2u);
}

WHEN("^I open Published releases at the minimum window size$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(s->app->render.window, 760, 540));
	ASSERT_NO_FATAL_FAILURE(s->click("Published releases"));
	EXPECT_EQ(s->app->tab, GUI_TAB_PUBLISHED);
	EXPECT_FALSE(gui_controller_busy(s->controller));
	ASSERT_FALSE(s->remembered_releases.empty());
	s->inspected_release_name = s->remembered_releases.front();
	ASSERT_NO_FATAL_FAILURE(s->click(s->inspected_release_name.c_str()));
	ASSERT_TRUE(s->app->busy);
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
	ASSERT_NO_FATAL_FAILURE(s->frame());
	EXPECT_FALSE(s->has_text("Inspect release"));
	EXPECT_TRUE(s->has_text("Release contents"));
	const auto *info = publisher_release_info_get(
		s->app->release_inspector.manifest);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, s->inspected_release_name.c_str());
}

WHEN("^I open Published releases without selecting a release$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	ASSERT_TRUE(SDL_SetWindowSize(s->app->render.window, 1180, 820));
	ASSERT_NO_FATAL_FAILURE(s->click("Published releases"));
	ASSERT_EQ(s->app->tab, GUI_TAB_PUBLISHED);
}

THEN("^Release contents waits for a release selection$")
{
	ScenarioScope<GuiScenario> s;
	for (int i = 0; i < 3; ++i) {
		ASSERT_NO_FATAL_FAILURE(s->frame());
		EXPECT_TRUE(s->has_text("Release contents"));
		EXPECT_TRUE(s->has_text("Select a release to view its "
			"contents."));
		EXPECT_FALSE(s->has_text("Inspect release"));
		EXPECT_EQ(s->app->release_inspector.name, nullptr);
		EXPECT_EQ(s->app->release_inspector.manifest, nullptr);
		EXPECT_EQ(s->app->modal, MODAL_NONE);
		EXPECT_FALSE(s->app->busy);
	}
}

WHEN("^I select published release \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, release);
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->click(release.c_str()));
	ASSERT_TRUE(s->app->busy);
	EXPECT_EQ(s->app->submitted.command, GUI_RELEASE);
	EXPECT_TRUE(gui_background_read(s->app));
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	EXPECT_FALSE(s->has_text("Processing"));
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
	s->inspected_release_name = release;
}

THEN("^its files and launch settings are shown inline$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->frame());
	EXPECT_TRUE(s->has_text("Release contents"));
	EXPECT_FALSE(s->has_text("Inspect release"));
	EXPECT_FALSE(s->has_text("bin/example.txt"));
	EXPECT_TRUE(s->has_text("piggs/mod.hogg"));
	const auto *info = publisher_release_info_get(
		s->app->release_inspector.manifest);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, s->inspected_release_name.c_str());
	ASSERT_EQ(info->entry_count, 2u);
	EXPECT_STREQ(info->entries[0].version, s->asset_version.c_str());
	EXPECT_STREQ(info->entries[1].version, s->game_version.c_str());
	ASSERT_NO_FATAL_FAILURE(s->click("Launch"));
	ASSERT_NO_FATAL_FAILURE(s->frame());
	EXPECT_TRUE(s->has_text("Entrypoint"));
	EXPECT_TRUE(s->has_text("game.exe"));
	EXPECT_TRUE(s->has_text("[1] \"\" (empty)"));
	EXPECT_TRUE(s->has_text("[2] -project"));
	EXPECT_TRUE(s->has_text("[3] My Mod"));
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	EXPECT_FALSE(s->app->busy);
}

THEN("^Release contents still shows \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, release);
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->frame());
	const auto *info = publisher_release_info_get(
		s->app->release_inspector.manifest);
	ASSERT_NE(info, nullptr);
	EXPECT_STREQ(info->name, release.c_str());
	EXPECT_STREQ(s->app->releases_table.focus, release.c_str());
	EXPECT_EQ(s->app->release_inspector.page, 1);
	EXPECT_TRUE(s->has_text("Release contents"));
	EXPECT_TRUE(s->has_text("[1] \"\" (empty)"));
	EXPECT_TRUE(s->has_text("[2] -project"));
	EXPECT_TRUE(s->has_text("[3] My Mod"));
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	EXPECT_FALSE(s->app->busy);
}

WHEN("^I create channel \"([^\"]+)\" for \"([^\"]+)\" "
	"using the published controls$")
{
	REGEX_PARAM(std::string, channel);
	REGEX_PARAM(std::string, release);
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->click("Create channel..."));
	ASSERT_EQ(s->app->modal, MODAL_CHANNEL);
	ASSERT_TRUE(s->app->channel_create);
	SDL_strlcpy(s->app->channel_name, channel.c_str(),
		sizeof(s->app->channel_name));
	ASSERT_NO_FATAL_FAILURE(s->choose_release(release));
	ASSERT_NO_FATAL_FAILURE(s->click("Create channel", true));
	EXPECT_EQ(s->app->submitted.command, GUI_CHANNEL_DISPLAY);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
}

WHEN("^I create channel \"([^\"]+)\" for \"([^\"]+)\" "
	"with a display name and icon$")
{
	REGEX_PARAM(std::string, channel);
	REGEX_PARAM(std::string, release);
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->click("Create channel..."));
	ASSERT_EQ(s->app->modal, MODAL_CHANNEL);
	ASSERT_TRUE(s->app->channel_create);
	SDL_strlcpy(s->app->channel_name, channel.c_str(),
		sizeof(s->app->channel_name));
	ASSERT_NO_FATAL_FAILURE(s->choose_release(release));
	ASSERT_NO_FATAL_FAILURE(s->edit_display_field(0, GUI_DISPLAY_TEXT,
		"Live channel"));
	ASSERT_NO_FATAL_FAILURE(s->edit_display_field(2, GUI_DISPLAY_URL,
		"https://example.invalid/icon.png"));
	ASSERT_NO_FATAL_FAILURE(s->frame());
	ASSERT_NO_FATAL_FAILURE(s->click("Create channel", true));
	EXPECT_EQ(s->app->submitted.command, GUI_CHANNEL_DISPLAY);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
}

WHEN("^I add a remote description to the selected channel$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->click("Edit display..."));
	ASSERT_EQ(s->app->modal, MODAL_CHANNEL_DISPLAY);
	EXPECT_EQ(s->app->channel_display[0].mode, GUI_DISPLAY_TEXT);
	EXPECT_EQ(s->app->channel_display[2].mode, GUI_DISPLAY_URL);
	ASSERT_NO_FATAL_FAILURE(s->edit_display_field(1, GUI_DISPLAY_URL,
		"https://example.invalid/description.txt", "60"));
	ASSERT_NO_FATAL_FAILURE(s->frame());
	ASSERT_NO_FATAL_FAILURE(s->click("Save display"));
	EXPECT_EQ(s->app->submitted.command, GUI_CHANNEL_DISPLAY);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
}

THEN("^the channel retains its display name, remote description, and icon$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_channels_count(s->last->channels), 1u);
	const auto *display = publisher_channels_display(s->last->channels, 0);
	ASSERT_NE(display, nullptr);
	EXPECT_STREQ(display->name.text, "Live channel");
	EXPECT_STREQ(display->description.url,
		"https://example.invalid/description.txt");
	EXPECT_EQ(display->description.has_refresh_seconds, 1);
	EXPECT_EQ(display->description.refresh_seconds, 60u);
	EXPECT_STREQ(display->icon.url, "https://example.invalid/icon.png");
	EXPECT_EQ(display->icon.has_refresh_seconds, 0);
}

WHEN("^I assign channel \"([^\"]+)\" to \"([^\"]+)\" "
	"using its release dropdown$")
{
	REGEX_PARAM(std::string, channel);
	REGEX_PARAM(std::string, release);
	ScenarioScope<GuiScenario> s;
	std::string current;
	const auto *items = publisher_channels_data(s->last->channels);
	for (size_t i = 0; i < publisher_channels_count(s->last->channels); ++i)
		if (channel == items[i].name)
			current = items[i].release;
	ASSERT_FALSE(current.empty()) << channel;
	ASSERT_NE(current, release);
	struct nk_rect cell = {};
	ASSERT_NO_FATAL_FAILURE(
		s->channel_release_cell(channel, current, &cell));
	ASSERT_NO_FATAL_FAILURE(s->hover_bounds(cell));
	EXPECT_TRUE(s->has_wrapped_text("Choose the release this channel "
		"points to. Selecting a release updates the channel."));
	EXPECT_FALSE(s->app->busy);
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	ASSERT_NO_FATAL_FAILURE(s->click_bounds(cell));
	ASSERT_NO_FATAL_FAILURE(s->click(release.c_str(), true));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_CHANNEL_SET);
	EXPECT_STREQ(s->app->submitted.name, channel.c_str());
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
}

THEN("^the published channel \"([^\"]+)\" targets \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, channel);
	REGEX_PARAM(std::string, release);
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_channels_count(s->last->channels), 1u);
	const auto *item = publisher_channels_data(s->last->channels);
	EXPECT_STREQ(item->name, channel.c_str());
	EXPECT_STREQ(item->release, release.c_str());
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	EXPECT_EQ(s->app->tab, GUI_TAB_PUBLISHED);
	EXPECT_STREQ(s->app->channels_table.focus, channel.c_str());
}

THEN("^channel changes preserve the current draft and published releases$")
{
	ScenarioScope<GuiScenario> s;
	const auto *inspected = publisher_release_info_get(
		s->app->release_inspector.manifest);
	ASSERT_NE(inspected, nullptr);
	EXPECT_STREQ(inspected->name, s->inspected_release_name.c_str());
	EXPECT_EQ(s->app->modal, MODAL_NONE);
	EXPECT_FALSE(s->app->busy);
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	const auto *items = publisher_selections_data(s->last->selections);
	EXPECT_STREQ(items[0].name, "bin/example.txt");
	EXPECT_STREQ(items[0].version, s->asset_version.c_str());
	EXPECT_STREQ(items[0].archive, "piggs/mod.hogg");
	EXPECT_STREQ(items[1].name, "game.exe");
	EXPECT_STREQ(items[1].version, s->game_version.c_str());
	EXPECT_EQ(items[1].archive, nullptr);
	ASSERT_EQ(publisher_changes_count(s->last->changes), 1u);
	ASSERT_NO_FATAL_FAILURE(s->change("bin/example.txt", PUBLISHER_MODIFIED,
		s->latest_asset_version.c_str(), s->asset_version.c_str()));
	EXPECT_EQ(s->last->draft_revision, s->prior_revision);
	const auto *launch = publisher_launch_settings_info(s->last->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_STREQ(launch->entrypoint, "game.exe");
	ASSERT_EQ(launch->run_argument_count, 3u);
	EXPECT_STREQ(launch->run_arguments[0], "");
	EXPECT_STREQ(launch->run_arguments[1], "-project");
	EXPECT_STREQ(launch->run_arguments[2], "My Mod");
	ASSERT_EQ(publisher_strings_count(s->last->releases),
		s->remembered_releases.size());
	const char *const *names = publisher_strings_data(s->last->releases);
	for (size_t i = 0; i < s->remembered_releases.size(); ++i) {
		EXPECT_STREQ(names[i], s->remembered_releases[i].c_str());
		EXPECT_EQ(publisher_test::read(s->workspace /
			"releases/snapshots" /
			(s->remembered_releases[i] + ".json")),
			s->remembered_release_bytes[i]);
	}
	EXPECT_EQ(s->public_files(), s->original_public_files);
}

WHEN("^I capture the executable privately and the asset publicly$")
{
	ScenarioScope<GuiScenario> s;
	gui_add_request item = {"Game.exe",
		PUBLISHER_COMPRESSION_AUTO};
	gui_request request{};
	request.command = GUI_ADD;
	request.additions = &item;
	request.addition_count = 1;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	ASSERT_EQ(s->last->capture_count, 1u);
	s->game_version = s->last->captures[0].version;
	std::string public_root =
		(s->temporary.path / "Public Files").generic_u8string();
	request = {};
	request.command = GUI_REPOSITORY_ADD;
	request.name = "public";
	request.path = public_root.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	EXPECT_STREQ(s->last->repository,
		s->repository.generic_u8string().c_str());
	request.command = GUI_REPOSITORY_USE;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	item.source = "data/bin/example.txt";
	request = {};
	request.command = GUI_ADD;
	request.repository = public_root.c_str();
	request.additions = &item;
	request.addition_count = 1;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	ASSERT_EQ(s->last->capture_count, 1u);
	s->asset_version = s->last->captures[0].version;
}

WHEN("^I select the private executable and public asset$")
{
	ScenarioScope<GuiScenario> s;
	const gui_selection_request items[] = {
		{"game.exe", s->game_version.c_str(), PUBLISHER_LOOSE, nullptr},
		{"bin/example.txt", s->asset_version.c_str(), PUBLISHER_ASSET,
		 nullptr}
	};
	gui_request request{};
	request.command = GUI_SELECT_BATCH;
	request.selections = items;
	request.selection_count = 2;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^both repository catalogs retain only their own captures$")
{
	ScenarioScope<GuiScenario> s;
	const fs::path roots[] = {s->repository,
		s->temporary.path / "Public Files"};
	const char *names[] = {"game.exe", "bin/example.txt"};
	for (size_t i = 0; i < 2; ++i) {
		publisher_repository_versions *versions = nullptr;
		ASSERT_EQ(publisher_list_versions(roots[i].u8string().c_str(),
			&versions, &s->error), PUBLISHER_OK)
			<< s->error.message;
		ASSERT_EQ(publisher_repository_versions_count(versions), 1u);
		const auto *items =
			publisher_repository_versions_data(versions);
		EXPECT_STREQ(items[0].name, names[i]);
		publisher_repository_versions_free(&versions);
	}
	EXPECT_FALSE(fs::exists(roots[0] / "versions" /
		(s->asset_version + ".json")));
	EXPECT_FALSE(fs::exists(roots[1] / "versions" /
		(s->game_version + ".json")));
}

WHEN("^I reopen the GUI workspace with both repository connections$")
{
	ScenarioScope<GuiScenario> s;
	gui_request request{};
	request.command = GUI_OPEN;
	std::string root = s->workspace.u8string();
	request.path = root.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^the public repository and mixed exact draft are restored$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_STREQ(s->last->repository,
		(s->temporary.path / "Public Files")
			.generic_u8string().c_str());
	EXPECT_EQ(publisher_repository_connections_count(s->last->repositories),
		2u);
	const auto *items = publisher_selections_data(s->last->selections);
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	EXPECT_STREQ(items[0].name, "bin/example.txt");
	EXPECT_STREQ(items[0].version, s->asset_version.c_str());
	EXPECT_STREQ(items[1].name, "game.exe");
	EXPECT_STREQ(items[1].version, s->game_version.c_str());
	ASSERT_EQ(publisher_repository_versions_count(s->last->inventory), 1u);
	const auto *versions =
		publisher_repository_versions_data(s->last->inventory);
	EXPECT_STREQ(versions->name, "bin/example.txt");
}

WHEN("^I copy a release of the mixed draft$")
{
	ScenarioScope<GuiScenario> s;
	gui_request request = {};
	request.command = GUI_COMMIT;
	request.name = "mixed";
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	request = {};
	request.command = GUI_NEW_DRAFT;
	request.base_file = "mixed";
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^the copied draft shows canonical file names from both repositories$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	s->app->tab = GUI_TAB_DRAFT;
	s->app->draft_all = 1;
	ASSERT_NO_FATAL_FAILURE(s->frame());
	EXPECT_TRUE(s->has_text("game.exe"));
	EXPECT_TRUE(s->has_text("bin/example.txt"));
	const auto *game = s->selected(s->game_version);
	ASSERT_NE(game, nullptr);
	EXPECT_EQ(game->name, s->game_version.substr(0, 64));
	SDL_strlcpy(s->app->draft_table.filter, "game.exe",
		sizeof(s->app->draft_table.filter));
	ASSERT_NO_FATAL_FAILURE(s->frame());
	ASSERT_EQ(s->app->draft_table.count, 1u);
	EXPECT_STREQ(s->app->draft_table.rows[0].version,
		s->game_version.c_str());
	s->app->draft_table.filter[0] = '\0';
}

WHEN("^I inspect the private executable from the grouped draft$")
{
	ScenarioScope<GuiScenario> s;
	s->prior_revision = s->last->draft_revision;
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	s->app->tab = GUI_TAB_DRAFT;
	ASSERT_NO_FATAL_FAILURE(s->click("game.exe"));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_VERSION);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
}

THEN("^its metadata loads without switching the active repository$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->last->version_scope, GUI_VERSION_WORKSPACE);
	EXPECT_EQ(s->app->version_scope, GUI_VERSION_WORKSPACE);
	ASSERT_NE(s->last->inspected_version, nullptr);
	const auto *info = publisher_version_info(s->last->inspected_version);
	EXPECT_STREQ(info->name, "game.exe");
	EXPECT_STREQ(info->version, s->game_version.c_str());
	EXPECT_EQ(fs::u8path(s->last->repository),
		s->temporary.path / "Public Files");
	EXPECT_EQ(s->last->draft_revision, s->prior_revision);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 2u);
}

WHEN("^I change and recapture the asset source$")
{
	ScenarioScope<GuiScenario> s;
	publisher_test::write(s->source / "data/bin/example.txt", "asset v2");
	const gui_add_request items[] = {
		{"data/bin/example.txt",
		 PUBLISHER_COMPRESSION_AUTO}
	};
	gui_request request{};
	request.command = GUI_ADD;
	request.additions = items;
	request.addition_count = 1;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
	ASSERT_EQ(s->last->capture_count, 3u);
	EXPECT_STRNE(s->last->captures[2].version, s->asset_version.c_str());
	s->latest_asset_version = s->last->captures[2].version;
}

WHEN("^I reopen the GUI workspace after removing its source files$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_TRUE(fs::remove(s->source / "data/bin/example.txt"));
	ASSERT_TRUE(fs::remove(s->source / "Game.exe"));
	gui_controller_free(&s->controller);
	ASSERT_EQ(gui_controller_create(&s->controller, &s->error),
		PUBLISHER_OK) << s->error.message;
	std::string source = s->source.u8string();
	std::string path = s->workspace.u8string();
	gui_request request{};
	request.command = GUI_OPEN;
	request.source = source.c_str();
	request.path = path.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^the GUI inventory keeps both asset versions and the executable$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->inventory_error.status, PUBLISHER_OK);
	ASSERT_EQ(publisher_repository_versions_count(s->last->inventory), 3u);
	const auto *items = publisher_repository_versions_data(
		s->last->inventory);
	EXPECT_STREQ(items[0].name, "bin/example.txt");
	EXPECT_STREQ(items[0].version, s->latest_asset_version.c_str());
	EXPECT_STREQ(items[1].name, "bin/example.txt");
	EXPECT_STREQ(items[1].version, s->asset_version.c_str());
	EXPECT_STREQ(items[2].name, "game.exe");
	EXPECT_STREQ(items[2].version, s->game_version.c_str());
	for (size_t i = 0; i < 3; ++i)
		EXPECT_GT(items[i].last_added_unix_ms, 0);
	EXPECT_EQ(s->last->capture_count, 0u);
}

WHEN("^I inspect the latest asset in the read-only repository view$")
{
	ScenarioScope<GuiScenario> s;
	s->prior_revision = s->last->draft_revision;
	gui_request request{};
	request.command = GUI_VERSION;
	request.name = "bin/example.txt";
	request.version = s->latest_asset_version.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^repository inspection leaves the draft empty$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->last->inspected_version, nullptr);
	const auto *info = publisher_version_info(s->last->inspected_version);
	EXPECT_STREQ(info->version, s->latest_asset_version.c_str());
	EXPECT_EQ(s->last->draft_revision, s->prior_revision);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
}

WHEN("^I stage the stored asset for its HOGG destination$")
{
	ScenarioScope<GuiScenario> s;
	std::string archive = s->asset_destination();
	ASSERT_NO_FATAL_FAILURE(s->stage_destination(PUBLISHER_ASSET,
		archive.c_str(), "bin/example.txt"));
	EXPECT_EQ(s->app->picker_table.selected.count, 1u);
	EXPECT_TRUE(gui_keys_contains(&s->app->picker_table.selected,
		"bin/example.txt"));
}

WHEN("^I select the stored executable in Loose files$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->stage_destination(PUBLISHER_LOOSE, nullptr,
		"game.exe"));
	ASSERT_NO_FATAL_FAILURE(s->apply_picker());
}

WHEN("^I select the stored asset and executable through destination pickers$")
{
	ScenarioScope<GuiScenario> s;
	std::string archive = s->asset_destination();
	ASSERT_NO_FATAL_FAILURE(s->stage_destination(PUBLISHER_ASSET,
		archive.c_str(), "bin/example.txt"));
	ASSERT_NO_FATAL_FAILURE(s->apply_picker());
	ASSERT_NO_FATAL_FAILURE(s->stage_destination(PUBLISHER_LOOSE, nullptr,
		"game.exe"));
	ASSERT_NO_FATAL_FAILURE(s->apply_picker());
}

WHEN("^I add HOGG \"([^\"]+)\" through the draft controls$")
{
	REGEX_PARAM(std::string, archive);
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	s->app->tab = GUI_TAB_DRAFT;
	ASSERT_NO_FATAL_FAILURE(s->frame());
	if (s->app->busy && s->app->submitted.command == GUI_VERSION)
		ASSERT_NO_FATAL_FAILURE(s->finish_ui(false));
	ASSERT_NO_FATAL_FAILURE(s->click("Add HOGG..."));
	ASSERT_EQ(s->app->modal, MODAL_ADD_HOGG);
	SDL_strlcpy(s->app->hogg_name, archive.c_str(),
		sizeof(s->app->hogg_name));
	ASSERT_NO_FATAL_FAILURE(s->click("Add HOGG", true));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_ARCHIVE_ADD);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
	s->selected_hogg = archive;
}

THEN("^the draft shows Loose files and both declared HOGGs$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->frame());
	std::vector<std::string> texts;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &s->app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *text = (const struct nk_command_text *)command;
		texts.emplace_back(text->string, text->length);
	}
	for (const char *name : {"Loose files", "piggs/assets.hogg",
	     "piggs/custom.hogg"})
		EXPECT_NE(std::find(texts.begin(), texts.end(), name),
			texts.end());
	EXPECT_EQ(publisher_strings_count(s->last->archives), 2u);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
}

WHEN("^I move the selected asset into HOGG \"([^\"]+)\"$")
{
	REGEX_PARAM(std::string, archive);
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->stage_destination(PUBLISHER_ASSET,
		archive.c_str(), "bin/example.txt"));
	ASSERT_NO_FATAL_FAILURE(s->apply_picker());
	s->selected_hogg = archive;
}

THEN("^the asset appears once in that HOGG and the executable stays loose$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	const auto *items = publisher_selections_data(s->last->selections);
	EXPECT_STREQ(items[0].name, "bin/example.txt");
	EXPECT_STREQ(items[0].version, s->asset_version.c_str());
	EXPECT_STREQ(items[0].archive, s->selected_hogg.c_str());
	EXPECT_EQ(items[0].kind, PUBLISHER_ASSET);
	EXPECT_STREQ(items[1].name, "game.exe");
	EXPECT_EQ(items[1].archive, nullptr);
	EXPECT_EQ(items[1].kind, PUBLISHER_LOOSE);
	EXPECT_EQ(publisher_strings_count(s->last->archives), 2u);
}

WHEN("^I remove that HOGG after reviewing its hidden member$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->editor());
	ASSERT_FALSE(gui_keys_contains(&s->app->draft_collapsed,
		s->selected_hogg.c_str()));
	ASSERT_NO_FATAL_FAILURE(s->click_inline(s->selected_hogg.c_str(),
		0, true));
	ASSERT_TRUE(gui_keys_contains(&s->app->draft_collapsed,
		s->selected_hogg.c_str()));
	ASSERT_NO_FATAL_FAILURE(s->click_inline(s->selected_hogg.c_str()));
	for (size_t i = 0; i < s->app->draft_groups.count; ++i)
		EXPECT_STRNE(s->app->draft_groups.rows[i].name,
			"bin/example.txt");
	ASSERT_EQ(s->app->modal, MODAL_REMOVE_HOGG);
	ASSERT_EQ(s->app->archive_removal.count, 1u);
	EXPECT_STREQ(s->app->archive_removal.members[0].name,
		"bin/example.txt");
	EXPECT_STREQ(s->app->archive_removal.members[0].version,
		s->asset_version.c_str());
	ASSERT_NO_FATAL_FAILURE(s->click("Remove HOGG", true));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_ARCHIVE_REMOVE);
	ASSERT_NO_FATAL_FAILURE(s->finish_ui());
}

THEN("^its selections are removed while stored versions remain$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_selections_count(s->last->selections), 1u);
	EXPECT_STREQ(publisher_selections_data(s->last->selections)[0].name,
		"game.exe");
	ASSERT_EQ(publisher_strings_count(s->last->archives), 1u);
	EXPECT_STREQ(publisher_strings_data(s->last->archives)[0],
		"piggs/assets.hogg");
	EXPECT_EQ(publisher_repository_versions_count(s->last->inventory), 2u);
	EXPECT_TRUE(fs::is_regular_file(s->repository / "versions" /
		(s->asset_version + ".json")));
	EXPECT_TRUE(fs::is_regular_file(s->repository / "versions" /
		(s->game_version + ".json")));
}

THEN("^the staged picker has not edited the empty draft$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
	EXPECT_FALSE(gui_controller_busy(s->controller));
}

WHEN("^I apply the draft file picker$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->apply_picker());
}

THEN("^the draft uses the latest stored asset and executable$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	const auto *items = publisher_selections_data(s->last->selections);
	EXPECT_STREQ(items[0].name, "bin/example.txt");
	EXPECT_STREQ(items[0].version, s->latest_asset_version.c_str());
	EXPECT_STREQ(items[1].name, "game.exe");
	EXPECT_STREQ(items[1].version, s->game_version.c_str());
	EXPECT_STREQ(items[0].archive, "piggs/assets.hogg");
	EXPECT_EQ(items[1].archive, nullptr);
}

WHEN("^I stage the original asset version as a replacement$")
{
	ScenarioScope<GuiScenario> s;
	std::string archive = s->asset_destination();
	ASSERT_NO_FATAL_FAILURE(s->stage_destination(PUBLISHER_ASSET,
		archive.c_str(), "bin/example.txt"));
	char *key = gui_version_key("bin/example.txt",
		s->asset_version.c_str());
	ASSERT_NE(key, nullptr);
	EXPECT_EQ(gui_keys_add(&s->app->picker_versions, key), PUBLISHER_OK);
	free(key);
}

THEN("^the draft uses the original asset and retains the executable$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	const auto *items = publisher_selections_data(s->last->selections);
	EXPECT_STREQ(items[0].version, s->asset_version.c_str());
	EXPECT_STREQ(items[1].version, s->game_version.c_str());
}

THEN("^the draft retains inherited entries absent from the catalog$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_selections_count(s->last->selections), 3u);
	ASSERT_NE(s->selected(s->inherited_asset_version), nullptr);
	const auto *asset = s->selected(s->asset_version);
	const auto *game = s->selected(s->game_version);
	ASSERT_NE(asset, nullptr);
	ASSERT_NE(game, nullptr);
	EXPECT_STREQ(asset->archive, "piggs/assets.hogg");
	EXPECT_EQ(game->archive, nullptr);
	EXPECT_EQ(publisher_repository_versions_count(s->last->inventory), 2u);
	EXPECT_EQ(publisher_changes_count(s->last->changes), 2u);
}

WHEN("^I switch to another GUI workspace with a different file repository$")
{
	ScenarioScope<GuiScenario> s;
	fs::path path = s->temporary.path / "Other Workspace";
	std::string repository = (s->temporary.path / "Other Files").u8string();
	fs::path source = s->temporary.path / "Other Input.exe";
	publisher_test::write(source, "another executable");
	publisher_version *version = nullptr;
	ASSERT_EQ(publisher_capture_version(repository.c_str(),
		source.u8string().c_str(), "other.exe",
		nullptr, PUBLISHER_COMPRESSION_AUTO, nullptr, nullptr,
		&version, &s->error), PUBLISHER_OK) << s->error.message;
	publisher_version_free(&version);
	publisher_workspace *workspace = nullptr;
	publisher_init_options options{};
	options.file_repository = repository.c_str();
	ASSERT_EQ(publisher_workspace_init(path.u8string().c_str(), &options,
		nullptr, nullptr, &workspace, &s->error), PUBLISHER_OK)
		<< s->error.message;
	publisher_workspace_close(&workspace);
	std::string target = path.u8string();
	gui_request request{};
	request.command = GUI_OPEN;
	request.path = target.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^the GUI shows only that repository's recorded versions$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->inventory_error.status, PUBLISHER_OK);
	ASSERT_EQ(publisher_repository_versions_count(s->last->inventory), 1u);
	const auto *item = publisher_repository_versions_data(
		s->last->inventory);
	EXPECT_STREQ(item->name, "other.exe");
	EXPECT_EQ(fs::u8path(s->last->repository),
		s->temporary.path / "Other Files");
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
}

WHEN("^I reopen the first GUI workspace$")
{
	ScenarioScope<GuiScenario> s;
	std::string target = s->workspace.u8string();
	gui_request request{};
	request.command = GUI_OPEN;
	request.path = target.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^its original repository inventory is restored$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->inventory_error.status, PUBLISHER_OK);
	ASSERT_EQ(publisher_repository_versions_count(s->last->inventory), 2u);
	const auto *items = publisher_repository_versions_data(
		s->last->inventory);
	EXPECT_STREQ(items[0].name, "bin/example.txt");
	EXPECT_STREQ(items[0].version, s->asset_version.c_str());
	EXPECT_STREQ(items[1].name, "game.exe");
	EXPECT_STREQ(items[1].version, s->game_version.c_str());
	EXPECT_EQ(fs::u8path(s->last->workspace), s->workspace);
	EXPECT_EQ(fs::u8path(s->last->repository), s->repository);
	EXPECT_EQ(s->last->capture_count, 0u);
}

WHEN("^the game source disappears$")
{
	ScenarioScope<GuiScenario> s;
	fs::remove_all(s->source);
}

THEN("^the release retains the originally selected asset version$")
{
	ScenarioScope<GuiScenario> s;
	const auto *info = publisher_release_info_get(s->published);
	ASSERT_NE(info, nullptr);
	ASSERT_EQ(info->entry_count, 2u);
	EXPECT_STREQ(info->entries[0].version, s->asset_version.c_str());
}

GIVEN("^a GUI source directory and a downloaded base release file$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->choose_source());
	ASSERT_NO_FATAL_FAILURE(s->base_release());
	s->asset_version = s->inherited_asset_version;
	s->game_version = s->inherited_game_version;
}

GIVEN("^a downloaded base release independent of the current draft$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->base_release());
}

THEN("^the draft shows full fingerprints for untracked files$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	s->app->tab = GUI_TAB_DRAFT;
	s->app->draft_all = 1;
	ASSERT_NO_FATAL_FAILURE(s->frame());
	ASSERT_EQ(s->app->draft_table.count, 2u);
	for (size_t i = 0; i < s->app->draft_table.count; ++i) {
		const auto &row = s->app->draft_table.rows[i];
		EXPECT_STREQ(row.display_name, row.version);
	}
}

WHEN("^I remember the current workspace publication$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_FALSE(s->release_name.empty());
	ASSERT_FALSE(s->channel_name.empty());
	s->publication = s->last;
	s->original_public_files = s->public_files();
	s->original_release_bytes = publisher_test::read(s->workspace /
		"releases/snapshots" / (s->release_name + ".json"));
	s->original_channel_bytes = publisher_test::read(s->workspace /
		"releases/channels" / (s->channel_name + ".json"));
	s->original_preferences_bytes = publisher_test::read(s->preferences);
	s->original_asset_bytes = publisher_test::read(s->source /
		"data/bin/example.txt");
	s->original_game_bytes = publisher_test::read(s->source / "Game.exe");
}

WHEN("^I start a new release$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->open_renderer());
	s->app->tab = GUI_TAB_DRAFT;
	ASSERT_NO_FATAL_FAILURE(s->click(s->last->has_draft
		? "New release..." : "Create release"));
	EXPECT_EQ(s->app->modal, MODAL_NEW_RELEASE);
	EXPECT_EQ(s->app->new_release_page, 0);
	EXPECT_STREQ(s->app->base_file, s->last->default_base);
	EXPECT_STREQ(s->app->base_file, s->release_name.c_str());
}

WHEN("^I copy release \"([^\"]*)\" for the new draft$")
{
	REGEX_PARAM(std::string, base);
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->app->modal, MODAL_NEW_RELEASE);
	ASSERT_EQ(s->app->new_release_page, 0);
	SDL_strlcpy(s->app->base_file, base.c_str(),
		sizeof(s->app->base_file));
}

WHEN("^I continue to repository files$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->click("Next"));
	ASSERT_EQ(s->app->new_release_page, 1);
	EXPECT_EQ(s->app->new_release_latest, 1);
}

WHEN("^the latest repository overlay is (enabled|disabled)$")
{
	REGEX_PARAM(std::string, overlay);
	ScenarioScope<GuiScenario> s;
	int latest = overlay == "enabled";
	if (s->app->new_release_latest != latest)
		ASSERT_NO_FATAL_FAILURE(s->click("Add or replace with latest "
			"versions of every repository file"));
	EXPECT_EQ(s->app->new_release_latest, latest);
}

THEN("^the new release wizard keeps the active workspace implicit$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NE(s->app, nullptr);
	ASSERT_NO_FATAL_FAILURE(s->frame());
	std::vector<std::string> texts;
	const struct nk_command *command = nullptr;
	nk_foreach(command, &s->app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *text = (const struct nk_command_text *)command;
		texts.emplace_back(text->string, text->length);
	}
	ASSERT_EQ(s->app->snapshot, s->last);
	EXPECT_EQ(fs::u8path(s->last->workspace), s->workspace);
	EXPECT_EQ(fs::u8path(s->last->source), s->source);
	EXPECT_EQ(fs::u8path(s->last->repository), s->repository);
	EXPECT_EQ(std::find(texts.begin(), texts.end(),
		s->workspace.generic_u8string()), texts.end());
	for (const char *field : {"Source directory", "Workspace (optional)",
	     "File repository (optional)", "Active workspace",
	     "Copy full path", "Choose workspace release"})
		EXPECT_EQ(std::find(texts.begin(), texts.end(), field),
			texts.end());
}

WHEN("^I select \"([^\"]+)\" from the workspace release dropdown$")
{
	REGEX_PARAM(std::string, release);
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->click("Workspace releases"));
	ASSERT_NO_FATAL_FAILURE(s->click(release.c_str(), true));
	EXPECT_EQ(fs::u8path(s->app->base_file).lexically_normal(),
		s->workspace / "releases/snapshots" / (release + ".json"));
	EXPECT_EQ(s->app->dialog, nullptr);
}

WHEN("^I paste the base release (file path|URL)$")
{
	REGEX_PARAM(std::string, kind);
	ScenarioScope<GuiScenario> s;
	std::string location = s->base_manifest.u8string();
	if (kind == "URL") {
		s->base_server = std::make_unique<publisher_test::HttpServer>(
			s->base_manifest.parent_path());
		s->base_server->respond("/base.snapshot", 200,
			publisher_test::read(s->base_manifest));
		location = s->base_server->url + "/base.snapshot";
	}
	ASSERT_NO_FATAL_FAILURE(s->click(s->app->base_file));
	ASSERT_TRUE(SDL_SetClipboardText(location.c_str()));
	ASSERT_TRUE(publisher_gui_renderer_draw(&s->app->render));
	struct nk_context *ctx = &s->app->render.context;
	nk_input_begin(ctx);
	nk_input_key(ctx, NK_KEY_TEXT_SELECT_ALL, 1);
	nk_input_key(ctx, NK_KEY_PASTE, 1);
	nk_input_end(ctx);
	draw_app(s->app);
	EXPECT_STREQ(s->app->base_file, location.c_str());
	EXPECT_EQ(s->app->modal, MODAL_NEW_RELEASE);
}

WHEN("^I confirm replacing the current draft$")
{
	ScenarioScope<GuiScenario> s;
	/* A stale workspace-creation input must not redirect replacement. */
	std::string unrelated = s->unrelated_workspace.u8string();
	SDL_strlcpy(s->app->workspace, unrelated.c_str(),
		sizeof(s->app->workspace));
	ASSERT_NO_FATAL_FAILURE(s->click("Replace current draft"));
	ASSERT_NO_FATAL_FAILURE(s->click("Create draft"));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_NEW_DRAFT);
	ASSERT_NO_FATAL_FAILURE(s->poll(s->app->submitted));
	s->app->snapshot = s->last;
	s->app->busy = 0;
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

WHEN("^I create the new draft in the empty workspace$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->last->has_draft, 0);
	ASSERT_TRUE(s->last->draft_empty);
	ASSERT_NO_FATAL_FAILURE(s->frame());
	const struct nk_command *command = nullptr;
	nk_foreach(command, &s->app->render.context) {
		if (command->type != NK_COMMAND_TEXT)
			continue;
		const auto *text = (const struct nk_command_text *)command;
		EXPECT_NE(std::string(text->string, text->length),
			"Replace current draft");
	}
	ASSERT_NO_FATAL_FAILURE(s->click("Create draft"));
	ASSERT_TRUE(s->app->busy) << s->app->message;
	EXPECT_EQ(s->app->submitted.command, GUI_NEW_DRAFT);
	ASSERT_NO_FATAL_FAILURE(s->poll(s->app->submitted));
	s->app->snapshot = s->last;
	s->app->busy = 0;
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^the local base retains unfamiliar entries and overlays latest versions$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_selections_count(s->last->selections), 3u);
	const auto *inherited = s->selected(s->inherited_asset_version);
	const auto *asset = s->selected(s->asset_version);
	const auto *game = s->selected(s->game_version);
	ASSERT_NE(inherited, nullptr);
	ASSERT_NE(asset, nullptr);
	ASSERT_NE(game, nullptr);
	EXPECT_EQ(inherited->kind, PUBLISHER_ASSET);
	EXPECT_STREQ(inherited->archive, "piggs/base.hogg");
	EXPECT_EQ(asset->kind, PUBLISHER_ASSET);
	EXPECT_STREQ(asset->archive, "piggs/assets.hogg");
	EXPECT_EQ(game->kind, PUBLISHER_LOOSE);
	EXPECT_EQ(game->archive, nullptr);
	ASSERT_EQ(publisher_changes_count(s->last->changes), 2u);
	ASSERT_NO_FATAL_FAILURE(s->change("bin/example.txt", PUBLISHER_ADDED,
		nullptr, s->asset_version.c_str()));
	ASSERT_NO_FATAL_FAILURE(s->change("game.exe", PUBLISHER_MODIFIED,
		s->inherited_game_version.c_str(), s->game_version.c_str()));
}

THEN("^the completed release copy has the (latest|original) asset version$")
{
	REGEX_PARAM(std::string, version);
	ScenarioScope<GuiScenario> s;
	bool latest = version == "latest";
	const auto &asset = latest ? s->latest_asset_version : s->asset_version;
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	const auto *selected_asset = s->selected(asset);
	const auto *game = s->selected(s->game_version);
	ASSERT_NE(selected_asset, nullptr);
	ASSERT_NE(game, nullptr);
	EXPECT_EQ(selected_asset->kind, PUBLISHER_ASSET);
	EXPECT_STREQ(selected_asset->archive, "piggs/mod.hogg");
	EXPECT_EQ(game->kind, PUBLISHER_LOOSE);
	EXPECT_EQ(game->archive, nullptr);
	ASSERT_EQ(publisher_changes_count(s->last->changes), latest ? 1u : 0u);
	if (latest)
		ASSERT_NO_FATAL_FAILURE(s->change("bin/example.txt",
			PUBLISHER_MODIFIED, s->asset_version.c_str(),
			s->latest_asset_version.c_str()));
}

THEN("^the copied draft keeps \"([^\"]*)\" launch settings$")
{
	REGEX_PARAM(std::string, project);
	ScenarioScope<GuiScenario> s;
	const auto *launch = publisher_launch_settings_info(s->last->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_STREQ(launch->entrypoint, "game.exe");
	ASSERT_EQ(launch->run_argument_count, 3u);
	EXPECT_STREQ(launch->run_arguments[0], "");
	EXPECT_STREQ(launch->run_arguments[1], "-project");
	EXPECT_STREQ(launch->run_arguments[2], project.c_str());
}

THEN("^the new draft adds the latest stored versions without a baseline$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	const auto *items = publisher_selections_data(s->last->selections);
	EXPECT_STREQ(items[0].name, "bin/example.txt");
	EXPECT_STREQ(items[0].version, s->asset_version.c_str());
	EXPECT_EQ(items[0].kind, PUBLISHER_ASSET);
	EXPECT_STREQ(items[0].archive, "piggs/assets.hogg");
	EXPECT_STREQ(items[1].name, "game.exe");
	EXPECT_STREQ(items[1].version, s->game_version.c_str());
	EXPECT_EQ(items[1].kind, PUBLISHER_ASSET);
	EXPECT_STREQ(items[1].archive, "piggs/assets.hogg");
	ASSERT_EQ(publisher_changes_count(s->last->changes), 2u);
	ASSERT_NO_FATAL_FAILURE(s->change("bin/example.txt", PUBLISHER_ADDED,
		nullptr, s->asset_version.c_str()));
	ASSERT_NO_FATAL_FAILURE(s->change("game.exe", PUBLISHER_ADDED,
		nullptr, s->game_version.c_str()));
	const auto *launch = publisher_launch_settings_info(s->last->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_EQ(launch->entrypoint, nullptr);
	EXPECT_EQ(launch->run_argument_count, 0u);
}

THEN("^the remembered source bytes are unchanged$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(publisher_test::read(s->source / "data/bin/example.txt"),
		s->original_asset_bytes);
	EXPECT_EQ(publisher_test::read(s->source / "Game.exe"),
		s->original_game_bytes);
	EXPECT_FALSE(fs::exists(s->source / ".publisher"));
}

THEN("^its published release and live channel are unchanged$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_strings_count(s->last->releases), 1u);
	EXPECT_STREQ(publisher_strings_data(s->last->releases)[0],
		s->release_name.c_str());
	ASSERT_EQ(publisher_channels_count(s->last->channels), 1u);
	const auto *channel = publisher_channels_data(s->last->channels);
	EXPECT_STREQ(channel[0].name, s->channel_name.c_str());
	EXPECT_STREQ(channel[0].release, s->release_name.c_str());
	EXPECT_EQ(publisher_test::read(s->workspace / "releases/snapshots" /
		(s->release_name + ".json")), s->original_release_bytes);
	EXPECT_EQ(publisher_test::read(s->workspace / "releases/channels" /
		(s->channel_name + ".json")), s->original_channel_bytes);
}

THEN("^its storage and remembered workspace context are unchanged$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(fs::u8path(s->last->workspace), s->workspace);
	EXPECT_EQ(fs::u8path(s->last->source), s->source);
	EXPECT_EQ(fs::u8path(s->last->repository), s->repository);
	EXPECT_EQ(s->public_files(), s->original_public_files);
	EXPECT_FALSE(fs::exists(s->unrelated_workspace));
	EXPECT_EQ(publisher_test::read(s->preferences),
		s->original_preferences_bytes);
	ASSERT_NE(s->publication, nullptr);
	const auto *inventory = s->publication->inventory;
	size_t count = publisher_repository_versions_count(inventory);
	ASSERT_EQ(publisher_repository_versions_count(s->last->inventory),
		count);
	const auto *items = publisher_repository_versions_data(
		s->last->inventory);
	const auto *before = publisher_repository_versions_data(inventory);
	for (size_t i = 0; i < count; ++i) {
		EXPECT_STREQ(items[i].name, before[i].name);
		EXPECT_STREQ(items[i].version, before[i].version);
		EXPECT_EQ(items[i].last_added_unix_ms,
			before[i].last_added_unix_ms);
	}
}

THEN("^importing the new draft acquires no version metadata or objects$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->public_files(), s->original_public_files);
	for (const auto &version : {s->inherited_asset_version,
	     s->inherited_game_version})
		EXPECT_FALSE(fs::exists(s->repository / "versions" /
			(version + ".json")));
}

WHEN("^I create a GUI workspace from that release file$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_NO_FATAL_FAILURE(s->create(s->base_manifest.u8string().c_str()));
}

WHEN("^the downloaded base release file is removed$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_TRUE(fs::remove(s->base_manifest));
}

THEN("^the imported exact selections and launch settings are retained$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	const auto *asset = s->selected(s->asset_version);
	ASSERT_NE(asset, nullptr);
	EXPECT_STREQ(asset->archive, "piggs/base.hogg");
	ASSERT_NE(s->selected(s->game_version), nullptr);
	const auto *launch = publisher_launch_settings_info(s->last->launch);
	ASSERT_NE(launch, nullptr);
	EXPECT_STREQ(launch->entrypoint, "game.exe");
	ASSERT_EQ(launch->run_argument_count, 3u);
	EXPECT_STREQ(launch->run_arguments[0], "");
	EXPECT_STREQ(launch->run_arguments[2], "Base Mod");
	EXPECT_EQ(publisher_changes_count(s->last->changes), 0u);
}

THEN("^the file repository has no imported version metadata or objects$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_TRUE(fs::is_empty(s->repository / "versions"));
	EXPECT_TRUE(fs::is_empty(s->repository / "objects"));
	EXPECT_EQ(publisher_strings_count(s->last->releases), 0u);
}

WHEN("^I try to replace the draft from a (missing|malformed|channel) "
	"base release file$")
{
	REGEX_PARAM(std::string, input);
	ScenarioScope<GuiScenario> s;
	s->prior_revision = s->last->draft_revision;
	if (input == "malformed")
		publisher_test::write(s->base_manifest, "{malformed");
	else if (input == "channel")
		publisher_test::write(s->base_manifest,
			"{\"release\":\"base\","
			"\"schema\":\"publisher.channel/1\"}");
	std::string from = s->base_manifest.u8string();
	gui_request request{};
	request.command = GUI_NEW_DRAFT;
	request.base_file = from.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
}

THEN("^the rejected base import leaves the draft unchanged$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_NE(s->last->status, PUBLISHER_OK);
	EXPECT_EQ(fs::u8path(s->last->workspace), s->workspace);
	EXPECT_EQ(s->last->has_draft, 1);
	EXPECT_EQ(s->last->draft_revision, s->prior_revision);
}

THEN("^the imported exact selections remain publishable$")
{
	ScenarioScope<GuiScenario> s;
	const auto *info = publisher_release_info_get(s->published);
	ASSERT_NE(info, nullptr);
	ASSERT_EQ(info->entry_count, 2u);
	EXPECT_STREQ(info->entries[0].version, s->asset_version.c_str());
	EXPECT_STREQ(info->entries[1].version, s->game_version.c_str());
	EXPECT_STREQ(info->entrypoint, "game.exe");
}

WHEN("^I try to create a GUI workspace inside that source$")
{
	ScenarioScope<GuiScenario> s;
	std::string path = (s->source / "new workspace").u8string();
	gui_request request{};
	request.command = GUI_CREATE;
	request.path = path.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
}

THEN("^the GUI rejects the location before creating private state$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_NE(s->last->status, PUBLISHER_OK);
	EXPECT_FALSE(fs::exists(s->source / "new workspace"));
	EXPECT_FALSE(fs::exists(s->source / ".publisher"));
}

THEN("^repeated capture reuses its stored version rows$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->capture_count, 2u);
	EXPECT_STREQ(s->last->captures[0].version, s->asset_version.c_str());
	EXPECT_STREQ(s->last->captures[1].version, s->game_version.c_str());
	EXPECT_EQ(s->last->added_count, 2u);
	ASSERT_EQ(s->last->add_result_count, 2u);
	EXPECT_EQ(s->last->add_results[0].state, GUI_ADD_SUCCEEDED);
	EXPECT_EQ(s->last->add_results[0].capture_index, 0u);
	EXPECT_EQ(s->last->add_results[1].state, GUI_ADD_SUCCEEDED);
	EXPECT_EQ(s->last->add_results[1].capture_index, 1u);
}

WHEN("^I try to (create|open) another workspace with overlapping output$")
{
	REGEX_PARAM(std::string, operation);
	ScenarioScope<GuiScenario> s;
	s->prior_revision = s->last->draft_revision;
	fs::path candidate = s->temporary.path / "Other Workspace";
	fs::path game = s->temporary.path / "Other Game";
	gui_request request{};
	if (operation == "open") {
		publisher_workspace *other = nullptr;
		ASSERT_EQ(publisher_workspace_init(candidate.u8string().c_str(),
			nullptr, nullptr, nullptr, &other, &s->error),
			PUBLISHER_OK) << s->error.message;
		publisher_workspace_close(&other);
		game = candidate / "Source Subtree";
		request.command = GUI_OPEN;
	} else {
		candidate = game / "Overlapping Workspace";
		request.command = GUI_CREATE;
	}
	fs::create_directories(game);
	std::string source = game.u8string();
	std::string path = candidate.u8string();
	request.source = source.c_str();
	request.path = path.c_str();
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	EXPECT_NE(s->last->status, PUBLISHER_OK);
	if (operation == "create") {
		EXPECT_FALSE(fs::exists(candidate));
	}
}

THEN("^the old GUI workspace and exact draft selections remain active$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(fs::u8path(s->last->source), s->source);
	EXPECT_EQ(fs::u8path(s->last->workspace), s->workspace);
	EXPECT_EQ(fs::u8path(s->last->repository), s->repository);
	EXPECT_EQ(s->last->draft_revision, s->prior_revision);
	ASSERT_EQ(s->last->capture_count, 2u);
	ASSERT_EQ(publisher_selections_count(s->last->selections), 2u);
	const auto *selected = publisher_selections_data(s->last->selections);
	EXPECT_STREQ(selected[0].version, s->asset_version.c_str());
	EXPECT_STREQ(selected[1].version, s->game_version.c_str());
}

WHEN("^I try to select both stored asset versions in one batch$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->capture_count, 3u);
	gui_selection_request selected[] = {
		{"bin/example.txt", s->asset_version.c_str(), PUBLISHER_ASSET,
		 nullptr},
		{"bin/example.txt", s->last->captures[2].version,
		 PUBLISHER_ASSET, nullptr}
	};
	gui_request request{};
	request.command = GUI_SELECT_BATCH;
	request.selections = selected;
	request.selection_count = 2;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
}

THEN("^the batch is rejected without changing the empty draft$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->last->status, PUBLISHER_INVALID);
	EXPECT_EQ(s->last->selection_succeeded_count, 0u);
	ASSERT_EQ(s->last->selection_result_count, 2u);
	EXPECT_EQ(s->last->selection_results[0].attempted, 0);
	EXPECT_EQ(s->last->selection_results[1].attempted, 0);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
}

GIVEN("^selected sources include a malformed texture between valid files$")
{
	ScenarioScope<GuiScenario> s;
	publisher_test::write(s->source / "data/first.txt", "first asset");
	publisher_test::write(s->source / "data/bad.texture",
		std::string(4, '\xff'));
	publisher_test::write(s->source / "unattempted.texture",
		std::string("\x04\x00\x00\x00", 4) + std::string(65536, 'U'));
}

WHEN("^I add the files containing the malformed texture$")
{
	ScenarioScope<GuiScenario> s;
	const gui_add_request items[] = {
		{"data/first.txt",
		 PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_AUTO},
		{"data/bad.texture",
		 PUBLISHER_COMPRESSION_NEVER, GUI_HEADER_AUTO},
		{"unattempted.texture",
		 PUBLISHER_COMPRESSION_AUTO, GUI_HEADER_NEVER}
	};
	gui_request request{};
	request.command = GUI_ADD;
	request.additions = items;
	request.addition_count = 3;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
}

THEN("^the operation records stored, failed, and unattempted files$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_NE(s->last->status, PUBLISHER_OK);
	ASSERT_EQ(s->last->add_result_count, 3u);
	EXPECT_EQ(s->last->add_results[0].state, GUI_ADD_SUCCEEDED);
	EXPECT_EQ(s->last->add_results[1].state, GUI_ADD_FAILED);
	EXPECT_EQ(s->last->add_results[2].state, GUI_ADD_UNATTEMPTED);
	EXPECT_EQ(s->last->capture_count, 1u);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
	ASSERT_GT(s->activity.count, 0u);
	s->failed_activity = s->activity.count - 1;
}

THEN("^failed and unattempted captures retain their reviewed policies$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_EQ(s->last->add_result_count, 3u);
	EXPECT_EQ(s->last->add_results[1].compression,
		PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(s->last->add_results[1].header_policy, GUI_HEADER_AUTO);
	EXPECT_EQ(s->last->add_results[2].compression,
		PUBLISHER_COMPRESSION_AUTO);
	EXPECT_EQ(s->last->add_results[2].header_policy, GUI_HEADER_NEVER);
	ASSERT_LT(s->failed_activity, s->activity.count);
	const auto *operation = s->activity.records + s->failed_activity;
	ASSERT_EQ(operation->count, 3u);
	EXPECT_EQ(operation->items[1].compression, PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(operation->items[1].header_policy, GUI_HEADER_AUTO);
	EXPECT_EQ(operation->items[2].compression, PUBLISHER_COMPRESSION_AUTO);
	EXPECT_EQ(operation->items[2].header_policy, GUI_HEADER_NEVER);
}

WHEN("^I repair the texture and retry the unfinished captures$")
{
	ScenarioScope<GuiScenario> s;
	publisher_test::write(s->source / "data/bad.texture",
		std::string("\x04\x00\x00\x00", 4) + std::string(65536, 'T'));
	const auto *operation = s->activity.records + s->failed_activity;
	gui_additions additions{};
	ASSERT_EQ(gui_activity_retry_additions(operation, s->last->source,
		s->last->workspace, s->last->repository, &additions),
		PUBLISHER_OK);
	ASSERT_EQ(additions.count, 2u);
	EXPECT_STREQ(additions.items[0].source, "data/bad.texture");
	EXPECT_EQ(additions.items[0].compression, PUBLISHER_COMPRESSION_NEVER);
	EXPECT_EQ(additions.items[0].header_policy, GUI_HEADER_AUTO);
	EXPECT_STREQ(additions.items[1].source, "unattempted.texture");
	EXPECT_EQ(additions.items[1].compression, PUBLISHER_COMPRESSION_AUTO);
	EXPECT_EQ(additions.items[1].header_policy, GUI_HEADER_NEVER);
	gui_request request{};
	request.command = GUI_ADD;
	request.additions = additions.items;
	request.addition_count = additions.count;
	ASSERT_NO_FATAL_FAILURE(s->run(request));
	gui_additions_clear(&additions);
	ASSERT_EQ(s->last->status, PUBLISHER_OK) << s->last->error.message;
}

THEN("^all three versions are stored and the draft remains empty$")
{
	ScenarioScope<GuiScenario> s;
	EXPECT_EQ(s->last->capture_count, 3u);
	EXPECT_EQ(s->last->requested_count, 2u);
	EXPECT_EQ(s->last->added_count, 2u);
	EXPECT_EQ(publisher_selections_count(s->last->selections), 0u);
	ASSERT_NO_FATAL_FAILURE(s->stored("bad.texture",
		PUBLISHER_RAW));
	ASSERT_NO_FATAL_FAILURE(s->stored("unattempted.texture",
		PUBLISHER_ZLIB));
	publisher_version *version = nullptr;
	ASSERT_NO_FATAL_FAILURE(s->read_version("unattempted.texture",
		s->last->captures[2].version, &version));
	const auto *info = publisher_version_info(version);
	EXPECT_EQ(info->header_recipe.mode, PUBLISHER_HEADER_NONE);
	EXPECT_EQ(info->header_size, 0u);
	EXPECT_EQ(info->header_sha256, nullptr);
	publisher_version_free(&version);
}

THEN("^the earlier failed operation remains in activity history$")
{
	ScenarioScope<GuiScenario> s;
	ASSERT_LT(s->failed_activity, s->activity.count);
	const auto *operation = s->activity.records + s->failed_activity;
	EXPECT_NE(operation->status, PUBLISHER_OK);
	ASSERT_EQ(operation->count, 3u);
	EXPECT_EQ(operation->items[0].state, GUI_ADD_SUCCEEDED);
	EXPECT_EQ(operation->items[1].state, GUI_ADD_FAILED);
	EXPECT_EQ(operation->items[2].state, GUI_ADD_UNATTEMPTED);
}

}
