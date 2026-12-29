#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "AdminProtocol.h"
#include "AdminRights.h"
#include "Peer.h"
#include "MovementValidator.h"
#include "SecureChannel.h"
#include "GameModes/MpPlayerState.h"
#include "../LevelInitialization.h"
#include "../PlayerType.h"
#include "../PreferencesCache.h"
#include "../../nCine/Base/TimeStamp.h"

#include <atomic>
#include <memory>

#include <Containers/SmallVector.h>
#include <Containers/String.h>

using namespace Death::Containers;
using namespace nCine;

namespace Jazz2::Actors::Multiplayer
{
	class MpPlayer;
}

namespace Jazz2::Multiplayer
{
	/**
		@brief Peer state in a level
		
		Tracks how far a peer has progressed through joining the current level, from validating and
		streaming required assets through loading and synchronization to spectating or having a spawned
		player. The server advances this state as the join handshake completes.
	*/
	enum class PeerLevelState
	{
		Unknown,				/**< Unknown */
		ValidatingAssets,		/**< Peer received list of required assets, the server is waiting for response */
		StreamingMissingAssets,	/**< Missing assets are being streamed to peer */
		LevelLoaded,			/**< Peer finished loading of the level */
		LevelSynchronized,		/**< Peer finished synchronized entities in the level */
		Spectating,				/**< Peer is spectating */
		PlayerReady,			/**< Player is ready to spawn */
		PlayerSpawned			/**< Player is spawned */
	};

	/**
		@brief Spectate mode flags
		
		Describes whether and how a player is spectating instead of playing. The low bits hold the base mode
		(not spectating, forced by the server, or requested by the client), while the @ref SpectateMode::FreeCamera
		flag selects a free-roaming camera over a player-following one.
	*/
	enum class SpectateMode : std::uint8_t {
		None,					/**< Not spectating */
		Forced,					/**< Spectate mode is forced by the server, the client cannot disable it */
		Requested,				/**< Spectate mode is requested by the client, the server can accept or reject it */

		FreeCamera = 0x10,		/**< Spectate with free camera, otherwise spectate with player camera */

		Mask = 0x0F				/**< Mask for spectate mode flags */
	};

	DEATH_ENUM_FLAGS(SpectateMode);

	/**
		@brief How many packets of one kind a peer can send

		It's refilled over time, so a few of them can come at once, but not again and again.
	*/
	struct PacketBudget
	{
		/** @brief Number of packets the peer can send right now */
		float Tokens = 0.0f;
		/** @brief Server time in milliseconds when @ref Tokens was last refilled, @cpp 0 @ce to refill it completely */
		std::uint64_t UpdatedMs = 0;

		/**
		 * @brief Takes one packet from the budget, returns `false` if it's already used up
		 *
		 * @param max		How many packets can come at once
		 * @param perSec	How many more can come each second
		 * @param nowMs		Server time in milliseconds
		 */
		bool TryTake(float max, float perSec, std::uint64_t nowMs);
	};

	/**
		@brief Server-side anti-cheat state of a peer

		Both the client and the server simulate the player, so their views of it always deviate a little (latency,
		jitter, a different frame rate), and a single implausible update is not evidence of cheating. Violations
		therefore only accumulate a suspicion score, which decays over time, and the server escalates in stages
		based on it --- see @ref MpLevelHandler for the thresholds. Owned by the main thread.
	*/
	struct AntiCheatState
	{
		/** @brief Accumulated suspicion, decays over time */
		float Suspicion = 0.0f;
		/** @brief Server time in milliseconds when @ref Suspicion was last decayed */
		std::uint64_t SuspicionUpdatedMs = 0;
		/** @brief Server time in milliseconds when the current incident started, i.e., when @ref Suspicion rose from zero */
		std::uint64_t IncidentStartMs = 0;
		/** @brief Number of violations in the current incident */
		std::uint32_t IncidentViolations = 0;
		/** @brief Server time in milliseconds when the server console was last notified about this peer */
		std::uint64_t NotifiedMs = 0;
		/** @brief Whether the server console was already notified in the current incident */
		bool Notified = false;
		/** @brief Whether the peer was already kicked, so it's not kicked again by updates still in flight */
		bool Kicked = false;
		/** @brief Server time in milliseconds when an implausible speed was last counted (it's reported in every update) */
		std::uint64_t SpeedViolationMs = 0;

