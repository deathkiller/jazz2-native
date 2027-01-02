#include "OptionForm.h"

#if defined(WITH_ADMIN_PANEL)

#include "../../Multiplayer/AccessEntry.h"
#include "../../Multiplayer/MutatorCatalog.h"

#include <algorithm>

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/I18n.h>
#include <Core/Json/JsonValue.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::UI::Administration
{
	namespace
	{
		// Formatting codes and new lines can't be typed as they are
		String EscapeText(StringView text)
		{
			return StringUtils::replaceAll(StringUtils::replaceAll(text, "\f"_s, "\\f"_s), "\n"_s, "\\n"_s);
		}

		String UnescapeText(StringView text)
		{
			return StringUtils::replaceAll(StringUtils::replaceAll(text, "\\f"_s, "\f"_s), "\\n"_s, "\n"_s);
		}

		// Only these are shown to players, "\n" and "\f" in the others are parts of a path or of a password
		bool HasFormatting(const ServerOption& option)
		{
			return (option.Name == "ServerName"_s || option.Name == "WelcomeMessage"_s);
		}

		struct OptionGroup
		{
			StringView (*GetTitle)();
			ArrayView<const StringView> Names;
		};

		constexpr StringView ServerNames[] = { "ServerName"_s, "WelcomeMessage"_s, "IsPrivate"_s, "AllowLocalDiscovery"_s, "ServerPassword"_s, "MaxPlayerCount"_s, "MinPlayerCount"_s,
			"ServerPort"_s, "WsPort"_s, "WsCertPath"_s, "WsKeyPath"_s, "ServerAddressOverride"_s };
		constexpr StringView PlayersNames[] = { "AllowedPlayerTypes"_s, "AllowJoinDuringRound"_s, "JoinCooldownSecs"_s, "ReconnectWindowSecs"_s, "IdleSpectateTimeSecs"_s,
			"IdleKickTimeSecs"_s, "EnableSpectate"_s, "EnableFreeCamera"_s, "RequiresDiscordAuth"_s, "AllowAssetStreaming"_s, "MaxPackUploadSizeMB"_s, "KickPlayersWithoutScripts"_s,
			"AllowCheats"_s, "AntiCheat"_s, "AntiCheatKick"_s, "AntiCheatBanTimeSecs"_s };
		constexpr StringView RoundNames[] = { "GameMode"_s, "Mutators"_s, "RandomizePlaylist"_s, "ReforgedGameplay"_s, "AllowLedgeClimb"_s, "MaxGameTimeSecs"_s, "PreGameSecs"_s, "OvertimeSecs"_s,
			"TotalPlayerPoints"_s, "AllowMinimap"_s, "AllowExtendedView"_s };
		constexpr StringView GoalNames[] = { "TotalKills"_s, "TotalLaps"_s, "TotalTreasureCollected"_s, "Elimination"_s, "PlayerLives"_s, "TeamLives"_s,
			"MaxTeamPlayersWithLives"_s, "LateJoinersCanPlay"_s };
		constexpr StringView FightNames[] = { "InitialPlayerHealth"_s, "SpawnInvulnerableSecs"_s, "AmplifyDamage"_s, "PlayerCollision"_s, "PlayerStacking"_s,
			"PunishSelfDeaths"_s, "SelfDeathCostsTeamPoint"_s, "FriendlyFireCostsTeamPoint"_s };
		constexpr StringView TeamNames[] = { "TeamCount"_s, "AutoBalanceTeams"_s, "MaxTeamSizeDiff"_s, "AllowTeamSelection"_s, "FriendlyFire"_s, "ColorizePlayersByTeam"_s };
		constexpr StringView FlagNames[] = { "ResetAllTeams"_s, "AllowPassing"_s, "FlagPickupCooldownSecs"_s, "ExtraDroppedGems"_s, "TransferDroppedGems"_s };
		constexpr StringView WebhookNames[] = { "WebhookUrl"_s, "WebhookEvents"_s };

		const OptionGroup Groups[] = {
			// TRANSLATORS: Groups of server options in the administration panel
			{ []() -> StringView { return _x("admin", "Server"); }, ServerNames },
			{ []() -> StringView { return _x("admin", "Players"); }, PlayersNames },
			{ []() -> StringView { return _x("admin", "Rounds"); }, RoundNames },
			{ []() -> StringView { return _x("admin", "Winning and Lives"); }, GoalNames },
			{ []() -> StringView { return _x("admin", "Fighting"); }, FightNames },
			{ []() -> StringView { return _x("admin", "Teams"); }, TeamNames },
			{ []() -> StringView { return _x("admin", "Flags and Gems"); }, FlagNames },
			{ []() -> StringView { return _x("admin", "Webhook"); }, WebhookNames }
		};

		constexpr MpGameMode GameModes[] = {
			MpGameMode::Battle, MpGameMode::TeamBattle, MpGameMode::Race, MpGameMode::TeamRace, MpGameMode::TreasureHunt, MpGameMode::TeamTreasureHunt,
			MpGameMode::CaptureTheFlag, MpGameMode::DeathCaptureTheFlag, MpGameMode::FlagRun, MpGameMode::Domination, MpGameMode::HeadHunters, MpGameMode::Jailbreak,
			MpGameMode::RoastTag, MpGameMode::LastRabbitStanding, MpGameMode::ExtendedLastRabbitStanding, MpGameMode::TeamLastRabbitStanding, MpGameMode::Pestilence,
			MpGameMode::Cooperation
		};

		StringView DescribeBool(bool value) {
			return (value ? _x("admin", "Yes") : _x("admin", "No"));
		}

		StringView GetEventTitle(StringView name)
		{
			// TRANSLATORS: Events that are posted to a webhook, e.g. a Discord channel
			if (name == "ServerLifecycle"_s) return _x("admin", "Server started or stopped");
			if (name == "PlayerConnected"_s) return _x("admin", "Player joined");
			if (name == "PlayerDisconnected"_s) return _x("admin", "Player left");
			if (name == "PlayerKicked"_s) return _x("admin", "Player was kicked or banned");
			if (name == "LevelChanged"_s) return _x("admin", "Level changed");
			if (name == "RoundStarted"_s) return _x("admin", "Round started");
			if (name == "RoundEnded"_s) return _x("admin", "Round ended");
			if (name == "ChampionshipEnded"_s) return _x("admin", "Championship ended");
			if (name == "ChatMessages"_s) return _x("admin", "Chat messages");
			if (name == "PlayerRoasted"_s) return _x("admin", "Player was roasted");
			if (name == "PlayerLapFinished"_s) return _x("admin", "Player finished a lap");
			if (name == "FlagCaptured"_s) return _x("admin", "Flag was captured");
			return name;
		}

		constexpr StringView EventNames[] = { "ServerLifecycle"_s, "PlayerConnected"_s, "PlayerDisconnected"_s, "PlayerKicked"_s, "LevelChanged"_s, "RoundStarted"_s,
			"RoundEnded"_s, "ChampionshipEnded"_s, "ChatMessages"_s, "PlayerRoasted"_s, "PlayerLapFinished"_s, "FlagCaptured"_s };

		void GetTexts(StringView name, StringView& label, StringView& description)
		{
			auto set = [&](StringView labelText, StringView descriptionText = {}) {
				label = labelText;
				description = descriptionText;
			};
			// TRANSLATORS: Options of a server in the administration panel, each with a short name and an explanation, keep {PlayerName} and \\n as they are
			if (name == "ServerName"_s) set(_x("admin", "Name"), _x("admin", "Shown in the list of servers, {PlayerName} is replaced by your name"));
			else if (name == "WelcomeMessage"_s) set(_x("admin", "Welcome message"), _x("admin", "Shown to players when they join, \\n starts a new line"));
			else if (name == "IsPrivate"_s) set(_x("admin", "Private"), _x("admin", "A private server isn't in the public list of servers, players from the internet have to know its address"));
			else if (name == "AllowLocalDiscovery"_s) set(_x("admin", "Visible on the local network"), _x("admin", "Players on the same network see the server in the list, even if it's private"));
			else if (name == "ServerPassword"_s) set(_x("admin", "Password"), _x("admin", "Players have to know it to join"));
			else if (name == "MaxPlayerCount"_s) set(_x("admin", "Most players"));
			else if (name == "MinPlayerCount"_s) set(_x("admin", "Fewest players"), _x("admin", "A round doesn't start without them"));
			else if (name == "ServerPort"_s) set(_x("admin", "Port"), _x("admin", "UDP port of the server"));
			else if (name == "WsPort"_s) set(_x("admin", "WebSocket port"), _x("admin", "For players in a web browser, 0 turns it off"));
			else if (name == "WsCertPath"_s) set(_x("admin", "TLS certificate"), _x("admin", "Path to the certificate for secure WebSocket connections"));
			else if (name == "WsKeyPath"_s) set(_x("admin", "TLS private key"), _x("admin", "Path to the private key for secure WebSocket connections"));
			else if (name == "ServerAddressOverride"_s) set(_x("admin", "Public addresses"), _x("admin", "Shown in the list of servers instead of the found ones, separated by commas"));
			else if (name == "AllowedPlayerTypes"_s) set(_x("admin", "Characters"), _x("admin", "Characters players can choose"));
			else if (name == "AllowJoinDuringRound"_s) set(_x("admin", "Join a running round"), _x("admin", "Otherwise players who join wait for the next round"));
			else if (name == "JoinCooldownSecs"_s) set(_x("admin", "Wait after joining"), _x("admin", "Seconds in which a player who joins a running round can't move nor shoot"));
			else if (name == "ReconnectWindowSecs"_s) set(_x("admin", "Time to reconnect"), _x("admin", "Seconds in which a disconnected player can come back and go on where they were"));
			else if (name == "IdleSpectateTimeSecs"_s) set(_x("admin", "Idle players spectate after"), _x("admin", "Seconds without any input, the player can come back at any time"));
			else if (name == "IdleKickTimeSecs"_s) set(_x("admin", "Idle players are kicked after"), _x("admin", "Seconds without any input"));
			else if (name == "EnableSpectate"_s) set(_x("admin", "Spectating"), _x("admin", "Players can watch the others instead of playing"));
			else if (name == "EnableFreeCamera"_s) set(_x("admin", "Free camera"), _x("admin", "Spectators can look around the whole level"));
			else if (name == "RequiresDiscordAuth"_s) set(_x("admin", "Discord is required"), _x("admin", "Only players with running Discord can join"));
			else if (name == "AllowAssetStreaming"_s) set(_x("admin", "Download levels from the server"), _x("admin", "Players who don't have a level get it from the server"));
		else if (name == "MaxPackUploadSizeMB"_s) set(_x("admin", "Largest uploaded level pack"), _x("admin", "Megabytes, 0 doesn't let admins upload level packs"));
			else if (name == "KickPlayersWithoutScripts"_s) set(_x("admin", "Kick players without scripts"), _x("admin", "Otherwise players whose game can't run scripts only watch levels with a script"));
			else if (name == "AllowCheats"_s) set(_x("admin", "Cheats"), _x("admin", "Admins can use them in any game mode, other players only in Cooperation"));
			else if (name == "AntiCheat"_s) set(_x("admin", "Check of cheating"), _x("admin", "Basic - only what is impossible\nBalanced - also what breaks the rules of the level\nStrict - everything, but honest players can be suspected by mistake"));
			else if (name == "AntiCheatKick"_s) set(_x("admin", "Kick cheaters"), _x("admin", "Otherwise players who move in an impossible way are only reported to admins"));
			else if (name == "AntiCheatBanTimeSecs"_s) set(_x("admin", "Ban of cheaters"), _x("admin", "Seconds in which a player kicked for cheating twice within an hour can't come back, 0 turns it off"));
			else if (name == "GameMode"_s) set(_x("admin", "Game mode"));
			else if (name == "Mutators"_s) set(_x("admin", "Mutators"), _x("admin", "Scripts that run in every level, a round of the playlist can add or leave out some of them"));
			else if (name == "RandomizePlaylist"_s) set(_x("admin", "Playlist in random order"));
			else if (name == "ReforgedGameplay"_s) set(_x("admin", "Reforged gameplay"));
			else if (name == "AllowLedgeClimb"_s) set(_x("admin", "Ledge climbing"), _x("admin", "Follows the reforged gameplay if it isn't set"));
			else if (name == "MaxGameTimeSecs"_s) set(_x("admin", "Time limit"), _x("admin", "Seconds, 0 for no limit"));
			else if (name == "PreGameSecs"_s) set(_x("admin", "Time before the round"), _x("admin", "Seconds before the countdown"));
			else if (name == "OvertimeSecs"_s) set(_x("admin", "Overtime"), _x("admin", "Seconds, in Race it's the time the others get to finish, -1 lets the game mode decide"));
			else if (name == "TotalPlayerPoints"_s) set(_x("admin", "Points to win the championship"), _x("admin", "A player gets at most 20 points in a round, 0 turns the championship off"));
			else if (name == "AllowMinimap"_s) set(_x("admin", "Minimap"));
			else if (name == "AllowExtendedView"_s) set(_x("admin", "Larger view"), _x("admin", "Players with a large enough display see more of the level"));
			else if (name == "TotalKills"_s) set(_x("admin", "Score to win"), _x("admin", "Kills, or points in modes that count them, with elimination it's the number of lives"));
			else if (name == "TotalLaps"_s) set(_x("admin", "Laps to win"));
			else if (name == "TotalTreasureCollected"_s) set(_x("admin", "Treasure to win"), _x("admin", "0 chooses it by how much there is in the level"));
			else if (name == "Elimination"_s) set(_x("admin", "Elimination"), _x("admin", "Every player has a limited number of lives, the last one standing wins"));
			else if (name == "PlayerLives"_s) set(_x("admin", "Lives of a player"));
			else if (name == "TeamLives"_s) set(_x("admin", "Lives of a team"));
			else if (name == "MaxTeamPlayersWithLives"_s) set(_x("admin", "Team players with lives"), _x("admin", "How many players of a team can have lives at once"));
			else if (name == "LateJoinersCanPlay"_s) set(_x("admin", "Late players can play"), _x("admin", "Otherwise players who join a running round are out, or zombies in Pestilence"));
			else if (name == "InitialPlayerHealth"_s) set(_x("admin", "Health"), _x("admin", "-1 lets the game mode decide"));
			else if (name == "SpawnInvulnerableSecs"_s) set(_x("admin", "Invulnerable after spawning"), _x("admin", "Seconds in which nobody can hurt the player"));
			else if (name == "AmplifyDamage"_s) set(_x("admin", "Amplified damage"), _x("admin", "Every shot takes one more heart"));
			else if (name == "PlayerCollision"_s) set(_x("admin", "Players bump into each other"), _x("admin", "Otherwise they pass through each other"));
			else if (name == "PlayerStacking"_s) set(_x("admin", "Players can stand on others"));
			else if (name == "PunishSelfDeaths"_s) set(_x("admin", "Own deaths cost a point"), _x("admin", "Also on spikes or by an enemy"));
			else if (name == "SelfDeathCostsTeamPoint"_s) set(_x("admin", "Own death takes a team point"), _x("admin", "Otherwise the other teams get one"));
			else if (name == "FriendlyFireCostsTeamPoint"_s) set(_x("admin", "Killing a teammate takes a team point"), _x("admin", "Otherwise the other teams get one"));
			else if (name == "TeamCount"_s) set(_x("admin", "Number of teams"));
			else if (name == "AutoBalanceTeams"_s) set(_x("admin", "Balance teams"), _x("admin", "Players are moved to another team when the teams become uneven"));
			else if (name == "MaxTeamSizeDiff"_s) set(_x("admin", "Allowed difference of teams"), _x("admin", "How many more players a team can have before the teams are balanced"));
			else if (name == "AllowTeamSelection"_s) set(_x("admin", "Players choose their team"));
			else if (name == "FriendlyFire"_s) set(_x("admin", "Friendly fire"), _x("admin", "Players of the same team can hurt each other"));
			else if (name == "ColorizePlayersByTeam"_s) set(_x("admin", "Team colors"), _x("admin", "Players have the color of their team"));
			else if (name == "ResetAllTeams"_s) set(_x("admin", "All teams start over"), _x("admin", "After a capture in Death Capture The Flag, or a point in Jailbreak, otherwise only the losing ones"));
			else if (name == "AllowPassing"_s) set(_x("admin", "Pass to teammates"), _x("admin", "An injured player passes the flag or the gems to a nearby teammate with full health"));
			else if (name == "FlagPickupCooldownSecs"_s) set(_x("admin", "Flag can't be taken after spawning"), _x("admin", "Seconds"));
			else if (name == "ExtraDroppedGems"_s) set(_x("admin", "Extra dropped gems"), _x("admin", "How many gems a roasted player drops on top of the carried ones"));
			else if (name == "TransferDroppedGems"_s) set(_x("admin", "Gems go to the attacker"), _x("admin", "Dropped gems go straight to the player who roasted the other one"));
			else if (name == "WebhookUrl"_s) set(_x("admin", "Address"), _x("admin", "Events are posted there, e.g. into a Discord channel"));
			else if (name == "WebhookEvents"_s) set(_x("admin", "Events"));
			else set(name);
		}
	}

	OptionForm::Source::Source()
		: IsRoundOnly(false)
	{
	}

	StringView OptionForm::GetLabel(const ServerOption& option)
	{
		StringView label, description;
		GetTexts(option.Name, label, description);
		return label;
	}

	StringView OptionForm::GetDescription(const ServerOption& option)
	{
		StringView label, description;
		GetTexts(option.Name, label, description);
		return description;
	}

	StringView OptionForm::GetGameModeTitle(MpGameMode gameMode)
	{
		switch (gameMode) {
			case MpGameMode::Battle: return _("Battle");
			case MpGameMode::TeamBattle: return _("Team Battle");
			case MpGameMode::Race: return _("Race");
			case MpGameMode::TeamRace: return _("Team Race");
			case MpGameMode::TreasureHunt: return _("Treasure Hunt");
			case MpGameMode::TeamTreasureHunt: return _("Team Treasure Hunt");
			case MpGameMode::CaptureTheFlag: return _("Capture The Flag");
			case MpGameMode::Cooperation: return _("Cooperation");
			case MpGameMode::RoastTag: return _("Roast Tag");
			case MpGameMode::LastRabbitStanding: return _("Last Rabbit Standing");
			case MpGameMode::ExtendedLastRabbitStanding: return _("Extended Last Rabbit Standing");
			case MpGameMode::Pestilence: return _("Pestilence");
			case MpGameMode::TeamLastRabbitStanding: return _("Team Last Rabbit Standing");
			case MpGameMode::Jailbreak: return _("Jailbreak");
			case MpGameMode::DeathCaptureTheFlag: return _("Death Capture The Flag");
			case MpGameMode::FlagRun: return _("Flag Run");
			case MpGameMode::Domination: return _("Domination");
			case MpGameMode::HeadHunters: return _("Head Hunters");
			default: return _("Unknown");
		}
	}

	String OptionForm::DescribeNumber(const ServerOption& option, std::int64_t value)
	{
		// Values with a special meaning
		if (value == 0 && option.Name == "MaxGameTimeSecs"_s) {
			// TRANSLATORS: Meanings of a number in options of a server
			return _x("admin", "No limit");
		}
		if (value <= 0 && (option.Name == "IdleSpectateTimeSecs"_s || option.Name == "IdleKickTimeSecs"_s || option.Name == "ReconnectWindowSecs"_s)) {
			return _x("admin", "Never");
		}
		if (value == 0 && (option.Name == "WsPort"_s || option.Name == "TotalPlayerPoints"_s || option.Name == "MaxPackUploadSizeMB"_s || option.Name == "AntiCheat"_s)) {
			return _x("admin", "Turned off");
		}
		if (value <= 0 && option.Name == "AntiCheatBanTimeSecs"_s) {
			return _x("admin", "Turned off");
		}
		if (option.Name == "AntiCheat"_s) {
			// TRANSLATORS: How strictly players are checked for cheating
			return (value == 1 ? _x("admin", "Basic") : value == 2 ? _x("admin", "Balanced") : _x("admin", "Strict"));
		}
		if (value == 0 && option.Name == "TotalTreasureCollected"_s) {
			return _x("admin", "By the level");
		}
		if ((value < 0 && option.Name == "OvertimeSecs"_s) || (value < 1 && option.Name == "InitialPlayerHealth"_s)) {
			return _x("admin", "By the game mode");
		}
		if (option.Name.hasSuffix("Secs"_s)) {
			return (value >= 60 ? DurationToString(TimeSpan::FromSeconds(value)) : String());
		}
		return {};
	}

	StringView OptionForm::GetUnit(const ServerOption& option, std::int64_t value)
	{
		std::int32_t count = std::int32_t(std::clamp<std::int64_t>(value, -1, INT32_MAX));
		if (option.Name.hasSuffix("Secs"_s)) {
			// TRANSLATORS: Units shown after a number in options of a server, the number isn't a part of the text
			return _nx("admin", "second", "seconds", count);
		}
		if (option.Name == "MaxPackUploadSizeMB"_s) {
			return _x("admin", "MB");
		}
		if (option.Name == "MaxTeamSizeDiff"_s) {
			return _nx("admin", "player", "players", count);
		}
		// These two have a special meaning if they aren't positive
		if (option.Name == "InitialPlayerHealth"_s && value > 0) {
			return _nx("admin", "heart", "hearts", count);
		}
		if (option.Name == "TotalTreasureCollected"_s && value > 0) {
			return _nx("admin", "gem", "gems", count);
		}
		return {};
	}

	String OptionForm::DescribeValue(const ServerOption& option, const JsonValue& value)
	{
		if (option.HasFlag(ServerOptionFlags::Secret)) {
			return String(!value.AsString().empty() ? _x("admin", "New one") : _x("admin", "None"));
		}
		switch (option.Type) {
			case ServerOptionType::Bool: {
				bool isSet;
				return String(DescribeBool(ServerOption::TryGetBool(value, isSet) && isSet));
			}
			case ServerOptionType::OptionalBool: {
				bool isSet;
				return String(ServerOption::TryGetBool(value, isSet) ? DescribeBool(isSet) : _x("admin", "By the game mode"));
			}
			case ServerOptionType::Integer: {
				std::int64_t number;
				if (!ServerOption::TryGetInteger(value, number)) {
					return {};
				}
				String meaning = DescribeNumber(option, number);
				if (!meaning.empty()) {
					return meaning;
				}
				StringView unit = GetUnit(option, number);
				return (unit.empty() ? format("{}", number) : format("{} {}", number, unit));
			}
			case ServerOptionType::GameMode: return String(GetGameModeTitle(ServerOption::NameToGameMode(value.AsString())));
			case ServerOptionType::PlayerTypes: {
				std::int64_t bits;
				String result;
				if (ServerOption::TryGetInteger(value, bits)) {
					for (std::int32_t i = 0; i < 3; i++) {
						if ((bits & (std::int64_t(1) << i)) != 0) {
							StringView name = (i == 0 ? "Jazz"_s : i == 1 ? "Spaz"_s : "Lori"_s);
							result = (result.empty() ? String(name) : String(result + ", "_s + name));
						}
					}
				}
				return result;
			}
			case ServerOptionType::Events: {
				// TRANSLATORS: Number of events that are posted to a webhook
				return _fx("admin", "{} of {}", std::uint32_t(value.IsArray() ? value.Size() : 0), std::uint32_t(arraySize(EventNames)));
			}
			case ServerOptionType::Mutators: {
				String result;
				// Those that run first
				for (bool isDisabled : { false, true }) {
					for (const JsonValue& item : value.GetElements()) {
						StringView name = item.AsString();
						if (MutatorCatalog::IsDisabled(name) != isDisabled) {
							continue;
						}
						StringView found = name.findLast('/');
						String shown = String(found != nullptr ? name.suffix(found.end()) : isDisabled ? name.exceptPrefix(1) : name);
						if (shown.hasSuffix(MutatorCatalog::Extension)) {
							shown = String(shown.exceptSuffix(MutatorCatalog::Extension));
						}
						if (isDisabled) {
							// TRANSLATORS: A mutator of the server that doesn't run in a round of the playlist, {} is its name
							shown = _fx("admin", "without {}", shown);
						}
						result = (result.empty() ? shown : String(result + ", "_s + shown));
					}
				}
				return (result.empty() ? String(_x("admin", "None")) : result);
			}
			case ServerOptionType::Addresses: {
				if (!value.IsArray()) {
					return value.AsString();
				}
				String result;
				for (const JsonValue& item : value.GetElements()) {
					result = (result.empty() ? String(item.AsString()) : String(result + ", "_s + item.AsString()));
				}
				return result;
			}
			default: return (HasFormatting(option) ? EscapeText(value.AsString()) : String(value.AsString()));
		}
	}

	void OptionForm::AddGameModeEntries(SmallVectorImpl<MenuEntry>& entries, Function<MpGameMode()>&& getter, Function<void(MpGameMode)>&& setter)
	{
		auto get = std::make_shared<Function<MpGameMode()>>(Death::move(getter));
		auto set = std::make_shared<Function<void(MpGameMode)>>(Death::move(setter));
		for (MpGameMode gameMode : GameModes) {
			MenuEntry entry;
			entry.Label = GetGameModeTitle(gameMode);
			entry.Execute = [set, gameMode]() { (*set)(gameMode); };
			entry.IsChecked = [get, gameMode]() { return ((*get)() == gameMode); };
			entries.push_back(Death::move(entry));
		}
	}

	Dropdown* OptionForm::AddGameMode(Stack& row, Function<MpGameMode()>&& getter, Function<void(MpGameMode)>&& setter)
	{
		auto get = std::make_shared<Function<MpGameMode()>>(Death::move(getter));
		auto set = std::make_shared<Function<void(MpGameMode)>>(Death::move(setter));
		auto* dropdown = row.Add<Dropdown>([get]() { return String(GetGameModeTitle((*get)())); }, [get, set](SmallVectorImpl<MenuEntry>& entries) {
			AddGameModeEntries(entries, [get]() { return (*get)(); }, [set](MpGameMode gameMode) { (*set)(gameMode); });
		});
		dropdown->Flex = 1.0f;
		return dropdown;
	}

	void OptionForm::AddEditor(IPanelContext& context, Stack& row, const ServerOption& option, const std::shared_ptr<Source>& source)
	{
		const ServerOption* o = &option;
		auto getText = [o, source]() {
			JsonValue value;
			source->GetValue(*o, value);
			return DescribeValue(*o, value);
		};

		if (option.HasFlag(ServerOptionFlags::Secret)) {
			auto* state = row.Add<Label>(StringView(), Theme::TextDim);
			state->Flex = 1.0f;
			state->TextFunc = [o, source]() {
				// TRANSLATORS: Whether a password or an address of a webhook is set, its value is never shown
				return String(source->IsSecretSet && source->IsSecretSet(*o) ? _x("admin", "Set") : _x("admin", "Not set"));
			};
			IPanelContext* c = &context;
			row.Add<Button>(_x("admin", "Change..."), StockIcon::None, [c, o, source]() { ShowSecretDialog(*c, *o, source); });
			return;
		}

		switch (option.Type) {
			case ServerOptionType::Bool: {
				auto* checkBox = row.Add<CheckBox>(StringView(), [o, source]() {
					JsonValue value;
					bool isSet = false;
					source->GetValue(*o, value);
					return (ServerOption::TryGetBool(value, isSet) && isSet);
				}, [o, source](bool isSet) { source->SetValue(*o, JsonValue(isSet)); });
				checkBox->Flex = 1.0f;
				break;
			}
			case ServerOptionType::OptionalBool: {
				auto* dropdown = row.Add<Dropdown>(getText, [o, source](SmallVectorImpl<MenuEntry>& entries) {
					for (std::int32_t choice : { -1, 1, 0 }) {
						JsonValue choiceValue = (choice < 0 ? JsonValue() : JsonValue(choice != 0));
						MenuEntry entry;
						entry.Label = DescribeValue(*o, choiceValue);
						entry.Execute = [o, source, choiceValue]() {
							if (choiceValue.IsNull()) {
								source->UnsetValue(*o);
							} else {
								source->SetValue(*o, choiceValue);
							}
						};
						if (choice < 0) {
							entry.IsEnabled = [o, source]() { return (!source->CanUnset || source->CanUnset(*o)); };
						}
						entry.IsChecked = [o, source, choiceValue]() {
							JsonValue value;
							source->GetValue(*o, value);
							return (value == choiceValue);
						};
						entries.push_back(Death::move(entry));
					}
				});
				dropdown->Flex = 1.0f;
				break;
			}
			case ServerOptionType::Integer: {
				if (option.Name == "AntiCheat"_s) {
					// Every value has its own name
					auto* dropdown = row.Add<Dropdown>(getText, [o, source](SmallVectorImpl<MenuEntry>& entries) {
						for (std::int64_t choice = o->Min; choice <= o->Max; choice++) {
							MenuEntry entry;
							entry.Label = DescribeNumber(*o, choice);
							entry.Execute = [o, source, choice]() { source->SetValue(*o, JsonValue(choice)); };
							entry.IsChecked = [o, source, choice]() {
								JsonValue value;
								std::int64_t number;
								source->GetValue(*o, value);
								return (ServerOption::TryGetInteger(value, number) && number == choice);
							};
							entries.push_back(Death::move(entry));
						}
					});
					dropdown->Flex = 1.0f;
					break;
				}

				// Larger numbers can be written only into the file by hand, a float doesn't hold them exactly
				constexpr std::int64_t MaxNumber = 1000000;

				auto* number = row.Add<NumberBox>([o, source]() {
					JsonValue value;
					std::int64_t result = 0;
					source->GetValue(*o, value);
					ServerOption::TryGetInteger(value, result);
					return float(result);
				}, [o, source](float result, bool) {
					source->SetValue(*o, JsonValue(std::int64_t(result)));
				}, float(std::max<std::int64_t>(option.Min, -1)), float(std::min(option.Max, MaxNumber)));
				number->Width = 60.0f;
				row.Add<Element>()->Width = 6.0f;
				auto* meaning = row.Add<Label>(StringView(), Theme::TextDim);
				meaning->Flex = 1.0f;
				meaning->TextFunc = [o, source]() {
					JsonValue value;
					std::int64_t result = 0;
					source->GetValue(*o, value);
					if (!ServerOption::TryGetInteger(value, result)) {
						return String();
					}
					StringView unit = GetUnit(*o, result);
					String meaning = DescribeNumber(*o, result);
					return (unit.empty() ? meaning : meaning.empty() ? String(unit) : String(unit + " - "_s + meaning));
				};
				break;
			}
			case ServerOptionType::GameMode: {
				AddGameMode(row, [o, source]() {
					JsonValue value;
					source->GetValue(*o, value);
					return ServerOption::NameToGameMode(value.AsString());
				}, [o, source](MpGameMode gameMode) {
					source->SetValue(*o, JsonValue(ServerOption::GameModeToName(gameMode)));
				});
				break;
			}
			case ServerOptionType::PlayerTypes: {
				auto* choices = row.Add<WrapStack>(14.0f);
				choices->Flex = 1.0f;
				for (std::int32_t i = 0; i < 3; i++) {
					auto getBits = [o, source]() {
						JsonValue value;
						std::int64_t bits = 0;
						source->GetValue(*o, value);
						ServerOption::TryGetInteger(value, bits);
						return bits;
					};
					choices->Add<CheckBox>(i == 0 ? "Jazz"_s : i == 1 ? "Spaz"_s : "Lori"_s, [getBits, i]() { return ((getBits() & (std::int64_t(1) << i)) != 0); }, [getBits, i, o, source](bool isSet) {
						std::int64_t bits = (getBits() & 0x07 & ~(std::int64_t(1) << i)) | (isSet ? std::int64_t(1) << i : 0);
						if (bits != 0) {
							// Somebody has to be left
							source->SetValue(*o, JsonValue(bits));
						}
					});
				}
				break;
			}
			case ServerOptionType::Events: {
				auto* state = row.Add<Label>(StringView(), Theme::TextDim);
				state->Flex = 1.0f;
				state->TextFunc = getText;
				IPanelContext* c = &context;
				row.Add<Button>(_x("admin", "Choose..."), StockIcon::None, [c, o, source]() { ShowEventsDialog(*c, *o, source); });
				break;
			}
			case ServerOptionType::Mutators: {
				auto* state = row.Add<Label>(StringView(), Theme::TextDim);
				state->Flex = 1.0f;
				state->TextFunc = getText;
				IPanelContext* c = &context;
				row.Add<Button>(_x("admin", "Choose..."), StockIcon::None, [c, o, source]() { ShowMutatorsDialog(*c, *o, source); });
				break;
			}
			default: {
				auto* textBox = row.Add<TextBox>();
				textBox->Flex = 1.0f;
				textBox->MaxLength = 1000;
				textBox->TextFunc = getText;
				bool isList = (option.Type == ServerOptionType::Addresses);
				IPanelContext* c = &context;
				textBox->OnCommit = [c, o, source, isList](StringView text) {
					JsonValue value;
					if (isList) {
						value = JsonValue::MakeArray();
						StringView rest = text;
						while (!rest.empty()) {
							auto parts = rest.partition(',');
							if (!parts[0].trimmed().empty()) {
								value.Append(parts[0].trimmed());
							}
							rest = parts[2];
						}
						ServerConfiguration checkedConfig{};
						if (!o->Read(value, checkedConfig) || checkedConfig.ServerAddressOverrides.size() != value.Size()) {
							c->GetSurface().ShowToast(_x("admin", "This isn't a valid address"), StockIcon::Warning);
							return;
						}
					} else {
						value = (HasFormatting(*o) ? UnescapeText(text.trimmed()) : String(text.trimmed()));
					}
					source->SetValue(*o, value);
				};
				break;
			}
		}
	}

	void OptionForm::Create(IPanelContext& context, Stack& content, const std::shared_ptr<Source>& source)
	{
		// All groups are in one form, so their values are below each other
		auto* form = content.Add<Form>();
		form->MaxLabelWidth = 170.0f;
		form->MaxLabelFraction = 0.55f;
		form->LabelGap = 10.0f;
		// The button that resets a value must not change it
		form->MinRowHeight = Theme::ButtonHeight;
		for (const OptionGroup& group : Groups) {
			SmallVector<const ServerOption*, 0> options;
			for (StringView name : group.Names) {
				const ServerOption* option = ServerOption::Find(name);
				if (option != nullptr && (option->IsRound() || !source->IsRoundOnly)) {
					options.push_back(option);
				}
			}
			if (options.empty()) {
				continue;
			}

			auto* title = form->Add<Label>(group.GetTitle(), Theme::TextAccent);
			title->IsVisibleFunc = [source, options]() {
				for (const ServerOption* option : options) {
					if (!source->IsVisible || source->IsVisible(*option)) {
						return true;
					}
				}
				return false;
			};

			for (const ServerOption* option : options) {
				auto* row = form->AddRow(GetLabel(*option), GetDescription(*option));
				row->GetParent()->IsVisibleFunc = [source, option]() { return (!source->IsVisible || source->IsVisible(*option)); };
				AddEditor(context, *row, *option, source);
				if (source->IsReadOnly && option->Type != ServerOptionType::Events && option->Type != ServerOptionType::Mutators) {
					// Events and mutators are listed in a window of their own, which can be opened
					row->IsEnabledFunc = [source]() { return !source->IsReadOnly(); };
				}
				if (source->GetNote) {
					auto hasNote = [source, option]() { return !source->GetNote(*option).empty(); };
					auto* gap = row->Add<Element>();
					gap->Width = 6.0f;
					gap->IsVisibleFunc = hasNote;
					auto* note = row->Add<Label>(StringView(), Theme::TextDim);
					note->TextFunc = [source, option]() { return source->GetNote(*option); };
					note->IsVisibleFunc = hasNote;
				}
				auto* reset = row->Add<Button>(StringView(), StockIcon::CloseSmall, [source, option]() { source->ResetValue(*option); });
				reset->Style = ButtonStyle::Flat;
				reset->Tooltip = source->ResetTooltip;
				// A button with only an icon would be higher than the row
				reset->Width = reset->Height = Theme::ButtonHeight;
				auto canReset = [source, option]() { return (source->IsOwn(*option) && (!source->IsReadOnly || !source->IsReadOnly())); };
				reset->IsVisibleFunc = canReset;
				// Its place stays empty without it, so the value next to it doesn't move
				auto* place = row->Add<Element>();
				place->Width = Theme::ButtonHeight;
				place->IsVisibleFunc = [canReset]() { return !canReset(); };
			}
		}
	}

	void OptionForm::ShowSecretDialog(IPanelContext& context, const ServerOption& option, const std::shared_ptr<Source>& source)
	{
		auto dialog = std::make_unique<Dialog>(GetLabel(option));
		Dialog* dialogPtr = dialog.get();
		if (!GetDescription(option).empty()) {
			dialog->GetContent()->Add<WrappedLabel>(GetDescription(option), Theme::TextDim);
		}
		auto* textBox = dialog->GetContent()->Add<TextBox>();
		textBox->MaxLength = 500;
		textBox->Placeholder = _x("admin", "New value");
		textBox->Masked = (option.Name == "ServerPassword"_s);

		const ServerOption* o = &option;
		dialog->AddButton(_x("admin", "Save"), [dialogPtr, textBox, o, source]() {
			String text = textBox->Text.trimmed();
			if (!text.empty()) {
				source->SetValue(*o, JsonValue(text));
				dialogPtr->Close();
			}
		}, true);
		auto* remove = dialog->AddButton(_x("admin", "Remove"), [dialogPtr, o, source]() {
			// Also if it's set by an included file
			source->SetValue(*o, JsonValue(""_s));
			dialogPtr->Close();
		});
		remove->IsEnabledFunc = [o, source]() { return (source->IsSecretSet && source->IsSecretSet(*o)); };
		dialog->AddButton(_x("admin", "Cancel"), [dialogPtr]() { dialogPtr->Close(); });
		PanelParts::ShowModal(context.GetSurface(), Death::move(dialog), textBox);
	}

	void OptionForm::ShowEventsDialog(IPanelContext& context, const ServerOption& option, const std::shared_ptr<Source>& source)
	{
		auto dialog = std::make_unique<Dialog>(GetLabel(option), true);
		Dialog* dialogPtr = dialog.get();
		const ServerOption* o = &option;
		for (StringView name : EventNames) {
			auto isSet = [o, source, name]() {
				JsonValue value;
				source->GetValue(*o, value);
				ServerConfiguration serverConfig{};
				JsonValue single = JsonValue::MakeArray();
				single.Append(name);
				ServerConfiguration wanted{};
				o->Read(value, serverConfig);
				o->Read(single, wanted);
				return ((serverConfig.WebhookEvents & wanted.WebhookEvents) == wanted.WebhookEvents);
			};
			auto* checkBox = dialog->GetContent()->Add<CheckBox>(GetEventTitle(name), isSet, [o, source, name](bool isChecked) {
				JsonValue value, result = JsonValue::MakeArray();
				source->GetValue(*o, value);
				// Written by names of the events, without the ones that stand for more of them
				ServerConfiguration serverConfig{};
				o->Read(value, serverConfig);
				o->Write(serverConfig, value);
				for (const JsonValue& item : value.GetElements()) {
					if (item.AsString() != name) {
						result.Append(item);
					}
				}
				if (isChecked) {
					result.Append(name);
				}
				source->SetValue(*o, result);
			});
			checkBox->IsEnabledFunc = [source]() { return (!source->IsReadOnly || !source->IsReadOnly()); };
		}
		dialog->AddButton(_x("admin", "Close"), [dialogPtr]() { dialogPtr->Close(); }, true);
		PanelParts::ShowModal(context.GetSurface(), Death::move(dialog));
	}

	namespace
	{
		/** Chooses mutators, each has a check box, in a list, because there can be hundreds of them */
		class MutatorsDialog : public Dialog
		{
			DEATH_RUNTIME_OBJECT(Dialog);

		public:
			MutatorsDialog(IPanelContext& context, const ServerOption& option, const std::shared_ptr<OptionForm::Source>& source)
				: Dialog(OptionForm::GetLabel(option)), _context(context), _option(option), _source(source), _knownCount(-1), _boxWidth(0.0f)
			{
				Resizable = true;
				MinResizeSize = Vector2f(260.0f, 160.0f);
				Stack* content = GetContent();
				auto* top = content->Add<Stack>(Orientation::Horizontal, Theme::Spacing);
				_search = top->Add<TextBox>();
				_search->Flex = 1.0f;
				_search->Placeholder = _x("admin", "Search");
				_search->OnChanged = [this](StringView text) {
					_filter = text;
					_knownCount = -1;
				};
				auto* selectAll = top->Add<Button>(_x("admin", "Select All"), StockIcon::None, [this]() { SwitchShown(true); });
				// TRANSLATORS: Button that unticks everything in the list
				auto* selectNone = top->Add<Button>(_x("admin", "Select None"), StockIcon::None, [this]() { SwitchShown(false); });
				for (Button* button : { selectAll, selectNone }) {
					button->IsEnabledFunc = [this]() { return !_rows.empty(); };
					button->IsVisibleFunc = [this]() { return !IsReadOnly(); };
				}

				auto* scroll = content->Add<ScrollView>();
				scroll->Flex = 1.0f;
				_list = scroll->SetContent<VirtualList>();
				_list->RowHeight = PanelParts::TwoLineRowHeight;
				_list->CountFunc = [this]() {
					UpdateRows();
					_list->EmptyText = (_context.GetMutators() == nullptr ? _x("admin", "Loading...") : !_filter.empty() ? _x("admin", "Nothing was found")
						// TRANSLATORS: Shown in place of the list of mutators (scripts), "Mutators" is name of a directory
						: _x("admin", "There are no mutators, copy them into the directory \"Mutators\" of the content or install a level pack with them"));
					return std::int32_t(_rows.size());
				};
				_list->RowText = [this](std::int32_t index) { return (IsValid(index) ? String(_rows[index].GetDisplayName()) : String()); };
				_list->RowTooltip = [this](std::int32_t index) { return (IsValid(index) ? _rows[index].Description : String()); };
				_list->DrawRow = [this](Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover) { DrawRow(painter, index, row, picked, hover); };
				_list->OnActivated = [this](std::int32_t index) { Toggle(index); };
				// The check box is switched by a single click, a double click anywhere in the row does it too
				_list->OnRowPressed = [this](std::int32_t index, Vector2f pos, const PointerEvent& event) {
					if (pos.X < _boxWidth && event.Clicks < 2) {
						Toggle(index);
					}
				};

				// TRANSLATORS: Button that removes a mutator (script) from the list in the configuration, unticking it only disables it
				auto* remove = AddButton(_x("admin", "Remove"), [this]() { Remove(_list->GetSelected()); });
				remove->Icon = StockIcon::Delete;
				remove->Tooltip = _x("admin", "Removes the mutator from the list, untick it only to disable it");
				remove->IsEnabledFunc = [this]() { return IsRemovable(_list->GetSelected()); };
				remove->IsVisibleFunc = [this]() { return !IsReadOnly(); };
				AddButton(_x("admin", "Close"), [this]() { Close(); }, true);

				for (const String& name : GetListed()) {
					_listedBefore.push_back(MutatorCatalog::GetEnabledName(name));
				}
			}

			TextBox* GetSearch() const {
				return _search;
			}

			Vector2f Measure(const Context& dialogContext, Vector2f available) override
			{
				// The size it was resized to stays for the session
				static Vector2f lastSize(440.0f, 360.0f);
				if (Width < 0.0f || Height < 0.0f) {
					float scale = std::max(dialogContext.Scale, 0.5f);
					Width = std::floor(std::min(available.X / scale, lastSize.X));
					Height = std::floor(std::min(available.Y * 0.94f / scale, lastSize.Y));
					_initialSize = Vector2f(Width, Height);
				} else if (Width != _initialSize.X || Height != _initialSize.Y) {
					lastSize = Vector2f(Width, Height);
				}
				return Dialog::Measure(dialogContext, available);
			}

		private:
			IPanelContext& _context;
			const ServerOption& _option;
			std::shared_ptr<OptionForm::Source> _source;
			TextBox* _search;
			VirtualList* _list;
			String _filter;
			SmallVector<AdminMutator, 0> _rows;
			SmallVector<String, 0> _inherited;		// Of the server, if it's a list of an entry of the playlist
			SmallVector<String, 0> _listedBefore;	// Those in the list when the window was opened
			std::int32_t _knownCount;		// Of known mutators when the rows were made, -1 to make them again
			float _boxWidth;				// From the left side of a row to the text, as it was drawn
			Vector2f _initialSize;			// The window was opened with

			bool IsValid(std::int32_t index) const {
				return (index >= 0 && index < std::int32_t(_rows.size()));
			}

			bool IsReadOnly() const {
				return (_source->IsReadOnly && _source->IsReadOnly());
			}

			// The list in the order it runs in, with the disabled ones
			SmallVector<String, 0> GetListed() const
			{
				JsonValue value;
				_source->GetValue(_option, value);
				RoundOptions round{};
				_option.Read(value, round);
				return Death::move(round.Mutators);
			}

			void SetListed(SmallVector<String, 0>&& listed)
			{
				RoundOptions round{};
				if (_source->GetInheritedValue) {
					// Only what differs from the server is written
					MutatorCatalog::GetDifference(_inherited, listed, round.Mutators);
					if (round.Mutators.empty()) {
						_source->ResetValue(_option);
						return;
					}
				} else {
					round.Mutators = Death::move(listed);
				}
				JsonValue value;
				_option.Write(round, value);
				_source->SetValue(_option, value);
			}

			static bool Contains(ArrayView<const String> names, StringView name)
			{
				for (const String& item : names) {
					if (MutatorCatalog::IsSame(item, name)) {
						return true;
					}
				}
				return false;
			}

			void UpdateRows()
			{
				const auto* mutators = _context.GetMutators();
				std::int32_t knownCount = (mutators != nullptr ? std::int32_t(mutators->size()) : -2);
				if (knownCount == _knownCount) {
					return;
				}
				_knownCount = knownCount;
				_rows.clear();
				if (mutators == nullptr) {
					return;
				}
				_inherited.clear();
				if (_source->GetInheritedValue) {
					JsonValue inheritedValue;
					_source->GetInheritedValue(_option, inheritedValue);
					RoundOptions inherited{};
					_option.Read(inheritedValue, inherited);
					_inherited = Death::move(inherited.Mutators);
				}
				// Those in the list first, also if the server doesn't have them or if they're disabled, so they can be enabled again
				// without looking for them
				SmallVector<String, 0> used = GetListed();
				for (String& name : used) {
					name = MutatorCatalog::GetEnabledName(name);
				}
				auto add = [this](const AdminMutator& mutator) {
					if (_filter.empty() || PanelParts::MatchesFilter(String(mutator.Name + " "_s + mutator.Title + " "_s + mutator.Description + " "_s + mutator.Source), _filter)) {
						_rows.push_back(mutator);
					}
				};
				for (const String& name : used) {
					const AdminMutator* known = nullptr;
					for (const AdminMutator& mutator : *mutators) {
						if (IsSameFile(mutator.Name, name)) {
							known = &mutator;
							break;
						}
					}
					AdminMutator row = (known != nullptr ? *known : AdminMutator{});
					if (known == nullptr) {
						row.Description = _x("admin", "The server doesn't have this mutator");
					}
					// It can be written without the level pack it comes from
					row.Name = name;
					add(row);
				}
				for (const AdminMutator& mutator : *mutators) {
					bool isUsed = false;
					for (const String& name : used) {
						isUsed |= IsSameFile(mutator.Name, name);
					}
					if (!isUsed) {
						add(mutator);
					}
				}
			}

			// A name without a level pack or a directory means also the one in it
			static bool IsSameFile(StringView known, StringView used)
			{
				if (MutatorCatalog::IsSame(known, used)) {
					return true;
				}
				StringView found = known.findLast('/');
				return (found != nullptr && known.hasPrefix('+') && !used.contains('/') && MutatorCatalog::IsSame(known.suffix(found.end()), used));
			}

			void Toggle(std::int32_t index)
			{
				if (!IsValid(index) || IsReadOnly()) {
					return;
				}
				StringView name = _rows[index].Name;
				SmallVector<String, 0> listed = GetListed();
				String* found = FindListed(listed, name);
				if (Switch(listed, name, found == nullptr || MutatorCatalog::IsDisabled(*found))) {
					SetListed(Death::move(listed));
				}
			}

			// All in the list as it's shown, so only the found ones while something is searched for
			void SwitchShown(bool isEnabled)
			{
				if (IsReadOnly()) {
					return;
				}
				SmallVector<String, 0> listed = GetListed();
				bool isChanged = false;
				for (const AdminMutator& mutator : _rows) {
					const String* found = FindListed(listed, mutator.Name);
					if ((found != nullptr && !MutatorCatalog::IsDisabled(*found)) == isEnabled) {
						continue;
					}
					if (!Switch(listed, mutator.Name, isEnabled)) {
						break;
					}
					isChanged = true;
				}
				if (isChanged) {
					SetListed(Death::move(listed));
				}
			}

			// Returns `false` if there are too many of them already
			bool Switch(SmallVectorImpl<String>& listed, StringView name, bool isEnabled)
			{
				String* found = FindListed(listed, name);
				if (!isEnabled) {
					if (found == nullptr) {
						return true;
					}
					if (Contains(_listedBefore, name) || FindListed(_inherited, name) != nullptr) {
						// It stays in its place in the list, so it can be enabled again
						*found = MutatorCatalog::GetDisabledName(name);
					} else {
						// Only ticked by mistake
						listed.erase(found);
					}
					return true;
				}
				std::uint32_t enabledCount = 0;
				for (const String& item : listed) {
					enabledCount += (MutatorCatalog::IsDisabled(item) ? 0 : 1);
				}
				if (enabledCount >= MutatorCatalog::MaxCount) {
					_context.GetSurface().ShowToast(_x("admin", "Too many mutators are chosen"), StockIcon::Warning);
					return false;
				}
				if (found != nullptr) {
					*found = name;
				} else {
					listed.push_back(name);
				}
				return true;
			}

			static String* FindListed(SmallVectorImpl<String>& listed, StringView name)
			{
				for (String& item : listed) {
					if (MutatorCatalog::IsSame(MutatorCatalog::GetEnabledName(item), name)) {
						return &item;
					}
				}
				return nullptr;
			}

			// One of the server is removed in the options of the server, here it can be only disabled
			bool IsRemovable(std::int32_t index)
			{
				if (!IsValid(index) || IsReadOnly() || FindListed(_inherited, _rows[index].Name) != nullptr) {
					return false;
				}
				SmallVector<String, 0> listed = GetListed();
				return (FindListed(listed, _rows[index].Name) != nullptr);
			}

			void Remove(std::int32_t index)
			{
				if (!IsRemovable(index)) {
					return;
				}
				String name = _rows[index].Name;
				SmallVector<String, 0> listed = GetListed();
				listed.erase(FindListed(listed, name));
				SetListed(Death::move(listed));
				for (std::size_t i = 0; i < _listedBefore.size(); i++) {
					if (MutatorCatalog::IsSame(_listedBefore[i], name)) {
						_listedBefore.erase(_listedBefore.begin() + i);
						break;
					}
				}
				// It goes back among the others
				_knownCount = -1;
				_list->SetSelected(-1, false);
			}

			void DrawRow(Painter& painter, std::int32_t index, const Rectf& row, bool picked, float hover)
			{
				if (!IsValid(index)) {
					return;
				}
				const AdminMutator& mutator = _rows[index];
				SmallVector<String, 0> listed = GetListed();
				const String* found = FindListed(listed, mutator.Name);
				bool isUsed = (found != nullptr && !MutatorCatalog::IsDisabled(*found));
				const String* inherited = FindListed(_inherited, mutator.Name);

				Rectf upper, lower;
				PanelParts::DrawTwoLineRow(painter, row, picked, hover, upper, lower);
				float size = painter.Px(10.0f), gap = painter.Px(Theme::Padding) * 2.0f;
				Rectf box(upper.X, std::round(upper.Y + (upper.H - size) * 0.5f), size, size);
				CheckBox::DrawBox(painter, box, isUsed);
				_boxWidth = (upper.X - row.X) + size + gap;
				for (Rectf* line : { &upper, &lower }) {
					line->X += size + gap;
					line->W -= size + gap;
				}
				painter.PushClip(row);
				if (!mutator.Source.empty()) {
					PanelParts::DrawRightText(painter, upper, mutator.Source, Theme::TextDim);
				}
				painter.PushClip(upper);
				painter.TextInRect(mutator.GetDisplayName(), upper, IsReadOnly() ? Theme::TextDim : Theme::Text);
				painter.PopClip();
				StringView separator = mutator.Name.findLast('/');
				StringView fileName = (separator != nullptr ? mutator.Name.suffix(separator.end()) : StringView(mutator.Name));
				String details = (mutator.Description.empty() ? String(fileName) : String(fileName + " - "_s + mutator.Description));
				if (inherited != nullptr && !MutatorCatalog::IsDisabled(*inherited)) {
					// TRANSLATORS: State of a mutator (script) chosen in the options of the server, in a list for one round of the playlist
					PanelParts::DrawRightText(painter, lower, isUsed ? _x("admin", "Runs in every round") : _x("admin", "Disabled in this round"), isUsed ? Theme::TextDim : Theme::TextAccent);
				} else if (found != nullptr && !isUsed) {
					// TRANSLATORS: State of a mutator (script) that is in the list of the server, but doesn't run
					PanelParts::DrawRightText(painter, lower, _x("admin", "Disabled"), Theme::TextAccent);
				}
				painter.PushClip(lower);
				painter.TextInRect(details, lower, Theme::TextDim);
				painter.PopClip();
				painter.PopClip();
			}
		};
	}

	void OptionForm::ShowMutatorsDialog(IPanelContext& context, const ServerOption& option, const std::shared_ptr<Source>& source)
	{
		auto dialog = std::make_unique<MutatorsDialog>(context, option, source);
		TextBox* search = dialog->GetSearch();
		PanelParts::ShowModal(context.GetSurface(), Death::move(dialog), search);
	}
}

#endif
