#ifndef PUBLISHER_GUI_APP_H
#define PUBLISHER_GUI_APP_H

#include "controller.h"
#include "files.h"
#include "model.h"
#include "renderer.h"
#include "session.h"

enum { GUI_PATH_CAPACITY = GUI_SESSION_PATH_CAPACITY };
enum gui_tab {
	GUI_TAB_FILES, GUI_TAB_DRAFT, GUI_TAB_PUBLISHED
};
enum gui_workspace_mode {
	GUI_WORKSPACE_CHOOSE, GUI_WORKSPACE_CURRENT
};
enum gui_modal {
	MODAL_NONE, MODAL_WORKSPACE, MODAL_DETAILS,
	MODAL_REFERENCE, MODAL_LAUNCH, MODAL_REVIEW, MODAL_CHANNEL,
	MODAL_BASKET, MODAL_NEW_RELEASE, MODAL_REPOSITORIES,
	MODAL_NEW_REPOSITORY, MODAL_ADD_HOGG, MODAL_REMOVE_HOGG,
	MODAL_CHANNEL_DISPLAY, MODAL_PACK_REPOSITORY, MODAL_EDIT_RELEASE,
	MODAL_EXPORT_WIP
};
enum gui_display_mode {
	GUI_DISPLAY_UNSET, GUI_DISPLAY_TEXT, GUI_DISPLAY_URL
};

struct gui_display_field {
	struct nk_text_edit value;
	struct nk_text_edit refresh;
	gui_display_mode mode;
};
enum gui_region {
	REGION_NONE, REGION_ADDED, REGION_DRAFT,
	REGION_RELEASES, REGION_CHANNELS
};
enum gui_path_target {
	PATH_SOURCE, PATH_WORKSPACE, PATH_REPOSITORY, PATH_ADD_FILES,
	PATH_CONNECTION
};
enum gui_icon {
	GUI_ICON_REFRESH, GUI_ICON_RETRY, GUI_ICON_FOLDER, GUI_ICON_PARENT,
	GUI_ICON_HOME, GUI_ICON_COPY, GUI_ICON_ADD_FILE, GUI_ICON_SELECT_FILE,
	GUI_ICON_REMOVE_FILE, GUI_ICON_VERIFY, GUI_ICON_REVIEW,
	GUI_ICON_SETTINGS, GUI_ICON_REFERENCE, GUI_ICON_CHANNEL,
	GUI_ICON_DETAILS, GUI_ICON_BASKET, GUI_ICON_CLEAR, GUI_ICON_HISTORY,
	GUI_ICON_CHEVRON_RIGHT, GUI_ICON_CHEVRON_DOWN, GUI_ICON_ARROW_UP,
	GUI_ICON_ARROW_DOWN, GUI_ICON_PLUS, GUI_ICON_MINUS, GUI_ICON_CLOSE,
	GUI_ICON_STOP, GUI_ICON_CHECK
};
enum gui_action_style {
	GUI_ACTION_NORMAL, GUI_ACTION_PRIMARY, GUI_ACTION_QUIET,
	GUI_ACTION_DANGER
};

struct path_dialog {
	SDL_Mutex *mutex;
	char **paths;
	size_t count;
	char *source;
	char *workspace;
	char *repository;
	char error[512];
	gui_modal modal;
	int done;
	int abandoned;
	int failed;
	int target;
};

struct gui_row {
	char *key;
	const char *name;
	const char *display_name;
	const char *version;
	const char *before_version;
	const char *archive;
	const char *detail;
	publisher_file_kind kind;
	uint64_t last_added_unix_ms;
	px_pack_status pack_status;
	bool wip;
	bool restore_pending;
	int group;
	int part;
	int removed;
	int metadata;
	int changed;
	size_t member_count;
};

struct gui_table {
	gui_row *rows;
	size_t count;
	size_t capacity;
	const void *cookie;
	size_t cookie_count;
	gui_keys selected;
	char *focus;
	char *anchor;
	char filter[1025];
	char applied_filter[1025];
	int sort;
	int applied_sort;
	int dirty;
	int variant;
	int scroll_focus;
};

