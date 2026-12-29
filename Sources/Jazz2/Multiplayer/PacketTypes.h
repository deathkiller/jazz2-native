#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

namespace Jazz2::Multiplayer
{
	/**
		@brief Packet type broadcasted on the local network
		
		Identifies a connectionless packet exchanged over the LAN discovery channel, used by clients to
		locate running servers and by servers to announce themselves in response.
	*/
	enum class BroadcastPacketType
	{
		Null,				/**< Empty packet */
		DiscoveryRequest,	/**< Request to discover servers on the local network */
		DiscoveryResponse	/**< Response of a server to a discovery request */
	};

	/**
		@brief Packet type going from client to server
		
		Identifies the kind of message sent in the client-to-server direction, covering connection setup
		(ping, authentication), level and chat handshakes, and periodic player state and input updates.

		Types that belong together share a block of numbers, the same one as in @ref ServerPacketType. A new type
		goes to a free number of its block. Only one byte is sent, so the highest number is 255.
	*/
	enum class ClientPacketType
	{
		Null,							/**< Empty packet */

		// Basics
		Ping = 1,						/**< Ping request to measure round trip time */
		Secure,							/**< Another packet that is encrypted, see @ref SecureChannel */
		Rpc,							/**< Event of an actor, only servers send it now, see @ref ServerPacketType::Rpc */

		// Connection
		Hello = 10,						/**< First message of a client with its version and a one-time key, see @ref ConnectionHandshake. Its number can never change, incompatible versions are recognized by it */
		Auth,							/**< Authentication request, always encrypted, see @ref AuthRequest */

		// Administration and messages
		AdminRequest = 20,				/**< Request of an admin, always encrypted, see @ref AdminRequestType */
		ChatMessage,					/**< Chat message sent to the server */

		// Loading of a level
		ValidateAssetsResponse = 30,	/**< Response to a server request to validate required assets */
		LevelReady,						/**< Notifies the server that the level finished loading */

		// Actors
		ForceResyncActors = 80,			/**< Requests the server to resynchronize all actors */

		// Players
		PlayerReady = 100,				/**< Notifies the server that the player is ready to spawn */
		PlayerUpdate,					/**< Periodic update of the local player state */
		PlayerKeyPress,					/**< Player input state */
		PlayerAckWarped,				/**< Acknowledges that the player has been warped */
		PlayerChangeWeaponRequest,		/**< Requests a weapon change */
		PlayerChangeCharacter,			/**< Requests to change the player character */
		PlayerChangeTeamRequest,		/**< Requests to change the player team */
		PlayerSpectateRequest,			/**< Requests to enable or disable spectate mode */

		// Level scripts
		ScriptPacket = 130,				/**< Data a level script sends to the server (`jjSendPacket()`) */
		PlayerScriptedFire,				/**< The player fired the bullets of a weapon a level script controls, see @ref Scripting::ScriptedFire */
		PlayerScriptedHit,				/**< A bullet of a weapon a level script controls hit an object as the client saw it */
		PlayerScriptState				/**< What the level script changed of the state of the player on its machine, see @ref Scripting::LevelScriptLoader::WriteLocalPlayerState() */
	};

	/**
		@brief Packet type going from server to client
		
		Identifies the kind of message sent in the server-to-client direction, covering authentication and
		asset handshakes, level loading and synchronization, actor creation and updates, and player state
		changes pushed by the server.

		The numbers are divided into blocks, see @ref ClientPacketType.
	*/
	enum class ServerPacketType
	{
		Null,							/**< Empty packet */

		// Basics
		Pong = 1,						/**< Response to a ping request */
		Secure,							/**< Another packet that is encrypted, see @ref SecureChannel */
		Rpc,							/**< Event of an actor for its counterparts on the clients, see @ref Actors::ActorBase::SendPacket() */

		// Connection
		HelloResponse = 10,				/**< Answer to the first message of a client with a one-time key and the identity of the server, see @ref ConnectionHandshake */
		PeerSetProperty,				/**< Sets a property of a peer */

		// Administration and messages
		AdminResponse = 20,				/**< Answer to an admin, always encrypted, see @ref AdminResponseType */
		ChatMessage,					/**< Chat message of a player or of the server console, see @ref ServerMessage for the rest */
		ServerMessage,					/**< Alert or console line of the server, formatted by the client in its own language, see @ref ServerMessageType */

		// Loading of a level
		ValidateAssets = 30,			/**< Requests the client to validate its required assets */
		StreamAsset,					/**< Streams a missing asset to the client */
		LoadLevel,						/**< Requests the client to load a level */
		ShowInGameLobby,				/**< Requests the client to show the in-game lobby */
		FadeOut,						/**< Requests the client to fade out the screen */

