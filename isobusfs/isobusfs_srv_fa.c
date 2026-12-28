// SPDX-License-Identifier: LGPL-2.0-only
// SPDX-FileCopyrightText: 2023 Oleksij Rempel <linux@rempel-privat.de>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "isobusfs_srv.h"
#include "isobusfs_cmn_fa.h"

/*
 * A file that is open through two volumes that share a directory has a
 * handle for each volume, so that each handle keeps its own volume.
 */
static struct isobusfs_srv_handles *
isobusfs_srv_walk_handles(struct isobusfs_srv_priv *priv, const char *path,
			  const struct isobusfs_srv_volume *volume)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(priv->handles); i++) {
		if (priv->handles[i].path == NULL)
			continue;

		if (!strcmp(priv->handles[i].path, path) &&
		    priv->handles[i].volume == volume)
			return &priv->handles[i];
	}

	return NULL;
}

static int isobusfs_srv_add_file(struct isobusfs_srv_priv *priv,
				 const char *path, int fd, DIR *dir)
{
	unsigned int j;

	if (priv->handles_count >= (int)ARRAY_SIZE(priv->handles)) {
		pr_err("too many handles");
		return -ENOSPC;
	}

	for (j = 0; j < ARRAY_SIZE(priv->handles); j++) {
		if (priv->handles[j].path == NULL)
			break;
	}

	priv->handles[j].path = strdup(path);
	if (!priv->handles[j].path)
		return -ENOMEM;

	priv->handles[j].fd = fd;
	priv->handles[j].dir = dir;

	priv->handles_count++;
	return j;
}

static int isobusfs_srv_add_client_to_file(struct isobusfs_srv_handles *file,
					   struct isobusfs_srv_client *client)
{
	unsigned int j;

	for (j = 0; j < ARRAY_SIZE(file->clients); j++) {
		if (file->clients[j] == client)
			return 0;
	}

	for (j = 0; j < ARRAY_SIZE(file->clients); j++) {
		if (file->clients[j] == NULL) {
			file->clients[j] = client;
			file->refcount++;
			return 0;
		}
	}

	pr_err("%s: can't add client to file", __func__);
	return -ENOENT;
}

/* @file is the handle to reuse, or NULL for a new one */
static int isobusfs_srv_request_file(struct isobusfs_srv_priv *priv,
				     struct isobusfs_srv_client *client,
				     struct isobusfs_srv_handles *file,
				     const char *path, int fd, DIR *dir)
{
	int handle, ret;

	if (!file) {
		handle = isobusfs_srv_add_file(priv, path, fd, dir);
		if (handle < 0)
			return handle;

		file = &priv->handles[handle];
	} else {
		handle = file - priv->handles;
	}

	ret = isobusfs_srv_add_client_to_file(file, client);
	if (ret < 0)
		return ret;

	return handle;
}

static struct isobusfs_srv_handles *
isobusfs_srv_get_handle(struct isobusfs_srv_priv *priv, int handle)
{
	if (handle < 0 || handle >= (int)ARRAY_SIZE(priv->handles))
		return NULL;

	return &priv->handles[handle];
}

/*
 * Return the handle only when it is in use and has been opened by the
 * requesting client. Otherwise return NULL.
 */
static struct isobusfs_srv_handles *
isobusfs_srv_get_client_handle(struct isobusfs_srv_priv *priv,
			       struct isobusfs_srv_client *client, int handle)
{
	struct isobusfs_srv_handles *hdl = isobusfs_srv_get_handle(priv, handle);
	unsigned int i;

	if (!hdl || !hdl->path)
		return NULL;

	for (i = 0; i < ARRAY_SIZE(hdl->clients); i++) {
		if (hdl->clients[i] == client)
			return hdl;
	}

	return NULL;
}

static int isobusfs_srv_release_handle(struct isobusfs_srv_priv *priv,
				       struct isobusfs_srv_client *client,
				       int handle)
{
	struct isobusfs_srv_handles *hdl = isobusfs_srv_get_handle(priv, handle);
	unsigned int client_index;

	if (!hdl) {
		pr_warn("%s: invalid handle %d", __func__, handle);
		return -ENOENT;
	}

	/* Find the client in the hdl's client list and remove it */
	for (client_index = 0; client_index < ARRAY_SIZE(hdl->clients); client_index++) {
		if (hdl->clients[client_index] == client) {
			hdl->clients[client_index] = NULL;
			hdl->refcount--;

			pr_debug("%s: client %p removed from handle %d", __func__, client, handle);
			/* If refcount is 0, close the hdl and remove it from the list */
			if (hdl->refcount == 0) {
				pr_debug("%s: closing handle %d", __func__, handle);
				/* fd will be automatically closed when
				 * closedir(3) is called.
				 */
				if (hdl->dir)
					closedir(hdl->dir);
				else
					close(hdl->fd);
				free(hdl->path);
				free(hdl->pattern);
				memset(hdl, 0, sizeof(*hdl));
				priv->handles_count--;
			}

			return 0;
		}
	}

	pr_err("%s: client %p not found in handle %d", __func__, client, handle);
	return -ENOENT;
}

void isobusfs_srv_remove_client_from_handles(struct isobusfs_srv_priv *priv,
					   struct isobusfs_srv_client *client)
{
	unsigned int handle;
	unsigned int client_index;

	for (handle = 0; handle < ARRAY_SIZE(priv->handles); handle++) {
		struct isobusfs_srv_handles *hdl = &priv->handles[handle];

		if (hdl->path == NULL)
			continue;

		for (client_index = 0; client_index < ARRAY_SIZE(hdl->clients); client_index++) {
			if (hdl->clients[client_index] == client) {
				hdl->clients[client_index] = NULL;
				hdl->refcount--;

				if (hdl->refcount == 0) {
					close(hdl->fd);
					free(hdl->pattern);
					memset(hdl, 0, sizeof(*hdl));
					priv->handles_count--;
				}

				break;
			}
		}
	}
}