struct gui_app {
	publisher_gui_renderer render;
	gui_controller *controller;
	gui_snapshot *snapshot;
	gui_session startup_session;
	int restoring_workspace;
	path_dialog *dialog;
	gui_additions pending_files;
	gui_table added_table;
	gui_table picker_table;
	gui_keys repository_expanded;
	gui_keys picker_expanded;
	gui_keys picker_versions;
	gui_table draft_table;
	gui_table draft_groups;
	gui_keys draft_collapsed;
	gui_table releases_table;
	gui_table channels_table;
	gui_release_inspector release_inspector;
	gui_review review;
	publisher_release *reviewed_release;
	publisher_changes *reviewed_changes;
	char publish_review_token[65];
	publisher_error publish_error;
	int publish_review_loading;
	int publish_review_pending;
	int publish_review_refreshed;
	int publication_completed;
	char completed_release[65];
	gui_activity activity;
	gui_request submitted;
	char submitted_name[1025];
	char submitted_release[65];
	char submitted_version[129];
	char submitted_archive[1025];
	char submitted_path[GUI_PATH_CAPACITY];
	char submitted_repository[GUI_PATH_CAPACITY];
	char source[GUI_PATH_CAPACITY];
	char workspace[GUI_PATH_CAPACITY];
	char repository[GUI_PATH_CAPACITY];
	char connection_name[65];
	char connection_rename[65];
	char connection_path[GUI_PATH_CAPACITY];
	int connection_adding;
	publisher_error repository_error;
	px_pack_action pack_action;
	char pack_repository[GUI_PATH_CAPACITY];
	char pack_version[PUBLISHER_FINGERPRINT_TEXT_CAPACITY];
	publisher_error pack_error;
	bool pack_review_ready;
	int wip_only;
	char export_path[GUI_PATH_CAPACITY];
	char new_repository_name[65];
	int new_repository_page;
	char base_file[GUI_PATH_CAPACITY];
	/* One workspace dialog shows setup or active configuration. Mode
	 * changes reset view-local errors, focus and switch acknowledgement.
	 */
	gui_workspace_mode workspace_mode;
	int new_release_page;
	int new_release_latest;
	char selected_name[1025];
	char selected_version[129];
	char selected_archive[1025];
	int selected_kind;
	char manual_name[1025];
	char manual_version[129];
	char manual_archive[1025];
	int manual_kind;
	int picker_manual;
	publisher_file_kind picker_kind;
	char picker_archive[1025];
	char hogg_name[1025];
	publisher_error destination_error;
	gui_archive_removal archive_removal;
	int placement_dirty;
	int placement_stale;
	int details_page;
	char version_name[1025];
	char version_id[129];
	char version_repository[GUI_PATH_CAPACITY];
	gui_version_scope version_scope;
	publisher_error version_error;
	int version_loading;
	int review_page;
	int discard_edits;
	char bound_version[129];
	char bound_archive[1025];
	publisher_file_kind bound_kind;
	char *inspector_key;
	gui_region inspector_region;
	char release_name[65];
	char edit_release_name[65];
	publisher_error edit_release_error;
	char channel_name[65];
	char channel_release[65];
	char channel_before[65];
	char channel_popup[65];
	int channel_create;
	publisher_error channel_error;
	gui_display_field channel_display[3];
	int channel_display_ready;
	nk_uint channel_display_scroll;
	char launch_name[1025];
	char launch_search[1025];
	struct gui_launch_choice *launch_choices;
	size_t launch_choice_count;
	size_t launch_match_count;
	float launch_choice_width;
	float launch_choice_unit;
	struct nk_scroll launch_choice_scroll;
	char launch_choice_filter[1025];
	struct nk_text_edit launch_text;
	char *launch_text_value;
	int launch_text_ready;
	int launch_text_active;
	int launch_parse_valid;
	int launch_exact;
	int launch_arguments_changed;
	int focus_launch;
	publisher_error launch_parse_error;
	publisher_error launch_editor_error;
	size_t launch_parse_offset;
	char **arguments;
	size_t argument_count;
	size_t exact_argument_first;
	size_t exact_argument_visible;
	int launch_dirty;
	int launch_complete;
	int tab;
	int draft_all;
	gui_modal modal;
	gui_region focus_region;
	int busy;
	int cancel_requested;
	int close_requested;
	int activity_expanded;
	size_t activity_index;
	nk_uint *scrollbar_drag;
	float scrollbar_grab;
	int scrollbar_seen;
	int editor_active;
	int editor_count;
	int editor_cursor;
	int editor_target;
	int editor_total;
	int in_dialog;
	int focus_filter;
	char message[1024];
	int error;
	publisher_error workspace_error;
};