		// State of the level
		LevelSetProperty = 40,			/**< Sets a property of the current level */
		SetTrigger,						/**< Sets the state of a trigger */
		SyncTileMap,					/**< Synchronizes the state of the tile map */
		AdvanceTileAnimation,			/**< Advances a destructible tile animation */

		// Sounds and effects
		PlaySfx = 50,					/**< Plays a sound effect attached to an actor */
		PlayCommonSfx,					/**< Plays a common sound effect at a position */
		StopSfx,						/**< Stops a sound effect attached to an actor, started with @ref SfxFlags::Exclusive */
		CreateDebris,					/**< Creates particle or sprite debris */
		CreateEffect,					/**< Creates a one-shot procedural effect, see @ref Effects::EffectEvent */

		// State of the round
		UpdatePositionsInRound = 60,	/**< Updates player positions in the current round */
		SyncScoreboard,					/**< Sends per-player scoreboard rows (name, kills, deaths, points, ping) */
		SyncTeamScores,					/**< Sends the per-team aggregate scores for the HUD */
		SyncRoundResults,				/**< Sends the final round standings shown while the round is ending */
		SyncGameModeObjects,			/**< Sends the objects of the game mode (control points, jails, heads, ...) */
		SyncMinimapTrack,				/**< Sends the ordered track checkpoint polyline and start markers for the minimap */

		// Actors
		CreateControllablePlayer = 80,	/**< Creates a player controllable by the client */
		CreateRemoteActor,				/**< Creates a remote actor on the client */
		CreateMirroredActor,			/**< Creates a mirrored actor on the client */
		DestroyRemoteActor,				/**< Destroys a remote actor on the client */
		UpdateAllActors,				/**< Periodic update of the remote actors relevant to the peer */
		ChangeRemoteActorMetadata,		/**< Changes metadata of a remote actor */
		MarkRemoteActorAsPlayer,		/**< Marks a remote actor as another player */

		// Players
		PlayerSetProperty = 100,		/**< Sets a property of a player */
		PlayerResetProperties,			/**< Resets all properties of a player */
		PlayerRespawn,					/**< Respawns a player */
		PlayerWarpIn,					/**< Warps a player into the level */
		PlayerMoveInstantly,			/**< Moves a player instantly to a position */
		PlayerPush,						/**< Pushes a player */
		PlayerActivateSpring,			/**< Activates a spring under a player */
		PlayerTakeDamage,				/**< Applies damage to a player */
		PlayerChangeWeapon,				/**< Changes the current weapon of a player */
		PlayerEmitWeaponFlare,			/**< Emits a weapon flare from a player */

		// Level scripts
		ScriptPacket = 130,				/**< Data the level script of the server sends to the client (`jjSendPacket()`) */
		PlayerScriptedFire,				/**< A player fired the bullets of a weapon a level script controls, see @ref Scripting::ScriptedFire */
		PlayerStopScriptedBullet,		/**< A bullet of a weapon a level script controls hit a player on the server, the clients end their copies of it there */
		PlayerApplyScriptChanges,		/**< Changes a level script of the server made to the player of the client, see @ref Scripting::ScriptPlayerChange */
		PlayScriptEffect,				/**< A sample a level script of the server played or a frame it burst, for an object only the server has */
		UpdateObjectDraws				/**< What the level script drew for the remote actors relevant to the peer, see @ref Scripting::ObjectDraw */
	};

	/**
		@brief Peer property type from @ref ServerPacketType::PeerSetProperty
		
		Identifies which per-peer session property the server is announcing to clients, such as a peer
		connecting, disconnecting or being roasted.
	*/
	enum class PeerPropertyType
	{
		Unknown,		/**< Unknown */

		Connected,		/**< Peer connected */
		Disconnected,	/**< Peer disconnected */
		Roasted,		/**< Peer was roasted (killed) */
		ClientID,		/**< Number the server gave the receiving peer, see @ref PeerDescriptor::ClientID */

		Count			/**< Count of supported property types */
	};

	/** @brief Request type from @ref ClientPacketType::AdminRequest */
	enum class AdminRequestType : std::uint8_t
	{
		Unknown,		/**< Unknown */

		Login,			/**< The player wants to be an admin, by the password of a group, or by its ID if there's no password */
		Logout,			/**< The player doesn't want to be an admin anymore */
		OpenPage,		/**< The admin opened another page of the panel, see @ref AdminPage */
		Execute,		/**< The admin does something from the panel, see @ref AdminAction */
		Upload			/**< The admin sends an archive with a level pack, see @ref AdminUpload */
	};

