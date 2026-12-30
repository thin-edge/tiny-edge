/* SPDX-License-Identifier: Apache-2.0
 *
 * The firmware state machine: every case of the design's tables.
 * R is the version before the install, V the one running at start.
 */

#include "check.h"
#include "tedge_fw_state.h"

#include <string.h>

#define BOOT_A "11111111-1111-1111-1111-111111111111"
#define BOOT_B "22222222-2222-2222-2222-222222222222"
#define BOOT_C "33333333-3333-3333-3333-333333333333"

static struct fw_inputs in(const char *v, const char *boot, bool reboots,
			   bool rollback, unsigned int trial_boots)
{
	return (struct fw_inputs){ .v = v, .boot_id = boot, .reboots = reboots,
				   .has_rollback = rollback,
				   .trial_boots = trial_boots };
}

static struct fw_state trial(const char *r, unsigned int count,
			     unsigned int attempts, const char *boot)
{
	struct fw_state st;

	fw_state_installing(&st, r, boot);
	st.phase = FW_TRIAL;
	st.count = count;
	st.attempts = attempts;
	return st;
}

static void format_and_parse(void)
{
	struct fw_state st, back;
	char text[160];

	fw_state_installing(&st, "1.0.0", BOOT_A);
	CHECK(fw_state_format(&st, text, sizeof(text)) > 0);
	CHECK(strcmp(text, "installing 1.0.0 0 0 " BOOT_A "\n") == 0);
	CHECK(fw_state_parse(text, &back) == 0);
	CHECK(back.phase == FW_INSTALLING && strcmp(back.r, "1.0.0") == 0);
	CHECK(strcmp(back.boot, BOOT_A) == 0);

	/* No boot id: "-". */
	fw_state_installing(&st, "2", "");
	CHECK(fw_state_format(&st, text, sizeof(text)) > 0);
	CHECK(strcmp(text, "installing 2 0 0 -\n") == 0);
	CHECK(fw_state_parse(text, &back) == 0 && back.boot[0] == '\0');

	CHECK(fw_state_parse("trial 1.0 3 1 -", &back) == 0);
	CHECK(back.phase == FW_TRIAL && back.count == 3 && back.attempts == 1);
	CHECK(fw_state_parse("rolledback 1.0 3 2 x", &back) == 0);
	CHECK(back.phase == FW_ROLLEDBACK);

	/* Damaged files. */
	CHECK(fw_state_parse("", &back) != 0);
	CHECK(fw_state_parse("trial", &back) != 0);
	CHECK(fw_state_parse("trial 1.0 x 0 -", &back) != 0);
	CHECK(fw_state_parse("trial 1.0 1 0 - extra", &back) != 0);
	CHECK(fw_state_parse("bogus 1.0 1 0 -", &back) != 0);
	CHECK(fw_state_parse("trial 1/0 1 0 -", &back) != 0);
	CHECK(fw_state_parse("none 1.0 1 0 -", &back) != 0);
	CHECK(back.phase == FW_NONE);
}

static void versions(void)
{
	CHECK(fw_version_valid("1.2.3"));
	CHECK(fw_version_valid("2026.11.0+build_7~rc-1"));
	CHECK(!fw_version_valid(""));
	CHECK(!fw_version_valid(NULL));
	CHECK(!fw_version_valid("1.0 beta"));
	CHECK(!fw_version_valid("1.0;reboot"));
	CHECK(!fw_version_valid("../x"));
	CHECK(fw_version_valid("1234567890123456789012345678901"));  /* 31 */
	CHECK(!fw_version_valid("12345678901234567890123456789012")); /* 32 */
}

