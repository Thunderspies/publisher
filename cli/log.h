#ifndef PUBLISHER_CLI_LOG_H
#define PUBLISHER_CLI_LOG_H

struct cli_log_output {
	void (*before_error)(void *);
	void *state;
};

void cli_enable_logging(cli_log_output *output = nullptr);
void cli_start_launcher_log();

#endif
