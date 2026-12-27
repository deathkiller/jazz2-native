#include "JsonParser.h"
#include "JsonNumbers.h"
#include "../JsonDocument.h"

namespace Death { namespace Json { namespace Implementation {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	namespace
	{
		constexpr bool HasFlag(JsonReadFlags flags, JsonReadFlags flag)
		{
			return ((flags & flag) == flag);
		}

		// Characters that can follow a number or a literal, a slash of a comment is checked separately
		struct ScalarEndTable {
			bool IsEnd[256];

			constexpr ScalarEndTable()
				: IsEnd()
			{
				for (char c : { ' ', '\t', '\r', '\n', ',', ':', '[', ']', '{', '}' }) {
					IsEnd[std::uint8_t(c)] = true;
				}
			}
		};

		constexpr ScalarEndTable EndOfScalar;

		constexpr std::uint32_t MaxInlineDigits = 17;	// Any number of this length fits into 60 bits

		// Estimated number of items that is allocated without any doubt
#if defined(DEATH_TARGET_CONSTRAINED_MEMORY)
		constexpr std::size_t UnlimitedItems = 32768;
#else
		constexpr std::size_t UnlimitedItems = 2097152;
#endif

		// If nothing is known about what follows the number, each character has to be compared with the end of the text first
		template<bool Bounded> DEATH_ALWAYS_INLINE char PeekChar(const char* p, const char* end)
		{
			return (Bounded && p == end ? ' ' : *p);
		}

		template<bool Bounded> DEATH_ALWAYS_INLINE std::uint32_t PeekDigit(const char* p, const char* end)
		{
			return std::uint32_t(std::uint8_t(PeekChar<Bounded>(p, end))) - '0';
		}

		template<bool Bounded> DEATH_ALWAYS_INLINE JsonScalar ParseNumber(const char* begin, const char* end, std::uint32_t offset)
		{
			const char* p = begin;
			bool isNegative = (*p == '-');
			p += (isNegative ? 1 : 0);

			const char* firstDigit = p;
			std::uint32_t digit = PeekDigit<Bounded>(p, end);
			if DEATH_UNLIKELY(digit > 9) {
				return { 0, p, JsonErrorCode::InvalidNumber };
			}
			std::uint64_t value = digit;
			p++;
			if (digit == 0) {
				if DEATH_UNLIKELY(PeekDigit<Bounded>(p, end) <= 9) {
					return { 0, p, JsonErrorCode::InvalidNumber };
				}
			} else {
				while ((digit = PeekDigit<Bounded>(p, end)) <= 9) {
					value = value * 10 + digit;
					p++;
				}
			}

			char next = PeekChar<Bounded>(p, end);
			if (next != '.' && next != 'e' && next != 'E') {
				std::size_t count = std::size_t(p - firstDigit);
				if DEATH_LIKELY(count <= MaxInlineDigits && !(isNegative && value == 0)) {
					return { MakeJsonInteger(isNegative ? -std::int64_t(value) : std::int64_t(value)), p, JsonErrorCode::None };
				}
				if DEATH_UNLIKELY(std::size_t(p - begin) > JsonLengthMask) {
					return { 0, p, JsonErrorCode::TooLarge };
				}
				bool fits = (count <= 20 && ParseInteger(begin, p, isNegative, value));
				return { MakeJsonItem(fits ? JsonTag::IntegerText : JsonTag::NumberText, offset, std::uint32_t(p - begin)), p, JsonErrorCode::None };
			}

			if (next == '.') {
				p++;
				if DEATH_UNLIKELY(PeekDigit<Bounded>(p, end) > 9) {
					return { 0, p, JsonErrorCode::InvalidNumber };
				}
				do {
					p++;
				} while (PeekDigit<Bounded>(p, end) <= 9);
				next = PeekChar<Bounded>(p, end);
			}
			if (next == 'e' || next == 'E') {
				p++;
				next = PeekChar<Bounded>(p, end);
				if (next == '+' || next == '-') {
					p++;
				}
				if DEATH_UNLIKELY(PeekDigit<Bounded>(p, end) > 9) {
					return { 0, p, JsonErrorCode::InvalidNumber };
				}
				do {
					p++;
				} while (PeekDigit<Bounded>(p, end) <= 9);
			}
			if DEATH_UNLIKELY(std::size_t(p - begin) > JsonLengthMask) {
				return { 0, p, JsonErrorCode::TooLarge };
			}
			return { MakeJsonItem(JsonTag::NumberText, offset, std::uint32_t(p - begin)), p, JsonErrorCode::None };
		}

