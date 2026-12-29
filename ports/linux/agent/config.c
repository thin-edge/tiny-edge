/* SPDX-License-Identifier: Apache-2.0
 *
 * The configuration file:
 *
 *   # a comment
 *   c8y.url = example.cumulocity.com
 *   log.syslog = /var/log/messages
 *
 * One setting per line. Blank lines and lines whose first non-space
 * character is '#' are ignored; a '#' later in a line is part of the
 * value, so commands may contain one. Space around the key and the value
 * is trimmed; there is no quoting. A key given twice keeps the last value.
 * An unknown key is a warning, so a newer file still works with an older
 * agent. A line without '=', a value that does not parse, or a line longer
 * than AGENT_LINE_MAX is an error naming the line.
 */

#include "config.h"

#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

void config_defaults(struct agent_config *cfg)
{
	memset(cfg, 0, sizeof(*cfg));
	cfg->state_dir = strdup(AGENT_DEFAULT_STATE_DIR);
	cfg->log_level = 3;
	cfg->vitals_interval = 300;
	cfg->restart_timeout = 120;
	cfg->fw_install_timeout = 1800;
	cfg->fw_verify_timeout = 120;
	cfg->local_socket = strdup(AGENT_DEFAULT_SOCKET);
	cfg->local_group = strdup(AGENT_DEFAULT_GROUP);
}

static void set_str(char **slot, const char *value)
{
	free(*slot);
	*slot = (value != NULL) ? strdup(value) : NULL;
}

void config_free(struct agent_config *cfg)
{
	char **strings[] = {
		&cfg->state_dir,	   &cfg->c8y_url,
		&cfg->otp,		   &cfg->bootstrap_user,
		&cfg->bootstrap_password,  &cfg->device_id,
		&cfg->device_name,	   &cfg->device_type,
		&cfg->interface,	   &cfg->vitals_disk,
		&cfg->restart_command,	   &cfg->fw_name,
		&cfg->fw_version,	   &cfg->fw_version_command,
		&cfg->fw_handler,
		&cfg->fw_install_command,  &cfg->fw_commit_command,
		&cfg->fw_rollback_command, &cfg->fw_reboot_command,
		&cfg->fw_image_dir,	   &cfg->shell_allow,
		&cfg->remote_access_allow, &cfg->local_socket,
		&cfg->local_group,
	};

	for (size_t i = 0; i < sizeof(strings) / sizeof(strings[0]); i++) {
		set_str(strings[i], NULL);
	}
	for (int i = 0; i < cfg->nlogs; i++) {
		free(cfg->logs[i].type);
		free(cfg->logs[i].source);
	}
	memset(cfg, 0, sizeof(*cfg));
}

static const char *const level_names[] = { "error", "warning", "info",
					    "debug" };

int config_log_level(const char *name)
{
	for (int i = 0; i < 4; i++) {
		if (strcmp(name, level_names[i]) == 0) {
			return i + 1;
		}
	}
	return 0;
}

const char *config_log_level_name(int level)
{
	return (level >= 1 && level <= 4) ? level_names[level - 1] : "info";
}

/* True when @p path is @p dir or inside it. */
static bool path_within(const char *path, const char *dir)
{
	size_t n = strlen(dir);

	while (n > 1 && dir[n - 1] == '/') {
		n--;
	}
	return strncmp(path, dir, n) == 0 &&
	       (path[n] == '\0' || path[n] == '/');
}

static int fail(char *err, size_t errlen, const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(err, errlen, fmt, ap);
	va_end(ap);
	return -1;
}

static bool parse_seconds(const char *value, unsigned int min,
			  unsigned int max, unsigned int *out)
{
	char *end;
	unsigned long v;

	if (*value < '0' || *value > '9') {
		return false;
	}
	errno = 0;
	v = strtoul(value, &end, 10);
	if (errno != 0 || *end != '\0' || v < min || v > max) {
		return false;
	}
	*out = (unsigned int)v;
	return true;
}

static bool type_name_ok(const char *type)
{
	size_t len = strlen(type);

	if (len == 0 || len > AGENT_LOG_TYPE_MAX) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		char c = type[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') || c == '_' || c == '-')) {
			return false;
		}
	}
	return true;
}

/* Text settings: the key and where it goes. */
struct str_key {
	const char *key;
	size_t offset;
	bool secret;
};

#define STR(k, field, secret)                                                  \
	{ k, offsetof(struct agent_config, field), secret }

