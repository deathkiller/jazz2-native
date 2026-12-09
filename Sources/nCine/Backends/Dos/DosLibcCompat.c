/*
	Fills the few C library gaps the rest of the game trips over on DJGPP (MS-DOS). The declarations for
	C++ callers are in cmake/toolchains/djgpp-libstdc++-c99.h, which the toolchain force-includes.
*/

#if defined(__DJGPP__)

#include <math.h>
#include <stddef.h>

unsigned long wcstoul(const wchar_t* nptr, wchar_t** endptr, int base);
double fmin(double x, double y);
double fmax(double x, double y);
float fminf(float x, float y);
float fmaxf(float x, float y);
double nearbyint(double x);
float nearbyintf(float x);
float exp2f(float x);

/* A NaN argument is treated as missing, as C99 requires */
double fmin(double x, double y)
{
	return (isnan(x) ? y : (isnan(y) ? x : (x < y ? x : y)));
}

double fmax(double x, double y)
{
	return (isnan(x) ? y : (isnan(y) ? x : (x > y ? x : y)));
}

float fminf(float x, float y)
{
	return (isnan(x) ? y : (isnan(y) ? x : (x < y ? x : y)));
}

float fmaxf(float x, float y)
{
	return (isnan(x) ? y : (isnan(y) ? x : (x > y ? x : y)));
}

/* Floating-point exceptions are masked, so rounding without raising "inexact" is the same as rint() */
double nearbyint(double x)
{
	return rint(x);
}

float nearbyintf(float x)
{
	return rintf(x);
}

float exp2f(float x)
{
	return (float)exp2(x);
}

/* The same implementation as in AmigaLibcCompat.c */
unsigned long wcstoul(const wchar_t* nptr, wchar_t** endptr, int base)
{
	const wchar_t* p = nptr;
	while (*p == L' ' || *p == L'\t') {
		p++;
	}
	int negative = 0;
	if (*p == L'+' || *p == L'-') {
		negative = (*p == L'-');
		p++;
	}
	if ((base == 0 || base == 16) && p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) {
		p += 2;
		base = 16;
	} else if (base == 0) {
		base = (p[0] == L'0' ? 8 : 10);
	}
	unsigned long value = 0;
	const wchar_t* start = p;
	for (;;) {
		wchar_t c = *p;
		int digit;
		if (c >= L'0' && c <= L'9') {
			digit = (int)(c - L'0');
		} else if (c >= L'a' && c <= L'z') {
			digit = (int)(c - L'a') + 10;
		} else if (c >= L'A' && c <= L'Z') {
			digit = (int)(c - L'A') + 10;
		} else {
			break;
		}
		if (digit >= base) {
			break;
		}
		value = value * (unsigned long)base + (unsigned long)digit;
		p++;
	}
	if (endptr != NULL) {
		*endptr = (wchar_t*)(p != start ? p : nptr);
	}
	return (negative ? (unsigned long)(-(long)value) : value);
}

#endif
