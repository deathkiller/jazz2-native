#include "Rapier.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Player.h"

#include "../../../nCine/Base/Random.h"

#include <float.h>

namespace Jazz2::Actors::Enemies
{
	namespace
	{
		constexpr AnimState AnimLunge = (AnimState)1073741824;
		constexpr AnimState AnimWindUp = (AnimState)1073741825;
		constexpr AnimState AnimBrake = (AnimState)1073741826;

		constexpr float AttackDistanceSqr = 32768.0f;
		constexpr float AttackBandHeight = 8.0f;
		constexpr float FloatRadius = 16.0f;
		constexpr std::int32_t FloatPeriod = 1024;
		constexpr std::int32_t FloatTicksBeforeAttack = 281;
		constexpr std::int32_t ClipFrameTicks = 4;
		constexpr std::int32_t LungeTicks = 71;
		constexpr std::int32_t ReturnTicks = 64;
		constexpr float LungeAccelerationX = 1.0f / 16.0f;
		constexpr float LungeSpringY = 1.0f / 256.0f;
		constexpr float BrakeFactor = 0.875f;
	}

	Rapier::Rapier()
		: _rapierState(RapierState::Floating), _counter(0), _floatCounter(Random().Next(0, FloatPeriod / 2)), _tickTime(0.0f), _noiseCooldown(Random().FastFloat(200.0f, 400.0f))
	{
	}