/* With a reboot command and boot ids: the A/B installers. */
static void reboot_mode(void)
{
	struct fw_state st;
	struct fw_inputs i;

	/* No state: nothing to do, confirmed. */
	memset(&st, 0, sizeof(st));
	i = in("1.0", BOOT_A, true, false, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_NOTHING);
	CHECK(fw_state_confirmed(&st, "1.0"));

	/* The new image boots: on trial, its boot counted, unconfirmed. */
	st = trial("1.0", 0, 0, BOOT_A);
	i = in("2.0", BOOT_B, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(st.count == 1 && strcmp(st.boot, BOOT_B) == 0);
	CHECK(!fw_state_confirmed(&st, "2.0"));

	/* The agent starts again in the same boot (systemd restarted it):
	 * not a boot. */
	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(st.count == 1);

	/* A second boot unconfirmed, with a rollback command: rollback. */
	i = in("2.0", BOOT_C, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_ROLLBACK);
	CHECK(st.phase == FW_ROLLEDBACK && st.attempts == 1 && st.count == 2);
	CHECK(!fw_state_confirmed(&st, "2.0"));

	/* The rollback took effect: the old image runs; cleared, and the
	 * core reports the update as rolled back. */
	i = in("1.0", BOOT_A, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_CLEAR);

	/* The rollback did not take effect: once more, then no more. */
	st = trial("1.0", 2, 1, BOOT_B);
	st.phase = FW_ROLLEDBACK;
	i = in("2.0", BOOT_C, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_ROLLBACK);
	CHECK(st.attempts == 2);
	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(st.phase == FW_ROLLEDBACK && !fw_state_confirmed(&st, "2.0"));

	/* Without a rollback command the bootloader decides: the image
	 * stays on trial whatever the count, for the core's deadline. */
	st = trial("1.0", 5, 0, BOOT_A);
	i = in("2.0", BOOT_B, true, false, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(st.count == 6);

	/* trial_boots = 3: rolled back at the fourth boot. */
	st = trial("1.0", 0, 0, BOOT_A);
	for (int b = 0; b < 3; b++) {
		char boot[8];

		snprintf(boot, sizeof(boot), "b%d", b);
		i = in("2.0", boot, true, true, 3);
		CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	}
	i = in("2.0", "b3", true, true, 3);
	CHECK(fw_state_start(&st, &i) == FW_START_ROLLBACK);

	/* The bootloader rolled back by itself (RAUC, U-Boot bootcount): the
	 * old image runs at the next boot; cleared. */
	st = trial("1.0", 1, 0, BOOT_B);
	i = in("1.0", BOOT_C, true, false, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_CLEAR);
}

/* The reset after the install did not reboot the system: the agent only
 * started again (the reboot command failed, or a crash during the wait).
 * The bootloader may still be set to the new image: not a rollback. */
static void reboot_did_not_happen(void)
{
	struct fw_state st = trial("1.0", 0, 0, BOOT_A);
	struct fw_inputs i = in("1.0", BOOT_A, true, false, 1);

	for (unsigned int n = 1; n <= FW_MAX_REBOOTS; n++) {
		CHECK(fw_state_start(&st, &i) == FW_START_REBOOT);
		CHECK(st.attempts == n && st.phase == FW_TRIAL);
	}
	/* Given up: cleared, with an error in the log. */
	CHECK(fw_state_start(&st, &i) == FW_START_GIVE_UP);

	/* The reboot did happen in the end: the new image's first boot. */
	st = trial("1.0", 0, 2, BOOT_A);
	i = in("2.0", BOOT_B, true, false, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(st.count == 1 && st.attempts == 0);

	/* Without boot ids the cases cannot be told apart: the old version
	 * is read as a rollback. */
	st = trial("1.0", 0, 0, "");
	i = in("1.0", "", true, false, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_CLEAR);
}

/* Power lost during the install. */
static void power_loss(void)
{
	struct fw_state st;
	struct fw_inputs i;

	/* The old slot is still active: cleared; the core reports the
	 * operation as failed. */
	fw_state_installing(&st, "1.0", BOOT_A);
	i = in("1.0", BOOT_B, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_CLEAR);

	/* The installer had switched slots: the new image runs, on trial
	 * like any other. */
	fw_state_installing(&st, "1.0", BOOT_A);
	i = in("2.0", BOOT_B, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(st.phase == FW_TRIAL && st.count == 1);
	CHECK(!fw_state_confirmed(&st, "2.0"));

	/* The agent was stopped during the install, same boot: the
	 * installer may have switched the bootloader, so only a reboot
	 * tells. Rebooted like an install whose reboot did not happen. */
	fw_state_installing(&st, "1.0", BOOT_A);
	i = in("1.0", BOOT_A, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_REBOOT);
	CHECK(st.phase == FW_TRIAL && st.count == 0 && st.attempts == 1);
	CHECK(!fw_state_confirmed(&st, "2.0"));
	/* After the reboot, the old image: cleared (rolled back). */
	i = in("1.0", BOOT_B, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_CLEAR);
	/* After the reboot, the new image: on trial. */
	fw_state_installing(&st, "1.0", BOOT_A);
	i = in("1.0", BOOT_A, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_REBOOT);
	i = in("2.0", BOOT_B, true, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(st.count == 1 && st.attempts == 0);

	/* Same, but the installer needs no reboot: the old image runs, and
	 * the stop killed the installer; cleared. */
	fw_state_installing(&st, "1.0", BOOT_A);
	i = in("1.0", BOOT_A, false, true, 1);
	CHECK(fw_state_start(&st, &i) == FW_START_CLEAR);
}

/* firmware.reboot_command = none: an installer that takes effect without a
 * reboot; starts are counted. */
static void exec_mode(void)
{
	struct fw_state st = trial("1.0", 0, 0, BOOT_A);
	struct fw_inputs i = in("2.0", BOOT_A, false, true, 3);

	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(st.count == 1);
	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(fw_state_start(&st, &i) == FW_START_TRIAL);
	CHECK(st.count == 3);
	CHECK(fw_state_start(&st, &i) == FW_START_ROLLBACK);

	/* The install changed nothing: the old version runs; cleared. */
	st = trial("1.0", 0, 0, BOOT_A);
	i = in("1.0", BOOT_A, false, true, 3);
	CHECK(fw_state_start(&st, &i) == FW_START_CLEAR);
}

static void confirmed(void)
{
	struct fw_state st = trial("1.0", 1, 0, BOOT_A);

	CHECK(!fw_state_confirmed(&st, "2.0"));
	CHECK(fw_state_confirmed(&st, "1.0"));
	memset(&st, 0, sizeof(st));
	CHECK(fw_state_confirmed(&st, "2.0"));
}

int main(void)
{
	format_and_parse();
	versions();
	reboot_mode();
	reboot_did_not_happen();
	power_loss();
	exec_mode();
	confirmed();
	CHECK_DONE("fw_state");
}