		/** @brief Checks the movement reported by the client */
		MovementValidator Movement;
		/** @brief Server time in milliseconds when a rejected move was last counted */
		std::uint64_t MoveViolationMs = 0;
		/** @brief Server time in milliseconds until which positions far from the spawned player are ignored, they were sent before it was spawned */
		std::uint64_t SpawnGraceUntilMs = 0;
		/** @brief Position where the player was spawned */
		Vector2f SpawnPos;
		/** @brief Server time in milliseconds until which the player can get back to @ref SpawnPos at once, the positions before it were still of the previous actor */
		std::uint64_t SpawnReturnUntilMs = 0;
		/** @brief Server time in milliseconds until which positions of the camera are ignored, the client sent them before it knew that it plays */
		std::uint64_t CameraPosUntilMs = 0;
		/** @brief Position the server moved the player to while the updates of the client are ignored, see @ref MpLevelHandler::SuspendPlayerUpdates() */
		Vector2f SuspendedPos;
		/** @brief Server time in milliseconds when the updates of the client started to be ignored */
		std::uint64_t SuspendedMs = 0;

		/** @brief Callback event the player was near to, so its client could call the function of the level script */
		struct ScriptCallback
		{
			/** @brief ID of the callback */
			std::int32_t CallbackId;
			/** @brief Server time in milliseconds when the player was there the last time */
			std::uint64_t TouchedMs;
		};

		/** @brief Move nothing explains yet, but the level script could still turn out to be the cause */
		struct UnexplainedMove
		{
			/** @brief What is wrong with the move */
			MovementVerdict Verdict;
			/** @brief Position before the move */
			Vector2f From;
			/** @brief Position after the move */
			Vector2f To;
			/** @brief Server time in milliseconds when the move was reported */
			std::uint64_t TimeMs;
			/** @brief Whether the player can be still returned to @ref From */
			bool CanBeReturned;
			/** @brief Whether the level script can do such a move at all, so it depends on whether it did */
			bool IsPossible;
		};

		/** @brief Callback events with an influence on the movement the player touched in the level */
		SmallVector<ScriptCallback, 0> ScriptCallbacks;
		/** @brief Moves waiting for @ref MpLevelHandler::ReviewUnexplainedMoves(), from the oldest one */
		SmallVector<UnexplainedMove, 0> UnexplainedMoves;
		/** @brief Server time in milliseconds when an object carried the player the last time */
		std::uint64_t CarriedMs = 0;
		/** @brief Server time in milliseconds when the first of @ref ScriptJumpCount was seen */
		std::uint64_t ScriptJumpWindowMs = 0;
		/** @brief Number of too long moves explained only by a script that can move the player anywhere */
		std::uint32_t ScriptJumpCount = 0;

		/** @brief Server time in milliseconds when the server froze the player, @cpp 0 @ce if it isn't frozen */
		std::uint64_t FrozenSinceMs = 0;
		/** @brief Whether the player was already reported for moving since it was frozen */
		bool FrozenReported = false;
		/** @brief Server time in milliseconds when running without keys was last logged */
		std::uint64_t KeylessRunLoggedMs = 0;

		/** @brief Server time in milliseconds when the last update of the player arrived, @cpp 0 @ce if none yet */
		std::uint64_t UpdateArrivedMs = 0;
		/** @brief Server time in milliseconds when keys arrived in a pause between updates, @cpp 0 @ce if none */
		std::uint64_t KeysInGapMs = 0;
		/** @brief Server time in milliseconds when the last long pause between updates ended */
		std::uint64_t GapEndMs = 0;
		/** @brief Length of the last long pause between updates in milliseconds, @cpp 0 @ce if already evaluated */
		std::uint64_t GapLengthMs = 0;
		/** @brief Position of the player before the last long pause */
		Vector2f GapStartPos;
		/** @brief Server time in milliseconds when the first of @ref GapCount was seen */
		std::uint64_t GapWindowStartMs = 0;
		/** @brief Number of long pauses the player moved in, see @ref MpLevelHandler::CheckConnectionGaps() */
		std::uint32_t GapCount = 0;

