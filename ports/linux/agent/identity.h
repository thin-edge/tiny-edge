/* SPDX-License-Identifier: Apache-2.0 */

/* What the agent reports about the device: the system's name and version
 * (/etc/os-release), the hardware model, and a device id that stays the
 * same across boots. */

#ifndef AGENT_IDENTITY_H_
#define AGENT_IDENTITY_H_

#include <stdbool.h>
#include <stddef.h>

/* ID and VERSION_ID of an os-release file's text; quotes removed. Either
 * is left empty when missing. */
void identity_os_release(const char *text, char *id, size_t id_len,
			 char *version, size_t version_len);

/* The hardware model under @p root ("" for the system): the device tree's,
 * else DMI's product name. Empty when there is none. */
void identity_model(const char *root, char *buf, size_t len);

/* Ranks an interface for the default device id: lower is better, -1 for
 * one never to use (loopback, containers, tunnels, bridges). */
int identity_interface_rank(const char *name, bool physical);

/* The MAC address of the best interface under @p root/sys/class/net, as
 * "tedge-" and 12 hex digits, or of @p interface when given.
 * @return 0, or -ENODEV when there is none yet. */
int identity_mac_id(const char *root, const char *interface, char *out,
		    size_t len);

/* The device id: @p configured when set; else the one kept in
 * <state_dir>/device-id; else a new one from the MAC (identity_mac_id()),
 * which is then kept, so the id does not change when interfaces come and
 * go. @return 0, or -ENODEV when no MAC can be read. */
int identity_device_id(const char *state_dir, const char *configured,
		       const char *root, const char *interface, char *out,
		       size_t len);

#endif /* AGENT_IDENTITY_H_ */
