/* SPDX-License-Identifier: Apache-2.0
 *
 * tiny-edge: the thin-edge.io client as a small, standalone Linux daemon.
 *
 *   tiny-edge [flags]              run the daemon, in the foreground
 *   tiny-edge --check [flags]      print the settings in effect and exit
 *   tiny-edge --version
 *   tiny-edge publish <line...>    send telemetry to a running daemon
 *
 * The client's threads connect and run the operations. The main thread
 * only waits on the signal pipe and the local socket, and sends the
 * device's vitals on an interval.
 */

#include "config.h"
#include "identity.h"
#include "local.h"
#include "logs.h"
#include "tedge_fw_state.h"
#include "vitals.h"

#include <tedge/linux.h>
#include <tedge/posix.h>
#include <tedge/tedge.h>

#include <psa/crypto.h>

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#ifndef TINY_EDGE_VERSION
#define TINY_EDGE_VERSION "0.0.0"
#endif
#ifndef AGENT_DEVICE_TYPE
#define AGENT_DEVICE_TYPE "tiny-edge-linux"
#endif
#ifndef AGENT_LOG_LIMIT
#define AGENT_LOG_LIMIT 8000
#endif

#define LOG_ERR_ 1
#define LOG_WRN_ 2
#define LOG_INF_ 3

#define alog(level, ...) tedge_posix_log((level), "agent: " __VA_ARGS__)

static struct agent_config cfg;
static struct agent_options opt;
static char **restart_argv;
static int sig_pipe[2] = { -1, -1 };
static int local_fd = -1;
static volatile sig_atomic_t restarting;
/* The new image's verify step runs (the client's thread only). */
static bool verifying;

static char fw_name[48];
static char fw_version[32];
static char model[48];
static char device_id[64];
#if defined(AGENT_LOG_UPLOAD)
static struct log_source log_sources[AGENT_MAX_LOGS];
#endif

/* --- Logging --------------------------------------------------------------- */

static void syslog_line(int level, const char *message)
{
	static const int prio[] = { LOG_ERR, LOG_ERR, LOG_WARNING, LOG_INFO,
				    LOG_DEBUG };

	syslog(prio[(level >= 0 && level <= 4) ? level : 3], "%s", message);
}

/* --- Signals (the pipe) ------------------------------------------------------ */

_Noreturn static void stop_and_exit(void);

/* Waits up to @p ms for a signal on the pipe. SIGHUP is logged and
 * ignored. @return true when SIGTERM or SIGINT arrived. */
static bool wait_stop_signal(int ms)
{
	struct pollfd pfd = { .fd = sig_pipe[0], .events = POLLIN };
	char sig;

	if (sig_pipe[0] < 0) {
		(void)poll(NULL, 0, ms);
		return false;
	}
	if (poll(&pfd, 1, ms) <= 0) {
		return false;
	}
	while (read(sig_pipe[0], &sig, 1) == 1) {
		if (sig == SIGHUP) {
			alog(LOG_INF_, "SIGHUP ignored: the configuration is "
			     "read at start only");
			continue;
		}
		return true;
	}
	return false;
}

/* --- Restart ---------------------------------------------------------------- */

/* The command a reset runs now: the firmware reboot while an update is
 * between its install and its confirm, else restart.command. NULL: the
 * agent only starts again. */
static const char *reset_command(void)
{
	if (tedge_linux_fw_reboot_due()) {
		return config_fw_reboot_command(&cfg);
	}
	return cfg.restart_command;
}

_Noreturn static void restart(const char *command)
{
	if (command != NULL) {
		struct tedge_linux_cmd cmd = {
			.command = command,
			.timeout_s = 60,
			.out_fd = -1,
			.name = "restart",
		};
		int rc;

		restarting = 1;
		alog(LOG_INF_, "restart: running \"%s\"", command);
		rc = tedge_linux_run(&cmd);
		if (rc == 0) {
			/* reboot returns before the system stops. SIGTERM
			 * from the shutdown ends the agent (main loop). */
			alog(LOG_INF_, "restart: waiting up to %u s for the "
			     "system to stop the agent",
			     cfg.restart_timeout);
			/* This may be the main thread (the firmware start-up
			 * check) or the client's: either way the shutdown's
			 * SIGTERM ends the process at once. */
			for (unsigned int i = 0; i < cfg.restart_timeout; i++) {
				if (wait_stop_signal(1000)) {
					stop_and_exit();
				}
			}
			alog(LOG_ERR_, "restart: the system did not stop the "
			     "agent within %u s; starting the agent again",
			     cfg.restart_timeout);
		} else {
			alog(LOG_ERR_, "restart: the command failed (%d); "
			     "starting the agent again", rc);
		}
	}
	/* The local socket is not closed here, as this may be the client's
	 * thread while the main thread uses it: it is close-on-exec, and the
	 * new process removes the old path and binds it again. */
	tedge_linux_reexec(restart_argv);
}