		/** @brief Server time in milliseconds when the current clock-drift window started, @cpp 0 @ce if not started yet */
		std::uint64_t ClockWindowStartMs = 0;
		/** @brief Minimal difference between the server and the client time in the current window */
		std::int64_t ClockWindowMinOffset = INT64_MAX;
		/** @brief Minimal difference between the server and the client time in the previous window, @cpp INT64_MAX @ce if none */
		std::int64_t ClockPrevMinOffset = INT64_MAX;
		/** @brief Difference that all later ones are compared with if not everything is checked, @cpp INT64_MAX @ce if none */
		std::int64_t ClockBaseOffset = INT64_MAX;
		/** @brief Server time in milliseconds when @ref ClockBaseOffset was taken */
		std::uint64_t ClockBaseMs = 0;

		/** @brief Forgets everything that belongs to the previous level, the suspicion is kept */
		void OnLevelChanged() {
			Movement = {};
			FrozenSinceMs = 0;
			UpdateArrivedMs = 0;
			GapLengthMs = 0;
			ScriptCallbacks.clear();
			UnexplainedMoves.clear();
			CarriedMs = 0;
			ScriptJumpCount = 0;
		}
	};

	/**
	 * @brief Peer descriptor
	 *
	 * Holds all per-peer session state tracked by @ref NetworkManager and @ref MpLevelHandler: identity and
	 * authentication, chosen player type/name, the spawned player actor and the carry-over state retained so a
	 * reconnecting player can resume. The per-round game-mode statistics and team assignment are inherited from
	 * @ref MpPlayerState, so the game modes can read and write them through @ref IGameModeContext without knowing
	 * about peers or networking.
	 */
	struct PeerDescriptor : public MpPlayerState
	{
		/** @brief How much suspicion of the anti-cheat is forgiven each second */
		static constexpr float SuspicionDecayPerSec = 0.1f;

		/** @brief Remote peer if the peer is connected remotely */
		Peer RemotePeer;
		/** @brief Address the peer is connected from */
		String RemoteAddress;

		/** @brief Encrypts packets sent to the peer and decrypts the received ones, set before the peer is authenticated */
		std::shared_ptr<SecureChannel> Channel;

		/** @brief Unique Player ID if the peer is connected remotely */
		Uuid UniquePlayerID;
		/** @brief Whether the peer is already successfully authenticated, set by the network thread after everything else */
		std::atomic<bool> IsAuthenticated;
		/** @brief Whether the other peers were told that this one connected */
		bool JoinAnnounced;
		/** @brief Time when the peer connected, a peer that doesn't authenticate in time is kicked */
		TimeStamp ConnectedSince;
		/** @brief What the peer is allowed to do as an admin, a client learns its own by @ref ServerPacketType::AdminResponse */
		AdminRights Rights;
		/** @brief Whether the player doesn't want the rights its ID gives it, because it logged out */
		bool RefusesAdmin;
		/** @brief Whether the peer logged in with a password of an admin group */
		bool HasAdminKey;
		/** @brief Public key derived from the password, only with @ref HasAdminKey */
		IdentityPublicKey AdminKey;
		/** @brief Time in milliseconds when the peer last tried to log in as an admin with a password */
		std::uint64_t AdminLoginMs;
		/** @brief Page of the administration panel the peer has open, its data is sent to it */
		AdminPage OpenAdminPage;
		/** @brief Whether data of @ref AdminPage::Players are sent to the peer also while it has another page open, or none */
		bool WantsAdminPlayers;
		/** @brief Time in milliseconds when the data of the page was last sent, 0 to send it right away */
		std::uint64_t AdminSnapshotMs;
		/** @brief Version of the configuration the peer already has, see @ref AdminSnapshot::ConfigRevision */
		std::uint64_t AdminConfigRevision;
		/** @brief Time in milliseconds until the server made up for the time spent on actions of the peer as an admin */
		std::uint64_t AdminNextActionMs;
		/** @brief Whether ledge climbing is enabled by client */
		bool EnableLedgeClimb;
		/** @brief Whether the client doesn't run level scripts, it only spectates a level with a script then */
		bool ScriptsDisabled;
		/** @brief Whether the peer voted "yes" in the active poll */
		bool VotedYes;
		/** @brief Preferred player type selected by the peer */
		PlayerType PreferredPlayerType;
		/** @brief Player display name */
		String PlayerName;
		/** @brief Player character recolor (packed 4-byte fur color; 0 = default colors), as chosen by the peer */
		std::uint32_t FurColor;
		/** @brief Earned points in the current session (championship) */
		std::uint32_t Points;
		/** @brief Number the server gave the peer when it connected, 0 for the server's own players (`clientID` of level scripts) */
		std::uint32_t ClientID;
		/** @brief State of the player in the current level */
		PeerLevelState LevelState;
		/** @brief Spawned player in the current level */
		Actors::Multiplayer::MpPlayer* Player;
		/** @brief Last update of the player from client */
		std::uint64_t LastUpdated;

