#include "RFShot.h"
#include "../../ILevelHandler.h"
#include "../Player.h"
#include "../Explosion.h"
#include "../../Effects/EffectSystem.h"

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Weapons
{
	RFShot::RFShot()
		: _smokeTimer(3.0f), _blastDelayLeft(BlastDelayUnarmed), _startDelayLeft(0.0f), _hiddenLeft(0.0f), _spread(0.0f), _fromStandstill(false)
	{
		_hitsWallsByCenter = true;
	}

	Task<bool> RFShot::OnActivatedAsync(const ActorActivationDetails& details)
	{
		async_await ShotBase::OnActivatedAsync(details);

		_upgrades = details.Params[0];
		_strength = 2;
		LimitTileRicochets();

		SetState(ActorState::ApplyGravitation, false);

		async_await RequestMetadataAsync("Weapon/RF"_s);

		AnimState state = AnimState::Idle;
		if ((_upgrades & 0x1) != 0) {
			_timeLeft = 38.0f * TicksToFrames;
			state |= (AnimState)1;
		} else {
			_timeLeft = 43.0f * TicksToFrames;
		}

		SetAnimation(state);
		PlayFireSfx("Fire"_s, 0.4f);

		async_return true;
	}

	EventType RFShot::GetPersistentType() const
	{
		return EventType::WeaponRF;
	}

	void RFShot::OnPersistState(ActorStateArchive& ar)
	{
		ShotBase::OnPersistState(ar);

		for (float* value : { &_smokeTimer, &_blastDelayLeft, &_startDelayLeft, &_hiddenLeft, &_spread }) {
			ar.ValueAsLE(*value);
		}
	}

	void RFShot::OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft)
	{
		_owner = owner;
		SetFacingLeft(isFacingLeft);

		_gunspotPos = gunspotPos;

		float angleRel = angle * (isFacingLeft ? -1 : 1);
		float sinAngle, cosAngle;
		sincosApprox(angleRel, sinAngle, cosAngle);
		bool up = (std::abs(sinAngle) > 0.99f);

		float baseSpeed = (_fromStandstill ? 0.0f : ((_upgrades & 0x1) != 0 ? 1.5f : 1.0f) * TickSpeedScale);
		// Fired up, the rockets at the sides are turned, otherwise they only drift aside
		float spreadSpeed = 0.0f;
		if (up) {
			float turn = _spread * UpSpreadAngle;
			sincosApprox(angleRel + turn, sinAngle, cosAngle);
			angle += (isFacingLeft ? -turn : turn);
		} else {
			spreadSpeed = _spread * TickSpeedScale;
		}
		Vector2f dir(isFacingLeft ? -cosAngle : cosAngle, sinAngle);
		_speed = dir * baseSpeed + Vector2f(-sinAngle * spreadSpeed, cosAngle * spreadSpeed);
		// The player's whole speed adds to the rocket's, it isn't capped or fading
		if (!up) {
			_speed.X += speed.X;
		}
		SetAcceleration(dir, 0.1875f * TickAccelScale, 0.0f);

		_renderer.SetRotation(angle);
		_renderer.SetDrawEnabled(false);
		_startDelayLeft = StartDelayTicks * TicksToFrames;
		_hiddenLeft = HiddenTicks * TicksToFrames;
	}

	void RFShot::OnUpdate(float timeMult)
	{
		// Once the fuse is lit the shot is parked where it struck and simply waits, so it neither moves nor
		// re-enters OnHitWall(). Only the wait is measured: a shot that reaches the end of its own lifetime
		// without hitting anything still goes off the way it always did, since nothing measures that case.
		if (_blastDelayLeft > 0.0f) {
			_blastDelayLeft -= timeMult;
			if (_blastDelayLeft <= 0.0f) {
				_blastDelayLeft = 0.0f;
				DecreaseHealth(INT32_MAX);
			}
			return;
		}

		float moveTime = timeMult;
		if (_startDelayLeft > 0.0f) {
			moveTime = std::max<float>(timeMult - _startDelayLeft, 0.0f);
			_startDelayLeft -= timeMult;
		}

		std::int32_t n = GetMovementSubstepCount(moveTime);
		TileCollisionParams params = { TileDestructType::Weapon, false, WeaponType::RF, _strength };
		for (std::int32_t i = 0; i < n && moveTime > 0.0f && params.WeaponStrength > 0 && _health > 0 && _blastDelayLeft == BlastDelayUnarmed; i++) {
			TryMovement(moveTime / n, params);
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

		auto* effects = _levelHandler->GetEffects();
		if (effects != nullptr && _renderer.IsDrawEnabled()) {
			if (!effects->IsAttached(_effect)) {
				_effect = effects->CreateTrail(GetDrawnPos(), Effects::EffectLook::Fire, 0.8f, _renderer.GetLayer());
			}
			effects->UpdateAttached(_effect, GetDrawnPos());
		}

		ShotBase::OnUpdate(timeMult);

		if (_smokeTimer > 0.0f) {
			_smokeTimer -= timeMult;
		} else if (_renderer.IsDrawEnabled() && (effects == nullptr || !_levelHandler->IsLocalSession())) {
			// No trail while the rocket itself is still hidden. The procedural smoke replaces it, but remote peers may not draw that.
			Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() + 2), Explosion::Type::TinyBlue);
			_smokeTimer = 6.0f;
		}

		if (_fired < 255) {
			_fired++;
		}
		if (_hiddenLeft > 0.0f) {
			_hiddenLeft -= timeMult;
		}
		if (_hiddenLeft <= 0.0f) {
			RevealPastMuzzle(_gunspotPos);
		}
	}

	void RFShot::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		if (_fired >= 2 && _renderer.IsDrawEnabled()) {
			auto& light1 = lights.emplace_back();
			light1.Pos = _pos;
			light1.Intensity = 0.4f;
			light1.Brightness = 0.2f;
			light1.RadiusNear = 0.0f;
			light1.RadiusFar = 60.0f;

			auto& light2 = lights.emplace_back();
			light2.Pos = _pos;
			light2.Intensity = 0.8f;
			light2.Brightness = 0.8f;
			light2.RadiusNear = 3.0f;
			light2.RadiusFar = 14.0f;

		}
	}

	void RFShot::BlastPlayers(ILevelHandler* levelHandler, ActorBase& shot, Vector2f pos, Player* owner)
	{
		// A blast of a player that was just hurt does nothing, as in the original
		if (owner != nullptr && owner->IsBlinking()) {
			return;
		}
		levelHandler->FindCollisionActorsByRadius(pos.X, pos.Y, BlastReach, [&shot, pos, levelHandler](ActorBase* actor) {
			if (auto* player = runtime_cast<Player>(actor)) {
				if ((!player->IsBlinking() || !player->CanCauseDamage(&shot)) && player->ApplyBlastPush(pos, BlastReach)) {
					levelHandler->HandlePlayerPushed(player);
				}
			}
			return true;
		});
	}

	bool RFShot::OnPerish(ActorBase* collider)
	{
		BlastPlayers(_levelHandler, *this, _pos, GetOwner());

		Explosion::Create(_levelHandler, Vector3i((std::int32_t)(_pos.X + _speed.X), (std::int32_t)(_pos.Y + _speed.Y), _renderer.GetLayer() + 2),
			(_upgrades & 0x1) != 0 ? Explosion::Type::RFUpgraded : Explosion::Type::RF);

		PlaySfx("Explode"_s, 0.6f);

		ReleaseEffect();

		return ShotBase::OnPerish(collider);
	}

	void RFShot::OnHitWall(float timeMult)
	{
		// The blast lands a tick after the rocket meets the wall and what it throws moves a tick after that
		if (_blastDelayLeft == BlastDelayUnarmed) {
			if (TryRicochetOffTile()) {
				return;
			}

			// The blast is where the middle of the rocket met the wall, a little inside of it
			_blastDelayLeft = BlastDelayTicks * TicksToFrames;
			_speed = Vector2f::Zero;
			_acceleration = 0.0f;
			_externalForce = Vector2f::Zero;
			return;
		}

		DecreaseHealth(INT32_MAX);
	}

	void RFShot::OnRicochet()
	{
		Vector2f posBefore = _pos;
		Vector2f speedBefore = Vector2f(_speed.X + _carriedSpeedX, _speed.Y);

		OnRicochetExact();

		_renderer.SetRotation(atan2Approx(_speed.Y, _speed.X));

		CreateRicochetEffect(posBefore, speedBefore, Effects::EffectLook::Fire, 0.9f);
	}
}