/*
 * C.3.3.2: an Open Directory name that does not end in '\' is a search
 * pattern (A.2.3.3) for the directory before its last '\'. Return the pattern
 * in *pattern and shorten *name and *len to that directory, ".\" if the name
 * has no '\'. For a path, set *pattern to NULL. "." and ".." stay part of the
 * path (A.2.3.1). The volume list "\\" cannot be listed yet, so "\\name" still
 * opens the volume. The pattern is checked byte by byte, like
 * isobusfs_srv_is_valid_name().
 */
static int isobusfs_srv_split_pattern(const char **name, uint16_t *len,
				      char **pattern)
{
	size_t n = *len;
	size_t i, j;

	*pattern = NULL;

	for (i = n; i > 0 && (*name)[i - 1] != '\\'; i--)
		;
	/* a path ends in '\'; "\\name" is a volume */
	if (i == n || (i == 2 && (*name)[0] == '\\'))
		return 0;

	if ((n - i == 1 && (*name)[i] == '.') ||
	    (n - i == 2 && (*name)[i] == '.' && (*name)[i + 1] == '.'))
		return 0;

	for (j = i; j < n; j++) {
		unsigned char c = (*name)[j];

		if (c < 0x20 || c == 0x7f || c == '/')
			return -EINVAL;
	}

	*pattern = strndup(*name + i, n - i);
	if (!*pattern)
		return -ENOMEM;

	if (i) {
		*len = i;
	} else {
		*name = ".\\";
		*len = 2;
	}

	return 0;
}

/* Skip one character; a UTF-8 sequence counts as one */
static const char *isobusfs_srv_next_char(const char *s)
{
	s++;
	while ((*(const unsigned char *)s & 0xc0) == 0x80)
		s++;

	return s;
}

/*
 * A.2.3.3: '*' stands for 0 or more characters, '?' for one. There are no
 * '[' classes or '\' escapes as in fnmatch(3). The match is case-sensitive,
 * like the lookup of a path in the Linux file system and as B.15 bit 7
 * reports it.
 */
static bool isobusfs_srv_match(const char *pattern, const char *name)
{
	const char *star_pattern = NULL, *star_name = NULL;

	while (*name) {
		if (*pattern == '*') {
			pattern++;
			star_pattern = pattern;
			star_name = name;
		} else if (*pattern == '?') {
			pattern++;
			name = isobusfs_srv_next_char(name);
		} else if (*pattern && *pattern == *name) {
			pattern++;
			name++;
		} else if (star_pattern) {
			/* let the last '*' take one more character */
			star_name = isobusfs_srv_next_char(star_name);
			pattern = star_pattern;
			name = star_name;
		} else {
			return false;
		}
	}

	while (*pattern == '*')
		pattern++;

	return !*pattern;
}

/*
 * The code in the name of a manufacturer-specific directory: "MCMC" and
 * four decimal digits, then @sep or the end of the path. The case is
 * ignored: on a file system that ignores it, "mcmc9999" is that directory.
 * -1 for any other name.
 */
static int isobusfs_srv_fa_mfs_code(const char *name, char sep)
{
	int code = 0;
	int i;

	if (strncasecmp(name, "MCMC", 4) != 0)
		return -1;

	for (i = 4; i < 8; i++) {
		if (!isdigit((unsigned char)name[i]))
			return -1;
		code = code * 10 + name[i] - '0';
	}

	/* vfat and exfat drop dots at the end of a name on lookup */
	while (name[i] == '.')
		i++;
	if (name[i] != sep && name[i] != '\0')
		return -1;

	return code;
}

/*
 * The part of the Linux path @path below the directory @root, or NULL if
 * @path is not below it. A run of '/' counts as one, as for open(): the
 * server joins a volume path given with a trailing '/' and the rest of the
 * path with a second one.
 */
static const char *isobusfs_srv_fa_below_root(const char *path,
					      const char *root)
{
	/* the last part of @root was a run of '/', skipped in @path too */
	bool at_slash = false;

	while (*root) {
		if (*root == '/') {
			if (*path != '/')
				return NULL;
			while (*root == '/')
				root++;
			while (*path == '/')
				path++;
			at_slash = true;
			continue;
		}

		if (*path != *root)
			return NULL;
		path++;
		root++;
		at_slash = false;
	}

	if (!at_slash) {
		if (*path != '/')
			return NULL;
		while (*path == '/')
			path++;
	}

	return path;
}

/*
 * ISO/DIS 11783-13:2021 5.5: a client gets no access to the
 * manufacturer-specific directory of another manufacturer code. That
 * directory is at the root of a volume; a directory of that name deeper
 * down is a plain directory. A volume can lie inside another one, so check
 * the path below the root of each volume that holds it. The Linux paths
 * are compared as given with --volume, a run of '/' as one: a symlink or a
 * bind mount, which only the operator can set up, is not seen. Nor is
 * another spelling: on a file system that ignores case or drops trailing
 * dots, such as vfat, a client can spell the directory of a nested volume
 * another way, so do not nest volumes there.
 */
static bool isobusfs_srv_fa_mfs_denied(struct isobusfs_srv_priv *priv,
				       const struct isobusfs_srv_client *client,
				       const char *abs_path)
{
	unsigned int own = isobusfs_srv_client_mfr_code(client);
	char linux_path[ISOBUSFS_SRV_MAX_PATH_LEN];
	const char *rest;
	int code, i;

	/* an unknown volume or a bad path is left to the open */
	if (!isobusfs_srv_find_volume(priv, abs_path, strlen(abs_path)) ||
	    isobusfs_path_to_linux_path(priv, abs_path, strlen(abs_path),
					linux_path, sizeof(linux_path)) < 0)
		return false;

	for (i = 0; i < priv->volume_count; i++) {
		rest = isobusfs_srv_fa_below_root(linux_path,
						  priv->volumes[i].path);
		if (!rest)
			continue;

		code = isobusfs_srv_fa_mfs_code(rest, '/');
		if (code >= 0 && (unsigned int)code != own)
			return true;
	}

	return false;
}

