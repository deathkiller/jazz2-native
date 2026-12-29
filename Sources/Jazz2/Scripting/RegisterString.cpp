#if defined(WITH_ANGELSCRIPT)

#include "RegisterString.h"
#include "RegisterArray.h"
#include "../../Main.h"

#include "../../nCine/Base/Algorithms.h"
#include "../../nCine/Base/HashMap.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#if !defined(DEATH_TARGET_ANDROID) && !defined(_WIN32_WCE) && !defined(__psp2__)
#	include <locale.h>		// setlocale()
#endif

#include <Containers/Reference.h>
#include <Containers/StringConcatenable.h>

#define AS_USE_ACCESSORS 1

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace nCine;

namespace Jazz2::Scripting
{
	class StringFactory : public asIStringFactory
	{
	public:
		struct InternalData {
			std::unique_ptr<String> Data;
			std::int32_t RefCount;

			InternalData(std::int32_t refCount) : RefCount(refCount) {}
		};

		StringFactory() {}

		~StringFactory()
		{
			// The script engine must release each string constant that it has requested
			DEATH_ASSERT(_stringCache.size() == 0);
		}

		const void* GetStringConstant(const char* data, asUINT length)
		{
			// The string factory might be modified from multiple threads, so it is necessary to use a mutex
			asAcquireExclusiveLock();

			// Recreate non-owned string
			const String stringView(data, length, [](char*, std::size_t) {});
			auto it = _stringCache.find(stringView);
			if (it != _stringCache.end()) {
				it->second.RefCount++;;
			} else {
				auto data = std::make_unique<String>(stringView);
				it = _stringCache.emplace(*data.get(), 1).first;
				it->second.Data = Death::move(data);
				//LOGD("Allocated \"{}\" string", it->second.Data.get());
			}
			asReleaseExclusiveLock();

			return static_cast<const void*>(it->second.Data.get());
		}

		int ReleaseStringConstant(const void* str)
		{
			if (str == nullptr) return asERROR;

			std::int32_t ret = asSUCCESS;

			// The string factory might be modified from multiple threads, so it is necessary to use a mutex
			asAcquireExclusiveLock();

			const String& stringView = *static_cast<const String*>(str);
			auto it = _stringCache.find(stringView);
			if (it == _stringCache.end()) {
				ret = asERROR;
			} else {
				it->second.RefCount--;
				if (it->second.RefCount == 0) {
					//LOGD("Released \"{}\" string", it->second.Data.get());
					_stringCache.erase(it);
				}
			}

			asReleaseExclusiveLock();

			return ret;
		}

		int GetRawStringData(const void* str, char* data, asUINT* length) const
		{
			if (str == nullptr) return asERROR;

			const String& stringView = *static_cast<const String*>(str);
			if (length) {
				*length = (std::uint32_t)stringView.size();
			}
			if (data != nullptr) {
				std::memcpy(data, stringView.data(), stringView.size());
			}
			return asSUCCESS;
		}

		struct StringRefEqualTo
		{
			inline bool operator()(const Reference<const String>& a, const Reference<const String>& b) const noexcept {
				return a.get() == b.get();
			}
		};

		HashMap<Reference<const String>, InternalData,
#if defined(DEATH_TARGET_32BIT)
			xxHash32Func<String>,
#else
			xxHash64Func<String>,
#endif
			StringRefEqualTo> _stringCache;
	};

	static StringFactory* _stringFactory = nullptr;

	StringFactory* GetStringFactoryInstance()
	{
		if (_stringFactory == nullptr) {
			// The following instance will be destroyed by the global StringFactoryCleaner instance upon application shutdown
			_stringFactory = new StringFactory();
		}
		return _stringFactory;
	}

	class StringFactoryCleaner
	{
	public:
		~StringFactoryCleaner()
		{
			if (_stringFactory != nullptr) {
				// Only delete the string factory if the stringCache is empty. If it is not empty, it means that someone might still attempt
				// to release string constants, so if we delete the string factory, the application might crash. Not deleting the cache would
				// lead to a memory leak, but since this is only happens when the application is shutting down anyway, it is not important.
				if (_stringFactory->_stringCache.empty()) {
					delete _stringFactory;
					_stringFactory = nullptr;
				}
			}
		}
	};

	static StringFactoryCleaner cleaner;

	static void ConstructString(String* thisPointer)
	{
		new(thisPointer) String();
	}

	static void CopyConstructString(const String& other, String* thisPointer)
	{
		new(thisPointer) String(other);
	}

	static void DestructString(String* thisPointer)
	{
		thisPointer->~String();
	}

	static String& AddAssignStringToString(const String& str, String& dest)
	{
		// We don't register the method directly because some compilers and standard libraries inline the definition,
		// resulting in the linker being unable to find the declaration. Example: CLang/LLVM with XCode 4.3 on OSX 10.7
		dest += str;
		return dest;
	}

	// bool string::empty()
	static bool StringIsEmpty(const String& str)
	{
		// We don't register the method directly because some compilers
		// and standard libraries inline the definition, resulting in the
		// linker being unable to find the declaration
		// Example: CLang/LLVM with XCode 4.3 on OSX 10.7
		return str.empty();
	}

	static String& AssignUInt64ToString(std::uint64_t i, String& dest)
	{
		char tmpBuffer[32];
		u64tos(i, tmpBuffer);
		dest = String(tmpBuffer);
		return dest;
	}

	static String& AddAssignUInt64ToString(std::uint64_t i, String& dest)
	{
		char tmpBuffer[32];
		u64tos(i, tmpBuffer);
		dest += StringView(tmpBuffer);
		return dest;
	}

	static String AddStringUInt64(const String& str, std::uint64_t i)
	{
		char tmpBuffer[32];
		u64tos(i, tmpBuffer);
		return str + StringView(tmpBuffer);
	}

	static String AddInt64String(std::int64_t i, const String& str)
	{
		char tmpBuffer[32];
		i64tos(i, tmpBuffer);
		return StringView(tmpBuffer) + str;
	}

	static String& AssignInt64ToString(std::int64_t i, String& dest)
	{
		char tmpBuffer[32];
		i64tos(i, tmpBuffer);
		dest = String(tmpBuffer);
		return dest;
	}

	static String& AddAssignInt64ToString(std::int64_t i, String& dest)
	{
		char tmpBuffer[32];
		i64tos(i, tmpBuffer);
		dest += StringView(tmpBuffer);
		return dest;
	}

	static String AddStringInt64(const String& str, std::int64_t i)
	{
		char tmpBuffer[32];
		i64tos(i, tmpBuffer);
		return str + StringView(tmpBuffer);
	}

	static String AddUInt64String(std::uint64_t i, const String& str)
	{
		char tmpBuffer[32];
		u64tos(i, tmpBuffer);
		return StringView(tmpBuffer) + str;
	}

	// As the original writes numbers (`3`, `1234.57`, `1e-07`)
	static StringView DoubleToText(double f, char (&buffer)[32])
	{
		std::int32_t length = snprintf(buffer, arraySize(buffer), "%g", f);
		return { buffer, std::size_t(std::max<std::int32_t>(length, 0)) };
	}

	static String& AssignDoubleToString(double f, String& dest)
	{
		char tmpBuffer[32];
		dest = DoubleToText(f, tmpBuffer);
		return dest;
	}

