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
#include <linux/falloc.h>

#define STATE_UNTRACKED		0
#define STATE_HOLE		'.'
#define STATE_UNWRITTEN		'U'
#define STATE_MAPPED		'M'
#define STATE_DELALLOC		'd'

static uint16_t state_to_iomap_type(char s)
{
	switch (s) {
	case STATE_HOLE:
		return FUSE_IOMAP_TYPE_HOLE;
	case STATE_DELALLOC:
		return FUSE_IOMAP_TYPE_DELALLOC;
	case STATE_MAPPED:
		return FUSE_IOMAP_TYPE_MAPPED;
	case STATE_UNWRITTEN:
		return FUSE_IOMAP_TYPE_UNWRITTEN;
	default:
		/* should never get here */
		return FUSE_IOMAP_TYPE_INLINE;
	}
}

struct iomap_ll {
	struct fuse_session *se;
	char *device;
	uint8_t *state;

	/* really booleans */
	int debug;
	int track_state;

	int dev_index;
};

static struct iomap_ll ll = {
	.track_state = STATE_UNTRACKED,
};

static uint64_t iomap_bytes_allocated(void)
{
	uint8_t *p;
	uint64_t i;
	uint64_t blocks = 0;

	if (ll.track_state == STATE_UNTRACKED)
		return single_file.isize;

	for (i = 0, p = ll.state; i < single_file.blocks; i++, p++)
		if (*p != STATE_HOLE)
			blocks++;

	return fsb_to_b(blocks);
}


static uint64_t iomap_ll_calc_stblocks(void)
{
	return howmany(iomap_bytes_allocated(), 512);
}

static uint64_t iomap_ll_calc_bfree(void)
{
	return single_file.blocks - b_to_fsb(iomap_bytes_allocated());
}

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

	single_file_configure_atomic_write();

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

static ssize_t adjust_endoff(uint64_t fileoff, uint64_t *endoff)
{
	if (fileoff >= single_file.blocks)
		return -EIO;
	if (*endoff > single_file.blocks)
		*endoff = single_file.blocks;
	return 0;
}

static ssize_t iomap_begin_report(off_t pos, uint64_t count, uint32_t opflags,
				  struct fuse_file_iomap *read)
{
	uint64_t fileoff, endoff;
	uint8_t *p;
	uint8_t orig_state;
	ssize_t ret;

	(void)opflags;

	if (ll.track_state == STATE_UNTRACKED) {
		read->offset = 0;
		read->length = fsb_to_b(single_file.blocks);
		read->addr = 0;
		read->dev = ll.dev_index;
		read->type = FUSE_IOMAP_TYPE_MAPPED;
		return 0;
	}

	fileoff = b_to_fsbt(pos);
	endoff = b_to_fsb(pos + count);

	ret = adjust_endoff(fileoff, &endoff);
	if (ret)
		return ret;

	if (ll.debug)
		fprintf(stderr,
"%s: pos 0x%llx count 0x%llx fileoff 0x%llx endoff 0x%llx new_endoff 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count,
			(unsigned long long)fileoff,
			(unsigned long long)b_to_fsb(pos + count),
			(unsigned long long)endoff);

	read->offset = fsb_to_b(fileoff);
	read->length = 0;
	orig_state = ll.state[fileoff];
	read->type = state_to_iomap_type(orig_state);
	switch (read->type) {
	case FUSE_IOMAP_TYPE_MAPPED:
	case FUSE_IOMAP_TYPE_UNWRITTEN:
		read->dev = ll.dev_index;
		read->addr = fsb_to_b(fileoff);
		break;
	case FUSE_IOMAP_TYPE_DELALLOC:
	case FUSE_IOMAP_TYPE_HOLE:
		read->dev = FUSE_IOMAP_DEV_NULL;
		read->addr = FUSE_IOMAP_NULL_ADDR;
		break;
	default:
		return -EIO;
	}

	for (p = ll.state + fileoff; fileoff < endoff; p++, fileoff++) {
		if (*p != orig_state)
			break;
		read->length++;
	}
	read->length = fsb_to_b(read->length);

	return 0;
}

static ssize_t iomap_begin_read(off_t pos, uint64_t count, uint32_t opflags,
				struct fuse_file_iomap *read)
{
	return iomap_begin_report(pos, count, opflags, read);
}

