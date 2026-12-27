#pragma once

/** @file
	@brief Class @ref Death::Json::JsonValue
*/

#include "Json.h"
#include "Implementation/JsonGetters.h"
#include "../../Containers/ArrayView.h"
#include "../../Containers/String.h"
#include "../../Containers/StringView.h"

#include <cstddef>
#include <cstring>
#include <iterator>

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	enum class JsonWriteFlags : std::uint8_t;

	template<class T> class JsonValueMemberRange;

	/**
		@brief JSON value that can be changed

		@section Json-JsonValue-usage Usage

		@code{.cpp}
		JsonValue settings;
		settings.Set("Volume"_s, 80);
		settings.GetOrAdd("Window"_s).Set("Width"_s, 1280);
		settings.GetOrAdd("RecentFiles"_s).Append(path);

		std::int32_t volume = settings.GetInt32("Volume"_s, 100);
		std::int32_t width = settings["Window"_s].GetInt32("Width"_s, 1280);
		String text = settings.ToString(JsonWriteFlags::Indented);
		@endcode

		Reading never changes the value, a member that doesn't exist behaves as `null`. Members of an object keep the order in
		which they were added.

		Each value takes 16 bytes. Strings up to 13 characters and string literals with the `_s` suffix are stored directly in it, and items of
		arrays and objects are stored next to each other. Therefore, references to items and views on short strings are valid
		only until the array or object they belong to is changed. Large objects have an index, so finding a member is always fast.

		If a text is only going to be read, @ref JsonDocument is faster and takes less memory.
	*/
	class alignas(8) JsonValue : public Implementation::JsonGetters<JsonValue>
	{
		friend class Implementation::JsonGetters<JsonValue>;
		template<class T> friend class JsonValueMemberRange;

	public:
		/** @brief Creates `null` */
		constexpr JsonValue() noexcept
			: _kind(Kind::Null), _shortLength(0), _data{} {}
		/** @brief Creates `null` */
		constexpr JsonValue(std::nullptr_t) noexcept
			: JsonValue() {}
		/** @brief Creates a boolean */
		JsonValue(bool value) noexcept;
		/** @brief Creates a number */
		template<class T, typename std::enable_if<std::is_integral<T>::value && !std::is_same<T, bool>::value, int>::type = 0>
		JsonValue(T value) noexcept
			: JsonValue()
		{
			if (std::is_signed<T>::value || std::uint64_t(value) <= std::uint64_t(INT64_MAX)) {
				SetInteger(std::int64_t(value));
			} else {
				SetUnsigned(std::uint64_t(value));
			}
		}
		/** @brief Creates a number, infinity and NaN are written as `null` */
		JsonValue(double value) noexcept;
		/** @brief Creates a number, it's written with only as many digits as `float` needs */
		JsonValue(float value) noexcept;
		/** @brief Creates a string */
		JsonValue(Containers::StringView value);
		/** @brief Creates a string */
		JsonValue(Containers::MutableStringView value)
			: JsonValue(Containers::StringView{value}) {}
		/** @brief Creates a string */
		JsonValue(const Containers::String& value)
			: JsonValue(Containers::StringView{value}) {}
		/** @brief Creates a string */
		JsonValue(const char* value)
			: JsonValue(Containers::StringView{value}) {}
		// Otherwise any pointer would create a boolean
		template<class T> JsonValue(T*) = delete;
		/** @brief Creates a copy of a value in a document, `null` if it doesn't exist */
		JsonValue(const JsonElement& element);

		/** @brief Creates a copy including all nested values */
		JsonValue(const JsonValue& other);
		/** @brief Moves the value, `null` remains in @p other */
		JsonValue(JsonValue&& other) noexcept
			: _kind(other._kind), _shortLength(other._shortLength)
		{
			std::memcpy(_data, other._data, sizeof(_data));
			other._kind = Kind::Null;
		}
		~JsonValue() {
			if (_kind >= Kind::LongString) {
				Release();
			}
		}
		/** @brief Copies the value including all nested ones, @p other can be also a part of this value */
		JsonValue& operator=(const JsonValue& other);
		/** @brief Moves the value, @p other can be also a part of this value */
		JsonValue& operator=(JsonValue&& other) noexcept;

		/** @brief Creates an empty array */
		static JsonValue MakeArray(std::size_t capacity = 0);
		/** @brief Creates an empty object */
		static JsonValue MakeObject(std::size_t capacity = 0);

		/**
			@brief Parses a text

			Returns `false` if the text can't be read, @p value is `null` then and @p error contains the reason.
		*/
		static bool Parse(Containers::StringView text, JsonValue& value, JsonReadFlags flags = JsonReadFlags::None, JsonError* error = nullptr);

		/** @brief Returns type of the value */
		JsonType GetType() const noexcept;
		/** @brief Returns `true` if the value is a number stored as an integer */
		bool IsInteger() const noexcept {
			return (_kind == Kind::Integer || _kind == Kind::Unsigned);
		}

		/** @brief Returns number of items of an array or an object, `0` for other types */
		std::size_t Size() const noexcept;
		/** @brief Returns `true` if the value is an array or an object without any items, or has a different type */
		bool IsEmpty() const noexcept {
			return (Size() == 0);
		}

		/** @{ @name Arrays */

		/** @brief Returns an item of an array, or `null` if @p index is out of range or it's not an array */
		const JsonValue& operator[](std::size_t index) const noexcept;
		/** @brief Returns items of an array, nothing for other types */
		Containers::ArrayView<const JsonValue> GetElements() const noexcept;
		/** @overload */
		Containers::ArrayView<JsonValue> GetElements() noexcept;

		/** @brief Adds an item to the end of an array and returns it, a value of a different type is replaced with an empty array first */
		JsonValue& Append(JsonValue value);
		/** @brief Inserts an item before the one at @p index, or to the end if there are fewer items */
		JsonValue& Insert(std::size_t index, JsonValue value);
		/** @brief Removes an item of an array or a member of an object at @p index, returns `false` if there's none */
		bool RemoveAt(std::size_t index);

		/** @} */

		/** @{ @name Objects */

		/** @brief Returns a member of an object, or `null` if there's none or it's not an object */
		const JsonValue& operator[](Containers::StringView name) const noexcept;
		/** @brief Returns a member of an object, or `nullptr` if there's none or it's not an object. If there are more of them, it's the last one. */
		const JsonValue* Find(Containers::StringView name) const noexcept;
		/** @overload */
		JsonValue* Find(Containers::StringView name) noexcept;
		/** @brief Returns `true` if an object has the member */
		bool Contains(Containers::StringView name) const noexcept {
			return (Find(name) != nullptr);
		}
		/** @brief Returns members of an object, nothing for other types. Each one has `Name` and `Value`. */
		JsonValueMemberRange<const JsonValue> GetMembers() const noexcept;
		/** @overload */
		JsonValueMemberRange<JsonValue> GetMembers() noexcept;

		/** @brief Adds a member or replaces its value and returns it, a value of a different type is replaced with an empty object first */
		JsonValue& Set(Containers::StringView name, JsonValue value);
		/** @brief Returns a member, it's added with `null` if there's none. A value of a different type is replaced with an empty object first. */
		JsonValue& GetOrAdd(Containers::StringView name);
		/** @brief Adds a member without checking whether there's already one with the same name */
		JsonValue& Add(Containers::StringView name, JsonValue value);
		/** @brief Removes all members with the name, returns `false` if there are none */
		bool Remove(Containers::StringView name);

		/** @} */

		/** @brief Removes all items of an array or an object, other values are set to `null` */
		void Clear() noexcept;
		/** @brief Allocates memory for a number of items of an array or an object */
		void Reserve(std::size_t capacity);

		/**
			@brief Writes the value with a @ref JsonWriter

			Short arrays of simple values are written on a single line, unless @ref JsonWriteFlags::ExpandArrays is used.
		*/
		void WriteTo(JsonWriter& writer) const;
		/**
			@brief Returns the value as text on a single line

			The text isn't complete if there isn't enough memory, use @ref JsonWriter with @ref JsonWriter::HasFailed() if it's important.
		*/
		Containers::String ToString() const;
		/** @overload */
		Containers::String ToString(JsonWriteFlags flags) const;

		/**
			@brief Returns `true` if both values are the same

			Numbers are compared by value and order of members is not important. Only the last one counts if there are more members with
			the same name, as when they are read.
		*/
		bool operator==(const JsonValue& other) const noexcept;
		/** @brief Returns `true` if the values differ */
		bool operator!=(const JsonValue& other) const noexcept {
			return !operator==(other);
		}

	private:
		enum class Kind : std::uint8_t {
			Null,
			False,
			True,
			Integer,
			Unsigned,			// Only numbers that don't fit into `std::int64_t`
			Double,
			Float,
			ShortString,		// Stored in `_data` with a null terminator
			GlobalString,		// References a string literal
			// Kinds that own allocated memory
			LongString,
			Array,
			Object
		};

		// Header of the allocated memory, items follow. An object with more than a few members has also a hash table after them.
		struct Block {
			std::uint32_t Size;
			std::uint32_t Capacity;
		};
		struct Member;

		static constexpr std::size_t MaxShortLength = 13;
		static constexpr std::size_t LengthOffset = 2;		// Together with the two bytes before it makes the numbers aligned
		static constexpr std::size_t PayloadOffset = 6;
		static constexpr std::uint32_t MinIndexedCapacity = 24;

		Kind _kind;
		std::uint8_t _shortLength;
		char _data[14];

		template<class T> T Load(std::size_t offset) const noexcept {
			T value;
			std::memcpy(&value, _data + offset, sizeof(T));
			return value;
		}
		template<class T> void Store(std::size_t offset, T value) noexcept {
			std::memcpy(_data + offset, &value, sizeof(T));
		}

		void SetInteger(std::int64_t value) noexcept {
			_kind = Kind::Integer;
			Store(PayloadOffset, value);
		}
		void SetUnsigned(std::uint64_t value) noexcept {
			_kind = Kind::Unsigned;
			Store(PayloadOffset, value);
		}
		Block* GetBlock() const noexcept {
			return Load<Block*>(PayloadOffset);
		}
		JsonValue* GetItems() const noexcept;
		Member* GetMemberData() const noexcept;

		void Release() noexcept;
		void MakeType(Kind kind);
		void Grow(std::uint32_t capacity);
		JsonValue* AddItem();
		std::uint32_t FindIndex(Containers::StringView name) const noexcept;
		void RebuildIndex() noexcept;
		void RemoveFromIndex(std::uint32_t index) noexcept;
		std::size_t GetShortLength(std::size_t limit) const noexcept;

		static std::uint32_t* GetIndexTable(Block* block, std::uint32_t& mask) noexcept;
		static void AddToIndex(Block* block, std::uint32_t index) noexcept;
		static std::size_t GetBlockSize(Kind kind, std::uint32_t capacity) noexcept;

		bool ReadBool(bool& value) const noexcept;
		bool ReadInteger(bool& isNegative, std::uint64_t& magnitude) const noexcept;
		bool ReadDouble(double& value) const noexcept;
		bool ReadString(Containers::StringView& value) const noexcept;
	};

	struct JsonValue::Member {
		JsonValue Name;
		JsonValue Value;
	};

	/** @brief Members of a @ref JsonValue object, see @ref JsonValue::GetMembers() */
	template<class T> class JsonValueMemberRange
	{
		friend class JsonValue;

		using MemberType = typename std::conditional<std::is_const<T>::value, const JsonValue::Member, JsonValue::Member>::type;

	public:
		/** @brief Name and value of a member */
		struct Item
		{
			/** @brief Name */
			Containers::StringView Name;
			/** @brief Value */
			T& Value;
		};

		/** @brief Iterator, it returns @ref Item by value */
		class Iterator
		{
			friend class JsonValueMemberRange;

		public:
#ifndef DOXYGEN_GENERATING_OUTPUT
			using iterator_category = std::input_iterator_tag;
			using value_type = Item;
			using difference_type = std::ptrdiff_t;
			using pointer = void;
			using reference = Item;
#endif

			Item operator*() const noexcept {
				return Item{_member->Name.AsString(), _member->Value};
			}
			Iterator& operator++() noexcept {
				_member++;
				return *this;
			}
			Iterator operator++(int) noexcept {
				Iterator previous = *this;
				_member++;
				return previous;
			}
			bool operator==(const Iterator& other) const noexcept {
				return (_member == other._member);
			}
			bool operator!=(const Iterator& other) const noexcept {
				return (_member != other._member);
			}

		private:
			MemberType* _member;

			explicit Iterator(MemberType* member) noexcept
				: _member(member) {}
		};

		/** @brief Returns iterator to the first member */
		Iterator begin() const noexcept {
			return Iterator{_begin};
		}
		/** @brief Returns iterator after the last member */
		Iterator end() const noexcept {
			return Iterator{_end};
		}
		/** @brief Returns number of members */
		std::size_t size() const noexcept {
			return std::size_t(_end - _begin);
		}
		/** @brief Returns `true` if there are no members */
		bool empty() const noexcept {
			return (_begin == _end);
		}
		/** @brief Returns a member at the specified position */
		Item operator[](std::size_t index) const noexcept {
			return Item{_begin[index].Name.AsString(), _begin[index].Value};
		}

	private:
		MemberType* _begin;
		MemberType* _end;

		JsonValueMemberRange(MemberType* begin, MemberType* end) noexcept
			: _begin(begin), _end(end) {}
	};

}}