	void Rapier::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Enemy/Rapier"_s);
	}

	Task<bool> Rapier::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetState(ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects | ActorState::ApplyGravitation, false);

		SetHealthByDifficulty(2);
		_scoreValue = 300;

		_originPos = _returnFrom = _pos;

		async_await RequestMetadataAsync("Enemy/Rapier"_s);
		SetFacingLeft(Random().NextBool());
		ShowFrame(AnimState::Idle, 0);
		MoveInstantly(GetFloatPos(), MoveType::Absolute | MoveType::Force);

		async_return true;
	}

	void Rapier::OnUpdate(float timeMult)
	{
		OnUpdateHitbox();
		HandleBlinking(timeMult);
		UpdateFrozenState(timeMult);

		if (_frozenTimeLeft > 0.0f) {
			return;
		}

		_tickTime += timeMult * TicksPerFrame;
		while (_tickTime >= 1.0f) {
			_tickTime -= 1.0f;
			AdvanceTick();
		}

		if (_noiseCooldown > 0.0f) {
			_noiseCooldown -= timeMult;
		} else {
			_noiseCooldown = Random().FastFloat(300.0f, 600.0f);
			if (Random().NextFloat() < 0.5f) {
				PlaySfx("Noise"_s, 0.7f);
			}
		}
	}

	void Rapier::AdvanceTick()
	{
		_counter++;

		switch (_rapierState) {
			case RapierState::Floating: {
				_floatCounter++;
				Vector2f targetPos;
				bool found = (_floatCounter >= FloatTicksBeforeAttack && FindTarget(targetPos) && (targetPos - _pos).SqrLength() < AttackDistanceSqr);
				MoveInstantly(GetFloatPos(), MoveType::Absolute | MoveType::Force);
				ShowFrame(AnimState::Idle, _floatCounter / 8);

				// Like the original it keeps facing a player in reach, and attacks only one at its own height
				if (found) {
					SetFacingLeft(targetPos.X < _pos.X);
					if (std::floor((targetPos.Y + 4.0f) / AttackBandHeight) == std::floor((_pos.Y + 4.0f) / AttackBandHeight)) {
						ChangeState(RapierState::WindingUp);
					}
				}
				break;
			}

			case RapierState::WindingUp: {
				ShowFrame(AnimWindUp, _counter / ClipFrameTicks);
				if (_counter >= _renderer.FrameCount * ClipFrameTicks) {
					_speedPerTick = Vector2f::Zero;
					ChangeState(RapierState::Lunging);
					PlaySfx("Attack"_s, 0.7f);
					ShowFrame(AnimLunge, 0);
				}
				break;
			}

			case RapierState::Lunging: {
				Vector2f targetPos;
				if (!FindTarget(targetPos)) {
					targetPos = _pos;
				}
				_speedPerTick.X += (IsFacingLeft() ? -LungeAccelerationX : LungeAccelerationX);
				_speedPerTick.Y += (targetPos.Y - _pos.Y) * LungeSpringY;
				MoveInstantly(_speedPerTick, MoveType::Relative | MoveType::Force);
				ShowFrame(AnimLunge, _counter / 8);

				if (_counter >= LungeTicks) {
					ChangeState(RapierState::Braking);
				}
				break;
			}

			case RapierState::Braking: {
				_speedPerTick *= BrakeFactor;
				MoveInstantly(_speedPerTick, MoveType::Relative | MoveType::Force);
				ShowFrame(AnimBrake, _counter / ClipFrameTicks);

				if (_counter >= _renderer.FrameCount * ClipFrameTicks) {
					// Back by the same step in every tick, as the original (a level script that moved its origin keeps it flying so)
					_returnFrom = _pos;
					SetFacingLeft(_originPos.X < _pos.X);
					_speedPerTick = (_originPos + Vector2f(0.0f, FloatRadius) - _pos) / (float)ReturnTicks;
					ChangeState(RapierState::Returning);
				}
				break;
			}

			case RapierState::Returning: {
				MoveInstantly(_speedPerTick, MoveType::Relative | MoveType::Force);
				ShowFrame(AnimState::Idle, _counter / 8);

				if (_counter >= ReturnTicks) {
					_floatCounter = 0;
					ChangeState(RapierState::Floating);
				}
				break;
			}
		}
	}

	void Rapier::ChangeState(RapierState state)
	{
		_rapierState = state;
		_counter = 0;
	}

	std::int8_t Rapier::GetLegacyState() const
	{
		constexpr std::int8_t sFLY = 8, sFLOAT = 13;
		return (_rapierState == RapierState::Floating ? sFLOAT : sFLY);
	}

	std::int32_t Rapier::GetLegacyStep() const
	{
		switch (_rapierState) {
			case RapierState::Lunging: return 1;
			case RapierState::Braking: return 2;
			case RapierState::Returning: return 3;
			default: return 0;
		}
	}

	std::int32_t Rapier::GetLegacyCounter() const
	{
		return (_rapierState == RapierState::Floating ? _floatCounter : _counter);
	}

	void Rapier::StartFlying(std::int32_t step)
	{
		switch (step) {
			case 1: _speedPerTick = Vector2f::Zero; ChangeState(RapierState::Lunging); break;
			case 2: ChangeState(RapierState::Braking); break;
			case 3: ChangeState(RapierState::Returning); break;
			default: ChangeState(RapierState::WindingUp); break;
		}
	}

	void Rapier::StartFloating()
	{
		_floatCounter = 0;
		ChangeState(RapierState::Floating);
	}

	void Rapier::ShowFrame(AnimState anim, std::int32_t frame)
	{
		SetAnimation(anim);
		if (_renderer.FrameCount > 0) {
			SetAnimationFrame(frame % _renderer.FrameCount);
		}
	}

	Vector2f Rapier::GetFloatPos() const
	{
		float angle = (float)(_floatCounter % FloatPeriod) * (fTwoPi / FloatPeriod);
		return _originPos + Vector2f(sinf(angle) * FloatRadius, cosf(angle * 2.0f) * FloatRadius);
	}

	void Rapier::OnPersistState(ActorStateArchive& ar)
	{
		EnemyBase::OnPersistState(ar);

		ar.Value<std::uint8_t>(_rapierState);
		ar.VariableInt32(_counter);
		ar.VariableInt32(_floatCounter);
		ar.ValueAsLE(_speedPerTick.X);
		ar.ValueAsLE(_speedPerTick.Y);
		ar.ValueAsLE(_returnFrom.X);
		ar.ValueAsLE(_returnFrom.Y);

		if (ar.IsLoading() && _rapierState > RapierState::Returning) {
			_rapierState = RapierState::Floating;
		}
	}

	bool Rapier::OnPerish(ActorBase* collider)
	{
		CreateParticleDebrisOnPerish(ParticleDebrisEffect::Dissolve, Vector2f::Zero);
		PlaySfx("Die"_s);
		TryGenerateRandomDrop(collider);

		return EnemyBase::OnPerish(collider);
	}

	bool Rapier::FindTarget(Vector2f& targetPos)
	{
		float nearestSqr = FLT_MAX;
		bool found = false;
		for (auto* player : _levelHandler->GetPlayers()) {
			if (player->GetHealth() <= 0) {
				continue;
			}
			float distanceSqr = (player->GetPos() - _pos).SqrLength();
			if (distanceSqr < nearestSqr) {
				nearestSqr = distanceSqr;
				targetPos = player->GetPos();
				found = true;
			}
		}
		return found;
	}
}
