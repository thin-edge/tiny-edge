/* SPDX-License-Identifier: Apache-2.0
 *
 * The download proxy (tedge_fw_proxy.h): one thread, one request at a time.
 * Requests that arrive together wait in the socket's queue, so an installer
 * may use several connections. Each local connection carries one request,
 * which costs nothing on the loopback interface; the connection to the
 * server is kept open between requests, since a TLS handshake for each of
 * the many small ranges RAUC reads would take most of the time.
 */

#include "tedge_fw_proxy.h"

#include <tedge/port/config.h>

#if TEDGE_FIRMWARE_UPDATE

#include "tedge_http.h"
#include "tedge_internal.h"

#include <tedge/port/crypto.h>
#include <tedge/port/log.h>
#include <tedge/port/net.h>
#include <tedge/port/os.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

TEDGE_LOG_DECLARE();

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 /* SO_NOSIGPIPE on the socket instead (macOS) */
#endif

/* The wait for the server: to connect, and for each part of a response. */
#define SERVER_TIMEOUT_MS 30000
/* An installer that writes to flash may pause its reading. */
#define CLIENT_STALL_MS 120000
#define CLIENT_HEAD_MS 5000
/* Tries in a row without a byte of progress; 1, 2, 4, 8 s apart. */
#define MAX_TRIES 5

/* What the server said, of the headers that matter. */
struct reply {
	char range[64];
	char length[24];
	char etag[128];
	char modified[48];
	char type[96];
	char connection[24];
	char encoding[24];
	char location[TEDGE_URL_MAX];
	bool any;
	bool too_long;
};

/* One request of the installer's. */
struct transfer {
	int fd;
	bool head;
	bool http10;
	char range[128];    /* its Range header's value, or empty */
	char if_range[128];

	bool started;       /* the response's head is out */
	bool checked;       /* this exchange continues where the last stopped */
	bool chunked;
	bool resumable;
	int64_t first;      /* of the resource, for the body's first byte */
	int64_t length;     /* of the body; -1: unknown */
	int64_t total;      /* of the resource; -1: unknown */
	int64_t sent;
	char etag[128];
	bool gone;          /* the installer closed the connection */
	bool fatal;         /* trying again cannot help */
};

struct tedge_fw_proxy {
	char url[TEDGE_URL_MAX];
	/* Where the last redirect led, so not every range takes the detour. */
	char resolved[TEDGE_URL_MAX];
	const char *(*token)(void);
	char path[48];
	int listen_fd;
	pthread_t thread;
	atomic_bool stop;

	int conn; /* to the server; -1: none */
	char host[TEDGE_HOST_MAX];
	uint16_t port;
	bool tls;

	struct reply reply;
	struct transfer t;
	char why[96];
	char head[4096];
	uint8_t buf[8192];
};

/* --- The installer's side ------------------------------------------------- */

static int client_send(struct tedge_fw_proxy *p, const void *data, size_t len)
{
	const uint8_t *b = data;
	int64_t since = tedge_port_uptime_ms();

	while (len > 0) {
		ssize_t n = send(p->t.fd, b, len, MSG_NOSIGNAL);

		if (n > 0) {
			b += n;
			len -= (size_t)n;
			since = tedge_port_uptime_ms();
			continue;
		}
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) &&
		    !atomic_load(&p->stop) &&
		    tedge_port_uptime_ms() - since < CLIENT_STALL_MS) {
			struct pollfd pfd = { .fd = p->t.fd, .events = POLLOUT };

			(void)poll(&pfd, 1, 200);
			continue;
		}
		p->t.gone = true;
		return -EPIPE;
	}
	return 0;
}

static int client_send_text(struct tedge_fw_proxy *p, const char *text)
{
	return client_send(p, text, strlen(text));
}

/* A response of the proxy's own. */
static void answer(struct tedge_fw_proxy *p, const char *status,
		   const char *extra, const char *text)
{
	char out[512];

	snprintf(out, sizeof(out),
		 "HTTP/1.1 %s\r\nContent-Type: text/plain\r\n"
		 "Content-Length: %zu\r\n%sConnection: close\r\n\r\n%s",
		 status, strlen(text), extra, p->t.head ? "" : text);
	(void)client_send_text(p, out);
}

