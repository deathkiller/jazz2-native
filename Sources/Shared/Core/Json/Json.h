#pragma once

/** @file
	@brief Forward declarations and common types of the @ref Death::Json namespace
*/
/** @namespace Death::Json
	@brief Reading, writing and editing of JSON

	Each class can be used on its own, so an application that only reads JSON doesn't have to contain the rest:

	-   @ref JsonDocument reads a whole text and gives fast read-only access to its values, it's the best choice for
		files that are only loaded
	-   @ref JsonValue is a value that can be changed, for data that are built or modified in memory
	-   @ref JsonWriter writes JSON directly to a string or a stream, without building anything in memory
	-   @ref JsonReader goes through a text or a stream value by value, for documents too large to be kept in memory
	-   @ref JsonLinesReader reads JSON Lines, one value per line
	-   @ref JsonEditor changes values in an existing text and keeps its comments, order and formatting

	Nothing here throws. Wrong input is reported by the return value, see @ref JsonError, and a value of an unexpected type
	gives the default passed to the getter.
*/

#include "../../Common.h"
#include "../../Containers/Containers.h"
#include "../../Containers/String.h"

namespace Death { namespace Json {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	class JsonDocument;
	class JsonEditor;
	class JsonElement;
	class JsonLinesReader;
	class JsonReader;
	class JsonValue;
	class JsonWriter;

	/** @brief Type of a JSON value */
	enum class JsonType : std::uint8_t
	{
		/** @brief `null`, returned also for a value that doesn't exist */
		Null,
		/** @brief `true` or `false` */
		Bool,
		/** @brief Number */
		Number,
		/** @brief String */
		String,
		/** @brief Array, an ordered list of values */
		Array,
		/** @brief Object, an ordered list of named values */
		Object
	};

	/** @brief What is accepted besides strict JSON, supports a bitwise combination of its member values */
	enum class JsonReadFlags : std::uint8_t
	{
		/** @brief Only what RFC 8259 allows */
		None = 0,
		/** @brief `//` comments to the end of the line and `/ * * /` comments */
		AllowComments = 0x01,
		/** @brief A comma after the last item of an array or an object */
		AllowTrailingCommas = 0x02,
		/** @brief Control characters in strings, including raw line breaks and tabs. It has no effect in @ref JsonLinesReader. */
		AllowControlCharacters = 0x04,
		/**
			@brief Text that isn't valid UTF-8

			Invalid bytes are kept as they are, an escaped half of a surrogate pair is replaced with U+FFFD. The text isn't
			checked at all with this flag.
		*/
		AllowInvalidUtf8 = 0x08,
		/**
			@brief Remember where the values are in the text

			It's needed only for @ref JsonElement::GetPosition() and @ref JsonElement::GetRawText(), each value takes another 8 bytes.
		*/
		KeepPositions = 0x10,

		/** @brief Everything that is commonly found in files written by hand, such as configuration files */
		Relaxed = AllowComments | AllowTrailingCommas | AllowControlCharacters | AllowInvalidUtf8
	};

	DEATH_ENUM_FLAGS(JsonReadFlags);

	/** @brief Reason why a text can't be read */
	enum class JsonErrorCode : std::uint8_t
	{
		/** @brief No error */
		None,
		/** @brief There is no value in the text */
		Empty,
		/** @brief The text ends too early */
		UnexpectedEnd,
		/** @brief Something else than a value is where a value should be */
		ValueExpected,
		/** @brief Something else than a name of a member is where the name should be */
		NameExpected,
		/** @brief There is no colon after a name */
		ColonExpected,
		/** @brief There is no comma or closing bracket after an item */
		CommaExpected,
		/** @brief Something else follows after the end of the value */
		ExtraData,
		/** @brief Malformed number */
		InvalidNumber,
		/** @brief Malformed escape sequence in a string */
		InvalidEscape,
		/** @brief Control character in a string, see @ref JsonReadFlags::AllowControlCharacters */
		ControlCharacter,
		/** @brief The text isn't valid UTF-8, see @ref JsonReadFlags::AllowInvalidUtf8 */
		InvalidUtf8,
		/** @brief Comment without its end */
		UnterminatedComment,
		/** @brief Too many nested arrays and objects, see @ref MaxJsonDepth */
		TooDeep,
		/** @brief The text or a string in it is too large */
		TooLarge,
		/** @brief There isn't enough memory */
		OutOfMemory,
		/** @brief The stream can't be read */
		ReadFailed
	};

	/** @brief The deepest nesting of arrays and objects that can be read */
	constexpr std::int32_t MaxJsonDepth = 256;

	/** @brief Describes why and where a text can't be read */
	struct JsonError
	{
		/** @brief Reason, @ref JsonErrorCode::None if there's no error */
		JsonErrorCode Code;
		/** @brief Line, starting from 1 */
		std::uint32_t Line;
		/** @brief Column in bytes, starting from 1 */
		std::uint32_t Column;
		/** @brief Offset from the beginning of the text in bytes */
		std::uint64_t Offset;

		constexpr JsonError() noexcept
			: Code(JsonErrorCode::None), Line(0), Column(0), Offset(0) {}

		/** @brief Returns `true` if there is an error */
		constexpr explicit operator bool() const noexcept {
			return (Code != JsonErrorCode::None);
		}

		/** @brief Returns description of the reason, without the position */
		Containers::StringView GetMessage() const noexcept;
		/** @brief Returns description of the error with its line and column, for example `line 3, column 7: Expected a value` */
		Containers::String ToString() const;
	};

	namespace Implementation
	{
		class JsonParser;
		class JsonScanner;

		/** @brief Getters shared by @ref JsonElement and @ref JsonValue, all are based on the few that the class @p T has */
		template<class T> class JsonGetters;
	}

}}
