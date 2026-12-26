#pragma once

#include_next <time.h>

#ifdef __cplusplus
extern "C" {
#endif

/* newlib declares these only for systems that have them */
#if !defined(CLOCK_REALTIME)
#	define CLOCK_REALTIME ((clockid_t)1)
#endif
#if !defined(CLOCK_MONOTONIC)
#	define CLOCK_MONOTONIC ((clockid_t)4)
#endif
#define CLOCK_MONOTONIC_COARSE CLOCK_MONOTONIC

int clock_gettime(clockid_t clock, struct timespec* ts);
int clock_getres(clockid_t clock, struct timespec* ts);
int nanosleep(const struct timespec* requested, struct timespec* remaining);

#ifdef __cplusplus
}
#endif
