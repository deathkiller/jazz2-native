#include "I18n.h"
#include "../Asserts.h"
#include "../Base/Memory.h"
#include "../Containers/GrowableArray.h"
#include "../IO/FileSystem.h"
#include "../IO/Stream.h"

#if defined(DEATH_TARGET_ANDROID)
#	include "../IO/AndroidAssetStream.h"
#	include <android/configuration.h>
#elif defined(DEATH_TARGET_APPLE)
#	include <CoreFoundation/CFPreferences.h>
#	include <CoreFoundation/CFPropertyList.h>
#	include <CoreFoundation/CFArray.h>
#	include <CoreFoundation/CFString.h>
#elif defined(DEATH_TARGET_WINDOWS)
#	include "../CommonWindows.h"
#	include "../Utf8.h"
#	include <cwchar>
#endif

#include <cstdlib>
#include <cstring>
#include <utility>

// Where IO::FileSystem::OpenAsMemoryMapped() exists, see FileSystem.h
#if defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX) || (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT))
#	define __DEATH_I18N_CAN_MAP
#endif

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Death {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	namespace
	{
		struct MoFileHeader
		{
			std::uint32_t Signature;
			/** @brief Revision of the file format, the major revision is in the upper 16 bits */
			std::uint32_t Revision;
			/** @brief Number of string pairs */
			std::uint32_t StringCount;
			/** @brief Offset of the table of original strings */
			std::uint32_t OrigTableOffset;
			/** @brief Offset of the table of translated strings */
			std::uint32_t TransTableOffset;
			/** @brief Number of slots of the hash table */
			std::uint32_t HashTableSize;
			/** @brief Offset of the hash table */
			std::uint32_t HashTableOffset;
		};

		constexpr std::uint32_t MoSignature = 0x950412de;
		constexpr std::uint32_t MoSignatureSwapped = 0xde120495;
		constexpr std::size_t MaxCatalogSize = 16 * 1024 * 1024;
		// Length and offset of a string
		constexpr std::size_t StringDescSize = 8;
		// Nesting of parentheses, ternaries and unary operators in a plural rule
		constexpr std::int32_t MaxPluralDepth = 32;

		enum class PluralOpType : std::uint8_t
		{
			N,
			Constant,
			Not,
			Negate,
			Multiply,
			Divide,
			Remainder,
			Add,
			Subtract,
			Less,
			LessOrEqual,
			Greater,
			GreaterOrEqual,
			Equal,
			NotEqual,
			// Converts the value to 0 or 1
			ToBool,
			// Of `&&`, keeps 0 and continues at the operation in Value if the value is zero, pops it otherwise
			AndJump,
			// Of `||`, makes the value 1 and continues at the operation in Value if it isn't zero, pops it otherwise
			OrJump,
			// Pops the condition and continues at the operation in Value if it's zero
			JumpIfZero,
			// Continues at the operation in Value, the targets of all jumps are forward
			Jump
		};

		struct LanguageInfo
		{
			StringView Id;
			StringView Name;
		};

		// Native names of languages, sorted by ID for the binary search in GetLanguageName()
		constexpr LanguageInfo KnownLanguages[] = {
			{ "af"_s, "Afrikaans"_s },
			{ "ar"_s, "العربية"_s },
			{ "az"_s, "Azərbaycan"_s },
			{ "be"_s, "Беларуская"_s },
			{ "bg"_s, "Български"_s },
			{ "bn"_s, "বাংলা"_s },
			{ "bs"_s, "Bosanski"_s },
			{ "ca"_s, "Català"_s },
			{ "cs"_s, "Čeština"_s },
			{ "cy"_s, "Cymraeg"_s },
			{ "da"_s, "Dansk"_s },
			{ "de"_s, "Deutsch"_s },
			{ "el"_s, "Ελληνικά"_s },
			{ "en"_s, "English"_s },
			{ "eo"_s, "Esperanto"_s },
			{ "es"_s, "Español"_s },
			{ "et"_s, "Eesti"_s },
			{ "eu"_s, "Euskara"_s },
			{ "fa"_s, "فارسی"_s },
			{ "fi"_s, "Suomi"_s },
			{ "fil"_s, "Filipino"_s },
			{ "fr"_s, "Français"_s },
			{ "ga"_s, "Gaeilge"_s },
			{ "gl"_s, "Galego"_s },
			{ "he"_s, "עברית"_s },
			{ "hi"_s, "हिन्दी"_s },
			{ "hr"_s, "Hrvatski"_s },
			{ "hu"_s, "Magyar"_s },
			{ "hy"_s, "Հայերեն"_s },
			{ "id"_s, "Bahasa Indonesia"_s },
			{ "is"_s, "Íslenska"_s },
			{ "it"_s, "Italiano"_s },
			{ "ja"_s, "日本語"_s },
			{ "ka"_s, "ქართული"_s },
			{ "kk"_s, "Қазақ тілі"_s },
			{ "ko"_s, "한국어"_s },
			{ "lt"_s, "Lietuvių"_s },
			{ "lv"_s, "Latviešu"_s },
			{ "mk"_s, "Македонски"_s },
			{ "ms"_s, "Bahasa Melayu"_s },
			{ "mt"_s, "Malti"_s },
			{ "nb"_s, "Norsk bokmål"_s },
			{ "nl"_s, "Nederlands"_s },
			{ "nn"_s, "Norsk nynorsk"_s },
			{ "no"_s, "Norsk"_s },
			{ "pl"_s, "Polski"_s },
			{ "pt"_s, "Português"_s },
			{ "pt-br"_s, "Português (Brasil)"_s },
			{ "ro"_s, "Română"_s },
			{ "ru"_s, "Русский"_s },
			{ "sk"_s, "Slovenčina"_s },
			{ "sl"_s, "Slovenščina"_s },
			{ "sq"_s, "Shqip"_s },
			{ "sr"_s, "Српски"_s },
			{ "sr-latn"_s, "Srpski"_s },
			{ "sv"_s, "Svenska"_s },
			{ "th"_s, "ไทย"_s },
			{ "tr"_s, "Türkçe"_s },
			{ "uk"_s, "Українська"_s },
			{ "ur"_s, "اردو"_s },
			{ "uz"_s, "Oʻzbekcha"_s },
			{ "vi"_s, "Tiếng Việt"_s },
			{ "zh"_s, "中文"_s },
			{ "zh-cn"_s, "简体中文"_s },
			{ "zh-hans"_s, "简体中文"_s },
			{ "zh-hant"_s, "繁體中文"_s },
			{ "zh-hk"_s, "繁體中文"_s },
			{ "zh-tw"_s, "繁體中文"_s }
		};

		DEATH_ALWAYS_INLINE std::uint32_t HashStep(std::uint32_t hashValue, char c) noexcept
		{
			// The hash function of GNU gettext, which the hash table in the file was built with
			hashValue = (hashValue << 4) + std::uint8_t(c);
			const std::uint32_t g = (hashValue & 0xF0000000u);
			if (g != 0) {
				hashValue ^= (g >> 24);
				hashValue ^= g;
			}
			return hashValue;
		}

		std::uint32_t HashPart(std::uint32_t hashValue, StringView part) noexcept
		{
			for (char c : part) {
				hashValue = HashStep(hashValue, c);
			}
			return hashValue;
		}

		// Whether an original string (whose length includes the plural form after a separator) is the key
		DEATH_ALWAYS_INLINE bool EqualsKey(const char* orig, std::uint32_t origLength, ArrayView<const StringView> parts, std::size_t keyLength) noexcept
		{
			if (origLength < keyLength) {
				return false;
			}
			for (StringView part : parts) {
				if (part.size() != 0 && std::memcmp(orig, part.data(), part.size()) != 0) {
					return false;
				}
				orig += part.size();
			}
			return (origLength == keyLength || *orig == '\0');
		}

		// Compares the key with an original string like strcmp() does, but never past the string
		std::int32_t CompareKey(ArrayView<const StringView> parts, const char* orig, std::uint32_t origLength) noexcept
		{
			std::uint32_t i = 0;
			for (StringView part : parts) {
				for (char c : part) {
					const std::uint8_t k = std::uint8_t(c);
					const std::uint8_t o = (i < origLength ? std::uint8_t(orig[i]) : 0);
					if (k != o) {
						return (k < o ? -1 : 1);
					}
					i++;
				}
			}
			return (i < origLength && orig[i] != '\0' ? -1 : 0);
		}

		// Checks a catalog in native byte order whose start is 4-byte aligned
		bool ValidateCatalog(const char* data, std::size_t size, MoFileHeader& header) noexcept
		{
			if (size < sizeof(MoFileHeader) || size > MaxCatalogSize) {
				return false;
			}

			std::memcpy(&header, data, sizeof(MoFileHeader));
			if (header.Signature != MoSignature || (header.Revision >> 16) > 1 || header.StringCount == 0) {
				return false;
			}

			const std::uint64_t tableSize = std::uint64_t(header.StringCount) * StringDescSize;
			if ((header.OrigTableOffset % 4) != 0 || (header.TransTableOffset % 4) != 0 ||
				header.OrigTableOffset + tableSize > size || header.TransTableOffset + tableSize > size) {
				return false;
			}

			// A table of up to 2 slots can't be probed, gettext ignores it too
			if (header.HashTableSize > 2) {
				if ((header.HashTableOffset % 4) != 0 || header.HashTableOffset + std::uint64_t(header.HashTableSize) * 4 > size) {
					return false;
				}
			} else {
				header.HashTableSize = 0;
			}

			// Every string has to lie inside the catalog with room for its terminator, only the tables are read,
			// so the pages of a mapped file with the strings are touched only when they're used
			const std::uint32_t* origTable = reinterpret_cast<const std::uint32_t*>(data + header.OrigTableOffset);
			const std::uint32_t* transTable = reinterpret_cast<const std::uint32_t*>(data + header.TransTableOffset);
			for (std::uint32_t i = 0; i < header.StringCount * 2; i += 2) {
				if (std::uint64_t(origTable[i + 1]) + origTable[i] >= size ||
					std::uint64_t(transTable[i + 1]) + transTable[i] >= size) {
					return false;
				}
			}

			if (header.HashTableSize != 0) {
				const std::uint32_t* hashTable = reinterpret_cast<const std::uint32_t*>(data + header.HashTableOffset);
				for (std::uint32_t i = 0; i < header.HashTableSize; i++) {
					if (hashTable[i] > header.StringCount) {
						return false;
					}
				}
			}

			return true;
		}

		// Converts a catalog of the opposite byte order in place
		bool SwapCatalogBytes(char* data, std::size_t size) noexcept
		{
			if (size < sizeof(MoFileHeader) || size > MaxCatalogSize) {
				return false;
			}

			std::uint32_t* words = reinterpret_cast<std::uint32_t*>(data);
			for (std::uint32_t i = 0; i < sizeof(MoFileHeader) / 4; i++) {
				words[i] = Memory::SwapBytes(words[i]);
			}

			MoFileHeader header;
			std::memcpy(&header, data, sizeof(MoFileHeader));

			const std::uint64_t tableSize = std::uint64_t(header.StringCount) * StringDescSize;
			if ((header.OrigTableOffset % 4) != 0 || (header.TransTableOffset % 4) != 0 ||
				header.OrigTableOffset + tableSize > size || header.TransTableOffset + tableSize > size) {
				return false;
			}

			std::uint32_t* origTable = reinterpret_cast<std::uint32_t*>(data + header.OrigTableOffset);
			std::uint32_t* transTable = reinterpret_cast<std::uint32_t*>(data + header.TransTableOffset);
			for (std::uint32_t i = 0; i < header.StringCount * 2; i++) {
				origTable[i] = Memory::SwapBytes(origTable[i]);
			}
			if (transTable != origTable) {
				for (std::uint32_t i = 0; i < header.StringCount * 2; i++) {
					transTable[i] = Memory::SwapBytes(transTable[i]);
				}
			}

			if (header.HashTableSize > 2) {
				if ((header.HashTableOffset % 4) != 0 || header.HashTableOffset + std::uint64_t(header.HashTableSize) * 4 > size) {
					return false;
				}
				std::uint32_t* hashTable = reinterpret_cast<std::uint32_t*>(data + header.HashTableOffset);
				for (std::uint32_t i = 0; i < header.HashTableSize; i++) {
					hashTable[i] = Memory::SwapBytes(hashTable[i]);
				}
			}

			return true;
		}

		bool HasSwappedSignature(const char* data, std::size_t size) noexcept
		{
			std::uint32_t signature = 0;
			if (size >= sizeof(signature)) {
				std::memcpy(&signature, data, sizeof(signature));
			}
			return (signature == MoSignatureSwapped);
		}

		void LogCorrupted(StringView displayPath)
		{
			if (displayPath.empty()) {
				LOGE("Translation in memory is corrupted");
			} else {
				LOGE("Translation \"{}\" is corrupted", displayPath);
			}
		}

		// Finds a "key=" setting in the Plural-Forms header field, not as a part of a longer word
		StringView FindPluralSetting(StringView text, StringView key) noexcept
		{
			for (std::size_t i = 0; i + key.size() <= text.size(); i++) {
				if ((i == 0 || text[i - 1] == ' ' || text[i - 1] == ';' || text[i - 1] == '\t') &&
					std::memcmp(text.data() + i, key.data(), key.size()) == 0) {
					return text.exceptPrefix(i + key.size());
				}
			}
			return {};
		}

		// Lowercase, `-` as the separator and without ".codeset" or "@modifier" of POSIX locale names
		String NormalizeLanguageId(StringView id)
		{
			for (std::size_t i = 0; i < id.size(); i++) {
				if (id[i] == '.' || id[i] == '@') {
					id = id.prefix(i);
					break;
				}
			}
			String result{id};
			for (char& c : result) {
				if (c == '_') {
					c = '-';
				} else if (c >= 'A' && c <= 'Z') {
					c = char(c - 'A' + 'a');
				}
			}
			return result;
		}

		// Compares a normalized ID with another one ignoring the letter case and `-` versus `_`
		bool EqualsLanguageId(StringView normalized, StringView other) noexcept
		{
			if (normalized.size() != other.size()) {
				return false;
			}
			for (std::size_t i = 0; i < other.size(); i++) {
				char c = other[i];
				if (c == '_') {
					c = '-';
				} else if (c >= 'A' && c <= 'Z') {
					c = char(c - 'A' + 'a');
				}
				if (c != normalized[i]) {
					return false;
				}
			}
			return true;
		}

		// Shortens a normalized ID by its last subtag (`zh-hant-tw` is `zh-hant`), returns an empty view if there's none
		StringView ShortenLanguageId(StringView id) noexcept
		{
			for (std::size_t i = id.size(); i > 0; i--) {
				if (id[i - 1] == '-') {
					return id.prefix(i - 1);
				}
			}
			return {};
		}

		std::int32_t CompareLanguageIds(StringView a, StringView b) noexcept
		{
			const std::size_t size = (a.size() < b.size() ? a.size() : b.size());
			if (size != 0) {
				if (std::int32_t result = std::memcmp(a.data(), b.data(), size)) {
					return result;
				}
			}
			return (a.size() < b.size() ? -1 : (a.size() > b.size() ? 1 : 0));
		}

		bool IsCLocale(StringView id) noexcept
		{
			return (id == "c"_s || id == "posix"_s);
		}

		void AppendLanguage(Array<String>& list, StringView id)
		{
			String normalized = NormalizeLanguageId(id);
			if (normalized.empty() || IsCLocale(normalized)) {
				return;
			}
			for (const String& existing : list) {
				if (existing == normalized) {
					return;
				}
			}
			arrayAppend(list, Death::move(normalized));
		}

#if defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_EMSCRIPTEN)
		const char* GetNonEmptyEnv(const char* name) noexcept
		{
			const char* value = ::getenv(name);
			return (value != nullptr && value[0] != '\0' ? value : nullptr);
		}
#endif
	}

	struct I18n::StringDesc
	{
		/** @brief Length of the string without the terminator, an original string includes its plural form */
		std::uint32_t Length;
		/** @brief Offset of the string in the catalog */
		std::uint32_t Offset;
	};

	struct I18n::Storage
	{
		/** @brief Catalog read or copied into memory */
		std::unique_ptr<char[]> Buffer;
#if defined(__DEATH_I18N_CAN_MAP)
		/** @brief Memory-mapped catalog */
		Array<char, FileSystem::MapDeleter> Mapping;
#endif
	};

	// Compiles a plural rule of gettext (a C expression of `n`) into a program of postfix operations, with
	// the precedence of C. Ternaries, `&&` and `||` jump over what they don't need, like C does. Recursion is
	// limited by MaxPluralDepth and the program by MaxPluralOps.
	class I18n::PluralCompiler
	{
	public:
		PluralCompiler(StringView expression, PluralOp* ops) noexcept
			: _s(expression.begin()), _end(expression.end()), _ops(ops), _count(0), _depth(0), _stack(0), _failed(false)
		{
		}

		/** @brief Returns the number of operations, or 0 if the expression isn't valid or is too complex */
		std::uint32_t Compile() noexcept
		{
			ParseTernary();
			SkipSpaces();
			if (_failed || _stack != 1 || (_s != _end && *_s != ';' && *_s != '\r' && *_s != '\n')) {
				return 0;
			}
			return _count;
		}

	private:
		const char* _s;
		const char* _end;
		PluralOp* _ops;
		std::uint32_t _count;
		std::int32_t _depth;
		std::int32_t _stack;
		bool _failed;

		char Peek(std::size_t offset = 0) const noexcept
		{
			return (_s + offset < _end ? _s[offset] : '\0');
		}

		void SkipSpaces() noexcept
		{
			while (_s < _end && (*_s == ' ' || *_s == '\t')) {
				_s++;
			}
		}

		void Emit(PluralOpType type, std::int32_t stackChange, std::uint32_t value = 0) noexcept
		{
			if (_failed) {
				return;
			}
			if (_count >= MaxPluralOps) {
				_failed = true;
				return;
			}
			_ops[_count++] = { value, std::uint8_t(type) };
			_stack += stackChange;
			if (_stack > std::int32_t(MaxPluralStack)) {
				_failed = true;
			}
		}

		bool Enter() noexcept
		{
			if (_failed || ++_depth > MaxPluralDepth) {
				_failed = true;
				return false;
			}
			return true;
		}

		void ParseTernary() noexcept
		{
			if (!Enter()) {
				return;
			}
			ParseOr();
			SkipSpaces();
			if (Peek() == '?') {
				_s++;
				const std::uint32_t jumpToElse = _count;
				Emit(PluralOpType::JumpIfZero, -1);
				ParseTernary();
				SkipSpaces();
				if (Peek() == ':') {
					_s++;
					// The value of the first branch stays on the stack, the second one starts without it
					const std::uint32_t jumpToEnd = _count;
					Emit(PluralOpType::Jump, -1);
					PatchJump(jumpToElse);
					ParseTernary();
					PatchJump(jumpToEnd);
				} else {
					_failed = true;
				}
			}
			_depth--;
		}

		void PatchJump(std::uint32_t index) noexcept
		{
			if (!_failed) {
				_ops[index].Value = _count;
			}
		}

		void ParseOr() noexcept
		{
			ParseAnd();
			while (!_failed) {
				SkipSpaces();
				if (Peek() == '|' && Peek(1) == '|') {
					_s += 2;
					const std::uint32_t jumpToEnd = _count;
					Emit(PluralOpType::OrJump, -1);
					ParseAnd();
					Emit(PluralOpType::ToBool, 0);
					PatchJump(jumpToEnd);
				} else {
					break;
				}
			}
		}

		void ParseAnd() noexcept
		{
			ParseEquality();
			while (!_failed) {
				SkipSpaces();
				if (Peek() == '&' && Peek(1) == '&') {
					_s += 2;
					const std::uint32_t jumpToEnd = _count;
					Emit(PluralOpType::AndJump, -1);
					ParseEquality();
					Emit(PluralOpType::ToBool, 0);
					PatchJump(jumpToEnd);
				} else {
					break;
				}
			}
		}

		void ParseEquality() noexcept
		{
			ParseRelational();
			while (!_failed) {
				SkipSpaces();
				PluralOpType type;
				if (Peek() == '=' && Peek(1) == '=') {
					type = PluralOpType::Equal;
				} else if (Peek() == '!' && Peek(1) == '=') {
					type = PluralOpType::NotEqual;
				} else {
					break;
				}
				_s += 2;
				ParseRelational();
				Emit(type, -1);
			}
		}

		void ParseRelational() noexcept
		{
			ParseAdditive();
			while (!_failed) {
				SkipSpaces();
				PluralOpType type;
				std::size_t length = 1;
				if (Peek() == '<') {
					if (Peek(1) == '=') {
						type = PluralOpType::LessOrEqual;
						length = 2;
					} else {
						type = PluralOpType::Less;
					}
				} else if (Peek() == '>') {
					if (Peek(1) == '=') {
						type = PluralOpType::GreaterOrEqual;
						length = 2;
					} else {
						type = PluralOpType::Greater;
					}
				} else {
					break;
				}
				_s += length;
				ParseAdditive();
				Emit(type, -1);
			}
		}

		void ParseAdditive() noexcept
		{
			ParseMultiplicative();
			while (!_failed) {
				SkipSpaces();
				PluralOpType type;
				if (Peek() == '+') {
					type = PluralOpType::Add;
				} else if (Peek() == '-') {
					type = PluralOpType::Subtract;
				} else {
					break;
				}
				_s++;
				ParseMultiplicative();
				Emit(type, -1);
			}
		}

		void ParseMultiplicative() noexcept
		{
			ParseUnary();
			while (!_failed) {
				SkipSpaces();
				PluralOpType type;
				if (Peek() == '*') {
					type = PluralOpType::Multiply;
				} else if (Peek() == '/') {
					type = PluralOpType::Divide;
				} else if (Peek() == '%') {
					type = PluralOpType::Remainder;
				} else {
					break;
				}
				_s++;
				ParseUnary();
				Emit(type, -1);
			}
		}

		void ParseUnary() noexcept
		{
			if (!Enter()) {
				return;
			}
			SkipSpaces();
			if (Peek() == '!') {
				_s++;
				ParseUnary();
				Emit(PluralOpType::Not, 0);
			} else if (Peek() == '-') {
				_s++;
				ParseUnary();
				Emit(PluralOpType::Negate, 0);
			} else {
				ParsePrimary();
			}
			_depth--;
		}

		void ParsePrimary() noexcept
		{
			const char c = Peek();
			if (c == '(') {
				_s++;
				ParseTernary();
				SkipSpaces();
				if (Peek() == ')') {
					_s++;
				} else {
					_failed = true;
				}
			} else if (c == 'n') {
				_s++;
				Emit(PluralOpType::N, 1);
			} else if (c >= '0' && c <= '9') {
				std::uint64_t value = 0;
				while (_s < _end && *_s >= '0' && *_s <= '9') {
					value = value * 10 + std::uint32_t(*_s - '0');
					if (value > INT32_MAX) {
						_failed = true;
						return;
					}
					_s++;
				}
				Emit(PluralOpType::Constant, 1, std::uint32_t(value));
			} else {
				_failed = true;
			}
		}
	};

	I18n& I18n::Get() noexcept
	{
		static I18n current;
		return current;
	}

	I18n::I18n() noexcept
		: _data(nullptr), _stringCount(0), _hashSize(0), _origTable(nullptr), _transTable(nullptr), _hashTable(nullptr)
	{
	}

	I18n::~I18n() = default;

	bool I18n::LoadFromFile(StringView path, LoadMode mode)
	{
#if defined(__DEATH_I18N_CAN_MAP)
		if (mode == LoadMode::MapIfPossible) {
			if (auto mapped = FileSystem::OpenAsMemoryMapped(path, FileAccess::Read)) {
				const char* data = mapped->data();
				const std::size_t size = mapped->size();
				if (size == 0) {
					return false;
				}
				// A mapping starts on a page boundary, so it's only the byte order that can prevent using it in place
				if DEATH_UNLIKELY(HasSwappedSignature(data, size)) {
					return LoadCopy(data, size, path);
				}
				std::unique_ptr<Storage> storage = std::make_unique<Storage>();
				storage->Mapping = Death::move(*mapped);
				return LoadInPlace(data, size, Death::move(storage), path);
			}
			// Can't be mapped (an Android asset or a special file) or doesn't exist, the stream tells which
		}
#else
		static_cast<void>(mode);
#endif

		std::unique_ptr<Stream> stream = FileSystem::Open(path, FileAccess::Read);
		return LoadFromStream(*stream, path);
	}

	bool I18n::LoadFromStream(Stream& stream, StringView displayPath)
	{
		if (!stream.IsValid()) {
			return false;
		}

		std::int64_t size = stream.GetSize();
		const std::int64_t position = stream.GetPosition();
		if (size > 0 && position > 0) {
			size -= position;
		}
		if (size <= 0) {
			return false;
		}
		if (size < std::int64_t(sizeof(MoFileHeader)) || size > std::int64_t(MaxCatalogSize)) {
			LogCorrupted(displayPath);
			return false;
		}

		std::unique_ptr<char[]> buffer(new char[std::size_t(size)]);
		if (stream.Read(buffer.get(), size) != size) {
			LogCorrupted(displayPath);
			return false;
		}

		return LoadOwned(Death::move(buffer), std::size_t(size), displayPath);
	}

	bool I18n::LoadFromMemory(ArrayView<const void> data)
	{
		if (data.empty()) {
			return false;
		}
		return LoadCopy(data.data(), data.size(), {});
	}

	bool I18n::LoadFromStaticMemory(ArrayView<const void> data)
	{
		if (data.empty()) {
			return false;
		}

		const char* bytes = static_cast<const char*>(data.data());
		if ((reinterpret_cast<std::uintptr_t>(bytes) % 4) != 0 || HasSwappedSignature(bytes, data.size())) {
			return LoadCopy(bytes, data.size(), {});
		}
		return LoadInPlace(bytes, data.size(), nullptr, {});
	}

	void I18n::Unload() noexcept
	{
		I18n empty;
		SwapWith(empty);
	}

	bool I18n::LoadCopy(const void* data, std::size_t size, StringView displayPath)
	{
		if (size < sizeof(MoFileHeader) || size > MaxCatalogSize) {
			LogCorrupted(displayPath);
			return false;
		}

		std::unique_ptr<char[]> buffer(new char[size]);
		std::memcpy(buffer.get(), data, size);
		return LoadOwned(Death::move(buffer), size, displayPath);
	}

	bool I18n::LoadOwned(std::unique_ptr<char[]> buffer, std::size_t size, StringView displayPath)
	{
		if DEATH_UNLIKELY(HasSwappedSignature(buffer.get(), size)) {
			if (!SwapCatalogBytes(buffer.get(), size)) {
				LogCorrupted(displayPath);
				return false;
			}
		}

		const char* data = buffer.get();
		std::unique_ptr<Storage> storage = std::make_unique<Storage>();
		storage->Buffer = Death::move(buffer);
		return LoadInPlace(data, size, Death::move(storage), displayPath);
	}

	bool I18n::LoadInPlace(const char* data, std::size_t size, std::unique_ptr<Storage> storage, StringView displayPath)
	{
		MoFileHeader header;
		if (!ValidateCatalog(data, size, header)) {
			LogCorrupted(displayPath);
			return false;
		}

		// Everything is prepared aside, the current catalog is replaced only by a valid one
		I18n catalog;
		catalog._data = data;
		catalog._stringCount = header.StringCount;
		catalog._origTable = reinterpret_cast<const StringDesc*>(data + header.OrigTableOffset);
		catalog._transTable = reinterpret_cast<const StringDesc*>(data + header.TransTableOffset);
		catalog._hashSize = header.HashTableSize;
		catalog._hashTable = (header.HashTableSize != 0 ? reinterpret_cast<const std::uint32_t*>(data + header.HashTableOffset) : nullptr);
		catalog._storage = Death::move(storage);

		// Plural forms, `n != 1` with 2 forms if the catalog has none or an unsupported one
		StringView pluralForms = catalog.GetHeaderField("Plural-Forms"_s);
		if (!pluralForms.empty() && !catalog._plural.TryParse(pluralForms)) {
			LOGW("Translation \"{}\" has an unsupported plural rule, using n != 1", displayPath);
		}

		SwapWith(catalog);

		if (displayPath.empty()) {
			LOGI("Translation loaded from memory");
		} else {
			LOGI("Translation \"{}\" loaded", displayPath);
		}
		return true;
	}

	void I18n::SwapWith(I18n& other) noexcept
	{
		std::swap(_data, other._data);
		std::swap(_stringCount, other._stringCount);
		std::swap(_hashSize, other._hashSize);
		std::swap(_origTable, other._origTable);
		std::swap(_transTable, other._transTable);
		std::swap(_hashTable, other._hashTable);
		std::swap(_storage, other._storage);
		std::swap(_plural, other._plural);
	}

	std::int32_t I18n::FindString(std::uint32_t hashValue, ArrayView<const StringView> parts, std::size_t keyLength) const noexcept
	{
		if DEATH_LIKELY(_hashTable != nullptr) {
			std::uint32_t idx = hashValue % _hashSize;
			const std::uint32_t incr = 1 + (hashValue % (_hashSize - 2));
			// Every slot at most once, a full or damaged table can't loop forever
			for (std::uint32_t probes = _hashSize; probes != 0; probes--) {
				std::uint32_t nstr = _hashTable[idx];
				if (nstr == 0) {
					return -1;
				}
				nstr--;

				const StringDesc& desc = _origTable[nstr];
				if (EqualsKey(_data + desc.Offset, desc.Length, parts, keyLength)) {
					return std::int32_t(nstr);
				}

				idx = (idx >= _hashSize - incr ? idx - (_hashSize - incr) : idx + incr);
			}
			return -1;
		}

		// Binary search in the table of original strings, which is sorted
		std::uint32_t bottom = 0;
		std::uint32_t top = _stringCount;
		while (bottom < top) {
			const std::uint32_t idx = (bottom + top) / 2;
			const StringDesc& desc = _origTable[idx];
			const std::int32_t result = CompareKey(parts, _data + desc.Offset, desc.Length);
			if (result < 0) {
				top = idx;
			} else if (result > 0) {
				bottom = idx + 1;
			} else {
				return std::int32_t(idx);
			}
		}
		return -1;
	}

	StringView I18n::GetTranslationAt(std::int32_t index) const noexcept
	{
		const StringDesc& desc = _transTable[index];
		const char* translation = _data + desc.Offset;
		// The terminator is in bounds, ValidateCatalog() checked that, but a damaged catalog may not have it there
		if DEATH_UNLIKELY(desc.Length == 0 || translation[desc.Length] != '\0') {
			return {};
		}
		return StringView{translation, desc.Length, StringViewFlags::NullTerminated};
	}

	StringView I18n::LookupTranslation(const char* msgid) const noexcept
	{
		if (_stringCount == 0) {
			return {};
		}

		// Hash and length in one pass
		std::uint32_t hashValue = 0;
		const char* end = msgid;
		while (*end != '\0') {
			hashValue = HashStep(hashValue, *end);
			end++;
		}

		const StringView key{msgid, std::size_t(end - msgid)};
		const std::int32_t index = FindString(hashValue, { &key, 1 }, key.size());
		return (index >= 0 ? GetTranslationAt(index) : StringView{});
	}

	StringView I18n::LookupTranslation(StringView msgid) const noexcept
	{
		if (_stringCount == 0) {
			return {};
		}

		const std::int32_t index = FindString(HashPart(0, msgid), { &msgid, 1 }, msgid.size());
		return (index >= 0 ? GetTranslationAt(index) : StringView{});
	}

	StringView I18n::LookupTranslation(StringView context, StringView msgid) const noexcept
	{
		if (_stringCount == 0) {
			return {};
		}

		// The key is "context\x04msgid", hashed and compared in parts, so nothing has to be joined
		const StringView parts[] = { context, "\x04"_s, msgid };
		std::uint32_t hashValue = HashPart(0, context);
		hashValue = HashStep(hashValue, ContextSeparator);
		hashValue = HashPart(hashValue, msgid);
		const std::int32_t index = FindString(hashValue, parts, context.size() + 1 + msgid.size());
		return (index >= 0 ? GetTranslationAt(index) : StringView{});
	}

	StringView I18n::LookupPlural(std::int32_t n, StringView translation) const noexcept
	{
		if (translation.empty()) {
			return {};
		}

		std::uint32_t index = _plural.Evaluate(n);
		if (index >= _plural.GetFormCount()) {
			return {};
		}

		// The forms are separated by a terminator
		const char* begin = translation.begin();
		const char* end = translation.end();
		while (true) {
			const char* separator = static_cast<const char*>(std::memchr(begin, '\0', std::size_t(end - begin)));
			if (index == 0) {
				if (separator != nullptr) {
					return StringView{begin, std::size_t(separator - begin), StringViewFlags::NullTerminated};
				}
				return StringView{begin, std::size_t(end - begin), translation.flags() & StringViewFlags::NullTerminated};
			}
			if (separator == nullptr) {
				return {};
			}
			begin = separator + 1;
			index--;
		}
	}

	I18n::PluralRule::PluralRule() noexcept
		: _opCount(0), _formCount(2)
	{
	}

	I18n::PluralRule::~PluralRule() = default;

	I18n::PluralRule::PluralRule(PluralRule&& other) noexcept
		: _ops(Death::move(other._ops)), _opCount(other._opCount), _formCount(other._formCount)
	{
		other._opCount = 0;
		other._formCount = 2;
	}

	I18n::PluralRule& I18n::PluralRule::operator=(PluralRule&& other) noexcept
	{
		std::swap(_ops, other._ops);
		std::swap(_opCount, other._opCount);
		std::swap(_formCount, other._formCount);
		return *this;
	}

	bool I18n::PluralRule::TryParse(StringView pluralForms)
	{
		StringView count = FindPluralSetting(pluralForms, "nplurals="_s);
		StringView expression = FindPluralSetting(pluralForms, "plural="_s);
		if (count.empty() || expression.empty()) {
			return false;
		}

		std::uint32_t formCount = 0;
		std::size_t i = 0;
		while (i < count.size() && count[i] >= '0' && count[i] <= '9' && formCount < 1000) {
			formCount = formCount * 10 + std::uint32_t(count[i] - '0');
			i++;
		}
		if (i == 0 || formCount < 1 || formCount >= 1000) {
			return false;
		}

		// The program is compiled here and then kept in its exact size
		PluralOp program[MaxPluralOps];
		std::uint32_t programSize = PluralCompiler(expression, program).Compile();
		if (programSize == 0) {
			return false;
		}

		_ops.reset(new PluralOp[programSize]);
		std::memcpy(_ops.get(), program, programSize * sizeof(PluralOp));
		_opCount = programSize;
		_formCount = formCount;
		return true;
	}

	std::uint32_t I18n::PluralRule::Evaluate(std::int32_t n) const noexcept
	{
		const std::int64_t value = (n < 0 ? -std::int64_t(n) : std::int64_t(n));
		if (_opCount == 0) {
			return (value != 1 ? 1 : 0);
		}

		// Arithmetic wraps around in unsigned, comparisons are signed, a division by zero gives zero. The program
		// was checked by PluralCompiler, so the stack can't overflow or underflow and the jumps go only forward.
		std::int64_t stack[MaxPluralStack];
		std::uint32_t top = 0;

		std::uint32_t i = 0;
		while (i < _opCount) {
			const PluralOp& op = _ops[i++];
			switch (PluralOpType(op.Type)) {
				case PluralOpType::N: stack[top++] = value; break;
				case PluralOpType::Constant: stack[top++] = std::int64_t(op.Value); break;
				case PluralOpType::Not: stack[top - 1] = (stack[top - 1] == 0); break;
				case PluralOpType::Negate: stack[top - 1] = std::int64_t(0 - std::uint64_t(stack[top - 1])); break;
				case PluralOpType::Multiply: top--; stack[top - 1] = std::int64_t(std::uint64_t(stack[top - 1]) * std::uint64_t(stack[top])); break;
				case PluralOpType::Divide: {
					top--;
					const std::int64_t a = stack[top - 1], b = stack[top];
					stack[top - 1] = (b == 0 ? 0 : (b == -1 ? std::int64_t(0 - std::uint64_t(a)) : a / b));
					break;
				}
				case PluralOpType::Remainder: {
					top--;
					const std::int64_t a = stack[top - 1], b = stack[top];
					stack[top - 1] = (b == 0 || b == -1 ? 0 : a % b);
					break;
				}
				case PluralOpType::Add: top--; stack[top - 1] = std::int64_t(std::uint64_t(stack[top - 1]) + std::uint64_t(stack[top])); break;
				case PluralOpType::Subtract: top--; stack[top - 1] = std::int64_t(std::uint64_t(stack[top - 1]) - std::uint64_t(stack[top])); break;
				case PluralOpType::Less: top--; stack[top - 1] = (stack[top - 1] < stack[top]); break;
				case PluralOpType::LessOrEqual: top--; stack[top - 1] = (stack[top - 1] <= stack[top]); break;
				case PluralOpType::Greater: top--; stack[top - 1] = (stack[top - 1] > stack[top]); break;
				case PluralOpType::GreaterOrEqual: top--; stack[top - 1] = (stack[top - 1] >= stack[top]); break;
				case PluralOpType::Equal: top--; stack[top - 1] = (stack[top - 1] == stack[top]); break;
				case PluralOpType::NotEqual: top--; stack[top - 1] = (stack[top - 1] != stack[top]); break;
				case PluralOpType::ToBool: stack[top - 1] = (stack[top - 1] != 0); break;
				case PluralOpType::AndJump: if (stack[top - 1] == 0) { i = op.Value; } else { top--; } break;
				case PluralOpType::OrJump: if (stack[top - 1] != 0) { stack[top - 1] = 1; i = op.Value; } else { top--; } break;
				case PluralOpType::JumpIfZero: top--; if (stack[top] == 0) { i = op.Value; } break;
				case PluralOpType::Jump: i = op.Value; break;
			}
		}

		const std::int64_t index = stack[0];
		return (index < 0 || index > INT32_MAX ? std::uint32_t(INT32_MAX) : std::uint32_t(index));
	}

	StringView I18n::GetHeaderField(StringView name) const noexcept
	{
		const StringView header = LookupTranslation(StringView{});
		const char* line = header.begin();
		const char* end = header.end();
		while (line < end) {
			const char* lineEnd = static_cast<const char*>(std::memchr(line, '\n', std::size_t(end - line)));
			if (lineEnd == nullptr) {
				lineEnd = end;
			}
			const std::size_t lineLength = std::size_t(lineEnd - line);
			if (lineLength > name.size() && line[name.size()] == ':' && std::memcmp(line, name.data(), name.size()) == 0) {
				return StringView{line + name.size() + 1, lineLength - name.size() - 1}.trimmed();
			}
			line = lineEnd + 1;
		}
		return {};
	}

	StringView I18n::GetTranslationDescription() const noexcept
	{
		return GetHeaderField("Language-Team"_s);
	}

	Array<String> I18n::GetPreferredLanguages()
	{
		Array<String> preferred;

#if defined(DEATH_TARGET_ANDROID)
		// The configuration of the application's resources, which follows the per-app language too
		if (AAssetManager* assetManager = AndroidAssetStream::GetAssetManager()) {
			if (AConfiguration* config = AConfiguration_new()) {
				AConfiguration_fromAssetManager(config, assetManager);
				char language[2] = {}, country[2] = {};
				AConfiguration_getLanguage(config, language);
				AConfiguration_getCountry(config, country);
				AConfiguration_delete(config);

				if (language[0] != '\0' && language[1] != '\0') {
					char id[5] = { language[0], language[1], '-', country[0], country[1] };
					// Old codes still reported by some versions of Android
					if (id[0] == 'i' && id[1] == 'w') {
						id[0] = 'h'; id[1] = 'e';
					} else if (id[0] == 'i' && id[1] == 'n') {
						id[1] = 'd';
					} else if (id[0] == 'j' && id[1] == 'i') {
						id[0] = 'y';
					}
					AppendLanguage(preferred, StringView{id, (country[0] != '\0' && country[1] != '\0' ? 5u : 2u)});
				}
			}
		}
#elif defined(DEATH_TARGET_APPLE)
		CFTypeRef preferences = ::CFPreferencesCopyAppValue(CFSTR("AppleLanguages"), kCFPreferencesCurrentApplication);
		if (preferences != nullptr) {
			if (::CFGetTypeID(preferences) == ::CFArrayGetTypeID()) {
				CFArrayRef prefArray = (CFArrayRef)preferences;
				const CFIndex count = ::CFArrayGetCount(prefArray);
				char buffer[256];
				for (CFIndex i = 0; i < count; i++) {
					CFTypeRef element = ::CFArrayGetValueAtIndex(prefArray, i);
					if (element != nullptr && ::CFGetTypeID(element) == ::CFStringGetTypeID() &&
						::CFStringGetCString((CFStringRef)element, buffer, sizeof(buffer), kCFStringEncodingUTF8)) {
						AppendLanguage(preferred, buffer);
					}
				}
			}
			::CFRelease(preferences);
		}
#elif defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_EMSCRIPTEN)
		// The locale of messages in the order of precedence, LANGUAGE is a list of preferences on top of it
		// (a GNU extension), ignored with the "C" locale like gettext does
		const char* locale = GetNonEmptyEnv("LC_ALL");
		if (locale == nullptr) {
			locale = GetNonEmptyEnv("LC_MESSAGES");
			if (locale == nullptr) {
				locale = GetNonEmptyEnv("LANG");
			}
		}
		if (locale == nullptr || IsCLocale(NormalizeLanguageId(locale))) {
			return preferred;
		}

		if (const char* languages = GetNonEmptyEnv("LANGUAGE")) {
			StringView list = languages;
			while (!list.empty()) {
				std::size_t i = 0;
				while (i < list.size() && list[i] != ':') {
					i++;
				}
				AppendLanguage(preferred, list.prefix(i));
				list = (i < list.size() ? list.exceptPrefix(i + 1) : StringView{});
			}
		}
		AppendLanguage(preferred, locale);
#elif defined(DEATH_TARGET_WINDOWS)
		ULONG count = 0;
		ULONG bufferSize = 0;
		if (::GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &bufferSize)) {
			Array<wchar_t> buffer(NoInit, bufferSize);
			if (::GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(), &bufferSize)) {
				const wchar_t* language = buffer.data();
				const wchar_t* end = buffer.data() + bufferSize;
				for (ULONG i = 0; i < count && language < end && *language != L'\0'; i++) {
					const std::size_t length = std::wcslen(language);
					AppendLanguage(preferred, Utf8::FromUtf16(language, std::int32_t(length)));
					language += length + 1;
				}
			}
		}