/* The value of the header @p name in the request's head, or empty. */
static void header(const char *head, const char *name, char *out, size_t len)
{
	size_t n = strlen(name);

	out[0] = '\0';
	for (const char *l = strstr(head, "\r\n"); l != NULL;
	     l = strstr(l, "\r\n")) {
		size_t v;

		l += 2;
		if (strncasecmp(l, name, n) != 0 || l[n] != ':') {
			continue;
		}
		l += n + 1;
		l += strspn(l, " \t");
		v = strcspn(l, "\r");
		if (v < len) {
			memcpy(out, l, v);
			out[v] = '\0';
		}
		return;
	}
}

/* Reads the request's head. @return 0, or a negative errno. */
static int read_head(struct tedge_fw_proxy *p)
{
	int64_t end = tedge_port_uptime_ms() + CLIENT_HEAD_MS;
	size_t n = 0;

	for (;;) {
		struct pollfd pfd = { .fd = p->t.fd, .events = POLLIN };
		ssize_t got;

		if (atomic_load(&p->stop) || tedge_port_uptime_ms() >= end) {
			return -ETIMEDOUT;
		}
		if (poll(&pfd, 1, 200) <= 0) {
			continue;
		}
		got = recv(p->t.fd, p->head + n, sizeof(p->head) - 1 - n, 0);
		if (got < 0 && (errno == EINTR || errno == EAGAIN)) {
			continue;
		}
		if (got <= 0) {
			return -ECONNRESET;
		}
		n += (size_t)got;
		p->head[n] = '\0';
		if (strlen(p->head) != n) {
			return -EBADMSG;
		}
		if (strstr(p->head, "\r\n\r\n") != NULL) {
			return 0;
		}
		if (n == sizeof(p->head) - 1) {
			return -EMSGSIZE;
		}
	}
}

/* --- The server's side ---------------------------------------------------- */

static void on_header(const char *name, const char *piece, size_t len,
		      size_t offset, bool last, void *ctx)
{
	struct tedge_fw_proxy *p = ctx;
	struct reply *r = &p->reply;
	const struct {
		const char *name;
		char *value;
		size_t size;
	} keep[] = {
		{ "content-range", r->range, sizeof(r->range) },
		{ "content-length", r->length, sizeof(r->length) },
		{ "etag", r->etag, sizeof(r->etag) },
		{ "last-modified", r->modified, sizeof(r->modified) },
		{ "content-type", r->type, sizeof(r->type) },
		{ "connection", r->connection, sizeof(r->connection) },
		{ "transfer-encoding", r->encoding, sizeof(r->encoding) },
		{ "location", r->location, sizeof(r->location) },
	};

	(void)last;
	r->any = true;
	for (size_t i = 0; i < sizeof(keep) / sizeof(keep[0]); i++) {
		if (strcmp(name, keep[i].name) != 0) {
			continue;
		}
		if (offset + len < keep[i].size) {
			memcpy(keep[i].value + offset, piece, len);
			keep[i].value[offset + len] = '\0';
		} else {
			/* A value cut short would say something else. */
			keep[i].value[0] = '\0';
			r->too_long = r->too_long ||
				      keep[i].value == r->location;
		}
		return;
	}
}

/* "bytes <first>-<last>/<total or *>" */
static bool content_range(const char *s, int64_t *first, int64_t *last,
			  int64_t *total)
{
	long long a, b, c = -1;

	if (sscanf(s, "bytes %lld-%lld/%lld", &a, &b, &c) < 2 || a < 0 ||
	    b < a || (c >= 0 && c <= b)) {
		return false;
	}
	*first = a;
	*last = b;
	*total = c;
	return true;
}

