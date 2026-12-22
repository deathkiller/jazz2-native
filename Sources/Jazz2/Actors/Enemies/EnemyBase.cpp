#include "EnemyBase.h"
#include "../../ILevelHandler.h"
#include "../../Events/EventMap.h"
#include "../../Tiles/TileMap.h"
#include "../Weapons/ShotBase.h"
#include "../Weapons/ShieldFireShot.h"
#include "../Weapons/ToasterShot.h"
#include "../Weapons/Thunderbolt.h"
#include "../Weapons/TNT.h"
#include "../Explosion.h"
#include "../Player.h"
#include "../Solid/Pole.h"
#include "../Solid/PushableBox.h"

#include "../../../nCine/Base/Random.h"

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Enemies
{
	EnemyBase::EnemyBase()
		: CanCollideWithShots(true), _canHurtPlayer(true), _scoreValue(0), _blinkingTimeout(0.0f), _walkFloorY(0), _inheritsDrop(false)
	{
	}

	void EnemyBase::OnUpdate(float timeMult)
	{
		ActorBase::OnUpdate(timeMult);

		HandleBlinking(timeMult);
	}

	void EnemyBase::AddScoreToCollider(ActorBase* collider)
	{
		GiveScore(collider, _scoreValue);
		_scoreValue = 0;
	}

	void EnemyBase::SetHealthByDifficulty(std::int32_t health)
	{
		// The original does not scale enemy health by difficulty
		if (_levelHandler->IsReforged()) {
			switch (_levelHandler->GetDifficulty()) {
				case GameDifficulty::Easy: health = (std::int32_t)std::round(health * 0.6f); break;
				case GameDifficulty::Hard: health = (std::int32_t)std::round(health * 1.4f); break;
			}
		}

		_health = std::max<std::int32_t>(health, 1);
		_maxHealth = _health;
	}

	void EnemyBase::PlaceOnGround()
	{
		if (!GetState(ActorState::CollideWithTileset | ActorState::ApplyGravitation)) {
			return;
		}

		OnUpdateHitbox();

		TileCollisionParams params = { TileDestructType::None, _speed.Y >= 0.0f };
		if (_levelHandler->IsPositionEmpty(this, AABBInner, params)) {
			// Apply instant gravitation
			std::int32_t i = 10;
			while (i-- > 0 && MoveInstantly(Vector2f(0.0f, 4.0f), MoveType::Relative, params)) {
				// Try it multiple times
			}
		} else {
			// Enemy is probably stuck inside a tile, move up
			std::int32_t i = 1;
			while (i++ <= 6 && !MoveInstantly(Vector2f(0.0f, i * -4.0f), MoveType::Relative, params)) {
				// Try it multiple times
			}
		}
	}

	bool EnemyBase::CanWalkOn(float distance, bool looksBehind)
	{
		// Measured in JJ2+: each walker checks the floor, a wall 16 px above it and Stop Enemy at the front edge of its frame
		float lookAhead = GetTurnLookAhead() * (distance < 0.0f ? -1.0f : 1.0f);
		float checkX = _pos.X + lookAhead;

		ActorState prevState = GetState();
		SetState(ActorState::CollideWithTilesetReduced, false);
		SetState(ActorState::SkipPerPixelCollisions, true);

		TileCollisionParams params = { TileDestructType::None, true };
		// The first solid row under its middle, or right below its feet if there is none
		std::int32_t feetY = (std::int32_t)std::ceil(AABBInner.B) + 1;
		std::int32_t floorY = feetY;
		for (std::int32_t y = feetY - 5; y < feetY + 7; y++) {
			if (!_levelHandler->IsPositionEmpty(this, AABBf(_pos.X - 0.5f, (float)y, _pos.X + 0.5f, (float)y), params)) {
				floorY = y;
				break;
			}
		}
		// Measured in JJ2+: a bump in the way doesn't lift a walker, the checks stay at the lowest floor it walked on
		if (_walkFloorY < floorY || _walkFloorY - floorY > WallProbeHeight) {
			_walkFloorY = floorY;
		}
		std::int32_t wallY = _walkFloorY - WallProbeHeight;

		AABBf aabbAhead = AABBf(distance < 0.0f ? AABBInner.L + distance : AABBInner.R, AABBInner.T, distance < 0.0f ? AABBInner.L : AABBInner.R + distance, AABBInner.B - 2.0f);
		bool success = _levelHandler->IsPositionEmpty(this, aabbAhead, params);
		if (success) {
			auto* tiles = _levelHandler->TileMap();
			success = (tiles == nullptr || tiles->IsTilePointEmpty((std::int32_t)checkX, wallY, true));
		}
		if (success) {
			// Measured in JJ2+: a drop of 2 px or more at that point counts as a ledge, so it doesn't walk down slopes
			AABBf floorAhead = AABBf(checkX - 0.5f, (float)(_walkFloorY - 4), checkX + 0.5f, (float)(_walkFloorY + 1));
			success = !_levelHandler->IsPositionEmpty(this, floorAhead, params);
		}

		SetState(prevState);

		if (!success) {
			return false;
		}

		bool isStop = false;
		ReadStopEnemy(checkX, (float)_walkFloorY, isStop);
		ReadStopEnemy(checkX, (float)wallY, isStop);
		if (!isStop || !looksBehind) {
			return !isStop;
		}

		// The original reads the tile behind it too and turns only if that one has no Stop Enemy, without a tile it walks on
		ReadStopEnemy(_pos.X - lookAhead, (float)wallY, isStop);
		return isStop;
	}

	bool EnemyBase::TurnAroundIfBlocked(float timeMult, bool looksBehind)
	{
		float dir = (IsFacingLeft() ? -1.0f : 1.0f);
		if (CanWalkOn(dir * std::max<float>(std::abs(_speed.X) * 4.0f, 1.0f), looksBehind)) {
			return false;
		}

		TileCollisionParams params = { TileDestructType::None, true };
		if (!_levelHandler->IsPositionEmpty(this, AABBInner, params)) {
			// It's stuck inside a wall, lift it out
			MoveInstantly(Vector2f(0.0f, -2.0f), MoveType::Relative | MoveType::Force);
			return false;
		}

		// It takes back the step that brought it there, with a wall also behind it stays in place like in the original
		MoveInstantly(Vector2f(-_speed.X * timeMult, 0.0f), MoveType::Relative);
		auto* tiles = _levelHandler->TileMap();
		if (looksBehind && tiles != nullptr &&
			!tiles->IsTilePointEmpty((std::int32_t)(_pos.X - dir * GetTurnLookAhead()), _walkFloorY - WallProbeHeight, true)) {
			return false;
		}

		SetFacingLeft(!IsFacingLeft());
		return true;
	}

	void EnemyBase::ReadStopEnemy(float x, float y, bool& isStop) const
	{
		auto* tiles = _levelHandler->TileMap();
		auto* events = _levelHandler->EventMap();
		if (tiles == nullptr || events == nullptr) {
			return;
		}

		std::uint16_t tile = tiles->GetPlacedTile((std::int32_t)x / TileSet::DefaultTileSize, (std::int32_t)y / TileSet::DefaultTileSize);
		if ((tile & (TileMap::TileIndexMask | TileMap::TileFlagAnimated)) != 0) {
			std::uint8_t* eventParams;
			isStop = (events->GetEventByPosition(x, y, &eventParams) == EventType::AreaStopEnemy);
		}
	}

	float EnemyBase::GetTurnLookAhead() const
	{
		constexpr float DefaultLookAhead = 21.0f;

		GraphicResource* res = (_currentTransition != nullptr ? _currentTransition : _currentAnimation);
		if (res == nullptr || res->Base == nullptr || res->Base->Mask == nullptr) {
			return DefaultLookAhead;
		}

		const std::uint8_t* mask = res->Base->Mask.get();
		std::int32_t frame = std::min<std::int32_t>(_renderer.CurrentFrame, res->Base->FrameCount - 1);
		std::int32_t stride = res->Base->GetMaskStride();
		Recti rect = res->Base->GetFrameRect(frame);
		for (std::int32_t x = rect.W - 1; x >= 0; x--) {
			for (std::int32_t y = 0; y < rect.H; y++) {
				if (IsMaskPixelSolid(mask, (rect.Y + y) * stride + rect.X + x)) {
					return (float)(x + 1 - res->Base->GetFrameAnchor(frame).X);
				}
			}
		}
		return DefaultLookAhead;
	}

	void EnemyBase::TakeHit(std::int32_t damage, ActorBase* collider)
	{
		bool wasFrozen = IsFrozen();
		DecreaseHealth(wasFrozen ? GetFrozenHitDamage(damage) : damage, collider);
		// One that dies of it stays frozen to shatter
		if (wasFrozen && _health > 0) {
			ThawOnNextUpdate();
		}
	}

	Player* EnemyBase::FindNearestPlayer(float maxDistanceSqr, float* distanceSqr) const
	{
		Player* result = nullptr;
		float bestSqr = maxDistanceSqr;

		for (auto* player : _levelHandler->GetPlayers()) {
			if (player->GetHealth() <= 0) {
				continue;
			}

			float distSqr = (player->GetPos() - _pos).SqrLength();
			if (distSqr < bestSqr) {
				bestSqr = distSqr;
				result = player;
			}
		}

		if (distanceSqr != nullptr) {
			*distanceSqr = bestSqr;
		}
		return result;
	}

	bool EnemyBase::IsCooperative() const
	{
		// Sugar rush is allowed in exactly the same modes
		return _levelHandler->CanActivateSugarRush();
	}

	std::int32_t EnemyBase::GetDifficultyIndex() const
	{
		switch (_levelHandler->GetDifficulty()) {
			case GameDifficulty::Easy: return 0;
			case GameDifficulty::Hard: return 2;
			default: return 1;
		}
	}

	std::int32_t EnemyBase::GetElapsedTicks() const
	{
		return (std::int32_t)(_levelHandler->GetElapsedFrames() * TicksPerFrame);
	}

	Vector2f EnemyBase::ClampAboveWater(Vector2f pos) const
	{
		float waterLevel = _levelHandler->GetWaterLevel() - 12.0f;
		if (pos.Y > waterLevel) {
			pos.Y = waterLevel;
		}
		return pos;
	}

	float EnemyBase::Sin1024(std::int32_t angle)
	{
		return sinf((float)(angle & 1023) * (fTwoPi / 1024.0f));
	}

	bool EnemyBase::CanMakeRandomDrop() const
	{
		return (_inheritsDrop || (GetState() & (ActorState::IsCreatedFromEventMap | ActorState::IsFromGenerator)) != ActorState::None);
	}

	void EnemyBase::TryGenerateRandomDrop(ActorBase* collider)
	{
		// Measured in JJ2+: only an enemy of the level worth some points leaves something, and only for a player who shot it
		auto* shotBase = runtime_cast<Weapons::ShotBase>(collider);
		auto* player = (shotBase != nullptr || runtime_cast<Weapons::TNT>(collider) ? GetPlayerOfCollider(collider) : nullptr);
		if (player == nullptr || _scoreValue == 0 || !IsCooperative() || !CanMakeRandomDrop()) {
			return;
		}

		// Every 8th kill of the player leaves Fast Fire, one in 5 (Blaster) or 10 of the others leaves a carrot or a gem
		static std::uint8_t killCounts[UINT8_MAX + 1];
		EventType dropType;
		std::uint8_t eventParams[SpawnParamsSize] = {};
		if ((++killCounts[player->GetPlayerIndex()] & 7) == 0) {
			dropType = EventType::FastFire;
		} else {
			bool isPlainBlaster = (shotBase != nullptr && shotBase->GetWeaponType() == WeaponType::Blaster && !shotBase->IsUpgraded());
			if (Random().Next(0, isPlainBlaster ? 5 : 10) != 0) {
				return;
			}
			std::uint32_t pick = Random().Next(0, 4);
			dropType = (pick == 0 ? EventType::Carrot : EventType::Gem);
			// Red, green or blue
			eventParams[0] = (std::uint8_t)(pick == 0 ? 0 : pick - 1);
		}

		Vector3i pos = Vector3i((std::int32_t)_pos.X, (std::int32_t)(_pos.Y - Random().NextFloat(0.0f, 16.0f)), _renderer.GetLayer());
		std::shared_ptr<ActorBase> actor = _levelHandler->EventSpawner()->SpawnEvent(dropType, eventParams, ActorState::None, pos);
		if (actor != nullptr) {
			_levelHandler->AddActor(actor);
		}
	}

	bool EnemyBase::OnHandleCollision(ActorBase* other)
	{
		if (!GetState(ActorState::IsInvulnerable)) {
			if (auto* shotBase = runtime_cast<Weapons::ShotBase>(other)) {
				if (shotBase->GetStrength() > 0) {
					if (shotBase->GetFrozenDuration() > 0.0f) {
						DecreaseHealth(shotBase->GetStrength(), shotBase);
					} else {
						TakeHit(shotBase->GetStrength(), shotBase);
					}
				}
				// Collision must also be processed by the shot
				//return true;
			} else if (auto* tnt = runtime_cast<Weapons::TNT>(other)) {
				TakeHit(5, tnt);
				return true;
			} else if (auto* pole = runtime_cast<Solid::Pole>(other)) {
				if (_levelHandler->IsReforged()) {
					bool hit;
					switch (pole->GetFallDirection()) {
						case Solid::Pole::FallDirection::Left: hit = (_pos.X < pole->GetPos().X); break;
						case Solid::Pole::FallDirection::Right: hit = (_pos.X > pole->GetPos().X); break;
						default: hit = false; break;
					}
					if (hit) {
						DecreaseHealth(10, pole);
						return true;
					}
				}
			} else if (auto* pushableBox = runtime_cast<Solid::PushableBox>(other)) {
				if (_levelHandler->IsReforged() && pushableBox->GetSpeed().Y > 0.0f && pushableBox->AABBInner.B < _pos.Y) {
					DecreaseHealth(10, pushableBox);
					return true;
				}
			}
		}

		return ActorBase::OnHandleCollision(other);
	}

	bool EnemyBase::CanCauseDamage(ActorBase* collider)
	{
		return !IsInvulnerable() && CanCollideWithShots;
	}

	void EnemyBase::OnPersistState(ActorStateArchive& ar)
	{
		ActorBase::OnPersistState(ar);

		ar.Flags8(CanCollideWithShots, _canHurtPlayer, _inheritsDrop);
		// Score is cleared once it's awarded, so the same enemy cannot be scored twice
		ar.VariableUint32(_scoreValue);
		ar.VariableInt32(_walkFloorY);
	}

	void EnemyBase::OnHealthChanged(ActorBase* collider)
	{
		StartBlinking();
	}

	bool EnemyBase::OnPerish(ActorBase* collider)
	{
		AddScoreToCollider(collider);

		return ActorBase::OnPerish(collider);
	}

	void EnemyBase::StartBlinking()
	{
		if (_frozenTimeLeft > 0.0f) {
			return;
		}

		if (_blinkingTimeout <= 0.0f) {
			_renderer.Initialize(ActorRendererType::WhiteMask);
		}

		_blinkingTimeout = 6.0f;
	}

	void EnemyBase::HandleBlinking(float timeMult)
	{
		if (_blinkingTimeout > 0.0f) {
			_blinkingTimeout -= timeMult;
			if (_blinkingTimeout <= 0.0f) {
				_renderer.Initialize(ActorRendererType::Default);
			}
		}
	}
}