#include "JsonScanner.h"
#include "JsonNumbers.h"
#include "../../../Cpu.h"
#include "../../../Containers/StringView.h"
#include "../../../IO/Stream.h"

#include <algorithm>

// Clang-CL has some of the instruction sets enabled only when explicitly specified on command line, see StringView.cpp for details
#if defined(DEATH_ENABLE_AVX2) && defined(DEATH_ENABLE_BMI1) && defined(DEATH_ENABLE_POPCNT) && !defined(DEATH_TARGET_32BIT)
#	define __DEATH_JSON_AVX2
#	include "../../../IntrinsicsAvx.h"
#endif
#if defined(DEATH_ENABLE_SSSE3)
#	include "../../../IntrinsicsSsse3.h"
#endif
#if defined(DEATH_ENABLE_NEON) && !defined(DEATH_TARGET_32BIT) && !defined(DEATH_TARGET_BIG_ENDIAN)
#	define __DEATH_JSON_NEON
#	include <arm_neon.h>
#endif
#if defined(DEATH_ENABLE_SIMD128)
#	include <wasm_simd128.h>
#endif

namespace Death { namespace Json { namespace Implementation {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	namespace
	{
		// Bits of 64 characters, the lowest one is the first character
		struct JsonMasks {
			std::uint64_t Quote;
			std::uint64_t Backslash;
			std::uint64_t Operator;			// Any of `{}[]:,`
			std::uint64_t Whitespace;
			std::uint64_t Control;
			std::uint64_t NonAscii;
			std::uint64_t Slash;			// Only if comments are allowed
			std::uint64_t Newline;			// Only in JSON Lines
		};

		// The same, but only what is needed to skip nested values
		struct JsonBrackets {
			std::uint64_t Quote;
			std::uint64_t Backslash;
			std::uint64_t Opening;			// Any of `{[`
			std::uint64_t Closing;			// Any of `}]`
			std::uint64_t Slash;			// Only if comments are allowed
		};

		struct JsonStrings {
			std::uint64_t Quote;			// Only those that begin or end a string
			std::uint64_t InString;			// From an opening quote to the last character before the closing one
			std::uint64_t Escaped;			// Characters after an odd number of backslashes
			std::uint64_t NextEscaped;		// 1 if the first character of the next block is escaped
		};

		DEATH_UNUSED DEATH_ALWAYS_INLINE std::int32_t CountBits(std::uint64_t value)
		{
#if defined(DEATH_TARGET_MSVC) && !defined(DEATH_TARGET_CLANG)
			value -= (value >> 1) & 0x5555555555555555u;
			value = (value & 0x3333333333333333u) + ((value >> 2) & 0x3333333333333333u);
			value = (value + (value >> 4)) & 0x0F0F0F0F0F0F0F0Fu;
			return std::int32_t((value * 0x0101010101010101u) >> 56);
#else
			return __builtin_popcountll(value);
#endif
		}

		// Copies a part of the text and surrounds it with spaces if there are other characters or nothing
		DEATH_UNUSED const char* CopyBlock(char (&padded)[32 + 64], const JsonScanState& state, const char* text, std::size_t position, std::size_t length)
		{
			std::size_t before = position - state.ContextStart;
			before = (before < 3 ? before : 3);
			std::memset(padded, ' ', sizeof(padded));
			std::memcpy(padded + 32 - before, text + position - before, before + length);
			return padded + 32;
		}

		void MarkInvalid(JsonScanState& state, JsonErrorCode code, std::size_t position)
		{
			if (state.InvalidCode == JsonErrorCode::None || position < state.InvalidPosition) {
				state.InvalidCode = code;
				state.InvalidPosition = position;
			}
		}

		DEATH_NEVER_INLINE void MarkInvalidUtf8(JsonScanState& state, const char* text, std::size_t begin, std::size_t end)
		{
			// A character that started in the previous block has to be checked from its beginning
			std::size_t start = (begin - state.ContextStart < 3 ? state.ContextStart : begin - 3);
			while (start < begin && (std::uint8_t(text[start]) & 0xC0) == 0x80) {
				start++;
			}
			std::size_t position = FindInvalidUtf8(text, start, end);
			if (position < end) {
				MarkInvalid(state, JsonErrorCode::InvalidUtf8, position);
			}
		}

		DEATH_UNUSED DEATH_ALWAYS_INLINE std::uint32_t* WriteEachPosition(std::uint32_t* output, std::uint64_t bits, std::uint32_t position)
		{
			while (bits != 0) {
				*output++ = position + std::uint32_t(CountTrailingZeros(bits));
				bits &= bits - 1;
			}
			return output;
		}

		// The vectorized check of UTF-8 is based on "Validating UTF-8 In Less Than One Instruction Per Byte" by John Keiser and
		// Daniel Lemire. Each pair of bytes is looked up in three tables by both halves of the first byte and by the higher half
		// of the second one, and an error is reported if all of them agree on it. Expected third and fourth bytes are checked separately.
		enum : std::uint8_t {
			TooShort = 1 << 0,			// 11______ 0_______ or 11______ 11______
			TooLong = 1 << 1,			// 0_______ 10______
			Overlong3 = 1 << 2,			// 11100000 100_____
			TooLarge = 1 << 3,			// 11110100 1001____ or higher
			Surrogate = 1 << 4,			// 11101101 101_____
			Overlong2 = 1 << 5,			// 1100000_ 10______
			TooLarge1000 = 1 << 6,		// 11110101 1000____ or higher
			Overlong4 = 1 << 6,			// 11110000 1000____
			TwoContinuations = 1 << 7,	// 10______ 10______
			AnyLow = TooShort | TooLong | TwoContinuations
		};

#define __DEATH_JSON_UTF8_FIRST_HIGH															\
		TooLong, TooLong, TooLong, TooLong, TooLong, TooLong, TooLong, TooLong,					\
		TwoContinuations, TwoContinuations, TwoContinuations, TwoContinuations,					\
		TooShort | Overlong2, TooShort, TooShort | Overlong3 | Surrogate,						\
		TooShort | TooLarge | TooLarge1000 | Overlong4
#define __DEATH_JSON_UTF8_FIRST_LOW																\
		AnyLow | Overlong3 | Overlong2 | Overlong4, AnyLow | Overlong2, AnyLow, AnyLow,			\
		AnyLow | TooLarge, AnyLow | TooLarge | TooLarge1000, AnyLow | TooLarge | TooLarge1000,	\
		AnyLow | TooLarge | TooLarge1000, AnyLow | TooLarge | TooLarge1000,						\
		AnyLow | TooLarge | TooLarge1000, AnyLow | TooLarge | TooLarge1000,						\
		AnyLow | TooLarge | TooLarge1000, AnyLow | TooLarge | TooLarge1000,						\
		AnyLow | TooLarge | TooLarge1000 | Surrogate, AnyLow | TooLarge | TooLarge1000,			\
		AnyLow | TooLarge | TooLarge1000
#define __DEATH_JSON_UTF8_SECOND_HIGH															\
		TooShort, TooShort, TooShort, TooShort, TooShort, TooShort, TooShort, TooShort,			\
		TooLong | Overlong2 | TwoContinuations | Overlong3 | TooLarge1000 | Overlong4,			\
		TooLong | Overlong2 | TwoContinuations | Overlong3 | TooLarge,							\
		TooLong | Overlong2 | TwoContinuations | Surrogate | TooLarge,							\
		TooLong | Overlong2 | TwoContinuations | Surrogate | TooLarge,							\
		TooShort, TooShort, TooShort, TooShort

