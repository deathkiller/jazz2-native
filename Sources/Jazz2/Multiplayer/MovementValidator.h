#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../nCine/Primitives/Vector2.h"

#include <Containers/Function.h>

using namespace Death::Containers;
using namespace nCine;

namespace Jazz2::Events
{
	class EventMap;
}

namespace Jazz2::Tiles
{
	class TileMap;
}

namespace Jazz2::Multiplayer
{
	/** @brief What @ref MovementValidator::Check() found wrong with a move */
	enum class MovementViolation : std::uint8_t
	{
		None,				/**< Nothing, the move is plausible */
		TooFast,			/**< The player moved further than it could in the elapsed time */
		ThroughWall,		/**< The player got to the other side of a solid wall and there is no way around it nearby */
		InsideWall,			/**< The player stays inside of a solid wall */
		Flying,				/**< The player hangs in the air or rises with nothing around that could hold it */
		Jump,				/**< The player moved at once by a short distance it couldn't pass in the time elapsed on the client */
		MovedFrozen			/**< The player keeps moving even though it's frozen */
	};

	/** @brief Result of @ref MovementValidator::Check() */
	struct MovementVerdict
	{
		/** @brief The violation, if any */
		MovementViolation Violation = MovementViolation::None;
		/** @brief How far beyond the limit the move was in pixels, or how long the state lasts in milliseconds */
		float Amount = 0.0f;
		/** @brief Whether the move followed after a pause in the updates, so it's a weaker evidence */
		bool IsAfterStall = false;
		/** @brief Whether the move is longer than any other than a warp, the client may have taken one before the server */
		bool MayBeWarp = false;
		/** @brief Time without any update before the move in milliseconds */
		std::uint32_t ElapsedMs = 0;
		/** @brief The same time by the clock of the client in milliseconds, @cpp 0 @ce if it isn't known */
		std::uint32_t ElapsedClientMs = 0;

		/** @brief Returns `true` if the player should be returned to @ref MovementValidator::GetSafePos() */
		bool IsRejected() const {
			return (Violation == MovementViolation::TooFast || Violation == MovementViolation::ThroughWall || Violation == MovementViolation::InsideWall);
		}
	};

	/** @brief Circumstances of a move as the server knows them, see @ref MovementValidator::Check() */
	struct MovementContext
	{
		/** @brief Tile map of the level */
		Tiles::TileMap* TileMap = nullptr;
		/** @brief Event map of the level */
		Events::EventMap* EventMap = nullptr;
		/** @brief Highest speed on either axis the physics can produce at all, in pixels per frame */
		float MaxSpeed = 0.0f;
		/** @brief Vertical position of the water surface in pixels */
		float WaterLevel = 0.0f;
		/** @brief Round-trip time of the peer in milliseconds */
		std::uint32_t RoundTripTimeMs = 0;
		/**
		 * @brief Whether the surroundings of the player are considered
		 *
		 * Otherwise only the distance is checked, and @ref MaxSpeed is allowed anywhere, so the result doesn't depend on
		 * whether everything that influences the player was recognized.
		 */
		bool UseSurroundings = false;
		/** @brief Whether the limits have no additional reserve and also weaker signs are checked, requires @ref UseSurroundings */
		bool IsStrict = false;
		/** @brief Whether a level script can change the speed of the player, up to @ref MaxSpeed is allowed anywhere then */
		bool HasScriptedSpeed = false;
		/** @brief Whether a level script can move the player through walls or change them, so they aren't checked */
		bool HasScriptedWalls = false;
		/** @brief Whether a level script can keep the player in the air */
		bool HasScriptedFall = false;
		/** @brief Whether the player is in a state that allows it to move faster than by running */
		bool IsBoosted = false;
		/** @brief Whether the player is in a state in which it doesn't have to fall */
		bool IsHeld = false;
		/** @brief Whether the player is in a state in which it passes through walls */
		bool IsNoclip = false;
		/** @brief Whether the player is frozen for so long that its client has to know about it */
		bool IsFrozen = false;
		/** @brief Whether the player holds a key to move to a side */
		bool HasDirectionKey = false;
		/**
		 * @brief Returns `true` if there is an object near the position that can carry or throw the player
		 *
		 * It's slower than the other checks, so it's called only if nothing else explains the move.
		 */
		Function<bool(Vector2f)> HasObjectNear;
	};

