#include "progress.h"
#include <inttypes.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#endif

static size_t utf8_size(const unsigned char *text)
{
	unsigned char lead = text[0];
	size_t size = lead >= 0xc2 && lead <= 0xdf ? 2 :
		(lead >= 0xe0 && lead <= 0xef ? 3 :
		 (lead >= 0xf0 && lead <= 0xf4 ? 4 : 1));
	for (size_t i = 1; i < size; ++i) {
		if (!text[i] || (text[i] & 0xc0) != 0x80)
			return 1;
	}
	if ((lead == 0xe0 && text[1] < 0xa0) ||
	    (lead == 0xed && text[1] >= 0xa0) ||
	    (lead == 0xf0 && text[1] < 0x90) ||
	    (lead == 0xf4 && text[1] >= 0x90))
		return 1;
	return size;
}

static void copy_text(char *output, size_t capacity, const char *input)
{
	if (!capacity)
		return;
	const unsigned char *text =
		(const unsigned char *)(input ? input : "");
	size_t limit = capacity - 1;
	size_t used = 0;
	while (*text) {
		char escaped[5];
		const char *part = (const char *)text;
		size_t input_size = 1, size = 1;
		if (*text < 32 || *text == 127) {
			if (*text == '\n' || *text == '\r' || *text == '\t') {
				escaped[0] = '\\';
				escaped[1] = *text == '\n' ? 'n' :
					(*text == '\r' ? 'r' : 't');
				size = 2;
			} else {
				snprintf(escaped, sizeof(escaped), "\\x%02x",
					*text);
				size = 4;
			}
			part = escaped;
		} else if (*text >= 0x80) {
			input_size = utf8_size(text);
			size = input_size;
			if (size == 1)
				part = "?";
		}
		if (size > limit - used)
			break;
		memcpy(output + used, part, size);
		used += size;
		text += input_size;
	}
	if (*text && capacity > 4) {
		while (used > capacity - 4) {
			--used;
			while (used &&
			       ((unsigned char)output[used] & 0xc0) == 0x80)
				--used;
		}
		memcpy(output + used, "...", 3);
		used += 3;
	}
	output[used] = 0;
}

static int equal(const char *left, const char *right)
{
	return left && !strcmp(left, right);
}

