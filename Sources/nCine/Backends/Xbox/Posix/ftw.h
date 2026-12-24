#pragma once

#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FTW_F     0
#define FTW_D     1
#define FTW_DP    5

#define FTW_PHYS  1
#define FTW_DEPTH 8

struct FTW {
	int base;
	int level;
};

typedef int (*__nftw_func_t)(const char* path, const struct stat* sb, int type, struct FTW* ftw);

/* Always goes depth-first, whatever the flags are */
int nftw(const char* path, __nftw_func_t callback, int maxDescriptors, int flags);

#ifdef __cplusplus
}
#endif
