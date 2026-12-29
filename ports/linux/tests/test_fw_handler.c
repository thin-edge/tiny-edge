/* SPDX-License-Identifier: Apache-2.0
 *
 * The firmware handler (firmware.handler) with the core's own flow, without
 * a tenant: a request the check step refuses, the verify step that passes,
 * passes late, or never passes, the rollback after it, and what the old
 * image reports. The handler is a real script. Each part runs in a process
 * of its own, as each start of the agent does.
 */

#include "check.h"

#include <tedge/linux.h>
#include <tedge/port/firmware.h>
#include <tedge/port/kv.h>
#include <tedge/port/os.h>
#include <tedge/posix.h>
#include <tedge/tedge.h>

#include "tedge_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char dir[] = "/tmp/tedge-fw-handler-XXXXXX";
static char handler[PATH_MAX];

static const char script[] =
	"#!/bin/sh\n"
	"cd \"$(dirname \"$0\")\" || exit 1\n"
	"echo \"$1 $TINY_EDGE_HANDLER_API $TINY_EDGE_OLD_VERSION"
	" $TINY_EDGE_NEW_VERSION ${TINY_EDGE_FIRMWARE_NAME:--}\" >>steps\n"
	"case $1 in\n"
	"check) [ ! -e busy ] || { echo 'the machine is running' >&2; exit 1; } ;;\n"
	"install) [ ! -e bad ] || { echo 'wrong signature'; echo; exit 1; }\n"
	"  cp \"$TINY_EDGE_IMAGE\" slot ;;\n"
	"verify) [ -e healthy ] || { echo no answer from my-app; exit 1; } ;;\n"
	"commit) [ ! -e stuck ] || exit 7 ;;\n"
	"rollback) touch rolledback ;;\n"
	"esac\n";

static void put(const char *name, const char *text)
{
	char path[PATH_MAX];
	FILE *f;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	f = fopen(path, "w");
	CHECK(f != NULL);
	if (f != NULL) {
		fputs(text, f);
		fclose(f);
	}
}

static void rm(const char *name)
{
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	(void)unlink(path);
}

static bool there(const char *name)
{
	char path[PATH_MAX];

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	return access(path, F_OK) == 0;
}

/* Whether the handler's record has @p line. */
static bool stepped(const char *line)
{
	char path[PATH_MAX], buf[160];
	bool found = false;
	FILE *f;

	snprintf(path, sizeof(path), "%s/steps", dir);
	f = fopen(path, "r");
	while (f != NULL && fgets(buf, sizeof(buf), f) != NULL) {
		buf[strcspn(buf, "\n")] = '\0';
		found = found || strcmp(buf, line) == 0;
	}
	if (f != NULL) {
		fclose(f);
	}
	return found;
}

static int on_request(const char *name, const char *version, char *reason,
		      size_t len, void *user_data)
{
	(void)user_data;
	return tedge_linux_fw_check(name, version, reason, len);
}

static int on_reason(char *reason, size_t len, void *user_data)
{
	(void)user_data;
	return tedge_linux_fw_reason(reason, len);
}

static int on_confirm(void *user_data)
{
	(void)user_data;
	return tedge_linux_fw_verify();
}

/* A start of the agent with @p version running. @return what the start-up
 * check asks for. */
static int start(const char *version, const char *path)
{
	static struct tedge_hooks hooks = {
		.firmware_request = on_request,
		.firmware_reason = on_reason,
		.firmware_confirm_check = on_confirm,
	};
	struct tedge_linux_fw_config fw = {
		.state_dir = dir,
		.handler = path,
		.running_version = version,
		.verify_timeout_s = 4,
		.verify_interval_s = 1,
		.reboots = false,
	};
	struct tedge_posix_config cfg = {
		.state_dir = dir,
		.firmware_name = "app",
		.firmware_version = version,
	};
	struct tedge_identity id = { .external_id = "fw-handler-test" };
	int ret;

	CHECK(tedge_posix_configure(&cfg) == 0);
	CHECK(tedge_linux_fw_configure(&fw) == 0);
	ret = tedge_linux_fw_start();
	CHECK(tedge_init(&id, &hooks) == 0);
	return ret;
}

/* The next event within @p seconds, asking about the test boot meanwhile as
 * the client's loop does. */
static bool next_event(struct tedge_fw_event *ev, int seconds)
{
	for (int i = 0; i < seconds * 10; i++) {
		tedge_fw_poll_confirm();
		if (tedge_fw_poll_event(ev) == 0) {
			return true;
		}
		tedge_port_sleep_ms(100);
	}
	return false;
}