static int isobusfs_srv_fa_open_directory(struct isobusfs_srv_priv *priv,
					  struct isobusfs_srv_client *client,
					  const char *path, size_t path_len,
					  char *pattern, uint8_t *handle)
{
	char linux_path[ISOBUSFS_SRV_MAX_PATH_LEN];
	struct stat file_stat;
	int file_index, fd;
	DIR *dir;
	int ret;

	ret = isobusfs_path_to_linux_path(priv, path, path_len, linux_path, sizeof(linux_path));
	if (ret < 0)
		return ret;

	dir = opendir(linux_path);
	if (!dir) {
		pr_err("%s: Error opening directory %s. Error %d (%s)\n",
		       __func__, linux_path, errno, strerror(errno));
		switch (errno) {
		case EACCES:
			return ISOBUSFS_ERR_ACCESS_DENIED;
		case ENOENT:
			return ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND;
		case ENOMEM:
			return ISOBUSFS_ERR_OUT_OF_MEM;
		default:
			return ISOBUSFS_ERR_OTHER;
		}
	}

	fd = dirfd(dir);
	if (fd < 0) {
		pr_err("%s: Error getting file descriptor for directory %s. Error %d (%s)\n",
		       __func__, linux_path, errno, strerror(errno));
		closedir(dir);
		return ISOBUSFS_ERR_OTHER;
	}

	if (fstat(fd, &file_stat) < 0 || !S_ISDIR(file_stat.st_mode)) {
		pr_err("%s: Path %s is not a directory\n", __func__,
		       linux_path);
		closedir(dir);
		return ISOBUSFS_ERR_INVALID_ACCESS;
	}

	/*
	 * Each Open Directory gets its own handle: two patterns can name the
	 * same directory.
	 */
	file_index = isobusfs_srv_add_file(priv, linux_path, fd, dir);
	if (file_index < 0) {
		closedir(dir);
		return file_index;
	}

	/* cannot fail: all client slots of a new handle are free */
	isobusfs_srv_add_client_to_file(&priv->handles[file_index], client);

	/* the handle owns the pattern from here on */
	priv->handles[file_index].pattern = pattern;
	*handle = (uint8_t)file_index;

	return 0;
}

static int isobusfs_srv_fa_open_file(struct isobusfs_srv_priv *priv,
				     struct isobusfs_srv_client *client,
				     const char *path, size_t path_len,
				     const struct isobusfs_srv_volume *volume,
				     uint8_t flags, uint8_t *handle)
{
	char linux_path[ISOBUSFS_SRV_MAX_PATH_LEN];
	struct isobusfs_srv_handles *hdl;
	struct stat file_stat;
	int open_flags = 0;
	int file_index;
	int ret, fd;

	ret = isobusfs_path_to_linux_path(priv, path, path_len,
					  linux_path, sizeof(linux_path));
	if (ret < 0)
		return ret;

	pr_debug("convert ISOBUS FS path to linux path: %.*s -> %s",
		 (int)path_len, path, linux_path);

	/* Determine open flags based on the requested access type */
	switch (flags & ISOBUSFS_FA_OPEN_MASK) {
	case ISOBUSFS_FA_OPEN_FILE_RO:
		open_flags |= O_RDONLY;
		break;
	case ISOBUSFS_FA_OPEN_FILE_WO:
		open_flags |= O_WRONLY;
		break;
	case ISOBUSFS_FA_OPEN_FILE_WR:
		open_flags |= O_RDWR;
		if (!(flags & ISOBUSFS_FA_OPEN_APPEND))
			open_flags |= O_TRUNC;
		break;
	default:
		return ISOBUSFS_ERR_INVALID_ACCESS;
	}

	if (flags & ISOBUSFS_FA_OPEN_APPEND)
		open_flags |= O_APPEND;

	/* Check if the file is already opened */
	hdl = isobusfs_srv_walk_handles(priv, linux_path, volume);
	if (hdl) {
		pr_warn("Handle: %s is already opened by client: %x\n",
			linux_path, client->addr);
		fd = hdl->fd;
	} else {
		/* Open the file if not already opened */
		fd = open(linux_path, open_flags);
		if (fd < 0) {
			switch (errno) {
			case EACCES:
				return ISOBUSFS_ERR_ACCESS_DENIED;
			case EINVAL:
				return ISOBUSFS_ERR_INVALID_ACCESS;
			case EMFILE:
			case ENFILE:
				return ISOBUSFS_ERR_TOO_MANY_FILES_OPEN;
			case ENOENT:
				return ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND;
			case ENOMEM:
				return ISOBUSFS_ERR_OUT_OF_MEM;
			default:
				return ISOBUSFS_ERR_OTHER;
			}
		}
		/* Check if the opened path is a regular file */
		if (fstat(fd, &file_stat) < 0) {
			close(fd);
			return ISOBUSFS_ERR_OTHER;
		}

		if (!S_ISREG(file_stat.st_mode)) {
			close(fd);
			/* Invalid access (not a regular file) */
			return ISOBUSFS_ERR_INVALID_ACCESS;
		}
	}

	/* Request the file, which also handles refcount and client list 
	 * updates
	 */
	file_index = isobusfs_srv_request_file(priv, client, hdl, linux_path,
					       fd, NULL);
	if (file_index < 0) {
		close(fd);
		return file_index;
	}

	*handle = (uint8_t)file_index;

	return 0;
}

/*
 * B.15 bits 7 to 5 of @volume, which may be NULL. Bit 7 exists from FS
 * version 3 on, and the server always reports version 4, as --server-version
 * is not applied yet. Linux looks up names case-sensitively; the server does
 * not detect a file system that does not, such as vfat.
 */
static uint8_t
isobusfs_srv_volume_attributes(const struct isobusfs_srv_volume *volume)
{
	uint8_t attributes = ISOBUSFS_ATTR_CASE_SENSITIVE |
			     ISOBUSFS_ATTR_LONG_FILENAME;

	if (volume && !volume->removable)
		attributes |= ISOBUSFS_ATTR_NOT_REMOVABLE;

	return attributes;
}

