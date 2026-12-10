/* SPDX-License-Identifier: Apache-2.0 */

/**
 * @file
 * @brief What the POSIX port needs from the application.
 *
 * On an MCU the client finds what it needs in the image: a settings
 * partition, the one network interface, the firmware's version. A POSIX
 * process has none of that fixed, so the application names it here, once,
 * before tedge_init():
 *
 * @code
 * struct tedge_posix_config cfg = {
 *	.state_dir = "/var/lib/tedge-posix",
 *	.argv = argv,
 * };
 * if (tedge_posix_configure(&cfg) == 0 && tedge_init(NULL, &hooks) == 0) {
 *	tedge_start();
 * }
 * @endcode
 */

#ifndef TEDGE_POSIX_H_
#define TEDGE_POSIX_H_

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The exit status of a restart when the port has no command line to start
 *  again with: EX_TEMPFAIL, which a supervisor (systemd's Restart=,
 *  launchd's KeepAlive) restarts. */
#define TEDGE_POSIX_EXIT_RESTART 75

struct tedge_posix_config {
	/** Where the client keeps what it must remember across a restart:
	 *  its settings and the device key. Created, readable by the owner
	 *  only, when missing. Required. */
	const char *state_dir;
	/** The network interface the client uses ("eth0", "en0"): its MAC
	 *  makes the default device id, and remote access treats its subnet
	 *  as the LAN. NULL picks the first interface that is up and has an
	 *  IPv4 address, other than the loopback. */
	const char *interface;
	/** The firmware's name and version, as Cumulocity shows them. NULL
	 *  gives the program's name and "0.0.0". */
	const char *firmware_name;
	const char *firmware_version;
	/** The command line the process was started with (main's argv): a
	 *  restart starts it again with execv(). NULL makes a restart end the
	 *  process with TEDGE_POSIX_EXIT_RESTART instead. */
	char *const *argv;
	/** How a restart restarts, such as a board reset on a POSIX RTOS
	 *  (NuttX's boardctl(BOARDIOC_RESET)). It should not return; if it
	 *  does, the port logs an error and restarts the process as argv
	 *  says, or ends it with TEDGE_POSIX_EXIT_RESTART. NULL restarts the
	 *  process as argv says. */
	void (*restart)(void);

	/* The fields below are optional; zero or NULL keeps the behavior of
	 * a build without them. */

	/** The shell command's allow-list (TEDGE_SHELL_COMMAND), given at run
	 *  time: comma-separated command prefixes, as
	 *  TEDGE_SHELL_COMMAND_ALLOW_LIST. "" refuses every command. NULL
	 *  keeps TEDGE_SHELL_COMMAND_ALLOW_LIST. */
	const char *shell_allow_list;
	/** Runs a command for the shell command (TEDGE_SHELL_COMMAND) instead
	 *  of popen(): @p command for the system's shell, what it prints into
	 *  @p output (@p len bytes with the NUL; the rest is read and
	 *  dropped), stopped after @p timeout_s seconds. It must not return
	 *  before the command has ended.
	 *  @return The exit status (0 to 255), or a negative errno:
	 *          -ETIMEDOUT when the command was stopped at the timeout.
	 *  NULL runs it with popen(). */
	int (*run_command)(const char *command, char *output, size_t len,
			   unsigned int timeout_s);
	/** Receives each log line instead of standard error: @p level is 1
	 *  (error) to 4 (debug), @p message the text after the line's time,
	 *  level and tag, without a newline. Lines still go into the
	 *  client's log ring (log upload). NULL writes them to standard
	 *  error. */
	void (*log_line)(int level, const char *message);
	/** The log level to start with, 1 (error) to 4 (debug): lines above
	 *  it are dropped. It cannot be above the build's TEDGE_LOG_LEVEL. 0
	 *  keeps TEDGE_LOG_LEVEL. */
	int log_level;
};

/**
 * Configure the port. Call once, before tedge_init(). The strings and argv
 * must stay valid while the client runs, apart from state_dir, which is
 * copied.
 *
 * @return 0, or a negative errno: -EINVAL without a state_dir, or the error
 *         creating it.
 */
int tedge_posix_configure(const struct tedge_posix_config *config);

/**
 * Write one line to the client's log, as the client's own lines are
 * written: on standard error or through tedge_posix_config::log_line, and
 * into the log ring. @p level is 1 (error) to 4 (debug); no newline.
 */
#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
void tedge_posix_log(int level, const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* TEDGE_POSIX_H_ */
