#include "PepperShot.h"
#include "../../ILevelHandler.h"
#include "../../Events/EventMap.h"
#include "../Explosion.h"
#include "../Player.h"

#include "../../../nCine/Base/Random.h"

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Weapons
{
	PepperShot::PepperShot()
		: _fireball(false)
	{
	}

	Task<bool> PepperShot::OnActivatedAsync(const ActorActivationDetails& details)
	{
		async_await ShotBase::OnActivatedAsync(details);

		_upgrades = details.Params[0];
		_fireball = (details.Params[1] != 0);
		_strength = ((_upgrades & 0x01) != 0 ? 2 : 1);

		SetState(ActorState::SkipPerPixelCollisions, true);
		SetState(ActorState::ApplyGravitation, false);

		async_await RequestMetadataAsync("Weapon/Pepper"_s);

		bool upgraded = ((_upgrades & 0x01) != 0);
		if (_fireball) {
			// As the bullet of the weapon of JJ2+ with a normal spread: 45 ticks, 70 powered up, it hurts by 2 or 3, drawn
			// translucent
			_timeLeft = (upgraded ? 70.0f : 45.0f) * TicksToFrames;
			_strength = (upgraded ? 3 : 2);
			SetAnimation((AnimState)(upgraded ? 3 : 2));
			_renderer.SetAlphaF(140.0f / 255.0f);
		} else {
			_timeLeft = 55.0f * TicksToFrames;
			SetAnimation(upgraded ? (AnimState)1 : AnimState::Idle);
			// The plain spray is drawn opaque, the powered-up one is additive
			if (upgraded) {
				_renderer.SetBlendingPreset(DrawableNode::BlendingPreset::Additive);
			}
		}
		PlayFireSfx("Fire"_s);

		async_return true;
	}

	EventType PepperShot::GetPersistentType() const
	{
		return EventType::WeaponPepper;
	}

	void PepperShot::GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const
	{
		ShotBase::GetPersistentParams(params);
		params[1] = (_fireball ? 1 : 0);
	}

	void PepperShot::OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft)
	{
		_owner = owner;
		SetFacingLeft(isFacingLeft);

		_gunspotPos = gunspotPos;

		float angleRel = angle * (isFacingLeft ? -1 : 1);

		// Both variants spray alike, each drop at its own speed - a fireball flies at the most a bullet does, 10 px a tick
		float baseSpeed = (_fireball ? 10.0f : (193.0f + float(Random().Next() % 128)) / 64.0f) * TickSpeedScale;
		float sinAngle, cosAngle;
		sincosApprox(angleRel, sinAngle, cosAngle);
		if (!_fireball) {
			// A drop takes the player's speed along and carries it on top once more, which fades
			SetCarriedSpeed(speed.X, true);
			speed.X = _carriedSpeedX;
		}
		_speed.X = (isFacingLeft ? -cosAngle : cosAngle) * baseSpeed + speed.X;
		_speed.Y = sinAngle * baseSpeed;

		_renderer.SetRotation(angle);
		_renderer.SetDrawEnabled(false);
	}

	void PepperShot::OnUpdate(float timeMult)
	{
		std::int32_t n = GetMovementSubstepCount(timeMult);
		TileCollisionParams params = { TileDestructType::Weapon, false, WeaponType::Pepper, _strength };
		for (std::int32_t i = 0; i < n && params.WeaponStrength > 0 && _health > 0; i++) {
			TryMovement(timeMult / n, params);
		}
		if (params.TilesDestroyed > 0) {
			if (auto* player = runtime_cast<Player>(_owner.get())) {
				player->AddScore(params.TilesDestroyed * 50);
			}
		}
		if (_health <= 0) {
			return;
		}
		if (params.WeaponStrength <= 0) {
			DecreaseHealth(INT32_MAX);
			return;
		}

		ShotBase::OnUpdate(timeMult);

		if (_fired < 255) {
			_fired++;
		}
		RevealPastMuzzle(_gunspotPos);
	}
	
	void PepperShot::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		if (_fired >= 2 && ((_upgrades & 0x1) != 0 || _fireball)) {
			auto& light = lights.emplace_back();
			light.Pos = _pos;
			light.Intensity = 1.0f;
			light.Brightness = 1.0f;
			light.RadiusNear = 4.0f;
			light.RadiusFar = 16.0f;
		}
	}

	bool PepperShot::OnPerish(ActorBase* collider)
	{
		Explosion::Create(_levelHandler, Vector3i((std::int32_t)(_pos.X + _speed.X), (std::int32_t)(_pos.Y + _speed.Y), _renderer.GetLayer() + 2), Explosion::Type::Pepper);

		return ShotBase::OnPerish(collider);
	}

	void PepperShot::OnHitWall(float timeMult)
	{
		DecreaseHealth(INT32_MAX);
	}

	void PepperShot::OnRicochet()
	{
		ShotBase::OnRicochet();

		_renderer.SetRotation(atan2Approx(_speed.Y, _speed.X));
	}
}