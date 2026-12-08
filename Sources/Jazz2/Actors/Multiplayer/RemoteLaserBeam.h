#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "RemoteActor.h"

namespace Jazz2::Actors::Multiplayer
{
	/**
		@brief Remote representation of the beam of the laser shield in online session
		
		The beam has no sprite, it's only a row of light the owning actor emits, so the light is replayed here for as
		long as the beam lasts, along the direction reconstructed from the synchronized facing and rotation.
	*/
	class RemoteLaserBeam : public RemoteActor
	{
		DEATH_RUNTIME_OBJECT(RemoteActor);

	public:
		/** @brief Creates a new instance */
		RemoteLaserBeam();

	protected:
		void OnUpdate(float timeMult) override;
		void OnEmitLights(SmallVectorImpl<LightEmitter>& lights) override;

	private:
		// Ticks since the beam was created, the light goes out on time even if the server's removal comes late
		float _age;
	};
}

#endif
