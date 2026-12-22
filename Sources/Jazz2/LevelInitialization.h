#pragma once

#include "ExitType.h"
#include "GameDifficulty.h"
#include "PlayerType.h"
#include "ShieldType.h"
#include "WeaponType.h"

#include <memory>

#include <Containers/ArrayView.h>
#include <Containers/SmallVector.h>
#include <Containers/StaticArray.h>
#include <Containers/String.h>

using namespace Death::Containers;

namespace Jazz2
{
	/**
		@brief Player carry over between levels
		
		Snapshot of a single player's persistent progress (type, current weapon, lives, food, score, gems, ammo and
		weapon upgrades) handed from a finished level to the next one through @ref LevelInitialization.
	*/
	struct PlayerCarryOver
	{
		/** @{ @name Constants */

		/** @brief Number of weapons */
		static constexpr std::int32_t WeaponCount = (std::int32_t)WeaponType::Count;
		/** @brief Value of @ref Lives that never runs out */
		static constexpr std::int32_t InfiniteLives = UINT16_MAX;

		/** @} */

		/** @brief Player type */
		PlayerType Type;
		/** @brief Current weapon type */
		WeaponType CurrentWeapon;
		/** @brief Food eaten */
		std::uint8_t FoodEaten;
		/** @brief Delay of a held fire in ticks a script set, 0 if it's by the fast fires in @ref WeaponUpgrades */
		std::uint8_t FireTicks;
		/** @brief Active shield */
		ShieldType Shield;
		/** @brief Bird that follows the player, 0 if there is none, otherwise its kind plus one */
		std::uint8_t Bird;
		/** @brief Lives, @ref InfiniteLives if they never run out (scripts keep other counts in it, e.g. gems) */
		std::uint16_t Lives;
		/** @brief Score */
		std::int32_t Score;
		/** @brief Time left of @ref Shield, in frames */
		float ShieldTime;
		/** @brief Gems collected */
		StaticArray<4, std::int32_t> Gems;
		/** @brief Weapon ammo */
		StaticArray<WeaponCount, std::uint16_t> Ammo;
		/** @brief Weapon upgrades */
		StaticArray<WeaponCount, std::uint8_t> WeaponUpgrades;
	};

	/**
		@brief Serialized live state of a level

		Complete state of a level --- tile map, event map, players and all actors --- taken when the player leaves
		the level to a special level (see @ref LevelInitialization::ReturnLevelState), so the level can be restored
		later exactly as it was left.
	*/
	using LevelStateSnapshot = SmallVector<std::uint8_t, 0>;

	/**
		@brief Level initialization parameters
		
		Describes which level to start and under what conditions --- target level name, difficulty, session/reforged
		flags, last exit type, elapsed time and the per-player @ref PlayerCarryOver entries. Passed to the root
		controller to change level and consumed by the level handler when spawning players.
	*/
	struct LevelInitialization
	{
		/** @{ @name Constants */

		/** @brief Maximum player count */
		static constexpr std::int32_t MaxPlayerCount = 4;
		/** @brief Default number of lives, the last one included, outside of Reforged the HUD shows one less (see @ref Actors::Player::GetShownLives()) */
		static constexpr std::int32_t DefaultLives = 4;

		/** @} */

		/** @brief Level name in `<episode>/<level>` format */
		String LevelName;
		/** @brief Last episode name */
		String LastEpisodeName;

		/** @brief Whether the session is local (not online) */
		bool IsLocalSession;
		/** @brief Game mode of a local splitscreen multiplayer session (value of @ref Multiplayer::MpGameMode); @ref Multiplayer::MpGameMode::Unknown (the default) marks a plain single-player local session that uses the base level handler, anything else selects the local @ref Multiplayer::MpLevelHandler running that mode */
		std::uint8_t LocalMultiplayerGameMode;
		/** @brief Difficulty */
		GameDifficulty Difficulty;
		/** @brief Whether reforged gameplay is enabled */
		bool IsReforged;
		/** @brief Whether cheats were used */
		bool CheatsUsed;
		/** @brief Last exit type */
		ExitType LastExitType;
		/** @brief Elapsed milliseconds (gameplay time) */
		std::uint64_t ElapsedMilliseconds;

		/** @brief Player carry over descriptions */
		StaticArray<MaxPlayerCount, PlayerCarryOver> PlayerCarryOvers;

		/** @brief State of the previous level to return to once the target (special) level is completed */
		std::shared_ptr<const LevelStateSnapshot> ReturnLevelState;
		/** @brief State the target level should be restored from instead of starting it from scratch */
		std::shared_ptr<const LevelStateSnapshot> RestoreLevelState;

		/** @brief Creates a new instance */
		LevelInitialization();

		/**
		 * @brief Creates a new instance for a given level
		 *
		 * @param level			Level name in `<episode>/<level>` format
		 * @param difficulty	Difficulty
		 * @param isReforged	Whether reforged gameplay is enabled
		 */
		LevelInitialization(StringView level, GameDifficulty difficulty, bool isReforged);
		/**
		 * @brief Creates a new instance for a given level and a single player
		 *
		 * @param level			Level name in `<episode>/<level>` format
		 * @param difficulty	Difficulty
		 * @param isReforged	Whether reforged gameplay is enabled
		 * @param cheatsUsed	Whether cheats were used
		 * @param playerType	Type of the player
		 */
		LevelInitialization(StringView level, GameDifficulty difficulty, bool isReforged, bool cheatsUsed, PlayerType playerType);
		/**
		 * @brief Creates a new instance for a given level and multiple players
		 *
		 * @param level			Level name in `<episode>/<level>` format
		 * @param difficulty	Difficulty
		 * @param isReforged	Whether reforged gameplay is enabled
		 * @param cheatsUsed	Whether cheats were used
		 * @param playerTypes	Types of the players
		 */
		LevelInitialization(StringView level, GameDifficulty difficulty, bool isReforged, bool cheatsUsed, ArrayView<const PlayerType> playerTypes);

		/** @brief Copy constructor */
		LevelInitialization(const LevelInitialization& copy) noexcept;
		/** @brief Move constructor */
		LevelInitialization(LevelInitialization&& move) noexcept;

		/** @brief Returns number of assigned players */
		std::int32_t GetPlayerCount(const PlayerCarryOver** firstPlayer = nullptr) const;
	};
}