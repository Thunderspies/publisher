#include "log.h"
#include <publisher/publisher.h>
#include <yyjson.h>
#include "progress.h"
#include "pack.h"
#include "../src/internal.h"
#include "../src/low_level.hpp"
#include "../src/pack_authoring.hpp"
#include "../src/workspace.h"
#ifdef PUBLISHER_BUILD_GUI
#include "../gui/main.h"
#endif
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

enum flags {
	BASE = 1, RELEASE = 2, CHANNEL = 4,
	ARCHIVE = 16, KIND = 32, RECIPE = 64, PREFIX = 128,
	ADJUST = 256, DRY = 512, ARGS = 1024, COMPRESSION = 2048,
	NO_ARGS = 4096, REPOSITORY = 8192, NO_CACHE = 16384,
	MANIFEST = 32768, AS_NAME = 65536, DISPLAY_FILE = 131072,
	CLEAR_DISPLAY = 262144, PACK_APPLY = 524288,
	PACK_SMALL = 1048576, PACK_TARGET = 2097152,
	EXPECTED_REVISION = 4194304, FORCE = 8388608, FALLBACK = 16777216,
	WIP = 33554432, OUTPUT = 67108864
};

struct options {
	const char *workspace;
	const char *tree;
	const char *repository;
	const char **providers;
	size_t fallback_count;
	const char *manifest;
	const char *output;
	const char *display_file;
	const char *expected_revision;
	const char *name;
	const char **positional;
	size_t count;
	const char **arguments;
	size_t argument_count;
	publisher_init_options init;
	publisher_select_options selection;
	publisher_header_recipe recipe;
	publisher_compression_policy compression;
	unsigned used;
	int json;
	int workspace_explicit;
	int progress;
	cli_progress_state *progress_display;
	uint64_t versions_checked;
	uint64_t external_references;
	uint64_t small_layer_bytes;
	uint64_t target_layer_bytes;
};

static void finish_progress(const options *o)
{
	if (o && o->progress_display)
		cli_progress_finish(o->progress_display);
}

static volatile sig_atomic_t interrupted;

static void interrupt_handler(int)
{
	interrupted = 1;
}

typedef void (*interrupt_action)(int);

static interrupt_action begin_operation(void)
{
	interrupted = 0;
	return signal(SIGINT, interrupt_handler);
}

static publisher_status end_operation(interrupt_action previous,
	publisher_status status, publisher_error *)
{
	if (previous != SIG_ERR)
		signal(SIGINT, previous);
	return status;
}

static void usage(FILE *stream)
{
	fputs("Usage: publisher [--tree TREE | --workspace PATH] [--json] "
		"COMMAND [OPTIONS]\n"
		"\n"
		"Store explicit asset files:\n"
		"  tree init TREE --repository FILE_ROOT\n"
		"  add FILE... [--no-cache] [--wip]  Store "
		"files immediately\n"
		"\n"
		"Compose releases in a separate workspace:\n"
		"  init PATH [--repository FILE_ROOT]\n"
		"  select NAME VERSION [--archive PATH] [--asset | --loose]\n"
		"  remove NAME... | selections | status\n"
		"  edit NAME [--force]  Open a published release as the draft\n"
		"      --force discards unpublished draft changes.\n"
		"  commit NAME [--dry-run]  Publish exact selections\n"
		"      Commit with the same name to publish edits.\n"
		"      Channels targeting that name see the revised snapshot.\n"
		"  show RELEASE | list | diff BEFORE AFTER\n"
		"  verify [RELEASE]  Verify available "
		"connected-repository output\n"
		"  repository list | add NAME PATH | use NAME\n"
		"  repository create NAME\n"
		"  repository rename OLD NEW | remove NAME\n"
		"  repository pack [CONNECTION] [--dry-run]\n"
		"  repository wip [CONNECTION]  List work in progress\n"
		"  repository promote VERSION [CONNECTION]\n"
		"  repository export-wip RELEASE [CONNECTION] --output DIR\n"
		"      Deploy DIR at wip/BUILD/ under the repository root.\n"
		"  repository retire VERSION [CONNECTION]\n"
		"  repository retired [CONNECTION]\n"
		"  repository restore VERSION [CONNECTION]\n"
		"  repository consolidate [CONNECTION] [--apply]\n"
		"      --small-layer-bytes N --target-layer-bytes N\n"
		"  repository expire [CONNECTION] [--apply]\n"
		"      --expected-revision REVISION checks the preview.\n"
		"  entrypoint [show]\n"
		"  entrypoint set NAME (--arg=VALUE... | --no-args)\n"
		"  entrypoint clear\n"
		"  channel revision NAME | remove NAME | list\n"
		"  channel set NAME RELEASE [--expected-revision REVISION]\n"
		"  channel display NAME (--file FILE | --clear)\n"
		"\n"
		"Add paths are relative to TREE, defaulting "
		"to the current directory.\n"
		"Only named regular files are processed; "
		"add never selects a release.\n"
		"Use --wip after packing a base. New WIP versions stay\n"
		"private until exported or promoted. Re-adding the same\n"
		"version preserves its status.\n"
		"SQL caching is default; --no-cache "
		"recomputes requested files.\n"
		"Add: --cached-header auto|none|full|prefix|u32le|u32be\n"
		"     --header-prefix-size N --header-adjustment N\n"
		"     --compression auto|never "
		"(automatic defaults each invocation)\n"
		"Init: --from RELEASE_ROOT (--release NAME | --channel NAME)\n"
		"      Import copies exact selections. For a local channel,\n"
		"      use --expected-revision from channel revision to guard\n"
		"      both import and subsequent channel set.\n"
		"Workspace defaults to the current directory. "
		"Its release output\n"
		"is PATH/releases; the initial file root "
		"defaults to PATH/files.\n"
		"Init names its active repository default. "
		"Adding a connection does not select it.\n"
		"Verify reports absent metadata as unverified references.\n"
		"\n"
		"Advanced direct repository operations (no workspace):\n"
		"  add SOURCE --repository FILE_ROOT [--as INSTALL_PATH]\n"
		"      Capture a version before choosing a destination.\n"
		"      Always recomputes; no tree, cache, or release changes.\n"
		"  show NAME VERSION --repository FILE_ROOT\n"
		"  verify NAME VERSION --repository FILE_ROOT "
		"[--fallback FILE_ROOT]...\n"
		"      Search each resource in order, falling back only "
		"on absence.\n"
		"      With fallbacks, provider 0 is the primary root.\n"
		"  show RELEASE --repository RELEASE_ROOT\n"
		"  commit NAME --manifest FILE --repository RELEASE_ROOT\n"
		"  channel revision NAME --repository RELEASE_ROOT\n"
		"  channel set NAME RELEASE --repository RELEASE_ROOT\n"
		"      [--expected-revision REVISION]\n"
		"  channel display NAME (--file FILE | --clear) "
		"--repository RELEASE_ROOT\n"
		"  channel list --repository RELEASE_ROOT\n"
		"      Display FILE contains the JSON display object.\n"
		"  pack seal --repository FILE_ROOT --output PACK_ROOT\n"
		"  pack compact --output PACK_ROOT [--apply]\n"
		"  pack expire --output PACK_ROOT [--apply]\n"
		"\n"
		"Release/channel/repository names: "
		"[a-z0-9][a-z0-9_-]{0,63}; "
		"no reserved device names.\n"
		"Global: --progress auto|always|never --json --help --version\n"
		"JSON: results on stdout, diagnostic records on stderr.\n",
		stream);
#ifdef PUBLISHER_BUILD_GUI
	fputs("\nDesktop interface: publisher --gui\n", stream);
#endif
}

static void print_error(const options *o, publisher_status status,
	const publisher_error *error);
static char *join_path(const char *root, const char *relative);
static void print_channels(const options *o,
	const publisher_channels *result);

static int invalid(const options *o, const char *message)
{
	publisher_error error{};
	error.status = PUBLISHER_INVALID;
	snprintf(error.message, sizeof(error.message), "%s", message);
	print_error(o, PUBLISHER_INVALID, &error);
	return 2;
}

static int matches(const char *argument, const char *name)
{
	size_t size = strlen(name);
	return !strncmp(argument, name, size) &&
		(!argument[size] || argument[size] == '=');
}

static const char *value(int *index, int argc, char **argv)
{
	const char *equal = strchr(argv[*index], '=');
	if (equal)
		return equal + 1;
	if (++*index >= argc)
		return nullptr;
	return argv[*index];
}

static int json_requested(int argc, char **argv)
{
	const char *valued[] = {"--workspace", "--tree", "--repository",
		"--output", "--manifest", "--file", "--from", "--release",
		"--channel", "--archive", "--fallback",
		"--as", "--arg", "--progress", "--compression",
		"--cached-header", "--header-prefix-size",
		"--header-adjustment", "--small-layer-bytes",
		"--target-layer-bytes", "--expected-revision"};
	for (int i = 1; i < argc; ++i) {
		const char *argument = argv[i];
		if (!strcmp(argument, "--"))
			break;
		if (!strcmp(argument, "--json"))
			return 1;
		for (size_t n = 0; n < sizeof(valued) / sizeof(*valued); ++n) {
			if (!matches(argument, valued[n]))
				continue;
			value(&i, argc, argv);
			break;
		}
	}
	return 0;
}

static inline const char **option_target(const char *argument, options *o,
	unsigned *flag)
{
	*flag = 0;
	if (matches(argument, "--workspace")) {
		o->workspace_explicit = 1;
		return &o->workspace;
	}
	if (matches(argument, "--tree"))
		return &o->tree;
	if (matches(argument, "--repository")) {
		*flag = REPOSITORY;
		return &o->repository;
	}
	if (matches(argument, "--manifest")) {
		*flag = MANIFEST;
		return &o->manifest;
	}
	if (matches(argument, "--file")) {
		*flag = DISPLAY_FILE;
		return &o->display_file;
	}
	if (matches(argument, "--as")) {
		*flag = AS_NAME;
		return &o->name;
	}
	if (matches(argument, "--from")) {
		*flag = BASE;
		return &o->init.release_repository;
	}
	if (matches(argument, "--release")) {
		*flag = RELEASE;
		return &o->init.release;
	}
	if (matches(argument, "--channel")) {
		*flag = CHANNEL;
		return &o->init.channel;
	}
	if (matches(argument, "--archive")) {
		*flag = ARCHIVE;
		return &o->selection.archive;
	}
	if (matches(argument, "--output")) {
		*flag = OUTPUT;
		return &o->output;
	}
	if (matches(argument, "--expected-revision")) {
		*flag = EXPECTED_REVISION;
		return &o->expected_revision;
	}
	return nullptr;
}

