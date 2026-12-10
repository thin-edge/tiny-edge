/* SPDX-License-Identifier: Apache-2.0
 *
 * The local line format: each kind, the time, and every limit.
 */

#include "check.h"
#include "line.h"
#include "local.h"

#include <tedge/tedge.h>

#include <limits.h>
#include <string.h>

static struct line_msg m;
static const char *why;

static int parse(const char *s)
{
	return line_parse(s, strlen(s), &m, &why);
}

static void kinds(void)
{
	CHECK(parse("measurement env temperature=21.5 humidity=40") == 0);
	CHECK(m.kind == LINE_MEASUREMENT);
	CHECK(strcmp(m.type, "env") == 0);
	CHECK(m.nvalues == 2);
	CHECK(strcmp(m.values[0].series, "temperature") == 0);
	CHECK(m.values[0].value == 21.5);
	CHECK(m.values[1].value == 40);
	CHECK(m.time_ms == 0);

	CHECK(parse("  measurement\t@1767225600   env  t=-1e2  ") == 0);
	CHECK(m.time_ms == 1767225600000LL);
	CHECK(m.values[0].value == -100);

	CHECK(parse("event door_open Door opened by the service technician") ==
	      0);
	CHECK(m.kind == LINE_EVENT);
	CHECK(strcmp(m.text, "Door opened by the service technician") == 0);
	CHECK(parse("event @1767225600 door_open  Opened ") == 0);
	CHECK(m.time_ms == 1767225600000LL);
	CHECK(strcmp(m.text, "Opened") == 0);

	CHECK(parse("alarm major disk_full The data partition is 95% full") ==
	      0);
	CHECK(m.kind == LINE_ALARM);
	CHECK(m.severity == TEDGE_ALARM_MAJOR);
	CHECK(strcmp(m.type, "disk_full") == 0);
	CHECK(parse("alarm warning t x") == 0 &&
	      m.severity == TEDGE_ALARM_WARNING);
	CHECK(parse("alarm critical t x") == 0 &&
	      m.severity == TEDGE_ALARM_CRITICAL);

	CHECK(parse("clear disk_full") == 0);
	CHECK(m.kind == LINE_CLEAR);

	CHECK(parse("") == 0 && m.kind == LINE_EMPTY);
	CHECK(parse("   \t ") == 0 && m.kind == LINE_EMPTY);
	CHECK(parse("# measurement x y=1") == 0 && m.kind == LINE_EMPTY);
}

