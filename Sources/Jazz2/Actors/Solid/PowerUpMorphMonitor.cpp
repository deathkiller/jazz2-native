#include "PowerUpMorphMonitor.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Player.h"
#include "../Weapons/ShotBase.h"
#include "../Weapons/TNT.h"

#include "../../../nCine/Base/Random.h"

namespace Jazz2::Actors::Solid
{
	PowerUpMorphMonitor::PowerUpMorphMonitor()
	{
	}

	void PowerUpMorphMonitor::Preload(const ActorActivationDetails& details)
	{
		MorphType morphType = (MorphType)details.Params[0];
		switch (morphType) {
			case MorphType::Swap2: PreloadMetadataAsync("Object/PowerUp/Swap2"_s); break;
			case MorphType::Swap3: PreloadMetadataAsync("Object/PowerUp/Swap3"_s); break;
			case MorphType::ToBird:
				PreloadMetadataAsync("Object/PowerUp/Bird"_s);
				PreloadMetadataAsync(Player::GetCharacterTraits(PlayerType::Bird2).Metadata);
				break;
			default: PreloadMetadataAsync("Object/PowerUp/Empty"_s); break;
		}
	}

	Task<bool> PowerUpMorphMonitor::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_morphType = (MorphType)details.Params[0];

		SetState(ActorState::CanBeFrozen, true);
		Movable = true;

		switch (_morphType) {
			case MorphType::Swap2: async_await RequestMetadataAsync("Object/PowerUp/Swap2"_s); break;
			case MorphType::Swap3: async_await RequestMetadataAsync("Object/PowerUp/Swap3"_s); break;
			case MorphType::ToBird: async_await RequestMetadataAsync("Object/PowerUp/Bird"_s); break;
			default: async_await RequestMetadataAsync("Object/PowerUp/Empty"_s); break;
		}

		SetAnimation(AnimState::Default);

		auto players = _levelHandler->GetPlayers();
		for (auto* player : players) {
			std::optional<PlayerType> playerType = GetTargetType(player->GetPlayerType());
			if (playerType) {
				PreloadMetadataAsync(Player::GetCharacterTraits(*playerType).Metadata);
			}
		}

		async_return true;
	}

	void PowerUpMorphMonitor::OnUpdateHitbox()
	{
		SolidObjectBase::OnUpdateHitbox();

		// Mainly to fix the power up in `tube1.j2l`
		AABBInner.L += 2.0f;
		AABBInner.R -= 2.0f;
	}

	bool PowerUpMorphMonitor::OnHandleCollision(ActorBase* other)
	{
		if (_health == 0) {
			return SolidObjectBase::OnHandleCollision(other);
		}

		if (auto* shotBase = runtime_cast<Weapons::ShotBase>(other)) {
			Player* owner = shotBase->GetOwner();
			WeaponType weaponType = shotBase->GetWeaponType();
			if (owner != nullptr && shotBase->GetStrength() > 0) {
				DestroyAndApplyToPlayer(owner);
				shotBase->DecreaseHealth(INT32_MAX);
			} else if (weaponType == WeaponType::Freezer) {
				_frozenTimeLeft = 10.0f * FrameTimer::FramesPerSecond;
				shotBase->DecreaseHealth(INT32_MAX);
			}
			return true;
		} else if (auto* tnt = runtime_cast<Weapons::TNT>(other)) {
			Player* owner = tnt->GetOwner();
			if (owner != nullptr) {
				DestroyAndApplyToPlayer(owner);
			}
			return true;
		} else if (auto* player = runtime_cast<Player>(other)) {
			if (player->CanBreakSolidObjects()) {
				player->BounceOffBrokenObject(true);
				DestroyAndApplyToPlayer(player);
				return true;
			}
		}

		return SolidObjectBase::OnHandleCollision(other);
	}

	bool PowerUpMorphMonitor::CanCauseDamage(ActorBase* collider)
	{
		return _levelHandler->IsReforged() || runtime_cast<Weapons::TNT>(collider);
	}

	bool PowerUpMorphMonitor::OnPerish(ActorBase* collider)
	{
		CreateParticleDebrisOnPerish(ParticleDebrisEffect::Standard, Vector2f::Zero);

		return SolidObjectBase::OnPerish(collider);
	}

	void PowerUpMorphMonitor::DestroyAndApplyToPlayer(Player* player)
	{
		std::optional<PlayerType> playerType = GetTargetType(player->GetPlayerType());
		if (playerType) {
			// A bird breaking the bird monitor stays a bird - the original simply morphs it again, which changes nothing
			if (*playerType != player->GetPlayerType() && !player->MorphTo(*playerType)) {
				// A character whose sprites aren't available (Lori in the shareware data) is skipped like one taken out of
				// the cycle. The bird isn't available there either, but a rabbit is no stand-in for it, so the player stays.
				if (_morphType == MorphType::Swap2 || _morphType == MorphType::Swap3) {
					std::optional<PlayerType> nextType = GetTargetType(player->GetPlayerType(), *playerType);
					if (nextType && *nextType != player->GetPlayerType()) {
						player->MorphTo(*nextType);
					}
				}
			}

			DecreaseHealth(INT32_MAX, player);
			PlaySfx("Break"_s);
		}
	}

	std::optional<PlayerType> PowerUpMorphMonitor::GetTargetType(PlayerType currentType, PlayerType skippedType)
	{
		switch (_morphType) {
			case MorphType::Swap2:
			case MorphType::Swap3: {
				static constexpr PlayerType Cycle[] = { PlayerType::Jazz, PlayerType::Spaz, PlayerType::Lori };
				std::int32_t count = (_morphType == MorphType::Swap2 ? 2 : 3);
				// A character outside the cycle continues as Spaz would with 2 characters and as Jazz would with 3
				std::int32_t start = (_morphType == MorphType::Swap2 ? 0 : 1);
				for (std::int32_t i = 0; i < count; i++) {
					if (Cycle[i] == currentType) {
						start = i + 1;
						break;
					}
				}
				// Characters taken out of the cycle are skipped, see CharacterProfile::MorphBoxCycle
				for (std::int32_t i = 0; i < count; i++) {
					PlayerType candidate = Cycle[(start + i) % count];
					if (candidate != currentType && candidate != skippedType && _levelHandler->GetCharacterProfile(candidate).MorphBoxCycle) {
						return candidate;
					}
				}
				return currentType;
			}

			case MorphType::ToBird:
				// The bird that shoots the player's weapon. Deliberately without a time limit, it lasts until a Fly Off or
				// Revert Morph area, a death or the end of the level.
				return PlayerType::Bird2;

			default:
				return std::nullopt;
		}
	}
}