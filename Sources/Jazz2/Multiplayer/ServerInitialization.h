#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "MpGameMode.h"
#include "../LevelInitialization.h"
#include "../PreferencesCache.h"

#include "../../nCine/Base/HashMap.h"

#include <Containers/SmallVector.h>

using namespace Death::Containers;
using namespace nCine;

namespace Jazz2::Multiplayer
{
	/**
		@brief Playlist entry in @ref ServerConfiguration
		
		Describes a single round in a server's rotation: the level to play and its game mode along with the
		per-round rules (health, time limits, win conditions and similar). Unspecified fields inherit their
		values from the root @ref ServerConfiguration.

		In @ref MpGameMode::Cooperation, an entry with a story level that has a next level set covers the rest of
		its episode: reaching the exit continues with the next level automatically, still with this entry's
		settings, and the next entry is applied only once the episode ends. See @ref ServerConfiguration for details.
	*/
	struct PlaylistEntry
	{
		/** @brief Level name in `<episode>/<level>` format */
		String LevelName;
		/** @brief Game mode */
		MpGameMode GameMode;

		/** @brief Whether reforged gameplay is enabled */
		bool ReforgedGameplay;
		/** @brief Whether players are allowed to climb ledges, inherits @ref ReforgedGameplay if not specified */
		bool AllowLedgeClimb;
		/** @brief Number of teams in team game modes (2-4, ignored in non-team modes) */
		std::uint8_t TeamCount;
		/** @brief Whether teams are automatically rebalanced when they become uneven */
		bool AutoBalanceTeams;
		/** @brief Whether players are allowed to pick/change their own team */
		bool AllowTeamSelection;
		/** @brief Whether players on the same team can damage each other */
		bool FriendlyFire;
		/** @brief Whether every player has limited number of lives, the game ends when only one player remains */
		bool Elimination;
		/** @brief Whether players are recolored to their team color in team modes (forces the primary fur section, ignored in non-team modes) */
		bool ColorizePlayersByTeam;
		/** @brief Initial player health, default is unlimited for Race and Treasure Hunt, otherwise 5 */
		std::int32_t InitialPlayerHealth;
		/** @brief Maximum number of seconds for a game */
		std::uint32_t MaxGameTimeSecs;
		/** @brief Duration of pre-game before starting a round */
		std::uint32_t PreGameSecs;
		/** @brief Duration of invulnerability after (re)spawning */
		std::uint32_t SpawnInvulnerableSecs;
		/** @brief Total number of kills, default is 10 (Battle) */
		std::uint32_t TotalKills;
		/** @brief Total number of laps, default is 3 (Race) */
		std::uint32_t TotalLaps;
		/** @brief Total number of treasure to collect to win (Treasure Hunt); default is 0, which auto-weights the target from the level's treasure */
		std::uint32_t TotalTreasureCollected;
		/** @brief Duration of overtime in seconds, 0 for none, negative for the default of the game mode */
		std::int32_t OvertimeSecs;
		/** @brief Number of lives of every player (Last Rabbit Standing modes) */
		std::uint32_t PlayerLives;
		/** @brief Number of lives of every team (Team Last Rabbit Standing) */
		std::uint32_t TeamLives;
		/** @brief Maximum number of players of a team that can have lives at once (Team Last Rabbit Standing) */
		std::uint32_t MaxTeamPlayersWithLives;
		/** @brief Whether players who join a running round can play, otherwise they're out (Last Rabbit Standing modes) or zombies (Pestilence) */
		bool LateJoinersCanPlay;
		/** @brief Whether all teams start over after a capture (Death Capture The Flag) or a point (Jailbreak), otherwise only the losing ones */
		bool ResetAllTeams;
		/** @brief Whether every shot does 1 more heart of damage */
		bool AmplifyDamage;
		/** @brief Whether an injured player passes the flag or the gems to a nearby teammate with full health */
		bool AllowPassing;
		/** @brief Time after (re)spawning in which a player can't pick up a flag, in seconds */
		std::uint32_t FlagPickupCooldownSecs;
		/** @brief Number of gems a roasted player drops on top of the carried ones (Head Hunters) */
		std::uint32_t ExtraDroppedGems;
		/** @brief Whether dropped gems go straight to the attacker (Head Hunters) */
		bool TransferDroppedGems;
		/** @brief Whether every death by own fault costs a point (a pit always costs an own roast) */
		bool PunishSelfDeaths;
		/** @brief Whether a death by own fault costs the own team a point, otherwise the other teams gain one */
		bool SelfDeathCostsTeamPoint;
		/** @brief Whether roasting a teammate costs the own team a point, otherwise the other teams gain one */
		bool FriendlyFireCostsTeamPoint;
		/**
		 * @brief Whether players bump into each other; if disabled, they all pass through each other
		 *
		 * Only meaningful together with @ref PlayerCollisionSet - left unconfigured, the game mode decides.
		 */
		bool PlayerCollision;
		/**
		 * @brief Whether @ref PlayerCollision was given explicitly
		 *
		 * Unset, players collide in every mode, but teammates pass through each other in team modes without friendly fire,
		 * and players who can't hurt each other in a running round of Roast Tag, Pestilence and Jailbreak. Set, the
		 * configured value wins outright in every mode. Nobody bumps into a blinking player either way.
		 */
		bool PlayerCollisionSet;
		/**
		 * @brief Whether players can stand on top of each other; if disabled, they bump apart on every axis
		 *
		 * Only meaningful together with @ref PlayerStackingSet - left unconfigured, the game mode decides.
		 */
		bool PlayerStacking;
		/**
		 * @brief Whether @ref PlayerStacking was given explicitly
		 *
		 * Unset, stacking is enabled for @ref MpGameMode::Cooperation and for nothing else: standing on a
		 * team-mate helps them reach somewhere, while in a mode where the others are opponents it is a way of
		 * pinning them. Set, the configured value wins outright in every mode. Unset, it's off with @ref PlayerCollision disabled.
		 */
		bool PlayerStackingSet;
		/**
		 * @brief Whether the minimap is available to players
		 *
		 * Only meaningful together with @ref AllowMinimapSet - left unconfigured, the game mode decides.
		 */
		bool AllowMinimap;
		/**
		 * @brief Whether @ref AllowMinimap was given explicitly
		 *
		 * Unset, the minimap is allowed for @ref MpGameMode::Race, @ref MpGameMode::TeamRace and
		 * @ref MpGameMode::Cooperation and for nothing else. Set, the configured value wins outright in every mode.
		 */
		bool AllowMinimapSet;
		/** @brief Whether players may be shown more of the level, see @ref ServerConfiguration::AllowExtendedView */
		bool AllowExtendedView;
		/** @brief Whether @ref AllowExtendedView was given explicitly, see @ref ServerConfiguration::AllowExtendedViewSet */
		bool AllowExtendedViewSet;
	};

