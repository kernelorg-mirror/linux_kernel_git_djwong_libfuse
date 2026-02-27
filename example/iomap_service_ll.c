/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2026 Oracle.
 *
 * This program can be distributed under the terms of the GNU GPLv2.
 * See the file GPL2.txt.
 */

/** @file
 *
 * minimal example iomap filesystem using low-level API and systemd service api
 *
 * Compile with:
 *
 *     gcc -Wall iomap_service_ll.c `pkg-config fuse3 --cflags --libs` -o iomap_service_ll
 *
 * Note: If the pkg-config command fails due to the absence of the fuse3.pc
 *     file, you should configure the path to the fuse3.pc file in the
 *     PKG_CONFIG_PATH variable.
 *
 * ## Source code ##
 * \include iomap_service_ll.c
 */

#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 99)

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

struct ioservice_ll {
	struct fuse_session *se;
	char *device;
	struct fuse_service *service;
	int fusedev_fd;

	/* really booleans */
	int debug;
	int iomap_cache;

	int dev_index;
};

static struct ioservice_ll ll = {
	.fusedev_fd = -1,
	.iomap_cache = 1,
};

static void ioservice_ll_init(void *userdata, struct fuse_conn_info *conn)
{
	(void)userdata;

	if (fuse_set_feature_flag(conn, FUSE_CAP_IOMAP))
		single_file.uses_iomap = true;
	conn->time_gran = 1;
}

static void ioservice_ll_fsync(fuse_req_t req, fuse_ino_t ino, int datasync,
			       struct fuse_file_info *fp)
{
	int ret = 0;

	(void)datasync;
	(void)fp;

	if (ino == 2) {
		ret = fsync(single_file.backing_fd);
		if (ret)
			ret = -errno;
	}

	fuse_reply_err(req, ret);
}

static int ioservice_iomap_config_devices(void)
{
	int ret;

	ll.dev_index = fuse_lowlevel_iomap_device_add(ll.se, single_file.backing_fd, 0);
	if (ll.dev_index < 0) {
		ret = -ll.dev_index;
		printf("%s: cannot register iomap dev fd=%d: %s\n",
		       ll.device, single_file.backing_fd, strerror(ret));
		return ret;
	}

	ret = fuse_lowlevel_iomap_set_blocksize(ll.fusedev_fd, ll.dev_index,
						single_file.blocksize);
	if (ret) {
		printf("%s: cannot set block size %d: %s\n",
		       ll.device, single_file.blocksize, strerror(errno));
		return errno;
	}

	return 0;
}

static void ioservice_ll_iomap_config(fuse_req_t req,
				      const struct fuse_iomap_config_params *p,
				      size_t psize)
{
	struct fuse_iomap_config cfg = { };
	int ret;

	(void)p;
	(void)psize;

	cfg.flags |= FUSE_IOMAP_CONFIG_BLOCKSIZE;
	cfg.s_blocksize = single_file.blocksize;

	cfg.flags |= FUSE_IOMAP_CONFIG_MAXBYTES;
	cfg.s_maxbytes = single_file.isize;

	ret = ioservice_iomap_config_devices();
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_config(req, &cfg);
}

static int ioservice_begin_report(off_t pos, uint64_t count, uint32_t opflags,
				  struct fuse_file_iomap *read)
{
	(void)pos;
	(void)count;
	(void)opflags;

	read->offset = 0;
	read->length = fsb_to_b(single_file.blocks);
	read->addr = 0;
	read->dev = ll.dev_index;
	read->type = FUSE_IOMAP_TYPE_MAPPED;

	return 0;
}

static int ioservice_begin_read(off_t pos, uint64_t count, uint32_t opflags,
				struct fuse_file_iomap *read)
{
	return ioservice_begin_report(pos, count, opflags, read);
}

static int ioservice_begin_write(off_t pos, uint64_t count, uint32_t opflags,
				 struct fuse_file_iomap *read)
{
	return ioservice_begin_read(pos, count, opflags, read);
}

static void ioservice_ll_iomap_begin(fuse_req_t req, fuse_ino_t ino,
				     uint64_t dontcare, off_t pos,
				     uint64_t count, uint32_t opflags)
{
	struct fuse_file_iomap read;
	int ret;

	(void)dontcare;

	if (ino != 2) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx opflags 0x%x\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count,
			opflags);

	if (!single_file.allow_dio && (opflags & FUSE_IOMAP_OP_DIRECT)) {
		ret = ENOSYS;
		goto out_reply;
	}

	memset(&read, 0, sizeof(read));

	pthread_mutex_lock(&single_file.lock);
	if (opflags & FUSE_IOMAP_OP_REPORT)
		ret = ioservice_begin_report(pos, count, opflags, &read);
	else if (fuse_iomap_is_write(opflags))
		ret = ioservice_begin_write(pos, count, opflags, &read);
	else
		ret = ioservice_begin_read(pos, count, opflags, &read);
	if (ret)
		goto out_unlock;

	if (ll.debug)
		fprintf(stderr,
"%s: offset 0x%llx length 0x%llx type %u dev %u addr 0x%llx flags 0x%x\n",
			__func__,
			(unsigned long long)read.offset,
			(unsigned long long)read.length,
			read.type,
			read.dev,
			(unsigned long long)read.addr,
			read.flags);

	/* Not filling even the first byte will make the kernel unhappy. */
	if (read.offset > pos || read.offset + read.length <= pos) {
		printf("%s: made bad mapping at pos %llu\n", ll.device,
		       (unsigned long long)pos);
		ret = EIO;
		goto out_unlock;
	}

	/*
	 * For real IO operations, cache the mapping in the kernel so that we
	 * can reuse them for subsequent IO to the same regions.  Don't let
	 * FIEMAP thrash the cache.
	 */
	if (!(opflags & FUSE_IOMAP_OP_REPORT) && ll.iomap_cache) {
		ret = fuse_lowlevel_iomap_upsert_mappings(ll.se, ino, ino,
							  &read, NULL);
		if (ret) {
			ret = -ret;
			goto out_unlock;
		}

		fuse_file_iomap_retry_cache(&read);
	}

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_begin(req, &read, NULL);
}