	/**
		@brief Decides whether the movement reported by a client is possible

		Every client simulates its own player, the server only checks what it reports. An honest client never matches
		the server exactly, so the checks compare the move with what the physics can produce at most, and anything that
		could explain it is taken as an explanation:

		-   Distance on each axis is paid from a budget refilled by the time elapsed on the server, not by the timestamps
			of the client. Running and falling
			speed is allowed anywhere, a higher one only for a while after the player was near something that can cause
			it (a spring, a tube, a pole, a belt, ...). The time without any update refills the budget too, so
			a connection that stalled and caught up isn't mistaken for a teleport. A higher speed is also allowed after
			such a pause, but only if there aren't too many of them.
		-   The same is paid from a much smaller budget refilled by the time elapsed on the client, which isn't affected by
			the connection. A client that lies about its time still has to fit the first one.
		-   Walls are checked only by completely solid tiles that can't be destroyed or changed, and a move is
			accepted if there is any way around them of a sensible length.
		-   A player with nothing around has to fall. How fast isn't checked, only that it does.
		-   A single move can't be much longer than what fits in the time elapsed on the client. The budget has to be
			larger than that, so a short teleport would fit in it.
		-   A frozen player can only slide a little.

		All of this applies only if @ref MovementContext::IsStrict is set. Without it, falling and freezing aren't checked, the
		speed has a reserve and nothing is assumed about walls after a pause in the updates. If not even
		@ref MovementContext::UseSurroundings is set, only the distance is checked by the highest speed that is possible at all.

		A player whose collisions are disabled can pass through anything. A level script takes away only the checks it can
		have an influence on, and whether it could move the player to another place at once is up to the caller.

		It holds no reference to the game, so a caller has to describe the circumstances by @ref MovementContext.
		Owned by the main thread.
	*/
	class MovementValidator
	{
	public:
		/** @brief Highest horizontal speed of a player without any help in pixels per frame, with a margin of about 12% */
		static constexpr float MaxRunSpeed = 10.5f;
		/** @brief Highest vertical speed of a player without any help in pixels per frame, with a margin */
		static constexpr float MaxFallSpeed = 17.5f;

		/** @brief Forgets where the player is, the next position is accepted as it is */
		void Reset();
		/**
		 * @brief Continues from the specified position with a full budget, e.g., after the server moved the player
		 *
		 * The time has to be known, because the connection can stall right after it.
		 */
		void Reset(Vector2f pos, std::uint64_t nowMs);
		/**
		 * @brief Continues from the position the player confirmed after its last move was rejected
		 *
		 * In contrast to @ref Reset(Vector2f, std::uint64_t), nothing is forgiven, otherwise every rejected move would earn a free one.
		 */
		void ResumeAfterReject(Vector2f pos);
		/**
		 * @brief Continues from the position of the last move even though it was rejected
		 *
		 * Used if the move is going to be judged later. Only a short one is allowed after it, and nothing is given back if
		 * the distance over the limit is counted (@p isCounted), so the player can't be too fast all the time.
		 */
		void ContinueAfterReject(Vector2f pos, bool isCounted = false);
		/** @brief Allows a higher speed for a while, called when the server itself pushed the player */
		void GrantBoost(std::uint64_t nowMs, std::uint64_t durationMs = BoostDurationMs);

		/**
		 * @brief Checks a move to a new position
		 *
		 * @param context	Circumstances of the move
		 * @param pos		Position reported by the client
		 * @param nowMs		Time in milliseconds when the report arrived to the server
		 * @param clientMs	Time in milliseconds when the report was sent by the clock of the client
		 */
		MovementVerdict Check(MovementContext& context, Vector2f pos, std::uint64_t nowMs, std::uint64_t clientMs);

		/** @brief Returns the time since the last move in milliseconds */
		std::uint64_t GetElapsedMs(std::uint64_t nowMs) const {
			return (_lastMs != 0 && nowMs > _lastMs ? nowMs - _lastMs : 0);
		}
		/** @brief Returns `true` if a previous position is known */
		bool HasLastPos() const {
			return _hasLastPos;
		}
		/** @brief Returns the last accepted position */
		Vector2f GetLastPos() const {
			return _lastPos;
		}
		/** @brief Returns the last accepted position outside of walls */
		Vector2f GetSafePos() const {
			return (_hasSafePos ? _safePos : _lastPos);
		}

		/**
		 * @brief Returns for how long the player runs on the ground without holding any key, in milliseconds
		 *
		 * The keys can get lost on the way and some controls don't use them, so it's not a violation.
		 */
		std::uint32_t GetKeylessRunMs() const {
			return _keylessRunMs;
		}

		/** @brief Returns `true` if the last move was rejected and the player hasn't continued yet */
		bool IsRejected() const {
			return _rejected;
		}

