#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8

/* There is only ever one process, so every lock is granted */
int flock(int fd, int operation);

#ifdef __cplusplus
}
#endif
