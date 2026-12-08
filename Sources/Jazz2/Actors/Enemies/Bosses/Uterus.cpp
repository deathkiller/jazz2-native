#include "Uterus.h"
#include "../../../ILevelHandler.h"
#include "../../Player.h"
#include "../../Explosion.h"
#include "../../Weapons/ShotBase.h"
#include "../../../Events/EventSpawner.h"
#include "../../../Tiles/TileMap.h"

#include "../../../../nCine/Base/Random.h"

#include <cmath>

namespace Jazz2::Actors::Bosses
{
	Uterus::Uterus()
		: _state(StateWaiting), _endText(0), _shieldCount(0), _phase(0.0f), _angle(0.0f), _crabTicks(0.0f), _deathTicks(0.0f),
			_hasShield(false), _touchable(false)
	{
	}

	std::int8_t Uterus::GetLegacyState() const
	{
		// STATE::START, FLY, ATTACK (dropping a crab), EXTRA (no shield) and DONE
		constexpr std::int8_t sSTART = 0, sFLY = 8, sDONE = 17, sATTACK = 22, sEXTRA = 29;
		if (_state == StateWaiting) {
			return sSTART;
		} else if (_state == StateDying) {
			return sDONE;
		} else if (_hasShield) {
			return (_crabTicks > 0.0f ? sATTACK : sFLY);
		} else {
			return sEXTRA;
		}
	}

	std::int32_t Uterus::GetLegacyCounter() const
	{
		return (std::int32_t)(_state == StateDying ? _deathTicks : _phase);
	}

	Uterus* Uterus::GetShieldPartOwner(ActorBase* actor)
	{
		auto* part = runtime_cast<ShieldPart>(actor);
		return (part != nullptr ? part->Owner : nullptr);
	}

	Uterus::~Uterus()
	{
		DestroyShieldParts();
	}

