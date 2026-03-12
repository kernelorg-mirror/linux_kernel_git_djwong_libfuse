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

static const char *filename = "single_file";

struct service_hl {
	char *device;
	struct fuse_service *service;
	int fusedev_fd;

	int backing_fd;

	uint64_t isize;
	uint64_t blocks;

	unsigned int blocksize;

	mode_t mode;

	/* really booleans */
	int ro;
	int debug;
};

static struct service_hl hl = {
	.fusedev_fd = -1,
	.backing_fd = -1,
	.mode = S_IFREG | 0444,
};

static void *service_hl_init(struct fuse_conn_info *conn,
			struct fuse_config *cfg)
{
	(void) conn;
	cfg->kernel_cache = 1;

	return NULL;
}

static int service_hl_getattr(const char *path, struct stat *stbuf,
			 struct fuse_file_info *fi)
{
	(void) fi;
	int res = 0;

	memset(stbuf, 0, sizeof(struct stat));
	if (strcmp(path, "/") == 0) {
		stbuf->st_mode = S_IFDIR | 0755;
		stbuf->st_nlink = 2;
	} else if (strcmp(path + 1, filename) == 0) {
		stbuf->st_mode = hl.mode;
		stbuf->st_nlink = 1;
		stbuf->st_size = hl.isize;
	} else
		res = -ENOENT;

	return res;
}

static int service_hl_readdir(const char *path, void *buf, fuse_fill_dir_t filler,
			 off_t offset, struct fuse_file_info *fi,
			 enum fuse_readdir_flags flags)
{
	(void) offset;
	(void) fi;
	(void) flags;

	if (strcmp(path, "/") != 0)
		return -ENOENT;

	filler(buf, ".", NULL, 0, FUSE_FILL_DIR_DEFAULTS);
	filler(buf, "..", NULL, 0, FUSE_FILL_DIR_DEFAULTS);
	filler(buf, filename, NULL, 0, FUSE_FILL_DIR_DEFAULTS);

	return 0;
}

static int service_hl_open(const char *path, struct fuse_file_info *fi)
{
	if (strcmp(path + 1, filename) != 0)
		return -ENOENT;

	if (hl.ro && (fi->flags & O_ACCMODE) != O_RDONLY)
		return -EACCES;

	return 0;
}

static int service_hl_fsync(const char *path, int datasync,
			    struct fuse_file_info *fp)
{
	int ret = 0;

	(void)datasync;
	(void)fp;

	if (!strcmp(path + 1, filename)) {
		ret = fsync(hl.backing_fd);
		if (ret)
			return -errno;
	}

	return 0;
}

static int service_hl_statfs(const char *path, struct statvfs *buf)
{
	(void)path;

	buf->f_bsize = hl.blocksize;
	buf->f_frsize = 0;
	buf->f_blocks = hl.blocks;
	buf->f_bfree = 0;
	buf->f_bavail = buf->f_bfree;
	buf->f_files = 1;
	buf->f_ffree = 0;
	buf->f_favail = 0;
	buf->f_fsid = 0xBAD00L;
	buf->f_flag = 0;
	buf->f_namemax = 255;

	return 0;
}

static int service_hl_chmod(const char *path, mode_t mode,
			    struct fuse_file_info *fp)
{
	(void)fp;

	if (strcmp(path + 1, filename))
		return -EIO;

	hl.mode = (hl.mode & ~0xFFF) | (mode & 0xFFF);
	return 0;
}

static int service_hl_read(const char *path, char *buf, size_t count,
			   off_t pos, struct fuse_file_info *fp)
{
	ssize_t got;

	(void)fp;

	if (strcmp(path + 1, filename))
		return -EIO;

	if (hl.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count);

	got = pread(hl.backing_fd, buf, count, pos);
	if (got < 0)
		return -errno;

	return got;
}

static int service_hl_write(const char *path, const char *buf, size_t count,
			    off_t pos, struct fuse_file_info *fp)
{
	ssize_t got;

	(void)fp;

	if (strcmp(path + 1, filename))
		return -EIO;

	if (hl.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count);

	if (pos >= hl.isize)
		return -EFBIG;

	if (pos >= hl.isize - count)
		count = hl.isize - pos;

	got = pwrite(hl.backing_fd, buf, count, pos);
	if (got < 0)
		return -errno;

	return got;
}