/* The response's head, from the server's first answer to the request. */
static int start(struct tedge_fw_proxy *p, int status)
{
	struct transfer *t = &p->t;
	const struct reply *r = &p->reply;
	int64_t first = 0, last = 0, total = -1;
	bool ranged = status == 206 && content_range(r->range, &first, &last,
						     &total);
	/* Asked for everything, a range is how the size is learned. */
	bool whole = status == 200 || t->range[0] == '\0' || t->head;
	char *out = p->head; /* the request in it has been read */
	size_t size = sizeof(p->head), n;

	t->total = total;
	if (status == 200) {
		t->total = (r->length[0] != '\0') ? strtoll(r->length, NULL, 10)
						  : -1;
	}
	if (whole) {
		if (status == 206 && (!ranged || first != 0)) {
			t->fatal = true;
			return -EBADMSG;
		}
		t->first = 0;
		t->length = t->total;
	} else if (ranged) {
		t->first = first;
		t->length = last - first + 1;
	} else {
		/* Several ranges, as multipart/byteranges. */
		t->first = -1;
		t->length = (r->length[0] != '\0')
				    ? strtoll(r->length, NULL, 10)
				    : -1;
	}
	t->chunked = t->length < 0 && !t->head;
	if (t->chunked && t->http10) {
		t->fatal = true; /* nothing would mark the body's end */
		return -EPROTO;
	}
	t->resumable = t->length >= 0 && t->first >= 0;
	memcpy(t->etag, r->etag, sizeof(t->etag));

	n = tedge_appendf(out, size, 0,
			  "HTTP/1.1 %s\r\nContent-Type: %s\r\n"
			     "Cache-Control: no-store\r\nConnection: close\r\n",
			     whole ? "200 OK" : "206 Partial Content",
			     r->type[0] != '\0' ? r->type
						: "application/octet-stream");
	if (status == 206) {
		n = tedge_appendf(out, size, n, "Accept-Ranges: bytes\r\n");
	}
	if (!whole && ranged) {
		n = tedge_appendf(out, size, n, "Content-Range: %s\r\n", r->range);
	}
	if (r->etag[0] != '\0') {
		n = tedge_appendf(out, size, n, "ETag: %s\r\n",
				      r->etag);
	}
	if (r->modified[0] != '\0') {
		n = tedge_appendf(out, size, n, "Last-Modified: %s\r\n", r->modified);
	}
	if (t->length >= 0) {
		n = tedge_appendf(out, size, n, "Content-Length: %lld\r\n",
				      (long long)t->length);
	} else if (t->chunked) {
		n = tedge_appendf(out, size, n, "Transfer-Encoding: chunked\r\n");
	}
	n = tedge_appendf(out, size, n, "\r\n");
	if (n >= size) {
		t->fatal = true;
		return -ENOSPC;
	}
	t->started = true;
	return client_send(p, out, n);
}

/* After a break: the same resource, from where it stopped. */
static int check_resumed(struct tedge_fw_proxy *p, int status)
{
	struct transfer *t = &p->t;
	int64_t first, last, total;

	if (status != 206 ||
	    !content_range(p->reply.range, &first, &last, &total) ||
	    first != t->first + t->sent ||
	    (t->total >= 0 && total >= 0 && total != t->total)) {
		snprintf(p->why, sizeof(p->why),
			 "the server cannot continue a broken download");
		t->fatal = true;
		return -ESTALE;
	}
	return 0;
}

static int on_body(int status, const void *data, size_t len, void *ctx)
{
	struct tedge_fw_proxy *p = ctx;
	struct transfer *t = &p->t;
	int rc = 0;

	if (atomic_load(&p->stop)) {
		return -ECANCELED;
	}
	if (status != 200 && status != 206) {
		return 0; /* a redirect's or an error's page */
	}
	if (!t->checked) {
		rc = t->started ? check_resumed(p, status) : start(p, status);
		if (rc != 0) {
			return rc;
		}
		t->checked = true;
	}
	if (t->head) {
		/* One byte was asked for; a server without ranges sends the
		 * whole image, which nobody wants. */
		return (status == 206) ? 0 : -ECANCELED;
	}
	if (t->length >= 0 && (int64_t)len > t->length - t->sent) {
		len = (size_t)(t->length - t->sent);
	}
	if (len == 0) {
		return 0;
	}
	if (t->chunked) {
		char size[24];

		snprintf(size, sizeof(size), "%zx\r\n", len);
		rc = client_send_text(p, size);
	}
	if (rc == 0) {
		rc = client_send(p, data, len);
	}
	if (rc == 0 && t->chunked) {
		rc = client_send_text(p, "\r\n");
	}
	if (rc == 0) {
		t->sent += (int64_t)len;
	}
	return rc;
}

static void server_close(struct tedge_fw_proxy *p)
{
	if (p->conn >= 0) {
		tedge_port_close(p->conn);
		p->conn = -1;
	}
}

/* Whether the server keeps the connection open for another request. */
static bool kept_open(const struct reply *r)
{
	return strncasecmp(r->connection, "close", 5) != 0 &&
	       (r->length[0] != '\0' || r->encoding[0] != '\0');
}

