#ifndef PUBLISHER_MAINTAINER_COMMON_H
#define PUBLISHER_MAINTAINER_COMMON_H

#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <publisher/publisher.h>
#include <stdio.h>
#ifdef _WIN32
#include <wchar.h>
#endif

void maintainer_begin(void);
int maintainer_cancelled(void);
int maintainer_progress(const publisher_progress *event, void *state);
int maintainer_error(publisher_status status, const publisher_error *error);
FILE *maintainer_open(const char *path);
#ifdef _WIN32
int maintainer_wmain(int argc, wchar_t **arguments,
	int (*run)(int, char **));
#endif

#endif