static inline int parse_progress(const char *mode, options *o)
{
	if (!mode)
		return invalid(o, "--progress requires a mode");
	if (!strcmp(mode, "auto"))
		o->progress = -1;
	else if (!strcmp(mode, "always"))
		o->progress = 1;
	else if (!strcmp(mode, "never"))
		o->progress = 0;
	else
		return invalid(o, "invalid progress mode");
	return 0;
}

static inline int parse_compression(const char *policy, options *o)
{
	if (!policy || !*policy)
		return invalid(o, "--compression requires a policy");
	o->used |= COMPRESSION;
	if (!strcmp(policy, "auto"))
		o->compression = PUBLISHER_COMPRESSION_AUTO;
	else if (!strcmp(policy, "never"))
		o->compression = PUBLISHER_COMPRESSION_NEVER;
	else
		return invalid(o, "invalid compression policy");
	return 0;
}

static inline int parse_header_recipe(const char *recipe, options *o)
{
	if (!recipe)
		return invalid(o, "missing header recipe");
	o->used |= RECIPE;
	if (!strcmp(recipe, "auto"))
		o->recipe.mode = PUBLISHER_HEADER_AUTO;
	else if (!strcmp(recipe, "none"))
		o->recipe.mode = PUBLISHER_HEADER_NONE;
	else if (!strcmp(recipe, "full"))
		o->recipe.mode = PUBLISHER_HEADER_FULL;
	else if (!strcmp(recipe, "prefix"))
		o->recipe.mode = PUBLISHER_HEADER_PREFIX;
	else if (!strcmp(recipe, "u32le"))
		o->recipe.mode = PUBLISHER_HEADER_U32LE;
	else if (!strcmp(recipe, "u32be"))
		o->recipe.mode = PUBLISHER_HEADER_U32BE;
	else
		return invalid(o, "unknown header recipe");
	return 0;
}

static inline int parse_header_parameter(const char *parameter, int prefix,
	options *o)
{
	if (!parameter || !*parameter || (prefix && *parameter == '-'))
		return invalid(o, "invalid header parameter");
	char *end = nullptr;
	errno = 0;
	if (prefix)
		o->recipe.prefix_size = strtoull(parameter, &end, 10);
	else
		o->recipe.adjustment = strtoll(parameter, &end, 10);
	if (errno || !end || *end)
		return invalid(o, "invalid header parameter");
	o->used |= prefix ? PREFIX : ADJUST;
	return 0;
}

static inline int parse_value_option(int *index, int argc, char **argv,
	options *o)
{
	const char *argument = argv[*index];
	if (matches(argument, "--arg")) {
		const char *item = value(index, argc, argv);
		if (!item)
			return invalid(o, "--arg requires a value");
		o->arguments[o->argument_count++] = item;
		o->used |= ARGS;
		return 0;
	}
	if (matches(argument, "--fallback")) {
		const char *root = value(index, argc, argv);
		if (!root || !*root)
			return invalid(o, "--fallback requires a file root");
		o->providers[++o->fallback_count] = root;
		o->used |= FALLBACK;
		return 0;
	}
	if (matches(argument, "--progress"))
		return parse_progress(value(index, argc, argv), o);
	if (matches(argument, "--compression")) {
		if (o->used & COMPRESSION)
			return invalid(o, "choose one compression policy");
		return parse_compression(value(index, argc, argv), o);
	}
	if (matches(argument, "--cached-header"))
		return parse_header_recipe(value(index, argc, argv), o);
	if (matches(argument, "--header-prefix-size") ||
		matches(argument, "--header-adjustment"))
		return parse_header_parameter(value(index, argc, argv),
			matches(argument, "--header-prefix-size"), o);
	int small_limit = matches(argument, "--small-layer-bytes");
	if (small_limit || matches(argument, "--target-layer-bytes")) {
		unsigned flag = small_limit ? PACK_SMALL : PACK_TARGET;
		const char *number = value(index, argc, argv);
		if (o->used & flag || !number || *number < '0' || *number > '9')
			return invalid(o, "invalid layer size");
		char *end = nullptr;
		errno = 0;
		uint64_t bytes = strtoull(number, &end, 10);
		if (errno || *end || !bytes)
			return invalid(o, "invalid layer size");
		(small_limit ? o->small_layer_bytes : o->target_layer_bytes) =
			bytes;
		o->used |= flag;
		return 0;
	}
	return invalid(o, "unknown option");
}

static inline int parse_argument(int *index, int argc, char **argv, options *o)
{
	const char *argument = argv[*index];
	if (!strcmp(argument, "--help") || !strcmp(argument, "-h")) {
		usage(stdout);
		return -1;
	}
	if (!strcmp(argument, "--version")) {
		puts("publisher " PUBLISHER_CLI_VERSION);
		return -1;
	}
	if (!strcmp(argument, "--json")) {
		o->json = 1;
		return 0;
	}
	if (!strcmp(argument, "--dry-run")) {
		o->used |= DRY;
		return 0;
	}
	if (!strcmp(argument, "--force")) {
		o->used |= FORCE;
		return 0;
	}
	if (!strcmp(argument, "--apply")) {
		o->used |= PACK_APPLY;
		return 0;
	}
	if (!strcmp(argument, "--no-args")) {
		o->used |= NO_ARGS;
		return 0;
	}
	if (!strcmp(argument, "--wip")) {
		o->used |= WIP;
		return 0;
	}
	if (!strcmp(argument, "--no-cache")) {
		o->used |= NO_CACHE;
		return 0;
	}
	if (!strcmp(argument, "--clear")) {
		if (o->used & CLEAR_DISPLAY)
			return invalid(o, "--clear may only be used once");
		o->used |= CLEAR_DISPLAY;
		return 0;
	}
	if (!strcmp(argument, "--asset") || !strcmp(argument, "--loose")) {
		if (o->used & KIND)
			return invalid(o, "choose one file kind");
		o->used |= KIND;
		o->selection.kind = !strcmp(argument, "--asset") ?
			PUBLISHER_ASSET : PUBLISHER_LOOSE;
		return 0;
	}
	if (*argument != '-') {
		o->positional[o->count++] = argument;
		return 0;
	}
	unsigned flag;
	const char **target = option_target(argument, o, &flag);
	if (!target)
		return parse_value_option(index, argc, argv, o);
	if (flag == AS_NAME && (o->used & AS_NAME))
		return invalid(o, "choose one destination name");
	if (flag == DISPLAY_FILE && (o->used & DISPLAY_FILE))
		return invalid(o, "choose one display file");
	if (flag == EXPECTED_REVISION && (o->used & EXPECTED_REVISION))
		return invalid(o, "choose one preview revision");
	*target = value(index, argc, argv);
	if (!*target || !**target)
		return invalid(o, "option requires a value");
	o->used |= flag;
	return 0;
}

static int parse(int argc, char **argv, options *o)
{
	o->workspace = ".";
	o->progress = -1;
	o->json = json_requested(argc, argv);
	o->positional = (const char **)calloc((size_t)argc, sizeof(char *));
	o->arguments = (const char **)calloc((size_t)argc, sizeof(char *));
	o->providers = (const char **)calloc((size_t)argc, sizeof(char *));
	if (!o->positional || !o->arguments || !o->providers) {
		publisher_error error{};
		error.status = PUBLISHER_MEMORY;
		snprintf(error.message, sizeof(error.message),
			"Cannot allocate command arguments");
		print_error(o, PUBLISHER_MEMORY, &error);
		return 1;
	}
	for (int i = 1; i < argc; ++i) {
		if (!strcmp(argv[i], "--")) {
			while (++i < argc)
				o->positional[o->count++] = argv[i];
			break;
		}
		int result = parse_argument(&i, argc, argv, o);
		if (result)
			return result;
	}
	return 0;
}

static void json_string(FILE *stream, const char *value)
{
	if (!value) {
		fputs("null", stream);
		return;
	}
	fputc('"', stream);
	for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
		if (*p == '"' || *p == '\\')
			fprintf(stream, "\\%c", *p);
		else if (*p < 32)
			fprintf(stream, "\\u%04x", *p);
		else
			fputc(*p, stream);
	}
	fputc('"', stream);
}

static void print_error(const options *o, publisher_status status,
	const publisher_error *error)
{
	finish_progress(o);
	if (o && o->json) {
		fputs("{\"error\":", stderr);
		json_string(stderr, publisher_status_name(status));
		fputs(",\"message\":", stderr);
		json_string(stderr, error->message);
		fprintf(stderr, ",\"native_code\":%d,\"http_status\":%ld}\n",
			error->native_code, error->http_status);
	} else {
		fprintf(stderr, "publisher: %s: %s\n",
			publisher_status_name(status), error->message);
	}
}

static int operation_error(const options *o, publisher_status status,
	const publisher_error *error)
{
	print_error(o, status, error);
	return status == PUBLISHER_CANCELLED ? 130 : 1;
}

