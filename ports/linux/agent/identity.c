/* SPDX-License-Identifier: Apache-2.0
 *
 * The device's identity (identity.h).
 */

#include "identity.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <ifaddrs.h>
#include <net/if_dl.h>
#include <sys/socket.h>
#endif

#define ID_PREFIX "tedge"

static void unquote(const char *in, char *out, size_t len)
{
	size_t n = strcspn(in, "\r\n");

	if (n >= 2 && (in[0] == '"' || in[0] == '\'') && in[n - 1] == in[0]) {
		in++;
		n -= 2;
	}
	snprintf(out, len, "%.*s", (int)n, in);
}

void identity_os_release(const char *text, char *id, size_t id_len,
			 char *version, size_t version_len)
{
	id[0] = '\0';
	version[0] = '\0';
	for (const char *p = text; p != NULL && *p != '\0';) {
		if (strncmp(p, "ID=", 3) == 0) {
			unquote(p + 3, id, id_len);
		} else if (strncmp(p, "VERSION_ID=", 11) == 0) {
			unquote(p + 11, version, version_len);
		}
		p = strchr(p, '\n');
		if (p != NULL) {
			p++;
		}
	}
}

static int read_text(const char *root, const char *path, char *buf,
		     size_t len)
{
	char full[PATH_MAX];
	ssize_t n;
	int fd;

	if (snprintf(full, sizeof(full), "%s%s", root, path) >=
	    (int)sizeof(full)) {
		return -1;
	}
	fd = open(full, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return -1;
	}
	n = read(fd, buf, len - 1);
	(void)close(fd);
	if (n < 0) {
		return -1;
	}
	buf[n] = '\0';
	return (int)n;
}

/* Keeps what Cumulocity can show: printable ASCII, trimmed. */
static void tidy(char *s)
{
	size_t n = 0;

	for (char *p = s; *p != '\0'; p++) {
		if (*p == '\n' || *p == '\r') {
			break;
		}
		if ((unsigned char)*p >= 0x20 && (unsigned char)*p < 0x7f &&
		    *p != '"' && *p != ',' && *p != '\\') {
			s[n++] = *p;
		}
	}
	while (n > 0 && s[n - 1] == ' ') {
		n--;
	}
	s[n] = '\0';
}

void identity_model(const char *root, char *buf, size_t len)
{
	buf[0] = '\0';
	/* The device tree's model is NUL-terminated. */
	if (read_text(root, "/proc/device-tree/model", buf, len) > 0) {
		tidy(buf);
		if (buf[0] != '\0') {
			return;
		}
	}
	if (read_text(root, "/sys/class/dmi/id/product_name", buf, len) > 0) {
		tidy(buf);
		if (strcmp(buf, "To Be Filled By O.E.M.") == 0) {
			buf[0] = '\0';
		}
		return;
	}
	buf[0] = '\0';
}

int identity_interface_rank(const char *name, bool physical)
{
	static const char *const skip[] = {
		"lo", "docker", "veth", "br-", "virbr", "vnet", "tun", "tap",
		"wg", "dummy", "sit", "ip6", "gre", "ppp", "bond", "team",
		"zt", "tailscale", "flannel", "cni", "cali", "vxlan", "ifb",
	};

	for (size_t i = 0; i < sizeof(skip) / sizeof(skip[0]); i++) {
		if (strncmp(name, skip[i], strlen(skip[i])) == 0) {
			return -1;
		}
	}
	/* Wired first: an Ethernet port stays, Wi-Fi and modems come and
	 * go. Interfaces backed by hardware before virtual ones. */
	if (strncmp(name, "eth", 3) == 0 || strncmp(name, "en", 2) == 0) {
		return physical ? 0 : 3;
	}
	if (strncmp(name, "wl", 2) == 0) {
		return physical ? 1 : 4;
	}
	return physical ? 2 : 5;
}

/* "aa:bb:cc:dd:ee:ff" into 12 hex digits; false for none or all zeros. */
static bool parse_mac(const char *text, char hex[13])
{
	unsigned int b[6];
	bool zero = true;

	if (sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x", &b[0], &b[1], &b[2], &b[3],
		   &b[4], &b[5]) != 6) {
		return false;
	}
	for (int i = 0; i < 6; i++) {
		zero = zero && b[i] == 0;
	}
	if (zero) {
		return false;
	}
	snprintf(hex, 13, "%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3],
		 b[4], b[5]);
	return true;
}

static bool interface_mac(const char *root, const char *name, char hex[13])
{
	char path[PATH_MAX], text[64];

	snprintf(path, sizeof(path), "/sys/class/net/%s/address", name);
	return read_text(root, path, text, sizeof(text)) > 0 &&
	       parse_mac(text, hex);
}

#if defined(__APPLE__)
/* macOS has no /sys: the link-layer addresses come from getifaddrs(), and
 * the interfaces are ranked as on Linux (en0 first on a Mac). */
