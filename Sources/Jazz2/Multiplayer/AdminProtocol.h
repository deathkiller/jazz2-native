#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "AdminRights.h"

#include <Containers/ArrayView.h>
#include <Containers/SmallVector.h>
#include <Containers/String.h>
#include <IO/MemoryStream.h>

using namespace Death::Containers;
using namespace Death::IO;

namespace Jazz2::Multiplayer
{
	/** @brief Page of the administration panel, the server sends only data of the one that is open */
	enum class AdminPage : std::uint8_t
	{
		None,			/**< The panel is closed */
		Overview,		/**< State of the server */
		Players,		/**< Connected players and those who left lately */
		Bans,			/**< Bans, mutes and the whitelist */
		Log,			/**< What admins did */
		Admins,			/**< Admin groups and listed admins */
		Round,			/**< The running round */
		Playlist,		/**< Playlist of the server and saved ones */
		Options,		/**< Options of the server */
		Announcements,	/**< Messages the server shows by itself */
		Packs,			/**< Installed level packs */

		Count			/**< Count of pages */
	};

	/** @brief What an admin does from the panel */
	enum class AdminActionType : std::uint8_t
	{
		None,				/**< Nothing */

		Message,			/**< Sends a message only to the player */
		Mute,				/**< Doesn't let the player write messages */
		Unmute,				/**< Lets the player write messages again */
		SetTeam,			/**< Moves the player to another team */
		Kill,				/**< Kills the player */
		Kick,				/**< Disconnects the player */
		FocusSpectators,	/**< Locks the camera of all spectators onto the player, or releases it if there's no target */
		Announce,			/**< Shows a message to everybody */
		BanPlayer,			/**< Bans the player by ID */
		BanAddress,			/**< Bans an address or a range of them, which is the target */
		Unban,				/**< Removes a ban, the target is an ID, an address or a range */
		AddToWhitelist,		/**< Adds the player to the whitelist */
		RemoveFromWhitelist,	/**< Removes the player from the whitelist */
		EditAccess,			/**< Changes a ban, a mute or an entry of the whitelist, the target is its key, the value is @ref AdminListItem::Kind, the data are @ref AdminEntryEdit */
		AddGroup,			/**< Adds an admin group, which is the target, the text are its rights */
		ResetGroupPassword,	/**< Gives an admin group a new password */
		RemoveGroup,		/**< Removes an admin group and those listed in it */
		EditAdmin,			/**< Changes an admin group or an admin listed by ID, described as in @ref EditAccess, without a target it adds a listed admin */
		RemoveAdmin,		/**< Removes an admin listed by ID */
		LogOutAdmin,		/**< Takes the rights from a connected admin until it logs in again */
		ChangeConfig,		/**< Changes the configuration file, the text is described by @ref ServerConfigChanges */
		ChangeRound,		/**< Changes rules of the running round, the text is an object with the options, the target is another level or nothing */
		RestartRound,		/**< Starts the round again, with the rules changed in the configuration meanwhile */
		NextRound,			/**< Moves to the next entry of the playlist, or to the next level */
		SkipCountdown,		/**< Starts the round right away */
		CancelPoll,			/**< Ends the vote of the players */
		PlayEntry,			/**< Plays an entry of the playlist, the target is its position in the configuration, the text is its level */
		GetLevels,			/**< Returns all levels of the server, see @ref AdminLevel */
		GetLevelInfo,		/**< Returns details of a level, which is the target, see @ref AdminLevelInfo */
		GetPreset,			/**< Returns a saved playlist, which is the target */
		SavePreset,			/**< Saves the text as a playlist with the name, an existing one is replaced only with a non-zero value */
		RenamePreset,		/**< Renames a saved playlist, the text is the new name */
		RemovePreset,		/**< Removes a saved playlist */
		InstallPack,		/**< Installs a level pack from an archive on the server, the target is its name */
		RemovePack,			/**< Removes a level pack, the target is its identifier */
		CancelPackTask,		/**< Cancels the upload or the installation of a level pack that is running */
		GetMutators,		/**< Returns all mutators of the server, see @ref AdminMutator */

		Count				/**< Count of actions */
	};