		template<bool Bounded> DEATH_ALWAYS_INLINE JsonScalar ParseScalarBounded(const char* begin, const char* end, std::uint32_t offset, bool withComments)
		{
			JsonScalar scalar;
			switch (*begin) {
				case '-':
				case '0': case '1': case '2': case '3': case '4':
				case '5': case '6': case '7': case '8': case '9':
					scalar = ParseNumber<Bounded>(begin, end, offset);
					if DEATH_UNLIKELY(scalar.Code != JsonErrorCode::None) {
						return scalar;
					}
					break;
				case 't':
					if DEATH_UNLIKELY(end - begin < 4 || std::memcmp(begin, "true", 4) != 0) {
						return { 0, begin, JsonErrorCode::ValueExpected };
					}
					scalar = { std::uint64_t(JsonTag::True) << 60, begin + 4, JsonErrorCode::None };
					break;
				case 'f':
					if DEATH_UNLIKELY(end - begin < 5 || std::memcmp(begin + 1, "alse", 4) != 0) {
						return { 0, begin, JsonErrorCode::ValueExpected };
					}
					scalar = { std::uint64_t(JsonTag::False) << 60, begin + 5, JsonErrorCode::None };
					break;
				case 'n':
					if DEATH_UNLIKELY(end - begin < 4 || std::memcmp(begin, "null", 4) != 0) {
						return { 0, begin, JsonErrorCode::ValueExpected };
					}
					scalar = { std::uint64_t(JsonTag::Null) << 60, begin + 4, JsonErrorCode::None };
					break;
				default:
					return { 0, begin, JsonErrorCode::ValueExpected };
			}

			char next = PeekChar<Bounded>(scalar.End, end);
			if DEATH_UNLIKELY(!EndOfScalar.IsEnd[std::uint8_t(next)] && !(next == '/' && withComments)) {
				bool isNumber = (GetJsonTag(scalar.Item) >= JsonTag::Integer);
				return { 0, (isNumber ? scalar.End : begin), (isNumber ? JsonErrorCode::InvalidNumber : JsonErrorCode::ValueExpected) };
			}
			return scalar;
		}

		bool ParseHex(const char* p, std::uint32_t& result)
		{
			result = 0;
			for (std::int32_t i = 0; i < 4; i++) {
				std::uint32_t c = std::uint8_t(p[i]);
				if (c - '0' <= 9) {
					result = (result << 4) | (c - '0');
				} else if ((c | 0x20) - 'a' <= 5) {
					result = (result << 4) | ((c | 0x20) - 'a' + 10);
				} else {
					return false;
				}
			}
			return true;
		}

		std::size_t WriteUtf8(char* output, std::uint32_t c)
		{
			if (c < 0x80) {
				output[0] = char(c);
				return 1;
			}
			if (c < 0x800) {
				output[0] = char(0xC0 | (c >> 6));
				output[1] = char(0x80 | (c & 0x3F));
				return 2;
			}
			if (c < 0x10000) {
				output[0] = char(0xE0 | (c >> 12));
				output[1] = char(0x80 | ((c >> 6) & 0x3F));
				output[2] = char(0x80 | (c & 0x3F));
				return 3;
			}
			output[0] = char(0xF0 | (c >> 18));
			output[1] = char(0x80 | ((c >> 12) & 0x3F));
			output[2] = char(0x80 | ((c >> 6) & 0x3F));
			output[3] = char(0x80 | (c & 0x3F));
			return 4;
		}

		constexpr std::size_t CopyPadding = 16;