static const struct str_key str_keys[] = {
	STR("agent.state_dir", state_dir, false),
	STR("c8y.url", c8y_url, false),
	STR("c8y.one_time_password", otp, true),
	STR("c8y.bootstrap_user", bootstrap_user, false),
	STR("c8y.bootstrap_password", bootstrap_password, true),
	STR("device.id", device_id, false),
	STR("device.name", device_name, false),
	STR("device.type", device_type, false),
	STR("device.interface", interface, false),
	STR("vitals.disk", vitals_disk, false),
	STR("restart.command", restart_command, false),
	STR("firmware.name", fw_name, false),
	STR("firmware.version", fw_version, false),
	STR("firmware.version_command", fw_version_command, false),
	STR("firmware.handler", fw_handler, false),
	STR("firmware.install_command", fw_install_command, false),
	STR("firmware.commit_command", fw_commit_command, false),
	STR("firmware.rollback_command", fw_rollback_command, false),
	STR("firmware.reboot_command", fw_reboot_command, false),
	STR("firmware.image_dir", fw_image_dir, false),
	STR("shell.allow", shell_allow, false),
	STR("remote_access.allow", remote_access_allow, false),
	STR("local.socket", local_socket, false),
	STR("local.group", local_group, false),
};

/* Keys whose value may be empty: an empty socket turns it off, an empty
 * allow-list refuses everything. Any other empty value unsets the key. */
static bool may_be_empty(const char *key)
{
	return strcmp(key, "local.socket") == 0 ||
	       strcmp(key, "shell.allow") == 0;
}

int config_set(struct agent_config *cfg, const char *key, const char *value,
	       char *err, size_t errlen)
{
	for (size_t i = 0; i < sizeof(str_keys) / sizeof(str_keys[0]); i++) {
		if (strcmp(key, str_keys[i].key) == 0) {
			char **slot = (char **)((char *)cfg +
						str_keys[i].offset);

			if (value[0] == '\0' && !may_be_empty(key)) {
				set_str(slot, NULL);
			} else {
				set_str(slot, value);
			}
			if (str_keys[i].secret && value[0] != '\0') {
				cfg->file_has_secret = true;
			}
			return 0;
		}
	}
	if (strcmp(key, "agent.log_level") == 0) {
		int level = config_log_level(value);

		if (level == 0) {
			return fail(err, errlen,
				    "%s must be error, warning, info, or debug",
				    key);
		}
		cfg->log_level = level;
		return 0;
	}
	if (strcmp(key, "agent.log") == 0) {
		if (strcmp(value, "stderr") != 0 &&
		    strcmp(value, "syslog") != 0) {
			return fail(err, errlen, "%s must be stderr or syslog",
				    key);
		}
		cfg->syslog = strcmp(value, "syslog") == 0;
		return 0;
	}
	if (strcmp(key, "vitals.interval") == 0) {
		if (!parse_seconds(value, 0, 86400, &cfg->vitals_interval) ||
		    (cfg->vitals_interval > 0 && cfg->vitals_interval < 10)) {
			return fail(err, errlen,
				    "%s must be 0 (off) or 10 to 86400 seconds",
				    key);
		}
		return 0;
	}
	if (strcmp(key, "restart.timeout") == 0) {
		if (!parse_seconds(value, 1, 3600, &cfg->restart_timeout)) {
			return fail(err, errlen, "%s must be 1 to 3600 seconds",
				    key);
		}
		return 0;
	}
	if (strcmp(key, "firmware.install_timeout") == 0) {
		if (!parse_seconds(value, 10, 86400, &cfg->fw_install_timeout)) {
			return fail(err, errlen,
				    "%s must be 10 to 86400 seconds", key);
		}
		return 0;
	}
	if (strcmp(key, "firmware.verify_timeout") == 0) {
		/* Within the client's 15 minutes to confirm an image. */
		if (!parse_seconds(value, 1, 600, &cfg->fw_verify_timeout)) {
			return fail(err, errlen, "%s must be 1 to 600 seconds",
				    key);
		}
		return 0;
	}
	if (strcmp(key, "firmware.download") == 0) {
		if (strcmp(value, "file") != 0 && strcmp(value, "proxy") != 0) {
			return fail(err, errlen, "%s must be file or proxy",
				    key);
		}
		cfg->fw_proxy = strcmp(value, "proxy") == 0;
		return 0;
	}
	if (strcmp(key, "firmware.trial_boots") == 0) {
		if (!parse_seconds(value, 1, 100, &cfg->fw_trial_boots)) {
			return fail(err, errlen, "%s must be 1 to 100", key);
		}
		return 0;
	}
	if (strncmp(key, "log.", 4) == 0) {
		const char *type = key + 4;
		struct agent_log_type *slot = NULL;

		if (!type_name_ok(type) || strcmp(type, "tedge-log") == 0) {
			return fail(err, errlen,
				    "log type \"%s\": 1 to %d letters, digits, "
				    "'_', or '-', and not tedge-log",
				    type, AGENT_LOG_TYPE_MAX);
		}
		if (value[0] == '\0' || strcmp(value, "!") == 0) {
			return fail(err, errlen, "%s needs a path or !command",
				    key);
		}
		if (value[0] != '!' && value[0] != '/') {
			return fail(err, errlen,
				    "%s must be an absolute path or !command",
				    key);
		}
		for (int i = 0; i < cfg->nlogs; i++) {
			if (strcmp(cfg->logs[i].type, type) == 0) {
				slot = &cfg->logs[i];
			}
		}
		if (slot == NULL) {
			if (cfg->nlogs >= AGENT_MAX_LOGS) {
				return fail(err, errlen,
					    "more than %d log types",
					    AGENT_MAX_LOGS);
			}
			slot = &cfg->logs[cfg->nlogs++];
			slot->type = strdup(type);
		}
		slot->command = value[0] == '!';
		set_str(&slot->source, value + (slot->command ? 1 : 0));
		return 0;
	}
	return 1; /* unknown */
}

