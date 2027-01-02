#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include <Containers/Function.h>
#include <Containers/String.h>
#include <Containers/StringView.h>
#include <Core/Json/Json.h>

#include <cstdint>

namespace Jazz2::Editor
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Containers::Function;
	using Death::Containers::String;
	using Death::Containers::StringView;
	using Death::Json::JsonDocument;
	using Death::Json::JsonValue;
#endif

	/**
		@brief The rules of a tile set, `Tilesets/<name>.rules`

		A JSON object of parts the editor keeps for a tile set --- prefabs (see @ref TilePrefab), terrain rules (see
		@ref TerrainRules) and materials of terrain (see @ref TerrainMaterials). All of its format is described in
		@ref editor-terrain-format. It's looked for as tile sets are, the user content first, and saved into the user content.
		Each part is changed on its own, the others are kept as they are. A file that is there but can't be read (a
		syntax error, say) is never written over, it would lose all of its parts, and the previous file is kept as
		`.rules.bak` whenever one is written over.
	*/
	class RulesFile
	{
	public:
		/** @brief What reading the rules of a tile set found */
		enum class ReadResult : std::uint8_t {
			/** The tile set has no rules, an empty object */
			Missing,
			/** The rules were read */
			Ok,
			/** There is a file but it can't be read or isn't a JSON object, an empty object, it must not be written over */
			Unreadable
		};

		RulesFile() = delete;

		/** @brief Reads the rules of a tile set, the document is empty if it has none or they can't be read */
		static ReadResult TryRead(StringView tileSet, JsonDocument& doc);
		/** @brief Reads the rules of a tile set to be changed, an empty object if it has none or they can't be read */
		static ReadResult TryRead(StringView tileSet, JsonValue& doc);
		/** @brief Reads the rules of a tile set, the document is empty if it has none or they can't be read, returns `false` then */
		static bool Read(StringView tileSet, JsonDocument& doc);
		/** @brief Reads the rules of a tile set to be changed, an empty object if it has none or they can't be read, returns `false` then */
		static bool Read(StringView tileSet, JsonValue& doc);
		/**
		 * @brief Writes the rules of a tile set into the user content
		 *
		 * Returns `false` without writing anything if the rules that are there can't be read, see @ref ReadResult::Unreadable.
		 */
		static bool Write(StringView tileSet, const JsonValue& doc);
		/**
		 * @brief Writes the rules of a tile set only into the temporary file of @p path, see @ref Utils::AtomicFile::Stage()
		 *
		 * For rules that change together with other files, they're committed or discarded with them. Returns `false`
		 * as @ref Write() does, or if the file couldn't be written.
		 */
		static bool Stage(StringView tileSet, const JsonValue& doc, String& path);
		/**
		 * @brief Returns the text rules are written as
		 *
		 * Lists of tiles and records with one or two of them are on a single line, so a file is as short as if it was written
		 * by hand.
		 */
		static String ToText(const JsonValue& doc);
		/** @brief Returns a tile as the rules keep it, just its index unless it's flipped or of another tile set */
		static JsonValue MakeTile(std::uint16_t index, std::uint8_t flags, StringView tileSet);
		/**
		 * @brief Changes all tiles the rules refer to, returns whether any of them changed
		 *
		 * @p change gets the name of the tile set a tile is of, empty for the one the rules are of, and its index there, and
		 * returns its new index, 0 or less if it's gone. A tile of a material or of a prefab is empty then, so the others stay
		 * where they are.
		 */
		static bool ChangeTiles(JsonValue& doc, Function<std::int32_t(StringView, std::int32_t)>&& change);
		/** @brief Returns the path the rules of a tile set are saved to, in the user content, empty if there's none */
		static String GetWritablePath(StringView tileSet, bool create);
	};
}

#endif