	/**
		@brief Server events that can be broadcast to a webhook

		Selects which events are posted to the webhook configured in @ref ServerConfiguration::WebhookUrl.
		Supports a bitwise combination of its member values.
	*/
	enum class WebhookEventType : std::uint32_t
	{
		None = 0,							/**< None */

		ServerLifecycle = 0x01,				/**< Server has been started or stopped */
		PlayerConnected = 0x02,				/**< Player joined the server */
		PlayerDisconnected = 0x04,			/**< Player left the server */
		PlayerKicked = 0x08,				/**< Player was kicked or banned (moderation, idle, cheating) */
		LevelChanged = 0x10,				/**< Level has been loaded (also on playlist advance) */
		RoundStarted = 0x20,				/**< Round countdown finished and the round is running */
		RoundEnded = 0x40,					/**< Round ended with a winner, winning team or draw */
		ChampionshipEnded = 0x80,			/**< A player won the championship (reached the points target) */
		ChatMessages = 0x100,				/**< In-game chat messages */
		PlayerRoasted = 0x200,				/**< Player was roasted (killed by another player or the environment) */
		PlayerLapFinished = 0x400,			/**< Player finished a lap (Race) */
		FlagCaptured = 0x800,				/**< Team captured a flag (Capture The Flag) */

		/** @brief Default set of events used if @cpp "WebhookEvents" @ce is not specified in the configuration */
		Default = ServerLifecycle | PlayerConnected | PlayerDisconnected | PlayerKicked | LevelChanged | RoundEnded | ChampionshipEnded,
		/** @brief All events */
		All = ServerLifecycle | PlayerConnected | PlayerDisconnected | PlayerKicked | LevelChanged | RoundStarted | RoundEnded | ChampionshipEnded | ChatMessages | PlayerRoasted | PlayerLapFinished | FlagCaptured
	};

	DEATH_ENUM_FLAGS(WebhookEventType);

