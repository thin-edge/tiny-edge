/* SPDX-License-Identifier: Apache-2.0
 *
 * tiny-edge publish: sends telemetry lines to a running agent's local
 * socket and waits for its answer.
 *
 *   tiny-edge publish [-s <socket>] <line...>
 *   tiny-edge publish [-s <socket>] -          (each line of standard input)
 *
 * Exit status: 0 when every line was accepted, 1 when the agent refused
 * one, 2 when no agent answered (or the socket could not be reached).
 *
 * It does not read the configuration file, which may hold secrets: the
 * socket is the default, -s, or TINY_EDGE_SOCKET.
 */

#include "config.h"
#include "local.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define ANSWER_WAIT_MS 2000

static void usage(FILE *out)
{
	fprintf(out,
		"usage: tiny-edge publish [-s socket] <line...>\n"
		"       tiny-edge publish [-s socket] -\n"
		"\n"
		"  measurement [@<time>] <type> <series>=<number> ...\n"
		"  event [@<time>] <type> <text>\n"
		"  alarm critical|major|minor|warning <type> <text>\n"
		"  clear <type>\n"
		"\n"
		"  -s  the agent's socket (default: $TINY_EDGE_SOCKET, else "
		AGENT_DEFAULT_SOCKET ")\n"
		"  -   send each line of standard input\n");
}

#if !defined(__linux__)
/* Where the answer socket is bound without abstract addresses (macOS):
 * a socket in a directory of its own (0700), removed at exit. */
static char answer_dir[64];
static char answer_path[96];

static void remove_answer_socket(void)
{
	if (answer_path[0] != '\0') {
		(void)unlink(answer_path);
	}
	if (answer_dir[0] != '\0') {
		(void)rmdir(answer_dir);
	}
}
#endif

/* Binds @p fd to an address the agent answers: on Linux an abstract one
 * (autobind), elsewhere a path. @return 0, or -1 with errno set. */
static int bind_for_answer(int fd)
{
	struct sockaddr_un self = { .sun_family = AF_UNIX };

#if defined(__linux__)
	return bind(fd, (struct sockaddr *)&self, sizeof(sa_family_t));
#else
	snprintf(answer_dir, sizeof(answer_dir), "/tmp/tiny-edge-publish.XXXXXX");
	if (mkdtemp(answer_dir) == NULL) {
		answer_dir[0] = '\0';
		return -1;
	}
	snprintf(answer_path, sizeof(answer_path), "%s/answer", answer_dir);
	atexit(remove_answer_socket);
	snprintf(self.sun_path, sizeof(self.sun_path), "%s", answer_path);
	return bind(fd, (struct sockaddr *)&self, sizeof(self));
#endif
}

/* @return 0 accepted, 1 refused, 2 no agent. */
static int send_one(int fd, const struct sockaddr_un *to, const char *text,
		    size_t len, const char *where)
{
	char answer[LOCAL_ANSWER_MAX + 1];
	struct pollfd pfd = { .fd = fd, .events = POLLIN };
	ssize_t n;

	if (sendto(fd, text, len, 0, (const struct sockaddr *)to,
		   sizeof(*to)) < 0) {
		fprintf(stderr, "tiny-edge publish: cannot reach the agent at "
			"%s: %s\n", to->sun_path, strerror(errno));
		return 2;
	}
	if (poll(&pfd, 1, ANSWER_WAIT_MS) <= 0) {
		fprintf(stderr, "tiny-edge publish: no answer from the agent "
			"at %s\n", to->sun_path);
		return 2;
	}
	n = recv(fd, answer, sizeof(answer) - 1, 0);
	if (n <= 0) {
		fprintf(stderr, "tiny-edge publish: no answer from the agent\n");
		return 2;
	}
	answer[n] = '\0';
	if (strcmp(answer, "ok") == 0) {
		return 0;
	}
	fprintf(stderr, "tiny-edge publish: %s%s\n", where, answer);
	return 1;
}

int publish_main(int argc, char **argv)
{
	struct sockaddr_un to = { .sun_family = AF_UNIX };
	const char *path = getenv("TINY_EDGE_SOCKET");
	char text[LOCAL_DATAGRAM_MAX + 1];
	int argi = 1, fd, worst = 0;
	size_t n = 0;

	if (path == NULL || path[0] == '\0') {
		path = AGENT_DEFAULT_SOCKET;
	}
	while (argi < argc && argv[argi][0] == '-' && argv[argi][1] != '\0') {
		if (strcmp(argv[argi], "-s") == 0 && argi + 1 < argc) {
			path = argv[argi + 1];
			argi += 2;
		} else if (strcmp(argv[argi], "--") == 0) {
			argi++;
			break;
		} else if (strcmp(argv[argi], "-h") == 0 ||
			   strcmp(argv[argi], "--help") == 0) {
			usage(stdout);
			return 0;
		} else {
			usage(stderr);
			return 2;
		}
	}
	if (argi >= argc) {
		usage(stderr);
		return 2;
	}
	if (strlen(path) >= sizeof(to.sun_path)) {
		fprintf(stderr, "tiny-edge publish: the socket path is too "
			"long\n");
		return 2;
	}
	strcpy(to.sun_path, path);

	fd = local_socket(false);
	if (fd < 0) {
		perror("tiny-edge publish: socket");
		return 2;
	}
	if (bind_for_answer(fd) != 0) {
		perror("tiny-edge publish: bind");
		close(fd);
		return 2;
	}

	if (strcmp(argv[argi], "-") == 0 && argi + 1 == argc) {
		char line[LOCAL_DATAGRAM_MAX + 2];
		int lineno = 0;

		while (fgets(line, sizeof(line), stdin) != NULL) {
			char where[48];
			size_t len = strcspn(line, "\n");
			int rc;

			lineno++;
			if (len == strlen(line) && !feof(stdin)) {
				fprintf(stderr, "tiny-edge publish: line %d "
					"is longer than %d bytes\n",
					lineno, LOCAL_DATAGRAM_MAX);
				worst = worst > 1 ? worst : 1;
				/* skip the rest of it */
				while (fgets(line, sizeof(line), stdin) != NULL &&
				       strchr(line, '\n') == NULL) {
				}
				continue;
			}
			line[len] = '\0';
			snprintf(where, sizeof(where), "standard input line %d: ",
				 lineno);
			rc = send_one(fd, &to, line, len, where);
			worst = rc > worst ? rc : worst;
			if (rc == 2) {
				break;
			}
		}
		close(fd);
		return worst;
	}

	/* The arguments joined by spaces make one line. */
	for (int i = argi; i < argc; i++) {
		size_t len = strlen(argv[i]);

		if (n + len + 1 > LOCAL_DATAGRAM_MAX) {
			fprintf(stderr, "tiny-edge publish: the line is longer "
				"than %d bytes\n", LOCAL_DATAGRAM_MAX);
			close(fd);
			return 1;
		}
		if (n > 0) {
			text[n++] = ' ';
		}
		memcpy(text + n, argv[i], len);
		n += len;
	}
	text[n] = '\0';
	if (memchr(text, '\n', n) != NULL) {
		fprintf(stderr, "tiny-edge publish: one line at a time; use - "
			"for several\n");
		close(fd);
		return 1;
	}
	worst = send_one(fd, &to, text, n, "");
	close(fd);
	return worst;
}
