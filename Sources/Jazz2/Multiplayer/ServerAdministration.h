#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "AccessEntry.h"
#include "AdminProtocol.h"
#include "AdminRights.h"
#include "Announcement.h"
#include "PacketTypes.h"
#include "PeerDescriptor.h"
#include "../../nCine/Base/HashMap.h"

#include <memory>

#include <Containers/Array.h>
#include <Containers/Function.h>

namespace Jazz2::Multiplayer
{
	class NetworkManager;
	class LevelCatalog;
#if defined(WITH_LEVEL_PACKS)
	class LevelPackTasks;
#endif
	struct RoundOptions;
	struct ServerConfiguration;

	/** @brief Result of a change of admin groups, see @ref ServerAdministration */
	enum class AdminGroupResult : std::uint8_t
	{
		Success,			/**< The change was saved and is used from now on */
		InvalidName,		/**< The name is too long, or it's a name of a right */
		AlreadyExists,		/**< There's already a group with the same name */
		NotFound,			/**< There's no group with the name */
		NotSaved,			/**< The configuration file can't be written */
		Unavailable,		/**< A password can't be created on this device */
		Yourself			/**< The admin would lose the own rights */
	};

	/** @brief Result of a ban, mute or their removal, see @ref ServerAdministration */
	enum class AccessResult : std::uint8_t
	{
		Success,			/**< The change is used from now on, and it was saved if it should last */
		InvalidAddress,		/**< The text isn't an address nor a range of them */
		Yourself,			/**< The admin would be affected too */
		MoreRights,			/**< An admin with rights the acting one doesn't have would be affected */
		NotFound,			/**< There's nothing to remove */
		NotSaved			/**< The configuration file can't be written */
	};

	/** @brief Who does something as an admin */
	struct AdminActor
	{
		/** @brief Name shown to others and written to the configuration */
		String Name;
		/** @brief What the admin is allowed to do */
		AdminRights Rights;
		/** @brief ID of the admin, empty on the console of the server */
		String UniquePlayerId;
	};

	/** @brief Player who left the server lately */
	struct RecentPlayer
	{
		/** @brief Name */
		String Name;
		/** @brief Unique player ID */
		String UniquePlayerId;
		/** @brief Address the player was connected from */
		String Address;
		/** @brief When the player left */
		DateTime LeftTime;
		/** @brief Whether the player was logged in with a password of an admin group */
		bool HasAdminKey;
		/** @brief Public key derived from the password, only with @ref HasAdminKey */
		IdentityPublicKey AdminKey;
	};

	/** @brief What @ref ServerAdministration needs of the level that is being played */
	class IAdministrationHost
	{
	public:
		virtual ~IAdministrationHost() = default;

		/** @brief Kills a player without counting a death, returns `false` if it isn't in the game */
		virtual bool KillPlayer(PeerDescriptor& peerDesc) = 0;
		/** @brief Moves a player to another team, returns `false` if it's not possible */
		virtual bool MovePlayerToTeam(PeerDescriptor& peerDesc, std::uint8_t team) = 0;
		/** @brief Locks the camera of spectators onto a player, or releases it with `nullptr`, returns `false` if the player isn't in the game */
		virtual bool FocusSpectatorsOn(const PeerDescriptor* peerDesc) = 0;
		/** @brief Sends a message of an admin only to one player */
		virtual void SendAdminMessage(const Peer& peer, StringView adminName, StringView message) = 0;
		/** @brief Shows a message to everybody */
		virtual void ShowAnnouncement(StringView message, bool isAlert) = 0;
		/** @brief Fills in what is known about the level and the round */
		virtual void FillOverview(AdminOverview& overview) = 0;
		/** @brief Fills in what is known about a player in the level */
		virtual void FillPlayer(const PeerDescriptor& peerDesc, AdminPlayer& player) = 0;
		/** @brief Returns the number of teams, or zero if the game mode has none */
		virtual std::uint8_t GetTeamCountForAdmins() = 0;
		/** @brief Fills in what is known about the running round */
		virtual void FillRound(AdminRound& round) = 0;
		/** @brief Changes rules that can be changed in a running round */
		virtual void UpdateRoundOptions(const RoundOptions& round) = 0;
		/** @brief Starts the round again, or with another level if there's any, returns `false` if the level doesn't exist */
		virtual bool RestartRound(StringView levelName) = 0;
		/** @brief Moves to the next entry of the playlist, or to the next level, returns `false` if there's none */
		virtual bool StartNextRound() = 0;
		/** @brief Starts the round right away, returns `false` if it already runs or if there aren't enough players */
		virtual bool SkipCountdown() = 0;
		/** @brief Ends the vote of the players, returns `false` if there's none */
		virtual bool CancelPoll() = 0;
		/** @brief Plays an entry of the playlist by its position in the configuration, returns `false` if it's not possible */
		virtual bool PlayPlaylistEntry(std::uint32_t fileIndex) = 0;
		/** @brief Called when the configuration was changed, so players know what they should */
		virtual void OnConfigurationChanged() = 0;
	};

