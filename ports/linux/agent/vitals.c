/* SPDX-License-Identifier: Apache-2.0
 *
 * The device's vitals (vitals.h).
 */

#include "vitals.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/sysctl.h>
#include <sys/time.h>
#include <time.h>
#endif

/* Below what the client formats through a 32-bit long, with room. */
#define VALUE_CAP 21000000.0

static double cap(double v)
{
	return (v > VALUE_CAP) ? VALUE_CAP : (v < -VALUE_CAP) ? -VALUE_CAP : v;
}

int vitals_parse_uptime(const char *text, double *hours)
{
	char *end;
	double s = strtod(text, &end);

	if (end == text || !isfinite(s) || s < 0) {
		return -EINVAL;
	}
	*hours = cap(s / 3600.0);
	return 0;
}

int vitals_parse_loadavg(const char *text, double *load_1m)
{
	char *end;
	double l = strtod(text, &end);

	if (end == text || !isfinite(l) || l < 0) {
		return -EINVAL;
	}
	*load_1m = cap(l);
	return 0;
}

/* The value of "<key>: <n> kB" in /proc/meminfo, or -1. */
static long long meminfo_field(const char *text, const char *key)
{
	size_t klen = strlen(key);

	for (const char *p = text; p != NULL && *p != '\0';) {
		if (strncmp(p, key, klen) == 0 && p[klen] == ':') {
			return strtoll(p + klen + 1, NULL, 10);
		}
		p = strchr(p, '\n');
		if (p != NULL) {
			p++;
		}
	}
	return -1;
}

int vitals_parse_meminfo(const char *text, double *available_kib,
			 double *used_pct)
{
	long long total = meminfo_field(text, "MemTotal");
	long long avail = meminfo_field(text, "MemAvailable");

	if (avail < 0) {
		/* Kernels before 3.14: free plus the page cache. */
		long long free_kb = meminfo_field(text, "MemFree");
		long long cached = meminfo_field(text, "Cached");
		long long buffers = meminfo_field(text, "Buffers");

		if (free_kb >= 0) {
			avail = free_kb + (cached > 0 ? cached : 0) +
				(buffers > 0 ? buffers : 0);
		}
	}
	if (total <= 0 || avail < 0) {
		return -EINVAL;
	}
	if (avail > total) {
		avail = total;
	}
	*available_kib = cap((double)avail);
	*used_pct = 100.0 * (double)(total - avail) / (double)total;
	return 0;
}

int vitals_parse_statm(const char *text, long page_size, double *rss_kib)
{
	unsigned long long size, resident;

	if (sscanf(text, "%llu %llu", &size, &resident) != 2 || page_size <= 0) {
		return -EINVAL;
	}
	*rss_kib = cap((double)resident * (double)page_size / 1024.0);
	return 0;
}

int vitals_parse_thermal(const char *text, double *celsius)
{
	char *end;
	long long milli = strtoll(text, &end, 10);

	if (end == text || milli < -100000 || milli > 300000) {
		return -EINVAL;
	}
	*celsius = (double)milli / 1000.0;
	return 0;
}

/* Reads a small file under @p root. @return its length, or -1. */
static int read_small(const char *root, const char *path, char *buf,
		      size_t len)
{
	char full[PATH_MAX];
	FILE *f;
	size_t n;

	if (snprintf(full, sizeof(full), "%s%s", root, path) >=
	    (int)sizeof(full)) {
		return -1;
	}
	f = fopen(full, "re");
	if (f == NULL) {
		return -1;
	}
	n = fread(buf, 1, len - 1, f);
	fclose(f);
	buf[n] = '\0';
	return (int)n;
}

