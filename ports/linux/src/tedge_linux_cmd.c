/* SPDX-License-Identifier: Apache-2.0
 *
 * Running a configured command (tedge/linux.h): the firmware install,
 * commit, and rollback commands, the restart command, log commands, and
 * the shell command (c8y_Command).
 *
 * fork() and execve() rather than popen(), so the child can be put in a
 * clean state first: no signal blocked and the default actions (a mask or
 * an ignored SIGPIPE is otherwise inherited), its own process group (so a
 * timeout stops everything it started), standard input from /dev/null, and
 * no descriptor of the agent's left open. Only async-signal-safe calls run
 * between fork() and execve(): the client is multi-threaded.
 */

#include <tedge/linux.h>
#include <tedge/port/log.h>
#include <tedge/posix.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

TEDGE_LOG_DECLARE();

extern char **environ;

/* Milliseconds between SIGTERM and SIGKILL at a timeout. */
#define KILL_GRACE_MS 2000
/* Commands that can run at once: the install, a log, a shell command, the
 * restart. More are run, but not stopped by tedge_linux_stop_commands(). */
#define MAX_RUNNING 8

static pthread_mutex_t running_lock = PTHREAD_MUTEX_INITIALIZER;
static pid_t running[MAX_RUNNING];
static volatile sig_atomic_t stopping;

static void running_add(pid_t pgid)
{
	(void)pthread_mutex_lock(&running_lock);
	for (int i = 0; i < MAX_RUNNING; i++) {
		if (running[i] == 0) {
			running[i] = pgid;
			break;
		}
	}
	(void)pthread_mutex_unlock(&running_lock);
}

static void running_remove(pid_t pgid)
{
	(void)pthread_mutex_lock(&running_lock);
	for (int i = 0; i < MAX_RUNNING; i++) {
		if (running[i] == pgid) {
			running[i] = 0;
		}
	}
	(void)pthread_mutex_unlock(&running_lock);
}

static int64_t now_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* In the child, before execve(): async-signal-safe calls only. */
static void child_close_from(int first, int max_fd)
{
#if defined(SYS_close_range)
	if (syscall(SYS_close_range, (unsigned int)first, ~0u, 0) == 0) {
		return;
	}
#endif
	for (int fd = first; fd < max_fd; fd++) {
		(void)close(fd);
	}
}

_Noreturn static void child(int in_fd, int out_fd, int max_fd,
			    char *const argv[], char *const envp[])
{
	static const int reset[] = { SIGPIPE, SIGTERM, SIGINT, SIGHUP,
				     SIGCHLD, SIGQUIT, SIGUSR1, SIGUSR2 };
	struct sigaction dfl;
	sigset_t none;

	memset(&dfl, 0, sizeof(dfl));
	dfl.sa_handler = SIG_DFL;
	for (size_t i = 0; i < sizeof(reset) / sizeof(reset[0]); i++) {
		(void)sigaction(reset[i], &dfl, NULL);
	}
	(void)sigemptyset(&none);
	(void)sigprocmask(SIG_SETMASK, &none, NULL);
	(void)setpgid(0, 0);
	if (dup2(in_fd, 0) < 0 || dup2(out_fd, 1) < 0 || dup2(out_fd, 2) < 0) {
		_exit(126);
	}
	child_close_from(3, max_fd);
	(void)execve("/bin/sh", argv, envp);
	_exit(127);
}

/* The agent's environment with @p extra over it. Made before fork(): the
 * child must not allocate. The strings are not copied. */
static char **make_env(const char *const *extra)
{
	size_t n = 0, m = 0, used = 0;
	char **env;

	while (environ[n] != NULL) {
		n++;
	}
	while (extra[m] != NULL) {
		m++;
	}
	env = calloc(n + m + 1, sizeof(*env));
	if (env == NULL) {
		return NULL;
	}
	for (size_t i = 0; i < n; i++) {
		bool replaced = false;

		for (size_t j = 0; j < m && !replaced; j++) {
			replaced = strncmp(environ[i], extra[j],
					   strcspn(extra[j], "=") + 1) == 0;
		}
		if (!replaced) {
			env[used++] = environ[i];
		}
	}
	for (size_t j = 0; j < m; j++) {
		env[used++] = (char *)extra[j];
	}
	return env;
}

/* Output kept as lines for the log. */
struct line_log {
	const char *name;
	char buf[256];
	size_t used;
	char *last;
	size_t last_len;
};

static void log_flush_line(struct line_log *l)
{
	if (l->used > 0) {
		l->buf[l->used] = '\0';
		TEDGE_LOG_INF("%s: %s", l->name, l->buf);
		if (l->last != NULL && l->last_len > 0 &&
		    l->buf[strspn(l->buf, " ")] != '\0') {
			snprintf(l->last, l->last_len, "%s", l->buf);
		}
		l->used = 0;
	}
}

