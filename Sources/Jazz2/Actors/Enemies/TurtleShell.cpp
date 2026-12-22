#include "TurtleShell.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Solid/AmmoCrate.h"
#include "../Solid/CrateContainer.h"
#include "../Solid/GemCrate.h"
#include "../Weapons/ShotBase.h"
#include "../Weapons/Thunderbolt.h"

#include <cmath>

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Enemies
{
	TurtleShell::TurtleShell()
		: _lastAngle(0.0f), _theme(0)
	{
	}

	void TurtleShell::Preload(const ActorActivationDetails& details)
	{
		uint8_t theme = details.Params[8];
		switch (theme) {
			case 0:
			default:
				PreloadMetadataAsync("Enemy/TurtleShell"_s);
				break;
			case 1: // Xmas
				PreloadMetadataAsync("Enemy/TurtleShellXmas"_s);
				break;
			case 2: // Tough (Boss)
				PreloadMetadataAsync("Boss/TurtleBossShell"_s);
				break;
		}
	}

	Task<bool> TurtleShell::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetHealthByDifficulty(1);
		_scoreValue = 100;

		SetState(ActorState::CollideWithTilesetReduced | ActorState::SkipPerPixelCollisions, true);
		if (_levelHandler->IsReforged()) {
			SetState(ActorState::CollideWithSolidObjects | ActorState::CollideWithSolidObjectsBelow, true);
		}

		EventParamsReader params(details);
		_speed.X = params.GetFloat(0);
		_externalForce.Y = params.GetFloat(4);
		_theme = params.GetUint8(8);
		switch (_theme) {
			case 0:
			default:
				async_await RequestMetadataAsync("Enemy/TurtleShell"_s);
				break;
			case 1: // Xmas
				async_await RequestMetadataAsync("Enemy/TurtleShellXmas"_s);
				break;
			case 2: // Tough (Boss)
				async_await RequestMetadataAsync("Boss/TurtleBossShell"_s);
				break;
		}

		SetAnimation(AnimState::Default);

		_canHurtPlayer = false;
		_elasticity = 0.5f;
		_stepUpReach = MaxStepHeight;
		_health = 2;

		if (std::abs(_speed.X) > 0.0f || std::abs(_externalForce.Y) > 0.0f) {
			PlaySfx("Fly"_s);
			StartBlinking();
		}

		async_return true;
	}

	void TurtleShell::OnUpdate(float timeMult)
	{
		bool isFrozen = IsFrozen();
		if (!isFrozen) {
			// Measured in JJ2+: it slides far, water brakes it hard on both axes
			bool inWater = (_pos.Y > _levelHandler->GetWaterLevel());
			float speedKept = std::pow(inWater ? WaterSpeedKeptPerTick : SpeedKeptPerTick, timeMult * TicksPerFrame);
			_speed.X *= speedKept;
			if (inWater) {
				_speed.Y *= speedKept;
			}
		}

		float speedX = _speed.X;
		float posXBefore = _pos.X;

		TileCollisionParams params = { TileDestructType::Weapon | TileDestructType::Special, _speed.Y >= 0.0f, WeaponType::Blaster, 1 };
		TryStandardMovement(timeMult, params);

		// A wall turns it back without any loss of speed, whether or not the movement above noticed it
		if (!isFrozen && std::abs(speedX) > MinBounceSpeed &&
			(speedX * _speed.X < 0.0f || std::abs(_pos.X - posXBefore) < 0.3f * std::abs(speedX) * timeMult)) {
			_speed.X = -speedX;
		}

		OnUpdateHitbox();
		UpdateFrozenState(timeMult);

		HandleBlinking(timeMult);

		if (_levelHandler->IsReforged()) {
			// Enable tilting only if Reforged
			_lastAngle = lerp(_lastAngle, _speed.X * 0.06f, timeMult * 0.2f);
			_renderer.SetRotation(_lastAngle);
		}
	}

	EventType TurtleShell::GetPersistentType() const
	{
		return EventType::SpawnedTurtleShell;
	}

	void TurtleShell::GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const
	{
		// No speed, so it isn't thrown out again with its sound
		params[8] = _theme;
	}

	void TurtleShell::OnPersistState(ActorStateArchive& ar)
	{
		EnemyBase::OnPersistState(ar);

		ar.ValueAsLE(_lastAngle);
	}

	void TurtleShell::OnUpdateHitbox()
	{
		UpdateHitbox(30, 16);
	}

	bool TurtleShell::OnPerish(ActorBase* collider)
	{
		CreateParticleDebrisOnPerish(collider);
		_levelHandler->PlayCommonSfx("Splat"_s, Vector3f(_pos.X, _pos.Y, 0.0f));

		TryGenerateRandomDrop(collider);

		return EnemyBase::OnPerish(collider);
	}

	bool TurtleShell::OnHandleCollision(ActorBase* other)
	{
		auto* shotBase = runtime_cast<Weapons::ShotBase>(other);
		if (shotBase != nullptr && shotBase->GetStrength() > 0 && shotBase->GetFrozenDuration() <= 0.0f &&
			shotBase->GetKillEffect() != ParticleDebrisEffect::Fire) {
			// Measured in JJ2+: only fire wears it down, any other shot sends it off at the speed of the shot and mends it
			if (runtime_cast<Weapons::Thunderbolt>(shotBase)) {
				_speed.X = (_pos.X < shotBase->GetPos().X ? -8.0f : 8.0f);
			} else {
				_speed.X = shotBase->GetSpeed().X;
			}
			ThawOnNextUpdate();
			_health = MendedHealth;
			StartBlinking();
			PlaySfx("Fly"_s);
			return false;
		}

		EnemyBase::OnHandleCollision(other);

		if (auto* shell = runtime_cast<TurtleShell>(other)) {
			auto otherSpeed = shell->GetSpeed();
			if (std::abs(otherSpeed.Y - _speed.Y) > 1.0f && otherSpeed.Y > 0.0f) {
				DecreaseHealth(10, this);
			} else if (std::abs(_speed.X) > std::abs(otherSpeed.X)) {
				// Handle this only in the faster of the two
				//pos.X = collider.Transform.Pos.X + (speedX >= 0 ? -1f : 1f) * (currentAnimation.Base.FrameDimensions.X + 1);
				float totalSpeed = std::abs(_speed.X) + std::abs(otherSpeed.X);

				shell->_speed.X = totalSpeed / 2 * (_speed.X < 0.0f ? -1.0f : 1.0f);
				_speed.X = totalSpeed / 2.0f * (_speed.X < 0.0f ? 1.0f : -1.0f);

				shell->DecreaseHealth(1, this);
				PlaySfx("ImpactShell"_s, 0.8f);
				return true;
			}
		} else if (auto* enemyBase = runtime_cast<EnemyBase>(other)) {
			if (enemyBase->CanCollideWithShots) {
				float absSpeed = std::abs(_speed.X);
				if (absSpeed > 2.0f) {
					_speed.X = std::max(absSpeed, 2.0f) * (_speed.X < 0.0f ? 1.0f : -1.0f);
					if (!enemyBase->GetState(ActorState::IsInvulnerable)) {
						enemyBase->DecreaseHealth(1, this);
						return true;
					}
				}
			}
		} else if (auto* crateContainer = runtime_cast<Solid::CrateContainer>(other)) {
			float absSpeed = std::abs(_speed.X);
			if (absSpeed > 2.0f) {
				_speed.X = std::max(absSpeed, 2.0f) * (_speed.X >= 0.0f ? -1.0f : 1.0f);
				crateContainer->DecreaseHealth(1, this);
				return true;
			}
		} else if (auto* ammoCrate = runtime_cast<Solid::AmmoCrate>(other)) {
			float absSpeed = std::abs(_speed.X);
			if (absSpeed > 2.0f) {
				_speed.X = std::max(absSpeed, 2.0f) * (_speed.X >= 0.0f ? -1.0f : 1.0f);
				ammoCrate->DecreaseHealth(1, this);
				return true;
			}
		} else if (auto* gemCrate = runtime_cast<Solid::GemCrate>(other)) {
			float absSpeed = std::abs(_speed.X);
			if (absSpeed > 2.0f) {
				_speed.X = std::max(absSpeed, 2.0f) * (_speed.X >= 0.0f ? -1.0f : 1.0f);
				gemCrate->DecreaseHealth(1, this);
				return true;
			}
		}

		return false;
	}

	void TurtleShell::OnHitFloor(float timeMult)
	{
		if (std::abs(_speed.Y) > 1.0f) {
			PlaySfx("ImpactGround"_s);
		}
	}
}