	/** @brief Result of an action of an admin */
	enum class AdminActionResult : std::uint8_t
	{
		Success,			/**< It was done */
		NotAllowed,			/**< The admin doesn't have the right */
		NotFound,			/**< The target isn't there anymore */
		Invalid,			/**< The target or the text isn't valid */
		Yourself,			/**< The admin would be affected too */
		MoreRights,			/**< An admin with rights the acting one doesn't have would be affected */
		AlreadyExists,		/**< There's already something with the same name */
		NotSaved,			/**< The configuration file can't be written */
		Unavailable,		/**< It isn't possible right now, or on this device */
		Conflict,			/**< Somebody else changed the same thing meanwhile */
		NotReady,			/**< It takes a while, the same request has to be sent again */
		InUse,				/**< It's a part of the level that is being played */
		Busy,				/**< Another level pack is being uploaded, installed or removed */
		Cancelled,			/**< Another admin cancelled it */

		Count				/**< Count of results */
	};

	/** @brief Action of an admin with its parameters */
	struct AdminAction
	{
		/** @brief Longest target in bytes */
		static constexpr std::uint32_t MaxTargetLength = 128;
		/** @brief Longest text in bytes */
		static constexpr std::uint32_t MaxTextLength = 500;
		/** @brief Longest text in bytes of actions that carry a part of the configuration, a server takes packets of up to 256 kB */
		static constexpr std::uint32_t MaxDataLength = 240 * 1024;

		/** @brief What to do */
		AdminActionType Type;
		/** @brief ID of a player, address, range or name of a group */
		String Target;
		/** @brief Message, reason or rights */
		String Text;
		/** @brief How long it lasts in seconds, zero if it doesn't end */
		std::int64_t DurationSecs;
		/** @brief Team, or whether a message is shown in the middle of the screen */
		std::uint8_t Value;

		/** @brief Creates an action that does nothing */
		AdminAction();
		/** @brief Creates an action */
		AdminAction(AdminActionType type, StringView target, StringView text = {}, std::int64_t durationSecs = 0, std::uint8_t value = 0);

		/** @brief Returns the right the action needs */
		AdminRights GetRequiredRights() const;
		/** @brief Returns `true` if an admin with the rights can do it */
		bool IsAllowed(AdminRights rights) const;
		/** @brief Returns the longest text of the action in bytes */
		std::uint32_t GetMaxTextLength() const;
		/** @brief Writes the action into a packet */
		void Write(MemoryStream& packet) const;
		/** @brief Reads an action from a packet, returns `false` if it's not valid */
		static bool TryRead(MemoryStream& packet, AdminAction& action);
	};

	/** @brief Change of an entry of a list, see @ref AdminActionType::EditAccess and @ref AdminActionType::EditAdmin */
	struct AdminEntryEdit
	{
		/** @brief Special value of @ref DurationSecs, the entry ends when it would have ended */
		static constexpr std::int64_t KeepDuration = -1;

		/** @brief New ID, address, range or name of a group */
		String Key;
		/** @brief New name of the player */
		String Name;
		/** @brief New reason, comment or rights */
		String Text;
		/** @brief How long it lasts from now in seconds, zero if it doesn't end, or @ref KeepDuration */
		std::int64_t DurationSecs;
		/** @brief Name the admin saw, another one means that somebody else changed the entry meanwhile */
		String PreviousName;
		/** @brief Reason, comment or rights the admin saw */
		String PreviousText;

		/** @brief Creates an empty instance */
		AdminEntryEdit();

		/** @brief Converts the change to data that can be sent */
		String ToData() const;
		/** @brief Reads the change from data, returns `false` if they aren't valid */
		static bool TryFromData(StringView data, AdminEntryEdit& edit);
	};

	/** @brief Player on the page @ref AdminPage::Players */
	struct AdminPlayer
	{
		/** @brief Unique player ID */
		String UniquePlayerId;
		/** @brief Name */
		String Name;
		/** @brief Address, empty if the admin can't see it */
		String Address;
		/** @brief Rights of the player as an admin */
		AdminRights Rights;
		/** @brief Number of the player in the level, zero if it doesn't play yet */
		std::uint32_t PlayerIndex;
		/** @brief Team, `UINT8_MAX` if there's none */
		std::uint8_t Team;
		/** @brief Character, @ref PlayerType */
		std::uint8_t Character;
		/** @brief Flags of the state */
		std::uint8_t Flags;
		/** @brief Round trip time in milliseconds */
		std::uint32_t PingMs;
		/** @brief Time without any input in seconds */
		std::uint32_t IdleSecs;
		/** @brief Points of the championship */
		std::uint32_t Points;
		/** @brief Kills in the round */
		std::uint32_t Kills;
		/** @brief Deaths in the round */
		std::uint32_t Deaths;
		/** @brief Health of the player */
		std::uint32_t Health;
		/** @brief Full health of the player */
		std::uint32_t MaxHealth;
		/** @brief Suspicion of the anti-cheat in percents of what a player is kicked for */
		std::uint32_t SuspicionPercent;
		/** @brief How long ago the player left in seconds, only with @ref LeftFlag */
		std::uint32_t LeftSecs;