	/**
		@brief Server configuration

		This structure contains the server configuration, which is usually loaded from a file and partially also transferred to connected clients.

		@section Multiplayer-ServerConfiguration-format File format description

		The server configuration is read from a JSON file, which may contain the following fields:
		-   @cpp "$include" @ce : @m_span{m-label m-danger m-flat} string @m_endspan Include configuration from another file by path
			-   If the JSON contains a @cpp "$include" @ce directive, it will load the referenced files recursively, but only once to avoid infinite loops
		-   @cpp "ServerName" @ce : @m_span{m-label m-danger m-flat} string @m_endspan Name of the server
		-   @cpp "ServerAddressOverride" @ce : @m_span{m-label m-danger m-flat} string @m_endspan or @m_span{m-label m-success m-flat} array @m_endspan Address override allows to specify one or more alternate addresses
			-   The addresses are used only in the public list to be able to connect to the server from the outside
			-   IPv4 address, IPv6 address or domain name can be used
			-   It is also possible to specify a different port if it is different from the local port
			-   An array lists alternative addresses the same server can be reached at (e.g. IPv4 and IPv6), clients try them in order
			-   A domain name needs no such list to cover both protocols --- a client resolves it to **every** address it has and tries all of them
		-   @cpp "ServerPassword" @ce : @m_span{m-label m-danger m-flat} string @m_endspan Password to join the server
		-   @cpp "WelcomeMessage" @ce : @m_span{m-label m-danger m-flat} string @m_endspan Message displayed to players upon joining
		-   @cpp "MaxPlayerCount" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Maximum number of players allowed to join
		-   @cpp "MinPlayerCount" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Minimum number of players required to start a round
		-   @cpp "ServerPort" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan UDP port number on which the server runs
		-   @cpp "WsPort" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan WebSocket port number on which server runs
			-   If specified, the server will also listen on this port for WebSocket connections, which can be used by web browsers and other clients that don't support UDP
			-   WebSocket connections have a higher latency and lower performance than UDP, but can be used for better compatibility
		-   @cpp "WsCertPath" @ce : @m_span{m-label m-danger m-flat} string @m_endspan Path to TLS certificate for WebSocket server
		-   @cpp "WsKeyPath" @ce : @m_span{m-label m-danger m-flat} string @m_endspan Path to TLS private key for WebSocket server
			-   If specified, the WebSocket server will use secure connections (wss://) and require clients to support TLS
		-   @cpp "IsPrivate" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether the server is private and hidden in the server list (default is **false**)
		-   @cpp "AllowAssetStreaming" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether clients are allowed to download assets from the server (default is **true**)
		-   @cpp "KickPlayersWithoutScripts" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether clients that don't run level scripts are kicked in a level with a script, otherwise they can only spectate it (default is **false**)
		-   @cpp "RequiresDiscordAuth" @ce : @m_span{m-label m-default m-flat} bool @m_endspan If `true`, the server requires Discord authentication (default is **false**)
			-   Discord authentication requires a running Discord client
			-   Supported platforms are Linux, macOS and Windows, players from other platforms won't be able to join
		-   @cpp "AllowedPlayerTypes" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Bitmask for allowed player types (@cpp 1 @ce - Jazz, @cpp 2 @ce - Spaz, @cpp 4 @ce - Lori)
		-   @cpp "IdleSpectateTimeSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Time in seconds after idle players are moved to spectate mode, @cpp 0 @ce or less to disable (default is **900**, i.e. 15 minutes)
			-   The player is notified and can rejoin from the pause menu at any time
			-   Can be combined with @cpp "IdleKickTimeSecs" @ce, both are measured from the last input, so a player still idle while spectating is kicked later
		-   @cpp "IdleKickTimeSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Time in seconds after idle players are kicked (default is **never**)
		-   @cpp "ReconnectWindowSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Time window in seconds during which a disconnected player can reconnect and resume their progression (weapons, lives, score, gems), @cpp 0 @ce or less to disable (default is **300**, i.e. 5 minutes); a player kicked, banned, or kicked for inactivity or cheating always starts over
		-   @cpp "AllowCheats" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether cheats can be used on the server (default is **false**)
			-   Admins can use cheats in any game mode, other players only in Cooperation
			-   Cheats are applied only to the player that invoked them
		-   @cpp "AntiCheatKick" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether the anti-cheat may kick players who keep sending implausible movement (default is **true**)
			-   Suspicious players are always logged and reported to the server console and admins first, only a sustained pattern leads to a kick
			-   Admins are never kicked by the anti-cheat
		-   @cpp "AdminUniquePlayerIDs" @ce : @m_span{m-label m-primary m-flat} object @m_endspan Map of admin player IDs
			-   Key specifies player ID, value contains privileges
		-   @cpp "WhitelistedUniquePlayerIDs" @ce : @m_span{m-label m-primary m-flat} object @m_endspan Map of whitelisted player IDs
			-   Key specifies player ID, value can contain a user-defined comment
			-   If at least one entry is specified, only whitelisted players can join the server
		-   @cpp "BannedUniquePlayerIDs" @ce : @m_span{m-label m-primary m-flat} object @m_endspan Map of banned player IDs
			-   Key specifies player ID, value can contain a user-defined comment (e.g., reason)
		-   @cpp "BannedIPAddresses" @ce : @m_span{m-label m-primary m-flat} object @m_endspan Map of banned IP addresses
			-   Key specifies IP address, value can contain a user-defined comment (e.g., reason)
		-   @cpp "WebhookUrl" @ce : @m_span{m-label m-danger m-flat} string @m_endspan URL of a webhook to which selected server events are automatically posted
			-   The payload format targets **Discord** webhooks (`https://discord.com/api/webhooks/…`), so server events show up as rich notifications in the linked Discord channel
			-   Multiple servers can post to the same channel --- every notification carries the server name, so the events can be told apart
		-   @cpp "WebhookEvents" @ce : @m_span{m-label m-success m-flat} array @m_endspan List of event names posted to the webhook, see @ref WebhookEventType
			-   Supported values are @cpp "ServerLifecycle" @ce, @cpp "PlayerConnected" @ce, @cpp "PlayerDisconnected" @ce, @cpp "PlayerKicked" @ce, @cpp "LevelChanged" @ce, @cpp "RoundStarted" @ce, @cpp "RoundEnded" @ce, @cpp "ChampionshipEnded" @ce, @cpp "ChatMessages" @ce, @cpp "PlayerRoasted" @ce, @cpp "PlayerLapFinished" @ce, @cpp "FlagCaptured" @ce and @cpp "All" @ce
			-   If not specified, the default set is used (everything except @cpp "RoundStarted" @ce, @cpp "ChatMessages" @ce, @cpp "PlayerRoasted" @ce, @cpp "PlayerLapFinished" @ce and @cpp "FlagCaptured" @ce)
		-   @cpp "ReforgedGameplay" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether reforged gameplay is enabled
			-   Has a higher priority than settings of the player
		-   @cpp "AllowLedgeClimb" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players are allowed to climb ledges (default is the value of @cpp "ReforgedGameplay" @ce)
			-   Players can still disable ledge climbing for themselves, but they can never enable it if the server doesn't allow it
		-   @cpp "RandomizePlaylist" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether to play the playlist in random order
			-   If enabled, the list is shuffled when the server is started and when the end of the list is reached
		-   @cpp "TotalPlayerPoints" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Total points to win the championship, @cpp 0 @ce to disable (default is **50**)
			-   Player can score a maximum of 20 points per round
		-   @cpp "GameMode" @ce : @m_span{m-label m-danger m-flat} string @m_endspan Game mode
			-   @cpp "b" @ce / @cpp "battle" @ce - Battle
			-   @cpp "tb" @ce / @cpp "teambattle" @ce - Team Battle
			-   @cpp "r" @ce / @cpp "race" @ce - Race
			-   @cpp "tr" @ce / @cpp "teamrace" @ce - Team Race
			-   @cpp "th" @ce / @cpp "treasurehunt" @ce - Treasure Hunt
			-   @cpp "tth" @ce / @cpp "teamtreasurehunt" @ce - Team Treasure Hunt
			-   @cpp "ctf" @ce / @cpp "capturetheflag" @ce - Capture The Flag
			-   @cpp "c" @ce / @cpp "coop" @ce / @cpp "cooperation" @ce - Cooperation
			-   @cpp "rt" @ce / @cpp "roasttag" @ce - Roast Tag
			-   @cpp "lrs" @ce / @cpp "lastrabbitstanding" @ce - Last Rabbit Standing
			-   @cpp "xlrs" @ce / @cpp "extendedlastrabbitstanding" @ce - Extended Last Rabbit Standing
			-   @cpp "pest" @ce / @cpp "pestilence" @ce - Pestilence
			-   @cpp "tlrs" @ce / @cpp "teamlastrabbitstanding" @ce - Team Last Rabbit Standing
			-   @cpp "jb" @ce / @cpp "jailbreak" @ce - Jailbreak
			-   @cpp "dctf" @ce / @cpp "deathcapturetheflag" @ce - Death Capture The Flag
			-   @cpp "fr" @ce / @cpp "flagrun" @ce - Flag Run
			-   @cpp "dom" @ce / @cpp "domination" @ce - Domination
			-   @cpp "head" @ce / @cpp "headhunters" @ce - Head Hunters
			-   In the modes that score points, @cpp "TotalKills" @ce is the score to reach
		-   @cpp "TeamCount" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Number of teams in team game modes, clamped to 2-4 (default is **2**)
		-   @cpp "AutoBalanceTeams" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether teams are automatically rebalanced when they become uneven (default is **true**)
		-   @cpp "MaxTeamSizeDiff" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Allowed player-count difference between the largest and smallest team before rebalancing (default is **1**)
		-   @cpp "AllowTeamSelection" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players may pick/change their own team (default is **true**)
		-   @cpp "FriendlyFire" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players on the same team can damage each other, otherwise they also pass through each other by default (default is **false**)
		-   @cpp "AllowMinimap" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether the minimap is available to players
			-   In race modes it shows the track, in other modes the way from the start to the level exit (or the boss) --- a level whose exit can't be reached has no minimap there
			-   Omit it and the game mode decides: the minimap is on for @cpp "Race" @ce, @cpp "TeamRace" @ce and @cpp "Cooperation" @ce and off everywhere else
			-   Give it explicitly and that value wins in every mode
			-   Players can still hide the minimap for themselves, but they can never show it if the server doesn't allow it
		-   @cpp "AllowExtendedView" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players whose display is large enough are shown more of the level, 960x540 instead of 720x405
			-   Omit it and the game mode decides: it's off for @cpp "Cooperation" @ce, whose story levels are made for the smaller view, and on everywhere else
			-   Give it explicitly and that value wins in every mode
			-   The HUD keeps its size, a display wider than 16:9 is never shown more than a 16:9 one
		-   @cpp "ColorizePlayersByTeam" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players are recolored to their team color in team modes, forcing the first 2 character color sections (default is **true**)
		-   @cpp "Elimination" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether elimination mode is enabled
			-   If enabled, a player has a limited number of lives given by @cpp "TotalKills" @ce property
			-   Game ends when only one player remains, or when the conditions of the specified game mode are met
			-   Elimination can be combined with any game mode
		-   @cpp "InitialPlayerHealth" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Initial health of players
			-   If the property is not specified or is less than 1, the player's health is automatically assigned depending on the game mode
			-   Default value for Race and Treasure Hunt is **unlimited**, in other team modes it's **3**, in all other game modes it's **5**
			-   Carrots don't heal above this value, or above the default of the game mode if it's higher
		-   @cpp "MaxGameTimeSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Maximum allowed game time in seconds per level (default is **unlimited**)
		-   @cpp "PreGameSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Pre-game duration in seconds (default is **30** seconds)
			-   Pre-game is skipped in Cooperation
		-   @cpp "SpawnInvulnerableSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Duration of invulnerability after (re)spawning (default is **4** seconds)
			-   Invulnerability is skipped in Cooperation
		-   @cpp "TotalKills" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Number of kills required to win (Battle)
		-   @cpp "TotalLaps" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Number of laps required to win (Race)
		-   @cpp "TotalTreasureCollected" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Amount of treasure required to win (Treasure Hunt)
		-   @cpp "OvertimeSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Duration of overtime in seconds, **0** for none
			-   In Race, the time the remaining players get to finish after the first one does, **0** ends the round as soon as the first player finishes
			-   In other modes, the time a round gets when it runs out of time without a winner, in most modes the HUD then shows the score that wins it
			-   Omit it (or set it to **-1**) and the game mode decides: **60** seconds in Race and Team Race, no overtime everywhere else
			-   Give it explicitly and that value applies in every mode
		-   @cpp "PlayerLives" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Number of lives of every player, 1-100 (default is **5**, Last Rabbit Standing modes)
			-   In Team Last Rabbit Standing, the most lives a player can have
		-   @cpp "TeamLives" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Number of lives of every team, 1-100 (default is **30**, Team Last Rabbit Standing)
		-   @cpp "MaxTeamPlayersWithLives" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Maximum number of players of a team that can have lives at once, 1-32 (default is **16**, Team Last Rabbit Standing)
		-   @cpp "LateJoinersCanPlay" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players who join a running round can play (default is **false**)
			-   Otherwise they're out in Last Rabbit Standing modes and zombies in Pestilence
		-   @cpp "ResetAllTeams" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether all teams start over after a capture in Death Capture The Flag or a point in Jailbreak, otherwise only the losing ones (default is **true**)
		-   @cpp "AmplifyDamage" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether every shot does 1 more heart of damage (default is **false**)
			-   Battle, Team Battle, Roast Tag, Pestilence and the Last Rabbit Standing modes also turn it on in overtime
		-   @cpp "AllowPassing" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether an injured player passes the flag (Capture The Flag modes, Flag Run) or the gems (Head Hunters) to a nearby teammate with full health (default is **false**)
		-   @cpp "FlagPickupCooldownSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Time after (re)spawning in which a player can't pick up a flag, in seconds (default is **5** seconds)
		-   @cpp "ExtraDroppedGems" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Number of gems a roasted player drops on top of the carried ones, 1-10 (default is **1**, Head Hunters)
		-   @cpp "TransferDroppedGems" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether the dropped gems go straight to the attacker (default is **false**, Head Hunters)
		-   @cpp "PunishSelfDeaths" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether every death by own fault costs a point, also on spikes or by an enemy, and in team modes a point of the team (default is **false**)
			-   Regardless of it, a pit costs an own roast in every mode but Cooperation and the ones with lives, a player without any comes back with 1 health in Battle, Roast Tag and Pestilence, as does one whose team has no points in Team Battle
		-   @cpp "SelfDeathCostsTeamPoint" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether such a death costs the own team a point, otherwise the other teams gain one (default is **true**)
		-   @cpp "FriendlyFireCostsTeamPoint" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether roasting a teammate with @cpp "FriendlyFire" @ce costs the own team a point, otherwise the other teams gain one (default is **false**)
		-   @cpp "EnableSpectate" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether spectate mode is enabled (default is **true**)
		-   @cpp "PlayerCollision" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players bump into each other; if disabled, they all pass through each other
			-   Omit it and the game mode decides: everybody collides, but teammates pass through each other in team modes without @cpp "FriendlyFire" @ce, as do players who can't hurt each other in a running round of Roast Tag, Pestilence and Jailbreak
			-   Give it explicitly and that value wins in every mode
			-   Nobody bumps into a blinking player either way, and it doesn't change who can hurt whom
		-   @cpp "PlayerStacking" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players can stand on top of each other (and jump off); if disabled, they bump apart on every axis as before
			-   Omit it and the game mode decides: stacking is on for @cpp "Cooperation" @ce and off everywhere else, and also with @cpp "PlayerCollision" @ce disabled
			-   Give it explicitly and that value wins in every mode
		-   @cpp "EnableFreeCamera" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether free camera is enabled in spectate mode (default is **true**)
		-   @cpp "AllowJoinDuringRound" @ce : @m_span{m-label m-default m-flat} bool @m_endspan  Whether players can join in the middle of a round (default is **true**)
		-   @cpp "JoinCooldownSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Cooldown duration in seconds for players who join mid-round (default is **0** seconds)
			-   Players cannot move or shoot during this cooldown, but other players can hit them
		-   @cpp "Playlist" @ce : @m_span{m-label m-success m-flat} array @m_endspan List of game configurations per round, each entry may contain:
			-   @cpp "LevelName" @ce : @m_span{m-label m-danger m-flat} string @m_endspan Name of the level in `<episode>/<level>` format
			-   @cpp "GameMode" @ce : @m_span{m-label m-danger m-flat} string @m_endspan Specific game mode for this round
			-   @cpp "ReforgedGameplay" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether reforged gameplay is enabled for this round
			-   @cpp "AllowLedgeClimb" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players are allowed to climb ledges in this round (default is the value of @cpp "ReforgedGameplay" @ce)
			-   @cpp "TeamCount" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Number of teams in this round (2-4)
			-   @cpp "AutoBalanceTeams" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether teams are automatically rebalanced in this round
			-   @cpp "AllowTeamSelection" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players may pick/change their own team in this round
			-   @cpp "FriendlyFire" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players on the same team can damage each other in this round
			-   @cpp "ColorizePlayersByTeam" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players are recolored to their team color in this round
			-   @cpp "Elimination" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether elimination mode is enabled for this round
			-   @cpp "InitialPlayerHealth" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Initial health of players for this round
			-   @cpp "MaxGameTimeSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Maximum game duration for this round
			-   @cpp "PreGameSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Pre-game duration before this round starts
			-   @cpp "SpawnInvulnerableSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Duration of invulnerability after (re)spawning
			-   @cpp "TotalKills" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Number of kills required to win this round (Battle)
			-   @cpp "TotalLaps" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Number of laps required to win this round (Race)
			-   @cpp "TotalTreasureCollected" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Amount of treasure required to win this round (Treasure Hunt)
			-   @cpp "OvertimeSecs" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Duration of overtime in this round, in seconds (default is decided by the game mode)
			-   @cpp "PlayerLives" @ce, @cpp "TeamLives" @ce, @cpp "MaxTeamPlayersWithLives" @ce, @cpp "LateJoinersCanPlay" @ce,
				@cpp "ResetAllTeams" @ce, @cpp "AmplifyDamage" @ce, @cpp "AllowPassing" @ce, @cpp "FlagPickupCooldownSecs" @ce,
				@cpp "ExtraDroppedGems" @ce, @cpp "TransferDroppedGems" @ce, @cpp "PunishSelfDeaths" @ce, @cpp "SelfDeathCostsTeamPoint" @ce
				and @cpp "FriendlyFireCostsTeamPoint" @ce : The same as above, for this round
			-   @cpp "PlayerCollision" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players bump into each other in this round (default is decided by the game mode)
			-   @cpp "PlayerStacking" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players can stand on top of each other in this round (default is decided by the game mode)
			-   @cpp "AllowMinimap" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether the minimap is available to players in this round (default is decided by the game mode)
			-   @cpp "AllowExtendedView" @ce : @m_span{m-label m-default m-flat} bool @m_endspan Whether players are shown more of the level in this round (default is decided by the game mode)
		-   @cpp "PlaylistIndex" @ce : @m_span{m-label m-warning m-flat} integer @m_endspan Index of the current playlist entry

		In Cooperation, reaching the exit of a story level doesn't end the playlist entry: if the level has a next
		level set, the server continues with it automatically, taking the players' progression along and keeping
		the entry's settings. The next playlist entry is applied only when the whole episode is at the end, i.e.
		when the next level is @cpp ":end" @ce or @cpp ":credits" @ce. An admin can still jump to the next entry
		sooner with `/next` or `/playlist`, or the players with `/vote skip`.

		If a property is missing in a playlist entry, it will inherit the value from the root configuration.
		If a property is missing in the root configuration, the default value is used. `{PlayerName}` and
		`{ServerName}` variables can be used in @cpp "ServerName" @ce and @cpp "WelcomeMessage" @ce properties.
		Both properties also support @ref Jazz2-UI-Font-format "text formatting" using the @cpp "\f[…]" @ce notation.
		
		@subsection Multiplayer-ServerConfiguration-format-example Example server configuration
		
		@include ServerConfiguration.json
	*/
	struct ServerConfiguration
	{
		/** @{ @name Server settings */

