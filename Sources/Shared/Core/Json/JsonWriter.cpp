#include "JsonWriter.h"
#include "Implementation/JsonNumbers.h"
#include "Implementation/JsonScanner.h"
#include "../../Asserts.h"
#include "../../Cpu.h"
#include "../../IO/Stream.h"

#include <cstdlib>
#include <cstring>

// It's always a part of the instruction set here, so no dispatch is needed for such short loops
#if defined(DEATH_TARGET_SSE2)
#	include "../../IntrinsicsSse2.h"
#elif defined(DEATH_TARGET_NEON) && !defined(DEATH_TARGET_32BIT) && !defined(DEATH_TARGET_BIG_ENDIAN)
#	define __DEATH_JSON_NEON
#	include <arm_neon.h>
#elif defined(DEATH_TARGET_SIMD128)
#	include <wasm_simd128.h>
#endif

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	using namespace Containers;
	using namespace Containers::Literals;
	using namespace Implementation;

	namespace
	{
#if defined(DEATH_TARGET_CONSTRAINED_MEMORY)
		constexpr std::size_t FlushSize = 4096;
#else
		constexpr std::size_t FlushSize = 32768;
#endif

		constexpr char HexDigits[] = "0123456789abcdef";

		constexpr std::uint64_t NonAsciiBits = 0x8080808080808080u;

		// Checks 8 characters at once for a quote, a backslash or a control character, but not where it is
		DEATH_ALWAYS_INLINE bool HasSpecial(std::uint64_t v)
		{
			constexpr std::uint64_t Ones = 0x0101010101010101u;
			std::uint64_t quote = v ^ (Ones * '"');
			std::uint64_t backslash = v ^ (Ones * '\\');
			return (((v - Ones * 0x20) | (quote - Ones) | (backslash - Ones)) & ~v & NonAsciiBits) != 0;
		}

		// Copies characters until one that has to be processed separately: a quote, a backslash,
		// a control character, and also a non-ASCII one if `AllowNonAscii` isn't set. If it is,
		// `hasNonAscii` says whether any was copied. Up to 16 bytes can be written after the end of the
		// copied part. Returns number of the copied characters.
		template<bool AllowNonAscii> std::size_t CopyPlain(char* destination, const char* source, std::size_t size, bool& hasNonAscii)
		{
			std::size_t i = 0;
			std::uint64_t nonAscii = 0;
#if defined(DEATH_TARGET_SSE2)
			const __m128i quote = _mm_set1_epi8('"');
			const __m128i backslash = _mm_set1_epi8('\\');
			const __m128i lastControl = _mm_set1_epi8(0x1F);
			__m128i all = _mm_setzero_si128();
			for (; i + 16 <= size; i += 16) {
				const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(source + i));
				_mm_storeu_si128(reinterpret_cast<__m128i*>(destination + i), v);
				__m128i special = _mm_or_si128(_mm_cmpeq_epi8(_mm_min_epu8(v, lastControl), v), _mm_or_si128(_mm_cmpeq_epi8(v, quote), _mm_cmpeq_epi8(v, backslash)));
				if (!AllowNonAscii) {
					special = _mm_or_si128(special, v);
				}
				if (_mm_movemask_epi8(special) != 0) {
					break;
				}
				all = _mm_or_si128(all, v);
			}
			nonAscii = std::uint32_t(_mm_movemask_epi8(all));
#elif defined(__DEATH_JSON_NEON)
			uint8x16_t all = vdupq_n_u8(0);
			for (; i + 16 <= size; i += 16) {
				const uint8x16_t v = vld1q_u8(reinterpret_cast<const std::uint8_t*>(source + i));
				vst1q_u8(reinterpret_cast<std::uint8_t*>(destination + i), v);
				uint8x16_t special = vorrq_u8(vcltq_u8(v, vdupq_n_u8(0x20)), vorrq_u8(vceqq_u8(v, vdupq_n_u8('"')), vceqq_u8(v, vdupq_n_u8('\\'))));
				if (!AllowNonAscii) {
					special = vorrq_u8(special, vcgeq_u8(v, vdupq_n_u8(0x80)));
				}
				if (vmaxvq_u8(special) != 0) {
					break;
				}
				all = vorrq_u8(all, v);
			}
			nonAscii = (vmaxvq_u8(all) >= 0x80 ? 1 : 0);
#elif defined(DEATH_TARGET_SIMD128)
			v128_t all = wasm_i8x16_splat(0);
			for (; i + 16 <= size; i += 16) {
				const v128_t v = wasm_v128_load(source + i);
				wasm_v128_store(destination + i, v);
				v128_t special = wasm_v128_or(wasm_u8x16_lt(v, wasm_i8x16_splat(0x20)),
					wasm_v128_or(wasm_i8x16_eq(v, wasm_i8x16_splat('"')), wasm_i8x16_eq(v, wasm_i8x16_splat('\\'))));
				if (!AllowNonAscii) {
					special = wasm_v128_or(special, wasm_i8x16_lt(v, wasm_i8x16_splat(0)));
				}
				if (wasm_v128_any_true(special)) {
					break;
				}
				all = wasm_v128_or(all, v);
			}
			nonAscii = wasm_i8x16_bitmask(all);
#endif
			if (size - i >= 8) {
				std::uint64_t v;
				std::memcpy(&v, source + i, sizeof(v));
				if (!HasSpecial(v) && (AllowNonAscii || (v & NonAsciiBits) == 0)) {
					std::memcpy(destination + i, &v, sizeof(v));
					nonAscii |= (v & NonAsciiBits);
					i += 8;
				}
			}
			for (; i < size; i++) {
				char c = source[i];
				if (std::uint8_t(c) < 0x20 || c == '"' || c == '\\' || (!AllowNonAscii && std::uint8_t(c) >= 0x80)) {
					break;
				}
				nonAscii |= std::uint8_t(c) & 0x80;
				destination[i] = c;
			}
			hasNonAscii = (nonAscii != 0);
			return i;
		}

		// Returns length of a valid UTF-8 sequence, or `0` if it's not valid
		std::size_t DecodeUtf8(const char* data, std::size_t size, std::uint32_t& c)
		{
			std::uint32_t first = std::uint8_t(data[0]);
			std::size_t length;
			std::uint32_t lowest = 0x80, highest = 0xBF;
			if (first < 0xC2 || first > 0xF4) {
				return 0;
			}
			if (first < 0xE0) {
				length = 2;
				c = first & 0x1F;
			} else if (first < 0xF0) {
				length = 3;
				c = first & 0x0F;
				lowest = (first == 0xE0 ? 0xA0 : 0x80);
				highest = (first == 0xED ? 0x9F : 0xBF);
			} else {
				length = 4;
				c = first & 0x07;
				lowest = (first == 0xF0 ? 0x90 : 0x80);
				highest = (first == 0xF4 ? 0x8F : 0xBF);
			}
			if (length > size) {
				return 0;
			}
			for (std::size_t i = 1; i < length; i++) {
				std::uint32_t next = std::uint8_t(data[i]);
				if (next < lowest || next > highest) {
					return 0;
				}
				c = (c << 6) | (next & 0x3F);
				lowest = 0x80;
				highest = 0xBF;
			}
			return length;
		}

		char* WriteUnicodeEscape(char* output, std::uint32_t c)
		{
			output[0] = '\\';
			output[1] = 'u';
			output[2] = HexDigits[(c >> 12) & 0x0F];
			output[3] = HexDigits[(c >> 8) & 0x0F];
			output[4] = HexDigits[(c >> 4) & 0x0F];
			output[5] = HexDigits[c & 0x0F];
			return output + 6;
		}
	}

	// Returns where at least `size` more bytes can be written, or `nullptr` if there isn't enough memory
	DEATH_ALWAYS_INLINE char* JsonWriter::ReserveSpace(std::size_t size)
	{
		if DEATH_UNLIKELY(!_buffer.Reserve(_size + size)) {
			_hasFailed = true;
			return nullptr;
		}
		return _buffer.data() + _size;
	}

	DEATH_ALWAYS_INLINE void JsonWriter::AppendCharacter(char c)
	{
		if (char* output = ReserveSpace(1)) {
			*output = c;
			_size++;
		}
	}

	JsonWriter::JsonWriter(JsonWriteFlags flags)
		: _size(0), _pendingComma(NoComma), _stream(nullptr), _indent("\t"_s), _lineBreak("\n"_s), _flags(flags),
			_isAfterName(false), _hasFailed(false)
	{
		DEATH_DEBUG_ASSERT((flags & (JsonWriteFlags::Indented | JsonWriteFlags::Lines)) != (JsonWriteFlags::Indented | JsonWriteFlags::Lines),
			"JSON Lines can't be indented", );
	}

	JsonWriter::JsonWriter(IO::Stream& stream, JsonWriteFlags flags)
		: JsonWriter(flags)
	{
		_stream = &stream;
	}

	JsonWriter::~JsonWriter()
	{
		if (_stream != nullptr) {
			FlushBuffer();
		}
	}

	void JsonWriter::SetIndent(StringView indent)
	{
		_indent = String{indent};
	}

	void JsonWriter::SetLineBreak(StringView lineBreak)
	{
		_lineBreak = String{lineBreak};
	}

	void JsonWriter::BeginObject(JsonLayout layout)
	{
		Begin('{', layout == JsonLayout::SingleLine ? Level::Object | Level::SingleLine : Level::Object);
	}

	void JsonWriter::BeginObject(StringView name, JsonLayout layout)
	{
		WriteName(name);
		BeginObject(layout);
	}

	void JsonWriter::EndObject()
	{
		DEATH_DEBUG_ASSERT(!_levels.empty() && HasFlag(_levels.back(), Level::Object), "There is no object to end", );
		End('}');
	}

	void JsonWriter::BeginArray(JsonLayout layout)
	{
		Begin('[', layout == JsonLayout::SingleLine ? Level::SingleLine : Level::None);
	}

	void JsonWriter::BeginArray(StringView name, JsonLayout layout)
	{
		WriteName(name);
		BeginArray(layout);
	}

	void JsonWriter::EndArray()
	{
		DEATH_DEBUG_ASSERT(!_levels.empty() && !HasFlag(_levels.back(), Level::Object), "There is no array to end", );
		End(']');
	}

	void JsonWriter::WriteName(StringView name)
	{
		DEATH_DEBUG_ASSERT(!_levels.empty() && HasFlag(_levels.back(), Level::Object) && !_isAfterName,
			"A name can be written only in an object", );
		Level& level = _levels.back();
		if DEATH_LIKELY(!HasFlag(JsonWriteFlags::Indented) && !HasFlag(level, Level::IsAfterComment)) {
			// Mostly there's nothing to escape, so the name can be written with everything around it at once
			if DEATH_UNLIKELY(_size >= FlushSize && _stream != nullptr) {
				FlushBuffer();
			}
			std::size_t size = name.size();
			if DEATH_LIKELY(_buffer.Reserve(_size + size + 4 + 16)) {
				char* output = _buffer.data() + _size;
				*output = ',';
				output += (HasFlag(level, Level::HasItems) ? 1 : 0);
				bool hasNonAscii;
				if DEATH_LIKELY(CopyPlain<false>(output + 1, name.data(), size, hasNonAscii) == size) {
					*output = '"';
					output[size + 1] = '"';
					output[size + 2] = ':';
					_size = std::size_t(output + size + 3 - _buffer.data());
					level |= Level::HasItems;
					_isAfterName = true;
					return;
				}
			}
		}

		BeforeItem();
		AppendQuoted(name);
		AppendCharacter(':');
		if (HasFlag(JsonWriteFlags::Indented)) {
			AppendCharacter(' ');
		}
		_isAfterName = true;
	}

	void JsonWriter::WriteNull()
	{
		WriteLiteral("null", 4);
	}

	void JsonWriter::WriteLiteral(const char* data, std::size_t size)
	{
		BeforeValue();
		if (char* output = ReserveSpace(8)) {
			CopyShort(output, data, size);
			_size += size;
		}
		AfterValue();
	}

	void JsonWriter::Write(StringView value)
	{
		BeforeValue();
		AppendQuoted(value);
		AfterValue();
	}

	void JsonWriter::Write(bool value)
	{
		if (value) {
			WriteLiteral("true", 4);
		} else {
			WriteLiteral("false", 5);
		}
	}

	void JsonWriter::Write(double value)
	{
		if (!IsFiniteNumber(value)) {
			WriteNull();
			return;
		}
		BeforeValue();
		if (char* output = ReserveSpace(MaxNumberLength)) {
			_size += FormatDouble(output, value);
		}
		AfterValue();
	}

	void JsonWriter::Write(float value)
	{
		if (!IsFiniteNumber(double(value))) {
			WriteNull();
			return;
		}
		BeforeValue();
		if (char* output = ReserveSpace(MaxNumberLength)) {
			_size += FormatFloat(output, value);
		}
		AfterValue();
	}

	void JsonWriter::WriteSigned(std::int64_t value)
	{
		BeforeValue();
		if (char* output = ReserveSpace(MaxNumberLength)) {
			_size += FormatInt64(output, value);
		}
		AfterValue();
	}

	void JsonWriter::WriteUnsigned(std::uint64_t value)
	{
		BeforeValue();
		if (char* output = ReserveSpace(MaxNumberLength)) {
			_size += FormatUInt64(output, value);
		}
		AfterValue();
	}

	void JsonWriter::WriteRaw(StringView json)
	{
		BeforeValue();
		Append(json.data(), json.size());
		AfterValue();
	}

	void JsonWriter::WriteComment(StringView text)
	{
		DEATH_DEBUG_ASSERT(!_isAfterName, "A comment can't be written between a name and its value", );
		if (HasFlag(JsonWriteFlags::Lines)) {
			return;
		}

		if (!_levels.empty()) {
			// The previous item has to be separated already before the comment
			if (HasFlag(_levels.back(), Level::HasItems) && !HasFlag(_levels.back(), Level::IsAfterComment)) {
				_pendingComma = _size;
				AppendCharacter(',');
			}
			_levels.back() |= Level::IsAfterComment;
		}

		if (!HasFlag(JsonWriteFlags::Indented)) {
			Append("/*", 2);
			while (true) {
				StringView end = text.find("*/"_s);
				if (end == nullptr) {
					break;
				}
				Append(text.data(), std::size_t(end.begin() - text.begin()) + 1);
				AppendCharacter(' ');
				text = text.suffix(end.begin() + 1);
			}
			Append(text.data(), text.size());
			Append("*/", 2);
			return;
		}

		while (true) {
			StringView end = text.find('\n');
			StringView line = (end != nullptr ? text.prefix(end.begin()) : text).trimmedSuffix();
			if (!_levels.empty()) {
				AppendLineBreak(_levels.size());
			}
			Append("//", 2);
			if (!line.empty()) {
				AppendCharacter(' ');
				Append(line.data(), line.size());
			}
			if (_levels.empty()) {
				AppendLineBreak(0);
			}
			if (end == nullptr) {
				break;
			}
			text = text.suffix(end.end());
		}
	}

	bool JsonWriter::Flush()
	{
		if (_stream != nullptr && _pendingComma == NoComma) {
			FlushBuffer();
		}
		return !_hasFailed;
	}

	String JsonWriter::ToString() &&
	{
		// A short text can be stored in the string itself, so nothing would be saved
		constexpr std::size_t MinSize = 64;
		String result;
		if (_size < MinSize || !_buffer.Resize(_size + 1)) {
			result = String{GetText()};
		} else {
			char* data = _buffer.Release();
			data[_size] = '\0';
			result = String{data, _size, [](char* memory, std::size_t) {
				std::free(memory);
			}};
		}
		Clear();
		return result;
	}

	void JsonWriter::Clear() noexcept
	{
		_size = 0;
		_pendingComma = NoComma;
		_levels.clear();
		_isAfterName = false;
		_hasFailed = false;
	}

	void JsonWriter::Begin(char bracket, Level level)
	{
		BeforeValue();
		if (!_levels.empty() && HasFlag(_levels.back(), Level::SingleLine)) {
			level |= Level::SingleLine;
		}
		AppendCharacter(bracket);
		_levels.push_back(level);
	}

	void JsonWriter::End(char bracket)
	{
		DEATH_DEBUG_ASSERT(!_isAfterName, "The last name has no value", );
		Level level = _levels.back();
		_levels.pop_back();

		if (_pendingComma != NoComma) {
			std::memmove(_buffer.data() + _pendingComma, _buffer.data() + _pendingComma + 1, _size - _pendingComma - 1);
			_size--;
			_pendingComma = NoComma;
		}
		if (HasFlag(JsonWriteFlags::Indented) && (HasFlag(level, Level::HasItems) || HasFlag(level, Level::IsAfterComment))) {
			if (HasFlag(level, Level::SingleLine) && !HasFlag(level, Level::IsAfterComment)) {
				AppendCharacter(' ');
			} else {
				AppendLineBreak(_levels.size());
			}
		}
		AppendCharacter(bracket);
		AfterValue();
	}

	void JsonWriter::BeforeItem()
	{
		Level& level = _levels.back();
		bool isAfterComment = HasFlag(level, Level::IsAfterComment);
		if (HasFlag(level, Level::HasItems) && !isAfterComment) {
			AppendCharacter(',');
		}
		level = (level | Level::HasItems) & ~Level::IsAfterComment;
		_pendingComma = NoComma;

		if (HasFlag(JsonWriteFlags::Indented)) {
			if (HasFlag(level, Level::SingleLine) && !isAfterComment) {
				AppendCharacter(' ');
			} else {
				AppendLineBreak(_levels.size());
			}
		}
		if (_size >= FlushSize && _stream != nullptr) {
			FlushBuffer();
		}
	}

	void JsonWriter::BeforeValue()
	{
		if (_isAfterName) {
			_isAfterName = false;
		} else if (!_levels.empty()) {
			DEATH_DEBUG_ASSERT(!HasFlag(_levels.back(), Level::Object), "Each value in an object has to have a name", );
			BeforeItem();
		}
	}

	void JsonWriter::AfterValue()
	{
		if (_levels.empty() && HasFlag(JsonWriteFlags::Lines)) {
			Append(_lineBreak.data(), _lineBreak.size());
			if (_size >= FlushSize && _stream != nullptr) {
				FlushBuffer();
			}
		}
	}

	void JsonWriter::AppendLineBreak(std::size_t depth)
	{
		Append(_lineBreak.data(), _lineBreak.size());
		for (std::size_t i = 0; i < depth; i++) {
			Append(_indent.data(), _indent.size());
		}
	}

	void JsonWriter::Append(const char* data, std::size_t size)
	{
		if (char* output = ReserveSpace(size)) {
			std::memcpy(output, data, size);
			_size += size;
		}
	}

	void JsonWriter::AppendQuoted(StringView value)
	{
		const char* source = value.data();
		std::size_t remaining = value.size();
		// Space for both quotes, the longest escape sequence and padding for the copying
		constexpr std::size_t Padding = 2 + 12 + 16;
		if DEATH_UNLIKELY(!_buffer.Reserve(_size + remaining + Padding)) {
			_hasFailed = true;
			return;
		}

		bool escapeNonAscii = HasFlag(JsonWriteFlags::EscapeNonAscii);
		bool isEachChecked = escapeNonAscii;
		char* output = _buffer.data() + _size;
		*output++ = '"';
		while (true) {
			std::size_t length = 0;
			bool hasNonAscii = false;
			if (!isEachChecked) {
				// Non-ASCII characters are copied with the others and checked afterwards. If any is
				// invalid, the rest goes one by one, so that it isn't checked again and again.
				length = CopyPlain<true>(output, source, remaining, hasNonAscii);
				isEachChecked = (hasNonAscii && !isJsonUtf8Valid(source, length));
			}
			if (isEachChecked) {
				length = CopyPlain<false>(output, source, remaining, hasNonAscii);
			}
			output += length;
			source += length;
			remaining -= length;
			if (remaining == 0) {
				break;
			}

			std::uint8_t c = std::uint8_t(*source);
			std::size_t used = 1;
			if (c >= 0x80) {
				std::uint32_t codePoint;
				used = DecodeUtf8(source, remaining, codePoint);
				if (used == 0) {
					codePoint = 0xFFFD;
					used = 1;
					if (!escapeNonAscii) {
						std::memcpy(output, "\xEF\xBF\xBD", 3);
						output += 3;
					}
				} else if (!escapeNonAscii) {
					std::memcpy(output, source, used);
					output += used;
				}
				if (escapeNonAscii) {
					if (codePoint >= 0x10000) {
						output = WriteUnicodeEscape(output, 0xD800 + ((codePoint - 0x10000) >> 10));
						codePoint = 0xDC00 + ((codePoint - 0x10000) & 0x3FF);
					}
					output = WriteUnicodeEscape(output, codePoint);
				}
			} else {
				char escape;
				switch (c) {
					case '"': escape = '"'; break;
					case '\\': escape = '\\'; break;
					case '\b': escape = 'b'; break;
					case '\f': escape = 'f'; break;
					case '\n': escape = 'n'; break;
					case '\r': escape = 'r'; break;
					case '\t': escape = 't'; break;
					default: escape = '\0'; break;
				}
				if (escape != '\0') {
					output[0] = '\\';
					output[1] = escape;
					output += 2;
				} else {
					output = WriteUnicodeEscape(output, c);
				}
			}
			source += used;
			remaining -= used;

			std::size_t size = std::size_t(output - _buffer.data());
			if DEATH_UNLIKELY(!_buffer.Reserve(size + remaining + Padding)) {
				_hasFailed = true;
				return;
			}
			output = _buffer.data() + size;
		}
		*output++ = '"';
		_size = std::size_t(output - _buffer.data());
	}

	bool JsonWriter::FlushBuffer()
	{
		if (_size > 0) {
			if (!_hasFailed && _stream->Write(_buffer.data(), std::int64_t(_size)) != std::int64_t(_size)) {
				_hasFailed = true;
			}
			_size = 0;
		}
		return !_hasFailed;
	}

}}
