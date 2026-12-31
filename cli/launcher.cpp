#include "log.h"
#include "../launcher/internal.h"
#include "../src/internal.h"
#ifdef PUBLISHER_BUILD_GUI
#include "../gui/launcher.h"
#endif
#include "progress.h"
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#define LAUNCHER_COMMAND "launcher.exe"
#else
#define LAUNCHER_COMMAND "publisher-launcher"
#endif

struct launcher_options {
	pl_options install;
	pl_overlay_set overlays;
	const char **repositories;
	const char **selected_repositories;
	const char **indexes;
	size_t index_count;
	const char *selection;
	cli_progress_state display;
	int list;
	int json;
	int progress;
	int display_memory;
	bool discard;
};

static volatile sig_atomic_t interrupted;

static void interrupt_handler(int)
{
	interrupted = 1;
}

static void usage(void)
{
	fprintf(stdout,
		"Usage: " LAUNCHER_COMMAND " install SOURCE "
		"--install DIR [OPTIONS]\n"
		"       " LAUNCHER_COMMAND " repair SOURCE "
		"--install DIR [OPTIONS]\n"
		"       " LAUNCHER_COMMAND " install --index INDEX "
		"[--index INDEX ...]\n"
		"           (--channel NAME | --snapshot NAME) "
		"--install DIR [OPTIONS]\n"
		"       " LAUNCHER_COMMAND " repair --index INDEX "
		"[--index INDEX ...]\n"
		"           (--channel NAME | --snapshot NAME) "
		"--install DIR [OPTIONS]\n"
		"       " LAUNCHER_COMMAND " list INDEX [INDEX ...] [OPTIONS]\n"
		"       " LAUNCHER_COMMAND " discard-pending --install DIR\n"
		"       " LAUNCHER_COMMAND " --help | --version\n"
		"\n"
		"Install or update from a release snapshot or channel JSON "
		"document.\n"
		"Repair fully verifies installed payloads and restores "
		"damaged entries.\n"
		"Discard-pending drops a staged update before activation.\n"
		"SOURCE, INDEX and repository roots accept local paths or "
		"HTTP(S) URLs.\n"
		"\n"
		"Options\n"
		"  --install DIR           Local installation directory "
		"(required).\n"
		"  --index INDEX           Add an index to list or install.\n"
		"                          Repeat in command-line order.\n"
		"  --channel NAME          Select a channel from the indexes.\n"
		"  --snapshot NAME         Select a snapshot from the "
		"indexes.\n"
		"  --overlay-index INDEX   Subscribe to an overlay index "
		"(repeatable).\n"
		"  --overlay SOURCE        Append a channel or snapshot "
		"document.\n"
		"  --overlay-channel [N:]NAME   Append an indexed channel.\n"
		"  --overlay-snapshot [N:]NAME  Append an indexed snapshot.\n"
		"  --overlay-release-root ROOT  Set the preceding overlay's "
		"channel root.\n"
		"                          N counts overlay indexes from 1.\n"
		"                          Omit N: for unique aliases.\n"
		"                          Later overlays win. The first "
		"placement stays.\n"
		"                          Enabled overlays require live "
		"sources.\n"
		"  --file-repository ROOT  Root for file versions, payloads, "
		"and headers.\n"
		"                          Repeat in lookup order before "
		"index roots.\n"
		"  --release-root ROOT     Root containing snapshots/ for a "
		"channel.\n"
		"                          Defaults to ROOT for "
		"ROOT/channels/NAME.json.\n"
		"                          Required for a channel outside "
		"that layout.\n"
		"  --offline               Use the last installed release of "
		"an indexed channel.\n"
#ifdef PL_PIGGLE_RETENTION
		"  --no-view-recovery      Stop on a stale HOGG view marker "
		"instead of quarantining it.\n"
#endif
		"  --jobs N                Download and staging workers, "
		"1 to %d (default %d).\n"
		"                          Use 1 for serial operation.\n"
		"  --progress MODE         auto (default) shows progress "
		"when stderr is\n"
		"                          a terminal. Use always or never "
		"to override.\n"
		"  --json                  JSON result on stdout, diagnostics "
		"and enabled\n"
		"                          progress on stderr.\n"
		"  --                      End option parsing.\n"
		"  -h, --help              Show this help.\n"
		"  --version               Show the launcher version.\n"
		"\n"
		"Search selected channel roots before shared roots. Each "
		"group uses base\n"
		"then overlay indexes in subscription order. The first "
		"definition of a base\n"
		"alias wins. Qualify ambiguous overlay names using N:NAME.\n"
#ifdef PL_PIGGLE_RETENTION
		"Indexed channels without overlays support offline "
		"switching by default.\n"
#endif
		"The snapshot controls loose-file and HOGG placement. "
		"File roots may\n"
		"be omitted if the launcher can reuse all required data "
		"locally.\n"
		"Keep the DIR/.launcher directory for "
		"updates and retries.\n"
		"\n"
		"Example\n"
		"  " LAUNCHER_COMMAND " install releases/channels/live.json \\\n"
		"    --install ./game --file-repository "
		"https://example.org/i24\n"
		"\n"
		"Exit status\n"
		"  0  Success, help, or version output\n"
		"  1  Operational failure\n"
		"  2  Invalid command syntax\n"
		"130  Cancelled (Ctrl-C)\n",
		PL_MAX_JOBS, PL_DEFAULT_JOBS);
#ifdef PUBLISHER_BUILD_GUI
	fputs("\nDesktop interface: " LAUNCHER_COMMAND " (no arguments)\n",
		stdout);
#endif
}