/* B.15 bits of an opened handle that the server sets today */
static uint8_t isobusfs_srv_handle_attributes(struct isobusfs_srv_handles *hdl)
{
	uint8_t attributes = hdl->volume_attributes;
	struct stat st;

	if (fstat(hdl->fd, &st) == 0 && S_ISDIR(st.st_mode))
		attributes |= ISOBUSFS_ATTR_DIRECTORY;
	if (access(hdl->path, W_OK) != 0)
		attributes |= ISOBUSFS_ATTR_READ_ONLY;

	return attributes;
}

static int isobusfs_srv_fa_open_file_req(struct isobusfs_srv_priv *priv,
					 struct isobusfs_msg *msg)
{
	struct isobusfs_fa_openf_req *req =
		(struct isobusfs_fa_openf_req *)msg->buf;
	uint16_t name_len = le16toh(req->name_len);
	struct isobusfs_srv_client *client;
	struct isobusfs_fa_openf_res res;
	struct isobusfs_srv_volume *volume;
	struct isobusfs_srv_handles *hdl;
	const char *name = (char *)req->name;
	uint16_t dir_len = name_len;
	uint8_t attributes = 0;
	uint8_t error_code = 0;
	char *pattern = NULL;
	uint8_t access_type;
	size_t abs_path_len;
	uint8_t handle = 0;
	char *abs_path;
	int ret = 0;

	client = isobusfs_srv_get_client_by_msg(priv, msg);
	if (!client) {
		pr_warn("client not found");
		error_code = ISOBUSFS_ERR_OTHER;
		goto send_response;
	}

	if (name_len > msg->len - sizeof(*req)) {
		error_code = ISOBUSFS_ERR_INVALID_ACCESS;
		goto send_response;
	}

	/* Perform checks on the received request, e.g., validate path length */
	if (name_len > ISOBUSFS_MAX_PATH_NAME_LENGTH) {
		error_code = ISOBUSFS_ERR_INVALID_ACCESS;
		goto send_response;
	}

	access_type = FIELD_GET(ISOBUSFS_FA_OPEN_MASK, req->flags);
	if (access_type == ISOBUSFS_FA_OPEN_DIR) {
		ret = isobusfs_srv_split_pattern(&name, &dir_len, &pattern);
		if (ret < 0) {
			/*
			 * B.9: 6 for a pattern against A.2.2.1. The directory
			 * part still gets 4 from the path conversion.
			 */
			error_code = ret == -ENOMEM ? ISOBUSFS_ERR_OUT_OF_MEM :
				ISOBUSFS_ERR_INVALID_SRC_NAME;
			goto send_response;
		}
	}

	abs_path_len = ISOBUSFS_SRV_MAX_PATH_LEN;
	abs_path = malloc(abs_path_len);
	if (!abs_path) {
		pr_warn("failed to allocate memory");
		free(pattern);
		return -ENOMEM;
	}

	if (client->current_dir[0] == '\0')
		isobusfs_srv_set_default_current_dir(priv, client);

	/* Normalize provided string and convert it to absolute ISOBUS FS path */
	ret = isobusfs_convert_relative_to_absolute(priv, client,
						    name, dir_len,
						    abs_path, abs_path_len);
	if (ret < 0) {
		free(pattern);
		error_code = ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND;
		goto send_response;
	}

	pr_debug("< rx: Open File Request. from client 0x%2x: %.*s. Current directory: %s",
		 client->addr, name_len, req->name, client->current_dir);

	if (isobusfs_srv_fa_mfs_denied(priv, client, abs_path)) {
		free(pattern);
		error_code = ISOBUSFS_ERR_ACCESS_DENIED;
		goto send_response;
	}

	volume = isobusfs_srv_find_volume(priv, abs_path, strlen(abs_path));

	if (access_type == ISOBUSFS_FA_OPEN_DIR) {
		error_code = isobusfs_srv_fa_open_directory(priv, client, abs_path,
							    abs_path_len, pattern,
							    &handle);
		if (error_code)
			free(pattern);
	} else {
		error_code = isobusfs_srv_fa_open_file(priv, client, abs_path,
						       abs_path_len, volume,
						       req->flags, &handle);
	}

	if (!error_code) {
		hdl = isobusfs_srv_get_handle(priv, handle);
		if (hdl) {
			hdl->volume = volume;
			hdl->volume_attributes =
				isobusfs_srv_volume_attributes(hdl->volume);
			attributes = isobusfs_srv_handle_attributes(hdl);
		}
	}

send_response:
	res.fs_function =
		isobusfs_cg_function_to_buf(ISOBUSFS_CG_FILE_ACCESS,
					    ISOBUSFS_FA_F_OPEN_FILE_RES);
	res.tan = req->tan;
	res.error_code = error_code;
	/* B.10: 255 when no handle could be assigned */
	res.handle = error_code ? ISOBUSFS_FILE_HANDLE_ERROR : handle;
	res.attributes = attributes;
	memset(&res.reserved[0], 0xff, sizeof(res.reserved));

	/* send to socket */
	ret = isobusfs_srv_sendto(priv, msg, &res, sizeof(res));
	if (ret < 0) {
		pr_warn("can't send current directory response");
		goto err;
	}

	pr_debug("> tx: Open File Response. Error code: %d (%s).", error_code,
		 isobusfs_error_to_str(error_code));
err:

	return ret;
}

static int isobusfs_srv_read_file(struct isobusfs_srv_handles *handle,
				  uint8_t *buffer, size_t count,
				  ssize_t *readed_size)
{
	*readed_size = read(handle->fd, buffer, count);
	if (*readed_size < 0) {
		switch (errno) {
		case EBADF:
			return ISOBUSFS_ERR_INVALID_HANDLE;
		case EFAULT:
			return ISOBUSFS_ERR_OUT_OF_MEM;
		case EIO:
			return ISOBUSFS_ERR_ON_READ;
		default:
			return ISOBUSFS_ERR_OTHER;
		}
	}

	return ISOBUSFS_ERR_SUCCESS;
}

