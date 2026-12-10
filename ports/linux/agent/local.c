/* SPDX-License-Identifier: Apache-2.0
 *
 * The local socket (local.h). A sender in local.group can only send
 * telemetry: no operations, settings, or files. Every field is bounded by
 * the line parser before anything reaches the client.
 */

#include "local.h"
#include "line.h"

#include <tedge/posix.h>
#include <tedge/tedge.h>

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <libgen.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static int send_line(const struct line_msg *m)
{
	struct tedge_measurement_value values[LINE_MAX_VALUES];

	switch (m->kind) {
	case LINE_MEASUREMENT:
		for (size_t i = 0; i < m->nvalues; i++) {
			values[i] = (struct tedge_measurement_value){
				.series = m->values[i].series,
				.value = m->values[i].value,
			};
		}
		return tedge_publish_measurement(m->type, values, m->nvalues,
						 m->time_ms);
	case LINE_EVENT:
		return tedge_publish_event(m->type, m->text, m->time_ms);
	case LINE_ALARM:
		return tedge_raise_alarm(m->type,
					 (enum tedge_alarm_severity)m->severity,
					 m->text);
	case LINE_CLEAR:
		return tedge_clear_alarm(m->type);
	default:
		return 0;
	}
}

/* Calls @p fn for each line of the datagram, with its number. Stops at the
 * first that @p fn refuses. */
static int each_line(const char *data, size_t len,
		     int (*fn)(int lineno, const char *line, size_t len,
			       char *answer, size_t alen),
		     char *answer, size_t alen)
{
	const char *p = data, *end = data + len;
	int lineno = 0;

	while (p < end) {
		const char *nl = memchr(p, '\n', (size_t)(end - p));
		size_t n = (nl != NULL) ? (size_t)(nl - p) : (size_t)(end - p);
		int ret;

		lineno++;
		ret = fn(lineno, p, n, answer, alen);
		if (ret != 0) {
			return ret;
		}
		p += n + 1;
	}
	return 0;
}

static int check_one(int lineno, const char *line, size_t len, char *answer,
		     size_t alen)
{
	struct line_msg m;
	const char *why;

	if (memchr(line, '\0', len) != NULL) {
		snprintf(answer, alen, "error %d: the line holds a NUL byte",
			 lineno);
		return -EINVAL;
	}
	if (line_parse(line, len, &m, &why) != 0) {
		snprintf(answer, alen, "error %d: %s", lineno, why);
		return -EINVAL;
	}
	return 0;
}

static int send_one(int lineno, const char *line, size_t len, char *answer,
		    size_t alen)
{
	struct line_msg m;
	const char *why;
	int ret;

	if (line_parse(line, len, &m, &why) != 0) {
		return -EINVAL; /* checked already */
	}
	ret = send_line(&m);
	if (ret == -ENOMEM) {
		snprintf(answer, alen, "error %d: the client's buffer is full",
			 lineno);
	} else if (ret == -ENOTSUP) {
		snprintf(answer, alen,
			 "error %d: telemetry is not built into this agent",
			 lineno);
	} else if (ret != 0) {
		snprintf(answer, alen, "error %d: the client refused it (%d)",
			 lineno, ret);
	}
	return ret;
}

int local_dispatch(const char *data, size_t len, char *answer, size_t alen)
{
	int ret = each_line(data, len, check_one, answer, alen);

	if (ret == 0) {
		ret = each_line(data, len, send_one, answer, alen);
	}
	if (ret == 0) {
		snprintf(answer, alen, "ok");
	}
	return ret;
}

void local_handle(int fd)
{
	char buf[LOCAL_DATAGRAM_MAX + 1];
	char answer[LOCAL_ANSWER_MAX];
	struct sockaddr_un from;
	socklen_t from_len = sizeof(from);
	ssize_t n;

	memset(&from, 0, sizeof(from));
	n = recvfrom(fd, buf, sizeof(buf), MSG_DONTWAIT | MSG_TRUNC,
		     (struct sockaddr *)&from, &from_len);
	if (n < 0) {
		return;
	}
	if ((size_t)n > LOCAL_DATAGRAM_MAX) {
		snprintf(answer, sizeof(answer),
			 "error 1: the datagram is larger than %d bytes",
			 LOCAL_DATAGRAM_MAX);
	} else if (local_dispatch(buf, (size_t)n, answer, sizeof(answer)) != 0) {
		tedge_posix_log(4, "agent: local: refused: %s", answer);
	}
	/* On Linux, only to an abstract address (what tiny-edge publish
	 * binds): an answer to a path could land in another program's socket
	 * with the agent's rights. Systems without abstract addresses (macOS,
	 * a development host) answer the path the sender bound. An unbound
	 * sender gets none. */
	if (from_len > sizeof(sa_family_t) && from.sun_family == AF_UNIX &&
#if defined(__linux__)
	    from.sun_path[0] == '\0'
#else
	    from.sun_path[0] != '\0'
#endif
	) {
		(void)sendto(fd, answer, strlen(answer),
			     MSG_DONTWAIT | MSG_NOSIGNAL,
			     (const struct sockaddr *)&from, from_len);
	}
}

