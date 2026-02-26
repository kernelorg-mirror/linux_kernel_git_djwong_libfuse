/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2026 Oracle.
 *
 * This program can be distributed under the terms of the GNU GPLv2.
 * See the file GPL2.txt.
 */

/** @file
 *
 * minimal example iomap out of place write filesystem using low-level API
 *
 * Compile with:
 *
 *     gcc -Wall iomap_ow_ll.c `pkg-config fuse3 --cflags --libs` -o iomap_ow_ll
 *
 * Note: If the pkg-config command fails due to the absence of the fuse3.pc
 *     file, you should configure the path to the fuse3.pc file in the
 *     PKG_CONFIG_PATH variable.
 *
 * ## Source code ##
 * \include iomap_ow_ll.c
 */

#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 99)

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <fuse_lowlevel.h>
#include <fuse_loopdev.h>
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
#include <linux/falloc.h>
#include "util.h"
#include "single_file.h"

#define MAP_HOLE	(0)
#define MAP_DELALLOC	(1)

static uint16_t read_state_to_iomap_type(uint32_t map)
{
	switch (map) {
	case MAP_HOLE:
		return FUSE_IOMAP_TYPE_HOLE;
	case MAP_DELALLOC:
		return FUSE_IOMAP_TYPE_DELALLOC;
	}

	return FUSE_IOMAP_TYPE_MAPPED;
}

static uint16_t write_state_to_iomap_type(uint32_t map)
{
	switch (map) {
	case MAP_HOLE:
		return FUSE_IOMAP_TYPE_HOLE;
	case MAP_DELALLOC:
		return FUSE_IOMAP_TYPE_DELALLOC;
	}

	return FUSE_IOMAP_TYPE_UNWRITTEN;
}

struct ioow_ll {
	struct fuse_session *se;
	char *device;

	uint32_t *read_map;
	uint32_t *write_map;
	uint32_t max_file_blocks;

	uint8_t *freespace;
	uint64_t bdev_blocks;

	int file_fd;

	/* really booleans */
	int debug;
	int iomap_cache;

	int dev_index;
};

static struct ioow_ll ll = {
	.file_fd = -1,
	.iomap_cache = 1,
};

static uint64_t ioow_bytes_allocated(void)
{
	uint32_t *p, *q;
	uint64_t i;
	uint64_t blocks = 0;

	for (i = 0, p = ll.read_map; i < ll.max_file_blocks; i++, p++)
		if (*p != MAP_HOLE)
			blocks++;

	for (i = 0, q = ll.write_map; i < ll.max_file_blocks; i++, q++)
		if (*q != MAP_HOLE)
			blocks++;

	return fsb_to_b(blocks);
}

static uint64_t ioow_ll_calc_stblocks(void)
{
	return howmany(ioow_bytes_allocated(), 512);
}

static uint64_t ioow_ll_calc_blocks(void)
{
	return ll.bdev_blocks;
}

static uint64_t ioow_ll_calc_bfree(void)
{
	return ll.bdev_blocks - b_to_fsb(ioow_bytes_allocated());
}

static void ioow_ll_init(void *userdata, struct fuse_conn_info *conn)
{
	(void)userdata;

	if (fuse_set_feature_flag(conn, FUSE_CAP_IOMAP))
		single_file.uses_iomap = true;
	conn->time_gran = 1;
}