/* Private UI helpers operate on the main thread. Strings remain caller
	* owned; submit copies operation inputs into the worker. */
float row_height(gui_app *app);
void rows(gui_app *app, int count);
/* Measure one compact icon-and-label action using the current font/scale.
	* Labels are borrowed through return; width includes icon, gap/padding.
	*/
float gui_toolbar_width(gui_app *app, const char *text);
/* Begin one row of measured actions and one flexible spacer. right_from
	* inserts the spacer before that label; -1 appends it after all actions.
	* Consume leading/middle spacers with nk_spacing(ctx, 1); a trailing
	* spacer may remain unused before the next row. Borrow labels through
	* return; actions consume one slot each, in label-array order.
	*/
void gui_toolbar_row(gui_app *app, const char *const *labels, int count,
	int right_from = -1);
/* Consume one action slot; both vector icon and label activate the same
	* button. Preserve inherited disabled scopes and explanations. Strings
	* are borrowed through return; styles do not change surrounding widgets.
	*/
int gui_toolbar_button(gui_app *app, gui_icon icon, const char *text,
	gui_action_style style = GUI_ACTION_NORMAL, int enabled = 1,
	const char *disabled_reason = nullptr);
/* Render launch controls on the main thread using borrowed app state.
	* Return consumed layout height, including row spacing. Raw argument and
	* executable edits stay local until Apply. Discard reloads the complete
	* current snapshot; max_height bounds the focused argument preview.
	*/
float gui_run_command(gui_app *app, float max_height);
/* Consume one checkbox slot with an outlined box and vector checkmark.
	* value is required, borrows the call, and is updated on activation;
	* return one exactly when it changes. Disabled/modal controls cannot
	* activate. Rendering follows the current canvas clip and display scale.
	*/
int gui_checkbox(gui_app *app, const char *text, int *value);
/* Consume one button slot. Disabled buttons explain their unavailable
	* action on hover and cannot activate. Borrow strings through return;
	* preserve the caller's style and disabled scope. */
int gui_button(gui_app *app, const char *text, int enabled = 1,
	const char *disabled_reason = nullptr);
int gui_button_styled(gui_app *app, const struct nk_style_button *style,
	const char *text, int enabled = 1,
	const char *disabled_reason = nullptr);
/* Return NULL for an available action, otherwise a borrowed explanation. */
const char *gui_button_disabled_reason(gui_app *app, int enabled,
	const char *reason);
/* Menu and combo triggers explain inherited disabled scopes on hover.
	* Otherwise retain the native Nuklear layout and selection contracts. */
int gui_menu_begin_label(gui_app *app, const char *text, nk_flags alignment,
	struct nk_vec2 size);
int gui_combo_begin_label(gui_app *app, const char *text, struct nk_vec2 size);
int gui_combo(gui_app *app, const char *const *items, int count, int selected,
	int item_height, struct nk_vec2 size);
void gui_combo_end(gui_app *app);
void gui_group_end(gui_app *app);
void gui_list_view_end(gui_app *app, struct nk_list_view *view);
void gui_window_end(gui_app *app);
int gui_scrollbar(gui_app *app, nk_uint *offset, struct nk_rect track,
	struct nk_rect viewport, struct nk_rect clip, double content,
	int vertical, int enabled);
nk_flags gui_multiline_edit(gui_app *app, struct nk_text_edit *text,
	nk_flags flags, nk_uint *offset);
void label(gui_app *app, const char *text);
void edit(gui_app *app, const char *placeholder, char *value, int capacity);
void help_icon(gui_app *app, const char *text);
/* Vector icons use the current canvas clip and center in bounds. */
void gui_icon_draw(struct nk_command_buffer *canvas, gui_icon icon,
	struct nk_rect bounds, struct nk_color color, float scale);
/* Consume one layout slot; disabled/modal buttons never activate.
	* Hover tooltips remain available for disabled buttons. */
int gui_icon_button(gui_app *app, gui_icon icon, const char *tooltip,
	int enabled, const char *disabled_reason = nullptr);
