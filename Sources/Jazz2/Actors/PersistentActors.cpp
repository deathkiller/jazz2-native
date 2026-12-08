#include "ActorBase.h"

#include "Enemies/Caterpillar.h"
#include "Enemies/Crab.h"
#include "Enemies/Dragon.h"
#include "Enemies/Lizard.h"
#include "Enemies/MadderHatter.h"
#include "Enemies/Monkey.h"
#include "Enemies/Sucker.h"
#include "Enemies/TurtleShell.h"
#include "Enemies/Witch.h"
#include "Enemies/Bosses/Bilsy.h"
#include "Enemies/Bosses/Bolly.h"
#include "Enemies/Bosses/Bubba.h"
#include "Enemies/Bosses/Devan.h"
#include "Enemies/Bosses/Queen.h"
#include "Enemies/Bosses/Robot.h"
#include "Enemies/Bosses/TurtleBoss.h"
#include "Environment/Bird.h"
#include "Environment/Bomb.h"
#include "Environment/Copter.h"
#include "Weapons/BlasterShot.h"
#include "Weapons/BouncerShot.h"
#include "Weapons/CustomShot.h"
#include "Weapons/ElectroShot.h"
#include "Weapons/FreezerShot.h"
#include "Weapons/PepperShot.h"
#include "Weapons/RFShot.h"
#include "Weapons/SeekerShot.h"
#include "Weapons/ShieldFireShot.h"
#include "Weapons/ShieldLaserShot.h"
#include "Weapons/ShieldLightningShot.h"
#include "Weapons/ShieldWaterShot.h"
#include "Weapons/Thunderbolt.h"
#include "Weapons/TNT.h"
#include "Weapons/ToasterShot.h"

namespace Jazz2::Actors
{
	bool ActorBase::IsLeftOutOfCheckpoint(EventType type)
	{
		// Shots of players, enemies and bosses, and the crabs of the Uterus, its fight starts over after a death
		return ((type >= EventType::WeaponBlaster && type < EventType::SpawnedLizard) || type == EventType::SpawnedCrab);
	}