static void ioow_ll_fsync(fuse_req_t req, fuse_ino_t ino, int datasync,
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

static int ioow_iomap_config_devices(void)
{
	int blocksize = single_file.blocksize;
	int ret;

	ll.dev_index = fuse_lowlevel_iomap_device_add(ll.se, single_file.backing_fd, 0);
	if (ll.dev_index < 0) {
		ret = -ll.dev_index;
		printf("%s: cannot register iomap dev fd=%d: %s\n",
		       ll.device, single_file.backing_fd, strerror(ret));
		return ret;
	}

	single_file_configure_atomic_write();

	ret = ioctl(single_file.backing_fd, BLKBSZSET, &blocksize);
	if (ret) {
		printf("%s: cannot set block size %d: %s\n",
		       ll.device, single_file.blocksize, strerror(errno));
		return errno;
	}

	return 0;
}

static void ioow_ll_iomap_config(fuse_req_t req,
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
	cfg.s_maxbytes = fsb_to_b(ll.max_file_blocks);

	ret = ioow_iomap_config_devices();
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_config(req, &cfg);
}

static int adjust_endoff(uint64_t fileoff, uint64_t *endoff)
{
	if (fileoff >= ll.max_file_blocks)
		return EIO;
	if (*endoff > ll.max_file_blocks)
		*endoff = ll.max_file_blocks;
	return 0;
}

static int ioow_begin_report(off_t pos, uint64_t count, uint32_t opflags,
			     struct fuse_file_iomap *read,
			     struct fuse_file_iomap *write)
{
	uint64_t fileoff, endoff;
	uint32_t *p, *q;
	uint32_t orig_p, orig_q;
	int ret;

	(void)opflags;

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
	write->offset = fsb_to_b(fileoff);
	read->length = 0;
	write->length = 0;

	orig_p = ll.read_map[fileoff];
	orig_q = ll.write_map[fileoff];
	read->type = read_state_to_iomap_type(orig_p);
	write->type = write_state_to_iomap_type(orig_q);

	switch (read->type) {
	case FUSE_IOMAP_TYPE_MAPPED:
	case FUSE_IOMAP_TYPE_UNWRITTEN:
		read->dev = ll.dev_index;
		read->addr = fsb_to_b(orig_p);
		break;
	case FUSE_IOMAP_TYPE_DELALLOC:
	case FUSE_IOMAP_TYPE_HOLE:
		read->dev = FUSE_IOMAP_DEV_NULL;
		read->addr = FUSE_IOMAP_NULL_ADDR;
		break;
	default:
		return EIO;
	}

	switch (write->type) {
	case FUSE_IOMAP_TYPE_MAPPED:
	case FUSE_IOMAP_TYPE_UNWRITTEN:
		write->dev = ll.dev_index;
		write->addr = fsb_to_b(orig_q);
		break;
	case FUSE_IOMAP_TYPE_DELALLOC:
	case FUSE_IOMAP_TYPE_HOLE:
		write->dev = FUSE_IOMAP_DEV_NULL;
		write->addr = FUSE_IOMAP_NULL_ADDR;
		break;
	default:
		return EIO;
	}

	for (p = ll.read_map + fileoff, q = ll.write_map + fileoff;
	     fileoff < endoff;
	     p++, q++, fileoff++) {
		if (read->type != read_state_to_iomap_type(*p))
			break;
		if (write->type != write_state_to_iomap_type(*q))
			break;
		if (read->type == FUSE_IOMAP_TYPE_MAPPED &&
		    read->addr + read->length != fsb_to_b(*p))
			break;
		if (write->type == FUSE_IOMAP_TYPE_MAPPED &&
		    write->addr + write->length != fsb_to_b(*q))
			break;

		read->length += single_file.blocksize;
		write->length += single_file.blocksize;
	}

	return 0;
}

static int ioow_begin_read(off_t pos, uint64_t count, uint32_t opflags,
			   struct fuse_file_iomap *read,
			   struct fuse_file_iomap *write)
{
	return ioow_begin_report(pos, count, opflags, read, write);
}

struct free_extent {
	uint32_t startblock;
	uint32_t blockcount;
};

#define FIND_FREE_INIT_CURSOR	(MAP_DELALLOC + 1)

static uint32_t ioow_find_free(uint32_t *cursor)
{
	bool wrapped = false;

	while (!wrapped) {
		if (*cursor >= ll.bdev_blocks || *cursor <= MAP_DELALLOC)
			*cursor = FIND_FREE_INIT_CURSOR;

		for (; *cursor < ll.bdev_blocks; (*cursor)++) {
			if (ll.freespace[*cursor]) {
				ll.freespace[*cursor] = 0;
				(*cursor)++;
				return *cursor - 1;
			}
		}

		wrapped = true;
	}

	return MAP_HOLE;
}

static void ioow_free_block(uint32_t *block)
{
	if (*block > MAP_DELALLOC)
		ll.freespace[*block] = 1;
	*block = MAP_HOLE;
}

static void ioow_remap_block(uint32_t *p, uint32_t *q)
{
	ioow_free_block(p);
	*p = *q;
	*q = MAP_HOLE;
}

static int ioow_write_allocate(off_t pos, uint64_t count, uint32_t opflags)
{
	uint64_t fileoff, endoff;
	uint32_t *q;
	const bool direct = opflags & (FUSE_IOMAP_OP_DIRECT |
				       FUSE_IOMAP_OP_WRITEBACK);
	uint32_t cursor = FIND_FREE_INIT_CURSOR;
	int ret;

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

	for (q = ll.write_map + fileoff; fileoff < endoff; q++, fileoff++) {
		if (!direct && *q == MAP_HOLE) {
			fprintf(stderr, "%s: fileoff %lu delalloc\n", __func__, fileoff);
			*q = MAP_DELALLOC;
			continue;
		}

		if (direct && (*q == MAP_HOLE || *q == MAP_DELALLOC)) {
			uint32_t free_block = ioow_find_free(&cursor);

			if (free_block == MAP_HOLE)
				return ENOSPC;

			fprintf(stderr, "%s: fileoff %lu unwritten %u\n",
				__func__, fileoff, free_block);
			*q = free_block;
		}
	}

	single_file.isize = max(single_file.isize, pos + count);
	return 0;
}

static int ioow_begin_write(off_t pos, uint64_t count, uint32_t opflags,
			    struct fuse_file_iomap *read,
			    struct fuse_file_iomap *write)
{
	int ret;

	ret = ioow_write_allocate(pos, count, opflags);
	if (ret)
		return ret;

	return ioow_begin_read(pos, count, opflags, read, write);
}

static void ioow_ll_iomap_begin(fuse_req_t req, fuse_ino_t ino,
				 uint64_t dontcare, off_t pos, uint64_t count,
				 uint32_t opflags)
{
	struct fuse_file_iomap read, write;
	int ret;

	(void)dontcare;

	if (ino != single_file_ino) {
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
	memset(&write, 0, sizeof(write));

	pthread_mutex_lock(&single_file.lock);
	if (opflags & FUSE_IOMAP_OP_REPORT)
		ret = ioow_begin_report(pos, count, opflags, &read, &write);
	else if (fuse_iomap_is_write(opflags))
		ret = ioow_begin_write(pos, count, opflags, &read, &write);
	else
		ret = ioow_begin_read(pos, count, opflags, &read, &write);
	if (ret)
		goto out_unlock;

	if (opflags & FUSE_IOMAP_OP_ATOMIC)
		read.flags |= FUSE_IOMAP_F_ATOMIC_BIO;

	if (ll.debug) {
		fprintf(stderr,
"%s: read offset 0x%llx length 0x%llx type %u dev %u addr 0x%llx flags 0x%x\n",
			__func__,
			(unsigned long long)read.offset,
			(unsigned long long)read.length,
			read.type,
			read.dev,
			(unsigned long long)read.addr,
			read.flags);
		fprintf(stderr,
"%s: write offset 0x%llx length 0x%llx type %u dev %u addr 0x%llx flags 0x%x\n",
			__func__,
			(unsigned long long)write.offset,
			(unsigned long long)write.length,
			write.type,
			write.dev,
			(unsigned long long)write.addr,
			write.flags);
	}

	/* Not filling even the first byte will make the kernel unhappy. */
	if (read.offset > pos || read.offset + read.length <= pos) {
		printf("%s: made read bad mapping at pos %llu\n", ll.device,
		       (unsigned long long)pos);
		ret = EIO;
		goto out_unlock;
	}
	if (write.offset > pos || write.offset + write.length <= pos) {
		printf("%s: made bad write mapping at pos %llu\n", ll.device,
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
							  &read, &write);
		if (ret) {
			ret = -ret;
			goto out_unlock;
		}

		fuse_file_iomap_retry_cache(&read);
		fuse_file_iomap_retry_cache(&write);
	}

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_begin(req, &read, &write);
}

static void ioow_ll_iomap_end(fuse_req_t req, fuse_ino_t ino,
			       uint64_t dontcare, off_t pos, uint64_t count,
			       uint32_t opflags, ssize_t written,
			       const struct fuse_file_iomap *iomap)
{
	uint64_t fileoff, endoff;
	uint32_t *q;
	int ret = 0;

	(void)dontcare;
	(void)iomap;

	if (ino != single_file_ino) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx opflags 0x%x written 0x%zx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count,
			opflags,
			written);

	if (written >= 0)
		goto out_reply;

	/* punch delalloc mappings due to error */
	pthread_mutex_lock(&single_file.lock);
	fileoff = b_to_fsbt(pos);
	endoff = b_to_fsb(pos + count);

	ret = adjust_endoff(fileoff, &endoff);
	if (ret)
		goto out_unlock;

	for (q = ll.write_map + fileoff; fileoff < endoff; q++, fileoff++) {
		if (*q == MAP_DELALLOC)
			ioow_free_block(q);
	}

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	fuse_reply_err(req, ret);
}

static void ioow_ll_iomap_ioend(fuse_req_t req, fuse_ino_t ino,
				 uint64_t dontcare, off_t pos, size_t written,
				 uint32_t ioendflags, int error, uint32_t dev,
				 uint64_t new_addr)
{
	uint64_t fileoff, endoff;
	uint32_t *p, *q;
	int ret = 0;

	(void)dontcare;

	if (ino != single_file_ino) {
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
		ret = error;
		goto out_reply;
	}

	pthread_mutex_lock(&single_file.lock);
	fileoff = b_to_fsbt(pos);
	endoff = b_to_fsb(pos + written);

	ret = adjust_endoff(fileoff, &endoff);
	if (ret)
		goto out_unlock;

	for (p = ll.read_map + fileoff, q = ll.write_map + fileoff;
	     fileoff < endoff; p++, q++, fileoff++) {
		fprintf(stderr, "%s: fileoff %lu read %u write %u\n", __func__, fileoff, *p, *q);
		ioow_remap_block(p, q);
	}

	single_file.isize = max(single_file.isize, pos + written);

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_iomap_ioend(req, single_file.isize);
}

static void ioow_ll_fallocate(fuse_req_t req, fuse_ino_t ino, int mode,
			       off_t pos, off_t count,
			       struct fuse_file_info *fp)
{
	uint64_t fileoff, endoff;
	uint32_t *p, *q;
	int ret = 0;

	(void)fp;

	if (ino != single_file_ino) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr, "%s: pos 0x%llx count 0x%llx mode 0x%x\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count,
			mode);

	if (!(mode & (FALLOC_FL_ZERO_RANGE | FALLOC_FL_PUNCH_HOLE))) {
		ret = EOPNOTSUPP;
		goto out_reply;
	}

	pthread_mutex_lock(&single_file.lock);
	fileoff = b_to_fsbt(pos);
	endoff = b_to_fsb(pos + count);

	ret = adjust_endoff(fileoff, &endoff);
	if (ret)
		goto out_unlock;

	for (p = ll.read_map + fileoff, q = ll.write_map + fileoff;
	     fileoff < endoff;
	     p++, q++, fileoff++) {
		ioow_free_block(p);
		ioow_free_block(q);
	}

	if (!mode & FALLOC_FL_KEEP_SIZE)
		single_file.isize = max(single_file.isize, pos + count);

out_unlock:
	pthread_mutex_unlock(&single_file.lock);
out_reply:
	fuse_reply_err(req, ret);
}

