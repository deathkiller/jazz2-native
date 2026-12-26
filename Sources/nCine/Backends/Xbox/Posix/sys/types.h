#pragma once

/* Part of the POSIX surface over the kernel of the Xbox, see XboxPosix.c */

#include <stddef.h>
#include <stdint.h>
#include <stat.h>	/* nxdk's own, for mode_t */

typedef int64_t off_t;
typedef int32_t ssize_t;
typedef int32_t pid_t;
typedef uint32_t uid_t;
typedef uint32_t gid_t;
typedef uint32_t ino_t;
typedef uint32_t dev_t;
typedef uint32_t nlink_t;
typedef int32_t blksize_t;
typedef int64_t blkcnt_t;
typedef uint32_t useconds_t;
typedef int32_t suseconds_t;
