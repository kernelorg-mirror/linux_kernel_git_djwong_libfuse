/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2025-2026 Oracle.
 * Author: Darrick J. Wong <djwong@kernel.org>
 *
 * This program can be distributed under the terms of the GNU LGPLv2.
 * See the file LGPL2.txt.
 */
#ifndef FUSE_LOOPDEV_H_
#define FUSE_LOOPDEV_H_

#ifdef __cplusplus
extern "C" {
#endif

/**
 * If possible, set up a loop device for the given file fd.  Return the opened
 * loop device fd and the path to the loop device.  The loop device will be
 * removed when the last close() occurs.
 *
 * @param file_fd an open file
 * @param open_flags O_* flags that were used to open file_fd
 * @param path the path to the open regular file
 * @param timeout spend this much time waiting to lock the file
 * @param loop_fd set to an open fd to the new loop device or
 *        -1 if setting up a loop device is not possible or appropriate
 * @param loop_dev (optional) set to a pointer to the path to the loop device
 * @return 0 for success, or negative errno on failure
 */
int fuse_loopdev_setup(int file_fd, int open_flags, const char *path,
		       unsigned int timeout, int *loop_fd, char **loop_dev);

#ifdef __cplusplus
}
#endif

#endif /* FUSE_LOOPDEV_H_ */
