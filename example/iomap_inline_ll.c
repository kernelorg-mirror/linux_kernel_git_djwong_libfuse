/*
  FUSE: Filesystem in Userspace
  Copyright (C) 2026 Oracle.

  This program can be distributed under the terms of the GNU GPLv2.
  See the file GPL2.txt.
*/

/** @file
 *
 * minimal example inlinedata iomap filesystem using low-level API
 *
 * Compile with:
 *
 *     gcc -Wall iomap_inline_ll.c `pkg-config fuse3 --cflags --libs` -o iomap_inline_ll
 *
 * Note: If the pkg-config command fails due to the absence of the fuse3.pc
 *     file, you should configure the path to the fuse3.pc file in the
 *     PKG_CONFIG_PATH variable.
 *
 * ## Source code ##
 * \include iomap_inline_ll.c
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

struct ioinline_ll {
	struct fuse_session *se;

	char *filedata;
	uint64_t isize;
	mode_t mode;

	/* really booleans */
	int debug;
	int ro;
	int allow_dio;
	int sync;
	int iomap_cache;

	int dev_index;
	unsigned int blocksize;

	struct timespec atime;
	struct timespec mtime;

	pthread_mutex_t lock;
};

static struct ioinline_ll ll = {
	.allow_dio = 1,
	.mode = S_IFREG | 0444,
	.lock = PTHREAD_MUTEX_INITIALIZER,
	.iomap_cache = 1,
};
static const char *ioinline_name = "inline";

struct ioinline_ll_stat {
	struct fuse_entry_param entry;
	unsigned int iflags;
};

static inline uint64_t round_up(uint64_t b, unsigned int align)
{
	unsigned int m;

	if (align == 0)
		return b;
	m = b % align;
	if (m)
		b += align - m;
	return b;
}

static inline uint64_t round_down(uint64_t b, unsigned int align)
{
	unsigned int m;

	if (align == 0)
		return b;
	m = b % align;
	return b - m;
}

static inline uint64_t howmany(uint64_t b, unsigned int align)
{
	unsigned int m;

	if (align == 0)
		return b;
	m = (b % align) ? 1 : 0;
	return (b / align) + m;
}

static int ioinline_stat(fuse_ino_t ino, struct ioinline_ll_stat *llstat)
{
	struct fuse_entry_param *entry = &llstat->entry;
	struct stat *stbuf = &entry->attr;

	stbuf->st_ino = ino;
	switch (ino) {
	case 1:
		stbuf->st_mode = S_IFDIR | 0755;
		stbuf->st_nlink = 2;
		break;

	case 2:
		stbuf->st_mode = ll.mode;
		stbuf->st_nlink = 1;
		stbuf->st_size = ll.isize;
		stbuf->st_blksize = ll.blocksize;
		stbuf->st_blocks = howmany(ll.isize, 512);
		stbuf->st_atim = ll.atime;
		stbuf->st_mtim = ll.mtime;
		break;

	default:
		return ENOENT;
	}

	entry->generation = ino + 1;
	entry->attr_timeout = 0.0;
	entry->entry_timeout = 0.0;
	entry->ino = ino;

	llstat->iflags = FUSE_IFLAG_IOMAP | FUSE_IFLAG_EXCLUSIVE;
	if (ll.sync)
		llstat->iflags |= FUSE_IFLAG_SYNC;
	if (ll.ro)
		llstat->iflags |= FUSE_IFLAG_IMMUTABLE;

	return 0;
}

#if defined(STATX_BASIC_STATS)
static inline void ioinline_set_statx_attr(struct statx *stx,
					   uint64_t statx_flag, int set)
{
	if (set)
		stx->stx_attributes |= statx_flag;
	stx->stx_attributes_mask |= statx_flag;
}