static int progress(const publisher_progress *p, void *state)
{
	options *o = (options *)state;
	if (p->phase && !strcmp(p->phase, "verify-local"))
		o->versions_checked = p->completed;
	if (p->phase && !strcmp(p->phase, "verify-external"))
		o->external_references = p->completed;
	if (o->progress && !o->json) {
		uint64_t milliseconds = 0;
		int available = cli_progress_milliseconds(&milliseconds);
		cli_progress_update(o->progress_display, p,
			milliseconds, available);
	}
	if (o->progress && o->json) {
		const char *phase = p->phase ? p->phase : "working";
		fputs("{\"progress\":{\"phase\":", stderr);
		json_string(stderr, phase);
		fputs(",\"path\":", stderr);
		json_string(stderr, p->path);
		fprintf(stderr, ",\"completed\":%" PRIu64
			",\"total\":%" PRIu64 "}}\n",
			p->completed, p->total);
	}
	return !interrupted;
}

static void success(const options *o)
{
	finish_progress(o);
	if (o->json)
		puts("{\"ok\":true}");
}

enum launch_action {
	LAUNCH_SHOW,
	LAUNCH_SET,
	LAUNCH_CLEAR
};

static void launch_settings(const options *o, const char *name,
	const char *const *arguments, size_t count, launch_action action)
{
	finish_progress(o);
	if (o->json) {
		fputs("{\"ok\":true,\"entrypoint\":", stdout);
		json_string(stdout, name);
		fputs(",\"run_arguments\":[", stdout);
	} else if (name) {
		if (action == LAUNCH_SHOW)
			printf("Current entrypoint %s; arguments: [", name);
		else
			printf("Entrypoint %s; arguments replaced: [", name);
	} else {
		puts(action == LAUNCH_CLEAR ?
			"Launch settings cleared: "
			"entrypoint null, arguments []." :
			"No entrypoint configured; arguments: [].");
		return;
	}
	for (size_t i = 0; i < count; ++i) {
		if (i)
			fputc(',', stdout);
		json_string(stdout, arguments[i]);
	}
	fputs(o->json ? "]}\n" : "]\n", stdout);
}

static publisher_status show_entrypoint(const options *o,
	publisher_workspace *workspace, publisher_error *error)
{
	publisher_launch_settings *settings = nullptr;
	publisher_status status = publisher_workspace_launch_settings(workspace,
		&settings, error);
	if (status == PUBLISHER_OK) {
		const publisher_launch_info *info =
			publisher_launch_settings_info(settings);
		launch_settings(o, info->entrypoint, info->run_arguments,
			info->run_argument_count, LAUNCH_SHOW);
	}
	publisher_launch_settings_free(&settings);
	return status;
}

static publisher_status set_entrypoint(const options *o,
	publisher_workspace *workspace, publisher_error *error)
{
	publisher_buffer *name = nullptr;
	publisher_status status = publisher_normalize_name(o->positional[2],
		&name, error);
	const char *canonical = (const char *)publisher_buffer_data(name);
	if (status == PUBLISHER_OK)
		status = publisher_workspace_entrypoint(workspace, canonical,
			o->arguments, o->argument_count, error);
	if (status == PUBLISHER_OK)
		launch_settings(o, canonical, o->arguments, o->argument_count,
			LAUNCH_SET);
	publisher_buffer_free(&name);
	return status;
}

static void error_hint(publisher_error *error, const char *hint)
{
	size_t used = strlen(error->message);
	size_t maximum = sizeof(error->message) - strlen(hint) - 2;
	if (used > maximum)
		used = maximum;
	while (used &&
		((unsigned char)error->message[used] & 0xc0) == 0x80)
		--used;
	snprintf(error->message + used, sizeof(error->message) - used,
		" %s", hint);
}

static void missing_release_hint(const options *o, const char *name,
	publisher_error *error)
{
	char *root = join_path(o->workspace, "releases");
	if (!root)
		return;
	publisher_release *release = nullptr;
	publisher_error probe{};
	publisher_status status = publisher_read_release(root, name,
		nullptr, nullptr, &release, &probe);
	if (status == PUBLISHER_NOT_FOUND)
		error_hint(error, "No local published release was found. "
			"Imports copy selections; use selections to inspect, "
			"or commit a new local release before show/verify.");
	publisher_release_free(&release);
	free(root);
}

static void verified(const options *o, const char *release)
{
	finish_progress(o);
	if (o->json) {
		fputs("{\"ok\":true,\"scope\":", stdout);
		json_string(stdout,
			release ? "release-local" : "selection-local");
		if (release) {
			fputs(",\"release\":", stdout);
			json_string(stdout, release);
		}
		printf(",\"versions_checked\":%" PRIu64
			",\"external_references\":%" PRIu64 "}\n",
			o->versions_checked, o->external_references);
	} else if (release) {
		printf("Checked available output for %s: %" PRIu64
			" local versions; %" PRIu64
			" external references were not checked.\n", release,
			o->versions_checked, o->external_references);
	} else {
		printf("Checked draft output: %" PRIu64 " local versions; "
			"%" PRIu64 " external references were not checked.\n",
			o->versions_checked, o->external_references);
	}
}

static const char *change_name(publisher_change_kind kind)
{
	const char *names[] = {"added", "modified", "removed"};
	return names[(unsigned)kind < 3 ? kind : 0];
}

static void print_changes(const options *o, const publisher_changes *result)
{
	finish_progress(o);
	size_t count = publisher_changes_count(result);
	const publisher_change *items = publisher_changes_data(result);
	if (o->json)
		fputc('[', stdout);
	else if (!count)
		puts("Clean selection.");
	for (size_t i = 0; i < count; ++i) {
		if (!o->json) {
			printf("%s\t%s\n", change_name(items[i].kind),
				items[i].name);
			continue;
		}
		if (i)
			fputc(',', stdout);
		fputs("{\"name\":", stdout);
		json_string(stdout, items[i].name);
		fputs(",\"kind\":", stdout);
		json_string(stdout, change_name(items[i].kind));
		fputs(",\"before_version\":", stdout);
		json_string(stdout, items[i].before_version);
		fputs(",\"after_version\":", stdout);
		json_string(stdout, items[i].after_version);
		fputc('}', stdout);
	}
	if (o->json)
		puts("]");
}

static void print_strings(const options *o, const publisher_strings *result)
{
	finish_progress(o);
	size_t count = publisher_strings_count(result);
	const char *const *items = publisher_strings_data(result);
	if (o->json)
		fputc('[', stdout);
	for (size_t i = 0; i < count; ++i) {
		if (!o->json)
			puts(items[i]);
		else {
			if (i)
				fputc(',', stdout);
			json_string(stdout, items[i]);
		}
	}
	if (o->json)
		puts("]");
}

static void print_selections(const options *o,
	const publisher_selections *result)
{
	finish_progress(o);
	size_t count = publisher_selections_count(result);
	const publisher_selection *items = publisher_selections_data(result);
	if (o->json)
		fputc('[', stdout);
	for (size_t i = 0; i < count; ++i) {
		if (!o->json) {
			printf("%s\t%s\t%s\n", items[i].name,
				items[i].version,
				items[i].archive ? items[i].archive : "loose");
			continue;
		}
		if (i)
			fputc(',', stdout);
		fputs("{\"name\":", stdout);
		json_string(stdout, items[i].name);
		fputs(",\"version\":", stdout);
		json_string(stdout, items[i].version);
		fputs(",\"kind\":", stdout);
		json_string(stdout, items[i].kind == PUBLISHER_LOOSE ?
			"loose" : "asset");
		fputs(",\"archive\":", stdout);
		json_string(stdout, items[i].archive);
		fputc('}', stdout);
	}
	if (o->json)
		puts("]");
}

static void print_ingestions(const options *o,
	const publisher_ingestion *items, size_t count)
{
	finish_progress(o);
	if (o->json)
		fputc('[', stdout);
	for (size_t i = 0; i < count; ++i) {
		if (!o->json) {
			printf("%s %s\n  %s\n", items[i].cached ?
				"Unchanged" : "Stored", items[i].name,
				items[i].version);
			continue;
		}
		if (i)
			fputc(',', stdout);
		fputs("{\"source\":", stdout);
		json_string(stdout, items[i].source);
		fputs(",\"name\":", stdout);
		json_string(stdout, items[i].name);
		fputs(",\"version\":", stdout);
		json_string(stdout, items[i].version);
		fprintf(stdout, ",\"cached\":%s}",
			items[i].cached ? "true" : "false");
	}
	if (o->json)
		puts("]");
	else
		puts("Release selections are unchanged; "
			"use select NAME VERSION in a release workspace.");
}

static char *join_path(const char *left, const char *right)
{
	size_t a = strlen(left);
	size_t b = strlen(right);
	char *path = (char *)malloc(a + b + 2);
	if (path) {
		memcpy(path, left, a);
		path[a] = '/';
		memcpy(path + a + 1, right, b + 1);
	}
	return path;
}

static publisher_status print_release(const publisher_release *release,
	int pretty, publisher_error *error)
{
	publisher_buffer *buffer = nullptr;
	publisher_status status = publisher_release_encode(
		publisher_release_info_get(release), &buffer, error);
	yyjson_doc *document = nullptr;
	char *formatted = nullptr;
	size_t size = 0;
	if (status == PUBLISHER_OK && pretty) {
		document = yyjson_read(
			(const char *)publisher_buffer_data(buffer),
			publisher_buffer_size(buffer), 0);
		if (document)
			formatted = yyjson_write(document,
				YYJSON_WRITE_PRETTY_TWO_SPACES |
					YYJSON_WRITE_NEWLINE_AT_END,
				&size);
		if (!formatted) {
			status = PUBLISHER_MEMORY;
			if (error) {
				*error = {};
				error->status = status;
				snprintf(error->message, sizeof(error->message),
					"Cannot format the release manifest");
			}
		}
	}
	int output_error = 0;
#ifdef _WIN32
	int previous_mode = -1;
	if (status == PUBLISHER_OK && !pretty) {
		if (fflush(stdout))
			output_error = errno ? errno : EIO;
		else {
			previous_mode = _setmode(_fileno(stdout), _O_BINARY);
			if (previous_mode == -1)
				output_error = errno ? errno : EIO;
		}
	}
#endif
	if (status == PUBLISHER_OK && !output_error) {
		const void *bytes = pretty ? formatted
			: publisher_buffer_data(buffer);
		size_t length = pretty ? size : publisher_buffer_size(buffer);
		if (fwrite(bytes, 1, length, stdout) != length)
			output_error = errno ? errno : EIO;
		if (fflush(stdout) && !output_error)
			output_error = errno ? errno : EIO;
	}
#ifdef _WIN32
	if (previous_mode != -1 &&
	    _setmode(_fileno(stdout), previous_mode) == -1 && !output_error)
		output_error = errno ? errno : EIO;
#endif
	if (status == PUBLISHER_OK && output_error) {
		status = PUBLISHER_IO;
		if (error) {
			*error = {};
			error->status = status;
			error->native_code = output_error;
			snprintf(error->message, sizeof(error->message),
				"Cannot write the release manifest to stdout");
		}
	}
	free(formatted);
	yyjson_doc_free(document);
	publisher_buffer_free(&buffer);
	return status;
}

