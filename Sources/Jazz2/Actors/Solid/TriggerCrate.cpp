#include "TriggerCrate.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Explosion.h"
#include "../Player.h"
#include "../Weapons/ShieldLaserShot.h"
#include "../Weapons/TNT.h"

namespace Jazz2::Actors::Solid
{
	TriggerCrate::TriggerCrate()
	{
	}

	void TriggerCrate::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Object/TriggerCrate"_s);
	}

	Task<bool> TriggerCrate::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_triggerId = details.Params[0];
		if (details.Params[2] != 0) {
			_newState = TriggerCrateState::Toggle;
		} else {
			_newState = (details.Params[1] != 0 ? TriggerCrateState::On : TriggerCrateState::Off);
		}

		Movable = true;

		async_await RequestMetadataAsync("Object/TriggerCrate"_s);

		SetAnimation(AnimState::Default);

		async_return true;
	}

	bool TriggerCrate::OnHandleCollision(ActorBase* other)
	{
		if (_health == 0) {
			return SolidObjectBase::OnHandleCollision(other);
		}

		if (auto* shotBase = runtime_cast<Weapons::ShotBase>(other)) {
			WeaponType weaponType = shotBase->GetWeaponType();
			if (shotBase->GetFrozenDuration() > 0.0f) {
				HandleFrozenStateChange(shotBase);
			} else if (runtime_cast<Weapons::ShieldLaserShot>(shotBase) != nullptr) {
				// The beam of the laser shield breaks it instead of glancing off, as JJ2+ does
				DecreaseHealth(shotBase->GetStrength(), shotBase);
			} else if (_levelHandler->IsReforged() &&
				(weaponType == WeaponType::RF || weaponType == WeaponType::Seeker ||
				 weaponType == WeaponType::Pepper || weaponType == WeaponType::Electro)) {
				DecreaseHealth(shotBase->GetStrength(), shotBase);
				shotBase->DecreaseHealth(INT32_MAX);
			} else {
				shotBase->TriggerRicochet(this);
			}
			return true;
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

		return SolidObjectBase::OnHandleCollision(other);
	}

	bool TriggerCrate::CanCauseDamage(ActorBase* collider)
	{
		return _levelHandler->IsReforged() || runtime_cast<Weapons::TNT>(collider);
	}

	void TriggerCrate::SwitchTrigger()
	{
		if (_newState == TriggerCrateState::Toggle) {
			// Toggle
			_levelHandler->SetTrigger(_triggerId, !_levelHandler->GetTrigger(_triggerId));
		} else {
			// Turn off/on
			_levelHandler->SetTrigger(_triggerId, _newState == TriggerCrateState::On);
		}
	}

	bool TriggerCrate::OnPerish(ActorBase* collider)
	{
		GiveScore(collider, 250);
		SwitchTrigger();

		PlaySfx("Break"_s);

		CreateParticleDebrisOnPerish(ParticleDebrisEffect::Standard, Vector2f::Zero);

		Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() + 2), Explosion::Type::SmokeBrown);

		return SolidObjectBase::OnPerish(collider);
	}
}