static const struct fuse_lowlevel_ops ioow_ll_oper = {
	.lookup		= single_file_lookup,
	.getattr	= single_file_getattr,
	.setattr	= single_file_setattr,
	.readdir	= single_file_readdir,
	.open		= single_file_open,
	.statfs		= single_file_statfs,
	.statx		= single_file_statx,

	.init		= ioow_ll_init,
	.fsync		= ioow_ll_fsync,
	.iomap_config	= ioow_ll_iomap_config,
	.iomap_begin	= ioow_ll_iomap_begin,
	.iomap_end	= ioow_ll_iomap_end,
	.iomap_ioend	= ioow_ll_iomap_ioend,
	.fallocate	= ioow_ll_fallocate,
};

#define IOOW_LL_OPT(t, p, v) { t, offsetof(struct ioow_ll, p), v }

static struct fuse_opt ioow_ll_opts[] = {
	IOOW_LL_OPT("debug",		debug,			1),
	IOOW_LL_OPT("iomap_cache",	iomap_cache,		1),
	IOOW_LL_OPT("noiomap_cache",	iomap_cache,		0),
	SINGLE_FILE_OPT_KEYS,
	FUSE_OPT_END
};

static int ioow_ll_opt_proc(void *data, const char *arg,
			    int key, struct fuse_args *outargs)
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