static int allowed(const options *o, unsigned flags, size_t minimum,
	size_t maximum)
{
	return !(o->used & ~flags) && o->count >= minimum &&
		o->count <= maximum;
}

static int header_parameters_valid(const options *o)
{
	return !(((o->used & PREFIX) && (!(o->used & RECIPE) ||
		o->recipe.mode != PUBLISHER_HEADER_PREFIX)) ||
		((o->used & ADJUST) && (!(o->used & RECIPE) ||
		(o->recipe.mode != PUBLISHER_HEADER_U32LE &&
		o->recipe.mode != PUBLISHER_HEADER_U32BE))) ||
		((o->used & RECIPE) &&
		o->recipe.mode == PUBLISHER_HEADER_PREFIX &&
		!(o->used & PREFIX)));
}

static int validate_entrypoint(const options *o)
{
	if (strcmp(o->positional[0], "entrypoint"))
		return 0;
	if (o->count == 1 || !strcmp(o->positional[1], "show")) {
		if (!allowed(o, 0, 1, 2))
			return invalid(o, "entrypoint show takes no arguments; "
				"use entrypoint set NAME --arg=VALUE... "
				"or --no-args to replace launch settings");
		return 0;
	}
	if (!strcmp(o->positional[1], "clear")) {
		if (!allowed(o, 0, 2, 2))
			return invalid(o,
				"entrypoint clear takes no arguments");
		return 0;
	}
	if (!strcmp(o->positional[1], "set")) {
		if (!allowed(o, ARGS | NO_ARGS, 3, 3))
			return invalid(o, "entrypoint set requires NAME and "
				"--arg=VALUE... or --no-args");
		if (o->argument_count && (o->used & NO_ARGS))
			return invalid(o, "choose --arg=VALUE... or --no-args, "
				"not both");
		if (!o->argument_count && !(o->used & NO_ARGS))
			return invalid(o, "entrypoint set requires "
				"--arg=VALUE... or explicit --no-args");
		return 0;
	}
	return invalid(o, "entrypoint NAME was removed; "
		"use entrypoint show to inspect, or entrypoint set NAME "
		"with --arg=VALUE... or --no-args to replace launch settings");
}

static publisher_status command_failure(publisher_error *error,
	publisher_status status, const char *message, int native_code = 0)
{
	*error = {};
	error->status = status;
	error->native_code = native_code;
	snprintf(error->message, sizeof(error->message), "%s", message);
	return status;
}

static publisher_status print_version(const options *o,
	const publisher_version *version, int stored, publisher_error *error)
{
	const publisher_file_info *info = publisher_version_info(version);
	publisher_buffer *buffer = nullptr;
	publisher_status status =
		px_version_serialize(version, &buffer, error);
	yyjson_doc *document = nullptr;
	char *formatted = nullptr;
	size_t size = 0;
	if (status == PUBLISHER_OK && !o->json) {
		document = yyjson_read(
			(const char *)publisher_buffer_data(buffer),
			publisher_buffer_size(buffer), 0);
		if (document)
			formatted = yyjson_write(document,
				YYJSON_WRITE_PRETTY_TWO_SPACES |
					YYJSON_WRITE_NEWLINE_AT_END,
				&size);
		if (!formatted)
			status = command_failure(error, PUBLISHER_MEMORY,
				"Cannot format file metadata");
	}
	finish_progress(o);
	if (status == PUBLISHER_OK && o->json) {
		fputs("{\"ok\":true,\"name\":", stdout);
		json_string(stdout, info->name);
		fputs(",\"version\":", stdout);
		json_string(stdout, info->version);
		fputs(",\"metadata\":", stdout);
		size_t length = publisher_buffer_size(buffer);
		const char *bytes = (const char *)publisher_buffer_data(buffer);
		if (length && bytes[length - 1] == '\n')
			--length;
		if (fwrite(bytes, 1, length, stdout) != length)
			status = command_failure(error, PUBLISHER_IO,
				"Cannot write file metadata to stdout", errno);
		fputs("}\n", stdout);
	} else if (status == PUBLISHER_OK) {
		printf("%s %s %s.\n", stored ? "Stored" : "File",
			info->name, info->version);
		if (fwrite(formatted, 1, size, stdout) != size)
			status = command_failure(error, PUBLISHER_IO,
				"Cannot write file metadata to stdout", errno);
	}
	if (status == PUBLISHER_OK && (fflush(stdout) || ferror(stdout)))
		status = command_failure(error, PUBLISHER_IO,
			"Cannot write file metadata to stdout", errno);
	free(formatted);
	yyjson_doc_free(document);
	publisher_buffer_free(&buffer);
	return status;
}

static FILE *open_json_file(const char *path)
{
#ifdef _WIN32
	int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path,
		-1, nullptr, 0);
	if (!count) {
		errno = EINVAL;
		return nullptr;
	}
	wchar_t *wide = (wchar_t *)malloc((size_t)count * sizeof(*wide));
	if (!wide) {
		errno = ENOMEM;
		return nullptr;
	}
	if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
	    wide, count)) {
		free(wide);
		errno = EINVAL;
		return nullptr;
	}
	DWORD required = GetFullPathNameW(wide, 0, nullptr, nullptr);
	wchar_t *absolute = required
		? (wchar_t *)malloc((size_t)required * sizeof(*absolute))
		: nullptr;
	if (!absolute) {
		free(wide);
		errno = required ? ENOMEM : EINVAL;
		return nullptr;
	}
	DWORD written = GetFullPathNameW(wide, required, absolute, nullptr);
	free(wide);
	if (!written || written >= required) {
		free(absolute);
		errno = EINVAL;
		return nullptr;
	}
	for (DWORD i = 0; i < written; ++i)
		if (absolute[i] == L'/')
			absolute[i] = L'\\';
	const wchar_t *prefix = L"\\\\?\\";
	const wchar_t *suffix = absolute;
	if (!wcsncmp(absolute, prefix, 4))
		prefix = L"";
	else if (absolute[0] == L'\\' && absolute[1] == L'\\') {
		prefix = L"\\\\?\\UNC\\";
		suffix += 2;
	}
	size_t prefix_size = wcslen(prefix), suffix_size = wcslen(suffix);
	wchar_t *qualified = (wchar_t *)malloc(
		(prefix_size + suffix_size + 1) * sizeof(*qualified));
	if (!qualified) {
		free(absolute);
		errno = ENOMEM;
		return nullptr;
	}
	wmemcpy(qualified, prefix, prefix_size);
	wmemcpy(qualified + prefix_size, suffix, suffix_size + 1);
	FILE *file = _wfopen(qualified, L"rb");
	free(qualified);
	free(absolute);
	return file;
#else
	return fopen(path, "rb");
#endif
}

static publisher_status json_file_error(publisher_error *error,
	publisher_status status, const char *operation, const char *subject,
	int native_code)
{
	char message[96];
	snprintf(message, sizeof(message), "Cannot %s %s", operation, subject);
	return command_failure(error, status, message, native_code);
}

static publisher_status read_json_file(const char *path, size_t limit,
	const char *subject, char **out, size_t *out_size, publisher_error *error)
{
	*out = nullptr;
	*out_size = 0;
	FILE *file = open_json_file(path);
	if (!file)
		return json_file_error(error,
			errno == ENOENT ? PUBLISHER_NOT_FOUND : PUBLISHER_IO,
			"open", subject, errno);
	char *bytes = nullptr;
	size_t size = 0, capacity = 0;
	char chunk[65536];
	publisher_status status = PUBLISHER_OK;
	for (;;) {
		if (interrupted) {
			status = command_failure(error, PUBLISHER_CANCELLED,
				"Operation cancelled");
			break;
		}
		size_t length = fread(chunk, 1, sizeof(chunk), file);
		if (length > limit - size) {
			char message[96];
			snprintf(message, sizeof(message),
				"JSON input exceeds the %zu MiB size limit",
				limit / (1024u * 1024u));
			status = command_failure(error, PUBLISHER_INVALID,
				message);
			break;
		}
		if (length && size + length > capacity) {
			size_t next = capacity ? capacity : sizeof(chunk);
			while (next < size + length)
				next *= 2;
			char *grown = (char *)realloc(bytes, next);
			if (!grown) {
				status = json_file_error(error, PUBLISHER_MEMORY,
					"allocate", subject, 0);
				break;
			}
			bytes = grown;
			capacity = next;
		}
		if (length)
			memcpy(bytes + size, chunk, length);
		size += length;
		if (length < sizeof(chunk)) {
			if (ferror(file))
				status = json_file_error(error, PUBLISHER_IO,
					"read", subject, errno);
			break;
		}
	}
	if (fclose(file) && status == PUBLISHER_OK)
		status = json_file_error(error, PUBLISHER_IO, "close",
			subject, errno);
	if (status != PUBLISHER_OK) {
		free(bytes);
		return status;
	}
	*out = bytes;
	*out_size = size;
	return PUBLISHER_OK;
}