	static String& AddAssignDoubleToString(double f, String& dest)
	{
		char tmpBuffer[32];
		dest += DoubleToText(f, tmpBuffer);
		return dest;
	}

	static String& AssignFloatToString(float f, String& dest)
	{
		return AssignDoubleToString(f, dest);
	}

	static String& AddAssignFloatToString(float f, String& dest)
	{
		return AddAssignDoubleToString(f, dest);
	}

	static String& AssignBoolToString(bool b, String& dest)
	{
		dest = (b ? "true"_s : "false"_s);
		return dest;
	}

	static String& AddAssignBoolToString(bool b, String& dest)
	{
		dest += (b ? "true"_s : "false"_s);
		return dest;
	}

	static String AddStringDouble(const String& str, double f)
	{
		char tmpBuffer[32];
		return str + DoubleToText(f, tmpBuffer);
	}

	static String AddDoubleString(double f, const String& str)
	{
		char tmpBuffer[32];
		return DoubleToText(f, tmpBuffer) + str;
	}

	static String AddStringFloat(const String& str, float f)
	{
		return AddStringDouble(str, f);
	}

	static String AddFloatString(float f, const String& str)
	{
		return AddDoubleString(f, str);
	}

	static String AddStringBool(const String& str, bool b)
	{
		return str + (b ? "true"_s : "false"_s);
	}

	static String AddBoolString(bool b, const String& str)
	{
		return (b ? "true"_s : "false"_s) + str;
	}

	static char* StringCharAt(unsigned int i, String& str)
	{
		if (i >= str.size()) {
			asIScriptContext* ctx = asGetActiveContext();
			ctx->SetException("Out of range");
			return nullptr;
		}

		return &str[i];
	}

	// int string::opCmp(const string &in) const
	static std::int32_t StringCmp(const String& a, const String& b)
	{
		std::int32_t cmp = 0;
		if (a < b) cmp = -1;
		else if (a > b) cmp = 1;
		return cmp;
	}

	// This function returns the index of the first position where the substring
	// exists in the input string. If the substring doesn't exist in the input
	// string -1 is returned.
	//
	// int string::findFirst(const string &in sub, uint start = 0) const
	static std::int32_t StringFindFirst(const String& sub, std::uint32_t start, const String& str)
	{
		// As std::string::find(), a start past the end finds nothing
		if (start > str.size()) {
			return -1;
		}
		auto found = str.exceptPrefix(start).find(sub);
		return (found != nullptr ? (std::int32_t)(found.begin() - str.begin()) : -1);
	}

	// This function returns the index of the first position where the one of the bytes in substring
	// exists in the input string. If the characters in the substring doesn't exist in the input
	// string -1 is returned.
	//
	// int string::findFirstOf(const string &in sub, uint start = 0) const
	static std::int32_t StringFindFirstOf(const String& sub, std::uint32_t start, const String& str)
	{
		if (start > str.size()) {
			return -1;
		}
		auto found = str.exceptPrefix(start).findAny(sub, 1);
		return (found != nullptr ? (std::int32_t)(found.begin() - str.begin()) : -1);
	}

	// Returns the part of the string a backward search starting at `start` looks at, -1 (or any position past the end)
	// being the end, as std::string::rfind() and find_last_of() take it, `extra` is how far a match may reach past `start`
	static StringView PrefixForBackwardSearch(const String& str, std::int32_t start, std::size_t extra)
	{
		if (start < 0 || std::size_t(start) >= str.size()) {
			return str;
		}
		return str.prefix(std::min(str.size(), std::size_t(start) + extra));
	}

	// This function returns the index of the last position where the one of the bytes in substring
	// exists in the input string. If the characters in the substring doesn't exist in the input
	// string -1 is returned.
	//
	// int string::findLastOf(const string &in sub, int start = -1) const
	static std::int32_t StringFindLastOf(const String& sub, std::int32_t start, const String& str)
	{
		auto found = PrefixForBackwardSearch(str, start, 1).findLastAny(sub, 1);
		return (found != nullptr ? (std::int32_t)(found.begin() - str.begin()) : -1);
	}

	// This function returns the index of the first position where a byte other than those in substring
	// exists in the input string. If none is found -1 is returned.
	//
	// int string::findFirstNotOf(const string &in sub, uint start = 0) const
	static std::int32_t StringFindFirstNotOf(const String& sub, std::uint32_t start, const String& str)
	{
		for (std::size_t i = start; i < str.size(); i++) {
			if (sub.find(StringView(str.data() + i, 1)) == nullptr) {
				return (std::int32_t)i;
			}
		}
		return -1;
	}

	// This function returns the index of the last position where a byte other than those in substring
	// exists in the input string. If none is found -1 is returned.
	//
	// int string::findLastNotOf(const string &in sub, int start = -1) const
	static std::int32_t StringFindLastNotOf(const String& sub, std::int32_t start, const String& str)
	{
		StringView part = PrefixForBackwardSearch(str, start, 1);
		for (std::size_t i = part.size(); i > 0; i--) {
			if (sub.find(StringView(str.data() + i - 1, 1)) == nullptr) {
				return (std::int32_t)(i - 1);
			}
		}
		return -1;
	}

	// This function returns the index of the last position where the substring
	// exists in the input string. If the substring doesn't exist in the input
	// string -1 is returned.
	//
	// int string::findLast(const string &in sub, int start = -1) const
	static std::int32_t StringFindLast(const String& sub, std::int32_t start, const String& str)
	{
		// A match may begin at `start` at the latest
		auto found = PrefixForBackwardSearch(str, start, sub.size()).findLast(sub);
		return (found != nullptr ? (std::int32_t)(found.begin() - str.begin()) : -1);
	}

	// void string::insert(uint pos, const string &in other)
	static void StringInsert(std::uint32_t pos, const String& other, String& str)
	{
		if (pos > str.size()) {
			asIScriptContext* ctx = asGetActiveContext();
			ctx->SetException("Out of range");
			return;
		}
		str = str.prefix(pos) + other + str.exceptPrefix(pos);
	}

	// void string::erase(uint pos, int count = -1)
	static void StringErase(std::uint32_t pos, std::int32_t count, String& str)
	{
		if (pos > str.size()) {
			asIScriptContext* ctx = asGetActiveContext();
			ctx->SetException("Out of range");
			return;
		}
		std::size_t end = (count < 0 || std::size_t(count) >= str.size() - pos ? str.size() : pos + std::size_t(count));
		str = str.prefix(pos) + str.exceptPrefix(end);
	}

	// uint string::size() const
	static std::uint32_t StringSize(const String& str)
	{
		// We don't register the method directly because the return type changes between 32-bit and 64-bit platforms
		return (std::uint32_t)str.size();
	}

	// void string::resize(uint l)
	static void StringResize(std::uint32_t l, String& str)
	{
		constexpr std::uint32_t MaxLength = 256 * 1024 * 1024;
		if (l > MaxLength) {
			asIScriptContext* ctx = asGetActiveContext();
			ctx->SetException("Out of range");
			return;
		}

		// As std::string::resize(), new characters are zeros
		String resized{NoInit, l};
		std::size_t kept = std::min(std::size_t(l), str.size());
		std::memcpy(resized.data(), str.data(), kept);
		std::memset(resized.data() + kept, 0, l - kept);
		str = Death::move(resized);
	}