static void on_reset(void *user_data)
{
	(void)user_data;
	restart(reset_command());
}

/* The program of a command: its first word, found as the shell would. */
static bool program_runs(const char *command, char *prog, size_t len)
{
	size_t n = strcspn(command + strspn(command, " \t"), " \t");
	const char *start = command + strspn(command, " \t");
	const char *path;

	snprintf(prog, len, "%.*s", (int)n, start);
	if (prog[0] == '\0') {
		return false;
	}
	if (strchr(prog, '/') != NULL) {
		return access(prog, X_OK) == 0;
	}
	path = getenv("PATH");
	if (path == NULL) {
		path = "/usr/sbin:/usr/bin:/sbin:/bin";
	}
	while (*path != '\0') {
		size_t dlen = strcspn(path, ":");
		char full[PATH_MAX];

		snprintf(full, sizeof(full), "%.*s/%s", (int)dlen, path, prog);
		if (access(full, X_OK) == 0) {
			return true;
		}
		path += dlen + (path[dlen] == ':' ? 1 : 0);
	}
	/* A shell builtin or a function cannot be checked here: let it
	 * run, and the restart falls back if it fails. */
	return strcmp(prog, "exec") == 0;
}

static int on_restart_request(char *reason, size_t len, void *user_data)
{
	const char *command = reset_command();
	char prog[128];

	(void)user_data;
	if (verifying) {
		/* The bootloader could take it for a failed boot. */
		snprintf(reason, len, "a firmware update is being verified");
		return -EBUSY;
	}
	if (command != NULL && !program_runs(command, prog, sizeof(prog))) {
		snprintf(reason, len, "the restart command's program (%s) is "
			 "not executable on this device", prog);
		return -ENOENT;
	}
	return 0;
}

/* --- Firmware update -------------------------------------------------------- */

#if defined(AGENT_FIRMWARE)
static int on_firmware_request(const char *name, const char *version,
			       char *reason, size_t len, void *user_data)
{
	(void)user_data;
	return tedge_linux_fw_check(name, version, reason, len);
}

static int on_firmware_source(const char *url, void *user_data)
{
	(void)user_data;
	return tedge_linux_fw_source(url);
}

static int on_firmware_reason(char *reason, size_t len, void *user_data)
{
	(void)user_data;
	return tedge_linux_fw_reason(reason, len);
}

/* The image is refused: roll it back now rather than at the deadline, once
 * the operation's failure has left. */
static void *refused_thread(void *arg)
{
	(void)arg;
	sleep(5);
	alog(LOG_WRN_, "firmware: restarting to roll the image back");
	on_reset(NULL);
	return NULL;
}

static int on_firmware_confirm_check(void *user_data)
{
	static bool resetting;
	int ret = tedge_linux_fw_verify();
	pthread_t thread;

	(void)user_data;
	verifying = ret == -EAGAIN;
	if (ret != 0 && ret != -EAGAIN && !resetting) {
		resetting = pthread_create(&thread, NULL, refused_thread,
					   NULL) == 0;
		if (resetting) {
			(void)pthread_detach(thread);
		}
	}
	return ret;
}
#endif

/* --- Remote access ---------------------------------------------------------- */

static bool on_remote_access_allow(const struct tedge_remote_target *t,
				   void *user_data)
{
	(void)user_data;
	return config_remote_access_allowed(cfg.remote_access_allow, t->host,
					    t->ipv4, t->port);
}

/* --- Onboarding --------------------------------------------------------------- */

static void state_path(char *buf, size_t len, const char *name)
{
	snprintf(buf, len, "%s/%s", cfg.state_dir, name);
}

static int write_private(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW,
		      0600);
	size_t len = strlen(text);
	bool ok;

	if (fd < 0) {
		return -errno;
	}
	(void)fchmod(fd, 0600);
	ok = write(fd, text, len) == (ssize_t)len;
	(void)close(fd);
	return ok ? 0 : -EIO;
}

