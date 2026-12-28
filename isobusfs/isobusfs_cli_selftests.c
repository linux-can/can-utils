// SPDX-License-Identifier: LGPL-2.0-only
// SPDX-FileCopyrightText: 2023 Oleksij Rempel <linux@rempel-privat.de>

#include <errno.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>
#include <time.h>

#include "isobusfs_cli.h"
#include "isobusfs_cmn.h"
#include "isobusfs_cmn_fa.h"

size_t current_test;
bool test_running;
struct timespec test_start_time;

struct isobusfs_cli_test_case {
	int (*test_func)(struct isobusfs_priv *priv, bool *complete);
	const char *test_description;
};

static int isobusfs_cli_test_connect(struct isobusfs_priv *priv, bool *complete)
{
	struct timespec current_time;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_start_time = current_time;
		priv->state = ISOBUSFS_CLI_STATE_CONNECTING;
		/* fall through */
	case ISOBUSFS_CLI_STATE_CONNECTING:
		if (priv->fs_is_active) {
			*complete = true;
			break;
		}

		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__, priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

test_fail:
	/* without server all other tests make no sense */
	priv->run_selftest = false;
	*complete = true;

	return ret;
}

static int isobusfs_cli_test_property_req(struct isobusfs_priv *priv, bool *complete)
{
	struct timespec current_time;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_start_time = current_time;

		ret = isobusfs_cli_property_req(priv);
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_WAIT_FS_PROPERTIES:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_GET_FS_PROPERTIES_DONE:
		/*
		 * ISO/DIS 11783-13:2021 B.5 defines versions 0 to 4, 255 only
		 * for a client, and B.6 at least 2 simultaneously open files.
		 */
		if (priv->fs_version > 4 || priv->fs_max_open_files < 2) {
			pr_err("FS properties: version %u, max open files %u",
			       priv->fs_version, priv->fs_max_open_files);
			ret = -EINVAL;
			goto test_fail;
		}

		*complete = true;
		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__, priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

test_fail:
	*complete = true;

	return ret;
}

struct isobusfs_cli_test_vs_path {
	const char *path_name;
	enum isobusfs_error error_code;
	/* volume name of a response without error */
	const char *volume_name;
};

static struct isobusfs_cli_test_vs_path test_vs_patterns[] = {
	{ "\\\\vol1", ISOBUSFS_ERR_SUCCESS, "\\\\vol1" },
	{ "\\\\vol1\\dir1\\dir2", ISOBUSFS_ERR_SUCCESS, "\\\\vol1" },
	{ "\\\\vol9", ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND, NULL },
};

size_t current_vs_pattern_test;

static int isobusfs_cli_test_volume_status_req(struct isobusfs_priv *priv, bool *complete)
{
	struct isobusfs_cli_test_vs_path *tp =
		&test_vs_patterns[current_vs_pattern_test];
	struct timespec current_time;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_start_time = current_time;
		pr_info("Start pattern test: %s", tp->path_name);
		ret = isobusfs_cli_volume_status_req(priv, 0,
						     strlen(tp->path_name),
						     tp->path_name);
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_WAIT_VOLUME_STATUS:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_VOLUME_STATUS_DONE:
		/* no file is open and no client reported the volume in use */
		if (priv->error_code != tp->error_code ||
		    (tp->volume_name &&
		     (priv->vol_status != ISOBUSFS_VOL_STATUS_PRESENT ||
		      priv->vol_name_len != strlen(tp->volume_name) ||
		      strcmp(priv->vol_name, tp->volume_name)))) {
			pr_err("volume status of %s: error code %d, status %u, name %s, name length %u",
			       tp->path_name, priv->error_code,
			       priv->vol_status, priv->vol_name,
			       priv->vol_name_len);
			ret = -EINVAL;
			goto test_fail;
		}

		current_vs_pattern_test++;
		if (current_vs_pattern_test >= ARRAY_SIZE(test_vs_patterns))
			*complete = true;
		else
			priv->state = ISOBUSFS_CLI_STATE_SELFTEST;
		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__, priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

test_fail:
	*complete = true;

	return ret;
}

static int isobusfs_cli_test_current_dir_req(struct isobusfs_priv *priv,
					     bool *complete)
{
	struct timespec current_time;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_start_time = current_time;

		ret = isobusfs_cli_get_current_dir_req(priv);
		if (ret)
			goto test_fail;
		break;
	case ISOBUSFS_CLI_STATE_WAIT_CURRENT_DIR:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_GET_CURRENT_DIR_FAIL:
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_GET_CURRENT_DIR_DONE:
		*complete = true;
		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__, priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

test_fail:
	*complete = true;

	return ret;
}

struct isobusfs_cli_test_dir_path {
	const char *dir_name;
	bool expect_pass;
	/* current directory the server reports after the change, or NULL */
	const char *current_dir;
	/* error code of a change that fails, not checked if 0 */
	enum isobusfs_error error_code;
	/*
	 * The path syntax does not have this path: the server may refuse
	 * it, and current_dir is checked only if it does not.
	 */
	bool may_fail;
};

/*
 * MCMC0000 in a current_dir below is the manufacturer-specific directory of
 * the client, see isobusfs_cli_test_mfs_path(). Only a client whose NAME
 * has a code other than 0 tells it from a server that ignores the NAME and
 * uses code 0, see isobusfs_create_test_dirs.sh.
 */
static struct isobusfs_cli_test_dir_path test_dir_patterns[] = {
	/* expected result \\vol1\dir1\ */
	{ "\\\\vol1\\dir1", true },
	/* expected result \\vol1\dir1\dir2\ */
	{ "\\\\vol1\\dir1\\dir2", true },
	/* expected result \\vol1\dir1\dir2\dir3\dir4\ */
	{ ".\\dir3\\dir4", true },
	/* expected result \\vol1\dir1\dir2\dir3\dir5\ */
	{ "..\\dir5", true },
	/* expected result \\vol1\ */
	{ "..\\..\\..\\..\\..\\..\\vol1", true },
	/* expected result \\vol1\MCMC0000\ */
	{ "~\\", true, "\\\\vol1\\MCMC0000\\" },
	/* expected result \\vol1\MCMC0000\msd_dir1\msd_dir2\ */
	{ "~\\msd_dir1\\msd_dir2\\", true,
	  "\\\\vol1\\MCMC0000\\msd_dir1\\msd_dir2\\" },
	/* expected result \\vol1\MCMC0000\ */
	{ "\\\\vol1\\~\\", true, "\\\\vol1\\MCMC0000\\" },
	/* expected result \\vol1\MCMC0000\msd_dir1\msd_dir2\ */
	{ "\\\\vol1\\~\\msd_dir1\\msd_dir2", true },
	/* expected result \\vol1\MCMC0000\msd_dir1\msd_dir2\~\ */
	{ ".\\~\\", true,
	  "\\\\vol1\\MCMC0000\\msd_dir1\\msd_dir2\\~\\" },
	/* expected result \\vol1\MCMC0000\msd_dir1\msd_dir2\~\~tilde_dir\ */
	{ "~tilde_dir\\", true,
	  "\\\\vol1\\MCMC0000\\msd_dir1\\msd_dir2\\~\\~tilde_dir\\" },
	/* expected result \\vol1\dir1\~\ */
	{ "\\\\vol1\\dir1\\~", true },
	/* a volume named "~", which does not exist */
	{ "\\\\~\\", false, NULL, ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND },
	/* expected result: should fail */
	{ "\\\\\\\\\\\\\\\\", false },
	/* Set back to dir1 for other test. Expected result \\vol1\dir1\ */
	{ "\\\\vol1\\dir1", true },

	/* Initialize server path to root: Expected initial state: root */
	{ "\\\\vol1\\dir1", true }, /* Set server path to \\vol1\dir1\ */

	/* Test absolute paths: Expected state: \\vol1\dir1\ */
	{ "\\\\vol1\\dir1\\dir2", true }, /* Changes to \\vol1\dir1\dir2\ */
	{ "\\\\vol1\\dir1", true }, /* Changes back to \\vol1\dir1\ */

	/* Test relative path .\ : Expected state: \\vol1\dir1\ */
	{ ".\\dir2\\dir3\\dir4", true }, /* Changes to \\vol1\dir1\dir2\dir3\dir4\ */
	{ "..\\dir5", true }, /* Changes to \\vol1\dir1\dir2\dir3\dir5\ */
	{ "..\\..\\..\\..\\..\\..\\vol1", true }, /* Changes to \\vol1\ */
	{ ".\\dir1\\dir2", true }, /* Changes back to \\vol1\dir1\dir2 */

	/* Test relative path ..\ : Expected state: \\vol1\dir1\dir2\ */
	{ "..\\", true }, /* Changes to \\vol1\dir1\ */
	{ ".\\dir2", true }, /* Changes back to \\vol1\dir1\dir2\ */
	{ "..\\", true }, /* Changes to \\vol1\dir1\ */

	/* Test navigating up and down: Expected state: \\vol1\dir1\ */
	{ "..\\..\\..\\..\\..\\..\\vol1", true }, /* Changes to \\vol1\ */

	/* prepare for tilde tests */
	{ "\\\\vol1\\", true }, /* Set server path to \\vol1\ */
	/* Tilde used correctly at the beginning of a path */
	/* Replace with the manufacturer-specific directory on the current
	 * volume
	 */
	{ "~\\", true, "\\\\vol1\\MCMC0000\\" },
	/* Tilde used correctly after a volume name */
	/* Replace ~ with the manufacturer-specific directory on vol1 */
	{ "\\\\vol1\\~\\", true, "\\\\vol1\\MCMC0000\\" },

	/* Tilde used in non-root locations, treated as a regular directory */
	{ "\\\\vol1\\dir1\\~", true }, /* Treated as a regular directory named
					* '~' under \\vol1\dir1\
					*/
	{ ".\\~\\", true }, /* Treated as a regular directory named '~' in the
			     * current directory: \\vol1\dir1\~\~\
			     */