static char *trim(char *s)
{
	char *end;

	while (*s == ' ' || *s == '\t') {
		s++;
	}
	end = s + strlen(s);
	while (end > s && (end[-1] == ' ' || end[-1] == '\t' ||
			   end[-1] == '\r' || end[-1] == '\n')) {
		*--end = '\0';
	}
	return s;
}

int config_parse_text(struct agent_config *cfg, const char *text,
		      const char *origin, char *err, size_t errlen)
{
	const char *p = text;
	int lineno = 0;

	while (*p != '\0') {
		const char *nl = strchr(p, '\n');
		size_t len = (nl != NULL) ? (size_t)(nl - p) : strlen(p);
		char line[AGENT_LINE_MAX + 1];
		char reason[160];
		char *key, *value, *eq;
		int rc;

		lineno++;
		if (len > AGENT_LINE_MAX) {
			return fail(err, errlen,
				    "%s:%d: the line is longer than %d bytes",
				    origin, lineno, AGENT_LINE_MAX);
		}
		memcpy(line, p, len);
		line[len] = '\0';
		p += len + (nl != NULL ? 1 : 0);

		key = trim(line);
		if (*key == '\0' || *key == '#') {
			continue;
		}
		eq = strchr(key, '=');
		if (eq == NULL) {
			return fail(err, errlen, "%s:%d: expected key = value",
				    origin, lineno);
		}
		*eq = '\0';
		value = trim(eq + 1);
		key = trim(key);
		if (*key == '\0') {
			return fail(err, errlen, "%s:%d: the key is empty",
				    origin, lineno);
		}
		rc = config_set(cfg, key, value, reason, sizeof(reason));
		if (rc < 0) {
			return fail(err, errlen, "%s:%d: %s", origin, lineno,
				    reason);
		}
		if (rc > 0) {
			fprintf(stderr,
				"tiny-edge: %s:%d: unknown key \"%s\" "
				"(ignored)\n",
				origin, lineno, key);
			cfg->warnings++;
		}
	}
	return 0;
}

int config_load_file(struct agent_config *cfg, const char *path,
		     bool required, char *err, size_t errlen)
{
	FILE *f = fopen(path, "re");
	char *text;
	long size;
	int rc;

	if (f == NULL) {
		if (errno == ENOENT && !required) {
			fprintf(stderr,
				"tiny-edge: no configuration file at %s; "
				"using the defaults and the flags\n",
				path);
			return 0;
		}
		return fail(err, errlen, "%s: %s", path, strerror(errno));
	}
	if (fseek(f, 0, SEEK_END) != 0 || (size = ftell(f)) < 0 ||
	    size > 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return fail(err, errlen, "%s: not a readable file of at most "
			    "1 MiB", path);
	}
	text = malloc((size_t)size + 1);
	if (text == NULL) {
		fclose(f);
		return fail(err, errlen, "%s: out of memory", path);
	}
	if (fread(text, 1, (size_t)size, f) != (size_t)size) {
		free(text);
		fclose(f);
		return fail(err, errlen, "%s: read error", path);
	}
	text[size] = '\0';
	fclose(f);
	if (strlen(text) != (size_t)size) {
		free(text);
		return fail(err, errlen, "%s: the file holds a NUL byte", path);
	}
	rc = config_parse_text(cfg, text, path, err, errlen);
	free(text);
	return rc;
}

