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
 * The decisions are in tedge_fw_state.c, which is pure and unit-tested.
 */

#include <tedge/linux.h>
#include <tedge/port/config.h>
#include <tedge/port/firmware.h>
#include <tedge/port/log.h>

#include "tedge_fw_state.h"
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
#endif
static bool configured;
/* The state is written by the core's download thread (request_trial) and
 * the client's thread (confirm), and read by the client's thread and the
 * delayed-work thread (is_confirmed). Never held while a command runs. */
static pthread_mutex_t state_lock = PTHREAD_MUTEX_INITIALIZER;
static char fw_dir[PATH_MAX];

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
	if (fw.trial_boots == 0) {
		fw.trial_boots = fw.reboots ? 1 : 3;
	}
	ret = join(dir, sizeof(dir), cfg->state_dir, "firmware");
	if (ret == 0) {
		memcpy(fw_dir, dir, sizeof(fw_dir));
		ret = join(state_path, sizeof(state_path), dir, "state");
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
	configured = true;
	return state_load();
}

static int rollback(void)
{
	struct tedge_linux_cmd cmd = {
		.command = fw.rollback_command,
		.timeout_s = fw.rollback_timeout_s,
		.out_fd = -1,
		.name = "rollback",
	};
	int rc;

	TEDGE_LOG_WRN("firmware: version %s has not confirmed itself after "
		      "%u boots; running the rollback command",
		      fw.running_version, state.count);
	rc = tedge_linux_run(&cmd);
	if (rc != 0) {
		TEDGE_LOG_ERR("firmware: the rollback command failed (%d); "
			      "the image stays on trial",
			      rc);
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
		.has_rollback = fw.rollback_command != NULL &&
				fw.rollback_command[0] != '\0',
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

#if defined(TEDGE_FIRMWARE_UPDATE)

/* --- <tedge/port/firmware.h> --------------------------------------------- */

int tedge_port_fw_begin(void)
{
	struct statvfs vfs;
	int ret;

	if (!configured || fw.install_command == NULL ||
	    fw.install_command[0] == '\0') {
		TEDGE_LOG_ERR("firmware: firmware update is not configured "
			      "(no install command)");
		return -ENOTSUP;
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

int tedge_port_fw_request_trial(void)
{
	char boot[FW_BOOT_ID_SIZE];
	struct tedge_linux_cmd cmd = {
		.command = fw.install_command,
		.arg = image_path,
		.timeout_s = fw.install_timeout_s,
		.out_fd = -1,
		.name = "install",
	};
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
	TEDGE_LOG_INF("firmware: running the install command");
	rc = tedge_linux_run(&cmd);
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
		/* The reason goes to the log: the core reports only that the
		 * update could not be requested. */
		if (rc == -ETIMEDOUT) {
			TEDGE_LOG_ERR("firmware: the install command did not "
				      "finish within %u s",
				      fw.install_timeout_s);
		} else {
			TEDGE_LOG_ERR("firmware: the install command failed "
				      "(%d)",
				      rc);
		}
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
	if (fw.commit_command != NULL && fw.commit_command[0] != '\0') {
		struct tedge_linux_cmd cmd = {
			.command = fw.commit_command,
			.timeout_s = fw.commit_timeout_s,
			.out_fd = -1,
			.name = "commit",
		};
		int rc = tedge_linux_run(&cmd);

		if (rc != 0) {
			TEDGE_LOG_ERR("firmware: the commit command failed (%d); "
				      "the image stays on trial",
				      rc);
			return -EIO;
		}
	}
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
