/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2026 Oracle.
 *
 * This program can be distributed under the terms of the GNU GPLv2.
 * See the file GPL2.txt.
 */

/** @file
 *
 * minimal example inlinedata iomap filesystem using low-level API
 *
 * Compile with:
 *
 *     gcc -Wall single_file.c iomap_inline_ll.c `pkg-config fuse3 --cflags --libs` \
 *         -o iomap_inline_ll
 *
 * Note: If the pkg-config command fails due to the absence of the fuse3.pc
 *     file, you should configure the path to the fuse3.pc file in the
 *     PKG_CONFIG_PATH variable.
 *
 * ## Source code ##
 * \include iomap_inline_ll.c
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

#define max(x, y) ((x) > (y) ? (x) : (y))

struct ioinline_ll {
	struct fuse_session *se;

	char *filedata;

	/* really booleans */
	int debug;
};

static struct ioinline_ll ll = { };

static uint64_t ioinline_ll_calc_bfree(void)
{
	return single_file.isize == 0;
}

static void ioinline_ll_init(void *userdata, struct fuse_conn_info *conn)
{
	(void)userdata;

	if (fuse_set_feature_flag(conn, FUSE_CAP_IOMAP))
		single_file.uses_iomap = true;
	conn->time_gran = 1;
}

static void ioinline_ll_iomap_config(fuse_req_t req,
				     const struct fuse_iomap_config_params *p,
				     size_t psize)
{
	struct fuse_iomap_config cfg = { };

	(void)p;
	(void)psize;

	cfg.flags |= FUSE_IOMAP_CONFIG_BLOCKSIZE;
	cfg.s_blocksize = single_file.blocksize;

	cfg.flags |= FUSE_IOMAP_CONFIG_MAXBYTES;
	cfg.s_maxbytes = single_file.blocksize;

	fuse_reply_iomap_config(req, &cfg);
}

static int ioinline_begin_report(off_t pos, uint64_t count, uint32_t opflags,
				 struct fuse_file_iomap *read)
{
	(void)pos;
	(void)count;
	(void)opflags;

	read->offset = 0;
	read->length = single_file.blocksize;
	read->addr = FUSE_IOMAP_NULL_ADDR;
	read->type = FUSE_IOMAP_TYPE_INLINE;

	return 0;
}

static int ioinline_begin_read(off_t pos, uint64_t count, uint32_t opflags,
			       struct fuse_file_iomap *read)
{
	return ioinline_begin_report(pos, count, opflags, read);
}

static int ioinline_begin_write(off_t pos, uint64_t count, uint32_t opflags,
				struct fuse_file_iomap *read)
{
	return ioinline_begin_report(pos, count, opflags, read);
}

static void ioinline_ll_iomap_begin(fuse_req_t req, fuse_ino_t ino,
				    uint64_t dontcare, off_t pos,
				    uint64_t count, uint32_t opflags)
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
		ret = ioinline_begin_report(pos, count, opflags, &read);
	else if (fuse_iomap_is_write(opflags))
		ret = ioinline_begin_write(pos, count, opflags, &read);
	else
		ret = ioinline_begin_read(pos, count, opflags, &read);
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
		printf("made bad mapping at pos %llu\n",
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

static void ioinline_ll_read(fuse_req_t req, fuse_ino_t ino, size_t count,
			     off_t pos, struct fuse_file_info *fp)
{
	int ret = 0;

	(void)fp;

	if (!single_file.uses_iomap || !is_single_file_ino(ino)) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count);

out_reply:
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_buf(req, ll.filedata + pos, count);
}

static void ioinline_ll_write(fuse_req_t req, fuse_ino_t ino, const char *buf,
			      size_t count, off_t pos,
			      struct fuse_file_info *fp)
{
	int ret = 0;

	(void)fp;

	if (!single_file.uses_iomap || !is_single_file_ino(ino)) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count);

	pthread_mutex_lock(&single_file.lock);
	memcpy(ll.filedata + pos, buf, count);
	single_file.isize = max(single_file.isize, pos + count);
	pthread_mutex_unlock(&single_file.lock);

out_reply:
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_write(req, count);
}

static void ioinline_ll_setattr(fuse_req_t req, fuse_ino_t ino,
				struct stat *attr, int to_set,
				struct fuse_file_info *fi)
{
	int ret = EPERM;

	if (to_set & FUSE_SET_ATTR_SIZE) {
		if (!is_single_file_ino(ino))
			goto deny;
		if (single_file.ro)
			goto deny;
		if (attr->st_size > single_file.blocksize) {
			ret = EFBIG;
			goto deny;
		}

		pthread_mutex_lock(&single_file.lock);
		single_file.isize = attr->st_size;
		memset(ll.filedata + attr->st_size, 0,
					single_file.blocksize - attr->st_size);
		pthread_mutex_unlock(&single_file.lock);

		to_set &= ~FUSE_SET_ATTR_SIZE;
	}

	single_file_ll_setattr(req, ino, attr, to_set, fi);
	return;
deny:
	fuse_reply_err(req, ret);
}

static const struct fuse_lowlevel_ops ioinline_ll_oper = {
	.lookup		= single_file_ll_lookup,
	.getattr	= single_file_ll_getattr,
	.readdir	= single_file_ll_readdir,
	.open		= single_file_ll_open,
	.statfs		= single_file_ll_statfs,
	.statx		= single_file_ll_statx,

	.init		= ioinline_ll_init,
	.iomap_config	= ioinline_ll_iomap_config,
	.iomap_begin	= ioinline_ll_iomap_begin,
	.read		= ioinline_ll_read,
	.write		= ioinline_ll_write,
	.setattr	= ioinline_ll_setattr,
};

#define IOMAP_LL_OPT(t, p, v) { t, offsetof(struct ioinline_ll, p), v }

static struct fuse_opt ioinline_ll_opts[] = {
	IOMAP_LL_OPT("debug",		debug,			1),
	SINGLE_FILE_OPT_KEYS,
	FUSE_OPT_END
};

static int ioinline_ll_opt_proc(void *data, const char *arg,
				int key, struct fuse_args *outargs)
{
	return single_file_opt_proc(data, arg, key, outargs);
}

static const struct single_file_ops fops = {
	.calc_bfree		= ioinline_ll_calc_bfree,
};

int main(int argc, char *argv[])
{
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	struct fuse_cmdline_opts opts = { };
	int ret = 1;

	single_file.fixed_size = false;

	if (fuse_opt_parse(&args, &ll, ioinline_ll_opts, ioinline_ll_opt_proc))
		goto err_args;

	if (fuse_parse_cmdline(&args, &opts))
		goto err_args;

	if (opts.show_help) {
		printf("usage: %s [options] <mountpoint>\n\n", argv[0]);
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

	if (!opts.mountpoint) {
		printf("usage: %s [options] <mountpoint>\n", argv[0]);
		printf("       %s --help\n", argv[0]);
		goto err_strings;
	}

	if (single_file_configure_simple("inline", &fops))
		goto err_strings;

	ll.filedata = malloc(single_file.blocksize);
	if (!ll.filedata) {
		perror("memory");
		goto err_singlefile;
	}
	memset(ll.filedata, 0x58, single_file.blocksize);
	single_file.blocks = 1;

	ll.se = fuse_session_new(&args, &ioinline_ll_oper,
				 sizeof(ioinline_ll_oper), NULL);
	if (ll.se == NULL)
		goto err_filedata;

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
err_filedata:
	free(ll.filedata);
err_singlefile:
	single_file_close();
err_strings:
	free(opts.mountpoint);
err_args:
	fuse_opt_free_args(&args);
	return ret ? 1 : 0;
}