	/**
		@brief Administration of a running server

		Decides what admins are allowed to do, lets them log in and out, and changes their groups. It belongs to
		@ref NetworkManager, so it outlives a level. Except for the static methods, it's used only by the main thread.
	*/
	class ServerAdministration
	{
	public:
		/** @brief Longest name of an admin group in bytes */
		static constexpr std::size_t MaxGroupNameLength = 32;
		/** @brief How many players who left are remembered */
		static constexpr std::size_t MaxRecentPlayers = 50;
		/** @brief How many players can be muted until the server is stopped */
		static constexpr std::size_t MaxSessionMutes = 1000;

		/** @brief Creates a new instance */
		explicit ServerAdministration(NetworkManager& networkManager);
		~ServerAdministration();

		ServerAdministration(const ServerAdministration&) = delete;
		ServerAdministration& operator=(const ServerAdministration&) = delete;

		/** @brief Returns the group with the name, or `nullptr` if there's none, letter case doesn't matter */
		static const AdminGroup* FindGroup(const ServerConfiguration& serverConfig, StringView name);
		/** @brief Returns the group with the password the key was derived from, or `nullptr` if there's none */
		static const AdminGroup* FindGroupByKey(const ServerConfiguration& serverConfig, const IdentityPublicKey& key);
		/**
		 * @brief Returns what a player is allowed to do
		 *
		 * @param serverConfig		Configuration of the server
		 * @param uniquePlayerId	ID of the player, empty if the player doesn't want the rights the ID gives it
		 * @param adminKey			Key derived from the password the player logged in with, `nullptr` if there's none
		 */
		static AdminRights ResolveRights(const ServerConfiguration& serverConfig, StringView uniquePlayerId, const IdentityPublicKey* adminKey);
		/** @brief Returns what a connected peer is allowed to do by its ID and by the password it logged in with */
		static AdminRights ResolveRights(const ServerConfiguration& serverConfig, const PeerDescriptor& peerDesc);

		/** @brief Returns `true` if the player doesn't have any right the acting admin lacks, otherwise the admin can't act against it */
		static bool CanActAgainst(AdminRights rights, const PeerDescriptor& peerDesc);
		/** @overload */
		static bool CanActAgainst(AdminRights rights, AdminRights otherRights);
		/** @brief Returns the ban of a player, or `nullptr` if there's none */
		static const AccessEntry* FindPlayerBan(const ServerConfiguration& serverConfig, StringView uniquePlayerId, DateTime now);
		/** @brief Returns the ban of an address, or `nullptr` if there's none */
		static const BannedAddress* FindAddressBan(const ServerConfiguration& serverConfig, StringView address, DateTime now);
		/** @brief Returns the ID of the player of a connected peer in the string representation */
		static String GetPlayerId(const PeerDescriptor& peerDesc);
		/** @brief Parses an ID of a player, returns `false` if it isn't one, letter case doesn't matter */
		static bool TryParsePlayerId(StringView value, String& uniquePlayerId);

		/** @brief Tells a peer that has just joined what it's allowed to do */
		void OnPeerJoined(const Peer& peer, PeerDescriptor& peerDesc);
		/** @brief Handles @ref ClientPacketType::AdminRequest */
		void HandleRequest(const Peer& peer, ArrayView<const std::uint8_t> data);
		/** @brief Gives connected admins the rights they have by the current configuration, called after it changes */
		void UpdateRights();

		/** @brief Remembers a player who has just left */
		void OnPeerLeft(const PeerDescriptor& peerDesc);
		/** @brief Returns players who left lately, the last one is at the end */
		ArrayView<const RecentPlayer> GetRecentPlayers() const;

