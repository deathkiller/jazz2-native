#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../LevelHandler.h"
#include "MpGameMode.h"
#include "Teams.h"
#include "NetworkManager.h"
#include "ServerAdministration.h"
#include "ServerMessage.h"
#include "WebhookClient.h"
#include "GameModes/GameModeFactory.h"
#include "../Actors/Player.h"
#include "../Actors/Multiplayer/RemoteActor.h"
#include "../Actors/Multiplayer/StateInterpolationBuffer.h"
#include "../UI/InGameConsole.h"

#include <atomic>
#include <cfloat>

#include <Threading/Spinlock.h>

namespace Jazz2::Actors::Multiplayer
{
	class MpPlayer;
	class PlayerOnServer;
	class RemotablePlayer;
	class RemotePlayerOnServer;
}

namespace Jazz2::Scripting
{
	struct PlayerMoves;
	class PlayerScriptSandbox;
	struct ScriptedFire;

	namespace Legacy
	{
		class jjPLAYER;
	}
}

namespace Jazz2::UI::Multiplayer
{
	class MpInGameCanvasLayer;
	class MpInGameLobby;
	class MpHUD;
}

namespace Jazz2::Multiplayer
{
	/**
		@brief Checkpoint on the track through a level

		Waypoint of the ordered polyline that describes the route through the level, used by the minimap in
		every game mode and in race modes also by progress-based position ranking. Either authored in the level
		(JJ2+ Text waypoints) or auto-generated from level geometry.
	*/
	struct RaceCheckpoint {
		/** @brief Tile coordinates (multiply by @ref Tiles::TileSet::DefaultTileSize for world pixels) */
		Vector2i Tile;
		/** @brief Ordering index along the track (raw JJ2+ TextID, or 0, 1, 2, ... when auto-generated) */
		std::uint16_t Order;
		/** @brief Split/group ID (JJ2+ Offset); 0 for auto-generated and single-track levels */
		std::uint8_t Group;
	};

	/**
		@brief Spawn point in a multiplayer level
	*/
	struct MultiplayerSpawnPoint {
		/** @brief Position */
		Vector2f Pos;
		/** @brief Team ID the spawn point belongs to */
		std::uint8_t Team;

		MultiplayerSpawnPoint(Vector2f pos, std::uint8_t team)
			: Pos(pos), Team(team) {}
	};

	class SpectatorCamera;

	/**
		@brief Level handler of a multiplayer game session (online or local splitscreen)
		
		Subclass of @ref LevelHandler that runs a multiplayer match on top of a @ref NetworkManager. It is the
		authoritative server in two configurations: an online session (@ref NetworkState::Listening), where it
		spawns and remotes actors to connected clients and processes their packets and commands, and a
		socket-less local splitscreen session (@ref NetworkState::Local) with only local players and no
		networking. As a client it applies state updates and forwards local input. It also manages the game
		mode, round flow, asset validation/streaming and the in-game lobby.

		@experimental
	*/
	class MpLevelHandler : public LevelHandler, public IServerStatusProvider, public GameModes::IGameModeContext, public IAdministrationHost
	{
		DEATH_RUNTIME_OBJECT(LevelHandler, IServerStatusProvider);

#if defined(WITH_ANGELSCRIPT)
		friend class Scripting::LevelScriptLoader;
		friend class Scripting::Legacy::jjPLAYER;
#endif
		friend class Actors::Multiplayer::MpPlayer;
		friend class Actors::Multiplayer::PlayerOnServer;
		friend class Actors::Multiplayer::RemotablePlayer;
		friend class Actors::Multiplayer::RemotePlayerOnServer;
		friend class UI::Multiplayer::MpInGameCanvasLayer;
		friend class UI::Multiplayer::MpInGameLobby;
		friend class UI::Multiplayer::MpHUD;
		friend class SpectatorCamera;

	public:
		/** @brief Level state */
		enum class LevelState {
			Unknown,				/**< Unknown */
			InitialUpdatePending,	/**< Level was just created and initial update needs to be sent */
			PreGame,				/**< Pre-game is active */
			WaitingForMinPlayers,	/**< Pre-game ended, but not enough players connected yet */
			Countdown3,				/**< Countdown started (3) */
			Countdown2,				/**< Countdown continues (2) */
			Countdown1,				/**< Countdown continues (1) */
			Running,				/**< Round started */
			Ending,					/**< Round is ending */
			Ended					/**< Round ended */
		};

		/** @brief Asset type */
		enum class AssetType {
			Unknown,	/**< Unknown */
			Level,		/**< Level */
			TileSet,	/**< Tile set */
			Music,		/**< Music */
			Script		/**< Script */
		};

		/**
		 * @brief Creates a new instance
		 *
		 * @param root             Root controller
		 * @param networkManager   Network manager that handles the connection
		 * @param levelState       Initial level state
		 */
		MpLevelHandler(IRootController* root, NetworkManager* networkManager, LevelState levelState);
		~MpLevelHandler() override;

		bool Initialize(const LevelInitialization& levelInit) override;
		bool Initialize(Stream& src) override;

		bool IsLocalSession() const override;
		bool IsServer() const override;
		std::uint32_t GetPlayerFurColor(const Actors::Player* player, std::uint32_t furColor) const override;
		bool IsPausable() const override;
		bool IsLedgeClimbEnabled(const Actors::Player* player) const override;
		bool CanPlayersCollide() const override;
		bool CanActivateSugarRush() const override;
		bool CanEventDisappear(EventType eventType) const override;
		bool CanFreezeActor(Actors::ActorBase* actor, Actors::ActorBase* shooter) override;
		float GetShieldDurationScale() const override;
		bool GetActiveBossHealth(std::int32_t& health, std::int32_t& maxHealth) const override;

		float GetDefaultAmbientLight() const override;
		void SetAmbientLight(Actors::Player* player, float value) override;

		void OnBeginFrame() override;
		void OnEndFrame() override;
		void OnReplacing() override;
		void OnInitializeViewport(std::int32_t width, std::int32_t height) override;
		bool OnConsoleCommand(StringView line) override;

#if defined(NCINE_HAS_TOUCH_CONTROLS)
		void OnTouchEvent(const TouchEvent& event) override;
#endif
		void OnMouseDown(const MouseEvent& event) override;
		void OnMouseUp(const MouseEvent& event) override;
		void OnMouseMove(const MouseState& state) override;
		void OnMouseWheel(const ScrollEvent& event) override;
		CursorPolicy GetCursorPolicy() const override;


		void AddActor(std::shared_ptr<Actors::ActorBase> actor) override;

		std::shared_ptr<AudioBufferPlayer> PlaySfx(Actors::ActorBase* self, StringView identifier, AudioBuffer* buffer, const Vector3f& pos, bool sourceRelative, float gain, float pitch, SfxFlags flags) override;
		void StopSfx(Actors::ActorBase* self, StringView identifier, AudioBufferPlayer* player) override;
		std::shared_ptr<AudioBufferPlayer> PlayCommonSfx(StringView identifier, const Vector3f& pos, float gain = 1.0f, float pitch = 1.0f) override;
		void WarpCameraToTarget(Actors::ActorBase* actor, bool fast = false) override;

		void BroadcastTriggeredEvent(Actors::ActorBase* initiator, EventType eventType, std::uint8_t* eventParams) override;
		void BeginLevelChange(Actors::ActorBase* initiator, ExitType exitType, StringView nextLevel = {}) override;
		void HandleScriptLevelChange(ExitType exitType, StringView nextLevel) override;

		void SendPacket(const Actors::ActorBase* self, ArrayView<const std::uint8_t> data) override;

		void HandleBossActivated(Actors::Bosses::BossBase* boss, Actors::ActorBase* initiator) override;
		void HandleLevelChange(LevelInitialization&& levelInit) override;
		void HandleGameOver(Actors::Player* player) override;
		bool HandlePlayerDied(Actors::Player* player) override;
		void HandlePlayerWarped(Actors::Player* player, Vector2f prevPos, WarpFlags flags) override;
		void HandlePlayerPushed(Actors::Player* player, float controlLossTime = 0.0f) override;
		void HandlePlayerCoins(Actors::Player* player, std::int32_t prevCount, std::int32_t newCount) override;
		void HandlePlayerGems(Actors::Player* player, std::uint8_t gemType, std::int32_t prevCount, std::int32_t newCount) override;
		void SetCheckpoint(Actors::Player* player, Vector2f pos) override;
		void RollbackToCheckpoint(Actors::Player* player) override;
		void HandleActivateSugarRush(Actors::Player* player) override;
		void HandleCreateParticleDebrisOnPerish(const Actors::ActorBase* self, Actors::ParticleDebrisEffect effect, Vector2f speed) override;
		void HandleCreateSpriteDebris(const Actors::ActorBase* self, AnimState state, std::int32_t count, float elasticity, bool vanishAtRest) override;
		void HandleCreateEffect(const Effects::EffectEvent& e) override;
		void ShowLevelText(StringView text, Actors::ActorBase* initiator = nullptr) override;
		StringView GetLevelText(std::uint32_t textId, std::int32_t index = -1, std::uint32_t delimiter = 0) override;
		void OverrideLevelText(std::uint32_t textId, StringView value) override;
		void LimitCameraView(Actors::Player* player, Vector2f playerPos, std::int32_t left, std::int32_t width) override;
		Recti GetBoundsOfPlayer(Actors::Player* player) override;
		void OverrideCameraView(Actors::Player* player, CameraOverride modeX, float x, CameraOverride modeY, float y,
			bool centered = false, bool instant = true) override;
		void ShakeCameraView(Actors::Player* player, float duration) override;
		void ShakeCameraViewNear(Vector2f pos, float duration) override;
		void SetTrigger(std::uint8_t triggerId, bool newState) override;
		void SetWeather(WeatherType type, std::uint8_t intensity) override;
		bool BeginPlayMusic(StringView path, bool setDefault = false, bool forceReload = false) override;

		bool PlayerActionPressed(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad) override;
		bool PlayerActionHit(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad) override;
		float PlayerHorizontalMovement(Actors::Player* player) override;
		float PlayerVerticalMovement(Actors::Player* player) override;
		void PlayerExecuteRumble(Actors::Player* player, StringView rumbleEffect) override;

		bool SerializeResumableToStream(Stream& dest) override;

		void OnAdvanceDestructibleTileAnimation(std::int32_t tx, std::int32_t ty, std::int32_t amount) override;

		StringView GetLevelDisplayName() const override;

		/** @brief Returns current game mode */
		MpGameMode GetGameMode() const;
		/** @brief Returns the active game-mode rules object, or `nullptr` if the mode has not been migrated to @ref IGameMode yet */
		GameModes::IGameMode* GetActiveGameMode() const;
		/** @brief Lets the active game mode draw its part of the HUD into @p hud; returns `false` if no migrated mode is active (caller should fall back to its own drawing) */
		bool DrawActiveGameModeHUD(GameModes::IGameModeHUD& hud, Actors::Player* player, const Rectf& view);

