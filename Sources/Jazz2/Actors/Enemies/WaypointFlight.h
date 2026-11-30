#pragma once

#include "../../../Main.h"

#include "../../../nCine/Primitives/Vector2.h"

#include <IO/Stream.h>

using namespace Death::IO;
using namespace nCine;

namespace Jazz2
{
	class ILevelHandler;
}

namespace Jazz2::Actors::Enemies
{
	/**
		@brief Straight flight steered by the original Area ID events, as JJ2+ flies butterflies and the rocket turtle

		The flyer goes in a straight line through walls. The original event of each tile it enters steers it: an Area ID
		event (which the converter keeps as @ref EventType::PassthroughEvent) sets its heading (absolute or relative,
		turned around by chance), speed and a wait, wind pushes it aside and a float-up area lifts it.
	*/
	class WaypointFlight
	{
	public:
		/** @brief Creates a new instance */
		WaypointFlight();

		/** @brief Starts flying in a heading (0-7, 0 to the right, 2 down) at a speed in quarters of a pixel per tick, from a tile */
		void Start(std::int32_t heading, std::int32_t speed, Vector2i tile);
		/**
		 * @brief Moves by one frame, returns the new position
		 *
		 * @p pos and the result are in the coordinates of the game, whose objects are 1 px down and to the right of the
		 * ones of JJ2+ - the flight is in those.
		 */
		Vector2f Update(ILevelHandler* levelHandler, Vector2f pos, float timeMult);

		/** @brief Returns the heading in 1024 steps per turn, 0 is to the right and 256 down */
		std::int32_t GetAngle() const {
			return _angle;
		}
		/** @brief Returns the speed in pixels per tick */
		Vector2f GetSpeed() const {
			return _speedPerTick;
		}
		/** @brief Returns -1 if an event turned it to the left since the last call, 1 if to the right, 0 otherwise */
		std::int32_t TakeFacingChange();

		/** @brief Writes the state into a stream */
		void Serialize(Stream& dest) const;
		/** @brief Reads the state from a stream */
		void Deserialize(Stream& src, Vector2f pos);

	private:
		std::int32_t _angle;
		Vector2f _speedPerTick;
		Vector2f _pushPerTick;
		Vector2i _lastTile;
		float _waitTicks;
		std::int32_t _facingChange;

		static Vector2i GetTile(Vector2f pos);
		void OnEnteredTile(ILevelHandler* levelHandler, Vector2i tile, Vector2f& pos);
	};
}