static ssize_t iomap_write_allocate(off_t pos, uint64_t count, uint32_t opflags)
{
	uint64_t fileoff, endoff;
	uint8_t *p;
	const bool direct = opflags & (FUSE_IOMAP_OP_DIRECT |
				       FUSE_IOMAP_OP_WRITEBACK);
	ssize_t ret;

	if (ll.track_state == STATE_UNTRACKED)
		return 0;
	if (opflags & FUSE_IOMAP_OP_ZERO)
		return 0;

	fileoff = b_to_fsbt(pos);
	endoff = b_to_fsb(pos + count);

	ret = adjust_endoff(fileoff, &endoff);
	if (ret)
		return ret;

	if (ll.debug)
		fprintf(stderr, "%s: set %s pos 0x%llx count 0x%llx\n",
			__func__,
			direct ? "unwritten" : "delalloc",
			(unsigned long long)pos,
			(unsigned long long)count);

	for (p = ll.state + fileoff; fileoff < endoff; p++, fileoff++) {
		if (direct && *p != STATE_MAPPED)
			*p = STATE_UNWRITTEN;
		else if (!direct && *p == STATE_HOLE)
			*p = STATE_DELALLOC;
	}

	return 0;
}

static ssize_t iomap_begin_write(off_t pos, uint64_t count, uint32_t opflags,
				 struct fuse_file_iomap *read)
{
	ssize_t ret;

	ret = iomap_write_allocate(pos, count, opflags);
	if (ret)
		return ret;

	return iomap_begin_read(pos, count, opflags, read);
}

static void iomap_ll_iomap_begin(fuse_req_t req, fuse_ino_t ino,
				 uint64_t dontcare, off_t pos, uint64_t count,
				 uint32_t opflags)
{
	struct fuse_file_iomap read;
	ssize_t got;
	int ret = 0;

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
		got = iomap_begin_report(pos, count, opflags, &read);
	else if (fuse_iomap_is_write(opflags))
		got = iomap_begin_write(pos, count, opflags, &read);
	else
		got = iomap_begin_read(pos, count, opflags, &read);
	if (got < 0) {
		ret = -got;
		goto out_unlock;
	}

	if (opflags & FUSE_IOMAP_OP_ATOMIC)
		read.flags |= FUSE_IOMAP_F_ATOMIC_BIO;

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

static void iomap_ll_iomap_end(fuse_req_t req, fuse_ino_t ino,
			       uint64_t dontcare, off_t pos, uint64_t count,
			       uint32_t opflags, int64_t written,
			       const struct fuse_file_iomap *iomap)
{
	uint64_t fileoff, endoff;
	uint8_t *p;
	ssize_t got;
	int ret = 0;

	(void)dontcare;
	(void)iomap;

	if (!is_single_file_ino(ino)) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx opflags 0x%x written 0x%zx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count,
			opflags,
			(size_t)written);

	if (ll.track_state == STATE_UNTRACKED || written >= 0)
		goto out_reply;

	/* punch delalloc mappings due to error */
	pthread_mutex_lock(&single_file.lock);
	fileoff = b_to_fsbt(pos);
	endoff = b_to_fsb(pos + count);

	got = adjust_endoff(fileoff, &endoff);
	if (got < 0) {
		ret = -got;
		goto out_unlock;
	}

	for (p = ll.state + fileoff; fileoff < endoff; p++, fileoff++) {
		if (*p == STATE_DELALLOC)
			*p = STATE_HOLE;
	}

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	fuse_reply_err(req, ret);
}

static void iomap_ll_iomap_ioend(fuse_req_t req, fuse_ino_t ino,
				 uint64_t dontcare, off_t pos, size_t written,
				 uint32_t ioendflags, int error, uint32_t dev,
				 uint64_t new_addr)
{
	uint64_t fileoff, endoff;
	uint8_t *p;
	ssize_t got;
	int ret = 0;

	(void)dontcare;

	if (!is_single_file_ino(ino)) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr,
"%s: pos 0x%llx written 0x%zx ioendflags 0x%x error %d dev %u new_addr 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			written,
			ioendflags,
			error,
			dev,
			(unsigned long long)new_addr);

	if (error) {
		ret = -error;
		goto out_reply;
	}

	if (ll.track_state == STATE_UNTRACKED)
		goto out_reply;
	if (!(ioendflags & FUSE_IOMAP_IOEND_UNWRITTEN))
		goto out_reply;

	pthread_mutex_lock(&single_file.lock);
	fileoff = b_to_fsbt(pos);
	endoff = b_to_fsb(pos + written);

	got = adjust_endoff(fileoff, &endoff);
	if (got < 0) {
		ret = -got;
		goto out_unlock;
	}

	for (p = ll.state + fileoff; fileoff < endoff; p++, fileoff++) {
		if (*p == STATE_UNWRITTEN)
			*p = STATE_MAPPED;
	}

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_ioend(req, single_file.isize);
}

