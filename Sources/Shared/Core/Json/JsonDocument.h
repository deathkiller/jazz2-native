#pragma once

/** @file
	@brief Class @ref Death::Json::JsonDocument, @ref Death::Json::JsonElement
*/

#include "Json.h"
#include "Implementation/JsonGetters.h"
#include "Implementation/JsonScanner.h"
#include "../../Containers/String.h"
#include "../../Containers/StringView.h"

#include <iterator>

namespace Death { namespace IO {
	class Stream;
}}

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	namespace Implementation
	{
		// The whole document is a sequence of 64-bit items in the order of the text. The highest 4 bits are the tag, the rest is:
		//	- the value itself for integers up to 60 bits
		//	- 32-bit offset and 28-bit length for strings and other numbers, they stay in the text and are converted when needed
		//	- 32-bit index after the last item and 28-bit number of items for arrays and objects
		// Each member of an object is its name followed by its value.
		enum class JsonTag : std::uint8_t {
			Null,
			False,
			True,
			Integer,
			IntegerText,		// Fits in 64 bits
			NumberText,
			SourceString,		// Without any escape sequences
			DecodedString,		// The offset is not to the text, but to the buffer with decoded strings
			Array,
			Object
		};

		constexpr std::uint32_t JsonLengthMask = 0x0FFFFFFF;

		constexpr JsonTag GetJsonTag(std::uint64_t item) {
			return JsonTag(item >> 60);
		}
		constexpr std::uint32_t GetJsonOffset(std::uint64_t item) {
			return std::uint32_t(item >> 28);
		}
		constexpr std::uint32_t GetJsonLength(std::uint64_t item) {
			return std::uint32_t(item) & JsonLengthMask;
		}
		constexpr std::uint64_t MakeJsonItem(JsonTag tag, std::uint32_t offset, std::uint32_t length) {
			return (std::uint64_t(tag) << 60) | (std::uint64_t(offset) << 28) | length;
		}
		constexpr std::int64_t GetJsonInteger(std::uint64_t item) {
			return std::int64_t(item << 4) >> 4;
		}
		constexpr std::uint64_t MakeJsonInteger(std::int64_t value) {
			return (std::uint64_t(JsonTag::Integer) << 60) | (std::uint64_t(value) & 0x0FFFFFFFFFFFFFFFu);
		}

		// Converts a number, `text` is what its offset is relative to. Returns `false` if it's not a number or it can't be represented.
		bool ReadJsonInteger(std::uint64_t item, const char* text, bool& isNegative, std::uint64_t& magnitude) noexcept;
		bool ReadJsonDouble(std::uint64_t item, const char* text, double& value) noexcept;

		// Beginning and end of a value in the text
		struct JsonRange {
			std::uint32_t Begin;
			std::uint32_t End;
		};
	}

	class JsonElementRange;
	class JsonMemberRange;

	/**
		@brief Read-only value in a @ref JsonDocument

		It's only a small reference to the document, so it should be passed by value, and it can be used only as long as
		the document exists and is not moved or parsed again. A value that doesn't exist can be represented as well,
		it behaves as `null`, so access to nested values doesn't have to be checked in each step:

		@code{.cpp}
		std::int32_t width = document["Window"_s]["Size"_s].GetInt32("Width"_s, 1280);
		@endcode
	*/
	class JsonElement : public Implementation::JsonGetters<JsonElement>
	{
		friend class JsonDocument;
		friend class JsonValue;
		friend class JsonElementRange;
		friend class JsonMemberRange;
		friend class Implementation::JsonGetters<JsonElement>;

	public:
		/** @brief Creates a value that doesn't exist */
		constexpr JsonElement() noexcept
			: _document(nullptr), _index(0) {}

		/** @brief Returns `true` if the value exists, even if it's `null` */
		bool Exists() const noexcept {
			return (_document != nullptr);
		}
		/** @brief Returns `true` if the value exists, even if it's `null` */
		explicit operator bool() const noexcept {
			return (_document != nullptr);
		}

		/** @brief Returns type of the value, @ref JsonType::Null if it doesn't exist */
		JsonType GetType() const noexcept;
		/** @brief Returns `true` if the value is a number written without a fraction and an exponent that fits in 64 bits */
		bool IsInteger() const noexcept;

		/** @brief Returns number of items of an array or an object, `0` for other types */
		std::size_t Size() const noexcept;
		/** @brief Returns `true` if the value is an array or an object without any items, or has a different type */
		bool IsEmpty() const noexcept;

		/**
			@brief Returns a member of an object, or a value that doesn't exist if there's none or it's not an object

			If there are more members with the same name, the last one is returned. All members are searched, so if most of
			them are needed, it's better to go through @ref GetMembers().
		*/
		JsonElement operator[](Containers::StringView name) const noexcept;
		/**
			@brief Returns an item of an array, or a value that doesn't exist if @p index is out of range or it's not an array

			The items have different sizes, so it has to go through all the preceding ones, use @ref GetElements() to
			process them in order.
		*/
		JsonElement operator[](std::size_t index) const noexcept;
		/** @brief Returns `true` if an object has the member */
		bool Contains(Containers::StringView name) const noexcept {
			return operator[](name).Exists();
		}

		/** @brief Returns items of an array, nothing for other types */
		JsonElementRange GetElements() const noexcept;
		/** @brief Returns members of an object in the order of the text, nothing for other types */
		JsonMemberRange GetMembers() const noexcept;

		/** @brief Returns offset of the value from the beginning of the text, requires @ref JsonReadFlags::KeepPositions */
		std::uint64_t GetPosition() const noexcept;
		/** @brief Returns the text of the value as it is in the document, requires @ref JsonReadFlags::KeepPositions unless it's the root */
		Containers::StringView GetRawText() const noexcept;

		/** @brief Writes the value with a @ref JsonWriter */
		template<class Writer> void WriteTo(Writer& writer) const;

		/**
			@brief Returns `true` if both values are the same

			Numbers are compared by value and order of members is not important. Only the last one counts if there are more members with
			the same name, as when they are read.
		*/
		bool operator==(const JsonElement& other) const noexcept;
		/** @brief Returns `true` if the values differ */
		bool operator!=(const JsonElement& other) const noexcept {
			return !operator==(other);
		}

	private:
		const JsonDocument* _document;
		std::uint32_t _index;

		constexpr JsonElement(const JsonDocument* document, std::uint32_t index) noexcept
			: _document(document), _index(index) {}

		std::uint64_t GetItem() const noexcept;
		std::uint32_t GetNextIndex() const noexcept;
		Containers::StringView GetText(std::uint64_t item) const noexcept;

		bool ReadBool(bool& value) const noexcept;
		bool ReadInteger(bool& isNegative, std::uint64_t& magnitude) const noexcept;
		bool ReadDouble(double& value) const noexcept;
		bool ReadString(Containers::StringView& value) const noexcept;
	};

	/** @brief Name and value of a member of an object */
	struct JsonMember
	{
		/** @brief Name */
		Containers::StringView Name;
		/** @brief Value */
		JsonElement Value;
	};

	/** @brief Items of an array in a @ref JsonDocument, see @ref JsonElement::GetElements() */
	class JsonElementRange
	{
		friend class JsonElement;

	public:
		/** @brief Iterator */
		class Iterator
		{
			friend class JsonElementRange;

		public:
#ifndef DOXYGEN_GENERATING_OUTPUT
			using iterator_category = std::forward_iterator_tag;
			using value_type = JsonElement;
			using difference_type = std::ptrdiff_t;
			using pointer = const JsonElement*;
			using reference = const JsonElement&;
#endif

			constexpr Iterator() noexcept {}

			const JsonElement& operator*() const noexcept {
				return _element;
			}
			const JsonElement* operator->() const noexcept {
				return &_element;
			}
			Iterator& operator++() noexcept {
				_element._index = _element.GetNextIndex();
				return *this;
			}
			Iterator operator++(int) noexcept {
				Iterator previous = *this;
				operator++();
				return previous;
			}
			bool operator==(const Iterator& other) const noexcept {
				return (_element._index == other._element._index);
			}
			bool operator!=(const Iterator& other) const noexcept {
				return (_element._index != other._element._index);
			}

		private:
			JsonElement _element;

			constexpr explicit Iterator(JsonElement element) noexcept
				: _element(element) {}
		};

		/** @brief Returns iterator to the first item */
		Iterator begin() const noexcept {
			return Iterator{JsonElement{_document, _begin}};
		}
		/** @brief Returns iterator after the last item */
		Iterator end() const noexcept {
			return Iterator{JsonElement{_document, _end}};
		}
		/** @brief Returns `true` if there are no items */
		bool empty() const noexcept {
			return (_begin == _end);
		}

	private:
		const JsonDocument* _document;
		std::uint32_t _begin;
		std::uint32_t _end;

		constexpr JsonElementRange(const JsonDocument* document, std::uint32_t begin, std::uint32_t end) noexcept
			: _document(document), _begin(begin), _end(end) {}
	};

	/** @brief Members of an object in a @ref JsonDocument, see @ref JsonElement::GetMembers() */
	class JsonMemberRange
	{
		friend class JsonElement;

	public:
		/** @brief Iterator, it returns @ref JsonMember by value */
		class Iterator
		{
			friend class JsonMemberRange;

		public:
#ifndef DOXYGEN_GENERATING_OUTPUT
			using iterator_category = std::input_iterator_tag;
			using value_type = JsonMember;
			using difference_type = std::ptrdiff_t;
			using pointer = void;
			using reference = JsonMember;
#endif

			constexpr Iterator() noexcept {}

			JsonMember operator*() const noexcept {
				return JsonMember{_name.GetText(_name.GetItem()), JsonElement{_name._document, _name._index + 1}};
			}
			Iterator& operator++() noexcept {
				_name._index = JsonElement{_name._document, _name._index + 1}.GetNextIndex();
				return *this;
			}
			Iterator operator++(int) noexcept {
				Iterator previous = *this;
				operator++();
				return previous;
			}
			bool operator==(const Iterator& other) const noexcept {
				return (_name._index == other._name._index);
			}
			bool operator!=(const Iterator& other) const noexcept {
				return (_name._index != other._name._index);
			}

		private:
			JsonElement _name;

			constexpr explicit Iterator(JsonElement name) noexcept
				: _name(name) {}
		};

		/** @brief Returns iterator to the first member */
		Iterator begin() const noexcept {
			return Iterator{JsonElement{_document, _begin}};
		}
		/** @brief Returns iterator after the last member */
		Iterator end() const noexcept {
			return Iterator{JsonElement{_document, _end}};
		}
		/** @brief Returns `true` if there are no members */
		bool empty() const noexcept {
			return (_begin == _end);
		}

	private:
		const JsonDocument* _document;
		std::uint32_t _begin;
		std::uint32_t _end;

		constexpr JsonMemberRange(const JsonDocument* document, std::uint32_t begin, std::uint32_t end) noexcept
			: _document(document), _begin(begin), _end(end) {}
	};

	/**
		@brief Reads a whole JSON text and gives read-only access to its values

		@section Json-JsonDocument-usage Usage

		@code{.cpp}
		JsonDocument document;
		if (!document.Load(*fs::Open("Settings.json"_s, FileAccess::Read), JsonReadFlags::Relaxed)) {
			LOGE("Settings cannot be loaded: {}", document.GetError().ToString());
			return;
		}

		std::int32_t volume = document.GetInt32("Volume"_s, 100);
		for (JsonElement path : document["RecentFiles"_s].GetElements()) {
			AddRecentFile(path.AsString());
		}
		for (auto [name, value] : document["Shortcuts"_s].GetMembers()) {
			AddShortcut(name, value.AsString());
		}
		@endcode

		All getters of the document return the same as those of its root value. The document can be used repeatedly, memory allocated by
		the previous text is used again then.

		@section Json-JsonDocument-performance Performance

		Each value takes only 8 bytes in addition to the text. Strings are references to the text, only those with escape
		sequences are decoded and copied, and numbers other than integers are converted when they are asked for. The text is scanned with
		vector instructions of the current CPU and checked completely, so all values are known to be valid afterwards.

		The text can have up to 4 GB and each string in it up to 256 MB. Use @ref JsonReader or @ref JsonLinesReader for larger ones.
	*/
	class JsonDocument : public Implementation::JsonGetters<JsonDocument>
	{
		friend class Implementation::JsonGetters<JsonDocument>;
		friend class JsonElement;
		friend class JsonLinesReader;
		friend class Implementation::JsonParser;

	public:
		/** @brief Creates an empty document */
		JsonDocument() noexcept;
		~JsonDocument();

		JsonDocument(const JsonDocument&) = delete;
		JsonDocument(JsonDocument&& other) noexcept;
		JsonDocument& operator=(const JsonDocument&) = delete;
		JsonDocument& operator=(JsonDocument&& other) noexcept;

		/**
			@brief Parses a text that has to stay valid and unchanged as long as the document is used

			The text can't be a part of the document itself. Returns `false` if it can't be read, see @ref GetError(). The document
			is empty then.
		*/
		bool Parse(Containers::StringView text, JsonReadFlags flags = JsonReadFlags::None);
		/** @brief Parses a text and takes it over */
		bool Parse(Containers::String&& text, JsonReadFlags flags = JsonReadFlags::None);
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Otherwise a string literal would be ambiguous
		bool Parse(const char* text, JsonReadFlags flags = JsonReadFlags::None) {
			return Parse(Containers::StringView{text}, flags);
		}
#endif
		/**
			@brief Reads the rest of a stream and parses it

			A text larger than @p maxSize bytes is not read at all and @ref JsonErrorCode::TooLarge is reported.
		*/
		bool Load(IO::Stream& stream, JsonReadFlags flags = JsonReadFlags::None, std::int64_t maxSize = 0xFFFFFF00);

		/** @brief Releases the text and all values, but not the memory that can be used again for another text */
		void Clear() noexcept;

		/** @brief Returns `true` if the last text was parsed successfully */
		bool IsValid() const noexcept {
			return (_size != 0);
		}
		/** @brief Returns description of the last error */
		const JsonError& GetError() const noexcept {
			return _error;
		}

		/** @brief Returns the root value, it doesn't exist if the document is empty */
		JsonElement GetRoot() const noexcept {
			return (_size != 0 ? JsonElement{this, 0} : JsonElement{});
		}
		/** @brief Returns type of the root value, @ref JsonType::Null if the document is empty */
		JsonType GetType() const noexcept {
			return GetRoot().GetType();
		}
		/** @brief Returns a member of the root object, see @ref JsonElement::operator[](Containers::StringView) const */
		JsonElement operator[](Containers::StringView name) const noexcept {
			return GetRoot()[name];
		}
		/** @brief Returns the root value */
		operator JsonElement() const noexcept {
			return GetRoot();
		}

		/** @brief Returns number of bytes allocated by the document, including the text if it was taken over */
		std::size_t GetMemorySize() const noexcept;

	private:
		Implementation::JsonBuffer<std::uint64_t> _items;
		Implementation::JsonBuffer<char> _decoded;
		Implementation::JsonBuffer<Implementation::JsonRange> _ranges;
		Implementation::JsonBuffer<char> _buffer;	// Text that was read from a stream
		Containers::String _string;					// Text that was taken over
		const char* _text;							// Beginning of the root value
		std::uint64_t _textOffset;
		std::size_t _textSize;						// Length of the root value
		std::size_t _size;							// Number of items
		std::size_t _decodedSize;
		bool _hasRanges;
		JsonError _error;

		bool ParseText(const char* text, std::size_t size, JsonReadFlags flags);

		bool ReadBool(bool& value) const noexcept {
			return GetRoot().TryGet(value);
		}
		bool ReadInteger(bool& isNegative, std::uint64_t& magnitude) const noexcept {
			return GetRoot().ReadInteger(isNegative, magnitude);
		}
		bool ReadDouble(double& value) const noexcept {
			return GetRoot().TryGet(value);
		}
		bool ReadString(Containers::StringView& value) const noexcept {
			return GetRoot().TryGet(value);
		}
	};

	inline std::uint64_t JsonElement::GetItem() const noexcept {
		return _document->_items.data()[_index];
	}

	inline std::uint32_t JsonElement::GetNextIndex() const noexcept {
		std::uint64_t item = GetItem();
		return (Implementation::GetJsonTag(item) >= Implementation::JsonTag::Array ? Implementation::GetJsonOffset(item) : _index + 1);
	}

	inline Containers::StringView JsonElement::GetText(std::uint64_t item) const noexcept {
		const char* data = (Implementation::GetJsonTag(item) == Implementation::JsonTag::DecodedString ? _document->_decoded.data() : _document->_text);
		return Containers::StringView{data + Implementation::GetJsonOffset(item), Implementation::GetJsonLength(item)};
	}

	inline JsonType JsonElement::GetType() const noexcept {
		if (_document == nullptr) {
			return JsonType::Null;
		}
		constexpr JsonType Types[] = {
			JsonType::Null, JsonType::Bool, JsonType::Bool, JsonType::Number, JsonType::Number, JsonType::Number,
			JsonType::String, JsonType::String, JsonType::Array, JsonType::Object
		};
		return Types[std::size_t(Implementation::GetJsonTag(GetItem()))];
	}

	inline bool JsonElement::ReadString(Containers::StringView& value) const noexcept {
		if (_document == nullptr) {
			return false;
		}
		std::uint64_t item = GetItem();
		Implementation::JsonTag tag = Implementation::GetJsonTag(item);
		if (tag != Implementation::JsonTag::SourceString && tag != Implementation::JsonTag::DecodedString) {
			return false;
		}
		value = GetText(item);
		return true;
	}

	inline bool JsonElement::ReadBool(bool& value) const noexcept {
		if (_document == nullptr) {
			return false;
		}
		Implementation::JsonTag tag = Implementation::GetJsonTag(GetItem());
		if (tag != Implementation::JsonTag::True && tag != Implementation::JsonTag::False) {
			return false;
		}
		value = (tag == Implementation::JsonTag::True);
		return true;
	}

	inline bool JsonElement::ReadInteger(bool& isNegative, std::uint64_t& magnitude) const noexcept {
		if (_document == nullptr) {
			return false;
		}
		std::uint64_t item = GetItem();
		if DEATH_LIKELY(Implementation::GetJsonTag(item) == Implementation::JsonTag::Integer) {
			std::int64_t value = Implementation::GetJsonInteger(item);
			isNegative = (value < 0);
			magnitude = (value < 0 ? 0 - std::uint64_t(value) : std::uint64_t(value));
			return true;
		}
		return Implementation::ReadJsonInteger(item, _document->_text, isNegative, magnitude);
	}

	inline bool JsonElement::ReadDouble(double& value) const noexcept {
		if (_document == nullptr) {
			return false;
		}
		std::uint64_t item = GetItem();
		if (Implementation::GetJsonTag(item) == Implementation::JsonTag::Integer) {
			value = double(Implementation::GetJsonInteger(item));
			return true;
		}
		return Implementation::ReadJsonDouble(item, _document->_text, value);
	}

	inline JsonElementRange JsonElement::GetElements() const noexcept {
		if (_document != nullptr) {
			std::uint64_t item = GetItem();
			if (Implementation::GetJsonTag(item) == Implementation::JsonTag::Array) {
				return JsonElementRange{_document, _index + 1, Implementation::GetJsonOffset(item)};
			}
		}
		return JsonElementRange{nullptr, 0, 0};
	}

	inline JsonMemberRange JsonElement::GetMembers() const noexcept {
		if (_document != nullptr) {
			std::uint64_t item = GetItem();
			if (Implementation::GetJsonTag(item) == Implementation::JsonTag::Object) {
				return JsonMemberRange{_document, _index + 1, Implementation::GetJsonOffset(item)};
			}
		}
		return JsonMemberRange{nullptr, 0, 0};
	}

	template<class Writer> void JsonElement::WriteTo(Writer& writer) const
	{
		switch (GetType()) {
			case JsonType::Null: writer.WriteNull(); break;
			case JsonType::Bool: writer.Write(AsBool()); break;
			case JsonType::Number: {
				std::uint64_t item = GetItem();
				if (Implementation::GetJsonTag(item) == Implementation::JsonTag::Integer) {
					writer.Write(AsInt64());
				} else {
					// It's known to be valid, so no digit is lost
					writer.WriteRaw(GetText(item));
				}
				break;
			}
			case JsonType::String: writer.Write(AsString()); break;
			case JsonType::Array: {
				writer.BeginArray();
				for (const JsonElement& element : GetElements()) {
					element.WriteTo(writer);
				}
				writer.EndArray();
				break;
			}
			case JsonType::Object: {
				writer.BeginObject();
				for (JsonMember member : GetMembers()) {
					writer.WriteName(member.Name);
					member.Value.WriteTo(writer);
				}
				writer.EndObject();
				break;
			}
		}
	}

}}
