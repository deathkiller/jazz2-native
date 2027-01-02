#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../Document/TerrainShapes.h"
#include "../../../nCine/Primitives/Rect.h"

namespace Jazz2::Editor
{
	/**
		@brief Geometry of outlines of straight lines and cubic Bézier curves, as terrain shapes have them

		An outline is a list of nodes, each with the edge to the next one, a closed one goes from the last node back to
		the first one. An edge is straight if neither of its two handles is there.
	*/
	namespace BezierPath
	{
		/** @brief Point of an outline taken as straight lines, see @ref Sample() */
		struct Point
		{
			/** @brief The position */
			Vector2f Pos;
			/** @brief Edge the line that starts here is of */
			std::int32_t Edge;
			/** @brief Where on the edge it is, from 0 to 1 */
			float T;
		};

		/** @brief Returns the node an edge ends at */
		inline const TerrainNode& GetEdgeEnd(ArrayView<const TerrainNode> nodes, std::int32_t edge)
		{
			return nodes[std::size_t(edge) + 1 < nodes.size() ? std::size_t(edge) + 1 : 0];
		}
		/** @brief Returns `true` if the edge between two nodes is straight */
		inline bool IsStraight(const TerrainNode& from, const TerrainNode& to)
		{
			return (from.Out == Vector2f(0.0f, 0.0f) && to.In == Vector2f(0.0f, 0.0f));
		}
		/** @brief Returns a point of the edge between two nodes, @p t from 0 to 1 */
		Vector2f GetPoint(const TerrainNode& from, const TerrainNode& to, float t);

		/**
		 * @brief Takes an outline as straight lines
		 *
		 * Curves are cut into pieces of a few pixels, always the same way for the same edge. The last point is the last
		 * node, or the first one again for a closed outline.
		 */
		void Sample(ArrayView<const TerrainNode> nodes, bool closed, SmallVectorImpl<Point>& points);
		/** @brief Returns the area around points */
		Rectf GetBounds(ArrayView<const Point> points);
		/** @brief Returns whether a position is inside of a closed outline */
		bool Contains(ArrayView<const Point> points, Vector2f position);
		/** @brief Finds the point of an outline nearest to a position, returns its distance, or a negative value without edges */
		float FindNearest(ArrayView<const TerrainNode> nodes, bool closed, Vector2f position, std::int32_t& edge, float& t);

		/**
		 * @brief Makes a closed outline of curves near points, as far from them as a tolerance at most
		 *
		 * The points go around it, more of them than there should be nodes. Nodes are where the outline turns sharply, and
		 * where a single curve wouldn't be near enough to all of the points.
		 */
		void Fit(ArrayView<const Vector2f> points, float tolerance, SmallVectorImpl<TerrainNode>& nodes);

		/** @brief Adds a node onto an edge without changing the outline, returns its index */
		std::int32_t InsertNode(SmallVectorImpl<TerrainNode>& nodes, std::int32_t edge, float t);
		/** @brief Moves a handle of a node, relative to it, the other one follows it as the kind of the node wants it */
		void SetHandle(TerrainNode& node, bool isOut, Vector2f handle);
		/** @brief Changes the kind of a node, a corner has no handles, any other one gets them by its neighbors if it had none */
		void SetNodeKind(SmallVectorImpl<TerrainNode>& nodes, bool closed, std::int32_t index, TerrainNodeKind kind);
		/** @brief Bends an edge so its point at @p t goes through a position, a straight one becomes a curve */
		void BendEdge(SmallVectorImpl<TerrainNode>& nodes, std::int32_t edge, float t, Vector2f position);

		/** @brief Returns by how much an outline turns at a node in radians, 0 if it goes straight on or ends there */
		float GetTurn(ArrayView<const TerrainNode> nodes, bool closed, std::int32_t index);
		/** @brief Returns how far along both of its edges a corner can be rounded, 0 if it can't be */
		float GetMaxRounding(ArrayView<const TerrainNode> nodes, bool closed, std::int32_t index);
		/**
		 * @brief Rounds a corner, it's replaced by two nodes with an arc between them
		 *
		 * The arc starts and ends @p distance pixels from the corner along its edges. It's a part of a circle between
		 * straight edges, and goes on smoothly from curved ones. Returns `false` if the corner can't be rounded.
		 */
		bool RoundCorner(SmallVectorImpl<TerrainNode>& nodes, bool closed, std::int32_t index, float distance);
	}
}

#endif