static publisher_status read_manifest(const char *path,
	publisher_release **out, publisher_error *error)
{
	*out = nullptr;
	char *bytes = nullptr;
	size_t size = 0;
	publisher_status status = read_json_file(path, 256u * 1024u * 1024u,
		"release manifest", &bytes, &size, error);
	if (status == PUBLISHER_OK)
		status = publisher_release_decode(bytes, size, out, error);
	free(bytes);
	return status;
}

static const char *source_filename(const char *source)
{
	const char *name = strrchr(source, '/');
	name = name ? name + 1 : source;
#ifdef _WIN32
	const char *backslash = strrchr(name, '\\');
	if (backslash)
		name = backslash + 1;
	else if (name == source && source[0] && source[1] == ':')
		name += 2;
#endif
	return name;
}

static inline publisher_status repository_add(options *o,
	publisher_error *error)
{
	interrupt_action previous = begin_operation();
	publisher_buffer *name = nullptr;
	publisher_status status = publisher_normalize_name(o->name ? o->name
		: source_filename(o->positional[1]), &name, error);
	publisher_version *version = nullptr;
	publisher_compression_policy compression = o->compression ==
		PUBLISHER_COMPRESSION_DEFAULT
		? PUBLISHER_COMPRESSION_AUTO : o->compression;
	if (status == PUBLISHER_OK)
		status = px_capture_file(o->used & WIP, o->repository,
			o->positional[1],
			(const char *)publisher_buffer_data(name),
			o->used & RECIPE ? &o->recipe : nullptr,
			compression, progress, o, &version, error);
	status = end_operation(previous, status, error);
	if (status == PUBLISHER_OK) {
		const publisher_file_info *info =
			publisher_version_info(version);
		publisher_ingestion item = {o->positional[1],
			info->name, info->version, 0};
		print_ingestions(o, &item, 1);
	}
	publisher_version_free(&version);
	publisher_buffer_free(&name);
	return status;
}

static void print_providers(const options *o,
	const publisher_version_providers *used)
{
	if (o->json)
		printf(",\"providers\":{\"metadata\":%zu,\"payload\":%zu,"
			"\"header\":", used->metadata, used->payload);
	else
		printf("Providers (zero-based)  metadata %zu, payload %zu, "
			"header ", used->metadata, used->payload);
	if (used->header == SIZE_MAX)
		fputs(o->json ? "null" : "none", stdout);
	else
		printf("%zu", used->header);
	fputc(o->json ? '}' : '\n', stdout);
}

static inline publisher_status repository_version(options *o,
	publisher_error *error)
{
	bool verify = !strcmp(o->positional[0], "verify");
	const char *fingerprint = o->positional[2];
	interrupt_action previous = begin_operation();
	publisher_buffer *name = nullptr;
	publisher_status status = publisher_normalize_name(o->positional[1],
		&name, error);
	const char *canonical =
		(const char *)publisher_buffer_data(name);
	publisher_version *version = nullptr;
	publisher_version_providers used{};
	if (status == PUBLISHER_OK && verify) {
		o->providers[0] = o->repository;
		status = publisher_verify_exact_version(o->providers,
			1 + o->fallback_count, canonical, fingerprint,
			progress, o, &used, error);
	} else if (status == PUBLISHER_OK) {
		status = publisher_read_version(&o->repository, 1,
			canonical, fingerprint, progress, o, &version, error);
	}
	status = end_operation(previous, status, error);
	if (status == PUBLISHER_OK && verify) {
		finish_progress(o);
		if (o->json) {
			fputs("{\"ok\":true,\"name\":", stdout);
			json_string(stdout, canonical);
			fputs(",\"version\":", stdout);
			json_string(stdout, fingerprint);
		} else {
			printf("Verified %s %s.\n", canonical, fingerprint);
		}
		if (o->fallback_count)
			print_providers(o, &used);
		if (o->json)
			fputs("}\n", stdout);
	} else if (status == PUBLISHER_OK) {
		status = print_version(o, version, 0, error);
	}
	publisher_version_free(&version);
	publisher_buffer_free(&name);
	return status;
}

static inline publisher_status repository_release(options *o,
	publisher_error *error)
{
	const char *command = o->positional[0];
	interrupt_action previous = begin_operation();
	int publish = !strcmp(command, "commit");
	publisher_release *release = nullptr;
	publisher_status status = publish ? read_manifest(o->manifest, &release,
		error) : publisher_read_release(o->repository,
			o->positional[1], progress, o, &release,
			error);
	const publisher_release_info *info =
		publisher_release_info_get(release);
	if (status == PUBLISHER_OK && publish &&
	    strcmp(info->name, o->positional[1]))
		status = command_failure(error, PUBLISHER_INVALID,
			"Manifest name does not match requested "
			"release name");
	if (status == PUBLISHER_OK && publish)
		status = publisher_write_release(o->repository,
			info, progress, o, error);
	status = end_operation(previous, status, error);
	finish_progress(o);
	if (status == PUBLISHER_OK && (!publish || o->json))
		status = print_release(release, !o->json, error);
	else if (status == PUBLISHER_OK)
		printf("Published %s (%zu files).\n",
			info->name, info->entry_count);
	publisher_release_free(&release);
	return status;
}

static publisher_status edit_channel_display(options *o,
	publisher_workspace *workspace, publisher_error *error)
{
	publisher_channel_display *display = nullptr;
	publisher_status status = PUBLISHER_OK;
	if (o->display_file) {
		char *bytes = nullptr;
		size_t size = 0;
		status = read_json_file(o->display_file, 16u * 1024u * 1024u,
			"channel display file", &bytes, &size, error);
		if (status == PUBLISHER_OK)
			status = publisher_channel_display_decode(bytes, size,
				&display, error);
		free(bytes);
	}
	const char *channel = o->positional[2];
	if (status == PUBLISHER_OK && workspace)
		status = publisher_workspace_channel_display_set(workspace,
			channel, nullptr, display, progress, o, error);
	else if (status == PUBLISHER_OK)
		status = publisher_write_channel_display(o->repository,
			channel, nullptr, display, progress, o, error);
	publisher_channel_display_free(&display);
	return status;
}

static int reviewed_channel(options *o)
{
	const char *name = o->positional[2];
	bool review = !strcmp(o->positional[1], "revision");
	char *path = o->repository ? nullptr :
		join_path(o->workspace, "releases");
	const char *root = path ? path : o->repository;
	char revision[65];
	publisher_error error{};
	publisher_release *base = nullptr;
	publisher_status status;
	interrupt_action previous = begin_operation();
	if (!root)
		status = command_failure(&error, PUBLISHER_MEMORY,
			"Cannot allocate release path");
	else if (review)
		status = publisher_read_channel_revision(root, name, progress,
			o, &base, revision, &error);
	else
		status = publisher_write_channel_if_revision(root, name,
			o->positional[3], o->expected_revision, progress, o,
			&error);
	status = end_operation(previous, status, &error);
	finish_progress(o);
	if (status == PUBLISHER_OK && review) {
		const char *release = publisher_release_info_get(base)->name;
		if (o->json)
			printf("{\"release\":\"%s\",\"revision\":\"%s\"}\n",
				release, revision);
		else
			printf("%s\t%s\n", release, revision);
	} else if (status == PUBLISHER_OK) {
		success(o);
	}
	free(path);
	publisher_release_free(&base);
	return status == PUBLISHER_OK ? 0 : operation_error(o, status, &error);
}

static inline publisher_status repository_channel(options *o,
	publisher_error *error)
{
	publisher_status status;
	interrupt_action previous = begin_operation();
	if (!strcmp(o->positional[1], "list")) {
		publisher_channels *channels = nullptr;
		status = publisher_list_channels(o->repository,
			&channels, error);
		status = end_operation(previous, status, error);
		if (status == PUBLISHER_OK)
			print_channels(o, channels);
		publisher_channels_free(&channels);
	} else {
		if (!strcmp(o->positional[1], "display"))
			status = edit_channel_display(o, nullptr, error);
		else
			status = publisher_write_channel(o->repository,
				o->positional[2], o->positional[3], progress, o,
				error);
		status = end_operation(previous, status, error);
		if (status == PUBLISHER_OK)
			success(o);
	}
	return status;
}

static int dispatch_repository(options *o)
{
	const char *command = o->positional[0];
	publisher_error error{};
	publisher_status status;
	if (!strcmp(command, "add"))
		status = repository_add(o, &error);
	else if (!strcmp(command, "verify") ||
		(!strcmp(command, "show") && o->count == 3))
		status = repository_version(o, &error);
	else if (!strcmp(command, "commit") || !strcmp(command, "show"))
		status = repository_release(o, &error);
	else if (o->expected_revision || !strcmp(o->positional[1], "revision"))
		return reviewed_channel(o);
	else
		status = repository_channel(o, &error);
	return status == PUBLISHER_OK ? 0 : operation_error(o, status, &error);
}

static void print_channels(const options *o,
	const publisher_channels *result)
{
	finish_progress(o);
	size_t count = publisher_channels_count(result);
	const publisher_channel *items = publisher_channels_data(result);
	if (o->json)
		fputc('[', stdout);
	for (size_t i = 0; i < count; ++i) {
		if (!o->json) {
			printf("%s\t%s\n", items[i].name, items[i].release);
			continue;
		}
		if (i)
			fputc(',', stdout);
		fputs("{\"name\":", stdout);
		json_string(stdout, items[i].name);
		fputs(",\"release\":", stdout);
		json_string(stdout, items[i].release);
		fputc('}', stdout);
	}
	if (o->json)
		puts("]");
}

static int configure_channel(options *o, publisher_workspace *workspace)
{
	const char *action = o->positional[1];
	if (o->expected_revision || !strcmp(action, "revision"))
		return reviewed_channel(o);
	publisher_error error{};
	publisher_status status;
	if (!strcmp(action, "list") && o->count == 2) {
		publisher_channels *result = nullptr;
		status = publisher_workspace_channels(workspace, &result,
			&error);
		if (status == PUBLISHER_OK)
			print_channels(o, result);
		publisher_channels_free(&result);
	} else {
		if (!strcmp(action, "set") && o->count == 4)
			status = publisher_workspace_channel_set(workspace,
				o->positional[2], o->positional[3], &error);
		else if (!strcmp(action, "remove") && o->count == 3)
			status = publisher_workspace_channel_remove(workspace,
				o->positional[2], &error);
		else if (!strcmp(action, "display")) {
			interrupt_action previous = begin_operation();
			status = edit_channel_display(o, workspace, &error);
			status = end_operation(previous, status, &error);
		} else
			return invalid(o, "invalid channel action");
		if (status == PUBLISHER_OK)
			success(o);
	}
	return status == PUBLISHER_OK ? 0 : operation_error(o, status, &error);
}

