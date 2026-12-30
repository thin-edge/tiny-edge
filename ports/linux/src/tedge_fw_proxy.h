/* SPDX-License-Identifier: Apache-2.0 */

/**
 * @file
 * @brief A download proxy for one firmware image.
 *
 * An installer that takes a URL reads the image from an address on the
 * loopback interface; the proxy asks the tenant for it, with the token,
 * which never leaves the agent. The address is random and works while the
 * proxy runs: one update.
 *
 * GET and HEAD; Range and If-Range (one range or several, as far as the
 * server supports them); ETag, Last-Modified, and Content-Type are passed
 * on. A transfer that breaks on the way from the server is continued where
 * it stopped, without the installer noticing.
 */

#ifndef TEDGE_FW_PROXY_H_
#define TEDGE_FW_PROXY_H_

#include <stddef.h>

struct tedge_fw_proxy;

/**
 * Start serving @p url at an address of its own, written to @p local.
 * @p token returns the bearer token, asked for before each request, as it
 * is renewed meanwhile; it is sent to the tenant's hosts only.
 *
 * @return 0, or a negative errno.
 */
int tedge_fw_proxy_start(struct tedge_fw_proxy **proxy, const char *url,
			 const char *(*token)(void), char *local, size_t len);

/**
 * Stop it, and free it. @p why gets the reason when the last request
 * failed on the way to the server, else an empty string.
 */
void tedge_fw_proxy_stop(struct tedge_fw_proxy *proxy, char *why, size_t len);

#endif /* TEDGE_FW_PROXY_H_ */
