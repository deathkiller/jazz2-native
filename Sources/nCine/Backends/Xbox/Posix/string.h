#pragma once

#include_next <string.h>

#ifdef __cplusplus
extern "C" {
#endif

size_t strnlen(const char* s, size_t maxLength);

#ifdef __cplusplus
}
#endif