static void print_connections(const options *o,
	const publisher_repository_connections *connections)
{
	finish_progress(o);
	size_t count = publisher_repository_connections_count(connections);
	const publisher_repository_connection *items =
		publisher_repository_connections_data(connections);
	if (o->json)
		fputc('[', stdout);
	for (size_t i = 0; i < count; ++i) {
		if (!o->json) {
			printf("%c %s\t%s\n", items[i].active ? '*' : ' ',
				items[i].name, items[i].path);
			continue;
		}
		if (i)
			fputc(',', stdout);
		fputs("{\"name\":", stdout);
		json_string(stdout, items[i].name);
		fputs(",\"path\":", stdout);
		json_string(stdout, items[i].path);
		printf(",\"active\":%s}", items[i].active ? "true" : "false");
	}
	if (o->json)
		puts("]");
}

static void print_pack_inventory(const options *o,
	const publisher_repository_versions *inventory,
	const px_pack_view *view)
{
	bool wip = !strcmp(o->positional[1], "wip");
	const publisher_repository_version *items =
		publisher_repository_versions_data(inventory);
	size_t count = publisher_repository_versions_count(inventory);
	bool first = true;
	if (o->json)
		fputc('[', stdout);
	for (size_t i = 0; i < count; ++i) {
		const auto *entry = px_pack_find(view, items[i].version);
		if (!entry || (wip ? !entry->wip :
			(entry->status != PX_PACK_RETIRED &&
			 !entry->retired_unix_ms)))
			continue;
		const char *state = entry->status == PX_PACK_AVAILABLE ?
			"available" : entry->status == PX_PACK_PENDING ?
			"pending" : "retired";
		if (!o->json && wip) {
			printf("%s\t%s\t%s\n", items[i].name,
				items[i].version, state);
			continue;
		}
		if (!o->json) {
			printf("%s\t%s\t%" PRId64 "\n", items[i].name,
				items[i].version, entry->retired_unix_ms);
			continue;
		}
		if (!first)
			fputc(',', stdout);
		first = false;
		fputs("{\"name\":", stdout);
		json_string(stdout, items[i].name);
		fputs(",\"version\":", stdout);
		json_string(stdout, entry->version);
		if (wip)
			printf(",\"status\":\"%s\"", state);
		printf(",\"retired_unix_ms\":%" PRId64 "}",
			entry->retired_unix_ms);
	}
	if (o->json)
		puts("]");
}

static void print_pack_result(const options *o, const px_pack_request *request,
	const px_pack_result *result)
{
	finish_progress(o);
	const auto *layers = publisher_strings_data(result->layers);
	size_t count = publisher_strings_count(result->layers);
	if (!o->json) {
		printf("%s\t%zu versions added\t%zu retired\n",
			request->apply ? "Applied" : "Preview",
			result->versions_added, result->versions_dropped);
		printf("%zu HOGGs to write, %zu superseded, %zu after\n",
			result->layers_written, result->layers_removed,
			result->layers_after);
		printf("%" PRIu64 " payload bytes to write, %" PRIu64
			" bytes reclaimable\n",
			result->payload_bytes, result->reclaimed_bytes);
		if (result->restore_pending)
			puts("Restore staged for the next pack.");
		if (*result->revision)
			printf("Revision %s\n", result->revision);
		for (size_t i = 0; i < count; ++i)
			puts(layers[i]);
		return;
	}
	printf("{\"mode\":\"%s\",\"revision\":\"%s\","
		"\"versions_added\":%zu,\"versions_dropped\":%zu,"
		"\"layers_written\":%zu,\"layers_removed\":%zu,"
		"\"layers_after\":%zu,\"payload_bytes\":%" PRIu64 ","
		"\"pack_bytes\":%" PRIu64 ",\"reclaimed_bytes\":%" PRIu64 ","
		"\"restore_pending\":%s,\"affected\":[",
		request->apply ? "apply" : "preview", result->revision,
		result->versions_added, result->versions_dropped,
		result->layers_written, result->layers_removed,
		result->layers_after, result->payload_bytes, result->pack_bytes,
		result->reclaimed_bytes,
		result->restore_pending ? "true" : "false");
	for (size_t i = 0; i < count; ++i) {
		if (i)
			fputc(',', stdout);
		json_string(stdout, layers[i]);
	}
	puts("]}");
}

static int pack_request(const char *action, px_pack_action *out)
{
	if (!strcmp(action, "pack"))
		*out = PX_PACK_SEAL;
	else if (!strcmp(action, "promote"))
		*out = PX_PACK_PROMOTE;
	else if (!strcmp(action, "retire"))
		*out = PX_PACK_RETIRE;
	else if (!strcmp(action, "restore"))
		*out = PX_PACK_RESTORE;
	else if (!strcmp(action, "consolidate"))
		*out = PX_PACK_CONSOLIDATE;
	else if (!strcmp(action, "expire"))
		*out = PX_PACK_EXPIRE;
	else
		return 0;
	return 1;
}

static int configure_pack(options *o, publisher_workspace *workspace,
	px_pack_action action, bool listing)
{
	bool exact = action == PX_PACK_RETIRE || action == PX_PACK_RESTORE ||
		action == PX_PACK_PROMOTE || o->output;
	size_t name_index = exact ? 3 : 2;
	const char *name = o->count > name_index ? o->positional[name_index]
		: nullptr;
	publisher_repository_connections *connections = nullptr;
	publisher_error error{};
	publisher_status status = publisher_workspace_repositories(workspace,
		&connections, &error);
	const auto *items = publisher_repository_connections_data(connections);
	size_t count = publisher_repository_connections_count(connections);
	const char *root = nullptr;
	for (size_t i = 0; i < count; ++i) {
		if (name ? !strcmp(name, items[i].name) : items[i].active) {
			root = items[i].path;
			break;
		}
	}
	if (status == PUBLISHER_OK && !root)
		status = px_fail(&error, PUBLISHER_NOT_FOUND,
			name ? "Repository connection not found"
			     : "Choose an active file repository");
	if (status == PUBLISHER_OK && o->output) {
		interrupt_action previous = begin_operation();
		status = px_export_wip(root, workspace->releases,
			o->positional[2], o->output, progress, o, &error);
		status = end_operation(previous, status, &error);
		if (status == PUBLISHER_OK)
			puts(o->json ? "{\"exported\":true}" :
				"Exported WIP build");
	} else if (status == PUBLISHER_OK && listing) {
		publisher_repository_versions *inventory = nullptr;
		px_pack_view *view = nullptr;
		status = publisher_list_versions(root, &inventory, &error);
		if (status == PUBLISHER_OK)
			status = px_pack_inventory(root, inventory, &view,
				&error);
		if (status == PUBLISHER_OK)
			print_pack_inventory(o, inventory, view);
		px_pack_view_free(&view);
		publisher_repository_versions_free(&inventory);
	} else if (status == PUBLISHER_OK) {
		px_pack_request request{};
		request.action = action;
		request.apply = exact || (o->used & PACK_APPLY) ||
			(action == PX_PACK_SEAL && !(o->used & DRY));
		request.version = exact ? o->positional[2] : nullptr;
		request.expected_revision = o->expected_revision;
		request.small_bytes = o->small_layer_bytes;
		request.target_bytes = o->target_layer_bytes;
		px_pack_result result{};
		interrupt_action previous = begin_operation();
		status = px_pack_run(root, &request, &result, progress, o,
			&error);
		status = end_operation(previous, status, &error);
		if (status == PUBLISHER_OK)
			print_pack_result(o, &request, &result);
		px_pack_result_clear(&result);
	}
	publisher_repository_connections_free(&connections);
	return status == PUBLISHER_OK ? 0 : operation_error(o, status, &error);
}

static int configure_connections(options *o, publisher_workspace *workspace)
{
	const char *action = o->positional[1];
	px_pack_action pack_action = PX_PACK_SEAL;
	bool listing = !strcmp(action, "retired") ||
		!strcmp(action, "wip");
	if (o->output || listing || pack_request(action, &pack_action))
		return configure_pack(o, workspace, pack_action,
			listing);
	publisher_error error{};
	publisher_status status;
	if (!strcmp(action, "list")) {
		publisher_repository_connections *result = nullptr;
		status = publisher_workspace_repositories(workspace, &result,
			&error);
		if (status == PUBLISHER_OK)
			print_connections(o, result);
		publisher_repository_connections_free(&result);
	} else {
		const char *name = o->positional[2];
		if (!strcmp(action, "add"))
			status = publisher_workspace_repository_add(workspace,
				name, o->positional[3], &error);
		else if (!strcmp(action, "create"))
			status = px_workspace_repository_create(workspace,
				name, &error);
		else if (!strcmp(action, "use"))
			status = publisher_workspace_repository_use(workspace,
				name, &error);
		else if (!strcmp(action, "remove"))
			status = publisher_workspace_repository_remove(
				workspace, name, &error);
		else
			status = publisher_workspace_repository_rename(
				workspace, name, o->positional[3], &error);
		if (status == PUBLISHER_OK)
			success(o);
	}
	return status == PUBLISHER_OK ? 0 : operation_error(o, status, &error);
}