static uint16_t convert_to_file_date(time_t time_val)
{
	struct tm *timeinfo = localtime(&time_val);
	int year, month, day;

	if (!timeinfo)
		return 0;

	year = timeinfo->tm_year + 1900 - 1980;
	month = timeinfo->tm_mon + 1;
	day = timeinfo->tm_mday;

	if (year < 0 || year > 127)
		return 0;

	return (year << 9) | (month << 5) | day;
}

static uint16_t convert_to_file_time(time_t time_val)
{
	struct tm *timeinfo = localtime(&time_val);
	int hours, minutes, seconds;
	uint16_t time;

	if (!timeinfo)
		return 0;

	hours = timeinfo->tm_hour;
	minutes = timeinfo->tm_min;
	seconds = timeinfo->tm_sec / 2;

	time = (hours << 11) | (minutes << 5) | seconds;

	return time;
}

static int check_access_with_base(const char *base_dir,
				  const char *relative_path, int mode)
{
	char full_path[ISOBUSFS_SRV_MAX_PATH_LEN];

	if (snprintf(full_path, sizeof(full_path), "%s/%s", base_dir,
		     relative_path) >= (int)sizeof(full_path)) {
		return -ENAMETOOLONG;
	}

	return access(full_path, mode);
}

/*
 * A.2.2.1: a name has no character 0x00 to 0x1F, 0x7F, '\', '*' or '?'.
 * 0x80 to 0x9F are not checked: the encoding of names is not given, and in
 * UTF-8 such bytes are part of valid characters. Unlike
 * isobusfs_validate_path_chars(), '<', '>' and '|' are allowed: A.2.2.1 only
 * keeps a client from creating such names.
 */
static bool isobusfs_srv_is_valid_name(const char *name)
{
	const unsigned char *p;

	for (p = (const unsigned char *)name; *p; p++) {
		if (*p < 0x20 || *p == 0x7f || *p == '\\' || *p == '*' ||
		    *p == '?')
			return false;
	}

	return true;
}

/*
 * ISO 11783-13:2021 B.21 and B.15:
 * Filters directory entries that can be returned in a Read File response
 * for directory handles while collecting the attributes and name length.
 */
/**
 * isobusfs_srv_dir_entry_visible() - Filter visible directory entries.
 * @handle: Directory handle for access checks.
 * @entry: Directory entry to inspect.
 * @file_stat: Stat buffer to fill for the entry.
 * @entry_name_len: Returns entry name length on success.
 * @attributes: Returns computed attributes on success.
 *
 * ISO 11783-13:2021 B.21 and B.15 define the directory entry layout and
 * attributes. This helper skips entries that are not readable or too long
 * and returns attributes for the entry that will be serialized.
 *
 * Return: true when the entry should be emitted, false otherwise.
 */
static bool isobusfs_srv_dir_entry_visible(struct isobusfs_srv_handles *handle,
					   const struct dirent *entry,
					   struct stat *file_stat,
					   size_t *entry_name_len,
					   uint8_t *attributes)
{
	/* A.2.3.1: "." and ".." are not reported in a directory listing */
	if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
		return false;

	/* a client could not address such an entry */
	if (!isobusfs_srv_is_valid_name(entry->d_name))
		return false;

	if (handle->pattern && !isobusfs_srv_match(handle->pattern,
						   entry->d_name))
		return false;

	if (check_access_with_base(handle->path, entry->d_name, R_OK) != 0)
		return false;

	if (fstatat(handle->fd, entry->d_name, file_stat, 0) < 0)
		return false;

	*entry_name_len = strlen(entry->d_name);
	if (*entry_name_len > ISOBUSFS_MAX_DIR_ENTRY_NAME_LENGTH)
		return false;

	*attributes |= handle->volume_attributes;
	if (S_ISDIR(file_stat->st_mode))
		*attributes |= ISOBUSFS_ATTR_DIRECTORY;
	if (check_access_with_base(handle->path, entry->d_name, W_OK) != 0)
		*attributes |= ISOBUSFS_ATTR_READ_ONLY;

	return true;
}

/*
 * ISO 11783-13:2021 C.3.4.1 and C.3.5.1:
 * Directory offsets/counts are in entries, so advance the directory stream
 * by visible entries only and report EOF if the entry offset is past the end.
 */
/**
 * isobusfs_srv_dir_skip_entries() - Advance directory stream by entries.
 * @handle: Directory handle to reposition.
 * @offset: Entry offset to seek to.
 *
 * ISO 11783-13:2021 C.3.4.1 and C.3.5.1 state directory offsets/counts are in
 * entries. This helper advances by visible entries only.
 *
 * Return: ISOBUSFS_ERR_SUCCESS or a protocol error code.
 */
static int isobusfs_srv_dir_skip_entries(struct isobusfs_srv_handles *handle,
					 int32_t offset)
{
	struct dirent *entry;
	int32_t skipped = 0;

	rewinddir(handle->dir);

	while (skipped < offset && (entry = readdir(handle->dir)) != NULL) {
		struct stat file_stat;
		size_t entry_name_len = 0;
		uint8_t attributes = 0;

		if (!isobusfs_srv_dir_entry_visible(handle, entry, &file_stat,
						    &entry_name_len,
						    &attributes))
			continue;

		skipped++;
	}

	if (offset > 0 && skipped < offset)
		return ISOBUSFS_ERR_END_OF_FILE;

	return ISOBUSFS_ERR_SUCCESS;
}

/**
 * isobusfs_srv_read_directory() - Read directory entries into a response buffer.
 * @handle: Directory handle to read.
 * @buffer: Output buffer for directory entries.
 * @max_bytes: Maximum payload bytes allowed in the response.
 * @max_entries: Maximum number of entries to return.
 * @readed_size: Returns payload size in bytes.
 * @entries_read: Returns number of entries serialized.
 *
 * ISO 11783-13:2021 C.3.5.1: directory Count is entry based. This function
 * encodes up to @max_entries entries while respecting @max_bytes.
 *
 * Return: ISOBUSFS_ERR_SUCCESS or a protocol error code.
 */