static void json_text(FILE *stream, const char *value, size_t length)
{
	for (size_t i = 0; i < length; ++i) {
		unsigned char byte = (unsigned char)value[i];
		if (byte == '"' || byte == '\\')
			fprintf(stream, "\\%c", byte);
		else if (byte < 32)
			fprintf(stream, "\\u%04x", (unsigned int)byte);
		else
			fputc(byte, stream);
	}
}

static void json_string(FILE *stream, const char *value)
{
	if (!value) {
		fputs("null", stream);
		return;
	}
	fputc('"', stream);
	json_text(stream, value, strlen(value));
	fputc('"', stream);
}

struct display_path {
	const char *tail;
	size_t prefix_size;
	size_t tail_size;
};

static display_path location_parts(const char *location)
{
	const char *scheme = strstr(location, "://");
	if (!scheme)
		return {location, 0, strlen(location)};
	const char *authority = scheme + 3;
	const char *end = authority + strcspn(authority, "?#");
	const char *host = authority;
	for (const char *p = authority; p < end && *p != '/'; ++p)
		if (*p == '@')
			host = p + 1;
	return {host, (size_t)(authority - location), (size_t)(end - host)};
}

static char *display_location(const char *location)
{
	if (!location)
		return NULL;
	display_path parts = location_parts(location);
	size_t size = parts.prefix_size + parts.tail_size;
	char *safe = (char *)malloc(size + 1);
	if (!safe)
		return NULL;
	memcpy(safe, location, parts.prefix_size);
	memcpy(safe + parts.prefix_size, parts.tail, parts.tail_size);
	safe[size] = 0;
	return safe;
}

static void print_location(const char *location, int json)
{
	display_path parts = location_parts(location);
	if (json) {
		fputc('"', stdout);
		json_text(stdout, location, parts.prefix_size);
		json_text(stdout, parts.tail, parts.tail_size);
		fputc('"', stdout);
	} else {
		fwrite(location, 1, parts.prefix_size, stdout);
		fwrite(parts.tail, 1, parts.tail_size, stdout);
	}
}