		const ServerConfiguration& GetServerConfiguration() const override;
		ArrayView<Actors::Player* const> GetPlayers() const override;
		MpPlayerState& GetPlayerState(Actors::Player* player) override;
		bool IsSpectating(Actors::Player* player) const override;
		bool IsSpectatingByChoice(Actors::Player* player) const override;
		std::uint8_t GetCtfFlagStateCount() const override;
		std::uint8_t GetCtfFlagState(std::uint8_t team) const override;
		Vector2f GetSpawnPoint(Actors::Player* player) override;
		Vector2f GetRespawnPos(Actors::Player* player) const override;
		float GetElapsedFrames() const override;
		void EndGame(Actors::Player* winner) override;
		StringView GetPlayerName(Actors::Player* player) override;
		Actors::Player* FindPlayerByIndex(std::uint32_t playerIndex) override;
		Vector2f GetTeamBasePosition(std::uint8_t team) override;
		void ShowAlertToAllPlayers(const ServerMessage& message) override;
		void SendMessageToAllPlayers(const ServerMessage& message) override;
		void ShowCountdownToAllPlayers(std::int32_t secsLeft) override;
		void SyncPlayerModeState(Actors::Player* player) override;
		void SyncTeamScores() override;
		SmallVectorImpl<GameModes::GameModeObject>& GetGameModeObjects() override;
		std::uint32_t CreateGameModeObjectId() override;
		void SyncGameModeObjects() override;
		void FindEventPositions(EventType eventType, SmallVectorImpl<Pair<Vector2f, std::uint16_t>>& positions) override;
		void FindCapturePoints(SmallVectorImpl<GameModes::CapturePointInfo>& points) override;
		void FindSpawnPoints(SmallVectorImpl<Vector2f>& positions) override;
		void FindOriginalEvents(std::uint8_t jj2EventId, SmallVectorImpl<Pair<Vector2i, std::uint32_t>>& events) override;
		void WarpPlayer(Actors::Player* player, Vector2f pos) override;
		std::int32_t CountPlayersWithRole(GameModes::PlayerModeFlags flag, std::uint8_t team) override;
		bool FindPlayerWithRole(GameModes::PlayerModeFlags flag, Vector2f& pos) override;
		bool IsOvertime() const override;
		bool CanStartOvertime() const override;
		std::uint32_t GetOvertimeScoreCap() const override;
		void SetOvertimeScoreCap(std::uint32_t score) override;
		/** @brief Returns `true` if two players push each other when they touch, under the rules of the current game mode */
		bool CanPlayersPush(Actors::Player* a, Actors::Player* b);
		void KillPlayer(Actors::Player* player) override;
		std::int32_t GetPlayerGemCount(Actors::Player* player) override;
		void ClearPlayerGems(Actors::Player* player) override;
		void AddPlayerGems(Actors::Player* player, std::int32_t count) override;
		void SpawnGems(Vector2f pos, std::int32_t count, Actors::Player* owner) override;
		void SetPlayerOut(Actors::Player* player, bool out) override;

		/** @brief Returns the score of the team as the HUD shows it, on clients as last synchronized */
		std::uint32_t GetSyncedTeamScore(std::uint8_t team) const {
			return (team < _teamScores.size() ? _teamScores[team] : 0);
		}
		bool GetSyncedTeamExtra(std::uint8_t team, std::uint32_t& value) const override {
			if (team >= _teamExtras.size() || _teamExtras[team] < 0) {
				return false;
			}
			value = (std::uint32_t)_teamExtras[team];
			return true;
		}

		/** @brief Returns `true` if @p attacker may hurt @p victim under the rules of the current game mode */
		bool CanPlayerDamagePlayer(Actors::Player* victim, Actors::Player* attacker);
		/** @brief Returns the damage of one hit of @p amount under the rules of the current game mode */
		std::int32_t GetPlayerDamage(Actors::Player* victim, Actors::Player* attacker, std::int32_t amount);
		/** @brief Called when @p attacker hurt @p victim */
		void HandlePlayerHitByPlayer(Actors::Player* victim, Actors::Player* attacker);
		/** @brief Called before a pit nobody caused roasts the player, returns `true` if the game mode kept it alive */
		bool HandlePlayerHazardDeath(Actors::Player* player);
		/** @brief Returns the health of the current game mode, players start with it (if the server sets no other) and carrots stop at it */
		std::int32_t GetDefaultPlayerHealth() const;

		/** @brief Returns the number of laps required to finish a race (Race/TeamRace) */
		std::uint32_t GetTotalLaps() const;
		/** @brief Returns the current round state (synced to clients) */
		LevelState GetLevelState() const {
			return _levelState;
		}
		/** @brief Sets current game mode */
		bool SetGameMode(MpGameMode value);
		/** @brief Synchronizes current game mode with all peers without restarting round */
		bool SynchronizeGameMode();

		/** @brief Requests to change the local player's team (client) or applies it directly (host) */
		void RequestChangeTeam(std::uint8_t team);

		/** @brief Single row of the multiplayer scoreboard */
		struct PlayerScore {
			String Name;
			std::uint8_t Team;
			std::uint32_t Kills;
			std::uint32_t Deaths;
			std::uint32_t Points;
			std::uint32_t Extra;	// Laps (Race), treasure (Treasure Hunt) or captures (CTF), 0 otherwise
			std::int32_t PingMs;	// Round-trip time in ms, -1 if unknown (e.g., the local/host player)
			bool IsLocal;
		};

		/** @brief Returns the current scoreboard rows (built on the server and synced to clients) */
		const SmallVector<PlayerScore, 0>& GetScoreboard() const {
			return _scoreboard;
		}

		/** @brief What a client knows of a player of another machine besides its actor */
		struct PlayerName {
			String Name;
			std::uint32_t FurColor;
			std::uint32_t ClientID;	// See PeerDescriptor::ClientID, 0 for a player of the server
			std::uint32_t Kills;	// Synced separately with the scoreboard, once a second
			std::uint32_t Deaths;
			std::int32_t ModeLives;	// Synced separately (PlayerPropertyType::ModeState)
			std::uint8_t Flags;
			std::uint8_t Team;
			bool IsSpectating;		// Synced separately (PlayerPropertyType::Spectate), spectators are not drawn or followed
			std::uint8_t ModeFlags;	// Synced separately (PlayerPropertyType::ModeState), see GameModes::PlayerModeFlags
		};

		/** @brief Single row of the final round standings */
		struct RoundResult {
			String Name;
			std::uint32_t ActorID;		// Player index, used to highlight the local player on clients
			std::uint32_t Position;		// 1-based final position
			std::uint32_t Score;		// Kills, laps or treasure, depending on the game mode
			std::uint32_t Extra;		// Deaths, 0 in race modes
			float TimeSecs;				// Total race time of a player that finished a race, 0 otherwise
			bool Finished;				// Race modes: whether all required laps were completed before the round ended
			bool IsLocal;
			std::uint8_t Team;
		};

		/** @brief Returns the final round standings shown while the round is ending (empty in Cooperation) */
		const SmallVector<RoundResult, 0>& GetRoundResults() const {
			return _roundResults;
		}

		/** @brief Returns owner of the specified object or the player itself */
		static Actors::Multiplayer::MpPlayer* GetWeaponOwner(Actors::ActorBase* actor);

		// Server-only methods
		/** @brief Processes the specified server command */
		bool ProcessCommand(const Peer& peer, StringView line, AdminRights rights);
		bool KillPlayer(PeerDescriptor& peerDesc) override;
		bool MovePlayerToTeam(PeerDescriptor& peerDesc, std::uint8_t team) override;
		bool FocusSpectatorsOn(const PeerDescriptor* peerDesc) override;
		void SendAdminMessage(const Peer& peer, StringView adminName, StringView message) override;
		void ShowAnnouncement(StringView message, bool isAlert) override;
		void FillOverview(AdminOverview& overview) override;
		void FillPlayer(const PeerDescriptor& peerDesc, AdminPlayer& player) override;
		std::uint8_t GetTeamCountForAdmins() override;
		void FillRound(AdminRound& round) override;
		void UpdateRoundOptions(const RoundOptions& round) override;
		bool RestartRound(StringView levelName) override;
		bool StartNextRound() override;
		bool SkipCountdown() override;
		bool CancelPoll() override;
		bool PlayPlaylistEntry(std::uint32_t fileIndex) override;
		void OnConfigurationChanged() override;
#if defined(WITH_ADMIN_PANEL) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Returns `true` if the player can open the administration of the server */
		bool CanOpenAdministration() const;
		/** @brief Opens the administration of the server */
		void OpenAdministration();
#endif
		/** @brief On a client, tells the player that its rights as an admin changed, or why they didn't */
		void OnAdminStatusChanged(AdminLoginResult result);
		/** @brief Sends the message to the specified peer */
		void SendMessage(const Peer& peer, UI::MessageLevel level, StringView message);
		/** @brief Sends the message to the specified peer, which shows it in its own language */
		void SendMessage(const Peer& peer, UI::MessageLevel level, const ServerMessage& message);
		/** @brief Sends the message to all authenticated peers */
		void SendMessageToAll(StringView message, bool asChatFromServer = false);
		/**
		 * @brief Sends data of a level script (`jjSendPacket()`), `false` if there's nobody to send it to
		 *
		 * A client sends it to the server. The server sends it to the client @p toClientID, to all of them for 0, or to all
		 * but `-toClientID` for a negative one - see @ref PeerDescriptor::ClientID, 0 is the server.
		 */
		bool SendScriptPacket(std::int32_t toClientID, std::uint32_t toModuleID, ArrayView<const std::uint8_t> data);
		/** @brief Returns the number the server gave this client (see @ref PeerDescriptor::ClientID), 0 on the server or before it's known */
		std::uint32_t GetLocalClientID() const {
			return _localClientID;
		}
		/** @brief Returns the index the server gave the player of this client, @ref UINT8_MAX or more before it has one */
		std::uint32_t GetLocalPlayerIndex() const {
			return _lastSpawnedActorId;
		}
#if defined(WITH_ANGELSCRIPT)
		/**
		 * @brief Called when a player of this machine fired the bullets of a script, they're fired on the other machines too
		 *
		 * A client tells the server, which fires the bullets that hurt and tells the other clients. The server tells all
		 * clients of the bullets it fired itself. A behavior of an object that fires (@p fromBehavior) runs on every machine,
		 * a client then doesn't tell the server and the server doesn't tell the client of the player.
		 */
		void HandleScriptedFire(Actors::Player* player, const Scripting::ScriptedFire& fire, bool fromBehavior);
#endif
		/** @brief On a client, sets the number the server gave the level when it asked to load it */
		void SetLevelNumber(std::uint32_t value) {
			_levelNumber = value;
		}
		/** @brief On a client, returns the actor of a player of another machine by the index the server gave it, `nullptr` if it's not here */
		Actors::ActorBase* GetRemotePlayerActor(std::uint32_t playerIndex) const;
		/** @brief On a client, returns what is known of a player of another machine, `nullptr` if there's no such player */
		const PlayerName* GetRemotePlayerInfo(std::uint32_t playerIndex) const;
		/** @brief Returns whether the player carries a flag of another team in Capture The Flag */
		bool IsCarryingFlag(std::uint32_t playerIndex) const;
		/** @brief On the server, sends what a level script of an object played or burst to the clients near @p pos */
		void SendScriptEffect(Vector2f pos, ArrayView<const std::uint8_t> data, Actors::Player* player = nullptr);
		/** @brief On the server, credits a level script hurting the player to another one, `false` if it can't hurt the player */
		bool SetPlayerAttacker(Actors::Player* victim, Actors::Player* attacker);
		/** @brief Limits the view of one player only, as a level script does it, see @ref LimitCameraView() */
		void LimitCameraViewOfPlayer(Actors::Player* player, std::int32_t left, std::int32_t width);
		/** @brief On the server, shows the text to the player of a client only */
		void ShowAlertToPlayer(Actors::Player* player, StringView text);
		/** @brief On the server, queues a change a level script made to the player of a client, sent to it at the end of the frame */
		void QueueScriptPlayerChange(Actors::Player* player, ArrayView<const std::uint8_t> change);
		/** @brief On a client, returns the number the server gave an object that isn't a player, `false` if it's none of the server's */
		bool GetRemoteObjectId(Actors::ActorBase* actor, std::uint32_t& actorId) const;
		/** @brief On a client, tells the server what a bullet of a weapon of a level script hit, see @ref Scripting::LevelScriptLoader::ReportBulletHits() */
		void SendScriptedHit(std::uint16_t sequence, std::int8_t slot, std::uint32_t actorId);
		/** @brief On the server, tells the clients that a bullet of a weapon of a level script hit a player at @p pos, see @ref Scripting::LevelScriptLoader::OnBulletHitPlayer() */
		void SendPlayerStopScriptedBullet(std::int32_t ownerID, std::uint16_t sequence, std::int8_t slot, Vector2f pos);
		/** @brief Largest data a level script can send at once, see @ref SendScriptPacket() */
		static constexpr std::size_t MaxScriptPacketSize = 32768;
		/** @brief Shows the text as it is to all players, use the @ref ServerMessage overload for texts of the game */
		void ShowAlertToAllPlayers(StringView text);