		/** @brief Server name */
		String ServerName;
		/**
		 * @brief Server address overrides allow to specify alternate addresses under which the server will be listed
		 *
		 * If non-empty, these addresses replace the automatically detected endpoints in the public server list.
		 * More than one entry can be given for a server reachable at several addresses (e.g. IPv4 and IPv6),
		 * clients then try them in the listed order.
		 */
		SmallVector<String, 0> ServerAddressOverrides;
		/** @brief Password of the server */
		String ServerPassword;
		/** @brief Welcome message displayed to players upon joining */
		String WelcomeMessage;
		/** @brief Maximum number of players allowed to join */
		std::uint32_t MaxPlayerCount;
		/** @brief Minimum number of players to start a round */
		std::uint32_t MinPlayerCount;
		/** @brief Game mode */
		MpGameMode GameMode;
		/** @brief Server port */
		std::uint16_t ServerPort;
#if defined(WITH_WEBSOCKET) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief WebSocket server port (0 = disabled) */
		std::uint16_t WsPort;
		/** @brief Path to the TLS certificate file for secure WebSocket (WSS), empty = insecure WS */
		String WsCertPath;
		/** @brief Path to the TLS private key file for secure WebSocket (WSS) */
		String WsKeyPath;
#endif
		/** @brief Whether the server is private (i.e. not visible in the server list) */
		bool IsPrivate;
		/** @brief Whether clients are allowed to automatically download missing assets from the server */
		bool AllowAssetStreaming;
		/** @brief Whether clients that don't run level scripts are kicked in a level with a script, they only spectate otherwise */
		bool KickPlayersWithoutScripts;
		/** @brief Whether Discord authentication is required to join the server */
		bool RequiresDiscordAuth;
		/** @brief Allowed player types as bitmask of @ref PlayerType */
		std::uint8_t AllowedPlayerTypes;
		/** @brief Time after which inactive players will be moved to spectate mode, in seconds, 0 or less to disable */
		std::int32_t IdleSpectateTimeSecs;
		/** @brief Time after which inactive players will be kicked, in seconds, -1 to disable */
		std::int32_t IdleKickTimeSecs;
		/** @brief Time window in seconds during which a disconnected player can reconnect and resume their progression, 0 or less to disable */
		std::int32_t ReconnectWindowSecs;
		/** @brief Whether cheats can be used, admins in any game mode, other players only in Cooperation */
		bool AllowCheats;
		/** @brief Whether the anti-cheat may kick players, otherwise it only logs them and notifies the console and admins */
		bool AntiCheatKick;
		/** @brief List of unique player IDs with admin rights, value contains list of privileges, or `*` for all privileges */
		HashMap<String, String> AdminUniquePlayerIDs;
		/** @brief List of whitelisted unique player IDs, value can contain user-defined comment */
		HashMap<String, String> WhitelistedUniquePlayerIDs;
		/** @brief List of banned unique player IDs, value can contain user-defined reason */
		HashMap<String, String> BannedUniquePlayerIDs;
		/** @brief List of banned IP addresses, value can contain user-defined reason */
		HashMap<String, String> BannedIPAddresses;
		/** @brief URL of a webhook (mainly Discord) to which selected server events are posted, empty to disable */
		String WebhookUrl;
		/** @brief Events that are posted to the webhook, see @ref WebhookUrl */
		WebhookEventType WebhookEvents;