static void print_entries(const char *group, const char *label,
	const pl_index_entry *entries, size_t count, int json)
{
	if (json)
		printf(",\"%s\":{", group);
	else
		puts(label);
	for (size_t i = 0; i < count; ++i) {
		if (json) {
			if (i)
				fputc(',', stdout);
			json_string(stdout, entries[i].name);
			fputc(':', stdout);
		} else {
			printf("  %s  ", entries[i].name);
		}
		const auto &entry = entries[i];
		bool scoped = entry.repository_count != 0;
		if (json && scoped)
			fputs("{\"source\":", stdout);
		print_location(entry.location, json);
		if (json && scoped)
			fputs(",\"file_repositories\":[", stdout);
		for (size_t j = 0; j < entry.repository_count; ++j) {
			if (json && j)
				fputc(',', stdout);
			if (!json)
				fputs("\n    ", stdout);
			print_location(entry.repositories[j], json);
		}
		if (json && scoped)
			fputs("]}", stdout);
		if (!json)
			fputc('\n', stdout);
	}
	if (json)
		fputc('}', stdout);
}

static void print_index(const pl_index *index, int json)
{
	if (json)
		fputs("{\"ok\":true,\"file_repositories\":[", stdout);
	else
		puts("File repositories");
	for (size_t i = 0; i < index->repository_count; ++i) {
		if (json) {
			if (i)
				fputc(',', stdout);
		} else {
			fputs("  ", stdout);
		}
		print_location(index->repositories[i], json);
		if (!json)
			fputc('\n', stdout);
	}
	if (json)
		fputc(']', stdout);
	print_entries("channels", "Channels", index->channels,
		index->channel_count, json);
	print_entries("snapshots", "Snapshots", index->snapshots,
		index->snapshot_count, json);
	if (json)
		puts("}");
}

static int diagnostic(launcher_options *options, publisher_status status,
	const publisher_error *error, int syntax)
{
	if (options)
		cli_progress_finish(&options->display);
	if (options && options->json) {
		fputs("{\"error\":", stderr);
		json_string(stderr, publisher_status_name(status));
		fputs(",\"message\":", stderr);
		json_string(stderr, error->message);
		fprintf(stderr, ",\"native_code\":%d,\"http_status\":%ld}\n",
			error->native_code, error->http_status);
	} else {
		fprintf(stderr, "publisher-launcher: %s: %s\n",
			publisher_status_name(status), error->message);
	}
	return syntax ? 2 : status == PUBLISHER_CANCELLED ? 130 : 1;
}

static int invalid(launcher_options *options, const char *message)
{
	publisher_error error{};
	error.status = PUBLISHER_INVALID;
	snprintf(error.message, sizeof(error.message), "%s", message);
	return diagnostic(options, PUBLISHER_INVALID, &error, 1);
}

static int matches(const char *argument, const char *option)
{
	size_t size = strlen(option);
	return !strncmp(argument, option, size) &&
		(!argument[size] || argument[size] == '=');
}

static int selector_option(const char *argument)
{
	return matches(argument, "--channel") ||
		matches(argument, "--snapshot");
}

static bool overlay_option(const char *argument)
{
	return matches(argument, "--overlay") ||
		matches(argument, "--overlay-index") ||
		matches(argument, "--overlay-channel") ||
		matches(argument, "--overlay-snapshot") ||
		matches(argument, "--overlay-release-root");
}

static bool add_overlay(pl_overlay_set *set, const char *argument,
	const char *value)
{
	if (matches(argument, "--overlay-index")) {
		set->indexes[set->index_count++] = (char *)value;
		return true;
	}
	if (matches(argument, "--overlay-release-root")) {
		if (!set->count)
			return false;
		auto &last = set->items[set->count - 1];
		if (last.release_root || last.kind == PL_SOURCE_SNAPSHOT)
			return false;
		last.release_root = value;
		return true;
	}
	auto &item = set->items[set->count++];
	if (matches(argument, "--overlay")) {
		item.source = value;
		return true;
	}
	item.kind = matches(argument, "--overlay-channel") ?
		PL_SOURCE_CHANNEL : PL_SOURCE_SNAPSHOT;
	const char *colon = strchr(value, ':');
	if (colon) {
		while (value < colon) {
			unsigned digit = (unsigned)(*value++ - '0');
			if (digit > 9 || item.index > (SIZE_MAX - digit) / 10)
				return false;
			item.index = item.index * 10 + digit;
		}
		if (!item.index)
			return false;
		value++;
	}
	if (!px_identifier(value))
		return false;
	strcpy(item.alias, value);
	return true;
}