static const struct fuse_operations service_hl_oper = {
	.getattr	= service_hl_getattr,
	.readdir	= service_hl_readdir,
	.open		= service_hl_open,
	.statfs		= service_hl_statfs,
	.chmod		= service_hl_chmod,
	.init		= service_hl_init,
	.fsync		= service_hl_fsync,
	.read		= service_hl_read,
	.write		= service_hl_write,
};

enum {
	SERVICE_HL_SIZE,
	SERVICE_HL_BLOCKSIZE,
};

#define SERVICE_HL_OPT(t, p, v) { t, offsetof(struct service_hl, p), v }

static struct fuse_opt service_hl_opts[] = {
	SERVICE_HL_OPT("debug",		debug,			1),
	SERVICE_HL_OPT("ro",		ro,			1),
	SERVICE_HL_OPT("rw",		ro,			0),
	FUSE_OPT_KEY("size=%s",		SERVICE_HL_SIZE),
	FUSE_OPT_KEY("blocksize=%s",	SERVICE_HL_BLOCKSIZE),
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
	case SERVICE_HL_BLOCKSIZE:
		hl.blocksize = strtoul(arg + 10, NULL, 0);
		if (hl.blocksize < 512 || hl.blocksize > INT32_MAX ||
		    (hl.blocksize & (hl.blocksize - 1)) != 0) {
			fprintf(stderr, "%s: block size must be power of two between 512 and 2G.\n",
				arg);
			return -1;
		}

		/* do not pass through to libfuse */
		return 0;
	case SERVICE_HL_SIZE:
		hl.isize = strtoull(arg + 5, NULL, 0);
		if (hl.isize < 1 || (hl.isize & 511) != 0) {
			fprintf(stderr, "%s: size must be multiple of 512 and larger than zero.\n",
				arg + 5);
			return -1;
		}

		/* do not pass through to libfuse */
		return 0;
	default:
		break;
	}

	return 1;
}

static int service_get_config(void)
{
	int open_flags = (hl.ro ? O_RDONLY : O_RDWR) | O_EXCL;
	int fd;
	int ret;

again:
	if (hl.blocksize)
		ret = fuse_service_request_blockdev(hl.service, hl.device,
						    open_flags, 0, 0,
						    hl.blocksize);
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
	hl.backing_fd = fd;

	ret = fuse_service_finish_file_requests(hl.service);
	if (ret)
		return ret;

	hl.fusedev_fd = fuse_service_take_fusedev(hl.service);
	return 0;
}


int main(int argc, char *argv[])
{
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	struct stat statbuf;
	unsigned long long bdev_size;
	int lbasize;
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

	if (!hl.blocksize)
		hl.blocksize = sysconf(_SC_PAGESIZE);

	ret = fstat(hl.backing_fd, &statbuf);
	if (ret) {
		perror(hl.device);
		ret = -1;
		goto err_out1;
	}

	if (S_ISBLK(statbuf.st_mode)) {
		ret = ioctl(hl.backing_fd, BLKSSZGET, &lbasize);
		if (ret) {
			perror(hl.device);
			ret = -1;
			goto err_out1;
		}

		ret = ioctl(hl.backing_fd, BLKGETSIZE64, &bdev_size);
		if (ret) {
			perror(hl.device);
			ret = -1;
			goto err_out1;
		}
	} else {
		lbasize = statbuf.st_blksize;
		bdev_size = statbuf.st_size;
	}
	if (lbasize > hl.blocksize) {
		fprintf(stderr, "%s: lba size %u smaller than blocksize %u\n",
		       hl.device, lbasize, hl.blocksize);
		ret = -1;
		goto err_out1;
	}
	if (hl.isize % hl.blocksize > 0) {
		fprintf(stderr, "%s: size parameter %llu not congruent with blocksize %u\n",
			hl.device, (unsigned long long)hl.isize,
			hl.blocksize);
		ret = -1;
		goto err_out1;
	}
	if (hl.isize > bdev_size) {
		fprintf(stderr, "%s: block device size %llu smaller than size param %llu\n",
			hl.device, bdev_size,
			(unsigned long long)hl.isize);
		ret = -1;
		goto err_out1;
	}
	if (!hl.isize)
		hl.isize = bdev_size;
	hl.isize = round_down(hl.isize, hl.blocksize);
	hl.blocks = hl.isize / hl.blocksize;

	ret = fuse_service_main(hl.service, args.argc, args.argv,
				&service_hl_oper, NULL);

err_out1:
	free(hl.device);
	close(hl.backing_fd);
	fuse_opt_free_args(&args);
	return fuse_service_exit(ret);
}
