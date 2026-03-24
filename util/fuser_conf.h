/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2001-2007  Miklos Szeredi <miklos@szeredi.hu>
 *
 * This program can be distributed under the terms of the GNU LGPLv2.
 * See the file LGPL2.txt.
 */
#ifndef FUSER_CONF_H_
#define FUSER_CONF_H_

extern int user_allow_other;
extern int mount_max;

void unescape(char *buf);

#ifdef GETMNTENT_NEEDS_UNESCAPING
static inline struct mntent *GETMNTENT(FILE *stream)
{
	struct mntent *entp = getmntent(stream);

	if (entp != NULL) {
		unescape(entp->mnt_fsname);
		unescape(entp->mnt_dir);
		unescape(entp->mnt_type);
		unescape(entp->mnt_opts);
	}
	return entp;
}
#else
#define GETMNTENT getmntent
#endif // GETMNTENT_NEEDS_UNESCAPING

int count_fuse_fs(const char *progname);

void read_conf(const char *progname);

#endif /* FUSER_CONF_H_ */
