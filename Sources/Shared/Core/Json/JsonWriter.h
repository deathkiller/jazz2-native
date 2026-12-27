#pragma once

/** @file
	@brief Class @ref Death::Json::JsonWriter, enum @ref Death::Json::JsonWriteFlags, @ref Death::Json::JsonLayout
*/

#include "Json.h"
#include "Implementation/JsonBuffer.h"
#include "../../Containers/SmallVector.h"
#include "../../Containers/String.h"
#include "../../Containers/StringView.h"

#include <type_traits>

namespace Death { namespace IO {
	class Stream;
}}

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	/** @brief How JSON is written, supports a bitwise combination of its member values */
	enum class JsonWriteFlags : std::uint8_t
	{
		/** @brief The shortest form on a single line */
		None = 0,
		/** @brief Each item on its own line, indented by tabs unless changed by @ref JsonWriter::SetIndent() */
		Indented = 0x01,
		/** @brief JSON Lines, a line break is written after each root value. It can't be combined with @ref Indented. */
		Lines = 0x02,
		/** @brief Only ASCII characters, everything else is escaped */
		EscapeNonAscii = 0x04,
		/** @brief Together with @ref Indented, @ref JsonValue writes also short arrays with each item on its own line */
		ExpandArrays = 0x08
	};

	DEATH_ENUM_FLAGS(JsonWriteFlags);

	/** @brief How items of an array or an object are placed if @ref JsonWriteFlags::Indented is used */
	enum class JsonLayout : std::uint8_t
	{
		/** @brief Each item on its own line */
		MultiLine,
		/** @brief All items on the same line, including those of nested arrays and objects */
		SingleLine
	};

	/**
		@brief Writes JSON to a string or a stream

		@section Json-JsonWriter-usage Usage

		@code{.cpp}
		JsonWriter writer{*fs::Open("Settings.json"_s, FileAccess::Write), JsonWriteFlags::Indented};
		writer.BeginObject();
		writer.Write("Volume"_s, 80);
		writer.BeginArray("RecentFiles"_s);
		for (const String& path : recentFiles) {
			writer.Write(path);
		}
		writer.EndArray();
		writer.EndObject();
		@endcode

		Commas, line breaks and escape sequences are written automatically. Types with a method `void WriteTo(JsonWriter&) const`
		can be passed to @ref Write() as well, @ref JsonValue and @ref JsonElement are among them.

		The result is always valid UTF-8, invalid sequences are replaced with U+FFFD. Floating-point numbers are written with the
		fewest digits that read back as the same value, and `null` is written in place of infinity and NaN, as JSON has no form for them.
	*/
	class JsonWriter
	{
	public:
		/** @brief Creates a writer that keeps the result in memory, see @ref GetText() */
		explicit JsonWriter(JsonWriteFlags flags = JsonWriteFlags::None);
		/** @brief Creates a writer that writes to a stream, it has to exist as long as the writer or until @ref Flush() is called */
		explicit JsonWriter(IO::Stream& stream, JsonWriteFlags flags = JsonWriteFlags::None);
		/** @brief Writes everything that remains to the stream */
		~JsonWriter();

		JsonWriter(const JsonWriter&) = delete;
		JsonWriter& operator=(const JsonWriter&) = delete;

		/** @brief Returns the flags the writer was created with */
		JsonWriteFlags GetFlags() const noexcept {
			return _flags;
		}
		/** @brief Sets characters written for each level of indentation, a tab by default */
		void SetIndent(Containers::StringView indent);
		/** @brief Sets characters written as a line break, `\n` by default */
		void SetLineBreak(Containers::StringView lineBreak);

		/** @brief Begins an object, as an item of an array, value of the last name or the root value */
		void BeginObject(JsonLayout layout = JsonLayout::MultiLine);
		/** @brief Begins an object as a member of the current object */
		void BeginObject(Containers::StringView name, JsonLayout layout = JsonLayout::MultiLine);
		/** @brief Ends the current object */
		void EndObject();
		/** @brief Begins an array, as an item of an array, value of the last name or the root value */
		void BeginArray(JsonLayout layout = JsonLayout::MultiLine);
		/** @brief Begins an array as a member of the current object */
		void BeginArray(Containers::StringView name, JsonLayout layout = JsonLayout::MultiLine);
		/** @brief Ends the current array */
		void EndArray();

		/** @brief Writes name of a member, its value has to follow */
		void WriteName(Containers::StringView name);
		/** @brief Writes `null` */
		void WriteNull();
		/** @brief Writes a string */
		void Write(Containers::StringView value);
		/** @overload */
		void Write(Containers::MutableStringView value) {
			Write(Containers::StringView{value});
		}
		/** @overload */
		void Write(const Containers::String& value) {
			Write(Containers::StringView{value});
		}
		/** @overload */
		void Write(const char* value) {
			Write(Containers::StringView{value});
		}
		/** @brief Writes a boolean */
		void Write(bool value);
		/** @brief Writes a number */
		void Write(double value);
		/** @overload */
		void Write(float value);
		/** @overload */
		template<class T, typename std::enable_if<std::is_integral<T>::value && !std::is_same<T, bool>::value, int>::type = 0>
		void Write(T value) {
			if (std::is_signed<T>::value) {
				WriteSigned(std::int64_t(value));
			} else {
				WriteUnsigned(std::uint64_t(value));
			}
		}
		/** @brief Writes a value of a type that has the method `void WriteTo(JsonWriter&) const` */
		template<class T, class = decltype(std::declval<const T&>().WriteTo(std::declval<JsonWriter&>()))>
		void Write(const T& value) {
			value.WriteTo(*this);
		}
		// Otherwise any pointer would be written as a boolean
		template<class T> void Write(T*) = delete;

		/** @brief Writes a member of the current object */
		template<class T> void Write(Containers::StringView name, const T& value) {
			WriteName(name);
			Write(value);
		}

		/**
			@brief Writes text of a value that is already JSON

			It's written as it is, so it has to be valid.
		*/
		void WriteRaw(Containers::StringView json);

		/**
			@brief Writes a comment before the next item

			Each line of the text is written on its own line with `//` if @ref JsonWriteFlags::Indented is used, otherwise it's written
			between `/ *` and `* /`. Comments aren't a part of JSON, so they can be read only with @ref JsonReadFlags::AllowComments.
		*/
		void WriteComment(Containers::StringView text);

		/**
			@brief Writes everything to the stream, returns `false` if anything has failed since the writer was created

			The stream itself isn't flushed, use @ref IO::Stream::Flush() afterwards if the file has to be on the disk already.
		*/
		bool Flush();
		/** @brief Returns `true` if the stream can't be written to or there wasn't enough memory */
		bool HasFailed() const noexcept {
			return _hasFailed;
		}

		/** @brief Returns the result if the writer doesn't write to a stream, it's valid until something else is written */
		Containers::StringView GetText() const noexcept {
			return Containers::StringView{_buffer.data(), _size};
		}
		/** @brief Returns copy of the result if the writer doesn't write to a stream */
		Containers::String ToString() const & {
			return Containers::String{GetText()};
		}
		/** @brief Returns the result without copying it if the writer isn't needed anymore, it's empty then */
		Containers::String ToString() &&;
		/** @brief Forgets the result, but not the allocated memory, so the writer can be used again */
		void Clear() noexcept;

	private:
		enum class Level : std::uint8_t {
			None = 0,
			Object = 0x01,
			SingleLine = 0x02,
			HasItems = 0x04,
			IsAfterComment = 0x08
		};

		DEATH_PRIVATE_ENUM_FLAGS(Level);

		static constexpr std::size_t NoComma = std::size_t(-1);

		Implementation::JsonBuffer<char> _buffer;
		std::size_t _size;
		std::size_t _pendingComma;		// Position of a comma before a comment, it's removed if nothing else follows
		IO::Stream* _stream;
		Containers::SmallVector<Level, 16> _levels;
		Containers::String _indent;
		Containers::String _lineBreak;
		JsonWriteFlags _flags;
		bool _isAfterName;
		bool _hasFailed;

		static bool HasFlag(Level level, Level flag) noexcept {
			return ((level & flag) == flag);
		}
		bool HasFlag(JsonWriteFlags flag) const noexcept {
			return ((_flags & flag) == flag);
		}

		void WriteSigned(std::int64_t value);
		void WriteUnsigned(std::uint64_t value);
		void WriteLiteral(const char* data, std::size_t size);

		void Begin(char bracket, Level level);
		void End(char bracket);
		void BeforeItem();
		void BeforeValue();
		void AfterValue();
		void AppendLineBreak(std::size_t depth);
		void Append(const char* data, std::size_t size);
		void AppendCharacter(char c);
		char* ReserveSpace(std::size_t size);
		void AppendQuoted(Containers::StringView value);
		bool FlushBuffer();
	};

}}