static const struct fuse_lowlevel_ops ioservice_ll_oper = {
	.lookup		= single_file_lookup,
	.getattr	= single_file_getattr,
	.setattr	= single_file_setattr,
	.readdir	= single_file_readdir,
	.open		= single_file_open,
	.statfs		= single_file_statfs,
	.statx		= single_file_statx,

	.init		= ioservice_ll_init,
	.fsync		= ioservice_ll_fsync,
	.iomap_config	= ioservice_ll_iomap_config,
	.iomap_begin	= ioservice_ll_iomap_begin,
};

#define IOMAP_SERVICE_LL_OPT(t, p, v) { t, offsetof(struct ioservice_ll, p), v }

static struct fuse_opt ioservice_ll_opts[] = {
	IOMAP_SERVICE_LL_OPT("debug",		debug,			1),
	IOMAP_SERVICE_LL_OPT("iomap_cache",	iomap_cache,		1),
	IOMAP_SERVICE_LL_OPT("noiomap_cache",	iomap_cache,		0),
	SINGLE_FILE_OPT_KEYS,
	FUSE_OPT_END
};

static int ioservice_ll_opt_proc(void *data, const char *arg, int key,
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

static int ioservice_get_config(void)
{
	int open_flags = (single_file.ro ? O_RDONLY : O_RDWR) | O_EXCL;
	int ret;

again:
	ret = fuse_service_request_file(ll.service, ll.device, open_flags, 0,
					FUSE_SERVICE_REQUEST_FILE_TRYLOOP);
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
	int error;
	int ret = -1;

	single_file_name = "svc_bdev";
	single_file.blocksize = sysconf(_SC_PAGESIZE);

	if (fuse_service_accept(&ll.service) != 0) {
		printf("service acceptance failed\n");
		return 1;
	}
	if (!fuse_service_accepted(ll.service)) {
		printf("service not accepted\n");
		return 1;
	}
	fuse_service_append_args(ll.service, &args);

	if (fuse_opt_parse(&args, &ll, ioservice_ll_opts,
			   ioservice_ll_opt_proc) != 0) {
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

	ret = ioservice_get_config();
	if (ret) {
		printf("could not get service config: %s\n", strerror(-errno));
		ret = -1;
		goto err_out1;
	}

	ret = fuse_service_configure_iomap(ll.service, true, &error);
	if (ret) {
		printf("%s: mount helper could not enable iomap\n",
		       ll.device);
		ret = -1;
		goto err_out1;
	}
	if (error) {
		printf("%s: mount helper could not enable iomap: %s\n",
		       ll.device, strerror(error));
		ret = -1;
		goto err_out1;
	}

	ret = fstat(single_file.backing_fd, &statbuf);
	if (ret) {
		perror(ll.device);
		ret = -1;
		goto err_out1;
	}

	if (!S_ISBLK(statbuf.st_mode)) {
		printf("%s: not a block device\n", ll.device);
		ret = -1;
		goto err_out1;
	}

	ret = ioctl(single_file.backing_fd, BLKSSZGET, &lbasize);
	if (ret) {
		perror(ll.device);
		ret = -1;
		goto err_out1;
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

	ret = ioctl(single_file.backing_fd, BLKGETSIZE64, &bdev_size);
	if (ret) {
		perror(ll.device);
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

	ll.se = fuse_session_new(&args, &ioservice_ll_oper,
				 sizeof(ioservice_ll_oper), NULL);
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

	/*
	 * If we're being run as a service, the return code must fit the LSB
	 * init script action error guidelines, which is to say that we
	 * compress all errors to 1 ("generic or unspecified error", LSB 5.0
	 * section 22.2) and hope the admin will scan the log for what actually
	 * happened.
	 *
	 * We have to sleep 2 seconds here because journald uses the pid to
	 * connect our log messages to the systemd service.  This is critical
	 * for capturing all the log messages if fuse4fs fails, because any
	 * program scraping the journalctl output needs to see all of our
	 * output.
	 */
	sleep(2);
	return ret ? EXIT_FAILURE : EXIT_SUCCESS;
}