	// array<string>@ string::split(const string &in delim) const
	static CScriptArray* StringSplit(const String& delim, const String& str)
	{
		asIScriptContext* ctx = asGetActiveContext();
		asIScriptEngine* engine = ctx->GetEngine();
		asITypeInfo* arrayType = engine->GetTypeInfoByDecl("array<string>");
		CScriptArray* array = CScriptArray::Create(arrayType);

		// As the add-on, every delimiter ends a part, and whatever follows the last one is the last part
		std::size_t prev = 0;
		if (!delim.empty()) {
			while (true) {
				auto found = str.exceptPrefix(prev).find(delim);
				if (found == nullptr) {
					break;
				}
				std::size_t pos = std::size_t(found.begin() - str.begin());
				array->Resize(array->GetSize() + 1);
				*static_cast<String*>(array->At(array->GetSize() - 1)) = str.slice(prev, pos);
				prev = pos + delim.size();
			}
		}
		array->Resize(array->GetSize() + 1);
		*static_cast<String*>(array->At(array->GetSize() - 1)) = str.exceptPrefix(prev);
		return array;
	}

	// string join(const array<string> &in array, const string &in delim)
	static String StringJoin(const CScriptArray& array, const String& delim)
	{
		String result;
		std::uint32_t count = array.GetSize();
		for (std::uint32_t i = 0; i < count; i++) {
			if (i > 0) {
				result += delim;
			}
			result += *static_cast<const String*>(array.At(i));
		}
		return result;
	}

	// The largest double has 309 digits before the decimal point
	static constexpr std::uint32_t MaxFormattedNumberWidth = 255;
	static constexpr std::uint32_t MaxFormattedNumberPrecision = 64;
	static constexpr std::size_t MaxFormattedNumberLength = 512;

	// string formatInt(int64 val, const string &in options, uint width)
	static String formatInt(std::int64_t value, const String& options, std::uint32_t width)
	{
		bool leftJustify = options.find("l") != nullptr;
		bool padWithZero = options.find("0") != nullptr;
		bool alwaysSign = options.find("+") != nullptr;
		bool spaceOnSign = options.find(" ") != nullptr;
		bool hexSmall = options.find("h") != nullptr;
		bool hexLarge = options.find("H") != nullptr;

		String fmt = "%";
		if (leftJustify) fmt += "-";
		if (alwaysSign) fmt += "+";
		if (spaceOnSign) fmt += " ";
		if (padWithZero) fmt += "0";

#if defined(DEATH_TARGET_WINDOWS)
		fmt += "*I64";
#elif defined(_LP64)
		fmt += "*l";
#else
		fmt += "*ll";
#endif

		if (hexSmall) fmt += "x";
		else if (hexLarge) fmt += "X";
		else fmt += "d";

		char buffer[MaxFormattedNumberLength];
		std::snprintf(buffer, sizeof(buffer), fmt.data(), (std::int32_t)std::min(width, MaxFormattedNumberWidth), value);
		return buffer;
	}

	// string formatUInt(uint64 val, const string &in options, uint width)
	static String formatUInt(std::uint64_t value, const String& options, std::uint32_t width)
	{
		bool leftJustify = options.find('l') != nullptr;
		bool padWithZero = options.find('0') != nullptr;
		bool alwaysSign = options.find('+') != nullptr;
		bool spaceOnSign = options.find(' ') != nullptr;
		bool hexSmall = options.find('h') != nullptr;
		bool hexLarge = options.find('H') != nullptr;

		String fmt = "%";
		if (leftJustify) fmt += "-";
		if (alwaysSign) fmt += "+";
		if (spaceOnSign) fmt += " ";
		if (padWithZero) fmt += "0";

#if defined(DEATH_TARGET_WINDOWS)
		fmt += "*I64";
#elif defined(_LP64)
		fmt += "*l";
#else
		fmt += "*ll";
#endif

		if (hexSmall) fmt += "x";
		else if (hexLarge) fmt += "X";
		else fmt += "u";

		char buffer[MaxFormattedNumberLength];
		std::snprintf(buffer, sizeof(buffer), fmt.data(), (std::int32_t)std::min(width, MaxFormattedNumberWidth), value);
		return buffer;
	}

	// string formatFloat(double val, const string &in options, uint width, uint precision)
	static String formatFloat(double value, const String& options, std::uint32_t width, std::uint32_t precision)
	{
		bool leftJustify = options.find("l") != nullptr;
		bool padWithZero = options.find("0") != nullptr;
		bool alwaysSign = options.find("+") != nullptr;
		bool spaceOnSign = options.find(" ") != nullptr;
		bool expSmall = options.find("e") != nullptr;
		bool expLarge = options.find("E") != nullptr;

		String fmt = "%";
		if (leftJustify) fmt += "-";
		if (alwaysSign) fmt += "+";
		if (spaceOnSign) fmt += " ";
		if (padWithZero) fmt += "0";

		fmt += "*.*";

		if (expSmall) fmt += "e";
		else if (expLarge) fmt += "E";
		else fmt += "f";

		char buffer[MaxFormattedNumberLength];
		std::snprintf(buffer, sizeof(buffer), fmt.data(), (std::int32_t)std::min(width, MaxFormattedNumberWidth),
			(std::int32_t)std::min(precision, MaxFormattedNumberPrecision), value);
		return buffer;
	}

	// [[fill]align][sign][#][0][width][,|_][.precision][type] of format(), as in Python
	struct FormatSpec
	{
		StringView Fill;
		char Align;
		char Sign;
		bool Alternate;
		std::uint32_t Width;
		char Grouping;
		std::int32_t Precision;
		char Type;
	};

	static std::size_t Utf8Length(StringView text)
	{
		std::size_t length = 0;
		for (char c : text) {
			if ((c & 0xC0) != 0x80) {
				length++;
			}
		}
		return length;
	}

	static std::size_t Utf8CharSize(char c)
	{
		if ((c & 0x80) == 0) return 1;
		if ((c & 0xE0) == 0xC0) return 2;
		if ((c & 0xF0) == 0xE0) return 3;
		return 4;
	}

	static bool ParseFormatSpec(StringView spec, FormatSpec& result)
	{
		result.Fill = " "_s;
		result.Align = '\0';
		result.Sign = '-';
		result.Alternate = false;
		result.Width = 0;
		result.Grouping = '\0';
		result.Precision = -1;
		result.Type = '\0';

		auto isAlign = [](char c) { return (c == '<' || c == '>' || c == '^' || c == '='); };
		std::size_t i = 0;
		if (!spec.empty()) {
			std::size_t fillSize = Utf8CharSize(spec[0]);
			if (fillSize < spec.size() && isAlign(spec[fillSize])) {
				result.Fill = spec.prefix(fillSize);
				result.Align = spec[fillSize];
				i = fillSize + 1;
			} else if (isAlign(spec[0])) {
				result.Align = spec[0];
				i = 1;
			}
		}
		if (i < spec.size() && (spec[i] == '+' || spec[i] == '-' || spec[i] == ' ')) {
			result.Sign = spec[i++];
		}
		if (i < spec.size() && spec[i] == '#') {
			result.Alternate = true;
			i++;
		}
		if (i < spec.size() && spec[i] == '0') {
			// Zeros after the sign, unless an alignment says otherwise
			if (result.Align == '\0') {
				result.Fill = "0"_s;
				result.Align = '=';
			}
			i++;
		}
		while (i < spec.size() && spec[i] >= '0' && spec[i] <= '9') {
			result.Width = result.Width * 10 + (spec[i++] - '0');
			if (result.Width > 1024) {
				return false;
			}
		}
		if (i < spec.size() && (spec[i] == ',' || spec[i] == '_')) {
			result.Grouping = spec[i++];
		}
		if (i < spec.size() && spec[i] == '.') {
			i++;
			if (i >= spec.size() || spec[i] < '0' || spec[i] > '9') {
				return false;
			}
			result.Precision = 0;
			while (i < spec.size() && spec[i] >= '0' && spec[i] <= '9') {
				result.Precision = result.Precision * 10 + (spec[i++] - '0');
				if (result.Precision > 100) {
					return false;
				}
			}
		}
		if (i < spec.size()) {
			result.Type = spec[i++];
		}
		return (i == spec.size());
	}