void vitals_read(struct vitals *v, const char *root, const char *disk_path)
{
	static char text[4096];
	struct statvfs vfs;

	memset(v, 0, sizeof(*v));
	if (read_small(root, "/proc/uptime", text, sizeof(text)) > 0) {
		v->have_uptime = vitals_parse_uptime(text, &v->uptime_h) == 0;
	}
	if (read_small(root, "/proc/loadavg", text, sizeof(text)) > 0) {
		v->have_load = vitals_parse_loadavg(text, &v->load_1m) == 0;
	}
	if (read_small(root, "/proc/meminfo", text, sizeof(text)) > 0) {
		v->have_memory = vitals_parse_meminfo(text, &v->mem_available_kib,
						      &v->mem_used_pct) == 0;
	}
	if (read_small(root, "/proc/self/statm", text, sizeof(text)) > 0) {
		v->have_rss = vitals_parse_statm(text, sysconf(_SC_PAGESIZE),
						 &v->rss_kib) == 0;
	}
	if (read_small(root, "/sys/class/thermal/thermal_zone0/temp", text,
		       sizeof(text)) > 0) {
		v->have_temp = vitals_parse_thermal(text, &v->temp_c) == 0;
	}
#if defined(__APPLE__)
	/* macOS has no /proc: the load and the uptime from the kernel. */
	if (root[0] == '\0') {
		double load[1];
		struct timeval boot;
		size_t size = sizeof(boot);
		int mib[2] = { CTL_KERN, KERN_BOOTTIME };

		if (getloadavg(load, 1) == 1) {
			v->load_1m = load[0];
			v->have_load = true;
		}
		if (sysctl(mib, 2, &boot, &size, NULL, 0) == 0 && boot.tv_sec > 0) {
			v->uptime_h = (double)(time(NULL) - boot.tv_sec) / 3600.0;
			v->have_uptime = true;
		}
	}
#endif
	if (disk_path != NULL && statvfs(disk_path, &vfs) == 0 &&
	    vfs.f_blocks > 0) {
		double frsize = (double)vfs.f_frsize;
		double total = (double)vfs.f_blocks * frsize;
		double used = (double)(vfs.f_blocks - vfs.f_bfree) * frsize;
		/* As df: used against what non-root users could have. */
		double usable = used + (double)vfs.f_bavail * frsize;

		v->disk_free_mib = cap((double)vfs.f_bavail * frsize /
				       (1024.0 * 1024.0));
		v->disk_used_pct = usable > 0 ? 100.0 * used / usable : 0;
		v->have_disk = total > 0;
	}
}

static size_t add(struct tedge_measurement_value *out, size_t n, size_t cap_n,
		  bool have, const char *series, const char *unit, double value)
{
	if (have && n < cap_n) {
		out[n] = (struct tedge_measurement_value){
			.series = series, .value = value, .unit = unit
		};
		n++;
	}
	return n;
}

size_t vitals_device_values(const struct vitals *v,
			    struct tedge_measurement_value *out, size_t cap_n)
{
	size_t n = 0;

	n = add(out, n, cap_n, v->have_uptime, "uptime_h", "h", v->uptime_h);
	n = add(out, n, cap_n, v->have_load, "load_1m", NULL, v->load_1m);
	n = add(out, n, cap_n, v->have_memory, "memory_available_kib", "KiB",
		v->mem_available_kib);
	n = add(out, n, cap_n, v->have_memory, "memory_used_pct", "%",
		v->mem_used_pct);
	n = add(out, n, cap_n, v->have_rss, "agent_rss_kib", "KiB", v->rss_kib);
	n = add(out, n, cap_n, v->have_temp, "temperature_c", "C", v->temp_c);
	return n;
}

size_t vitals_disk_values(const struct vitals *v,
			  struct tedge_measurement_value *out, size_t cap_n)
{
	size_t n = 0;

	n = add(out, n, cap_n, v->have_disk, "free_mib", "MiB",
		v->disk_free_mib);
	n = add(out, n, cap_n, v->have_disk, "used_pct", "%", v->disk_used_pct);
	return n;
}

void vitals_publish(const char *disk_path)
{
	struct tedge_measurement_value values[8];
	struct vitals v;
	size_t n;

	vitals_read(&v, "", disk_path);
	n = vitals_device_values(&v, values, 8);
	if (n > 0) {
		(void)tedge_publish_measurement("device", values, n, 0);
	}
	n = vitals_disk_values(&v, values, 8);
	if (n > 0) {
		(void)tedge_publish_measurement("disk", values, n, 0);
	}
}
