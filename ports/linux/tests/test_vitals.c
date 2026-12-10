/* SPDX-License-Identifier: Apache-2.0
 *
 * The vitals: parsing /proc and /sys from fixtures, and both measurements
 * fitting the core's 224-byte buffer with the largest values.
 */

#include "check.h"
#include "line.h"
#include "vitals.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[] = "/tmp/tedge-vitals-XXXXXX";

static void put(const char *rel, const char *text)
{
	char path[PATH_MAX + 64], cmd[PATH_MAX + 128];
	FILE *f;

	snprintf(path, sizeof(path), "%s%s", root, rel);
	snprintf(cmd, sizeof(cmd), "mkdir -p \"$(dirname %s)\"", path);
	if (system(cmd) != 0) {
		fprintf(stderr, "%s: failed\n", cmd);
	}
	f = fopen(path, "w");
	fputs(text, f);
	fclose(f);
}

static void parsers(void)
{
	double a, b;

	CHECK(vitals_parse_uptime("7200.50 1234.00\n", &a) == 0);
	CHECK(fabs(a - 2.000139) < 0.0001);
	CHECK(vitals_parse_uptime("x", &a) != 0);
	CHECK(vitals_parse_loadavg("0.42 0.30 0.10 1/123 4567\n", &a) == 0);
	CHECK(a == 0.42);
	CHECK(vitals_parse_meminfo("MemTotal:        1000 kB\n"
				   "MemFree:          100 kB\n"
				   "MemAvailable:     250 kB\n",
				   &a, &b) == 0);
	CHECK(a == 250 && b == 75);
	/* Before Linux 3.14: free plus cache. */
	CHECK(vitals_parse_meminfo("MemTotal: 1000 kB\nMemFree: 100 kB\n"
				   "Buffers: 50 kB\nCached: 150 kB\n",
				   &a, &b) == 0);
	CHECK(a == 300 && b == 70);
	CHECK(vitals_parse_meminfo("nothing\n", &a, &b) != 0);
	CHECK(vitals_parse_statm("1000 256 10 1 0 100 0\n", 4096, &a) == 0);
	CHECK(a == 1024);
	CHECK(vitals_parse_thermal("45678\n", &a) == 0 && a == 45.678);
	CHECK(vitals_parse_thermal("x\n", &a) != 0);
}

static void from_fixtures(void)
{
	struct tedge_measurement_value values[8];
	struct vitals v;

	put("/proc/uptime", "3600.00 100.00\n");
	put("/proc/loadavg", "1.50 1.00 0.50 2/100 999\n");
	put("/proc/meminfo", "MemTotal: 2048 kB\nMemAvailable: 1024 kB\n");
	put("/proc/self/statm", "500 100 0 0 0 0 0\n");
	vitals_read(&v, root, root);
	CHECK(v.have_uptime && v.uptime_h == 1.0);
	CHECK(v.have_load && v.load_1m == 1.5);
	CHECK(v.have_memory && v.mem_available_kib == 1024 &&
	      v.mem_used_pct == 50);
	CHECK(v.have_rss && v.rss_kib > 0);
	CHECK(!v.have_temp); /* no thermal zone: left out */
	CHECK(v.have_disk && v.disk_used_pct >= 0 && v.disk_used_pct <= 100);
	CHECK(vitals_device_values(&v, values, 8) == 5);
	CHECK(strcmp(values[0].series, "uptime_h") == 0);
	CHECK(vitals_disk_values(&v, values, 8) == 2);

	put("/sys/class/thermal/thermal_zone0/temp", "52000\n");
	vitals_read(&v, root, "/nonexistent");
	CHECK(v.have_temp && v.temp_c == 52);
	CHECK(!v.have_disk);
	CHECK(vitals_device_values(&v, values, 8) == 6);
	CHECK(vitals_disk_values(&v, values, 8) == 0);
}

/* The largest values, measured as the core will build them. */
static void fits(void)
{
	struct tedge_measurement_value values[8];
	struct line_msg m;
	struct vitals v = {
		.have_uptime = true, .have_load = true, .have_memory = true,
		.have_rss = true, .have_temp = true, .have_disk = true,
		.uptime_h = 20999999.99, .load_1m = 9999.99,
		.mem_available_kib = 20999999.99, .mem_used_pct = -100,
		.rss_kib = 20999999.99, .temp_c = -273.15,
		.disk_free_mib = 20999999.99, .disk_used_pct = 100,
	};
	size_t n;

	memset(&m, 0, sizeof(m));
	n = vitals_device_values(&v, values, 8);
	for (size_t i = 0; i < n; i++) {
		snprintf(m.values[i].series, sizeof(m.values[i].series), "%s",
			 values[i].series);
		m.values[i].value = values[i].value;
		/* Below what a 32-bit long can format. */
		CHECK(fabs(values[i].value) < 21474836.0);
	}
	m.nvalues = n;
	CHECK(line_measurement_json_len(&m) <= LINE_MEASUREMENT_JSON_MAX);

	n = vitals_disk_values(&v, values, 8);
	for (size_t i = 0; i < n; i++) {
		snprintf(m.values[i].series, sizeof(m.values[i].series), "%s",
			 values[i].series);
		m.values[i].value = values[i].value;
	}
	m.nvalues = n;
	CHECK(line_measurement_json_len(&m) <= LINE_MEASUREMENT_JSON_MAX);

	/* The parsers cap what they report. */
	{
		double h;

		CHECK(vitals_parse_uptime("1e12 0\n", &h) == 0);
		CHECK(h < 21474836.0);
	}
}

int main(void)
{
	char cmd[PATH_MAX + 16];

	if (mkdtemp(root) == NULL) {
		perror("mkdtemp");
		return 1;
	}
	parsers();
	from_fixtures();
	fits();
	snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
	if (system(cmd) != 0) {
		fprintf(stderr, "%s: failed\n", cmd);
	}
	CHECK_DONE("vitals");
}
