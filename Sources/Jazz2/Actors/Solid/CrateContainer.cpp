#include "CrateContainer.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Player.h"
#include "../Weapons/ShotBase.h"
#include "../Weapons/TNT.h"

namespace Jazz2::Actors::Solid
{
	CrateContainer::CrateContainer()
	{
	}

	void CrateContainer::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Object/Crate/Generic"_s);
	}

	Task<bool> CrateContainer::OnActivatedAsync(const ActorActivationDetails& details)
	{
		Movable = true;

		EventParamsReader params(details);
		EventType eventType = (EventType)params.GetUint16(0);
		std::int32_t count = params.GetUint8(2);
		// The parameters of the content end where the extra content starts, if there is any
		std::int32_t contentParamsSize = (AddExtraContent(params) ? ExtraContentOffset : 16) - 3;
		if (eventType != EventType::Empty && count > 0) {
			AddContent(eventType, count, &details.Params[3], contentParamsSize);
		}

		async_await RequestMetadataAsync("Object/Crate/Generic"_s);

		SetAnimation(AnimState::Idle);

		async_return true;
	}

	bool CrateContainer::OnHandleCollision(ActorBase* other)
	{
		if (_health == 0) {
			return GenericContainer::OnHandleCollision(other);
		}

		if (auto* shotBase = runtime_cast<Weapons::ShotBase>(other)) {
			if (shotBase->GetFrozenDuration() > 0.0f) {
				HandleFrozenStateChange(shotBase);
				return true;
			}
			if (shotBase->GetStrength() > 0) {
				DecreaseHealth(shotBase->GetStrength(), shotBase);
				shotBase->DecreaseHealth(1);
				return true;
			}
		} else if (auto* tnt = runtime_cast<Weapons::TNT>(other)) {
			DecreaseHealth(INT32_MAX, tnt);
			return true;
		} else if (auto* player = runtime_cast<Player>(other)) {
			if (player->CanBreakSolidObjects()) {
				player->BounceOffBrokenObject(true);
				DecreaseHealth(INT32_MAX, player);
				return true;
			}
		}

		return GenericContainer::OnHandleCollision(other);
	}

	bool CrateContainer::OnPerish(ActorBase* collider)
	{
		GiveScore(collider, ContainerScore);

		SetState(ActorState::CollideWithTileset | ActorState::CollideWithOtherActors | ActorState::ApplyGravitation, false);

		CreateParticleDebrisOnPerish(ParticleDebrisEffect::Standard, Vector2f::Zero);

		PlaySfx("Break"_s);

		CreateSpriteDebris((AnimState)1, 3);
		CreateSpriteDebris((AnimState)2, 2);

		_frozenTimeLeft = std::min(1.0f, _frozenTimeLeft);
		SetTransition(AnimState::TransitionDeath, false, [this, collider]() {
			GenericContainer::OnPerish(collider);
		});
		SpawnContent();
		return true;
	}
}