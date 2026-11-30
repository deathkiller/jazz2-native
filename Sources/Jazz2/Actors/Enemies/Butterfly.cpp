#include "Butterfly.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileSet.h"
#include "../Player.h"

namespace Jazz2::Actors::Enemies
{
	namespace
	{
		// Its speed and heading measured in JJ2+, when a generator spawns it
		constexpr std::int32_t GeneratedSpeed = 8;
		constexpr std::int32_t GeneratedHeading = 6;
		constexpr float FaceDistance = 256.0f;
	}

	Butterfly::Butterfly()
	{
	}

	void Butterfly::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Enemy/Butterfly"_s);
	}

	Task<bool> Butterfly::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetState(ActorState::CollideWithTileset | ActorState::ApplyGravitation, false);

		SetHealthByDifficulty(1);
		_scoreValue = 10;

		std::int32_t speed = details.Params[0];
		std::int32_t heading = details.Params[1];
		if (details.Params[2] != 0) {
			speed = GeneratedSpeed;
			heading = GeneratedHeading;
		}
		// It moves to a fixed place in its tile, 10 px from the left and 4 px from the top in JJ2+ (whose objects are 1 px
		// up and to the left of ours)
		Vector2i tile = Vector2i((std::int32_t)details.Pos.X / Tiles::TileSet::DefaultTileSize, (std::int32_t)details.Pos.Y / Tiles::TileSet::DefaultTileSize);
		_pos = Vector2f(tile.X * Tiles::TileSet::DefaultTileSize + 11.0f, tile.Y * Tiles::TileSet::DefaultTileSize + 5.0f);
		_flight.Start(heading, speed, tile);

		async_await RequestMetadataAsync("Enemy/Butterfly"_s);
		SetAnimation(AnimState::Idle);
		SetFacingLeft(false);
		UpdateFrame();

		async_return true;
	}

	void Butterfly::OnUpdate(float timeMult)
	{
		OnUpdateHitbox();
		HandleBlinking(timeMult);
		UpdateFrozenState(timeMult);

		if (_frozenTimeLeft > 0.0f) {
			return;
		}

		MoveInstantly(_flight.Update(_levelHandler, _pos, timeMult), MoveType::Absolute | MoveType::Force);
		if (std::int32_t facing = _flight.TakeFacingChange()) {
			SetFacingLeft(facing < 0);
		}
		// Not flying sideways, it faces a player near it
		if (_flight.GetSpeed().X == 0.0f) {
			if (Player* player = FindNearestPlayer(FaceDistance * FaceDistance)) {
				SetFacingLeft(player->GetPos().X <= _pos.X);
			}
		}

		UpdateFrame();
	}

	void Butterfly::UpdateFrame()
	{
		// Measured in JJ2+: frames 0-2 fly up or down, 3-5 diagonally up, 7-9 sideways and 9-11 diagonally down, the
		// wings beat every 8 ticks in step with all the others
		static constexpr std::int32_t FirstFrames[8] = { 7, 9, 0, 9, 7, 3, 0, 3 };
		std::int32_t frame = FirstFrames[(_flight.GetAngle() >> 7) & 7] + (GetElapsedTicks() >> 3) % 3;
		SetAnimationFrame(std::min(frame, std::max<std::int32_t>(_renderer.FrameCount, 1) - 1));
	}

	void Butterfly::OnSerializeState(Stream& dest)
	{
		EnemyBase::OnSerializeState(dest);

		_flight.Serialize(dest);
	}

	void Butterfly::OnDeserializeState(Stream& src)
	{
		EnemyBase::OnDeserializeState(src);

		_flight.Deserialize(src, _pos);
	}

	bool Butterfly::OnPerish(ActorBase* collider)
	{
		CreateParticleDebrisOnPerish(collider);
		_levelHandler->PlayCommonSfx("Splat"_s, Vector3f(_pos.X, _pos.Y, 0.0f));

		TryGenerateRandomDrop();

		return EnemyBase::OnPerish(collider);
	}
}
