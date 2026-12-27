#pragma once

#if defined(WITH_EDITOR) || defined(WITH_LEVEL_PACKS) || defined(WITH_MULTIPLAYER) || defined(WITH_ANGELSCRIPT_TOOLS) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <Containers/StringView.h>
#include <Core/Json/Json.h>

namespace Jazz2::Utils
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Containers::StringView;
	using Death::Json::JsonDocument;
	using Death::Json::JsonValue;
#endif

	/**
		@brief Reads and writes JSON files that hold a single object

		Editor settings, shortcuts, rules of tile sets and level pack manifests are JSON objects, read whole into memory and written through
		@ref AtomicFile, tab-indented so they can be edited by hand. Comments and trailing commas are allowed in them.
	*/
	class JsonFile
	{
	public:
		/** @brief What reading a file found */
		enum class ReadResult : std::uint8_t {
			/** There's no file, or it's empty */
			Missing,
			/** The file was read */
			Ok,
			/** There is a file but it can't be read or isn't a JSON object */
			Unreadable
		};

		JsonFile() = delete;

		/**
		 * @brief Reads a file holding a JSON object
		 *
		 * @param path      File to read
		 * @param document  Receives the content, it's empty unless the file was read
		 * @param maxSize   Largest file that is read, a larger one is @ref ReadResult::Unreadable
		 * @param what      Names the file in the log, as "Editor settings"
		 *
		 * Why a file that is there can't be read is logged.
		 */
		static ReadResult Read(StringView path, JsonDocument& document, std::int64_t maxSize, StringView what);
		/** @brief Reads a file holding a JSON object into a value that can be changed, it's an empty object unless the file was read */
		static ReadResult Read(StringView path, JsonValue& value, std::int64_t maxSize, StringView what);
		/** @brief Writes a value into a file, tab-indented, for the rest of the parameters see @ref AtomicFile::Write() */
		static bool Write(StringView path, const JsonValue& value, bool keepBackup = false, bool isPrivate = false);
		/** @brief Writes a value only into the temporary file of @p path, see @ref AtomicFile::Stage() */
		static bool Stage(StringView path, const JsonValue& value);
	};
}

#endif
