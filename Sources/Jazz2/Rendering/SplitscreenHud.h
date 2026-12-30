#pragma once

#include "../../Main.h"

#include "../../nCine/Primitives/Rect.h"
#include "../../nCine/Primitives/Vector2.h"

#include <Containers/ArrayView.h>

using namespace Death::Containers;
using namespace nCine;

// Included only by SplitscreenLayout.h, which defines it
#if defined(WITH_DYNAMIC_SPLITSCREEN) || defined(DOXYGEN_GENERATING_OUTPUT)

namespace Jazz2::Rendering
{
	/** @brief Part of the HUD of a player that is placed on its own, see @ref SplitscreenHud */
	enum class HudElement : std::uint8_t
	{
		Score,			/**< Score or what the game mode shows instead, preferably in the top left corner */
		Health,			/**< Hearts, preferably in the top right corner */
		Lives,			/**< Character and its lives, preferably in the bottom left corner */
		Weapon,			/**< Current weapon and its ammo, preferably in the bottom right corner */

		Count			/**< Count of parts */
	};

	/**
		@brief Places the HUD of a player into a cell of the splitscreen

		The cell can have any convex shape, so a corner of the screen the HUD is usually in doesn't have to belong to it.
		Every part is placed along the edges of the screen, never next to the middle, as close to its usual corner as it can
		be without getting over a line or another part. It stays there as long as possible, because the lines turn with
		every move of the players.

		All positions are in pixels of the HUD.

		@partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
	*/
	class SplitscreenHud
	{
	public:
		/** @{ @name Constants */

		/** @brief Number of parts of the HUD */
		static constexpr std::int32_t ElementCount = (std::int32_t)HudElement::Count;
		/** @brief Maximum number of areas taken by what is shown only once for all players */
		static constexpr std::int32_t MaxSharedAreas = 2;

		/** @} */

		/** @brief Side of the cell, which is everything up to the limit in the direction of the normal */
		struct Side
		{
			/** @brief Direction out of the cell, its length is 1 */
			Vector2f Normal;
			/** @brief Distance of the side from the origin in the direction of the normal */
			float Limit;
			/** @brief Whether there's a line, the HUD keeps a distance from it */
			bool IsLine;
		};

		/** @brief Creates a new instance */
		SplitscreenHud();

		/** @brief Forgets the current places, the next update isn't eased */
		void Reset();
		/**
		 * @brief Updates the places to the current cell
		 *
		 * @param screen     Part of the screen the HUD can be in, it's placed along its edges
		 * @param bounds     The smallest rectangle around the cell
		 * @param sides      Sides of the cell that aren't edges of the screen
		 * @param shared     Areas that are already taken, whatever cell they are in, empty ones are ignored
		 * @param sizes      Sizes of all parts, zero if a part isn't shown
		 * @param isNewCell  Whether the cell is another one, not only changed by a move of the players
		 * @param timeMult   Time multiplier of the frame
		 */
		void Update(const Rectf& screen, const Rectf& bounds, ArrayView<const Side> sides, ArrayView<const Rectf> shared, ArrayView<const Vector2f> sizes, bool isNewCell, float timeMult);
		/**
		 * @brief Places all parts together into a corner of the screen, whatever the cell is
		 *
		 * They are arranged as on the whole screen, only in the smallest rectangle they fit into.
		 */
		void UpdateInCorner(const Rectf& screen, bool isRight, bool isBottom, ArrayView<const Vector2f> sizes, float timeMult);
		/** @brief Returns the size of the rectangle used by @ref UpdateInCorner() */
		static Vector2f GetCornerSize(ArrayView<const Vector2f> sizes);
		/** @brief Only moves the parts to where they already should be, while the cell isn't known */
		void Ease(float timeMult);

		/** @brief Returns the area of a part, empty if it isn't shown */
		Rectf GetArea(HudElement element) const {
			return _shown[(std::int32_t)element];
		}

	private:
		// Distance from the lines when a part is placed, and the smallest one until it has to be placed again
		static constexpr float LineMargin = 24.0f;
		static constexpr float MinLineMargin = 2.0f;
		static constexpr float Gap = 2.0f;
		// The order of parts in a column matters more than on which side they are
		static constexpr float VerticalWeight = 3.0f;
		// How much closer to the corners all parts together have to get until they are placed again
		static constexpr float MaxCostDifference = 80.0f;
		// And for how long in frames at 60 FPS, a jump is shorter
		static constexpr float BetterDuration = 60.0f;
		static constexpr float Speed = 0.18f;
		// Height of the upper row in a corner, so the lower one doesn't move with timers of power-ups
		static constexpr float MinRowHeight = 24.0f;

		struct Cell
		{
			Rectf Screen;
			Rectf Bounds;
			ArrayView<const Side> Sides;
			ArrayView<const Rectf> Shared;
		};

		Rectf _targets[ElementCount];
		Rectf _shown[ElementCount];
		float _betterTime;

		static float GetCost(const Cell& cell, std::int32_t element, const Rectf& area);
		static bool FindPlace(const Cell& cell, std::int32_t element, Vector2f size, float margin, ArrayView<const Rectf> placed, Rectf& area);
		// Parts that already have an area stay there, returns the cost of all of them
		static float PlaceAll(const Cell& cell, ArrayView<const Vector2f> sizes, Rectf(&areas)[ElementCount]);
		// Areas of parts that can stay where they are, the others are empty
		void GetStaying(const Cell& cell, ArrayView<const Vector2f> sizes, Rectf(&areas)[ElementCount]) const;
	};
}

#endif