	/** @brief Response type from @ref ServerPacketType::AdminResponse */
	enum class AdminResponseType : std::uint8_t
	{
		Unknown,		/**< Unknown */

		Status,			/**< What the player is allowed to do now and why it changed, see @ref AdminLoginResult */
		Snapshot,		/**< Data of the page of the panel that is open, see @ref AdminSnapshot */
		ActionResult,	/**< How an action of the admin ended, see @ref AdminActionResult */
		UploadStatus	/**< How much of an upload the server has, see @ref AdminUploadStatus */
	};

	/** @brief Why the server tells a player what it's allowed to do, from @ref AdminResponseType::Status */
	enum class AdminLoginResult : std::uint8_t
	{
		Unknown,			/**< The player joined, or its rights were changed on the server */

		LoggedIn,			/**< The player logged in */
		LoggedOut,			/**< The player logged out */
		NotAdmin,			/**< The ID of the player isn't listed as an admin, a password is needed */
		InvalidPassword,	/**< There's no group with the password */
		TooManyAttempts		/**< There were too many attempts lately */
	};

	/**
		@brief Level property type from @ref ServerPacketType::LevelSetProperty
		
		Identifies which property of the current level the server is updating on clients, such as the level
		state, the active game mode or the currently playing music.
	*/
	enum class LevelPropertyType
	{
		Unknown,			/**< Unknown */

		State = 1,			/**< Level state */
		GameMode,			/**< Game mode */

		LevelText = 10,		/**< Overridden level text */
		Music,				/**< Currently playing music */
		BossHealth,			/**< Health of the currently active boss, drives the boss health bar on clients */
		Weather,			/**< Current weather type and intensity */
		Overtime,			/**< Time the remaining players have left to finish a race after the first one did */
		Countdown,			/**< Step of the big countdown in the middle of the screen, shown by a game mode */
		SpectateFocus,		/**< Player an admin locked the camera of all spectators onto, see `/focus` */
		WaterLevel,			/**< Height of the water now and where it rises or falls to */

		Count				/**< Count of supported property types */
	};

	/**
		@brief Player property type from @ref ServerPacketType::PlayerSetProperty
		
		Identifies which property of a player the server is updating on clients, covering character and
		health state, weapon ammo and upgrades, collected currency, and per-round statistics.
	*/
	enum class PlayerPropertyType
	{
		Unknown,			/**< Unknown */

		PlayerType = 1,		/**< Player type (character) */
		Lives,				/**< Remaining lives */
		Health,				/**< Current health */
		Controllable,		/**< Whether the player is controllable */
		Invulnerable,		/**< Invulnerability state */
		Modifier,			/**< Active modifier (e.g., copter, frog) */
		Dizzy,				/**< Dizziness state */
		Freeze,				/**< Freeze state */
		Shield,				/**< Active shield */
		LimitCameraView,	/**< Camera view limit */
		OverrideCameraView,	/**< Camera view override */
		ShakeCameraView,	/**< Camera shake */
		Spectate,			/**< Spectate mode state */
		Team,				/**< Team the player belongs to */
		BeingStoodOn,		/**< Whether another player is standing on this one (cosmetic lift animation) */
		SugarRush,			/**< Remaining sugar rush time */
		AmbientLight,		/**< Ambient light intensity to apply and/or to remember for the checkpoint */
		FlyCheat,			/**< Whether fly-cheat behavior is active (unlimited copter flight) */
		ModeState,			/**< Role, score, carried amount and lives defined by the game mode */
		GravityFlipped,		/**< Whether gravity pulls the player up */
		HeldAt,				/**< Position the player is held at without control, and for how long */
		SpriteMode,			/**< Sprite mode a level script draws the player in, see @ref Scripting::LevelScriptLoader::GetPlayerSpriteMode() */

		WeaponAmmo = 30,	/**< Ammo of a weapon */
		WeaponUpgrades,		/**< Upgrades of a weapon */

		Coins = 60,			/**< Collected coins */
		Gems,				/**< Collected gems */
		Score,				/**< Current score */

		Points = 90,		/**< Earned points in the session */
		Deaths,				/**< Deaths in the current round */
		Kills,				/**< Kills in the current round */
		Laps,				/**< Completed laps in the current round */
		TreasureCollected,	/**< Treasure collected in the current round */

		Count				/**< Count of supported property types */
	};
}

#endif