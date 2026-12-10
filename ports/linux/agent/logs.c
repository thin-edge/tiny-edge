/* SPDX-License-Identifier: Apache-2.0
 *
 * Log types from the configuration (logs.h).
 *
 * The core caps an upload at TEDGE_LOG_UPLOAD_MAX_BYTES and keeps the
 * first bytes it is given, so the reader chooses where to start: it reads
 * the file backwards to find the earliest line from which the matching
 * lines fit in the limit, then writes forwards from there. The newest lines
 * are what an operator wants.
 *
 * The core runs a reader twice for one request: to measure, then to send.
 * The range the first pass chose (and the file's identity) is kept for the
 * second, so a growing file sends the same bytes twice. A file that shrank
 * in between (logrotate's copytruncate) sends fewer, and the core pads the
 * upload to the length it declared.
 *
 * A command's output (log.<type> = !command) is written to a file in the
 * state directory on the first pass, kept to the limit, read like any file,
 * and deleted after the second.
 */

#include "logs.h"

#include <tedge/linux.h>
#include <tedge/posix.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define BLOCK 4096

/* --- Reading backwards ---------------------------------------------------- */

struct block_cache {
	int fd;
	off_t off;
	size_t len;
	char buf[BLOCK];
};

/* The byte at @p pos, through the cache. @return it, or -1. */
static int byte_at(struct block_cache *c, off_t pos)
{
	if (pos < c->off || pos >= c->off + (off_t)c->len) {
		off_t base = (pos / BLOCK) * BLOCK;
		ssize_t n = pread(c->fd, c->buf, BLOCK, base);

		if (n <= 0) {
			c->len = 0;
			return -1;
		}
		c->off = base;
		c->len = (size_t)n;
		if (pos >= c->off + (off_t)c->len) {
			return -1;
		}
	}
	return (unsigned char)c->buf[pos - c->off];
}

/* The start of the line that ends at @p line_end (just after its newline,
 * or the end of the file). */
static off_t line_start_before(struct block_cache *c, off_t line_end)
{
	off_t p = line_end - 1; /* its own newline, if it has one */

	while (p > 0) {
		int b = byte_at(c, p - 1);

		if (b < 0) {
			return 0;
		}
		if (b == '\n') {
			return p;
		}
		p--;
	}
	return 0;
}

static bool contains(const char *hay, size_t hlen, const char *needle)
{
	size_t nlen = strlen(needle);

	if (nlen == 0) {
		return true;
	}
	for (size_t i = 0; i + nlen <= hlen; i++) {
		if (hay[i] == needle[0] && memcmp(hay + i, needle, nlen) == 0) {
			return true;
		}
	}
	return false;
}

/* Whether the line [@p start, start + @p len) holds the search text, in its
 * first LOGS_SEARCH_SPAN bytes. */
static bool line_matches(int fd, off_t start, off_t len, const char *search)
{
	static char span[LOGS_SEARCH_SPAN];
	ssize_t n;

	if (search == NULL || search[0] == '\0') {
		return true;
	}
	n = pread(fd, span, (len < (off_t)sizeof(span)) ? (size_t)len
							 : sizeof(span),
		  start);
	return n > 0 && contains(span, (size_t)n, search);
}

int logs_tail_range(int fd, off_t size, const struct tedge_log_request *req,
		    size_t limit, off_t *start, off_t *end)
{
	static struct block_cache cache;
	const char *search = req != NULL ? req->search_text : NULL;
	uint32_t max_lines = req != NULL ? req->max_lines : 0;
	off_t line_end = size, total = 0;
	uint32_t count = 0;

	cache.fd = fd;
	cache.len = 0;
	*start = size;
	*end = size;
	while (line_end > 0) {
		off_t ls = line_start_before(&cache, line_end);
		off_t len = line_end - ls;

		if (line_matches(fd, ls, len, search)) {
			if (total + len > (off_t)limit) {
				if (count == 0) {
					/* The newest line alone is over the
					 * limit: its end. */
					*start = line_end - (off_t)limit;
				}
				break;
			}
			total += len;
			*start = ls;
			count++;
			if (max_lines != 0 && count >= max_lines) {
				break;
			}
		}
		line_end = ls;
	}
	return 0;
}

int logs_tail_write(int fd, off_t start, off_t end,
		    const struct tedge_log_request *req, tedge_write_fn write,
		    void *ctx)
{
	static struct block_cache cache;
	static char buf[BLOCK];
	const char *search = req != NULL ? req->search_text : NULL;
	off_t pos = start;
	int ret;

	if (search == NULL || search[0] == '\0') {
		while (pos < end) {
			size_t want = (end - pos < (off_t)sizeof(buf))
					      ? (size_t)(end - pos)
					      : sizeof(buf);
			ssize_t n = pread(fd, buf, want, pos);

			if (n <= 0) {
				return 0; /* shrank: the core pads */
			}
			ret = write(ctx, buf, (size_t)n);
			if (ret != 0) {
				return ret;
			}
			pos += n;
		}
		return 0;
	}

	/* With a search text: line by line. */
	cache.fd = fd;
	cache.len = 0;
	while (pos < end) {
		off_t le = pos;
		int b;

		do {
			b = byte_at(&cache, le);
			le++;
		} while (b >= 0 && b != '\n' && le < end);
		if (b < 0) {
			le--;
			if (le <= pos) {
				return 0;
			}
		}
		if (line_matches(fd, pos, le - pos, search)) {
			for (off_t p = pos; p < le;) {
				size_t want = (le - p < (off_t)sizeof(buf))
						      ? (size_t)(le - p)
						      : sizeof(buf);
				ssize_t n = pread(fd, buf, want, p);

				if (n <= 0) {
					return 0;
				}
				ret = write(ctx, buf, (size_t)n);
				if (ret != 0) {
					return ret;
				}
				p += n;
			}
		}
		pos = le;
	}
	return 0;
}