static int isobusfs_srv_read_directory(struct isobusfs_srv_handles *handle,
				       uint8_t *buffer, size_t max_bytes,
				       uint16_t max_entries,
				       ssize_t *readed_size,
				       uint16_t *entries_read)
{
	DIR *dir = handle->dir;
	struct dirent *entry;
	size_t pos = 0;
	int ret;

	/*
	 * ISO 11783-13:2021 C.3.4.1:
	 * Directory offsets are entry indices, not byte positions.
	 * Seek File sets the offset, and this function advances it by the
	 * entries it reads.
	 * Position the directory stream to the previously stored offset (handle->dir_pos).
	 *
	 * Handling Changes in Directory Contents:
	 * - If the directory contents change between reads (e.g., files/directories added or deleted),
	 *   handle->dir_pos may not point to the expected entry.
	 * - To ensure consistency, implement checks (e.g., compare inode numbers) to verify the correct
	 *   entry position.
	 *
	 * Detecting End of Directory:
	 * - If readdir() returns NULL before reaching handle->dir_pos, it indicates the end of the
	 *   directory with no more entries to read.
	 * - This situation should be handled appropriately, such as by resetting handle->dir_pos and
	 *   either returning an error or restarting from the beginning of the directory, depending
	 *   on the application's requirements.
	 */
	if (handle->dir_pos < 0) {
		pr_err("Directory handle in invalid state (pos=%d)\n",
		       handle->dir_pos);
		return ISOBUSFS_ERR_INVALID_HANDLE;
	}

	ret = isobusfs_srv_dir_skip_entries(handle, handle->dir_pos);
	if (ret != ISOBUSFS_ERR_SUCCESS)
		return ret;

	/*
	 * Directory Entry Layout (ISO 11783-13:2021 B.21):
	 * This loop reads directory entries and encodes them into a buffer.
	 * Each entry in the buffer follows the format specified in ISO 11783-13:2021.
	 *
	 * The layout of each directory entry in the buffer is as follows:
	 * - Byte 1: Filename Length (as per ISO 11783-13:2021 B.22).
	 *   Represents the length of the filename that follows.
	 *
	 * - Byte 2–n: Filename (as per ISO 11783-13:2021 B.23).
	 *   The actual name of the file or directory.
	 *
	 * - Byte n + 1: Attributes (as per ISO 11783-13:2021 B.15).
	 *
	 * - Bytes n + 2, n + 3: File Date (as per ISO 11783-13:2021 B.24).
	 *   Encoded file date, using a 16-bit format derived from file_stat.st_mtime.
	 *
	 * - Bytes n + 4, n + 5: File Time (as per ISO 11783-13:2021 B.25).
	 *   Encoded file time, using a 16-bit format derived from file_stat.st_mtime.
	 *
	 * - Bytes n + 6 … n + 9: Size (as per ISO 11783-13:2021 B.26).
	 *   The size of the file in bytes, encoded in a 32-bit little-endian format.
	 *
	 * The handle->dir_pos is incremented after processing each entry, marking
	 * the current position in the directory stream for subsequent reads.
	 */
	*entries_read = 0;
	while ((entry = readdir(dir)) != NULL &&
	       (*entries_read) < max_entries) {
		size_t entry_name_len, entry_total_len;
		__le16 file_date, file_time;
		struct stat file_stat;
		uint8_t attributes = 0;
		__le32 size;

		if (!isobusfs_srv_dir_entry_visible(handle, entry, &file_stat,
						    &entry_name_len,
						    &attributes))
			continue;

		entry_total_len = 1 + entry_name_len + 1 + 2 + 2 + 4;

		if (pos + entry_total_len > max_bytes)
			break;

		buffer[pos++] = (uint8_t)entry_name_len;

		memcpy(buffer + pos, entry->d_name, entry_name_len);
		pos += entry_name_len;

		buffer[pos++] = attributes;

		file_date = htole16(convert_to_file_date(file_stat.st_mtime));
		memcpy(buffer + pos, &file_date, sizeof(file_date));
		pos += sizeof(file_date);

		file_time = htole16(convert_to_file_time(file_stat.st_mtime));
		memcpy(buffer + pos, &file_time, sizeof(file_time));
		pos += sizeof(file_time);

		size = htole32(file_stat.st_size);
		memcpy(buffer + pos, &size, sizeof(size));
		pos += sizeof(size);
		(*entries_read)++;
	}

	*readed_size = pos;
	handle->dir_pos += *entries_read;
	return ISOBUSFS_ERR_SUCCESS;
}

static int isobusfs_srv_fa_rf_req(struct isobusfs_srv_priv *priv,
				  struct isobusfs_msg *msg)
{
	uint8_t res_fail[8] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
	struct isobusfs_read_file_response *res;
	struct isobusfs_srv_handles *handle;
	struct isobusfs_srv_client *client;
	struct isobusfs_fa_readf_req *req;
	ssize_t readed_size = 0;
	uint16_t entries_read = 0;
	uint8_t error_code = 0;
	ssize_t send_size;
	bool res_allocated = false;
	size_t alloc_size;
	size_t max_bytes = 0;
	uint16_t count = 0;
	int ret = 0;
	bool is_dir = false;

	req = (struct isobusfs_fa_readf_req *)msg->buf;
	count = le16toh(req->count);
	res = (struct isobusfs_read_file_response *)&res_fail[0];

	pr_debug("< rx: Read File Request. tan: %d, handle: %d, count: %d",
		 req->tan, req->handle, count);
	/* C.3.5.1 Read File, General:
	 * The requested data (excluding the other parameters) is sent in
	 * the response (up to 1 780 bytes when TP is used, up to 65 530 bytes
	 * when ETP is used). The number of data bytes read can be less than
	 * requested if the end of the file is reached.
	 * TODO: currently we are not able to detect support transport mode,
	 * so ETP is assumed.
	 */
	client = isobusfs_srv_get_client_by_msg(priv, msg);
	if (!client) {
		pr_warn("client not found");
		error_code = ISOBUSFS_ERR_OTHER;
		goto send_response;
	}