		/** @brief Formats the message in the language of this client */
		static String FormatServerMessage(const ServerMessage& message);

		/** @brief Enables or disables spectate mode for the specified player (server-side) */
		void SetPlayerSpectateMode(Actors::Player* player, SpectateMode mode);
		/** @brief Client-side method to request spectate mode */
		void RequestSpectateMode(bool enable);
		/**
		 * @brief Asks to bring a local spectator back into the game as the character it played last
		 *
		 * Unlike @ref RequestSpectateMode(), only the given player rejoins, so it works for each player of a splitscreen
		 * session on its own. The server applies the same rules as for any other request to stop spectating.
		 */
		void RequestJoinFromSpectate(Actors::Player* player);
		/**
		 * @brief Returns `true` if the local spectator may fly the camera itself
		 *
		 * The server can disable the free camera, a spectator is then always locked onto somebody - unless there is
		 * nobody to watch.
		 */
		bool IsSpectateFreeCameraAllowed(const Actors::Player* player) const;
		/**
		 * @brief Returns `true` if the local spectator is locked onto the player an admin focused all spectators on
		 *
		 * Set by the `/focus` command of an admin. The admins themselves keep their own camera, and the lock only holds
		 * while the focused player can be watched.
		 */
		bool IsSpectateFocusLocking(const Actors::Player* player) const;
		/** @brief Returns `true` if the local player is currently spectating */
		bool IsSpectating();
		/** @brief Returns `true` if spectate mode is enabled by the server */
		bool IsSpectateAvailable() const;

		/** @brief Actor ID reported by @ref GetSpectateFollowActorId() when the spectator flies the camera itself */
		static constexpr std::uint32_t SpectateFreeCamera = UINT32_MAX;
		/** @brief Maximum length of the welcome message in bytes, clients refuse a longer one */
		static constexpr std::uint32_t MaxWelcomeMessageLength = 4096;

		/** @brief Returns the actor ID of the player the local spectator follows, or @ref SpectateFreeCamera */
		std::uint32_t GetSpectateFollowActorId() const {
			return _spectateFollowActorId;
		}
		/** @brief Returns the name of the player the local spectator follows, or an empty view when free-flying */
		StringView GetSpectateFollowPlayerName() const;
		/** @brief Returns the name of a player who can be followed, empty if it's not there */
		StringView GetSpectatablePlayerName(std::uint32_t actorId) const;
		/** @brief Returns the team of a player who can be followed */
		std::uint8_t GetSpectatablePlayerTeam(std::uint32_t actorId) const;
		/** @brief Tells whether a player who can be followed has a menu or the console open, and its roles in the game mode, see @ref GameModes::PlayerModeFlags */
		void GetSpectatablePlayerState(std::uint32_t actorId, bool& isBusy, std::uint8_t& modeFlags) const;
		/** @brief Returns the team of the player the local spectator follows, or 0 when free-flying */
		std::uint8_t GetSpectateFollowPlayerTeam() const;
		/**
		 * @brief Returns the position of the player the local spectator follows
		 *
		 * If that player is gone - disconnected, finished the race or turned spectator itself - the camera moves on
		 * to the next player instead of being left behind where they were, and only returns `false` (handing the
		 * camera back to the spectator) when nobody is left to watch.
		 */
		bool GetSpectateFollowPlayerPos(Vector2f& pos);
		/**
		 * @brief Moves the local spectator to the next/previous player to follow
		 *
		 * The free camera is one step of the cycle (right after the last player) if @p includeFreeCamera is set, so
		 * a single button can start following, step through everyone and drop back to flying the camera by hand.
		 *
		 * @param direction  @cpp 1 @ce for the next player, @cpp -1 @ce for the previous one
		 * @param includeFreeCamera  Whether the free camera is a step of the cycle
		 */
		void CycleSpectateFollow(std::int32_t direction, bool includeFreeCamera);
#if defined(WITH_ADMIN_PANEL) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Starts following a player, and spectating before that if it's needed, returns `false` if it's not possible */
		bool WatchPlayer(std::uint32_t actorId);
#endif
		/** @brief Returns the camera of an admin who spectates, or `nullptr` if nothing is shown */
		const SpectatorCamera* GetSpectatorCamera() const {
			return _spectatorCamera.get();
		}
		/** @brief Stops following and hands the camera back to the spectator */
		void StopSpectateFollow();
		/** @brief Shows the in-game lobby so the local player can (re)select a character, (re)joining the game on confirmation */
		void ShowCharacterSelectLobby();

		/** @brief Called when a peer disconnects from the server, see @ref INetworkHandler */
		bool OnPeerDisconnected(const Peer& peer, Reason reason);
		/** @brief Called when a packet is received, see @ref INetworkHandler */
		bool OnPacketReceived(const Peer& peer, std::uint8_t channelId, std::uint8_t packetType, ArrayView<const std::uint8_t> data);

		/** @brief Returns full path of the specified asset */
		static String GetAssetFullPath(AssetType type, StringView path, StaticArrayView<Uuid::Size, Uuid::Type> remoteServerId = {}, bool forWrite = false);
		/** @brief Returns the path of a file a level script needs as an asset, relative to the directory of the level */
		static String GetScriptAssetPath(StringView levelName, StringView fileName);
		/**
		 * @brief Returns full path of a file a level script needs, see @ref GetScriptAssetPath()
		 *
		 * The downloaded file first, then where the scripts of the level find it on this machine.
		 */
		static String GetScriptAssetFullPath(StringView levelName, StringView assetPath, StaticArrayView<Uuid::Size, Uuid::Type> remoteServerId,
			bool forWrite = false, bool downloadedOnly = false);
		/** @brief On a client, returns full path of a file the level script or a mutator names, as the server offered it, empty if it isn't found */
		String FindScriptAsset(StringView fileName, bool downloadedOnly = false, StringView mutatorName = {}) const;
		/** @brief On a client, returns the directory the level scripts of the server save their files to, empty on the server */
		String GetScriptStagingDirectory() const;

	protected:
		LevelLoadOptions GetLevelLoadOptions() const override;
		void AttachComponents(LevelDescriptor&& descriptor) override;
		/** @brief Loads the scripts of the level, a client the script the server offered */
		void LoadLevelScripts(StringView fullPath) override;
		/** @brief Adds mutators of the round, a client those the server runs, see @ref MutatorCatalog */
		void CollectMutators(SmallVectorImpl<Scripting::ScriptMutator>& mutators) override;
		std::unique_ptr<UI::HUD> CreateHUD() override;
		ViewportSetup GetViewportSetup(std::int32_t width, std::int32_t height) override;
		bool CanReleaseViewTransition() const override;
		bool IsCooperativeGame() const override;
		Vector2i CalculateMaxWorldViewSize() const override;
		void SpawnPlayers(const LevelInitialization& levelInit) override;
		std::shared_ptr<Actors::Player> CreateResumablePlayer(std::int32_t index) override;
		void PrepareNextLevelInitialization(LevelInitialization& levelInit) override;
		// Multiplayer sessions keep their own rollback, actors of remote peers cannot be resurrected locally
		bool CanUseLevelStateSnapshots() const override {
			return false;
		}
		bool IsCheatingAllowed(Actors::Player* player) override;
		/** @brief Returns `true` if the specified player has admin privileges, `nullptr` refers to the local console */
		bool IsPlayerAdmin(Actors::Player* player) const;

		void BeforeActorDestroyed(Actors::ActorBase* actor) override;
		void ProcessEvents(float timeMult) override;

		void PauseGame() override;
		void ResumeGame() override;
		void ShowConsole() override;
		void HideConsole() override;

		/** @brief Called when a player entered a transition to change the level */
		void HandlePlayerLevelChanging(Actors::Player* player, ExitType exitType);
		/** @brief Called when a player pushes a solid object */
		bool HandlePlayerPush(Actors::Player* player, float pushSpeedX);
		/** @brief Called when a player interacts with a spring */
		bool HandlePlayerSpring(Actors::Player* player, Vector2f pos, Vector2f force, bool keepSpeedX, bool keepSpeedY);
		/** @brief Called when a player is going to warp */
		void HandlePlayerBeforeWarp(Actors::Player* player, Vector2f pos, WarpFlags flags);
		/** @brief Called when a player changed modifier, to sync it to the owning client and its decoration to the other peers */
		void HandlePlayerSetModifier(Actors::Player* player, Actors::Player::Modifier modifier, const std::shared_ptr<Actors::ActorBase>& decor);
		/** @brief Called when fly-cheat behavior is enabled or disabled on a player, to sync it to the owning client */
		void HandlePlayerSetFlyCheat(Actors::Player* player, bool active);
		/** @brief Called when the server flipped the gravity of a player, to sync it to the owning client */
		void HandlePlayerSetGravityFlipped(Actors::Player* player, bool flipped);
		/** @brief Called when a player freezes */
		void HandlePlayerFreeze(Actors::Player* player, float timeLeft);
		/** @brief Called when the server moved a player to the position and holds it there for some time, to sync it to the owning client */
		void HandlePlayerHold(Actors::Player* player, Vector2f pos, float time);
		/** @brief Called when a player sets invulnerability */
		void HandlePlayerSetInvulnerability(Actors::Player* player, float timeLeft, Actors::Player::InvulnerableType type);
		/** @brief Called when a player sets score */
		void HandlePlayerSetScore(Actors::Player* player, std::int32_t value);
		/** @brief Called when a player sets health */
		void HandlePlayerSetHealth(Actors::Player* player, std::int32_t count);
		/** @brief Called when a player sets lives */
		void HandlePlayerSetLives(Actors::Player* player, std::int32_t count);
		/** @brief Called when a player takes a damage */
		void HandlePlayerTakeDamage(Actors::Player* player, std::int32_t amount, float pushForce);
		/** @brief Called when a player is bumped by another player to synchronize the resulting knockback, with no control for the specified time (in frames) */
		void HandlePlayerBumped(Actors::Player* player, float controlLossTime = 0.0f);
		/** @brief Returns `true` if players can stand on top of each other (per-level @ref ServerConfiguration::PlayerStacking) */
		bool IsPlayerStackingEnabled() const;
		/**
		 * @brief Returns `true` if the minimap is available to players (per-level @ref ServerConfiguration::AllowMinimap)
		 *
		 * Meaningful only on the server, a client learns the outcome from whether the track is synchronized to it.
		 */
		bool IsMinimapAllowed() const;
		/** @brief Returns `true` if players may be shown more of the level (per-level @ref ServerConfiguration::AllowExtendedView) */
		bool IsExtendedViewAllowed() const;
		/**
		 * @brief Returns the largest view the world may be shown at to any player of the level
		 *
		 * The default view, or up to @ref Rendering::UpscaleRenderPass::ExtendedViewWidth x
		 * @ref Rendering::UpscaleRenderPass::ExtendedViewHeight if @ref ServerConfiguration::AllowExtendedView, and the
		 * level script doesn't limit it. Whether a client can show it doesn't matter, the server sizes what it sends by it.
		 */
		Vector2i GetWorldViewBound() const;
		/** @brief Returns the player actor the given player is standing/landing on (one-way platform check), or `nullptr` */
		Actors::ActorBase* FindPlayerToStandOn(Actors::Player* player, float timeMult) override;
		/** @brief Called when a player requests to synchronize weapon ammo */
		void HandlePlayerRefreshAmmo(Actors::Player* player, WeaponType weaponType);
		/** @brief Called when a player requests to synchronize weapon upgrades */
		void HandlePlayerRefreshWeaponUpgrades(Actors::Player* player, WeaponType weaponType);
		/** @brief Called when a player requests to morph to another type */
		void HandlePlayerMorphTo(Actors::Player* player, PlayerType type);
		/** @brief Called when a player changed duration of dizziness */
		void HandlePlayerSetDizzy(Actors::Player* player, float timeLeft);
		/** @brief Called when another player starts/stops standing on a player, to sync its cosmetic lift animation */
		void HandlePlayerSetBeingStoodOn(Actors::Player* player, bool beingStoodOn);
		/** @brief Called when a player sets a shield */
		void HandlePlayerSetShield(Actors::Player* player, ShieldType shieldType, float timeLeft);
		/** @brief Called when sugar rush starts or ends on a player, to sync it to the owning client and the other peers */
		void HandlePlayerSetSugarRush(Actors::Player* player, float timeLeft);
		/**
		 * @brief Sends an ambient light intensity to the client owning @p player
		 *
		 * @param applyNow		Apply the value to the player's view right away
		 * @param asCheckpoint	Remember the value as the one to restore when respawning at the checkpoint
		 *
		 * Does nothing for a player that isn't owned by a remote peer.
		 */
		void HandlePlayerSetAmbientLight(Actors::Player* player, float value, bool applyNow, bool asCheckpoint);
		/**
		 * @brief Pushes the complete weapon inventory of a player to the owning client
		 *
		 * Ammo and upgrades are otherwise only sent when they change, so a client that just (re)spawned with restored
		 * progression has no way to verify it holds the same values as the server. Called after such a spawn.
		 */
		void SyncPlayerInventoryToPeer(Actors::Player* player);
		/** @brief Called when a player emits a weapon flare */
		void HandlePlayerEmitWeaponFlare(Actors::Player* player);
		/** @brief Called when a player changes their current weapon */
		void HandlePlayerWeaponChanged(Actors::Player* player, Actors::Player::SetCurrentWeaponReason reason);