	std::shared_ptr<ActorBase> ActorBase::CreatePersistentActor(EventType type)
	{
		switch (type) {
			case EventType::WeaponBlaster: return std::make_shared<Weapons::BlasterShot>();
			case EventType::WeaponBouncer: return std::make_shared<Weapons::BouncerShot>();
			case EventType::WeaponCustom: return std::make_shared<Weapons::CustomShot>();
			case EventType::WeaponElectro: return std::make_shared<Weapons::ElectroShot>();
			case EventType::WeaponFreezer: return std::make_shared<Weapons::FreezerShot>();
			case EventType::WeaponPepper: return std::make_shared<Weapons::PepperShot>();
			case EventType::WeaponRF: return std::make_shared<Weapons::RFShot>();
			case EventType::WeaponSeeker: return std::make_shared<Weapons::SeekerShot>();
			case EventType::WeaponShieldFire: return std::make_shared<Weapons::ShieldFireShot>();
			case EventType::WeaponShieldLaser: return std::make_shared<Weapons::ShieldLaserShot>();
			case EventType::WeaponShieldLightning: return std::make_shared<Weapons::ShieldLightningShot>();
			case EventType::WeaponShieldWater: return std::make_shared<Weapons::ShieldWaterShot>();
			case EventType::WeaponThunderbolt: return std::make_shared<Weapons::Thunderbolt>();
			case EventType::WeaponTNT: return std::make_shared<Weapons::TNT>();
			case EventType::WeaponToaster: return std::make_shared<Weapons::ToasterShot>();

			case EventType::EnemyShotBilsyFireball: return std::make_shared<Bosses::Bilsy::Fireball>();
			case EventType::EnemyShotBollyRocket: return std::make_shared<Bosses::Bolly::Rocket>();
			case EventType::EnemyShotBubbaFireball: return std::make_shared<Bosses::Bubba::Fireball>();
			case EventType::EnemyShotDevanBullet: return std::make_shared<Bosses::Devan::Bullet>();
			case EventType::EnemyShotDevanFireball: return std::make_shared<Bosses::Devan::Fireball>();
			case EventType::EnemyShotDragonFire: return std::make_shared<Enemies::Dragon::Fire>();
			case EventType::EnemyShotMadderHatterBulletSpit: return std::make_shared<Enemies::MadderHatter::BulletSpit>();
			case EventType::EnemyShotMonkeyBanana: return std::make_shared<Enemies::Monkey::Banana>();
			case EventType::EnemyShotQueenBrick: return std::make_shared<Bosses::Queen::Brick>();
			case EventType::EnemyShotRobotSpikeBall: return std::make_shared<Bosses::Robot::SpikeBall>();
			case EventType::EnemyShotTurtleBossMace: return std::make_shared<Bosses::TurtleBoss::Mace>();
			case EventType::EnemyShotWitchMagicBullet: return std::make_shared<Enemies::Witch::MagicBullet>(nullptr);
			case EventType::EnemyShotCaterpillarSmoke: return std::make_shared<Enemies::Caterpillar::Smoke>();
			case EventType::EnemyShotBomb: return std::make_shared<Environment::Bomb>();

			case EventType::SpawnedLizard: return std::make_shared<Enemies::Lizard>();
			case EventType::SpawnedSucker: return std::make_shared<Enemies::Sucker>();
			case EventType::SpawnedTurtleShell: return std::make_shared<Enemies::TurtleShell>();
			case EventType::SpawnedCrab: return std::make_shared<Enemies::Crab>();
			case EventType::SpawnedDevanDisarmedGun: return std::make_shared<Bosses::Devan::DisarmedGun>();
			case EventType::SpawnedBird: return std::make_shared<Environment::Bird>();
			case EventType::SpawnedCopter: return std::make_shared<Environment::Copter>();

			default: return nullptr;
		}
	}

#if defined(DEATH_DEBUG)
	void ActorBase::CheckPersistentTypes()
	{
		// Every kind of an object a level state keeps by its kind
		static constexpr EventType PersistentTypes[] = {
			EventType::WeaponBlaster, EventType::WeaponBouncer, EventType::WeaponElectro, EventType::WeaponFreezer,
			EventType::WeaponPepper, EventType::WeaponRF, EventType::WeaponSeeker, EventType::WeaponThunderbolt,
			EventType::WeaponTNT, EventType::WeaponToaster, EventType::WeaponCustom, EventType::WeaponShieldFire,
			EventType::WeaponShieldLightning, EventType::WeaponShieldWater, EventType::WeaponShieldLaser,
			EventType::EnemyShotBilsyFireball, EventType::EnemyShotBollyRocket, EventType::EnemyShotBubbaFireball,
			EventType::EnemyShotDevanBullet, EventType::EnemyShotDevanFireball, EventType::EnemyShotDragonFire,
			EventType::EnemyShotMadderHatterBulletSpit, EventType::EnemyShotMonkeyBanana, EventType::EnemyShotQueenBrick,
			EventType::EnemyShotRobotSpikeBall, EventType::EnemyShotTurtleBossMace, EventType::EnemyShotWitchMagicBullet,
			EventType::EnemyShotCaterpillarSmoke, EventType::EnemyShotBomb,
			EventType::SpawnedLizard, EventType::SpawnedSucker, EventType::SpawnedTurtleShell, EventType::SpawnedCrab,
			EventType::SpawnedDevanDisarmedGun, EventType::SpawnedBird, EventType::SpawnedCopter
		};
		static bool checked = false;
		if (checked) {
			return;
		}
		checked = true;

		for (EventType type : PersistentTypes) {
			std::shared_ptr<ActorBase> actor = CreatePersistentActor(type);
			// A kind may depend on the state, a bird without its player isn't kept
			EventType madeType = (actor != nullptr ? actor->GetPersistentType() : EventType::Empty);
			if (actor == nullptr || (madeType != type && madeType != EventType::Empty)) {
				LOGE("Object of kind {} isn't made again as that kind ({})", (std::uint32_t)type, (std::uint32_t)madeType);
			}
		}
	}
#endif
}
