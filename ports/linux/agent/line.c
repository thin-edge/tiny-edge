/* SPDX-License-Identifier: Apache-2.0
 *
 * The local line format (line.h). Every field is bounded here, against the
 * limits of the core's message buffers, so a line is either sent whole or
 * refused with a reason: never cut short on the way out.
 */

#include "line.h"

#include <tedge/tedge.h>

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* "time":"2026-01-01T00:00:00Z", as the core writes it. */
#define TIME_FIELD_LEN 30
/* Unix seconds the line format accepts: 2000-01-01 to 2100-01-01. */
#define TIME_MIN 946684800LL
#define TIME_MAX 4102444800LL

double line_value_limit(void)
{
	/* Two decimals through a long: |v| * 100 must stay below LONG_MAX. */
	return (double)(LONG_MAX / 100) - 1.0;
}

static bool is_space(char c)
{
	return c == ' ' || c == '\t';
}

/* The next word of [*p, end), into @p out (@p cap with the NUL).
 * @return its length, 0 at the end, or -1 when it does not fit. */
static int next_word(const char **p, const char *end, char *out, size_t cap)
{
	const char *s = *p;
	size_t len;

	while (s < end && is_space(*s)) {
		s++;
	}
	len = 0;
	while (s + len < end && !is_space(s[len])) {
		len++;
	}
	*p = s + len;
	if (len >= cap) {
		return -1;
	}
	memcpy(out, s, len);
	out[len] = '\0';
	return (int)len;
}

static bool name_ok(const char *s)
{
	size_t len = strlen(s);

	if (len == 0 || len > LINE_NAME_MAX) {
		return false;
	}
	for (size_t i = 0; i < len; i++) {
		char c = s[i];

		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') || c == '_' || c == '-')) {
			return false;
		}
	}
	return true;
}

/* A decimal number: digits, one point, an exponent; nothing strtod()
 * would also take (hex, inf, nan). */
static bool number_ok(const char *s, double *out)
{
	char *end;
	double v;

	if (*s == '\0' || strspn(s, "0123456789+-.eE") != strlen(s) ||
	    strpbrk(s, "0123456789") == NULL) {
		return false;
	}
	v = strtod(s, &end);
	if (*end != '\0' || !isfinite(v)) {
		return false;
	}
	*out = v;
	return true;
}

static bool time_ok(const char *s, int64_t *ms)
{
	char *end;
	long long v;

	if (*s < '0' || *s > '9') {
		return false;
	}
	errno = 0;
	v = strtoll(s, &end, 10);
	if (errno != 0 || *end != '\0' || v < TIME_MIN || v >= TIME_MAX) {
		return false;
	}
	*ms = (int64_t)v * 1000;
	return true;
}

/* Valid UTF-8, no control characters. @return the length the core's JSON
 * escaping gives it, or 0 when it is refused. */
static size_t text_escaped_len(const char *s, size_t len)
{
	size_t esc = 0;

	for (size_t i = 0; i < len;) {
		unsigned char c = (unsigned char)s[i];
		size_t follow;

		if (c < 0x20 || c == 0x7f) {
			return 0;
		}
		if (c < 0x80) {
			esc += (c == '"' || c == '\\') ? 2 : 1;
			i++;
			continue;
		}
		if (c >= 0xc2 && c <= 0xdf) {
			follow = 1;
		} else if (c >= 0xe0 && c <= 0xef) {
			follow = 2;
		} else if (c >= 0xf0 && c <= 0xf4) {
			follow = 3;
		} else {
			return 0;
		}
		if (i + follow >= len) {
			return 0; /* cut short */
		}
		for (size_t k = 1; k <= follow; k++) {
			if (((unsigned char)s[i + k] & 0xc0) != 0x80) {
				return 0;
			}
		}
		/* Overlong and surrogate forms. */
		if ((c == 0xe0 && (unsigned char)s[i + 1] < 0xa0) ||
		    (c == 0xed && (unsigned char)s[i + 1] > 0x9f) ||
		    (c == 0xf0 && (unsigned char)s[i + 1] < 0x90) ||
		    (c == 0xf4 && (unsigned char)s[i + 1] > 0x8f)) {
			return 0;
		}
		esc += follow + 1;
		i += follow + 1;
	}
	return esc;
}

/* As the core's put_number(): "%ld.%02ld", with a sign for -0.xx. */
static size_t number_len(double v)
{
	long scaled = (long)(v * 100.0 + (v >= 0 ? 0.5 : -0.5));
	long whole = scaled / 100;
	char buf[48];

	return (size_t)snprintf(buf, sizeof(buf), "%s%ld.00",
				(scaled < 0 && whole == 0) ? "-" : "", whole);
}

size_t line_measurement_json_len(const struct line_msg *msg)
{
	size_t n = 1 + TIME_FIELD_LEN; /* "{" and the time */

	for (size_t i = 0; i < msg->nvalues; i++) {
		n += (i ? 1 : 0) + strlen(msg->values[i].series) + 3 +
		     number_len(msg->values[i].value);
	}
	return n + 1; /* "}" */
}

static int refuse(const char **why, const char *reason)
{
	*why = reason;
	return -EINVAL;
}

