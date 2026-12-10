/* SPDX-License-Identifier: Apache-2.0 */

/* The tests' one assertion, as the POSIX port's tests have it. */

#ifndef TEST_CHECK_H_
#define TEST_CHECK_H_

#include <stdio.h>

static int failures;

#define CHECK(cond)                                                            \
	do {                                                                   \
		if (!(cond)) {                                                 \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__,     \
				#cond);                                        \
			failures++;                                            \
		}                                                              \
	} while (0)

#define CHECK_DONE(name)                                                       \
	do {                                                                   \
		if (failures == 0) {                                           \
			printf("%s: all checks passed\n", name);               \
		}                                                              \
		return failures == 0 ? 0 : 1;                                  \
	} while (0)

#endif /* TEST_CHECK_H_ */