		/** @brief The player isn't connected anymore */
		static constexpr std::uint8_t LeftFlag = 0x01;
		/** @brief The player plays on the server itself */
		static constexpr std::uint8_t LocalFlag = 0x02;
		/** @brief The player is still loading the level */
		static constexpr std::uint8_t LoadingFlag = 0x04;
		/** @brief The player only watches */
		static constexpr std::uint8_t SpectatorFlag = 0x08;
		/** @brief The player can't write messages */
		static constexpr std::uint8_t MutedFlag = 0x10;

		/** @brief Creates an empty instance */
		AdminPlayer();
	};

	/** @brief Entry of a list on the pages @ref AdminPage::Bans and @ref AdminPage::Admins */
	struct AdminListItem
	{
		/** @brief List the entry belongs to */
		enum class Kind : std::uint8_t
		{
			BannedPlayer,		/**< Banned player */
			BannedAddress,		/**< Banned address or range */
			InvalidAddress,		/**< Banned address that isn't one, nobody is banned by it */
			MutedPlayer,		/**< Muted player */
			Whitelisted,		/**< Player of the whitelist */
			Group,				/**< Admin group */
			Admin,				/**< Admin listed by ID */

			Count				/**< Count of kinds */
		};

		/** @brief List the entry belongs to */
		Kind Type;
		/** @brief ID, address, range or name of a group */
		String Key;
		/** @brief Name of the player, or who is logged in by the group */
		String Name;
		/** @brief Reason, comment or rights */
		String Text;
		/** @brief Who added it */
		String By;
		/** @brief How long it still lasts in seconds, zero if it doesn't end */
		std::int64_t SecsLeft;
		/** @brief Number of connected players it covers, or whether a group has a password */
		std::uint32_t Value;

		/** @brief Creates an empty instance */
		AdminListItem();
	};

	/** @brief What an admin should know about, see @ref AdminWarning */
	enum class AdminWarningType : std::uint8_t
	{
		None,				/**< Nothing */
		IncompleteConfig,	/**< An included configuration file can't be read, what it holds is missing */
		InvalidAddress,		/**< The text isn't a valid address, nobody is banned by it */
		MissingLevel,		/**< The level of the playlist doesn't exist */
		UnreadableConfig,	/**< The configuration file can't be read, the last version of it is shown */

		Count				/**< Count of warnings */
	};

	/** @brief Warning on the page @ref AdminPage::Overview */
	struct AdminWarning
	{
		/** @brief What is wrong */
		AdminWarningType Type;
		/** @brief What it's about */
		String Text;
	};

	/** @brief State of the server on the page @ref AdminPage::Overview */
	struct AdminOverview
	{
		/** @brief Name of the server */
		String ServerName;
		/** @brief Addresses the server is reachable at */
		SmallVector<String, 0> Endpoints;
		/** @brief Version of the server */
		String Version;
		/** @brief Name of the level */
		String LevelName;
		/** @brief Name of the game mode */
		String GameMode;
		/** @brief Path to the configuration file, empty if the admin can't see it */
		String ConfigPath;
		/** @brief What the admin should know about */
		SmallVector<AdminWarning, 0> Warnings;
		/** @brief How long the server runs in seconds */
		std::uint64_t UptimeSecs;
		/** @brief Bytes received since the start, see @ref NetworkManagerBase::GetTraffic() */
		std::uint64_t ReceivedBytes;
		/** @brief Bytes sent since the start */
		std::uint64_t SentBytes;
		/** @brief Time of a frame in microseconds */
		std::uint32_t FrameTimeUs;
		/** @brief Number of players */
		std::uint32_t PlayerCount;
		/** @brief Maximum number of players */
		std::uint32_t MaxPlayerCount;
		/** @brief State of the round */
		std::uint8_t RoundState;
		/** @brief Time left of the state in seconds, zero if there's no limit */
		std::uint32_t RoundSecsLeft;
		/** @brief Position in the playlist from one, zero if it isn't used */
		std::uint32_t PlaylistPosition;
		/** @brief Number of entries of the playlist */
		std::uint32_t PlaylistCount;
		/** @brief Whether the server isn't in the public list of servers */
		bool IsPrivate;