static void log_bytes(struct line_log *l, const char *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		if (p[i] == '\n') {
			log_flush_line(l);
		} else if (l->used < sizeof(l->buf) - 1) {
			/* Control characters would garble the log line. */
			l->buf[l->used++] =
				((unsigned char)p[i] < 0x20) ? ' ' : p[i];
		}
	}
}

/* Waits for @p pid until @p deadline (ms, monotonic; 0: none).
 * @return true when it ended, with its status. When it cannot be waited
 * for (SIGCHLD ignored, so the kernel reaped it), @p lost is set: its
 * status is unknown, and must not read as a success. */
static bool wait_until(pid_t pid, int64_t deadline, int *status, bool *lost)
{
	for (;;) {
		pid_t r = waitpid(pid, status, WNOHANG);

		if (r == pid) {
			return true;
		}
		if (r < 0 && errno != EINTR) {
			*lost = true;
			return true; /* not ours to wait for any more */
		}
		if (deadline != 0 && now_ms() >= deadline) {
			return false;
		}
		(void)poll(NULL, 0, 20);
	}
}

/* Appends to the output file, keeping it to the last @p max bytes once it
 * reaches twice that: the newest output is what is wanted. */
static int file_append(int fd, const char *p, size_t n, size_t max,
		       off_t *size)
{
	while (n > 0) {
		ssize_t w = write(fd, p, n);

		if (w < 0) {
			if (errno == EINTR) {
				continue;
			}
			return -errno;
		}
		p += w;
		n -= (size_t)w;
		*size += w;
	}
	if ((size_t)*size > 2 * max) {
		char buf[4096];
		off_t from = *size - (off_t)max, to = 0;

		while (from < *size) {
			ssize_t r = pread(fd, buf, sizeof(buf), from);

			if (r <= 0 || pwrite(fd, buf, (size_t)r, to) != r) {
				return -EIO;
			}
			from += r;
			to += r;
		}
		if (ftruncate(fd, to) != 0 || lseek(fd, to, SEEK_SET) < 0) {
			return -errno;
		}
		*size = to;
	}
	return 0;
}

int tedge_linux_run(const struct tedge_linux_cmd *cmd)
{
	char *argv[6];
	int pipefd[2] = { -1, -1 };
	int in_fd, out_fd, status = 0, max_fd = 1024;
	bool to_file = cmd->out_fd >= 0 && cmd->out_max > 0;
	bool capture = cmd->out_fd < 0 || to_file;
	off_t file_size = 0;
	bool timed_out = false, eof = !capture, reaped = false;
	struct line_log lines = { .name = cmd->name ? cmd->name : "command",
				  .last = cmd->last,
				  .last_len = cmd->last_len };
	char **env = NULL;
	bool cmd_failed_write = false;
	bool lost = false;
	size_t kept = 0;
	int64_t deadline;
	struct rlimit rl;
	pid_t pid;

	if (cmd->command == NULL || cmd->command[0] == '\0') {
		return -EINVAL;
	}
	if (cmd->out != NULL && cmd->out_len > 0) {
		cmd->out[0] = '\0';
	}
	if (cmd->last != NULL && cmd->last_len > 0) {
		cmd->last[0] = '\0';
	}
	argv[0] = "/bin/sh";
	argv[1] = "-c";
	argv[2] = (char *)cmd->command;
	argv[3] = "tiny-edge"; /* $0 */
	argv[4] = (char *)cmd->arg;
	argv[5] = NULL;
	if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY &&
	    rl.rlim_cur < 65536) {
		max_fd = (int)rl.rlim_cur;
	}

	in_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
	if (in_fd < 0) {
		return -errno;
	}
	if (capture) {
		if (pipe(pipefd) != 0) {
			int err = -errno;

			(void)close(in_fd);
			return err;
		}
		(void)fcntl(pipefd[0], F_SETFD, FD_CLOEXEC);
		(void)fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
		(void)fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
		out_fd = pipefd[1];
	} else {
		out_fd = cmd->out_fd;
	}

	if (cmd->env != NULL) {
		env = make_env(cmd->env);
		if (env == NULL) {
			(void)close(in_fd);
			if (capture) {
				(void)close(pipefd[0]);
				(void)close(pipefd[1]);
			}
			return -ENOMEM;
		}
	}
	pid = fork();
	if (pid == 0) {
		child(in_fd, out_fd, max_fd, argv, env != NULL ? env : environ);
	}
	free(env);
	(void)close(in_fd);
	if (capture) {
		(void)close(pipefd[1]);
	}
	if (pid < 0) {
		int err = -errno;

		if (capture) {
			(void)close(pipefd[0]);
		}
		return err;
	}
	/* Both sides set the group, so a timeout right after fork() still
	 * finds it. */
	(void)setpgid(pid, pid);
	running_add(pid);

	deadline = (cmd->timeout_s > 0)
			   ? now_ms() + (int64_t)cmd->timeout_s * 1000
			   : 0;
	/* Read until the output ends, the command ends, or the time is up. A
	 * command that leaves a background process holding the pipe ends the
	 * read when it exits itself. */
	while (!eof) {
		struct pollfd pfd = { .fd = pipefd[0], .events = POLLIN };
		char chunk[512];
		ssize_t n;

		if (deadline != 0 && now_ms() >= deadline) {
			timed_out = true;
			break;
		}
		if (poll(&pfd, 1, 100) < 0 && errno != EINTR) {
			break;
		}
		for (;;) {
			n = read(pipefd[0], chunk, sizeof(chunk));
			if (n <= 0) {
				break;
			}
			if (to_file) {
				if (file_append(cmd->out_fd, chunk, (size_t)n,
						cmd->out_max, &file_size) != 0) {
					to_file = false; /* drop the rest */
					cmd_failed_write = true;
				}
			} else if (cmd->out_fd >= 0) {
				/* dropped: the file could not be written */
			} else if (cmd->out != NULL && cmd->out_len > 0) {
				size_t room = (cmd->out_len > kept + 1)
						      ? cmd->out_len - kept - 1
						      : 0;
				size_t take = ((size_t)n < room) ? (size_t)n
								 : room;

				memcpy(cmd->out + kept, chunk, take);
				kept += take;
				cmd->out[kept] = '\0';
			} else if (cmd->out == NULL) {
				log_bytes(&lines, chunk, (size_t)n);
			}
		}
		if (n == 0) {
			eof = true;
		} else if (waitpid(pid, &status, WNOHANG) == pid) {
			/* Ended, with something else holding the pipe. */
			reaped = true;
			break;
		}
	}
	if (!reaped && !timed_out &&
	    !wait_until(pid, deadline, &status, &lost)) {
		timed_out = true;
	}
	if (timed_out) {
		TEDGE_LOG_WRN("%s: did not finish within %u s; stopping it",
			      lines.name, cmd->timeout_s);
		(void)kill(-pid, SIGTERM);
		if (!wait_until(pid, now_ms() + KILL_GRACE_MS, &status,
				&lost)) {
			(void)kill(-pid, SIGKILL);
			(void)wait_until(pid, 0, &status, &lost);
		}
	}
	running_remove(pid);
	if (capture) {
		(void)close(pipefd[0]);
	}
	if (cmd->out == NULL && cmd->out_fd < 0) {
		log_flush_line(&lines);
	}
	if (cmd_failed_write) {
		TEDGE_LOG_WRN("%s: could not keep all of the output",
			      lines.name);
	}
	if (timed_out) {
		return -ETIMEDOUT;
	}
	if (lost) {
		TEDGE_LOG_ERR("%s: its exit status is lost (is SIGCHLD "
			      "ignored?)",
			      lines.name);
		return -ECHILD;
	}
	if (WIFSIGNALED(status)) {
		return 128 + WTERMSIG(status);
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : -EIO;
}

