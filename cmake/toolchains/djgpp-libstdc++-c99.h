/** @file
	@brief Restores the C99 maths functions `std::` is missing on the DJGPP toolchain

	Force-included into every C++ translation unit by `cmake/toolchains/djgpp.cmake`, the same
	arrangement as `ps3-libstdc++-c99.h` and `amiga-libstdc++-c99.h`.
*/

#ifndef __JAZZ2_DJGPP_LIBSTDCXX_C99_H__
#define __JAZZ2_DJGPP_LIBSTDCXX_C99_H__

#if defined(__cplusplus)

#include <math.h>
#include <stddef.h>

// Missing in DJGPP's C library, implemented in Sources/nCine/Backends/Dos/DosLibcCompat.c
extern "C" {
	unsigned long wcstoul(const wchar_t* nptr, wchar_t** endptr, int base);
	double fmin(double x, double y);
	double fmax(double x, double y);
	float fminf(float x, float y);
	float fmaxf(float x, float y);
	double nearbyint(double x);
	float nearbyintf(float x);
	float exp2f(float x);
}

namespace std {
	using ::copysign;
	using ::exp2;
	using ::log2;
	using ::lround;
	using ::llround;
	using ::round;
	using ::trunc;
	using ::cbrt;
	using ::hypot;
	using ::nearbyint;
	using ::rint;
	using ::fmin;
	using ::fmax;

	inline float copysign(float x, float y) { return ::copysignf(x, y); }
	inline float exp2(float x) { return ::exp2f(x); }
	inline float log2(float x) { return ::log2f(x); }
	inline long lround(float x) { return ::lroundf(x); }
	inline long long llround(float x) { return ::llroundf(x); }
	inline float round(float x) { return ::roundf(x); }
	inline float trunc(float x) { return ::truncf(x); }
	inline float cbrt(float x) { return ::cbrtf(x); }
	inline float hypot(float x, float y) { return ::hypotf(x, y); }
	inline float nearbyint(float x) { return ::nearbyintf(x); }
	inline float rint(float x) { return ::rintf(x); }
	inline float fmin(float x, float y) { return ::fminf(x, y); }
	inline float fmax(float x, float y) { return ::fmaxf(x, y); }

	// `long double` overloads only keep a call with such an argument unambiguous
	inline long double copysign(long double x, long double y) { return ::copysign(double(x), double(y)); }
	inline long double exp2(long double x) { return ::exp2(double(x)); }
	inline long double log2(long double x) { return ::log2(double(x)); }
	inline long lround(long double x) { return ::lround(double(x)); }
	inline long long llround(long double x) { return ::llround(double(x)); }
	inline long double round(long double x) { return ::round(double(x)); }
	inline long double trunc(long double x) { return ::trunc(double(x)); }
	inline long double cbrt(long double x) { return ::cbrt(double(x)); }
	inline long double hypot(long double x, long double y) { return ::hypot(double(x), double(y)); }
	inline long double nearbyint(long double x) { return ::nearbyint(double(x)); }
	inline long double rint(long double x) { return ::rint(double(x)); }
	inline long double fmin(long double x, long double y) { return ::fmin(double(x), double(y)); }
	inline long double fmax(long double x, long double y) { return ::fmax(double(x), double(y)); }
}

#endif

#endif