		// Parts between escape sequences are mostly short, so they are copied by whole 16 bytes if there is a space for it
		DEATH_ALWAYS_INLINE void CopyPart(char* destination, const char* source, std::size_t length, std::size_t available)
		{
			if DEATH_LIKELY(length + CopyPadding <= available) {
				std::size_t i = 0;
				do {
					std::memcpy(destination + i, source + i, CopyPadding);
					i += CopyPadding;
				} while (i < length);
			} else if (length != 0) {
				std::memcpy(destination, source, length);
			}
		}
	}

	JsonScalar JsonParser::ParseScalar(const char* text, std::size_t size, std::size_t tailStart, std::size_t position, std::size_t origin, bool withComments) noexcept
	{
		std::uint32_t offset = std::uint32_t(position - origin);
		return (position < tailStart
			? ParseScalarBounded<false>(text + position, text + size, offset, withComments)
			: ParseScalarBounded<true>(text + position, text + size, offset, withComments));
	}

	JsonErrorCode JsonParser::DecodeString(JsonScanner& scanner, std::size_t& start, std::size_t& position, std::size_t& origin,
		JsonBuffer<char>& output, std::size_t& outputSize, std::size_t& errorPosition)
	{
		bool allowInvalid = HasFlag(scanner.GetFlags(), JsonReadFlags::AllowInvalidUtf8);
		std::size_t part = start;
		std::size_t size = outputSize;

		while (true) {
			std::size_t backslash = position;
			std::size_t dropped;
			bool hasNext = scanner.Next(position, origin, dropped);
			start -= dropped;
			part -= dropped;
			backslash -= dropped;
			origin -= dropped;
			if (!hasNext) {
				errorPosition = scanner.GetSize();
				return JsonErrorCode::UnexpectedEnd;
			}

			// The next token is already known, so at least the character after the backslash has to be there
			const char* text = scanner.GetText();
			std::size_t length = backslash - part;
			if (!output.Reserve(size + length + CopyPadding + 4)) {
				errorPosition = backslash;
				return JsonErrorCode::OutOfMemory;
			}
			CopyPart(output.data() + size, text + part, length, scanner.GetSize() - part);
			size += length;
			part = backslash + 2;

			char decoded;
			switch (text[backslash + 1]) {
				case '"': decoded = '"'; break;
				case '\\': decoded = '\\'; break;
				case '/': decoded = '/'; break;
				case 'b': decoded = '\b'; break;
				case 'f': decoded = '\f'; break;
				case 'n': decoded = '\n'; break;
				case 'r': decoded = '\r'; break;
				case 't': decoded = '\t'; break;
				case 'u': {
					std::uint32_t c;
					if (position < backslash + 6 || !ParseHex(text + backslash + 2, c)) {
						errorPosition = backslash;
						return JsonErrorCode::InvalidEscape;
					}
					part = backslash + 6;
					if DEATH_UNLIKELY(c >= 0xD800 && c < 0xE000) {
						std::uint32_t low;
						if (c < 0xDC00 && position == part && text[position] == '\\' && scanner.GetSize() - position >= 6 &&
							text[position + 1] == 'u' && ParseHex(text + position + 2, low) && low >= 0xDC00 && low < 0xE000) {
							c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
							// The second half was used as well
							hasNext = scanner.Next(position, origin, dropped);
							start -= dropped;
							part = part + 6 - dropped;
							origin -= dropped;
							if (!hasNext) {
								errorPosition = scanner.GetSize();
								return JsonErrorCode::UnexpectedEnd;
							}
							text = scanner.GetText();
							if (position < part) {
								errorPosition = position;
								return JsonErrorCode::InvalidEscape;
							}
						} else if (allowInvalid) {
							c = 0xFFFD;
						} else {
							errorPosition = backslash;
							return JsonErrorCode::InvalidEscape;
						}
					}
					size += WriteUtf8(output.data() + size, c);
					goto nextPart;
				}
				default:
					errorPosition = backslash;
					return JsonErrorCode::InvalidEscape;
			}
			output.data()[size++] = decoded;

		nextPart:
			if (text[position] == '"') {
				length = position - part;
				if (!output.Reserve(size + length + CopyPadding)) {
					errorPosition = position;
					return JsonErrorCode::OutOfMemory;
				}
				CopyPart(output.data() + size, text + part, length, scanner.GetSize() - part);
				outputSize = size + length;
				return JsonErrorCode::None;
			}
		}
	}