int local_socket(bool nonblock)
{
#if defined(SOCK_CLOEXEC) && defined(SOCK_NONBLOCK)
	return socket(AF_UNIX,
		      SOCK_DGRAM | SOCK_CLOEXEC | (nonblock ? SOCK_NONBLOCK : 0),
		      0);
#else
	int fd = socket(AF_UNIX, SOCK_DGRAM, 0);

	if (fd < 0) {
		return -1;
	}
	if (fcntl(fd, F_SETFD, FD_CLOEXEC) != 0 ||
	    (nonblock &&
	     fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) != 0)) {
		int err = errno;

		(void)close(fd);
		errno = err;
		return -1;
	}
	return fd;
#endif
}

/* Opens the socket's directory, making it if it is missing, and returns
 * it as a file descriptor: every later step works through that descriptor
 * and the socket's name in it, never through the path again, so the
 * directory cannot be swapped (for a symbolic link, say) between a check
 * and a change. The directory is the agent's to set up only when it made
 * it, or when it is named tiny-edge and the agent's user owns it: never
 * /run or /tmp. */
static int open_dir(const char *path, gid_t gid, bool have_group)
{
	char copy[PATH_MAX];
	const char *dir;
	const char *name;
	struct stat st;
	bool own;
	int dfd;

	snprintf(copy, sizeof(copy), "%s", path);
	dir = dirname(copy);
	name = strrchr(dir, '/') ? strrchr(dir, '/') + 1 : dir;
	own = mkdir(dir, 0700) == 0;
	if (!own && errno != EEXIST) {
		return -errno;
	}
	dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dfd < 0) {
		return -errno;
	}
	if (fstat(dfd, &st) != 0) {
		int err = -errno;

		(void)close(dfd);
		return err;
	}
	if (!own) {
		own = strcmp(name, "tiny-edge") == 0 && st.st_uid == geteuid();
	}
	if (own) {
		/* The group first: if it cannot be set, the directory stays
		 * the agent's own. */
		if (have_group && fchown(dfd, (uid_t)-1, gid) != 0) {
			tedge_posix_log(2, "agent: local: cannot give %s to the "
					   "group: %s", dir, strerror(errno));
			have_group = false;
		}
		(void)fchmod(dfd, have_group ? 0750 : 0700);
	}
	return dfd;
}

int local_open(const char *path, const char *group)
{
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	struct group *gr = (group != NULL && group[0] != '\0') ? getgrnam(group)
							       : NULL;
	char copy[PATH_MAX];
	const char *name;
	struct stat st;
	int dfd;
	int fd;

	if (strlen(path) >= sizeof(addr.sun_path)) {
		return -ENAMETOOLONG;
	}
	strcpy(addr.sun_path, path);
	snprintf(copy, sizeof(copy), "%s", path);
	name = basename(copy);
	dfd = open_dir(path, gr != NULL ? gr->gr_gid : 0, gr != NULL);
	if (dfd < 0) {
		return dfd;
	}
	/* A socket left by a run that did not stop cleanly (a restart
	 * through exec, a crash); anything else at the path is not ours. */
	if (fstatat(dfd, name, &st, AT_SYMLINK_NOFOLLOW) == 0) {
		if (!S_ISSOCK(st.st_mode)) {
			(void)close(dfd);
			return -EEXIST;
		}
		(void)unlinkat(dfd, name, 0);
	}
	fd = local_socket(true);
	if (fd < 0) {
		int err = -errno;

		(void)close(dfd);
		return err;
	}
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
		int err = -errno;

		(void)close(fd);
		(void)close(dfd);
		return err;
	}
	/* Only the group may send: if the socket cannot be given to it,
	 * only the agent's user can. */
	if (gr != NULL &&
	    fchownat(dfd, name, (uid_t)-1, gr->gr_gid, AT_SYMLINK_NOFOLLOW) != 0) {
		tedge_posix_log(2, "agent: local: cannot give %s to group %s: %s",
				path, group, strerror(errno));
		gr = NULL;
	}
	/* A socket whose mode cannot be set keeps the umask's, which may let
	 * the wrong users send: refuse it. */
	if (fchmodat(dfd, name, (gr != NULL) ? 0660 : 0600, 0) != 0) {
		int err = -errno;

		tedge_posix_log(1, "agent: local: cannot set the mode of %s: %s",
				path, strerror(errno));
		(void)close(fd);
		(void)unlinkat(dfd, name, 0);
		(void)close(dfd);
		return err;
	}
	(void)close(dfd);
	return fd;
}

void local_close(int fd, const char *path)
{
	if (fd >= 0) {
		(void)close(fd);
		(void)unlink(path);
	}
}
