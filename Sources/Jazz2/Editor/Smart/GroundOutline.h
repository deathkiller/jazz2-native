#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../../nCine/Primitives/Vector2.h"

#include <Containers/ArrayView.h>
#include <Containers/SmallVector.h>

using namespace nCine;

namespace Jazz2::Editor
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Containers::ArrayView;
	using Death::Containers::SmallVector;
	using Death::Containers::SmallVectorImpl;
#endif

	/** @brief A tile of ground laid by hand, as its outline is found */
	struct GroundTile
	{
		/** @brief Position in the layer */
		Vector2i Cell;
		/** @brief Where it's solid, a row of pixels each, the lowest bit is the left one */
		std::uint32_t Rows[32];
		/** @brief Where something else is in front of it, its edges beside that aren't seen, so they stay where they are */
		std::uint32_t Hidden[32];
		/** @brief Sides it has graphics of an edge on, a bit for each @ref TerrainMaterial::Side */
		std::uint8_t Sides;
		/**
		 * @brief Pixels from each side where the edge there usually is, by @ref TerrainMaterial::Side, -1 if it isn't known
		 *
		 * The collision of a tile goes up and down a little, as grass and rocks do, the outline goes straight through that.
		 */
		std::int8_t Edges[4];
		/** @brief Most pixels it can be away from there */
		std::int8_t Uneven[4];
	};

	/** @brief A point of the outline of ground, with the piece of it that starts there */
	struct GroundPoint
	{
		/** @brief Position in pixels of the layer */
		Vector2f Pos;
		/** @brief Index of the tile the piece is of */
		std::int32_t Tile;
		/** @brief Whether there are graphics of an edge along the piece */
		bool HasGraphics;
	};

	/**
		@brief Outlines of ground laid by hand, so terrain can go on from it as from other terrain

		The outlines go around the solid pixels of the tiles, those the tiles have together aren't there. They go straight where
		the ground does, also along slopes, whose collision goes by steps of pixels. A piece never goes on into another tile
		along a flat edge, so it's known which tile it's of.
	*/
	class GroundOutline
	{
	public:
		GroundOutline() = delete;
		~GroundOutline() = delete;

		/** @brief Finds the outlines of tiles, each of them in a cell of its own, the solid side is on the right of an outline */
		static void Trace(ArrayView<const GroundTile> tiles, SmallVectorImpl<SmallVector<GroundPoint, 0>>& outlines);
	};
}

#endif