/* The rest of the line after the parsed words: the text. */
static int take_text(const char *p, const char *end, struct line_msg *out,
		     size_t escaped_max, const char **why)
{
	size_t len, esc;

	while (p < end && is_space(*p)) {
		p++;
	}
	len = (size_t)(end - p);
	if (len == 0) {
		return refuse(why, "the text is missing");
	}
	if (len > LINE_TEXT_MAX) {
		return refuse(why, "the text is longer than 128 bytes");
	}
	esc = text_escaped_len(p, len);
	if (esc == 0) {
		return refuse(why, "the text has a control character or is "
				   "not valid UTF-8");
	}
	if (esc > escaped_max) {
		return refuse(why, "the text is too long once its quotes and "
				   "backslashes are escaped");
	}
	memcpy(out->text, p, len);
	out->text[len] = '\0';
	return 0;
}

int line_parse(const char *line, size_t len, struct line_msg *out,
	       const char **why)
{
	const char *p = line, *end = line + len;
	char word[96];
	int n;

	memset(out, 0, sizeof(*out));
	*why = "";
	while (end > p && (end[-1] == '\r' || is_space(end[-1]))) {
		end--;
	}
	while (p < end && is_space(*p)) {
		p++;
	}
	if (p == end || *p == '#') {
		out->kind = LINE_EMPTY;
		return 0;
	}
	if (next_word(&p, end, word, sizeof(word)) <= 0) {
		return refuse(why, "unknown line kind");
	}
	if (strcmp(word, "measurement") == 0) {
		out->kind = LINE_MEASUREMENT;
	} else if (strcmp(word, "event") == 0) {
		out->kind = LINE_EVENT;
	} else if (strcmp(word, "alarm") == 0) {
		out->kind = LINE_ALARM;
	} else if (strcmp(word, "clear") == 0) {
		out->kind = LINE_CLEAR;
	} else {
		return refuse(why, "unknown line kind: expected measurement, "
				   "event, alarm, or clear");
	}

	if (out->kind == LINE_ALARM) {
		static const char *const severities[] = { "critical", "major",
							  "minor", "warning" };

		n = next_word(&p, end, word, sizeof(word));
		out->severity = -1;
		for (int i = 0; n > 0 && i < 4; i++) {
			if (strcmp(word, severities[i]) == 0) {
				out->severity = TEDGE_ALARM_CRITICAL + i;
			}
		}
		if (out->severity < 0) {
			return refuse(why, "the severity must be critical, "
					   "major, minor, or warning");
		}
	}

	n = next_word(&p, end, word, sizeof(word));
	if (n > 0 && word[0] == '@') {
		if (out->kind != LINE_MEASUREMENT && out->kind != LINE_EVENT) {
			return refuse(why, "only measurements and events take "
					   "a time");
		}
		if (!time_ok(word + 1, &out->time_ms)) {
			return refuse(why, "the time must be Unix seconds "
					   "between 2000 and 2100");
		}
		n = next_word(&p, end, word, sizeof(word));
	}
	if (n <= 0 || !name_ok(word)) {
		return refuse(why, "the type must be 1 to 39 letters, digits, "
				   "'_', or '-'");
	}
	strcpy(out->type, word);

	switch (out->kind) {
	case LINE_CLEAR:
		if (next_word(&p, end, word, sizeof(word)) != 0) {
			return refuse(why, "clear takes only a type");
		}
		return 0;
	case LINE_EVENT:
		return take_text(p, end, out, LINE_EVENT_ESCAPED_MAX, why);
	case LINE_ALARM:
		return take_text(p, end, out, LINE_ALARM_ESCAPED_MAX, why);
	default:
		break;
	}

	/* measurement: series=value ... */
	for (;;) {
		char *eq;
		double v;

		n = next_word(&p, end, word, sizeof(word));
		if (n == 0) {
			break;
		}
		if (n < 0 || (eq = strchr(word, '=')) == NULL) {
			return refuse(why, "expected series=number");
		}
		*eq = '\0';
		if (!name_ok(word)) {
			return refuse(why, "a series must be 1 to 39 letters, "
					   "digits, '_', or '-'");
		}
		if (!number_ok(eq + 1, &v)) {
			return refuse(why, "a value must be a decimal number");
		}
		if (fabs(v) >= line_value_limit()) {
			return refuse(why, "a value is too large for this "
					   "device");
		}
		if (out->nvalues == LINE_MAX_VALUES) {
			return refuse(why, "more than 8 values");
		}
		for (size_t i = 0; i < out->nvalues; i++) {
			if (strcmp(out->values[i].series, word) == 0) {
				return refuse(why, "a series is given twice");
			}
		}
		strcpy(out->values[out->nvalues].series, word);
		out->values[out->nvalues].value = v;
		out->nvalues++;
	}
	if (out->nvalues == 0) {
		return refuse(why, "a measurement needs at least one value");
	}
	if (line_measurement_json_len(out) > LINE_MEASUREMENT_JSON_MAX) {
		return refuse(why, "the measurement is too large: use fewer or "
				   "shorter series");
	}
	return 0;
}
