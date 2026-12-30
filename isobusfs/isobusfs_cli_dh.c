// SPDX-License-Identifier: LGPL-2.0-only
// SPDX-FileCopyrightText: 2023 Oleksij Rempel <linux@rempel-privat.de>

#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>

#include "isobusfs_cli.h"
#include "isobusfs_cmn_dh.h"

/*
 * C.2.3.2 Change Current Directory Request
 */
int isobusfs_cli_ccd_req(struct isobusfs_priv *priv, const char *name,
			 size_t name_len)
{
	struct isobusfs_dh_ccd_req *req;
	size_t req_len = sizeof(*req) + name_len;
	size_t padding_size = 0;
	int ret;

	if (name_len > ISOBUSFS_MAX_PATH_NAME_LENGTH) {
		pr_warn("path name too long: %zu, max is %i", name_len,
			ISOBUSFS_MAX_PATH_NAME_LENGTH);
		return -EINVAL;
	}

	if (req_len < ISOBUSFS_MIN_TRANSFER_LENGH) {
		/* Update the buffer size accordingly */
		padding_size = ISOBUSFS_MIN_TRANSFER_LENGH - req_len;
		req_len = ISOBUSFS_MIN_TRANSFER_LENGH;
	}

	req = malloc(req_len);
	if (!req) {
		pr_err("failed to allocate memory for ccd request");
		return -ENOMEM;
	}

	req->fs_function = isobusfs_cg_function_to_buf(ISOBUSFS_CG_DIRECTORY_HANDLING,
						       ISOBUSFS_DH_F_CHANGE_CURRENT_DIR_REQ);
	req->tan = isobusfs_cli_get_next_tan(priv);

	memcpy(&req->name[0], name, name_len);
	req->name_len = htole16(name_len);

	if (padding_size) {
		/* Fill the rest of the res structure with 0xff */
		memset(((uint8_t *)req) + req_len - padding_size, 0xff,
		       padding_size);
	}

	priv->error_code = ISOBUSFS_ERR_SUCCESS;
	priv->state = ISOBUSFS_CLI_STATE_WAIT_CCD_RESP;
	ret = isobusfs_send(priv->sock_main, req, req_len, &priv->tx_buf_log);
	if (ret < 0) {
		ret = -errno;
		pr_warn("failed to send ccd request: %d (%s)",
			ret, strerror(ret));
		goto free_req;
	}

	pr_debug("> tx: ccd request for %s", name);

free_req:
	free(req);

	return ret;
}

static int isobusfs_cli_dh_ccd_res_log(struct isobusfs_priv *priv,
				       struct isobusfs_msg *msg, void *ctx,
				       int error)
{
	struct isobusfs_dh_ccd_res *res;

	if (priv->state != ISOBUSFS_CLI_STATE_WAIT_CCD_RESP) {
		pr_warn("invalid state: %i (expected %i)", priv->state,
			ISOBUSFS_CLI_STATE_WAIT_CCD_RESP);
		return 0;
	}

	if (error) {
		pr_warn("change current directory request failed: %i (%s)",
			error, strerror(-error));
		priv->state = ISOBUSFS_CLI_STATE_CCD_FAIL;
		return 0;
	}

	res = (struct isobusfs_dh_ccd_res *)msg->buf;

	if (!isobusfs_cli_tan_is_valid(res->tan, priv)) {
		priv->state = ISOBUSFS_CLI_STATE_CCD_FAIL;
	} else if (res->error_code != 0) {
		pr_warn("ccd failed with error code: %i", res->error_code);
		priv->state = ISOBUSFS_CLI_STATE_CCD_FAIL;
	} else {
		priv->state = ISOBUSFS_CLI_STATE_CCD_DONE;
	}

	priv->error_code = res->error_code;
	pr_debug("< rx: change current directory response. Error code: %i",
		 res->error_code);

	return 0;
}

int isobusfs_cli_send_and_register_ccd_event(struct isobusfs_priv *priv,
					     const char *name,
					     size_t name_len,
					     isobusfs_event_callback cb,
					     void *ctx)
{
	struct isobusfs_event event;
	uint8_t fs_function;
	int ret;

	ret = isobusfs_cli_ccd_req(priv, name, name_len);
	if (ret < 0)
		return ret;

	fs_function =
		isobusfs_cg_function_to_buf(ISOBUSFS_CG_DIRECTORY_HANDLING,
					    ISOBUSFS_DH_F_CHANGE_CURRENT_DIR_RES);

	if (cb)
		event.cb = cb;
	else
		event.cb = isobusfs_cli_dh_ccd_res_log;

	event.ctx = ctx;

	isobusfs_cli_prepare_response_event(&event, priv->sock_main,
					    fs_function);

	return isobusfs_cli_register_event(priv, &event);
}

/* function to send current directory request */
int isobusfs_cli_get_current_dir_req(struct isobusfs_priv *priv)
{
	struct isobusfs_dh_get_cd_req req;
	int ret;

	req.fs_function = isobusfs_cg_function_to_buf(ISOBUSFS_CG_DIRECTORY_HANDLING,
						      ISOBUSFS_DH_F_GET_CURRENT_DIR_REQ);
	req.tan = isobusfs_cli_get_next_tan(priv);
	memset(req.reserved, 0xff, sizeof(req.reserved));
	priv->current_dir[0] = '\0';

	ret = isobusfs_send(priv->sock_main, &req, sizeof(req), &priv->tx_buf_log);
	if (ret < 0) {
		ret = -errno;
		pr_warn("failed to send current directory request: %d (%s)",
			ret, strerror(ret));
		return ret;
	}

	priv->state = ISOBUSFS_CLI_STATE_WAIT_CURRENT_DIR;

	pr_debug("> tx: current directory request");
	return 0;
}

