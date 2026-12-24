#pragma once

#include_next <time.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int clockid_t;

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
#define CLOCK_MONOTONIC_COARSE CLOCK_MONOTONIC

extern long timezone;

int clock_gettime(clockid_t clock, struct timespec* ts);
int clock_getres(clockid_t clock, struct timespec* ts);
int nanosleep(const struct timespec* requested, struct timespec* remaining);
void tzset(void);

#ifdef __cplusplus
}
#endif
