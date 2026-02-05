// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Oracle.  All Rights Reserved.
 * Author: Darrick J. Wong <djwong@kernel.org>
 * Copied from: Joanne Koong <joannelkoong@gmail.com>
 */
#ifndef FUSE_IOMAP_BPF_H_
#define FUSE_IOMAP_BPF_H_

/* Note: You probably want to #include bpf_helpers and bpf_tracing.h */

/*
 * XXX: Avoid including fuse_lowlevel.h and fuse_kernel.h because their use of
 * uint64_t (instead of u64 like the kernel requires for uapi) is extremely
 * problematic due to the kernel and glibc not agreeing on the exact type
 * definitions.  BPF is considered a separate architecture from the host
 * machine, which complicates things further.
 */

/* mapping types; see corresponding IOMAP_TYPE_ */
#define FUSE_IOMAP_TYPE_HOLE		(0)
#define FUSE_IOMAP_TYPE_DELALLOC	(1)
#define FUSE_IOMAP_TYPE_MAPPED		(2)
#define FUSE_IOMAP_TYPE_UNWRITTEN	(3)
#define FUSE_IOMAP_TYPE_INLINE		(4)

/* fuse-specific mapping type indicating that writes use the read mapping */
#define FUSE_IOMAP_TYPE_PURE_OVERWRITE	(255)
/* fuse-specific mapping type saying the server has populated the cache */
#define FUSE_IOMAP_TYPE_RETRY_CACHE	(254)
/* do not upsert this mapping */
#define FUSE_IOMAP_TYPE_NOCACHE		(253)

#define FUSE_IOMAP_DEV_NULL		(0U)	/* null device cookie */

/* mapping flags passed back from iomap_begin; see corresponding IOMAP_F_ */
#define FUSE_IOMAP_F_NEW		(1U << 0)
#define FUSE_IOMAP_F_DIRTY		(1U << 1)
#define FUSE_IOMAP_F_SHARED		(1U << 2)
#define FUSE_IOMAP_F_MERGED		(1U << 3)
#define FUSE_IOMAP_F_BOUNDARY		(1U << 4)
#define FUSE_IOMAP_F_ANON_WRITE		(1U << 5)
#define FUSE_IOMAP_F_ATOMIC_BIO		(1U << 6)

/* fuse-specific mapping flag asking for ->iomap_end call */
#define FUSE_IOMAP_F_WANT_IOMAP_END	(1U << 7)

/* mapping flags passed to iomap_end */
#define FUSE_IOMAP_F_SIZE_CHANGED	(1U << 8)
#define FUSE_IOMAP_F_STALE		(1U << 9)

/* operation flags from iomap; see corresponding IOMAP_* */
#define FUSE_IOMAP_OP_WRITE		(1U << 0)
#define FUSE_IOMAP_OP_ZERO		(1U << 1)
#define FUSE_IOMAP_OP_REPORT		(1U << 2)
#define FUSE_IOMAP_OP_FAULT		(1U << 3)
#define FUSE_IOMAP_OP_DIRECT		(1U << 4)
#define FUSE_IOMAP_OP_NOWAIT		(1U << 5)
#define FUSE_IOMAP_OP_OVERWRITE_ONLY	(1U << 6)
#define FUSE_IOMAP_OP_UNSHARE		(1U << 7)
#define FUSE_IOMAP_OP_DAX		(1U << 8)
#define FUSE_IOMAP_OP_ATOMIC		(1U << 9)
#define FUSE_IOMAP_OP_DONTCACHE		(1U << 10)

/* swapfile config operation */
#define FUSE_IOMAP_OP_SWAPFILE		(1U << 30)

/* pagecache writeback operation */
#define FUSE_IOMAP_OP_WRITEBACK		(1U << 31)

#define FUSE_IOMAP_NULL_ADDR		(-1ULL)	/* addr is not valid */

struct fuse_iomap_io {
	uint64_t offset;	/* file offset of mapping, bytes */
	uint64_t length;	/* length of mapping, bytes */
	uint64_t addr;		/* disk offset of mapping, bytes */
	uint16_t type;		/* FUSE_IOMAP_TYPE_* */
	uint16_t flags;		/* FUSE_IOMAP_F_* */
	uint32_t dev;		/* device cookie */
};

