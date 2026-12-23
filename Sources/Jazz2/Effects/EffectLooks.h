#pragma once

#include "../../Main.h"

namespace Jazz2::Effects
{
	/**
		@brief Colors of a procedural effect
		
		Each look is a gradient of the level palette, from the brightest entry to the darkest, so the effects follow the
		palette of the level as the sprites do (see @ref EffectSystem::GetLookColor()).
	*/
	enum class EffectLook : std::uint8_t
	{
		Fire,				/**< Yellow to red, blaster shots, sparks and flames */
		FireUpgraded,		/**< Hotter @ref Fire, upgraded blaster shots */
		Volt,				/**< White to blue, lightning */
		Frost,				/**< White to cold gray, ice */
		Smoke,				/**< Warm gray */
		Steel,				/**< Cold gray, grit and dust */
		Violet,				/**< Purple accent of electric effects */
		Charcoal,			/**< Burnt remains */
		Plasma,				/**< White to green, plasma of the lightning shield */
		Dust,				/**< Warm brown, dust of crates and walls */
		Crimson,			/**< Yellow to deep red, explosions of RF missiles */

		Count				/**< Number of looks */
	};

	/** @brief Number of entries of every gradient of @ref EffectLook */
	static constexpr std::int32_t LookRampSize = 8;
}