	private:
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Doxygen 1.12.0 outputs also private structs/unions even if it shouldn't
		struct RemotingActorInfo {
			std::uint32_t ActorID;
			bool IsMirrored;			// Whether clients recreate the actor from the event map instead (see ActorShouldBeMirrored())
		};

		// Server: what a peer knows about a remoted actor or a player, see SendActorUpdates()
		struct ReplicatedActorState {
			bool IsKnown = true;		// Creation of an actor far from the peer is deferred until it gets close
			bool IsRelevant = true;		// Otherwise the peer's copy is hidden and parked out of the level
			bool HasState = false;		// Whether the values below were sent, otherwise everything is
			std::uint8_t LastFlags = 0;
			std::int32_t LastPosX = 0;
			std::int32_t LastPosY = 0;
			std::uint32_t LastAnimation = 0;
			std::uint16_t LastRotation = 0;
			std::uint16_t LastScaleX = 0;
			std::uint16_t LastScaleY = 0;
			std::uint8_t LastRendererType = 0;
			std::uint8_t LastAlpha = 0;
			std::uint8_t LastAnimStarts = 0;
			bool LastIsTransition = false;
			bool DrawsSent = false;		// What the scripts drew for the actor, see SendActorUpdates()
			std::uint32_t LastAnimFrame = 0;	// Of a paused animation, a running one goes on by itself
			std::uint32_t LastAnimDuration = 0;
			std::uint32_t LastDrawsHash = 0;
			std::uint32_t LastLightsHash = 0;
		};

		struct PeerReplication {
			HashMap<std::uint32_t, ReplicatedActorState> Actors;
			std::uint32_t LastUpdated = 0;	// Value of _lastUpdated the peer was last sent, a peer that's gone is dropped
			std::uint32_t LastResync = 0;	// Value of _lastUpdated when the peer was last sent a full update
		};

		struct ReplicationPeer {
			Peer RemotePeer;
			Actors::Multiplayer::MpPlayer* Player;	// Its position is the center of what's relevant to the peer
			bool IsSpectating;
		};

		// Server + Client: local actor showing a GameModeObject, see UpdateGameModeObjectVisuals()
		struct GameModeObjectVisual {
			std::uint32_t Id;
			GameModes::GameModeObjectType Type;
			std::shared_ptr<Actors::ActorBase> Actor;
		};

		struct PlayerPositionInRound {
			std::uint32_t ActorID;
			std::uint32_t PositionInRound;
			std::uint32_t PointsInRound;
		};

		enum class CtfFlagState : std::uint8_t {
			AtBase,		// Resting on its home base
			Carried		// Being carried by an enemy player (CarrierPlayerIndex)
		};

		struct CtfFlag {
			std::uint8_t Team;
			std::uint8_t CarrierTeam;	// Valid when State == Carried
			Vector2f BasePos;
			Vector2f TouchPos;		// Where the base is now, a script can move it
			CtfFlagState State;
			std::uint32_t CarrierPlayerIndex;
			bool IsReplaced;		// A script made something else of the base, no flag can be taken or captured there
			bool HasLeftBase;		// The carrier was out of its own base since it took the flag, both can be at one place
			std::shared_ptr<Actors::ActorBase> Actor;		// Server: local visual flag actor (host view; not remoted)
			std::shared_ptr<Actors::ActorBase> BaseActor;	// Server: local visual base structure (host view; not remoted)
		};

		// Client: per-team flag info mirrored from the server. The flag/base are rendered as client-local actors
		// (not remoted) driven by this state, so they don't depend on actor remoting/id reuse.
		struct CtfClientFlag {
			std::uint8_t State;
			Vector2f BasePos;
			std::uint32_t CarrierActorId;	// Valid when State == Carried (player index = remote actor id)
			std::shared_ptr<Actors::ActorBase> FlagActor;	// Client-local visual flag
			std::shared_ptr<Actors::ActorBase> BaseActor;	// Client-local visual base
		};

		struct PendingSfx {
			Actors::ActorBase* Actor;
			String Identifier;
			std::uint16_t Gain;
			std::uint16_t Pitch;
			SfxFlags Flags;

			PendingSfx(Actors::ActorBase* actor, String identifier, std::uint16_t gain, std::uint16_t pitch, SfxFlags flags)
				: Actor(actor), Identifier(Death::move(identifier)), Gain(gain), Pitch(pitch), Flags(flags) {}
		};

#if defined(WITH_AUDIO)
		// Client: a sound the server played with SfxFlags::Exclusive, at most one per actor and identifier. Kept so
		// the next one can replace it and the server can stop it, and moved with its actor while it plays. Held
		// here rather than by the actor, because the owner's own player receives some of these too (weapons).
		struct TrackedSfx {
			std::uint32_t ActorId;
			String Identifier;
			std::shared_ptr<AudioBufferPlayer> Player;
		};
#endif

		struct RequiredAsset {
			AssetType Type;
			std::uint32_t Crc32;
			String Path;
			String FullPath;
			std::int64_t Size;

			RequiredAsset(AssetType type, StringView path, StringView fullPath, std::int64_t size, std::uint32_t crc32)
				: Type(type), Crc32(crc32), FullPath(fullPath), Path(path), Size(size) {}
		};

		enum class VoteType : std::uint8_t {
			None,
			Restart,
			ResetPoints,
			Skip,
			Kick
		};
#endif

		//static constexpr float UpdatesPerSecond = 16.0f; // ~62 ms interval
		static constexpr float UpdatesPerSecond = 30.0f; // ~33 ms interval
		static constexpr std::int64_t ServerDelay = 64;
		static constexpr float EndingDuration = 10 * FrameTimer::FramesPerSecond;
		// Competitive rounds end with a standings board on screen, which needs longer than a plain "Winner is ..." alert
		static constexpr float EndingDurationWithResults = 15 * FrameTimer::FramesPerSecond;
		static constexpr std::uint32_t MaxRoundResults = 10;
		// Race positions are based on the distance travelled along the track, which changes continuously, so they
		// are recalculated several times per second (the projection itself is cheap)
		static constexpr float RecalcPositionInRoundInterval = FrameTimer::FramesPerSecond / 4.0f;
		static constexpr float TeamSwitchCooldownFrames = 5.0f * FrameTimer::FramesPerSecond;
		static constexpr float CtfTouchRadius = 40.0f;	// Pixel radius for picking up / capturing flags
		// A connected peer that doesn't authenticate in this time is kicked - a genuine client does it right away
		static constexpr std::int32_t AuthTimeoutSecs = 20;
		// Set in the flags of PlayerPropertyType::OverrideCameraView when they carry the modes of the axes and whether it's
		// instant, a server of 3.9.0 sent only whether the position is the top left corner of the view
		static constexpr std::uint8_t OverrideCameraViewModes = 0x40;

