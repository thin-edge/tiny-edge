/* SPDX-License-Identifier: Apache-2.0 */

/* The local line format: one measurement, event, alarm, or clear per line.
 * Pure, and unit-tested (tests/test_line.c).
 *
 *   measurement [@<time>] <type> <series>=<number> [<series>=<number> ...]
 *   event [@<time>] <type> <text>
 *   alarm <severity> <type> <text>
 *   clear <type>
 */

#ifndef AGENT_LINE_H_
#define AGENT_LINE_H_

#include <stddef.h>
#include <stdint.h>

#define LINE_NAME_MAX 39
#define LINE_MAX_VALUES 8
#define LINE_TEXT_MAX 128
/* The core escapes text into fixed buffers (tedge_telemetry.c): 140 bytes
 * for an alarm, 160 for an event. Longer escaped text would be cut. */
#define LINE_ALARM_ESCAPED_MAX 137
#define LINE_EVENT_ESCAPED_MAX 157
/* The core builds a measurement in 224 bytes, with the NUL. */
#define LINE_MEASUREMENT_JSON_MAX 223

enum line_kind {
	LINE_EMPTY, /* blank, or a comment */
	LINE_MEASUREMENT,
	LINE_EVENT,
	LINE_ALARM,
	LINE_CLEAR,
};

struct line_msg {
	enum line_kind kind;
	char type[LINE_NAME_MAX + 1];
	int64_t time_ms; /* 0: now */
	size_t nvalues;
	struct {
		char series[LINE_NAME_MAX + 1];
		double value;
	} values[LINE_MAX_VALUES];
	int severity; /* enum tedge_alarm_severity */
	char text[LINE_TEXT_MAX + 1];
};

/* The largest magnitude a value may have: the core formats values through
 * a long with two decimals, so on targets with a 32-bit long (armv7,
 * mipsel) anything from 21,474,836 up would overflow. */
double line_value_limit(void);

/* Parses one line of @p len bytes (no newline). @return 0, or -EINVAL with
 * the reason in @p why. */
int line_parse(const char *line, size_t len, struct line_msg *out,
	       const char **why);

/* The length of the JSON the core would build for a measurement of these
 * values with a time: what line_parse() checks against
 * LINE_MEASUREMENT_JSON_MAX. */
size_t line_measurement_json_len(const struct line_msg *msg);

#endif /* AGENT_LINE_H_ */