/* --- The command line ---------------------------------------------------- */

static const struct option long_options[] = {
	{ "config", required_argument, NULL, 'c' },
	{ "state-dir", required_argument, NULL, 's' },
	{ "tenant", required_argument, NULL, 't' },
	{ "one-time-password", required_argument, NULL, 'o' },
	{ "device-id", required_argument, NULL, 'd' },
	{ "interface", required_argument, NULL, 'i' },
	{ "log-level", required_argument, NULL, 'l' },
	{ "syslog", no_argument, NULL, 'S' },
	{ "check", no_argument, NULL, 'C' },
	{ "version", no_argument, NULL, 'V' },
	{ "help", no_argument, NULL, 'h' },
	{ NULL, 0, NULL, 0 },
};

int config_parse_args(struct agent_options *opt, int argc, char **argv)
{
	int c;

	memset(opt, 0, sizeof(*opt));
	optind = 1;
	opterr = 1;
	while ((c = getopt_long(argc, argv, "c:s:t:o:d:i:l:h", long_options,
				NULL)) != -1) {
		switch (c) {
		case 'c':
			opt->config_path = optarg;
			opt->config_given = true;
			break;
		case 's':
			opt->state_dir = optarg;
			break;
		case 't':
			opt->c8y_url = optarg;
			break;
		case 'o':
			free(opt->otp);
			opt->otp = strdup(optarg);
			/* /proc/<pid>/cmdline is readable by every user. */
			memset(optarg, 'x', strlen(optarg));
			break;
		case 'd':
			opt->device_id = optarg;
			break;
		case 'i':
			opt->interface = optarg;
			break;
		case 'l':
			opt->log_level = optarg;
			break;
		case 'S':
			opt->syslog = true;
			break;
		case 'C':
			opt->check = true;
			break;
		case 'V':
			opt->version = true;
			break;
		case 'h':
			opt->help = true;
			break;
		default:
			return -1;
		}
	}
	if (optind < argc) {
		fprintf(stderr, "tiny-edge: unexpected argument \"%s\"\n",
			argv[optind]);
		return -1;
	}
	return 0;
}

int config_apply(struct agent_config *cfg, const struct agent_options *opt,
		 char *err, size_t errlen)
{
	const char *env_otp = getenv("TINY_EDGE_OTP");

	if (env_otp != NULL && env_otp[0] != '\0') {
		set_str(&cfg->otp, env_otp);
	}
	/* Not for the commands the agent runs. */
	(void)unsetenv("TINY_EDGE_OTP");
	if (opt->state_dir != NULL) {
		set_str(&cfg->state_dir, opt->state_dir);
	}
	if (opt->c8y_url != NULL) {
		set_str(&cfg->c8y_url, opt->c8y_url);
	}
	if (opt->otp != NULL) {
		set_str(&cfg->otp, opt->otp);
	}
	if (opt->device_id != NULL) {
		set_str(&cfg->device_id, opt->device_id);
	}
	if (opt->interface != NULL) {
		set_str(&cfg->interface, opt->interface);
	}
	if (opt->log_level != NULL) {
		int level = config_log_level(opt->log_level);

		if (level == 0) {
			return fail(err, errlen,
				    "--log-level must be error, warning, info, "
				    "or debug");
		}
		cfg->log_level = level;
	}
	if (opt->syslog) {
		cfg->syslog = true;
	}
	return 0;
}

const char *config_fw_reboot_command(const struct agent_config *cfg)
{
	if (cfg->fw_reboot_command != NULL) {
		return strcmp(cfg->fw_reboot_command, "none") == 0
			       ? NULL
			       : cfg->fw_reboot_command;
	}
	return cfg->restart_command;
}

