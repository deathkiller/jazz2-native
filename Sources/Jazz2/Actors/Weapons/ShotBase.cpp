#include "ShotBase.h"
#include "../../ILevelHandler.h"
#include "../../PreferencesCache.h"
#include "../../WeaponDefinition.h"
#include "../../Tiles/TileMap.h"
#include "../../Events/EventMap.h"
#include "../../Effects/EffectSystem.h"
#include "../Player.h"
#include "../SolidObjectBase.h"
#include "../Enemies/EnemyBase.h"

#include "../../../nCine/Base/Algorithms.h"
#include "../../../nCine/Base/Random.h"
#include "../../../nCine/Application.h"

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Weapons
{
	ShotBase::ShotBase()
		: _lastRicochet(nullptr), _timeLeft(0), _carriedSpeedX(0.0f), _acceleration(0.0f), _accelerationDir(Vector2f::Zero),
			_gunspotPos(Vector2f::Zero), _speedCap(0.0f), _lastStepX(0.0f), _timeRate(1.0f), _ricochetWait(0.0f), _lastRicochetTimeLeft(0.0f), _strength(0), _ricochetCount(0),
			_ricochetLimit(0), _upgrades(0), _fired(0), _carriedDecays(false), _hitsWallsByCenter(false), _effect{}, _drawnOffset(Vector2f::Zero), _hasDrawnOffset(false), _frozenDuration(0.0f)
	{
	}

	float ShotBase::AdvanceCarriedSpeed(float timeMult)
	{
		float distance = _carriedSpeedX * timeMult;
		if (_carriedDecays && _carriedSpeedX != 0.0f) {
			float decay = CarriedSpeedDecay * TickAccelScale * timeMult;
			_carriedSpeedX = (std::abs(_carriedSpeedX) > decay ? _carriedSpeedX - std::copysign(decay, _carriedSpeedX) : 0.0f);
		}
		return distance;
	}

	void ShotBase::RevealPastMuzzle(Vector2f gunspotPos)
	{
		if (_renderer.IsDrawEnabled()) {
			return;
		}

		bool pastMuzzle;
		if (std::abs(_speed.X) >= std::abs(_speed.Y)) {
			pastMuzzle = (_speed.X < 0.0f ? _pos.X <= gunspotPos.X : _pos.X >= gunspotPos.X);
		} else {
			pastMuzzle = (_speed.Y < 0.0f ? _pos.Y <= gunspotPos.Y : _pos.Y >= gunspotPos.Y);
		}
		if (pastMuzzle) {
			_renderer.SetDrawEnabled(true);
		}
	}

	void ShotBase::ShortenUpShotLifetime(float sinAngle)
	{
		if (std::abs(sinAngle) > 0.99f) {
			_timeRate = 1.5f;
		}
	}

	void ShotBase::SetCarriedSpeed(float playerSpeedX, bool decays)
	{
		_carriedSpeedX = std::clamp(playerSpeedX, -MaxCarriedSpeed * TickSpeedScale, MaxCarriedSpeed * TickSpeedScale);
		_carriedDecays = decays;
	}

	void ShotBase::SetAcceleration(Vector2f direction, float acceleration, float speedCap)
	{
		_accelerationDir = direction;
		_acceleration = acceleration;
		_speedCap = speedCap;
	}

	Task<bool> ShotBase::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetState(ActorState::CanBeFrozen, false);

		async_return true;
	}

	void ShotBase::GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const
	{
		params[0] = _upgrades;
	}

	void ShotBase::OnPersistState(ActorStateArchive& ar)
	{
		ActorBase::OnPersistState(ar);

		// The upgrades are in the parameters it's activated with
		ar.Ref(_owner);
		for (float* value : { &_timeLeft, &_carriedSpeedX, &_acceleration, &_accelerationDir.X, &_accelerationDir.Y, &_speedCap, &_timeRate,
			&_frozenDuration, &_ricochetWait, &_gunspotPos.X, &_gunspotPos.Y }) {
			ar.ValueAsLE(*value);
		}
		ar.ValueAsLE(_strength);
		ar.Value(_ricochetCount);
		ar.Value(_ricochetLimit);
		ar.Value(_fired);
		ar.Bool(_carriedDecays);
	}

	Player* ShotBase::GetOwner()
	{
		return runtime_cast<Player>(_owner.get());
	}

	WeaponType ShotBase::GetWeaponType()
	{
		return WeaponType::Unknown;
	}

	WeaponType ShotBase::GetSourceWeapon()
	{
		return GetWeaponType();
	}

	void ShotBase::PlayFireSfx(StringView identifier, float gain, float pitch)
	{
		// A weapon a level script made its own (MLLE's weapons) plays its own sound instead
		if (_levelHandler->GetWeaponDefinition(GetSourceWeapon()).Options.DefaultSample) {
			PlaySfx(identifier, gain, pitch);
		}
	}

	bool ShotBase::ThawsFrozen() const
	{
		return false;
	}

	ParticleDebrisEffect ShotBase::GetKillEffect()
	{
		// A script that changed the shot decides first
		ParticleDebrisEffect effect = ActorBase::GetKillEffect();
		if (effect != ParticleDebrisEffect::Unknown) {
			return effect;
		}
		// The Electro is a fire weapon as measured in the original, so it burns too; a custom weapon dies as the one it's made from
		switch (GetWeaponType()) {
			case WeaponType::Toaster:
			case WeaponType::Electro:
				return ParticleDebrisEffect::Fire;
			case WeaponType::Thunderbolt:
				return ParticleDebrisEffect::Lightning;
			default:
				return ParticleDebrisEffect::Unknown;
		}
	}

	bool ShotBase::TriggerRicochet(ActorBase* other)
	{
		if (other == nullptr) {
			if (_ricochetWait > 0.0f || (_ricochetLimit > 0 && _ricochetCount >= _ricochetLimit)) {
				return false;
			}
			if (_ricochetCount < 255) {
				_ricochetCount++;
			}
			_ricochetWait = (_ricochetLimit > 0 ? LimitedRicochetWaitTicks : RicochetWaitTicks) * TicksToFrames;
			_lastRicochet = nullptr;
			OnRicochet();
			return true;
		}

		if (_lastRicochet != other) {
			_lastRicochet = other;
			_lastRicochetTimeLeft = RepeatedRicochetTime;
			OnRicochet();
		} else if (_lastRicochetTimeLeft > 0.0f) {
			DecreaseHealth(INT32_MAX);
		}
		return true;
	}

	void ShotBase::LimitTileRicochets()
	{
		_ricochetLimit = MaxTileRicochets;
		_ricochetWait = LimitedRicochetWaitTicks * TicksToFrames;
	}

	bool ShotBase::TryRicochetOffTile()
	{
		auto* events = _levelHandler->EventMap();
		if (events == nullptr) {
			return false;
		}

		Vector2f pos;
		if (_hitsWallsByCenter) {
			// The middle of the shot is in the wall already
			pos = Vector2f(_pos.X - 1.0f, _pos.Y - 1.0f);
		} else {
			// Past the side of the box that met the wall
			float speedX = _speed.X + _carriedSpeedX;
			pos = Vector2f(_pos.X + speedX, _pos.Y + _speed.Y);
			if (std::abs(speedX) >= std::abs(_speed.Y)) {
				pos.X = (speedX < 0.0f ? AABBInner.L : AABBInner.R) + speedX;
			} else {
				pos.Y = (_speed.Y < 0.0f ? AABBInner.T : AABBInner.B) + _speed.Y;
			}
		}
		std::uint8_t* eventParams;
		return (events->GetEventByPosition(pos.X, pos.Y, &eventParams) == EventType::ModifierRicochet && TriggerRicochet(nullptr));
	}

	Vector2f ShotBase::GetDrawnPos()
	{
		if (!_hasDrawnOffset) {
			_hasDrawnOffset = true;
			if (auto* player = runtime_cast<Player>(_owner.get())) {
				_drawnOffset = player->GetDrawnPosOffset();
			}
		}
		return _pos + _drawnOffset;
	}

	void ShotBase::UpdateRendererPosition()
	{
		Vector2f pos = GetDrawnPos();
		if (_drawnOffset == Vector2f::Zero) {
			ActorBase::UpdateRendererPosition();
			return;
		}
		if (!PreferencesCache::UnalignedViewport) {
			pos = Vector2f(floorFast(pos.X), floorFast(pos.Y));
		}
		_renderer.SetPosition(pos);
	}

	void ShotBase::OnUpdate(float timeMult)
	{
		if (_drawnOffset != Vector2f::Zero) {
			_drawnOffset *= std::pow(0.8f, timeMult);
			if (_drawnOffset.SqrLength() < 0.25f) {
				_drawnOffset = Vector2f::Zero;
			}
		}

		if (_ricochetWait > 0.0f) {
			_ricochetWait -= timeMult;
		}
		if (_lastRicochetTimeLeft > 0.0f) {
			_lastRicochetTimeLeft -= timeMult;
		}

		_timeLeft -= timeMult * _timeRate;
		if (_timeLeft <= 0.0f) {
			DecreaseHealth(INT32_MAX);
		}
	}

	bool ShotBase::OnHandleCollision(ActorBase* other)
	{
		if (auto* enemyBase = runtime_cast<Enemies::EnemyBase>(other)) {
			if (enemyBase->CanCollideWithShots) {
				DecreaseHealth(INT32_MAX);
			}
		}

		return false;
	}

	void ShotBase::OnRicochet()
	{
		MoveInstantly(Vector2f(_speed.X * -0.4f, _speed.Y * -0.4f), MoveType::Relative | MoveType::Force);

		_speed.Y = _speed.Y * -0.9f + Random().NextFloat(-2.0f, 2.0f);
		_speed.X = _speed.X * -0.9f + Random().NextFloat(-2.0f, 2.0f);
	}

	void ShotBase::OnRicochetExact()
	{
		// Back out of the wall by the step that got it there
		MoveInstantly(Vector2f(-_lastStepX, 0.0f), MoveType::Relative | MoveType::Force);

		constexpr float maxSpeedY = 8.0f * TickSpeedScale;
		_speed.X = -_speed.X;
		_accelerationDir.X = -_accelerationDir.X;
		_speed.Y = std::clamp(-_speed.Y + Random().NextFloat(-RicochetRandomSpeedY, RicochetRandomSpeedY) * TickSpeedScale, -maxSpeedY, maxSpeedY);
	}

	void ShotBase::CreateRicochetEffect(Vector2f pos, Vector2f speedBefore, Effects::EffectLook look, float scale)
	{
		Effects::EffectEvent e;
		e.Kind = Effects::EffectKind::Ricochet;
		e.Look = look;
		e.Depth = (std::uint16_t)(_renderer.GetLayer() + 2);
		// At the surface the shot glanced off, a little ahead of where it was
		e.Pos = (speedBefore.SqrLength() > 0.0001f ? pos + speedBefore.Normalized() * 3.0f : pos);
		e.AngleIn = atan2Approx(speedBefore.Y, speedBefore.X);
		e.AngleOut = atan2Approx(_speed.Y, _speed.X + _carriedSpeedX);
		e.Scale = scale;
		e.Anchor = nullptr;
		_levelHandler->HandleCreateEffect(e);
	}

	bool ShotBase::IsEffectDrawn()
	{
		auto* effects = _levelHandler->GetEffects();
		return (effects != nullptr && effects->IsAttached(_effect));
	}

	bool ShotBase::IsTarget(ActorBase* actor)
	{
		bool isTarget = actor->CanCauseDamage(this);
#if defined(WITH_ANGELSCRIPT)
		// A level script may take an object off the list of targets
		if (isTarget && actor->GetUpdateOverride() != nullptr && !actor->GetUpdateOverride()->IsTarget()) {
			isTarget = false;
		}
#endif
		return isTarget;
	}

	void ShotBase::ReleaseEffect()
	{
		if (auto* effects = _levelHandler->GetEffects()) {
			effects->ReleaseAttached(_effect);
		}
		_effect = {};
	}

	void ShotBase::TryMovement(float timeMult, TileCollisionParams& params)
	{
		float accelY = (_internalForceY + _externalForce.Y) * timeMult;

		_speed.X = std::clamp(_speed.X, -MaxShotSpeed, MaxShotSpeed);
		_speed.Y = std::clamp(_speed.Y + accelY, -MaxShotSpeed, MaxShotSpeed);

		float effectiveSpeedX = _speed.X + _carriedSpeedX + _externalForce.X * timeMult;
		float effectiveSpeedY = _speed.Y + 0.5f * accelY;
		if (_acceleration > 0.0f) {
			// Average speed over the step, half a tick behind, because the original moves a shot first and speeds it up after it
			float averageTime = (timeMult - TicksToFrames) * 0.5f;
			effectiveSpeedX += _accelerationDir.X * _acceleration * averageTime;
			effectiveSpeedY += _accelerationDir.Y * _acceleration * averageTime;
		}
		effectiveSpeedX *= timeMult;
		effectiveSpeedY *= timeMult;

		if (_acceleration > 0.0f) {
			_speed += _accelerationDir * (_acceleration * timeMult);
			if (_speedCap > 0.0f) {
				float length = _speed.Length();
				if (length > _speedCap) {
					_speed *= _speedCap / length;
				}
			}
		}
		if (_carriedDecays && _carriedSpeedX != 0.0f) {
			float decay = CarriedSpeedDecay * TickAccelScale * timeMult;
			_carriedSpeedX = (std::abs(_carriedSpeedX) > decay ? _carriedSpeedX - std::copysign(decay, _carriedSpeedX) : 0.0f);
		}

		Vector2f move = Vector2f(effectiveSpeedX, effectiveSpeedY);
		AABBf stepBox = GetStepBox(move);
		bool isFree;
		if (_hitsWallsByCenter) {
			// The box still breaks scenery and meets solid objects, but a wall only stops the middle of the shot, once inside of it
			ActorBase* solidObject;
			bool canBeSpent = (params.WeaponStrength > 0);
			isFree = _levelHandler->IsPositionEmpty(this, AABBInner + move, params, &solidObject);
			if (isFree || (solidObject == nullptr && !(canBeSpent && params.WeaponStrength <= 0))) {
				if (!isFree) {
					// An object is placed one pixel further than in the original
					float x = std::floor(_pos.X + move.X - 1.0f);
					float y = std::floor(_pos.Y + move.Y - 1.0f);
					TileCollisionParams centerParams = { TileDestructType::None, params.Downwards };
					isFree = _levelHandler->IsPositionEmpty(this, AABBf(x, y, x, y), centerParams);
				}
				MoveInstantly(move, MoveType::Relative | MoveType::Force);
				_lastStepX = move.X;
			}
		} else {
			isFree = MoveInstantly(move, MoveType::Relative, params);
		}
		// Something in front of the wall is hit before the wall, only an electro flies on through both
		if (!isFree && (GetWeaponType() == WeaponType::Electro || !_levelHandler->HandleShotHitWall(this, stepBox))) {
			OnHitWall(timeMult);
		}
	}

	AABBf ShotBase::GetStepBox(Vector2f move) const
	{
		AABBf box = AABBInner;
		(move.X < 0.0f ? box.L : box.R) += move.X;
		(move.Y < 0.0f ? box.T : box.B) += move.Y;
		return box;
	}

	std::int32_t ShotBase::GetMovementSubstepCount(float timeMult) const
	{
		// What decides whether a step can pass through thin geometry is its *length*, so that is what is
		// bounded here - the same way and against the same limit as ActorBase::TryStandardMovement().
		//
		// Deriving the count from `timeMult` alone was a proxy for this. It did keep the length independent of
		// the frame rate, but left it proportional to the shot's speed, so the two halves of the problem were
		// each still wrong in one direction: a fast shot tunnelled through a one-tile wall at *any* frame rate,
		// and a slow one paid the fast one's cost anyway (five sub-steps at `MaxTimeMult` where one is already
		// tunnel-proof, times every shot on screen).
		float distance = std::max(std::abs(_speed.X + _carriedSpeedX + _externalForce.X * timeMult),
			std::abs(_speed.Y + _externalForce.Y * timeMult)) * timeMult;
		if (distance <= MaxMovementStep) {
			return 1;
		}

		return std::min<std::int32_t>((std::int32_t)(distance / MaxMovementStep) + 1, MaxMovementSubsteps);
	}
}