	static String SetFormatException()
	{
		if (asIScriptContext* ctx = asGetActiveContext()) {
			ctx->SetException("Invalid format specification");
		}
		return {};
	}

	static String PadFormatted(StringView prefix, StringView body, const FormatSpec& spec, char defaultAlign)
	{
		std::size_t length = Utf8Length(prefix) + Utf8Length(body);
		std::size_t padding = (spec.Width > length ? spec.Width - length : 0);
		std::size_t before = 0, inside = 0, after = 0;
		switch (spec.Align != '\0' ? spec.Align : defaultAlign) {
			case '<': after = padding; break;
			case '^': before = padding / 2; after = padding - before; break;
			case '=': inside = padding; break;
			default: before = padding; break;
		}

		String result{NoInit, (before + inside + after) * spec.Fill.size() + prefix.size() + body.size()};
		char* dst = result.data();
		auto fill = [&dst, &spec](std::size_t count) {
			for (std::size_t i = 0; i < count; i++) {
				std::memcpy(dst, spec.Fill.data(), spec.Fill.size());
				dst += spec.Fill.size();
			}
		};
		fill(before);
		std::memcpy(dst, prefix.data(), prefix.size());
		dst += prefix.size();
		fill(inside);
		std::memcpy(dst, body.data(), body.size());
		dst += body.size();
		fill(after);
		return result;
	}

	static StringView GetFormatSign(bool negative, const FormatSpec& spec)
	{
		if (negative) return "-"_s;
		if (spec.Sign == '+') return "+"_s;
		if (spec.Sign == ' ') return " "_s;
		return {};
	}

	// Inserts the separator between each group of digits of the integer part at the beginning of the text
	static std::size_t GroupDigits(char* text, std::size_t length, std::size_t capacity, char separator, std::uint32_t groupSize)
	{
		std::size_t digits = 0;
		while (digits < length && text[digits] >= '0' && text[digits] <= '9') {
			digits++;
		}
		std::size_t separators = (digits > 0 ? (digits - 1) / groupSize : 0);
		if (separators == 0 || length + separators > capacity) {
			return length;
		}
		std::memmove(text + digits + separators, text + digits, length - digits);
		std::size_t src = digits, dst = digits + separators;
		for (std::size_t i = 0; i < digits; i++) {
			if (i > 0 && i % groupSize == 0) {
				text[--dst] = separator;
			}
			text[--dst] = text[--src];
		}
		return length + separators;
	}

	static String FormatFloatValue(double value, const FormatSpec& spec)
	{
		bool negative = std::signbit(value);
		double magnitude = std::fabs(value);
		std::int32_t precision = (spec.Precision >= 0 ? spec.Precision : 6);

		char body[512];
		std::int32_t length;
		switch (spec.Type) {
			case '\0':
				if (spec.Precision < 0) {
					// The same text as a number added to a string
					length = std::snprintf(body, sizeof(body), "%g", magnitude);
				} else {
					length = std::snprintf(body, sizeof(body), "%.*f", precision, magnitude);
				}
				break;
			case 'f': case 'F': length = std::snprintf(body, sizeof(body), "%.*f", precision, magnitude); break;
			case 'e': length = std::snprintf(body, sizeof(body), "%.*e", precision, magnitude); break;
			case 'E': length = std::snprintf(body, sizeof(body), "%.*E", precision, magnitude); break;
			case 'g': length = std::snprintf(body, sizeof(body), "%.*g", precision, magnitude); break;
			case 'G': length = std::snprintf(body, sizeof(body), "%.*G", precision, magnitude); break;
			case '%':
				length = std::snprintf(body, sizeof(body) - 1, "%.*f", precision, magnitude * 100.0);
				if (length > 0 && length < std::int32_t(sizeof(body)) - 1) {
					body[length++] = '%';
				}
				break;
			default: return SetFormatException();
		}
		if (length < 0 || length >= std::int32_t(sizeof(body))) {
			return SetFormatException();
		}
		if (spec.Grouping != '\0') {
			length = std::int32_t(GroupDigits(body, std::size_t(length), sizeof(body), spec.Grouping, 3));
		}
		return PadFormatted(GetFormatSign(negative, spec), StringView(body, std::size_t(length)), spec, '>');
	}

	static String FormatIntegerValue(std::uint64_t magnitude, bool negative, const FormatSpec& spec)
	{
		std::uint32_t base;
		const char* alphabet = "0123456789abcdef";
		switch (spec.Type) {
			case '\0': case 'd': case 'n': base = 10; break;
			case 'x': base = 16; break;
			case 'X': base = 16; alphabet = "0123456789ABCDEF"; break;
			case 'b': base = 2; break;
			case 'o': base = 8; break;
			case 'c': {
				// The value as a Unicode character
				char text[4];
				std::size_t size;
				std::uint32_t c = std::uint32_t(magnitude);
				if (negative || magnitude > 0x10FFFF) {
					return SetFormatException();
				} else if (c < 0x80) {
					text[0] = char(c); size = 1;
				} else if (c < 0x800) {
					text[0] = char(0xC0 | (c >> 6)); text[1] = char(0x80 | (c & 0x3F)); size = 2;
				} else if (c < 0x10000) {
					text[0] = char(0xE0 | (c >> 12)); text[1] = char(0x80 | ((c >> 6) & 0x3F)); text[2] = char(0x80 | (c & 0x3F)); size = 3;
				} else {
					text[0] = char(0xF0 | (c >> 18)); text[1] = char(0x80 | ((c >> 12) & 0x3F)); text[2] = char(0x80 | ((c >> 6) & 0x3F)); text[3] = char(0x80 | (c & 0x3F)); size = 4;
				}
				return PadFormatted({}, StringView(text, size), spec, '<');
			}
			case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case '%': {
				double value = double(magnitude);
				return FormatFloatValue(negative ? -value : value, spec);
			}
			default: return SetFormatException();
		}

		// Digits from the end, with a separator after each group of them
		char digits[96];
		char* end = digits + sizeof(digits);
		char* p = end;
		std::uint32_t groupSize = (base == 10 ? 3 : 4);
		std::uint32_t count = 0;
		do {
			if (spec.Grouping != '\0' && count > 0 && count % groupSize == 0) {
				*--p = spec.Grouping;
			}
			*--p = alphabet[magnitude % base];
			magnitude /= base;
			count++;
		} while (magnitude != 0);

		char prefix[3];
		std::size_t prefixLength = 0;
		StringView sign = GetFormatSign(negative, spec);
		if (!sign.empty()) {
			prefix[prefixLength++] = sign[0];
		}
		if (spec.Alternate && base != 10) {
			prefix[prefixLength++] = '0';
			prefix[prefixLength++] = spec.Type;
		}
		return PadFormatted(StringView(prefix, prefixLength), StringView(p, std::size_t(end - p)), spec, '>');
	}