		// Whitespace is equal to the item selected by its lower half. Brackets differ from braces only in the bit 0x20, which is
		// already set in the other operators, so it's set for all characters before the comparison.
#define __DEATH_JSON_WHITESPACE_TABLE															\
		' ', 100, 100, 100, 17, 100, 113, 2, 100, '\t', '\n', 112, 100, '\r', 100, 100
#define __DEATH_JSON_OPERATOR_TABLE																\
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, ':', '{', ',', '}', 0, 0

#if defined(__DEATH_JSON_AVX2)
		namespace Avx2
		{
#	define DEATH_JSON_TARGET DEATH_ENABLE(AVX2, BMI1, POPCNT)

			struct BitTable {
				std::uint8_t Indices[256][8];

				constexpr BitTable()
					: Indices()
				{
					for (std::int32_t i = 0; i < 256; i++) {
						std::int32_t count = 0;
						for (std::int32_t j = 0; j < 8; j++) {
							if ((i & (1 << j)) != 0) {
								Indices[i][count++] = std::uint8_t(j);
							}
						}
					}
				}
			};

			constexpr BitTable Bits;
			alignas(32) constexpr std::uint8_t Utf8FirstHigh[] = { __DEATH_JSON_UTF8_FIRST_HIGH, __DEATH_JSON_UTF8_FIRST_HIGH };
			alignas(32) constexpr std::uint8_t Utf8FirstLow[] = { __DEATH_JSON_UTF8_FIRST_LOW, __DEATH_JSON_UTF8_FIRST_LOW };
			alignas(32) constexpr std::uint8_t Utf8SecondHigh[] = { __DEATH_JSON_UTF8_SECOND_HIGH, __DEATH_JSON_UTF8_SECOND_HIGH };
			alignas(32) constexpr char WhitespaceTable[] = { __DEATH_JSON_WHITESPACE_TABLE, __DEATH_JSON_WHITESPACE_TABLE };
			alignas(32) constexpr char OperatorTable[] = { __DEATH_JSON_OPERATOR_TABLE, __DEATH_JSON_OPERATOR_TABLE };

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint64_t ToMask(__m256i low, __m256i high)
			{
				return std::uint32_t(_mm256_movemask_epi8(low)) | (std::uint64_t(std::uint32_t(_mm256_movemask_epi8(high))) << 32);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint64_t FindEqual(__m256i low, __m256i high, char character)
			{
				const __m256i value = _mm256_set1_epi8(character);
				return ToMask(_mm256_cmpeq_epi8(low, value), _mm256_cmpeq_epi8(high, value));
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE JsonMasks Classify(const char* block, bool withSlash, bool withNewline)
			{
				const __m256i low = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(block));
				const __m256i high = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(block + 32));
				const __m256i whitespaceTable = _mm256_load_si256(reinterpret_cast<const __m256i*>(WhitespaceTable));
				const __m256i operatorTable = _mm256_load_si256(reinterpret_cast<const __m256i*>(OperatorTable));
				const __m256i bit = _mm256_set1_epi8(0x20);
				const __m256i lastControl = _mm256_set1_epi8(0x1F);

				JsonMasks masks;
				masks.Quote = FindEqual(low, high, '"');
				masks.Backslash = FindEqual(low, high, '\\');
				masks.Operator = ToMask(
					_mm256_cmpeq_epi8(_mm256_or_si256(low, bit), _mm256_shuffle_epi8(operatorTable, low)),
					_mm256_cmpeq_epi8(_mm256_or_si256(high, bit), _mm256_shuffle_epi8(operatorTable, high)));
				masks.Whitespace = ToMask(
					_mm256_cmpeq_epi8(low, _mm256_shuffle_epi8(whitespaceTable, low)),
					_mm256_cmpeq_epi8(high, _mm256_shuffle_epi8(whitespaceTable, high)));
				masks.Control = ToMask(
					_mm256_cmpeq_epi8(_mm256_min_epu8(low, lastControl), low),
					_mm256_cmpeq_epi8(_mm256_min_epu8(high, lastControl), high));
				masks.NonAscii = ToMask(low, high);
				masks.Slash = (withSlash ? FindEqual(low, high, '/') : 0);
				masks.Newline = (withNewline ? FindEqual(low, high, '\n') : 0);
				return masks;
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE JsonBrackets ClassifyBrackets(const char* block, bool withSlash)
			{
				const __m256i low = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(block));
				const __m256i high = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(block + 32));
				const __m256i bit = _mm256_set1_epi8(0x20);
				const __m256i lowBrackets = _mm256_or_si256(low, bit);
				const __m256i highBrackets = _mm256_or_si256(high, bit);

				JsonBrackets masks;
				masks.Quote = FindEqual(low, high, '"');
				masks.Backslash = FindEqual(low, high, '\\');
				masks.Opening = FindEqual(lowBrackets, highBrackets, '{');
				masks.Closing = FindEqual(lowBrackets, highBrackets, '}');
				masks.Slash = (withSlash ? FindEqual(low, high, '/') : 0);
				return masks;
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::int32_t CountBits(std::uint64_t value)
			{
				return std::int32_t(_mm_popcnt_u64(value));
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE __m256i CheckUtf8(const char* data)
			{
				const __m256i input = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data));
				const __m256i previous1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data - 1));
				const __m256i previous2 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data - 2));
				const __m256i previous3 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(data - 3));
				const __m256i half = _mm256_set1_epi8(0x0F);

				const __m256i firstHigh = _mm256_shuffle_epi8(_mm256_load_si256(reinterpret_cast<const __m256i*>(Utf8FirstHigh)),
					_mm256_and_si256(_mm256_srli_epi16(previous1, 4), half));
				const __m256i firstLow = _mm256_shuffle_epi8(_mm256_load_si256(reinterpret_cast<const __m256i*>(Utf8FirstLow)),
					_mm256_and_si256(previous1, half));
				const __m256i secondHigh = _mm256_shuffle_epi8(_mm256_load_si256(reinterpret_cast<const __m256i*>(Utf8SecondHigh)),
					_mm256_and_si256(_mm256_srli_epi16(input, 4), half));
				const __m256i special = _mm256_and_si256(_mm256_and_si256(firstHigh, firstLow), secondHigh);

				const __m256i isThird = _mm256_subs_epu8(previous2, _mm256_set1_epi8(char(0xE0 - 0x80)));
				const __m256i isFourth = _mm256_subs_epu8(previous3, _mm256_set1_epi8(char(0xF0 - 0x80)));
				const __m256i mustContinue = _mm256_and_si256(_mm256_or_si256(isThird, isFourth), _mm256_set1_epi8('\x80'));
				return _mm256_xor_si256(mustContinue, special);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE bool HasInvalidUtf8(const char* block)
			{
				const __m256i error = _mm256_or_si256(CheckUtf8(block), CheckUtf8(block + 32));
				return (_mm256_testz_si256(error, error) == 0);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint32_t* WritePositions(std::uint32_t* output, std::uint64_t bits, std::uint32_t position)
			{
				// Positions of all bits in each byte are in a table, so there are no branches that would depend on the text
				__m256i base = _mm256_set1_epi32(std::int32_t(position));
				const __m256i step = _mm256_set1_epi32(8);
#	define __DEATH_JSON_WRITE_BYTE()																							\
					{																										\
						const std::uint32_t byte = std::uint32_t(bits & 0xFF);												\
						const __m128i indices = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(Bits.Indices[byte]));		\
						_mm256_storeu_si256(reinterpret_cast<__m256i*>(output), _mm256_add_epi32(_mm256_cvtepu8_epi32(indices), base));	\
						output += _mm_popcnt_u32(byte);																		\
						base = _mm256_add_epi32(base, step);																\
						bits >>= 8;																							\
					}
				__DEATH_JSON_WRITE_BYTE()
				__DEATH_JSON_WRITE_BYTE()
				__DEATH_JSON_WRITE_BYTE()
				__DEATH_JSON_WRITE_BYTE()
				__DEATH_JSON_WRITE_BYTE()
				__DEATH_JSON_WRITE_BYTE()
				__DEATH_JSON_WRITE_BYTE()
				__DEATH_JSON_WRITE_BYTE()
#	undef __DEATH_JSON_WRITE_BYTE
				return output;
			}