static void on_state(enum tedge_state state, void *user_data)
{
	(void)user_data;
	if (state == TEDGE_STATE_AWAITING_REGISTRATION) {
		char url[256], path[PATH_MAX], text[260];

		if (tedge_registration_url(url, sizeof(url)) <= 0) {
			return;
		}
		/* It carries a one-time password: not for the log. */
		state_path(path, sizeof(path), "registration-url");
		snprintf(text, sizeof(text), "%s\n", url);
		if (write_private(path, text) == 0) {
			alog(LOG_INF_, "register this device in Cumulocity: "
			     "the registration URL is in %s", path);
		}
		if (isatty(STDERR_FILENO)) {
			fprintf(stderr, "register this device: %s\n", url);
		}
	}
}

static void sha256_hex(const char *text, char out[65])
{
	uint8_t hash[32];
	size_t len = 0;

	out[0] = '\0';
	if (psa_crypto_init() != PSA_SUCCESS ||
	    psa_hash_compute(PSA_ALG_SHA_256, (const uint8_t *)text,
			     strlen(text), hash, sizeof(hash),
			     &len) != PSA_SUCCESS ||
	    len != sizeof(hash)) {
		return;
	}
	for (int i = 0; i < 32; i++) {
		snprintf(out + 2 * i, 3, "%02x", hash[i]);
	}
}

/* A one-time password re-onboards the device (the certificate is
 * discarded), so it is applied once: again only when it changes. */
static void apply_otp(void)
{
	char path[PATH_MAX], hash[65], stored[80] = "";
	FILE *f;
	int ret;

	if (cfg.otp == NULL) {
		return;
	}
	sha256_hex(cfg.otp, hash);
	if (hash[0] == '\0') {
		/* Without the hash it cannot be applied only once: applied at
		 * every start, it would re-onboard the device each time. */
		alog(LOG_ERR_, "the one-time password is not applied: its hash "
		     "could not be computed");
		return;
	}
	state_path(path, sizeof(path), "otp-applied");
	f = fopen(path, "re");
	if (f != NULL) {
		if (fgets(stored, sizeof(stored), f) == NULL) {
			stored[0] = '\0';
		}
		fclose(f);
		stored[strcspn(stored, "\r\n")] = '\0';
	}
	if (strcmp(stored, hash) == 0) {
		return; /* applied already */
	}
	ret = tedge_set_enroll_otp(cfg.otp);
	if (ret != 0) {
		alog(LOG_ERR_, "the one-time password was not accepted (%d)",
		     ret);
		return;
	}
	alog(LOG_INF_, "a new one-time password is set: the device enrolls "
	     "with it");
	{
		char line[70];

		snprintf(line, sizeof(line), "%s\n", hash);
		(void)write_private(path, line);
	}
}

/* --- Identity and firmware --------------------------------------------------- */

static bool printable_name(const char *s)
{
	for (; *s != '\0'; s++) {
		if ((unsigned char)*s < 0x21 || (unsigned char)*s > 0x7e ||
		    *s == ',' || *s == '"' || *s == '\\') {
			return false;
		}
	}
	return true;
}

/* The firmware name and version, once at start. @return 0, or the exit
 * status. */