/* One GET, redirects included. @return 0 with @p status, or a negative
 * errno. */
static int fetch(struct tedge_fw_proxy *p, const char *range,
		 const char *if_range, int *status)
{
	/* The proxy's thread only. */
	static char url[TEDGE_URL_MAX], next[TEDGE_URL_MAX];
	static char range_line[160], if_range_line[160], auth[1100];
	int hops = 0;

	snprintf(url, sizeof(url), "%s",
		 p->resolved[0] != '\0' ? p->resolved : p->url);
	for (;;) {
		const char *headers[4] = { 0 };
		char host[TEDGE_HOST_MAX];
		const char *path, *token;
		uint16_t port;
		bool tls, reused;
		int h = 0, rc;

		rc = tedge_url_split(url, &tls, host, sizeof(host), &port,
				     &path);
		if (rc != 0) {
			p->t.fatal = true;
			return rc;
		}
		reused = p->conn >= 0 && p->port == port && p->tls == tls &&
			 strcmp(p->host, host) == 0;
		if (!reused) {
			server_close(p);
			rc = tedge_http_connect(host, port, tls,
						SERVER_TIMEOUT_MS);
			if (rc < 0) {
				return rc;
			}
			p->conn = rc;
			p->port = port;
			p->tls = tls;
			memcpy(p->host, host, sizeof(p->host));
		}

		snprintf(range_line, sizeof(range_line), "Range: %s\r\n", range);
		headers[h++] = range_line;
		if (if_range[0] != '\0') {
			snprintf(if_range_line, sizeof(if_range_line),
				 "If-Range: %s\r\n", if_range);
			headers[h++] = if_range_line;
		}
		/* The token is for the tenant only, never a redirect target. */
		token = p->token();
		if (token != NULL && token[0] != '\0' &&
		    tedge_url_is_tenant(host)) {
			snprintf(auth, sizeof(auth),
				 "Authorization: Bearer %s\r\n", token);
			headers[h++] = auth;
		}
		memset(&p->reply, 0, sizeof(p->reply));
		p->t.checked = false;
		{
			struct tedge_http_request req = {
				.method = "GET",
				.host = host,
				.path = path,
				.headers = headers,
				.on_header = on_header,
				.on_body = on_body,
				.ctx = p,
				.buf = p->buf,
				.buf_len = sizeof(p->buf),
				.timeout_ms = SERVER_TIMEOUT_MS,
				.timeout_is_idle = true,
				.keep_alive = true,
			};

			rc = tedge_http_exchange(p->conn, &req, status);
		}
		memset(auth, 0, sizeof(auth));
		if (rc != 0 || !kept_open(&p->reply)) {
			server_close(p);
		}
		if (rc != 0) {
			if (reused && !p->reply.any && !atomic_load(&p->stop)) {
				continue; /* closed while it was idle */
			}
			return rc;
		}
		if (*status < 300 || *status >= 400 ||
		    p->reply.location[0] == '\0') {
			return p->reply.too_long ? -ENOSPC : 0;
		}
		if (++hops > TEDGE_HTTP_MAX_REDIRECTS) {
			p->t.fatal = true;
			return -ELOOP;
		}
		rc = tedge_url_resolve(url, p->reply.location, next,
				       sizeof(next));
		if (rc != 0) {
			p->t.fatal = true;
			return rc;
		}
		memcpy(url, next, sizeof(url));
		memcpy(p->resolved, next, sizeof(p->resolved));
	}
}

static bool worth_a_retry(int status)
{
	/* 401: the token was renewed as it was read, or is about to be. */
	return status == 401 || status == 408 || status == 429 || status >= 500;
}

/* Waits before try @p n, unless the proxy stops or the installer goes. */
static bool pause_before(struct tedge_fw_proxy *p, int n)
{
	int64_t end = tedge_port_uptime_ms() + ((int64_t)1000 << (n - 1));

	while (tedge_port_uptime_ms() < end) {
		struct pollfd pfd = { .fd = p->t.fd, .events = 0 };

		if (atomic_load(&p->stop)) {
			return false;
		}
		(void)poll(&pfd, 1, 200);
		if ((pfd.revents & (POLLHUP | POLLERR)) != 0) {
			p->t.gone = true;
			return false;
		}
	}
	return true;
}

