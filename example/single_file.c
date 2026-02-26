/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2026 Oracle.
 *
 * This program can be distributed under the terms of the GNU GPLv2.
 * See the file GPL2.txt.
 */
#include "fuse_config.h"

#ifdef HAVE_PTHREAD_SETNAME_NP
#define _GNU_SOURCE
#include <pthread.h>
#endif

#include <errno.h>
#include <stdlib.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

#ifndef FUSE_USE_VERSION
#define FUSE_USE_VERSION (FUSE_MAKE_VERSION(3, 18))
#endif

#include "fuse_lowlevel.h"
#include "util.h"
#include "single_file.h"

struct dirbuf {
	char *p;
	size_t size;
};

struct single_file_stat {
	struct fuse_entry_param entry;
	unsigned int iflags;
};

const char *single_file_name = "single_file";
fuse_ino_t single_parent_ino = SINGLE_PARENT_INO_DEFAULT;
fuse_ino_t single_file_ino = SINGLE_FILE_INO_DEFAULT;
uint64_t (*single_file_calc_st_blocks)(void);
uint64_t (*single_file_calc_bfree)(void);
uint64_t (*single_file_calc_blocks)(void);

struct single_file single_file = {
	.backing_fd = -1,
	.allow_dio = 1,
	.mode = S_IFREG | 0444,
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.fixed_size = 1,
};

static void dirbuf_add(fuse_req_t req, struct dirbuf *b, const char *name,
		       fuse_ino_t ino)
{
	struct stat stbuf;
	size_t oldsize = b->size;

	b->size += fuse_add_direntry(req, NULL, 0, name, NULL, 0);
	b->p = (char *) realloc(b->p, b->size);
	memset(&stbuf, 0, sizeof(stbuf));
	stbuf.st_ino = ino;
	fuse_add_direntry(req, b->p + oldsize, b->size - oldsize, name, &stbuf,
			  b->size);
}

int reply_buf_limited(fuse_req_t req, const char *buf, size_t bufsize, off_t off, size_t maxsize)
{
	if (off < bufsize)
		return fuse_reply_buf(req, buf + off,
				      min(bufsize - off, maxsize));
	else
		return fuse_reply_buf(req, NULL, 0);
}

bool is_single_file_child(fuse_ino_t parent, const char *name)
{
	return  parent == single_parent_ino &&
		strcmp(name, single_file_name) == 0;
}

void single_file_readdir(fuse_req_t req, fuse_ino_t ino, size_t size,
				off_t off, struct fuse_file_info *fi)
{
	(void) fi;

	if (ino != single_parent_ino)
		fuse_reply_err(req, ENOTDIR);
	else {
		struct dirbuf b;

		memset(&b, 0, sizeof(b));
		dirbuf_add(req, &b, ".", single_parent_ino);
		dirbuf_add(req, &b, "..", single_parent_ino);
		dirbuf_add(req, &b, single_file_name, single_file_ino);
		reply_buf_limited(req, b.p, b.size, off, size);
		free(b.p);
	}
}

static int sf_stat(fuse_ino_t ino, struct single_file_stat *llstat)
{
	struct fuse_entry_param *entry = &llstat->entry;
	struct stat *stbuf = &entry->attr;

	stbuf->st_ino = ino;
	if (ino == single_parent_ino) {
		stbuf->st_mode = S_IFDIR | 0755;
		stbuf->st_nlink = 2;
	} else if (ino == single_file_ino) {
		stbuf->st_mode = single_file.mode;
		stbuf->st_nlink = 1;
		stbuf->st_size = single_file.isize;
		stbuf->st_blksize = single_file.blocksize;
		if (single_file_calc_st_blocks)
			stbuf->st_blocks = single_file_calc_st_blocks();
		else
			stbuf->st_blocks = howmany(single_file.isize, 512);
		stbuf->st_atim = single_file.atime;
		stbuf->st_mtim = single_file.mtime;
	} else {
		return ENOENT;
	}

	entry->generation = ino + 1;
	entry->attr_timeout = 0.0;
	entry->entry_timeout = 0.0;
	entry->ino = ino;

	if (single_file.uses_iomap) {
		llstat->iflags = FUSE_IFLAG_IOMAP | FUSE_IFLAG_EXCLUSIVE;
		if (single_file.sync)
			llstat->iflags |= FUSE_IFLAG_SYNC;
		if (single_file.ro)
			llstat->iflags |= FUSE_IFLAG_IMMUTABLE;
		if (single_file.awu_min > 0 && single_file.awu_max > 0)
			llstat->iflags |= FUSE_IFLAG_ATOMIC;
	}

	return 0;
}

#if defined(STATX_BASIC_STATS)
static inline void sf_set_statx_attr(struct statx *stx,
					    uint64_t statx_flag, int set)
{
	if (set)
		stx->stx_attributes |= statx_flag;
	stx->stx_attributes_mask |= statx_flag;
}