int tedge_linux_run_command(const char *command, char *output, size_t len,
			    unsigned int timeout_s)
{
	struct tedge_linux_cmd cmd = {
		.command = command,
		.timeout_s = timeout_s,
		.out_fd = -1,
		.out = output,
		.out_len = len,
		.name = "shell",
	};

	return tedge_linux_run(&cmd);
}

void tedge_linux_stop_commands(void)
{
	pid_t groups[MAX_RUNNING];
	int n = 0;
	int64_t deadline = now_ms() + KILL_GRACE_MS;

	(void)pthread_mutex_lock(&running_lock);
	stopping = 1;
	for (int i = 0; i < MAX_RUNNING; i++) {
		if (running[i] > 0) {
			groups[n++] = running[i];
		}
	}
	(void)pthread_mutex_unlock(&running_lock);
	if (n == 0) {
		return;
	}
	for (int i = 0; i < n; i++) {
		TEDGE_LOG_WRN("stopping a command that is still running "
			      "(process group %d)",
			      (int)groups[i]);
		(void)kill(-groups[i], SIGTERM);
	}
	/* The threads that started them reap them; here only the groups are
	 * watched until they are gone. */
	for (;;) {
		bool alive = false;

		for (int i = 0; i < n; i++) {
			if (kill(-groups[i], 0) == 0) {
				alive = true;
			}
		}
		if (!alive) {
			return;
		}
		if (now_ms() >= deadline) {
			break;
		}
		(void)poll(NULL, 0, 50);
	}
	for (int i = 0; i < n; i++) {
		(void)kill(-groups[i], SIGKILL);
	}
}

bool tedge_linux_stopping(void)
{
	return stopping != 0;
}

_Noreturn void tedge_linux_reexec(char *const *argv)
{
	sigset_t none;

	(void)fflush(NULL);
	tedge_port_log_flush();
	(void)sigemptyset(&none);
	(void)sigprocmask(SIG_SETMASK, &none, NULL);
	if (argv != NULL && argv[0] != NULL) {
		(void)execv(argv[0], argv);
		(void)execvp(argv[0], argv);
		TEDGE_LOG_ERR("restart: cannot run %s again (%d); exiting",
			      argv[0], errno);
		tedge_port_log_flush();
	}
	_exit(TEDGE_POSIX_EXIT_RESTART);
}