		/** @} */

		/** @{ @name Game-specific settings */

		/** @brief Whether reforged gameplay is enabled, see @ref PreferencesCache::EnableReforgedGameplay */
		bool ReforgedGameplay;
		/**
		 * @brief Whether players are allowed to climb ledges, inherits @ref ReforgedGameplay if not specified
		 *
		 * Players can still turn ledge climbing off for themselves with @ref PreferencesCache::EnableLedgeClimb,
		 * but they can never turn it on if the server doesn't allow it.
		 */
		bool AllowLedgeClimb;
		/** @brief Number of teams in team game modes (2-4, ignored in non-team modes) */
		std::uint8_t TeamCount;
		/** @brief Whether teams are automatically rebalanced when they become uneven */
		bool AutoBalanceTeams;
		/** @brief Maximum allowed difference in player count between the largest and smallest team before rebalancing */
		std::uint8_t MaxTeamSizeDiff;
		/** @brief Whether players are allowed to pick/change their own team */
		bool AllowTeamSelection;
		/** @brief Whether players on the same team can damage each other */
		bool FriendlyFire;
		/** @brief Whether to play the playlist in random order */
		bool RandomizePlaylist;
		/**
		 * @brief Whether the minimap is available to players
		 *
		 * Only meaningful together with @ref AllowMinimapSet - left unconfigured, the game mode decides.
		 */
		bool AllowMinimap;
		/**
		 * @brief Whether @ref AllowMinimap was given explicitly
		 *
		 * Unset, the minimap is allowed for @ref MpGameMode::Race, @ref MpGameMode::TeamRace and
		 * @ref MpGameMode::Cooperation and for nothing else. Set, the configured value wins outright in every mode.
		 */
		bool AllowMinimapSet;
		/**
		 * @brief Whether players may be shown more of the level
		 *
		 * The world is then shown at up to @ref Rendering::UpscaleRenderPass::ExtendedViewWidth x
		 * @ref Rendering::UpscaleRenderPass::ExtendedViewHeight instead of the default view to players whose display
		 * is large enough. A display wider than 16:9 is never shown more than a 16:9 one. Only meaningful together
		 * with @ref AllowExtendedViewSet - left unconfigured, the game mode decides.
		 */
		bool AllowExtendedView;
		/**
		 * @brief Whether @ref AllowExtendedView was given explicitly
		 *
		 * Unset, the larger view is allowed in every mode except @ref MpGameMode::Cooperation, whose story levels
		 * are made for the default view. Set, the configured value wins outright in every mode.
		 */
		bool AllowExtendedViewSet;
		/** @brief Whether players are recolored to their team color in team modes (forces the primary fur section, ignored in non-team modes) */
		bool ColorizePlayersByTeam;
		/** @brief Whether every player has limited number of lives, the game ends when only one player remains */
		bool Elimination;
		/** @brief Total player points to win the championship */
		std::uint32_t TotalPlayerPoints;
		/** @brief Initial player health, default is unlimited for Race and Treasure Hunt, otherwise 5 */
		std::int32_t InitialPlayerHealth;
		/** @brief Maximum number of seconds for a game */
		std::uint32_t MaxGameTimeSecs;
		/** @brief Duration of pre-game before starting a round */
		std::uint32_t PreGameSecs;
		/** @brief Duration of invulnerability after (re)spawning */
		std::uint32_t SpawnInvulnerableSecs;
		/** @brief Total number of kills, default is 10 (Battle) */
		std::uint32_t TotalKills;
		/** @brief Total number of laps, default is 3 (Race) */
		std::uint32_t TotalLaps;
		/** @brief Total number of treasure collected, default is 0 for automatic calculation (Treasure Hunt) */
		std::uint32_t TotalTreasureCollected;
		/**
		 * @brief Duration of overtime in seconds, 0 for none, negative for the default of the game mode
		 *
		 * Use @ref GetOvertimeSecs() to get the duration that applies.
		 */
		std::int32_t OvertimeSecs;
		/** @brief Number of lives of every player (Last Rabbit Standing modes), also the most a player can have in Team Last Rabbit Standing */
		std::uint32_t PlayerLives;
		/** @brief Number of lives of every team (Team Last Rabbit Standing) */
		std::uint32_t TeamLives;
		/** @brief Maximum number of players of a team that can have lives at once (Team Last Rabbit Standing) */
		std::uint32_t MaxTeamPlayersWithLives;
		/** @brief Whether players who join a running round can play, otherwise they're out (Last Rabbit Standing modes) or zombies (Pestilence) */
		bool LateJoinersCanPlay;
		/** @brief Whether all teams start over after a capture (Death Capture The Flag) or a point (Jailbreak), otherwise only the losing ones */
		bool ResetAllTeams;
		/** @brief Whether every shot does 1 more heart of damage, some modes also turn it on in overtime */
		bool AmplifyDamage;
		/** @brief Whether an injured player passes the flag or the gems to a nearby teammate with full health */
		bool AllowPassing;
		/** @brief Time after (re)spawning in which a player can't pick up a flag, in seconds */
		std::uint32_t FlagPickupCooldownSecs;
		/** @brief Number of gems a roasted player drops on top of the carried ones (Head Hunters) */
		std::uint32_t ExtraDroppedGems;
		/** @brief Whether dropped gems go straight to the attacker (Head Hunters) */
		bool TransferDroppedGems;
		/** @brief Whether every death by own fault costs a point (a pit always costs an own roast) */
		bool PunishSelfDeaths;
		/** @brief Whether a death by own fault costs the own team a point, otherwise the other teams gain one */
		bool SelfDeathCostsTeamPoint;
		/** @brief Whether roasting a teammate costs the own team a point, otherwise the other teams gain one (with @ref FriendlyFire) */
		bool FriendlyFireCostsTeamPoint;