		// Anti-cheat escalation, see AntiCheatState - a violation adds 0.5-4 points to the suspicion, which decays by
		// PeerDescriptor::SuspicionDecayPerSec, so an honest player's occasional desync never comes close to the thresholds
		static constexpr float AntiCheatNotifyThreshold = 5.0f;		// Server console and admins are notified
		static constexpr float AntiCheatKickThreshold = 12.0f;		// The player is kicked, if the evidence is also sustained:
		static constexpr std::uint32_t AntiCheatKickMinViolations = 5;	// - at least this many violations in the incident
		static constexpr std::uint64_t AntiCheatKickMinIncidentMs = 10000;	// - spread over at least this time
		static constexpr std::uint64_t AntiCheatNotifyIntervalMs = 30000;
		static constexpr std::uint64_t AntiCheatMoveViolationIntervalMs = 500;	// Rejected moves are counted at most this often
		static constexpr std::uint64_t AntiCheatSpawnGraceMs = 3000;	// How long updates from before a spawn can be coming
		static constexpr float AntiCheatSpawnDistance = 400.0f;		// How far from the spawn point an update isn't one of them
		static constexpr float AntiCheatSpawnReturnDistance = 128.0f;	// How far from the spawn point a player can start if one of them was accepted
		static constexpr std::uint64_t AntiCheatSuspendTimeoutMs = 5000;	// How long a client has to acknowledge a warp or respawn
		static constexpr std::uint64_t AntiCheatFrozenGraceMs = 700;	// How long it can take the client to freeze, in addition to the latency
		static constexpr std::uint32_t AntiCheatKeylessRunMs = 4000;	// How long a player has to run without keys to be logged
		static constexpr std::uint64_t AntiCheatGapMs = 700;			// Pause between updates that may be a lag switch
		static constexpr std::uint64_t AntiCheatGapEvaluateMs = 200;	// How long updates from the pause can be coming after it
		static constexpr std::uint64_t AntiCheatKeysInGapMs = 300;		// How far from both ends of the pause keys have to arrive
		static constexpr float AntiCheatGapMinDistance = 240.0f;		// How far a player has to move in the pause
		static constexpr std::uint32_t AntiCheatGapMaxRttMs = 200;		// Pauses are expected on a slower connection
		static constexpr std::uint64_t AntiCheatGapWindowMs = 60000;	// Pauses are reported if there is
		static constexpr std::uint32_t AntiCheatGapNotifyCount = 4;		// - this many of them in the time above
		static constexpr float AntiCheatWarpOriginDistance = 640.0f;	// How far from a warp a client could be in its last update
		static constexpr float AntiCheatWarpTargetDistance = 96.0f;	// How far from a warp target a client may already be
		static constexpr float AntiCheatStrictWarpDistance = 960.0f;	// Most of the way since the last update added to these in the strict level
		static constexpr std::uint64_t AntiCheatReviewMs = 1500;		// How long a script of the server has to make the same move as the client
		static constexpr float AntiCheatReviewDistance = 256.0f;		// How far from each other both moves can end
		static constexpr std::size_t AntiCheatMaxUnexplainedMoves = 4;
		static constexpr std::uint64_t AntiCheatCallbackMs = 5000;		// How long after a callback event its function can move the player
		static constexpr float AntiCheatCallbackDistance = 64.0f;		// How far from a callback event a player can touch it
		static constexpr std::uint64_t AntiCheatCarriedMs = 2000;		// How long after a player left an object it could have been moved by it
		static constexpr std::uint64_t AntiCheatScriptJumpWindowMs = 10000;	// A script that can move players anywhere isn't an explanation in the strict level
		static constexpr std::int32_t ScriptInputsTicks = 70;			// Changes of keys are repeated for this long, updates can get lost
		static constexpr std::size_t ScriptInputsCount = 12;
		static constexpr std::uint64_t AntiCheatSandboxMissMs = 30000;	// If the sandbox can't explain more moves of a player in this time,
		static constexpr std::uint32_t AntiCheatSandboxMissCount = 2;	// - and it's the same for the others, it's most likely wrong
		static constexpr float AntiCheatScriptMoveWeight = 1.0f;		// Weight of a move the script can do, but the sandbox says it didn't
		static constexpr std::uint32_t AntiCheatScriptJumpCount = 5;	// - if there are this many too long moves in the time above
		static constexpr std::uint64_t AntiCheatClockWindowMs = 10000;
		static constexpr std::int64_t AntiCheatClockDriftToleranceMs = 1000;	// Per window, i.e. a client clock 10% faster
		// Timestamps of a client above this are refused, UINT64_MAX marks a player waiting for an acknowledgement of a warp
		static constexpr std::uint64_t MaxClientTime = INT64_MAX;
		// Most actors read from one update
		static constexpr std::uint32_t MaxUpdatedActorCount = 65536;
		// An honest client can never gain more than the lowest latency it had in a window, so this can't be caused by any connection
		static constexpr std::int64_t AntiCheatClockMaxGainMs = 3000;
		static constexpr std::uint64_t AntiCheatClockBaseMs = 300000;	// How long the gain is summed up, both clocks may slowly diverge

		// Half extents of the box around a peer's player that is relevant to it, well over the default view (720x405)
		// to cover latency and the camera look-ahead, and left only through the larger one, so nothing flickers on the edge;
		// grown with the view, see GetWorldViewBound()
		static constexpr float RelevanceEnterHalfWidth = 720.0f;
		static constexpr float RelevanceEnterHalfHeight = 480.0f;
		static constexpr float RelevanceLeaveHalfWidth = 880.0f;
		static constexpr float RelevanceLeaveHalfHeight = 600.0f;
		// A player out of the box that the peer still needs to see (minimap, flag carrier) is updated less often
		static constexpr std::uint32_t FarPlayerUpdateInterval = 8;
		// Where a peer's copy of an actor out of its box is moved, so it can't be seen, collided with or stood on
		static constexpr float ParkedActorPos = -1000000.0f;

		NetworkManager* _networkManager;
		std::unique_ptr<GameModes::IGameMode> _gameMode;
		float _updateTimeLeft;
		float _gameTimeLeft;
		LevelState _levelState;
		bool _isServer;
		bool _isLocalSession;	// Local splitscreen session - there are no peers, so no packets are ever built
		Vector2i _appliedWorldViewBound;	// GetWorldViewBound() the viewports were laid out for, see OnEndFrame()
		Vector2f _relevanceScale;			// GetWorldViewBound() over the default view, updated once per frame (IsWithinRelevance())
		bool _forceResyncPending;
		bool _enableSpawning;
		bool _enqueuedPlaylistChange; // Server: apply the next playlist entry once the end-of-level transition finishes
		HashMap<std::uint32_t, std::shared_ptr<Actors::ActorBase>> _remoteActors; // Client: Actor ID -> Remote Actor created by server
		// Client: the last update of an actor that came before the actor was made on the main thread (guarded by _lock)
		struct PendingActorUpdate {
			std::uint32_t Update;
			std::uint8_t Flags;
			bool HasPosition;
			bool HasAnimation;
			bool HasLightSwarm;		// See RemoteActor::SyncLightsWithServer()
			Vector2f Pos;
			std::int64_t SentTime;	// When the position was sent, see StateInterpolationBuffer::Now()
			Actors::Multiplayer::RemotedAnimation Animation;
			SmallVector<LightEmitter, 0> Lights;	// Only of an actor that isn't made yet
		};
		HashMap<std::uint32_t, PendingActorUpdate> _pendingActorUpdates;
		// Client: what the server sent while the player spectates, it waits until the positions of players, which are older, catch up
		struct DelayedPacket {
			Peer Sender;
			std::int64_t DueTime;
			std::int64_t SentTime;	// Only of UpdateAllActors
			Array<std::uint8_t> Data;
			std::uint8_t Type;
			bool IsDelayed;		// Otherwise it only waits for those before it
		};
		SmallVector<DelayedPacket, 0> _delayedPackets;
		// Client: remote actors that appear or disappear while the player spectates, once their positions are shown too
		struct DelayedActor {
			std::int64_t DueTime;
			std::shared_ptr<Actors::ActorBase> Actor;
			bool IsDestroyed;
		};
		SmallVector<DelayedActor, 0> _delayedActors;
		Threading::Spinlock _delayedPacketsLock;
		bool _isHandlingDelayedPacket;		// Guarded by the lock too
		std::atomic<bool> _delaysPackets;	// Set by the main thread, read by the network thread
		HashMap<Actors::ActorBase*, RemotingActorInfo> _remotingActors; // Server: Local Actor created by server -> Info
		HashMap<Peer, PeerReplication> _peerReplication;	// Server: per-peer relevance and the state last sent (main thread only)
		SmallVector<Peer, 0> _forceResyncPeers;			// Server: peers that requested a full update
		HashMap<std::uint32_t, PlayerName> _playerNames; // Client: Actor ID -> Player name (and flags)
		// Server: bullets of a script each client may still fire, refilled over time (see HandleClientPacketPlayerScriptedFire())
		struct ScriptedFireBudget {
			float Tokens;
			float LastFrame;
		};
		HashMap<std::uint32_t, ScriptedFireBudget> _scriptedFireBudgets;
		SmallVector<Pair<Peer, Array<std::uint8_t>>, 0> _pendingScriptPackets;	// Server: answers of the script to clients that still load the level
		// Server: changes the level scripts made to the players of clients in this frame, by player index (see QueueScriptPlayerChange())
		struct ScriptPlayerChangeData {
			std::uint8_t Size;
			std::uint8_t Bytes[16];
		};
		struct PendingScriptPlayerChanges {
			SmallVector<ScriptPlayerChangeData, 0> Changes;
			// Updates of the client are parked until it acknowledges the move as a warp
			bool MovesPlayer;
		};
		HashMap<std::uint32_t, PendingScriptPlayerChanges> _pendingScriptPlayerChanges;
		// Server: tiles with a callback event whose function influences the movement, see GetScriptPlayerMoves()
		struct ScriptCallbackTile {
			Vector2i Pos;
			std::int32_t CallbackId;
		};
		SmallVector<ScriptCallbackTile, 0> _scriptCallbackTiles;
		// Server: what the anti-cheat knows about the level script, `nullptr` if it has no influence on the movement
		const Scripting::PlayerMoves* _scriptPlayerMoves = nullptr;
		std::uint32_t _scriptPlayerMovesRevision = 0;
		// Server: clients that made a move the script can do, but the sandbox says it didn't, see ReviewUnexplainedMoves()
		struct ScriptSandboxMiss {
			std::uint32_t ClientID;
			std::uint32_t Count;
			std::uint64_t LastMs;
		};
		SmallVector<ScriptSandboxMiss, 0> _scriptSandboxMisses;
		bool _isScriptSandboxTrusted = true;
		SmallVector<PlayerPositionInRound, 0> _positionsInRound; // Client: Actor ID -> Position In Round
		SmallVector<std::uint32_t, 0> _teamScores;	// Server: computed each check; Client: mirrored for the HUD (index = team id)
		SmallVector<std::int32_t, 0> _teamExtras;	// Server + Client: second number of each team the HUD shows, -1 for none
		SmallVector<CtfFlag, 0> _ctfFlags;			// Server: one flag per team in Capture The Flag
		std::uint32_t _ctfCaptures[MaxTeamCount];	// Server: per-team capture count (used as the team score in CTF)
		std::uint32_t _scriptModeChanges = 0;	// Server: how many times scripts changed the game mode in this level
		bool _scoreCheckPending = false;		// Server: a script changed a score, see ProcessScriptCommand()
		std::int64_t _teamScoreChanges[MaxTeamCount];	// Server: what scripts added to the scores of the teams in this round
		std::uint32_t _teamKills[MaxTeamCount];		// Server: per-team kill count credited at kill time (team score in TeamBattle; independent of current membership so switching teams can't transfer a score)
		SmallVector<CtfClientFlag, 0> _ctfFlagStates; // Server + Client: per-team flag info for the HUD and carried-flag attachment
		SmallVector<GameModes::GameModeObject, 0> _gameModeObjects;		// Server: owned by the game mode; Client: mirrored
		SmallVector<GameModeObjectVisual, 0> _gameModeObjectVisuals;	// Server + Client: local actors showing _gameModeObjects
		// Server: trigger zones of the bottom row of the level with special meaning, see ResolveSpecialTriggers()
		SmallVector<std::uint8_t, 0> _clientOffTriggers;
		std::uint32_t _lastGameModeObjectId;
		std::uint32_t _overtimeScoreCap;			// Server + Client: score that wins the overtime, 0 if not capped
		std::uint32_t _localClientID;				// Client: number the server gave it, see GetLocalClientID()
		std::uint32_t _levelNumber;					// Number the server gave this level, a client that is ready says for which one
		String _levelMusicPath;						// Server: music the clients play by themselves, see SynchronizePeers()
		std::int16_t _teamTriggerId;				// -1 if none
		std::int16_t _serverTriggerId;				// -1 if none
		bool _teamTriggerOnForBlue;
		bool _specialTriggersResolved;
		bool _killingPlayer;						// Server: KillPlayer() is running, it's not a hazard
		bool _silentKill;							// Server: the death isn't counted (a team change, a kill by an admin, a capture)
		bool _modeOvertime;							// Server + Client: the round of a custom mode is in overtime
		SmallVector<PlayerScore, 0> _scoreboard;	// Server: built periodically; Client: mirrored for the scoreboard
		float _scoreboardSyncTime;					// Server: countdown until the next scoreboard broadcast
		SmallVector<RoundResult, 0> _roundResults;	// Server: built when the round ends; Client: mirrored for the HUD
		std::int32_t _activeBossHealth;				// Server: last broadcasted boss health (-1 forces a rebroadcast); Client: health synced from the server
		std::int32_t _activeBossMaxHealth;			// Server: last broadcasted boss max health; Client: max health synced from the server (0 = no active boss)
		SmallVector<MultiplayerSpawnPoint, 0> _multiplayerSpawnPoints;
		SmallVector<Vector2i, 0> _raceCheckpoints;					// Unordered, used for race position ranking
		SmallVector<RaceCheckpoint, 0> _orderedRaceCheckpoints;		// Ordered polyline for the minimap, and for the race ranking (server-built, synced to clients)
		SmallVector<Vector2i, 0> _raceStartMarkers;					// Warp "Set Lap" tiles shown as start/finish on the minimap (synced to clients)
		Vector2i _minimapBoundsMin;									// Minimap extent in tiles (covers the whole area players can reach; synced to clients)
		Vector2i _minimapBoundsMax;
		bool _raceCheckpointsOrdered;								// Whether _orderedRaceCheckpoints come from authored waypoints (trusted for progress-based ranking)
		bool _trackCheckpointsBuilt;								// Whether BuildTrackCheckpoints() ran for the current level and game mode
		SmallVector<PendingSfx, 0> _pendingSfx;
#if defined(WITH_AUDIO)
		SmallVector<TrackedSfx, 0> _trackedSfx;
#endif
		std::uint32_t _lastSpawnedActorId;	// Server: last assigned actor/player ID, Client: ID assigned by server
		std::uint32_t _spectateFollowActorId;	// Local only: actor ID the local spectator follows, or SpectateFreeCamera
#if defined(WITH_ADMIN_PANEL)
		std::uint32_t _spectateWantedActorId;	// Local only: actor ID to follow once the player spectates, see WatchPlayer()
#endif
		std::unique_ptr<SpectatorCamera> _spectatorCamera;
		std::uint32_t _spectateFocusActorId;	// Actor ID an admin locked all spectators onto (see /focus), or SpectateFreeCamera
		std::int32_t _waitingForPlayerCount;	// Client: number of players needed to start the game
		std::uint32_t _lastUpdated; // Server/Client: last update from the server
		Actors::Multiplayer::RemoteClock _serverClock;	// Client: used only by the network thread
		std::uint32_t _lastSpectatedUpdate;	// Client: last update whose positions of players were taken, used only by the network thread
		std::uint32_t _lastObjectDrawsUpdate;	// Client: newest update of the script draws, older ones are dropped
		std::uint64_t _lastSentPressedActions; // Client: input state last sent in PlayerKeyPress
		// Client: last changes of keys with the tick of the level script they were seen in, see WriteScriptInputs()
		SmallVector<std::pair<std::int32_t, std::uint32_t>, 0> _scriptKeyChanges;
		// Client: changes of triggers from the server that wait for a tick of the level script, see ApplyServerTriggers()
		SmallVector<std::pair<std::uint8_t, bool>, 0> _serverTriggers;
		std::int32_t _serverTriggersTick;
		std::uint32_t _serverTriggersInTick;
		Threading::Spinlock _lock;
		bool _suppressRemoting; // Server: if true, actor will not be automatically remoted to other players
		std::shared_ptr<std::atomic<bool>> _ignorePackets;	// Also read by the network thread, and by the threads that stream assets, which can outlive the level
		bool _controllableExternal;
		bool _autoWeightTreasure;
		std::uint32_t _autoTreasureTarget;					// The target counted from the gems of the level if _autoWeightTreasure is set
		VoteType _activePoll;
		float _activePollTimeLeft;
		float _recalcPositionInRoundTime;
		float _overtimeTimeLeft;
		bool _overtimeStarted;
		std::uint32_t _raceFinishedCount;	// Server: number of players that completed all laps in the current round
		float _roundStartedFrames;			// Server: _elapsedFrames when the round switched to LevelState::Running
		std::int32_t _limitCameraLeft;
		std::int32_t _limitCameraWidth;
		Vector2f _lastCheckpointPos;
		float _lastCheckpointLight;
		std::int32_t _totalTreasureCount;