struct fuse_iomap_begin_in {
	uint32_t opflags;	/* FUSE_IOMAP_OP_* */
	uint32_t reserved;	/* zero */
	uint64_t attr_ino;	/* matches fuse_attr:ino */
	uint64_t pos;		/* file position, in bytes */
	uint64_t count;		/* operation length, in bytes */
};

struct fuse_iomap_begin_out {
	/* read file data from here */
	struct fuse_iomap_io	read;

	/* write file data to here, if applicable */
	struct fuse_iomap_io	write;
};

struct fuse_iomap_end_in {
	uint32_t opflags;	/* FUSE_IOMAP_OP_* */
	uint32_t reserved;	/* zero */
	uint64_t attr_ino;	/* matches fuse_attr:ino */
	uint64_t pos;		/* file position, in bytes */
	uint64_t count;		/* operation length, in bytes */
	int64_t written;	/* bytes processed */

	/* mapping that the kernel acted upon */
	struct fuse_iomap_io	map;
};

/* out of place write extent */
#define FUSE_IOMAP_IOEND_SHARED		(1U << 0)
/* unwritten extent */
#define FUSE_IOMAP_IOEND_UNWRITTEN	(1U << 1)
/* don't merge into previous ioend */
#define FUSE_IOMAP_IOEND_BOUNDARY	(1U << 2)
/* is direct I/O */
#define FUSE_IOMAP_IOEND_DIRECT		(1U << 3)
/* is append ioend */
#define FUSE_IOMAP_IOEND_APPEND		(1U << 4)
/* is pagecache writeback */
#define FUSE_IOMAP_IOEND_WRITEBACK	(1U << 5)
/* swapfile deactivation */
#define FUSE_IOMAP_IOEND_SWAPOFF	(1U << 6)

struct fuse_iomap_ioend_in {
	uint32_t flags;		/* FUSE_IOMAP_IOEND_* */
	int32_t error;		/* negative errno or 0 */
	uint64_t attr_ino;	/* matches fuse_attr:ino */
	uint64_t pos;		/* file position, in bytes */
	uint64_t new_addr;	/* disk offset of new mapping, in bytes */
	uint64_t written;	/* bytes processed */
	uint32_t dev;		/* device cookie */
	uint32_t pad;		/* zero */
};

struct fuse_iomap_ioend_out {
	uint64_t newsize;	/* new ondisk size */
};

/* Signal that reads and writes go to the same storage. */
static inline void
fuse_iomap_begin_pure_overwrite(struct fuse_iomap_begin_out *outarg)
{
	outarg->write.addr = FUSE_IOMAP_NULL_ADDR;
	outarg->write.offset = outarg->read.offset;
	outarg->write.length = outarg->read.length;
	outarg->write.type = FUSE_IOMAP_TYPE_PURE_OVERWRITE;
	outarg->write.flags = 0;
	outarg->write.dev = FUSE_IOMAP_DEV_NULL;
}

struct fuse_iomap_bpf_ops {
	/**
	 * @iomap_begin: override iomap_begin.  See FUSE_IOMAP_BEGIN for
	 * details.
	 */
	int (*iomap_begin)(uint64_t nodeid, uint64_t pos, uint64_t count,
			   uint32_t opflags,
			   struct fuse_iomap_begin_out *outarg);

	/**
	 * @iomap_end: override iomap_end.  See FUSE_IOMAP_END for
	 * details.
	 */
	int (*iomap_end)(uint64_t nodeid, uint64_t pos, uint64_t count,
			 int64_t written, uint32_t opflags);

	/**
	 * @iomap_ioend: override iomap_ioend.  See FUSE_IOMAP_IOEND for
	 * details.
	 */
	int (*iomap_ioend)(uint64_t nodeid, uint64_t pos, int64_t written,
			   uint32_t ioendflags, int error, uint32_t dev,
			   uint64_t new_addr,
			   struct fuse_iomap_ioend_out *outarg);

	/**
	 * @fuse_fd: file descriptor of the open fuse device
	 */
	int fuse_fd;

	/**
	 * @zeropad: Explicitly pad to zero.
	 */
	unsigned int zeropad;

	/**
	 * @name: string describing the fuse iomap bpf operations
	 */
	char name[16];
};

/* BPF code must be GPLv2 */
#define DECLARE_GPL2_LICENSE_FOR_FUSE_IOMAP_BPF \
	char LICENSE[] SEC("license") = "GPL v2";