		/** @brief Whether spectate mode is enabled */
		bool EnableSpectate;
		/**
		 * @brief Whether players bump into each other; if disabled, they all pass through each other
		 *
		 * Only meaningful together with @ref PlayerCollisionSet - left unconfigured, the game mode decides.
		 */
		bool PlayerCollision;
		/**
		 * @brief Whether @ref PlayerCollision was given explicitly
		 *
		 * Unset, players collide in every mode, but teammates pass through each other in team modes without friendly fire,
		 * and players who can't hurt each other in a running round of Roast Tag, Pestilence and Jailbreak. Set, the
		 * configured value wins outright in every mode. Nobody bumps into a blinking player either way.
		 */
		bool PlayerCollisionSet;
		/**
		 * @brief Whether players can stand on top of each other; if disabled, they bump apart on every axis
		 *
		 * Only meaningful together with @ref PlayerStackingSet - left unconfigured, the game mode decides.
		 */
		bool PlayerStacking;
		/**
		 * @brief Whether @ref PlayerStacking was given explicitly
		 *
		 * Unset, stacking is enabled for @ref MpGameMode::Cooperation and for nothing else: standing on a
		 * team-mate helps them reach somewhere, while in a mode where the others are opponents it is a way of
		 * pinning them. Set, the configured value wins outright in every mode. Unset, it's off with @ref PlayerCollision disabled.
		 */
		bool PlayerStackingSet;
		/** @brief Whether free camera is enabled in spectate mode */
		bool EnableFreeCamera;
		/** @brief Whether players can join in the middle of a round */
		bool AllowJoinDuringRound;
		/** @brief Cooldown duration in seconds for players who join mid-round */
		std::uint32_t JoinCooldownSecs;

