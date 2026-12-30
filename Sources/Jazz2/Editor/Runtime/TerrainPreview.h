#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../Smart/TerrainTiles.h"

#include <unordered_map>

namespace Jazz2::Tiles
{
	class TileMap;
}

namespace Jazz2::Editor
{
	/**
		@brief Shows images in the shown level as tiles the level doesn't have yet

		As terrain while it's dragged. The shown level gets transparent tiles after the last tile of the level, the images
		are drawn into them. An image that was shown the last time too keeps its tile, so only those that changed are drawn.
		If there aren't enough tile IDs before the animated tiles, as in most of the original levels, those are moved in the
		shown level.
	*/
	class TerrainPreview
	{
	public:
		/** @brief Most images shown at once */
		static constexpr std::int32_t MaxImages = 2048;

		/** @brief Forgets which tiles the images are in, after the tiles of the shown level could have changed */
		void Invalidate();
		/** @brief Starts showing other images, tiles of those shown the last time are free for them */
		void Begin(const LevelDocument& document, Tiles::TileMap& tileMap);
		/** @brief Draws an image into a tile and returns its tile ID, or -1 if there's no room for it */
		std::int32_t Put(Tiles::TileMap& tileMap, const TerrainImage& image);

	private:
		struct Slot
		{
			std::uint64_t Hash;
			// When it was shown the last time, see _round
			std::uint32_t Round;
		};

		// The shown level the images are in, and the first tile ID after its tiles
		const Tiles::TileMap* _tileMap = nullptr;
		std::int32_t _firstId = 0;
		std::uint32_t _round = 0;
		std::size_t _nextFree = 0;
		SmallVector<Slot, 0> _slots;
		std::unordered_map<std::uint64_t, std::size_t> _slotsByHash;
	};
}

#endif