		/** @brief Bans a player, who doesn't have to be connected */
		AccessResult BanPlayer(const AdminActor& actor, StringView uniquePlayerId, const AccessEntry& entry);
		/** @brief Bans an address or a range of them */
		AccessResult BanAddress(const AdminActor& actor, StringView range, const AccessEntry& entry);
		/**
		 * @brief Removes a ban by ID, address, range or name of the player
		 *
		 * @p removed is what was removed. If an address is only a part of a banned range, nothing is removed and it's the range.
		 */
		AccessResult Unban(const AdminActor& actor, StringView value, String& removed);
		/** @brief Doesn't let a player write messages, without @ref AccessEntry::Until only until the server is stopped */
		AccessResult MutePlayer(const AdminActor& actor, StringView uniquePlayerId, const AccessEntry& entry);
		/** @brief Lets a player write messages again */
		AccessResult UnmutePlayer(const AdminActor& actor, StringView uniquePlayerId);
		/** @brief Returns why a player can't write messages, or `nullptr` if it can */
		const AccessEntry* FindMute(StringView uniquePlayerId) const;

		/** @brief Returns announcements waiting to be shown */
		AnnouncementScheduler& GetAnnouncements();
		/** @brief Plans announcements of the current configuration, called after it changes */
		void UpdateAnnouncements();

		/** @brief Sets the level being played, @p reference tells whether it still exists */
		void SetHost(IAdministrationHost* host, std::weak_ptr<void> reference);
		/** @brief Sends the data of open pages to admins, called in every frame */
		void Update();
		/** @brief Sends the data of a page right away to everybody who has it open */
		void RefreshPage(AdminPage page);
		/** @brief Called when an admin opens a page, so it shows what is on the disk right now */
		void OnPageOpened(AdminPage page);
		/** @brief Fills in the data of a page, only what the rights allow to see, the configuration only if it's not @p knownRevision */
		void FillSnapshot(AdminPage page, AdminRights rights, std::uint64_t knownRevision, AdminSnapshot& snapshot);
		/** @brief Does what an admin asked for, @p output is what only the admin should see, e.g., a new password */
		AdminActionResult Execute(const AdminActor& actor, const AdminAction& action, String& output);
		/** @brief Returns who the peer is as an admin */
		static AdminActor GetActor(const PeerDescriptor& peerDesc);

		/** @brief Saves the current playlist under a name */
		AdminActionResult SaveCurrentPlaylist(const AdminActor& actor, StringView name);
		/** @brief Replaces the playlist in the configuration by a saved one */
		AdminActionResult LoadPreset(const AdminActor& actor, StringView name);

#if defined(WITH_LEVEL_PACKS) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Returns what installs level packs */
		LevelPackTasks& GetLevelPackTasks();
		/** @brief Removes a level pack, but not the one that is being played */
		AdminActionResult RemoveLevelPack(const AdminActor& actor, StringView id);
#endif

		/** @brief Writes what an admin did into the log of admins */
		void LogAction(const AdminActor& actor, StringView action);

		/** @brief Adds a group with a new random password */
		AdminGroupResult AddGroup(StringView name, AdminRights rights, String& password);
		/** @brief Gives a group a new random password, everybody else who logged in with the previous one is logged out */
		AdminGroupResult ResetGroupPassword(const AdminActor& actor, StringView name, String& password);
		/** @brief Removes a group and players listed in it, everybody who logged in with its password is logged out */
		AdminGroupResult RemoveGroup(const AdminActor& actor, StringView name);
		/** @brief Renames a group and changes its rights, those who are logged in by it stay logged in */
		AdminGroupResult EditGroup(StringView name, StringView newName, AdminRights rights);

	private:
		struct ActionRequest {
			Peer Sender;
			std::shared_ptr<PeerDescriptor> SenderDesc;	// Another player can get the same peer later
			Array<std::uint8_t> Data;
		};