	JsonError JsonParser::MakeError(JsonScanner& scanner, JsonErrorCode code, std::size_t begin, std::size_t position)
	{
		if (scanner.GetErrorCode() != JsonErrorCode::None) {
			// The scanner failed, so everything before it was correct
			code = scanner.GetErrorCode();
			position = scanner.GetErrorPosition();
		} else if (scanner.HasInvalidBetween(begin, position + 1)) {
			code = scanner.GetInvalidCode();
			position = scanner.GetInvalidPosition();
			if (code == JsonErrorCode::ControlCharacter && scanner.IsLines() && scanner.GetText()[position] == '\n') {
				code = JsonErrorCode::UnexpectedEnd;
			}
		} else if (position < scanner.GetSize() && scanner.GetText()[position] == '\n') {
			// A line break is a token only in JSON Lines
			code = JsonErrorCode::UnexpectedEnd;
		}
		return scanner.MakeError(code, position);
	}

	// Everything that has to be shared with the parts of the parser that are used only occasionally. The main loop keeps it in local
	// variables, because it would have to be read from memory again for each token otherwise.
	struct JsonParser::Context
	{
		JsonScanner& Scanner;
		JsonDocument& Document;
		const char* Text;
		const char* TextEnd;
		const std::uint32_t* Cursor;
		const std::uint32_t* Limit;
		std::uint64_t* Items;
		std::size_t Size;				// Number of items
		std::size_t TailStart;
		std::size_t Origin;				// Beginning of the value, all offsets are relative to it
		std::size_t Start;				// Beginning of the current string
		std::size_t Position;
		std::size_t ErrorPosition;
		JsonErrorCode ErrorCode;
		bool KeepPositions;
		bool IsWholeText;

		Context(JsonScanner& scanner, JsonDocument& document, std::size_t position, bool keepPositions, bool isWholeText)
			: Scanner(scanner), Document(document), Items(nullptr), Size(0), Origin(position), Start(position), Position(position),
				ErrorPosition(position), ErrorCode(JsonErrorCode::None), KeepPositions(keepPositions), IsWholeText(isWholeText)
		{
			Update();
		}

		void Update()
		{
			Text = Scanner.GetText();
			TextEnd = Text + Scanner.GetSize();
			TailStart = Scanner.GetTailStart();
			Cursor = Scanner.GetCursor();
			Limit = Scanner.GetLimit();
		}

		bool Fail(JsonErrorCode code, std::size_t position)
		{
			ErrorCode = code;
			ErrorPosition = position;
			return false;
		}

		// Makes space for everything what can be created from the tokens that are already known, so it doesn't have to be checked for each of them
		bool ReserveItems()
		{
			std::size_t required = Size + std::size_t(Limit - Cursor) + 2;
			if (required > Document._items.capacity()) {
				std::size_t capacity = required;
				std::size_t processed = Position - Origin;
				if (Size > 0 && processed > 0 && IsWholeText) {
					// The rest of the text is most likely similar
					double estimate = double(Size) / double(processed) * double(Scanner.GetSize() - Origin) * 1.05;
					// It doesn't have to be, so a lot of memory is allocated only step by step
					double limit = double(required > UnlimitedItems / 8 ? required * 8 : UnlimitedItems);
					estimate = (estimate < limit ? estimate : limit);
					capacity = (estimate > double(required) ? std::size_t(estimate) : required);
				} else if (Size > 0) {
					capacity = required + Size / 2;
				}
				if (!Document._items.Resize(capacity) && !Document._items.Resize(required)) {
					return Fail(JsonErrorCode::OutOfMemory, Position);
				}
			}
			Items = Document._items.data();
			if (KeepPositions && !Document._ranges.Reserve(Document._items.capacity())) {
				return Fail(JsonErrorCode::OutOfMemory, Position);
			}
			return true;
		}

