#include "RemoteLaserBeam.h"

#if defined(WITH_MULTIPLAYER)

#include "../Weapons/ShieldLaserShot.h"

namespace Jazz2::Actors::Multiplayer
{
	RemoteLaserBeam::RemoteLaserBeam()
		: _age(0.0f)
	{
	}

	void RemoteLaserBeam::OnUpdate(float timeMult)
	{
		RemoteActor::OnUpdate(timeMult);

		_age += timeMult / Weapons::ShotBase::TicksToFrames;
	}

	void RemoteLaserBeam::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		RemoteActor::OnEmitLights(lights);

		if (_age < Weapons::ShieldLaserShot::LifeTicks) {
			// Mirrors ShieldLaserShot::OnFire(), backwards when facing left
			float sinRot, cosRot;
			sincosApprox(_renderer.GetRotation(), sinRot, cosRot);
			Vector2f dir = (IsFacingLeft() ? Vector2f(-cosRot, -sinRot) : Vector2f(cosRot, sinRot));
			Weapons::ShieldLaserShot::EmitBeamLights(lights, _pos, dir, Weapons::ShieldLaserShot::GetLightReach(_levelHandler, _pos, dir));
		}
	}
}

#endif