static const char *value(int *index, int argc, char **argv)
{
	const char *argument = argv[*index];
	const char *equal = strchr(argument, '=');
	if (equal)
		return equal + 1;
	if (*index + 1 >= argc ||
	    ((selector_option(argument) || overlay_option(argument)) &&
	     argv[*index + 1][0] == '-'))
		return NULL;
	return argv[++*index];
}

static int valued_option(const char *argument)
{
	return matches(argument, "--install") ||
		matches(argument, "--file-repository") ||
		matches(argument, "--release-root") ||
		matches(argument, "--jobs") ||
		matches(argument, "--index") ||
		overlay_option(argument) ||
		selector_option(argument) ||
		matches(argument, "--progress");
}

static int json_requested(int argc, char **argv)
{
	for (int i = 1; i < argc; ++i) {
		if (!strcmp(argv[i], "--"))
			break;
		if (!strcmp(argv[i], "--json"))
			return 1;
		if (valued_option(argv[i]))
			value(&i, argc, argv);
	}
	return 0;
}

static int parse(int argc, char **argv, launcher_options *options)
{
	options->json = json_requested(argc, argv);
	options->progress = -1;
	options->repositories = (const char **)calloc((size_t)argc,
		sizeof(*options->repositories));
	options->indexes = (const char **)calloc((size_t)argc,
		sizeof(*options->indexes));
	auto &overlays = options->overlays;
	overlays.indexes = (char **)calloc((size_t)argc, sizeof(char *));
	overlays.items = (pl_overlay *)calloc((size_t)argc, sizeof(pl_overlay));
	if (!options->repositories || !options->indexes ||
	    !overlays.indexes || !overlays.items) {
		publisher_error error{};
		snprintf(error.message, sizeof(error.message),
			"Cannot allocate command arguments");
		return diagnostic(options, PUBLISHER_MEMORY, &error, 0);
	}
	const char *command = NULL;
	const char *location = NULL;
	int literal = 0;
	for (int i = 1; i < argc; ++i) {
		const char *argument = argv[i];
		if (!literal && !strcmp(argument, "--")) {
			literal = 1;
			continue;
		}
		if (!literal && (!strcmp(argument, "--help") ||
		    !strcmp(argument, "-h"))) {
			usage();
			return -1;
		}
		if (!literal && !strcmp(argument, "--version")) {
			puts("publisher-launcher " PUBLISHER_LAUNCHER_VERSION);
			return -1;
		}
		if (!literal && !strcmp(argument, "--json"))
			continue;
		if (!literal && !strcmp(argument, "--retain-channels")) {
			options->install.retain_channels = true;
			continue;
		}
		if (!literal && !strcmp(argument, "--offline")) {
			options->install.offline = true;
			continue;
		}
#ifdef PL_PIGGLE_RETENTION
		if (!literal && !strcmp(argument, "--no-view-recovery")) {
			options->install.disable_view_recovery = true;
			continue;
		}
#endif
		if (!literal && valued_option(argument)) {
			const char *item = value(&i, argc, argv);
			if (!item || !*item)
				return invalid(options,
					"Option requires a nonempty value");
			if (overlay_option(argument)) {
				if (!add_overlay(&overlays, argument, item))
					return invalid(options,
						"Invalid overlay selector "
						"or release root");
			} else if (matches(argument, "--file-repository")) {
				size_t count =
					options->install.repository_count;
				options->repositories[count] = item;
				++options->install.repository_count;
			} else if (matches(argument, "--install")) {
				if (options->install.install)
					return invalid(options,
						"Choose one installation "
						"directory");
				options->install.install = item;
			} else if (matches(argument, "--release-root")) {
				if (options->install.release_root)
					return invalid(options,
						"Choose one release root");
				options->install.release_root = item;
			} else if (matches(argument, "--jobs")) {
				size_t count = 0;
				for (const char *p = item; *p; ++p) {
					if (*p < '0' || *p > '9' ||
						count > PL_MAX_JOBS)
						return invalid(options,
							"Invalid --jobs value");
					count = count * 10 + (size_t)(*p - '0');
				}
				if (!count || count > PL_MAX_JOBS ||
					options->install.jobs)
					return invalid(options,
						"--jobs expects 1 to 16");
				options->install.jobs = count;
			} else if (matches(argument, "--index")) {
				options->indexes[options->index_count++] = item;
			} else if (selector_option(argument)) {
				if (options->selection)
					return invalid(options,
						"Choose one release entry");
				options->selection = item;
				options->install.source_kind =
					matches(argument, "--channel") ?
					PL_SOURCE_CHANNEL : PL_SOURCE_SNAPSHOT;
			} else if (!strcmp(item, "auto")) {
				options->progress = -1;
			} else if (!strcmp(item, "always")) {
				options->progress = 1;
			} else if (!strcmp(item, "never")) {
				options->progress = 0;
			} else {
				return invalid(options,
					"Invalid progress mode");
			}
			continue;
		}
		if (!literal && argument[0] == '-')
			return invalid(options, "Unknown option; use --help");
		if (!command) {
			command = argument;
		} else if (!strcmp(command, "list")) {
			if (!*argument)
				return invalid(options, "Empty index location");
			options->indexes[options->index_count++] = argument;
		} else if (!location) {
			location = argument;
		} else {
			return invalid(options, "Supply one location");
		}
	}
	if (overlays.count || overlays.index_count) {
		if (!command || (strcmp(command, "install") &&
		    strcmp(command, "repair")))
			return invalid(options,
				"Overlays require install or repair");
		if (overlays.count && options->install.offline)
			return invalid(options,
				"Overlays require live sources");
		for (size_t i = 0; i < overlays.count; ++i) {
			const auto &item = overlays.items[i];
			if (item.kind != PL_SOURCE_AUTO &&
			    (!overlays.index_count ||
			     item.index > overlays.index_count))
				return invalid(options,
					"Missing --overlay-index");
		}
		options->install.overlays = &overlays;
	}
	bool indexed_channel = options->index_count && options->selection &&
		options->install.source_kind == PL_SOURCE_CHANNEL;
	if ((options->install.retain_channels || options->install.offline) &&
	    !indexed_channel)
		return invalid(options,
			"Channel caching options require an indexed channel");
	if (options->install.offline)
		options->install.retain_channels = true;
	if (command && !strcmp(command, "list")) {
		if (!options->index_count ||
		    options->install.disable_view_recovery ||
		    options->selection || options->install.install ||
		    options->install.release_root ||
		    options->install.repository_count || options->install.jobs)
			return invalid(options, "Use list INDEX [INDEX ...] "
				"[--json] [--progress MODE]");
		options->list = 1;
		return 0;
	}
	if (!command || (strcmp(command, "install") &&
	    strcmp(command, "repair") && strcmp(command, "discard-pending")))
		return invalid(options, "Use --help for launcher commands");
	options->discard = !strcmp(command, "discard-pending");
	if (options->discard) {
		if (!options->install.install || location ||
		    options->install.disable_view_recovery ||
		    options->index_count || options->selection ||
		    options->install.repository_count ||
		    options->install.release_root || options->install.jobs)
			return invalid(options,
				"Use discard-pending --install DIR");
		return 0;
	}
	options->install.repair = !strcmp(command, "repair");
	if (options->index_count) {
		if (!options->selection || !options->install.install)
			return invalid(options, "Indexed install requires "
				"--channel NAME or --snapshot NAME and "
				"--install DIR");
		if (location)
			return invalid(options, "Indexed install uses its "
				"selected source");
		if (options->install.release_root &&
		    options->install.source_kind == PL_SOURCE_SNAPSHOT)
			return invalid(options, "--release-root requires a "
				"channel selection");
		return 0;
	}
	if (options->selection)
		return invalid(options, "--channel and --snapshot require "
			"--index");
	if (!location || !*location || !options->install.install)
		return invalid(options,
			"Install requires SOURCE and --install DIR");
	options->install.source = location;
	options->install.repositories = options->repositories;
	return 0;
}

