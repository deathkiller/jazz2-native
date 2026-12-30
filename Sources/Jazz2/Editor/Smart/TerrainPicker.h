#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../Document/TerrainShapes.h"

#include <unordered_map>

namespace Jazz2::Editor
{
	class SmartTileModel;
	class TileShapes;

	/**
		@brief Lays a terrain shape with tiles of the tile set only, no tiles are made for it

		The cells the outline goes through get pieces of ground of the tile set whose collision mask follows it the closest
		(see @ref TileShapes), preferring those the levels use so. Those inside and around are chosen by their neighbors (see
		@ref SmartTileModel). Ground below a line is filled down to the ground that's there.

		@p getTile returns the tile a cell of the layer has without the shape, @p isPinned whether a cell isn't to be
		changed. The tiles are added to @p laid by the keys of their cells (see @ref ToolMath::ToCellKey()).
	*/
	void LayExistingTiles(const TerrainShape& shape, const DocumentLayer& layer, Function<TileRef(Vector2i)>&& getTile, Function<bool(Vector2i)>&& isPinned,
		SmartTileModel& model, const TileShapes& shapes, std::unordered_map<std::uint64_t, TileRef>& laid);
}

#endif