	/* Tilde used with a specific manufacturer directory at the root */
	{ "~\\msd_dir1\\msd_dir2", true }, /* Replace ~ and append rest of the
					    * path on the current volume
					    */
	{ "\\\\vol1\\~\\msd_dir1\\msd_dir2", true },
					/* Replace ~ and append rest of the
					 * path on vol1
					 */
	{ ".\\~\\", true }, /* Treated as a regular directory named '~' in the
			     * current directory:
			     * \\vol1\MCMC0000\msd_dir1\msd_dir2\~\
			     */
	{ "~tilde_dir", true }, /* Treated as a regular directory named
				 * '~tilde_dir' in the current directory:
				 * \\vol1\MCMC0000\msd_dir1\msd_dir2\~\
				 * ~tilde_dir\
				 */
	/* A single "\" starts at the root of the current volume. In the
	 * root, "~" is a plain directory name.
	 */
	{ "\\~\\", true, "\\\\vol1\\~\\" },
	{ "\\dir1\\dir2\\", true, "\\\\vol1\\dir1\\dir2\\" },
	{ "\\", true, "\\\\vol1\\" },
	/* a volume named "~", which does not exist */
	{ "\\\\~\\", false, NULL, ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND },
	/* volume names that only begin like "vol1" or extend it */
	{ "\\\\vol\\", false, NULL, ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND },
	{ "\\\\vol11\\", false, NULL, ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND },
	/* a directory that does not exist */
	{ "\\no_such_dir\\", false, NULL, ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND },

	/* Test invalid or ambiguous paths: Expected state: \\vol1\ */
	{ "\\\\\\\\\\\\\\\\", false }, /* Invalid path, should fail */

	/*
	 * The path syntax has no two backslashes in a row inside a path. A
	 * server may refuse them; one that accepts them must not keep the
	 * empty name, also not before "..". No "\" is added at the end, and
	 * ".." at the root of a volume goes to "\\".
	 */
	{ "\\\\vol1\\\\dir1", true, "\\\\vol1\\dir1", .may_fail = true },
	{ "\\\\vol1\\dir1\\\\..\\dir1", true, "\\\\vol1\\dir1",
	  .may_fail = true },
	{ "\\\\vol1\\\\..\\vol1", true, "\\\\vol1", .may_fail = true },
	{ "\\\\vol1\\dir1\\\\", true, "\\\\vol1\\dir1\\", .may_fail = true },
	{ "~\\\\msd_dir1", true, "\\\\vol1\\MCMC0000\\msd_dir1",
	  .may_fail = true },

	/* Set back to dir1 for other tests: Expected state: \\vol1\dir1 */
	{ "\\\\vol1\\dir1", true }, /* Ensure server path is set to \\vol1\dir1 */
};

/*
 * @path with its "MCMC0000" replaced by the manufacturer-specific directory
 * of the client: "MCMC" and the manufacturer code from its NAME (5.5), 0 for
 * a client without a NAME. The code is byte 4 of the NAME and the top
 * 3 bits of byte 3 (ISO 11783-5), taken here without the server's code so
 * that the test checks it. "MCMC0001" is replaced by the directory of
 * another code: 0, or 1 for code 0, as isobusfs_create_test_dirs.sh
 * makes it.
 */
static const char *isobusfs_cli_test_mfs_path(struct isobusfs_priv *priv,
					      const char *path)
{
	static char mfs_path[ISOBUSFS_MAX_PATH_NAME_LENGTH];
	uint64_t name = priv->sockname.can_addr.j1939.name;
	uint8_t byte3 = name >> 16, byte4 = name >> 24;
	unsigned int code = (byte4 << 3) | (byte3 >> 5);
	const char *mcmc = strstr(path, "MCMC0000");

	if (!mcmc) {
		mcmc = strstr(path, "MCMC0001");
		if (!mcmc)
			return path;
		code = code ? 0 : 1;
	}

	snprintf(mfs_path, sizeof(mfs_path), "%.*sMCMC%04u%s",
		 (int)(mcmc - path), path, code, mcmc + strlen("MCMC0000"));

	return mfs_path;
}

size_t current_dir_pattern_test;

/*
 * In this selftest run, the server accepted a may_fail row of test 5 with
 * an empty name before ".." and dropped the empty name.
 */
static bool test_empty_name_dropped;

static int isobusfs_cli_test_ccd_req(struct isobusfs_priv *priv, bool *complete)
{
	size_t num_patterns = ARRAY_SIZE(test_dir_patterns);
	struct isobusfs_cli_test_dir_path *tp =
		&test_dir_patterns[current_dir_pattern_test];
	struct timespec current_time;
	const char *expected;
	bool fail = false;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		if (!current_dir_pattern_test &&
		    !priv->sockname.can_addr.j1939.name)
			pr_warn("client without a NAME: test 5 cannot tell \"~\" from a server that ignores the NAME");
		test_start_time = current_time;
		pr_info("Start pattern test: %s", tp->dir_name);
		ret = isobusfs_cli_ccd_req(priv, tp->dir_name,
					   strlen(tp->dir_name));
		if (ret)
			goto test_fail;
		break;
	case ISOBUSFS_CLI_STATE_WAIT_CCD_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_CCD_FAIL:
		fail = true;
		/* fallthrough */
	case ISOBUSFS_CLI_STATE_CCD_DONE:
		if (tp->expect_pass && fail && !tp->may_fail) {
			pr_err("pattern test failed: %s", tp->dir_name);
			ret = -EINVAL;
			goto test_fail;
		} else if (!tp->expect_pass && !fail) {
			pr_err("pattern test failed: %s", tp->dir_name);
			ret = -EINVAL;
			goto test_fail;
		} else if (fail && tp->error_code &&
			   priv->error_code != tp->error_code) {
			pr_err("%s: error code %d, expected %d", tp->dir_name,
			       priv->error_code, tp->error_code);
			ret = -EINVAL;
			goto test_fail;
		}

		if (tp->current_dir && !fail) {
			test_start_time = current_time;
			ret = isobusfs_cli_get_current_dir_req(priv);
			if (ret)
				goto test_fail;
			break;
		}
		goto next_pattern;
	case ISOBUSFS_CLI_STATE_WAIT_CURRENT_DIR:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_GET_CURRENT_DIR_FAIL:
		pr_err("no current directory after %s", tp->dir_name);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_GET_CURRENT_DIR_DONE:
		expected = isobusfs_cli_test_mfs_path(priv, tp->current_dir);
		if (strcmp(priv->current_dir, expected)) {
			pr_err("current directory after %s: %s, expected %s",
			       tp->dir_name, priv->current_dir, expected);
			ret = -EINVAL;
			goto test_fail;
		}
		if (tp->may_fail && strstr(tp->dir_name, "\\\\.."))
			test_empty_name_dropped = true;
next_pattern:
		current_dir_pattern_test++;

		if (current_dir_pattern_test >= num_patterns) {
			*complete = true;
			break;
		}

		priv->state = ISOBUSFS_CLI_STATE_SELFTEST;
		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__, priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

test_fail:
	*complete = true;
	return ret;
}

/*
 * B.15 bits 7 to 5 of the test volume: case-sensitive from FS version 3 on,
 * not removable (isobusfs_create_test_dirs.sh), long filenames. A server
 * started with --removable-volume fails tests 6 and 9.
 */
static uint8_t isobusfs_cli_test_volume_attr(struct isobusfs_priv *priv)
{
	uint8_t attributes = ISOBUSFS_ATTR_NOT_REMOVABLE |
			     ISOBUSFS_ATTR_LONG_FILENAME;

	if (priv->fs_version >= 3)
		attributes |= ISOBUSFS_ATTR_CASE_SENSITIVE;

	return attributes;
}

#define ISOBUSFS_CLI_TEST_VOLUME_ATTR_MASK \
	(ISOBUSFS_ATTR_CASE_SENSITIVE | ISOBUSFS_ATTR_NOT_REMOVABLE | \
	 ISOBUSFS_ATTR_LONG_FILENAME)

struct isobusfs_cli_test_of_path {
	const char *path_name;
	uint8_t flags;
	bool expect_pass;
	/* error code of the response when expect_pass is false */
	uint8_t error_code;
	/* the opened handle is a directory, B.15 bit 4 */
	bool is_dir;
	/*
	 * The path syntax does not have this path: the server may refuse
	 * it, with any error code, unless it accepted one before ".." in
	 * test 5.
	 */
	bool may_fail;
	/* expect_pass is false: refused with any error code */
	bool any_error;
};

