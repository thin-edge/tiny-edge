/* SPDX-License-Identifier: Apache-2.0 */

/* The Linux firmware backend's state and its decisions: pure, so every
 * case is unit-tested without a device (tests/test_fw_state.c). Not part
 * of the port's API. */

#ifndef TEDGE_FW_STATE_H_
#define TEDGE_FW_STATE_H_

#include <stdbool.h>
#include <stddef.h>

/* Versions as long as the core keeps them (TEDGE_FW_VERSION_SIZE). */
#define FW_VERSION_SIZE 32
/* /proc/sys/kernel/random/boot_id: a UUID, 36 characters. */
#define FW_BOOT_ID_SIZE 40
/* Reboots retried when the one after an install did not happen. */
#define FW_MAX_REBOOTS 3
/* Rollback command runs for one install. */
#define FW_MAX_ROLLBACKS 2

enum fw_phase {
	FW_NONE,
	/* The install command is running (or was, when power failed). */
	FW_INSTALLING,
	/* Installed; the new image is on trial until it confirms. */
	FW_TRIAL,
	/* The rollback command ran; waiting for the old image to start. */
	FW_ROLLEDBACK,
};

/* The state file, one line:
 *
 *   <phase> <R> <count> <attempts> <boot>
 *
 * R: the version running when the install began. count: boots (or starts)
 * of the new image so far. attempts: reboots retried in FW_TRIAL, rollback
 * runs in FW_ROLLEDBACK. boot: the boot id when the state was last written,
 * "-" when unknown. */
struct fw_state {
	enum fw_phase phase;
	char r[FW_VERSION_SIZE];
	unsigned int count;
	unsigned int attempts;
	char boot[FW_BOOT_ID_SIZE];
};

/* What the start-up check sees. */
struct fw_inputs {
	const char *v;       /* the running version */
	const char *boot_id; /* this boot's id, "" when unknown */
	bool reboots;        /* the reset after an install reboots */
	bool has_rollback;   /* a rollback command is configured */
	unsigned int trial_boots;
};

enum fw_start_action {
	FW_START_NOTHING,  /* no update in progress */
	FW_START_CLEAR,    /* the old image runs: delete the state */
	FW_START_TRIAL,    /* the new image runs unconfirmed: save the state */
	FW_START_REBOOT,   /* save the state, then reboot */
	FW_START_ROLLBACK, /* save the state, run the rollback command */
	FW_START_GIVE_UP,  /* the reboot never happened: delete the state */
};

/* @return 0, or -EINVAL for a line that is not a state. */
int fw_state_parse(const char *text, struct fw_state *st);

/* @return the length written, or -ENOSPC. */
int fw_state_format(const struct fw_state *st, char *buf, size_t len);

/* Decides what a start means, and updates @p st (counts, phase, boot) as
 * it should be saved. */
enum fw_start_action fw_state_start(struct fw_state *st,
				    const struct fw_inputs *in);

/* A new state for an install that begins now. */
void fw_state_installing(struct fw_state *st, const char *v,
			 const char *boot_id);

/* False while an update is installed but the running image has not
 * confirmed it. */
bool fw_state_confirmed(const struct fw_state *st, const char *v);

/* True when @p version is one the port accepts: 1 to 31 characters,
 * letters, digits, and ".+-_~". */
bool fw_version_valid(const char *version);

#endif /* TEDGE_FW_STATE_H_ */