static int ioinline_statx(fuse_ino_t ino, int statx_mask, struct statx *stx)
{
	(void)statx_mask;

	stx->stx_mask = STATX_BASIC_STATS;
	stx->stx_ino = ino;
	switch (ino) {
	case 1:
		stx->stx_mode = S_IFDIR | 0755;
		stx->stx_nlink = 2;
		break;

	case 2:
		stx->stx_mode = ll.mode;
		stx->stx_nlink = 1;
		stx->stx_size = ll.isize;
		stx->stx_blksize = ll.blocksize;
		stx->stx_blocks = howmany(ll.isize, 512);
		stx->stx_atime.tv_sec = ll.atime.tv_sec;
		stx->stx_atime.tv_nsec = ll.atime.tv_nsec;
		stx->stx_mtime.tv_sec = ll.mtime.tv_sec;
		stx->stx_mtime.tv_nsec = ll.mtime.tv_nsec;
		break;

	default:
		return ENOENT;
	}

	ioinline_set_statx_attr(stx, STATX_ATTR_IMMUTABLE, ll.ro);

	return 0;
}

static void ioinline_ll_statx(fuse_req_t req, fuse_ino_t ino, int flags,
			      int mask, struct fuse_file_info *fi)
{
	struct statx stx = { };
	int ret = 0;

	(void)flags;
	(void)fi;

	pthread_mutex_lock(&ll.lock);
	ret = ioinline_statx(ino, mask, &stx);
	pthread_mutex_unlock(&ll.lock);
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_statx(req, 0, &stx, 0.0);
}
#else
# define ioinline_ll_statx		NULL
#endif /* STATX_BASIC_STATS */

static void ioinline_ll_statfs(fuse_req_t req, fuse_ino_t ino)
{
	struct statvfs buf;

	(void)ino;

	pthread_mutex_lock(&ll.lock);
	buf.f_bsize = ll.blocksize;
	buf.f_frsize = 0;

	buf.f_blocks = 1;
	buf.f_bfree = 0;
	buf.f_bavail = 0;
	buf.f_files = 1;
	buf.f_ffree = 0;
	buf.f_favail = 0;
	buf.f_fsid = 0x50C00L;
	buf.f_flag = 0;
	if (ll.ro)
		buf.f_flag |= ST_RDONLY;
	buf.f_namemax = 255;
	pthread_mutex_unlock(&ll.lock);

	fuse_reply_statfs(req, &buf);
}

static void ioinline_ll_init(void *userdata, struct fuse_conn_info *conn)
{
	(void)userdata;

	fuse_set_feature_flag(conn, FUSE_CAP_IOMAP);
	conn->time_gran = 1;
}

static void ioinline_ll_getattr(fuse_req_t req, fuse_ino_t ino,
				struct fuse_file_info *fi)
{
	struct ioinline_ll_stat llstat;
	int ret;

	(void) fi;

	memset(&llstat, 0, sizeof(llstat));
	pthread_mutex_lock(&ll.lock);
	ret = ioinline_stat(ino, &llstat);
	pthread_mutex_unlock(&ll.lock);
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_attr_iflags(req, &llstat.entry.attr, llstat.iflags,
				       llstat.entry.attr_timeout);
}

static void ioinline_ll_setattr(fuse_req_t req, fuse_ino_t ino,
				struct stat *attr, int to_set,
				struct fuse_file_info *fi)
{
	pthread_mutex_lock(&ll.lock);
	if (to_set & FUSE_SET_ATTR_MODE)
		ll.mode = attr->st_mode;
	if (to_set & FUSE_SET_ATTR_ATIME)
		ll.atime = attr->st_atim;
	if (to_set & FUSE_SET_ATTR_MTIME)
		ll.mtime = attr->st_mtim;
	if (to_set & FUSE_SET_ATTR_SIZE)
		ll.isize = attr->st_size;
	pthread_mutex_unlock(&ll.lock);

	ioinline_ll_getattr(req, ino, fi);
}