static struct isobusfs_cli_test_of_path test_of_patterns[] = {
	/* a directory opened as a file */
	{ "\\\\vol1\\dir1\\dir2", 0, false, ISOBUSFS_ERR_INVALID_ACCESS },
	{ "\\\\vol1\\dir1\\dir2\\", ISOBUSFS_FA_OPEN_DIR, true, 0, true },
	/* "\\name" opens the volume, the volume list cannot be listed yet */
	{ "\\\\vol1", ISOBUSFS_FA_OPEN_DIR, true, 0, true },
	/* a search pattern has no '/' and no control character (A.2.2.1) */
	{ "\\\\vol1\\dir1\\a/b", ISOBUSFS_FA_OPEN_DIR, false,
	  ISOBUSFS_ERR_INVALID_SRC_NAME },
	{ "\\\\vol1\\dir1\\a\x01" "b", ISOBUSFS_FA_OPEN_DIR, false,
	  ISOBUSFS_ERR_INVALID_SRC_NAME },
	{ "\\\\vol1\\dir1\\dir2\\file0", 0, true },
	/* a single "\" starts at the root of the current volume */
	{ "\\dir1\\dir2\\file0", 0, true },
	/* refused, or opened without the empty name before ".." */
	{ "\\\\vol1\\\\..\\vol1\\dir1\\dir2\\file0", 0, true,
	  .may_fail = true },
	/*
	 * Must not open dir1 of vol1 through vol2, which lies inside vol1.
	 * Any error code: a server may refuse the empty name.
	 */
	{ "\\\\vol2\\\\..\\dir1\\dir2\\file0", 0, false,
	  .any_error = true },
	/* "~" is the manufacturer-specific directory of the client */
	{ "~\\msd_dir1\\", ISOBUSFS_FA_OPEN_DIR, true, 0, true },
	/* the own one by name, MCMC0000 is replaced by the client's code */
	{ "\\\\vol1\\MCMC0000\\msd_dir1\\", ISOBUSFS_FA_OPEN_DIR, true, 0, true },
	/*
	 * Code 9999 cannot be a client's (11 bits), so MCMC9999 is always
	 * another manufacturer's directory (5.5), in any case.
	 */
	{ "\\\\vol1\\MCMC9999\\file0", 0, false, ISOBUSFS_ERR_ACCESS_DENIED },
	{ "\\\\vol1\\MCMC9999", 0, false, ISOBUSFS_ERR_ACCESS_DENIED },
	/* also a missing file: Open File answers it as an existing one */
	{ "\\\\vol1\\MCMC9999\\no_such_file", 0, false,
	  ISOBUSFS_ERR_ACCESS_DENIED },
	{ "\\MCMC9999\\file0", 0, false, ISOBUSFS_ERR_ACCESS_DENIED },
	{ "\\\\vol1\\mcmc9999\\file0", 0, false, ISOBUSFS_ERR_ACCESS_DENIED },
	{ "\\\\vol1\\MCMC9999.\\file0", 0, false, ISOBUSFS_ERR_ACCESS_DENIED },
	{ "\\\\vol1\\MCMC9999..\\file0", 0, false, ISOBUSFS_ERR_ACCESS_DENIED },
	/* also for write access; without truncation, as the file is kept */
	{ "\\\\vol1\\MCMC9999\\file0", ISOBUSFS_FA_OPEN_FILE_WO, false,
	  ISOBUSFS_ERR_ACCESS_DENIED },
	{ "\\\\vol1\\MCMC9999\\file0",
	  ISOBUSFS_FA_OPEN_FILE_WR | ISOBUSFS_FA_OPEN_APPEND, false,
	  ISOBUSFS_ERR_ACCESS_DENIED },
	{ "\\\\vol1\\dir1\\..\\MCMC9999\\", ISOBUSFS_FA_OPEN_DIR, false,
	  ISOBUSFS_ERR_ACCESS_DENIED },
	/* at the root of vol2, which lies inside vol1 */
	{ "\\\\vol2\\MCMC9999\\file0", 0, false, ISOBUSFS_ERR_ACCESS_DENIED },
	{ "\\\\vol1\\vol2\\MCMC9999\\file0", 0, false,
	  ISOBUSFS_ERR_ACCESS_DENIED },
	/* MCMC0001 becomes the directory of code 0, or 1 for code 0 */
	{ "\\\\vol1\\MCMC0001\\file0", 0, false, ISOBUSFS_ERR_ACCESS_DENIED },
	/* with an empty name, it may be refused with another error code */
	{ "\\\\vol1\\\\MCMC9999\\file0", 0, false, ISOBUSFS_ERR_ACCESS_DENIED,
	  .may_fail = true },
	{ "\\\\vol1\\\\.\\MCMC9999\\file0", 0, false,
	  ISOBUSFS_ERR_ACCESS_DENIED, .may_fail = true },
	{ "\\\\vol1\\dir1\\\\..\\MCMC9999\\file0", 0, false,
	  ISOBUSFS_ERR_ACCESS_DENIED, .may_fail = true },
	/* not "MCMC" and four digits at the root: plain directories */
	{ "\\\\vol1\\MCMC99999\\file0", 0, true },
	{ "\\\\vol1\\MCMC999\\file0", 0, true },
	{ "\\\\vol1\\MCMCabcd\\file0", 0, true },
	{ "\\\\vol1\\MCMC9999.x\\file0", 0, true },
	{ "\\\\vol1\\MCMD9999\\file0", 0, true },
	{ "\\\\vol1\\dir1\\MCMC9999\\file0", 0, true },
	/* not below the root of vol2, only next to it */
	{ "\\\\vol1\\vol2MCMC9999\\file0", 0, true },
	{ "\\\\vol1\\dir1\\dir2\\no_such_file", 0, false,
	  ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND },
};

size_t current_of_pattern_test;
/* handle opened by the current row and not closed yet */
static uint8_t test_of_handle = ISOBUSFS_FILE_HANDLE_ERROR;

static int isobusfs_cli_test_of_req(struct isobusfs_priv *priv, bool *complete)
{
	size_t num_patterns = ARRAY_SIZE(test_of_patterns);
	struct isobusfs_cli_test_of_path *tp =
		&test_of_patterns[current_of_pattern_test];
	bool may_fail = tp->may_fail && !test_empty_name_dropped;
	struct timespec current_time;
	const char *path;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_start_time = current_time;
		path = isobusfs_cli_test_mfs_path(priv, tp->path_name);
		pr_info("Start pattern test: %s", path);
		ret = isobusfs_cli_fa_of_req(priv, path, strlen(path), tp->flags);
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_WAIT_OF_RESP:
	case ISOBUSFS_CLI_STATE_WAIT_VOLUME_STATUS:
	case ISOBUSFS_CLI_STATE_WAIT_CF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_OF_FAIL:
		if (tp->expect_pass && !may_fail) {
			pr_err("pattern test failed: %s", tp->path_name);
			ret = -EINVAL;
			goto test_fail;
		}

		if (!may_fail && !tp->any_error &&
		    priv->error_code != tp->error_code) {
			pr_err("pattern test failed: %s: error code %d, expected %d",
			       tp->path_name, priv->error_code, tp->error_code);
			ret = -EINVAL;
			goto test_fail;
		}

		if (priv->handle != ISOBUSFS_FILE_HANDLE_ERROR) {
			pr_err("pattern test failed: %s: handle %d, expected %d",
			       tp->path_name, priv->handle,
			       ISOBUSFS_FILE_HANDLE_ERROR);
			ret = -EINVAL;
			goto test_fail;
		}

		/* C.1.7: nothing is open, so the volume is "Present" */
		ret = isobusfs_cli_volume_status_req(priv, 0, strlen("\\\\vol1"),
						     "\\\\vol1");
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_OF_DONE:
		test_of_handle = priv->handle;

		if (!tp->expect_pass) {
			pr_err("pattern test failed: %s", tp->path_name);
			ret = -EINVAL;
			goto test_fail;
		}

		if (!!(priv->attributes & ISOBUSFS_ATTR_DIRECTORY) != tp->is_dir ||
		    (priv->attributes & ISOBUSFS_CLI_TEST_VOLUME_ATTR_MASK) !=
		    isobusfs_cli_test_volume_attr(priv)) {
			pr_err("pattern test failed: %s: attributes 0x%02x",
			       tp->path_name, priv->attributes);
			ret = -EINVAL;
			goto test_fail;
		}

		if (priv->handle == ISOBUSFS_FILE_HANDLE_ERROR) {
			priv->state = ISOBUSFS_CLI_STATE_TEST_DONE;
			break;
		}

		/* C.1.7: the volume is "In use" while the handle is open */
		ret = isobusfs_cli_volume_status_req(priv, 0, strlen("\\\\vol1"),
						     "\\\\vol1");
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_VOLUME_STATUS_DONE: {
		/* "In use" after an open, "Present" after a close or failed open */
		uint8_t status = test_of_handle != ISOBUSFS_FILE_HANDLE_ERROR ?
			ISOBUSFS_VOL_STATUS_IN_USE : ISOBUSFS_VOL_STATUS_PRESENT;

		if (priv->error_code || priv->vol_status != status) {
			pr_err("pattern test failed: %s: volume status %u, error code %d, expected status %u",
			       tp->path_name, priv->vol_status,
			       priv->error_code, status);
			ret = -EINVAL;
			goto test_fail;
		}

		if (test_of_handle != ISOBUSFS_FILE_HANDLE_ERROR)
			isobusfs_cli_fa_cf_req(priv, test_of_handle);
		else
			priv->state = ISOBUSFS_CLI_STATE_TEST_DONE;

		break;
	}
	case ISOBUSFS_CLI_STATE_CF_FAIL:
		test_of_handle = ISOBUSFS_FILE_HANDLE_ERROR;
		pr_err("failed to close file: %s", tp->path_name);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_CF_DONE:
		/* C.1.7: after the close, the volume is "Present" again */
		test_of_handle = ISOBUSFS_FILE_HANDLE_ERROR;
		ret = isobusfs_cli_volume_status_req(priv, 0, strlen("\\\\vol1"),
						     "\\\\vol1");
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_TEST_DONE:
		current_of_pattern_test++;

		if (current_of_pattern_test >= num_patterns)
			*complete = true;
		else
			priv->state = ISOBUSFS_CLI_STATE_SELFTEST;

		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__, priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

test_fail:
	/* do not leave the handle open on the server */
	if (test_of_handle != ISOBUSFS_FILE_HANDLE_ERROR) {
		isobusfs_cli_fa_cf_req(priv, test_of_handle);
		test_of_handle = ISOBUSFS_FILE_HANDLE_ERROR;
	}
	*complete = true;
	return ret;
}

/*
 * vol2 of the selftest lies inside vol1, so one file is open through both
 * volumes. C.1.7: each volume is "In use" while a file is open through it;
 * the server counts the volume a file was opened through. The server gives
 * each volume its own handle; the test only requires that both volumes
 * report "In use".
 */
