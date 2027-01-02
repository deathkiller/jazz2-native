#include "BouncerShot.h"
#include "../../ILevelHandler.h"
#include "../Player.h"
#include "../Explosion.h"

#include "../../../nCine/Base/FrameTimer.h"
#include "../../../nCine/Base/Random.h"
#include "../../../nCine/CommonConstants.h"

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Weapons
{
	BouncerShot::BouncerShot()
		: _bounceWait(0.0f), _bounces(0)
	{
	}

	Task<bool> BouncerShot::OnActivatedAsync(const ActorActivationDetails& details)
	{
		async_await ShotBase::OnActivatedAsync(details);

		_upgrades = details.Params[0];

		// It moves and falls on its own, see OnUpdate()
		SetState(ActorState::ApplyGravitation, false);

		async_await RequestMetadataAsync("Weapon/Bouncer"_s);

		AnimState state = AnimState::Idle;
		_timeLeft = 107.0f * TicksToFrames;
		if ((_upgrades & 0x1) != 0) {
			_strength = 2;
			state |= (AnimState)1;
			_horizontalSpeedLimit = _verticalSpeedLimit = 6.0f * TickSpeedScale;
			PlayFireSfx("FireUpgraded"_s, 1.0f, 0.5f);
		} else {
			_strength = 1;
			_horizontalSpeedLimit = 8.0f * TickSpeedScale;
			_verticalSpeedLimit = 4.0f * TickSpeedScale;
			PlayFireSfx("Fire"_s, 1.0f, 0.5f);
		}

		SetAnimation(state);

		async_return true;
	}

	EventType BouncerShot::GetPersistentType() const
	{
		return EventType::WeaponBouncer;
	}

	void BouncerShot::OnPersistState(ActorStateArchive& ar)
	{
		ShotBase::OnPersistState(ar);

		ar.Value(_bounces);
	}

	void BouncerShot::OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft)
	{
		_owner = owner;
		SetFacingLeft(isFacingLeft);

		_gunspotPos = gunspotPos;

		float angleRel = angle * (isFacingLeft ? -1 : 1);

		constexpr float baseSpeed = 5.0f * TickSpeedScale;
		float sinAngle, cosAngle;
		sincosApprox(angleRel, sinAngle, cosAngle);
		_speed.X = (isFacingLeft ? -cosAngle : cosAngle) * baseSpeed;
		_speed.Y = sinAngle * baseSpeed + std::abs(cosAngle) * TickSpeedScale;
		SetCarriedSpeed(std::abs(sinAngle) > 0.99f ? 0.0f : speed.X, true);
		ShortenUpShotLifetime(sinAngle);

		_acceleration = Acceleration * TickAccelScale;
		_accelerationDir = Vector2f(isFacingLeft ? -cosAngle : cosAngle, sinAngle);

		_renderer.SetDrawEnabled(false);
	}

	void BouncerShot::OnUpdate(float timeMult)
	{
		if (_bounceWait > 0.0f) {
			_bounceWait -= timeMult;
		}

		std::int32_t n = GetMovementSubstepCount(timeMult);
		TileCollisionParams params = { TileDestructType::Weapon, false, WeaponType::Bouncer, _strength };
		for (std::int32_t i = 0; i < n && params.WeaponStrength > 0 && _health > 0; i++) {
			MoveAndBounce(timeMult / n, params);
		}
		if (params.TilesDestroyed > 0) {
			if (auto* player = runtime_cast<Player>(_owner.get())) {
				player->AddScore(params.TilesDestroyed * 50);
			}
		}
		if (_health <= 0) {
			return;
		}
		if (params.WeaponStrength <= 0 || _bounces > ((_upgrades & 0x1) != 0 ? MaxBouncesPoweredUp : MaxBounces)) {
			DecreaseHealth(INT32_MAX);
			return;
		}

		ShotBase::OnUpdate(timeMult);

		if (_fired < 255) {
			_fired++;
		}
		if (_fired >= 2) {
			RevealPastMuzzle(_gunspotPos);
		}
	}

	void BouncerShot::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		if (_fired >= 2) {
			auto& light = lights.emplace_back();
			light.Pos = _pos;
			light.Intensity = 0.8f;
			light.Brightness = 0.2f;
			light.RadiusNear = 0.0f;
			light.RadiusFar = 12.0f;
		}
	}

	bool BouncerShot::OnPerish(ActorBase* collider)
	{
		Explosion::Create(_levelHandler, Vector3i((std::int32_t)(_pos.X + _speed.X), (std::int32_t)(_pos.Y + _speed.Y), _renderer.GetLayer() + 2), Explosion::Type::SmallDark);

		return ShotBase::OnPerish(collider);
	}

	void BouncerShot::MoveAndBounce(float timeMult, TileCollisionParams& params)
	{
		const bool isPoweredUp = ((_upgrades & 0x1) != 0);

		// Only gravity is weaker under water, the bounces are the same
		Vector2f acceleration = _accelerationDir * _acceleration;
		acceleration.Y += (ConstantFall * std::abs(_accelerationDir.X) + Gravity * (_pos.Y > _levelHandler->GetWaterLevel() ? 0.25f : 1.0f)) * TickAccelScale;

		// The original moves by the speed before each tick's acceleration
		Vector2f move = _speed * timeMult + acceleration * (0.5f * timeMult * (timeMult - TicksToFrames));
		move.X += AdvanceCarriedSpeed(timeMult);
		MoveInstantly(move, MoveType::Relative | MoveType::Force);

		_speed.X = std::clamp(_speed.X + acceleration.X * timeMult, -_horizontalSpeedLimit, _horizontalSpeedLimit);
		_speed.Y = std::clamp(_speed.Y + acceleration.Y * timeMult, -_verticalSpeedLimit, _verticalSpeedLimit);
		params.Downwards = (_speed.Y >= 0.0f);

		// Something in front of the wall is hit before the shot bounces off
		auto hitsInFrontOfWall = [this, timeMult]() {
			return _levelHandler->HandleShotHitWall(this, GetStepBox(_speed * timeMult));
		};

		std::int32_t bounces = 0;
		if (_speed.Y != 0.0f && IsWallAt(Vector2f(0.0f, std::copysign(ProbeDistanceY, _speed.Y)), params)) {
			if (hitsInFrontOfWall()) {
				return;
			}
			float damping = (isPoweredUp ? 9.0f / 8.0f : 7.0f / 8.0f);
			if (_speed.Y > 0.0f) {
				if (!isPoweredUp) {
					MoveInstantly(Vector2f(0.0f, -move.Y), MoveType::Relative | MoveType::Force);
				}
			} else if (isPoweredUp) {
				// It leaves a ceiling up to twice as fast
				damping += float(Random().Next() % 8) / 8.0f;
			}
			_speed.Y *= -damping;
			bounces++;
		}
		if (_speed.X != 0.0f && params.WeaponStrength > 0 && IsWallAt(Vector2f(std::copysign(ProbeDistanceX, _speed.X), 0.0f), params)) {
			if (bounces == 0 && hitsInFrontOfWall()) {
				return;
			}
			// The speed of the player doesn't push it on into the wall
			if (_carriedSpeedX * _speed.X > 0.0f) {
				_carriedSpeedX = 0.0f;
			}
			_speed.X *= (isPoweredUp ? -9.0f / 8.0f : -7.0f / 8.0f);
			// A wall always flips the push, of a powered-up shot only one time in four
			if (!isPoweredUp || Random().Next() % 4 == 0) {
				_accelerationDir.X = -_accelerationDir.X;
			}
			bounces++;
		}

		// A shot that comes to rest bounces every other tick at most
		if (bounces > 0 && _bounceWait <= 0.0f && params.WeaponStrength > 0) {
			_bounceWait = BounceWaitTicks * TicksToFrames;
			_bounces = std::uint8_t(std::min<std::int32_t>(_bounces + bounces, UINT8_MAX));
			PlaySfx("Bounce"_s, 0.5f);
		}
	}

	bool BouncerShot::IsWallAt(Vector2f offset, TileCollisionParams& params)
	{
		// Only a single pixel is tested, an object is placed one pixel further than in the original
		float x = std::floor(_pos.X + offset.X - 1.0f);
		float y = std::floor(_pos.Y + offset.Y - 1.0f);
		return !_levelHandler->IsPositionEmpty(this, AABBf(x, y, x, y), params);
	}

	void BouncerShot::OnRicochet()
	{
		_speed.X = -_speed.X;
	}
}