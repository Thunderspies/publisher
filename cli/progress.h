#ifndef PUBLISHER_CLI_PROGRESS_H
#define PUBLISHER_CLI_PROGRESS_H

#include <publisher/publisher.h>
#include <stdio.h>

/* Human display state belongs to one command. Event labels and pending
	* frames are copied into these bounded, UTF-8-safe display buffers. */
struct cli_progress_state {
	FILE *stream;
	char command[24];
	char target[256];
	char resource[512];
	char pending_label[192];
	char pending_name[512];
	char pending_suffix[96];
	char pending[1024];
	char emitted[1024];
	uint64_t printed_at;
	uint64_t selections_position;
	uint64_t selections_total;
	uint64_t versions_checked;
	uint64_t external_references;
	size_t width;
	size_t line_length;
	int preview;
	int terminal;
	int seen_frame;
	int have_clock;
	int line_active;
};

/* The stream is borrowed until clear. Width defaults to 80 when unavailable.
	* Configure only zeroed or cleared state, once for the whole command. */
int cli_progress_terminal(FILE *stream, size_t *width);
void cli_progress_configure(cli_progress_state *state, FILE *stream,
	const char *command, const char *target, int preview, int terminal,
	size_t width);

/* Ingest every human event, coalescing output across all files and phases.
	* Unavailable clocks limit output to the first frame and boundaries. */
void cli_progress_update(cli_progress_state *state,
	const publisher_progress *event, uint64_t milliseconds,
	int clock_available);

/* Flush pending context and terminate a terminal line. Keep the command-wide
	* deadline across warnings and other output. Clear after dispatch. */
void cli_progress_finish(cli_progress_state *state);
void cli_progress_clear(cli_progress_state *state);
int cli_progress_milliseconds(uint64_t *milliseconds);

#endif