enum isobusfs_cli_test_two_vol_op {
	TEST_TWO_VOL_OPEN,
	TEST_TWO_VOL_OPEN_MISSING,
	TEST_TWO_VOL_CLOSE,
	TEST_TWO_VOL_READ,
	TEST_TWO_VOL_STATUS,
};

#define TWO_VOL_NO_SLOT		-1

struct isobusfs_cli_test_two_vol_step {
	enum isobusfs_cli_test_two_vol_op op;
	/* the file to open, or the volume to ask for */
	const char *name;
	/* index into test_two_vol_handles[] to store or close */
	unsigned int slot;
	/* open: a slot with another file, whose handle must differ */
	int differs_from;
	/* close: a slot whose handle may equal this one; then no close */
	int shares_with;
	/* the expected volume status */
	uint8_t status;
};

#define TWO_VOL_OPEN(n, s, d) \
	{ .op = TEST_TWO_VOL_OPEN, .name = (n), .slot = (s), .differs_from = (d), \
	  .shares_with = TWO_VOL_NO_SLOT }
#define TWO_VOL_OPEN_MISSING(n, s) \
	{ .op = TEST_TWO_VOL_OPEN_MISSING, .name = (n), .slot = (s), \
	  .differs_from = TWO_VOL_NO_SLOT, .shares_with = TWO_VOL_NO_SLOT }
#define TWO_VOL_CLOSE(s, sh) \
	{ .op = TEST_TWO_VOL_CLOSE, .slot = (s), .differs_from = TWO_VOL_NO_SLOT, \
	  .shares_with = (sh) }
#define TWO_VOL_READ(s) \
	{ .op = TEST_TWO_VOL_READ, .slot = (s), \
	  .differs_from = TWO_VOL_NO_SLOT, .shares_with = TWO_VOL_NO_SLOT }
#define TWO_VOL_STATUS(n, st) \
	{ .op = TEST_TWO_VOL_STATUS, .name = (n), .differs_from = TWO_VOL_NO_SLOT, \
	  .shares_with = TWO_VOL_NO_SLOT, .status = (st) }

static const struct isobusfs_cli_test_two_vol_step test_two_vol_steps[] = {
	TWO_VOL_OPEN("\\\\vol1\\vol2\\file0", 0, TWO_VOL_NO_SLOT),
	TWO_VOL_OPEN("\\\\vol2\\file0", 1, TWO_VOL_NO_SLOT),
	TWO_VOL_STATUS("\\\\vol1", ISOBUSFS_VOL_STATUS_IN_USE),
	TWO_VOL_STATUS("\\\\vol2", ISOBUSFS_VOL_STATUS_IN_USE),
	/* a failed open leaves the volume of the open handles alone */
	TWO_VOL_OPEN_MISSING("\\\\vol2\\no_such_file", 2),
	TWO_VOL_STATUS("\\\\vol1", ISOBUSFS_VOL_STATUS_IN_USE),
	/* another file on vol1 gets its own handle */
	TWO_VOL_OPEN("\\\\vol1\\dir1\\dir2\\file0", 2, 0),
	TWO_VOL_CLOSE(2, TWO_VOL_NO_SLOT),
	/*
	 * The same file through the same volume may get the same handle. The
	 * server then counts one open for the client, so it is closed once.
	 */
	TWO_VOL_OPEN("\\\\vol1\\vol2\\file0", 3, TWO_VOL_NO_SLOT),
	TWO_VOL_CLOSE(3, 0),
	TWO_VOL_STATUS("\\\\vol1", ISOBUSFS_VOL_STATUS_IN_USE),
	TWO_VOL_CLOSE(1, TWO_VOL_NO_SLOT),
	/* slot 0 still reads the file after the other closes */
	TWO_VOL_READ(0),
	TWO_VOL_STATUS("\\\\vol2", ISOBUSFS_VOL_STATUS_PRESENT),
	TWO_VOL_STATUS("\\\\vol1", ISOBUSFS_VOL_STATUS_IN_USE),
	TWO_VOL_CLOSE(0, TWO_VOL_NO_SLOT),
	TWO_VOL_STATUS("\\\\vol1", ISOBUSFS_VOL_STATUS_PRESENT),
};

/* the content of file0, from isobusfs_create_test_dirs.sh */
#define TWO_VOL_FILE0		"hello"

static size_t test_two_vol_step;
static uint8_t test_two_vol_handles[4];

static int
isobusfs_cli_test_two_vol_send(struct isobusfs_priv *priv,
			       const struct isobusfs_cli_test_two_vol_step *step)
{
	switch (step->op) {
	case TEST_TWO_VOL_OPEN:
	case TEST_TWO_VOL_OPEN_MISSING:
		return isobusfs_cli_fa_of_req(priv, step->name,
					      strlen(step->name),
					      ISOBUSFS_FA_OPEN_FILE_RO);
	case TEST_TWO_VOL_CLOSE:
		return isobusfs_cli_fa_cf_req(priv,
					      test_two_vol_handles[step->slot]);
	case TEST_TWO_VOL_READ:
		return isobusfs_cli_fa_rf_req(priv,
					      test_two_vol_handles[step->slot],
					      strlen(TWO_VOL_FILE0));
	case TEST_TWO_VOL_STATUS:
		return isobusfs_cli_volume_status_req(priv, 0,
						      strlen(step->name),
						      step->name);
	}

	return -EINVAL;
}

static int isobusfs_cli_test_two_vol(struct isobusfs_priv *priv,
				     bool *complete)
{
	const struct isobusfs_cli_test_two_vol_step *step =
		&test_two_vol_steps[test_two_vol_step];
	struct timespec current_time;
	unsigned int i, j;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_two_vol_step = 0;
		for (i = 0; i < ARRAY_SIZE(test_two_vol_handles); i++)
			test_two_vol_handles[i] = ISOBUSFS_FILE_HANDLE_ERROR;
		step = &test_two_vol_steps[0];
		goto send;
	case ISOBUSFS_CLI_STATE_WAIT_OF_RESP:
	case ISOBUSFS_CLI_STATE_WAIT_VOLUME_STATUS:
	case ISOBUSFS_CLI_STATE_WAIT_CF_RESP:
	case ISOBUSFS_CLI_STATE_WAIT_RF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		return 0;
	case ISOBUSFS_CLI_STATE_RF_DONE: {
		bool data_ok = priv->read_data_len == strlen(TWO_VOL_FILE0) &&
			!memcmp(priv->read_data, TWO_VOL_FILE0,
				priv->read_data_len);

		free(priv->read_data);
		priv->read_data = NULL;
		if (!data_ok) {
			pr_err("two volumes test failed: wrong data through slot %u",
			       step->slot);
			ret = -EINVAL;
			goto test_fail;
		}
		break;
	}
	case ISOBUSFS_CLI_STATE_RF_FAIL:
		pr_err("two volumes test failed: read through slot %u, error code %d",
		       step->slot, priv->error_code);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_OF_DONE:
		test_two_vol_handles[step->slot] = priv->handle;
		if (step->op == TEST_TWO_VOL_OPEN_MISSING) {
			pr_err("two volumes test failed: %s: opened", step->name);
			ret = -EINVAL;
			goto test_fail;
		}
		if (priv->handle == ISOBUSFS_FILE_HANDLE_ERROR) {
			pr_err("two volumes test failed: %s: no handle",
			       step->name);
			ret = -EINVAL;
			goto test_fail;
		}
		if (step->differs_from != TWO_VOL_NO_SLOT &&
		    priv->handle == test_two_vol_handles[step->differs_from]) {
			pr_err("two volumes test failed: %s: handle %u of another file",
			       step->name, priv->handle);
			ret = -EINVAL;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_OF_FAIL:
		if (step->op == TEST_TWO_VOL_OPEN_MISSING &&
		    priv->error_code == ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND)
			break;
		pr_err("two volumes test failed: %s: error code %d",
		       step->name, priv->error_code);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_CF_DONE:
		test_two_vol_handles[step->slot] = ISOBUSFS_FILE_HANDLE_ERROR;
		break;
	case ISOBUSFS_CLI_STATE_CF_FAIL:
		test_two_vol_handles[step->slot] = ISOBUSFS_FILE_HANDLE_ERROR;
		pr_err("two volumes test failed: close of handle slot %u",
		       step->slot);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_VOLUME_STATUS_DONE:
		if (priv->error_code || priv->vol_status != step->status) {
			pr_err("two volumes test failed: step %zu, %s: volume status %u, error code %d, expected status %u",
			       test_two_vol_step, step->name, priv->vol_status,
			       priv->error_code, step->status);
			ret = -EINVAL;
			goto test_fail;
		}
		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__, priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	for (;;) {
		test_two_vol_step++;
		if (test_two_vol_step >= ARRAY_SIZE(test_two_vol_steps)) {
			*complete = true;
			return 0;
		}
		step = &test_two_vol_steps[test_two_vol_step];
		if (step->op != TEST_TWO_VOL_CLOSE ||
		    step->shares_with == TWO_VOL_NO_SLOT ||
		    test_two_vol_handles[step->slot] !=
		    test_two_vol_handles[step->shares_with])
			break;
		/* the open reused the handle of the other slot: no close */
		test_two_vol_handles[step->slot] = ISOBUSFS_FILE_HANDLE_ERROR;
	}

send:
	test_start_time = current_time;
	ret = isobusfs_cli_test_two_vol_send(priv, step);
	if (ret)
		goto test_fail;

	return 0;

test_fail:
	/* do not leave a handle open on the server, and close each once */
	for (i = 0; i < ARRAY_SIZE(test_two_vol_handles); i++) {
		if (test_two_vol_handles[i] == ISOBUSFS_FILE_HANDLE_ERROR)
			continue;

		isobusfs_cli_fa_cf_req(priv, test_two_vol_handles[i]);
		for (j = i + 1; j < ARRAY_SIZE(test_two_vol_handles); j++) {
			if (test_two_vol_handles[j] == test_two_vol_handles[i])
				test_two_vol_handles[j] =
					ISOBUSFS_FILE_HANDLE_ERROR;
		}
		test_two_vol_handles[i] = ISOBUSFS_FILE_HANDLE_ERROR;
	}
	*complete = true;
	return ret;
}

static uint32_t isobusfs_cli_calculate_sum(uint8_t *data, size_t size,
					   uint32_t offset);

struct isobusfs_cli_test_sf_path {
	const char *path_name;
	uint8_t flags;
	uint8_t position_mode;
	int32_t offset;
	/* file pointer after the seek, also after a failed one */
	uint32_t position;
	/* bytes read at that position and compared with the file */
	uint32_t read_size;
	bool expect_pass;
	/* error code of the response when expect_pass is false */
	uint8_t error_code;
	/* if not 0, file pointer set with SEEK_SET before the seek under test */
	uint32_t start;
};

static struct isobusfs_cli_test_sf_path test_sf_patterns[] = {
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, ISOBUSFS_FA_SEEK_SET, 0, 0, 4, true },
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, ISOBUSFS_FA_SEEK_SET, 10, 10, 4, true },
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, ISOBUSFS_FA_SEEK_END, -4, 1020, 4, true },
	/* a position outside the file, with the file pointer at 0 */
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, ISOBUSFS_FA_SEEK_SET, -1, 0, 4, false,
	  ISOBUSFS_ERR_INVALID_REQUESTED_LENGHT },
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, ISOBUSFS_FA_SEEK_CUR, -1, 0, 4, false,
	  ISOBUSFS_ERR_INVALID_REQUESTED_LENGHT },
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, ISOBUSFS_FA_SEEK_END, 1, 0, 4, false,
	  ISOBUSFS_ERR_INVALID_REQUESTED_LENGHT },
	/* SEEK_CUR from file pointer 10 */
	{ .path_name = "\\\\vol1\\dir1\\dir2\\file1k", .start = 10,
	  .position_mode = ISOBUSFS_FA_SEEK_CUR, .offset = 4,
	  .position = 14, .read_size = 4, .expect_pass = true },
	{ .path_name = "\\\\vol1\\dir1\\dir2\\file1k", .start = 10,
	  .position_mode = ISOBUSFS_FA_SEEK_CUR, .offset = -11,
	  .position = 10, .read_size = 4, .expect_pass = false,
	  .error_code = ISOBUSFS_ERR_INVALID_REQUESTED_LENGHT },
};

