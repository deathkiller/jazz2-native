#pragma once

#include "../Main.h"

namespace Jazz2
{
	/**
		@brief Event type
		
		Identifies every kind of event or object that can be placed in a level or spawned at runtime --- player and
		checkpoint markers, destructible/modifier scenery tiles, trigger and warp markers, lights, environment objects,
		enemies and bosses, collectibles and containers. Values below @ref EventType::Count are the well-known events
		stored in the event map; @ref EventType::Generator marks a generator that repeatedly spawns another event, and
		the `0x2000`-range values are kinds of objects made by no event (shots, what enemies leave behind), which a level
		state keeps (see @ref Actors::ActorBase::GetPersistentType()). The event spawner maps each value below
		@ref EventType::Count to the actor it instantiates. The values are stored in levels and saved games, so moving
		one makes the older files invalid, converted levels need a new @ref Compatibility::JJ2Anims::CacheVersion.
	*/
	enum class EventType : std::uint16_t
	{
		Empty = 0,							/**< No event */

		// Basic
		LevelStart,							/**< Player spawn point */
		LevelStartMultiplayer,				/**< Multiplayer player spawn point */
		Checkpoint,							/**< Checkpoint */
		RaceCheckpoint,						/**< Ordered track waypoint (passive minimap/race positioning marker, JJ2+ Text event with TextID >= 100) */

		// Scenery
		SceneryDestruct,					/**< Tile destructible by weapon fire */
		SceneryDestructButtstomp,			/**< Tile destructible by buttstomp */
		SceneryDestructSpeed,				/**< Tile destructible by running at high speed */
		SceneryCollapse,					/**< Tile that collapses after being stepped on */

		// Modifiers
		ModifierVine,						/**< Vine the player can climb */
		ModifierOneWay,						/**< One-way platform tile */
		ModifierHook,						/**< Hook the player can hang on */
		ModifierHPole,						/**< Horizontal pole */
		ModifierVPole,						/**< Vertical pole */
		ModifierHurt,						/**< Tile that hurts the player */
		ModifierTube,						/**< Tube that transports the player */
		ModifierRicochet,					/**< Tile that ricochets projectiles */
		ModifierSlide,						/**< Tile the player slides on */
		ModifierDeath,						/**< Tile that instantly kills the player */
		ModifierSetWater,					/**< Sets the water level */
		ModifierLimitCameraView,			/**< Limits the camera view */
		ModifierNoClimb,					/**< Tile the player cannot climb */

		// Area
		AreaStopEnemy,						/**< Area that stops enemies */
		AreaFloatUp,						/**< Area that makes the player float up */
		AreaHForce,							/**< Area that applies a horizontal force */
		AreaText,							/**< Area that shows a text */
		AreaEndOfLevel,						/**< Area that ends the level */
		AreaCallback,						/**< Area that invokes a script callback */
		AreaActivateBoss,					/**< Area that activates a boss */
		AreaFlyOff,							/**< Area that disables the airboard and the flying carrot, and turns a bird back */
		AreaRevertMorph,					/**< Area that reverts player morph */
		AreaMorphToFrog,					/**< Area that morphs the player into a frog */
		AreaNoFire,							/**< Area that disables firing */
		AreaWaterBlock,						/**< Area that blocks water */
		AreaWeather,						/**< Area that sets the weather */
		AreaAmbientSound,					/**< Area that plays an ambient sound */
		AreaAmbientBubbles,					/**< Area that emits ambient bubbles */

		// Triggers
		TriggerCrate,						/**< Crate that toggles a trigger */
		TriggerArea,						/**< Area that sets a trigger */
		TriggerZone,						/**< Zone that toggles a trigger */

		// Warp
		WarpCoinBonus,						/**< Warp to a coin bonus */
		WarpOrigin,							/**< Warp origin */
		WarpTarget,							/**< Warp target */

		// Lights
		LightAmbient,						/**< Ambient light */
		LightSteady,						/**< Steady light */
		LightPulse,							/**< Pulsing light */
		LightFlicker,						/**< Flickering light */
		LightIlluminate,					/**< Illuminating light */

