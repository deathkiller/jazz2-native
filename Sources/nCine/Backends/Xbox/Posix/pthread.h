#pragma once

/* Only what a single-threaded build asks for, which is to tell the current thread from the ones SDL creates */

#ifdef __cplusplus
extern "C" {
#endif

typedef void* pthread_t;

pthread_t pthread_self(void);

#ifdef __cplusplus
}
#endif