static int work_out_firmware(char *err, size_t errlen)
{
	char text[2048], os_id[48] = "", os_version[64] = "";
	FILE *f = fopen("/etc/os-release", "re");

	if (f == NULL) {
		f = fopen("/usr/lib/os-release", "re");
	}
	if (f != NULL) {
		size_t n = fread(text, 1, sizeof(text) - 1, f);

		text[n] = '\0';
		fclose(f);
		identity_os_release(text, os_id, sizeof(os_id), os_version,
				    sizeof(os_version));
	}

	if (cfg.fw_version_command != NULL) {
		char out[128];
		struct tedge_linux_cmd cmd = {
			.command = cfg.fw_version_command,
			.timeout_s = 30,
			.out_fd = -1,
			.out = out,
			.out_len = sizeof(out),
			.name = "version",
		};
		int rc = tedge_linux_run(&cmd);

		out[strcspn(out, "\r\n")] = '\0';
		if (rc != 0 || out[0] == '\0') {
			/* No fallback: another source could give another
			 * version, and flip an update's outcome. */
			snprintf(err, errlen,
				 "firmware.version_command failed (%d) or "
				 "printed nothing", rc);
			return AGENT_EXIT_TEMPFAIL;
		}
		if (strlen(out) >= sizeof(fw_version) ||
		    !fw_version_valid(out)) {
			snprintf(err, errlen,
				 "firmware.version_command printed \"%.40s\": a "
				 "version is 1 to 31 letters, digits, or "
				 "\".+-_~\"", out);
			return AGENT_EXIT_CONFIG;
		}
		memcpy(fw_version, out, strlen(out) + 1);
	} else if (cfg.fw_version != NULL) {
		if (!fw_version_valid(cfg.fw_version)) {
			snprintf(err, errlen,
				 "firmware.version: a version is 1 to 31 "
				 "letters, digits, or \".+-_~\"");
			return AGENT_EXIT_CONFIG;
		}
		memcpy(fw_version, cfg.fw_version, strlen(cfg.fw_version) + 1);
	} else if (fw_version_valid(os_version) &&
		   strlen(os_version) < sizeof(fw_version)) {
		memcpy(fw_version, os_version, strlen(os_version) + 1);
	} else {
		snprintf(fw_version, sizeof(fw_version), "%s", TINY_EDGE_VERSION);
	}

	if (cfg.fw_name != NULL) {
		if (strlen(cfg.fw_name) >= sizeof(fw_name) ||
		    !printable_name(cfg.fw_name)) {
			snprintf(err, errlen,
				 "firmware.name: 1 to 47 printable characters "
				 "without spaces, commas, or quotes");
			return AGENT_EXIT_CONFIG;
		}
		snprintf(fw_name, sizeof(fw_name), "%s", cfg.fw_name);
	} else if (os_id[0] != '\0' && printable_name(os_id)) {
		snprintf(fw_name, sizeof(fw_name), "%s", os_id);
	} else {
		snprintf(fw_name, sizeof(fw_name), "tiny-edge");
	}
	return 0;
}

static int mkdirs(const char *path, mode_t mode)
{
	char tmp[PATH_MAX];

	if (snprintf(tmp, sizeof(tmp), "%s", path) >= (int)sizeof(tmp)) {
		return -ENAMETOOLONG;
	}
	for (char *p = tmp + 1;; p++) {
		if (*p == '/' || *p == '\0') {
			char c = *p;

			*p = '\0';
			if (mkdir(tmp, mode) != 0 && errno != EEXIST) {
				return -errno;
			}
			*p = c;
			if (c == '\0') {
				break;
			}
		}
	}
	return 0;
}

/* --- Checks ------------------------------------------------------------------- */

/* Warnings about likely mistakes, for --check and the start. */
static int warn_config(const char *config_path)
{
	struct stat st;
	char why[PATH_MAX + 64];
	int warnings = 0;

	if (cfg.file_has_secret && config_path != NULL &&
	    stat(config_path, &st) == 0 && (st.st_mode & 0044) != 0) {
		struct group *gr = getgrnam(cfg.local_group ? cfg.local_group
							   : "");

		alog(LOG_WRN_, "%s holds a secret and can be read by %s: make "
		     "it 0600", config_path,
		     (st.st_mode & 0004) ? "every user"
		     : (gr != NULL && gr->gr_gid == st.st_gid)
			     ? "local.group, which may only send telemetry"
			     : "its group");
		warnings++;
	}
	for (int i = 0; i < cfg.nlogs; i++) {
		if (cfg.logs[i].command) {
			continue;
		}
		if (!logs_check_path(cfg.logs[i].source, why, sizeof(why))) {
			alog(LOG_WRN_, "log.%s: %s; it is not offered",
			     cfg.logs[i].type, why);
			warnings++;
		} else if (why[0] != '\0') {
			alog(LOG_WRN_, "log.%s: %s", cfg.logs[i].type, why);
			warnings++;
		}
	}
	if (cfg.restart_command != NULL) {
		char prog[128];

		if (!program_runs(cfg.restart_command, prog, sizeof(prog))) {
			alog(LOG_WRN_, "restart.command: %s is not executable",
			     prog);
			warnings++;
		}
	}
#if defined(AGENT_FIRMWARE)
	if (cfg.fw_handler != NULL &&
	    tedge_linux_fw_handler_ok(cfg.fw_handler, why, sizeof(why)) != 0) {
		alog(LOG_WRN_, "%s: each firmware update fails", why);
		warnings++;
	}
	if (cfg.fw_install_command == NULL && cfg.fw_handler == NULL) {
		alog(LOG_WRN_, "firmware update is offered to Cumulocity but not "
		     "configured (firmware.handler or "
		     "firmware.install_command): each request fails before "
		     "the download");
		warnings++;
	} else if (cfg.fw_version_command == NULL && cfg.fw_version != NULL) {
		alog(LOG_WRN_, "firmware.version is a fixed string: a new "
		     "image must change it, or every update looks rolled "
		     "back; prefer firmware.version_command");
		warnings++;
	}
#endif
	return warnings;
}

