#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "ConnectionHandshake.h"
#include "ConnectionLimiter.h"
#include "NetworkManagerBase.h"
#include "MpGameMode.h"
#include "PacketTypes.h"
#include "ServerInitialization.h"
#include "PeerDescriptor.h"

#include <utility>

#include <Core/Json/Json.h>

namespace Jazz2::Actors::Multiplayer
{
	class MpPlayer;
}

namespace Jazz2::Multiplayer
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Json::JsonValue;
#endif

	enum class ServerConfigResult : std::uint8_t;
	class AdminClient;
	class ServerAdministration;
	class WebhookClient;

	/** @brief What a client should tell the player once it's in the game, see @ref NetworkManager::TakeConnectionNotices() */
	enum class ConnectionNotices : std::uint8_t
	{
		None = 0,

		AdminLoginRefused = 0x01		/**< The saved password of an admin group is no longer valid */
	};

	DEATH_ENUM_FLAGS(ConnectionNotices);

	/** @brief Server that isn't the one that was at the typed address the last time, see @ref NetworkManager::TryGetUnconfirmedServer() */
	struct UnconfirmedServer
	{
		/** @brief Address as the player typed it */
		String Endpoint;
		/** @brief Password the player wanted to join with */
		String Password;
		/** @brief ID of the server that is there now */
		Uuid ServerId;
		/** @brief Port that is used if the address has none */
		std::uint16_t DefaultPort;
	};

	/**
		@brief What a server tells about itself in the server list and on the local network

		A copy of a part of @ref ServerConfiguration, which itself belongs to the main thread.
	*/
	struct PublicServerInfo
	{
		/** @brief Server name */
		String Name;
		/** @brief Server address overrides, see @ref ServerConfiguration::ServerAddressOverrides */
		SmallVector<String, 0> AddressOverrides;
		/** @brief Server unique identifier */
		Uuid UniqueServerID;
		/** @brief Start time of the server as Unix timestamp */
		std::uint64_t StartUnixTimestamp;
		/** @brief Maximum number of players allowed to join */
		std::uint32_t MaxPlayerCount;
		/** @brief Flags in the format of @ref ServerDescription::Flags */
		std::uint32_t Flags;
		/** @brief Game mode */
		MpGameMode GameMode;
		/** @brief WebSocket server port (0 = disabled) */
		std::uint16_t WsPort;
		/** @brief Whether the WebSocket server is secure */
		bool WsSecure;
	};

	/**
		@brief Manages game-specific network connections

		Extends @ref NetworkManagerBase with the game session layer: holds the @ref ServerConfiguration, owns
		the per-peer @ref PeerDescriptor map (including retained descriptors for reconnecting players), drives
		LAN @ref ServerDiscovery and the optional @ref WebhookClient, and overrides the connect/disconnect
		hooks to enforce server policy.

		@experimental
	*/
	class NetworkManager : public NetworkManagerBase
	{
	public:
		/** @brief Connected peers with their descriptors at one moment, see @ref GetPeers() */
		using PeerList = SmallVector<std::pair<Peer, std::shared_ptr<PeerDescriptor>>, 16>;

		/** @brief Creates a new instance */
		NetworkManager();
		~NetworkManager();

		NetworkManager(const NetworkManager&) = delete;
		NetworkManager& operator=(const NetworkManager&) = delete;

		void CreateClient(INetworkHandler* handler, StringView endpoint, std::uint16_t defaultPort, std::uint32_t clientData) override;

		/** @brief Creates a server that accepts incoming connections */
		virtual bool CreateServer(INetworkHandler* handler, ServerConfiguration&& serverConfig);

		/**
		 * @brief Creates a socket-less local server for local splitscreen multiplayer
		 *
		 * Behaves like a server (authoritative game state, @ref NetworkState::Local) but binds no socket and accepts
		 * no remote connections. Local players are registered with @ref AddLocalPlayer().
		 */
		bool CreateLocalServer(INetworkHandler* handler, ServerConfiguration&& serverConfig);

		void Dispose() override;

		/**
		 * @brief Sends a packet to a given peer
		 *
		 * Packets with anything private --- the authentication, chat, commands and messages of the server --- are encrypted,
		 * see @ref IsSecurePacket().
		 */
		void SendTo(const Peer& peer, NetworkChannel channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data);
		/** @brief Sends a packet to all connected peers that match a given predicate, encrypted for each of them if it has to be */
		void SendTo(Function<bool(const Peer&)>&& predicate, NetworkChannel channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data);
		/** @brief Sends a packet to all connected peers or the remote server peer, encrypted for each of them if it has to be */
		void SendTo(AllPeersT, NetworkChannel channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data);
		/**
		 * @brief On a server, sends an encrypted packet to a given player and to nobody else
		 *
		 * A peer can belong to another player as soon as the previous one leaves, who then can't read the packet.
		 */
		void SendPrivate(const Peer& peer, const PeerDescriptor& peerDesc, std::uint8_t packetType, ArrayView<const std::uint8_t> data);

#if defined(WITH_THREADS)
		/**
		 * @brief Takes over a thread that sends something on its own, so @ref Dispose() waits until it finishes
		 *
		 * The thread has to finish soon once @ref GetState() returns anything else than @ref NetworkState::Listening.
		 * Can be called only from the main thread.
		 */
		void AddThread(Thread&& thread);
#endif

		/** @brief Returns server configuration */
		ServerConfiguration& GetServerConfiguration() const;

		/** @brief Returns connected peer count */
		std::uint32_t GetPeerCount();

		/**
		 * @brief Returns all connected peers
		 *
		 * It is a copy, because the network thread adds and removes peers at any time. No lock is held while it is
		 * iterated, so anything can be called meanwhile.
		 */
		PeerList GetPeers();

		/** @brief Returns session peer descriptor for the local peer */
		std::shared_ptr<PeerDescriptor> GetPeerDescriptor(LocalPeerT);

		/**
		 * @brief Returns the session peer descriptor for the local splitscreen player at the given index
		 *
		 * Index zero is the default local peer (same as @ref GetPeerDescriptor(LocalPeerT)). Returns `nullptr` if no
		 * such local player has been registered with @ref AddLocalPlayer().
		 */
		std::shared_ptr<PeerDescriptor> GetPeerDescriptor(LocalPeerT, std::int32_t index);

		/**
		 * @brief Registers (or returns the existing) descriptor for a local splitscreen player
		 *
		 * The descriptor is inserted into the peer map under a synthetic local key (see @ref Peer::Local) so the
		 * shared game-mode logic iterates it like any other player, while its @ref PeerDescriptor::RemotePeer stays
		 * empty so it is treated as a local player. Index zero maps to the default local peer.
		 */
		std::shared_ptr<PeerDescriptor> AddLocalPlayer(std::int32_t index);

		/** @brief Returns session peer descriptor for the specified connected remote peer */
		std::shared_ptr<PeerDescriptor> GetPeerDescriptor(const Peer& peer);

		/**
		 * @brief Tries to reclaim a recently disconnected peer's descriptor by unique player ID
		 *
		 * Lets a reconnecting player resume. Returns the retained descriptor (with its restorable state), or `nullptr`
		 * if there is none within the reconnect window.
		 */
		std::shared_ptr<PeerDescriptor> ReclaimDisconnectedPeer(StaticArrayView<Uuid::Size, Uuid::Type> uuid);
		/**
		 * @brief Retains a descriptor of a disconnected peer, so the player can reconnect and resume within the window
		 *
		 * Does nothing if there is nothing to restore, or if the player was removed from the game for what it did.
		 */
		void RetainDisconnectedPeer(const std::shared_ptr<PeerDescriptor>& peerDesc, Reason reason);
		/**
		 * @brief Gives a player back the progression it had before it disconnected
		 *
		 * Does nothing if there's nothing to restore, or if it was too long ago.
		 */
		void RestoreProgression(const Peer& peer, PeerDescriptor& peerDesc);
		/**
		 * @brief Returns another connection of the same player that nothing came from lately
		 *
		 * If a connection is lost without a goodbye, it takes a while until it times out, the player is often back sooner. A
		 * connection that still works isn't returned, the same player can be there twice.
		 */
		std::shared_ptr<PeerDescriptor> FindLostConnection(const Peer& peer, StaticArrayView<Uuid::Size, Uuid::Type> uuid) const;
		/** @brief Returns `true` if nothing came from any of the players lately, see @ref FindLostConnection() */
		bool HasLostConnection() const;
		/** @brief Clears the restorable state of all retained disconnected peers (e.g., when a new round starts) */
		void ClearDisconnectedPeerStates();
		/** @brief Clears the points of all retained disconnected peers, when they start from zero for everybody */
		void ClearDisconnectedPeerPoints();

		/**
		 * @brief Remembers the suspicion of cheating of a player, so it doesn't get rid of it by connecting again
		 *
		 * The player is recognized by its unique player ID or its IP address, unless many players can share the address. If
		 * it was kicked for cheating repeatedly and @ref ServerConfiguration::AntiCheatBanTimeSecs is set, it can't connect
		 * for that time.
		 */
		void RememberSuspicion(PeerDescriptor& peerDesc, float suspicion, bool kicked);

		/** @brief Returns `true` if there are any inbound connections */
		bool HasInboundConnections() const;

		/**
		 * @brief Changes the configuration file and uses what was changed in it
		 *
		 * @param change			Changes the values, it's given what is in the file right now
		 * @param isRoundAffected	Receives whether the rules of the running round would be different, they're used from the next one
		 *
		 * Everything else of the running configuration stays as it is, also what was changed in it without saving it.
		 */
		ServerConfigResult ChangeConfiguration(Function<void(JsonValue&)>&& change, bool& isRoundAffected);
		/** @brief Sets rules of the next round, they're used once a level is loaded */
		void SetNextRoundOptions(const RoundOptions& round);
		/** @brief Uses the changed rules that wait for the next round, returns `false` if there are none */
		bool ApplyNextRoundOptions();
		/** @brief Forgets the changed rules that wait for the next round, because it has other ones */
		void DiscardNextRoundOptions();
		/** @brief Returns the rules the next round would have, or `nullptr` if they don't differ from the running one */
		const RoundOptions* GetNextRoundOptions() const;
		/** @brief What a reloaded configuration means for the running round, see @ref RefreshServerConfiguration() */
		enum class RefreshResult {
			Failed,			/**< The files can't be read, the current configuration stays */
			RoundUnchanged,	/**< The rules of the round are the same */
			RoundChanged,	/**< The round has other rules */
			RoundRemoved	/**< The round isn't in the playlist anymore, the one after it comes next */
		};

		/** @brief Reloads server configuration from the source file */
		RefreshResult RefreshServerConfiguration();
		/**
		 * @brief Changes admins, the whitelist or bans in the configuration file and applies them right away
		 *
		 * Nothing else of the running configuration changes. Returns `false` if the file can't be read or written.
		 */
		bool ChangeAccess(Function<void(JsonValue&)>&& change);
		/** @brief Returns the administration of the server, or `nullptr` on a client */
		ServerAdministration* GetAdministration() const;
		/** @brief Returns what the administration panel talks to, on a server and on a client */
		std::shared_ptr<AdminClient> GetAdminClient();
		/** @brief Returns `false` if there were too many failed logins from an address lately */
		bool CheckLoginAllowed(StringView address);
		/** @brief Counts a failed login of an address, see @ref CheckLoginAllowed() */
		void ReportFailedLogin(StringView address);
		/** @brief Changes the server name, the other threads read it as well */
		void SetServerName(StringView value);
		/** @brief Changes the welcome message, the other threads read it as well */
		void SetWelcomeMessage(StringView value);
		/** @brief Returns what the server tells about itself, can be called from any thread */
		PublicServerInfo GetPublicServerInfo() const;

		/** @brief Sets status provider */
		void SetStatusProvider(std::weak_ptr<IServerStatusProvider> statusProvider);

		/** @brief Returns the webhook client, or `nullptr` if no webhook is configured */
		std::shared_ptr<WebhookClient> GetWebhook() const;

		/** @brief On a client, returns `true` if the server offered a script for the level, a client runs no other one */
		bool IsLevelScriptOffered() const;
		/** @brief On a client, sets whether the server offered a script for the level it loads next */
		void SetLevelScriptOffered(bool value);

		/**
		 * @brief Creates a default server configuration from the default template file
		 *
		 * This method reads a JSON configuration file described in @ref ServerConfiguration. If the JSON
		 * contains a @cpp "$include" @ce directive, it recursively loads the referenced files.
		 */
		static ServerConfiguration CreateDefaultServerConfiguration();
		
		/**
		 * @brief Loads a server configuration from the specified file
		 *
		 * This method reads a JSON configuration file described in @ref ServerConfiguration. If the JSON
		 * contains a @cpp "$include" @ce directive, it recursively loads the referenced files.
		 */
		static ServerConfiguration LoadServerConfigurationFromFile(StringView path);
		/**
		 * @brief Overrides the per-round rules of the configuration with the values of a playlist entry
		 *
		 * The level is up to the caller.
		 */
		static void ApplyPlaylistEntry(ServerConfiguration& serverConfig, const PlaylistEntry& playlistEntry);

		/** @brief Converts @ref MpGameMode to the string representation */
		static StringView GameModeToString(MpGameMode mode);
		/** @brief Converts the non-localized string representation back to @ref MpGameMode */
		static MpGameMode StringToGameMode(StringView value);
		/**
		 * @brief Removes text formatting, control characters and invalid sequences from a text of a remote peer
		 *
		 * Otherwise a player could imitate messages of the server or of other players.
		 */
		static String SanitizeText(StringView text);
		/** @brief Converts UUID to the string representation */
		static String UuidToString(StaticArrayView<Uuid::Size, Uuid::Type> uuid);
		/** @brief Returns name of the directory that keeps the files of a server, see @ref GetDownloadedAssetPath() */
		static String GetServerDirectoryName(StaticArrayView<Uuid::Size, Uuid::Type> serverId);
		/**
		 * @brief Returns where a file downloaded from a server is stored
		 *
		 * On MS-DOS, a name that doesn't fit 8.3 is replaced by a hash of it, keeping its extension.
		 */
		static String GetDownloadedAssetPath(StaticArrayView<Uuid::Size, Uuid::Type> serverId, StringView path);

		/** @brief Version of the transport a client connects with and a server lets in, see @ref AcceptServerPeer() */
		static constexpr std::uint32_t TransportProtocolVersion = 1;
		/** @brief Longest name of a player in bytes */
		static constexpr std::uint32_t MaxPlayerNameLength = ConnectionHandshake::MaxPlayerNameLength;

		/**
		 * @brief Decides whether a peer that connects to the server is let in, as every server does
		 *
		 * Checks the version of the transport the client connects with and whether the server is full. Meant to be
		 * called from @ref INetworkHandler::OnPeerConnected() of a server.
		 */
		ConnectionResult AcceptServerPeer(const Peer& peer, std::uint32_t clientData);
		/**
		 * @brief Handles what every server handles before its level handler, called from @ref INetworkHandler::OnPacketReceived()
		 *
		 * Decrypts the packet if it's encrypted, @p packetType and @p data are then replaced and @p buffer keeps the data.
		 * Answers a ping and authenticates a peer --- the protocol version, the identity and the name of the player, bans,
		 * the whitelist, the password and the 3rd party authentication --- and gives a player that reconnects back what it
		 * had. Returns `true` if the packet was handled completely (answered, or the peer was kicked), `false` if the level
		 * handler should have it too.
		 */
		bool HandleServerPacket(const Peer& peer, std::uint8_t& packetType, ArrayView<const std::uint8_t>& data, Array<std::uint8_t>& buffer);

		/** @brief On a client, sets the ID of the server to connect to, any other one is refused */
		void SetExpectedServerId(const Uuid& serverId);
		/** @brief On a client, starts the handshake with a server, returns `false` if there's no source of random data */
		bool SendHello(const Peer& peer);
		/**
		 * @brief On a client, verifies the server by its answer and authenticates the player
		 *
		 * Returns @ref Reason::Unknown if the authentication was sent, otherwise why the client has to leave the server.
		 */
		Reason HandleHelloResponse(const Peer& peer, ArrayView<const std::uint8_t> data, const AuthRequest& request);
		/**
		 * @brief On a client, decrypts a packet of the server if it's encrypted
		 *
		 * The arguments are replaced as in @ref HandleServerPacket(). Returns `false` if the packet has to be dropped.
		 */
		bool DecryptPacketFromServer(std::uint8_t& packetType, ArrayView<const std::uint8_t>& data, Array<std::uint8_t>& buffer);
		/**
		 * @brief On a client, returns the server the player has to confirm before anything is sent to it
		 *
		 * If another server was at a typed address the last time, @ref HandleHelloResponse() returns
		 * @ref Reason::ServerIdentityMismatch. The client can connect again after @ref KnownServers::SetIdentity(). Returns `false`
		 * if the client left the server for any other reason.
		 */
		bool TryGetUnconfirmedServer(UnconfirmedServer& server) const;
		/** @brief On a client, returns what the player should be told about the connection, only for the first time */
		ConnectionNotices TakeConnectionNotices();
		/**
		 * @brief On a client, asks the server for the rights of an admin
		 *
		 * With an empty password, the player gets the rights its ID gives it. The password never leaves the device. Returns
		 * `false` if the request can't be sent.
		 */
		bool LoginAsAdmin(StringView password);
		/** @brief On a client, gives up the rights of an admin, also for the next connections */
		void LogoutAsAdmin();
		/**
		 * @brief On a client, handles @ref ServerPacketType::AdminResponse on the main thread
		 *
		 * Returns `true` if the rights of the player changed or should have, @p result is then why.
		 */
		bool HandleAdminResponse(ArrayView<const std::uint8_t> data, AdminLoginResult& result);

	protected:
#ifndef DOXYGEN_GENERATING_OUTPUT
		using NetworkManagerBase::CreateServer;
#endif

		ConnectionResult OnPeerConnected(const Peer& peer, std::uint32_t clientData) override;
		void OnPeerDisconnected(const Peer& peer, Reason reason) override;

	private:
		std::unique_ptr<ServerConfiguration> _serverConfig;
		std::unique_ptr<RoundOptions> _nextRoundOptions;		// Server: see GetNextRoundOptions()
		std::unique_ptr<ServerDiscovery> _discovery;
		std::unique_ptr<ServerAdministration> _administration;	// Server: see GetAdministration()
		std::shared_ptr<AdminClient> _adminClient;				// See GetAdminClient(), created when it's needed
		std::shared_ptr<WebhookClient> _webhook;
		HashMap<Peer, std::shared_ptr<PeerDescriptor>> _peerDesc;
		struct SuspicionRecord {
			String UniquePlayerID;
			String Network;
			float Suspicion = 0.0f;
			TimeStamp Since;
			std::uint32_t KickCount = 0;
			TimeStamp KickedSince;
		};

		SmallVector<SuspicionRecord, 0> _suspicionRecords;	// Players suspected of cheating, the most recent last
		HashMap<String, std::shared_ptr<PeerDescriptor>> _disconnectedPeers; // Retained for reconnect, keyed by unique player ID
		mutable Spinlock _lock;
		// Held while a packet is encrypted and queued, so packets go out in the order they were encrypted in; never taken with another lock held
		Spinlock _secureLock;
		std::unique_ptr<IdentityKey> _serverKey;		// Server: proves the identity of the server
		std::shared_ptr<SecureChannel> _serverChannel;	// Client: to the server
		Array<std::uint8_t> _hello;						// Client: what was sent to the server in the handshake
		Uuid _expectedServerId;							// Client: see SetExpectedServerId()
		Uuid _unconfirmedServerId;						// Client: see TryGetUnconfirmedServer()
		bool _hasExpectedServerId;
		bool _hasUnconfirmedServer;
		ConnectionNotices _connectionNotices;			// Client: see TakeConnectionNotices()
		IdentityPublicKey _serverPublicKey;				// Client: of the server it's connected to
		IdentitySeed _pendingAdminSeed;					// Client: from the password the server didn't confirm yet
		bool _hasPendingAdminSeed;
		bool _wantsAdminLogin;							// Client: the player asked for it and the server didn't answer yet
		String _endpoint;								// Client: what the client connects to, as the player typed it
		std::uint16_t _defaultPort;
		ConnectionLimiter _connectionLimiter;			// Server: guarded by `_lock`
		std::uint32_t _lastClientID;
		bool _levelScriptOffered;	// Client: see IsLevelScriptOffered()
#if defined(WITH_THREADS)
		SmallVector<Thread, 0> _threads;				// Server: see AddThread()
#endif

		String OnOverrideContentPath(StringView path);

		// Whether packets of the type have to be encrypted, they're refused if they come as they are
		static bool IsSecurePacket(bool fromServer, std::uint8_t packetType);
		bool SendSecure(const Peer& peer, const std::shared_ptr<SecureChannel>& channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data);
		static bool DecryptPacket(bool fromServer, SecureChannel* channel, std::uint8_t& packetType, ArrayView<const std::uint8_t>& data, Array<std::uint8_t>& buffer);
		void HandleHello(const Peer& peer, ArrayView<const std::uint8_t> data);
		// Returns `true` if the peer was authenticated
		bool HandleAuth(const Peer& peer, ArrayView<const std::uint8_t> data);
		// Kicks everybody the current configuration bans
		void KickBannedPeers();

		// Number of players the limit of the server applies to, call it with `_lock` held
		std::uint32_t CountPlayers() const;
		// Whether nothing came from the peer lately
		static bool IsConnectionLost(const PeerDescriptor& peerDesc);
		// Returns the network of the address to recognize a player by, empty if many players can share it
		static String GetSuspectNetwork(StringView address);
		// Limits how much a single peer can send, returns `false` if the packet should be dropped
		bool CheckPacketRate(const Peer& peer, std::size_t size);
		// Returns the record of the player ID, or `nullptr` if there's none, _lock has to be held
		SuspicionRecord* FindSuspicionRecord(StringView uniquePlayerId);
		// Applies what is remembered about a player that connects, returns `false` if it's temporarily banned
		bool RestoreSuspicion(PeerDescriptor& peerDesc, StringView uniquePlayerId, bool isAdmin);

		// Whether a disconnect for this reason removed the player from the game, which drops the progression
		// retained for a reconnect
		static bool IsKickedOff(Reason reason);

		// What of a reloaded configuration is used
		enum class ReloadScope {
			AccessLists,	// Only who has access and who doesn't
			Changes,		// Also what the files say differently than the last time
			Everything		// Also what was changed only in the running configuration
		};

		// Loads the files again, returns `nullptr` if anything of what the current configuration holds could be lost
		std::shared_ptr<SavedConfiguration> ReloadConfigurationFiles() const;
		// Changes the running configuration, returns whether the rules of the running round would be different
		bool ApplySavedConfiguration(std::shared_ptr<SavedConfiguration>&& saved, ReloadScope scope, bool* isEntryFound = nullptr);
		// Replaces the variables of the welcome message
		static String FillWelcomeMessage(StringView value, StringView serverName);
		// Loads the configuration, the default one if the files can't be read, returns `false` then
		static bool LoadSavedConfiguration(StringView path, SavedConfiguration& saved, ArrayView<const AdminGroup> knownGroups);
		// Puts a reloaded playlist into the running configuration, so that the running entry stays the running one if it's still there
		static bool ReplacePlaylist(const ServerConfiguration& previous, ServerConfiguration& serverConfig, const ServerConfiguration& reloaded);
		static void VerifyServerConfiguration(ServerConfiguration& serverConfig);
	};
}

#endif