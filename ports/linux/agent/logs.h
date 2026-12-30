/* SPDX-License-Identifier: Apache-2.0 */

/* Log types from the configuration: the end of a file, or of a command's
 * output (log.<type> = /path, log.<type> = !command). */

#ifndef AGENT_LOGS_H_
#define AGENT_LOGS_H_

#include <tedge/tedge.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Seconds a measured range is kept for the sending pass. */
#define LOGS_SNAPSHOT_S 60
/* Seconds a log command may run. */
#define LOGS_COMMAND_TIMEOUT_S 30
/* Bytes of a line that searchText is looked for in. */
#define LOGS_SEARCH_SPAN 8192

struct log_source {
	const char *type;
	const char *source;   /* the file, or the command */
	bool command;
	const char *state_dir; /* where a command's output is kept */
	size_t limit;         /* the most bytes one upload may hold */

	/* The range the measuring pass chose, for the sending pass. */
	struct {
		bool valid;
		dev_t dev;
		ino_t ino;
		off_t start, end;
		char search[64];
		uint32_t max_lines;
		int64_t at_ms;
	} snap;
};

/* The range of @p fd (a regular file of @p size bytes) to send: the newest
 * lines that match @p req and fit in @p limit, starting at the beginning
 * of a line. Pure but for reads of @p fd. @return 0, or a negative errno. */
int logs_tail_range(int fd, off_t size, const struct tedge_log_request *req,
		    size_t limit, off_t *start, off_t *end);

/* Writes the lines of [@p start, @p end) of @p fd that match @p req.
 * @return 0, or what @p write returned. */
int logs_tail_write(int fd, off_t start, off_t end,
		    const struct tedge_log_request *req, tedge_write_fn write,
		    void *ctx);

/* The reader registered for a log type (tedge_log_reader_t); @p user_data
 * is its struct log_source. */
int logs_reader(const struct tedge_log_request *req, tedge_write_fn write,
		void *ctx, void *user_data);

/* Checks a configured file at start: a warning when it is missing, false
 * (and an error) when it is there but not a regular file. */
bool logs_check_path(const char *path, char *why, size_t len);

#endif /* AGENT_LOGS_H_ */