static const char *shown(const char *s)
{
	return s != NULL ? s : "(not set)";
}

static void print_check(void)
{
	printf("tiny-edge %s (tedge %s)\n", TINY_EDGE_VERSION, tedge_version());
	printf("agent.state_dir = %s\n", cfg.state_dir);
	printf("agent.log_level = %s\n", config_log_level_name(cfg.log_level));
	printf("agent.log = %s\n", cfg.syslog ? "syslog" : "stderr");
	printf("c8y.url = %s\n", shown(cfg.c8y_url));
	printf("c8y.one_time_password = %s\n", cfg.otp ? "(set)" : "(not set)");
	printf("c8y.bootstrap_user = %s\n", shown(cfg.bootstrap_user));
	printf("c8y.bootstrap_password = %s\n",
	       cfg.bootstrap_password ? "(set)" : "(not set)");
	printf("device.id = %s\n", device_id[0] ? device_id : "(no MAC yet)");
	printf("device.name = %s\n", shown(cfg.device_name));
	if (cfg.device_type != NULL) {
		printf("device.type = %s\n", cfg.device_type);
	} else {
		printf("device.type = %s (the build's default)\n",
		       AGENT_DEVICE_TYPE);
	}
	printf("device.interface = %s\n", shown(cfg.interface));
	printf("device.model = %s\n", model[0] ? model : "(the machine type)");
	printf("vitals.interval = %u\n", cfg.vitals_interval);
	printf("vitals.disk = %s\n", shown(cfg.vitals_disk));
	for (int i = 0; i < cfg.nlogs; i++) {
		printf("log.%s = %s%s\n", cfg.logs[i].type,
		       cfg.logs[i].command ? "!" : "", cfg.logs[i].source);
	}
	printf("restart.command = %s\n", shown(cfg.restart_command));
	printf("restart.timeout = %u\n", cfg.restart_timeout);
	printf("firmware.name = %s (Cumulocity's firmware name must match)\n",
	       fw_name);
	printf("firmware.version = %s (Cumulocity's firmware version must "
	       "match)\n", fw_version);
	printf("firmware.handler = %s\n", shown(cfg.fw_handler));
	printf("firmware.download = %s\n", cfg.fw_proxy ? "proxy" : "file");
	printf("firmware.install_command = %s\n", shown(cfg.fw_install_command));
	printf("firmware.commit_command = %s\n", shown(cfg.fw_commit_command));
	printf("firmware.rollback_command = %s\n",
	       shown(cfg.fw_rollback_command));
	printf("firmware.reboot_command = %s\n",
	       config_fw_reboot_command(&cfg)
		       ? config_fw_reboot_command(&cfg)
		       : "none (the agent starts again)");
	printf("shell.allow = %s\n",
	       cfg.shell_allow ? cfg.shell_allow : "(none: every command is "
						  "refused)");
	printf("remote_access.allow = %s\n",
	       cfg.remote_access_allow ? cfg.remote_access_allow
				       : "(the build's policy)");
	printf("local.socket = %s\n",
	       (cfg.local_socket && cfg.local_socket[0]) ? cfg.local_socket
							 : "(off)");
	printf("local.group = %s\n", shown(cfg.local_group));
}

static void usage(void)
{
	fprintf(stderr,
		"usage: tiny-edge [options]\n"
		"       tiny-edge publish [-s socket] <line...>\n"
		"\n"
		"  -c, --config <path>       configuration file (default "
		AGENT_DEFAULT_CONFIG ")\n"
		"  -s, --state-dir <path>    agent.state_dir\n"
		"  -t, --tenant <host>       c8y.url\n"
		"  -o, --one-time-password <otp>\n"
		"                            c8y.one_time_password (set-up by "
		"hand only; TINY_EDGE_OTP also works)\n"
		"  -d, --device-id <id>      device.id\n"
		"  -i, --interface <name>    device.interface\n"
		"  -l, --log-level <level>   error, warning, info, or debug\n"
		"      --syslog              log to syslog (agent.log = syslog)\n"
		"      --check               print the settings in effect and "
		"exit\n"
		"      --version             print the version and exit\n"
		"  -h, --help                print this help and exit\n");
}

