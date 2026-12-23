#include "Skeleton.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"

#include "../../../nCine/Base/Random.h"

namespace Jazz2::Actors::Enemies
{
	Skeleton::Skeleton()
	{
	}

	void Skeleton::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Enemy/Skeleton"_s);
	}

	Task<bool> Skeleton::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetHealthByDifficulty(3);
		_scoreValue = 200;

		SetState(ActorState::CollideWithTilesetReduced, true);

		async_await RequestMetadataAsync("Enemy/Skeleton"_s);
		// It always sets off to the right
		SetFacingLeft(false);
		SetAnimation(AnimState::Walk);

		_speed.X = DefaultSpeed;

		PlaceOnGround();

		async_return true;
	}

	void Skeleton::OnUpdate(float timeMult)
	{
		EnemyBase::OnUpdate(timeMult);

		if (_frozenTimeLeft > 0.0f) {
			return;
		}

		if (GetState(ActorState::CanJump)) {
			if (TurnAroundIfBlocked(timeMult)) {
				_speed.X = (IsFacingLeft() ? -1 : 1) * DefaultSpeed;
			}
		}
	}

	void Skeleton::OnUpdateHitbox()
	{
		UpdateHitbox(30, 30);
	}

	void Skeleton::OnHealthChanged(ActorBase* collider)
	{
		CreateSpriteDebris((AnimState)2, Random().Next(1, 3), BoneElasticity, true); // Bone

		EnemyBase::OnHealthChanged(collider);
	}

	bool Skeleton::OnPerish(ActorBase* collider)
	{
		// TODO: Sound of bones
		// TODO: Use CreateDeathDebris(collider); instead?
		CreateParticleDebrisOnPerish(ParticleDebrisEffect::Standard, Vector2f::Zero);
		_levelHandler->PlayCommonSfx("Splat"_s, Vector3f(_pos.X, _pos.Y, 0.0f));

		if (_frozenTimeLeft <= 0.0f) {
			CreateSpriteDebris((AnimState)2, Random().Next(MinBoneCount, MaxBoneCount + 1), BoneElasticity, true); // Bone
			CreateSpriteDebris((AnimState)3, 1, BoneElasticity, true); // Skull
		}

		TryGenerateRandomDrop(collider);

		return EnemyBase::OnPerish(collider);
	}
}