		SmallVector<RequiredAsset, 0> _requiredAssets;

#if defined(DEATH_DEBUG)
		// Server: compressed updates sent to all peers in a second on average, in bytes
		float _debugUpdateBytesPerSec;
#endif

		std::unique_ptr<UI::Multiplayer::MpInGameCanvasLayer> _inGameCanvasLayer;
		std::unique_ptr<UI::Multiplayer::MpInGameLobby> _inGameLobby;
		bool _changingCharacterInLobby; // Client: lobby was opened to re-pick a character mid-game (not initial join)

		void InitializeRequiredAssets();
		void SynchronizePeers(float timeMult);
		/** @brief Sends each synchronized peer the updates of the players and actors that are relevant to it */
		void SendActorUpdates(float timeMult);
		/** @brief Tells the clients in which sprite mode the level script draws the players, if it changed */
		void SyncPlayerSpriteModes();
		/** @brief Collects the remote peers that receive actor updates */
		void CollectReplicationPeers(SmallVectorImpl<ReplicationPeer>& peers);
		/** @brief Returns `true` if @p pos is close enough to the player of @p peerDesc */
		bool IsRelevantToPeer(const PeerDescriptor& peerDesc, Vector2f pos) const;
		bool IsWithinRelevance(Vector2f center, Vector2f pos, bool wasRelevant) const;
		/** @brief Returns `true` if a non-player actor at @p pos should exist and be updated on the peer */
		// Collects where players of the game are, spectators can cut to any of them
		void CollectPlayerPositions(SmallVectorImpl<Vector2f>& positions) const;
		bool IsActorRelevantToPeer(const ReplicationPeer& rp, Vector2f pos, bool wasRelevant, ArrayView<const Vector2f> playerPositions) const;
		/** @brief Returns `false` if creation of the actor is deferred for the peer, so it doesn't exist there */
		bool IsActorKnownByPeer(const Peer& peer, std::uint32_t actorId) const;
		/** @brief Makes the actor exist and be visible on every peer, even those it isn't relevant to */
		void RevealActorToAllPeers(Actors::ActorBase* actor, std::uint32_t actorId);
		/** @brief Forgets what peers were sent about an actor, called when it's destroyed on them, so its ID can be reused */
		void ForgetReplicatedActor(std::uint32_t actorId);
		std::uint32_t FindFreeActorId();
		std::uint8_t FindFreePlayerId();
		std::int32_t GetNonSpectatePlayerCount();
		bool IsLocalPlayer(Actors::ActorBase* actor);
		/** @brief Returns the edges of the range a limit of the view leaves, see @ref LimitCameraView() */
		void GetLimitedViewRange(std::int32_t limitLeft, std::int32_t limitWidth, float& left, float& right) const;
		/** @brief Returns the position, or the one of a living player if it's out of the limited view all share in cooperation, the limit ends if nobody is there */
		Vector2f KeepInLimitedView(Vector2f pos);
		/** @brief Takes back a limit of the view only this player has, the one all share in cooperation stays */
		void RestoreCameraLimit(Actors::Player* player);
		/** @brief Tells a client how the view of its player is limited */
		void SendCameraLimit(PeerDescriptor& peerDesc, Vector2f playerPos, std::int32_t left, std::int32_t width);
		/** @brief Whether the players keep their weapons, score and lives in the next level, only the ones in cooperation do */
		bool KeepsProgression() const;
		/** @brief Forgets what the player carries for its team, other modes keep something else there */
		void ClearCarried(PeerDescriptor& peerDesc);
		/** @brief Returns the welcome message, shortened to what the clients accept */
		StringView GetWelcomeMessageForClients() const;
		/** @brief Collects the actor IDs of the players the local spectator can follow, in a stable (ascending) order */
		void CollectSpectateFollowCandidates(SmallVector<std::uint32_t, 0>& candidates) const;
		/** @brief Returns the position of the specified player, or `false` if it isn't there to be followed */
		bool TryGetSpectatablePlayerPos(std::uint32_t actorId, Vector2f& pos) const;
		/** @brief Broadcasts the spectate state of the specified player to every synchronized peer but its owner */
		void BroadcastPlayerSpectateState(const Actors::Multiplayer::MpPlayer* player);
		/** @brief Returns `true` if a player can be spawned right now (spawning enabled, no boss fight, joining allowed) */
		bool CanSpawnPlayers() const;
		/** @brief Returns `true` if the level has a script the client of the peer doesn't run, the player only spectates then */
		bool IsScriptMissingFor(const PeerDescriptor& peerDesc) const;
		/**
		 * @brief Returns `true` if the player can leave spectate mode right now
		 *
		 * A spectate mode forced by the server lasts only as long as its reason - a race the player already finished,
		 * or a moment nobody can join in. If the player can't leave it, @p peer is told why.
		 */
		bool CanLeaveSpectateMode(const Peer& peer, const PeerDescriptor& peerDesc);
		/** @brief Returns `true` while a round of any mode but Cooperation is running, when a free heal or respawn would matter */
		bool IsCompetitiveRoundRunning() const;
		/** @brief Starts the time in which the player can't ask for another respawn */
		void StartRespawnCooldown(PeerDescriptor& peerDesc) const;
		/** @brief Gives a player that is back in the same round the health it left with, if it was lower */
		void ApplyCarriedHealth(Actors::Multiplayer::MpPlayer* player);
		/** @brief Counts down the cooldowns of the peer, called every frame */
		void UpdatePeerCooldowns(PeerDescriptor& peerDesc, float timeMult);
		/** @brief Tells the others that the peer connected and lets it validate its assets, if it wasn't done yet */
		void BeginPeerJoin(const Peer& peer, PeerDescriptor& peerDesc);
		/** @brief Takes the player of a disconnected peer out of the game */
		void RemovePeer(const Peer& peer, const std::shared_ptr<PeerDescriptor>& peerDesc, Reason reason, bool wasAuthenticated);
		/** @brief Drops all treasure the player collected in Treasure Hunt modes */
		void DropAllTreasure(PeerDescriptor& peerDesc, Vector2f pos);
		/** @brief Moves an idle remote player to spectate mode and tells them how to rejoin, see @ref ServerConfiguration::IdleSpectateTimeSecs */
		void MoveIdlePlayerToSpectate(const Peer& peer);
		// Those with the right to spectate can always look around, also if others can't
		bool HasAdminFreeCamera(const PeerDescriptor& peerDesc) const;
#if defined(WITH_ADMIN_PANEL)
		// Follows the player chosen by WatchPlayer() once the local player spectates
		void UpdateWantedSpectate();
#endif
		/** @brief Locks the camera of all spectators onto a player, or releases it with @ref SpectateFreeCamera, and tells the clients */
		void SetSpectateFocus(std::uint32_t actorId);
		/** @brief Handles the `/focus` command of an admin */
		void ProcessSpectateFocusCommand(const Peer& peer, StringView arg);
		// `/admin list` and `/admin group ...` on the server
		void ProcessAdminCommand(const Peer& peer, StringView args);
		void ProcessMutatorsCommand(const Peer& peer, StringView args);
		// Handles /playlist list, /playlist save and /playlist load, the rest of the command is up to the caller
		void ProcessPlaylistCommand(const Peer& peer, StringView args);
		// `/admin` and `/admin logout` on a client, returns `false` if the command belongs to the server
		bool ProcessLocalAdminCommand(StringView args);
		// If the player is back before its lost connection timed out, it takes over from it
		void ReplaceLostConnection(const Peer& peer, PeerDescriptor& peerDesc);
		// Shows announcements of the server that should be shown now
		void ShowDueAnnouncements();
		// Shows what the player should be told about the connection, returns `false` if there's nothing
		bool ShowConnectionNotices();
		// Sends a message that must not get into any log
		void SendPrivateMessage(const Peer& peer, StringView message);
		// Shows the message on this machine if the peer is local, otherwise sends it to be formatted there
		void SendServerMessage(const Peer& peer, ServerMessageDisplay display, UI::MessageLevel level, const ServerMessage& message);
		// Sends the message to every peer the predicate accepts, which shows it in its own language
		void BroadcastServerMessage(ServerMessageDisplay display, UI::MessageLevel level, const ServerMessage& message, Function<bool(const Peer&)>&& predicate);
		void ApplyGameModeToAllPlayers(MpGameMode gameMode);
		void ApplyGameModeToPlayer(MpGameMode gameMode, Actors::Player* player);
		// Resolves the team of a player that is about to be spawned, before its start position is taken by it
		void ResolveTeamOfNewPlayer(Actors::Multiplayer::MpPlayer* player);
		// Respawns those who died while nobody could be respawned, in a fight with a boss or with the spawning turned off
		void RespawnWaitingPlayers();
		// Whether everybody who dies has to wait until the fight with a boss ends, only in cooperation
		bool IsBossFightActive() const;
		std::uint8_t GetTeamCount() const override;
		std::uint8_t FindSmallestTeam(Actors::Multiplayer::MpPlayer* exclude);
		std::uint8_t ResolveTeam(Actors::Multiplayer::MpPlayer* player, std::uint8_t requested);
		bool ChangePlayerTeam(Actors::Multiplayer::MpPlayer* player, std::uint8_t requestedTeam, bool fromAdmin);
		/** @brief Moves a player who changed the team to the new team's spawn point (while the round is running) */
		void RespawnOnNewTeam(Actors::Multiplayer::MpPlayer* player);
		void RebalanceTeams(bool force);
		void BroadcastPlayerTeam(Actors::Multiplayer::MpPlayer* player);
		std::uint32_t ColorizeFurForTeam(std::uint32_t furColor, std::uint8_t team, std::uint8_t modeFlags = 0) const;
		void RecolorRemoteActor(std::uint32_t actorId, std::uint32_t furColor, std::uint8_t team, std::uint8_t modeFlags = 0);
		std::uint32_t GetTeamScore(std::uint8_t team) override;
		/** @brief Returns the score a team has by the rules of the game mode, without what scripts changed of it */
		std::uint32_t GetTeamScoreOfMode(std::uint8_t team);
#if defined(WITH_ANGELSCRIPT)
		/** @brief Runs a chat command of JJ2+ of a script on the server, returns `false` if it isn't supported */
		bool ProcessScriptCommand(StringView command, StringView argument);
		/** @brief Shows the base of a team and its flag as a script has them and moves @p pos there, returns `true` if the base was replaced by something else */
		bool ApplyTeamBaseOfScript(std::uint8_t team, Vector2f& pos, Actors::ActorBase* baseActor, Actors::ActorBase* flagActor, bool isFlagAtBase);
#endif

