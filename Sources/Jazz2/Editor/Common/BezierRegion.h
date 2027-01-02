#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "BezierPath.h"

namespace Jazz2::Editor
{
	/**
		@brief Operations with the areas closed outlines go around, as joining and cutting shapes of terrain

		The outlines are cut at the points where they meet, and the parts needed are put together again, so curves stay the
		curves they were. A hole is a part of the outline around it, connected with it by an edge there and back, which has
		@ref TerrainEdgeStyle::None and isn't seen. Results are compared with what they should be, so an outline too
		tangled for this, as one that goes over itself, is refused and never comes out broken.
	*/
	namespace BezierRegion
	{
		/** @brief Nodes of an outline */
		using Outline = SmallVector<TerrainNode, 0>;

		/** @brief What is made of two areas */
		enum class Operation : std::uint8_t
		{
			Join,			/**< All that is in any of them */
			Cut				/**< What is in the first one but not in the second one */
		};

		/** @brief Returns the area a closed outline goes around in square pixels, negative if it goes counterclockwise */
		float GetSignedArea(ArrayView<const TerrainNode> nodes);
		/** @brief Returns whether two closed outlines meet, or one is inside of the other one */
		bool AreOverlapping(ArrayView<const TerrainNode> a, ArrayView<const TerrainNode> b);
		/**
		 * @brief Makes outlines of two closed ones, none if nothing is left
		 *
		 * Returns `false` if it can't be done with them.
		 */
		bool Combine(ArrayView<const TerrainNode> a, ArrayView<const TerrainNode> b, Operation operation, SmallVectorImpl<Outline>& results);
		/**
		 * @brief Cuts an outline or an open line along a straight line
		 *
		 * An outline is cut where the line goes all the way through it. Returns `false` if the line doesn't cut anything.
		 */
		bool Slice(ArrayView<const TerrainNode> nodes, bool closed, Vector2f from, Vector2f to, SmallVectorImpl<Outline>& results);
		/**
		 * @brief Makes outlines of loops that don't cross each other, those around the inside clockwise and holes counterclockwise
		 *
		 * Holes are connected with the loops around them. Returns `false` if some of them isn't in any.
		 */
		bool FromLoops(ArrayView<const Outline> loops, SmallVectorImpl<Outline>& results);
		/**
		 * @brief Moves nodes to where the tiles of a tile set fit along the edges without any change
		 *
		 * The edges there are so many pixels from the borders of the cells by @p edges, for each @ref TerrainMaterial::Side.
		 * How high a node is depends on whether the flatter one of the edges beside it faces up, and how far to the side on
		 * where the steeper one faces. Only a single node is moved if its index is given.
		 */
		void FitToCells(SmallVectorImpl<TerrainNode>& nodes, TerrainKind kind, const float (&edges)[TerrainMaterial::SideCount], std::int32_t index = -1);
		/** @brief Finds the edges that lead to holes and back, which aren't a part of what the outline looks like */
		void FindBridges(ArrayView<const TerrainNode> nodes, SmallVectorImpl<bool>& isBridge);
		/**
		 * @brief Changes a closed outline around a node as if holes weren't connected with it
		 *
		 * @p change gets the outline with the node, only the one the node is on if an edge to a hole ends there, and the
		 * index of the node in it. Returns what it did, `false` if the outline stays as it is.
		 */
		bool ChangeAround(SmallVectorImpl<TerrainNode>& nodes, std::int32_t index, Function<bool(Outline&, std::int32_t)>&& change);
		/** @brief Makes a closed outline of an open line and the same line moved by an offset */
		void CloseLine(SmallVectorImpl<TerrainNode>& nodes, Vector2f offset);
		/**
		 * @brief Makes an open line of the top of a closed outline, or of its bottom, from left to right
		 *
		 * Holes in it are gone. Returns `false` if it can't be done, the outline stays as it is then.
		 */
		bool OpenLine(SmallVectorImpl<TerrainNode>& nodes, bool isBottom);
	}
}

#endif