static void iomap_ll_fallocate(fuse_req_t req, fuse_ino_t ino, int mode,
			       off_t pos, off_t count,
			       struct fuse_file_info *fp)
{
	uint64_t fileoff, endoff;
	uint8_t old_state, new_state;
	uint8_t *p;
	ssize_t got;
	int ret = 0;

	(void)fp;

	if (!is_single_file_ino(ino)) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx mode 0x%x\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count,
			mode);

	if (ll.track_state == STATE_UNTRACKED) {
		if (mode & (FALLOC_FL_ZERO_RANGE | FALLOC_FL_PUNCH_HOLE))
			ret = EOPNOTSUPP;
		goto out_reply;
	}

	pthread_mutex_lock(&single_file.lock);
	fileoff = b_to_fsbt(pos);
	endoff = b_to_fsb(pos + count);

	got = adjust_endoff(fileoff, &endoff);
	if (got < 0) {
		ret = -got;
		goto out_unlock;
	}

	if (mode & FALLOC_FL_ZERO_RANGE) {
		old_state = STATE_UNTRACKED;
		new_state = STATE_UNWRITTEN;
	} else if (mode & FALLOC_FL_PUNCH_HOLE) {
		old_state = STATE_UNTRACKED;
		new_state = STATE_HOLE;
	} else {
		old_state = STATE_HOLE;
		new_state = STATE_UNWRITTEN;
	}

	for (p = ll.state + fileoff; fileoff < endoff; p++, fileoff++) {
		if (old_state == STATE_UNTRACKED || *p == old_state)
			*p = new_state;
	}

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	fuse_reply_err(req, ret);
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
	.iomap_end	= iomap_ll_iomap_end,
	.iomap_ioend	= iomap_ll_iomap_ioend,
	.fallocate	= iomap_ll_fallocate,
};

enum {
	IOMAP_LL_INITSTATE = SINGLE_FILE_NR_KEYS,
};

#define IOMAP_LL_OPT(t, p, v) { t, offsetof(struct iomap_ll, p), v }

static struct fuse_opt iomap_ll_opts[] = {
	IOMAP_LL_OPT("debug",		debug,			1),
	SINGLE_FILE_OPT_KEYS,
	FUSE_OPT_KEY("init_state=%s",	IOMAP_LL_INITSTATE),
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
	case IOMAP_LL_INITSTATE:
		if (!strcmp(arg + 11, "alwaysmapped"))
			ll.track_state = STATE_UNTRACKED;
		else if (!strcmp(arg + 11, "hole"))
			ll.track_state = STATE_HOLE;
		else if (!strcmp(arg + 11, "unwritten"))
			ll.track_state = STATE_UNWRITTEN;
		else if (!strcmp(arg + 11, "mapped"))
			ll.track_state = STATE_MAPPED;
		else {
			fprintf(stderr, "%s: initial state not recognized\n", arg);
			return -1;
		}

		/* do not pass through to libfuse */
		return 0;
	}

	return 1;
}

static const struct single_file_ops fops = {
	.calc_st_blocks		= iomap_ll_calc_stblocks,
	.calc_bfree		= iomap_ll_calc_bfree,
};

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

	if (single_file_configure(ll.device, S_IFBLK, "bdev", &fops))
		goto err_singlefile;

	if (ll.track_state != STATE_UNTRACKED) {
		ll.state = malloc(single_file.blocks + 1);
		if (!ll.state) {
			perror(ll.device);
			goto err_singlefile;
		}
		memset(ll.state, ll.track_state, single_file.blocks);

		/* make this a nice asciiz string */
		ll.state[single_file.blocks] = 0;
	}

	ll.se = fuse_session_new(&args, &iomap_ll_oper, sizeof(iomap_ll_oper),
				 NULL);
	if (ll.se == NULL)
		goto err_state;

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
err_state:
	free(ll.state);
err_singlefile:
	single_file_close();
err_strings:
	free(opts.mountpoint);
	free(ll.device);
err_args:
	fuse_opt_free_args(&args);
	return ret ? 1 : 0;
}