static inline publisher_status initialize_workspace(options *o,
	publisher_error *error)
{
	publisher_workspace *workspace = nullptr;
	o->init.file_repository = o->repository;
	interrupt_action previous = begin_operation();
	publisher_status status = px_workspace_init_packed(o->positional[1],
		&o->init, o->expected_revision, progress, o,
		&workspace, error);
	status = end_operation(previous, status, error);
	publisher_workspace_close(&workspace);
	finish_progress(o);
	if (status == PUBLISHER_OK) {
		if (o->json)
			success(o);
		else
			printf("Created %s.\n", o->positional[1]);
	}
	return status;
}

static inline publisher_status workspace_changes(options *o,
	publisher_workspace *workspace, publisher_error *error)
{
	int commit = !strcmp(o->positional[0], "commit");
	publisher_changes *changes = nullptr;
	interrupt_action previous = begin_operation();
	publisher_status status;
	if (commit)
		status = publisher_workspace_preview(workspace,
			o->positional[1],
			progress, o,
			&changes, error);
	else
		status = publisher_workspace_status(workspace,
			progress, o,
			&changes, error);
	status = end_operation(previous, status, error);
	if (status == PUBLISHER_OK)
		print_changes(o, changes);
	publisher_changes_free(&changes);
	return status;
}

static publisher_status edit_workspace(options *o,
	publisher_workspace *workspace, publisher_error *error)
{
	const char *name = o->positional[1];
	interrupt_action previous = begin_operation();
	publisher_status status = publisher_workspace_edit(workspace, name,
		!!(o->used & FORCE), progress, o, error);
	status = end_operation(previous, status, error);
	if (status == PUBLISHER_CONFLICT && !(o->used & FORCE))
		error_hint(error,
			"Use --force to discard unpublished draft changes.");
	if (status == PUBLISHER_OK && o->json)
		success(o);
	else if (status == PUBLISHER_OK) {
		finish_progress(o);
		printf("Editing %s. Use commit %s to publish changes.\n",
			name, name);
	}
	return status;
}

static inline publisher_status commit_workspace(options *o,
	publisher_workspace *workspace, publisher_error *error)
{
	publisher_release *release = nullptr;
	interrupt_action previous = begin_operation();
	publisher_status status = publisher_workspace_commit(workspace,
		o->positional[1], progress, o, &release,
		error);
	status = end_operation(previous, status, error);
	finish_progress(o);
	if (status == PUBLISHER_OK && o->json)
		status = print_release(release, 0, error);
	else if (status == PUBLISHER_OK)
		printf("Published %s (%zu files).\n",
			o->positional[1],
			publisher_release_info_get(release)
				->entry_count);
	publisher_release_free(&release);
	return status;
}

static inline int show_workspace(options *o)
{
	publisher_error error{};
	char *root = join_path(o->workspace, "releases");
	if (!root)
		return 1;
	publisher_release *release = nullptr;
	interrupt_action previous = begin_operation();
	publisher_status status = publisher_read_release(root, o->positional[1],
		progress, o,
		&release, &error);
	status = end_operation(previous, status, &error);
	finish_progress(o);
	free(root);
	if (status == PUBLISHER_NOT_FOUND)
		missing_release_hint(o, o->positional[1], &error);
	if (status == PUBLISHER_OK)
		status = print_release(release, !o->json, &error);
	publisher_release_free(&release);
	return status == PUBLISHER_OK ? 0 : operation_error(o, status, &error);
}

static inline publisher_status verify_workspace(options *o,
	publisher_workspace *workspace, publisher_error *error)
{
	interrupt_action previous = begin_operation();
	publisher_status status = publisher_workspace_verify(workspace,
		o->count == 2 ? o->positional[1] : nullptr,
		progress, o, error);
	status = end_operation(previous, status, error);
	if (status == PUBLISHER_NOT_FOUND && o->count == 2)
		missing_release_hint(o, o->positional[1], error);
	if (status == PUBLISHER_OK)
		verified(o, o->count == 2 ? o->positional[1] : nullptr);
	return status;
}

static int dispatch(options *o, publisher_workspace *workspace)
{
	const char *command = o->positional[0];
	publisher_error error{};
	publisher_status status = PUBLISHER_OK;
	if (!strcmp(command, "init")) {
		status = initialize_workspace(o, &error);
	} else if (!strcmp(command, "edit")) {
		status = edit_workspace(o, workspace, &error);
	} else if (!strcmp(command, "status") || !strcmp(command, "commit")) {
		status = !strcmp(command, "status") || (o->used & DRY)
			? workspace_changes(o, workspace, &error)
			: commit_workspace(o, workspace, &error);
	} else if (!strcmp(command, "select")) {
		publisher_select_options selected = {
			o->selection.kind, o->selection.archive};
		interrupt_action previous = begin_operation();
		status = publisher_workspace_select(workspace, o->positional[1],
			o->positional[2], &selected,
			progress, o, &error);
		status = end_operation(previous, status, &error);
		if (status == PUBLISHER_OK)
			success(o);
	} else if (!strcmp(command, "remove")) {
		for (size_t i = 1; i < o->count && status == PUBLISHER_OK; ++i)
			status = publisher_workspace_remove(workspace,
				o->positional[i], &error);
		if (status == PUBLISHER_OK)
			success(o);
	} else if (!strcmp(command, "selections")) {
		publisher_selections *selections = nullptr;
		status = publisher_workspace_selections(workspace, &selections,
			&error);
		if (status == PUBLISHER_OK)
			print_selections(o, selections);
		publisher_selections_free(&selections);
	} else if (!strcmp(command, "entrypoint")) {
		if (o->count == 1 || !strcmp(o->positional[1], "show")) {
			status = show_entrypoint(o, workspace, &error);
		} else if (!strcmp(o->positional[1], "set")) {
			status = set_entrypoint(o, workspace, &error);
		} else {
			status = publisher_workspace_entrypoint(workspace,
				nullptr, nullptr, 0, &error);
			if (status == PUBLISHER_OK)
				launch_settings(o, nullptr, nullptr, 0,
					LAUNCH_CLEAR);
		}
	} else if (!strcmp(command, "channel")) {
		return configure_channel(o, workspace);
	} else if (!strcmp(command, "repository")) {
		return configure_connections(o, workspace);
	} else if (!strcmp(command, "list")) {
		publisher_strings *result = nullptr;
		status = publisher_workspace_releases(workspace, &result,
			&error);
		if (status == PUBLISHER_OK)
			print_strings(o, result);
		publisher_strings_free(&result);
	} else if (!strcmp(command, "diff")) {
		publisher_changes *result = nullptr;
		status = publisher_workspace_diff(workspace, o->positional[1],
			o->positional[2], &result, &error);
		if (status == PUBLISHER_OK)
			print_changes(o, result);
		publisher_changes_free(&result);
	} else if (!strcmp(command, "show")) {
		return show_workspace(o);
	} else if (!strcmp(command, "verify")) {
		status = verify_workspace(o, workspace, &error);
	} else {
		return invalid(o, "unknown command");
	}
	return status == PUBLISHER_OK ? 0 : operation_error(o, status, &error);
}

static inline int validate_add(const options *o)
{
	if (o->repository) {
		if (o->tree || o->workspace_explicit ||
		    !allowed(o, REPOSITORY | AS_NAME | WIP | NO_CACHE |
		    RECIPE | PREFIX | ADJUST | COMPRESSION, 2, 2))
			return invalid(o,
				"direct add requires one SOURCE "
				"and --repository FILE_ROOT, without "
				"--tree, --workspace, or placement options");
		return header_parameters_valid(o) ? 0 : invalid(o,
			"header parameters do not match recipe");
	}
	if (o->used & AS_NAME)
		return invalid(o, "--as requires direct addition with "
			"--repository FILE_ROOT and no --tree context");
	if (o->workspace_explicit)
		return invalid(o, "add uses an asset tree; "
			"use --tree TREE, then select NAME VERSION "
			"separately in the release workspace");
	if (!allowed(o, WIP | NO_CACHE | RECIPE | PREFIX | ADJUST |
	    COMPRESSION, 2, (size_t)-1))
		return invalid(o, "add requires explicit FILE "
			"arguments; initialize its tree repository "
			"with tree init");
	return header_parameters_valid(o) ? 0 :
		invalid(o, "header parameters do not match recipe");
}

static int validate_channel(const options *o, int direct)
{
	if (o->count < 2)
		return invalid(o, "channel requires an action");
	const char *action = o->positional[1];
	unsigned repository = direct ? (unsigned)REPOSITORY : 0;
	if ((!strcmp(action, "list") && allowed(o, repository, 2, 2)) ||
	    (!strcmp(action, "revision") && allowed(o, repository, 3, 3)) ||
	    (!strcmp(action, "set") &&
	     allowed(o, repository | EXPECTED_REVISION, 4, 4)) ||
	    (!direct && !strcmp(action, "remove") && allowed(o, 0, 3, 3)))
		return 0;
	if (!strcmp(action, "display")) {
		if (allowed(o, repository | DISPLAY_FILE, 3, 3) &&
		    o->display_file && !strstr(o->display_file, "://"))
			return 0;
		if (allowed(o, repository | CLEAR_DISPLAY, 3, 3) &&
		    (o->used & CLEAR_DISPLAY))
			return 0;
		return invalid(o, "use channel display NAME "
			"(--file LOCAL_FILE | --clear)");
	}
	return invalid(o, "invalid channel action or options; use --help");
}

static inline int validate_repository(const options *o)
{
	const char *command = o->positional[0];
	if (o->workspace_explicit)
		return invalid(o, "--repository direct commands cannot "
			"combine with --workspace");
	if ((!strcmp(command, "show") &&
	    allowed(o, REPOSITORY, 2, 3)) ||
	    (!strcmp(command, "verify") &&
	    allowed(o, REPOSITORY | FALLBACK, 3, 3)) ||
	    (!strcmp(command, "commit") &&
	    allowed(o, REPOSITORY | MANIFEST, 2, 2) && o->manifest))
		return 0;
	if (!strcmp(command, "channel"))
		return validate_channel(o, 1);
	return invalid(o, "direct repository commands support show, "
		"verify NAME VERSION, commit NAME --manifest FILE, "
		"and channel set/list/display");
}