/* --- One request ---------------------------------------------------------- */

static void relay(struct tedge_fw_proxy *p)
{
	struct transfer *t = &p->t;
	char range[128], if_range[128];
	int tries = 0;

	snprintf(range, sizeof(range), "%s",
		 t->head ? "bytes=0-0"
			 : (t->range[0] != '\0' ? t->range : "bytes=0-"));
	snprintf(if_range, sizeof(if_range), "%s",
		 (t->range[0] != '\0' && !t->head) ? t->if_range : "");
	for (;;) {
		int64_t before = t->sent;
		int status = 0;
		int rc = fetch(p, range, if_range, &status);

		if (t->gone || atomic_load(&p->stop)) {
			return;
		}
		if (rc == 0 && (status == 200 || status == 206)) {
			if (!t->started) {
				rc = start(p, status); /* no body */
			}
			if (t->gone) {
				return;
			}
			if (rc == 0 && t->chunked) {
				rc = client_send_text(p, "0\r\n\r\n");
			}
			if (rc == 0 && (t->head || t->chunked ||
					t->sent >= t->length)) {
				p->why[0] = '\0';
				return;
			}
			/* Less than it announced: go on from there. */
			rc = (rc == 0) ? -ECONNRESET : rc;
		} else if (t->started &&
			   (t->head ||
			    (t->length >= 0 && t->sent >= t->length))) {
			/* Complete, whatever happened after the last byte. */
			p->why[0] = '\0';
			return;
		} else if (rc == 0 && status == 416 && !t->started) {
			char extra[96] = "";

			if (p->reply.range[0] != '\0') {
				snprintf(extra, sizeof(extra),
					 "Content-Range: %s\r\n",
					 p->reply.range);
			}
			answer(p, "416 Range Not Satisfiable", extra, "");
			return;
		} else if (rc == 0 && status >= 400 && status < 500 &&
			   strchr(t->range, ',') != NULL) {
			/* Cumulocity takes one range (422 for more). Ignoring
			 * the header is allowed: the installer gets a 200 with
			 * everything. */
			t->range[0] = '\0';
			if_range[0] = '\0';
			snprintf(range, sizeof(range), "bytes=0-");
			continue;
		}

		if (rc == 0) {
			snprintf(p->why, sizeof(p->why),
				 "the server answered %d", status);
			if (p->resolved[0] != '\0') {
				/* A redirect's address may have expired. */
				p->resolved[0] = '\0';
			} else if (!worth_a_retry(status)) {
				t->fatal = true;
			}
		} else if (!t->fatal || p->why[0] == '\0') {
			snprintf(p->why, sizeof(p->why),
				 "the transfer from the server failed (%d)", rc);
		}
		if (t->sent > before) {
			tries = 0;
		}
		if (t->fatal || (t->started && !t->resumable) ||
		    ++tries >= MAX_TRIES) {
			break;
		}
		TEDGE_LOG_WRN("firmware: proxy: %s; trying again", p->why);
		if (!pause_before(p, tries)) {
			return;
		}
		if (t->started) {
			snprintf(range, sizeof(range), "bytes=%lld-%lld",
				 (long long)(t->first + t->sent),
				 (long long)(t->first + t->length - 1));
			/* A weak ETag may not be used here. */
			snprintf(if_range, sizeof(if_range), "%s",
				 t->etag[0] == '"' ? t->etag : "");
		}
	}
	TEDGE_LOG_ERR("firmware: proxy: %s", p->why);
	if (!t->started) {
		answer(p, "502 Bad Gateway", "", p->why);
	}
	/* Else the body ends short of its length, which the installer sees. */
}

static bool range_ok(const char *s)
{
	return strncmp(s, "bytes=", 6) == 0 && s[6] != '\0' &&
	       strspn(s + 6, "0123456789-, ") == strlen(s + 6);
}

