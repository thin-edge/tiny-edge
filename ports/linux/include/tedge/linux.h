/* SPDX-License-Identifier: Apache-2.0 */

/**
 * @file
 * @brief What the Linux port adds to the POSIX port's library: running a
 *        configured command, and firmware update through commands.
 *
 * The tiny-edge agent (ports/linux/agent) uses these; any other
 * application that links tedge::tedge from ports/linux can too:
 *
 * @code
 * struct tedge_linux_fw_config fw = {
 *	.state_dir = "/var/lib/tiny-edge",
 *	.install_command = "rauc install \"$1\"",
 *	.commit_command = "rauc status mark-good",
 *	.running_version = version,
 *	.reboots = true,
 * };
 * tedge_linux_fw_configure(&fw);
 * if (tedge_linux_fw_start() == TEDGE_LINUX_FW_REBOOT) {
 *	... reboot the system ...
 * }
 * tedge_posix_configure(&cfg);
 * tedge_init(&id, &hooks);
 * @endcode
 */

#ifndef TEDGE_LINUX_H_
#define TEDGE_LINUX_H_

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------ */
/* Commands                                                                  */
/* ------------------------------------------------------------------------ */

/** A command to run with /bin/sh -c. */
struct tedge_linux_cmd {
	/** The command line, for the shell. Required. */
	const char *command;
	/** The command's $1, or NULL for none. */
	const char *arg;
	/** Seconds before the command and its process group are stopped
	 *  (SIGTERM, then SIGKILL 2 s later). 0: no limit. */
	unsigned int timeout_s;
	/** Standard output and standard error go to this descriptor when it
	 *  is 0 or more. */
	int out_fd;
	/** With out_fd, a regular file: keep only the last @p out_max bytes
	 *  of the output in it (0: everything). The file never grows past
	 *  twice that while the command runs. */
	size_t out_max;
	/** Otherwise they are kept here, NUL-terminated, what fits of
	 *  @p out_len bytes; the rest is read and dropped. */
	char *out;
	size_t out_len;
	/** With neither, each line of output goes to the log, after this
	 *  name ("install", "commit"). */
	const char *name;
	/** With the output in the log: the last line that is not blank is
	 *  kept here too, NUL-terminated and cut to @p last_len. May be
	 *  NULL. */
	char *last;
	size_t last_len;
	/** More environment variables, "NAME=value", ending with NULL; they
	 *  replace the agent's own of the same name. May be NULL. */
	const char *const *env;
};

/**
 * Run a command and wait for it to end. The child starts with no signal
 * blocked and the default signal actions, in a process group of its own,
 * with standard input from /dev/null and no descriptor above 2 open. It
 * gets the agent's environment.
 *
 * @return Its exit status (0 to 255), 128 + the signal when a signal ended
 *         it, -ETIMEDOUT when it was stopped at the timeout, -ECHILD when
 *         its status is lost (SIGCHLD ignored), or another negative errno
 *         when it could not start.
 */
int tedge_linux_run(const struct tedge_linux_cmd *cmd);

/** tedge_posix_config::run_command through tedge_linux_run(): standard
 *  output and standard error into @p output. */
int tedge_linux_run_command(const char *command, char *output, size_t len,
			    unsigned int timeout_s);

/** Stop the commands tedge_linux_run() is running now, and their process
 *  groups: SIGTERM, then SIGKILL 2 s later. For the application's exit, so
 *  an installer does not run on as an orphan. Returns once they are gone or
 *  killed. */
void tedge_linux_stop_commands(void);

/** True once tedge_linux_stop_commands() has run: a command that failed
 *  since may have been stopped by it, not failed by itself. */
bool tedge_linux_stopping(void);

/** Start the program again with @p argv, as the POSIX port's restart does,
 *  with every signal unblocked first. Ends the process with
 *  TEDGE_POSIX_EXIT_RESTART when @p argv is NULL or cannot run. */
_Noreturn void tedge_linux_reexec(char *const *argv);

/* ------------------------------------------------------------------------ */
/* Firmware update (TEDGE_FIRMWARE_UPDATE)                                   */
/* ------------------------------------------------------------------------ */

/** The firmware backend's configuration. The strings must stay valid
 *  while the client runs. */