	// string format(int64 value, const string &in spec)
	static String FormatInt64(std::int64_t value, const String& spec)
	{
		FormatSpec parsed;
		if (!ParseFormatSpec(spec, parsed)) {
			return SetFormatException();
		}
		// The magnitude of the most negative value doesn't fit into int64
		std::uint64_t magnitude = (value < 0 ? std::uint64_t(0) - std::uint64_t(value) : std::uint64_t(value));
		return FormatIntegerValue(magnitude, value < 0, parsed);
	}

	// string format(uint64 value, const string &in spec)
	static String FormatUInt64(std::uint64_t value, const String& spec)
	{
		FormatSpec parsed;
		if (!ParseFormatSpec(spec, parsed)) {
			return SetFormatException();
		}
		return FormatIntegerValue(value, false, parsed);
	}

	// string format(double value, const string &in spec)
	static String FormatDouble(double value, const String& spec)
	{
		FormatSpec parsed;
		if (!ParseFormatSpec(spec, parsed)) {
			return SetFormatException();
		}
		return FormatFloatValue(value, parsed);
	}

	// string format(bool value, const string &in spec)
	static String FormatBool(bool value, const String& spec)
	{
		FormatSpec parsed;
		if (!ParseFormatSpec(spec, parsed) || (parsed.Type != '\0' && parsed.Type != 's')) {
			return SetFormatException();
		}
		return PadFormatted({}, value ? "true"_s : "false"_s, parsed, '<');
	}

	// string format(const string &in value, const string &in spec)
	static String FormatString(const String& value, const String& spec)
	{
		FormatSpec parsed;
		if (!ParseFormatSpec(spec, parsed) || (parsed.Type != '\0' && parsed.Type != 's')) {
			return SetFormatException();
		}
		StringView text = value;
		if (parsed.Precision >= 0) {
			// At most this many characters
			std::size_t size = 0;
			for (std::int32_t i = 0; i < parsed.Precision && size < text.size(); i++) {
				size += Utf8CharSize(text[size]);
			}
			text = text.prefix(std::min<std::size_t>(size, text.size()));
		}
		return PadFormatted({}, text, parsed, '<');
	}

	// int64 parseInt(const string &in val, uint base = 10, uint &out byteCount = 0)
	static std::int64_t parseInt(const String& val, std::uint32_t base, std::uint32_t* byteCount)
	{
		if (base != 10 && base != 16) {
			if (byteCount) *byteCount = 0;
			return 0;
		}

		const char* end = val.data();

		bool sign = false;
		if (*end == '-') {
			sign = true;
			end++;
		} else if (*end == '+') {
			end++;
		}

		std::int64_t res = 0;
		if (base == 10) {
			while (*end >= '0' && *end <= '9') {
				res *= 10;
				res += *end++ - '0';
			}
		} else if (base == 16) {
			while ((*end >= '0' && *end <= '9') ||
					(*end >= 'a' && *end <= 'f') ||
					(*end >= 'A' && *end <= 'F')) {
				res *= 16;
				if (*end >= '0' && *end <= '9') {
					res += *end++ - '0';
				} else if (*end >= 'a' && *end <= 'f') {
					res += *end++ - 'a' + 10;
				} else if (*end >= 'A' && *end <= 'F') {
					res += *end++ - 'A' + 10;
				}
			}
		}

		if (byteCount) {
			*byteCount = std::uint32_t(size_t(end - val.data()));
		}
		if (sign) {
			res = -res;
		}
		return res;
	}

	// uint64 parseUInt(const string &in val, uint base = 10, uint &out byteCount = 0)
	static std::uint64_t parseUInt(const String& val, std::uint32_t base, std::uint32_t* byteCount)
	{
		if (base != 10 && base != 16) {
			if (byteCount) *byteCount = 0;
			return 0;
		}

		const char* end = val.data();

		std::uint64_t res = 0;
		if (base == 10) {
			while (*end >= '0' && *end <= '9') {
				res *= 10;
				res += *end++ - '0';
			}
		} else if (base == 16) {
			while ((*end >= '0' && *end <= '9') ||
				(*end >= 'a' && *end <= 'f') ||
				(*end >= 'A' && *end <= 'F')) {
				res *= 16;
				if (*end >= '0' && *end <= '9') {
					res += *end++ - '0';
				} else if (*end >= 'a' && *end <= 'f') {
					res += *end++ - 'a' + 10;
				} else if (*end >= 'A' && *end <= 'F') {
					res += *end++ - 'A' + 10;
				}
			}
		}

		if (byteCount) {
			*byteCount = std::uint32_t(size_t(end - val.data()));
		}
		return res;
	}

	// double parseFloat(const string &in val, uint &out byteCount = 0)
	double parseFloat(const String& val, std::uint32_t* byteCount)
	{
		char* end;

		// WinCE doesn't have setlocale. Some quick testing on my current platform still manages to parse the numbers
		// such as "3.14" even if the decimal for the locale is ",".
#if !defined(DEATH_TARGET_ANDROID) && !defined(_WIN32_WCE) && !defined(__psp2__)
		// Set the locale to C so that we are guaranteed to parse the float value correctly
		char* tmp = setlocale(LC_NUMERIC, nullptr);
		String orig = (tmp ? tmp : "C"_s);
		setlocale(LC_NUMERIC, "C");
#endif

		double res = strtod(val.data(), &end);

#if !defined(DEATH_TARGET_ANDROID) && !defined(_WIN32_WCE) && !defined(__psp2__)
		// Restore the locale
		setlocale(LC_NUMERIC, orig.data());
#endif

		if (byteCount) {
			*byteCount = std::uint32_t(size_t(end - val.data()));
		}
		return res;
	}

	// This function returns a string containing the substring of the input string
	// determined by the starting index and count of characters.
	//
	// string string::substr(uint start = 0, int count = -1) const
	static String StringSubString(std::uint32_t start, std::int32_t count, const String& str)
	{
		String ret;
		if (start < str.size() && count != 0) {
			// As std::string::substr(), a count past the end takes the rest
			ret = str.slice(start, count < 0 || std::size_t(count) >= str.size() - start ? str.size() : start + std::size_t(count));
		}
		return ret;
	}

	// String equality comparison.
	// Returns true iff lhs is equal to rhs.
	//
	// For some reason gcc 4.7 has difficulties resolving the asFUNCTIONPR(operator==, (const string &, const string &) macro, so this wrapper was introduced as work around.
	static bool StringEquals(const String& lhs, const String& rhs)
	{
		return lhs == rhs;
	}

	static String StringConcat(const String& lhs, const String& rhs)
	{
		return lhs + rhs;
	}