static void serve(struct tedge_fw_proxy *p, int fd)
{
	struct transfer *t = &p->t;
	char *line = p->head, *path, *version;
	int on = 1;

	memset(t, 0, sizeof(*t));
	t->fd = fd;
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	(void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	(void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
#if defined(SO_NOSIGPIPE)
	(void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
	if (read_head(p) != 0) {
		return;
	}
	header(line, "range", t->range, sizeof(t->range));
	header(line, "if-range", t->if_range, sizeof(t->if_range));
	if (!range_ok(t->range)) {
		t->range[0] = '\0'; /* a range not understood is ignored */
	}
	line[strcspn(line, "\r\n")] = '\0';
	path = strchr(line, ' ');
	version = (path != NULL) ? strchr(path + 1, ' ') : NULL;
	if (version == NULL) {
		answer(p, "400 Bad Request", "", "");
		return;
	}
	*path++ = '\0';
	*version++ = '\0';
	t->head = strcmp(line, "HEAD") == 0;
	t->http10 = strcmp(version, "HTTP/1.0") == 0;
	if (strcmp(path, p->path) != 0) {
		answer(p, "404 Not Found", "", "");
		return;
	}
	if (!t->head && strcmp(line, "GET") != 0) {
		answer(p, "405 Method Not Allowed", "Allow: GET, HEAD\r\n", "");
		return;
	}
	relay(p);
}

static void *proxy_thread(void *arg)
{
	struct tedge_fw_proxy *p = arg;

	while (!atomic_load(&p->stop)) {
		struct pollfd pfd = { .fd = p->listen_fd, .events = POLLIN };
		int fd;

		if (poll(&pfd, 1, 200) <= 0) {
			continue;
		}
		fd = accept(p->listen_fd, NULL, NULL);
		if (fd >= 0) {
			serve(p, fd);
			(void)close(fd);
		}
	}
	server_close(p);
	return NULL;
}

/* --- Start and stop ------------------------------------------------------- */

int tedge_fw_proxy_start(struct tedge_fw_proxy **proxy, const char *url,
			 const char *(*token)(void), char *local, size_t len)
{
	struct sockaddr_in addr = { .sin_family = AF_INET };
	socklen_t addr_len = sizeof(addr);
	struct tedge_fw_proxy *p;
	uint8_t secret[16];
	size_t n;
	int ret;

	*proxy = NULL;
	p = calloc(1, sizeof(*p));
	if (p == NULL) {
		return -ENOMEM;
	}
	p->conn = -1;
	p->listen_fd = -1;
	p->token = token;
	atomic_init(&p->stop, false);
	if (snprintf(p->url, sizeof(p->url), "%s", url) >= (int)sizeof(p->url)) {
		ret = -ENOSPC;
		goto fail;
	}
	/* Other programs on the device can reach the port: only the one that
	 * was given the address knows the path. */
	ret = tedge_port_random(secret, sizeof(secret));
	if (ret != 0) {
		goto fail;
	}
	n = tedge_appendf(p->path, sizeof(p->path), 0, "/");
	for (size_t i = 0; i < sizeof(secret); i++) {
		n = tedge_appendf(p->path, sizeof(p->path), n, "%02x",
				  secret[i]);
	}
	n = tedge_appendf(p->path, sizeof(p->path), n, "/image");
	if (n >= sizeof(p->path)) {
		ret = -ENOSPC;
		goto fail;
	}

	p->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	if (p->listen_fd < 0) {
		ret = -errno;
		goto fail;
	}
	(void)fcntl(p->listen_fd, F_SETFD, FD_CLOEXEC);
	(void)fcntl(p->listen_fd, F_SETFL, O_NONBLOCK);
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (bind(p->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
	    listen(p->listen_fd, 16) != 0 ||
	    getsockname(p->listen_fd, (struct sockaddr *)&addr, &addr_len) !=
		    0) {
		ret = -errno;
		goto fail;
	}
	if (snprintf(local, len, "http://127.0.0.1:%u%s",
		     (unsigned int)ntohs(addr.sin_port), p->path) >= (int)len) {
		ret = -ENOSPC;
		goto fail;
	}
	ret = -pthread_create(&p->thread, NULL, proxy_thread, p);
	if (ret != 0) {
		goto fail;
	}
	*proxy = p;
	return 0;

fail:
	if (p->listen_fd >= 0) {
		(void)close(p->listen_fd);
	}
	free(p);
	return ret;
}

void tedge_fw_proxy_stop(struct tedge_fw_proxy *p, char *why, size_t len)
{
	atomic_store(&p->stop, true);
	(void)pthread_join(p->thread, NULL);
	(void)close(p->listen_fd);
	snprintf(why, len, "%s", p->why);
	free(p);
}

#endif /* TEDGE_FIRMWARE_UPDATE */
