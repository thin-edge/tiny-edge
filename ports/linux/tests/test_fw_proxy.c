/* SPDX-License-Identifier: Apache-2.0
 *
 * The device's side of test_fw_proxy.py:
 *
 *   serve <url> <token>          the proxy alone: prints its address, runs
 *                                until standard input ends, then prints why
 *                                the last request failed
 *   update <url> <dir> <handler> a whole update in the core, with
 *                                firmware.download = proxy: prints the
 *                                failure's text, or "reset"
 *
 * The host of the URL is the tenant, so it is the one to get the token.
 */

#include <tedge/linux.h>
#include <tedge/port/os.h>
#include <tedge/posix.h>
#include <tedge/tedge.h>

#include "tedge_fw_proxy.h"
#include "tedge_internal.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char *token;

static const char *get_token(void)
{
	return token;
}

static int serve(const char *url)
{
	struct tedge_fw_proxy *proxy;
	char local[128], why[128];
	int ret = tedge_fw_proxy_start(&proxy, url, get_token, local,
				       sizeof(local));

	if (ret != 0) {
		printf("start: %d\n", ret);
		return 1;
	}
	printf("%s\n", local);
	fflush(stdout);
	while (getchar() != EOF) {
	}
	tedge_fw_proxy_stop(proxy, why, sizeof(why));
	printf("why: %s\n", why);
	return 0;
}

static int on_request(const char *name, const char *version, char *reason,
		      size_t len, void *user_data)
{
	(void)user_data;
	return tedge_linux_fw_check(name, version, reason, len);
}

static int on_reason(char *reason, size_t len, void *user_data)
{
	(void)user_data;
	return tedge_linux_fw_reason(reason, len);
}

static int on_source(const char *url, void *user_data)
{
	(void)user_data;
	return tedge_linux_fw_source(url);
}

static void on_reset(void *user_data)
{
	(void)user_data;
	printf("reset\n");
	fflush(stdout);
	_exit(0);
}

static int update(const char *url, const char *dir, const char *handler)
{
	static struct tedge_hooks hooks = {
		.firmware_request = on_request,
		.firmware_reason = on_reason,
		.firmware_source = on_source,
		.reset = on_reset,
	};
	struct tedge_linux_fw_config fw = {
		.state_dir = dir,
		.handler = handler,
		.running_version = "1.0",
		.proxy = true,
	};
	struct tedge_posix_config cfg = {
		.state_dir = dir,
		.firmware_name = "app",
		.firmware_version = "1.0",
	};
	struct tedge_identity id = { .external_id = "fw-proxy-test" };
	struct tedge_fw_event ev;
	char line[512], reason[128] = "";

	if (tedge_posix_configure(&cfg) != 0 ||
	    tedge_linux_fw_configure(&fw) != 0 ||
	    tedge_linux_fw_start() != TEDGE_LINUX_FW_RUN ||
	    tedge_init(&id, &hooks) != 0) {
		return 2;
	}
	snprintf(line, sizeof(line), "515,dev,app,2.0,%s", url);
	if (tedge_fw_request(line, reason, sizeof(reason)) != 0) {
		printf("refused: %s\n", reason);
		return 1;
	}
	for (int i = 0; i < 600; i++) {
		if (tedge_fw_poll_event(&ev) == 0 &&
		    ev.type == TEDGE_FW_FAILED) {
			printf("failed: %s\n", ev.text);
			return 1;
		}
		tedge_port_sleep_ms(100);
	}
	return 3;
}

int main(int argc, char **argv)
{
	(void)signal(SIGPIPE, SIG_IGN);
	(void)tedge_set_c8y_url("127.0.0.1");
	if (argc == 4 && strcmp(argv[1], "serve") == 0) {
		token = argv[3];
		return serve(argv[2]);
	}
	if (argc == 5 && strcmp(argv[1], "update") == 0) {
		return update(argv[2], argv[3], argv[4]);
	}
	return 2;
}