		// Environment
		Spring,								/**< Spring */
		Bridge,								/**< Bridge */
		MovingPlatform,						/**< Moving platform */
		PushableBox,						/**< Pushable box */
		Eva,								/**< Eva (kissable character) */
		Pole,								/**< Pole */
		SignEOL,							/**< End-of-level sign */
		Moth,								/**< Moth */
		SteamNote,							/**< Steam note */
		Bomb,								/**< Bomb */
		PinballBumper,						/**< Pinball bumper */
		PinballPaddle,						/**< Pinball paddle */
		CtfBase,							/**< Capture the flag base */
		BirdCage,							/**< Bird cage */
		Stopwatch,							/**< Stopwatch */
		SpikeBall,							/**< Spike ball */
		AirboardGenerator,					/**< Airboard generator */
		Copter,								/**< Copter */
		RollingRock,						/**< Rolling rock */
		RollingRockTrigger,					/**< Rolling rock trigger */
		SwingingVine,						/**< Swinging vine */
		Cheshire,							/**< Cheshire cat */

		// Enemies
		EnemyTurtle,						/**< Turtle enemy */
		EnemyLizard,						/**< Lizard enemy */
		EnemySucker,						/**< Sucker enemy */
		EnemySuckerFloat,					/**< Floating sucker enemy */
		EnemyLabRat,						/**< Lab rat enemy */
		EnemyHelmut,						/**< Helmut enemy */
		EnemyDragon,						/**< Dragon enemy */
		EnemyBat,							/**< Bat enemy */
		EnemyFatChick,						/**< Fat chick enemy */
		EnemyFencer,						/**< Fencer enemy */
		EnemyRapier,						/**< Rapier enemy */
		EnemySparks,						/**< Sparks enemy */
		EnemyMonkey,						/**< Monkey enemy */
		EnemyDemon,							/**< Demon enemy */
		EnemyBee,							/**< Bee enemy */
		EnemyBeeSwarm,						/**< Bee swarm enemy */
		EnemyCaterpillar,					/**< Caterpillar enemy */
		EnemyCrab,							/**< Crab enemy */
		EnemyDoggy,							/**< Doggy enemy */
		EnemyDragonfly,						/**< Dragonfly enemy */
		EnemyFish,							/**< Fish enemy */
		EnemyMadderHatter,					/**< Madder Hatter enemy */
		EnemyRaven,							/**< Raven enemy */
		EnemySkeleton,						/**< Skeleton enemy */
		EnemyTurtleTough,					/**< Tough turtle enemy */
		EnemyTurtleTube,					/**< Tube turtle enemy */
		EnemyWitch,							/**< Witch enemy */
		EnemyLizardFloat,					/**< Floating lizard enemy */
		EnemyButterfly,						/**< Butterfly enemy, steered by the original Area ID events (since 4.0.0) */
		TurtleShell,						/**< Turtle shell */

		// Bosses
		BossTweedle,						/**< Tweedle boss */
		BossBilsy,							/**< Bilsy boss */
		BossDevan,							/**< Devan boss */
		BossQueen,							/**< Queen boss */
		BossRobot,							/**< Robot boss */
		BossUterus,							/**< Uterus boss */
		BossTurtleTough,					/**< Tough turtle boss */
		BossBubba,							/**< Bubba boss */
		BossDevanRemote,					/**< Devan remote boss */
		BossBolly,							/**< Bolly boss */
		BossTurtleRocket,					/**< Rocket Turtle boss, flies after the original Area ID events (since 4.0.0) */

		// Collectibles
		Coin,								/**< Coin */
		Gem,								/**< Gem */
		GemGiant,							/**< Giant gem */
		GemRing,							/**< Gem ring */
		GemStomp,							/**< Gem released by buttstomp */
		Carrot,								/**< Carrot (restores health) */
		CarrotFly,							/**< Flying carrot (grants copter) */
		CarrotInvincible,					/**< Invincibility carrot */
		OneUp,								/**< Extra life */
		FastFire,							/**< Fast fire power-up */
		Food,								/**< Food (contributes to sugar rush) */
		Ammo,								/**< Weapon ammo */
		PowerUpWeapon,						/**< Weapon power-up */