#endif

		return preferred;
	}

	std::int32_t I18n::FindBestLanguage(ArrayView<const StringView> available)
	{
		const Array<String> preferred = GetPreferredLanguages();
		return FindBestLanguage(preferred, available);
	}

	std::int32_t I18n::FindBestLanguage(ArrayView<const String> preferred, ArrayView<const StringView> available)
	{
		for (const String& language : preferred) {
			const String normalized = NormalizeLanguageId(language);
			StringView id = normalized;
			while (!id.empty()) {
				for (std::size_t i = 0; i < available.size(); i++) {
					if (EqualsLanguageId(id, available[i])) {
						return std::int32_t(i);
					}
				}
				id = ShortenLanguageId(id);
			}
		}
		return -1;
	}

	StringView I18n::GetLanguageName(StringView langId)
	{
		const String normalized = NormalizeLanguageId(langId);
		StringView id = normalized;
		while (!id.empty()) {
			std::size_t bottom = 0;
			std::size_t top = arraySize(KnownLanguages);
			while (bottom < top) {
				const std::size_t index = (bottom + top) / 2;
				const std::int32_t result = CompareLanguageIds(id, KnownLanguages[index].Id);
				if (result < 0) {
					top = index;
				} else if (result > 0) {
					bottom = index + 1;
				} else {
					return KnownLanguages[index].Name;
				}
			}
			id = ShortenLanguageId(id);
		}
		return {};
	}

	StringView I18n::TryRemoveLanguageSpecifiers(StringView langId)
	{
		StringView suffix = langId.findAny("-_.@"_s);
		return (suffix != nullptr ? langId.prefix(suffix.begin()) : langId);
	}
}