/* --- Signals ------------------------------------------------------------------- */

static void on_signal(int signo)
{
	int saved = errno;
	char c = (char)signo;
	/* A full pipe already holds a signal for the loop: nothing lost. */
	ssize_t n = write(sig_pipe[1], &c, 1);

	(void)n;
	errno = saved;
}

static int setup_signals(void)
{
	struct sigaction sa;

	if (pipe(sig_pipe) != 0) {
		return -errno;
	}
	for (int i = 0; i < 2; i++) {
		(void)fcntl(sig_pipe[i], F_SETFD, FD_CLOEXEC);
		(void)fcntl(sig_pipe[i], F_SETFL, O_NONBLOCK);
	}
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sa.sa_flags = SA_RESTART;
	(void)sigemptyset(&sa.sa_mask);
	(void)sigaction(SIGTERM, &sa, NULL);
	(void)sigaction(SIGINT, &sa, NULL);
	(void)sigaction(SIGHUP, &sa, NULL);
	/* The commands' exit statuses need waitpid(): an ignored SIGCHLD,
	 * inherited from the parent across exec, would have the kernel reap
	 * them, and lose every status. */
	sa.sa_handler = SIG_DFL;
	sa.sa_flags = 0;
	(void)sigaction(SIGCHLD, &sa, NULL);
	/* A log reader that went away (a closed standard error) must not end
	 * the agent. Commands get the default back (tedge_linux_run()). */
	sa.sa_handler = SIG_IGN;
	(void)sigaction(SIGPIPE, &sa, NULL);
	return 0;
}

/* --- The daemon ----------------------------------------------------------------- */

static int64_t mono_s(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec;
}

_Noreturn static void stop_and_exit(void)
{
	if (restarting) {
		/* The system is shutting down after the restart command: the
		 * core's restart marker stays, so the operation is reported
		 * after the reboot. The client's thread is waiting in the
		 * restart, so it is not joined. */
		alog(LOG_INF_, "stopping for the system's restart");
	} else {
		int ret;

		alog(LOG_INF_, "stopping");
		/* The commands first (an install, a shell command), so the
		 * client's thread is not held in one, and none runs on as an
		 * orphan. */
		tedge_linux_stop_commands();
		ret = tedge_stop();
		if (ret != 0 && ret != -EALREADY) {
			alog(LOG_WRN_, "the client did not stop in time (%d)",
			     ret);
		}
	}
	local_close(local_fd, cfg.local_socket);
	(void)fflush(NULL);
	_exit(0);
}

static void register_logs(void)
{
#if defined(AGENT_LOG_UPLOAD)
	for (int i = 0; i < cfg.nlogs; i++) {
		struct log_source *src = &log_sources[i];
		char why[PATH_MAX + 64];
		int ret;

		if (!cfg.logs[i].command &&
		    !logs_check_path(cfg.logs[i].source, why, sizeof(why))) {
			continue; /* warned already */
		}
		src->type = cfg.logs[i].type;
		src->source = cfg.logs[i].source;
		src->command = cfg.logs[i].command;
		src->state_dir = cfg.state_dir;
		src->limit = AGENT_LOG_LIMIT;
		ret = tedge_register_log_type(src->type, logs_reader, src);
		if (ret != 0) {
			alog(LOG_WRN_, "log.%s: not offered (%d): the build "
			     "has room for fewer log types", src->type, ret);
		}
	}
#endif
}

