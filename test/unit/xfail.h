/* Precise expected failures for unit tests of known bugs.
 *
 * A case records where it failed with FAIL_AT. expect_failure() accepts only
 * the recorded stage and return code; a different failure or a pass (the
 * bug got fixed: drop the expectation) fails the test. */

#ifndef OTEZIP_TEST_XFAIL_H
#define OTEZIP_TEST_XFAIL_H

#include <stdio.h>
#include <string.h>

static const char *xfail_stage;
static int xfail_rc;

#define FAIL_AT(stage, rc) (xfail_stage = (stage), xfail_rc = (rc))

/* Call before each case. */
static inline void xfail_reset(void) {
	xfail_stage = "unrecorded";
	xfail_rc = 0;
}

static inline int expect_pass(const char *name, int failed) {
	if (failed) {
		printf ("FAIL  %s: %s returned %d\n", name, xfail_stage, xfail_rc);
		return 1;
	}
	return 0;
}

static inline int expect_failure(const char *name, int failed, const char *stage, int rc, const char *bug) {
	if (!failed) {
		printf ("XPASS %s: %s looks fixed, remove its expected failure\n", name, bug);
		return 1;
	}
	if (strcmp (xfail_stage, stage) || xfail_rc != rc) {
		printf ("FAIL  %s: expected %s to return %d (%s), got %s returning %d\n",
			name, stage, rc, bug, xfail_stage, xfail_rc);
		return 1;
	}
	printf ("XFAIL %s: %s returned %d (%s)\n", name, stage, rc, bug);
	return 0;
}

#endif