static void ioinline_ll_lookup(fuse_req_t req, fuse_ino_t parent,
			       const char *name)
{
	struct ioinline_ll_stat llstat;
	int ret = ENOENT;

	if (parent != 1 || strcmp(name, ioinline_name) != 0)
		goto enoent;

	memset(&llstat, 0, sizeof(llstat));
	pthread_mutex_lock(&ll.lock);
	ret = ioinline_stat(2, &llstat);
	pthread_mutex_unlock(&ll.lock);
	if (ret)
		goto enoent;

	fuse_reply_entry_iflags(req, &llstat.entry, llstat.iflags);
	return;

enoent:
	fuse_reply_err(req, ret);
}

struct dirbuf {
	char *p;
	size_t size;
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

#define max(x, y) ((x) > (y) ? (x) : (y))
#define min(x, y) ((x) < (y) ? (x) : (y))

static int reply_buf_limited(fuse_req_t req, const char *buf, size_t bufsize,
			     off_t off, size_t maxsize)
{
	if (off < bufsize)
		return fuse_reply_buf(req, buf + off,
				      min(bufsize - off, maxsize));
	else
		return fuse_reply_buf(req, NULL, 0);
}

static void ioinline_ll_readdir(fuse_req_t req, fuse_ino_t ino, size_t size,
				off_t off, struct fuse_file_info *fi)
{
	(void) fi;

	if (ino != 1)
		fuse_reply_err(req, ENOTDIR);
	else {
		struct dirbuf b;

		memset(&b, 0, sizeof(b));
		dirbuf_add(req, &b, ".", 1);
		dirbuf_add(req, &b, "..", 1);
		dirbuf_add(req, &b, ioinline_name, 2);
		reply_buf_limited(req, b.p, b.size, off, size);
		free(b.p);
	}
}

static void ioinline_ll_open(fuse_req_t req, fuse_ino_t ino,
			     struct fuse_file_info *fi)
{
	if (ino != 2)
		fuse_reply_err(req, EISDIR);
	else if (ll.ro && (fi->flags & O_ACCMODE) != O_RDONLY)
		fuse_reply_err(req, EACCES);
	else
		fuse_reply_open(req, fi);
}

static void ioinline_ll_iomap_config(fuse_req_t req,
				     const struct fuse_iomap_config_params *p,
				     size_t psize)
{
	struct fuse_iomap_config cfg = { };

	(void)p;
	(void)psize;

	cfg.flags |= FUSE_IOMAP_CONFIG_BLOCKSIZE;
	cfg.s_blocksize = ll.blocksize;

	cfg.flags |= FUSE_IOMAP_CONFIG_MAXBYTES;
	cfg.s_maxbytes = ll.blocksize;

	fuse_reply_iomap_config(req, &cfg);
}

static int ioinline_begin_report(off_t pos, uint64_t count, uint32_t opflags,
				 struct fuse_file_iomap *read)
{
	(void)pos;
	(void)count;
	(void)opflags;

	read->offset = 0;
	read->length = ll.blocksize;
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

	if (ino != 2) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr,
 "%s: pos 0x%llx count 0x%llx opflags 0x%x\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count,
			opflags);

	if (!ll.allow_dio && (opflags & FUSE_IOMAP_OP_DIRECT)) {
		ret = ENOSYS;
		goto out_reply;
	}

	memset(&read, 0, sizeof(read));

	pthread_mutex_lock(&ll.lock);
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
	pthread_mutex_unlock(&ll.lock);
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

	if (ino != 2) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr,
 "%s: pos 0x%llx count 0x%llx\n",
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

	if (ino != 2) {
		ret = EIO;
		goto out_reply;
	}

	if (ll.debug)
		fprintf(stderr,
 "%s: pos 0x%llx count 0x%llx\n",
			__func__,
			(unsigned long long)pos,
			(unsigned long long)count);

	pthread_mutex_lock(&ll.lock);
	memcpy(ll.filedata + pos, buf, count);
	ll.isize = max(ll.isize, pos + count);
	pthread_mutex_unlock(&ll.lock);

out_reply:
	if (ret)
		fuse_reply_err(req, ret);
	else
		fuse_reply_write(req, count);
}