		/** @brief Time in milliseconds when the last packet came from the peer, set by the network thread, starts over every 49 days */
		std::atomic<std::uint32_t> LastReceivedMs;
		/** @brief Start of the current inbound packet-rate window in milliseconds (server-side flood mitigation) */
		std::uint64_t PacketRateWindowStart = 0;
		/** @brief Number of packets received from this peer within the current rate window */
		std::uint32_t PacketRateCount = 0;
		/** @brief Number of bytes received from this peer within the current rate window */
		std::uint32_t PacketRateBytes;
		/** @brief Whether the peer could send more in the current window, because it was uploading a level pack */
		bool PacketRateHasUpload;
		/** @brief Whether the server lets the peer upload a level pack right now, set by the main thread */
		std::atomic<bool> IsUploading;
		/** @brief How many rate windows in a row the peer exceeded the limit in, it's kicked after several of them */
		std::uint32_t FloodedSeconds;
		/** @brief Chat messages and commands the peer can send */
		PacketBudget ChatBudget;
		/** @brief Requests that change something for all peers or are written to the log, such as of another character or team */
		PacketBudget RequestBudget;
		/** @brief Updates of the player, each of them is checked by the anti-cheat */
		PacketBudget UpdateBudget;
		/** @brief Pages of the administration the peer opens */
		PacketBudget PageBudget;

		/** @brief Anti-cheat state (server only) */
		AntiCheatState AntiCheat;

		/** @brief Elapsed frames when the player is idle */
		float IdleElapsedFrames;
		/** @brief Elapsed frames since the peer has everything it needs to load the level */
		float LoadingElapsedFrames;
		/** @brief Time remaining for join cooldown */
		float JoinCooldownFrames;
		/** @brief Remaining frames before the player may change the character or join from spectate mode again in a round */
		float RespawnCooldownFrames;

		/** @brief Whether the player is in spectate mode */
		SpectateMode IsSpectating;

		/** @brief Player state (weapons, lives, score, ...) to apply on the next (re)spawn, see @ref HasCarryOver */
		PlayerCarryOver CarryOver;
		/** @brief Whether @ref CarryOver holds state to apply on the next spawn (level change or reconnect) */
		bool HasCarryOver;
		/** @brief Time when the peer disconnected, used for the reconnect window (invalid while connected) */
		TimeStamp DisconnectedSince;

		/** @brief Creates a new instance */
		PeerDescriptor();

		/** @brief Returns `true` if the peer is an admin, @ref AdminRights::ReadOnly alone isn't enough for it */
		bool IsAdmin() const {
			return ((Rights & ~AdminRights::ReadOnly) != AdminRights::None);
		}
	};
}

#endif