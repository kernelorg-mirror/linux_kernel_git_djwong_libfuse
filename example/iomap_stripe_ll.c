/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2026 Oracle.
 *
 * This program can be distributed under the terms of the GNU GPLv2.
 * See the file GPL2.txt.
 */

/** @file
 *
 * minimal example striped iomap filesystem using low-level API
 *
 * Compile with:
 *
 *     gcc -Wall single_file.c iomap_stripe_ll.c `pkg-config fuse3 --cflags --libs` \
 *         -o iomap_stripe_ll
 *
 * Note: If the pkg-config command fails due to the absence of the fuse3.pc
 *     file, you should configure the path to the fuse3.pc file in the
 *     PKG_CONFIG_PATH variable.
 *
 * ## Source code ##
 * \include iomap_stripe_ll.c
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

struct iostripe_ll {
	struct fuse_session *se;
	char *devices[FUSE_IOMAP_BACKING_MAX_STRIPS];
	int backing_fds[FUSE_IOMAP_BACKING_MAX_STRIPS];
	int file_fds[FUSE_IOMAP_BACKING_MAX_STRIPS];
	int nr_devices;

	unsigned long long strip_offset;
	unsigned long long strip_width;
	unsigned long long stripe_addr;

	/* really booleans */
	int debug;

	int stripe_dev_index;
};

static struct iostripe_ll ll = { };

static void iostripe_ll_init(void *userdata, struct fuse_conn_info *conn)
{
	(void)userdata;

	if (fuse_set_feature_flag(conn, FUSE_CAP_IOMAP))
		single_file.uses_iomap = true;
	conn->time_gran = 1;
}

static int iomap_config_devices(void)
{
	struct fuse_backing_stripe *bstripe;
	struct fuse_backing_strip *bstrip;
	const size_t bytes =
		sizeof(*bstripe) + (ll.nr_devices * sizeof(*bstrip));
	int i;
	int ret;

	bstripe = calloc(1, bytes);
	if (!bstripe) {
		perror("stripe descriptor");
		return -1;
	}
	bstripe->nr_strips = ll.nr_devices;
	bstripe->strip_width = ll.strip_width;
	bstrip = &bstripe->strips[0];

	for (i = 0; i < ll.nr_devices; i++, bstrip++) {
		int blocksize = single_file.blocksize;
		int dev = fuse_lowlevel_iomap_device_add(ll.se,
					ll.backing_fds[i], 0);
		if (dev < 0) {
			ret = -dev;
			printf("%s: cannot register iomap dev fd=%d: %s\n",
			       ll.devices[i], ll.backing_fds[i], strerror(ret));
			goto out_bstripe;
		}

		ret = ioctl(ll.backing_fds[i], BLKBSZSET, &blocksize);
		if (ret) {
			ret = errno;
			printf("%s: cannot set block size %d: %s\n",
			       ll.devices[i], blocksize, strerror(errno));
			goto out_bstripe;
		}

		bstrip->dev = dev;
		bstrip->addr = ll.strip_offset;
	}

	ret = fuse_lowlevel_iomap_backing_stripe_config(ll.se, bstripe);
	if (ret < 0) {
		printf("cannot set stripe configuration: %s\n",
		       strerror(-ret));
		goto out_bstripe;
	}
	ll.stripe_dev_index = ret;
	ret = 0;

out_bstripe:
	free(bstripe);
	return ret;
}

static void iostripe_ll_iomap_config(fuse_req_t req,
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

	ret = iomap_config_devices();
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_config(req, &cfg);
}

int iomap_begin_report(off_t pos, uint64_t count, uint32_t opflags,
			      struct fuse_file_iomap *read);
int iomap_begin_report(off_t pos, uint64_t count, uint32_t opflags,
			      struct fuse_file_iomap *read)
{
	(void)pos;
	(void)count;
	(void)opflags;

