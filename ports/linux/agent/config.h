/* SPDX-License-Identifier: Apache-2.0 */

/* The agent's configuration: the file (key = value), the environment, and
 * the command-line flags, in that order of precedence (flags win). */

#ifndef AGENT_CONFIG_H_
#define AGENT_CONFIG_H_

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* The exit status of a configuration error (sysexits.h EX_CONFIG): the
 * systemd unit does not restart the agent for it. */
#define AGENT_EXIT_CONFIG 78
/* A temporary failure (EX_TEMPFAIL): the service manager tries again. */
#define AGENT_EXIT_TEMPFAIL 75

#define AGENT_DEFAULT_CONFIG "/etc/tiny-edge/tiny-edge.conf"
#define AGENT_DEFAULT_STATE_DIR "/var/lib/tiny-edge"
#define AGENT_DEFAULT_SOCKET "/run/tiny-edge/tiny-edge.sock"
#define AGENT_DEFAULT_GROUP "tiny-edge"
#define AGENT_LINE_MAX 512
/* Log types from the configuration: the client keeps one slot for its own
 * log (tedge-log). */
#define AGENT_MAX_LOGS 15
#define AGENT_LOG_TYPE_MAX 31

struct agent_log_type {
	char *type;
	/* A file, or a command when it started with '!' (without it here). */
	char *source;
	bool command;
};

struct agent_config {
	char *state_dir;
	int log_level; /* 1 error .. 4 debug */
	bool syslog;

	char *c8y_url;
	char *otp;
	char *bootstrap_user;
	char *bootstrap_password;

	char *device_id;
	char *device_name;
	char *device_type;
	char *interface;

	unsigned int vitals_interval;
	char *vitals_disk;

	struct agent_log_type logs[AGENT_MAX_LOGS];
	int nlogs;

	char *restart_command;
	unsigned int restart_timeout;

	char *fw_name;
	char *fw_version;
	char *fw_version_command;
	/* One program for every step, instead of the three commands. */
	char *fw_handler;
	unsigned int fw_verify_timeout;
	char *fw_install_command;
	unsigned int fw_install_timeout;
	char *fw_commit_command;
	char *fw_rollback_command;
	/* NULL: restart.command. "none": the agent only starts again. */
	char *fw_reboot_command;
	unsigned int fw_trial_boots; /* 0: the backend's default */
	char *fw_image_dir;
	bool fw_proxy; /* firmware.download = proxy */

	char *shell_allow;
	char *remote_access_allow; /* NULL: the build's policy */

	char *local_socket; /* "" turns the socket off */
	char *local_group;

	/* Set by the parser: which keys hold a secret, and warnings. */
	bool file_has_secret;
	int warnings;
};

/* What the command line asks for. */
struct agent_options {
	const char *config_path; /* NULL: the default */
	bool config_given;
	const char *state_dir;
	const char *c8y_url;
	char *otp; /* a copy: the argument itself is wiped */
	const char *device_id;
	const char *interface;
	const char *log_level;
	bool syslog;
	bool check;
	bool version;
	bool help;
};

/* Writes the configuration's defaults. */
void config_defaults(struct agent_config *cfg);

/* Releases every string. */
void config_free(struct agent_config *cfg);

/* Applies the text of a configuration file. @p origin names it in
 * messages. Warnings (unknown keys) go to standard error and are counted.
 * @return 0, or -1 with the reason, naming the line, in @p err. */
int config_parse_text(struct agent_config *cfg, const char *text,
		      const char *origin, char *err, size_t errlen);

/* Reads and applies a file. A missing file is an error when @p required,
 * else a notice and 0. @return 0, or -1 with the reason in @p err. */
int config_load_file(struct agent_config *cfg, const char *path,
		     bool required, char *err, size_t errlen);

/* Applies one "key = value" setting, as the file would. */
int config_set(struct agent_config *cfg, const char *key, const char *value,
	       char *err, size_t errlen);

/* Parses the flags (getopt_long). The one-time password's bytes in @p argv
 * are wiped after they are copied, so ps does not show them. @return 0, or
 * -1 for a usage error (the message printed). */
int config_parse_args(struct agent_options *opt, int argc, char **argv);

/* Applies the environment (TINY_EDGE_OTP, removed afterwards) and then the
 * flags over the file. @return 0, or -1 with the reason in @p err. */
int config_apply(struct agent_config *cfg, const struct agent_options *opt,
		 char *err, size_t errlen);

/* Checks what only makes sense once everything is merged. @return 0, or -1
 * with the reason in @p err. */
int config_validate(const struct agent_config *cfg, char *err,
		    size_t errlen);

/* The command line a restart runs: @p argv without the one-time password
 * (-o, -o<otp>, --one-time-password <otp>, --one-time-password=<otp>).
 * Call before config_parse_args(), which reorders argv on glibc. */
char **config_restart_argv(int argc, char **argv);

/* The log level for a name ("error", "warning", "info", "debug"), or 0. */
int config_log_level(const char *name);

/* The configuration's name of a level (1 to 4): "error" .. "debug". */
const char *config_log_level_name(int level);

/* The command that reboots for firmware, or NULL when the agent only
 * starts again. */
const char *config_fw_reboot_command(const struct agent_config *cfg);

/**
 * Whether remote access may open a tunnel to a target. @p list is the
 * remote_access.allow value: NULL leaves the decision to the build's policy
 * (true), "none" or an empty list allows nothing, and otherwise each
 * comma-separated "host:port" entry matches the host as the operator named
 * it (case ignored) or its dotted IPv4 address, and the port exactly.
 */
bool config_remote_access_allowed(const char *list, const char *host,
				  const uint8_t ipv4[4], uint16_t port);

#endif /* AGENT_CONFIG_H_ */