/*
 * Copy the path name of a Get Current Directory Response, C.2.2.3, into name.
 * The length is bounded by the size of the destination and the result is NUL
 * terminated. Expects a received message; a request that timed out without
 * one is filtered by the callers. Returns -EBADMSG for a message too short
 * to hold the fixed part of the response, claiming a path name longer than
 * it carries or holding a NUL within that length, and -EINVAL for a
 * destination with no room for the terminator. A destination as large as
 * the maximum transfer can deliver never reaches the bound by name_size;
 * that bound is belt and braces.
 */
int isobusfs_cli_dh_get_cd_res_name(const struct isobusfs_msg *msg,
				    char *name, size_t name_size)
{
	const struct isobusfs_dh_get_cd_res *res =
		(const struct isobusfs_dh_get_cd_res *)msg->buf;
	size_t received, len;

	if (!name_size)
		return -EINVAL;

	if (msg->len < (ssize_t)sizeof(*res)) {
		pr_warn("current directory response too short: %zd", msg->len);
		return -EBADMSG;
	}

	received = (size_t)msg->len - sizeof(*res);
	len = le16toh(res->name_len);

	if (len > received) {
		pr_warn("path name length %zu, but only %zu bytes received",
			len, received);
		return -EBADMSG;
	}

	/* B.12 counts the characters of the path, not a NUL terminator */
	if (memchr(res->name, '\0', len)) {
		pr_warn("path name contains a NUL character");
		return -EBADMSG;
	}

	if (len > name_size - 1)
		len = name_size - 1;

	memcpy(name, res->name, len);
	name[len] = '\0';

	return 0;
}

static int isobusfs_cli_dh_current_dir_res_log(struct isobusfs_priv *priv,
					       struct isobusfs_msg *msg,
					       void *ctx, int error)
{
	struct isobusfs_dh_get_cd_res *res;
	char str[ISOBUSFS_MAX_PATH_NAME_LENGTH];
	uint32_t total_space, free_space;

	if (priv->state != ISOBUSFS_CLI_STATE_WAIT_CURRENT_DIR) {
		pr_warn("invalid state: %i (expected %i)", priv->state,
			ISOBUSFS_CLI_STATE_WAIT_CURRENT_DIR);
		return 0;
	}

	if (error) {
		pr_warn("get current directory request failed: %i (%s)", error,
			strerror(-error));
		priv->state = ISOBUSFS_CLI_STATE_GET_CURRENT_DIR_FAIL;
		return 0;
	}

	res = (struct isobusfs_dh_get_cd_res *)msg->buf;

	if (!isobusfs_cli_tan_is_valid(res->tan, priv))
		return 0;

	if (res->error_code) {
		pr_warn("get current directory failed with error code: %i",
			res->error_code);
		priv->state = ISOBUSFS_CLI_STATE_GET_CURRENT_DIR_FAIL;
		return 0;
	}

	if (isobusfs_cli_dh_get_cd_res_name(msg, str, sizeof(str))) {
		priv->state = ISOBUSFS_CLI_STATE_GET_CURRENT_DIR_FAIL;
		return 0;
	}
	memcpy(priv->current_dir, str, sizeof(priv->current_dir));

	total_space = le32toh(res->total_space);
	free_space = le32toh(res->free_space);

	priv->state = ISOBUSFS_CLI_STATE_GET_CURRENT_DIR_DONE;

	pr_debug("< rx: current directory response: %s, total space: %u, free space: %u",
		 str, total_space, free_space);

	return 0;
}

int isobusfs_cli_send_and_register_gcd_event(struct isobusfs_priv *priv,
					     isobusfs_event_callback cb,
					     void *ctx)
{
	struct isobusfs_event event;
	uint8_t fs_function;
	int ret;

	ret = isobusfs_cli_get_current_dir_req(priv);
	if (ret < 0)
		return ret;

	fs_function =
		isobusfs_cg_function_to_buf(ISOBUSFS_CG_DIRECTORY_HANDLING,
					    ISOBUSFS_DH_F_GET_CURRENT_DIR_RES);
	if (cb)
		event.cb = cb;
	else
		event.cb = isobusfs_cli_dh_current_dir_res_log;

	event.ctx = ctx;

	isobusfs_cli_prepare_response_event(&event, priv->sock_main,
					    fs_function);

	return isobusfs_cli_register_event(priv, &event);
}

/* Command group: directory handling */
int isobusfs_cli_rx_cg_dh(struct isobusfs_priv *priv,
			  struct isobusfs_msg *msg)
{
	int func = isobusfs_buf_to_function(msg->buf);
	int ret = 0;

	switch (func) {
	case ISOBUSFS_DH_F_GET_CURRENT_DIR_RES:
		return isobusfs_cli_dh_current_dir_res_log(priv, msg, NULL, 0);
	case ISOBUSFS_DH_F_CHANGE_CURRENT_DIR_RES:
		return isobusfs_cli_dh_ccd_res_log(priv, msg, NULL, 0);
	default:
		pr_warn("%s: unsupported function: %i", __func__, func);
		/* Not a critical error */
	}

	return ret;
}