size_t current_sf_pattern_test;
/* the seek to tp->start is sent, its response not yet handled */
static bool sf_start_pending;

static int isobusfs_cli_test_sf_req(struct isobusfs_priv *priv, bool *complete)
{
	size_t num_patterns = ARRAY_SIZE(test_sf_patterns);
	struct isobusfs_cli_test_sf_path *tp =
		&test_sf_patterns[current_sf_pattern_test];
	struct timespec current_time;
	bool data_ok;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_start_time = current_time;
		sf_start_pending = false;
		pr_info("Start pattern test: %s", tp->path_name);
		ret = isobusfs_cli_fa_of_req(priv, tp->path_name,
					     strlen(tp->path_name), tp->flags);
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_WAIT_OF_RESP:
	case ISOBUSFS_CLI_STATE_WAIT_CF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_WAIT_SF_RESP:
	case ISOBUSFS_CLI_STATE_WAIT_RF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto close_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_OF_FAIL:
		/* expect_pass is about the seek, the open must succeed */
		pr_err("pattern test failed: cannot open %s", tp->path_name);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_OF_DONE:
		if (tp->start) {
			sf_start_pending = true;
			ret = isobusfs_cli_fa_sf_req(priv, priv->handle,
						     ISOBUSFS_FA_SEEK_SET,
						     tp->start);
		} else {
			ret = isobusfs_cli_fa_sf_req(priv, priv->handle,
						     tp->position_mode,
						     tp->offset);
		}
		if (ret)
			goto close_fail;
		break;
	case ISOBUSFS_CLI_STATE_SF_FAIL:
		if (tp->expect_pass || sf_start_pending) {
			pr_err("pattern test failed: %s: error code %d",
			       tp->path_name, priv->error_code);
			ret = -EINVAL;
			goto close_fail;
		}

		if (priv->error_code != tp->error_code) {
			pr_err("pattern test failed: %s: error code %d, expected %d",
			       tp->path_name, priv->error_code, tp->error_code);
			ret = -EINVAL;
			goto close_fail;
		}

		/*
		 * The file pointer must not move on a failed seek
		 * (ISO/DIS 11783-13:2021 C.3.4.1), the read checks it.
		 */
		ret = isobusfs_cli_fa_rf_req(priv, priv->handle, tp->read_size);
		if (ret)
			goto close_fail;
		break;
	case ISOBUSFS_CLI_STATE_SF_DONE:
		if (sf_start_pending) {
			sf_start_pending = false;
			if (priv->read_offset != tp->start) {
				pr_err("pattern test failed: %s: position %u, expected %u",
				       tp->path_name, priv->read_offset,
				       tp->start);
				ret = -EINVAL;
				goto close_fail;
			}

			ret = isobusfs_cli_fa_sf_req(priv, priv->handle,
						     tp->position_mode,
						     tp->offset);
			if (ret)
				goto close_fail;
			break;
		}

		if (!tp->expect_pass) {
			pr_err("pattern test failed: %s: seek did not fail",
			       tp->path_name);
			ret = -EINVAL;
			goto close_fail;
		}

		if (priv->read_offset != tp->position) {
			pr_err("pattern test failed: %s: position %u, expected %u",
			       tp->path_name, priv->read_offset, tp->position);
			ret = -EINVAL;
			goto close_fail;
		}

		ret = isobusfs_cli_fa_rf_req(priv, priv->handle, tp->read_size);
		if (ret)
			goto close_fail;
		break;
	case ISOBUSFS_CLI_STATE_RF_FAIL:
		pr_err("pattern test failed: %s: read failed, error code %d",
		       tp->path_name, priv->error_code);
		ret = -EINVAL;
		goto close_fail;
	case ISOBUSFS_CLI_STATE_RF_DONE:
		/* the data must be the file content at tp->position */
		data_ok = priv->read_data_len == tp->read_size &&
			  isobusfs_cli_calculate_sum(priv->read_data,
						     priv->read_data_len,
						     tp->position) ==
			  isobusfs_cli_calculate_sum(NULL, priv->read_data_len,
						     tp->position);
		free(priv->read_data);
		priv->read_data = NULL;

		if (!data_ok) {
			pr_err("pattern test failed: %s: wrong data at position %u",
			       tp->path_name, tp->position);
			ret = -EINVAL;
			goto close_fail;
		}

		/* fall through */
	case ISOBUSFS_CLI_STATE_TEST_CLEANUP:
		if (priv->handle != ISOBUSFS_FILE_HANDLE_ERROR)
			isobusfs_cli_fa_cf_req(priv, priv->handle);
		else
			priv->state = ISOBUSFS_CLI_STATE_TEST_DONE;

		break;
	case ISOBUSFS_CLI_STATE_CF_FAIL:
		pr_err("failed to close file: %s", tp->path_name);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_CF_DONE:
	case ISOBUSFS_CLI_STATE_TEST_DONE:
		current_sf_pattern_test++;

		if (current_sf_pattern_test >= num_patterns)
			*complete = true;
		else
			priv->state = ISOBUSFS_CLI_STATE_SELFTEST;
		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__, priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

close_fail:
	/* do not leave the file open on the server */
	isobusfs_cli_fa_cf_req(priv, priv->handle);
test_fail:
	*complete = true;
	return ret;
}

struct isobusfs_cli_test_rf_path {
	const char *path_name;
	uint8_t flags;
	uint32_t offset;
	uint32_t read_size;
	uint32_t expected_size;
	bool expect_pass;
};

static struct isobusfs_cli_test_rf_path test_rf_patterns[] = {
	/* expected result \\vol1\dir1\dir2\ */
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, 0, 0, 0, true },
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, 0, 1, 1, true },
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, 1, 1, 1, true },
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, 2, 1, 1, true },
	{ "\\\\vol1\\dir1\\dir2\\file1k", 0, 3, 1, 1, true },
	{ "\\\\vol1\\dir1\\dir2\\file1m", 0, 0, 8, 8, true },
	{ "\\\\vol1\\dir1\\dir2\\file1m", 0, 0, 8 * 100, 8 * 100, true },
	{ "\\\\vol1\\dir1\\dir2\\file1m", 0, 100, 8 * 100, 8 * 100, true },
	{ "\\\\vol1\\dir1\\dir2\\file1m", 0, 0, ISOBUSFS_MAX_DATA_LENGH, ISOBUSFS_MAX_DATA_LENGH, true },
	{ "\\\\vol1\\dir1\\dir2\\file1m", 0, 0, (ISOBUSFS_MAX_DATA_LENGH & ~3) + 16, (ISOBUSFS_MAX_DATA_LENGH & ~3) + 16, true },
	{ "\\\\vol1\\dir1\\dir2\\file1m", 0, 0, ISOBUSFS_MAX_DATA_LENGH + 1, ISOBUSFS_MAX_DATA_LENGH + 1, true },
	{ "\\\\vol1\\dir1\\dir2\\file1m", 0, 0, UINT32_MAX, 1024 * 1024, true },
};

size_t current_rf_pattern_test;