		// Continues with the next part of the text
		DEATH_NEVER_INLINE bool Refill()
		{
			std::size_t dropped;
			Scanner.SetCursor(Cursor);
			bool hasMore = Scanner.Fill(Origin, dropped);
			Origin -= dropped;
			Start -= dropped;
			Position -= dropped;
			if (!hasMore) {
				return Fail(JsonErrorCode::UnexpectedEnd, Scanner.GetSize());
			}
			Update();
			return ReserveItems();
		}

		// Adds a string with escape sequences
		DEATH_NEVER_INLINE bool DecodeCurrentString()
		{
			Scanner.SetCursor(Cursor);
			std::size_t outputStart = Document._decodedSize;
			ErrorCode = DecodeString(Scanner, Start, Position, Origin, Document._decoded, Document._decodedSize, ErrorPosition);
			if (ErrorCode != JsonErrorCode::None) {
				return false;
			}
			Update();
			std::size_t length = Document._decodedSize - outputStart;
			if (length > JsonLengthMask || Document._decodedSize > UINT32_MAX) {
				return Fail(JsonErrorCode::TooLarge, Start);
			}
			// The next part of the text could be processed, `Limit` can be the same even then
			if (!ReserveItems()) {
				return false;
			}
			Items[Size] = MakeJsonItem(JsonTag::DecodedString, std::uint32_t(outputStart), std::uint32_t(length));
			return true;
		}
	};