static int run_daemon(const char *config_path)
{
	static struct tedge_hooks hooks = {
		.on_state = on_state,
		.restart_request = on_restart_request,
		.remote_access_allow = on_remote_access_allow,
#if defined(AGENT_FIRMWARE)
		.firmware_confirm_check = on_firmware_confirm_check,
		.firmware_request = on_firmware_request,
		.firmware_reason = on_firmware_reason,
		.firmware_source = on_firmware_source,
#endif
		.reset = on_reset,
	};
	struct tedge_posix_config pcfg = { 0 };
	struct tedge_linux_fw_config fw = { 0 };
	struct tedge_identity id = { 0 };
	int64_t next_vitals;
	int ret;

	if (setup_signals() != 0) {
		fprintf(stderr, "tiny-edge: cannot set up signals\n");
		return AGENT_EXIT_TEMPFAIL;
	}
	if (cfg.syslog) {
		openlog("tiny-edge", LOG_PID, LOG_DAEMON);
		pcfg.log_line = syslog_line;
	}
	umask(027);
	ret = mkdirs(cfg.state_dir, 0700);
	if (ret != 0) {
		fprintf(stderr, "tiny-edge: %s: %s\n", cfg.state_dir,
			strerror(-ret));
		return AGENT_EXIT_TEMPFAIL;
	}
	(void)chmod(cfg.state_dir, 0700);

	pcfg.state_dir = cfg.state_dir;
	pcfg.interface = cfg.interface;
	pcfg.firmware_name = fw_name;
	pcfg.firmware_version = fw_version;
	pcfg.argv = restart_argv;
	pcfg.shell_allow_list = cfg.shell_allow != NULL ? cfg.shell_allow : "";
	pcfg.run_command = tedge_linux_run_command;
	pcfg.log_level = cfg.log_level;
	ret = tedge_posix_configure(&pcfg);
	if (ret != 0) {
		fprintf(stderr, "tiny-edge: the state directory %s: %s\n",
			cfg.state_dir, strerror(-ret));
		return AGENT_EXIT_TEMPFAIL;
	}
	alog(LOG_INF_, "tiny-edge %s: %s %s", TINY_EDGE_VERSION, fw_name,
	     fw_version);
	(void)warn_config(config_path);

	fw.state_dir = cfg.state_dir;
	fw.image_dir = cfg.fw_image_dir;
	fw.proxy = cfg.fw_proxy;
	fw.handler = cfg.fw_handler;
	fw.verify_timeout_s = cfg.fw_verify_timeout;
	fw.install_command = cfg.fw_install_command;
	fw.commit_command = cfg.fw_commit_command;
	fw.rollback_command = cfg.fw_rollback_command;
	fw.running_version = fw_version;
	fw.install_timeout_s = cfg.fw_install_timeout;
	fw.trial_boots = cfg.fw_trial_boots;
	fw.reboots = config_fw_reboot_command(&cfg) != NULL;
	ret = tedge_linux_fw_configure(&fw);
	if (ret == 0) {
		ret = tedge_linux_fw_start();
	}
	if (ret < 0) {
		alog(LOG_ERR_, "firmware: the start-up check failed (%d)", ret);
	} else if (ret == TEDGE_LINUX_FW_REBOOT) {
		restart(config_fw_reboot_command(&cfg));
	}
	if (wait_stop_signal(0)) {
		/* A stop during the start-up check (a rollback command). */
		alog(LOG_INF_, "stopping");
		return 0;
	}

	/* The id stays the same across boots: kept in the state directory
	 * once made. An interface can come up late, so wait a while. */
	for (int i = 0;; i++) {
		ret = identity_device_id(cfg.state_dir, cfg.device_id, "",
					 cfg.interface, device_id,
					 sizeof(device_id));
		if (ret == 0) {
			break;
		}
		if (i == 60) {
			alog(LOG_ERR_, "no network interface with a MAC address "
			     "to make the device id from: set device.id");
			return AGENT_EXIT_TEMPFAIL;
		}
		if (i == 0) {
			alog(LOG_INF_, "waiting for a network interface");
		}
		if (wait_stop_signal(1000)) {
			alog(LOG_INF_, "stopping");
			return 0;
		}
	}
	id.external_id = device_id;
	id.name = cfg.device_name;
	id.type = cfg.device_type;
	id.hardware_model = model[0] ? model : NULL;

	ret = tedge_init(&id, &hooks);
	if (ret != 0) {
		alog(LOG_ERR_, "the client did not start (%d)", ret);
		return AGENT_EXIT_TEMPFAIL;
	}
	if (cfg.c8y_url != NULL && tedge_set_c8y_url(cfg.c8y_url) != 0) {
		alog(LOG_ERR_, "c8y.url \"%s\" is not accepted", cfg.c8y_url);
		return AGENT_EXIT_CONFIG;
	}
	if (cfg.bootstrap_user != NULL || cfg.bootstrap_password != NULL) {
		ret = tedge_set_bootstrap_credentials(cfg.bootstrap_user,
						      cfg.bootstrap_password);
		if (ret == -ENOTSUP) {
			alog(LOG_WRN_, "c8y.bootstrap_*: this build enrolls "
			     "with certificates; ignored");
		}
	}
	apply_otp();
	register_logs();
	ret = tedge_start();
	if (ret != 0) {
		alog(LOG_ERR_, "the client did not start (%d)", ret);
		return AGENT_EXIT_TEMPFAIL;
	}

	if (cfg.local_socket != NULL && cfg.local_socket[0] != '\0') {
		local_fd = local_open(cfg.local_socket, cfg.local_group);
		if (local_fd < 0) {
			alog(LOG_ERR_, "local socket %s: %s; local programs "
			     "cannot send telemetry", cfg.local_socket,
			     strerror(-local_fd));
		} else {
			alog(LOG_INF_, "local socket: %s", cfg.local_socket);
		}
	}

	next_vitals = mono_s() + 30;
	for (;;) {
		struct pollfd pfd[2] = {
			{ .fd = sig_pipe[0], .events = POLLIN },
			{ .fd = local_fd, .events = POLLIN },
		};
		int timeout = -1;

		if (cfg.vitals_interval > 0) {
			int64_t left = next_vitals - mono_s();

			timeout = (left > 0) ? (int)(left * 1000) : 0;
		}
		ret = poll(pfd, local_fd >= 0 ? 2 : 1, timeout);
		if (ret < 0 && errno != EINTR) {
			alog(LOG_ERR_, "poll: %s", strerror(errno));
			sleep(1);
		}
		if (ret > 0 && (pfd[0].revents & POLLIN)) {
			char sig;

			while (read(sig_pipe[0], &sig, 1) == 1) {
				if (sig == SIGHUP) {
					alog(LOG_INF_, "SIGHUP ignored: the "
					     "configuration is read at start "
					     "only");
					continue;
				}
				stop_and_exit();
			}
		}
		if (ret > 0 && local_fd >= 0 && (pfd[1].revents & POLLIN)) {
			local_handle(local_fd);
		}
		if (cfg.vitals_interval > 0 && mono_s() >= next_vitals) {
			vitals_publish(cfg.vitals_disk ? cfg.vitals_disk
						       : cfg.state_dir);
			next_vitals = mono_s() + cfg.vitals_interval;
		}
	}
}

