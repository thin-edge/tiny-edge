/* SPDX-License-Identifier: Apache-2.0 */

/* The device's vitals, from /proc, /sys, and statvfs(), sent as two
 * measurements: "device" and "disk". The series names carry their unit,
 * since the client sends values without one. Values are in KiB, MiB, and
 * hours so that they stay below the 21,474,836 the client can format on a
 * target with a 32-bit long. */

#ifndef AGENT_VITALS_H_
#define AGENT_VITALS_H_

#include <tedge/tedge.h>

#include <stdbool.h>
#include <stddef.h>

struct vitals {
	bool have_uptime, have_load, have_memory, have_rss, have_temp,
		have_disk;
	double uptime_h;
	double load_1m;
	double mem_available_kib;
	double mem_used_pct;
	double rss_kib;
	double temp_c;
	double disk_free_mib;
	double disk_used_pct;
};

/* Parsers of the files' text, pure. @return 0, or -EINVAL. */
int vitals_parse_uptime(const char *text, double *hours);
int vitals_parse_loadavg(const char *text, double *load_1m);
int vitals_parse_meminfo(const char *text, double *available_kib,
			 double *used_pct);
int vitals_parse_statm(const char *text, long page_size, double *rss_kib);
int vitals_parse_thermal(const char *text, double *celsius);

/* Reads every source under @p root ("" for the system's own /proc and
 * /sys), and the file system of @p disk_path. What cannot be read is left
 * out. */
void vitals_read(struct vitals *v, const char *root, const char *disk_path);

/* The values of each measurement, into @p out. @return how many. */
size_t vitals_device_values(const struct vitals *v,
			    struct tedge_measurement_value *out, size_t cap);
size_t vitals_disk_values(const struct vitals *v,
			  struct tedge_measurement_value *out, size_t cap);

/* Reads and sends both measurements. */
void vitals_publish(const char *disk_path);

#endif /* AGENT_VITALS_H_ */