static void expect(enum tedge_fw_event_type type, const char *text)
{
	struct tedge_fw_event ev;

	if (!next_event(&ev, 15)) {
		fprintf(stderr, "no event; expected \"%s\"\n", text);
		failures++;
		return;
	}
	if (ev.type != type || strcmp(ev.text, text) != 0) {
		fprintf(stderr, "event %d \"%s\"; expected %d \"%s\"\n",
			(int)ev.type, ev.text, (int)type, text);
		failures++;
	}
}

static const char request[] = "515,dev,app,2.0,https://127.0.0.1:1/image";

static void check_refuses(void)
{
	char reason[128] = "";

	put("busy", "");
	CHECK(start("1.0", handler) == TEDGE_LINUX_FW_RUN);
	CHECK(tedge_fw_request(request, reason, sizeof(reason)) == 0);
	expect(TEDGE_FW_FAILED, "check failed: the machine is running");
	CHECK(!tedge_fw_busy());
	CHECK(stepped("check 1 1.0 2.0 app"));
	rm("busy");
}

static void not_configured(void)
{
	char reason[128] = "";

	CHECK(start("1.0", NULL) == TEDGE_LINUX_FW_RUN);
	CHECK(tedge_fw_request(request, reason, sizeof(reason)) == 0);
	expect(TEDGE_FW_FAILED,
	       "firmware update is not configured on this device");
}

/* A handler another user can change is not run. */
static void unsafe_handler(void)
{
	char reason[256] = "";

	CHECK(start("1.0", handler) == TEDGE_LINUX_FW_RUN);
	CHECK(chmod(handler, 0777) == 0);
	CHECK(tedge_linux_fw_handler_ok(handler, reason, sizeof(reason)) ==
	      -EPERM);
	CHECK(tedge_linux_fw_check("app", "2.0", reason, sizeof(reason)) != 0);
	CHECK(strstr(reason, "other users") != NULL);
	CHECK(chmod(handler, 0600) == 0);
	CHECK(tedge_linux_fw_handler_ok(handler, reason, sizeof(reason)) ==
	      -EACCES);
	CHECK(chmod(handler, 0755) == 0);
	CHECK(tedge_linux_fw_handler_ok(handler, reason, sizeof(reason)) == 0);
	CHECK(tedge_linux_fw_handler_ok("/nonexistent/x", reason,
					sizeof(reason)) == -ENOENT);
}

static void write_image(void)
{
	CHECK(tedge_port_fw_begin() == 0);
	CHECK(tedge_port_fw_write("image", 5) == 0);
	CHECK(tedge_port_fw_finish() == 0);
}

/* The download itself needs a tenant: the port is driven as the core
 * drives it, and the core's marker written as it writes it. */
static void install(void)
{
	char reason[128];

	CHECK(start("1.0", handler) == TEDGE_LINUX_FW_RUN);
	CHECK(tedge_linux_fw_check("app", "2.0", reason, sizeof(reason)) == 0);
	write_image();
	CHECK(tedge_port_fw_request_trial() == 0);
	CHECK(stepped("install 1 1.0 2.0 app"));
	CHECK(there("slot"));
	CHECK(tedge_port_kv_set(TEDGE_KEY_FIRMWARE, "app,2.0", 7) == 0);
}

static void install_fails(void)
{
	char reason[128] = "";

	put("bad", "");
	CHECK(start("1.0", handler) == TEDGE_LINUX_FW_RUN);
	CHECK(tedge_linux_fw_check("app", "2.0", reason, sizeof(reason)) == 0);
	write_image();
	CHECK(tedge_port_fw_request_trial() == -EIO);
	/* The last line that is not blank. */
	CHECK(tedge_linux_fw_reason(reason, sizeof(reason)) == 0);
	CHECK(strcmp(reason, "install failed: wrong signature") == 0);
	rm("bad");
	/* The next update starts without the old reason. */
	write_image();
	CHECK(tedge_linux_fw_reason(reason, sizeof(reason)) == -ENOENT);
}

/* The application takes a while to come up: the image is confirmed once it
 * has, and no other update may start until then. */
