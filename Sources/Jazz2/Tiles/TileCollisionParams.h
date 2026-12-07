#pragma once

#include "../../Main.h"
#include "TileDestructType.h"
#include "../WeaponType.h"

namespace Jazz2::Tiles
{
	/**
		@brief Describes how the object interacts and collides with the environment
		
		In/out parameter bundle passed to tile-map collision tests: it supplies the destruction type, movement
		direction/speed and weapon type/strength, and on return reports the number of tiles destroyed.
	*/
	struct TileCollisionParams
	{
		/** @brief Destruction type */
		TileDestructType DestructType;
		/** @brief Whether movement direction is downwards */
		bool Downwards;
		/** @brief Used weapon type */
		WeaponType UsedWeaponType;
		/** @brief Remaining weapon strength */
		std::int32_t WeaponStrength;
		/** @brief Movement speed */
		float Speed;
		/** @brief Centre of the column in which a fast vertical move breaks speed tiles, 0 for none */
		float SpeedColumnX;
		/** @brief Height a collapsing tile must be below to start collapsing, 0 for any */
		float CollapseAboveY;
		/** @brief Number of destroyed tiles */
		/*out*/ std::int32_t TilesDestroyed;
	};
}