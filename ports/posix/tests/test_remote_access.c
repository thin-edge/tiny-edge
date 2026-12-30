/* SPDX-License-Identifier: Apache-2.0
 *
 * Remote access sessions (core/src/tedge_remote_access.c) over the port's
 * sockets and TLS: a loopback server stands in for Cumulocity's WebSocket,
 * and an echo server for the target. Every session the build allows is
 * open at once, each is typed into like a terminal, and one more is
 * refused.
 *
 * The bridge is compiled into this test, so that its connection to port
 * 443 can be pointed at the loopback server.
 */

#include <tedge/port/net.h>

static int cloud_connect(const uint8_t addr[4], uint16_t port,
			 enum tedge_port_security security,
			 const char *hostname, uint32_t timeout_ms);
static const char *cloud_host(void);
static const char *cloud_jwt(void);

#include "tedge_http.h"
#include "tedge_internal.h"

/* The names the client's library has too. */
#define tedge_c8y_host       cloud_host
#define tedge_c8y_jwt        cloud_jwt
#define tedge_port_connect   cloud_connect
#define tedge_ra_request     bridge_request
#define tedge_ra_poll_event  bridge_poll_event
#define tedge_ra_twin        bridge_twin
#define ra_events            bridge_events
#define tedge_hook_table()   NULL
#define tedge_self_remote_access_allowed() true
int bridge_request(const char *line, char *reason, size_t rlen);
int bridge_poll_event(struct tedge_ra_event *ev);
int bridge_twin(char *buf, size_t len);
#include "tedge_remote_access.c"
#undef tedge_port_connect

#include "test_tls_certs.h"

#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

/* A held key repeats about 30 times a second; this is faster, to keep the
 * test short. */
#define KEYS        100
#define KEY_GAP_MS  10
/* An echo is back within a millisecond or so. The bridge's idle wait is a
 * second, so a key that was left for the next poll shows, and a loaded CI
 * machine does not. */
#define ECHO_MAX_MS 500

static int failures;

#define CHECK(cond)                                                            \
	do {                                                                   \
		if (!(cond)) {                                                 \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__,     \
				#cond);                                        \
			failures++;                                            \
		}                                                              \
	} while (0)

static uint16_t cloud_port, echo_port;
static mbedtls_ssl_config cloud_conf;

