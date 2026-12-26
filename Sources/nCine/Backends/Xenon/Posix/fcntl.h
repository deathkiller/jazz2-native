#pragma once

#include_next <fcntl.h>

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FALLOC_FL_KEEP_SIZE 1

/* Always fails with ENOSYS */
int fallocate(int fd, int mode, off_t offset, off_t length);

#ifdef __cplusplus
}
#endif