int main(int argc, char *argv[])
{
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	struct fuse_cmdline_opts opts;
	struct fuse_loop_config *config;
	struct stat statbuf;
	unsigned long long bdev_size;
	int lbasize;
	int ret = -1;

	single_file_name = "outtaplace";
	single_file.blocksize = sysconf(_SC_PAGESIZE);
	single_file_calc_st_blocks = ioow_ll_calc_stblocks;
	single_file_calc_blocks = ioow_ll_calc_blocks;
	single_file_calc_bfree = ioow_ll_calc_bfree;
	single_file.fixed_size = false;

	if (fuse_opt_parse(&args, &ll, ioow_ll_opts, ioow_ll_opt_proc))
		return 1;
	if (fuse_parse_cmdline(&args, &opts) != 0)
		return 1;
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

	single_file.backing_fd = open(ll.device, (single_file.ro ? O_RDONLY : O_RDWR) | O_EXCL);
	if (single_file.backing_fd < 0) {
		perror(ll.device);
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
		int loop_fd = -1;

		ret = fuse_loopdev_setup(single_file.backing_fd,
					 (single_file.ro ? O_RDONLY : O_RDWR),
					 ll.device, 5, &loop_fd, NULL);
		if (ret) {
			fprintf(stderr, "%s: %s\n", ll.device, strerror(-ret));
			ret = -1;
			goto err_out1;
		}

		ll.file_fd = single_file.backing_fd;
		single_file.backing_fd = loop_fd;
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
	ll.bdev_blocks = bdev_size / single_file.blocksize;
	if (ll.bdev_blocks < 3) {
		fprintf(stderr, "%s: block device must be at least %llu bytes long\n",
			ll.device, (unsigned long long)single_file.blocksize * 3);
		ret = -1;
		goto err_out1;
	}

	ll.freespace = malloc(ll.bdev_blocks);
	if (!ll.freespace) {
		perror("freespace");
		ret = -1;
		goto err_out1;
	}
	memset(ll.freespace, 1, ll.bdev_blocks);

	/* block 0 means hole, block 1 means dealloc, and 1 spare */
	ll.max_file_blocks = ll.bdev_blocks - 3;
	ll.read_map = calloc(ll.max_file_blocks, sizeof(uint32_t));
	if (!ll.read_map) {
		perror("read map");
		ret = -1;
		goto err_out1;
	}
	ll.write_map = calloc(ll.max_file_blocks, sizeof(uint32_t));
	if (!ll.write_map) {
		perror("read map");
		ret = -1;
		goto err_out1;
	}

	ll.se = fuse_session_new(&args, &ioow_ll_oper, sizeof(ioow_ll_oper),
				 NULL);
	if (ll.se == NULL)
		goto err_out1;

	if (fuse_set_signal_handlers(ll.se) != 0)
		goto err_out2;

	if (fuse_session_mount(ll.se, opts.mountpoint) != 0)
		goto err_out3;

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
	free(opts.mountpoint);
	free(ll.write_map);
	free(ll.read_map);
	free(ll.freespace);
	free(ll.device);
	close(ll.file_fd);
	close(single_file.backing_fd);
	fuse_opt_free_args(&args);

	return ret ? 1 : 0;
}