/* --- The reader ----------------------------------------------------------- */

static int64_t now_ms(void)
{
	struct timespec ts;

	(void)clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Opens a log file for reading: a regular file only, and never through a
 * symbolic link at its last component, since the reader runs as root and
 * the file's directory may belong to the service that writes it. */
static int open_log(const char *path, struct stat *st)
{
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY |
				    O_CLOEXEC);

	if (fd < 0) {
		return -errno;
	}
	if (fstat(fd, st) != 0 || !S_ISREG(st->st_mode)) {
		(void)close(fd);
		return -EINVAL;
	}
	return fd;
}

static int command_output_path(const struct log_source *src, char *buf,
			       size_t len)
{
	return snprintf(buf, len, "%s/log-%s.out", src->state_dir, src->type) <
			       (int)len
		       ? 0
		       : -ENAMETOOLONG;
}

/* Runs the log command into its output file. */
static int run_command(const struct log_source *src, const char *path)
{
	struct tedge_linux_cmd cmd = {
		.command = src->source,
		.timeout_s = LOGS_COMMAND_TIMEOUT_S,
		.out_max = src->limit,
		.name = src->type,
	};
	int fd, rc;

	(void)unlink(path);
	fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
		  0600);
	if (fd < 0) {
		return -errno;
	}
	cmd.out_fd = fd;
	rc = tedge_linux_run(&cmd);
	(void)close(fd);
	if (rc != 0) {
		tedge_posix_log(2, "log %s: the command ended with %d",
				src->type, rc);
	}
	/* What it printed is the log, whatever its status. */
	return 0;
}

static bool same_request(const struct log_source *src,
			 const struct tedge_log_request *req,
			 const struct stat *st)
{
	const char *search = req->search_text ? req->search_text : "";

	return src->snap.valid && src->snap.dev == st->st_dev &&
	       src->snap.ino == st->st_ino &&
	       src->snap.max_lines == req->max_lines &&
	       strcmp(src->snap.search, search) == 0 &&
	       now_ms() - src->snap.at_ms < LOGS_SNAPSHOT_S * 1000;
}

int logs_reader(const struct tedge_log_request *req, tedge_write_fn write,
		void *ctx, void *user_data)
{
	struct log_source *src = user_data;
	char out_path[PATH_MAX];
	const char *path = src->source;
	struct stat st;
	off_t start, end;
	bool second = false;
	int fd, ret;

	if (src->command) {
		if (command_output_path(src, out_path, sizeof(out_path)) != 0) {
			return -ENAMETOOLONG;
		}
		path = out_path;
		if (!src->snap.valid ||
		    now_ms() - src->snap.at_ms >= LOGS_SNAPSHOT_S * 1000) {
			src->snap.valid = false;
			ret = run_command(src, out_path);
			if (ret != 0) {
				tedge_posix_log(1, "log %s: cannot keep the "
						"command's output (%d)",
						src->type, ret);
				return ret;
			}
		}
	}
	fd = open_log(path, &st);
	if (fd < 0) {
		tedge_posix_log(1, "log %s: cannot read %s (%d%s)", src->type,
				path, fd,
				fd == -EINVAL ? ": not a regular file" : "");
		src->snap.valid = false;
		return fd;
	}
	if (same_request(src, req, &st)) {
		start = src->snap.start;
		end = src->snap.end;
		second = true;
		src->snap.valid = false;
	} else {
		ret = logs_tail_range(fd, st.st_size, req, src->limit, &start,
				      &end);
		if (ret != 0) {
			(void)close(fd);
			return ret;
		}
		src->snap.valid = true;
		src->snap.dev = st.st_dev;
		src->snap.ino = st.st_ino;
		src->snap.start = start;
		src->snap.end = end;
		src->snap.max_lines = req->max_lines;
		snprintf(src->snap.search, sizeof(src->snap.search), "%s",
			 req->search_text ? req->search_text : "");
		src->snap.at_ms = now_ms();
	}
	ret = logs_tail_write(fd, start, end, req, write, ctx);
	(void)close(fd);
	if (src->command && second) {
		(void)unlink(out_path);
	}
	return ret;
}

bool logs_check_path(const char *path, char *why, size_t len)
{
	struct stat st;

	why[0] = '\0';
	if (lstat(path, &st) != 0) {
		snprintf(why, len, "%s does not exist (yet)", path);
		return true;
	}
	if (!S_ISREG(st.st_mode)) {
		snprintf(why, len, "%s is not a regular file%s", path,
			 S_ISLNK(st.st_mode) ? " (a symbolic link)" : "");
		return false;
	}
	return true;
}
