/* SPDX-License-Identifier: Apache-2.0
 *
 * The device's identity: os-release, the model, and a device id that stays
 * the same when interfaces come and go.
 */

#include "check.h"
#include "identity.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[] = "/tmp/tedge-id-XXXXXX";

static void put(const char *rel, const char *text, size_t len)
{
	char path[PATH_MAX + 64], cmd[PATH_MAX + 128];
	FILE *f;

	snprintf(path, sizeof(path), "%s%s", root, rel);
	snprintf(cmd, sizeof(cmd), "mkdir -p \"$(dirname %s)\"", path);
	if (system(cmd) != 0) {
		fprintf(stderr, "%s: failed\n", cmd);
	}
	f = fopen(path, "w");
	fwrite(text, 1, len, f);
	fclose(f);
}

static void iface(const char *name, const char *mac, bool physical)
{
	char rel[128];

	snprintf(rel, sizeof(rel), "/sys/class/net/%s/address", name);
	put(rel, mac, strlen(mac));
	if (physical) {
		snprintf(rel, sizeof(rel), "/sys/class/net/%s/device/x", name);
		put(rel, "", 0);
	}
}

static void os_release(void)
{
	char id[32], version[32];

	identity_os_release("NAME=\"Debian GNU/Linux\"\nID=debian\n"
			    "VERSION_ID=\"12\"\n",
			    id, sizeof(id), version, sizeof(version));
	CHECK(strcmp(id, "debian") == 0 && strcmp(version, "12") == 0);
	identity_os_release("ID='openwrt'\nVERSION_ID='23.05.3'\n", id,
			    sizeof(id), version, sizeof(version));
	CHECK(strcmp(id, "openwrt") == 0 && strcmp(version, "23.05.3") == 0);
	identity_os_release("NAME=x\n", id, sizeof(id), version,
			    sizeof(version));
	CHECK(id[0] == '\0' && version[0] == '\0');
}

static void model(void)
{
	char buf[48];

	identity_model(root, buf, sizeof(buf));
	CHECK(buf[0] == '\0');
	put("/sys/class/dmi/id/product_name", "Box PC 100\n", 11);
	identity_model(root, buf, sizeof(buf));
	CHECK(strcmp(buf, "Box PC 100") == 0);
	/* The device tree's model wins, and ends with a NUL. */
	put("/proc/device-tree/model", "Raspberry Pi 4 Model B Rev 1.4\0", 31);
	identity_model(root, buf, sizeof(buf));
	CHECK(strcmp(buf, "Raspberry Pi 4 Model B Rev 1.4") == 0);
}

static void device_id(void)
{
	char id[64], state[PATH_MAX];

	CHECK(identity_interface_rank("lo", true) < 0);
	CHECK(identity_interface_rank("docker0", false) < 0);
	CHECK(identity_interface_rank("veth12ab", false) < 0);
	CHECK(identity_interface_rank("eth0", true) <
	      identity_interface_rank("wlan0", true));
	CHECK(identity_interface_rank("wlan0", true) <
	      identity_interface_rank("eth0", false));

	/* No interface yet. */
	CHECK(identity_mac_id(root, NULL, id, sizeof(id)) == -ENODEV);

	iface("lo", "00:00:00:00:00:00\n", false);
	iface("docker0", "02:42:00:00:00:01\n", false);
	iface("wlan0", "b8:27:eb:00:00:02\n", true);
	iface("eth1", "b8:27:eb:00:00:04\n", true);
	iface("eth0", "b8:27:eb:00:00:03\n", true);
	/* Wired and physical first, then by name: eth0. */
	CHECK(identity_mac_id(root, NULL, id, sizeof(id)) == 0);
	CHECK(strcmp(id, "tedge-b827eb000003") == 0);
	/* A named interface. */
	CHECK(identity_mac_id(root, "wlan0", id, sizeof(id)) == 0);
	CHECK(strcmp(id, "tedge-b827eb000002") == 0);
	CHECK(identity_mac_id(root, "nope0", id, sizeof(id)) == -ENODEV);

	/* Kept once made: another interface later does not change it. */
	snprintf(state, sizeof(state), "%s/state", root);
	mkdir(state, 0700);
	CHECK(identity_device_id(state, NULL, root, NULL, id, sizeof(id)) == 0);
	CHECK(strcmp(id, "tedge-b827eb000003") == 0);
	iface("en0", "b8:27:eb:00:00:00\n", true);
	CHECK(identity_mac_id(root, NULL, id, sizeof(id)) == 0);
	CHECK(strcmp(id, "tedge-b827eb000000") == 0);
	CHECK(identity_device_id(state, NULL, root, NULL, id, sizeof(id)) == 0);
	CHECK(strcmp(id, "tedge-b827eb000003") == 0);
	/* A configured id wins, and is not kept. */
	CHECK(identity_device_id(state, "my-device", root, NULL, id,
				 sizeof(id)) == 0);
	CHECK(strcmp(id, "my-device") == 0);
	CHECK(identity_device_id(state, NULL, root, NULL, id, sizeof(id)) == 0);
	CHECK(strcmp(id, "tedge-b827eb000003") == 0);
}

int main(void)
{
	char cmd[PATH_MAX + 16];

	if (mkdtemp(root) == NULL) {
		perror("mkdtemp");
		return 1;
	}
	os_release();
	model();
	device_id();
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	if (system(cmd) != 0) {
		fprintf(stderr, "%s: failed\n", cmd);
	}
	CHECK_DONE("identity");
}