		/** @brief Sends the mode fields of @ref MpPlayerState of the player to all peers */
		void BroadcastPlayerModeState(Actors::Multiplayer::MpPlayer* mpPlayer);
		/** @brief Takes an own roast for a pit, and applies @ref ServerConfiguration::PunishSelfDeaths to any other death by own fault */
		void ApplySelfDeathPenalty(Actors::Multiplayer::MpPlayer* player);
		/** @brief Either takes a point from the team, or gives one to every other team (if enabled) */
		void ApplyDeathPenalty(std::uint8_t team, bool ownTeamLoses, bool enabled);
		/** @brief Returns `true` if the player is out of the round, by elimination or by the game mode */
		bool IsPlayerEliminated(Actors::Multiplayer::MpPlayer* player);
		/** @brief Returns the mode-specific ranking metric of the player */
		std::uint32_t GetPlayerRoundScore(Actors::Multiplayer::MpPlayer* player);
		/** @brief Creates, moves and destroys the local actors that show the objects of the game mode */
		void UpdateGameModeObjectVisuals();
		/** @brief Destroys all objects of the game mode and their actors */
		void ClearGameModeObjects();
		/** @brief Puts the easy-only and hard-only events back into the level in every mode but Cooperation, and removes the single-player ones online */
		void ActivateDifficultyEvents(MpGameMode gameMode);

		void BuildCtfBases();
		void UpdateCtf(float timeMult);
		void UpdateCtfClient();
		/** @brief Puts the flag back on its base, nobody carrying it */
		void ReturnCtfFlag(CtfFlag& flag);
		void BuildScoreboard();
		void SetControllableToAllPlayers(bool enable);
		void SendLevelStateToAllPlayers();
		void ResetAllPlayerStats();
		Vector2f GetSpawnPoint(PlayerType playerType, std::uint8_t team = 0);
		/** @brief Fills where the bases of the teams are, a multiplayer start of the team in a level without them */
		void ResolveTeamBases(Vector2f (&bases)[MaxTeamCount]);
		bool IsTrackNeeded() const;
		void BuildTrackCheckpoints();
		void ConsolidateRaceCheckpoints();
		void ConsolidateOrderedRaceCheckpoints();
		void GenerateTrackCheckpointsFromGeometry();
		void WarpAllPlayersToStart();
		/**
		 * @brief Resets the level to the checkpoint, before a round starts (@p isRoundStart) or after a lost fight with a boss
		 *
		 * What a level script did to the level stays when a round starts, otherwise it's told that the level reloads.
		 */
		void RollbackLevelState(bool isRoundStart);
		void CalculatePositionInRound(bool forceSend = false);
		/**
		 * @brief Returns how far along the race track the given position is, in pixels
		 *
		 * Projects @p pos onto the ordered checkpoint polyline and returns the arc length travelled, so players can
		 * be ranked by their progress inside the current lap and not just by completed laps. @p lastProgress is the
		 * previously measured progress of the same player; a track that crosses or runs back on itself has several
		 * segments close to the player, and this makes the one they can actually have reached win. The total length
		 * of the track is returned in @p trackLength.
		 */
		float CalculateRaceProgress(Vector2f pos, float lastProgress, float& trackLength);
		/** @brief Moves every player that just completed all required laps to spectate mode; returns how many did */
		std::uint32_t UpdateRaceFinishers();
		/** @brief Marks a player as having completed all required laps and moves them to spectate mode (server-side) */
		void MarkRaceFinisher(Actors::Multiplayer::MpPlayer* player);
		/** @brief Returns `true` if at least one player still has laps to complete */
		bool IsAnyoneStillRacing();
		/** @brief Returns the player that won a race (the first finisher, or the leader if nobody finished) */
		Actors::Multiplayer::MpPlayer* FindRaceWinner();
		/** @brief Returns the team that won a team race (most players across the finish line, then the most laps) */
		std::uint8_t FindBestRaceTeam();
		/** @brief Builds the final round standings, which in race modes also assign the final position of every player */
		void BuildRoundResults();
		/** @brief Sends the final round standings to all players */
		void SyncRoundResultsToAllPlayers();
		/**
		 * @brief Collects the round standings for a webhook notification, best player first
		 *
		 * Ranks all non-spectating players by the metric of the current game mode and returns its plural unit
		 * name (e.g. @cpp "kills" @ce), or an empty view in game modes that have no meaningful ranking. If
		 * @p onlyTeam is not @cpp -1 @ce, only members of that team are collected.
		 */
		StringView BuildWebhookStandings(SmallVectorImpl<WebhookClient::LeaderboardEntry>& entries, std::int32_t onlyTeam = -1);
		void CheckGameEnds() override;
		void EndGame(Actors::Multiplayer::MpPlayer* winner);
		void EndGameWithTeam(std::uint8_t team) override;
		void EndGameOnTimeOut();
		/** @brief Starts the overtime of a custom mode when its time limit ran out */
		void StartModeOvertime();
		/** @brief Finds the team trigger, the server trigger and the other trigger zones of the bottom row of the level */
		void ResolveSpecialTriggers();
		/** @brief Returns the state of a trigger as the client of the peer has it */
		bool GetTriggerStateForPeer(const PeerDescriptor& peerDesc, std::uint8_t triggerId, bool state);
		/** @brief Sends the state of a trigger to the peer as its client should have it */
		void SendTriggerToPeer(const Peer& peer, const PeerDescriptor& peerDesc, std::uint8_t triggerId, bool state);
		/** @brief Applies changes of triggers from the server, at most one of each trigger before every tick of the level script */
		void ApplyServerTriggers();
		/** @brief Sends the state of the special triggers to the peer, which depend on its team */
		void SendSpecialTriggersToPeer(const Peer& peer);

		bool ApplyFromPlaylist();
		void RestartPlaylist();
		// Moves to the next entry of the playlist, the only one starts again, returns `false` if there's nothing to play
		bool SkipInPlaylist();
		// Moves to the next entry of the playlist whose level exists, returns `false` if there's none
		bool SelectNextInPlaylist();
		// Whether the levels are taken from the playlist, an admin can choose another level and leave it
		bool IsPlaylistUsed() const;
		// Whether the playlist has only one entry and its level is being played
		bool IsOnlyRoundInPlaylist() const;
		// What a server goes on with after the last level of an episode, or a level that doesn't say what follows
		String GetLevelAfterEpisode(StringView nextLevel) const;
		// Lets the players leave the level and tells the clients to fade out
		void StartLevelChange(Actors::ActorBase* initiator, ExitType exitType, StringView nextLevel);
		void ResetPeerPoints();
		void SetWelcomeMessage(StringView message);
		void SetPlayerReady(PlayerType playerType, std::uint8_t team);
		void BroadcastLocalPlayerIdle(bool isIdle);

		void EndActivePoll();

		/** @brief Kind of anti-cheat violation */
		enum class CheatViolation : std::uint8_t {
			ImplausibleSpeed,
			ImplausibleMovement,
			PassedThroughWall,
			Flying,
			ShortTeleport,
			MovedFrozen,
			WithheldUpdates,
			ClockSpeedup,
			WarpMismatch
		};

