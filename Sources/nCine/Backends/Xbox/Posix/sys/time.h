#pragma once

#include <sys/types.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

struct timeval {
	long tv_sec;
	long tv_usec;
};

int gettimeofday(struct timeval* tv, void* tz);

#ifdef __cplusplus
}
#endif
