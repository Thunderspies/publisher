#ifndef PUBLISHER_TEST_GUI_FRAME_SUPPORT_HPP
#define PUBLISHER_TEST_GUI_FRAME_SUPPORT_HPP

static void draw_test_frame(gui_app *app)
{
	auto *context = &app->render.context;
	auto *window = nk_window_find(context, "Publisher");
	// Finish pending popup commands before clearing an unpresented frame.
	if (window && window->seq == context->seq) {
		nk__begin(context);
		nk_clear(context);
	}
	draw_app(app);
}

#endif
