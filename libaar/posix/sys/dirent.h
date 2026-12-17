/*
 * The directory stream types for newlib's <dirent.h>, which includes this
 * header in place of newlib's own <sys/dirent.h>; that one stops the build
 * on a target without directories. libaar/src/syscalls.c implements opendir,
 * readdir, rewinddir and closedir over aar_file_list_*. The other functions
 * that <dirent.h> declares (readdir_r, scandir, alphasort, seekdir, telldir,
 * dirfd, fdopendir) are not provided and fail to link.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef AAR_POSIX_SYS_DIRENT_H
#define AAR_POSIX_SYS_DIRENT_H

#include <sys/cdefs.h>
#include <sys/types.h>

#if __BSD_VISIBLE
#define MAXNAMLEN 255
#endif

#define _DIRENT_HAVE_D_TYPE 1

#define DT_UNKNOWN 0
#define DT_DIR     4
#define DT_REG     8

struct dirent {
    ino_t d_ino;           /* the place in the listing, never 0 */
    unsigned char d_type;  /* DT_DIR or DT_REG */
    char d_name[256];      /* at most 255 bytes and a NUL */
};

typedef struct aar_dir DIR;

#endif