/* Macros to handle creating iomap_ops override functions */
#define FUSE_IOMAP_BEGIN_BPF_FUNC(name) \
SEC("struct_ops/iomap_begin") \
int BPF_PROG(name, uint64_t nodeid, uint64_t pos, uint64_t count, \
	     uint32_t opflags, struct fuse_iomap_begin_out *outarg)

#define FUSE_IOMAP_END_BPF_FUNC(name) \
SEC("struct_ops/iomap_end") \
int BPF_PROG(name, uint64_t nodeid, uint64_t pos, uint64_t count, \
	     int64_t written, uint32_t opflags)

#define FUSE_IOMAP_IOEND_BPF_FUNC(name) \
SEC("struct_ops/iomap_ioend") \
int BPF_PROG(name, uint64_t nodeid, uint64_t pos, int64_t written, \
	     uint32_t ioendflags, int error, uint32_t dev, uint64_t new_addr, \
	     struct fuse_iomap_ioend_out *outarg)

/*
 * XXX: The BPF compiler plays some weird shenanigans with argument passing
 * conventions, which means that the actual function signature of BPF_PROG
 * functions does not actually match the C definitions.  Hence the horrible
 * (void *) casts below.
 */
#define DEFINE_FUSE_IOMAP_BPF_OPS(ops_name, fancy_name, begin_fn, end_fn, ioend_fn) \
SEC(".struct_ops.link") \
struct fuse_iomap_bpf_ops ops_name = { \
	.iomap_begin	= (void *)begin_fn, \
	.iomap_end	= (void *)end_fn, \
	.iomap_ioend	= (void *)ioend_fn, \
	.name		= fancy_name, \
}

/*
 * Define a struct type to contain all the information necessary to administer
 * a BPF override of iomap ops.
 */
#define DECLARE_FUSE_IOMAP_BPF_CONTROL_STRUCT(module_name) \
struct module_name ## _ctl { \
	struct module_name *skel; \
	struct bpf_link *link; \
}

/* Declare a variable to hold BPF override information. */
#define DECLARE_FUSE_IOMAP_BPF_CONTROL(module_name, name) \
struct module_name ## _ctl name

/* Define and zero-initialize a variable to hold BPF override information. */
#define DEFINE_FUSE_IOMAP_BPF_CONTROL(module_name, name) \
struct module_name ## _ctl name = { }

/*
 * Define a function to load a BPF override of iomap ops for a specific
 * fuse session.
 */
#define DEFINE_FUSE_IOMAP_BPF_SETUP_FUNC(module_name, ops_name) \
int module_name ## _ctl_setup(struct module_name ## _ctl *arg, \
			      struct fuse_session *se) \
{ \
	int err; \
\
	arg->skel = module_name ## __open(); \
	if (!arg->skel) \
		return -ENOENT; \
\
	arg->skel->struct_ops.ops_name->fuse_fd = fuse_session_fd(se); \
\
	err = module_name ## __load(arg->skel); \
	if (err) { \
		err = -EINVAL; \
		goto cleanup; \
	} \
\
	arg->link = bpf_map__attach_struct_ops(arg->skel->maps.ops_name); \
	if (!arg->link) { \
		err = -errno; \
		goto cleanup; \
	} \
\
	return 0; \
\
cleanup: \
	module_name ## __destroy(arg->skel); \
	arg->skel = NULL; \
	return err; \
}

/*
 * Define a function to unload a BPF override of iomap ops for a specific
 * fuse session.
 */
#define DEFINE_FUSE_IOMAP_BPF_CLEANUP_FUNC(module_name) \
void module_name ## _ctl_cleanup(struct module_name ## _ctl *arg) \
{ \
	if (arg->link) { \
		bpf_link__destroy(arg->link); \
		arg->link = NULL; \
	} \
\
	if (arg->skel) { \
		module_name ## __destroy(arg->skel); \
		arg->skel = NULL; \
	} \
}

/*
 * Define all the necessary code and data to load a BPF override of iomap ops
 * for a specific fuse session.
 */
#define DEFINE_FUSE_IOMAP_BPF_MODULE(module_name, ops_name) \
DECLARE_FUSE_IOMAP_BPF_CONTROL_STRUCT(module_name); \
static DEFINE_FUSE_IOMAP_BPF_SETUP_FUNC(module_name, ops_name) \
static DEFINE_FUSE_IOMAP_BPF_CLEANUP_FUNC(module_name)

#endif /* FUSE_IOMAP_BPF_H_ */