	private:
		/** @brief How much the speed of a player without any help can be exceeded if not everything is checked strictly */
		static constexpr float SpeedReserve = 1.25f;
		/** @brief How long a higher speed is allowed after its cause */
		static constexpr std::uint64_t BoostDurationMs = 2500;
		/** @brief How long a higher speed is allowed after a short state of the player, e.g., a sidekick */
		static constexpr std::uint64_t ShortBoostDurationMs = 600;
		/** @brief Distance allowed at once in addition to the one given by the speed, covers short moves like a sidekick */
		static constexpr float BurstDistance = 160.0f;
		/** @brief How much unused time can be saved up, covers jitter of the connection */
		static constexpr float BurstSecs = 0.35f;
		/** @brief Distance allowed at once by the time of the client, covers snapping to poles, vines and similar */
		static constexpr float ClientBurstDistance = 64.0f;
		/** @brief Movement in frames the client can catch up on after a slower one, its frame time is smoothed */
		static constexpr float ClientBurstFrames = 10.0f;
		/** @brief How much longer than the elapsed time allows a single move has to be to look for a warp nearby */
		static constexpr float MinWarpDistance = 128.0f;
		/** @brief How much longer than the elapsed time allows a single move has to be to count as a jump */
		static constexpr float MinJumpDistance = 40.0f;
		/** @brief Longest time between two updates in which a jump can be recognized */
		static constexpr std::uint64_t MaxJumpElapsedMs = 250;
		/** @brief How far a frozen player can slide before it counts as moving */
		static constexpr float MaxFrozenDistance = 160.0f;
		/** @brief Lowest speed in pixels per frame which counts as running without keys */
		static constexpr float MinKeylessRunSpeed = 3.0f;
		/** @brief Pause in the updates after which it isn't known what happened to the player in the meantime */
		static constexpr std::uint64_t StallMs = 700;
		/** @brief Pauses that can be excused in milliseconds, every excused one is paid from it */
		static constexpr float MaxStallCreditMs = 10000.0f;
		/** @brief How much of the elapsed time is added to the excusable pauses */
		static constexpr float StallCreditRate = 0.05f;
		/** @brief Lowest price of an excused pause in milliseconds */
		static constexpr float MinStallCostMs = 1000.0f;
		/** @brief Highest price of an excused pause in milliseconds */
		static constexpr float MaxStallCostMs = 5000.0f;
		/** @brief Longest pause in the updates that still refills the budget */
		static constexpr float MaxStallSecs = 10.0f;
		/** @brief How far the budget can be exceeded before the move is rejected, it's only owed until then */
		static constexpr float MaxDebt = 128.0f;
		/** @brief Player can stay inside of a wall for this time, e.g., pushed in there by a moving object */
		static constexpr std::uint64_t MaxInsideWallMs = 400;
		/** @brief Player can stay in the air for this time without falling, longer than any jump rises */
		static constexpr std::uint64_t MaxRiseMs = 2500;
		/** @brief The fall of the player is evaluated over this time */
		static constexpr std::uint64_t FallWindowMs = 1500;
		/** @brief The player has to fall at least this far over the time, the copter ears fall more than twice as far */
		static constexpr float MinFallDistance = 32.0f;

		Vector2f _lastPos;
		Vector2f _safePos;
		Vector2f _budget;
		Vector2f _clientBudget;
		// What would be left after the last rejected move
		Vector2f _rejectedBudget;
		Vector2f _rejectedClientBudget;
		std::uint64_t _lastMs = 0;
		std::uint64_t _lastClientMs = 0;
		std::uint64_t _boostUntilMs = 0;
		std::uint64_t _noclipUntilMs = 0;
		std::uint64_t _insideWallSinceMs = 0;
		std::uint64_t _airborneSinceMs = 0;
		std::uint64_t _fallWindowMs = 0;
		float _fallWindowY = 0.0f;
		float _frozenDistance = 0.0f;
		float _stallCreditMs = MaxStallCreditMs;
		std::uint32_t _keylessRunMs = 0;
		bool _hasBudget = false;
		bool _hasLastPos = false;
		bool _hasSafePos = false;
		bool _rejected = false;
		// An area that flips gravity was near, it stays flipped anywhere else then
		bool _gravityFlipSeen = false;

		static bool IsWall(Tiles::TileMap* tileMap, std::int32_t tx, std::int32_t ty);
		static Vector2f GetMaxBudget(Vector2f maxSpeed, std::uint32_t roundTripTimeMs);
		static Vector2f GetMaxClientBudget(Vector2f maxSpeed);
		static bool IsLineClear(Tiles::TileMap* tileMap, Vector2f from, Vector2f to);
		static bool HasWayAround(Tiles::TileMap* tileMap, Vector2f from, Vector2f to, float maxLength);
		static bool HasSupport(Tiles::TileMap* tileMap, Vector2f pos);
		void ScanEvents(MovementContext& context, Vector2f from, Vector2f to, std::uint64_t nowMs, bool& holds);
		MovementVerdict CheckFall(MovementContext& context, Vector2f pos, std::uint64_t nowMs, bool isStallExcused, bool holds);
	};
}

#endif