		/** @brief Creates an empty instance */
		AdminOverview();
	};

	/** @brief State of the running round on the pages @ref AdminPage::Round and @ref AdminPage::Playlist */
	struct AdminRound
	{
		/** @brief Name of the level */
		String LevelName;
		/** @brief Rules of the round as a JSON object, only on @ref AdminPage::Round */
		String Options;
		/** @brief The same rules as they're saved in the configuration */
		String SavedOptions;
		/** @brief State of the round */
		std::uint8_t State;
		/** @brief Time left of the state in seconds, zero if there's no limit */
		std::uint32_t SecsLeft;
		/** @brief Position of the running entry in the playlist of the configuration from one, zero if it's not used */
		std::uint32_t PlaylistEntry;
		/** @brief Whether rules changed in the configuration wait for the next round */
		bool HasNextOptions;
		/** @brief Whether the players vote about something */
		bool HasPoll;

		/** @brief Creates an empty instance */
		AdminRound();
	};

	/** @brief Saved playlist on the page @ref AdminPage::Playlist */
	struct AdminPreset
	{
		/** @brief Name */
		String Name;
		/** @brief Number of its entries */
		std::uint32_t EntryCount;
		/** @brief Whether the configuration includes it, so it can't be changed */
		bool IsIncluded;
	};

	/** @brief Announcement waiting to be shown on the page @ref AdminPage::Announcements */
	struct AdminAnnouncement
	{
		/** @brief Message */
		String Message;
		/** @brief How long until it's shown in seconds */
		std::uint32_t SecsLeft;
		/** @brief Whether it's shown only once and isn't in the configuration */
		bool IsOnce;
	};

	/** @brief How the last installation of a level pack ended */
	enum class AdminPackResult : std::uint8_t
	{
		Success,			/**< It's installed */
		Cancelled,			/**< It was cancelled */
		InvalidArchive,		/**< The archive can't be read, or it isn't the one that was sent */
		NoLevels,			/**< The archive has no levels */
		NameConflict,		/**< The archive has two different files of the same name */
		TooLarge,			/**< The archive or a file in it is too large */
		NotSaved,			/**< A file can't be written */
		Unavailable,		/**< Level packs can't be installed right now, or on this device */

		Count				/**< Count of results */
	};

	/** @brief What the server does with a level pack right now */
	enum class AdminPackTask : std::uint8_t
	{
		None,				/**< Nothing */
		Upload,				/**< An admin sends it */
		Install,			/**< It's being installed */

		Count				/**< Count of tasks */
	};

	/** @brief Installed level pack on the page @ref AdminPage::Packs */
	struct AdminPack
	{
		/** @brief Identifier, its levels are named `+<id>/<level>` or `+<id>_<episode>/<level>` */
		String Id;
		/** @brief Title */
		String Title;
		/** @brief Authors, can be empty */
		String Authors;
		/** @brief Size of its files in bytes */
		std::uint64_t Size;
		/** @brief Number of levels */
		std::uint32_t LevelCount;
		/** @brief Number of episodes */
		std::uint32_t EpisodeCount;
		/** @brief Number of files its levels need, but nobody has them */
		std::uint32_t MissingCount;
		/** @brief Number of entries of the playlist with its levels */
		std::uint32_t PlaylistCount;
		/** @brief Whether some of its levels have a script */
		bool HasScripts;
		/** @brief Whether one of its levels is being played */
		bool IsPlayed;

		/** @brief Creates an empty instance */
		AdminPack();
	};

	/** @brief Archive on the server that a level pack can be installed from */
	struct AdminPackArchive
	{
		/** @brief Name of the file */
		String Name;
		/** @brief Size in bytes */
		std::uint64_t Size;
	};