	read->offset = 0;
	read->length = fsb_to_b(single_file.blocks);
	read->addr = ll.stripe_addr;
	read->dev = ll.stripe_dev_index;
	read->type = FUSE_IOMAP_TYPE_MAPPED_STRIPE;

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

static void iostripe_ll_iomap_begin(fuse_req_t req, fuse_ino_t ino,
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
		fprintf(stderr, "stripe: made bad mapping at pos %llu\n",
		       (unsigned long long)pos);
		ret = EIO;
		goto out_unlock;
	}

	/*
	 * For real IO operations, cache the mapping in the kernel so that we
	 * can reuse them for subsequent IO to the same regions.  Don't let
	 * FIEMAP thrash the cache.
	 */
	if (fuse_file_iomap_can_cache_iomap(opflags) && single_file.iomap_cache) {
		ret = fuse_lowlevel_iomap_upsert_mappings(ll.se, ino, ino,
							  &read, NULL);
		if (ret) {
			ret = -ret;
			goto out_unlock;
		}

		fuse_file_iomap_retry_from_cache(&read);
	}

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_begin(req, &read, NULL);
}

static void iostripe_ll_fsync(fuse_req_t req, fuse_ino_t ino, int datasync,
		       struct fuse_file_info *fi)
{
	int ret = 0;

	(void)datasync;
	(void)fi;

	if (is_single_file_ino(ino)) {
		for (int i = 0; i < ll.nr_devices; i++) {
			ret = fsync(ll.backing_fds[i]);
			if (ret) {
				ret = errno;
				break;
			}
		}
	}

	fuse_reply_err(req, ret);
}

static const struct fuse_lowlevel_ops iostripe_ll_oper = {
	.lookup		= single_file_ll_lookup,
	.getattr	= single_file_ll_getattr,
	.setattr	= single_file_ll_setattr,
	.readdir	= single_file_ll_readdir,
	.open		= single_file_ll_open,
	.statfs		= single_file_ll_statfs,
	.statx		= single_file_ll_statx,

	.fsync		= iostripe_ll_fsync,
	.init		= iostripe_ll_init,
	.iomap_config	= iostripe_ll_iomap_config,
	.iomap_begin	= iostripe_ll_iomap_begin,
};

#define IOMAP_LL_OPT(t, p, v) { t, offsetof(struct iostripe_ll, p), v }

enum {
	IOMAP_STRIP_WIDTH = SINGLE_FILE_NR_KEYS,
	IOMAP_STRIP_OFFSET,
	IOMAP_STRIPE_ADDR,
};

static struct fuse_opt iostripe_ll_opts[] = {
	IOMAP_LL_OPT("debug",		debug,			1),
	FUSE_OPT_KEY("strip_width=%s",	IOMAP_STRIP_WIDTH),
	FUSE_OPT_KEY("strip_offset=%s",	IOMAP_STRIP_OFFSET),
	FUSE_OPT_KEY("stripe_addr=%s",	IOMAP_STRIPE_ADDR),
	SINGLE_FILE_OPT_KEYS,
	FUSE_OPT_END
};

static int set_strip_width(const char *arg)
{
	unsigned long long l = parse_num_blocks(arg, -1);

	if (l < 512) {
		fprintf(stderr, "%s: strip width must be at least 512.\n",
			arg);
		return -1;
	}

	/* do not pass through to libfuse */
	ll.strip_width = l;
	return 0;
}

static int set_strip_offset(const char *arg)
{
	/* do not pass through to libfuse */
	ll.strip_offset = parse_num_blocks(arg, -1);
	return 0;
}

static int set_stripe_addr(const char *arg)
{
	/* do not pass through to libfuse */
	ll.stripe_addr = parse_num_blocks(arg, -1);
	return 0;
}

