#ifndef FUSE_SINGLE_FILE_H_
#define FUSE_SINGLE_FILE_H_

struct single_file {
	int backing_fd;

	uint64_t isize;
	uint64_t blocks;

	mode_t mode;

	/* really booleans */
	int ro;
	int allow_dio;
	int sync;

	int awu_min, awu_max;
	unsigned int blocksize;

	struct timespec atime;
	struct timespec mtime;

	pthread_mutex_t lock;

	bool uses_iomap;
	bool fixed_size;
};

#define SINGLE_PARENT_INO_DEFAULT	(FUSE_ROOT_ID)
#define SINGLE_FILE_INO_DEFAULT		(2)

extern const char *single_file_name;
extern fuse_ino_t single_parent_ino;
extern fuse_ino_t single_file_ino;
extern struct single_file single_file;
extern uint64_t (*single_file_calc_st_blocks)(void);
extern uint64_t (*single_file_calc_bfree)(void);
extern uint64_t (*single_file_calc_blocks)(void);

void single_file_readdir(fuse_req_t req, fuse_ino_t ino, size_t size,
				off_t off, struct fuse_file_info *fi);
bool is_single_file_child(fuse_ino_t parent, const char *name);

void single_file_statfs(fuse_req_t req, fuse_ino_t ino);

void single_file_statx(fuse_req_t req, fuse_ino_t ino, int flags, int mask,
		       struct fuse_file_info *fi);

void single_file_configure_atomic_write(void);

void single_file_getattr(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi);
void single_file_setattr(fuse_req_t req, fuse_ino_t ino, struct stat *attr,
			 int to_set, struct fuse_file_info *fi);

void single_file_lookup(fuse_req_t req, fuse_ino_t parent, const char *name);
void single_file_open(fuse_req_t req, fuse_ino_t ino, struct fuse_file_info *fi);

static inline uint64_t b_to_fsbt(uint64_t off)
{
	return off / single_file.blocksize;
}

static inline uint64_t b_to_fsb(uint64_t off)
{
	return (off + single_file.blocksize - 1) / single_file.blocksize;
}

static inline uint64_t fsb_to_b(uint64_t fsb)
{
	return fsb * single_file.blocksize;
}

enum single_file_opt_keys {
	SINGLE_FILE_RO = 171717, /* how many options could we possibly have? */
	SINGLE_FILE_RW,
	SINGLE_FILE_DIO,
	SINGLE_FILE_NODIO,
	SINGLE_FILE_SYNC,
	SINGLE_FILE_NOSYNC,
	SINGLE_FILE_SIZE,
	SINGLE_FILE_BLOCKSIZE,

	SINGLE_FILE_NR_KEYS,
};

#define SINGLE_FILE_OPT_KEYS \
	FUSE_OPT_KEY("ro",		SINGLE_FILE_RO), \
	FUSE_OPT_KEY("rw",		SINGLE_FILE_RW), \
	FUSE_OPT_KEY("dio",		SINGLE_FILE_DIO), \
	FUSE_OPT_KEY("nodio",		SINGLE_FILE_NODIO), \
	FUSE_OPT_KEY("sync",		SINGLE_FILE_SYNC), \
	FUSE_OPT_KEY("nosync",		SINGLE_FILE_NOSYNC), \
	FUSE_OPT_KEY("size=%s",		SINGLE_FILE_SIZE), \
	FUSE_OPT_KEY("blocksize=%s",	SINGLE_FILE_BLOCKSIZE)

int single_file_opt_proc(void *data, const char *arg, int key, struct fuse_args *outargs);

int reply_buf_limited(fuse_req_t req, const char *buf, size_t bufsize, off_t off, size_t maxsize);
unsigned long long parse_num_blocks(const char *arg, int log_block_size);

#endif /* FUSE_SINGLE_FILE_H_ */