static int progress(const publisher_progress *event, void *state)
{
	launcher_options *options = (launcher_options *)state;
	char *path = options->progress ? display_location(event->path) : NULL;
	if (options->progress && event->path && !path) {
		options->display_memory = 1;
		return 0;
	}
	publisher_progress display = *event;
	display.path = path;
	if (options->progress && options->json) {
		fputs("{\"progress\":{\"phase\":", stderr);
		json_string(stderr, event->phase ? event->phase : "working");
		fputs(",\"path\":", stderr);
		json_string(stderr, display.path);
		fprintf(stderr, ",\"completed\":%" PRIu64 ",\"total\":%" PRIu64
			"}}\n", event->completed, event->total);
	} else if (options->progress) {
		uint64_t milliseconds = 0;
		int available = cli_progress_milliseconds(&milliseconds);
		cli_progress_update(&options->display, &display, milliseconds,
			available);
	}
	free(path);
	return !interrupted;
}

static publisher_status select_source(launcher_options *options,
	const pl_index *index, publisher_error *error)
{
	int channel = options->install.source_kind == PL_SOURCE_CHANNEL;
	const pl_index_entry *entries = channel ?
		index->channels : index->snapshots;
	size_t count = channel ? index->channel_count : index->snapshot_count;
	for (size_t i = 0; i < count; ++i) {
		if (strcmp(options->selection, entries[i].name))
			continue;
		options->install.source = entries[i].location;
		options->install.shared_repository_count =
			index->repository_count;
		auto status = pl_index_repositories(index, &entries[i],
			options->repositories,
			options->install.repository_count,
			&options->selected_repositories,
			&options->install.repository_count, error);
		options->install.repositories = options->selected_repositories;
		return status;
	}
	error->status = PUBLISHER_NOT_FOUND;
	snprintf(error->message, sizeof(error->message),
		"Cannot find the requested %s in the supplied indexes",
		channel ? "channel" : "snapshot");
	return PUBLISHER_NOT_FOUND;
}

