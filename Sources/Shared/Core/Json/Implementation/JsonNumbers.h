#pragma once

#include "../../../Common.h"

#include <cstring>

#if defined(DEATH_TARGET_MSVC) && !defined(DEATH_TARGET_CLANG)
#	include <intrin.h>
#endif

namespace Death { namespace Json { namespace Implementation {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	// Longest text written by the functions below, including the sign
	constexpr std::size_t MaxNumberLength = 32;

	// The value can't be zero
	DEATH_ALWAYS_INLINE std::int32_t CountTrailingZeros(std::uint64_t value) noexcept
	{
#if defined(DEATH_TARGET_MSVC) && !defined(DEATH_TARGET_CLANG)
		unsigned long index;
#	if defined(_M_X64) || defined(_M_ARM64) || defined(_M_ARM64EC)
		_BitScanForward64(&index, value);
		return std::int32_t(index);
#	else
		if (_BitScanForward(&index, std::uint32_t(value))) {
			return std::int32_t(index);
		}
		_BitScanForward(&index, std::uint32_t(value >> 32));
		return std::int32_t(index) + 32;
#	endif
#else
		return __builtin_ctzll(value);
#endif
	}

#if !defined(DEATH_TARGET_BIG_ENDIAN)
	// Converts 8 digits at once, the first one is in the lowest byte. Returns `false` if there's anything else.
	DEATH_ALWAYS_INLINE bool TryParseEightDigits(std::uint64_t value, std::uint32_t& result) noexcept
	{
		if ((((value + 0x4646464646464646u) | (value - 0x3030303030303030u)) & 0x8080808080808080u) != 0) {
			return false;
		}
		value -= 0x3030303030303030u;
		value = (value * 10) + (value >> 8);
		value = (((value & 0x000000FF000000FFu) * 0x000F424000000064u) + (((value >> 16) & 0x000000FF000000FFu) * 0x0000271000000001u)) >> 32;
		result = std::uint32_t(value);
		return true;
	}
#endif

	// Converts a number of up to 8 digits if it takes everything up to `end`, which is the position
	// of the next token. There's no loop, because its number of iterations couldn't be predicted.
	// Returns `false` for anything else, including other valid numbers.
	DEATH_ALWAYS_INLINE bool TryParseShortInteger(const char* text, std::size_t begin, std::size_t end, std::int64_t& result) noexcept
	{
#if defined(DEATH_TARGET_BIG_ENDIAN)
		return false;
#else
		bool isNegative = (text[begin] == '-');
		begin += (isNegative ? 1 : 0);
		std::size_t length = end - begin;
		// A quote can't be right after a number, and minus zero isn't an integer
		if (length - 1 >= 8 || end < 8 || text[end] == '"' || (text[begin] == '0' && (length > 1 || isNegative))) {
			return false;
		}
		// The last 8 characters contain also something before the digits, it's replaced with zeros
		std::uint64_t part;
		std::memcpy(&part, text + end - 8, sizeof(part));
		std::uint64_t mask = ~std::uint64_t(0) << (64 - length * 8);
		part = (part & mask) | (0x3030303030303030u & ~mask);
		std::uint32_t digits;
		if (!TryParseEightDigits(part, digits)) {
			return false;
		}
		result = (isNegative ? -std::int64_t(digits) : std::int64_t(digits));
		return true;
#endif
	}

	// The same for a number of up to 19 characters with an optional fraction and without an exponent
	bool TryParseShortDouble(const char* begin, const char* end, double& result) noexcept;

	// Converts text that is known to be a valid JSON number, always correctly rounded. Everything is done with integers,
	// so the result doesn't depend on the floating-point model of the compiler. Returns `false` if it's out of range.
	bool ParseDouble(const char* begin, const char* end, double& result) noexcept;

	// Converts text that is known to be a valid JSON number without a fraction and an exponent, returns `false` if it doesn't fit
	bool ParseInteger(const char* begin, const char* end, bool& isNegative, std::uint64_t& magnitude) noexcept;

	// Returns `false` for infinity and NaN, works also with `-ffast-math`
	bool IsFiniteNumber(double value) noexcept;

	// Converts a number to an integer if it has no fractional part and fits
	bool ToExactInteger(double value, bool& isNegative, std::uint64_t& magnitude) noexcept;

	// These write a number to a buffer of at least `MaxNumberLength` bytes and return its length. Floating-point numbers
	// are written with the fewest digits that read back as the same value, whole ones with ".0" to stay floating-point.
	std::size_t FormatInt64(char* buffer, std::int64_t value) noexcept;
	std::size_t FormatUInt64(char* buffer, std::uint64_t value) noexcept;
	std::size_t FormatDouble(char* buffer, double value) noexcept;
	std::size_t FormatFloat(char* buffer, float value) noexcept;

}}}