static void sf_statx_directio(struct statx *stx)
{
	struct statx devx;
	int ret;

	ret = statx(single_file.backing_fd, "", AT_EMPTY_PATH, STATX_DIOALIGN, &devx);
	if (ret)
		return;
	if (!(devx.stx_mask & STATX_DIOALIGN))
		return;

	stx->stx_mask |= STATX_DIOALIGN;
	stx->stx_dio_mem_align = devx.stx_dio_mem_align;
	stx->stx_dio_offset_align = devx.stx_dio_offset_align;
}

static int sf_statx(fuse_ino_t ino, int statx_mask, struct statx *stx)
{
	(void)statx_mask;

	stx->stx_mask = STATX_BASIC_STATS;
	stx->stx_ino = ino;
	if (ino == single_parent_ino) {
		stx->stx_mode = S_IFDIR | 0755;
		stx->stx_nlink = 2;
	} else if (ino == single_file_ino) {
		stx->stx_mode = single_file.mode;
		stx->stx_nlink = 1;
		stx->stx_size = single_file.isize;
		stx->stx_blksize = single_file.blocksize;
		if (single_file_calc_st_blocks)
			stx->stx_blocks = single_file_calc_st_blocks();
		else
			stx->stx_blocks = howmany(single_file.isize, 512);
		stx->stx_atime.tv_sec = single_file.atime.tv_sec;
		stx->stx_atime.tv_nsec = single_file.atime.tv_nsec;
		stx->stx_mtime.tv_sec = single_file.mtime.tv_sec;
		stx->stx_mtime.tv_nsec = single_file.mtime.tv_nsec;

#ifdef STATX_WRITE_ATOMIC
		if (single_file.awu_min > 0 && single_file.awu_max > 0) {
			stx->stx_mask |= STATX_WRITE_ATOMIC;
			stx->stx_atomic_write_unit_min = single_file.awu_min;
			stx->stx_atomic_write_unit_max = single_file.awu_max;
			stx->stx_atomic_write_segments_max = 1;
		}
#endif
	} else {
		return ENOENT;
	}

	sf_set_statx_attr(stx, STATX_ATTR_IMMUTABLE, single_file.ro);
	sf_statx_directio(stx);

	return 0;
}

void single_file_statx(fuse_req_t req, fuse_ino_t ino, int flags, int mask,
		       struct fuse_file_info *fi)
{
	struct statx stx = { };
	int ret = 0;

	(void)flags;
	(void)fi;

	pthread_mutex_lock(&single_file.lock);
	ret = sf_statx(ino, mask, &stx);
	pthread_mutex_unlock(&single_file.lock);
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_statx(req, 0, &stx, 0.0);
}
#else
void single_file_statx(fuse_req_t req, fuse_ino_t ino, int flags, int mask,
		       struct fuse_file_info *fi)
{
	fuse_reply_err(req, ENOSYS);
}
#endif /* STATX_BASIC_STATS */

#ifdef STATX_WRITE_ATOMIC
void single_file_configure_atomic_write(void)
{
	struct statx devx;
	unsigned int awu_min, awu_max;
	int ret;

	ret = statx(single_file.backing_fd, "", AT_EMPTY_PATH, STATX_WRITE_ATOMIC, &devx);
	if (ret)
		return;
	if (!(devx.stx_mask & STATX_WRITE_ATOMIC))
		return;

	awu_min = max(single_file.blocksize, devx.stx_atomic_write_unit_min);
	awu_max = min(single_file.blocksize, devx.stx_atomic_write_unit_max);
	if (awu_min > awu_max)
		return;

	single_file.awu_min = awu_min;
	single_file.awu_max = awu_max;
}
#else
void single_file_configure_atomic_write(void)
{
	single_file.awu_min = single_file.awu_max = 0;
}
#endif

void single_file_statfs(fuse_req_t req, fuse_ino_t ino)
{
	struct statvfs buf;

	(void)ino;

	pthread_mutex_lock(&single_file.lock);
	buf.f_bsize = single_file.blocksize;
	buf.f_frsize = 0;

	if (single_file_calc_blocks)
		buf.f_blocks = single_file_calc_blocks();
	else
		buf.f_blocks = single_file.blocks;
	if (single_file_calc_bfree)
		buf.f_bfree = single_file_calc_bfree();
	else
		buf.f_bfree = 0;
	buf.f_bavail = buf.f_bfree;
	buf.f_files = 1;
	buf.f_ffree = 0;
	buf.f_favail = 0;
	buf.f_fsid = 0x50C00L;
	buf.f_flag = 0;
	if (single_file.ro)
		buf.f_flag |= ST_RDONLY;
	buf.f_namemax = 255;
	pthread_mutex_unlock(&single_file.lock);

	fuse_reply_statfs(req, &buf);
}