static void format_bytes(char *output, size_t capacity, uint64_t bytes)
{
	const char *units[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB", "EiB"};
	size_t unit = 0;
	double value = (double)bytes;
	while (value >= 1024 && unit + 1 < sizeof(units) / sizeof(*units)) {
		value /= 1024;
		++unit;
	}
	if (unit)
		snprintf(output, capacity, "%.1f %s", value, units[unit]);
	else
		snprintf(output, capacity, "%" PRIu64 " B", bytes);
}

static int capture_context(const cli_progress_state *state)
{
	return equal(state->command, "add");
}

static void format_frame(cli_progress_state *state,
	const publisher_progress *event)
{
	const char *phase = event->phase ? event->phase : "";
	const char *path = event->path ? event->path : "";
	const char *command = state->command;
	if (equal(phase, "capture") || equal(phase, "record") ||
	    equal(phase, "verify") || equal(phase, "select") ||
	    equal(phase, "add"))
		copy_text(state->resource, sizeof(state->resource), path);
	if (equal(phase, "status") && event->total) {
		state->selections_position = event->completed < event->total
			? event->completed + 1 : event->completed;
		state->selections_total = event->total;
		copy_text(state->resource, sizeof(state->resource), path);
	}
	if (equal(phase, "verify-local"))
		state->versions_checked = event->completed;
	if (equal(phase, "verify-external"))
		state->external_references = event->completed;
	if (equal(phase, "publish") && equal(command, "commit") &&
	    equal(path, state->target))
		state->resource[0] = 0;

	char label[160] = "Working";
	const char *name = "";
	const char *separator = " ";
	int byte_count = 0;
	if (equal(phase, "capture")) {
		strcpy(label, "Capturing");
		name = state->resource;
		byte_count = 1;
	} else if (equal(phase, "copy") || equal(phase, "stage")) {
		if (equal(command, "commit") && !state->preview &&
		    !*state->resource) {
			strcpy(label, "Writing release manifest");
			name = state->target;
		} else {
			strcpy(label, "Writing stored content");
			name = capture_context(state) ? state->resource : "";
		}
		byte_count = 1;
	} else if (equal(phase, "hash")) {
		strcpy(label, "Checking stored data");
		name = capture_context(state) ? state->resource : "";
		byte_count = 1;
	} else if (equal(phase, "metadata") || equal(phase, "transfer") ||
		   equal(phase, "read")) {
		if (equal(command, "init") || equal(command, "show") ||
		    equal(command, "edit")) {
			strcpy(label, "Reading release metadata");
			name = state->target;
		} else {
			strcpy(label, equal(phase, "metadata") ?
				"Reading metadata" : "Reading stored content");
			name = capture_context(state) ? state->resource : "";
		}
		byte_count = 1;
	} else if (equal(phase, "verify")) {
		strcpy(label, "Checking content");
		name = state->resource;
		byte_count = 1;
	} else if (equal(phase, "recheck")) {
		strcpy(label, "Checking installed file");
		name = path;
	} else if (equal(phase, "relocate")) {
		strcpy(label, "Reusing installed archive");
		name = path;
	} else if (equal(phase, "record")) {
		strcpy(label, "Recording captured version");
		name = state->resource;
	} else if (equal(phase, "publish")) {
		if (equal(command, "commit") && !*state->resource) {
			strcpy(label, "Publishing release");
			name = state->target;
		} else {
			strcpy(label, "Writing stored content");
			name = capture_context(state) ? state->resource : "";
		}
	} else if (equal(phase, "status")) {
		if (state->selections_total) {
			snprintf(label, sizeof(label),
				"Checking selection %" PRIu64 " of %" PRIu64,
				state->selections_position,
				state->selections_total);
			name = state->resource;
			separator = ": ";
		} else
			strcpy(label, "Checking selected files");
	} else if (equal(phase, "initialize"))
		strcpy(label, "Preparing workspace");
	else if (equal(phase, "validate"))
		strcpy(label, "Checking requested files");
	else if (equal(phase, "save"))
		strcpy(label, "Finishing addition");
	else if (equal(phase, "add")) {
		snprintf(label, sizeof(label), "Adding file %" PRIu64
			" of %" PRIu64, event->completed + 1, event->total);
		name = state->resource;
		separator = ": ";
	}
	else if (equal(phase, "initialize archives"))
		strcpy(label, "Configuring archives");
	else if (equal(phase, "select")) {
		strcpy(label, "Selecting");
		name = state->resource;
	} else if (equal(phase, "verify-local") ||
		   equal(phase, "verify-external"))
		snprintf(label, sizeof(label),
			"%" PRIu64 " local versions checked; %" PRIu64
			" external references unchecked",
			state->versions_checked, state->external_references);
	else if (equal(command, "commit")) {
		strcpy(label, state->preview ? "Previewing release" :
			"Publishing release");
		name = state->target;
	}

	snprintf(state->pending_label, sizeof(state->pending_label), "%s%s",
		label, *name ? separator : "");
	copy_text(state->pending_name, sizeof(state->pending_name), name);
	state->pending_suffix[0] = 0;
	if (byte_count && (event->completed || event->total)) {
		char completed[32], total[32];
		format_bytes(completed, sizeof(completed), event->completed);
		format_bytes(total, sizeof(total), event->total);
		snprintf(state->pending_suffix, sizeof(state->pending_suffix),
			": %s%s%s", completed, event->total ? " / " : "",
			event->total ? total : "");
	}
	snprintf(state->pending, sizeof(state->pending), "%s%s%s",
		state->pending_label, state->pending_name,
		state->pending_suffix);
}

int cli_progress_terminal(FILE *stream, size_t *width)
{
	*width = 80;
#ifdef _WIN32
	if (!_isatty(_fileno(stream)))
		return 0;
	HANDLE handle = (HANDLE)_get_osfhandle(_fileno(stream));
	CONSOLE_SCREEN_BUFFER_INFO info;
	if (GetConsoleScreenBufferInfo(handle, &info) &&
	    info.srWindow.Right >= info.srWindow.Left)
		*width = (size_t)(info.srWindow.Right - info.srWindow.Left + 1);
#else
	if (!isatty(fileno(stream)))
		return 0;
	struct winsize size;
	if (!ioctl(fileno(stream), TIOCGWINSZ, &size) && size.ws_col)
		*width = size.ws_col;
#endif
	return 1;
}

void cli_progress_configure(cli_progress_state *state, FILE *stream,
	const char *command, const char *target, int preview, int terminal,
	size_t width)
{
	memset(state, 0, sizeof(*state));
	state->stream = stream;
	copy_text(state->command, sizeof(state->command), command);
	copy_text(state->target, sizeof(state->target), target);
	state->preview = preview;
	state->terminal = terminal;
	state->width = width ? width : 80;
}

static void terminal_frame(const cli_progress_state *state, char *frame)
{
	size_t limit = state->width - 1;
	if (limit >= strlen(state->pending)) {
		strcpy(frame, state->pending);
		return;
	}
	size_t suffix_size = strlen(state->pending_suffix);
	if (suffix_size >= limit) {
		const char *text = suffix_size ? state->pending_suffix + 2 :
			state->pending;
		copy_text(frame, limit + 1, text);
		return;
	}
	char label[sizeof(state->pending_label)] = {};
	size_t capacity = limit - suffix_size + 1;
	if (capacity > sizeof(label))
		capacity = sizeof(label);
	copy_text(label, capacity, state->pending_label);
	size_t label_size = strlen(label);
	char name[sizeof(state->pending_name)] = {};
	capacity = limit - suffix_size - label_size + 1;
	if (capacity > sizeof(name))
		capacity = sizeof(name);
	copy_text(name, capacity, state->pending_name);
	if (!*name) {
		while (label_size && (label[label_size - 1] == ' ' ||
		       label[label_size - 1] == ':'))
			label[--label_size] = 0;
	}
	snprintf(frame, sizeof(state->pending), "%s%s%s", label, name,
		state->pending_suffix);
}

static void render(cli_progress_state *state)
{
	if (state->terminal) {
		char frame[sizeof(state->pending)];
		terminal_frame(state, frame);
		size_t length = strlen(frame);
		fputc('\r', state->stream);
		if (state->line_active) {
			for (size_t i = 0; i < state->line_length; ++i)
				fputc(' ', state->stream);
			fputc('\r', state->stream);
		}
		fputs(frame, state->stream);
		state->line_length = length;
		state->line_active = 1;
	} else {
		fputs(state->pending, state->stream);
		fputc('\n', state->stream);
	}
	memcpy(state->emitted, state->pending, strlen(state->pending) + 1);
	fflush(state->stream);
}

void cli_progress_update(cli_progress_state *state,
	const publisher_progress *event, uint64_t milliseconds,
	int clock_available)
{
	if (!state || !state->stream)
		return;
	format_frame(state, event);
	if (!state->seen_frame) {
		render(state);
		state->seen_frame = 1;
		state->printed_at = milliseconds;
		state->have_clock = clock_available;
		return;
	}
	if (!clock_available) {
		state->have_clock = 0;
		return;
	}
	if (!state->have_clock || milliseconds < state->printed_at) {
		state->have_clock = 1;
		state->printed_at = milliseconds;
		return;
	}
	if (milliseconds - state->printed_at < 250 ||
	    !strcmp(state->pending, state->emitted))
		return;
	render(state);
	state->printed_at = milliseconds;
}

void cli_progress_finish(cli_progress_state *state)
{
	if (!state || !state->stream)
		return;
	if (*state->pending && strcmp(state->pending, state->emitted))
		render(state);
	if (state->line_active) {
		fputc('\n', state->stream);
		fflush(state->stream);
		state->line_active = 0;
		state->line_length = 0;
	}
}

void cli_progress_clear(cli_progress_state *state)
{
	memset(state, 0, sizeof(*state));
}

int cli_progress_milliseconds(uint64_t *milliseconds)
{
#ifdef _WIN32
	*milliseconds = GetTickCount64();
#else
	struct timespec now;
	if (clock_gettime(CLOCK_MONOTONIC, &now))
		return 0;
	*milliseconds = (uint64_t)now.tv_sec * 1000 +
		(uint64_t)now.tv_nsec / 1000000;
#endif
	return 1;
}
