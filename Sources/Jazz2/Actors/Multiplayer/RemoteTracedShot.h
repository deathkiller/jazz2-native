#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "RemoteActor.h"
#include "../../Effects/EffectEvent.h"

namespace Jazz2::Actors::Multiplayer
{
	/**
		@brief Remote representation of a shot with a tracer, a smoke trail or burning drops in online session

		The owning shot draws its tracer, trail or drops through the procedural effects of the level, which the
		generic synchronization can't carry over, so they are drawn here again from the synchronized position. The
		tracer and the plasma replace the sprite as they do on the owner's side, the others are drawn along with it.
	*/
	class RemoteTracedShot : public RemoteActor
	{
		DEATH_RUNTIME_OBJECT(RemoteActor);

	public:
		/** @brief What the shot leaves behind */
		enum class Kind {
			Tracer,			/**< Glowing tail of a blaster shot */
			Trail,			/**< Smoke trail of a missile */
			Flame,			/**< Burning drops falling off a toaster flame */
			Plasma			/**< Blob of plasma of a lightning shield shot */
		};

		/** @brief Creates a new instance */
		RemoteTracedShot(Kind kind);

	protected:
		void OnUpdate(float timeMult) override;
		bool OnDraw(RenderQueue& renderQueue) override;

	private:
		Effects::EffectHandle _effect;
		// The animation whose timing was set, see OnUpdate()
		const Resources::GraphicResource* _timedAnimation;
		Kind _kind;
	};
}

#endif