void single_file_getattr(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
	struct single_file_stat llstat;
	int ret;

	(void) fi;

	memset(&llstat, 0, sizeof(llstat));
	pthread_mutex_lock(&single_file.lock);
	ret = sf_stat(ino, &llstat);
	pthread_mutex_unlock(&single_file.lock);
	if (ret)
		fuse_reply_err(req, ret);
	else if (single_file.uses_iomap)
		fuse_reply_attr_iflags(req, &llstat.entry.attr, llstat.iflags,
				       llstat.entry.attr_timeout);
	else
		fuse_reply_attr(req, &llstat.entry.attr,
				llstat.entry.attr_timeout);
}

void single_file_setattr(fuse_req_t req, fuse_ino_t ino, struct stat *attr,
			 int to_set, struct fuse_file_info *fi)
{
	pthread_mutex_lock(&single_file.lock);
	if (to_set & FUSE_SET_ATTR_MODE)
		single_file.mode = attr->st_mode;
	if (to_set & FUSE_SET_ATTR_ATIME)
		single_file.atime = attr->st_atim;
	if (to_set & FUSE_SET_ATTR_MTIME)
		single_file.mtime = attr->st_mtim;
	if (!single_file.fixed_size && (to_set & FUSE_SET_ATTR_SIZE))
		single_file.isize = attr->st_size;
	pthread_mutex_unlock(&single_file.lock);

	single_file_getattr(req, ino, fi);
}

void single_file_lookup(fuse_req_t req, fuse_ino_t parent, const char *name)
{
	struct single_file_stat llstat;
	int ret = ENOENT;

	if (!is_single_file_child(parent, name))
		goto enoent;

	memset(&llstat, 0, sizeof(llstat));
	pthread_mutex_lock(&single_file.lock);
	ret = sf_stat(single_file_ino, &llstat);
	pthread_mutex_unlock(&single_file.lock);
	if (ret)
		goto enoent;

	if (single_file.uses_iomap)
		fuse_reply_entry_iflags(req, &llstat.entry, llstat.iflags);
	else
		fuse_reply_entry(req, &llstat.entry);
	return;

enoent:
	fuse_reply_err(req, ret);
}

void single_file_open(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi)
{
	if (ino != single_file_ino)
		fuse_reply_err(req, EISDIR);
	else if (single_file.ro && (fi->flags & O_ACCMODE) != O_RDONLY)
		fuse_reply_err(req, EACCES);
	else
		fuse_reply_open(req, fi);
}

static int single_file_set_blocksize(const char *arg)
{
	single_file.blocksize = parse_num_blocks(arg, -1);
	if (single_file.blocksize < 512 || single_file.blocksize > INT32_MAX ||
	    (single_file.blocksize & (single_file.blocksize - 1)) != 0) {
		fprintf(stderr, "%s: block size must be power of two between 512 and 2G.\n",
			arg);
		return -1;
	}

	/* do not pass through to libfuse */
	return 0;
}

static int single_file_set_size(const char *arg)
{
	single_file.isize = parse_num_blocks(arg + 5, -1);
	if (single_file.isize < 1 || (single_file.isize & 511) != 0) {
		fprintf(stderr, "%s: size must be multiple of 512 and larger than zero.\n",
			arg + 5);
		return -1;
	}

	/* do not pass through to libfuse */
	return 0;
}

int single_file_opt_proc(void *data, const char *arg, int key, struct fuse_args *outargs)
{
	(void)data;
	(void)outargs;

	switch (key) {
	case SINGLE_FILE_RO:
		single_file.ro = 1;
		return 0;
	case SINGLE_FILE_RW:
		single_file.ro = 0;
		return 0;
	case SINGLE_FILE_DIO:
		single_file.allow_dio = 1;
		return 0;
	case SINGLE_FILE_NODIO:
		single_file.allow_dio = 0;
		return 0;
	case SINGLE_FILE_SYNC:
		single_file.sync = 1;
		return 0;
	case SINGLE_FILE_NOSYNC:
		single_file.sync = 0;
		return 0;
	case SINGLE_FILE_BLOCKSIZE:
		return single_file_set_blocksize(arg + 10);
	case SINGLE_FILE_SIZE:
		return single_file_set_size(arg + 5);
	}

	return 1;
}

unsigned long long parse_num_blocks(const char *arg, int log_block_size)
{
	char *p;
	unsigned long long num;

	num = strtoull(arg, &p, 0);

	if (p[0] && p[1])
		return 0;

	switch (*p) {
	case 'T': case 't':
		num <<= 10;
		fallthrough;
	case 'G': case 'g':
		num <<= 10;
		fallthrough;
	case 'M': case 'm':
		num <<= 10;
		fallthrough;
	case 'K': case 'k':
		if (log_block_size < 0)
			num <<= 10;
		else
			num >>= log_block_size;
		break;
	case 's':
		if (log_block_size < 0)
			num <<= 9;
		else
			num >>= (1+log_block_size);
		break;
	case '\0':
		break;
	default:
		return 0;
	}
	return num;
}