static uint32_t isobusfs_cli_calculate_sum(uint8_t *data, size_t size,
					   uint32_t offset)
{
	const uint8_t xor_pattern[] = {0xde, 0xad, 0xbe, 0xef};
	uint32_t actual_sum = 0;
	uint32_t current_value = 0;
	uint8_t byte_offset = 0;
	size_t idx;

	byte_offset = offset % 4;

	for (idx = 0; idx < size; idx++) {
		uint8_t byte;

		if (data) {
			byte = data[idx] ^ xor_pattern[byte_offset];
			current_value |= (byte << ((3 - byte_offset) * 8));
		} else {
			uint32_t value_at_offset;

			/* if no data is provided, generate the data based on
			 * offset
			 */

			value_at_offset = (offset + idx) / 4;
			byte_offset = (offset + idx) % 4;
			byte = (value_at_offset >> ((3 - byte_offset) * 8)) & 0xff;
			current_value |= (byte << ((3 - byte_offset) * 8));
		}

		if (byte_offset == 3) {
			actual_sum += current_value;
			current_value = 0;
		}

		byte_offset = (byte_offset + 1) % 4;

		/* if this is the last byte in the buffer but it's not aligned,
		 * add the partial uint32_t to the sum
		 */
		if (idx == size - 1 && byte_offset != 0)
			actual_sum += current_value;
	}

	return actual_sum;
}

static int isobusfs_cli_test_rf_req(struct isobusfs_priv *priv, bool *complete)
{
	size_t num_patterns = ARRAY_SIZE(test_rf_patterns);
	struct isobusfs_cli_test_rf_path *tp =
		&test_rf_patterns[current_rf_pattern_test];
	/* the last Read File Request, repeated once after a timeout */
	static uint16_t rf_count;
	static bool rf_repeated;
	uint32_t actual_sum, expected_sum;
	struct timespec current_time;
	int64_t remaining_size;
	ssize_t read_size;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_start_time = current_time;
		pr_info("Start read test. Path: %s, size: %d, offset: %d, flags: %x",
			tp->path_name, tp->read_size, tp->offset, tp->flags);
		ret = isobusfs_cli_fa_of_req(priv, tp->path_name,
					     strlen(tp->path_name), tp->flags);
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_WAIT_OF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_OF_FAIL:
		if (tp->expect_pass) {
			pr_err("pattern test failed: %s", tp->path_name);
			ret = -EINVAL;
			goto test_fail;
		}

		priv->state = ISOBUSFS_CLI_STATE_TEST_DONE;
		break;
	case ISOBUSFS_CLI_STATE_OF_DONE:
		if (!tp->expect_pass) {
			pr_err("pattern test failed: %s", tp->path_name);
			ret = -EINVAL;
			goto close_fail;
		}

		ret = isobusfs_cli_fa_sf_req(priv, priv->handle,
					     ISOBUSFS_FA_SEEK_SET, tp->offset);
		if (ret)
			goto close_fail;
		break;
	case ISOBUSFS_CLI_STATE_SF_FAIL:
		if (tp->expect_pass) {
			pr_err("pattern test failed: %s", tp->path_name);
			ret = -EINVAL;
			goto close_fail;
		}

		priv->state = ISOBUSFS_CLI_STATE_TEST_DONE;
		break;
	case ISOBUSFS_CLI_STATE_SF_DONE:
		if (!tp->expect_pass) {
			pr_err("pattern test failed: %s", tp->path_name);
			ret = -EINVAL;
			goto close_fail;
		}

		if (priv->read_offset != tp->offset) {
			pr_err("Not expected read offset: %s", tp->path_name);
			ret = -EINVAL;
			goto close_fail;
		}

		if (tp->read_size > 0xffff)
			read_size = 0xffff;
		else
			read_size = tp->read_size;

		ret = isobusfs_cli_fa_rf_req(priv, priv->handle,
			   read_size);
		if (ret)
			goto close_fail;
		test_start_time = current_time;
		rf_count = read_size;
		rf_repeated = false;
		break;
	case ISOBUSFS_CLI_STATE_WAIT_SF_RESP:
	case ISOBUSFS_CLI_STATE_WAIT_RF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec < 5)
			break;

		if (priv->state == ISOBUSFS_CLI_STATE_WAIT_RF_RESP &&
		    !rf_repeated) {
			pr_warn("no Read File Response, repeating the request");
			ret = isobusfs_cli_fa_rf_req_repeat(priv, priv->handle,
							    rf_count);
			if (ret)
				goto close_fail;
			test_start_time = current_time;
			rf_repeated = true;
			break;
		}

		ret = -ETIMEDOUT;
		goto close_fail;
	case ISOBUSFS_CLI_STATE_RF_FAIL:
		if (tp->expect_pass) {
			pr_err("pattern test failed: %s", tp->path_name);
			ret = -EINVAL;
			goto close_fail;
		}

		priv->state = ISOBUSFS_CLI_STATE_TEST_CLEANUP;
		break;
	case ISOBUSFS_CLI_STATE_RF_DONE:
		if (!tp->expect_pass) {
			pr_err("pattern test failed: %s", tp->path_name);
			ret = -EINVAL;
			goto close_fail;
		}

		pr_info("read file size: %zu", priv->read_data_len);
		actual_sum = isobusfs_cli_calculate_sum(priv->read_data,
							priv->read_data_len,
							priv->read_offset);
		expected_sum = isobusfs_cli_calculate_sum(NULL,
							  priv->read_data_len,
							  priv->read_offset);
		if (actual_sum != expected_sum) {
			pr_err("pattern test failed: incorrect sum in %s. Sum got: %d, expected: %d",
			       tp->path_name, actual_sum, expected_sum);
			isobusfs_cmn_dump_last_x_bytes(priv->read_data,
						       priv->read_data_len, 16);

			ret = -EINVAL;
			goto close_fail;
		} else {
			pr_info("pattern test passed: %s. Sum got: %d, expected: %d",
				tp->path_name, actual_sum, expected_sum);
			isobusfs_cmn_dump_last_x_bytes(priv->read_data,
						       priv->read_data_len, 16);
		}

		free(priv->read_data);
		priv->read_data = NULL;

		remaining_size = ((int64_t)tp->offset + tp->read_size) -
				((int64_t)priv->read_offset + priv->read_data_len);
		pr_debug("remaining_size: %lld, read_offset: %u, read_data_len: %zu, test read size: %u, test offset %u",
			 (long long)remaining_size, priv->read_offset, priv->read_data_len,
			 tp->read_size, tp->offset);
		if (remaining_size < 0) {
			pr_err("pattern test failed: %s. Read size is too big",
			       tp->path_name);
			ret = -EINVAL;
			goto close_fail;
		} else if (remaining_size == 0) {
			if (tp->read_size > tp->expected_size) {
				pr_err("read test failed: %s. Server returned more data than expected file size (%u > %u)",
				       tp->path_name, tp->read_size, tp->expected_size);
				ret = -EINVAL;
				goto close_fail;
			}
		} else if (remaining_size > 0 && priv->read_data_len != 0) {
			priv->read_offset += priv->read_data_len;

			if (remaining_size > 0xffff)
				read_size = 0xffff;
			else
				read_size = remaining_size;

			ret = isobusfs_cli_fa_rf_req(priv, priv->handle,
						     read_size);
			if (ret)
				goto close_fail;
			test_start_time = current_time;
			rf_count = read_size;
			rf_repeated = false;
			break;
		} else if (remaining_size > 0 && priv->read_data_len == 0) {
			if (tp->read_size > tp->expected_size &&
			    tp->read_size - remaining_size == tp->expected_size &&
			    priv->error_code == ISOBUSFS_ERR_END_OF_FILE) {
				/* this is acceptable case when read size
				 * is larger than actual file size
				 */
				pr_info("read test passed: %s. Reached end of file as expected.",
					tp->path_name);
			} else {
				pr_err("read test failed: %s. Server returned zero bytes, error code %d, but expected more data: %lld",
				       tp->path_name, priv->error_code,
				       (long long)remaining_size);
				ret = -EINVAL;
				goto close_fail;
			}
		}

		/* fall troth */
	case ISOBUSFS_CLI_STATE_TEST_CLEANUP:
		if (priv->handle != ISOBUSFS_FILE_HANDLE_ERROR) {
			isobusfs_cli_fa_cf_req(priv, priv->handle);
			test_start_time = current_time;
		} else {
			priv->state = ISOBUSFS_CLI_STATE_TEST_DONE;
		}

		break;
	case ISOBUSFS_CLI_STATE_WAIT_CF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_CF_FAIL:
		pr_err("failed to close file: %s", tp->path_name);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_CF_DONE:
	case ISOBUSFS_CLI_STATE_TEST_DONE:
		current_rf_pattern_test++;

		if (current_rf_pattern_test >= num_patterns)
			*complete = true;
		else
			priv->state = ISOBUSFS_CLI_STATE_SELFTEST;

		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__,
		       priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

close_fail:
	/* do not leave the file open on the server */
	isobusfs_cli_fa_cf_req(priv, priv->handle);
test_fail:
	*complete = true;
	return ret;
}

struct isobusfs_cli_test_dir_entry {
	const char *dir_name;
	/* NULL: the listing must be empty */
	const char *entry_name;
	/* attribute bits to compare, and the value they must have */
	uint8_t attr_mask;
	uint8_t attr_value;
	/* number of listed entries, 0 for not checked */
	uint16_t count;
	/* keep the handle open until the next row is done */
	bool keep_open;
};

/*
 * With the trailing backslash, the Read File Requests return the content of
 * the directory (ISO/DIS 11783-13:2021 C.3.3.2).
 */
