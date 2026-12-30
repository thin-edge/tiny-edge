/* SPDX-License-Identifier: Apache-2.0
 *
 * The Linux side of <tedge/port/firmware.h>: the "slot" is a file, and the
 * "bootloader" is whatever the configured commands drive (RAUC, SWUpdate,
 * a script). The core's flow is unchanged:
 *
 *   fw_begin/write/finish   the image into <image_dir>/image
 *   fw_request_trial        "installing V", the install command with the
 *                           image as $1, then "trial V"; the core resets,
 *                           which the application turns into a reboot
 *                           (tedge_linux_fw_reboot_due())
 *   start-up                tedge_linux_fw_start(): R against V, the boot
 *                           counted, the rollback command when the trial
 *                           has used up its boots
 *   fw_is_confirmed         false while the new image is on trial
 *   fw_confirm              the commit command, then the state deleted
 *
 *   fw_source               with fw.proxy: the image is not written; the
 *                           installer reads it from tedge_fw_proxy.c
 *   fw_check, fw_verify     the handler's check and verify steps, which the
 *                           application's hooks ask for
 *
 * With a handler (fw.handler) each command above is the handler with the
 * step's name instead: check, install, verify, commit, rollback.
 *
 * The decisions are in tedge_fw_state.c, which is pure and unit-tested.
 */

#include <tedge/linux.h>
#include <tedge/port/config.h>
#include <tedge/port/firmware.h>
#include <tedge/port/log.h>
#include <tedge/port/os.h>

#include "tedge_fw_proxy.h"
#include "tedge_fw_state.h"
#include "tedge_internal.h"
#include "tedge_posix_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

TEDGE_LOG_DECLARE();

static struct tedge_linux_fw_config fw;
static char state_path[PATH_MAX];
static char image_dir[PATH_MAX];
static char image_path[PATH_MAX];
static char part_path[PATH_MAX];
static struct fw_state state;
#if TEDGE_FIRMWARE_UPDATE
static int image_fd = -1;
/* With fw.proxy, where the image is; empty: not known. */
static char source_url[TEDGE_URL_MAX];
#endif
static bool configured;
/* The state is written by the core's download thread (request_trial) and
 * the client's thread (confirm), and read by the client's thread and the
 * delayed-work thread (is_confirmed). Never held while a command runs. */
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static char fw_dir[PATH_MAX];
/* Why the last update failed: <fw_dir>/reason. */
static char reason_path[PATH_MAX];
/* The update asked for (tedge_linux_fw_check()), for the installer. */
static char new_name[48];
static char new_version[FW_VERSION_SIZE];

enum verify_state {
	VERIFY_IDLE,
	VERIFY_RUNNING,
	VERIFY_PASSED,
	VERIFY_REFUSED,
};
static enum verify_state verify; /* under state_lock */

/* The handler's contract: raised when a script written for the old one
 * would do the wrong thing. */
#define HANDLER_API "1"
#define CHECK_TIMEOUT_S 60
/* Leaves room for the core's own words in the operation's text. */
#define REASON_SIZE 112

/* --- The state file ------------------------------------------------------ */

static void boot_id(char *buf, size_t len)
{
	ssize_t n = tedge_posix_read_file("/proc/sys/kernel/random/boot_id",
					  buf, len - 1);

	if (n <= 0 || (size_t)n >= len) {
		buf[0] = '\0';
		return;
	}
	buf[n] = '\0';
	buf[strcspn(buf, " \t\r\n")] = '\0';
}

static int state_load(void)
{
	char text[160];
	ssize_t n = tedge_posix_read_file(state_path, text, sizeof(text) - 1);

	memset(&state, 0, sizeof(state));
	if (n == -ENOENT) {
		return 0;
	}
	if (n < 0) {
		return (int)n;
	}
	if ((size_t)n >= sizeof(text)) {
		n = sizeof(text) - 1;
	}
	text[n] = '\0';
	if (fw_state_parse(text, &state) != 0) {
		/* Not ours to guess: with no state the core judges by the
		 * versions alone. */
		TEDGE_LOG_ERR("firmware: %s is damaged; ignoring it", state_path);
		(void)unlink(state_path);
		memset(&state, 0, sizeof(state));
	}
	return 0;
}