struct tedge_linux_fw_config {
	/** Where the firmware state file is kept (<state_dir>/firmware/state):
	 *  on storage that every image mounts. Required. */
	const char *state_dir;
	/** Where the downloaded image is written. NULL: <state_dir>/firmware. */
	const char *image_dir;
	/** Do not store the image: the installer gets a URL instead of a path,
	 *  and reads the image from it through a proxy in this program, which
	 *  adds the tenant's token. Needs tedge_linux_fw_source() as the
	 *  firmware_source hook, and an installer that takes a URL. */
	bool proxy;
	/** One program for every step, instead of the commands below: it is
	 *  run with the step as $1 (check, install, verify, commit,
	 *  rollback). An absolute path. NULL: the commands. */
	const char *handler;
	/** Installs the image whose path is $1. NULL, without a handler:
	 *  firmware update is not configured, and each request fails before
	 *  the download. */
	const char *install_command;
	/** Confirms the running image. NULL: nothing to run. */
	const char *commit_command;
	/** Restores the previous image when the new one has not confirmed
	 *  itself after trial_boots boots. NULL: the bootloader does it. */
	const char *rollback_command;
	/** The running image's version, which the core compares with the
	 *  installed one. Required, shorter than 32 characters. */
	const char *running_version;
	/** Seconds the install may take. 0: 1800. */
	unsigned int install_timeout_s;
	/** Seconds the commit may take. 0: 20. It runs on the client's thread,
	 *  so it must be quick. */
	unsigned int commit_timeout_s;
	/** Seconds the rollback may take. 0: 300. */
	unsigned int rollback_timeout_s;
	/** Seconds the handler's verify step may keep failing before the image
	 *  is refused. 0: 120. */
	unsigned int verify_timeout_s;
	/** Seconds between two tries of the verify step. 0: 10. */
	unsigned int verify_interval_s;
	/** Boots (starts, without @p reboots) of an unconfirmed image before
	 *  the rollback command runs. 0: 1 with @p reboots, else 3. */
	unsigned int trial_boots;
	/** True when the reset after an install reboots the system (a reboot
	 *  command is configured); false when it only starts the program
	 *  again, for installers that need no reboot. */
	bool reboots;
};

/** Configure the backend. Call before tedge_linux_fw_start().
 *  @return 0, or -EINVAL for a missing state_dir or running_version, or a
 *          version of 32 characters or more. */
int tedge_linux_fw_configure(const struct tedge_linux_fw_config *cfg);

/** What tedge_linux_fw_start() asks of the application. */
enum tedge_linux_fw_start {
	/** Start the client. */
	TEDGE_LINUX_FW_RUN = 0,
	/** Reboot the system before starting the client: the reboot after an
	 *  install did not happen, or a rollback command ran. */
	TEDGE_LINUX_FW_REBOOT = 1,
};

/**
 * The start-up check of a firmware update: call once, before tedge_init().
 * It reads the state file, counts the boot of a trial image, and runs the
 * rollback command when a trial image has used up its boots. It never
 * resets the device itself.
 *
 * @return A tedge_linux_fw_start value, or a negative errno.
 */
int tedge_linux_fw_start(void);

/**
 * tedge_hooks::firmware_request: whether an update to @p version may start.
 * Refuses when no installer is configured, or when the handler's check step
 * fails. Call it before each update: the later steps are told @p name and
 * @p version. Blocks while the step runs (60 s at most).
 */
int tedge_linux_fw_check(const char *name, const char *version, char *reason,
			 size_t len);

/**
 * tedge_hooks::firmware_source: takes @p url over from the client when
 * tedge_linux_fw_config::proxy is set. @return 0 then, else -ENOTSUP.
 */
int tedge_linux_fw_source(const char *url);

/**
 * tedge_hooks::firmware_confirm_check: whether the new image is healthy, by
 * the handler's verify step. The step runs on a thread of its own, again
 * every verify_interval_s while it fails, for verify_timeout_s.
 *
 * @return 0 when it passed (or there is no handler), -EAGAIN while it runs,
 *         -EIO when the image is refused. It is then rolled back at the next
 *         start, without using up its trial boots: the application resets the
 *         device soon after.
 */
int tedge_linux_fw_verify(void);

/** tedge_hooks::firmware_reason: why the last update failed, kept in the
 *  state directory so the old image can tell after a rollback.
 *  @return 0, or -ENOENT. */
int tedge_linux_fw_reason(char *buf, size_t len);

/** Whether the handler can be run: a file that is executable, belongs to
 *  root or this user, and that no one else can write to. @return 0, or a
 *  negative errno with the reason in @p why. */
int tedge_linux_fw_handler_ok(const char *path, char *why, size_t len);

/** True while a firmware update is between its install and its confirm:
 *  a reset now must be a reboot (the firmware reboot), not only a new start
 *  of the program. */
bool tedge_linux_fw_reboot_due(void);

#ifdef __cplusplus
}
#endif

#endif /* TEDGE_LINUX_H_ */
