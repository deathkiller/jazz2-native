#pragma once

#include_next <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

/* It's in libxenon, but newlib declares it only for systems that have links */
int lstat(const char* path, struct stat* sb);

#ifdef __cplusplus
}
#endif