/* The rename (or unlink) of the state file reaches the disk only with its
 * directory: without this, a power loss right after the installer switched
 * the bootloader could boot the new image with no state, and the commit
 * command would never run. */
static void dir_sync(void)
{
	int fd = open(fw_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	if (fd >= 0) {
		(void)fsync(fd);
		(void)close(fd);
	}
}

static int state_save(void)
{
	char text[160];
	int n = fw_state_format(&state, text, sizeof(text));
	int ret;

	if (n < 0) {
		return n;
	}
	ret = tedge_posix_write_file(state_path, text, (size_t)n, 0600);
	if (ret == 0) {
		dir_sync();
	}
	return ret;
}

static void state_clear(void)
{
	memset(&state, 0, sizeof(state));
	if (unlink(state_path) != 0) {
		if (errno != ENOENT) {
			TEDGE_LOG_ERR("firmware: cannot delete %s (%d)",
				      state_path, -errno);
		}
		return;
	}
	dir_sync();
}

#if TEDGE_FIRMWARE_UPDATE
static void image_remove(void)
{
	(void)unlink(part_path);
	(void)unlink(image_path);
}
#endif

/* --- Why an update failed ------------------------------------------------- */

/* Cloud text is UTF-8: a byte that is not (a tool's Latin-1, a character
 * cut in half) becomes '?'. */
static void utf8_clean(char *s)
{
	unsigned char *p = (unsigned char *)s;

	while (*p != '\0') {
		int more = (*p < 0x80) ? 0
			   : (*p >= 0xC2 && *p <= 0xDF) ? 1
			   : (*p >= 0xE0 && *p <= 0xEF) ? 2
			   : (*p >= 0xF0 && *p <= 0xF4) ? 3
							: -1;
		bool ok = more >= 0 && *p != 0x7F;

		for (int i = 1; ok && i <= more; i++) {
			ok = (p[i] & 0xC0) == 0x80;
		}
		if (ok && ((*p == 0xE0 && p[1] < 0xA0) ||
			   (*p == 0xED && p[1] > 0x9F) ||
			   (*p == 0xF0 && p[1] < 0x90) ||
			   (*p == 0xF4 && p[1] > 0x8F))) {
			ok = false;
		}
		if (!ok) {
			*p++ = '?';
			continue;
		}
		p += more + 1;
	}
}

#if TEDGE_FIRMWARE_UPDATE
static void reason_clear(void)
{
	(void)unlink(reason_path);
}
#endif

static void reason_save(const char *text)
{
	char line[REASON_SIZE];

	snprintf(line, sizeof(line), "%.*s", (int)sizeof(line) - 1, text);
	utf8_clean(line);
	if (tedge_posix_write_file(reason_path, line, strlen(line), 0600) != 0) {
		TEDGE_LOG_WRN("firmware: cannot write %s", reason_path);
	}
}

int tedge_linux_fw_reason(char *buf, size_t len)
{
	ssize_t n;

	if (!configured || buf == NULL || len == 0) {
		return -ENOENT;
	}
	n = tedge_posix_read_file(reason_path, buf, len - 1);
	if (n <= 0) {
		buf[0] = '\0';
		return -ENOENT;
	}
	buf[((size_t)n < len) ? (size_t)n : len - 1] = '\0';
	utf8_clean(buf);
	return 0;
}

/* --- Running a step ------------------------------------------------------- */

int tedge_linux_fw_handler_ok(const char *path, char *why, size_t len)
{
	struct stat st;

	if (stat(path, &st) != 0) {
		int ret = -errno;

		snprintf(why, len, "the firmware handler %s: %s", path,
			 strerror(-ret));
		return ret;
	}
	if (!S_ISREG(st.st_mode) || access(path, X_OK) != 0) {
		snprintf(why, len, "the firmware handler %s is not executable",
			 path);
		return -EACCES;
	}
	/* It runs as the agent does, root as a rule. */
	if ((st.st_uid != 0 && st.st_uid != geteuid()) ||
	    (st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
		snprintf(why, len,
			 "the firmware handler %s can be changed by other users",
			 path);
		return -EPERM;
	}
	return 0;
}

static bool can_install(void)
{
	return configured &&
	       (fw.handler != NULL ||
		(fw.install_command != NULL && fw.install_command[0] != '\0'));
}

/* Runs a step: the handler with the step's name, or @p command with @p arg.
 * @p old_v and @p new_v are the versions the update goes from and to. When
 * it fails, the reason (the last line it printed, or how it ended) goes to
 * @p why. @return as tedge_linux_run(). */
static int run_step(const char *step, const char *command, const char *arg,
		    unsigned int timeout_s, const char *old_v,
		    const char *new_v, char *why, size_t why_len)
{
	char handler[PATH_MAX + 24], image[PATH_MAX + 24], name[80];
	char old_env[FW_VERSION_SIZE + 32], new_env[FW_VERSION_SIZE + 32];
	char last[160] = "";
	const char *env[] = { "TINY_EDGE_HANDLER_API=" HANDLER_API,
			      old_env, new_env, NULL, NULL, NULL, NULL };
	int n = 3;
	struct tedge_linux_cmd cmd = {
		.command = command,
		.arg = arg,
		.timeout_s = timeout_s,
		.out_fd = -1,
		.name = step,
		.last = last,
		.last_len = sizeof(last),
		.env = env,
	};
	int rc;

	snprintf(old_env, sizeof(old_env), "TINY_EDGE_OLD_VERSION=%s", old_v);
	snprintf(new_env, sizeof(new_env), "TINY_EDGE_NEW_VERSION=%s", new_v);
	if (arg != NULL) {
		snprintf(image, sizeof(image), "TINY_EDGE_IMAGE=%s", arg);
		env[n++] = image;
	}
	if (new_name[0] != '\0') {
		snprintf(name, sizeof(name), "TINY_EDGE_FIRMWARE_NAME=%s",
			 new_name);
		env[n++] = name;
	}
	if (fw.handler != NULL) {
		rc = tedge_linux_fw_handler_ok(fw.handler, why, why_len);
		if (rc != 0) {
			TEDGE_LOG_ERR("firmware: %s", why);
			return rc;
		}
		/* The path travels in the environment, so nothing in it needs
		 * quoting for the shell. */
		snprintf(handler, sizeof(handler), "TINY_EDGE_HANDLER=%s",
			 fw.handler);
		env[n++] = handler;
		cmd.command = "exec \"$TINY_EDGE_HANDLER\" \"$1\"";
		cmd.arg = step;
	}
	rc = tedge_linux_run(&cmd);
	if (rc == -ETIMEDOUT) {
		snprintf(why, why_len, "did not finish within %u s", timeout_s);
	} else if (rc != 0 && last[0] != '\0') {
		snprintf(why, why_len, "%s", last);
	} else if (rc != 0) {
		snprintf(why, why_len, "exit status %d", rc);
	}
	return rc;
}

/* Only the process's end follows: a step stopped with the agent says nothing
 * about the update. */
static void wait_if_stopping(void)
{
	while (tedge_linux_stopping()) {
		(void)poll(NULL, 0, 1000);
	}
}

/* --- Configuration and start-up ------------------------------------------ */

static int join(char *buf, size_t len, const char *dir, const char *name)
{
	return (snprintf(buf, len, "%s/%s", dir, name) < (int)len)
		       ? 0
		       : -ENAMETOOLONG;
}

int tedge_linux_fw_configure(const struct tedge_linux_fw_config *cfg)
{
	char dir[PATH_MAX];
	int ret;

	if (cfg == NULL || cfg->state_dir == NULL ||
	    !fw_version_valid(cfg->running_version)) {
		return -EINVAL;
	}
	fw = *cfg;
	if (fw.install_timeout_s == 0) {
		fw.install_timeout_s = 1800;
	}
	if (fw.commit_timeout_s == 0) {
		fw.commit_timeout_s = 20;
	}
	if (fw.rollback_timeout_s == 0) {
		fw.rollback_timeout_s = 300;
	}
	if (fw.verify_timeout_s == 0) {
		fw.verify_timeout_s = 120;
	}
	if (fw.verify_interval_s == 0) {
		fw.verify_interval_s = 10;
	}
	if (fw.trial_boots == 0) {
		fw.trial_boots = fw.reboots ? 1 : 3;
	}
	ret = join(dir, sizeof(dir), cfg->state_dir, "firmware");
	if (ret == 0) {
		memcpy(fw_dir, dir, sizeof(fw_dir));
		ret = join(state_path, sizeof(state_path), dir, "state");
	}
	if (ret == 0) {
		ret = join(reason_path, sizeof(reason_path), dir, "reason");
	}
	if (ret == 0) {
		snprintf(image_dir, sizeof(image_dir), "%s",
			 cfg->image_dir != NULL ? cfg->image_dir : dir);
		ret = join(image_path, sizeof(image_path), image_dir, "image");
	}
	if (ret == 0) {
		ret = join(part_path, sizeof(part_path), image_dir,
			   "image.part");
	}
	if (ret == 0) {
		ret = tedge_posix_mkdirs(dir, 0700);
	}
	if (ret != 0) {
		return ret;
	}
	verify = VERIFY_IDLE;
	configured = true;
	return state_load();
}

static int rollback(void)
{
	char why[160];
	int rc;

	TEDGE_LOG_WRN("firmware: version %s was refused, or has used up its "
		      "boots on trial; rolling back",
		      fw.running_version);
	rc = run_step("rollback", fw.rollback_command, NULL,
		      fw.rollback_timeout_s, state.r, fw.running_version, why,
		      sizeof(why));
	if (rc != 0) {
		TEDGE_LOG_ERR("firmware: the rollback failed (%s); the image "
			      "stays on trial",
			      why);
		return rc;
	}
	return 0;
}

int tedge_linux_fw_start(void)
{
	char boot[FW_BOOT_ID_SIZE];
	struct fw_inputs in;
	enum fw_start_action action;
	int ret;

	if (!configured) {
		return -EPERM;
	}
	if (state.phase == FW_NONE) {
		return TEDGE_LINUX_FW_RUN;
	}
	if (state.phase == FW_INSTALLING) {
		TEDGE_LOG_WRN("firmware: the agent stopped during an install "
			      "of an update from version %s",
			      state.r);
	}
	boot_id(boot, sizeof(boot));
	in = (struct fw_inputs){
		.v = fw.running_version,
		.boot_id = boot,
		.reboots = fw.reboots,
		.has_rollback = fw.handler != NULL ||
				(fw.rollback_command != NULL &&
				 fw.rollback_command[0] != '\0'),
		.trial_boots = fw.trial_boots,
	};
	action = fw_state_start(&state, &in);
	switch (action) {
	case FW_START_NOTHING:
		return TEDGE_LINUX_FW_RUN;
	case FW_START_CLEAR:
		TEDGE_LOG_INF("firmware: version %s runs, as before the "
			      "update; the update did not take",
			      fw.running_version);
		state_clear();
		return TEDGE_LINUX_FW_RUN;
	case FW_START_GIVE_UP:
		TEDGE_LOG_ERR("firmware: the system did not reboot into the "
			      "new image after %d tries; the update is "
			      "abandoned, but the bootloader may still start "
			      "the new image at the next reboot",
			      FW_MAX_REBOOTS);
		state_clear();
		return TEDGE_LINUX_FW_RUN;
	case FW_START_TRIAL:
		TEDGE_LOG_INF("firmware: version %s is on trial (boot %u)",
			      fw.running_version, state.count);
		ret = state_save();
		return (ret == 0) ? TEDGE_LINUX_FW_RUN : ret;
	case FW_START_REBOOT:
		TEDGE_LOG_WRN("firmware: the system has not rebooted into the "
			      "new image yet; rebooting (try %u)",
			      state.attempts);
		ret = state_save();
		return (ret == 0) ? TEDGE_LINUX_FW_REBOOT : ret;
	case FW_START_ROLLBACK:
		/* Saved first, so a rollback that stops the agent still
		 * counts. */
		ret = state_save();
		if (ret != 0) {
			return ret;
		}
		if (rollback() != 0) {
			return TEDGE_LINUX_FW_RUN;
		}
		return TEDGE_LINUX_FW_REBOOT;
	}
	return TEDGE_LINUX_FW_RUN;
}

bool tedge_linux_fw_reboot_due(void)
{
	bool due;

	if (!configured) {
		return false;
	}
	(void)pthread_mutex_lock(&state_lock);
	due = state.phase != FW_NONE;
	(void)pthread_mutex_unlock(&state_lock);
	return due;
}

int tedge_linux_fw_check(const char *name, const char *version, char *reason,
			 size_t len)
{
	char why[160] = "";

	snprintf(new_name, sizeof(new_name), "%s", name);
	snprintf(new_version, sizeof(new_version), "%s", version);
	if (!can_install()) {
		snprintf(reason, len, "firmware update is not configured on "
			 "this device");
		return -ENOTSUP;
	}
	if (fw.handler == NULL) {
		return 0;
	}
	if (run_step("check", NULL, NULL, CHECK_TIMEOUT_S, fw.running_version,
		     new_version, why, sizeof(why)) == 0) {
		return 0;
	}
	wait_if_stopping();
	/* Cut to REASON_SIZE, as the reasons that are kept are. */
	snprintf(reason, len, "check failed: %.*s",
		 REASON_SIZE - (int)sizeof("check failed: "), why);
	utf8_clean(reason);
	return -EPERM;
}

/* The verify step until it passes or its time is up. An application takes a
 * while to start, so one failure is not the end. */
static void *verify_thread(void *arg)
{
	int64_t end = tedge_port_uptime_ms() +
		      (int64_t)fw.verify_timeout_s * 1000;
	char why[160] = "", text[200], old_v[FW_VERSION_SIZE];

	(void)arg;
	(void)pthread_mutex_lock(&state_lock);
	memcpy(old_v, state.r, sizeof(old_v));
	(void)pthread_mutex_unlock(&state_lock);
	for (;;) {
		int64_t left = end - tedge_port_uptime_ms();
		int64_t pause = (int64_t)fw.verify_interval_s * 1000;

		if (run_step("verify", NULL, NULL,
			     (left > 1000) ? (unsigned int)(left / 1000) : 1,
			     old_v, fw.running_version, why,
			     sizeof(why)) == 0) {
			TEDGE_LOG_INF("firmware: version %s passed its "
				      "verification",
				      fw.running_version);
			(void)pthread_mutex_lock(&state_lock);
			verify = VERIFY_PASSED;
			(void)pthread_mutex_unlock(&state_lock);
			return NULL;
		}
		wait_if_stopping();
		if (tedge_port_uptime_ms() + pause >= end) {
			break;
		}
		TEDGE_LOG_WRN("firmware: verify: %s; trying again in %u s", why,
			      fw.verify_interval_s);
		(void)poll(NULL, 0, (int)pause);
	}
	TEDGE_LOG_ERR("firmware: version %s is refused: verify: %s",
		      fw.running_version, why);
	snprintf(text, sizeof(text), "verify failed: %s", why);
	reason_save(text);
	(void)pthread_mutex_lock(&state_lock);
	/* The next start rolls back, however many trial boots are left. */
	state.count = fw.trial_boots + 1;
	if (state_save() != 0) {
		TEDGE_LOG_ERR("firmware: cannot write %s", state_path);
	}
	verify = VERIFY_REFUSED;
	(void)pthread_mutex_unlock(&state_lock);
	return NULL;
}

int tedge_linux_fw_verify(void)
{
	pthread_t thread;
	int ret = 0;

	if (!configured || fw.handler == NULL) {
		return 0;
	}
	(void)pthread_mutex_lock(&state_lock);
	switch (verify) {
	case VERIFY_IDLE:
		if (pthread_create(&thread, NULL, verify_thread, NULL) == 0) {
			(void)pthread_detach(thread);
			verify = VERIFY_RUNNING;
		} /* else: asked again in a second */
		ret = -EAGAIN;
		break;
	case VERIFY_RUNNING:
		ret = -EAGAIN;
		break;
	case VERIFY_PASSED:
		break;
	case VERIFY_REFUSED:
		ret = -EIO;
		break;
	}
	(void)pthread_mutex_unlock(&state_lock);
	return ret;
}

#if defined(TEDGE_FIRMWARE_UPDATE)

/* --- <tedge/port/firmware.h> --------------------------------------------- */

int tedge_port_fw_begin(void)
{
	struct statvfs vfs;
	int ret;

	if (!can_install()) {
		TEDGE_LOG_ERR("firmware: firmware update is not configured "
			      "(no install command)");
		return -ENOTSUP;
	}
	reason_clear(); /* the last update's */
	if (fw.proxy) {
		source_url[0] = '\0';
		image_remove();
		return 0;
	}
	ret = tedge_posix_mkdirs(image_dir, 0700);
	if (ret != 0) {
		TEDGE_LOG_ERR("firmware: cannot create %s (%d)", image_dir, ret);
		return ret;
	}
	if (image_fd >= 0) {
		(void)close(image_fd);
	}
	image_remove();
	image_fd = open(part_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC |
					   O_NOFOLLOW,
			0600);
	if (image_fd < 0) {
		ret = -errno;
		TEDGE_LOG_ERR("firmware: cannot create %s (%d)", part_path, ret);
		return ret;
	}
	if (statvfs(image_dir, &vfs) == 0) {
		TEDGE_LOG_INF("firmware: writing the image to %s (%llu KiB free)",
			      image_dir,
			      (unsigned long long)vfs.f_bavail * vfs.f_frsize /
				      1024);
	}
	return 0;
}

int tedge_linux_fw_source(const char *url)
{
	if (!fw.proxy) {
		return -ENOTSUP;
	}
	return (snprintf(source_url, sizeof(source_url), "%s", url) <
		(int)sizeof(source_url))
		       ? 0
		       : -ENOSPC;
}

int tedge_port_fw_write(const void *data, size_t len)
{
	const unsigned char *p = data;

	if (image_fd < 0) {
		return -EBADF;
	}
	while (len > 0) {
		ssize_t n = write(image_fd, p, len);

		if (n < 0) {
			int ret = -errno;

			if (errno == EINTR) {
				continue;
			}
			(void)close(image_fd);
			image_fd = -1;
			image_remove();
			if (ret == -ENOSPC) {
				TEDGE_LOG_ERR("firmware: %s is full; point "
					      "firmware.image_dir at a larger "
					      "file system",
					      image_dir);
				reason_save("no room on the device for the "
					    "image");
			}
			return ret;
		}
		p += n;
		len -= (size_t)n;
	}
	return 0;
}

int tedge_port_fw_finish(void)
{
	int ret = 0;

	if (fw.proxy) {
		return (source_url[0] != '\0') ? 0 : -EBADF;
	}
	if (image_fd < 0) {
		return -EBADF;
	}
	if (fsync(image_fd) != 0) {
		ret = -errno;
	}
	if (close(image_fd) != 0 && ret == 0) {
		ret = -errno;
	}
	image_fd = -1;
	if (ret == 0 && rename(part_path, image_path) != 0) {
		ret = -errno;
	}
	if (ret != 0) {
		image_remove();
	}
	return ret;
}

/* The install step, with the image's path or, with fw.proxy, its URL. */
static int run_install(char *why, size_t why_len)
{
	struct tedge_fw_proxy *proxy;
	char url[96], failed[96];
	int rc;

	if (!fw.proxy) {
		return run_step("install", fw.install_command, image_path,
				fw.install_timeout_s, fw.running_version,
				new_version, why, why_len);
	}
	rc = tedge_fw_proxy_start(&proxy, source_url, tedge_c8y_jwt, url,
				  sizeof(url));
	if (rc != 0) {
		snprintf(why, why_len, "cannot start the download proxy (%d)",
			 rc);
		return rc;
	}
	rc = run_step("install", fw.install_command, url, fw.install_timeout_s,
		      fw.running_version, new_version, why, why_len);
	tedge_fw_proxy_stop(proxy, failed, sizeof(failed));
	if (rc != 0 && rc != -ETIMEDOUT && failed[0] != '\0') {
		/* The cause, where the installer only saw a failed request. */
		snprintf(why, why_len, "%s", failed);
	}
	return rc;
}

int tedge_port_fw_request_trial(void)
{
	char boot[FW_BOOT_ID_SIZE];
	char why[160], text[200];
	int rc, ret;

	boot_id(boot, sizeof(boot));
	(void)pthread_mutex_lock(&state_lock);
	fw_state_installing(&state, fw.running_version, boot);
	ret = state_save();
	if (ret != 0) {
		memset(&state, 0, sizeof(state));
	}
	(void)pthread_mutex_unlock(&state_lock);
	if (ret != 0) {
		TEDGE_LOG_ERR("firmware: cannot write %s (%d)", state_path, ret);
		image_remove();
		return ret;
	}
	TEDGE_LOG_INF("firmware: installing the image");
	rc = run_install(why, sizeof(why));
	if (rc != 0 && tedge_linux_stopping()) {
		/* The agent is stopping and stopped the installer, which may
		 * still have switched the bootloader. Nothing is cleared: the
		 * "installing" state and the core's marker stay for the next
		 * start, which reboots to find out. This thread waits for the
		 * process to end. */
		TEDGE_LOG_WRN("firmware: the agent stopped during the install; "
			      "the next start checks it");
		for (;;) {
			(void)poll(NULL, 0, 1000);
		}
	}
	image_remove();
	if (rc != 0) {
		TEDGE_LOG_ERR("firmware: the install failed (%d): %s", rc, why);
		snprintf(text, sizeof(text), "install failed: %s", why);
		reason_save(text);
		(void)pthread_mutex_lock(&state_lock);
		state_clear();
		(void)pthread_mutex_unlock(&state_lock);
		return (rc == -ETIMEDOUT) ? -ETIMEDOUT : -EIO;
	}
	(void)pthread_mutex_lock(&state_lock);
	state.phase = FW_TRIAL;
	ret = state_save();
	(void)pthread_mutex_unlock(&state_lock);
	if (ret != 0) {
		/* The bootloader is already set to the new image: failing now
		 * would drop the core's marker, and nothing would confirm the
		 * new image. The "installing" state on disk is enough: the
		 * new image's start reads it as a trial. */
		TEDGE_LOG_ERR("firmware: cannot write %s (%d); the update "
			      "goes on with the state written before the "
			      "install",
			      state_path, ret);
	}
	TEDGE_LOG_INF("firmware: installed; the new image starts on trial");
	return 0;
}

bool tedge_port_fw_is_confirmed(void)
{
	bool ok;

	if (!configured) {
		return true;
	}
	(void)pthread_mutex_lock(&state_lock);
	ok = fw_state_confirmed(&state, fw.running_version);
	(void)pthread_mutex_unlock(&state_lock);
	return ok;
}

int tedge_port_fw_confirm(void)
{
	if (fw.handler != NULL ||
	    (fw.commit_command != NULL && fw.commit_command[0] != '\0')) {
		char why[160], text[200];
		int rc = run_step("commit", fw.commit_command, NULL,
				  fw.commit_timeout_s, state.r,
				  fw.running_version, why, sizeof(why));

		if (rc != 0) {
			TEDGE_LOG_ERR("firmware: the commit failed (%d): %s; "
				      "the image stays on trial",
				      rc, why);
			snprintf(text, sizeof(text), "commit failed: %s", why);
			reason_save(text);
			return -EIO;
		}
	}
	reason_clear();
	(void)pthread_mutex_lock(&state_lock);
	state_clear();
	(void)pthread_mutex_unlock(&state_lock);
	return 0;
}

int tedge_port_fw_running_version(char *buf, size_t len)
{
	if (!configured) {
		return -ENOENT;
	}
	return (snprintf(buf, len, "%s", fw.running_version) < (int)len)
		       ? 0
		       : -ENOSPC;
}

#endif /* TEDGE_FIRMWARE_UPDATE */