static void verify_passes_late(void)
{
	struct tedge_fw_event ev;
	char reason[128] = "";

	CHECK(start("2.0", handler) == TEDGE_LINUX_FW_RUN);
	tedge_fw_on_connected();
	CHECK(!next_event(&ev, 2));
	CHECK(!tedge_port_fw_is_confirmed());
	CHECK(tedge_fw_request("515,dev,app,3.0,https://127.0.0.1:1/image",
			       reason, sizeof(reason)) == -EBUSY);
	CHECK(strstr(reason, "not confirmed") != NULL);
	put("healthy", "");
	expect(TEDGE_FW_INSTALLED, "2.0");
	CHECK(tedge_port_fw_is_confirmed());
	CHECK(stepped("verify 1 1.0 2.0 -"));
	CHECK(stepped("commit 1 1.0 2.0 -"));
	rm("healthy");
}

static void verify_refuses(void)
{
	CHECK(start("2.0", handler) == TEDGE_LINUX_FW_RUN);
	tedge_fw_on_connected();
	expect(TEDGE_FW_FAILED,
	       "verify failed: no answer from my-app; 2.0 will be rolled back");
	CHECK(!tedge_port_fw_is_confirmed());
	CHECK(!there("rolledback"));
}

/* At once, with trial boots left. */
static void rolls_back(void)
{
	CHECK(start("2.0", handler) == TEDGE_LINUX_FW_REBOOT);
	CHECK(there("rolledback"));
	CHECK(stepped("rollback 1 1.0 2.0 -"));
}

static void old_image_reports(void)
{
	CHECK(start("1.0", handler) == TEDGE_LINUX_FW_RUN);
	tedge_fw_on_connected();
	expect(TEDGE_FW_REVERTED, "2.0 was rolled back to 1.0: verify failed: "
				  "no answer from my-app");
	CHECK(tedge_port_fw_is_confirmed());
}

static void commit_fails(void)
{
	struct tedge_fw_event ev;
	char reason[128] = "";

	put("healthy", "");
	put("stuck", "");
	CHECK(start("2.0", handler) == TEDGE_LINUX_FW_RUN);
	tedge_fw_on_connected();
	CHECK(!next_event(&ev, 3));
	CHECK(!tedge_port_fw_is_confirmed());
	CHECK(tedge_linux_fw_reason(reason, sizeof(reason)) == 0);
	CHECK(strcmp(reason, "commit failed: exit status 7") == 0);
}

/* A reason is valid UTF-8 whatever the tool printed, also where it is
 * cut. */
static void reason_is_utf8(void)
{
	char reason[300] = "";
	size_t len;

	put("busy", "");
	put("handler",
	    "#!/bin/sh\nprintf 'caf\\351 '\n"
	    "i=0; while [ $i -lt 60 ]; do printf '\\303\\244'; i=$((i+1)); done\n"
	    "exit 1\n");
	CHECK(start("1.0", handler) == TEDGE_LINUX_FW_RUN);
	CHECK(tedge_linux_fw_check("app", "2.0", reason, sizeof(reason)) != 0);
	CHECK(strncmp(reason, "check failed: caf? \303\244", 21) == 0);
	len = strlen(reason);
	CHECK(len < 128);
	/* Whole characters, or '?' for the one that was cut. */
	CHECK((unsigned char)reason[len - 1] == 0xA4 || reason[len - 1] == '?');
	rm("busy");
}

static void in_process(const char *name, void (*part)(void))
{
	int status = 0;
	pid_t pid;

	fflush(NULL);
	pid = fork();
	if (pid == 0) {
		failures = 0;
		part();
		fflush(NULL);
		_exit(failures == 0 ? 0 : 1);
	}
	(void)waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		fprintf(stderr, "%s failed\n", name);
		failures++;
	}
}

#define PART(fn) in_process(#fn, fn)

int main(void)
{
	char cmd[PATH_MAX];

	if (mkdtemp(dir) == NULL) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(handler, sizeof(handler), "%s/handler", dir);
	umask(022);
	put("handler", script);
	CHECK(chmod(handler, 0755) == 0);

	PART(check_refuses);
	PART(not_configured);
	PART(unsafe_handler);
	PART(install_fails);

	PART(install);
	PART(verify_passes_late);

	PART(install);
	PART(verify_refuses);
	PART(rolls_back);
	PART(old_image_reports);

	PART(install);
	PART(commit_fails);
	PART(reason_is_utf8);

	snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
	if (system(cmd) != 0) {
		fprintf(stderr, "%s: failed\n", cmd);
	}
	CHECK_DONE("fw_handler");
}