struct result {
	int echoed, wrong;
	double worst_ms, sum_ms;
};
static struct result results[MAX_SESSIONS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int up, done; /* sessions open, and typed to the end */
static bool hang_up;

static const char *cloud_host(void)
{
	return "localhost";
}

static const char *cloud_jwt(void)
{
	return "token";
}

static int cloud_connect(const uint8_t addr[4], uint16_t port,
			 enum tedge_port_security security,
			 const char *hostname, uint32_t timeout_ms)
{
	if (port == 443) {
		CHECK(security == TEDGE_PORT_TLS_DEVICE);
		/* Without a client certificate: this device has none. */
		return tedge_port_connect(addr, cloud_port, TEDGE_PORT_TLS,
					  hostname, timeout_ms);
	}
	return tedge_port_connect(addr, port, security, hostname, timeout_ms);
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
	ssize_t n = send(*(int *)ctx, buf, len, 0);

	return (n < 0) ? MBEDTLS_ERR_NET_SEND_FAILED : (int)n;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
	ssize_t n = recv(*(int *)ctx, buf, len, 0);

	return (n < 0) ? MBEDTLS_ERR_NET_RECV_FAILED : (int)n;
}

static bool read_all(mbedtls_ssl_context *ssl, uint8_t *buf, size_t len)
{
	for (size_t got = 0; got < len;) {
		int n = mbedtls_ssl_read(ssl, buf + got, len - got);

		if (n <= 0) {
			return false;
		}
		got += n;
	}
	return true;
}

/* The server's side of the upgrade. @return the session's number, from the
 * connection key at the end of the path, or -1. */
static int upgrade(mbedtls_ssl_context *ssl)
{
	static const char path[] = "GET /service/remoteaccess/device/key-";
	static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
	char req[2048], keyed[128], accept[32], res[256];
	uint8_t digest[20];
	size_t n = 0;
	char *key;

	do {
		if (n + 1 >= sizeof(req) ||
		    !read_all(ssl, (uint8_t *)req + n, 1)) {
			return -1;
		}
		req[++n] = '\0';
	} while (n < 4 || strcmp(req + n - 4, "\r\n\r\n") != 0);
	key = strstr(req, "Sec-WebSocket-Key: ");
	if (strncmp(req, path, sizeof(path) - 1) != 0 || key == NULL ||
	    strstr(req, "Authorization: Bearer token\r\n") == NULL) {
		return -1;
	}
	key += strlen("Sec-WebSocket-Key: ");
	snprintf(keyed, sizeof(keyed), "%.*s%s", (int)strcspn(key, "\r"), key,
		 guid);
	tedge_sha1(keyed, strlen(keyed), digest);
	(void)tedge_base64_encode(digest, sizeof(digest), accept,
				  sizeof(accept));
	snprintf(res, sizeof(res),
		 "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
		 "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n",
		 accept);
	if (mbedtls_ssl_write(ssl, (uint8_t *)res, strlen(res)) <= 0) {
		return -1;
	}
	return atoi(req + sizeof(path) - 1);
}

/* One operator: types KEYS characters, and waits for each one's echo. */
static void *operator_thread(void *arg)
{
	int fd = (int)(intptr_t)arg, on = 1, id;
	mbedtls_ssl_context ssl;

	(void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
	mbedtls_ssl_init(&ssl);
	if (mbedtls_ssl_setup(&ssl, &cloud_conf) != 0) {
		goto out;
	}
	mbedtls_ssl_set_bio(&ssl, &fd, bio_send, bio_recv, NULL);
	if (mbedtls_ssl_handshake(&ssl) != 0 || (id = upgrade(&ssl)) < 0 ||
	    id >= MAX_SESSIONS) {
		goto out;
	}

	/* Every session is open before any of them carries a byte. */
	pthread_mutex_lock(&lock);
	up++;
	pthread_cond_broadcast(&cond);
	while (up < MAX_SESSIONS) {
		pthread_cond_wait(&cond, &lock);
	}
	pthread_mutex_unlock(&lock);

	for (int i = 0; i < KEYS; i++) {
		uint8_t c = (uint8_t)(id * 16 + i % 16);
		uint8_t frame[3] = { 0x82, 1, c }, in[7];
		double t = now(), ms;

		/* The answer is masked: 2 bytes, the mask, and the key. */
		if (mbedtls_ssl_write(&ssl, frame, sizeof(frame)) <= 0 ||
		    !read_all(&ssl, in, sizeof(in))) {
			break;
		}
		ms = now() - t;
		results[id].echoed++;
		results[id].wrong += (in[0] != 0x82 || in[1] != 0x81 ||
				      (in[6] ^ in[2]) != c);
		results[id].sum_ms += ms;
		results[id].worst_ms = TEDGE_MAX(results[id].worst_ms, ms);
		tedge_port_sleep_ms(KEY_GAP_MS);
	}
	pthread_mutex_lock(&lock);
	done++;
	pthread_cond_broadcast(&cond);
	while (!hang_up) {
		pthread_cond_wait(&cond, &lock);
	}
	pthread_mutex_unlock(&lock);
out:
	mbedtls_ssl_free(&ssl);
	(void)close(fd);
	return NULL;
}

static void *echo_thread(void *arg)
{
	int fd = (int)(intptr_t)arg;
	char buf[512];
	ssize_t n;

	while ((n = recv(fd, buf, sizeof(buf), 0)) > 0) {
		if (send(fd, buf, n, 0) != n) {
			break;
		}
	}
	(void)close(fd);
	return NULL;
}

struct listener {
	int fd;
	void *(*serve)(void *arg);
};

static void *accept_thread(void *arg)
{
	struct listener *l = arg;

	for (;;) {
		int fd = accept(l->fd, NULL, NULL);
		pthread_t id;

		if (fd >= 0 && pthread_create(&id, NULL, l->serve,
					      (void *)(intptr_t)fd) == 0) {
			(void)pthread_detach(id);
		}
	}
	return NULL;
}

/* @return the loopback port @p l listens on, or 0. */
static uint16_t listen_on(struct listener *l)
{
	struct sockaddr_in sa = { .sin_family = AF_INET };
	socklen_t len = sizeof(sa);
	pthread_t id;

	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	l->fd = socket(AF_INET, SOCK_STREAM, 0);
	if (bind(l->fd, (struct sockaddr *)&sa, sizeof(sa)) != 0 ||
	    listen(l->fd, 32) != 0 ||
	    getsockname(l->fd, (struct sockaddr *)&sa, &len) != 0 ||
	    pthread_create(&id, NULL, accept_thread, l) != 0) {
		perror("listen");
		return 0;
	}
	return ntohs(sa.sin_port);
}

/* Wait up to 20 s for @p n events of @p type. */
static int wait_events(enum tedge_ra_event_type type, int n)
{
	double deadline = now() + 20000;
	int got = 0;

	while (got < n && now() < deadline) {
		struct tedge_ra_event ev;

		if (bridge_poll_event(&ev) != 0) {
			tedge_port_sleep_ms(5);
			continue;
		}
		if (ev.type != type) {
			fprintf(stderr, "event %d: %s\n", ev.type, ev.text);
			break;
		}
		got++;
	}
	return got;
}

static int count(const char *text, const char *what)
{
	int n = 0;

	for (; (text = strstr(text, what)) != NULL; text++) {
		n++;
	}
	return n;
}

int main(void)
{
	static struct listener cloud = { .serve = operator_thread };
	static struct listener echo = { .serve = echo_thread };
	mbedtls_x509_crt cert;
	mbedtls_pk_context key;
	char line[128], reason[160] = "", twin[TEDGE_RA_TWIN_BYTES];
	double deadline;

	(void)signal(SIGPIPE, SIG_IGN);
	mbedtls_x509_crt_init(&cert);
	mbedtls_pk_init(&key);
	mbedtls_ssl_config_init(&cloud_conf);
	if (psa_crypto_init() != PSA_SUCCESS ||
	    mbedtls_x509_crt_parse(&cert, (const uint8_t *)lh_cert,
				   sizeof(lh_cert)) != 0 ||
	    mbedtls_pk_parse_key(&key, (const uint8_t *)lh_key, sizeof(lh_key),
				 NULL, 0) != 0 ||
	    mbedtls_ssl_config_defaults(&cloud_conf, MBEDTLS_SSL_IS_SERVER,
					MBEDTLS_SSL_TRANSPORT_STREAM,
					MBEDTLS_SSL_PRESET_DEFAULT) != 0 ||
	    mbedtls_ssl_conf_own_cert(&cloud_conf, &cert, &key) != 0 ||
	    tedge_port_tls_set_ca(dl_ca, sizeof(dl_ca)) != 0) {
		fprintf(stderr, "setup failed\n");
		return 1;
	}
	cloud_port = listen_on(&cloud);
	echo_port = listen_on(&echo);
	if (cloud_port == 0 || echo_port == 0) {
		return 1;
	}

	/* As many sessions as the build allows, all at once. */
	for (int i = 0; i < MAX_SESSIONS; i++) {
		snprintf(line, sizeof(line), "530,dev,127.0.0.1,%u,key-%d",
			 echo_port, i);
		CHECK(bridge_request(line, reason, sizeof(reason)) == 0);
	}
	CHECK(wait_events(TEDGE_RA_UP, MAX_SESSIONS) == MAX_SESSIONS);
	if (failures > 0) {
		fprintf(stderr, "%s\n", reason);
		return 1;
	}

	/* One more is refused, with the limit, and disturbs nobody. */
	CHECK(bridge_request(line, reason, sizeof(reason)) == -EBUSY);
	CHECK(strstr(reason, "no free session") != NULL);

	/* The twin names every open session, and is whole. */
	CHECK(bridge_twin(twin, sizeof(twin)) == 0);
	CHECK(twin[strlen(twin) - 1] == '}');
	CHECK(count(twin, "\"target\"") == MAX_SESSIONS);

	/* The longest names still fit. */
	for (int i = 0; i < MAX_SESSIONS; i++) {
		memset(sessions[i].host, 'h', sizeof(sessions[i].host) - 1);
	}
	CHECK(bridge_twin(twin, sizeof(twin)) == 0);

	deadline = now() + 30000;
	pthread_mutex_lock(&lock);
	while (done < MAX_SESSIONS && now() < deadline) {
		pthread_mutex_unlock(&lock);
		tedge_port_sleep_ms(10);
		pthread_mutex_lock(&lock);
	}
	hang_up = true;
	pthread_cond_broadcast(&cond);
	pthread_mutex_unlock(&lock);

	for (int i = 0; i < MAX_SESSIONS; i++) {
		struct result *r = &results[i];

		printf("session %d: %d echoes, mean %.2f ms, worst %.2f ms\n",
		       i, r->echoed, r->sum_ms / TEDGE_MAX(r->echoed, 1),
		       r->worst_ms);
		CHECK(r->echoed == KEYS);
		CHECK(r->wrong == 0);
		CHECK(r->worst_ms < ECHO_MAX_MS);
	}

	/* Hanging up frees every seat. */
	CHECK(wait_events(TEDGE_RA_CLOSED, MAX_SESSIONS) == MAX_SESSIONS);
	deadline = now() + 5000;
	do {
		tedge_port_sleep_ms(10);
		CHECK(bridge_twin(twin, sizeof(twin)) == 0);
	} while (strstr(twin, "\"activeSessions\":0") == NULL &&
		 now() < deadline);
	CHECK(strstr(twin, "\"activeSessions\":0") != NULL);

	if (failures == 0) {
		printf("remote access: ok, %d session(s)\n", MAX_SESSIONS);
	}
	return failures == 0 ? 0 : 1;
}