	handle = isobusfs_srv_get_client_handle(priv, client, req->handle);
	if (!handle) {
		pr_warn("failed to find file with handle: %x", req->handle);
		error_code = ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND;
		goto send_response;
	}

	/* Determine whether to read a file or a directory */
	if (handle->dir) {
		/* ISO 11783-13:2021 C.3.5.1: count is entry count for directories. */
		is_dir = true;
		max_bytes = ISOBUSFS_MAX_DATA_LENGH;
	} else {
		if (count > ISOBUSFS_MAX_DATA_LENGH)
			count = ISOBUSFS_MAX_DATA_LENGH;
		max_bytes = count;
	}

	/* the response is padded to ISOBUSFS_MIN_TRANSFER_LENGH (see below) */
	alloc_size = sizeof(*res) + max_bytes;
	if (alloc_size < ISOBUSFS_MIN_TRANSFER_LENGH)
		alloc_size = ISOBUSFS_MIN_TRANSFER_LENGH;

	res = malloc(alloc_size);
	if (!res) {
		pr_warn("failed to allocate memory");
		res = (struct isobusfs_read_file_response *)&res_fail[0];
		error_code = ISOBUSFS_ERR_OUT_OF_MEM;
		goto send_response;
	}
	res_allocated = true;

	if (is_dir) {
		ret = isobusfs_srv_read_directory(handle, res->data, max_bytes,
						  count, &readed_size,
						  &entries_read);
	} else {
		ret = isobusfs_srv_read_file(handle, res->data, count,
					     &readed_size);
	}

	if (ret != ISOBUSFS_ERR_SUCCESS) {
		error_code = ret;
		readed_size = 0;
		entries_read = 0;
	} else if (count != 0 &&
		   ((is_dir && entries_read == 0) ||
		    (!is_dir && readed_size == 0))) {
		error_code = ISOBUSFS_ERR_END_OF_FILE;
	}

send_response:
	res->fs_function =
		isobusfs_cg_function_to_buf(ISOBUSFS_CG_FILE_ACCESS,
					    ISOBUSFS_FA_F_READ_FILE_RES);
	res->tan = req->tan;
	res->error_code = error_code;
	if (is_dir)
		res->count = htole16(entries_read);
	else
		res->count = htole16(readed_size);

	send_size = sizeof(*res) + readed_size;
	if (send_size < ISOBUSFS_MIN_TRANSFER_LENGH) {
		/* fill the unused bytes with 0xff */
		memset((uint8_t *)res + send_size, 0xff,
		       ISOBUSFS_MIN_TRANSFER_LENGH - send_size);
		send_size = ISOBUSFS_MIN_TRANSFER_LENGH;
	}

	/* send to socket */
	ret = isobusfs_srv_sendto(priv, msg, res, send_size);
	if (ret < 0) {
		pr_warn("can't send Read File Response");
		goto free_res;
	}

	pr_debug("> tx: Read File Response. Error code: %d (%s), read size: %zd",
		 error_code, isobusfs_error_to_str(error_code), readed_size);

free_res:
	if (res_allocated)
		free(res);
	return ret;
}

static int isobusfs_srv_seek(struct isobusfs_srv_priv *priv,
			     struct isobusfs_srv_handles *handle, int32_t offset,
			     uint8_t position_mode)
{
	int whence;
	off_t offs;

	switch (position_mode) {
	case ISOBUSFS_FA_SEEK_SET:
		whence = SEEK_SET;
		if (offset < 0) {
			pr_warn("Invalid offset. Offset must be positive.");
			return ISOBUSFS_ERR_INVALID_REQUESTED_LENGHT;
		}
		break;
	case ISOBUSFS_FA_SEEK_CUR:
		whence = SEEK_CUR;
		if (offset < 0 && handle->offset < -offset) {
			pr_warn("Invalid offset. Negative offset is too big.");
			return ISOBUSFS_ERR_INVALID_REQUESTED_LENGHT;
		}
		break;
	case ISOBUSFS_FA_SEEK_END:
		whence = SEEK_END;
		if (offset > 0) {
			pr_warn("Invalid offset. Offset must be negative");
			return ISOBUSFS_ERR_INVALID_REQUESTED_LENGHT;
		}
		break;
	default:
		pr_warn("invalid position mode");
		return ISOBUSFS_ERR_OTHER;
	}

	/* seek file */
	offs = lseek(handle->fd, offset, whence);
	if (offs < 0) {
		pr_warn("Failed to seek file");

		switch (offs) {
		case EBADF:
			return ISOBUSFS_ERR_INVALID_HANDLE;
		case EINVAL:
			return ISOBUSFS_ERR_INVALID_REQUESTED_LENGHT;
		case ENXIO:
			return ISOBUSFS_ERR_END_OF_FILE;
		case EOVERFLOW:
			return ISOBUSFS_ERR_OUT_OF_MEM;
		case ESPIPE:
			return ISOBUSFS_ERR_ACCESS_DENIED;
		default:
			return ISOBUSFS_ERR_OTHER;
		}
	}

	handle->offset = offs;

	return ISOBUSFS_ERR_SUCCESS;
}

/**
 * isobusfs_srv_seek_directory() - Seek a directory by entry index.
 * @handle: Directory handle to seek.
 * @offset: Entry index to seek to.
 *
 * ISO 11783-13:2021 C.3.4.1 defines directory offsets as entry indices.
 *
 * Return: ISOBUSFS_ERR_SUCCESS or a protocol error code.
 */