		NetworkManager& _networkManager;
		HashMap<String, AccessEntry> _sessionMutes;		// Not saved, only until the server is stopped
		SmallVector<RecentPlayer, 0> _recentPlayers;
		AnnouncementScheduler _announcements;
		IAdministrationHost* _host;						// Valid only as long as the reference is, see GetHost()
		std::weak_ptr<void> _hostReference;
		SmallVector<ActionRequest, 0> _requests;		// Actions waiting to be done, see Update()
		std::unique_ptr<LevelCatalog> _levels;			// Created when it's needed
		String _configText;								// See UpdateConfigText()
		bool _isConfigUnreadable;
		std::uint64_t _configRevision;
		SmallVector<String, 0> _missingLevels;			// Of the playlist, see FindMissingLevels()
		std::uint64_t _missingLevelsMs;
		SmallVector<String, 0> _endpoints;				// See UpdateEndpoints()
		std::uint64_t _endpointsMs;
		SmallVector<AdminPreset, 0> _presets;			// See UpdatePresets()
		std::uint64_t _presetsMs;
#if defined(WITH_LEVEL_PACKS)
		std::unique_ptr<LevelPackTasks> _levelPacks;	// Created when it's needed
#endif

		IAdministrationHost* GetHost() const;
		std::shared_ptr<PeerDescriptor> FindConnectedPlayer(StringView uniquePlayerId, Peer& peer);
		String GetKnownName(StringView uniquePlayerId);
		void ExecuteRequest(const Peer& peer, PeerDescriptor& peerDesc, ArrayView<const std::uint8_t> data);
		void SendResult(const Peer& peer, const PeerDescriptor& peerDesc, std::uint32_t number, AdminActionResult result, StringView output);
		void SendSnapshot(const Peer& peer, PeerDescriptor& peerDesc, AdminPage page);
		void FillPlayers(AdminRights rights, AdminSnapshot& snapshot);
		void FillBans(AdminSnapshot& snapshot);
		void FillAdmins(AdminSnapshot& snapshot);
		static void FillLog(AdminSnapshot& snapshot);
		void FillRound(bool withOptions, AdminSnapshot& snapshot);
		void FillAnnouncements(AdminSnapshot& snapshot);
		// Reads the configuration files, so admins see what is really there, without anything secret
		void UpdateConfigText();
		void FindMissingLevels();
		void UpdateEndpoints();
		void UpdatePresets(bool isChanged);
		// Actions with a part of the configuration
		AdminActionResult ChangeConfig(const AdminActor& actor, StringView text, String& output);
		AdminActionResult ChangeRound(const AdminActor& actor, StringView levelName, StringView text);
		AdminActionResult ExecutePresetAction(const AdminActor& actor, const AdminAction& action, String& output);
#if defined(WITH_LEVEL_PACKS)
		AdminActionResult ExecutePackAction(const AdminActor& actor, const AdminAction& action);
		void OnLevelPacksChanged();
#endif
		static String GetLogPath();
		// Where the log goes once it's too large
		static String GetOldLogPath();

		// Returns why the admin can't act against the players the predicate selects by ID and address, also those who left lately
		AccessResult CheckTargets(const AdminActor& actor, Function<bool(StringView, StringView)>&& predicate);
		// The same for a single player, who doesn't have to be known at all
		AccessResult CheckTarget(const AdminActor& actor, StringView uniquePlayerId);
		AdminActionResult EditAccess(const AdminActor& actor, AdminListItem::Kind kind, StringView key, const AdminEntryEdit& edit);
		AdminActionResult EditAdmin(const AdminActor& actor, AdminListItem::Kind kind, StringView key, const AdminEntryEdit& edit);
		AdminActionResult RemoveAdmin(const AdminActor& actor, StringView uniquePlayerId);
		// Returns IDs of players listed with the name of a group instead of rights of their own
		void GetGroupMembers(StringView groupName, SmallVectorImpl<String>& uniquePlayerIds) const;
		// Whether the admin could still manage admins with the changed groups and listed admins
		bool WouldStayAdmin(const AdminActor& actor, Function<void(ServerConfiguration&)>&& change);
		// Changes the file and drops what already ended in it
		bool ChangeAccess(Function<void(JsonValue&)>&& change);
		// Removes an entry, also one that comes from an included file
		bool RemoveEntry(StringView list, StringView key, Function<bool()>&& isStillThere);
		void Login(const Peer& peer, PeerDescriptor& peerDesc, ArrayView<const std::uint8_t> data);
		void ApplyRights(const Peer& peer, PeerDescriptor& peerDesc, AdminLoginResult result);
		void SendStatus(const Peer& peer, const PeerDescriptor& peerDesc, AdminLoginResult result);
		// Creates a password and the key the configuration keeps instead of it
		static bool CreateGroupPassword(String& password, String& key);
	};
}

#endif
