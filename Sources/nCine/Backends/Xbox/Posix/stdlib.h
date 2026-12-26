#pragma once

#include_next <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
	In nxdk these are only failed assertions, but they share the object file with functions it needs itself, so they can't
	be simply defined again. They are redirected to different symbols instead, see `XboxPosix.c`.
*/
double strtod(const char* __restrict, char** __restrict) __asm__("_xbox_strtod");
float strtof(const char* __restrict, char** __restrict) __asm__("_xbox_strtof");
long double strtold(const char* __restrict, char** __restrict) __asm__("_xbox_strtold");

#ifdef __cplusplus
}
#endif
