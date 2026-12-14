#ifndef PUBLISHER_GUI_MAIN_H
#define PUBLISHER_GUI_MAIN_H

/* Run the desktop frontend on the calling main thread. Returns zero after
	* a normal close and a nonzero status when initialization fails. */
int publisher_gui_run(void);

#endif