int main(int argc, char **argv)
{
	const char *config_path;
	char err[320];
	int ret;

	if (argc > 1 && strcmp(argv[1], "publish") == 0) {
		return publish_main(argc - 1, argv + 1);
	}
	/* Before getopt, which reorders argv on glibc. */
	restart_argv = config_restart_argv(argc, argv);
	if (config_parse_args(&opt, argc, argv) != 0) {
		usage();
		return AGENT_EXIT_CONFIG;
	}
	if (opt.help) {
		usage();
		return 0;
	}
	if (opt.version) {
		printf("tiny-edge %s (tedge %s)\n", TINY_EDGE_VERSION,
		       tedge_version());
		return 0;
	}

	config_defaults(&cfg);
	config_path = opt.config_path ? opt.config_path : AGENT_DEFAULT_CONFIG;
	if (config_load_file(&cfg, config_path, opt.config_given, err,
			     sizeof(err)) != 0 ||
	    config_apply(&cfg, &opt, err, sizeof(err)) != 0 ||
	    config_validate(&cfg, err, sizeof(err)) != 0) {
		fprintf(stderr, "tiny-edge: %s\n", err);
		return AGENT_EXIT_CONFIG;
	}
	ret = work_out_firmware(err, sizeof(err));
	if (ret != 0) {
		fprintf(stderr, "tiny-edge: %s\n", err);
		return ret;
	}
	identity_model("", model, sizeof(model));

	if (opt.check) {
		struct tedge_posix_config pcfg = { .state_dir = "/tmp" };

		/* Read only: the id is shown, not made and kept. */
		if (cfg.device_id != NULL) {
			snprintf(device_id, sizeof(device_id), "%s",
				 cfg.device_id);
		} else {
			char path[PATH_MAX];
			FILE *f;

			snprintf(path, sizeof(path), "%s/device-id",
				 cfg.state_dir);
			f = fopen(path, "re");
			if (f == NULL || fgets(device_id, sizeof(device_id), f) ==
						 NULL) {
				(void)identity_mac_id("", cfg.interface,
						      device_id,
						      sizeof(device_id));
			}
			if (f != NULL) {
				fclose(f);
			}
			device_id[strcspn(device_id, "\r\n")] = '\0';
		}
		print_check();
		/* Warnings through the port's log, on standard error. */
		pcfg.log_level = 2;
		(void)tedge_posix_configure(&pcfg);
		(void)warn_config(config_path);
		return 0;
	}
	return run_daemon(config_path);
}
