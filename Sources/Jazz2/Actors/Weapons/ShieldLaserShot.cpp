#include "ShieldLaserShot.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Player.h"

#include <cmath>

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Weapons
{
	ShieldLaserShot::ShieldLaserShot()
		: _age(0.0f), _expired(false)
	{
	}

	Task<bool> ShieldLaserShot::OnActivatedAsync(const ActorActivationDetails& details)
	{
		async_await ShotBase::OnActivatedAsync(details);

		// It finds what it hits by itself, see HitTargets()
		SetState(ActorState::CollideWithTileset | ActorState::CollideWithOtherActors | ActorState::ApplyGravitation, false);
		SetState(ActorState::SkipPerPixelCollisions, true);

		async_await RequestMetadataAsync("Weapon/ShieldLaser"_s);

		_strength = HitStrength;
		_health = INT32_MAX;
		_timeLeft = LifeTicks * TicksToFrames;

		_renderer.SetDrawEnabled(false);

		async_return true;
	}

	EventType ShieldLaserShot::GetPersistentType() const
	{
		return EventType::WeaponShieldLaser;
	}

	void ShieldLaserShot::OnPersistState(ActorStateArchive& ar)
	{
		ShotBase::OnPersistState(ar);

		ar.ValueAsLE(_age);
	}

	void ShieldLaserShot::OnFire(const std::shared_ptr<ActorBase>& owner, Vector2f gunspotPos, Vector2f speed, float angle, bool isFacingLeft)
	{
		_owner = owner;
		SetFacingLeft(isFacingLeft);

		// Never fired up, only along the swimming angle in water or a bit lower by the second bird, as in the original
		auto* player = runtime_cast<Player>(owner.get());
		bool inWater = (player != nullptr && player->IsInWater());
		if (!inWater && std::abs(std::sin(angle)) > 0.5f) {
			angle = 0.0f;
		}

		// From the middle of the player at the height of the gun, as JJ2+ does
		Vector2f origin = gunspotPos;
		if (owner != nullptr) {
			origin = Vector2f(owner->GetPos().X + Player::LegacyOriginOffsetX, inWater ? owner->GetPos().Y + Player::LegacyOriginOffsetY : gunspotPos.Y);
		}
		_gunspotPos = origin;

		float sinAngle, cosAngle;
		sincosApprox(angle, sinAngle, cosAngle);
		Vector2f dir = (isFacingLeft ? Vector2f(-cosAngle, -sinAngle) : Vector2f(cosAngle, sinAngle));
		_speed = dir * (HitSpeed * TickSpeedScale);

		MoveInstantly(origin, MoveType::Absolute | MoveType::Force);
		_renderer.SetRotation(angle);

		PlaySfx("Fire"_s);
	}

	void ShieldLaserShot::OnUpdate(float timeMult)
	{
		// One hit on each tick after the one it was fired on, however many of them pass in a frame
		float prevAge = _age;
		_age += timeMult / TicksToFrames;

		std::int32_t firstHit = (std::int32_t)prevAge + 1;
		std::int32_t lastHit = std::min<std::int32_t>((std::int32_t)_age, HitCount);
		if (firstHit <= lastHit) {
			Vector2f dir = GetDirection();
			for (std::int32_t i = firstHit; i <= lastHit; i++) {
				HitTargets(dir);
				DestroyTiles(dir);
			}
		}

		if (_age >= LifeTicks) {
			_expired = true;
			DecreaseHealth(INT32_MAX);
		}
	}

	Vector2f ShieldLaserShot::GetDirection() const
	{
		if (_speed.SqrLength() > 0.0001f) {
			return _speed.Normalized();
		}
		return Vector2f(IsFacingLeft() ? -1.0f : 1.0f, 0.0f);
	}

	void ShieldLaserShot::HitTargets(Vector2f dir)
	{
		// Every object whose origin is in the line, up to a little behind the start, as JJ2+ does
		SmallVector<std::shared_ptr<ActorBase>, 16> targets;
		for (const auto& actor : _levelHandler->GetActors()) {
			ActorBase* target = actor.get();
			if (target == this || target == _owner.get() || runtime_cast<ShotBase>(target) != nullptr ||
				(target->GetState() & (ActorState::CollideWithOtherActors | ActorState::IsDestroyed)) != ActorState::CollideWithOtherActors) {
				continue;
			}

			Vector2f diff = target->GetPos() - _pos;
			float along = diff.X * dir.X + diff.Y * dir.Y;
			float across = std::abs(diff.X * dir.Y - diff.Y * dir.X);
			if (along >= -HitTolerance && across <= HitTolerance) {
				targets.push_back(actor);
			}
		}

		// Hit only once the search is done, what they do may add objects to the level
		for (const auto& target : targets) {
			if (target->GetState(ActorState::IsDestroyed)) {
				continue;
			}
#if defined(WITH_ANGELSCRIPT)
			// A level script may handle the hit for the object itself
			if (HandleCollisionByOverride(target.get(), this)) {
				continue;
			}
#endif
			target->OnHandleCollision(this);
		}
	}

	void ShieldLaserShot::DestroyTiles(Vector2f dir)
	{
		auto* tiles = _levelHandler->TileMap();
		if (tiles == nullptr) {
			return;
		}

		// Any destructible scenery in the row, one tile at a time, so each one gets the full strength
		constexpr float SegmentLength = 32.0f;
		constexpr float HalfHeight = 4.0f;
		Vector2i levelSize = tiles->GetLevelBounds();
		float reach = GetLightReach(_levelHandler, _pos, dir);
		std::int32_t tilesDestroyed = 0;
		for (float distance = 0.0f; distance < reach; distance += SegmentLength) {
			Vector2f from = _pos + dir * distance;
			Vector2f to = _pos + dir * std::min<float>(distance + SegmentLength, reach);
			AABBf aabb = AABBf(std::max<float>(std::min<float>(from.X, to.X) - HalfHeight, 0.0f), std::max<float>(std::min<float>(from.Y, to.Y) - HalfHeight, 0.0f),
				std::min<float>(std::max<float>(from.X, to.X) + HalfHeight, (float)levelSize.X - 1.0f), std::min<float>(std::max<float>(from.Y, to.Y) + HalfHeight, (float)levelSize.Y - 1.0f));
			if (aabb.L >= aabb.R || aabb.T >= aabb.B) {
				continue;
			}

			TileCollisionParams params = { TileDestructType::Weapon | TileDestructType::Special | TileDestructType::IgnoreSolidTiles, false, WeaponType::TNT, HitStrength };
			tiles->IsTileEmpty(aabb, params);
			tilesDestroyed += params.TilesDestroyed;
		}

		if (tilesDestroyed > 0) {
			if (auto* player = runtime_cast<Player>(_owner.get())) {
				player->AddScore(tilesDestroyed * 50);
			}
		}
	}

	void ShieldLaserShot::OnUpdateHitbox()
	{
		AABBInner = AABBf(_pos.X - 2.0f, _pos.Y - 2.0f, _pos.X + 2.0f, _pos.Y + 2.0f);
	}

	void ShieldLaserShot::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		if (_age < LifeTicks) {
			Vector2f dir = GetDirection();
			EmitBeamLights(lights, _pos, dir, GetLightReach(_levelHandler, _pos, dir));
		}
	}

	void ShieldLaserShot::OnEmitRemotedLights(SmallVectorImpl<LightEmitter>& lights)
	{
	}

	float ShieldLaserShot::GetLightReach(ILevelHandler* levelHandler, Vector2f pos, Vector2f dir)
	{
		float reach = MaxLightReach;
		if (auto* tiles = levelHandler->TileMap()) {
			Vector2i levelSize = tiles->GetLevelBounds();
			if (dir.X > 0.001f) {
				reach = std::min<float>(reach, ((float)levelSize.X - pos.X) / dir.X);
			} else if (dir.X < -0.001f) {
				reach = std::min<float>(reach, -pos.X / dir.X);
			}
			if (dir.Y > 0.001f) {
				reach = std::min<float>(reach, ((float)levelSize.Y - pos.Y) / dir.Y);
			} else if (dir.Y < -0.001f) {
				reach = std::min<float>(reach, -pos.Y / dir.Y);
			}
		}
		return std::max<float>(reach, 0.0f);
	}

	void ShieldLaserShot::EmitBeamLights(SmallVectorImpl<LightEmitter>& lights, Vector2f pos, Vector2f dir, float reach)
	{
		// Lights close enough to merge into an even row about 8 px tall
		constexpr float Spacing = 4.0f;
		std::int32_t count = (std::int32_t)(reach / Spacing) + 1;
		for (std::int32_t i = 0; i < count; i++) {
			auto& light = lights.emplace_back();
			light.Pos = pos + dir * (i * Spacing);
			light.Intensity = 0.5f;
			light.Brightness = 0.45f;
			light.RadiusNear = 3.0f;
			light.RadiusFar = 8.0f;
		}
	}

	bool ShieldLaserShot::OnHandleCollision(ActorBase* other)
	{
		return false;
	}

	WeaponType ShieldLaserShot::GetWeaponType()
	{
		return WeaponType::Blaster;
	}

	bool ShieldLaserShot::ThawsFrozen() const
	{
		return true;
	}

	ParticleDebrisEffect ShieldLaserShot::GetKillEffect()
	{
		// It burns what it kills as the other fire weapons, unless a script changed it
		ParticleDebrisEffect effect = ShotBase::GetKillEffect();
		return (effect != ParticleDebrisEffect::Unknown ? effect : ParticleDebrisEffect::Fire);
	}

	bool ShieldLaserShot::OnPerish(ActorBase* collider)
	{
		// Nothing it hits stops it, it's gone only once its time is up
		if (!_expired) {
			_health = INT32_MAX;
			return false;
		}

		return ShotBase::OnPerish(collider);
	}

	void ShieldLaserShot::OnHitWall(float timeMult)
	{
	}

	void ShieldLaserShot::OnRicochet()
	{
	}
}
