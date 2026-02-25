/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2026 Oracle.
 *
 * This program can be distributed under the terms of the GNU GPLv2.
 * See the file GPL2.txt.
 */

/** @file
 *
 * minimal example filesystem using low-level API and systemd service api
 *
 * Compile with:
 *
 *     gcc -Wall service_hl.c `pkg-config fuse3 --cflags --libs` -o service_hl
 *
 * Note: If the pkg-config command fails due to the absence of the fuse3.pc
 *     file, you should configure the path to the fuse3.pc file in the
 *     PKG_CONFIG_PATH variable.
 *
 * ## Source code ##
 * \include service_hl.c
 */

#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 19)

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <fuse.h>
#include <fuse_service.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <assert.h>
#include <pthread.h>
#include <stddef.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include "util.h"
#define USE_SINGLE_FILE_HL_API
#include "single_file.h"

struct service_hl {
	char *device;
	struct fuse_service *service;

	/* really booleans */
	int debug;
};

static struct service_hl hl;

static void *service_hl_init(struct fuse_conn_info *conn,
			struct fuse_config *cfg)
{
	(void) conn;
	cfg->kernel_cache = 1;

	return NULL;
}

static int service_hl_read(const char *path, char *buf, size_t count,
			   off_t pos, struct fuse_file_info *fp)
{
	ssize_t got;

	(void)fp;

	if (!is_single_file_path(path))
		return -EIO;

	if (hl.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count);

	got = pread(single_file.backing_fd, buf, count, pos);
	if (got < 0)
		return -errno;

	return got;
}

static int service_hl_write(const char *path, const char *buf, size_t count,
			    off_t pos, struct fuse_file_info *fp)
{
	ssize_t got;

	(void)fp;

	if (!is_single_file_path(path))
		return -EIO;

	if (hl.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count);

	if (pos >= single_file.isize)
		return -EFBIG;

	if (pos >= single_file.isize - count)
		count = single_file.isize - pos;

	got = pwrite(single_file.backing_fd, buf, count, pos);
	if (got < 0)
		return -errno;

	return got;
}

static const struct fuse_operations service_hl_oper = {
	.getattr	= single_file_hl_getattr,
	.readdir	= single_file_hl_readdir,
	.open		= single_file_hl_open,
	.statfs		= single_file_hl_statfs,
	.chmod		= single_file_hl_chmod,
	.utimens	= single_file_hl_utimens,
	.fsync		= single_file_hl_fsync,

	.init		= service_hl_init,
	.read		= service_hl_read,
	.write		= service_hl_write,
};

#define SERVICE_HL_OPT(t, p, v) { t, offsetof(struct service_hl, p), v }

static struct fuse_opt service_hl_opts[] = {
	SERVICE_HL_OPT("debug",		debug,			1),
	SINGLE_FILE_OPT_KEYS,
	FUSE_OPT_END
};

static int service_hl_opt_proc(void *data, const char *arg, int key,
			       struct fuse_args *outargs)
{
	(void)data;
	(void)outargs;

	switch (key) {
	case FUSE_OPT_KEY_NONOPT:
		if (!hl.device) {
			hl.device = strdup(arg);
			return 0;
		}
		return 1;
	default:
		break;
	}

	return 1;
}

static int service_get_config(void)
{
	int open_flags = (single_file.ro ? O_RDONLY : O_RDWR) | O_EXCL;
	int fd;
	int ret;

again:
	if (single_file.blocksize)
		ret = fuse_service_request_blockdev(hl.service, hl.device,
						    open_flags, 0, 0,
						    single_file.blocksize);
	else
		ret = fuse_service_request_file(hl.service, hl.device,
						open_flags, 0, 0);
	if (ret)
		return ret;

	ret = fuse_service_receive_file(hl.service, hl.device, &fd);
	if (ret)
		return ret;

	if (fd < 0 &&
	    (errno == EPERM || errno == EACCES) &&
	    (open_flags & O_ACCMODE) != O_RDONLY) {
		open_flags = O_RDONLY | O_EXCL;
		goto again;
	}

	if (fd < 0) {
		printf("%s: opening device: %s.\n", hl.device,
		       strerror(-fd));
		return -1;
	}
	single_file.backing_fd = fd;

	return fuse_service_finish_file_requests(hl.service);
}


int main(int argc, char *argv[])
{
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	int ret = -1;

	if (fuse_service_accept(&hl.service) != 0) {
		printf("service acceptance failed\n");
		return 1;
	}
	if (!fuse_service_accepted(hl.service)) {
		printf("service not accepted\n");
		return 1;
	}
	if (fuse_service_append_args(hl.service, &args)) {
		printf("service args not appended\n");
		return 1;
	}

	if (fuse_opt_parse(&args, &hl, service_hl_opts,
			   service_hl_opt_proc) != 0) {
		printf("parsing existing cli options failed\n");
		return 1;
	}

	ret = service_get_config();
	if (ret) {
		printf("could not get service config: %s\n", strerror(-errno));
		ret = -1;
		goto err_out1;
	}

	ret = single_file_configure(hl.device, 0, NULL, NULL);
	if (ret) {
		ret = -1;
		goto err_out1;
	}

	fuse_service_expect_mount_mode(hl.service, S_IFDIR);

	ret = fuse_service_main(hl.service, args.argc, args.argv,
				&service_hl_oper, NULL);

err_out1:
	free(hl.device);
	single_file_close();
	fuse_opt_free_args(&args);
	return fuse_service_exit(ret);
}