static struct isobusfs_cli_test_dir_entry test_dir_entries[] = {
	{ "\\\\vol1\\dir1\\dir2\\", "file0", ISOBUSFS_ATTR_DIRECTORY, 0 },
	{ "\\\\vol1\\dir1\\dir2\\", "file1k", ISOBUSFS_ATTR_DIRECTORY, 0 },
	{ "\\\\vol1\\dir1\\dir2\\", "file1m", ISOBUSFS_ATTR_DIRECTORY, 0 },
	{ "\\\\vol1\\dir1\\dir2\\", "dir3", ISOBUSFS_ATTR_DIRECTORY,
	  ISOBUSFS_ATTR_DIRECTORY },
	/* a space and UTF-8 characters are valid in a name */
	{ "\\\\vol1\\dir1\\dir2\\", "with space", ISOBUSFS_ATTR_DIRECTORY, 0 },
	{ "\\\\vol1\\dir1\\dir2\\", "unicode_名字", ISOBUSFS_ATTR_DIRECTORY,
	  ISOBUSFS_ATTR_DIRECTORY },
	/* a name not ending in '\' is a search pattern (A.2.3.3) */
	{ "\\\\vol1\\dir1\\dir2", "dir2", ISOBUSFS_ATTR_DIRECTORY,
	  ISOBUSFS_ATTR_DIRECTORY, 1 },
	/* two patterns on one directory can be open at once */
	{ "\\\\vol1\\dir1\\dir2\\file?", "file0", ISOBUSFS_ATTR_DIRECTORY, 0, 1,
	  true },
	{ "\\\\vol1\\dir1\\dir2\\file*", "file1m", ISOBUSFS_ATTR_DIRECTORY, 0, 3 },
	{ "\\\\vol1\\dir1\\dir2\\file0*", "file0", ISOBUSFS_ATTR_DIRECTORY, 0, 1 },
	{ "\\\\vol1\\dir1\\dir2\\*1?", "file1k", ISOBUSFS_ATTR_DIRECTORY, 0, 2 },
	{ "\\\\vol1\\dir1\\dir2\\unicode_??", "unicode_名字",
	  ISOBUSFS_ATTR_DIRECTORY, ISOBUSFS_ATTR_DIRECTORY, 1 },
	{ "\\\\vol1\\dir1\\dir2\\*_??", "unicode_名字",
	  ISOBUSFS_ATTR_DIRECTORY, ISOBUSFS_ATTR_DIRECTORY, 1 },
	{ "\\\\vol1\\dir1\\dir2\\file9*", NULL },
	/* '?' is exactly one character, and the match is case-sensitive */
	{ "\\\\vol1\\dir1\\dir2\\file0?", NULL },
	{ "\\\\vol1\\dir1\\dir2\\FILE*", NULL },
	/* "." and ".." are not patterns, they are part of the path (A.2.3.1) */
	{ "\\\\vol1\\dir1\\dir2\\dir3\\..", "dir3", ISOBUSFS_ATTR_DIRECTORY,
	  ISOBUSFS_ATTR_DIRECTORY },
	{ "\\\\vol1\\dir1\\dir2\\.", "file0", ISOBUSFS_ATTR_DIRECTORY, 0 },
	/* a pattern in the manufacturer-specific directory */
	{ "~\\msd*", "msd_dir1", ISOBUSFS_ATTR_DIRECTORY,
	  ISOBUSFS_ATTR_DIRECTORY, 1 },
};

/* A.2.2.1: a name has no byte below 0x20, no 0x7F, '\', '*' or '?' */
static bool isobusfs_cli_test_is_bad_name(const char *name)
{
	const unsigned char *p;

	for (p = (const unsigned char *)name; *p; p++) {
		if (*p < 0x20 || *p == 0x7f)
			return true;
	}

	return strpbrk(name, "\\*?") != NULL;
}

size_t current_dir_entry_test;
/* Count of the last Read File Response on the directory */
static uint16_t test_rd_count;
/* handle of a keep_open row */
static uint8_t test_rd_kept = ISOBUSFS_FILE_HANDLE_ERROR;

/*
 * The Count of a Read File Response on a directory handle is a number of
 * directory entries, not of bytes, so keep all data of the response.
 */
static int isobusfs_cli_test_rd_res(struct isobusfs_priv *priv,
				    struct isobusfs_msg *msg, void *ctx,
				    int error)
{
	struct isobusfs_read_file_response *res;
	size_t len;

	if (priv->state != ISOBUSFS_CLI_STATE_WAIT_RF_RESP)
		return 0;

	if (error || msg->len < (ssize_t)sizeof(*res)) {
		priv->state = ISOBUSFS_CLI_STATE_RF_FAIL;
		return 0;
	}

	res = (struct isobusfs_read_file_response *)msg->buf;
	if (!isobusfs_cli_tan_is_valid(res->tan, priv)) {
		priv->state = ISOBUSFS_CLI_STATE_RF_FAIL;
		return 0;
	}

	if (res->error_code) {
		priv->error_code = res->error_code;
		priv->state = ISOBUSFS_CLI_STATE_RF_FAIL;
		return 0;
	}

	len = (size_t)msg->len - sizeof(*res);
	free(priv->read_data);
	priv->read_data = malloc(len ? len : 1);
	if (!priv->read_data) {
		priv->read_data_len = 0;
		priv->state = ISOBUSFS_CLI_STATE_RF_FAIL;
		return 0;
	}

	memcpy(priv->read_data, res->data, len);
	priv->read_data_len = len;
	test_rd_count = le16toh(res->count);
	priv->state = ISOBUSFS_CLI_STATE_RF_DONE;

	return 0;
}

static int isobusfs_cli_test_rd_req(struct isobusfs_priv *priv, bool *complete)
{
	size_t num_patterns = ARRAY_SIZE(test_dir_entries);
	struct isobusfs_cli_test_dir_entry *tp =
		&test_dir_entries[current_dir_entry_test];
	char name[ISOBUSFS_MAX_DIR_ENTRY_NAME_LENGTH + 1];
	uint16_t file_date, file_time;
	struct timespec current_time;
	uint8_t attributes;
	uint32_t file_size;
	uint16_t entries = 0;
	bool dot_entry = false;
	bool bad_name = false;
	bool bad_volume_attr = false;
	bool found = false;
	uint8_t found_attr = 0;
	size_t pos = 0, data_len;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_start_time = current_time;
		pr_info("Start directory test: %s, entry %s", tp->dir_name,
			tp->entry_name ? tp->entry_name : "(none)");
		ret = isobusfs_cli_fa_of_req(priv, tp->dir_name,
					     strlen(tp->dir_name),
					     ISOBUSFS_FA_OPEN_DIR);
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_WAIT_OF_RESP:
	case ISOBUSFS_CLI_STATE_WAIT_CF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_WAIT_RF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto close_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_OF_DONE:
		if (priv->handle == test_rd_kept) {
			pr_err("directory test failed: %s: handle %u is still open",
			       tp->dir_name, priv->handle);
			ret = -EINVAL;
			goto close_fail;
		}

		test_start_time = current_time;
		priv->error_code = 0;
		ret = isobusfs_cli_send_and_register_fa_rf_event(priv,
				priv->handle,
				ISOBUSFS_MAX_DATA_LENGH / ISOBUSFS_MIN_DIR_ENTRY_SIZE,
				isobusfs_cli_test_rd_res, NULL);
		if (ret)
			goto close_fail;

		break;
	case ISOBUSFS_CLI_STATE_RF_DONE:
		/*
		 * Count is a number of entries: all of them must parse, and
		 * they must fill the data.
		 */
		while (entries < test_rd_count &&
		       isobusfs_cli_extract_directory_entry(priv->read_data,
							    priv->read_data_len,
							    &pos, name,
							    &attributes,
							    &file_date,
							    &file_time,
							    &file_size)) {
			entries++;
			if (!strcmp(name, ".") || !strcmp(name, ".."))
				dot_entry = true;
			if (isobusfs_cli_test_is_bad_name(name))
				bad_name = true;
			if ((attributes & ISOBUSFS_CLI_TEST_VOLUME_ATTR_MASK) !=
			    isobusfs_cli_test_volume_attr(priv))
				bad_volume_attr = true;
			if (tp->entry_name && !strcmp(name, tp->entry_name)) {
				found = true;
				found_attr = attributes;
			}
		}

		data_len = priv->read_data_len;
		free(priv->read_data);
		priv->read_data = NULL;
		priv->read_data_len = 0;

		if (entries != test_rd_count || pos != data_len) {
			pr_err("directory test failed: %s: Count %u, but %u entries in %zu of %zu bytes",
			       tp->dir_name, test_rd_count, entries, pos,
			       data_len);
			ret = -EINVAL;
			goto close_fail;
		}

		/* A.2.3.1: "." and ".." are not reported in a listing */
		if (dot_entry) {
			pr_err("directory test failed: \".\" or \"..\" listed in %s",
			       tp->dir_name);
			ret = -EINVAL;
			goto close_fail;
		}

		if (bad_name) {
			pr_err("directory test failed: a name A.2.2.1 excludes listed in %s",
			       tp->dir_name);
			ret = -EINVAL;
			goto close_fail;
		}

		if (bad_volume_attr) {
			pr_err("directory test failed: an entry in %s with volume attributes other than 0x%02x",
			       tp->dir_name, isobusfs_cli_test_volume_attr(priv));
			ret = -EINVAL;
			goto close_fail;
		}

		if (tp->count && entries != tp->count) {
			pr_err("directory test failed: %u entries in %s, expected %u",
			       entries, tp->dir_name, tp->count);
			ret = -EINVAL;
			goto close_fail;
		}

		if (!tp->entry_name && entries) {
			pr_err("directory test failed: %u entries in %s, expected none",
			       entries, tp->dir_name);
			ret = -EINVAL;
			goto close_fail;
		}

		if (tp->entry_name && !found) {
			pr_err("directory test failed: no entry %s in %s",
			       tp->entry_name, tp->dir_name);
			ret = -EINVAL;
			goto close_fail;
		}

		if (found && (found_attr & tp->attr_mask) != tp->attr_value) {
			pr_err("directory test failed: %s in %s: attributes 0x%02x, expected 0x%02x under mask 0x%02x",
			       tp->entry_name, tp->dir_name, found_attr,
			       tp->attr_value, tp->attr_mask);
			ret = -EINVAL;
			goto close_fail;
		}

		if (tp->keep_open) {
			test_rd_kept = priv->handle;
			priv->state = ISOBUSFS_CLI_STATE_CF_DONE;
			break;
		}

		test_start_time = current_time;
		ret = isobusfs_cli_fa_cf_req(priv, priv->handle);
		if (ret)
			goto test_fail;

		break;
	case ISOBUSFS_CLI_STATE_RF_FAIL:
		/* an empty listing ends at once */
		if (!tp->entry_name &&
		    priv->error_code == ISOBUSFS_ERR_END_OF_FILE) {
			test_start_time = current_time;
			ret = isobusfs_cli_fa_cf_req(priv, priv->handle);
			if (ret)
				goto test_fail;

			break;
		}

		pr_err("directory test failed: %s: read failed, error code %d",
		       tp->dir_name, priv->error_code);
		ret = -EINVAL;
		goto close_fail;
	case ISOBUSFS_CLI_STATE_OF_FAIL:
	case ISOBUSFS_CLI_STATE_CF_FAIL:
		pr_err("directory test failed: %s, state %d, error code %d",
		       tp->dir_name, priv->state, priv->error_code);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_CF_DONE:
		if (!tp->keep_open && test_rd_kept != ISOBUSFS_FILE_HANDLE_ERROR) {
			uint8_t handle = test_rd_kept;

			test_rd_kept = ISOBUSFS_FILE_HANDLE_ERROR;
			test_start_time = current_time;
			ret = isobusfs_cli_fa_cf_req(priv, handle);
			if (ret)
				goto test_fail;

			break;
		}

		current_dir_entry_test++;

		if (current_dir_entry_test >= num_patterns)
			*complete = true;
		else
			priv->state = ISOBUSFS_CLI_STATE_SELFTEST;

		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__, priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

close_fail:
	/* do not leave the directory open on the server */
	isobusfs_cli_fa_cf_req(priv, priv->handle);
test_fail:
	if (test_rd_kept != ISOBUSFS_FILE_HANDLE_ERROR) {
		isobusfs_cli_fa_cf_req(priv, test_rd_kept);
		test_rd_kept = ISOBUSFS_FILE_HANDLE_ERROR;
	}
	*complete = true;
	return ret;
}