	void Uterus::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Boss/Uterus"_s);
		PreloadMetadataAsync("Enemy/Crab"_s);
	}

	Task<bool> Uterus::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_endText = details.Params[1];
		_originPos = _pos;
		_lastPos = _pos;

		SetState(ActorState::SkipPerPixelCollisions | ActorState::IsInvulnerable, true);
		SetState(ActorState::CanBeFrozen | ActorState::ApplyGravitation, false);

		_scoreValue = 3000;

		async_await RequestMetadataAsync("Boss/Uterus"_s);
		SetAnimation(AnimState::Idle);

		_renderer.SetDrawEnabled(false);

		async_return true;
	}

	bool Uterus::OnActivatedBoss()
	{
		SetHealthByDifficulty(100);
		_renderer.SetDrawEnabled(true);

		MoveInstantly(_originPos, MoveType::Absolute | MoveType::Force);

		_state = StateActive;
		_phase = 0.0f;
		_angle = 0.0f;
		_crabTicks = 0.0f;
		_hasShield = true;
		_touchable = false;
		SetAnimation((AnimState)1073741825);

		// A fight restored from a checkpoint reached during it already has its shield
		DestroyShieldParts();
		_shieldCount = GetDifficultyIndex() * 2 + 4;
		for (std::int32_t i = 0; i < _shieldCount; i++) {
			_shields[i] = std::make_shared<ShieldPart>();
			_shields[i]->Owner = this;
			_shields[i]->Phase = (fTwoPi * i / _shieldCount);
			_shields[i]->OnActivated(ActorActivationDetails(
				_levelHandler,
				Vector3i(std::int32_t(_pos.X), std::int32_t(_pos.Y), _renderer.GetLayer() + 2)
			));
			_levelHandler->AddActor(_shields[i]);
		}
		return true;
	}

	void Uterus::OnPersistState(ActorStateArchive& ar)
	{
		BossBase::OnPersistState(ar);

		ar.VariableInt32(_state);
		for (float* value : { &_originPos.X, &_originPos.Y, &_lastPos.X, &_lastPos.Y, &_phase, &_angle, &_crabTicks, &_deathTicks }) {
			ar.ValueAsLE(*value);
		}
		ar.Flags8(_hasShield, _touchable);

		// The shield parts aren't stored by the level, they are made again here, each with its size
		ar.VariableInt32(_shieldCount);
		if (ar.IsSaving()) {
			for (std::int32_t i = 0; i < _shieldCount; i++) {
				ShieldPart* part = _shields[i].get();
				bool present = (part != nullptr && part->GetHealth() > 0 && !part->GetState(ActorState::IsDestroyed));
				ar.Bool(present);
				if (present) {
					ar.Framed([part](ActorStateArchive& nested) {
						part->OnPersistState(nested);
					});
				}
			}
			return;
		}

		DestroyShieldParts();
		if (_shieldCount < 0 || _shieldCount > MaxShieldPartCount) {
			_shieldCount = 0;
			ar.SetError();
			return;
		}
		for (std::int32_t i = 0; i < _shieldCount; i++) {
			bool present = false;
			ar.Bool(present);
			if (!present) {
				continue;
			}
			std::shared_ptr<ShieldPart> part = std::make_shared<ShieldPart>();
			part->Owner = this;
			part->OnActivated(ActorActivationDetails(
				_levelHandler,
				Vector3i(std::int32_t(_pos.X), std::int32_t(_pos.Y), _renderer.GetLayer() + 2)
			));
			bool restored = ar.Framed([&part](ActorStateArchive& nested) {
				part->OnPersistState(nested);
			});
			if (restored) {
				_levelHandler->AddActor(part);
				_shields[i] = Death::move(part);
			}
		}

		// Only the clip of opening or closing is played again from where it was
		if (_state == StateActive && _phase >= OpenStartTick) {
			bool closing = (_phase >= CloseStartTick);
			if (SetTransition(closing ? (AnimState)1073741824 : (AnimState)1073741826, false)) {
				float time = (_phase - (closing ? CloseStartTick : OpenStartTick)) / 70.0f;
				_renderer.AnimTime = std::clamp(time, 0.0f, std::max(_renderer.AnimDuration, 0.0f));
			}
		}
	}

	void Uterus::DestroyShieldParts()
	{
		for (std::int32_t i = 0; i < MaxShieldPartCount; i++) {
			if (_shields[i] != nullptr) {
				_shields[i]->Owner = nullptr;
				_shields[i]->SetState(ActorState::IsDestroyed, true);
				_shields[i] = nullptr;
			}
		}
	}

	bool Uterus::OnHandleCollision(ActorBase* other)
	{
		// A shot at the shielded Uterus does no harm, but makes it drop a Crab
		if (_hasShield && _state == StateActive && _crabTicks <= 0.0f && runtime_cast<Weapons::ShotBase>(other) != nullptr) {
			_crabTicks = CrabTicks;
		}

		return BossBase::OnHandleCollision(other);
	}

	void Uterus::OnUpdate(float timeMult)
	{
		OnUpdateHitbox();
		HandleBlinking(timeMult);

		if (_state == StateWaiting) {
			return;
		}
		if (_state == StateDying) {
			UpdateDying(timeMult);
			return;
		}

		float ticks = timeMult * TicksPerFrame;

		// The cycle of opening and closing
		float oldPhase = _phase;
		_phase = std::fmod(_phase + ticks, CycleTicks);
		if (oldPhase < OpenStartTick && _phase >= OpenStartTick) {
			PlaySfx("Opening"_s);
			SetAnimation(AnimState::Idle);
			SetTransition((AnimState)1073741826, false);
		} else if (oldPhase < CloseStartTick && _phase >= CloseStartTick) {
			PlaySfx("Closing"_s);
			SetAnimation((AnimState)1073741825);
			SetTransition((AnimState)1073741824, false);
		}

		// The Crab drops 70 ticks after the shot
		if (_crabTicks > 0.0f) {
			float oldTicks = _crabTicks;
			_crabTicks -= ticks;
			if (oldTicks > CrabTicks - CrabDropTick && _crabTicks <= CrabTicks - CrabDropTick) {
				SpawnCrab();
			}
		}

		FollowNearestPlayer(timeMult);

		float orbitSpeed = (_hasShield ? ShieldedOrbitSpeed : ExposedOrbitSpeed);
		_angle += orbitSpeed * (fTwoPi / 1024.0f) * ticks;

		float sinAngle, cosAngle;
		sincosApprox(_angle, sinAngle, cosAngle);
		_renderer.SetRotation(fPiOver2 + sinAngle * 0.2f);

		Vector2f pos = _lastPos + Vector2f(sinAngle * WobbleX, cosAngle * WobbleY);
		MoveInstantly(pos, MoveType::Absolute | MoveType::Force);

		if (_hasShield) {
			std::int32_t shieldCount = 0;
			for (std::int32_t i = 0; i < _shieldCount; i++) {
				if (_shields[i] == nullptr) {
					continue;
				}
				if (_shields[i]->GetHealth() <= 0) {
					_shields[i] = nullptr;
					continue;
				}

				shieldCount++;

				float sinShield, cosShield;
				sincosApprox(_angle + _shields[i]->Phase, sinShield, cosShield);
				Vector2f slot = pos + Vector2f(sinShield * ShieldRadius, cosShield * ShieldRadius);

				if (_shields[i]->FallTime > 0.0f) {
					continue;
				}

				if (_shields[i]->ReturnTime > 0.0f) {
					// Flies back to where its place in the ring is by then
					float remaining = _shields[i]->ReturnTime;
					_shields[i]->ReturnTime -= timeMult;
					float factor = std::min<float>(1.0f, timeMult / std::max<float>(remaining, 0.001f));
					Vector2f from = _shields[i]->GetPos();
					_shields[i]->MoveInstantly(from + (slot - from) * factor, MoveType::Absolute | MoveType::Force);
				} else {
					_shields[i]->MoveInstantly(slot, MoveType::Absolute | MoveType::Force);
				}
				_shields[i]->Recover(_angle + _shields[i]->Phase);
			}

			if (shieldCount == 0) {
				_hasShield = false;
			}
		}

		UpdateVulnerability();
		OnUpdateHitbox();
	}

	void Uterus::OnUpdateHitbox()
	{
		UpdateHitbox(38, 60);
	}

	bool Uterus::OnPerish(ActorBase* collider)
	{
		if (_state == StateDying) {
			return false;
		}

		Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() + 2), Explosion::Type::SmokePoof);
		Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() - 2), Explosion::Type::RF);
		_levelHandler->PlayCommonSfx("Splat"_s, Vector3f(_pos.X, _pos.Y, 0.0f));

		StringView text = _levelHandler->GetLevelText(_endText);
		_levelHandler->ShowLevelText(text);
		AddScoreToCollider(collider);

		// As in the original, it falls and explodes a while, the level ends then (see UpdateDying()) - it stays
		_state = StateDying;
		_deathTicks = 0.0f;
		_hasShield = false;
		_touchable = false;
		_canHurtPlayer = false;
		DestroyShieldParts();
		SetState(ActorState::IsInvulnerable, true);
		_speed = Vector2f::Zero;
		return false;
	}

	void Uterus::UpdateDying(float timeMult)
	{
		float ticks = timeMult * TicksPerFrame;
		float before = _deathTicks;
		_deathTicks += ticks;

		// A player shooting skips some of the wait, as in the original
		if (_deathTicks >= DeathSkipStartTick && _deathTicks < DeathSkipEndTick) {
			for (Player* player : _levelHandler->GetPlayers()) {
				if (_levelHandler->PlayerActionHit(player, PlayerAction::Fire)) {
					_deathTicks = DeathSkipEndTick;
					break;
				}
			}
		}

		// It falls onto the ground, and explodes all about while it lies there
		Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, true };
		auto* tiles = _levelHandler->TileMap();
		bool onGround = (tiles != nullptr && !tiles->IsTileEmpty(AABBf(_pos.X - 1.0f, _pos.Y + 20.0f, _pos.X + 1.0f, _pos.Y + 21.0f), params));
		if (onGround) {
			_speed.Y = 0.0f;
			for (std::int32_t tick = std::int32_t(before) + 1; tick <= std::int32_t(_deathTicks) && float(tick) < DeathEndTick; tick++) {
				std::int32_t roll = Random().Next(0, 16);
				if (roll == 0 || roll == 2 || roll == 5 || roll == 7) {
					Vector3i pos((std::int32_t)(_pos.X + Random().FastFloat(-128.0f, 128.0f)), (std::int32_t)(_pos.Y + Random().FastFloat(-32.0f, 16.0f)), _renderer.GetLayer() + 2);
					Explosion::Create(_levelHandler, pos, Explosion::Type::Large);
				}
			}
		} else {
			_speed.Y += DeathGravity * timeMult;
			MoveInstantly(Vector2f(0.0f, _speed.Y * timeMult), MoveType::Relative | MoveType::Force);
		}

		// It's shown only every other half of 8 ticks
		_renderer.SetDrawEnabled((std::int32_t(_deathTicks) & 7) >= 4);

		if (before <= DeathEndTick && _deathTicks > DeathEndTick) {
			_levelHandler->BeginLevelChange(this, ExitType::Boss);
		}
	}

	void Uterus::UpdateVulnerability()
	{
		_touchable = (!_hasShield && _phase >= VulnerableStartTick && _phase < VulnerableEndTick);
		SetState(ActorState::IsInvulnerable, !_touchable);
		_canHurtPlayer = _touchable;
	}

	void Uterus::SpawnCrab()
	{
		// As the object of its event, which a level script sees (and makes another one of)
		std::uint8_t params[Events::EventSpawner::SpawnParamsSize] = {};
		std::shared_ptr<ActorBase> crab = _levelHandler->EventSpawner()->SpawnEvent(EventType::EnemyCrab, params, ActorState::None,
			Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y + 32, _renderer.GetLayer() - 4));
		if (crab != nullptr) {
			_levelHandler->AddActor(crab);
		}
	}

	void Uterus::FollowNearestPlayer(float timeMult)
	{
		Player* player = FindNearestPlayer(FollowDistanceSqr);
		if (player == nullptr) {
			return;
		}

		// Each axis is limited on its own, it is much slower while shielded
		float orbitSpeed = (_hasShield ? ShieldedOrbitSpeed : ExposedOrbitSpeed);
		float limit = orbitSpeed * 0.125f * TicksPerFrame * timeMult;

		Vector2f target = player->GetPos();
		if (_hasShield) {
			target.Y -= HoverHeight;
		}

		_lastPos.X += std::clamp<float>(target.X - _lastPos.X, -limit, limit);
		_lastPos.Y += std::clamp<float>(target.Y - _lastPos.Y, -limit, limit);
	}

	Uterus::ShieldPart::ShieldPart()
		: Phase(0.0f), FallTime(0.0f), ReturnTime(0.0f), Owner(nullptr)
	{
	}

	Task<bool> Uterus::ShieldPart::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetState(ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects | ActorState::ApplyGravitation, false);
		CanCollideWithShots = false;

		// Measured in JJ2+: half the speed is kept on a bounce and the fall is capped at 6 px a tick
		_elasticity = 0.5f;
		_verticalSpeedLimit = 6.0f * TicksPerFrame;

		_health = 3;
		FallTime = 0.0f;
		ReturnTime = 0.0f;

		async_await RequestMetadataAsync("Boss/Uterus"_s);
		SetAnimation((AnimState)1073741827);

		async_return true;
	}

	void Uterus::ShieldPart::OnPersistState(ActorStateArchive& ar)
	{
		EnemyBase::OnPersistState(ar);

		ar.ValueAsLE(Phase);
		ar.ValueAsLE(FallTime);
		ar.ValueAsLE(ReturnTime);
	}

	void Uterus::ShieldPart::OnUpdate(float timeMult)
	{
		UpdateFrozenState(timeMult);

		if (FallTime > 0.0f) {
			EnemyBase::OnUpdate(timeMult);
			FallTime -= timeMult;
			if (FallTime <= 0.0f) {
				ReturnTime = ShieldReturnTicks / TicksPerFrame;
				_speed.X = 0.0f;
				_speed.Y = 0.0f;
			}
		} else {
			HandleBlinking(timeMult);
		}
	}

	void Uterus::ShieldPart::OnUpdateHitbox()
	{
		UpdateHitbox(6, 6);
	}

	bool Uterus::ShieldPart::OnHandleCollision(ActorBase* other)
	{
		if (auto* shotBase = runtime_cast<Weapons::ShotBase>(other)) {
			// The first hit only knocks it off, it takes damage once it has fallen
			if (FallTime > 0.0f) {
				DecreaseHealth(shotBase->GetStrength(), shotBase);
			}

			FallTime = ShieldFallTicks / TicksPerFrame;
			ReturnTime = 0.0f;

			SetState(ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects | ActorState::ApplyGravitation, true);

			if (GetState(ActorState::CanBeFrozen)) {
				HandleFrozenStateChange(shotBase);
			}
			return true;
		}

		return EnemyBase::OnHandleCollision(other);
	}

	bool Uterus::ShieldPart::OnPerish(ActorBase* collider)
	{
		CreateParticleDebrisOnPerish(collider);
		_levelHandler->PlayCommonSfx("Splat"_s, Vector3f(_pos.X, _pos.Y, 0.0f));

		Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() + 2), Explosion::Type::Tiny);

		return EnemyBase::OnPerish(collider);
	}

	float Uterus::ShieldPart::GetGravityModifier(float baseGravity, bool isRising) const
	{
		return ReplaceLevelGravity(FallGravity, baseGravity);
	}

	void Uterus::ShieldPart::Recover(float phase)
	{
		SetState(ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects | ActorState::ApplyGravitation, false);

		_renderer.SetRotation(phase);
	}
}