static int iostripe_ll_opt_proc(void *data, const char *arg,
			    int key, struct fuse_args *outargs)
{
	int ret = single_file_opt_proc(data, arg, key, outargs);

	if (ret < 1)
		return ret;

	switch (key) {
	case IOMAP_STRIP_WIDTH:
		return set_strip_width(arg + 12);
	case IOMAP_STRIP_OFFSET:
		return set_strip_offset(arg + 13);
	case IOMAP_STRIPE_ADDR:
		return set_stripe_addr(arg + 12);
	case FUSE_OPT_KEY_NONOPT:
		struct stat stbuf;

		ret = stat(arg, &stbuf);
		if (ret) {
			perror(arg);
			return -1;
		}

		if (S_ISBLK(stbuf.st_mode) || S_ISREG(stbuf.st_mode)) {
			if (ll.nr_devices + 1 == FUSE_IOMAP_BACKING_MAX_STRIPS) {
				fprintf(stderr, "Too many strips!\n");
				return -1;
			}

			ll.devices[ll.nr_devices++] = strdup(arg);
			return 0;
		}

		return 1;
	}

	return 1;
}

static int open_files(const char *progname)
{
	int64_t user_isize;
	uint64_t smallest_blocks = 0;
	uint64_t strip_width_blocks, strip_offset_blocks, stripe_addr_blocks;
	uint64_t stripe_blocks;
	int i;

	for (i = 0; i < ll.nr_devices; i++)
		ll.backing_fds[i] = ll.file_fds[i] = -1;

	/* Set the blocksize and strip width early */
	if (!single_file.blocksize)
		single_file.blocksize = sysconf(_SC_PAGESIZE);
	if (!ll.strip_width)
		ll.strip_width = single_file.blocksize * 32ULL;
	if (!ll.strip_offset)
		ll.strip_offset = single_file.blocksize * 256ULL;

	if (ll.strip_width % single_file.blocksize) {
		fprintf(stderr,
"%s: strip width parameter %llu not congruent with blocksize %u\n",
			progname, (unsigned long long)ll.strip_width,
			single_file.blocksize);
		return -1;
	}

	if (ll.strip_width < single_file.blocksize) {
		fprintf(stderr,
"%s: strip width parameter %llu smaller than detected %llu\n",
			progname, (unsigned long long)ll.strip_width,
			(unsigned long long)single_file.blocksize);
		return -1;
	}
	strip_width_blocks = ll.strip_width / single_file.blocksize;

	if (ll.strip_offset % single_file.blocksize) {
		fprintf(stderr,
"%s: strip offset parameter %llu not congruent with blocksize %u\n",
			progname, (unsigned long long)ll.strip_offset,
			single_file.blocksize);
		return -1;
	}
	strip_offset_blocks = ll.strip_offset / single_file.blocksize;

	if (ll.stripe_addr % single_file.blocksize) {
		fprintf(stderr,
"%s: strip address parameter %llu not congruent with blocksize %u\n",
			progname, (unsigned long long)ll.stripe_addr,
			single_file.blocksize);
		return -1;
	}
	stripe_addr_blocks = ll.stripe_addr / single_file.blocksize;

	if (ll.debug)
		fprintf(stderr,
"blocksize %u strip_width %llu strip_width_blocks %llu strip_offset_blocks %llu stripe_addr_blocks %llu\n",
			single_file.blocksize, ll.strip_width,
			(unsigned long long)strip_width_blocks,
			(unsigned long long)strip_offset_blocks,
			(unsigned long long)stripe_addr_blocks);
	/*
	 * Open each file and figure out its geometry.  Our stripe file will be
	 * exactly the size of the stripe.
	 */
	user_isize = single_file.isize;
	single_file.isize = 0;
	for (i = 0; i < ll.nr_devices; i++) {
		uint64_t dev_blocks;

		if (single_file_open(ll.devices[i]))
			return -1;

		if (single_file_configure(ll.devices[i], S_IFBLK, NULL, NULL))
			return -1;

		if (ll.debug)
			fprintf(stderr,
"%s: strip_width_blocks %llu blocks %llu\n",
				ll.devices[i],
				(unsigned long long)smallest_blocks,
				(unsigned long long)single_file.blocks);

		dev_blocks = single_file.blocks;
		if (dev_blocks < strip_offset_blocks) {
			fprintf(stderr,
"%s: device not large enough to handle strip offset\n",
				ll.devices[i]);
			return -1;
		}
		dev_blocks -= strip_offset_blocks;

		if (!smallest_blocks || smallest_blocks > dev_blocks)
			smallest_blocks = dev_blocks;
		ll.backing_fds[i] = single_file.backing_fd;
		ll.file_fds[i] = single_file.file_fd;

		single_file.isize = 0;
		single_file.blocks = 0;
		single_file.backing_fd = -1;
		single_file.file_fd = -1;
	}

	/* Trim the space we're using on each device down to a strip. */
	if (smallest_blocks % strip_width_blocks) {
		uint64_t delta = smallest_blocks % strip_width_blocks;

		smallest_blocks -= delta;
	}

	if (ll.debug)
		fprintf(stderr, "smallest blocks of all devices %llu\n",
			(unsigned long long)smallest_blocks);

	stripe_blocks = smallest_blocks * ll.nr_devices;
	if (stripe_blocks < stripe_addr_blocks) {
		fprintf(stderr,
"%s: stripe device not large enough to handle strip address\n",
			progname);
		return -1;
	}
	stripe_blocks -= stripe_addr_blocks;

	if (ll.debug)
		fprintf(stderr, "stripe device is %llu blocks\n",
			(unsigned long long)stripe_blocks);

	/* Configure the stripe file size based on what we saw */
	single_file.isize = stripe_blocks * single_file.blocksize;
	if (user_isize > single_file.isize) {
		fprintf(stderr,
"%s: file size %llu smaller than size param %llu\n",
			progname, (unsigned long long)user_isize,
			(unsigned long long)single_file.isize);
		return -1;
	}
	if (user_isize) {
		if (user_isize % single_file.blocksize) {
			fprintf(stderr,
"%s: size parameter %llu not congruent with blocksize %u\n",
				progname, (unsigned long long)user_isize,
				single_file.blocksize);
			return -1;
		}

		single_file.isize = user_isize;
	}
	single_file.blocks = single_file.isize / single_file.blocksize;

	if (ll.debug)
		fprintf(stderr, "stripe: isize %llu blocks %llu\n",
			(unsigned long long)single_file.isize,
			(unsigned long long)single_file.blocks);

	return single_file_configure_simple("stripe", NULL);
}

static void close_files(void)
{
	int i;

	for (i = 0; i < ll.nr_devices; i++) {
		close(ll.backing_fds[i]);
		close(ll.file_fds[i]);
		free(ll.devices[i]);
	}
}

int main(int argc, char *argv[])
{
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	struct fuse_cmdline_opts opts = { };
	int ret = 1;

	if (fuse_opt_parse(&args, &ll, iostripe_ll_opts, iostripe_ll_opt_proc))
		goto err_args;

	if (fuse_parse_cmdline(&args, &opts))
		goto err_args;

	if (opts.show_help) {
		printf("usage: %s [options] <devices> <mountpoint>\n\n", argv[0]);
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

	if (!opts.mountpoint || !ll.nr_devices) {
		printf("usage: %s [options] <devices> <mountpoint>\n", argv[0]);
		printf("       %s --help\n", argv[0]);
		goto err_strings;
	}

	if (open_files(argv[0]))
		goto err_singlefile;

	ll.se = fuse_session_new(&args, &iostripe_ll_oper,
				 sizeof(iostripe_ll_oper), NULL);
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
	close_files();
err_strings:
	free(opts.mountpoint);
err_args:
	fuse_opt_free_args(&args);
	return ret ? 1 : 0;
}
