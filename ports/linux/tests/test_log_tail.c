/* SPDX-License-Identifier: Apache-2.0
 *
 * The log tail reader: the limit, the newest lines first, searchText,
 * maximumLines, a file growing or rotated between the two passes, an empty
 * file, a line longer than the limit, paths that are not regular files,
 * and a log from a command.
 */

#include "check.h"
#include "logs.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char dir[] = "/tmp/tedge-logs-XXXXXX";
static char path[PATH_MAX];
static char got[65536];
static size_t got_len;

static int sink(void *ctx, const void *data, size_t len)
{
	size_t *cap = ctx;

	if (cap != NULL && got_len + len > *cap) {
		return -ENOSPC;
	}
	if (got_len + len >= sizeof(got)) {
		return -ENOSPC;
	}
	memcpy(got + got_len, data, len);
	got_len += len;
	got[got_len] = '\0';
	return 0;
}

static void write_lines(const char *p, int from, int to, const char *mode)
{
	FILE *f = fopen(p, mode);

	for (int i = from; i < to; i++) {
		fprintf(f, "line %04d %s\n", i, (i % 10 == 0) ? "ERROR" : "ok");
	}
	fclose(f);
}

/* One request, as the core makes it: measure, then send. */
static int request(struct log_source *src, const char *search,
		   uint32_t max_lines, size_t *measured)
{
	struct tedge_log_request req = { .search_text = search,
					 .max_lines = max_lines };
	int ret;

	got_len = 0;
	got[0] = '\0';
	ret = logs_reader(&req, sink, NULL, src);
	*measured = got_len;
	if (ret != 0) {
		return ret;
	}
	got_len = 0;
	got[0] = '\0';
	return logs_reader(&req, sink, NULL, src);
}

static struct log_source source(const char *file, size_t limit)
{
	return (struct log_source){ .type = "test", .source = file,
				    .state_dir = dir, .limit = limit };
}

static void tail(void)
{
	struct log_source src;
	size_t measured;

	snprintf(path, sizeof(path), "%s/app.log", dir);
	write_lines(path, 0, 1000, "w"); /* 1000 lines of 14 or 17 bytes */

	/* Everything fits. */
	src = source(path, 100000);
	CHECK(request(&src, NULL, 0, &measured) == 0);
	CHECK(got_len == measured);
	CHECK(strncmp(got, "line 0000 ERROR\n", 16) == 0);

	/* The limit: the newest lines, from the start of a line. */
	src = source(path, 100);
	CHECK(request(&src, NULL, 0, &measured) == 0);
	CHECK(got_len == measured && got_len <= 100 && got_len > 80);
	CHECK(strncmp(got, "line ", 5) == 0);
	CHECK(strstr(got, "line 0999 ok\n") != NULL);
	CHECK(got[got_len - 1] == '\n');

	/* maximumLines. */
	src = source(path, 100000);
	CHECK(request(&src, NULL, 3, &measured) == 0);
	CHECK(strcmp(got, "line 0997 ok\nline 0998 ok\nline 0999 ok\n") == 0);

	/* searchText, with maximumLines. */
	CHECK(request(&src, "ERROR", 2, &measured) == 0);
	CHECK(strcmp(got, "line 0980 ERROR\nline 0990 ERROR\n") == 0);
	CHECK(got_len == measured);
	CHECK(request(&src, "nothing like it", 0, &measured) == 0);
	CHECK(got_len == 0 && measured == 0);
}

static void growth_and_rotation(void)
{
	struct tedge_log_request req = { 0 };
	struct log_source src;
	char first[4096];
	size_t first_len;

	snprintf(path, sizeof(path), "%s/grow.log", dir);
	write_lines(path, 0, 50, "w");
	src = source(path, 200);

	/* The file grows between the two passes: the same bytes both times. */
	got_len = 0;
	CHECK(logs_reader(&req, sink, NULL, &src) == 0);
	memcpy(first, got, got_len);
	first_len = got_len;
	write_lines(path, 50, 60, "a");
	got_len = 0;
	CHECK(logs_reader(&req, sink, NULL, &src) == 0);
	CHECK(got_len == first_len && memcmp(got, first, got_len) == 0);

	/* The next request sees the new lines. */
	got_len = 0;
	CHECK(logs_reader(&req, sink, NULL, &src) == 0);
	CHECK(strstr(got, "line 0059") != NULL);

	/* Rotated (a new file at the path) between the passes: the second
	 * pass starts over on the new file. */
	{
		char fresh[PATH_MAX + 8];

		snprintf(fresh, sizeof(fresh), "%s.new", path);
		write_lines(fresh, 500, 505, "w");
		CHECK(rename(fresh, path) == 0);
	}
	got_len = 0;
	CHECK(logs_reader(&req, sink, NULL, &src) == 0);
	CHECK(strstr(got, "line 0500") != NULL);
	CHECK(strstr(got, "line 0059") == NULL);
}