	/** @brief Data of the page @ref AdminPage::Packs */
	struct AdminPackState
	{
		/** @brief Installed level packs */
		SmallVector<AdminPack, 0> Packs;
		/** @brief Archives on the server */
		SmallVector<AdminPackArchive, 0> Archives;
		/** @brief Whether level packs can be installed on the server at all */
		bool IsAvailable;
		/** @brief Largest archive that can be uploaded in bytes, zero if nothing can */
		std::uint64_t MaxUploadSize;
		/** @brief What is being done right now */
		AdminPackTask Task;
		/** @brief Name of the archive it's done with */
		String TaskName;
		/** @brief How much of it is done in percents */
		std::uint8_t TaskPercent;
		/** @brief Number of the last installation that ended, zero if there was none yet */
		std::uint32_t LastNumber;
		/** @brief How it ended */
		AdminPackResult LastResult;
		/** @brief Name of its archive */
		String LastName;

		/** @brief Creates an empty instance */
		AdminPackState();
	};

	/** @brief Step of an upload, see @ref AdminUpload */
	enum class AdminUploadStep : std::uint8_t
	{
		Begin,				/**< The admin wants to send a file */
		Data,				/**< Next part of the file */
		End,				/**< That was all of it */
		Cancel,				/**< The admin doesn't want to send the rest */

		Count				/**< Count of steps */
	};

	/**
		@brief Part of an archive with a level pack sent by an admin

		Data are sent only after the server agreed with the file, and then never much more than what it already has, so other
		packets don't have to wait for them.
	*/
	struct AdminUpload
	{
		/** @brief Largest part of the file in bytes */
		static constexpr std::uint32_t MaxDataSize = 16 * 1024;
		/** @brief Longest name of the file in bytes */
		static constexpr std::uint32_t MaxNameLength = 200;
		/** @brief Size of the hash of the file in bytes, SHA-256 */
		static constexpr std::uint32_t HashSize = 32;

		/** @brief Number of the upload, so answers of a previous one can be told apart */
		std::uint32_t Number;
		/** @brief Step */
		AdminUploadStep Step;
		/** @brief Name of the file without a path, only with @ref AdminUploadStep::Begin */
		String Name;
		/** @brief Size of the file, or where the data belong in it, in bytes */
		std::uint64_t Position;
		/** @brief Data, or the hash of the whole file with @ref AdminUploadStep::End, it belongs to the packet */
		ArrayView<const std::uint8_t> Data;

		/** @brief Creates an empty instance */
		AdminUpload();

		/** @brief Writes it into a packet */
		void Write(MemoryStream& packet) const;
		/** @brief Reads it from a packet, returns `false` if it's not valid */
		static bool TryRead(ArrayView<const std::uint8_t> data, AdminUpload& upload);
	};

	/** @brief Answer of the server to @ref AdminUpload */
	struct AdminUploadStatus
	{
		/** @brief Number of the upload */
		std::uint32_t Number;
		/** @brief Anything else than success ends the upload */
		AdminActionResult Result;
		/** @brief Whether the server has the whole file and began to install it */
		bool IsDone;
		/** @brief How many bytes of the file the server has */
		std::uint64_t ReceivedBytes;

		/** @brief Writes it into a packet */
		void Write(MemoryStream& packet) const;
		/** @brief Reads it from a packet, returns `false` if it's not valid */
		static bool TryRead(MemoryStream& packet, AdminUploadStatus& status);
	};

	/**
		@brief Level or episode of the server, see @ref AdminActionType::GetLevels

		Levels of an episode follow it in the order they're played in, those the episode doesn't lead to come after them.
	*/
	struct AdminLevel
	{
		/** @brief The level has a script */
		static constexpr std::uint8_t ScriptFlag = 0x01;
		/** @brief The episode begins with the level */
		static constexpr std::uint8_t FirstFlag = 0x02;

		/** @brief Name in `<episode>/<level>` format, or `<episode>/` if it's a whole episode or a level pack */
		String Name;
		/** @brief Title of the level */
		String Title;
		/** @brief Flags of the level */
		std::uint8_t Flags;

		/** @brief Returns `true` if it's an episode or a level pack, not a level */
		bool IsEpisode() const {
			return Name.hasSuffix('/');
		}

