#ifndef PUBLISHER_CLI_LOG_H
#define PUBLISHER_CLI_LOG_H

struct cli_log_output {
	void (*before_error)(void *);
	void *state;
};

void cli_enable_logging(cli_log_output *output = nullptr);
void cli_start_launcher_log();
/* Return an owned UTF-8 path to the active log, or NULL. */
char *cli_log_path();

#endif
