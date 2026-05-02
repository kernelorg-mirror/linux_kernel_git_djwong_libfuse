/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2026 Oracle.
 *
 * This program can be distributed under the terms of the GNU GPLv2.
 * See the file GPL2.txt.
 */

/** @file
 *
 * minimal example iomap filesystem using low-level API
 *
 * Compile with:
 *
 *     gcc -Wall single_file.c iomap_ll.c `pkg-config fuse3 --cflags --libs` -o iomap_ll
 *
 * Note: If the pkg-config command fails due to the absence of the fuse3.pc
 *     file, you should configure the path to the fuse3.pc file in the
 *     PKG_CONFIG_PATH variable.
 *
 * ## Source code ##
 * \include iomap_ll.c
 * \include single_file.c
 * \include single_file.h
 */

#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 99)

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <fuse_lowlevel.h>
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
#define USE_SINGLE_FILE_LL_API
#include "single_file.h"

struct iomap_ll {
	struct fuse_session *se;
	char *device;

	/* really booleans */
	int debug;

	int dev_index;
};

static struct iomap_ll ll = { };

static void iomap_ll_init(void *userdata, struct fuse_conn_info *conn)
{
	(void)userdata;

	if (fuse_set_feature_flag(conn, FUSE_CAP_IOMAP))
		single_file.uses_iomap = true;
	conn->time_gran = 1;
}

static int iomap_iomap_config_devices(void)
{
	int ret;

	ll.dev_index = fuse_lowlevel_iomap_device_add(ll.se,
						single_file.backing_fd, 0);
	if (ll.dev_index < 0) {
		ret = -ll.dev_index;
		printf("%s: cannot register iomap dev fd=%d: %s\n",
		       ll.device, single_file.backing_fd, strerror(ret));
		return ret;
	}

	ret = fuse_lowlevel_iomap_backing_set_blocksize(ll.se, ll.dev_index,
						single_file.blocksize);
	if (ret < 0) {
		printf("%s: cannot set block size %u: %s\n",
		       ll.device, single_file.blocksize, strerror(-ret));
		return -ret;
	}

	return 0;
}

static void iomap_ll_iomap_config(fuse_req_t req,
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

	ret = iomap_iomap_config_devices();
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_config(req, &cfg);
}

static int iomap_begin_report(off_t pos, uint64_t count, uint32_t opflags,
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

static int iomap_begin_read(off_t pos, uint64_t count, uint32_t opflags,
			    struct fuse_file_iomap *read)
{
	return iomap_begin_report(pos, count, opflags, read);
}

static int iomap_begin_write(off_t pos, uint64_t count, uint32_t opflags,
			     struct fuse_file_iomap *read)
{
	return iomap_begin_read(pos, count, opflags, read);
}

static void iomap_ll_iomap_begin(fuse_req_t req, fuse_ino_t ino,
				 uint64_t dontcare, off_t pos, uint64_t count,
				 uint32_t opflags)
{
	struct fuse_file_iomap read;
	int ret;

	(void)dontcare;

	if (!is_single_file_ino(ino)) {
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
		ret = iomap_begin_report(pos, count, opflags, &read);
	else if (fuse_iomap_is_write(opflags))
		ret = iomap_begin_write(pos, count, opflags, &read);
	else
		ret = iomap_begin_read(pos, count, opflags, &read);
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

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_begin(req, &read, NULL);
}

static const struct fuse_lowlevel_ops iomap_ll_oper = {
	.lookup		= single_file_ll_lookup,
	.getattr	= single_file_ll_getattr,
	.setattr	= single_file_ll_setattr,
	.readdir	= single_file_ll_readdir,
	.open		= single_file_ll_open,
	.statfs		= single_file_ll_statfs,
	.statx		= single_file_ll_statx,
	.fsync		= single_file_ll_fsync,

	.init		= iomap_ll_init,
	.iomap_config	= iomap_ll_iomap_config,
	.iomap_begin	= iomap_ll_iomap_begin,
};

#define IOMAP_LL_OPT(t, p, v) { t, offsetof(struct iomap_ll, p), v }

static struct fuse_opt iomap_ll_opts[] = {
	IOMAP_LL_OPT("debug",		debug,			1),
	SINGLE_FILE_OPT_KEYS,
	FUSE_OPT_END
};

static int iomap_ll_opt_proc(void *data, const char *arg,
			    int key, struct fuse_args *outargs)
{
	int ret = single_file_opt_proc(data, arg, key, outargs);

	if (ret < 1)
		return ret;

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

int main(int argc, char *argv[])
{
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	struct fuse_cmdline_opts opts = { };
	int ret = 1;

	if (fuse_opt_parse(&args, &ll, iomap_ll_opts, iomap_ll_opt_proc))
		goto err_args;

	if (fuse_parse_cmdline(&args, &opts))
		goto err_args;

	if (opts.show_help) {
		printf("usage: %s [options] <device> <mountpoint>\n\n", argv[0]);
		fuse_cmdline_help();
		fuse_lowlevel_help();
		ret = 0;
		goto err_strings;
	} else if (opts.show_version) {
		printf("FUSE library version %s\n", fuse_pkgversion());
		fuse_lowlevel_version();
		ret = 0;
		goto err_strings;
	}

	if (!opts.mountpoint || !ll.device) {
		printf("usage: %s [options] <device> <mountpoint>\n", argv[0]);
		printf("       %s --help\n", argv[0]);
		goto err_strings;
	}

	if (single_file_open(ll.device))
		goto err_strings;

	if (single_file_configure(ll.device, S_IFBLK, "bdev"))
		goto err_singlefile;

	ll.se = fuse_session_new(&args, &iomap_ll_oper, sizeof(iomap_ll_oper),
				 NULL);
	if (ll.se == NULL)
		goto err_singlefile;

	if (fuse_set_signal_handlers(ll.se))
		goto err_session;

	if (fuse_session_mount(ll.se, opts.mountpoint))
		goto err_signals;

	fuse_daemonize(opts.foreground);

	/* Block until ctrl+c or fusermount -u */
	if (opts.singlethread) {
		ret = fuse_session_loop(ll.se);
	} else {
		struct fuse_loop_config *config = fuse_loop_cfg_create();

		if (!config) {
			ret = 1;
			goto err_mount;
		}

		fuse_loop_cfg_set_clone_fd(config, opts.clone_fd);
		fuse_loop_cfg_set_max_threads(config, opts.max_threads);
		ret = fuse_session_loop_mt(ll.se, config);
		fuse_loop_cfg_destroy(config);
	}

err_mount:
	fuse_session_unmount(ll.se);
err_signals:
	fuse_remove_signal_handlers(ll.se);
err_session:
	fuse_session_destroy(ll.se);
err_singlefile:
	single_file_close();
err_strings:
	free(opts.mountpoint);
	free(ll.device);
err_args:
	fuse_opt_free_args(&args);
	return ret ? 1 : 0;
}