/*
 * ISO/DIS 11783-13:2021 5.3.2: the server answers a request with the TAN of
 * the previous one with the previous response, without executing it again.
 * Read 16 bytes, read again with the same TAN, which must give the same bytes,
 * read with a new TAN, which must give the next 16 bytes, then send another
 * Read File Request with that TAN, which must get error 46 (B.9). Repeat the
 * read with the new TAN once more: it must still give the next 16 bytes, as
 * the server keeps the request and its response across error 46, so that a
 * repeat after a timeout (5.3.3) still works.
 */
enum isobusfs_cli_test_tan_step {
	TEST_TAN_READ,
	TEST_TAN_REPEAT,
	TEST_TAN_NEXT,
	TEST_TAN_CHANGED,
	TEST_TAN_AGAIN,
};

#define TEST_TAN_PATH	"\\\\vol1\\dir1\\dir2\\file1m"
#define TEST_TAN_COUNT	16

static int isobusfs_cli_test_tan(struct isobusfs_priv *priv, bool *complete)
{
	static enum isobusfs_cli_test_tan_step step;
	struct timespec current_time;
	uint32_t offset;
	int ret;

	clock_gettime(CLOCK_MONOTONIC, &current_time);

	switch (priv->state) {
	case ISOBUSFS_CLI_STATE_SELFTEST:
		test_start_time = current_time;
		step = TEST_TAN_READ;
		ret = isobusfs_cli_fa_of_req(priv, TEST_TAN_PATH,
					     strlen(TEST_TAN_PATH), 0);
		if (ret)
			goto test_fail;
		break;
	case ISOBUSFS_CLI_STATE_OF_DONE:
		ret = isobusfs_cli_fa_rf_req(priv, priv->handle, TEST_TAN_COUNT);
		if (ret)
			goto close_fail;
		test_start_time = current_time;
		break;
	case ISOBUSFS_CLI_STATE_RF_DONE:
		if (step == TEST_TAN_CHANGED) {
			pr_err("another request with the same TAN was executed");
			ret = -EINVAL;
			goto close_fail;
		}

		/* only the request with a new TAN moves the file pointer */
		offset = step == TEST_TAN_READ || step == TEST_TAN_REPEAT ?
			 0 : TEST_TAN_COUNT;
		if (priv->read_data_len != TEST_TAN_COUNT ||
		    isobusfs_cli_calculate_sum(priv->read_data,
					       priv->read_data_len, offset) !=
		    isobusfs_cli_calculate_sum(NULL, TEST_TAN_COUNT, offset)) {
			pr_err("wrong data in step %d of the repeated TAN test",
			       step);
			ret = -EINVAL;
			goto close_fail;
		}

		free(priv->read_data);
		priv->read_data = NULL;

		if (step == TEST_TAN_AGAIN) {
			ret = isobusfs_cli_fa_cf_req(priv, priv->handle);
			if (ret)
				goto test_fail;
			test_start_time = current_time;
			break;
		}

		/* step now names the request sent next */
		step++;
		if (step == TEST_TAN_REPEAT)
			ret = isobusfs_cli_fa_rf_req_repeat(priv, priv->handle,
							    TEST_TAN_COUNT);
		else if (step == TEST_TAN_NEXT)
			ret = isobusfs_cli_fa_rf_req(priv, priv->handle,
						     TEST_TAN_COUNT);
		else
			/* the same TAN with another count */
			ret = isobusfs_cli_fa_rf_req_repeat(priv, priv->handle,
							    TEST_TAN_COUNT / 2);
		if (ret)
			goto close_fail;
		test_start_time = current_time;
		break;
	case ISOBUSFS_CLI_STATE_RF_FAIL:
		if (step != TEST_TAN_CHANGED ||
		    priv->error_code != ISOBUSFS_ERR_TAN_ERR) {
			pr_err("step %d of the repeated TAN test failed, error code %d",
			       step, priv->error_code);
			ret = -EINVAL;
			goto close_fail;
		}

		step = TEST_TAN_AGAIN;
		ret = isobusfs_cli_fa_rf_req_repeat(priv, priv->handle,
						    TEST_TAN_COUNT);
		if (ret)
			goto close_fail;
		test_start_time = current_time;
		break;
	case ISOBUSFS_CLI_STATE_WAIT_OF_RESP:
	case ISOBUSFS_CLI_STATE_WAIT_CF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto test_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_WAIT_RF_RESP:
		if (current_time.tv_sec - test_start_time.tv_sec >= 5) {
			ret = -ETIMEDOUT;
			goto close_fail;
		}
		break;
	case ISOBUSFS_CLI_STATE_OF_FAIL:
	case ISOBUSFS_CLI_STATE_CF_FAIL:
		pr_err("failed to open or close %s", TEST_TAN_PATH);
		ret = -EINVAL;
		goto test_fail;
	case ISOBUSFS_CLI_STATE_CF_DONE:
		*complete = true;
		break;
	default:
		pr_err("%s:%i: unknown state: %d", __func__, __LINE__,
		       priv->state);
		ret = -EINVAL;
		goto test_fail;
	}

	return 0;

close_fail:
	/* do not leave the file open on the server */
	isobusfs_cli_fa_cf_req(priv, priv->handle);
test_fail:
	*complete = true;
	return ret;
}

struct isobusfs_cli_test_case test_cases[] = {
	{ isobusfs_cli_test_connect, "Server connection" },
	{ isobusfs_cli_test_property_req, "Server property request" },
	{ isobusfs_cli_test_volume_status_req, "Volume status request" },
	{ isobusfs_cli_test_current_dir_req, "Get current dir request" },
	{ isobusfs_cli_test_ccd_req, "Change current dir request" },
	{ isobusfs_cli_test_of_req, "Open File request" },
	{ isobusfs_cli_test_sf_req, "Seek File request" },
	{ isobusfs_cli_test_rf_req, "Read File request" },
	{ isobusfs_cli_test_rd_req, "Read directory request" },
	{ isobusfs_cli_test_two_vol, "One file through two volumes" },
	{ isobusfs_cli_test_tan, "Repeated TAN" },
};

void isobusfs_cli_start_self_tests(struct isobusfs_priv *priv)
{
	if (priv->run_selftest) {
		pr_int("selftest is already running\n");
		return;
	}

	current_test = 0;
	test_running = false;
	current_vs_pattern_test = 0;
	current_dir_pattern_test = 0;
	current_of_pattern_test = 0;
	test_empty_name_dropped = false;
	test_of_handle = ISOBUSFS_FILE_HANDLE_ERROR;
	current_sf_pattern_test = 0;
	current_rf_pattern_test = 0;
	current_dir_entry_test = 0;
	test_rd_kept = ISOBUSFS_FILE_HANDLE_ERROR;
	priv->run_selftest = true;
}

void isobusfs_cli_run_self_tests(struct isobusfs_priv *priv)
{
	if (priv->run_selftest) {
		size_t num_tests = ARRAY_SIZE(test_cases);

		if (current_test < num_tests) {
			bool test_complete = false;
			int ret;

			if (!test_running) {
				pr_int("Executing test %zu: %s\n", current_test + 1, test_cases[current_test].test_description);
				test_running = true;
				priv->state = ISOBUSFS_CLI_STATE_SELFTEST;
			}

			ret = test_cases[current_test].test_func(priv, &test_complete);

			if (test_complete) {
				test_running = false;
				pr_int("Test %zu: %s.\n", current_test + 1, ret ? "FAILED" : "PASSED");
				current_test++;
				priv->state = ISOBUSFS_CLI_STATE_SELFTEST;
			}
		} else {
			pr_int("All tests completed.\n");
			priv->run_selftest = false;
			current_test = 0;
			priv->state = ISOBUSFS_CLI_STATE_IDLE;
		}
	}
}