#	include "JsonScanner.inl"
#	undef DEATH_JSON_TARGET
		}

		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(scanJsonText)>::type scanJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Avx2 | Cpu::Bmi1 | Cpu::Popcnt)) {
			return Avx2::ScanText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(skipJsonText)>::type skipJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Avx2 | Cpu::Bmi1 | Cpu::Popcnt)) {
			return Avx2::SkipText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(isJsonUtf8Valid)>::type isJsonUtf8ValidImplementation(DEATH_CPU_DECLARE(Cpu::Avx2 | Cpu::Bmi1 | Cpu::Popcnt)) {
			return Avx2::CheckText;
		}
#endif

#if defined(DEATH_ENABLE_SSSE3)
		namespace Ssse3
		{
#	define DEATH_JSON_TARGET DEATH_ENABLE_SSSE3

			alignas(16) constexpr std::uint8_t Utf8FirstHigh[] = { __DEATH_JSON_UTF8_FIRST_HIGH };
			alignas(16) constexpr std::uint8_t Utf8FirstLow[] = { __DEATH_JSON_UTF8_FIRST_LOW };
			alignas(16) constexpr std::uint8_t Utf8SecondHigh[] = { __DEATH_JSON_UTF8_SECOND_HIGH };
			alignas(16) constexpr char WhitespaceTable[] = { __DEATH_JSON_WHITESPACE_TABLE };
			alignas(16) constexpr char OperatorTable[] = { __DEATH_JSON_OPERATOR_TABLE };

			struct Block {
				__m128i V[4];
			};

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint64_t ToMask(__m128i v0, __m128i v1, __m128i v2, __m128i v3)
			{
				const std::uint32_t low = std::uint32_t(_mm_movemask_epi8(v0)) | (std::uint32_t(_mm_movemask_epi8(v1)) << 16);
				const std::uint32_t high = std::uint32_t(_mm_movemask_epi8(v2)) | (std::uint32_t(_mm_movemask_epi8(v3)) << 16);
				return low | (std::uint64_t(high) << 32);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint64_t FindEqual(const Block& block, char character)
			{
				const __m128i value = _mm_set1_epi8(character);
				return ToMask(_mm_cmpeq_epi8(block.V[0], value), _mm_cmpeq_epi8(block.V[1], value),
					_mm_cmpeq_epi8(block.V[2], value), _mm_cmpeq_epi8(block.V[3], value));
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE JsonMasks Classify(const char* data, bool withSlash, bool withNewline)
			{
				const __m128i whitespaceTable = _mm_load_si128(reinterpret_cast<const __m128i*>(WhitespaceTable));
				const __m128i operatorTable = _mm_load_si128(reinterpret_cast<const __m128i*>(OperatorTable));
				const __m128i bit = _mm_set1_epi8(0x20);
				const __m128i lastControl = _mm_set1_epi8(0x1F);

				Block block, operators, whitespace, control;
				for (std::int32_t i = 0; i < 4; i++) {
					const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data) + i);
					block.V[i] = v;
					operators.V[i] = _mm_cmpeq_epi8(_mm_or_si128(v, bit), _mm_shuffle_epi8(operatorTable, v));
					whitespace.V[i] = _mm_cmpeq_epi8(v, _mm_shuffle_epi8(whitespaceTable, v));
					control.V[i] = _mm_cmpeq_epi8(_mm_min_epu8(v, lastControl), v);
				}

				JsonMasks masks;
				masks.Quote = FindEqual(block, '"');
				masks.Backslash = FindEqual(block, '\\');
				masks.Operator = ToMask(operators.V[0], operators.V[1], operators.V[2], operators.V[3]);
				masks.Whitespace = ToMask(whitespace.V[0], whitespace.V[1], whitespace.V[2], whitespace.V[3]);
				masks.Control = ToMask(control.V[0], control.V[1], control.V[2], control.V[3]);
				masks.NonAscii = ToMask(block.V[0], block.V[1], block.V[2], block.V[3]);
				masks.Slash = (withSlash ? FindEqual(block, '/') : 0);
				masks.Newline = (withNewline ? FindEqual(block, '\n') : 0);
				return masks;
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE JsonBrackets ClassifyBrackets(const char* data, bool withSlash)
			{
				Block block, brackets;
				for (std::int32_t i = 0; i < 4; i++) {
					block.V[i] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data) + i);
					brackets.V[i] = _mm_or_si128(block.V[i], _mm_set1_epi8(0x20));
				}

				JsonBrackets masks;
				masks.Quote = FindEqual(block, '"');
				masks.Backslash = FindEqual(block, '\\');
				masks.Opening = FindEqual(brackets, '{');
				masks.Closing = FindEqual(brackets, '}');
				masks.Slash = (withSlash ? FindEqual(block, '/') : 0);
				return masks;
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE __m128i CheckUtf8(const char* data)
			{
				const __m128i input = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data));
				const __m128i previous1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data - 1));
				const __m128i previous2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data - 2));
				const __m128i previous3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(data - 3));
				const __m128i half = _mm_set1_epi8(0x0F);

				const __m128i firstHigh = _mm_shuffle_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(Utf8FirstHigh)),
					_mm_and_si128(_mm_srli_epi16(previous1, 4), half));
				const __m128i firstLow = _mm_shuffle_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(Utf8FirstLow)),
					_mm_and_si128(previous1, half));
				const __m128i secondHigh = _mm_shuffle_epi8(_mm_load_si128(reinterpret_cast<const __m128i*>(Utf8SecondHigh)),
					_mm_and_si128(_mm_srli_epi16(input, 4), half));
				const __m128i special = _mm_and_si128(_mm_and_si128(firstHigh, firstLow), secondHigh);

				const __m128i isThird = _mm_subs_epu8(previous2, _mm_set1_epi8(char(0xE0 - 0x80)));
				const __m128i isFourth = _mm_subs_epu8(previous3, _mm_set1_epi8(char(0xF0 - 0x80)));
				const __m128i mustContinue = _mm_and_si128(_mm_or_si128(isThird, isFourth), _mm_set1_epi8('\x80'));
				return _mm_xor_si128(mustContinue, special);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE bool HasInvalidUtf8(const char* block)
			{
				const __m128i error = _mm_or_si128(_mm_or_si128(CheckUtf8(block), CheckUtf8(block + 16)),
					_mm_or_si128(CheckUtf8(block + 32), CheckUtf8(block + 48)));
				return (_mm_movemask_epi8(_mm_cmpeq_epi8(error, _mm_setzero_si128())) != 0xFFFF);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint32_t* WritePositions(std::uint32_t* output, std::uint64_t bits, std::uint32_t position)
			{
				return WriteEachPosition(output, bits, position);
			}

#	include "JsonScanner.inl"
#	undef DEATH_JSON_TARGET
		}

		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(scanJsonText)>::type scanJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Ssse3)) {
			return Ssse3::ScanText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(skipJsonText)>::type skipJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Ssse3)) {
			return Ssse3::SkipText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(isJsonUtf8Valid)>::type isJsonUtf8ValidImplementation(DEATH_CPU_DECLARE(Cpu::Ssse3)) {
			return Ssse3::CheckText;
		}
#endif

#if defined(__DEATH_JSON_NEON)
		namespace Neon
		{
#	define DEATH_JSON_TARGET DEATH_ENABLE(NEON)

			alignas(16) constexpr std::uint8_t Utf8FirstHigh[] = { __DEATH_JSON_UTF8_FIRST_HIGH };
			alignas(16) constexpr std::uint8_t Utf8FirstLow[] = { __DEATH_JSON_UTF8_FIRST_LOW };
			alignas(16) constexpr std::uint8_t Utf8SecondHigh[] = { __DEATH_JSON_UTF8_SECOND_HIGH };
			alignas(16) constexpr std::uint8_t WhitespaceTable[] = { __DEATH_JSON_WHITESPACE_TABLE };
			alignas(16) constexpr std::uint8_t OperatorTable[] = { __DEATH_JSON_OPERATOR_TABLE };
			alignas(16) constexpr std::uint8_t BitTable[] = { 1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128 };

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint64_t ToMask(uint8x16_t v0, uint8x16_t v1, uint8x16_t v2, uint8x16_t v3)
			{
				// Each byte is either 0 or 0xFF, a different bit of each is kept and neighbors are then added three times
				const uint8x16_t bits = vld1q_u8(BitTable);
				const uint8x16_t low = vpaddq_u8(vandq_u8(v0, bits), vandq_u8(v1, bits));
				const uint8x16_t high = vpaddq_u8(vandq_u8(v2, bits), vandq_u8(v3, bits));
				const uint8x16_t sum = vpaddq_u8(low, high);
				return vgetq_lane_u64(vreinterpretq_u64_u8(vpaddq_u8(sum, sum)), 0);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint64_t FindEqual(const uint8x16_t (&block)[4], char character)
			{
				const uint8x16_t value = vdupq_n_u8(std::uint8_t(character));
				return ToMask(vceqq_u8(block[0], value), vceqq_u8(block[1], value), vceqq_u8(block[2], value), vceqq_u8(block[3], value));
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE JsonMasks Classify(const char* data, bool withSlash, bool withNewline)
			{
				const uint8x16_t whitespaceTable = vld1q_u8(WhitespaceTable);
				const uint8x16_t operatorTable = vld1q_u8(OperatorTable);
				const uint8x16_t half = vdupq_n_u8(0x0F);
				const uint8x16_t bit = vdupq_n_u8(0x20);
				const uint8x16_t firstNonAscii = vdupq_n_u8(0x80);

				uint8x16_t block[4], operators[4], whitespace[4], control[4], nonAscii[4];
				for (std::int32_t i = 0; i < 4; i++) {
					const uint8x16_t v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(data) + i * 16);
					const uint8x16_t index = vandq_u8(v, half);
					block[i] = v;
					operators[i] = vceqq_u8(vorrq_u8(v, bit), vqtbl1q_u8(operatorTable, index));
					whitespace[i] = vceqq_u8(v, vqtbl1q_u8(whitespaceTable, index));
					control[i] = vcltq_u8(v, bit);
					nonAscii[i] = vcgeq_u8(v, firstNonAscii);
				}

				JsonMasks masks;
				masks.Quote = FindEqual(block, '"');
				masks.Backslash = FindEqual(block, '\\');
				masks.Operator = ToMask(operators[0], operators[1], operators[2], operators[3]);
				masks.Whitespace = ToMask(whitespace[0], whitespace[1], whitespace[2], whitespace[3]);
				masks.Control = ToMask(control[0], control[1], control[2], control[3]);
				masks.NonAscii = ToMask(nonAscii[0], nonAscii[1], nonAscii[2], nonAscii[3]);
				masks.Slash = (withSlash ? FindEqual(block, '/') : 0);
				masks.Newline = (withNewline ? FindEqual(block, '\n') : 0);
				return masks;
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE JsonBrackets ClassifyBrackets(const char* data, bool withSlash)
			{
				uint8x16_t block[4], brackets[4];
				for (std::int32_t i = 0; i < 4; i++) {
					block[i] = vld1q_u8(reinterpret_cast<const std::uint8_t*>(data) + i * 16);
					brackets[i] = vorrq_u8(block[i], vdupq_n_u8(0x20));
				}

				JsonBrackets masks;
				masks.Quote = FindEqual(block, '"');
				masks.Backslash = FindEqual(block, '\\');
				masks.Opening = FindEqual(brackets, '{');
				masks.Closing = FindEqual(brackets, '}');
				masks.Slash = (withSlash ? FindEqual(block, '/') : 0);
				return masks;
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE uint8x16_t CheckUtf8(const char* data)
			{
				const std::uint8_t* bytes = reinterpret_cast<const std::uint8_t*>(data);
				const uint8x16_t input = vld1q_u8(bytes);
				const uint8x16_t previous1 = vld1q_u8(bytes - 1);
				const uint8x16_t previous2 = vld1q_u8(bytes - 2);
				const uint8x16_t previous3 = vld1q_u8(bytes - 3);

				const uint8x16_t firstHigh = vqtbl1q_u8(vld1q_u8(Utf8FirstHigh), vshrq_n_u8(previous1, 4));
				const uint8x16_t firstLow = vqtbl1q_u8(vld1q_u8(Utf8FirstLow), vandq_u8(previous1, vdupq_n_u8(0x0F)));
				const uint8x16_t secondHigh = vqtbl1q_u8(vld1q_u8(Utf8SecondHigh), vshrq_n_u8(input, 4));
				const uint8x16_t special = vandq_u8(vandq_u8(firstHigh, firstLow), secondHigh);

				const uint8x16_t isThird = vqsubq_u8(previous2, vdupq_n_u8(0xE0 - 0x80));
				const uint8x16_t isFourth = vqsubq_u8(previous3, vdupq_n_u8(0xF0 - 0x80));
				const uint8x16_t mustContinue = vandq_u8(vorrq_u8(isThird, isFourth), vdupq_n_u8(0x80));
				return veorq_u8(mustContinue, special);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE bool HasInvalidUtf8(const char* block)
			{
				const uint8x16_t error = vorrq_u8(vorrq_u8(CheckUtf8(block), CheckUtf8(block + 16)),
					vorrq_u8(CheckUtf8(block + 32), CheckUtf8(block + 48)));
				return (vmaxvq_u8(error) != 0);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint32_t* WritePositions(std::uint32_t* output, std::uint64_t bits, std::uint32_t position)
			{
				return WriteEachPosition(output, bits, position);
			}

#	include "JsonScanner.inl"
#	undef DEATH_JSON_TARGET
		}

		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(scanJsonText)>::type scanJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Neon)) {
			return Neon::ScanText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(skipJsonText)>::type skipJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Neon)) {
			return Neon::SkipText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(isJsonUtf8Valid)>::type isJsonUtf8ValidImplementation(DEATH_CPU_DECLARE(Cpu::Neon)) {
			return Neon::CheckText;
		}
#endif

#if defined(DEATH_ENABLE_SIMD128)
		namespace Simd128
		{
#	define DEATH_JSON_TARGET DEATH_ENABLE_SIMD128

			alignas(16) constexpr std::uint8_t Utf8FirstHigh[] = { __DEATH_JSON_UTF8_FIRST_HIGH };
			alignas(16) constexpr std::uint8_t Utf8FirstLow[] = { __DEATH_JSON_UTF8_FIRST_LOW };
			alignas(16) constexpr std::uint8_t Utf8SecondHigh[] = { __DEATH_JSON_UTF8_SECOND_HIGH };
			alignas(16) constexpr std::uint8_t WhitespaceTable[] = { __DEATH_JSON_WHITESPACE_TABLE };
			alignas(16) constexpr std::uint8_t OperatorTable[] = { __DEATH_JSON_OPERATOR_TABLE };

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint64_t ToMask(v128_t v0, v128_t v1, v128_t v2, v128_t v3)
			{
				const std::uint32_t low = std::uint32_t(wasm_i8x16_bitmask(v0)) | (std::uint32_t(wasm_i8x16_bitmask(v1)) << 16);
				const std::uint32_t high = std::uint32_t(wasm_i8x16_bitmask(v2)) | (std::uint32_t(wasm_i8x16_bitmask(v3)) << 16);
				return low | (std::uint64_t(high) << 32);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint64_t FindEqual(const v128_t (&block)[4], char character)
			{
				const v128_t value = wasm_i8x16_splat(character);
				return ToMask(wasm_i8x16_eq(block[0], value), wasm_i8x16_eq(block[1], value), wasm_i8x16_eq(block[2], value), wasm_i8x16_eq(block[3], value));
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE JsonMasks Classify(const char* data, bool withSlash, bool withNewline)
			{
				const v128_t whitespaceTable = wasm_v128_load(WhitespaceTable);
				const v128_t operatorTable = wasm_v128_load(OperatorTable);
				const v128_t half = wasm_i8x16_splat(0x0F);
				const v128_t bit = wasm_i8x16_splat(0x20);

				v128_t block[4], operators[4], whitespace[4], control[4];
				for (std::int32_t i = 0; i < 4; i++) {
					const v128_t v = wasm_v128_load(data + i * 16);
					const v128_t index = wasm_v128_and(v, half);
					block[i] = v;
					operators[i] = wasm_i8x16_eq(wasm_v128_or(v, bit), wasm_i8x16_swizzle(operatorTable, index));
					whitespace[i] = wasm_i8x16_eq(v, wasm_i8x16_swizzle(whitespaceTable, index));
					control[i] = wasm_u8x16_lt(v, bit);
				}

				JsonMasks masks;
				masks.Quote = FindEqual(block, '"');
				masks.Backslash = FindEqual(block, '\\');
				masks.Operator = ToMask(operators[0], operators[1], operators[2], operators[3]);
				masks.Whitespace = ToMask(whitespace[0], whitespace[1], whitespace[2], whitespace[3]);
				masks.Control = ToMask(control[0], control[1], control[2], control[3]);
				masks.NonAscii = ToMask(block[0], block[1], block[2], block[3]);
				masks.Slash = (withSlash ? FindEqual(block, '/') : 0);
				masks.Newline = (withNewline ? FindEqual(block, '\n') : 0);
				return masks;
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE JsonBrackets ClassifyBrackets(const char* data, bool withSlash)
			{
				v128_t block[4], brackets[4];
				for (std::int32_t i = 0; i < 4; i++) {
					block[i] = wasm_v128_load(data + i * 16);
					brackets[i] = wasm_v128_or(block[i], wasm_i8x16_splat(0x20));
				}

				JsonBrackets masks;
				masks.Quote = FindEqual(block, '"');
				masks.Backslash = FindEqual(block, '\\');
				masks.Opening = FindEqual(brackets, '{');
				masks.Closing = FindEqual(brackets, '}');
				masks.Slash = (withSlash ? FindEqual(block, '/') : 0);
				return masks;
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE v128_t CheckUtf8(const char* data)
			{
				const v128_t input = wasm_v128_load(data);
				const v128_t previous1 = wasm_v128_load(data - 1);
				const v128_t previous2 = wasm_v128_load(data - 2);
				const v128_t previous3 = wasm_v128_load(data - 3);

				const v128_t firstHigh = wasm_i8x16_swizzle(wasm_v128_load(Utf8FirstHigh), wasm_u8x16_shr(previous1, 4));
				const v128_t firstLow = wasm_i8x16_swizzle(wasm_v128_load(Utf8FirstLow), wasm_v128_and(previous1, wasm_i8x16_splat(0x0F)));
				const v128_t secondHigh = wasm_i8x16_swizzle(wasm_v128_load(Utf8SecondHigh), wasm_u8x16_shr(input, 4));
				const v128_t special = wasm_v128_and(wasm_v128_and(firstHigh, firstLow), secondHigh);

				const v128_t isThird = wasm_u8x16_sub_sat(previous2, wasm_u8x16_splat(0xE0 - 0x80));
				const v128_t isFourth = wasm_u8x16_sub_sat(previous3, wasm_u8x16_splat(0xF0 - 0x80));
				const v128_t mustContinue = wasm_v128_and(wasm_v128_or(isThird, isFourth), wasm_u8x16_splat(0x80));
				return wasm_v128_xor(mustContinue, special);
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE bool HasInvalidUtf8(const char* block)
			{
				return wasm_v128_any_true(wasm_v128_or(wasm_v128_or(CheckUtf8(block), CheckUtf8(block + 16)),
					wasm_v128_or(CheckUtf8(block + 32), CheckUtf8(block + 48))));
			}

			DEATH_JSON_TARGET DEATH_ALWAYS_INLINE std::uint32_t* WritePositions(std::uint32_t* output, std::uint64_t bits, std::uint32_t position)
			{
				return WriteEachPosition(output, bits, position);
			}

#	include "JsonScanner.inl"
#	undef DEATH_JSON_TARGET
		}

		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(scanJsonText)>::type scanJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Simd128)) {
			return Simd128::ScanText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(skipJsonText)>::type skipJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Simd128)) {
			return Simd128::SkipText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(isJsonUtf8Valid)>::type isJsonUtf8ValidImplementation(DEATH_CPU_DECLARE(Cpu::Simd128)) {
			return Simd128::CheckText;
		}
#endif

		namespace Scalar
		{
			enum : std::uint8_t {
				ClassOther,			// Part of a number or a literal
				ClassWhitespace,
				ClassNewline,
				ClassOperator,
				ClassQuote,
				ClassBackslash,
				ClassSlash,
				ClassControl,
				ClassNonAscii
			};

			constexpr std::uint8_t GetClass(std::uint8_t c)
			{
				switch (c) {
					case ' ': case '\t': case '\r': return ClassWhitespace;
					case '\n': return ClassNewline;
					case '{': case '}': case '[': case ']': case ':': case ',': return ClassOperator;
					case '"': return ClassQuote;
					case '\\': return ClassBackslash;
					case '/': return ClassSlash;
					default: return (c < 0x20 ? ClassControl : (c < 0x80 ? ClassOther : ClassNonAscii));
				}
			}

			struct ClassTable {
				std::uint8_t Classes[256];

				constexpr ClassTable()
					: Classes()
				{
					for (std::int32_t i = 0; i < 256; i++) {
						Classes[i] = GetClass(std::uint8_t(i));
					}
				}
			};

			constexpr ClassTable Table;

			// Expected continuation bytes are kept between calls in this form
			constexpr std::uint64_t MakeExpected(std::uint32_t count, std::uint32_t lowest, std::uint32_t highest)
			{
				return count | (lowest << 8) | (highest << 16);
			}

			std::uint64_t GetExpected(std::uint8_t c)
			{
				if (c < 0xC2 || c > 0xF4) {
					return 0;
				}
				if (c < 0xE0) {
					return MakeExpected(1, 0x80, 0xBF);
				}
				if (c < 0xF0) {
					return MakeExpected(2, (c == 0xE0 ? 0xA0 : 0x80), (c == 0xED ? 0x9F : 0xBF));
				}
				return MakeExpected(3, (c == 0xF0 ? 0x90 : 0x80), (c == 0xF4 ? 0x8F : 0xBF));
			}

			// Goes byte by byte, which is faster than to build the masks without vector instructions
			std::size_t ScanText(JsonScanState& state, const char* text, std::size_t position, std::size_t end, std::uint32_t*& positions)
			{
				std::uint32_t* output = positions;
				bool inString = (state.InString != 0), isEscaped = (state.Escaped != 0), isScalar = (state.Scalar != 0);
				std::uint64_t expected = state.NonAsciiTail;

				for (; position < end; position++) {
					std::uint8_t c = std::uint8_t(text[position]);
					std::uint8_t type = Table.Classes[c];

					if DEATH_UNLIKELY(type == ClassNonAscii || expected != 0) {
						if (!state.WithInvalidUtf8) {
							if (expected != 0) {
								if (c >= std::uint8_t(expected >> 8) && c <= std::uint8_t(expected >> 16)) {
									std::uint32_t count = std::uint32_t(expected & 0xFF) - 1;
									expected = (count != 0 ? MakeExpected(count, 0x80, 0xBF) : 0);
								} else {
									expected = 0;
									MarkInvalidUtf8(state, text, position, position + 1);
								}
							} else {
								expected = GetExpected(c);
								if (expected == 0) {
									MarkInvalid(state, JsonErrorCode::InvalidUtf8, position);
								}
							}
						}
						if (type == ClassNonAscii) {
							type = ClassOther;
						}
					}

					if (inString) {
						if (type == ClassControl || type == ClassNewline || c == '\t' || c == '\r') {
							if (!state.WithControlCharacters) {
								MarkInvalid(state, JsonErrorCode::ControlCharacter, position);
							}
							isEscaped = false;
						} else if (isEscaped) {
							isEscaped = false;
						} else if (type == ClassBackslash) {
							isEscaped = true;
							*output++ = std::uint32_t(position);
						} else if (type == ClassQuote) {
							inString = false;
							*output++ = std::uint32_t(position);
						}
						continue;
					}

					switch (type) {
						case ClassNewline:
							if (state.WithLines) {
								*output++ = std::uint32_t(position);
							}
							isScalar = false;
							break;
						case ClassWhitespace:
							isScalar = false;
							break;
						case ClassOperator:
							*output++ = std::uint32_t(position);
							isScalar = false;
							break;
						case ClassQuote:
							*output++ = std::uint32_t(position);
							inString = true;
							isScalar = false;
							break;
						case ClassSlash:
							if (state.WithComments) {
								state.StoppedAtSlash = true;
								end = position;
								position--;
								break;
							}
							DEATH_FALLTHROUGH
						default:
							if (!isScalar) {
								*output++ = std::uint32_t(position);
								isScalar = true;
							}
							break;
					}
				}

				state.InString = (inString ? ~std::uint64_t(0) : 0);
				state.Escaped = (isEscaped ? 1 : 0);
				state.Scalar = (isScalar ? 1 : 0);
				state.NonAsciiTail = expected;
				positions = output;
				return position;
			}

			std::size_t SkipText(JsonScanState& state, const char* text, std::size_t position, std::size_t end, std::int32_t& depth)
			{
				bool inString = (state.InString != 0), isEscaped = (state.Escaped != 0);
				for (; position < end; position++) {
					char c = text[position];
					if (c == '"') {
						inString ^= !isEscaped;
						isEscaped = false;
						continue;
					}
					isEscaped = (c == '\\' && !isEscaped);
					if (inString) {
						continue;
					}
					if ((c | 0x20) == '{') {
						depth++;
					} else if ((c | 0x20) == '}') {
						if (--depth == 0) {
							return position + 1;
						}
					} else if (c == '/' && state.WithComments) {
						state.StoppedAtSlash = true;
						break;
					}
				}
				state.InString = (inString ? ~std::uint64_t(0) : 0);
				state.Escaped = (isEscaped ? 1 : 0);
				return position;
			}

			bool CheckText(const char* text, std::size_t size)
			{
				return (FindInvalidUtf8(text, 0, size) == size);
			}
		}

		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(scanJsonText)>::type scanJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Scalar)) {
			return Scalar::ScanText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(skipJsonText)>::type skipJsonTextImplementation(DEATH_CPU_DECLARE(Cpu::Scalar)) {
			return Scalar::SkipText;
		}
		DEATH_CPU_MAYBE_UNUSED typename std::decay<decltype(isJsonUtf8Valid)>::type isJsonUtf8ValidImplementation(DEATH_CPU_DECLARE(Cpu::Scalar)) {
			return Scalar::CheckText;
		}

		bool IsDelimiter(char c)
		{
			switch (c) {
				case ' ': case '\t': case '\r': case '\n': case '{': case '}': case '[': case ']': case ':': case ',': case '"':
					return true;
				default:
					return false;
			}
		}

#if defined(DEATH_TARGET_CONSTRAINED_MEMORY)
		constexpr std::size_t MinReadSize = 4096;
#else
		constexpr std::size_t MinReadSize = 65536;
#endif
	}

#if defined(DEATH_TARGET_X86)
	DEATH_CPU_DISPATCHER(scanJsonTextImplementation, Cpu::Bmi1, Cpu::Popcnt)
	DEATH_CPU_DISPATCHER(skipJsonTextImplementation, Cpu::Bmi1, Cpu::Popcnt)
	DEATH_CPU_DISPATCHER(isJsonUtf8ValidImplementation, Cpu::Bmi1, Cpu::Popcnt)
#else
	DEATH_CPU_DISPATCHER(scanJsonTextImplementation)
	DEATH_CPU_DISPATCHER(skipJsonTextImplementation)
	DEATH_CPU_DISPATCHER(isJsonUtf8ValidImplementation)
#endif
	DEATH_CPU_DISPATCHED(scanJsonTextImplementation, std::size_t DEATH_CPU_DISPATCHED_DECLARATION(scanJsonText)(JsonScanState& state, const char* text, std::size_t position, std::size_t end, std::uint32_t*& positions))({
		return scanJsonTextImplementation(DEATH_CPU_SELECT(Cpu::Default))(state, text, position, end, positions);
	})
	DEATH_CPU_DISPATCHED(skipJsonTextImplementation, std::size_t DEATH_CPU_DISPATCHED_DECLARATION(skipJsonText)(JsonScanState& state, const char* text, std::size_t position, std::size_t end, std::int32_t& depth))({
		return skipJsonTextImplementation(DEATH_CPU_SELECT(Cpu::Default))(state, text, position, end, depth);
	})
	DEATH_CPU_DISPATCHED(isJsonUtf8ValidImplementation, bool DEATH_CPU_DISPATCHED_DECLARATION(isJsonUtf8Valid)(const char* text, std::size_t size))({
		return isJsonUtf8ValidImplementation(DEATH_CPU_SELECT(Cpu::Default))(text, size);
	})

	std::size_t FindInvalidUtf8(const char* text, std::size_t begin, std::size_t end) noexcept
	{
		std::size_t i = begin;
		while (i < end) {
			std::uint8_t c = std::uint8_t(text[i]);
			if (c < 0x80) {
				i++;
				continue;
			}
			std::uint64_t expected = Scalar::GetExpected(c);
			std::uint32_t count = std::uint32_t(expected & 0xFF);
			if (count == 0 || end - i <= count) {
				return i;
			}
			std::uint8_t second = std::uint8_t(text[i + 1]);
			if (second < std::uint8_t(expected >> 8) || second > std::uint8_t(expected >> 16)) {
				return i;
			}
			for (std::uint32_t j = 2; j <= count; j++) {
				if ((std::uint8_t(text[i + j]) & 0xC0) != 0x80) {
					return i;
				}
			}
			i += count + 1;
		}
		return end;
	}

	JsonScanner::JsonScanner(JsonReadFlags flags, bool withLines) noexcept
		: _flags(flags)
	{
		_state.WithComments = (flags & JsonReadFlags::AllowComments) == JsonReadFlags::AllowComments;
		_state.WithLines = withLines;
		_state.WithControlCharacters = (flags & JsonReadFlags::AllowControlCharacters) == JsonReadFlags::AllowControlCharacters;
		_state.WithInvalidUtf8 = (flags & JsonReadFlags::AllowInvalidUtf8) == JsonReadFlags::AllowInvalidUtf8;
		Reset();
	}

	JsonScanner::~JsonScanner() = default;

	void JsonScanner::Reset() noexcept
	{
		_text = nullptr;
		_size = 0;
		_position = 0;
		_available = 0;
		_tailStart = 0;
		_base = 0;
		_linesBefore = 0;
		_columnsBefore = 0;
		_first = _localPositions;
		_cursor = _localPositions;
		_limit = _localPositions;
		_stream = nullptr;
		_errorPosition = 0;
		_errorCode = JsonErrorCode::None;
		_comment = CommentType::None;
		_isEndOfStream = false;
		_isInvalidDropped = false;
		_state.Restart(0);
	}

	void JsonScanner::Open(const char* text, std::size_t size) noexcept
	{
		Reset();
		_text = text;
		_size = size;
		_available = size;
		_isEndOfStream = true;
		if (size >= 3 && std::memcmp(text, "\xEF\xBB\xBF", 3) == 0) {
			_position = 3;
		}
		FindTail();
	}

	void JsonScanner::Open(IO::Stream& stream) noexcept
	{
		Reset();
		_stream = &stream;
	}

	void JsonScanner::FindTail() noexcept
	{
		_tailStart = _size;
		while (_tailStart > 0 && !IsDelimiter(_text[_tailStart - 1])) {
			_tailStart--;
		}
	}

	bool JsonScanner::Fail(JsonErrorCode code, std::size_t position) noexcept
	{
		_errorCode = code;
		_errorPosition = position;
		return false;
	}

	bool JsonScanner::Fill(std::size_t keepFrom, std::size_t& dropped) noexcept
	{
		dropped = 0;
		_first = _limit;
		if DEATH_UNLIKELY(_errorCode != JsonErrorCode::None) {
			return false;
		}
		if (_stream == nullptr && keepFrom > 0) {
			dropped = Drop(keepFrom);
		}

		std::uint32_t* positions = _localPositions;
		std::size_t window = LocalCapacity - 64 - 16;
		if (_positions.data() != nullptr || _available - _position > window || _stream != nullptr) {
			std::size_t remaining = _available - _position;
			window = (remaining < WindowSize && _stream == nullptr ? (remaining + 63) & ~std::size_t(63) : WindowSize);
			if DEATH_UNLIKELY(!_positions.Reserve(window + 64 + 16)) {
				return Fail(JsonErrorCode::OutOfMemory, _position);
			}
			positions = _positions.data();
		}

		while DEATH_LIKELY((_comment == CommentType::None && _position < _available) || Prepare(keepFrom, dropped)) {
			std::size_t end = _available;
			if (end - _position > window) {
				end = _position + window;
			}
			if DEATH_UNLIKELY(end > UINT32_MAX) {
				return Fail(JsonErrorCode::TooLarge, _position);
			}

			std::uint32_t* last = positions;
			_position = scanJsonText(_state, _text, _position, end, last);
			if DEATH_UNLIKELY(_state.NonAsciiTail != 0 && _position == _size && _isEndOfStream && !_state.WithInvalidUtf8) {
				// Nothing follows, so a character that isn't complete can't be found in the next block
				MarkInvalidUtf8(_state, _text, _size, _size);
			}
			if DEATH_UNLIKELY(_state.StoppedAtSlash && !StartComment()) {
				// Let the parser fail on it
				*last++ = std::uint32_t(_position - 1);
			}

			if (last != positions) {
				_first = positions;
				_cursor = positions;
				_limit = last;
				return true;
			}
		}
		return false;
	}

	DEATH_NEVER_INLINE bool JsonScanner::SkipNested(std::int32_t depth, std::size_t& position) noexcept
	{
		_first = _limit;
		std::size_t dropped = 0;
		while (_errorCode == JsonErrorCode::None && Prepare(SIZE_MAX, dropped)) {
			_position = skipJsonText(_state, _text, _position, _available, depth);
			if (depth == 0) {
				position = _position - 1;
				_state.Restart(_position);
				_isInvalidDropped = false;
				return true;
			}
			if DEATH_UNLIKELY(_state.StoppedAtSlash) {
				StartComment();
			}
		}
		return false;
	}

	DEATH_NEVER_INLINE bool JsonScanner::Prepare(std::size_t keepFrom, std::size_t& dropped) noexcept
	{
		while (true) {
			if DEATH_UNLIKELY(_comment != CommentType::None) {
				SkipComment();
				_state.ContextStart = _position;
			}
			if DEATH_LIKELY(_position < _available) {
				return true;
			}
			if (_isEndOfStream) {
				return (_comment == CommentType::Block && Fail(JsonErrorCode::UnterminatedComment, _size));
			}
			dropped += Drop(keepFrom - dropped);
			if (!ReadMore()) {
				return false;
			}
		}
	}

	DEATH_NEVER_INLINE bool JsonScanner::StartComment() noexcept
	{
		_state.StoppedAtSlash = false;
		_state.Scalar = 0;
		_state.NonAsciiTail = 0;
		char next = (_size - _position > 1 ? _text[_position + 1] : '\0');
		if (next != '/' && next != '*') {
			_position++;
			return false;
		}
		_comment = (next == '/' ? CommentType::Line : CommentType::Block);
		_position += 2;
		return true;
	}

	void JsonScanner::SkipComment() noexcept
	{
		const char* begin = _text + _position;
		const char* end = _text + _available;
		if (_comment == CommentType::Line) {
			const char* newline = static_cast<const char*>(std::memchr(begin, '\n', std::size_t(end - begin)));
			if (newline != nullptr) {
				// The line break itself isn't a part of the comment, it can be a separator of lines
				_position = std::size_t(newline - _text);
				_comment = CommentType::None;
				return;
			}
		} else {
			while (begin < end) {
				const char* star = static_cast<const char*>(std::memchr(begin, '*', std::size_t(end - begin)));
				if (star == nullptr || star + 1 >= end) {
					break;
				}
				if (star[1] == '/') {
					_position = std::size_t(star + 2 - _text);
					_comment = CommentType::None;
					return;
				}
				begin = star + 1;
			}
		}
		_position = _available;
	}

	bool JsonScanner::FindInvalidBetween(std::size_t begin, std::size_t end) noexcept
	{
		constexpr std::size_t CheckedSize = 256;
		std::uint32_t positions[CheckedSize + 64 + 16];

		// The last character has to be whole, otherwise it would be mistaken for an invalid one
		end = (end < _size ? end : _size);
		std::size_t checkedEnd = end;
		while (checkedEnd < _size && checkedEnd - end < 3 && (std::uint8_t(_text[checkedEnd]) & 0xC0) == 0x80) {
			checkedEnd++;
		}

		JsonScanState state = _state;
		state.Restart(begin);
		std::size_t position = begin;
		while (position < checkedEnd && state.InvalidCode == JsonErrorCode::None) {
			std::size_t next = position + CheckedSize;
			std::uint32_t* last = positions;
			position = scanJsonText(state, _text, position, (next < checkedEnd ? next : checkedEnd), last);
			if (state.StoppedAtSlash) {
				state.StoppedAtSlash = false;
				state.Scalar = 0;
				state.NonAsciiTail = 0;
				char type = (end - position > 1 ? _text[position + 1] : '\0');
				if (type != '/' && type != '*') {
					// It isn't a comment, so it's the error itself and nothing after it matters
					break;
				}
				Containers::StringView rest{_text + position + 2, end - position - 2};
				bool isLine = (type == '/');
				Containers::StringView commentEnd = rest.find(isLine ? Containers::StringView{"\n", 1} : Containers::StringView{"*/", 2});
				if (commentEnd == nullptr) {
					break;
				}
				position = std::size_t((isLine ? commentEnd.begin() : commentEnd.end()) - _text);
				state.ContextStart = position;
			}
		}
		if (state.InvalidCode == JsonErrorCode::None && state.NonAsciiTail != 0) {
			// The next block would be needed to find out that the last character isn't complete
			MarkInvalidUtf8(state, _text, checkedEnd, checkedEnd);
		}
		if (state.InvalidCode == JsonErrorCode::None || state.InvalidPosition >= end) {
			return false;
		}
		_state.InvalidCode = state.InvalidCode;
		_state.InvalidPosition = state.InvalidPosition;
		_isInvalidDropped = false;
		return true;
	}

	std::size_t JsonScanner::Drop(std::size_t count) noexcept
	{
		if (count > _position) {
			count = _position;
		}
		if (count == 0) {
			return 0;
		}

		if (_stream != nullptr) {
			// The text will be gone, so line breaks have to be counted now, it's done from the beginning for a text in memory
			Containers::StringView text{_text, count};
			std::size_t lines = text.count('\n');
			if (lines > 0) {
				_linesBefore += lines;
				_columnsBefore = std::size_t(text.end() - text.findLast('\n').end());
			} else {
				_columnsBefore += count;
			}
			std::memmove(_buffer.data(), _buffer.data() + count, _size - count);
		} else {
			_text += count;
		}
		_base += count;
		_size -= count;
		_position -= count;
		_available -= count;
		_tailStart = (_tailStart > count ? _tailStart - count : 0);
		_state.ContextStart = (_state.ContextStart > count ? _state.ContextStart - count : 0);
		if (_state.InvalidCode != JsonErrorCode::None) {
			_isInvalidDropped |= (_state.InvalidPosition < count);
			_state.InvalidPosition = (_state.InvalidPosition > count ? _state.InvalidPosition - count : 0);
		}
		return count;
	}

	bool JsonScanner::ReadMore() noexcept
	{
		bool isFirst = (_base == 0 && _size == 0);
		while (true) {
			// Larger parts are read if a lot of text has to be kept, so the total cost stays linear
			std::size_t count = (_size / 2 > MinReadSize ? _size / 2 : MinReadSize);
			if (!_buffer.Reserve(_size + count + 1)) {
				return Fail(JsonErrorCode::OutOfMemory, _position);
			}
			_text = _buffer.data();
			std::int64_t read = _stream->Read(_buffer.data() + _size, std::int64_t(count));
			if (read < 0) {
				return Fail(JsonErrorCode::ReadFailed, _size);
			}

			std::size_t previousSize = (isFirst ? 0 : _size);
			_size += std::size_t(read);
			if (read == 0) {
				_isEndOfStream = true;
				_available = _size;
				_buffer.data()[_size] = ' ';
			} else {
				// Only the part that ends with a delimiter can be processed, so that nothing is split in the middle
				std::size_t end = _size;
				while (end > previousSize && !IsDelimiter(_text[end - 1])) {
					end--;
				}
				if (end == previousSize || (isFirst && _size < 3)) {
					continue;
				}
				_available = end;
			}
			_tailStart = _size;
			if (isFirst && _size >= 3 && std::memcmp(_text, "\xEF\xBB\xBF", 3) == 0) {
				_position = 3;
			}
			return true;
		}
	}

	void JsonScanner::RestartFrom(std::size_t position) noexcept
	{
		_state.Restart(position);
		_isInvalidDropped = false;
		_position = position;
		_first = _limit;
		_cursor = _limit;
		_comment = CommentType::None;
		_errorCode = JsonErrorCode::None;
	}

	bool JsonScanner::ContinueAfterLineBreak(std::size_t position) noexcept
	{
		const std::uint32_t* token = std::lower_bound(_first, _limit, position);
		if (_errorCode != JsonErrorCode::None || token == _limit || *token != position) {
			return false;
		}
		_cursor = token + 1;
		if (_state.InvalidCode != JsonErrorCode::None && !HasInvalidBetween(position + 1, _position)) {
			// Everything invalid is already behind, so the following values don't have to be checked again
			_state.InvalidCode = JsonErrorCode::None;
			_isInvalidDropped = false;
		}
		return true;
	}

	std::size_t JsonScanner::FindLineBreak(std::size_t position) noexcept
	{
		while (true) {
			if (position < _available) {
				const void* newline = std::memchr(_text + position, '\n', _available - position);
				if (newline != nullptr) {
					return std::size_t(static_cast<const char*>(newline) - _text);
				}
				position = _available;
			}
			if (_isEndOfStream || !ReadMore()) {
				return _size;
			}
		}
	}

	JsonError JsonScanner::MakeError(JsonErrorCode code, std::size_t position) const noexcept
	{
		JsonError error;
		error.Code = code;
		if (position > _size) {
			position = _size;
		}
		error.Offset = _base + position;
		if (_state.WithLines) {
			return error;
		}

		// A text in memory is still whole, only the beginning was moved
		const char* begin = (_stream != nullptr ? _text : _text - _base);
		const char* end = _text + position;
		std::uint64_t lines = (_stream != nullptr ? _linesBefore : 0);
		std::uint64_t columns = (_stream != nullptr ? _columnsBefore : 0);
		while (begin != end) {
			const char* newline = static_cast<const char*>(std::memchr(begin, '\n', std::size_t(end - begin)));
			if (newline == nullptr) {
				columns += std::uint64_t(end - begin);
				break;
			}
			lines++;
			columns = 0;
			begin = newline + 1;
		}
		error.Line = std::uint32_t(lines + 1);
		error.Column = std::uint32_t(columns + 1);
		return error;
	}

	std::size_t JsonScanner::GetMemorySize() const noexcept
	{
		return _positions.capacity() * sizeof(std::uint32_t) + _buffer.capacity();
	}

}}}
