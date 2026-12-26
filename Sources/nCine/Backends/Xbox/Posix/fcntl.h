#pragma once

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define O_RDONLY    0x0000
#define O_WRONLY    0x0001
#define O_RDWR      0x0002
#define O_ACCMODE   0x0003
#define O_APPEND    0x0008
#define O_CREAT     0x0100
#define O_TRUNC     0x0200
#define O_EXCL      0x0400
/* Nothing to leave a descriptor to, there is no exec */
#define O_CLOEXEC   0

#define AT_FDCWD            (-100)
#define AT_SYMLINK_NOFOLLOW 0x0100

#define FALLOC_FL_KEEP_SIZE 0x01

int open(const char* path, int flags, ...);
/* Always fails with ENOSYS, which callers have to expect of a filesystem anyway */
int fallocate(int fd, int mode, off_t offset, off_t length);

#ifdef __cplusplus
}
#endif
