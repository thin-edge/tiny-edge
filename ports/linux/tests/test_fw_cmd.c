/* SPDX-License-Identifier: Apache-2.0
 *
 * The command runner (tedge_linux_run()) with shell scripts: exit status,
 * $1, captured output, a timeout that stops the whole process group, and
 * the child's clean state: no blocked or ignored signals, standard input
 * from /dev/null, no inherited descriptors.
 */

#include "check.h"

#include <tedge/linux.h>

#include <errno.h>
#include <stdbool.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static char out[1024];

static int run(const char *command, const char *arg, unsigned int timeout_s)
{
	struct tedge_linux_cmd cmd = {
		.command = command,
		.arg = arg,
		.timeout_s = timeout_s,
		.out_fd = -1,
		.out = out,
		.out_len = sizeof(out),
		.name = "test",
	};

	return tedge_linux_run(&cmd);
}

static double now_s(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void status_and_output(void)
{
	CHECK(run("exit 0", NULL, 5) == 0);
	CHECK(run("exit 3", NULL, 5) == 3);
	CHECK(run("echo out; echo err >&2", NULL, 5) == 0);
	CHECK(strstr(out, "out") != NULL && strstr(out, "err") != NULL);
	/* $1 is the argument, whatever it holds: it is never parsed by the
	 * shell. */
	CHECK(run("printf '%s' \"$1\"", "/tmp/a b;c", 5) == 0);
	CHECK(strcmp(out, "/tmp/a b;c") == 0);
	CHECK(run("kill -9 $$", NULL, 5) == 128 + SIGKILL);
	CHECK(run("/nonexistent/program", NULL, 5) == 127);
	/* Output beyond the buffer is read and dropped. */
	CHECK(run("i=0; while [ $i -lt 400 ]; do echo 0123456789; "
		  "i=$((i+1)); done",
		  NULL, 10) == 0);
	CHECK(strlen(out) == sizeof(out) - 1);
	/* Standard input is /dev/null: a read ends at once. */
	CHECK(run("read x; echo \"read:$?\"", NULL, 5) == 0);
	CHECK(strstr(out, "read:1") != NULL);
}

/* Gone, or a zombie: an orphan is reaped by PID 1, which in a container may
 * not reap at all. */
static bool stopped(int pid)
{
	char path[64], text[256];
	const char *state;
	FILE *f;

	if (kill(pid, 0) != 0) {
		return true;
	}
	snprintf(path, sizeof(path), "/proc/%d/stat", pid);
	f = fopen(path, "r");
	if (f == NULL) {
		return true;
	}
	if (fgets(text, sizeof(text), f) == NULL) {
		text[0] = '\0';
	}
	fclose(f);
	state = strrchr(text, ')');
	return state != NULL && state[1] == ' ' && state[2] == 'Z';
}

static void timeout(void)
{
	char pidfile[] = "/tmp/tedge-fw-cmd-XXXXXX";
	char script[256], text[32];
	double t0;
	int fd, pid = 0;
	FILE *f;

	fd = mkstemp(pidfile);
	CHECK(fd >= 0);
	close(fd);
	/* A grandchild in the background, which a plain kill of the shell
	 * would leave behind. */
	snprintf(script, sizeof(script),
		 "sleep 30 & echo $! > %s; sleep 30", pidfile);
	t0 = now_s();
	CHECK(run(script, NULL, 1) == -ETIMEDOUT);
	CHECK(now_s() - t0 < 6);
	f = fopen(pidfile, "r");
	if (f != NULL) {
		if (fgets(text, sizeof(text), f) != NULL) {
			pid = atoi(text);
		}
		fclose(f);
	}
	CHECK(pid > 0);
	/* Its process group was stopped: give the kernel a moment. */
	for (int i = 0; i < 50 && pid > 0 && !stopped(pid); i++) {
		usleep(20000);
	}
	CHECK(pid > 0 && stopped(pid));
	unlink(pidfile);

	/* A command that ignores SIGTERM is killed after the grace time. */
	t0 = now_s();
	CHECK(run("trap '' TERM; sleep 30", NULL, 1) == -ETIMEDOUT);
	CHECK(now_s() - t0 < 8);
}

/* The child starts clean, whatever the agent's own state. */
static void child_state(void)
{
	sigset_t block;
	int leak;

	sigemptyset(&block);
	sigaddset(&block, SIGTERM);
	sigaddset(&block, SIGHUP);
	sigprocmask(SIG_BLOCK, &block, NULL);
	signal(SIGPIPE, SIG_IGN);
	leak = open("/dev/null", O_RDONLY); /* not close-on-exec */
	CHECK(leak >= 3);

	/* The child blocks nothing, and does not ignore what the parent
	 * ignores. (A shell may ignore signals of its own: busybox ash
	 * ignores SIGQUIT.) Read from /proc: Linux only. */
#if defined(__linux__)
	CHECK(run("grep -E '^Sig(Blk|Ign)' /proc/self/status", NULL, 5) == 0);
	{
		const char *blk = strstr(out, "SigBlk:");
		const char *ign = strstr(out, "SigIgn:");

		CHECK(blk != NULL && ign != NULL);
		if (blk != NULL && ign != NULL) {
			unsigned long long b = strtoull(blk + 7, NULL, 16);
			unsigned long long g = strtoull(ign + 7, NULL, 16);

			CHECK(b == 0);
			CHECK((g & (1ULL << (SIGPIPE - 1))) == 0);
			CHECK((g & (1ULL << (SIGTERM - 1))) == 0);
		}
	}
#endif
	/* A child stops on SIGTERM. */
	CHECK(run("kill -TERM $$; sleep 5", NULL, 10) == 128 + SIGTERM);
	/* Only 0, 1, and 2 are open (ls itself opens one to read the
	 * directory, so look at what the shell has). */
	CHECK(run("for fd in 3 4 5 6 7 8 9; do "
		  "if [ -e /proc/$$/fd/$fd ]; then echo open:$fd; fi; done",
		  NULL, 5) == 0);
	CHECK(strstr(out, "open:") == NULL);

	close(leak);
	signal(SIGPIPE, SIG_DFL);
	sigprocmask(SIG_UNBLOCK, &block, NULL);
}

/* Output into a file, kept to its last bytes. */
static void output_file(void)
{
	char path[] = "/tmp/tedge-fw-out-XXXXXX";
	struct tedge_linux_cmd cmd = {
		.command = "i=0; while [ $i -lt 2000 ]; do echo line-$i; "
			   "i=$((i+1)); done",
		.timeout_s = 20,
		.out_max = 1000,
		.name = "test",
	};
	struct stat st;
	char tail[64];
	int fd = mkstemp(path);

	CHECK(fd >= 0);
	cmd.out_fd = fd;
	CHECK(tedge_linux_run(&cmd) == 0);
	CHECK(fstat(fd, &st) == 0);
	CHECK(st.st_size >= 1000 && st.st_size <= 2000);
	CHECK(pread(fd, tail, 10, st.st_size - 10) == 10);
	tail[10] = '\0';
	CHECK(strcmp(tail, "line-1999\n") == 0);
	close(fd);
	unlink(path);
}

/* The output of a command without a buffer goes to the log. */
static void to_log(void)
{
	struct tedge_linux_cmd cmd = {
		.command = "echo a line for the log",
		.timeout_s = 5,
		.out_fd = -1,
		.name = "test",
	};

	CHECK(tedge_linux_run(&cmd) == 0);
}

/* More environment, over the agent's own; and the last line kept. */
static void environment_and_last_line(void)
{
	const char *const env[] = { "TE_NEW=a b", "TE_OLD=new", NULL };
	char last[12];
	struct tedge_linux_cmd cmd = {
		.command = "echo \"$TE_NEW,$TE_OLD,${PATH:+path}\"",
		.timeout_s = 5,
		.out_fd = -1,
		.out = out,
		.out_len = sizeof(out),
		.env = env,
	};

	setenv("TE_OLD", "old", 1);
	setenv("TE_OLDER", "kept", 1);
	CHECK(tedge_linux_run(&cmd) == 0);
	CHECK(strcmp(out, "a b,new,path\n") == 0);
	cmd.command = "echo $TE_OLDER";
	CHECK(tedge_linux_run(&cmd) == 0);
	CHECK(strcmp(out, "kept\n") == 0);
	cmd.out = NULL;
	cmd.last = last;
	cmd.last_len = sizeof(last);
	cmd.command = "echo one; echo two three four; echo; echo '  '";
	CHECK(tedge_linux_run(&cmd) == 0);
	CHECK(strcmp(last, "two three f") == 0);
	cmd.command = "printf 'no newline'";
	CHECK(tedge_linux_run(&cmd) == 0);
	CHECK(strcmp(last, "no newline") == 0);
	cmd.command = "exit 1";
	CHECK(tedge_linux_run(&cmd) == 1);
	CHECK(last[0] == '\0');
}

int main(void)
{
	environment_and_last_line();
	status_and_output();
	timeout();
	child_state();
	output_file();
	to_log();
	CHECK(tedge_linux_run_command("echo hi", out, sizeof(out), 5) == 0);
	CHECK(strcmp(out, "hi\n") == 0);
	CHECK_DONE("fw_cmd");
}
