#pragma once

#include "JsonScanner.h"

namespace Death { namespace Json { namespace Implementation {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	// Result of a scalar that was found in the text
	struct JsonScalar
	{
		std::uint64_t Item;
		const char* End;
		JsonErrorCode Code;
	};

	// Second step of the reading, it checks the grammar and creates items of a document from the tokens found by the scanner
	class JsonParser
	{
	public:
		JsonParser() = delete;

		// Parses one value whose first token was already taken from the scanner. `position` of the token is changed to position of the last
		// token of the value after success, and the document references the text in the scanner. If `isWholeText` is set, the value
		// is expected to continue until the end of the text.
		static bool ParseValue(JsonScanner& scanner, JsonDocument& document, std::size_t& position, bool isWholeText = false);

		// Parses a number or a literal
		static JsonScalar ParseScalar(const char* text, std::size_t size, std::size_t tailStart, std::size_t position, std::size_t origin, bool withComments) noexcept;

		// Decodes a string with escape sequences. `start` is the first character of the string and `position` is the token with the first
		// backslash, it will be the closing quote then. Both are adjusted if the scanner had to drop something, also `origin`,
		// which is where the text has to be kept from, even after a failure. The result is appended to `output`.
		static JsonErrorCode DecodeString(JsonScanner& scanner, std::size_t& start, std::size_t& position, std::size_t& origin,
			JsonBuffer<char>& output, std::size_t& outputSize, std::size_t& errorPosition);

		// Creates an error, the scanner may already know about an earlier one. `begin` is where the
		// value that was read begins, invalid text before it was skipped and isn't reported.
		static JsonError MakeError(JsonScanner& scanner, JsonErrorCode code, std::size_t begin, std::size_t position);

	private:
		struct Context;

		template<bool KeepPositions> static bool ParseValueImplementation(JsonScanner& scanner, JsonDocument& document, std::size_t& currentPosition, bool isWholeText);
	};

}}}