	template<bool KeepPositions>
	bool JsonParser::ParseValueImplementation(JsonScanner& scanner, JsonDocument& document, std::size_t& currentPosition, bool isWholeText)
	{
		const bool withComments = HasFlag(scanner.GetFlags(), JsonReadFlags::AllowComments);
		const bool withTrailingCommas = HasFlag(scanner.GetFlags(), JsonReadFlags::AllowTrailingCommas);

		Context context{scanner, document, currentPosition, KeepPositions, isWholeText};
		std::size_t position = currentPosition;
		const char* text = context.Text;
		const std::uint32_t* cursor = context.Cursor;
		const std::uint32_t* limit = context.Limit;
		std::size_t origin = context.Origin;
		std::uint64_t* items = nullptr;
		std::size_t size = 0;
		std::uint32_t container = 0;		// Index of the current array or object. Until it's closed, it contains index of its parent.
		std::uint32_t count = 0;			// Number of items in the current array or object
		std::int32_t depth = 0;
		char c = text[position];

#define __DEATH_JSON_SAVE()																		\
		do {																					\
			context.Cursor = cursor;															\
			context.Size = size;																\
			context.Position = position;														\
		} while (false)
#define __DEATH_JSON_LOAD()																		\
		do {																					\
			text = context.Text;																\
			cursor = context.Cursor;															\
			limit = context.Limit;																\
			origin = context.Origin;															\
			items = context.Items;																\
			position = context.Position;														\
		} while (false)
#define __DEATH_JSON_NEXT_TOKEN()																\
		do {																					\
			if DEATH_UNLIKELY(cursor == limit) {												\
				__DEATH_JSON_SAVE();															\
				if (!context.Refill()) goto failed;												\
				__DEATH_JSON_LOAD();															\
			}																					\
			position = *cursor++;																\
			c = text[position];																	\
		} while (false)
#define __DEATH_JSON_FAIL(code)																	\
		do {																					\
			context.Fail(code, position);														\
			__DEATH_JSON_SAVE();																\
			goto failed;																		\
		} while (false)
		// The position is at the opening quote, and it will be at the closing one then
#define __DEATH_JSON_ADD_STRING()																\
		do {																					\
			std::size_t start = position + 1 - origin;											\
			if DEATH_UNLIKELY(cursor == limit) {												\
				context.Start = position + 1;													\
			}																					\
			__DEATH_JSON_NEXT_TOKEN();															\
			if DEATH_LIKELY(c == '"') {															\
				std::size_t length = position - origin - start;									\
				if DEATH_UNLIKELY(length > JsonLengthMask) {									\
					__DEATH_JSON_FAIL(JsonErrorCode::TooLarge);									\
				}																				\
				items[size] = MakeJsonItem(JsonTag::SourceString, std::uint32_t(start), std::uint32_t(length));	\
			} else {																			\
				context.Start = start + origin;													\
				__DEATH_JSON_SAVE();															\
				if (!context.DecodeCurrentString()) goto failed;								\
				__DEATH_JSON_LOAD();															\
			}																					\
			if (KeepPositions) {																\
				document._ranges.data()[size] = { std::uint32_t(start - 1), std::uint32_t(position - origin + 1) };	\
			}																					\
			size++;																				\
		} while (false)
#define __DEATH_JSON_ADD_SCALAR()																\
		do {																					\
			JsonScalar scalar = (position < context.TailStart									\
				? ParseScalarBounded<false>(text + position, context.TextEnd, std::uint32_t(position - origin), withComments)	\
				: ParseScalarBounded<true>(text + position, context.TextEnd, std::uint32_t(position - origin), withComments));	\
			if DEATH_UNLIKELY(scalar.Code != JsonErrorCode::None) {								\
				position = std::size_t(scalar.End - text);										\
				__DEATH_JSON_FAIL(scalar.Code);													\
			}																					\
			items[size] = scalar.Item;															\
			if (KeepPositions) {																\
				document._ranges.data()[size] = { std::uint32_t(position - origin), std::uint32_t(scalar.End - text - origin) };	\
			}																					\
			size++;																				\
		} while (false)

		document._decodedSize = 0;
		if (!context.ReserveItems()) {
			goto failed;
		}
		items = context.Items;

		switch (c) {
			case '{': goto beginObject;
			case '[': goto beginArray;
			case '"': __DEATH_JSON_ADD_STRING(); goto finished;
			default: __DEATH_JSON_ADD_SCALAR(); goto finished;
		}

	beginObject:
		if DEATH_UNLIKELY(++depth > MaxJsonDepth) {
			__DEATH_JSON_FAIL(JsonErrorCode::TooDeep);
		}
		if (depth > 1) {
			items[container] |= (count < JsonLengthMask ? count : JsonLengthMask);
		}
		if (KeepPositions) {
			document._ranges.data()[size].Begin = std::uint32_t(position - origin);
		}
		items[size] = MakeJsonItem(JsonTag::Object, container, 0);
		container = std::uint32_t(size++);
		count = 0;
		__DEATH_JSON_NEXT_TOKEN();
		if (c == '}') {
			goto endContainer;
		}

	nextMember:
		if DEATH_UNLIKELY(c != '"') {
			__DEATH_JSON_FAIL(JsonErrorCode::NameExpected);
		}
		__DEATH_JSON_ADD_STRING();
		__DEATH_JSON_NEXT_TOKEN();
		if DEATH_UNLIKELY(c != ':') {
			__DEATH_JSON_FAIL(JsonErrorCode::ColonExpected);
		}
		__DEATH_JSON_NEXT_TOKEN();
		switch (c) {
			case '"': __DEATH_JSON_ADD_STRING(); break;
			case '{': goto beginObject;
			case '[': goto beginArray;
			default: __DEATH_JSON_ADD_SCALAR(); break;
		}

	continueObject:
		count++;
		__DEATH_JSON_NEXT_TOKEN();
		if DEATH_LIKELY(c == ',') {
			__DEATH_JSON_NEXT_TOKEN();
			if DEATH_UNLIKELY(c == '}' && withTrailingCommas) {
				goto endContainer;
			}
			goto nextMember;
		}
		if DEATH_LIKELY(c == '}') {
			goto endContainer;
		}
		__DEATH_JSON_FAIL(JsonErrorCode::CommaExpected);

	beginArray:
		if DEATH_UNLIKELY(++depth > MaxJsonDepth) {
			__DEATH_JSON_FAIL(JsonErrorCode::TooDeep);
		}
		if (depth > 1) {
			items[container] |= (count < JsonLengthMask ? count : JsonLengthMask);
		}
		if (KeepPositions) {
			document._ranges.data()[size].Begin = std::uint32_t(position - origin);
		}
		items[size] = MakeJsonItem(JsonTag::Array, container, 0);
		container = std::uint32_t(size++);
		count = 0;
		__DEATH_JSON_NEXT_TOKEN();
		if (c == ']') {
			goto endContainer;
		}

	nextElement:
		if (cursor != limit && std::uint8_t(c - '-') <= '9' - '-') {
			// Numbers in an array are mostly alike, so this is worth trying only here
			std::int64_t value;
			if (TryParseShortInteger(text, position, *cursor, value)) {
				items[size] = MakeJsonInteger(value);
				if (KeepPositions) {
					document._ranges.data()[size] = { std::uint32_t(position - origin), std::uint32_t(*cursor - origin) };
				}
				size++;
				goto continueArray;
			}
		}
		switch (c) {
			case '"': __DEATH_JSON_ADD_STRING(); break;
			case '{': goto beginObject;
			case '[': goto beginArray;
			default: __DEATH_JSON_ADD_SCALAR(); break;
		}

	continueArray:
		count++;
		__DEATH_JSON_NEXT_TOKEN();
		if DEATH_LIKELY(c == ',') {
			__DEATH_JSON_NEXT_TOKEN();
			if DEATH_UNLIKELY(c == ']' && withTrailingCommas) {
				goto endContainer;
			}
			goto nextElement;
		}
		if DEATH_LIKELY(c == ']') {
			goto endContainer;
		}
		__DEATH_JSON_FAIL(JsonErrorCode::CommaExpected);

	endContainer:
		{
			std::uint64_t item = items[container];
			std::uint32_t parent = GetJsonOffset(item);
			items[container] = MakeJsonItem(GetJsonTag(item), std::uint32_t(size), (count < JsonLengthMask ? count : JsonLengthMask));
			if (KeepPositions) {
				document._ranges.data()[container].End = std::uint32_t(position - origin + 1);
			}
			if (--depth == 0) {
				goto finished;
			}
			container = parent;
			item = items[container];
			count = GetJsonLength(item);
			items[container] = item & ~std::uint64_t(JsonLengthMask);
			if (GetJsonTag(item) == JsonTag::Object) {
				goto continueObject;
			}
			goto continueArray;
		}

	finished:
		scanner.SetCursor(cursor);
		if DEATH_UNLIKELY(scanner.HasInvalidBetween(origin, position)) {
			__DEATH_JSON_FAIL(JsonErrorCode::None);
		}
		document._text = text + origin;
		document._textOffset = scanner.GetBase() + origin;
		document._size = size;
		document._hasRanges = KeepPositions;
		document._error = {};
		currentPosition = position;
		{
			// Only a scalar can end somewhere else than at the last token
			JsonTag tag = GetJsonTag(items[0]);
			document._textSize = position + 1 - origin;
			if (tag < JsonTag::SourceString) {
				document._textSize = std::size_t(ParseScalar(text, scanner.GetSize(), context.TailStart, position, origin, withComments).End - document._text);
			}
		}
		return true;

	failed:
		scanner.SetCursor(context.Cursor);
		{
			// The text can be released with the document, so the error has to be created first
			JsonError error = MakeError(scanner, context.ErrorCode, context.Origin, context.ErrorPosition);
			document.Clear();
			document._error = error;
		}
		return false;

#undef __DEATH_JSON_SAVE
#undef __DEATH_JSON_LOAD
#undef __DEATH_JSON_NEXT_TOKEN
#undef __DEATH_JSON_FAIL
#undef __DEATH_JSON_ADD_STRING
#undef __DEATH_JSON_ADD_SCALAR
	}

	bool JsonParser::ParseValue(JsonScanner& scanner, JsonDocument& document, std::size_t& position, bool isWholeText)
	{
		return (HasFlag(scanner.GetFlags(), JsonReadFlags::KeepPositions)
			? ParseValueImplementation<true>(scanner, document, position, isWholeText)
			: ParseValueImplementation<false>(scanner, document, position, isWholeText));
	}

}}}