static void refused(void)
{
	char text[400];

	CHECK(parse("measure env t=1") == -EINVAL);
	CHECK(parse("measurement env temperature=hot") == -EINVAL);
	CHECK(strstr(why, "number") != NULL);
	CHECK(parse("measurement env t=0x10") == -EINVAL);
	CHECK(parse("measurement env t=inf") == -EINVAL);
	CHECK(parse("measurement env t=nan") == -EINVAL);
	CHECK(parse("measurement env t=1e400") == -EINVAL);
	CHECK(parse("measurement env t=") == -EINVAL);
	CHECK(parse("measurement env t") == -EINVAL);
	CHECK(parse("measurement env") == -EINVAL);
	CHECK(parse("measurement env t=1 t=2") == -EINVAL);
	CHECK(parse("measurement e.v t=1") == -EINVAL);
	CHECK(parse("measurement env t.x=1") == -EINVAL);
	CHECK(parse("measurement @12 env t=1") == -EINVAL); /* 1970 */
	CHECK(parse("measurement @abc env t=1") == -EINVAL);
	CHECK(parse("alarm major @1767225600 t x") == -EINVAL);
	CHECK(parse("alarm severe t x") == -EINVAL);
	CHECK(parse("alarm major t") == -EINVAL);
	CHECK(parse("event t") == -EINVAL);
	CHECK(parse("clear t extra") == -EINVAL);
	CHECK(parse("clear") == -EINVAL);

	/* Names: 39 characters, not 40. */
	memset(text, 0, sizeof(text));
	strcpy(text, "clear ");
	memset(text + 6, 'a', 39);
	CHECK(parse(text) == 0);
	text[6 + 39] = 'a';
	CHECK(parse(text) == -EINVAL);

	/* Eight values, not nine. */
	CHECK(parse("measurement m a=1 b=2 c=3 d=4 e=5 f=6 g=7 h=8") == 0);
	CHECK(parse("measurement m a=1 b=2 c=3 d=4 e=5 f=6 g=7 h=8 i=9") ==
	      -EINVAL);

	/* The core's 224-byte buffer: eight long series do not fit. */
	snprintf(text, sizeof(text),
		 "measurement m %.30s1=1 %.30s2=2 %.30s3=3 %.30s4=4 "
		 "%.30s5=5 %.30s6=6",
		 "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		 "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		 "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		 "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		 "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
		 "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
	CHECK(parse(text) == -EINVAL);
	CHECK(strstr(why, "too large") != NULL);

	/* Values a 32-bit long could not format. */
	if (LONG_MAX == 2147483647L) {
		CHECK(parse("measurement m v=21474836") == -EINVAL);
		CHECK(parse("measurement m v=21474835") == 0);
	} else {
		CHECK(line_value_limit() > 1e16);
		CHECK(parse("measurement m v=21474836") == 0);
		CHECK(parse("measurement m v=1e17") == -EINVAL);
	}
	CHECK(parse("measurement m v=-1e300") == -EINVAL);
}

static void text_limits(void)
{
	char text[400];

	/* 128 bytes of text, not 129. */
	strcpy(text, "event t ");
	memset(text + 8, 'x', 128);
	text[8 + 128] = '\0';
	CHECK(parse(text) == 0 && strlen(m.text) == 128);
	text[8 + 128] = 'x';
	text[8 + 129] = '\0';
	CHECK(parse(text) == -EINVAL);

	/* Control characters. */
	CHECK(parse("event t a\001b") == -EINVAL);
	CHECK(parse("event t a\tb") == -EINVAL);
	CHECK(line_parse("event t a\0b", 11, &m, &why) == -EINVAL);

	/* UTF-8: valid multibyte text passes, broken sequences do not. */
	CHECK(parse("event t Temperatur \xc3\xbc\x62\x65r 30 \xe2\x84\x83") == 0);
	CHECK(parse("event t bad \xc3") == -EINVAL);
	CHECK(parse("event t bad \xc3(") == -EINVAL);
	CHECK(parse("event t overlong \xc0\xaf") == -EINVAL);
	CHECK(parse("event t surrogate \xed\xa0\x80") == -EINVAL);
	CHECK(parse("event t big \xf5\x80\x80\x80") == -EINVAL);

	/* Quotes count twice once escaped: an alarm's 137 bytes. 69 quotes
	 * are 138 escaped, 68 are 136. */
	strcpy(text, "alarm minor t ");
	memset(text + 14, '"', 69);
	text[14 + 69] = '\0';
	CHECK(parse(text) == -EINVAL);
	CHECK(strstr(why, "escaped") != NULL);
	text[14 + 68] = '\0';
	CHECK(parse(text) == 0);
	/* An event has more room. */
	strcpy(text, "event t ");
	memset(text + 8, '\\', 78);
	text[8 + 78] = '\0';
	CHECK(parse(text) == 0);
	memset(text + 8, '\\', 79);
	text[8 + 79] = '\0';
	CHECK(parse(text) == -EINVAL);
}

/* Several lines in one datagram: all are checked before any is sent, and
 * the answer names the line. The client is not started here, so a line
 * that is sent is refused by it: only the checks are tested. */
static void datagrams(void)
{
	char answer[LOCAL_ANSWER_MAX];
	const char *bad = "measurement m a=1\n\nmeasurement m a=oops\n";

	CHECK(local_dispatch(bad, strlen(bad), answer, sizeof(answer)) != 0);
	CHECK(strncmp(answer, "error 3: ", 9) == 0);
	CHECK(local_dispatch("# only a comment\n", 17, answer,
			     sizeof(answer)) == 0);
	CHECK(strcmp(answer, "ok") == 0);
}

int main(void)
{
	kinds();
	refused();
	text_limits();
	datagrams();
	CHECK_DONE("line");
}