int config_validate(const struct agent_config *cfg, char *err, size_t errlen)
{
	if (cfg->state_dir == NULL || cfg->state_dir[0] != '/') {
		return fail(err, errlen,
			    "agent.state_dir must be an absolute path");
	}
	if (cfg->local_socket != NULL && cfg->local_socket[0] != '\0') {
		if (cfg->local_socket[0] != '/') {
			return fail(err, errlen,
				    "local.socket must be an absolute path");
		}
		/* sockaddr_un's sun_path */
		if (strlen(cfg->local_socket) >= 108) {
			return fail(err, errlen,
				    "local.socket is longer than 107 bytes");
		}
		/* Its directory is opened to local.group: never the state
		 * directory, which holds the key and the device's files. */
		if (path_within(cfg->local_socket, cfg->state_dir)) {
			return fail(err, errlen,
				    "local.socket must not be in "
				    "agent.state_dir: its directory is opened "
				    "to local.group");
		}
	}
	if (cfg->vitals_disk != NULL && cfg->vitals_disk[0] != '/') {
		return fail(err, errlen, "vitals.disk must be an absolute path");
	}
	if (cfg->fw_handler != NULL) {
		if (cfg->fw_handler[0] != '/') {
			return fail(err, errlen,
				    "firmware.handler must be an absolute "
				    "path, without arguments");
		}
		if (cfg->fw_install_command != NULL ||
		    cfg->fw_commit_command != NULL ||
		    cfg->fw_rollback_command != NULL) {
			return fail(err, errlen,
				    "firmware.handler replaces "
				    "firmware.install_command, "
				    "commit_command, and rollback_command: set "
				    "one or the other");
		}
	}
	if ((cfg->fw_install_command != NULL || cfg->fw_handler != NULL) &&
	    cfg->fw_reboot_command == NULL && cfg->restart_command == NULL) {
		/* An A/B installer only takes effect at a reboot: starting the
		 * agent again would see the old version, report the update
		 * as rolled back, and leave the bootloader set to the new
		 * image. */
		return fail(err, errlen,
			    "firmware.%s needs a reboot: set "
			    "restart.command or firmware.reboot_command, or "
			    "firmware.reboot_command = none for an installer "
			    "that takes effect without one",
			    cfg->fw_handler != NULL ? "handler"
						    : "install_command");
	}
	if (cfg->fw_image_dir != NULL && cfg->fw_image_dir[0] != '/') {
		return fail(err, errlen,
			    "firmware.image_dir must be an absolute path");
	}
	if (cfg->otp != NULL && strlen(cfg->otp) > 64) {
		return fail(err, errlen,
			    "the one-time password is longer than 64 "
			    "characters");
	}
	return 0;
}

/* --- The restart command line -------------------------------------------- */

/* getopt_long() takes any unambiguous prefix of a long option, and
 * "one-time-password" is the only one that starts with 'o'. */
static bool is_otp_long(const char *a, bool *with_value)
{
	static const char full[] = "--one-time-password";
	size_t len = strcspn(a, "=");

	if (len < 3 || len > sizeof(full) - 1 || strncmp(a, full, len) != 0) {
		return false;
	}
	*with_value = a[len] == '=';
	return true;
}

char **config_restart_argv(int argc, char **argv)
{
	char **out = calloc((size_t)argc + 1, sizeof(*out));
	int n = 0;

	if (out == NULL) {
		return NULL;
	}
	for (int i = 0; i < argc; i++) {
		const char *a = argv[i];

		if (i > 0 && strcmp(a, "--") == 0) {
			/* Everything after it is an operand. */
			for (; i < argc; i++) {
				out[n++] = argv[i];
			}
			break;
		}
		bool with_value = false;

		if (i > 0 && is_otp_long(a, &with_value)) {
			i += with_value ? 0 : 1; /* and its value */
			continue;
		}
		if (i > 0 && strcmp(a, "-o") == 0) {
			i++; /* and its value */
			continue;
		}
		if (i > 0 && strncmp(a, "-o", 2) == 0) {
			continue; /* -o<otp> */
		}
		out[n++] = argv[i];
	}
	return out;
}

bool config_remote_access_allowed(const char *list, const char *host,
				  const uint8_t ipv4[4], uint16_t port)
{
	const char *p = list;
	char ip[16];

	if (p == NULL) {
		return true; /* the build's policy alone */
	}
	snprintf(ip, sizeof(ip), "%u.%u.%u.%u", ipv4[0], ipv4[1], ipv4[2],
		 ipv4[3]);
	while (*p != '\0') {
		size_t len = strcspn(p, ",");
		char entry[128], *s, *colon, *end;
		unsigned long want;
		size_t e;

		snprintf(entry, sizeof(entry), "%.*s", (int)len, p);
		p += len + (p[len] == ',' ? 1 : 0);
		s = entry + strspn(entry, " \t");
		e = strlen(s);
		while (e > 0 && (s[e - 1] == ' ' || s[e - 1] == '\t')) {
			s[--e] = '\0';
		}
		colon = strrchr(s, ':');
		if (colon == NULL || colon == s) {
			continue; /* "none", or not host:port */
		}
		*colon = '\0';
		errno = 0;
		want = strtoul(colon + 1, &end, 10);
		if (errno != 0 || end == colon + 1 || *end != '\0' ||
		    want == 0 || want > 65535) {
			continue;
		}
		if (want == port && host != NULL &&
		    (strcasecmp(s, host) == 0 || strcmp(s, ip) == 0)) {
			return true;
		}
	}
	return false;
}
