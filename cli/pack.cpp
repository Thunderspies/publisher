#include "pack.h"
#include "../src/pack_authoring.hpp"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

struct export_options {
	const char *repository;
	const char *output;
	const char *drop_list;
	uint64_t max_bytes;
	int compact;
	int expire;
	int include_base;
	int apply;
};

static const char pack_usage[] =
	"Usage: publisher pack seal --repository FILE_ROOT --output PACK_ROOT\n"
	"       [--max-pack-bytes N]\n"
	"       publisher pack compact --output PACK_ROOT [--apply]\n"
	"       [--include-base] [--drop-list FILE] [--max-pack-bytes N]\n"
	"       publisher pack expire --output PACK_ROOT [--apply]\n"
	"       Apply expiry after readers of a previous catalog finish.\n";

static int parse_pack_options(int argc, char **argv, export_options *options)
{
	if (!argc)
		return 0;
	options->compact = !strcmp(argv[0], "compact");
	options->expire = !strcmp(argv[0], "expire");
	int seal = !options->compact && !options->expire;
	if (seal && strcmp(argv[0], "seal"))
		return 0;
	options->apply = seal;
	for (int i = 1; i < argc; ++i) {
		const char *arg = argv[i];
		const char **value = NULL;
		if (!strcmp(arg, "--output"))
			value = &options->output;
		else if (!strcmp(arg, "--repository") && seal)
			value = &options->repository;
		else if (!strcmp(arg, "--drop-list") && options->compact)
			value = &options->drop_list;
		else if (!strcmp(arg, "--apply") && !seal && !options->apply)
			options->apply = 1;
		else if (!strcmp(arg, "--include-base") && options->compact &&
			!options->include_base)
			options->include_base = 1;
		else if (!strcmp(arg, "--max-pack-bytes") && !options->expire &&
			!options->max_bytes && i + 1 < argc) {
			const char *number = argv[++i];
			char *end;
			errno = 0;
			uintmax_t parsed = strtoumax(number, &end, 10);
			if (number[0] < '0' || number[0] > '9' || *end ||
				errno || !parsed)
				return 0;
			options->max_bytes = parsed;
		} else {
			return 0;
		}
		if (value) {
			if (*value || i + 1 == argc || !*argv[i + 1] ||
				strstr(argv[i + 1], "://"))
				return 0;
			*value = argv[++i];
		}
	}
	return options->output && (!seal || options->repository);
}

int publisher_pack_command(int argc, char **argv)
{
	if (argc == 1 && !strcmp(argv[0], "--help")) {
		fputs(pack_usage, stdout);
		return 0;
	}
	export_options options{};
	if (!parse_pack_options(argc, argv, &options)) {
		fputs(pack_usage, stderr);
		return 2;
	}
	px_pack_request request{};
	request.action = options.expire ? PX_PACK_EXPIRE :
		options.compact ? PX_PACK_CONSOLIDATE : PX_PACK_SEAL;
	request.apply = options.apply;
	request.target_bytes = options.max_bytes;
	px_pack_result result{};
	publisher_error error{};
	publisher_status status = px_pack_export(options.repository,
		options.output, &request, options.drop_list,
		options.include_base, &result, &error);
	if (status == PUBLISHER_OK) {
		printf("{\"mode\":\"%s\",\"versions_added\":%zu,"
			"\"versions_dropped\":%zu,\"packs\":%zu,"
			"\"payload_bytes\":%" PRIu64 ",\"pack_bytes\":%" PRIu64
			",\"expired_packs\":%zu,\"expired_bytes\":%" PRIu64
			"}\n", request.apply ? "apply" : "preview",
			result.versions_added,
			result.versions_dropped, result.layers_written,
			result.payload_bytes, result.pack_bytes,
			options.expire ? result.layers_removed : 0,
			options.expire ? result.reclaimed_bytes : 0);
	} else {
		fprintf(stderr, "publisher pack: %s: %s\n",
			publisher_status_name(status), error.message);
	}
	px_pack_result_clear(&result);
	if (status == PUBLISHER_OK)
		return 0;
	return status == PUBLISHER_INVALID ? 2 : 1;
}
