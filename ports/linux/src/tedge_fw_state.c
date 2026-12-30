/* SPDX-License-Identifier: Apache-2.0
 *
 * The Linux firmware backend's decisions (tedge_fw_state.h). The core's
 * model is MCUboot's: a new image boots on trial and is kept only once it
 * confirms itself; otherwise the old one comes back. On Linux the
 * bootloader is whatever the install command drives, so the port keeps
 * the version that ran before the install (R) and compares it with the
 * running one (V) at every start:
 *
 *   R == V   the old image runs: the bootloader or the rollback command
 *            restored it, or the install never took effect. Cleared, so
 *            the core reports the update as rolled back.
 *   R != V   the new image runs on trial until the core confirms it.
 *
 * Boots are told apart by the kernel's boot id, so a service manager that
 * starts the agent again within one boot does not count as a boot, and a
 * reboot that did not happen (the agent only started again) is noticed
 * instead of being read as a rollback.
 */

#include "tedge_fw_state.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const phase_names[] = {
	[FW_NONE] = "none",
	[FW_INSTALLING] = "installing",
	[FW_TRIAL] = "trial",
	[FW_ROLLEDBACK] = "rolledback",
};

bool fw_version_valid(const char *version)
{
	size_t len;

	if (version == NULL) {
		return false;
	}
	len = strlen(version);
	if (len == 0 || len >= FW_VERSION_SIZE) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		char c = version[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') || strchr(".+-_~", c) != NULL)) {
			return false;
		}
	}
	return true;
}

static bool parse_uint(const char *s, unsigned int *out)
{
	char *end;
	unsigned long v;

	if (s == NULL || *s < '0' || *s > '9') {
		return false;
	}
	v = strtoul(s, &end, 10);
	if (*end != '\0' || v > 1000000) {
		return false;
	}
	*out = (unsigned int)v;
	return true;
}

int fw_state_parse(const char *text, struct fw_state *st)
{
	char buf[160];
	char *fields[6];
	char *save = NULL, *tok;
	int n = 0;

	memset(st, 0, sizeof(*st));
	if (text == NULL || strlen(text) >= sizeof(buf)) {
		return -EINVAL;
	}
	strcpy(buf, text);
	for (tok = strtok_r(buf, " \t\r\n", &save); tok != NULL && n < 6;
	     tok = strtok_r(NULL, " \t\r\n", &save)) {
		fields[n++] = tok;
	}
	if (n != 5) {
		return -EINVAL;
	}
	for (int p = FW_INSTALLING; p <= FW_ROLLEDBACK; p++) {
		if (strcmp(fields[0], phase_names[p]) == 0) {
			st->phase = (enum fw_phase)p;
		}
	}
	if (st->phase == FW_NONE || !fw_version_valid(fields[1]) ||
	    !parse_uint(fields[2], &st->count) ||
	    !parse_uint(fields[3], &st->attempts) ||
	    strlen(fields[4]) >= sizeof(st->boot)) {
		memset(st, 0, sizeof(*st));
		return -EINVAL;
	}
	strcpy(st->r, fields[1]);
	if (strcmp(fields[4], "-") != 0) {
		strcpy(st->boot, fields[4]);
	}
	return 0;
}

int fw_state_format(const struct fw_state *st, char *buf, size_t len)
{
	int n = snprintf(buf, len, "%s %s %u %u %s\n", phase_names[st->phase],
			 st->r, st->count, st->attempts,
			 st->boot[0] != '\0' ? st->boot : "-");

	return (n > 0 && (size_t)n < len) ? n : -ENOSPC;
}

static void set_boot(struct fw_state *st, const char *boot_id)
{
	snprintf(st->boot, sizeof(st->boot), "%s",
		 boot_id != NULL ? boot_id : "");
}

void fw_state_installing(struct fw_state *st, const char *v,
			 const char *boot_id)
{
	memset(st, 0, sizeof(*st));
	st->phase = FW_INSTALLING;
	snprintf(st->r, sizeof(st->r), "%s", v);
	set_boot(st, boot_id);
}

enum fw_start_action fw_state_start(struct fw_state *st,
				    const struct fw_inputs *in)
{
	bool known = in->boot_id != NULL && in->boot_id[0] != '\0' &&
		     st->boot[0] != '\0';
	bool same_boot = known && strcmp(st->boot, in->boot_id) == 0;
	bool old_image = strcmp(st->r, in->v) == 0;
	/* A boot of the new image counts once: a start in the boot already
	 * counted does not, unless boots cannot be told apart. */
	bool new_boot = !in->reboots || !known || !same_boot;

	switch (st->phase) {
	case FW_NONE:
		return FW_START_NOTHING;

	case FW_INSTALLING:
	case FW_TRIAL:
		if (st->phase == FW_INSTALLING && in->reboots && same_boot &&
		    old_image) {
			/* The agent stopped during the install, in this boot.
			 * The installer may still have switched the bootloader
			 * (an installer daemon such as RAUC finishes on its
			 * own): only a reboot tells. Handled as an install
			 * whose reboot did not happen. */
			st->phase = FW_TRIAL;
			st->count = 0;
		}
		if (st->phase == FW_TRIAL && st->count == 0 && in->reboots &&
		    same_boot && old_image) {
			/* Installed, but the system did not reboot into it:
			 * the agent only started again (the reboot command
			 * failed, or the agent stopped while it waited). This
			 * is not a rollback: the bootloader may still be set
			 * to boot the new image. */
			if (st->attempts < FW_MAX_REBOOTS) {
				st->attempts++;
				return FW_START_REBOOT;
			}
			return FW_START_GIVE_UP;
		}
		if (old_image) {
			return FW_START_CLEAR;
		}
		/* The new image runs: from FW_TRIAL, or from FW_INSTALLING
		 * when power failed after the installer switched slots but
		 * before the port wrote "trial". */
		st->phase = FW_TRIAL;
		st->attempts = 0;
		if (new_boot) {
			st->count++;
		}
		set_boot(st, in->boot_id);
		if (in->has_rollback && st->count > in->trial_boots) {
			st->phase = FW_ROLLEDBACK;
			st->attempts = 1;
			return FW_START_ROLLBACK;
		}
		return FW_START_TRIAL;

	case FW_ROLLEDBACK:
		if (old_image) {
			return FW_START_CLEAR;
		}
		set_boot(st, in->boot_id);
		if (st->attempts < FW_MAX_ROLLBACKS) {
			st->attempts++;
			return FW_START_ROLLBACK;
		}
		/* The rollback ran as often as it may and the new image
		 * still runs: leave it unconfirmed, for the core's deadline
		 * and the bootloader. */
		return FW_START_TRIAL;
	}
	return FW_START_NOTHING;
}

bool fw_state_confirmed(const struct fw_state *st, const char *v)
{
	return st->phase == FW_NONE || strcmp(st->r, v) == 0;
}
