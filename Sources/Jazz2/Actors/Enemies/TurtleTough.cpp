#include "TurtleTough.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Explosion.h"
#include "../Player.h"
#include "../Solid/PushableBox.h"

namespace Jazz2::Actors::Enemies
{
	TurtleTough::TurtleTough()
	{
	}

	void TurtleTough::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Enemy/TurtleTough"_s);
	}

	Task<bool> TurtleTough::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetHealthByDifficulty(4);
		_scoreValue = 500;

		SetState(ActorState::CollideWithTilesetReduced, true);

		async_await RequestMetadataAsync("Enemy/TurtleTough"_s);
		// It always sets off to the right
		SetFacingLeft(false);
		SetAnimation(AnimState::Walk);

		_speed.X = DefaultSpeed;

		PlaceOnGround();

		async_return true;
	}

	void TurtleTough::OnUpdate(float timeMult)
	{
		EnemyBase::OnUpdate(timeMult);

		if (_frozenTimeLeft > 0.0f) {
			return;
		}

		if (GetState(ActorState::CanJump)) {
			if (TurnAroundIfBlocked(timeMult)) {
				_speed.X = (IsFacingLeft() ? -1.0f : 1.0f) * DefaultSpeed;
			}
		}
	}

	void TurtleTough::OnUpdateHitbox()
	{
		UpdateHitbox(30, 40);
	}

	bool TurtleTough::OnPerish(ActorBase* collider)
	{
		CreateParticleDebrisOnPerish(collider);
		_levelHandler->PlayCommonSfx("Splat"_s, Vector3f(_pos.X, _pos.Y, 0.0f));

		if (!runtime_cast<Solid::PushableBox>(collider)) {
			// Show explosion only if it was not killed by pushable box
			Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() - 2), Explosion::Type::Large);
		}

		TryGenerateRandomDrop(collider);

		return EnemyBase::OnPerish(collider);
	}
}