static void edges(void)
{
	struct log_source src;
	size_t measured;
	FILE *f;
	char big[300];

	/* An empty file: nothing. */
	snprintf(path, sizeof(path), "%s/empty.log", dir);
	f = fopen(path, "w");
	fclose(f);
	src = source(path, 100);
	CHECK(request(&src, NULL, 0, &measured) == 0);
	CHECK(got_len == 0);

	/* A last line without a newline is still a line. */
	snprintf(path, sizeof(path), "%s/nonl.log", dir);
	f = fopen(path, "w");
	fputs("first\nlast", f);
	fclose(f);
	src = source(path, 100);
	CHECK(request(&src, NULL, 1, &measured) == 0);
	CHECK(strcmp(got, "last") == 0);

	/* A line longer than the limit: its end. */
	snprintf(path, sizeof(path), "%s/long.log", dir);
	memset(big, 'x', sizeof(big) - 2);
	big[sizeof(big) - 2] = 'Z';
	big[sizeof(big) - 1] = '\0';
	f = fopen(path, "w");
	fprintf(f, "short\n%s\n", big);
	fclose(f);
	src = source(path, 100);
	CHECK(request(&src, NULL, 0, &measured) == 0);
	CHECK(got_len == 100 && got[98] == 'Z' && got[99] == '\n');

	/* Not a regular file: refused, nothing read. */
	src = source("/dev/zero", 100);
	CHECK(request(&src, NULL, 0, &measured) == -EINVAL);
	CHECK(got_len == 0);

	/* A symbolic link (a writable log directory pointed at a secret):
	 * refused. */
	snprintf(path, sizeof(path), "%s/link.log", dir);
	CHECK(symlink("/etc/passwd", path) == 0);
	src = source(path, 100);
	CHECK(request(&src, NULL, 0, &measured) != 0);
	CHECK(got_len == 0);
	{
		char why[256];

		CHECK(!logs_check_path(path, why, sizeof(why)));
		CHECK(!logs_check_path("/dev/zero", why, sizeof(why)));
		CHECK(logs_check_path("/nonexistent/x.log", why, sizeof(why)));
		CHECK(why[0] != '\0');
		snprintf(path, sizeof(path), "%s/app.log", dir);
		CHECK(logs_check_path(path, why, sizeof(why)) && why[0] == '\0');
	}
}

static void command_log(void)
{
	struct log_source src = {
		.type = "cmd",
		.source = "i=0; while [ $i -lt 100 ]; do echo out-$i; "
			  "i=$((i+1)); done",
		.command = true,
		.state_dir = dir,
		.limit = 60,
	};
	char out_path[PATH_MAX];
	size_t measured;
	struct stat st;

	CHECK(request(&src, NULL, 0, &measured) == 0);
	CHECK(got_len == measured && got_len <= 60 && got_len > 40);
	CHECK(strstr(got, "out-99\n") != NULL);
	/* The output file is gone after the second pass, and was private. */
	snprintf(out_path, sizeof(out_path), "%s/log-cmd.out", dir);
	CHECK(stat(out_path, &st) != 0);
}

int main(void)
{
	char cmd[PATH_MAX + 16];

	if (mkdtemp(dir) == NULL) {
		perror("mkdtemp");
		return 1;
	}
	tail();
	growth_and_rotation();
	edges();
	command_log();
	snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
	if (system(cmd) != 0) {
		fprintf(stderr, "%s: failed\n", cmd);
	}
	CHECK_DONE("log_tail");
}
