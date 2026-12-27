#pragma once

/** @file
	@brief Class @ref Death::Json::JsonLinesReader
*/

#include "Json.h"
#include "JsonDocument.h"
#include "Implementation/JsonScanner.h"
#include "../../Containers/StringView.h"

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	/**
		@brief Reads JSON Lines, where each line is a separate JSON value

		@section Json-JsonLinesReader-usage Usage

		@code{.cpp}
		JsonLinesReader reader{*fs::Open("Service.jsonl"_s, FileAccess::Read)};
		while (reader.Read()) {
			if (reader.IsValid()) {
				AddMessage(reader["time"_s].AsString(), reader["message"_s].AsString());
			} else {
				AddRawMessage(reader.GetText());
			}
		}
		@endcode

		A line that isn't valid doesn't affect the others, the reader always continues with the next one. Empty lines are skipped.
		A line break always ends the line, so raw control characters in strings are never valid here.
		Everything returned by the reader is valid until the next line is read. Memory is allocated only once and only for the longest
		line, so there's no limit for size of the whole text, and it's much faster than to parse each line separately.

		Lines can be written with @ref JsonWriter and @ref JsonWriteFlags::Lines.
	*/
	class JsonLinesReader
	{
	public:
		/** @brief Creates a reader of a text, it has to stay valid as long as the reader is used */
		explicit JsonLinesReader(Containers::StringView text, JsonReadFlags flags = JsonReadFlags::None);
		/** @brief Creates a reader of a stream, it has to exist as long as the reader is used */
		explicit JsonLinesReader(IO::Stream& stream, JsonReadFlags flags = JsonReadFlags::None);
		~JsonLinesReader();

		JsonLinesReader(const JsonLinesReader&) = delete;
		JsonLinesReader& operator=(const JsonLinesReader&) = delete;

		/** @brief Reads the next line, returns `false` if there are no more lines or the stream can't be read, see @ref HasFailed() */
		bool Read();

		/** @brief Returns `true` if the line is valid JSON */
		bool IsValid() const noexcept {
			return _document.IsValid();
		}
		/** @brief Returns why the line isn't valid, the position is relative to the whole text */
		const JsonError& GetError() const noexcept {
			return _error;
		}
		/** @brief Returns `true` if reading ended before the end of the text */
		bool HasFailed() const noexcept {
			return _hasFailed;
		}

		/** @brief Returns the value on the line, it doesn't exist if the line isn't valid */
		JsonElement GetRoot() const noexcept {
			return _document.GetRoot();
		}
		/** @brief Returns a member of the object on the line, see @ref JsonElement::operator[](Containers::StringView) const */
		JsonElement operator[](Containers::StringView name) const noexcept {
			return _document.GetRoot()[name];
		}

		/** @brief Returns the text of the line without white space around it, also if it isn't valid */
		Containers::StringView GetText() const noexcept {
			return Containers::StringView{_scanner.GetText() + _textBegin, _textEnd - _textBegin};
		}
		/** @brief Returns number of the line, starting from 1 */
		std::uint64_t GetLineNumber() const noexcept {
			return _lineNumber;
		}
		/** @brief Returns offset of @ref GetText() from the beginning of the whole text in bytes */
		std::uint64_t GetOffset() const noexcept {
			return _scanner.GetBase() + _textBegin;
		}
		/** @brief Returns `true` if there's a line break after the line, otherwise it may be still incomplete */
		bool HasLineBreak() const noexcept {
			return _hasLineBreak;
		}

	private:
		Implementation::JsonScanner _scanner;
		JsonDocument _document;
		std::size_t _textBegin;				// Position of the current line in the scanner
		std::size_t _textEnd;
		std::uint64_t _lineOffset;			// Beginning of the current line, including white space
		std::uint64_t _nextLineOffset;		// Valid only if there's a line break
		std::uint64_t _lineNumber;
		bool _hasLineBreak;
		bool _hasFailed;
		JsonError _error;

		explicit JsonLinesReader(JsonReadFlags flags);

		void SetError(JsonErrorCode code, std::uint64_t offset);
		std::size_t GetPosition(std::uint64_t offset) const noexcept;
	};

}}
