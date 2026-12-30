/* SPDX-License-Identifier: Apache-2.0
 *
 * The firmware backend end to end, without a tenant: this program drives
 * <tedge/port/firmware.h> the way core/src/tedge_firmware.c does (begin,
 * write, finish, request_trial, then is_confirmed and confirm after the
 * reset), with shell-script installers. A restart is simulated by
 * configuring the backend again with the version the "new image" reports,
 * and running the start-up check.
 */

#include "check.h"
#include "tedge_fw_state.h"

#include <tedge/linux.h>
#include <tedge/port/firmware.h>

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char dir[] = "/tmp/tedge-fw-e2e-XXXXXX";
static char state_file[PATH_MAX];
static char slot[PATH_MAX];
static char install_ok[PATH_MAX + 64];
static char commit_ok[PATH_MAX + 64];
static char rollback_cmd[PATH_MAX + 64];
static char marker[PATH_MAX];

static const char image[] = "the new image\n";

static struct tedge_linux_fw_config base(const char *version)
{
	return (struct tedge_linux_fw_config){
		.state_dir = dir,
		.install_command = install_ok,
		.commit_command = commit_ok,
		.running_version = version,
		.reboots = false,
	};
}

static int boot(struct tedge_linux_fw_config cfg)
{
	CHECK(tedge_linux_fw_configure(&cfg) == 0);
	return tedge_linux_fw_start();
}

static bool exists(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0;
}

static int download(void)
{
	int ret = tedge_port_fw_begin();

	if (ret == 0) {
		ret = tedge_port_fw_write(image, 4);
	}
	if (ret == 0) {
		ret = tedge_port_fw_write(image + 4, sizeof(image) - 1 - 4);
	}
	if (ret == 0) {
		ret = tedge_port_fw_finish();
	}
	return ret;
}

static void not_configured(void)
{
	struct tedge_linux_fw_config cfg = base("1.0");

	cfg.install_command = NULL;
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(tedge_port_fw_begin() == -ENOTSUP);
}

static void good_image(void)
{
	char text[64] = "";
	FILE *f;

	CHECK(boot(base("1.0")) == TEDGE_LINUX_FW_RUN);
	CHECK(tedge_port_fw_is_confirmed());
	CHECK(download() == 0);
	CHECK(tedge_port_fw_request_trial() == 0);
	/* The installer got the image as $1. */
	f = fopen(slot, "r");
	CHECK(f != NULL && fgets(text, sizeof(text), f) != NULL);
	if (f != NULL) {
		fclose(f);
	}
	CHECK(strcmp(text, image) == 0);
	/* The image is deleted after the install, and the state kept. */
	CHECK(!exists(dir) || exists(state_file));
	CHECK(tedge_linux_fw_reboot_due());

	/* The reset: the new image starts, on trial. */
	CHECK(boot(base("2.0")) == TEDGE_LINUX_FW_RUN);
	CHECK(!tedge_port_fw_is_confirmed());
	CHECK(tedge_linux_fw_reboot_due());
	/* The core confirms once connected: the commit command runs. */
	CHECK(tedge_port_fw_confirm() == 0);
	CHECK(exists(marker));
	CHECK(tedge_port_fw_is_confirmed());
	CHECK(!exists(state_file));
	CHECK(!tedge_linux_fw_reboot_due());
	unlink(marker);
	{
		char v[16];

		CHECK(tedge_port_fw_running_version(v, sizeof(v)) == 0);
		CHECK(strcmp(v, "2.0") == 0);
	}
}

static void install_fails(void)
{
	struct tedge_linux_fw_config cfg = base("1.0");
	char image_path[PATH_MAX];

	cfg.install_command = "echo the installer refused it; exit 1";
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(download() == 0);
	CHECK(tedge_port_fw_request_trial() == -EIO);
	snprintf(image_path, sizeof(image_path), "%s/firmware/image", dir);
	CHECK(!exists(image_path));
	CHECK(!exists(state_file));
	CHECK(tedge_port_fw_is_confirmed());
	CHECK(!tedge_linux_fw_reboot_due());

	cfg.install_command = "sleep 10";
	cfg.install_timeout_s = 1;
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(download() == 0);
	CHECK(tedge_port_fw_request_trial() == -ETIMEDOUT);
	CHECK(!exists(state_file));
}

/* The agent stops during the install (power, a kill): the old image is
 * still the one that runs, so the state is cleared. */
static void interrupted(void)
{
	struct tedge_linux_fw_config cfg = base("1.0");
	pid_t pid;

	cfg.install_command = "sleep 3";
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(download() == 0);
	pid = fork();
	if (pid == 0) {
		(void)tedge_port_fw_request_trial();
		_exit(0);
	}
	usleep(500000);
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
	CHECK(exists(state_file));
	CHECK(boot(base("1.0")) == TEDGE_LINUX_FW_RUN);
	CHECK(!exists(state_file));
	CHECK(tedge_port_fw_is_confirmed());
}

