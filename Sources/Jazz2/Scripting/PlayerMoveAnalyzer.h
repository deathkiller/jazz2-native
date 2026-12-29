#pragma once

#include "../../Main.h"

#include <Containers/SmallVector.h>

using namespace Death::Containers;

class asIScriptEngine;
class asIScriptFunction;
class asIScriptModule;

namespace Jazz2::Scripting
{
	/** @brief How a level script can influence the movement of players, see @ref PlayerMoveAnalyzer */
	enum class PlayerMoveFlags : std::uint16_t
	{
		None = 0,
		Speed = 0x01,			/**< Speed or abilities, but the physics still limits what comes out of it */
		AnyPosition = 0x02,		/**< Position to a place that isn't known in advance, or a speed without any limit */
		AnyPositionX = 0x04,	/**< Horizontal position to a place that isn't known in advance */
		AnyPositionY = 0x08,	/**< Vertical position to a place that isn't known in advance */
		Walls = 0x10,			/**< Tiles, or whether the player collides with them */
		Carries = 0x20,			/**< Objects of the script carry or push players */
		Water = 0x40,			/**< Water level */
		Events = 0x80			/**< Events in the level, so also the tiles that call a function of the script */
	};

	DEATH_ENUM_FLAGS(PlayerMoveFlags);

	/** @brief What of the state of a player a level script can change, see @ref PlayerMoves::LocalState */
	enum class PlayerStateFlags : std::uint16_t
	{
		None = 0,
		Ammo = 0x01,			/**< Ammo of the weapons */
		Upgrades = 0x02,		/**< Power-ups of the weapons and the fast fire */
		Health = 0x04,			/**< Health */
		Lives = 0x08,			/**< Lives */
		Treasure = 0x10,		/**< Score, coins, gems and food */
		Shield = 0x20,			/**< Shield */
		Invulnerability = 0x40,	/**< Invulnerability, blinking and sugar rush */
		Frozen = 0x80,			/**< Whether the player is frozen */
		Character = 0x100,		/**< Character, copter and airboard */
		Visibility = 0x200,		/**< Whether the player is drawn and how */
		Damage = 0x400,			/**< Hurts or kills the player */
		Others = 0x800			/**< Nothing changes, but the players of other machines are looked at */
	};

	DEATH_ENUM_FLAGS(PlayerStateFlags);

	/** @brief Known place a level script can move a player to, see @ref PlayerMoveAnalyzer */
	struct PlayerMoveTarget
	{
		/** @brief Type of the target */
		enum class TargetType : std::uint8_t
		{
			Tile,				/**< Tile */
			Warp,				/**< Any warp target with the ID in @ref X */
			AnyWarp,			/**< Any warp target in the level */
			Offset,				/**< Position relative to the player in pixels */
			PositionX,			/**< Horizontal position in pixels, the vertical one is kept */
			PositionY			/**< Vertical position in pixels, the horizontal one is kept */
		};

		/** @brief Type of the target */
		TargetType Type;
		/** @brief Horizontal coordinate, or ID of a warp */
		float X;
		/** @brief Vertical coordinate */
		float Y;

		bool operator==(const PlayerMoveTarget& other) const {
			return (Type == other.Type && X == other.X && Y == other.Y);
		}
	};

	/** @brief What a level script can do to a player in one situation, see @ref PlayerMoveAnalyzer */
	struct PlayerMoveSource
	{
		/** @brief Any time, see @ref CallbackId */
		static constexpr std::int32_t AnyTime = -1;

		/** @brief ID of the callback event the player has to touch for it (`onFunction{}()`), or @ref AnyTime */
		std::int32_t CallbackId = AnyTime;
		/** @brief Everything that can happen */
		PlayerMoveFlags Flags = PlayerMoveFlags::None;
		/** @brief Known places the player can be moved to */
		SmallVector<PlayerMoveTarget, 0> Targets;
	};

	/** @brief Result of @ref PlayerMoveAnalyzer::Analyze() */
	struct PlayerMoves
	{
		/** @brief All flags of all sources together */
		PlayerMoveFlags AllFlags = PlayerMoveFlags::None;
		/** @brief Situations in which the script can influence the player */
		SmallVector<PlayerMoveSource, 0> Sources;
		/**
		 * @brief Whether the part of the script that runs on the machine of the player can be repeated on the server
		 *
		 * It's `false` if a player can be moved by a function that is called only there and the server doesn't know when,
		 * e.g., when something is drawn, or by an object only its client knows about. See @ref PlayerScriptSandbox.
		 */
		bool CanBeRepeated = false;
		/** @brief Whether that part uses something the server doesn't know, e.g., random numbers or the mouse */
		bool HasUnknownInputs = false;
		/**
		 * @brief What that part can change of the state of the player
		 *
		 * The server takes over only this from a client, see @ref LevelScriptLoader::ApplyClientPlayerState().
		 */
		PlayerStateFlags LocalState = PlayerStateFlags::None;

		/** @brief Returns `true` if the script has no influence on the movement at all */
		bool IsEmpty() const {
			return Sources.empty();
		}
		/** @brief Returns `true` if the script can move a player to another place at once */
		bool CanChangePosition() const;
	};

	/**
		@brief Finds out how a level script can influence the movement of players

		The script of a level runs on the server and also on every client, and some of its functions only on the client the
		player belongs to, so the server never sees that such a function moved the player. This is used by the anti-cheat to
		know what the script could have done.

		It goes through the compiled code and collects calls of everything that influences the movement, together with their
		parameters if they are constant, e.g., the target of a warp. It also follows which functions can call each other, so
		it's known what happens only after the player touched a callback event. It can't tell whether the script really gets to
		the call, only that nothing else is possible. Everything it isn't sure about counts as possible at any time.
	*/
	class PlayerMoveAnalyzer
	{
	public:
		PlayerMoveAnalyzer() = delete;

		/** @brief Goes through all functions of the module */
		static PlayerMoves Analyze(asIScriptEngine* engine, asIScriptModule* module);
		/** @brief Returns what a function of the game can do at most, regardless of its parameters */
		static PlayerMoveFlags GetFlagsOfFunction(asIScriptFunction* func);
	};
}
