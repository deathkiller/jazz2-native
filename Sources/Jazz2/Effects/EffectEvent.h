#pragma once

#include "EffectLooks.h"

#include "../../nCine/Primitives/Vector2.h"

using namespace nCine;

namespace Jazz2::Actors
{
	class ActorBase;
}

namespace Jazz2::Effects
{
	/**
		@brief Handle of an effect attached to an object, see @ref EffectSystem
		
		A value-initialized handle refers to nothing. A handle whose effect is gone (the system was cleared) is ignored.
	*/
	struct EffectHandle
	{
		/** @brief Slot of the effect */
		std::uint16_t Index;
		/** @brief Generation of the slot, `0` for no effect */
		std::uint16_t Generation;
	};

	/** @brief Kind of a one-shot effect, see @ref EffectEvent */
	enum class EffectKind : std::uint8_t
	{
		Ricochet,			/**< Shot glancing off a wall or an object */
		MuzzleFlash,		/**< Flash, sparks and smoke of a fired weapon */
		MuzzleSmoke,		/**< Smoke of a fired weapon whose flash is a sprite */

		// Explosions, never sent - every peer makes them of the explosion itself (see Actors::Explosion::CreateEffect())
		Pop,				/**< Tiny star of dust */
		SmokePuff,			/**< Puff of smoke that curls apart */
		SmokePoof,			/**< Billowing cloud that breaks up */
		HitPuff,			/**< Flash of fire that leaves a small rising cloud */
		FireBurst,			/**< Burst of flames and sparks that leaves smoke */
		Fireball,			/**< Ball of fire that swells and tears apart */
		Flare,				/**< Small flare that curls away */
		Splash				/**< Crown of water and ripples on the surface */
	};

	/**
		@brief One-shot procedural effect
		
		Goes through @ref ILevelHandler::HandleCreateEffect(), which spawns it locally and sends it to remote peers.
	*/
	struct EffectEvent
	{
		/** @brief Kind of the effect */
		EffectKind Kind;
		/** @brief Colors of the effect */
		EffectLook Look;
		/** @brief Depth of the effect */
		std::uint16_t Depth;
		/** @brief Position of the effect */
		Vector2f Pos;
		/** @brief Direction the shot flew in before the ricochet, or the direction of the effect, in radians */
		float AngleIn;
		/** @brief Direction the shot glanced off to (ricochet), in radians */
		float AngleOut;
		/** @brief Size of the effect, `1.0f` is the default */
		float Scale;
		/** @brief Actor the effect stays attached to (muzzle flash), or `nullptr` */
		Actors::ActorBase* Anchor;
	};
}
