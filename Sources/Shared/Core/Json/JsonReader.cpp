#include "JsonReader.h"
#include "Implementation/JsonNumbers.h"
#include "Implementation/JsonParser.h"

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	using namespace Containers;
	using namespace Implementation;

	namespace
	{
		template<class T, typename std::enable_if<std::is_integral<T>::value, int>::type = 0>
		DEATH_ALWAYS_INLINE bool TryParseShortNumber(const char* text, std::size_t begin, std::size_t end, T& value)
		{
			std::int64_t number;
			if (!TryParseShortInteger(text, begin, end, number) || (!std::is_signed<T>::value && number < 0)) {
				return false;
			}
			value = T(number);
			return true;
		}

		template<class T, typename std::enable_if<!std::is_integral<T>::value, int>::type = 0>
		DEATH_ALWAYS_INLINE bool TryParseShortNumber(const char* text, std::size_t begin, std::size_t end, T& value)
		{
			double number;
			if (!TryParseShortDouble(text + begin, text + end, number)) {
				return false;
			}
			value = T(number);
			return true;
		}
	}

	bool JsonReader::ScalarView::ReadBool(bool& value) const noexcept
	{
		JsonTag tag = GetJsonTag(_item);
		if (tag != JsonTag::True && tag != JsonTag::False) {
			return false;
		}
		value = (tag == JsonTag::True);
		return true;
	}

	bool JsonReader::ScalarView::ReadString(StringView& value) const noexcept
	{
		if (GetJsonTag(_item) != JsonTag::SourceString) {
			return false;
		}
		value = _string;
		return true;
	}

	JsonReader::JsonReader(StringView text, JsonReadFlags flags)
		: _scanner(flags, false), _position(0), _hasStarted(false), _hasValue(false)
	{
		_scanner.Open(text.data(), text.size());
	}

	JsonReader::JsonReader(IO::Stream& stream, JsonReadFlags flags)
		: _scanner(flags, false), _position(0), _hasStarted(false), _hasValue(false)
	{
		_scanner.Open(stream);
	}

	JsonReader::~JsonReader() = default;

	bool JsonReader::Fail(JsonErrorCode code, std::size_t begin, std::size_t position)
	{
		_error = JsonParser::MakeError(_scanner, code, begin, position);
		_hasValue = false;
		return false;
	}

	DEATH_ALWAYS_INLINE bool JsonReader::Next(std::size_t keepFrom, std::size_t& dropped)
	{
		if DEATH_UNLIKELY(!_scanner.Next(_position, keepFrom, dropped)) {
			return Fail(JsonErrorCode::UnexpectedEnd, _scanner.GetSize());
		}
		return true;
	}

	bool JsonReader::StartFirst() noexcept
	{
		if (_hasStarted) {
			return false;
		}
		_hasStarted = true;
		std::size_t dropped;
		if (!_scanner.Next(_position, 0, dropped)) {
			return Fail(JsonErrorCode::Empty, _scanner.GetSize());
		}
		_hasValue = true;
		return true;
	}

	JsonType JsonReader::GetType() noexcept
	{
		if (!Start()) {
			return JsonType::Null;
		}
		switch (GetToken()) {
			case '{': return JsonType::Object;
			case '[': return JsonType::Array;
			case '"': return JsonType::String;
			case 't':
			case 'f': return JsonType::Bool;
			case 'n': return JsonType::Null;
			default: return JsonType::Number;
		}
	}

	bool JsonReader::Begin(bool isObject)
	{
		if DEATH_UNLIKELY(_levels.size() >= std::size_t(MaxJsonDepth)) {
			return Fail(JsonErrorCode::TooDeep, _position);
		}
		_levels.push_back(Level{isObject, false});
		_hasValue = false;
		return true;
	}

	DEATH_ALWAYS_INLINE bool JsonReader::NextItem(char closingBracket)
	{
		if (HasFailed() || (_hasValue && !Skip())) {
			return false;
		}

		std::size_t dropped;
		if (!Next(_position, dropped)) {
			return false;
		}
		Level& level = _levels.back();
		char token = GetToken();
		if (level.HasItems && token == ',') {
			if (!Next(_position, dropped)) {
				return false;
			}
			token = GetToken();
			if (token != closingBracket || (_scanner.GetFlags() & JsonReadFlags::AllowTrailingCommas) != JsonReadFlags::AllowTrailingCommas) {
				return true;
			}
		} else if (token != closingBracket) {
			if (level.HasItems) {
				return Fail(JsonErrorCode::CommaExpected, _position);
			}
			level.HasItems = true;
			return true;
		}
		_levels.pop_back();
		return false;
	}

	// Reads a string whose opening quote is the current token. The result is either in the text or in the buffer with decoded strings.
	DEATH_ALWAYS_INLINE bool JsonReader::ReadText(StringView& value, std::size_t& keepFrom)
	{
		std::size_t begin = _position, dropped;
		bool hasNext = _scanner.Next(_position, begin, dropped);
		begin -= dropped;
		if DEATH_UNLIKELY(!hasNext) {
			return Fail(JsonErrorCode::UnexpectedEnd, begin, _scanner.GetSize());
		}
		std::size_t start = begin + 1;
		if DEATH_LIKELY(GetToken() == '"') {
			value = StringView{_scanner.GetText() + start, _position - start};
			keepFrom = start;
		} else {
			std::size_t size = 0, errorPosition;
			JsonErrorCode code = JsonParser::DecodeString(_scanner, start, _position, begin, _decoded, size, errorPosition);
			if (code != JsonErrorCode::None) {
				return Fail(code, begin, errorPosition);
			}
			value = StringView{_decoded.data(), size};
			keepFrom = _position;
		}
		if DEATH_UNLIKELY(_scanner.HasInvalidBetween(begin, _position)) {
			return Fail(_scanner.GetInvalidCode(), begin, _position);
		}
		return true;
	}

	bool JsonReader::NextElement()
	{
		if (_levels.empty() || _levels.back().IsObject || !NextItem(']')) {
			return false;
		}
		_hasValue = true;
		return true;
	}

	bool JsonReader::NextMember(StringView& name)
	{
		if (_levels.empty() || !_levels.back().IsObject || !NextItem('}')) {
			return false;
		}
		if DEATH_UNLIKELY(GetToken() != '"') {
			return Fail(JsonErrorCode::NameExpected, _position);
		}

		std::size_t keepFrom;
		StringView value;
		if (!ReadText(value, keepFrom)) {
			return false;
		}
		// The text can be moved in memory while the rest is being read
		bool isInText = (value.data() == _scanner.GetText() + keepFrom);
		std::size_t dropped;
		if (!Next(keepFrom, dropped)) {
			return false;
		}
		keepFrom -= dropped;
		if DEATH_UNLIKELY(GetToken() != ':') {
			return Fail(JsonErrorCode::ColonExpected, _position);
		}
		if (!Next(keepFrom, dropped)) {
			return false;
		}
		keepFrom -= dropped;
		name = (isInText ? StringView{_scanner.GetText() + keepFrom, value.size()} : value);
		_hasValue = true;
		return true;
	}

	bool JsonReader::Leave()
	{
		if (HasFailed() || _levels.empty()) {
			return false;
		}
		if (_levels.back().IsObject) {
			StringView name;
			while (NextMember(name)) {
				if (!Skip()) {
					return false;
				}
			}
		} else {
			while (NextElement()) {
				if (!Skip()) {
					return false;
				}
			}
		}
		return !HasFailed();
	}

	bool JsonReader::PeekScalar(ScalarView& scalar, bool isInteger)
	{
		char token = GetToken();
		if (token == '{' || token == '[') {
			return false;
		}
		if (token == '"') {
			// The string is always taken here, there's no other type it could be read as
			scalar._item = std::uint64_t(JsonTag::SourceString) << 60;
			std::size_t keepFrom;
			return ReadText(scalar._string, keepFrom);
		}

		std::int64_t number;
		if (isInteger && _scanner.GetCursor() != _scanner.GetLimit() &&
			TryParseShortInteger(_scanner.GetText(), _position, *_scanner.GetCursor(), number)) {
			scalar._item = MakeJsonInteger(number);
			scalar._text = _scanner.GetText() + _position;
			return true;
		}
		JsonScalar result = JsonParser::ParseScalar(_scanner.GetText(), _scanner.GetSize(), _scanner.GetTailStart(), _position, _position,
			(_scanner.GetFlags() & JsonReadFlags::AllowComments) == JsonReadFlags::AllowComments);
		if DEATH_UNLIKELY(result.Code != JsonErrorCode::None) {
			return Fail(result.Code, std::size_t(result.End - _scanner.GetText()));
		}
		scalar._item = result.Item;
		scalar._text = _scanner.GetText() + _position;
		return true;
	}

	template<class T> bool JsonReader::ReadArray(SmallVectorImpl<T>& output, typename std::common_type<T>::type fallback)
	{
		if (!BeginArray()) {
			return false;
		}
		while (NextElement()) {
			T value;
			if (!TryRead(value)) {
				if (!Skip()) {
					return false;
				}
				value = fallback;
			}
			output.push_back(value);

			// Mostly the following items are common numbers, so they are read directly from the known
			// positions, always a comma and a number with any token after it. The first one that is
			// different is left to the code above.
			constexpr std::size_t MaxCount = 128;
			T items[MaxCount];
			std::size_t count = 0;
			const char* text = _scanner.GetText();
			const std::uint32_t* cursor = _scanner.GetCursor();
			const std::uint32_t* limit = _scanner.GetLimit();
			while (limit - cursor >= 3 && text[cursor[0]] == ',') {
				if (!TryParseShortNumber(text, cursor[1], cursor[2], items[count])) {
					if (cursor[2] - cursor[1] != 4 || std::memcmp(text + cursor[1], "null", 4) != 0) {
						break;
					}
					items[count] = fallback;
				}
				cursor += 2;
				if (++count == MaxCount) {
					output.append(items, items + count);
					count = 0;
				}
			}
			output.append(items, items + count);
			if (cursor != _scanner.GetCursor()) {
				_position = cursor[-1];
				_scanner.SetCursor(cursor);
			}
		}
		return !HasFailed();
	}

	template bool JsonReader::ReadArray<std::int32_t>(SmallVectorImpl<std::int32_t>&, std::int32_t);
	template bool JsonReader::ReadArray<std::uint32_t>(SmallVectorImpl<std::uint32_t>&, std::uint32_t);
	template bool JsonReader::ReadArray<std::int64_t>(SmallVectorImpl<std::int64_t>&, std::int64_t);
	template bool JsonReader::ReadArray<std::uint64_t>(SmallVectorImpl<std::uint64_t>&, std::uint64_t);
	template bool JsonReader::ReadArray<float>(SmallVectorImpl<float>&, float);
	template bool JsonReader::ReadArray<double>(SmallVectorImpl<double>&, double);

	bool JsonReader::ReadValue(JsonDocument& document)
	{
		document.Clear();
		if (!Start()) {
			return false;
		}
		_hasValue = false;
		if (!JsonParser::ParseValue(_scanner, document, _position)) {
			_error = document.GetError();
			return false;
		}
		return true;
	}

	bool JsonReader::Skip()
	{
		if (!Start()) {
			return false;
		}
		_hasValue = false;

		char token = GetToken();
		std::size_t dropped;
		if (token == '"') {
			do {
				if (!Next(_position, dropped)) {
					return false;
				}
			} while (GetToken() != '"');
		} else if (token == '{' || token == '[') {
			// Tokens that are known already go first, no more of them are needed then
			const char* text = _scanner.GetText();
			const std::uint32_t* cursor = _scanner.GetCursor();
			const std::uint32_t* limit = _scanner.GetLimit();
			std::int32_t depth = 1;
			while (cursor != limit && depth > 0) {
				// Brackets differ from braces only in the bit 0x20
				token = char(text[*cursor++] | 0x20);
				depth += (token == '{' ? 1 : 0) - (token == '}' ? 1 : 0);
			}
			if (cursor != _scanner.GetCursor()) {
				_position = cursor[-1];
				_scanner.SetCursor(cursor);
			}
			if (depth > 0 && !_scanner.SkipNested(depth, _position)) {
				return Fail(JsonErrorCode::UnexpectedEnd, _scanner.GetSize());
			}
		} else {
			ScalarView scalar;
			return PeekScalar(scalar, false);
		}
		return true;
	}

	bool JsonReader::Finish()
	{
		if (HasFailed() || (!_hasStarted && !Start()) || (_hasValue && !Skip())) {
			return false;
		}
		while (!_levels.empty()) {
			if (!Leave()) {
				return false;
			}
		}
		std::size_t dropped;
		if (_scanner.Next(_position, _position, dropped) || _scanner.GetErrorCode() != JsonErrorCode::None) {
			return Fail(JsonErrorCode::ExtraData, _position);
		}
		_position -= dropped;
		return true;
	}

}}