static int isobusfs_srv_seek_directory(struct isobusfs_srv_handles *handle,
				       int32_t offset)
{
	int32_t current_pos = handle->dir_pos;
	int ret;

	if (!handle->dir)
		return ISOBUSFS_ERR_OTHER;

	/* Check if handle is in valid state */
	if (current_pos < 0) {
		pr_err("Cannot seek directory in invalid state (pos=%d)\n",
		       current_pos);
		return ISOBUSFS_ERR_INVALID_HANDLE;
	}

	/* Validate requested offset */
	if (offset < 0) {
		pr_err("Invalid seek offset: %d\n", offset);
		return ISOBUSFS_ERR_INVALID_REQUESTED_LENGHT;
	}

	/*
	 * ISO 11783-13:2021 C.3.4.1:
	 * Directory offsets are entry indices. If we fail to seek, restore
	 * the previous entry position since the position shall not change on error.
	 */
	ret = isobusfs_srv_dir_skip_entries(handle, offset);
	if (ret != ISOBUSFS_ERR_SUCCESS) {
		int restore_ret;

		restore_ret = isobusfs_srv_dir_skip_entries(handle, current_pos);
		if (restore_ret != ISOBUSFS_ERR_SUCCESS) {
			pr_warn("Failed to restore directory position after seek failure: %d -> %d",
				current_pos, restore_ret);
			/* Directory stream is now in undefined state.
			 * Mark position as invalid.
			 */
			handle->dir_pos = -1;
		}
		return ret;
	}

	handle->dir_pos = offset;

	return ISOBUSFS_ERR_SUCCESS;
}

static int isobusfs_srv_fa_sf_req(struct isobusfs_srv_priv *priv,
				  struct isobusfs_msg *msg)
{
	struct isobusfs_fa_seekf_res res = {0};
	struct isobusfs_srv_client *client;
	struct isobusfs_fa_seekf_req *req;
	struct isobusfs_srv_handles *handle;
	int32_t offset_out = 0;
	uint8_t error_code = 0;
	int ret;

	req = (struct isobusfs_fa_seekf_req *)msg->buf;
	pr_debug("< rx: Seek File Request. Handle: %x, offset: %d, position mode: %d",
		 req->handle, le32toh(req->offset), req->position_mode);

	client = isobusfs_srv_get_client_by_msg(priv, msg);
	if (!client) {
		pr_warn("client not found");
		error_code = ISOBUSFS_ERR_OTHER;
		goto send_response;
	}

	handle = isobusfs_srv_get_client_handle(priv, client, req->handle);
	if (!handle) {
		pr_warn("failed to find handle: %x", req->handle);
		error_code = ISOBUSFS_ERR_INVALID_HANDLE;
		goto send_response;
	}

	if (handle->dir) {
		error_code = isobusfs_srv_seek_directory(handle,
							 le32toh(req->offset));
		res.position = htole32(handle->dir_pos);
	} else {
		error_code = isobusfs_srv_seek(priv, handle, le32toh(req->offset),
					       req->position_mode);
		res.position = htole32(handle->offset);
	}

send_response:
	res.fs_function =
		isobusfs_cg_function_to_buf(ISOBUSFS_CG_FILE_ACCESS,
					    ISOBUSFS_FA_F_SEEK_FILE_RES);
	res.tan = req->tan;
	res.error_code = error_code;
	res.reserved = 0xff;

	/* send to socket */
	ret = isobusfs_srv_sendto(priv, msg, &res, sizeof(res));
	if (ret < 0) {
		pr_warn("can't send seek file response");
		return ret;
	}

	pr_debug("> tx: Seek File Response. Error code: %d, offset: %d",
		 error_code, offset_out);

	return 0;
}

static int isobusfs_srv_fa_cf_req(struct isobusfs_srv_priv *priv,
				  struct isobusfs_msg *msg)
{
	struct isobusfs_close_file_request *req;
	struct isobusfs_close_file_res res;
	struct isobusfs_srv_client *client;
	uint8_t error_code = 0;
	int ret;

	req = (struct isobusfs_close_file_request *)msg->buf;

	client = isobusfs_srv_get_client_by_msg(priv, msg);
	if (!client) {
		pr_warn("client not found");
		error_code = ISOBUSFS_ERR_OTHER;
		goto send_response;
	}

	ret = isobusfs_srv_release_handle(priv, client, req->handle);
	if (ret < 0) {
		pr_warn("failed to release handle: %x", req->handle);
		switch (ret) {
		case -ENOENT:
			error_code = ISOBUSFS_ERR_FILE_ORPATH_NOT_FOUND;
			break;
		default:
			error_code = ISOBUSFS_ERR_OTHER;
		}
	}

send_response:
	res.fs_function =
		isobusfs_cg_function_to_buf(ISOBUSFS_CG_FILE_ACCESS,
					    ISOBUSFS_FA_F_CLOSE_FILE_RES);
	res.tan = req->tan;
	res.error_code = error_code;
	memset(&res.reserved[0], 0xff, sizeof(res.reserved));

	/* send to socket */
	ret = isobusfs_srv_sendto(priv, msg, &res, sizeof(res));
	if (ret < 0) {
		pr_warn("can't send current directory response");
		goto err;
	}

	pr_debug("> tx: Close File Response. Error code: %d", error_code);

err:
	return ret;
}

/* Command group: file access */
int isobusfs_srv_rx_cg_fa(struct isobusfs_srv_priv *priv,
			  struct isobusfs_msg *msg)
{
	int func = isobusfs_buf_to_function(msg->buf);
	int ret = 0;

	switch (func) {
	case ISOBUSFS_FA_F_OPEN_FILE_REQ:
		ret = isobusfs_srv_fa_open_file_req(priv, msg);
		break;
	case ISOBUSFS_FA_F_CLOSE_FILE_REQ:
		ret = isobusfs_srv_fa_cf_req(priv, msg);
		break;
	case ISOBUSFS_FA_F_READ_FILE_REQ:
		ret = isobusfs_srv_fa_rf_req(priv, msg);
		break;
	case ISOBUSFS_FA_F_SEEK_FILE_REQ:
		ret = isobusfs_srv_fa_sf_req(priv, msg);
		break;
	case ISOBUSFS_FA_F_WRITE_FILE_REQ: /* fall through */
	default:
		pr_warn("%s: unsupported function: %i", __func__, func);
		isobusfs_srv_send_error(priv, msg,
					ISOBUSFS_ERR_FUNC_NOT_SUPPORTED);
	}

	return ret;
}
