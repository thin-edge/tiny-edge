/* SPDX-License-Identifier: Apache-2.0 */

/* The local socket: a Unix datagram socket that takes telemetry lines
 * (line.h) from scripts and local programs, and nothing else. */

#ifndef AGENT_LOCAL_H_
#define AGENT_LOCAL_H_

#include <stdbool.h>
#include <stddef.h>

/* The largest datagram, in bytes. */
#define LOCAL_DATAGRAM_MAX 2048
/* The longest answer: "error <n>: <reason>". */
#define LOCAL_ANSWER_MAX 160

/* Binds the socket at @p path: its directory created (0750) when missing,
 * a stale socket file from an earlier run removed, the socket 0660 with
 * group @p group (0600 when there is no such group).
 * @return the descriptor, or a negative errno. */
int local_open(const char *path, const char *group);

/* Reads one datagram from @p fd, sends its lines, and answers the sender
 * when it has an abstract address (tiny-edge publish). On systems without
 * abstract addresses (macOS), a sender bound to a path is answered. */
void local_handle(int fd);

/* Checks and sends the lines of one datagram: all are checked before any
 * is sent. Writes "ok" or "error <line>: <reason>" into @p answer.
 * @return 0 when every line was sent. */
int local_dispatch(const char *data, size_t len, char *answer, size_t alen);

/* A Unix datagram socket, close-on-exec, and non-blocking when asked:
 * with SOCK_CLOEXEC on Linux, with fcntl() where it is missing (macOS).
 * @return the descriptor, or -1 with errno set. */
int local_socket(bool nonblock);

/* Closes the socket and removes its file. */
void local_close(int fd, const char *path);

/* tiny-edge publish: the subcommand's main(). */
int publish_main(int argc, char **argv);

#endif /* AGENT_LOCAL_H_ */