static publisher_status read_index_selection(launcher_options *options,
	pl_index *index, publisher_error *unavailable, publisher_error *error)
{
	if (!options->install.offline) {
		bool disconnected = false;
		auto status = pl_read_indexes(options->indexes,
			options->index_count, progress, options, index, error,
			options->install.retain_channels ? &disconnected :
			NULL);
		if (status == PUBLISHER_OK)
			return options->list ? status :
				select_source(options, index, error);
		if (!disconnected || options->overlays.count)
			return status;
		*unavailable = *error;
		options->install.offline = true;
	}
	options->install.source = options->selection;
	return PUBLISHER_OK;
}

static int run(int argc, char **argv)
{
	cli_start_launcher_log();
	if (argc == 1) {
#ifdef PUBLISHER_BUILD_GUI
#ifdef _WIN32
		DWORD process;
		if (GetConsoleProcessList(&process, 1) == 1)
			FreeConsole();
#endif
		return publisher_launcher_gui_run();
#else
		usage();
		return 0;
#endif
	}
	launcher_options options{};
	cli_log_output log_output = {[](void *state) {
		cli_progress_finish((cli_progress_state *)state);
	}, &options.display};
	cli_enable_logging(&log_output);
	int result = parse(argc, argv, &options);
	if (!result) {
		size_t width = 0;
		int terminal = cli_progress_terminal(stderr, &width);
		if (options.progress < 0)
			options.progress = terminal;
		if (options.progress && !options.json && !options.discard) {
			const char *location = options.index_count ?
				options.indexes[0] : options.install.source;
			char *target = display_location(location);
			if (!target) {
				publisher_error error{};
				error.status = PUBLISHER_MEMORY;
				snprintf(error.message, sizeof(error.message),
					"Cannot allocate progress display");
				free(options.indexes);
				free(options.repositories);
				free(options.overlays.indexes);
				free(options.overlays.items);
				cli_enable_logging();
				return diagnostic(&options, PUBLISHER_MEMORY,
					&error, 0);
			}
			const char *action = options.list ? "list" :
				options.install.repair ? "repair" : "install";
			cli_progress_configure(&options.display, stderr,
				action, target, 0, terminal, width);
			free(target);
		}
		options.install.progress = progress;
		options.install.state = &options;
		interrupted = 0;
		void (*previous)(int) = signal(SIGINT, interrupt_handler);
		publisher_error error{};
		pl_result installed{};
		pl_index index{};
		pl_channel_cache cache{};
		publisher_error unavailable{};
		publisher_status status = PUBLISHER_OK;
		if (options.index_count && options.selection &&
		    options.install.source_kind == PL_SOURCE_CHANNEL)
			status = pl_select_channel_cache(&options.install,
				options.indexes,
				options.index_count, options.selection,
				&cache, &error);
		if (status == PUBLISHER_OK && options.index_count)
			status = read_index_selection(&options, &index,
				&unavailable, &error);
		if (status == PUBLISHER_OK && !options.list)
			status = options.discard ?
				pl_discard_pending(&options.install, &error) :
				pl_install(&options.install, &installed,
					&error);
		if (status == PUBLISHER_NOT_FOUND && unavailable.status) {
			error = unavailable;
			status = error.status;
		}
		if (options.display_memory) {
			error = {};
			error.status = status = PUBLISHER_MEMORY;
			snprintf(error.message, sizeof(error.message),
				"Cannot allocate progress display");
		}
		if (previous != SIG_ERR)
			signal(SIGINT, previous);
		cli_progress_finish(&options.display);
		if (status != PUBLISHER_OK) {
			result = diagnostic(&options, status, &error, 0);
		} else if (options.discard) {
			puts(options.json ? "{\"ok\":true}" :
				"No pending update remains.");
		} else if (options.list) {
			print_index(&index, options.json);
		} else if (options.json) {
			fputs("{\"ok\":true,\"release\":", stdout);
			json_string(stdout, installed.release);
			printf(",\"files\":%zu,\"archives\":%zu%s}\n",
				installed.files, installed.archives,
				installed.cached ? ",\"cached\":true" : "");
		} else {
			printf("Installed %srelease %s: %zu files, "
				"%zu archives.\n",
				installed.cached ? "cached " : "",
				installed.release, installed.files,
				installed.archives);
		}
		pl_index_free(&index);
	}
	cli_progress_finish(&options.display);
	cli_progress_clear(&options.display);
	cli_enable_logging();
	free(options.indexes);
	free(options.repositories);
	free(options.selected_repositories);
	free(options.overlays.indexes);
	free(options.overlays.items);
	return result < 0 ? 0 : result;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **wide_arguments)
{
	char **arguments = (char **)calloc((size_t)argc + 1, sizeof(char *));
	if (!arguments)
		return 1;
	int result = 0;
	for (int i = 0; i < argc; ++i) {
		int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
			wide_arguments[i], -1, NULL, 0, NULL, NULL);
		if (!size) {
			result = invalid(NULL, "Invalid Unicode argument");
			break;
		}
		arguments[i] = (char *)malloc((size_t)size);
		if (!arguments[i]) {
			result = 1;
			break;
		}
		if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
		    wide_arguments[i], -1, arguments[i], size, NULL, NULL)) {
			result = invalid(NULL,
				"Cannot convert command arguments");
			break;
		}
	}
	if (!result)
		result = run(argc, arguments);
	for (int i = 0; i < argc; ++i)
		free(arguments[i]);
	free(arguments);
	return result;
}
#else
int main(int argc, char **argv)
{
	return run(argc, argv);
}
#endif
