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
 *     gcc -Wall service_ll.c `pkg-config fuse3 --cflags --libs` -o service_ll
 *
 * Note: If the pkg-config command fails due to the absence of the fuse3.pc
 *     file, you should configure the path to the fuse3.pc file in the
 *     PKG_CONFIG_PATH variable.
 *
 * ## Source code ##
 * \include service_ll.c
 */

#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 19)

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <fuse_lowlevel.h>
#include <fuse_service.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <assert.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include "util.h"
#include "single_file.h"

struct service_ll {
	struct fuse_session *se;
	char *device;
	struct fuse_service *service;
	int fusedev_fd;

	/* really booleans */
	int debug;
};

static struct service_ll ll = {
};

static void service_ll_init(void *userdata, struct fuse_conn_info *conn)
{
	(void)userdata;

	conn->time_gran = 1;
}

static void service_ll_fsync(fuse_req_t req, fuse_ino_t ino, int datasync,
			       struct fuse_file_info *fp)
{
	int ret = 0;

	(void)datasync;
	(void)fp;

	if (ino == single_file_ino) {
		ret = fsync(single_file.backing_fd);
		if (ret)
			ret = -errno;
	}

	fuse_reply_err(req, ret);
}

static void service_ll_read(fuse_req_t req, fuse_ino_t ino, size_t count,
			    off_t pos, struct fuse_file_info *fp)
{
	void *buf = NULL;
	ssize_t got;
	int ret;

	if (ino != single_file_ino) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count);

	if (!single_file.allow_dio && fp->direct_io) {
		ret = ENOSYS;
		goto out_reply;
	}

	buf = malloc(count);
	if (!buf) {
		ret = ENOMEM;
		goto out_reply;
	}

	got = pread(single_file.backing_fd, buf, count, pos);
	if (got < 0) {
		ret = -errno;
		goto out_reply;
	}

	fuse_reply_buf(req, buf, got);
	goto out_buf;

out_reply:
	fuse_reply_err(req, ret);
out_buf:
	free(buf);
}

static void service_ll_write(fuse_req_t req, fuse_ino_t ino, const char *buf,
			     size_t count, off_t pos,
			     struct fuse_file_info *fp)
{
	ssize_t got;
	int ret;

	if (ino != single_file_ino) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count);

	if (!single_file.allow_dio && fp->direct_io) {
		ret = ENOSYS;
		goto out_reply;
	}

	if (pos >= single_file.isize) {
		ret = EFBIG;
		goto out_reply;
	}

	if (pos >= single_file.isize - count)
		count = single_file.isize - pos;

	got = pwrite(single_file.backing_fd, buf, count, pos);
	if (got < 0) {
		ret = -errno;
		goto out_reply;
	}

	if (single_file.sync) {
		ret = fsync(single_file.backing_fd);
		if (ret < 0) {
			ret = -errno;
			goto out_reply;
		}
	}

	fuse_reply_write(req, got);
	return;

out_reply:
	fuse_reply_err(req, ret);
}

static const struct fuse_lowlevel_ops service_ll_oper = {
	.lookup		= single_file_lookup,
	.getattr	= single_file_getattr,
	.setattr	= single_file_setattr,
	.readdir	= single_file_readdir,
	.open		= single_file_open,
	.statfs		= single_file_statfs,
	.statx		= single_file_statx,

	.init		= service_ll_init,
	.fsync		= service_ll_fsync,
	.read		= service_ll_read,
	.write		= service_ll_write,
};

enum {
	SERVICE_LL_SIZE,
	SERVICE_LL_BLOCKSIZE,
};

#define SERVICE_LL_OPT(t, p, v) { t, offsetof(struct service_ll, p), v }

static struct fuse_opt service_ll_opts[] = {
	SERVICE_LL_OPT("debug",		debug,			1),
	SINGLE_FILE_OPT_KEYS,
	FUSE_OPT_END
};

static int service_ll_opt_proc(void *data, const char *arg, int key,
				 struct fuse_args *outargs)
{
	if (single_file_opt_proc(data, arg, key, outargs) == 0)
		return 0;

	switch (key) {
	case FUSE_OPT_KEY_NONOPT:
		if (!ll.device) {
			ll.device = strdup(arg);
			return 0;
		}
		return 1;
	}

	return 1;
}

static int service_get_config(void)
{
	int open_flags = (single_file.ro ? O_RDONLY : O_RDWR) | O_EXCL;
	int ret;

again:
	if (single_file.blocksize)
		ret = fuse_service_request_blockdev(ll.service, ll.device,
						    open_flags, 0, 0,
						    single_file.blocksize);
	else
		ret = fuse_service_request_file(ll.service, ll.device,
						open_flags, 0, 0);
	if (ret)
		return ret;

	ret = fuse_service_receive_file(ll.service, ll.device, &single_file.backing_fd);
	if (ret)
		return ret;

	if (single_file.backing_fd < 0 &&
	    (errno == EPERM || errno == EACCES) &&
	    (open_flags & O_ACCMODE) != O_RDONLY) {
		open_flags = O_RDONLY | O_EXCL;
		goto again;
	}

	if (single_file.backing_fd < 0) {
		printf("%s: opening device: %s.\n", ll.device,
		       strerror(errno));
		return -1;
	}

	ret = fuse_service_finish_file_requests(ll.service);
	if (ret)
		return ret;

	ll.fusedev_fd = fuse_service_take_fusedev(ll.service);
	return 0;
}