static int validate_connections(const options *o)
{
	if (o->count < 2)
		return invalid(o, "repository requires an action");
	const char *action = o->positional[1];
	px_pack_action pack_action;
	if (!strcmp(action, "export-wip"))
		return allowed(o, OUTPUT, 3, 4) && o->output ? 0 :
			invalid(o, "use repository export-wip RELEASE "
				"[CONNECTION] --output DIR");
	if (pack_request(action, &pack_action)) {
		unsigned flags = EXPECTED_REVISION;
		size_t minimum = 2;
		switch (pack_action) {
		case PX_PACK_SEAL:
			flags |= DRY;
			if ((o->used & DRY) && (o->used & EXPECTED_REVISION))
				return invalid(o, "apply the preview");
			break;
		case PX_PACK_CONSOLIDATE:
			flags |= PACK_SMALL | PACK_TARGET;
			[[fallthrough]];
		case PX_PACK_EXPIRE:
			flags |= PACK_APPLY;
			if ((o->used & EXPECTED_REVISION) &&
				!(o->used & PACK_APPLY))
				return invalid(o, "apply the preview");
			break;
		case PX_PACK_PROMOTE:
		case PX_PACK_RETIRE:
		case PX_PACK_RESTORE:
			minimum = 3;
			break;
		}
		return allowed(o, flags, minimum, minimum + 1) ? 0 :
			invalid(o, "invalid repository maintenance arguments");
	}
	if (!strcmp(action, "wip") || !strcmp(action, "retired"))
		return allowed(o, 0, 2, 3) ? 0 :
			invalid(o, "expected an optional connection");
	if (!allowed(o, 0, 2, 4))
		return invalid(o, "invalid repository connection arguments");
	if ((!strcmp(action, "list") && o->count == 2) ||
	    ((!strcmp(action, "use") || !strcmp(action, "remove") ||
		!strcmp(action, "create")) &&
		o->count == 3) ||
	    ((!strcmp(action, "add") || !strcmp(action, "rename")) &&
		o->count == 4))
		return 0;
	return invalid(o, "use repository list | add NAME PATH | use NAME | "
		"rename OLD NEW | remove NAME");
}

static inline int validate_workspace(const options *o)
{
	const char *command = o->positional[0];
	if (!strcmp(command, "repository"))
		return validate_connections(o);
	if (!strcmp(command, "entrypoint"))
		return validate_entrypoint(o);
	if (!strcmp(command, "status") || !strcmp(command, "selections") ||
	    !strcmp(command, "list"))
		return allowed(o, 0, 1, 1) ? 0 :
			invalid(o, "this command takes no arguments");
	if (!strcmp(command, "edit"))
		return allowed(o, FORCE, 2, 2) ? 0 :
			invalid(o, "use edit NAME [--force]");
	if (!strcmp(command, "commit"))
		return allowed(o, DRY, 2, 2) ? 0 :
			invalid(o, "use commit NAME [--dry-run]");
	if (!strcmp(command, "select")) {
		if ((o->used & ARCHIVE) &&
			o->selection.kind == PUBLISHER_LOOSE)
			return invalid(o, "choose --loose or --archive");
		return allowed(o, ARCHIVE | KIND, 3, 3) ? 0 :
			invalid(o, "use select NAME VERSION [--archive PATH]");
	}
	if (!strcmp(command, "remove"))
		return allowed(o, 0, 2, (size_t)-1) ? 0 :
			invalid(o, "remove requires NAME arguments");
	if (!strcmp(command, "show"))
		return allowed(o, 0, 2, 2) ? 0 :
			invalid(o, "show requires RELEASE");
	if (!strcmp(command, "verify"))
		return allowed(o, 0, 1, 2) ? 0 :
			invalid(o, "verify accepts one release name");
	if (!strcmp(command, "diff"))
		return allowed(o, 0, 3, 3) ? 0 :
			invalid(o, "diff requires BEFORE AFTER");
	if (!strcmp(command, "channel"))
		return validate_channel(o, 0);
	return invalid(o, "unknown command; use --help");
}

static int validate(const options *o)
{
	if (o->tree && o->workspace_explicit)
		return invalid(o, "choose --tree or --workspace, not both");
	const char *command = o->positional[0];
	if (!strcmp(command, "tree")) {
		if (o->tree || o->workspace_explicit ||
		    !allowed(o, REPOSITORY, 3, 3) ||
		    strcmp(o->positional[1], "init") || !o->repository)
			return invalid(o,
				"use tree init TREE --repository FILE_ROOT");
		return 0;
	}
	if (!strcmp(command, "add"))
		return validate_add(o);
	if (o->tree)
		return invalid(o, "--tree selects asset ingestion; "
			"use --workspace PATH for release commands");
	if (!strcmp(command, "init")) {
		if (o->workspace_explicit ||
		    (o->expected_revision && !o->init.channel) ||
		    !allowed(o, REPOSITORY | BASE | RELEASE | CHANNEL |
			EXPECTED_REVISION, 2, 2))
			return invalid(o, "use init PATH "
				"[--repository FILE_ROOT] [--from ROOT "
				"--release NAME | --channel NAME]");
		return 0;
	}
	if (o->repository)
		return validate_repository(o);
	return validate_workspace(o);
}

static int dispatch_tree(options *o)
{
	publisher_tree *tree = nullptr;
	publisher_error error{};
	publisher_status status;
	int initialize = !strcmp(o->positional[0], "tree");
	if (initialize) {
		status = publisher_tree_init(o->positional[2], o->repository,
			&tree, &error);
		if (status == PUBLISHER_OK) {
			if (o->json)
				success(o);
			else
				printf("Initialized asset tree %s.\n",
					o->positional[2]);
		}
	} else {
		status = publisher_tree_open(o->tree ? o->tree : ".",
			&tree, &error);
		size_t count = o->count - 1;
		publisher_tree_request *requests = nullptr;
		if (status == PUBLISHER_OK) {
			requests = (publisher_tree_request *)calloc(count,
				sizeof(*requests));
			if (!requests)
				status = command_failure(&error,
					PUBLISHER_MEMORY,
					"Cannot allocate file requests");
		}
		for (size_t i = 0; status == PUBLISHER_OK && i < count; ++i) {
			requests[i].path = o->positional[i + 1];
			requests[i].header_recipe = o->used & RECIPE
				? &o->recipe : nullptr;
			requests[i].compression = o->compression;
		}
		publisher_ingestions *result = nullptr;
		if (status == PUBLISHER_OK) {
			interrupt_action previous = begin_operation();
			status = px_tree_add(o->used & WIP, tree, requests,
				count,
				!!(o->used & NO_CACHE), progress, o, &result,
				&error);
			status = end_operation(previous, status, &error);
		}
		if (status == PUBLISHER_OK)
			print_ingestions(o, publisher_ingestions_data(result),
				publisher_ingestions_count(result));
		publisher_ingestions_free(&result);
		free(requests);
	}
	publisher_tree_close(&tree);
	return status == PUBLISHER_OK ? 0 : operation_error(o, status, &error);
}

static int run(int argc, char **argv)
{
	cli_enable_logging();
	if (argc > 1 && !strcmp(argv[1], "pack"))
		return publisher_pack_command(argc - 2, argv + 2);
	if (argc > 1 && !strcmp(argv[1], "--gui")) {
		if (argc != 2)
			return invalid(nullptr,
				"--gui must be used without CLI commands "
				"or options");
#ifdef PUBLISHER_BUILD_GUI
		return publisher_gui_run();
#else
		return invalid(nullptr,
			"GUI unavailable; build the gui or portable preset");
#endif
	}
	options o{};
	cli_progress_state display{};
	cli_log_output log_output = {[](void *state) {
		cli_progress_finish((cli_progress_state *)state);
	}, &display};
	cli_enable_logging(&log_output);
	o.progress_display = &display;
	int result = parse(argc, argv, &o);
	if (!result && !o.count)
		result = invalid(&o, "a command is required; use --help");
	if (!result)
		result = validate(&o);
	if (!result) {
		if (o.progress < 0) {
#ifdef _WIN32
			o.progress = _isatty(_fileno(stderr));
#else
			o.progress = isatty(fileno(stderr));
#endif
		}
		if (o.progress && !o.json) {
			size_t width = 0;
			int terminal = cli_progress_terminal(stderr, &width);
			const char *target = o.count > 1 ? o.positional[1]
				: nullptr;
			if (!strcmp(o.positional[0], "init"))
				target = o.init.release ? o.init.release
					: o.init.channel;
			cli_progress_configure(&display, stderr,
				o.positional[0], target, !!(o.used & DRY),
				terminal, width);
		}
		const char *command = o.positional[0];
		if (!strcmp(command, "add") && o.repository) {
			result = dispatch_repository(&o);
		} else if (!strcmp(command, "tree") ||
		    !strcmp(command, "add")) {
			result = dispatch_tree(&o);
		} else if (!strcmp(command, "init")) {
			result = dispatch(&o, nullptr);
		} else if (o.repository) {
			result = dispatch_repository(&o);
		} else {
			publisher_workspace *workspace = nullptr;
			publisher_error error{};
			publisher_status status = publisher_workspace_open(
				o.workspace, &workspace, &error);
			result = status == PUBLISHER_OK
				? dispatch(&o, workspace)
				: operation_error(&o, status, &error);
			publisher_workspace_close(&workspace);
		}
	}
	finish_progress(&o);
	cli_progress_clear(&display);
	cli_enable_logging();
	free(o.positional);
	free(o.arguments);
	free(o.providers);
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
			wide_arguments[i], -1, nullptr, 0, nullptr, nullptr);
		if (!size) {
			result = invalid(nullptr, "invalid Unicode argument");
			break;
		}
		arguments[i] = (char *)malloc((size_t)size);
		if (!arguments[i]) {
			result = 1;
			break;
		}
		if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
		    wide_arguments[i], -1, arguments[i], size,
		    nullptr, nullptr)) {
			result = invalid(nullptr,
				"cannot convert command arguments");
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