		/** @brief Writes levels into a text, each on a line of its own */
		static String ToText(ArrayView<const AdminLevel> levels);
		/** @brief Reads levels from a text */
		static void FromText(StringView text, SmallVectorImpl<AdminLevel>& levels);
	};

	/** @brief Mutator of the server, see @ref AdminActionType::GetMutators */
	struct AdminMutator
	{
		/** @brief Name as it's written in the configuration, see @ref MutatorCatalog::NormalizeName() */
		String Name;
		/** @brief Title, empty if it has none */
		String Title;
		/** @brief Description, can be empty */
		String Description;
		/** @brief Title of the level pack it comes from, empty if it doesn't */
		String Source;

		/** @brief Returns the title, or the name of the file */
		StringView GetDisplayName() const;

		/** @brief Writes mutators into a text */
		static String ToText(ArrayView<const AdminMutator> mutators);
		/** @brief Reads mutators from a text */
		static void FromText(StringView text, SmallVectorImpl<AdminMutator>& mutators);
	};

	/** @brief Details of a level of the server, see @ref AdminActionType::GetLevelInfo */
	struct AdminLevelInfo
	{
		/** @brief Largest preview in bytes */
		static constexpr std::uint32_t MaxPreviewSize = 128 * 1024;

		/** @brief Title */
		String Title;
		/** @brief Authors, can be empty */
		String Author;
		/** @brief Main tile set */
		String TileSet;
		/** @brief Music */
		String Music;
		/** @brief Level that follows */
		String NextLevel;
		/** @brief Name of the script, empty if there's none */
		String Script;
		/** @brief Picture of the level as it's stored in it, see @ref Formats::LevelPreview, can be empty */
		String Preview;

		/** @brief Converts the details to data that can be sent */
		String ToData() const;
		/** @brief Reads the details from data, returns `false` if they aren't valid */
		static bool TryFromData(StringView data, AdminLevelInfo& info);
	};

	/**
		@brief Data of one page of the administration panel

		On a server the panel gets it directly, to an admin connected remotely it's sent once a second while the page is open.
	*/
	struct AdminSnapshot
	{
		/** @brief Longest text in bytes, longer ones are cut when written */
		static constexpr std::uint32_t MaxTextLength = 1024;
		/** @brief Most items of any list, the rest is left out when written */
		static constexpr std::uint32_t MaxItems = 2000;
		/** @brief Longest @ref Config in bytes, a longer one isn't sent at all */
		static constexpr std::uint32_t MaxConfigLength = 2 * 1024 * 1024;

		/** @brief Page the data is for, only its members are filled */
		AdminPage Page;
		/** @brief State of the server */
		AdminOverview Overview;
		/** @brief Players */
		SmallVector<AdminPlayer, 0> Players;
		/** @brief Number of teams, zero if there are none */
		std::uint8_t TeamCount;
		/** @brief Bans, mutes and the whitelist, or groups and admins */
		SmallVector<AdminListItem, 0> Items;
		/** @brief Lines of the log of admins, the last one is at the end */
		SmallVector<String, 0> LogLines;
		/** @brief State of the running round */
		AdminRound Round;
		/** @brief Saved playlists */
		SmallVector<AdminPreset, 0> Presets;
		/** @brief Announcements waiting to be shown */
		SmallVector<AdminAnnouncement, 0> Announcements;
		/** @brief Level packs */
		AdminPackState LevelPacks;
		/** @brief Version of @ref Config, zero on pages that don't use it */
		std::uint64_t ConfigRevision;
		/** @brief What the configuration files say, see @ref ServerConfigDraft, empty if the admin already has the same version */
		String Config;

		/** @brief Creates an empty snapshot */
		AdminSnapshot();

		/** @brief Writes the data into a packet */
		void Write(MemoryStream& packet) const;
		/** @brief Reads the data from a packet, returns `false` if it's not valid */
		static bool TryRead(MemoryStream& packet, AdminSnapshot& snapshot);
	};

	/** @brief Returns the right a page needs, on the players page some of the data needs another one */
	AdminRights GetRequiredRights(AdminPage page);
	/** @brief Returns `true` if an admin with the rights can open the page, @ref AdminRights::Spectate alone isn't enough for any */
	bool CanOpenAdminPage(AdminRights rights, AdminPage page);
	/** @brief Returns `true` if the page shows what is in the configuration files */
	bool UsesConfiguration(AdminPage page);
}

#endif
