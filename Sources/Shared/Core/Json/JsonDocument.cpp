#include "JsonDocument.h"
#include "Implementation/JsonNumbers.h"
#include "Implementation/JsonParser.h"
#include "../../Base/Format.h"
#include "../../Containers/SmallVector.h"
#include "../../IO/Stream.h"

#include <algorithm>

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	using namespace Containers;
	using namespace Containers::Literals;
	using namespace Implementation;

	namespace Implementation
	{
		bool ReadJsonInteger(std::uint64_t item, const char* text, bool& isNegative, std::uint64_t& magnitude) noexcept
		{
			const char* begin = text + GetJsonOffset(item);
			const char* end = begin + GetJsonLength(item);
			switch (GetJsonTag(item)) {
				case JsonTag::Integer: {
					std::int64_t value = GetJsonInteger(item);
					isNegative = (value < 0);
					magnitude = (value < 0 ? 0 - std::uint64_t(value) : std::uint64_t(value));
					return true;
				}
				case JsonTag::IntegerText:
					return ParseInteger(begin, end, isNegative, magnitude);
				case JsonTag::NumberText: {
					double value;
					return (ParseDouble(begin, end, value) && ToExactInteger(value, isNegative, magnitude));
				}
				default:
					return false;
			}
		}

		bool ReadJsonDouble(std::uint64_t item, const char* text, double& value) noexcept
		{
			JsonTag tag = GetJsonTag(item);
			if (tag == JsonTag::Integer) {
				value = double(GetJsonInteger(item));
				return true;
			}
			if (tag != JsonTag::IntegerText && tag != JsonTag::NumberText) {
				return false;
			}
			const char* begin = text + GetJsonOffset(item);
			double result;
			if (!ParseDouble(begin, begin + GetJsonLength(item), result)) {
				return false;
			}
			value = result;
			return true;
		}
	}

	namespace
	{
		// Returns members sorted by name, only the last one of those with the same name
		void SortMembers(JsonElement element, SmallVectorImpl<JsonMember>& members)
		{
			for (JsonMember member : element.GetMembers()) {
				members.push_back(member);
			}
			std::stable_sort(members.begin(), members.end(), [](const JsonMember& a, const JsonMember& b) {
				return (a.Name < b.Name);
			});
			std::size_t size = 0;
			for (std::size_t i = 0; i < members.size(); i++) {
				if (i + 1 == members.size() || members[i].Name != members[i + 1].Name) {
					members[size++] = members[i];
				}
			}
			members.resize(size);
		}
	}

	StringView JsonError::GetMessage() const noexcept
	{
		switch (Code) {
			case JsonErrorCode::None: return "No error"_s;
			case JsonErrorCode::Empty: return "The text is empty"_s;
			case JsonErrorCode::UnexpectedEnd: return "Unexpected end of the text"_s;
			case JsonErrorCode::ValueExpected: return "Expected a value"_s;
			case JsonErrorCode::NameExpected: return "Expected a name in quotes"_s;
			case JsonErrorCode::ColonExpected: return "Expected a colon after the name"_s;
			case JsonErrorCode::CommaExpected: return "Expected a comma or a closing bracket"_s;
			case JsonErrorCode::ExtraData: return "Unexpected text after the end of the value"_s;
			case JsonErrorCode::InvalidNumber: return "Invalid number"_s;
			case JsonErrorCode::InvalidEscape: return "Invalid escape sequence"_s;
			case JsonErrorCode::ControlCharacter: return "Control character in a string"_s;
			case JsonErrorCode::InvalidUtf8: return "Invalid UTF-8 sequence"_s;
			case JsonErrorCode::UnterminatedComment: return "Unterminated comment"_s;
			case JsonErrorCode::TooDeep: return "Nesting is too deep"_s;
			case JsonErrorCode::TooLarge: return "The text is too large"_s;
			case JsonErrorCode::OutOfMemory: return "Not enough memory"_s;
			case JsonErrorCode::ReadFailed: return "The text cannot be read"_s;
			default: return "Unknown error"_s;
		}
	}

	String JsonError::ToString() const
	{
		if (Line == 0) {
			return String{GetMessage()};
		}
		return format("line {}, column {}: {}", Line, Column, GetMessage());
	}

	JsonDocument::JsonDocument() noexcept
		: _text(nullptr), _textOffset(0), _textSize(0), _size(0), _decodedSize(0), _hasRanges(false)
	{
	}

	JsonDocument::~JsonDocument() = default;

	JsonDocument::JsonDocument(JsonDocument&& other) noexcept
		: JsonDocument()
	{
		*this = Death::move(other);
	}

	JsonDocument& JsonDocument::operator=(JsonDocument&& other) noexcept
	{
		if (this == &other) {
			return *this;
		}
		// Short strings are stored in the string itself, so the text can be moved with it
		bool isInString = (other._size != 0 && other._text >= other._string.data() && other._text < other._string.data() + other._string.size());
		std::size_t offset = (isInString ? std::size_t(other._text - other._string.data()) : 0);

		_items = Death::move(other._items);
		_decoded = Death::move(other._decoded);
		_ranges = Death::move(other._ranges);
		_buffer = Death::move(other._buffer);
		_string = Death::move(other._string);
		_text = (isInString ? _string.data() + offset : other._text);
		_textOffset = other._textOffset;
		_textSize = other._textSize;
		_size = other._size;
		_decodedSize = other._decodedSize;
		_hasRanges = other._hasRanges;
		_error = other._error;
		other.Clear();
		return *this;
	}

	bool JsonDocument::Parse(StringView text, JsonReadFlags flags)
	{
		Clear();
		return ParseText(text.data(), text.size(), flags);
	}

	bool JsonDocument::Parse(String&& text, JsonReadFlags flags)
	{
		Clear();
		_string = Death::move(text);
		return ParseText(_string.data(), _string.size(), flags);
	}

	bool JsonDocument::Load(IO::Stream& stream, JsonReadFlags flags, std::int64_t maxSize)
	{
		Clear();

		JsonErrorCode code = JsonErrorCode::None;
		std::size_t size = 0;
		if (!stream.IsValid()) {
			code = JsonErrorCode::ReadFailed;
		} else {
			// Size of some streams is not known
			std::int64_t expectedSize = stream.GetSize();
			if (expectedSize >= 0) {
				expectedSize -= stream.GetPosition();
			}
			if (expectedSize > maxSize) {
				code = JsonErrorCode::TooLarge;
			}
			// One more byte is needed to find out that it's the end
			std::size_t count = (expectedSize >= 0 ? std::size_t(expectedSize) : 16384) + 1;
			while (code == JsonErrorCode::None) {
				if (!_buffer.Reserve(size + count)) {
					code = JsonErrorCode::OutOfMemory;
					break;
				}
				std::int64_t read = stream.Read(_buffer.data() + size, std::int64_t(count));
				if (read < 0) {
					code = JsonErrorCode::ReadFailed;
					break;
				}
				if (read == 0) {
					break;
				}
				size += std::size_t(read);
				if (std::int64_t(size) > maxSize) {
					code = JsonErrorCode::TooLarge;
					break;
				}
				count = _buffer.capacity() - size;
				if (count == 0) {
					count = size;
				}
			}
		}

		if (code != JsonErrorCode::None) {
			_error = {};
			_error.Code = code;
			return false;
		}
		return ParseText(_buffer.data(), size, flags);
	}

	bool JsonDocument::ParseText(const char* text, std::size_t size, JsonReadFlags flags)
	{
		JsonScanner scanner(flags, false);
		scanner.Open(text, size);

		std::size_t position, dropped;
		if (!scanner.Next(position, 0, dropped)) {
			_error = JsonParser::MakeError(scanner, JsonErrorCode::Empty, size, size);
			return false;
		}
		if (!JsonParser::ParseValue(scanner, *this, position, true)) {
			return false;
		}

		bool hasMore = scanner.Next(position, 0, dropped);
		if (hasMore || scanner.GetErrorCode() != JsonErrorCode::None) {
			// The text can be released with the document, so the error has to be created first
			JsonError error = JsonParser::MakeError(scanner, JsonErrorCode::ExtraData, position, position);
			Clear();
			_error = error;
			return false;
		}

		// The estimate can be much higher than what was really needed
		constexpr std::size_t MaxUnused = 65536;
		if (_items.capacity() - _size > MaxUnused && _items.capacity() - _size > _size / 4) {
			_items.Resize(_size);
		}
		return true;
	}

	void JsonDocument::Clear() noexcept
	{
		if (!_string.empty()) {
			// Another text is never copied to it, so its memory couldn't be used again
			_string = {};
		}
		_text = nullptr;
		_textOffset = 0;
		_textSize = 0;
		_size = 0;
		_decodedSize = 0;
		_hasRanges = false;
		_error = {};
	}

	std::size_t JsonDocument::GetMemorySize() const noexcept
	{
		return _items.capacity() * sizeof(std::uint64_t) + _decoded.capacity() + _ranges.capacity() * sizeof(JsonRange) +
			_buffer.capacity() + _string.size();
	}

	bool JsonElement::IsInteger() const noexcept
	{
		if (_document == nullptr) {
			return false;
		}
		JsonTag tag = GetJsonTag(GetItem());
		return (tag == JsonTag::Integer || tag == JsonTag::IntegerText);
	}

	std::size_t JsonElement::Size() const noexcept
	{
		if (_document == nullptr) {
			return 0;
		}
		std::uint64_t item = GetItem();
		JsonTag tag = GetJsonTag(item);
		if (tag < JsonTag::Array) {
			return 0;
		}
		std::size_t count = GetJsonLength(item);
		if DEATH_UNLIKELY(count == JsonLengthMask) {
			// There are more items than what can be stored
			count = 0;
			std::uint32_t end = GetJsonOffset(item);
			for (JsonElement element{_document, _index + 1}; element._index != end; element._index = element.GetNextIndex()) {
				count++;
			}
			count /= (tag == JsonTag::Object ? 2 : 1);
		}
		return count;
	}

	bool JsonElement::IsEmpty() const noexcept
	{
		if (_document == nullptr) {
			return true;
		}
		std::uint64_t item = GetItem();
		return (GetJsonTag(item) < JsonTag::Array || GetJsonLength(item) == 0);
	}

	JsonElement JsonElement::operator[](StringView name) const noexcept
	{
		JsonElement result;
		if (_document == nullptr) {
			return result;
		}
		std::uint64_t item = GetItem();
		if (GetJsonTag(item) != JsonTag::Object) {
			return result;
		}

		std::uint32_t end = GetJsonOffset(item);
		for (JsonElement member{_document, _index + 1}; member._index != end; ) {
			std::uint64_t nameItem = member.GetItem();
			JsonElement value{_document, member._index + 1};
			// Mostly it's enough to compare the length, so the text doesn't have to be touched at all
			if (GetJsonLength(nameItem) == name.size() && IsSameText(member.GetText(nameItem).data(), name.data(), name.size())) {
				result = value;
			}
			member._index = value.GetNextIndex();
		}
		return result;
	}

	JsonElement JsonElement::operator[](std::size_t index) const noexcept
	{
		if (_document == nullptr) {
			return {};
		}
		std::uint64_t item = GetItem();
		if (GetJsonTag(item) != JsonTag::Array || index >= Size()) {
			return {};
		}
		JsonElement element{_document, _index + 1};
		for (; index != 0; index--) {
			element._index = element.GetNextIndex();
		}
		return element;
	}

	std::uint64_t JsonElement::GetPosition() const noexcept
	{
		if (_document == nullptr) {
			return 0;
		}
		return _document->_textOffset + (_document->_hasRanges ? _document->_ranges.data()[_index].Begin : 0);
	}

	StringView JsonElement::GetRawText() const noexcept
	{
		if (_document == nullptr) {
			return {};
		}
		if (_document->_hasRanges) {
			JsonRange range = _document->_ranges.data()[_index];
			return StringView{_document->_text + range.Begin, range.End - range.Begin};
		}
		return (_index == 0 ? StringView{_document->_text, _document->_textSize} : StringView{});
	}

	bool JsonElement::operator==(const JsonElement& other) const noexcept
	{
		JsonType type = GetType();
		if (type != other.GetType()) {
			return false;
		}
		switch (type) {
			case JsonType::Null:
				return (Exists() == other.Exists());
			case JsonType::Bool:
				return (AsBool() == other.AsBool());
			case JsonType::Number: {
				bool isNegative, isOtherNegative;
				std::uint64_t magnitude, otherMagnitude;
				bool isInteger = ReadInteger(isNegative, magnitude);
				if (isInteger != other.ReadInteger(isOtherNegative, otherMagnitude)) {
					return false;
				}
				if (isInteger) {
					return (magnitude == otherMagnitude && (isNegative == isOtherNegative || magnitude == 0));
				}
				double value, otherValue;
				if (ReadDouble(value) && other.ReadDouble(otherValue)) {
					return (value == otherValue);
				}
				return (GetText(GetItem()) == other.GetText(other.GetItem()));
			}
			case JsonType::String:
				return (AsString() == other.AsString());
			case JsonType::Array: {
				if (Size() != other.Size()) {
					return false;
				}
				auto otherElement = other.GetElements().begin();
				for (const JsonElement& element : GetElements()) {
					if (element != *otherElement) {
						return false;
					}
					++otherElement;
				}
				return true;
			}
			default: {
				// Members have no index here, so both objects are sorted. Each pair of values has to be compared only once, otherwise
				// the time would double with each level of nesting.
				SmallVector<JsonMember, 16> members, otherMembers;
				SortMembers(*this, members);
				SortMembers(other, otherMembers);
				if (members.size() != otherMembers.size()) {
					return false;
				}
				for (std::size_t i = 0; i < members.size(); i++) {
					if (members[i].Name != otherMembers[i].Name) {
						return false;
					}
				}
				for (std::size_t i = 0; i < members.size(); i++) {
					if (members[i].Value != otherMembers[i].Value) {
						return false;
					}
				}
				return true;
			}
		}
	}

}}