		// Containers
		Crate,								/**< Crate */
		Barrel,								/**< Barrel */
		CrateAmmo,							/**< Crate containing ammo */
		BarrelAmmo,							/**< Barrel containing ammo */
		CrateGem,							/**< Crate containing gems */
		BarrelGem,							/**< Barrel containing gems */
		PowerUpMorph,						/**< Morph power-up monitor */
		PowerUpShield,						/**< Shield power-up monitor */

		// Compatibility
		/**
		 * @brief Event of the original game that the game doesn't use
		 *
		 * Kept as it is for the scripts of the level, which read the events of the level as the original game has them.
		 * The number of the event is in the first byte of the parameters, its 20 bits of parameters in the next three
		 * bytes, see @ref Compatibility::EventConverter::MakePassthroughEvent().
		 */
		PassthroughEvent,

		// End of enumeration
		Count,								/**< Number of well-known events */

		Generator = 0x1000,					/**< Generator (spawns another event repeatedly) */

		// Objects of no event, made again by their kind when a level state is restored (see Actors::ActorBase::GetPersistentType())
		// Shots of the players
		WeaponBlaster = 0x2001,				/**< Blaster shot */
		WeaponBouncer = 0x2002,				/**< Bouncer shot */
		WeaponElectro = 0x2003,				/**< Electro-Blaster shot */
		WeaponFreezer = 0x2004,				/**< Freezer shot */
		WeaponPepper = 0x2005,				/**< Pepper Spray shot */
		WeaponRF = 0x2006,					/**< RF missile */
		WeaponSeeker = 0x2007,				/**< Seeker missile */
		WeaponThunderbolt = 0x2008,			/**< Thunderbolt */
		WeaponTNT = 0x2009,					/**< TNT */
		WeaponToaster = 0x200A,				/**< Toaster flame */
		WeaponCustom = 0x200B,				/**< Shot of a custom weapon */
		WeaponShieldFire = 0x200C,			/**< Shot of the fire shield */
		WeaponShieldLightning = 0x200D,		/**< Shot of the lightning shield */
		WeaponShieldWater = 0x200E,			/**< Shot of the water shield */
		WeaponShieldLaser = 0x200F,			/**< Beam of the laser shield */

		// Shots of enemies and bosses
		EnemyShotBilsyFireball = 0x2100,	/**< Fireball of Bilsy */
		EnemyShotBollyRocket = 0x2101,		/**< Rocket of Bolly */
		EnemyShotBubbaFireball = 0x2102,	/**< Fireball of Bubba */
		EnemyShotDevanBullet = 0x2103,		/**< Bullet of Devan */
		EnemyShotDevanFireball = 0x2104,	/**< Fireball of Devan */
		EnemyShotDragonFire = 0x2105,		/**< Fire of a dragon */
		EnemyShotMadderHatterBulletSpit = 0x2106,	/**< Spit of a Madder Hatter */
		EnemyShotMonkeyBanana = 0x2107,		/**< Banana of a monkey */
		EnemyShotQueenBrick = 0x2108,		/**< Brick of the Queen */
		EnemyShotRobotSpikeBall = 0x2109,	/**< Spike ball of the Robot */
		EnemyShotTurtleBossMace = 0x210A,	/**< Mace of the tough turtle boss */
		EnemyShotWitchMagicBullet = 0x210B,	/**< Magic bullet of a witch */
		EnemyShotCaterpillarSmoke = 0x210C,	/**< Smoke of a caterpillar */
		EnemyShotBomb = 0x210D,				/**< Bomb dropped by a floating lizard */

		// What enemies leave behind or make, and the others
		SpawnedLizard = 0x2200,				/**< Lizard that lost its copter */
		SpawnedSucker = 0x2201,				/**< Sucker that a floating sucker becomes */
		SpawnedTurtleShell = 0x2202,		/**< Shell of a turtle */
		SpawnedCrab = 0x2203,				/**< Crab of the Uterus boss */
		SpawnedDevanDisarmedGun = 0x2204,	/**< Gun Devan lost */
		SpawnedBird = 0x2205,				/**< Bird of a player, freed from a cage */
		SpawnedCopter = 0x2206,				/**< Copter of a lizard */
	};
}