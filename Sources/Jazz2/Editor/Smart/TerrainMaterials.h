#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../Document/TerrainShapes.h"

namespace Death::Json
{
	class JsonElement;
	class JsonValue;
}

namespace Jazz2::Editor
{
	class SmartTileModel;
	class TerrainTiles;

	/**
		@brief Materials terrain can be drawn with, of a tile set

		They're found by how the levels use the tile set (see @ref SmartTileModel), nothing has to be set up: tiles that
		are solid all over and have others on all sides are the inside, tiles whose collision is flat on a side where the
		levels have nothing next to them are the edge on that side. Tiles the levels have next to each other are of the
		same material, so a tile set with more kinds of ground gives a material of each. Where two kinds touch along a long
		border, they're told apart by their tiles being beside each other more often than all tiles are on average, as long
		as both have a surface of their own. More kinds of surfaces on the same ground that only take turns give a material
		each too. Of the tiles that fit, those that go on one after another the most often are taken. Those made for the
		sides and the corners of islands are known by their pictures, which end in the air there, whether any level uses
		them or not. Low tiles that are nearly always outside of an edge, as the tops of snow or roots below a ceiling,
		belong to it.

		What the levels have in the inside here and there are its variations if it fits anywhere in it, and a tile that is
		hardly anywhere else than where a surface runs into a wall is an inner corner. Things on the ground are decorations,
		but not signs and poles, which make sense only where the level has them, nor parts of something larger, which the
		levels have the rest of beside them.

		Materials made by hand are kept in the rules of the tile set (see @ref RulesFile), as `"materials": [{ "name": ...,
		"fill": { "w": ..., "h": ..., "tiles": [{ "i": ..., "f": ..., "s": ... }] }, "variations": [{ "w": ..., "h": ...,
		"chance": ..., "tiles": [...] }], "top" | "bottom" | "left" | "right": { "n": ..., "r": ..., "o": ..., "random": ...,
		"depth": ..., "straight": ..., "turned": ..., "clipped": ..., "fitted": ..., "tiles": [...] }, "corners": { "tiles":
		[...] }, "upperCorners": { "tiles": [...] }, "lowerCorners": { "tiles": [...] }, "innerCorners": { "row": ...,
		"tiles": [...], "upper": [...] }, "angle": ..., "background": ..., "around": ..., "shadow": ..., "outline": ...,
		"animations": [{ "speed": ..., "tiles": [...] }], "decorations": [{ "w": ..., "h": ..., "hanging": ..., "chance": ...,
		"tiles": [...] }], "ground": { "tiles": [...], "sides": [...] } }]`. A tile without a flip and of the tile set itself
		can be just its index. They're before those found, which are left out if the rules have `"onlyMaterials": true`, as
		those of the tile sets of the game, whose materials come with it.
	*/
	class TerrainMaterials
	{
	public:
		/** @brief Most materials found */
		static constexpr std::int32_t MaxFound = 8;

		/** @brief A material and where it's from */
		struct Entry
		{
			/** @brief The material */
			TerrainMaterial Material;
			/** @brief Whether it was made by hand, it's in the rules of the tile set */
			bool IsCustom;
			/** @brief How often the levels use the tiles of its inside, of one that was found */
			std::uint32_t Usage;
		};

		/**
		 * @brief Finds the materials of the default tile set of a level and reads those made by hand
		 *
		 * Nothing is done if neither what the levels tell nor the rules nor the tile sets of the level changed since.
		 */
		void Update(TerrainTiles& tiles, const SmartTileModel& model);
		/** @brief Forgets all of them, the next @ref Update() makes them again, as after the rules were written */
		void Invalidate();
		/** @brief Returns the materials, those made by hand first, then those found by how often they're used */
		const SmallVector<Entry, 0>& GetEntries() const {
			return _entries;
		}
		/** @brief Returns the index of a material of the same graphics, or -1 */
		std::int32_t Find(const TerrainMaterial& material) const;
		/** @brief Returns the name of a material as it's shown */
		String GetLabel(std::int32_t index) const;
		/** @brief Returns a number that changes whenever the materials do */
		std::uint32_t GetRevision() const {
			return _revision;
		}

		/** @brief Finds materials by how the levels use the tile set */
		static void Detect(TerrainTiles& tiles, const SmartTileModel& model, SmallVectorImpl<Entry>& found);
		/**
		 * @brief Reads the materials made by hand for a tile set, tiles of tile sets the level doesn't have are left out
		 *
		 * Returns `true` if there are any and nothing else should be looked for.
		 */
		static bool Load(StringView tileSet, const LevelDocument& document, SmallVectorImpl<TerrainMaterial>& materials);
		/** @brief Adds the tiles a material is drawn with to its @ref TerrainMaterial::Ground, with the sides they're on */
		static void AddOwnGround(TerrainMaterial& material);
		/**
		 * @brief Writes the materials made by hand into the rules of a tile set, nothing if they can't be read, returns `false` then
		 *
		 * @p sources has the index of the material each of them was before among those in the rules, or was copied from, -1
		 * for a new one, see @ref Write().
		 */
		static bool Save(StringView tileSet, const LevelDocument& document, const SmallVectorImpl<TerrainMaterial>& materials, ArrayView<const std::int32_t> sources);
		/** @brief Reads materials as the rules of a tile set have them */
		static void Read(const LevelDocument& document, const Death::Json::JsonElement& list, SmallVectorImpl<TerrainMaterial>& materials);
		/**
		 * @brief Makes a list of materials for the rules of a tile set out of the one that's there
		 *
		 * Only what changed since they were read is written anew, the rest stays as it's stored, so tiles of tile sets the
		 * level doesn't have aren't lost.
		 */
		static Death::Json::JsonValue Write(const LevelDocument& document, const SmallVectorImpl<TerrainMaterial>& materials, ArrayView<const std::int32_t> sources, const Death::Json::JsonElement& stored);
		/** @brief Returns a name for a new material that neither any of the given ones nor terrain of the level has */
		static String GetUnusedName(const LevelDocument& document, const SmallVectorImpl<TerrainMaterial>& materials);

	private:
		SmallVector<Entry, 0> _entries;
		String _tileSet;
		std::uint64_t _key = 0;
		std::uint32_t _revision = 0;
	};
}

#endif