void gui_icon_row(gui_app *app, int count);
void gui_tooltip(gui_app *app, struct nk_rect bounds, const char *text);
void gui_disabled_tooltip(gui_app *app, struct nk_rect bounds,
	const char *text);
/* Only operations with cooperative cancellation expose a Cancel action. */
int gui_operation_cancellable(gui_command command);
/* Current processing window bounds, shared by drawing and hover occlusion. */
struct nk_rect gui_processing_bounds(gui_app *app,
	const gui_progress *progress);
void draw_processing(gui_app *app);
/* Return one for an idle close request; busy closes wait for completion. */
int gui_process_event(gui_app *app, const SDL_Event *event);
/* Restore a remembered workspace at startup. NULL disables preferences.
	* Inputs are borrowed through return; completion is polled normally.
	* Failures show the workspace dialog and preserve available saved paths.
	*/
void restore_workspace(gui_app *app, const char *preferences_file);
void field(gui_app *app, const char *placeholder, const char *help,
	char *value, int capacity);
void path_field(gui_app *app, const char *placeholder, const char *help,
	char *value, int target);
void release_copy_field(gui_app *app);
void escaped_preview(gui_app *app, const char *value);
void poll_dialog(gui_app *app);
void browse_files(gui_app *app);
void abandon_dialog(gui_app *app);
void message_error(gui_app *app, const publisher_error *error);
void gui_channel_display_load(gui_app *app,
	const publisher_channel_display *display);
void gui_channel_display_clear(gui_app *app);
int submit(gui_app *app, const gui_request *request,
	publisher_error *out_error = nullptr);
void poll_controller(gui_app *app);
void command(gui_app *app, gui_command command);
void gui_publish_review_clear(gui_app *app);
void refresh_publish_review(gui_app *app);
void view_published_release(gui_app *app);
/* Background version/release reads preserve normal input and avoid a
	* processing modal. Release requests coalesce behind the single worker.
	*/
int gui_background_read(const gui_app *app);
int gui_release_select(gui_app *app, const char *name, int reload = 0);
void gui_release_pump(gui_app *app);
void gui_release_retry(gui_app *app);
void gui_release_cancel(gui_app *app);
void gui_release_view(gui_app *app, float height);
int gui_primary_button(gui_app *app, const char *title, int enabled,
	const char *disabled_reason = nullptr);
void table_clear(gui_table *table);
void table_rows_clear(gui_table *table);
void tables_invalidate(gui_app *app);
void open_modal(gui_app *app, gui_modal modal);
void open_pack_review(gui_app *app, px_pack_action action,
	const char *version = nullptr);
struct nk_rect gui_dialog_bounds(gui_app *app);
void draw_dialog(gui_app *app);
void draw_app(gui_app *app);
void draw_files(gui_app *app, float height);
void draw_draft(gui_app *app, float height);
void draw_releases(gui_app *app, float height);
void draw_activity(gui_app *app, float height);
void draw_inspector(gui_app *app);
void draw_repository(gui_app *app, float height, int choosing);
void draw_repository_selector(gui_app *app);
void load_version_details(gui_app *app, const gui_row *row,
	gui_version_scope scope = GUI_VERSION_ACTIVE);
void draw_version_id(gui_app *app, const char *version);
int gui_version_id_lines(gui_app *app, const char *version, float width);
void picker_clear(gui_app *app);
void open_file_picker(gui_app *app);
void open_destination_picker(gui_app *app, publisher_file_kind kind,
	const char *archive);
void remove_hogg(gui_app *app, const char *archive);
void gui_draft_ui_clear(gui_app *app);
void select_added(gui_app *app);
void add_basket(gui_app *app);
void remove_draft(gui_app *app);
void gui_ui_key(gui_app *app, const SDL_KeyboardEvent *event);
/* Free literal arguments and all owned run-command editor resources. */
void arguments_clear(gui_app *app);
void launch_choices_clear(gui_app *app);
int argument_add(gui_app *app, const char *value);
/* Atomically synchronize pending literals and text from the saved snapshot.
	* Failure preserves editor contents and marks the saved view incomplete.
	*/
int launch_load(gui_app *app);
void focus_run_command(gui_app *app);
void launch_editor(gui_app *app);
void gui_launch_summary(gui_app *app, const publisher_launch_info *launch,
	float height);

#endif