	void RegisterString(asIScriptEngine* engine)
	{
		std::int32_t r;

		// Register the string type
		/**
		 * @brief Text string
		 *
		 * A mutable sequence of bytes, usually holding UTF-8 text. Strings are value types, so assigning one
		 * string to another makes a copy. Lengths, positions and indices are counted in bytes, not characters.
		 * Numbers and booleans can be assigned to or concatenated with a string directly, see @ref formatInt()
		 * and @ref formatFloat() for control over the formatting.
		 *
		 * A string literal prefixed with `f` is a format string, the expressions between braces are evaluated and
		 * written into it, e.g. `f"Score: {score}, {lives - 1} more"`. `{expr=}` writes also the expression itself
		 * (`f"{x=}"` is `x=5`), `{expr:spec}` formats the value by a specification, see @ref format(),
		 * and `{{` and `}}` write single braces. A value that is neither a number, a boolean nor a string is written by
		 * a function `string format(T value, const string &in spec)`, which a script can declare for its own types.
		 */
		r = engine->RegisterObjectType("string", sizeof(String), asOBJ_VALUE | asGetTypeTraits<String>()); RETURN_ASSERT(r >= 0);

		r = engine->RegisterStringFactory("string", GetStringFactoryInstance());

		// Register the object operator overloads
		/** @brief Creates an empty string */
		r = engine->RegisterObjectBehaviour("string", asBEHAVE_CONSTRUCT, "void f()", asFUNCTION(ConstructString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Creates a copy of another string */
		r = engine->RegisterObjectBehaviour("string", asBEHAVE_CONSTRUCT, "void f(const string &in)", asFUNCTION(CopyConstructString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		r = engine->RegisterObjectBehaviour("string", asBEHAVE_DESTRUCT, "void f()", asFUNCTION(DestructString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Replaces the content with a copy of another string */
		r = engine->RegisterObjectMethod("string", "string &opAssign(const string &in)", asMETHODPR(String, operator=, (const String&), String&), asCALL_THISCALL); RETURN_ASSERT(r >= 0);
		// Need to use a wrapper on Mac OS X 10.7/XCode 4.3 and CLang/LLVM, otherwise the linker fails
		/** @brief Appends another string */
		r = engine->RegisterObjectMethod("string", "string &opAddAssign(const string &in)", asFUNCTION(AddAssignStringToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		//r = engine->RegisterObjectMethod("string", "string &opAddAssign(const string &in)", asMETHODPR(string, operator+=, (const string&), string&), asCALL_THISCALL); RETURN_ASSERT( r >= 0 );

		// Need to use a wrapper for operator== otherwise gcc 4.7 fails to compile
		/**
		 * @brief Returns whether both strings have the same content
		 *
		 * The comparison is exact and case-sensitive.
		 */
		r = engine->RegisterObjectMethod("string", "bool opEquals(const string &in) const", asFUNCTIONPR(StringEquals, (const String&, const String&), bool), asCALL_CDECL_OBJFIRST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Compares two strings, used by the `<`, `<=`, `>` and `>=` operators
		 *
		 * Compares byte by byte, so uppercase letters sort before lowercase ones.
		 * @return Negative value if this string sorts first, zero if both are equal, positive value otherwise
		 */
		r = engine->RegisterObjectMethod("string", "int opCmp(const string &in) const", asFUNCTION(StringCmp), asCALL_CDECL_OBJFIRST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with another string appended */
		r = engine->RegisterObjectMethod("string", "string opAdd(const string &in) const", asFUNCTION(StringConcat), asCALL_CDECL_OBJFIRST); RETURN_ASSERT(r >= 0);

		// The string length can be accessed through methods or through virtual property
		/** @brief Returns the length of the string in bytes, the same as @ref string::length */
		r = engine->RegisterObjectMethod("string", "uint length() const", asFUNCTION(StringSize), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Changes the length of the string
		 *
		 * Takes the new length in bytes. A shorter length cuts the string, a longer one pads it with zero bytes.
		 */
		r = engine->RegisterObjectMethod("string", "void resize(uint)", asFUNCTION(StringResize), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
#if AS_USE_STLNAMES != 1 && AS_USE_ACCESSORS == 1
		// Don't register these if STL names is used, as they conflict with the method size()
		/**
		 * @brief Length of the string in bytes
		 *
		 * Read-only, use @ref string::resize() to change it. A character outside ASCII takes more than one byte in UTF-8.
		 */
		r = engine->RegisterObjectMethod("string", "uint get_length() const property", asFUNCTION(StringSize), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		//r = engine->RegisterObjectMethod("string", "void set_length(uint) property", asFUNCTION(StringResize), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
#endif
		// Need to use a wrapper on Mac OS X 10.7/XCode 4.3 and CLang/LLVM, otherwise the linker fails
		//r = engine->RegisterObjectMethod("string", "bool empty() const", asMETHOD(string, empty), asCALL_THISCALL); RETURN_ASSERT( r >= 0 );
		/** @brief Returns `true` if the string has no content */
		r = engine->RegisterObjectMethod("string", "bool empty() const", asFUNCTION(StringIsEmpty), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Returns `true` if the string has no content, same as @ref string::empty() */
		r = engine->RegisterObjectMethod("string", "bool isEmpty() const", asFUNCTION(StringIsEmpty), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);

		// Register the index operator, both as a mutator and as an inspector
		// Note that we don't register the operator[] directly, as it doesn't do bounds checking
		/**
		 * @brief Accesses a single byte of the string
		 *
		 * The byte can be read and changed in place. An index equal to or greater than @ref string::length
		 * raises a script exception.
		 */
		r = engine->RegisterObjectMethod("string", "uint8 &opIndex(uint)", asFUNCTION(StringCharAt), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Reads a single byte of the string
		 *
		 * An index equal to or greater than @ref string::length raises a script exception.
		 */
		r = engine->RegisterObjectMethod("string", "const uint8 &opIndex(uint) const", asFUNCTION(StringCharAt), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);

		// Automatic conversion from values
		/**
		 * @brief Replaces the content with a number converted to text
		 *
		 * Uses up to 6 decimal places with trailing zeros removed, but always keeps one digit after the decimal point.
		 */
		r = engine->RegisterObjectMethod("string", "string &opAssign(double)", asFUNCTION(AssignDoubleToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Appends a number converted to text */
		r = engine->RegisterObjectMethod("string", "string &opAddAssign(double)", asFUNCTION(AddAssignDoubleToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with a number appended as text */
		r = engine->RegisterObjectMethod("string", "string opAdd(double) const", asFUNCTION(AddStringDouble), asCALL_CDECL_OBJFIRST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with a number prepended as text */
		r = engine->RegisterObjectMethod("string", "string opAdd_r(double) const", asFUNCTION(AddDoubleString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);

		/**
		 * @brief Replaces the content with a number converted to text
		 *
		 * Uses up to 6 decimal places with trailing zeros removed, but always keeps one digit after the decimal point.
		 */
		r = engine->RegisterObjectMethod("string", "string &opAssign(float)", asFUNCTION(AssignFloatToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Appends a number converted to text */
		r = engine->RegisterObjectMethod("string", "string &opAddAssign(float)", asFUNCTION(AddAssignFloatToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with a number appended as text */
		r = engine->RegisterObjectMethod("string", "string opAdd(float) const", asFUNCTION(AddStringFloat), asCALL_CDECL_OBJFIRST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with a number prepended as text */
		r = engine->RegisterObjectMethod("string", "string opAdd_r(float) const", asFUNCTION(AddFloatString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);

		/** @brief Replaces the content with an integer converted to decimal text */
		r = engine->RegisterObjectMethod("string", "string &opAssign(int64)", asFUNCTION(AssignInt64ToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Appends an integer converted to decimal text */
		r = engine->RegisterObjectMethod("string", "string &opAddAssign(int64)", asFUNCTION(AddAssignInt64ToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with an integer appended as decimal text */
		r = engine->RegisterObjectMethod("string", "string opAdd(int64) const", asFUNCTION(AddStringInt64), asCALL_CDECL_OBJFIRST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with an integer prepended as decimal text */
		r = engine->RegisterObjectMethod("string", "string opAdd_r(int64) const", asFUNCTION(AddInt64String), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);

		/** @brief Replaces the content with an unsigned integer converted to decimal text */
		r = engine->RegisterObjectMethod("string", "string &opAssign(uint64)", asFUNCTION(AssignUInt64ToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Appends an unsigned integer converted to decimal text */
		r = engine->RegisterObjectMethod("string", "string &opAddAssign(uint64)", asFUNCTION(AddAssignUInt64ToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with an unsigned integer appended as decimal text */
		r = engine->RegisterObjectMethod("string", "string opAdd(uint64) const", asFUNCTION(AddStringUInt64), asCALL_CDECL_OBJFIRST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with an unsigned integer prepended as decimal text */
		r = engine->RegisterObjectMethod("string", "string opAdd_r(uint64) const", asFUNCTION(AddUInt64String), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);

		/** @brief Replaces the content with `true` or `false` */
		r = engine->RegisterObjectMethod("string", "string &opAssign(bool)", asFUNCTION(AssignBoolToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Appends `true` or `false` */
		r = engine->RegisterObjectMethod("string", "string &opAddAssign(bool)", asFUNCTION(AddAssignBoolToString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with `true` or `false` appended */
		r = engine->RegisterObjectMethod("string", "string opAdd(bool) const", asFUNCTION(AddStringBool), asCALL_CDECL_OBJFIRST); RETURN_ASSERT(r >= 0);
		/** @brief Returns a new string with `true` or `false` prepended */
		r = engine->RegisterObjectMethod("string", "string opAdd_r(bool) const", asFUNCTION(AddBoolString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);

		// Utilities
		/**
		 * @brief Returns a part of the string
		 *
		 * A `start` at or past the end gives an empty string. A negative `count`, or one that reaches past
		 * the end, takes everything up to the end.
		 * @param start Byte position where the part begins
		 * @param count Number of bytes to take, or -1 for the rest of the string
		 */
		r = engine->RegisterObjectMethod("string", "string substr(uint start = 0, int count = -1) const", asFUNCTION(StringSubString), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Finds the first occurrence of a substring
		 *
		 * Searches for the given substring from `start` towards the end.
		 * @param start Byte position where the search begins, a position past the end finds nothing
		 * @return Byte position of the match, or -1 if not found
		 */
		r = engine->RegisterObjectMethod("string", "int findFirst(const string &in, uint start = 0) const", asFUNCTION(StringFindFirst), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Finds the first byte that is one of the given characters
		 *
		 * The first argument is a set of characters, any of which counts as a match.
		 * @param start Byte position where the search begins, a position past the end finds nothing
		 * @return Byte position of the match, or -1 if not found
		 */
		r = engine->RegisterObjectMethod("string", "int findFirstOf(const string &in, uint start = 0) const", asFUNCTION(StringFindFirstOf), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Finds the first byte that is none of the given characters
		 *
		 * The first argument is a set of characters to skip, e.g. `" \t"` to find the first non-blank character.
		 * @param start Byte position where the search begins
		 * @return Byte position of the match, or -1 if not found
		 */
		r = engine->RegisterObjectMethod("string", "int findFirstNotOf(const string &in, uint start = 0) const", asFUNCTION(StringFindFirstNotOf), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Finds the last occurrence of a substring
		 *
		 * Searches for the given substring backwards, only matches that begin at `start` or before it are found.
		 * @param start Last byte position where a match may begin, -1 or any position past the end searches the whole string
		 * @return Byte position of the match, or -1 if not found
		 */
		r = engine->RegisterObjectMethod("string", "int findLast(const string &in, int start = -1) const", asFUNCTION(StringFindLast), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Finds the last byte that is one of the given characters
		 *
		 * The first argument is a set of characters, any of which counts as a match.
		 * @param start Byte position where the backward search begins, -1 or any position past the end searches the whole string
		 * @return Byte position of the match, or -1 if not found
		 */
		r = engine->RegisterObjectMethod("string", "int findLastOf(const string &in, int start = -1) const", asFUNCTION(StringFindLastOf), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Finds the last byte that is none of the given characters
		 *
		 * The first argument is a set of characters to skip, e.g. `" \t"` to find the last non-blank character.
		 * @param start Byte position where the backward search begins, -1 or any position past the end searches the whole string
		 * @return Byte position of the match, or -1 if not found
		 */
		r = engine->RegisterObjectMethod("string", "int findLastNotOf(const string &in, int start = -1) const", asFUNCTION(StringFindLastNotOf), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Inserts another string at the given position
		 *
		 * A position greater than @ref string::length raises a script exception, a position equal to it appends.
		 * @param pos Byte position where the text is inserted
		 * @param other Text to insert
		 */
		r = engine->RegisterObjectMethod("string", "void insert(uint pos, const string &in other)", asFUNCTION(StringInsert), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Removes a part of the string
		 *
		 * A position greater than @ref string::length raises a script exception. A negative `count`, or one
		 * that reaches past the end, removes everything up to the end.
		 * @param pos Byte position of the first removed byte
		 * @param count Number of bytes to remove, or -1 for the rest of the string
		 */
		r = engine->RegisterObjectMethod("string", "void erase(uint pos, int count = -1)", asFUNCTION(StringErase), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);

		/**
		 * @brief Formats a signed integer as text
		 *
		 * The `options` string may contain any of these characters:
		 * - `l` --- align to the left within `width` (pads on the right with spaces)
		 * - `0` --- pad with zeros instead of spaces (ignored together with `l`)
		 * - `+` --- always write the sign, also for positive numbers
		 * - ` ` (space) --- write a space in place of the sign for positive numbers
		 * - `h` --- write as lowercase hexadecimal
		 * - `H` --- write as uppercase hexadecimal
		 *
		 * Hexadecimal output of a negative number shows its 64-bit two's complement form.
		 * @param val Value to format
		 * @param options Formatting flags, see above
		 * @param width Minimum number of characters, the result is never cut to fit
		 * @note Keep the result shorter than 64 characters, longer output is not supported.
		 */
		r = engine->RegisterGlobalFunction("string formatInt(int64 val, const string &in options = \"\", uint width = 0)", asFUNCTION(formatInt), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Formats an unsigned integer as text
		 *
		 * Accepts the same `options` as @ref formatInt(), the sign options have no effect on unsigned values.
		 * @param val Value to format
		 * @param options Formatting flags, see @ref formatInt()
		 * @param width Minimum number of characters, the result is never cut to fit
		 * @note Keep the result shorter than 64 characters, longer output is not supported.
		 */
		r = engine->RegisterGlobalFunction("string formatUInt(uint64 val, const string &in options = \"\", uint width = 0)", asFUNCTION(formatUInt), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Formats a floating-point number as text
		 *
		 * The `options` string may contain any of these characters:
		 * - `l` --- align to the left within `width` (pads on the right with spaces)
		 * - `0` --- pad with zeros instead of spaces (ignored together with `l`)
		 * - `+` --- always write the sign, also for positive numbers
		 * - ` ` (space) --- write a space in place of the sign for positive numbers
		 * - `e` --- use exponent notation with a lowercase `e`, e.g. `1.5e+03`
		 * - `E` --- use exponent notation with an uppercase `E`
		 *
		 * The decimal separator is always `.`. The value is rounded to the requested number of decimal places,
		 * so with the default `precision` of 0 no decimal places are written at all.
		 * @param val Value to format
		 * @param options Formatting flags, see above
		 * @param width Minimum number of characters, the result is never cut to fit
		 * @param precision Number of digits after the decimal point
		 * @note Keep the result shorter than 64 characters, longer output (e.g. very large values without
		 *       exponent notation) is not supported.
		 */
		r = engine->RegisterGlobalFunction("string formatFloat(double val, const string &in options = \"\", uint width = 0, uint precision = 0)", asFUNCTION(formatFloat), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Formats an integer as text by a specification
		 *
		 * The specification is the same as in Python, `[[fill]align][sign][#][0][width][,|_][.precision][type]`, all
		 * parts are optional:
		 * - `fill` --- any character to pad with, a space by default, only together with `align`
		 * - `align` --- `<` to the left, `>` to the right, `^` to the center, `=` padding after the sign
		 * - `sign` --- `+` always writes the sign, ` ` (space) writes a space for positive numbers, `-` only for negative ones
		 * - `#` --- writes `0x`, `0b` or `0o` before hexadecimal, binary or octal digits
		 * - `0` --- pads with zeros after the sign
		 * - `width` --- minimum number of characters
		 * - `,` or `_` --- separator between each 3 digits (4 hexadecimal or binary ones)
		 * - `.precision` --- number of decimal places of a floating-point type
		 * - `type` --- `d` decimal, `x`/`X` hexadecimal, `b` binary, `o` octal, `c` the character of the code point, or
		 *   any floating-point type of @ref format()
		 *
		 * An invalid specification raises a script exception. A field of a format string with a specification calls this,
		 * `f"{score:06}"` is the same as `format(score, "06")`.
		 * @param value Value to format
		 * @param spec Format specification, e.g. `"06"`, `">8"`, `"#x"` or `","`
		 */
		r = engine->RegisterGlobalFunction("string format(int64 value, const string &in spec = \"\")", asFUNCTION(FormatInt64), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Formats an unsigned integer as text by a specification
		 *
		 * See @ref format() for the specification.
		 */
		r = engine->RegisterGlobalFunction("string format(uint64 value, const string &in spec = \"\")", asFUNCTION(FormatUInt64), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Formats a floating-point number as text by a specification
		 *
		 * The specification is the one of @ref format(), with these types:
		 * - none --- without a precision, the same text as a number added to a string, with a precision as `f`
		 * - `f` --- fixed number of decimal places, 6 if no precision is given
		 * - `e`/`E` --- exponent notation, e.g. `1.5e+03`
		 * - `g`/`G` --- the shorter of `f` and `e` with the precision as the number of significant digits
		 * - `%` --- the value multiplied by 100 followed by a percent sign
		 *
		 * Unlike in Python, a precision without a type is the number of decimal places, `f"{speed:.2}"` writes `3.14`.
		 */
		r = engine->RegisterGlobalFunction("string format(double value, const string &in spec = \"\")", asFUNCTION(FormatDouble), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Formats a boolean as `true` or `false` by a specification
		 *
		 * Only `fill`, `align` and `width` of the specification of @ref format() apply.
		 */
		r = engine->RegisterGlobalFunction("string format(bool value, const string &in spec = \"\")", asFUNCTION(FormatBool), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Formats a string by a specification
		 *
		 * `fill`, `align` and `width` of the specification of @ref format() apply, the precision
		 * is the maximum number of characters. Widths count characters, not bytes.
		 */
		r = engine->RegisterGlobalFunction("string format(const string &in value, const string &in spec = \"\")", asFUNCTION(FormatString), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Parses a signed integer from the beginning of a string
		 *
		 * Reads an optional `+` or `-` sign followed by digits and stops at the first character that doesn't
		 * belong to the number. Leading whitespace and prefixes like `0x` are not accepted. Values that don't
		 * fit into 64 bits overflow silently.
		 * @param base Number base, only 10 and 16 are supported, any other base returns 0
		 * @param byteCount Receives the number of bytes that were read, 0 if nothing could be parsed
		 * @return Parsed value, or 0 if the string doesn't start with a number
		 */
		r = engine->RegisterGlobalFunction("int64 parseInt(const string &in, uint base = 10, uint &out byteCount = 0)", asFUNCTION(parseInt), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Parses an unsigned integer from the beginning of a string
		 *
		 * Reads digits and stops at the first character that doesn't belong to the number. No sign is
		 * accepted, leading whitespace and prefixes like `0x` neither. Values that don't fit into 64 bits
		 * overflow silently.
		 * @param base Number base, only 10 and 16 are supported, any other base returns 0
		 * @param byteCount Receives the number of bytes that were read, 0 if nothing could be parsed
		 * @return Parsed value, or 0 if the string doesn't start with a number
		 */
		r = engine->RegisterGlobalFunction("uint64 parseUInt(const string &in, uint base = 10, uint &out byteCount = 0)", asFUNCTION(parseUInt), asCALL_CDECL); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Parses a floating-point number from the beginning of a string
		 *
		 * Skips leading whitespace, then reads an optional sign, digits with `.` as the decimal separator
		 * (regardless of the system language) and an optional exponent such as `e-3`. Parsing stops at
		 * the first character that doesn't belong to the number.
		 * @param byteCount Receives the number of bytes that were read, 0 if nothing could be parsed
		 * @return Parsed value, or 0 if the string doesn't start with a number
		 */
		r = engine->RegisterGlobalFunction("double parseFloat(const string &in, uint &out byteCount = 0)", asFUNCTION(parseFloat), asCALL_CDECL); RETURN_ASSERT(r >= 0);
	}

	void RegisterStringUtils(asIScriptEngine* engine)
	{
		std::int32_t r;
		/**
		 * @brief Splits the string into parts at every occurrence of a delimiter
		 *
		 * The delimiters themselves are not included. Adjacent delimiters, or one at the start or the end,
		 * produce empty parts, so the result always has one more element than there are delimiters.
		 * An empty delimiter returns the whole string as the only element.
		 * @return New array of the parts
		 * @see @ref join()
		 */
		r = engine->RegisterObjectMethod("string", "array<string>@ split(const string &in) const", asFUNCTION(StringSplit), asCALL_CDECL_OBJLAST); RETURN_ASSERT(r >= 0);
		/**
		 * @brief Joins an array of strings into one string
		 *
		 * Takes the array first and the delimiter second. The delimiter is put between the elements, not
		 * before the first or after the last one. An empty array gives an empty string.
		 * @see @ref string::split()
		 */
		r = engine->RegisterGlobalFunction("string join(const array<string> &in, const string &in)", asFUNCTION(StringJoin), asCALL_CDECL); RETURN_ASSERT(r >= 0);
	}
}

#endif