int main(int argc, char *argv[])
{
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	struct fuse_cmdline_opts opts;
	struct fuse_loop_config *config;
	struct stat statbuf;
	unsigned long long bdev_size;
	int lbasize;
	int ret = -1;

	if (fuse_service_accept(&ll.service) != 0) {
		printf("service acceptance failed\n");
		return 1;
	}
	if (!fuse_service_accepted(ll.service)) {
		printf("service not accepted\n");
		return 1;
	}
	fuse_service_append_args(ll.service, &args);

	if (fuse_opt_parse(&args, &ll, service_ll_opts,
			   service_ll_opt_proc) != 0) {
		printf("parsing existing cli options failed\n");
		return 1;
	}
	if (fuse_service_parse_cmdline_opts(&args, &opts) != 0) {
		printf("parsing service cli options failed\n");
		return 1;
	}

	if (opts.show_help) {
		printf("usage: %s [options] <mountpoint>\n\n", argv[0]);
		fuse_cmdline_help();
		fuse_lowlevel_help();
		ret = 0;
		goto err_out1;
	} else if (opts.show_version) {
		printf("FUSE library version %s\n", fuse_pkgversion());
		fuse_lowlevel_version();
		ret = 0;
		goto err_out1;
	}

	if (opts.mountpoint == NULL || !ll.device) {
		printf("usage: %s [options] <device> <mountpoint>\n", argv[0]);
		printf("       %s --help\n", argv[0]);
		ret = 1;
		goto err_out1;
	}

	ret = service_get_config();
	if (ret) {
		printf("could not get service config: %s\n", strerror(-errno));
		ret = -1;
		goto err_out1;
	}

	if (!single_file.blocksize)
		single_file.blocksize = sysconf(_SC_PAGESIZE);

	ret = fstat(single_file.backing_fd, &statbuf);
	if (ret) {
		perror(ll.device);
		ret = -1;
		goto err_out1;
	}

	if (S_ISBLK(statbuf.st_mode)) {
		ret = ioctl(single_file.backing_fd, BLKSSZGET, &lbasize);
		if (ret) {
			perror(ll.device);
			ret = -1;
			goto err_out1;
		}

		ret = ioctl(single_file.backing_fd, BLKGETSIZE64, &bdev_size);
		if (ret) {
			perror(ll.device);
			ret = -1;
			goto err_out1;
		}
	} else {
		lbasize = statbuf.st_blksize;
		bdev_size = statbuf.st_size;
	}
	if (lbasize > single_file.blocksize) {
		fprintf(stderr, "%s: lba size %u smaller than blocksize %u\n",
		       ll.device, lbasize, single_file.blocksize);
		ret = -1;
		goto err_out1;
	}
	if (single_file.isize % single_file.blocksize > 0) {
		fprintf(stderr, "%s: size parameter %llu not congruent with blocksize %u\n",
			ll.device, (unsigned long long)single_file.isize,
			single_file.blocksize);
		ret = -1;
		goto err_out1;
	}
	if (single_file.isize > bdev_size) {
		fprintf(stderr, "%s: block device size %llu smaller than size param %llu\n",
			ll.device, bdev_size,
			(unsigned long long)single_file.isize);
		ret = -1;
		goto err_out1;
	}
	if (!single_file.isize)
		single_file.isize = bdev_size;
	single_file.isize = round_down(single_file.isize, single_file.blocksize);
	single_file.blocks = single_file.isize / single_file.blocksize;

	ll.se = fuse_session_new(&args, &service_ll_oper,
				 sizeof(service_ll_oper), NULL);
	if (ll.se == NULL)
		goto err_out1;

	if (fuse_set_signal_handlers(ll.se) != 0)
		goto err_out2;

	if (fuse_service_session_mount(ll.service, ll.se, &opts) != 0) {
		printf("%s: could not mount fuse filesystem: %s\n",
		       ll.device, strerror(errno));
		ret = -1;
		goto err_out3;
	}

	fuse_service_send_goodbye(ll.service, 0);
	fuse_service_release(ll.service);

	fuse_daemonize(opts.foreground);

	/* Block until ctrl+c or fusermount -u */
	if (opts.singlethread)
		ret = fuse_session_loop(ll.se);
	else {
		config = fuse_loop_cfg_create();
		fuse_loop_cfg_set_clone_fd(config, opts.clone_fd);
		fuse_loop_cfg_set_max_threads(config, opts.max_threads);
		ret = fuse_session_loop_mt(ll.se, config);
		fuse_loop_cfg_destroy(config);
		config = NULL;
	}

	fuse_session_unmount(ll.se);
err_out3:
	fuse_remove_signal_handlers(ll.se);
err_out2:
	fuse_session_destroy(ll.se);
err_out1:
	fuse_service_destroy(&ll.service);
	free(opts.mountpoint);
	free(ll.device);
	close(single_file.backing_fd);
	fuse_opt_free_args(&args);
	return fuse_service_exit(ret);
}
