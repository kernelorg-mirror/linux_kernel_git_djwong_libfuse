/*
 * FUSE: Filesystem in Userspace
 * Copyright (C) 2001-2007  Miklos Szeredi <miklos@szeredi.hu>
 *
 * This program can be distributed under the terms of the GNU GPLv2.
 * See the file GPL2.txt.
 */
/* This program parses fuse.conf */
#define _GNU_SOURCE
#include "fuse_config.h"
#include "mount_util.h"
#include "util.h"
#include "fuser_conf.h"

#include <string.h>
#include <stddef.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <mntent.h>
#include <unistd.h>

#if defined HAVE_LISTMOUNT
#include <linux/mount.h>
#include <syscall.h>
#include <stdint.h>
#endif

int user_allow_other;
int mount_max = 1000;

// Older versions of musl libc don't unescape entries in /etc/mtab

// unescapes octal sequences like \040 in-place
// That's ok, because unescaping can not extend the length of the string.
void unescape(char *buf)
{
	char *src = buf;
	char *dest = buf;

	while (1) {
		char *next_src = strchrnul(src, '\\');
		int offset = next_src - src;

		memmove(dest, src, offset);
		src = next_src;
		dest += offset;

		if (*src == '\0') {
			*dest = *src;
			return;
		}
		src++;

		if ('0' <= src[0] && src[0] < '2' &&
		    '0' <= src[1] && src[1] < '8' &&
		    '0' <= src[2] && src[2] < '8') {
			*dest++ = (src[0] - '0') << 6
				| (src[1] - '0') << 3
				| (src[2] - '0') << 0;
			src += 3;
		} else if (src[0] == '\\') {
			*dest++ = '\\';
			src += 1;
		} else {
			*dest++ = '\\';
		}
	}
}

#ifndef IGNORE_MTAB
static int count_fuse_fs_mtab(const char *progname)
{
	struct mntent *entp;
	int count = 0;
	const char *mtab = _PATH_MOUNTED;
	FILE *fp = setmntent(mtab, "r");

	if (fp == NULL) {
		fprintf(stderr, "%s: failed to open %s: %s\n", progname, mtab,
			strerror(errno));
		return -1;
	}
	while ((entp = GETMNTENT(fp)) != NULL) {
		if (strcmp(entp->mnt_type, "fuse") == 0 ||
		    strncmp(entp->mnt_type, "fuse.", 5) == 0)
			count++;
	}
	endmntent(fp);
	return count;
}

#ifdef HAVE_LISTMOUNT
static int count_fuse_fs_ls_mnt(const char *progname)
{
	#define SMBUF_SIZE 1024
	#define MNT_ID_LEN 128

	int fuse_count = 0;
	int n_mounts = 0;
	int ret = 0;
	uint64_t mnt_ids[MNT_ID_LEN];
	unsigned char smbuf[SMBUF_SIZE];
	struct mnt_id_req req = {
		.size = sizeof(struct mnt_id_req),
	};
	struct statmount *sm;

	for (;;) {
		req.mnt_id = LSMT_ROOT;

		n_mounts = syscall(SYS_listmount, &req, &mnt_ids, MNT_ID_LEN, 0);
		if (n_mounts == -1) {
			if (errno != ENOSYS) {
				fprintf(stderr, "%s: failed to list mounts: %s\n", progname,
					strerror(errno));
			}
			return -1;
		}

		for (int i = 0; i < n_mounts; i++) {
			req.mnt_id = mnt_ids[i];
			req.param = STATMOUNT_FS_TYPE;
			ret = syscall(SYS_statmount, &req, &smbuf, SMBUF_SIZE, 0);
			if (ret) {
				if (errno == ENOENT)
					continue;

				fprintf(stderr, "%s: failed to stat mount %lld: %s\n", progname,
					req.mnt_id, strerror(errno));
				return -1;
			}

			sm = (struct statmount *)smbuf;
			if (sm->mask & STATMOUNT_FS_TYPE &&
			    strcmp(&sm->str[sm->fs_type], "fuse") == 0)
				fuse_count++;
		}

		if (n_mounts < MNT_ID_LEN)
			break;
		req.param = mnt_ids[MNT_ID_LEN - 1];
	}
	return fuse_count;
}

int count_fuse_fs(const char *progname)
{
	int count = count_fuse_fs_ls_mnt(progname);

	return count >= 0 ? count : count_fuse_fs_mtab(progname);
}
#else
int count_fuse_fs(const char *progname)
{
	return count_fuse_fs_mtab(progname);
}
#endif /* HAVE_LISTMOUNT */
#else
static int count_fuse_fs(const char *progname)
{
	return 0;
}
#endif /* IGNORE_MTAB */

static void strip_line(char *line)
{
	char *s = strchr(line, '#');

	if (s != NULL)
		s[0] = '\0';
	for (s = line + strlen(line) - 1;
	     s >= line && isspace((unsigned char) *s); s--) {
	}
	s[1] = '\0';
	for (s = line; isspace((unsigned char) *s); s++)
		; /* empty */
	if (s != line)
		memmove(line, s, strlen(s)+1);
}

static void parse_line(const char *progname, char *line, int linenum)
{
	int tmp;

	if (strcmp(line, "user_allow_other") == 0)
		user_allow_other = 1;
	else if (sscanf(line, "mount_max = %i", &tmp) == 1)
		mount_max = tmp;
	else if (line[0])
		fprintf(stderr,
			"%s: unknown parameter in %s at line %i: '%s'\n",
			progname, FUSE_CONF, linenum, line);
}

void read_conf(const char *progname)
{
	FILE *fp = fopen(FUSE_CONF, "r");

	if (fp != NULL) {
		int linenum = 1;
		char line[256];
		int isnewline = 1;

		while (fgets(line, sizeof(line), fp) != NULL) {
			if (isnewline) {
				if (line[strlen(line)-1] == '\n') {
					strip_line(line);
					parse_line(progname, line, linenum);
				} else {
					isnewline = 0;
				}
			} else if (line[strlen(line)-1] == '\n') {
				fprintf(stderr, "%s: reading %s: line %i too long\n",
					progname, FUSE_CONF, linenum);

				isnewline = 1;
			}
			if (isnewline)
				linenum++;
		}
		if (!isnewline) {
			fprintf(stderr, "%s: reading %s: missing newline at end of file\n",
				progname, FUSE_CONF);

		}
		if (ferror(fp)) {
			fprintf(stderr, "%s: reading %s: read failed\n", progname, FUSE_CONF);
			exit(1);
		}
		fclose(fp);
	} else if (errno != ENOENT) {
		bool fatal = (errno != EACCES && errno != ELOOP &&
			      errno != ENAMETOOLONG && errno != ENOTDIR &&
			      errno != EOVERFLOW);
		fprintf(stderr, "%s: failed to open %s: %s\n",
			progname, FUSE_CONF, strerror(errno));
		if (fatal)
			exit(1);
	}
}
