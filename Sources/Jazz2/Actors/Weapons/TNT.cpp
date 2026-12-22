#include "TNT.h"
#include "ShotBase.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Player.h"
#include "../Enemies/EnemyBase.h"

#include "../../../nCine/Base/Random.h"

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Weapons
{
	TNT::TNT()
		: _proximityLeft(0.0f), _timeLeft(0.0f), _lightIntensity(0.0f), _isExploded(false)
	{
	}

	Task<bool> TNT::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_timeLeft = FuseTicks * TicksToFrames;
		_preexplosionTime = (std::int32_t)_timeLeft / 16;

		SetState(ActorState::CollideWithTileset | ActorState::CollideWithOtherActors | ActorState::CollideWithSolidObjects | ActorState::ApplyGravitation, false);


		async_await RequestMetadataAsync("Weapon/TNT"_s);

		SetAnimation(AnimState::Idle);

		async_return true;
	}

	EventType TNT::GetPersistentType() const
	{
		return EventType::WeaponTNT;
	}

	void TNT::OnPersistState(ActorStateArchive& ar)
	{
		ActorBase::OnPersistState(ar);

		ar.Ref(_owner);
		ar.ValueAsLE(_proximityLeft);
		ar.ValueAsLE(_timeLeft);
		ar.ValueAsLE(_lightIntensity);
		ar.VariableInt32(_preexplosionTime);
		ar.Bool(_isExploded);

		// The explosion isn't stored, it plays again to its end
		if (ar.IsLoading() && _isExploded) {
			SetTransition(AnimState::TransitionActivate, false, [this]() {
				DecreaseHealth(INT32_MAX);
			});
		}
	}

	Player* TNT::GetOwner()
	{
		return runtime_cast<Player>(_owner.get());
	}

	std::int32_t TNT::GetBlastDamage(Vector2f pos) const
	{
		// The nearer the blast, the harder it hits
		Vector2f delta = _pos - pos;
		float distanceSqr = delta.X * delta.X + delta.Y * delta.Y;
		if (distanceSqr >= BlastRadius * BlastRadius) {
			return 0;
		}
		return 1 + std::int32_t((BlastRadius * BlastRadius - distanceSqr) * float(MaxBlastDamage - 1) / (BlastRadius * BlastRadius));
	}

	void TNT::OnFire(const std::shared_ptr<ActorBase>& owner)
	{
		_owner = owner;

		// Exactly where the owner is, a rounded position throws them aside if they don't move away
		MoveInstantly(owner->GetPos() + Vector2f(Player::LegacyOriginOffsetX, Player::LegacyOriginOffsetY), MoveType::Absolute | MoveType::Force);
	}

	void TNT::OnUpdate(float timeMult)
	{
		ActorBase::OnUpdate(timeMult);

		if (_timeLeft > 0.0f) {
			_timeLeft -= timeMult;

			if (_timeLeft > PreBlastTicks * TicksToFrames) {
				bool isSetOff = TryHitByShot();
				// Something near sets the TNT off too, it looks every few ticks
				_proximityLeft -= timeMult;
				if (_proximityLeft <= 0.0f) {
					_proximityLeft += ProximityTicks * TicksToFrames;
					isSetOff = (isSetOff || IsSomethingNear());
				}
				if (isSetOff) {
					_timeLeft = PreBlastTicks * TicksToFrames;
				}
			} else {
				std::int32_t fraction = (std::int32_t)_timeLeft / 16;
				if (_preexplosionTime != fraction) {
					_preexplosionTime = fraction;

					_renderer.SetScale(5.0f);
					if (_noise == nullptr) {
						_noise = PlaySfx(Random().NextBool() ? "Bell1"_s : "Bell2"_s);
					} else if (!_noise->IsPlaying()) {
						_noise->Play();
					}
				}
				_renderer.SetScale(_renderer.GetScale() - timeMult * 0.36f);
			}
		} else if (!_isExploded) {
			_isExploded = true;
			_lightIntensity = 0.8f;

			if (_explosionOverride) {
				// Another explosion where it blows up, it's gone once its light is
				_renderer.SetDrawEnabled(false);
				_explosionOverride(_pos);
			} else {
				SetTransition(AnimState::TransitionActivate, false, [this]() {
					DecreaseHealth(INT32_MAX);
				});
			}

			_renderer.SetScale(1.0f);
			PlaySfx("Explosion"_s);

			// A blast of a player that was just hurt does nothing, as in the original
			auto* owner = GetOwner();
			if (owner == nullptr || !owner->IsBlinking()) {
				Blast();
			}
		} else {
			_lightIntensity -= timeMult * 0.02f;
			_renderer.SetScale(_renderer.GetScale() + timeMult * 0.01f);
			if (_explosionOverride && _lightIntensity <= 0.0f) {
				DecreaseHealth(INT32_MAX);
			}
		}
	}

	bool TNT::IsWithin(Vector2f pos, float range) const
	{
		return (std::abs(pos.X - _pos.X) < range && std::abs(pos.Y - _pos.Y) < range);
	}

	bool TNT::TryHitByShot()
	{
		// Looked up from here, everything else is broken by a TNT it touches
		AABBf area = AABBf(AABBInner.L - 32.0f, AABBInner.T - 32.0f, AABBInner.R + 32.0f, AABBInner.B + 32.0f);
		bool isHit = false;
		_levelHandler->FindCollisionActorsByAABB(this, area, [this, &isHit](ActorBase* actor) {
			auto* shot = runtime_cast<ShotBase>(actor);
			if (shot != nullptr && (IsCollidingWith(shot) || shot->HasCrossedOver(this))) {
				shot->DecreaseHealth(1, this);
				isHit = true;
				return false;
			}
			return true;
		});
		return isHit;
	}

	bool TNT::IsSomethingNear()
	{
		bool isNear = false;
		_levelHandler->FindCollisionActorsByAABB(this, AABBf(_pos.X - ProximityRange, _pos.Y - ProximityRange,
				_pos.X + ProximityRange, _pos.Y + ProximityRange), [this, &isNear](ActorBase* actor) {
			isNear = IsSetOffBy(actor);
			return !isNear;
		});
		if (isNear) {
			return true;
		}

		auto* tiles = _levelHandler->TileMap();
		if (tiles == nullptr) {
			return false;
		}

		// Destructible scenery counts as an object in the middle of its tile
		constexpr float TileSize = float(TileSet::DefaultTileSize);
		std::int32_t left = std::max<std::int32_t>(std::int32_t((_pos.X - ProximityRange) / TileSize), 0);
		std::int32_t top = std::max<std::int32_t>(std::int32_t((_pos.Y - ProximityRange) / TileSize), 0);
		std::int32_t right = std::int32_t((_pos.X + ProximityRange) / TileSize);
		std::int32_t bottom = std::int32_t((_pos.Y + ProximityRange) / TileSize);
		TileCollisionParams params = { TileDestructType::Special | TileDestructType::Weapon | TileDestructType::IgnoreSolidTiles, false, WeaponType::TNT, 8 };
		for (std::int32_t y = top; y <= bottom; y++) {
			for (std::int32_t x = left; x <= right; x++) {
				Vector2f center = Vector2f((float(x) + 0.5f) * TileSize, (float(y) + 0.5f) * TileSize);
				if (IsWithin(center, ProximityRange) &&
					tiles->CanBeDestroyed(AABBf(center.X - 1.0f, center.Y - 1.0f, center.X + 1.0f, center.Y + 1.0f), params)) {
					return true;
				}
			}
		}
		return false;
	}

	bool TNT::IsSetOffBy(ActorBase* actor)
	{
		if (auto* player = runtime_cast<Player>(actor)) {
			// A blinking player doesn't set it off, as in the original
			return (IsWithin(player->GetPos(), PlayerProximityRange) && player->CanCauseDamage(this) && !player->IsBlinking());
		}
		if (!IsWithin(actor->GetPos(), ProximityRange)) {
			return false;
		}
		if (runtime_cast<Enemies::EnemyBase>(actor)) {
			return actor->CanCauseDamage(this);
		}

		// Measured in the original, neither the monitors and the crates of a weapon nor most of what is collected do
		const std::uint8_t* params = actor->GetSpawnEventParams();
		switch (actor->GetSpawnEventType()) {
			case EventType::Crate:
			case EventType::Barrel:
			case EventType::BarrelAmmo:
			case EventType::CrateGem:
			case EventType::BarrelGem:
			case EventType::TriggerCrate:
			case EventType::BirdCage:
			case EventType::PowerUpMorph:
			case EventType::PowerUpShield:
			case EventType::Pole:
			case EventType::OneUp:
			case EventType::CarrotInvincible:
			case EventType::GemRing:
			case EventType::Copter:
			case EventType::SteamNote:
				return true;
			case EventType::CrateAmmo:
				return (params[0] == std::uint8_t(WeaponType::Blaster));
			case EventType::Ammo:
				return (params[0] == std::uint8_t(WeaponType::Freezer));
			case EventType::Carrot:
				return (params[0] == 0);
			default:
				return false;
		}
	}

	void TNT::Blast()
	{
		_levelHandler->FindCollisionActorsByRadius(_pos.X, _pos.Y, BlastRadius, [this](ActorBase* actor) {
#if defined(WITH_ANGELSCRIPT)
			// A level script may handle the blast for the object itself
			if (HandleCollisionByOverride(actor, this)) {
				return true;
			}
#endif
			auto* enemy = runtime_cast<Enemies::EnemyBase>(actor);
			if (enemy == nullptr) {
				// It throws its owner too, but no other player it can't hurt
				auto* player = runtime_cast<Player>(actor);
				if (player != nullptr && (player == _owner.get() || (player->CanCauseDamage(this) && !player->IsBlinking())) &&
					player->ApplyBlastPush(_pos, BlastRadius)) {
					_levelHandler->HandlePlayerPushed(player);
				}
				actor->OnHandleCollision(this);
			} else if (!enemy->GetState(ActorState::IsInvulnerable)) {
				std::int32_t damage = GetBlastDamage(enemy->GetPos());
				if (damage > 0) {
					// Some bosses lose one point to a blast however close it is, as in the original
					if (enemy->TakesSingleBlastDamage()) {
						damage = 1;
					}
					enemy->TakeHit(damage, this);
				}
			}
			return true;
		});

		// Only the nearest other TNT goes off next, one that already counts down starts again
		TNT* nearest = nullptr;
		float nearestDistanceSqr = BlastRadius * BlastRadius;
		for (const auto& actor : _levelHandler->GetActors()) {
			auto* tnt = runtime_cast<TNT>(actor.get());
			if (tnt != nullptr && tnt != this && !tnt->_isExploded) {
				float distanceSqr = (tnt->_pos - _pos).SqrLength();
				if (distanceSqr < nearestDistanceSqr) {
					nearest = tnt;
					nearestDistanceSqr = distanceSqr;
				}
			}
		}
		if (nearest != nullptr) {
			nearest->_timeLeft = PreBlastTicks * TicksToFrames;
		}

		auto* tiles = _levelHandler->TileMap();
		if (tiles != nullptr) {
			AABBf aabb = AABBf(_pos.X - 72.0f, _pos.Y - 72.0f, _pos.X + 72.0f, _pos.Y + 72.0f);
			TileCollisionParams params = { TileDestructType::Special | TileDestructType::Weapon | TileDestructType::IgnoreSolidTiles, false, WeaponType::TNT, 8 };
			tiles->IsTileEmpty(aabb, params);
			if (params.TilesDestroyed > 0) {
				if (auto* player = GetOwner()) {
					player->AddScore(params.TilesDestroyed * 50);
				}
			}
		}
	}

	void TNT::SetExplosionOverride(Function<void(Vector2f)>&& callback)
	{
		_explosionOverride = Death::move(callback);
	}

	void TNT::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		if (_lightIntensity > 0.0f) {
			auto& light = lights.emplace_back();
			light.Pos = _pos;
			light.Intensity = _lightIntensity;
			light.Brightness = _lightIntensity * 0.6f;
			light.RadiusNear = 5.0f;
			light.RadiusFar = 120.0f;
		}
	}
}