		/** @brief Index of the current playlist entry */
		std::int32_t PlaylistIndex;
		/** @brief Playlist */
		SmallVector<PlaylistEntry, 0> Playlist;

		/** @} */

		/** @{ @name Pure runtime information */

		/** @brief Path to the configuration file */
		String FilePath;

		/** @brief Server unique identifier */
		Uuid UniqueServerID;

		/** @brief Start time of the server as Unix timestamp */
		std::uint64_t StartUnixTimestamp;

		/**
		 * @brief Whether the server runs over the console's ad hoc (local wireless) mode instead of Wi-Fi
		 *
		 * Chosen in the menu when the server is created, not read from the configuration file.
		 *
		 * @partialsupport Available only on @ref DEATH_TARGET_PSP "PlayStation Portable" platform.
		 */
		bool AdhocMode = false;

		/** @} */

		/**
		 * @brief Returns the duration of overtime in seconds that applies to the current game mode
		 *
		 * The value of @ref OvertimeSecs, or if it's negative, the default of the game mode: 60 seconds in Race and
		 * Team Race (the time left after the first player finishes), no overtime in the other modes.
		 */
		std::uint32_t GetOvertimeSecs() const {
			if (OvertimeSecs >= 0) {
				return std::uint32_t(OvertimeSecs);
			}
			return (GameMode == MpGameMode::Race || GameMode == MpGameMode::TeamRace ? 60 : 0);
		}
	};

	/**
		@brief Server initialization parameters
		
		Bundles everything needed to start a server: the @ref ServerConfiguration describing its settings and
		rules, together with the @ref LevelInitialization parameters for the level it should first load.
	*/
	struct ServerInitialization
	{
		/** @brief Server configuration */
		ServerConfiguration Configuration;
		/** @brief Level initialization parameters */
		LevelInitialization InitialLevel;
	};
}

#endif