		/** @brief Returns monotonic server time in milliseconds used by the anti-cheat */
		static std::uint64_t GetAntiCheatTimeMs();
		/** @brief Returns the maximum plausible player speed (per axis, in pixels per frame) for the current gameplay */
		float GetMaxPlausibleSpeed() const;
		/**
		 * @brief Records an anti-cheat violation of a peer and escalates
		 *
		 * Every violation is logged, a peer whose suspicion crosses @ref AntiCheatNotifyThreshold is reported to the
		 * server console and admins, and a peer whose suspicion crosses @ref AntiCheatKickThreshold with enough
		 * sustained evidence is kicked (unless disabled or the peer is an admin).
		 */
		void ReportCheatViolation(const Peer& peer, PeerDescriptor& peerDesc, CheatViolation type, float weight, StringView details);
		/** @brief Sends a message to the server console and all admins except the specified one */
		void NotifyConsoleAndAdmins(const Peer& exceptPeer, StringView message);
		/** @brief Records when an update of a player arrived, returns `true` if it's the first one after a long pause */
		static bool TrackUpdateArrival(AntiCheatState& antiCheat, std::uint64_t arrivedMs);
		/**
		 * @brief Evaluates the last long pause in the updates of a player, if there was any
		 *
		 * A player who moves far in many of them while its ping is good may interrupt the connection on purpose. That's
		 * only reported, because a bad connection looks the same, unless the client kept sending everything else.
		 */
		void CheckConnectionGaps(const Peer& peer, PeerDescriptor& peerDesc, Vector2f pos, std::uint64_t nowMs);
		/** @brief Compares the progression of the client clock with the server clock to detect a speed hack */
		void CheckClientClockDrift(const Peer& peer, PeerDescriptor& peerDesc, std::uint64_t clientNowMs, std::uint64_t serverNowMs);
		/**
		 * @brief Ignores position updates of a remote player until the client acknowledges that it was moved to @p pos
		 *
		 * The updates in flight still carry the previous position. If the acknowledgement doesn't come in
		 * @ref AntiCheatSuspendTimeoutMs, the player is moved once more. If the client was at @p pos already and it's only a
		 * correction (@p isCorrection), it explains none of its unexplained moves.
		 */
		void SuspendPlayerUpdates(PeerDescriptor& peerDesc, Vector2f pos, bool isCorrection = false);
		/**
		 * @brief Client: writes what the level script of this client knew in its last ticks, if there is any script
		 *
		 * Every client counts ticks of the script on its own and a short press of a key can be between two updates, so the
		 * server needs it to repeat what the script did, see @ref Scripting::PlayerScriptSandbox.
		 */
		void WriteScriptInputs(MemoryStream& packet) const;
		/** @brief Tells the client of a remote player to move it to the specified position */
		void SendPlayerMoveInstantly(const Peer& peer, Actors::Multiplayer::MpPlayer* player, Vector2f pos, Vector2f speed);
		/** @brief How a move can be explained by the level script, see @ref MatchScriptMove() */
		enum class ScriptMoveMatch : std::uint8_t {
			None,			// Script can't make such a move
			AnyPosition,	// Script can move the player anywhere, so it says nothing
			KnownPosition,	// Script can move the player exactly there
			Triggered		// Script can move the player there and there was a reason for it, e.g., a callback event was touched
		};

		/** @brief Returns how the script of the current level can influence the movement of players, or `nullptr` if not at all */
		const Scripting::PlayerMoves* GetScriptPlayerMoves();
		/** @brief Remembers which callback events the player could touch on the way */
		void TrackScriptCallbacks(AntiCheatState& antiCheat, Vector2f from, Vector2f to, std::uint64_t elapsedMs, std::uint64_t nowMs) const;
		/**
		 * @brief Returns whether the level script could move the player from @p from to @p to on its client
		 *
		 * Some functions of a script run only on the client, so the server can't see it. But it knows where the script can
		 * move players and whether they have to touch a callback event for it.
		 */
		ScriptMoveMatch MatchScriptMove(const AntiCheatState& antiCheat, Vector2f from, Vector2f to, std::uint64_t elapsedMs, std::uint64_t nowMs) const;
		/**
		 * @brief Counts the oldest move that wasn't explained in time
		 *
		 * Returns `true` if the player should be returned to @p returnPos. A move the script of the level can do is compared with
		 * what @ref GetScriptSandbox() did in the meantime.
		 */
		bool ReviewUnexplainedMoves(const Peer& peer, PeerDescriptor& peerDesc, std::uint64_t nowMs, Vector2f& returnPos);
		/** @brief Counts a move that isn't possible, @p nowMs is the time when the update arrived */
		void ReportMoveViolation(const Peer& peer, PeerDescriptor& peerDesc, const MovementVerdict& verdict, Vector2f from, Vector2f to, std::uint64_t nowMs, float maxWeight = FLT_MAX);
		/**
		 * @brief Returns the sandbox that repeats the level script for a player, or `nullptr` if it can't be or doesn't have to be used
		 *
		 * It's used only for what the script does at any time on the client, everything else is known without it.
		 */
		Scripting::PlayerScriptSandbox* GetScriptSandbox(const PeerDescriptor& peerDesc, Actors::Player* player);
		/**
		 * @brief Describes what is known about a remote player and its surroundings, see @ref MovementValidator::Check()
		 *
		 * Only what the server simulates or decides itself is used, never something the client could simply claim.
		 */
		MovementContext GetMovementContext(const Peer& peer, Actors::Multiplayer::RemotePlayerOnServer* player);
		/**
		 * @brief Returns `true` if a move from @p from to @p to can be explained by a warp
		 *
		 * The client handles warps on its own, so it may take a warp a moment before the server does. The move is
		 * plausible if a warp origin lies near @p from and one of its targets near @p to. The player could also run up to
		 * @p distance since the last update, to the warp and from its target together. The flags of the warp are returned
		 * in @p flags.
		 */
		bool IsPlausibleClientWarp(Vector2f from, Vector2f to, float distance, WarpFlags& flags);

		static bool ActorShouldBeMirrored(Actors::ActorBase* actor);
		// Server: remotes the actor to the clients, as any other object if @p noMirroring (see AddActor())
		void StartRemoting(Actors::ActorBase* actorPtr, bool noMirroring);
		// Whether the clients draw the sprite of the actor, not when a level script draws something in its place
		static bool IsActorShownToClients(Actors::ActorBase* actor);
		// Server: sends the changes the level scripts made to the players of clients in this frame, see QueueScriptPlayerChange()
		void FlushScriptPlayerChanges();
		// Client: tells the server where its player is after a warp the server waits for
		void SendPlayerAckWarped(Vector2f pos, Vector2f speed);
		// Client: tells the server what the level script changed of its player, before anything that depends on it
		void SendLocalPlayerState();
		// Server: moves a dead player of a client to the position, the level went back to a checkpoint with @p reloadsLevel
		void SendPlayerRespawn(PeerDescriptor& peerDesc, Vector2f pos, bool reloadsLevel);
		static std::int32_t GetTreasureWeight(std::uint8_t gemType);
		static bool PlayerShouldHaveUnlimitedHealth(MpGameMode gameMode);
		/** @brief Sets the health and the max health of a player at the start of a round or when it joins */
		void ApplyInitialHealth(Actors::Player* player);
		void InitializeValidateAssetsPacket(MemoryStream& packet);
		void InitializeLoadLevelPacket(MemoryStream& packet);
		void InitializeLevelStatePacket(MemoryStream& packet) const;
		void InitializeOvertimePacket(MemoryStream& packet) const;
		void InitializeWaterLevelPacket(MemoryStream& packet) const;
		// Server: what a client counts by itself otherwise, for one that comes back in the middle of a round
		void SendPlayerStatsToPeer(Actors::Multiplayer::MpPlayer* player);
		static void InitializeCreateRemoteActorPacket(MemoryStream& packet, std::uint32_t actorId, Actors::ActorBase* actor);
		static void InitializeMarkRemoteActorAsPlayerPacket(MemoryStream& packet, std::uint32_t playerIndex, const PeerDescriptor& peerDesc);

		// Handlers of packets from clients, all of them run on the main thread and only for authenticated peers
		bool HandleClientPacket(const Peer& peer, std::uint8_t channelId, std::uint8_t packetType, ArrayView<const std::uint8_t> data, std::uint64_t receivedMs);
		bool HandleClientPacketAuth(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketLevelReady(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketChatMessage(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketScriptPacket(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketValidateAssetsResponse(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketPlayerReady(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketForceResyncActors(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketPlayerUpdate(const Peer& peer, ArrayView<const std::uint8_t> data, std::uint64_t serverNowMs);
		bool HandleClientPacketPlayerKeyPress(const Peer& peer, std::uint8_t channelId, ArrayView<const std::uint8_t> data, std::uint64_t serverNowMs);
		bool HandleClientPacketPlayerChangeWeaponRequest(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketPlayerSpectateRequest(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketPlayerChangeCharacter(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketPlayerChangeTeamRequest(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketPlayerAckWarped(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketPlayerScriptedFire(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketPlayerScriptedHit(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleClientPacketPlayerScriptState(const Peer& peer, ArrayView<const std::uint8_t> data);
#if defined(WITH_ANGELSCRIPT)
		// Tells the clients but @p except of the bullets of a script the player fired, see HandleScriptedFire()
		void BroadcastScriptedFire(std::uint32_t playerIndex, const Scripting::ScriptedFire& fire, const Peer* except);
#endif
		bool HandleServerPacketRpc(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPeerSetProperty(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketLoadLevel(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketLevelSetProperty(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketShowInGameLobby(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketFadeOut(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlaySfx(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayCommonSfx(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketStopSfx(const Peer& peer, ArrayView<const std::uint8_t> data);
		// Remote actor ID a sound of `self` is sent under (`UINT32_MAX` if not remoted yet), and whether its
		// owner is left out because it plays the sound itself
		std::uint32_t GetSfxActorId(Actors::ActorBase* self, StringView identifier, bool& excludeSelf);
		// Client: the actor a sound from the server is attached to - the own player or a remote actor, or `nullptr`
		Actors::ActorBase* FindSfxActor(std::uint32_t actorId);
		// Client: stops the tracked sound of an actor with the identifier, see TrackedSfx
		void StopTrackedSfx(std::uint32_t actorId, StringView identifier);
		// Client: moves tracked sounds with their actors and drops the finished ones and those of vanished actors
		void UpdateTrackedSfx();
		bool HandleServerPacketServerMessage(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketChatMessage(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketScriptPacket(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketSyncTileMap(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketSetTrigger(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketAdvanceTileAnimation(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketCreateDebris(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketCreateEffect(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayScriptEffect(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketCreateControllablePlayer(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketCreateRemoteActor(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketCreateMirroredActor(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketDestroyRemoteActor(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacket(const Peer& peer, std::uint8_t packetType, ArrayView<const std::uint8_t> data, std::int64_t sentTime, bool isDelayed);
		// Returns `false` if the packet should be handled right away
		bool DelayServerPacket(const Peer& peer, std::uint8_t packetType, ArrayView<const std::uint8_t> data);
		void HandleDelayedPackets();
		void HandleDelayedActors();
		// Takes the positions of players of an update that is delayed otherwise, returns when it was sent
		std::int64_t TakeSpectatedPositions(ArrayView<const std::uint8_t> data);
		static bool ReadActorUpdate(Stream& packet, std::uint32_t& actorId, PendingActorUpdate& update, SmallVectorImpl<LightEmitter>& lights);
		bool HandleServerPacketUpdateAllActors(const Peer& peer, ArrayView<const std::uint8_t> data, std::int64_t sentTime, bool isDelayed);
		bool HandleServerPacketChangeRemoteActorMetadata(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketMarkRemoteActorAsPlayer(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketUpdatePositionsInRound(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketSyncMinimapTrack(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketSyncTeamScores(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketSyncGameModeObjects(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketSyncScoreboard(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketSyncRoundResults(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketUpdateObjectDraws(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerSetProperty(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerResetProperties(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerRespawn(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerMoveInstantly(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerEmitWeaponFlare(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerChangeWeapon(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerTakeDamage(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerPush(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerActivateSpring(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerWarpIn(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerApplyScriptChanges(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerScriptedFire(const Peer& peer, ArrayView<const std::uint8_t> data);
		bool HandleServerPacketPlayerStopScriptedBullet(const Peer& peer, ArrayView<const std::uint8_t> data);

#if defined(DEATH_DEBUG) && defined(WITH_IMGUI)
		static constexpr std::int32_t PlotValueCount = 512;
		
		std::int32_t _plotIndex;
		float _actorsMaxCount;
		float _actorsCount[PlotValueCount];
		float _remoteActorsCount[PlotValueCount];
		float _remotingActorsCount[PlotValueCount];
		float _mirroredActorsCount[PlotValueCount];
		float _updatePacketMaxSize;
		float _updatePacketSize[PlotValueCount];
		float _compressedUpdatePacketSize[PlotValueCount];

		void ShowDebugWindow();
#endif
	};
}

#endif