/* The new image never confirms: after trial_boots starts, the rollback
 * command runs and the agent asks for a reboot; the old image then starts
 * and the state is cleared (the core reports "rolled back"). */
static void rolled_back(void)
{
	struct tedge_linux_fw_config cfg = base("1.0");

	cfg.rollback_command = rollback_cmd;
	cfg.trial_boots = 2;
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(download() == 0);
	CHECK(tedge_port_fw_request_trial() == 0);

	cfg.running_version = "2.0";
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(!exists(marker));
	CHECK(boot(cfg) == TEDGE_LINUX_FW_REBOOT);
	CHECK(exists(marker)); /* the rollback command ran */
	unlink(marker);

	cfg.running_version = "1.0";
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(!exists(state_file));
	CHECK(tedge_port_fw_is_confirmed());

	/* A rollback that fails leaves the image on trial, and is not run
	 * for ever. */
	cfg.rollback_command = "exit 1";
	cfg.trial_boots = 1;
	cfg.running_version = "1.0";
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(download() == 0);
	CHECK(tedge_port_fw_request_trial() == 0);
	cfg.running_version = "2.0";
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN); /* boot 1 */
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN); /* rollback 1 failed */
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN); /* rollback 2 failed */
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN); /* no more */
	CHECK(!tedge_port_fw_is_confirmed());
	unlink(state_file);
}

static void commit_fails(void)
{
	struct tedge_linux_fw_config cfg = base("1.0");

	cfg.commit_command = "exit 2";
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(download() == 0);
	CHECK(tedge_port_fw_request_trial() == 0);
	cfg.running_version = "2.0";
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(tedge_port_fw_confirm() == -EIO);
	CHECK(!tedge_port_fw_is_confirmed());
	CHECK(exists(state_file));
	unlink(state_file);
}

/* With a reboot command: the reset did not reboot (same boot id, old
 * version). The agent asks for the reboot again, a few times, instead of
 * reading it as a rollback. */
static void reboot_not_done(void)
{
	struct tedge_linux_fw_config cfg = base("1.0");

	cfg.reboots = true;
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(download() == 0);
	CHECK(tedge_port_fw_request_trial() == 0);
	if (!exists("/proc/sys/kernel/random/boot_id")) {
		printf("skipped: no boot id on this system\n");
		unlink(state_file);
		return;
	}
	for (int i = 0; i < FW_MAX_REBOOTS; i++) {
		CHECK(boot(cfg) == TEDGE_LINUX_FW_REBOOT);
		CHECK(tedge_linux_fw_reboot_due());
	}
	CHECK(boot(cfg) == TEDGE_LINUX_FW_RUN);
	CHECK(!exists(state_file));
}

static void damaged_state(void)
{
	FILE *f = fopen(state_file, "w");

	fputs("garbage\n", f);
	fclose(f);
	CHECK(boot(base("1.0")) == TEDGE_LINUX_FW_RUN);
	CHECK(!exists(state_file));
	CHECK(tedge_port_fw_is_confirmed());
}

static void bad_config(void)
{
	struct tedge_linux_fw_config cfg = base("a version with spaces");

	CHECK(tedge_linux_fw_configure(&cfg) == -EINVAL);
	cfg = base("12345678901234567890123456789012");
	CHECK(tedge_linux_fw_configure(&cfg) == -EINVAL);
	cfg = base("1.0");
	cfg.state_dir = NULL;
	CHECK(tedge_linux_fw_configure(&cfg) == -EINVAL);
}

int main(void)
{
	char cmd[PATH_MAX + 16];

	if (mkdtemp(dir) == NULL) {
		perror("mkdtemp");
		return 1;
	}
	snprintf(state_file, sizeof(state_file), "%s/firmware/state", dir);
	snprintf(slot, sizeof(slot), "%s/slot", dir);
	snprintf(marker, sizeof(marker), "%s/marker", dir);
	snprintf(install_ok, sizeof(install_ok), "cp \"$1\" %s", slot);
	snprintf(commit_ok, sizeof(commit_ok), "touch %s", marker);
	snprintf(rollback_cmd, sizeof(rollback_cmd), "touch %s", marker);

	bad_config();
	not_configured();
	good_image();
	install_fails();
	interrupted();
	rolled_back();
	commit_fails();
	reboot_not_done();
	damaged_state();
	snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
	if (system(cmd) != 0) {
		fprintf(stderr, "%s: failed\n", cmd);
	}
	CHECK_DONE("fw_e2e");
}
