#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "RemoteActor.h"

namespace Jazz2::Actors::Multiplayer
{
	/**
		@brief Remote representation of an explosion in online session
		
		The server doesn't know what its peers draw, so every peer that has procedural effects enabled makes the effect
		of the explosion itself and hides the sprite, see @ref Explosion::CreateEffect().
	*/
	class RemoteExplosion : public RemoteActor
	{
		DEATH_RUNTIME_OBJECT(RemoteActor);

	public:
		/** @brief Creates a new instance */
		RemoteExplosion();

		void AssignMetadata(std::uint8_t flags, ActorState state, StringView path, AnimState anim, float rotation, float scaleX, float scaleY, ActorRendererType rendererType, DrawableNode::BlendingPreset blendingPreset) override;

	protected:
		bool OnDraw(RenderQueue& renderQueue) override;

	private:
		// Procedural effects were spawned instead of the sprite
		bool _isEffectDrawn;
	};
}

#endif
