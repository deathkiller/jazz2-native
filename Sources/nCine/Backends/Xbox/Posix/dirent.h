#pragma once

#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DT_UNKNOWN 0
#define DT_DIR     4
#define DT_REG     8
#define DT_LNK     10

#define _DIRENT_HAVE_D_TYPE

struct dirent {
	ino_t d_ino;
	unsigned char d_type;
	char d_name[260];
};

typedef struct XboxDirectory DIR;

DIR* opendir(const char* path);
struct dirent* readdir(DIR* dir);
int closedir(DIR* dir);
/* The result is only good for fstatat() */
int dirfd(DIR* dir);

#ifdef __cplusplus
}
#endif