static int apple_mac_id(const char *interface, char *out, size_t len)
{
	struct ifaddrs *ifs, *ifa;
	char best_name[64] = "", best_hex[13] = "";
	int best_rank = 1000;

	if (getifaddrs(&ifs) != 0) {
		return -errno;
	}
	for (ifa = ifs; ifa != NULL; ifa = ifa->ifa_next) {
		const struct sockaddr_dl *sdl;
		const unsigned char *b;
		char text[18], hex[13];
		int rank;

		if (ifa->ifa_addr == NULL || ifa->ifa_addr->sa_family != AF_LINK) {
			continue;
		}
		sdl = (const struct sockaddr_dl *)(const void *)ifa->ifa_addr;
		if (sdl->sdl_alen != 6 || strlen(ifa->ifa_name) >= sizeof(best_name)) {
			continue;
		}
		b = (const unsigned char *)LLADDR(sdl);
		snprintf(text, sizeof(text), "%02x:%02x:%02x:%02x:%02x:%02x", b[0],
			 b[1], b[2], b[3], b[4], b[5]);
		if (!parse_mac(text, hex)) {
			continue;
		}
		if (interface != NULL && interface[0] != '\0') {
			if (strcmp(ifa->ifa_name, interface) != 0) {
				continue;
			}
			rank = 0;
		} else {
			rank = identity_interface_rank(ifa->ifa_name, true);
		}
		if (rank < 0) {
			continue;
		}
		if (rank < best_rank ||
		    (rank == best_rank && strcmp(ifa->ifa_name, best_name) < 0)) {
			best_rank = rank;
			snprintf(best_name, sizeof(best_name), "%s", ifa->ifa_name);
			memcpy(best_hex, hex, sizeof(best_hex));
		}
	}
	freeifaddrs(ifs);
	if (best_hex[0] == '\0') {
		return -ENODEV;
	}
	return snprintf(out, len, ID_PREFIX "-%s", best_hex) < (int)len
		       ? 0
		       : -ENOSPC;
}
#endif

int identity_mac_id(const char *root, const char *interface, char *out,
		    size_t len)
{
	char best_name[64] = "", hex[13], best_hex[13] = "";
	char dir_path[PATH_MAX];
	int best_rank = 1000;
	struct dirent *de;
	DIR *dir;

#if defined(__APPLE__)
	if (root[0] == '\0') {
		return apple_mac_id(interface, out, len);
	}
#endif
	if (interface != NULL && interface[0] != '\0') {
		if (!interface_mac(root, interface, hex)) {
			return -ENODEV;
		}
		return snprintf(out, len, ID_PREFIX "-%s", hex) < (int)len
			       ? 0
			       : -ENOSPC;
	}
	snprintf(dir_path, sizeof(dir_path), "%s/sys/class/net", root);
	dir = opendir(dir_path);
	if (dir == NULL) {
		return -ENODEV;
	}
	while ((de = readdir(dir)) != NULL) {
		char dev[PATH_MAX + 300];
		struct stat st;
		size_t nlen = strlen(de->d_name);
		int rank;

		if (de->d_name[0] == '.' || nlen >= sizeof(best_name)) {
			continue;
		}
		snprintf(dev, sizeof(dev), "%s/%s/device", dir_path, de->d_name);
		rank = identity_interface_rank(de->d_name,
					       stat(dev, &st) == 0);
		if (rank < 0 || !interface_mac(root, de->d_name, hex)) {
			continue;
		}
		/* The lowest rank, then the first name in order: the same
		 * choice whatever order the directory lists them in. */
		if (rank < best_rank ||
		    (rank == best_rank && strcmp(de->d_name, best_name) < 0)) {
			best_rank = rank;
			memcpy(best_name, de->d_name, nlen + 1);
			memcpy(best_hex, hex, sizeof(best_hex));
		}
	}
	closedir(dir);
	if (best_hex[0] == '\0') {
		return -ENODEV;
	}
	return snprintf(out, len, ID_PREFIX "-%s", best_hex) < (int)len
		       ? 0
		       : -ENOSPC;
}

static bool id_valid(const char *id)
{
	size_t n = strlen(id);

	if (n == 0 || n >= 64) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if (!isalnum((unsigned char)id[i]) && strchr("-_.:", id[i]) == NULL) {
			return false;
		}
	}
	return true;
}

int identity_device_id(const char *state_dir, const char *configured,
		       const char *root, const char *interface, char *out,
		       size_t len)
{
	char path[PATH_MAX], text[80], tmp[PATH_MAX + 8];
	int fd, ret;

	if (configured != NULL && configured[0] != '\0') {
		snprintf(out, len, "%s", configured);
		return 0;
	}
	snprintf(path, sizeof(path), "%s/device-id", state_dir);
	if (read_text("", path, text, sizeof(text)) > 0) {
		text[strcspn(text, "\r\n")] = '\0';
		if (id_valid(text)) {
			snprintf(out, len, "%s", text);
			return 0;
		}
	}
	ret = identity_mac_id(root, interface, out, len);
	if (ret != 0) {
		return ret;
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd >= 0) {
		bool ok = write(fd, out, strlen(out)) == (ssize_t)strlen(out) &&
			  write(fd, "\n", 1) == 1 && fsync(fd) == 0;

		(void)close(fd);
		if (!ok || rename(tmp, path) != 0) {
			(void)unlink(tmp);
		}
	}
	return 0;
}
