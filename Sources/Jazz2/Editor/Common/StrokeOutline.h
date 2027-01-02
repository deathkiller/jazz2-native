#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "BezierRegion.h"

#include <memory>
#include <unordered_map>

namespace Jazz2::Editor
{
	/**
		@brief Outline around a stroke of a round brush, as when terrain is erased

		The stroke can cross itself as many times as it wants to, the outline never does. How far it is from the stroke is
		kept at places a few pixels from each other, only near the stroke, so going on is as fast however long the stroke is.
		Curves are put through where it's as far as the radius.
	*/
	class StrokeOutline
	{
	public:
		StrokeOutline();
		~StrokeOutline();

		/** @brief Starts another stroke of a radius in pixels */
		void Begin(float radius);
		/** @brief Goes on to a position, returns `false` if the stroke is there already */
		bool Add(Vector2f position);
		/** @brief Returns the radius in pixels */
		float GetRadius() const {
			return _radius;
		}
		/**
		 * @brief Makes the outline, what the stroke goes around is a hole in it
		 *
		 * Something tiny between two parts of the stroke belongs to it too. Returns `false` if there's no stroke.
		 */
		bool GetOutline(BezierRegion::Outline& outline) const;

	private:
		// Places on a side of a block of them
		static constexpr std::int32_t BlockSize = 32;

		struct Block
		{
			float Distances[BlockSize * BlockSize];
		};

		float _radius;
		// Pixels between the places
		float _step;
		bool _isEmpty;
		Vector2f _last;
		// By their positions
		std::unordered_map<std::uint64_t, std::unique_ptr<Block>> _blocks;

		// Distances farther than that aren't known
		float GetReach() const {
			return _radius + _step * 2.0f;
		}
		void AddPiece(Vector2f from, Vector2f to);
	};
}

#endif