static const struct fuse_lowlevel_ops ioinline_ll_oper = {
	.init		= ioinline_ll_init,
	.lookup		= ioinline_ll_lookup,
	.getattr	= ioinline_ll_getattr,
	.setattr	= ioinline_ll_setattr,
	.readdir	= ioinline_ll_readdir,
	.open		= ioinline_ll_open,
	.statx		= ioinline_ll_statx,
	.statfs		= ioinline_ll_statfs,
	.iomap_config	= ioinline_ll_iomap_config,
	.iomap_begin	= ioinline_ll_iomap_begin,
	.read		= ioinline_ll_read,
	.write		= ioinline_ll_write,
};

enum {
	IOMAP_LL_BLOCKSIZE,
};

#define IOMAP_LL_OPT(t, p, v) { t, offsetof(struct ioinline_ll, p), v }

static struct fuse_opt ioinline_ll_opts[] = {
	IOMAP_LL_OPT("debug",		debug,			1),
	IOMAP_LL_OPT("ro",		ro,			1),
	IOMAP_LL_OPT("rw",		ro,			0),
	IOMAP_LL_OPT("dio",		allow_dio,		1),
	IOMAP_LL_OPT("nodio",		allow_dio,		0),
	IOMAP_LL_OPT("sync",		sync,			1),
	IOMAP_LL_OPT("nosync",		sync,			0),
	IOMAP_LL_OPT("iomap_cache",	iomap_cache,		1),
	IOMAP_LL_OPT("noiomap_cache",	iomap_cache,		0),
	FUSE_OPT_KEY("blocksize=%s",	IOMAP_LL_BLOCKSIZE),
	FUSE_OPT_END
};

static unsigned long long parse_num_blocks2(const char *arg, int log_block_size)
{
	char *p;
	unsigned long long num;

	num = strtoull(arg, &p, 0);

	if (p[0] && p[1])
		return 0;

	switch (*p) {		/* Using fall-through logic */
	case 'T': case 't':
		num <<= 10;
		/* fallthrough */
	case 'G': case 'g':
		num <<= 10;
		/* fallthrough */
	case 'M': case 'm':
		num <<= 10;
		/* fallthrough */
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

static int ioinline_ll_opt_proc(void *data, const char *arg,
				int key, struct fuse_args *outargs)
{
	(void)data;
	(void)outargs;

	switch (key) {
	case IOMAP_LL_BLOCKSIZE:
		ll.blocksize = parse_num_blocks2(arg + 10, -1);
		if (ll.blocksize < 1 || ll.blocksize > INT32_MAX ||
		    (ll.blocksize & (ll.blocksize - 1)) != 0) {
			fprintf(stderr,
 "%s: block size must be power of two between 1 block and 2GB.\n",
				arg + 10);
			return -1;
		}

		/* do not pass through to libfuse */
		return 0;
	}

	return 1;
}

int main(int argc, char *argv[])
{
	struct fuse_args args = FUSE_ARGS_INIT(argc, argv);
	struct fuse_cmdline_opts opts;
	struct fuse_loop_config *config;
	int ret = -1;

	ll.blocksize = sysconf(_SC_PAGESIZE);

	if (fuse_opt_parse(&args, &ll, ioinline_ll_opts, ioinline_ll_opt_proc))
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

	if (opts.mountpoint == NULL) {
		printf("usage: %s [options] <mountpoint>\n", argv[0]);
		printf("       %s --help\n", argv[0]);
		ret = 1;
		goto err_out1;
	}

	ll.filedata = malloc(ll.blocksize);
	if (!ll.filedata) {
		perror("memory");
		ret = 1;
		goto err_out1;
	}
	memset(ll.filedata, 0x58, ll.blocksize);

	ll.se = fuse_session_new(&args, &ioinline_ll_oper,
				 sizeof(ioinline_ll_oper), NULL);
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
	free(ll.filedata);
	fuse_opt_free_args(&args);

	return ret ? 1 : 0;
}
