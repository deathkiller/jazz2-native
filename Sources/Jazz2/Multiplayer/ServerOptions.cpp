#include "ServerOptions.h"

#if defined(WITH_MULTIPLAYER)

#include "MutatorCatalog.h"
#include "NetworkManagerBase.h"
#include "Teams.h"

#include <Containers/StringUtils.h>
#include <Core/Json/JsonValue.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr std::uint32_t MaxLapCount = 80;

		template<class T>
		struct MemberTraits;

		template<class TOwner, class TValue>
		struct MemberTraits<TValue TOwner::*>
		{
			using Owner = TOwner;
			using Value = TValue;
		};

		template<auto Member>
		using OwnerOf = typename MemberTraits<decltype(Member)>::Owner;

		template<auto Member>
		const auto& Get(const void* source) {
			return static_cast<const OwnerOf<Member>*>(source)->*Member;
		}

		template<auto Member>
		auto& Get(void* target) {
			return static_cast<OwnerOf<Member>*>(target)->*Member;
		}

		template<auto Member>
		void CopyValue(const void* source, void* target) {
			Get<Member>(target) = Get<Member>(source);
		}

		template<auto Member>
		bool AreEqual(const void* a, const void* b) {
			return (Get<Member>(a) == Get<Member>(b));
		}

		bool ReadInteger(const ServerOption& option, const JsonValue& value, std::int64_t& result)
		{
			return (ServerOption::TryGetInteger(value, result) && result >= option.Min && result <= option.Max);
		}

		constexpr std::uint32_t AllModes = UINT32_MAX;

		template<class ...T>
		constexpr std::uint32_t Modes(T... modes) {
			return ((1u << std::uint32_t(modes)) | ...);
		}

		constexpr std::uint32_t NotCooperation = ~Modes(MpGameMode::Cooperation);
		constexpr std::uint32_t RaceModes = Modes(MpGameMode::Race, MpGameMode::TeamRace);
		constexpr std::uint32_t TreasureModes = Modes(MpGameMode::TreasureHunt, MpGameMode::TeamTreasureHunt);
		constexpr std::uint32_t LivesModes = Modes(MpGameMode::LastRabbitStanding, MpGameMode::ExtendedLastRabbitStanding, MpGameMode::TeamLastRabbitStanding);
		constexpr std::uint32_t FlagModes = Modes(MpGameMode::CaptureTheFlag, MpGameMode::DeathCaptureTheFlag, MpGameMode::FlagRun);
		// The same ones as in IsTeamGameMode()
		constexpr std::uint32_t TeamModes = Modes(MpGameMode::TeamBattle, MpGameMode::TeamRace, MpGameMode::TeamTreasureHunt, MpGameMode::CaptureTheFlag,
			MpGameMode::TeamLastRabbitStanding, MpGameMode::Jailbreak, MpGameMode::DeathCaptureTheFlag, MpGameMode::FlagRun, MpGameMode::Domination, MpGameMode::HeadHunters);
		constexpr std::uint32_t ScoreModes = NotCooperation & ~(RaceModes | TreasureModes | LivesModes);
		// The score of a team is made of kills in these
		constexpr std::uint32_t TeamKillModes = Modes(MpGameMode::TeamBattle, MpGameMode::DeathCaptureTheFlag);
		constexpr std::uint32_t OvertimeModes = NotCooperation & ~(TreasureModes | Modes(MpGameMode::CaptureTheFlag, MpGameMode::DeathCaptureTheFlag));

		struct GameModeName
		{
			MpGameMode Mode;
			StringView Name;
			StringView Abbreviation;
		};

		constexpr GameModeName GameModeNames[] = {
			{ MpGameMode::Battle, "battle"_s, "b"_s },
			{ MpGameMode::TeamBattle, "teambattle"_s, "tb"_s },
			{ MpGameMode::Race, "race"_s, "r"_s },
			{ MpGameMode::TeamRace, "teamrace"_s, "tr"_s },
			{ MpGameMode::TreasureHunt, "treasurehunt"_s, "th"_s },
			{ MpGameMode::TeamTreasureHunt, "teamtreasurehunt"_s, "tth"_s },
			{ MpGameMode::CaptureTheFlag, "capturetheflag"_s, "ctf"_s },
			{ MpGameMode::Cooperation, "cooperation"_s, "c"_s },
			{ MpGameMode::RoastTag, "roasttag"_s, "rt"_s },
			{ MpGameMode::LastRabbitStanding, "lastrabbitstanding"_s, "lrs"_s },
			{ MpGameMode::ExtendedLastRabbitStanding, "extendedlastrabbitstanding"_s, "xlrs"_s },
			{ MpGameMode::Pestilence, "pestilence"_s, "pest"_s },
			{ MpGameMode::TeamLastRabbitStanding, "teamlastrabbitstanding"_s, "tlrs"_s },
			{ MpGameMode::Jailbreak, "jailbreak"_s, "jb"_s },
			{ MpGameMode::DeathCaptureTheFlag, "deathcapturetheflag"_s, "dctf"_s },
			{ MpGameMode::FlagRun, "flagrun"_s, "fr"_s },
			{ MpGameMode::Domination, "domination"_s, "dom"_s },
			{ MpGameMode::HeadHunters, "headhunters"_s, "head"_s }
		};

		struct WebhookEventName
		{
			WebhookEventType Event;
			StringView Name;
			StringView OtherName;
		};

		constexpr WebhookEventName WebhookEventNames[] = {
			{ WebhookEventType::ServerLifecycle, "ServerLifecycle"_s, {} },
			{ WebhookEventType::PlayerConnected, "PlayerConnected"_s, "PlayerJoined"_s },
			{ WebhookEventType::PlayerDisconnected, "PlayerDisconnected"_s, "PlayerLeft"_s },
			{ WebhookEventType::PlayerKicked, "PlayerKicked"_s, {} },
			{ WebhookEventType::LevelChanged, "LevelChanged"_s, {} },
			{ WebhookEventType::RoundStarted, "RoundStarted"_s, {} },
			{ WebhookEventType::RoundEnded, "RoundEnded"_s, {} },
			{ WebhookEventType::ChampionshipEnded, "ChampionshipEnded"_s, "Championship"_s },
			{ WebhookEventType::ChatMessages, "ChatMessages"_s, "Chat"_s },
			{ WebhookEventType::PlayerRoasted, "PlayerRoasted"_s, "Roasted"_s },
			{ WebhookEventType::PlayerLapFinished, "PlayerLapFinished"_s, "LapFinished"_s },
			{ WebhookEventType::FlagCaptured, "FlagCaptured"_s, {} },
			{ WebhookEventType::Default, "Default"_s, {} },
			{ WebhookEventType::All, "All"_s, {} }
		};

		WebhookEventType NameToWebhookEvent(StringView name)
		{
			String lowercaseName = StringUtils::lowercase(name);
			for (const WebhookEventName& item : WebhookEventNames) {
				if (lowercaseName == StringUtils::lowercase(item.Name) || (!item.OtherName.empty() && lowercaseName == StringUtils::lowercase(item.OtherName))) {
					return item.Event;
				}
			}
			LOGW("Unknown webhook event \"{}\" in server configuration, ignoring", name);
			return WebhookEventType::None;
		}

		template<auto Member>
		constexpr ServerOption Bool(StringView name, ServerOptionFlags flags = ServerOptionFlags::None, std::uint32_t gameModes = AllModes)
		{
			return { name, ServerOptionType::Bool, flags, 0, 1, gameModes,
				[](const ServerOption&, const JsonValue& value, void* target) { return ServerOption::TryGetBool(value, Get<Member>(target)); },
				[](const void* source, JsonValue& value) { value = Get<Member>(source); },
				CopyValue<Member>, AreEqual<Member> };
		}

		template<auto Member, auto IsSetMember>
		constexpr ServerOption OptionalBool(StringView name, ServerOptionFlags flags, std::uint32_t gameModes = AllModes)
		{
			return { name, ServerOptionType::OptionalBool, flags, 0, 1, gameModes,
				[](const ServerOption&, const JsonValue& value, void* target) {
					if (!ServerOption::TryGetBool(value, Get<Member>(target))) {
						return false;
					}
					Get<IsSetMember>(target) = true;
					return true;
				},
				[](const void* source, JsonValue& value) { value = (Get<IsSetMember>(source) ? JsonValue(Get<Member>(source)) : JsonValue()); },
				[](const void* source, void* target) { CopyValue<Member>(source, target); CopyValue<IsSetMember>(source, target); },
				[](const void* a, const void* b) { return (AreEqual<IsSetMember>(a, b) && (!Get<IsSetMember>(a) || AreEqual<Member>(a, b))); } };
		}

		template<auto Member>
		constexpr ServerOption Integer(StringView name, ServerOptionFlags flags, std::int64_t min, std::int64_t max, std::uint32_t gameModes = AllModes)
		{
			return { name, ServerOptionType::Integer, flags, min, max, gameModes,
				[](const ServerOption& option, const JsonValue& value, void* target) {
					std::int64_t number;
					if (!ReadInteger(option, value, number)) {
						return false;
					}
					auto& result = Get<Member>(target);
					result = std::remove_reference_t<decltype(result)>(number);
					return true;
				},
				[](const void* source, JsonValue& value) { value = std::int64_t(Get<Member>(source)); },
				CopyValue<Member>, AreEqual<Member> };
		}

		template<auto Member>
		constexpr ServerOption Text(StringView name, ServerOptionFlags flags = ServerOptionFlags::None)
		{
			return { name, ServerOptionType::Text, flags, 0, 0, AllModes,
				[](const ServerOption&, const JsonValue& value, void* target) { return value.TryGet(Get<Member>(target)); },
				[](const void* source, JsonValue& value) { value = Get<Member>(source); },
				CopyValue<Member>, AreEqual<Member> };
		}

		constexpr ServerOption With(ServerOption option, bool (*readFunc)(const ServerOption&, const JsonValue&, void*))
		{
			option.ReadFunc = readFunc;
			return option;
		}

		constexpr ServerOption With(ServerOption option, ServerOptionType type)
		{
			option.Type = type;
			return option;
		}

		bool ReadReforgedGameplay(const ServerOption&, const JsonValue& value, void* target)
		{
			auto* round = static_cast<RoundOptions*>(target);
			if (!ServerOption::TryGetBool(value, round->ReforgedGameplay)) {
				return false;
			}
			// Ledge climbing is a part of reforged gameplay, so it follows it unless it's specified explicitly
			round->AllowLedgeClimb = round->ReforgedGameplay;
			return true;
		}

		bool ReadTotalLaps(const ServerOption&, const JsonValue& value, void* target)
		{
			std::int64_t laps;
			if (!ServerOption::TryGetInteger(value, laps) || laps <= 0 || laps > INT32_MAX) {
				return false;
			}
			static_cast<RoundOptions*>(target)->TotalLaps = std::min(std::uint32_t(laps), MaxLapCount);
			return true;
		}

		bool ReadOvertimeSecs(const ServerOption&, const JsonValue& value, void* target)
		{
			std::int64_t secs;
			if (!ServerOption::TryGetInteger(value, secs) || secs > INT32_MAX) {
				return false;
			}
			static_cast<RoundOptions*>(target)->OvertimeSecs = (secs >= 0 ? std::int32_t(secs) : -1);
			return true;
		}

		bool ReadWebhookUrl(const ServerOption&, const JsonValue& value, void* target)
		{
			StringView url;
			if (!value.TryGet(url)) {
				return false;
			}
			url = url.trimmed();
			String lowercaseUrl = StringUtils::lowercase(url);
			if (!url.empty() && !lowercaseUrl.hasPrefix("https://"_s) && !lowercaseUrl.hasPrefix("http://"_s)) {
				LOGW("Specified webhook URL is ignored, it has to start with \"https://\"");
				return false;
			}
			static_cast<ServerConfiguration*>(target)->WebhookUrl = url;
			return true;
		}

		void AddAddress(const JsonValue& value, SmallVector<String, 0>& addresses)
		{
			StringView trimmed = value.AsString().trimmed();
			if (trimmed.empty()) {
				return;
			}

			StringView address; std::uint16_t port;
			if (!NetworkManagerBase::TrySplitAddressAndPort(trimmed, address, port) ||
				(!NetworkManagerBase::IsAddressValid(address) && !NetworkManagerBase::IsDomainValid(address))) {
				LOGW("Specified server address override \"{}\" is invalid, ignoring", trimmed);
				return;
			}
			addresses.emplace_back(trimmed);
		}

		constexpr ServerOption Addresses(StringView name)
		{
			return { name, ServerOptionType::Addresses, ServerOptionFlags::None, 0, 0, AllModes,
				[](const ServerOption&, const JsonValue& value, void* target) {
					// A single address is still accepted, because that's what most servers need
					if (!value.IsArray() && !value.IsString()) {
						return false;
					}
					auto& addresses = static_cast<ServerConfiguration*>(target)->ServerAddressOverrides;
					addresses.clear();
					if (value.IsArray()) {
						for (const JsonValue& item : value.GetElements()) {
							AddAddress(item, addresses);
						}
					} else {
						AddAddress(value, addresses);
					}
					return true;
				},
				[](const void* source, JsonValue& value) {
					value = JsonValue::MakeArray();
					for (const String& address : static_cast<const ServerConfiguration*>(source)->ServerAddressOverrides) {
						value.Append(address);
					}
				},
				CopyValue<&ServerConfiguration::ServerAddressOverrides>,
				[](const void* a, const void* b) {
					const auto& first = static_cast<const ServerConfiguration*>(a)->ServerAddressOverrides;
					const auto& second = static_cast<const ServerConfiguration*>(b)->ServerAddressOverrides;
					if (first.size() != second.size()) {
						return false;
					}
					for (std::size_t i = 0; i < first.size(); i++) {
						if (first[i] != second[i]) {
							return false;
						}
					}
					return true;
				} };
		}

		constexpr ServerOption GameMode(StringView name, ServerOptionFlags flags)
		{
			return { name, ServerOptionType::GameMode, flags, 0, 0, AllModes,
				[](const ServerOption&, const JsonValue& value, void* target) {
					StringView text;
					if (!value.TryGet(text)) {
						return false;
					}
					MpGameMode gameMode = ServerOption::NameToGameMode(text);
					if (gameMode == MpGameMode::Unknown) {
						LOGW("Unknown game mode \"{}\" in server configuration, ignoring", text);
						return false;
					}
					static_cast<RoundOptions*>(target)->GameMode = gameMode;
					return true;
				},
				[](const void* source, JsonValue& value) { value = ServerOption::GameModeToName(static_cast<const RoundOptions*>(source)->GameMode); },
				CopyValue<&RoundOptions::GameMode>, AreEqual<&RoundOptions::GameMode> };
		}

		constexpr ServerOption Events(StringView name)
		{
			return { name, ServerOptionType::Events, ServerOptionFlags::None, 0, 0, AllModes,
				[](const ServerOption&, const JsonValue& value, void* target) {
					if (!value.IsArray()) {
						return false;
					}
					WebhookEventType events = WebhookEventType::None;
					for (const JsonValue& item : value.GetElements()) {
						StringView eventName;
						if (item.TryGet(eventName)) {
							events |= NameToWebhookEvent(eventName);
						}
					}
					static_cast<ServerConfiguration*>(target)->WebhookEvents = events;
					return true;
				},
				[](const void* source, JsonValue& value) {
					WebhookEventType events = static_cast<const ServerConfiguration*>(source)->WebhookEvents;
					value = JsonValue::MakeArray();
					for (const WebhookEventName& item : WebhookEventNames) {
						if (item.Event != WebhookEventType::Default && item.Event != WebhookEventType::All && (events & item.Event) == item.Event) {
							value.Append(item.Name);
						}
					}
				},
				CopyValue<&ServerConfiguration::WebhookEvents>, AreEqual<&ServerConfiguration::WebhookEvents> };
		}

		constexpr ServerOption Mutators(StringView name)
		{
			return { name, ServerOptionType::Mutators, ServerOptionFlags::Round, 0, 0, AllModes,
				[](const ServerOption&, const JsonValue& value, void* target) {
					// A single one is accepted too
					if (!value.IsArray() && !value.IsString()) {
						return false;
					}
					SmallVector<String, 0> mutators;
					auto add = [&mutators](const JsonValue& item) {
						StringView text;
						if (!item.TryGet(text) || text.trimmed().empty()) {
							return;
						}
						String normalized = MutatorCatalog::NormalizeName(text);
						if (normalized.empty()) {
							LOGW("Specified mutator \"{}\" isn't a valid name, ignoring", text);
							return;
						}
						std::uint32_t enabledCount = 0;
						for (const String& other : mutators) {
							if (MutatorCatalog::IsSame(MutatorCatalog::GetEnabledName(other), MutatorCatalog::GetEnabledName(normalized))) {
								return;
							}
							enabledCount += (MutatorCatalog::IsDisabled(other) ? 0 : 1);
						}
						if (mutators.size() >= MutatorCatalog::MaxListedCount || (enabledCount >= MutatorCatalog::MaxCount && !MutatorCatalog::IsDisabled(normalized))) {
							LOGW("Too many mutators are specified, \"{}\" is ignored", text);
							return;
						}
						mutators.push_back(Death::move(normalized));
					};
					if (value.IsArray()) {
						for (const JsonValue& item : value.GetElements()) {
							add(item);
						}
					} else {
						add(value);
					}
					static_cast<RoundOptions*>(target)->Mutators = Death::move(mutators);
					return true;
				},
				[](const void* source, JsonValue& value) {
					value = JsonValue::MakeArray();
					for (const String& mutator : static_cast<const RoundOptions*>(source)->Mutators) {
						value.Append(mutator);
					}
				},
				CopyValue<&RoundOptions::Mutators>,
				[](const void* a, const void* b) {
					return MutatorCatalog::AreSame(static_cast<const RoundOptions*>(a)->Mutators, static_cast<const RoundOptions*>(b)->Mutators);
				} };
		}

		constexpr ServerOptionFlags None = ServerOptionFlags::None;
		constexpr ServerOptionFlags Round = ServerOptionFlags::Round;
		constexpr ServerOptionFlags Live = ServerOptionFlags(std::uint8_t(ServerOptionFlags::Round) | std::uint8_t(ServerOptionFlags::Live));
		constexpr ServerOptionFlags Restart = ServerOptionFlags::Restart;
		constexpr ServerOptionFlags Secret = ServerOptionFlags::Secret;

		const ServerOption Options[] = {
			Text<&ServerConfiguration::ServerName>("ServerName"_s),
			Addresses("ServerAddressOverride"_s),
			Text<&ServerConfiguration::ServerPassword>("ServerPassword"_s, Secret),
			Text<&ServerConfiguration::WelcomeMessage>("WelcomeMessage"_s),
			Integer<&ServerConfiguration::MaxPlayerCount>("MaxPlayerCount"_s, None, 1, UINT32_MAX),
			Integer<&ServerConfiguration::MinPlayerCount>("MinPlayerCount"_s, None, 1, UINT32_MAX),
			Integer<&ServerConfiguration::ServerPort>("ServerPort"_s, Restart, 1, UINT16_MAX),
#if defined(WITH_WEBSOCKET)
			Integer<&ServerConfiguration::WsPort>("WsPort"_s, Restart, 0, UINT16_MAX),
			Text<&ServerConfiguration::WsCertPath>("WsCertPath"_s, Restart),
			Text<&ServerConfiguration::WsKeyPath>("WsKeyPath"_s, Restart),
#endif
			Bool<&ServerConfiguration::IsPrivate>("IsPrivate"_s, Restart),
			Bool<&ServerConfiguration::AllowLocalDiscovery>("AllowLocalDiscovery"_s, Restart),
			Bool<&ServerConfiguration::AllowAssetStreaming>("AllowAssetStreaming"_s),
#if defined(WITH_LEVEL_PACKS)
			Integer<&ServerConfiguration::MaxPackUploadSizeMB>("MaxPackUploadSizeMB"_s, None, 0, 1024),
#endif
			Bool<&ServerConfiguration::KickPlayersWithoutScripts>("KickPlayersWithoutScripts"_s),
			Bool<&ServerConfiguration::RequiresDiscordAuth>("RequiresDiscordAuth"_s),
			With(Integer<&ServerConfiguration::AllowedPlayerTypes>("AllowedPlayerTypes"_s, None, 1, UINT8_MAX), ServerOptionType::PlayerTypes),
			Integer<&ServerConfiguration::IdleSpectateTimeSecs>("IdleSpectateTimeSecs"_s, None, INT32_MIN, INT32_MAX),
			Integer<&ServerConfiguration::IdleKickTimeSecs>("IdleKickTimeSecs"_s, None, INT32_MIN, INT32_MAX),
			Integer<&ServerConfiguration::ReconnectWindowSecs>("ReconnectWindowSecs"_s, None, INT32_MIN, INT32_MAX),
			Bool<&ServerConfiguration::AllowCheats>("AllowCheats"_s),
			Integer<&ServerConfiguration::AntiCheat>("AntiCheat"_s, None, std::int64_t(AntiCheatMode::Disabled), std::int64_t(AntiCheatMode::Strict)),
			Bool<&ServerConfiguration::AntiCheatKick>("AntiCheatKick"_s),
			Integer<&ServerConfiguration::AntiCheatBanTimeSecs>("AntiCheatBanTimeSecs"_s, None, INT32_MIN, INT32_MAX),
			With(Text<&ServerConfiguration::WebhookUrl>("WebhookUrl"_s, Secret), ReadWebhookUrl),
			Events("WebhookEvents"_s),
			Bool<&ServerConfiguration::RandomizePlaylist>("RandomizePlaylist"_s),
			Integer<&ServerConfiguration::TotalPlayerPoints>("TotalPlayerPoints"_s, None, 0, INT32_MAX),
			Integer<&ServerConfiguration::MaxTeamSizeDiff>("MaxTeamSizeDiff"_s, None, 1, INT8_MAX),
			Bool<&ServerConfiguration::EnableSpectate>("EnableSpectate"_s),
			Bool<&ServerConfiguration::EnableFreeCamera>("EnableFreeCamera"_s),
			Bool<&ServerConfiguration::AllowJoinDuringRound>("AllowJoinDuringRound"_s),
			Integer<&ServerConfiguration::JoinCooldownSecs>("JoinCooldownSecs"_s, None, 0, INT32_MAX),

			GameMode("GameMode"_s, Round),
			Mutators("Mutators"_s),
			// Has to be read before the ledge climbing, which follows it
			With(Bool<&RoundOptions::ReforgedGameplay>("ReforgedGameplay"_s, Round), ReadReforgedGameplay),
			Bool<&RoundOptions::AllowLedgeClimb>("AllowLedgeClimb"_s, Round),
			OptionalBool<&RoundOptions::AllowMinimap, &RoundOptions::AllowMinimapSet>("AllowMinimap"_s, Round),
			OptionalBool<&RoundOptions::AllowExtendedView, &RoundOptions::AllowExtendedViewSet>("AllowExtendedView"_s, Live),
			Bool<&RoundOptions::ColorizePlayersByTeam>("ColorizePlayersByTeam"_s, Round, TeamModes),
			Bool<&RoundOptions::Elimination>("Elimination"_s, Round),
			OptionalBool<&RoundOptions::PlayerCollision, &RoundOptions::PlayerCollisionSet>("PlayerCollision"_s, Round),
			OptionalBool<&RoundOptions::PlayerStacking, &RoundOptions::PlayerStackingSet>("PlayerStacking"_s, Round),
			Integer<&RoundOptions::TeamCount>("TeamCount"_s, Round, 2, MaxTeamCount, TeamModes),
			Bool<&RoundOptions::AutoBalanceTeams>("AutoBalanceTeams"_s, Live, TeamModes),
			Bool<&RoundOptions::AllowTeamSelection>("AllowTeamSelection"_s, Live, TeamModes),
			Bool<&RoundOptions::FriendlyFire>("FriendlyFire"_s, Live, TeamModes),
			Integer<&RoundOptions::InitialPlayerHealth>("InitialPlayerHealth"_s, Round, INT32_MIN, INT32_MAX),
			Integer<&RoundOptions::MaxGameTimeSecs>("MaxGameTimeSecs"_s, Round, 0, INT32_MAX, NotCooperation),
			Integer<&RoundOptions::PreGameSecs>("PreGameSecs"_s, Round, 0, INT32_MAX, NotCooperation),
			Integer<&RoundOptions::SpawnInvulnerableSecs>("SpawnInvulnerableSecs"_s, Round, 0, INT32_MAX, NotCooperation),
			Integer<&RoundOptions::TotalKills>("TotalKills"_s, Live, 1, INT32_MAX, ScoreModes),
			With(Integer<&RoundOptions::TotalLaps>("TotalLaps"_s, Live, 1, MaxLapCount, RaceModes), ReadTotalLaps),
			Integer<&RoundOptions::TotalTreasureCollected>("TotalTreasureCollected"_s, Live, 0, INT32_MAX, TreasureModes),
			With(Integer<&RoundOptions::OvertimeSecs>("OvertimeSecs"_s, Round, -1, INT32_MAX, OvertimeModes), ReadOvertimeSecs),
			Integer<&RoundOptions::PlayerLives>("PlayerLives"_s, Round, 1, 100, LivesModes),
			Integer<&RoundOptions::TeamLives>("TeamLives"_s, Round, 1, 100, Modes(MpGameMode::TeamLastRabbitStanding)),
			Integer<&RoundOptions::MaxTeamPlayersWithLives>("MaxTeamPlayersWithLives"_s, Round, 1, 32, Modes(MpGameMode::TeamLastRabbitStanding)),
			Bool<&RoundOptions::LateJoinersCanPlay>("LateJoinersCanPlay"_s, Round, LivesModes | Modes(MpGameMode::Pestilence)),
			Bool<&RoundOptions::ResetAllTeams>("ResetAllTeams"_s, Round, Modes(MpGameMode::DeathCaptureTheFlag, MpGameMode::Jailbreak)),
			Bool<&RoundOptions::AmplifyDamage>("AmplifyDamage"_s, Round, NotCooperation),
			Bool<&RoundOptions::AllowPassing>("AllowPassing"_s, Round, Modes(MpGameMode::FlagRun, MpGameMode::HeadHunters)),
			Integer<&RoundOptions::FlagPickupCooldownSecs>("FlagPickupCooldownSecs"_s, Round, 0, INT32_MAX, FlagModes),
			Integer<&RoundOptions::ExtraDroppedGems>("ExtraDroppedGems"_s, Round, 1, 10, Modes(MpGameMode::HeadHunters)),
			Bool<&RoundOptions::TransferDroppedGems>("TransferDroppedGems"_s, Round, Modes(MpGameMode::HeadHunters)),
			Bool<&RoundOptions::PunishSelfDeaths>("PunishSelfDeaths"_s, Round, (NotCooperation & ~TeamModes) | TeamKillModes),
			Bool<&RoundOptions::SelfDeathCostsTeamPoint>("SelfDeathCostsTeamPoint"_s, Round, TeamKillModes),
			Bool<&RoundOptions::FriendlyFireCostsTeamPoint>("FriendlyFireCostsTeamPoint"_s, Round, TeamKillModes)
		};
	}

	ArrayView<const ServerOption> ServerOption::GetAll()
	{
		return Options;
	}

	const ServerOption* ServerOption::Find(StringView name)
	{
		for (const ServerOption& option : Options) {
			if (option.Name == name) {
				return &option;
			}
		}
		return nullptr;
	}

	bool ServerOption::Read(const JsonValue& value, ServerConfiguration& serverConfig) const
	{
		return ReadFunc(*this, value, IsRound() ? static_cast<void*>(static_cast<RoundOptions*>(&serverConfig)) : &serverConfig);
	}

	bool ServerOption::Read(const JsonValue& value, RoundOptions& round) const
	{
		return (IsRound() && ReadFunc(*this, value, &round));
	}

	void ServerOption::Write(const ServerConfiguration& serverConfig, JsonValue& value) const
	{
		WriteFunc(IsRound() ? static_cast<const void*>(static_cast<const RoundOptions*>(&serverConfig)) : &serverConfig, value);
	}

	void ServerOption::Write(const RoundOptions& round, JsonValue& value) const
	{
		if (IsRound()) {
			WriteFunc(&round, value);
		}
	}

	void ServerOption::Copy(const ServerConfiguration& source, ServerConfiguration& target) const
	{
		if (IsRound()) {
			CopyFunc(static_cast<const RoundOptions*>(&source), static_cast<RoundOptions*>(&target));
		} else {
			CopyFunc(&source, &target);
		}
	}

	void ServerOption::Copy(const RoundOptions& source, RoundOptions& target) const
	{
		if (IsRound()) {
			CopyFunc(&source, &target);
		}
	}

	bool ServerOption::IsEqual(const ServerConfiguration& a, const ServerConfiguration& b) const
	{
		return (IsRound() ? IsEqualFunc(static_cast<const RoundOptions*>(&a), static_cast<const RoundOptions*>(&b)) : IsEqualFunc(&a, &b));
	}

	bool ServerOption::IsEqual(const RoundOptions& a, const RoundOptions& b) const
	{
		return (!IsRound() || IsEqualFunc(&a, &b));
	}

	void ServerOption::SetDefaults(ServerConfiguration& serverConfig, bool reforgedGameplay)
	{
		// Variables are replaced later, see NetworkManager::VerifyServerConfiguration()
		serverConfig.ServerName = DefaultServerName;
		serverConfig.WelcomeMessage = DefaultWelcomeMessage;
		serverConfig.MaxPlayerCount = NetworkManagerBase::MaxPeerCount;
		serverConfig.ServerPort = NetworkManagerBase::DefaultPort;
		serverConfig.AllowLocalDiscovery = true;
		serverConfig.AllowAssetStreaming = true;
#if defined(WITH_LEVEL_PACKS)
		serverConfig.MaxPackUploadSizeMB = 128;
#endif
		serverConfig.AllowedPlayerTypes = 0x01 | 0x02 | 0x04;
		serverConfig.MinPlayerCount = 1;
		serverConfig.IdleSpectateTimeSecs = 15 * 60;
		serverConfig.IdleKickTimeSecs = -1;
		serverConfig.ReconnectWindowSecs = 300;
		serverConfig.AntiCheat = AntiCheatMode::Basic;
		serverConfig.AntiCheatKick = true;
		serverConfig.WebhookEvents = WebhookEventType::Default;
		serverConfig.TotalPlayerPoints = 50;
		serverConfig.MaxTeamSizeDiff = 1;
		serverConfig.EnableSpectate = true;
		serverConfig.EnableFreeCamera = true;
		serverConfig.AllowJoinDuringRound = true;
		serverConfig.PlaylistIndex = -1;

		serverConfig.GameMode = MpGameMode::Cooperation;
		serverConfig.ReforgedGameplay = reforgedGameplay;
		serverConfig.AllowLedgeClimb = reforgedGameplay;
		serverConfig.ColorizePlayersByTeam = true;
		serverConfig.TeamCount = 2;
		serverConfig.AutoBalanceTeams = true;
		serverConfig.AllowTeamSelection = true;
		serverConfig.InitialPlayerHealth = -1;
		serverConfig.PreGameSecs = 30;
		serverConfig.SpawnInvulnerableSecs = 4;
		serverConfig.TotalKills = 10;
		serverConfig.TotalLaps = 3;
		// Left unset on purpose: the game mode decides, see RoundOptions::GetOvertimeSecs()
		serverConfig.OvertimeSecs = -1;
		serverConfig.PlayerLives = 5;
		serverConfig.TeamLives = 30;
		serverConfig.MaxTeamPlayersWithLives = 16;
		serverConfig.ResetAllTeams = true;
		serverConfig.FlagPickupCooldownSecs = 5;
		serverConfig.ExtraDroppedGems = 1;
		serverConfig.SelfDeathCostsTeamPoint = true;
		// These too, until a configuration says otherwise
		serverConfig.PlayerCollision = true;
		serverConfig.PlayerStacking = true;
		serverConfig.AllowMinimap = true;
		serverConfig.AllowExtendedView = true;
	}

	void ServerOption::ReadAll(const JsonValue& source, ServerConfiguration& serverConfig)
	{
		for (const ServerOption& option : Options) {
			const JsonValue& value = source[option.Name];
			if (!value.IsNull()) {
				option.Read(value, serverConfig);
			}
		}
	}

	void ServerOption::ReadPlaylist(const JsonValue& source, ServerConfiguration& serverConfig)
	{
		const JsonValue& playlist = source["Playlist"_s];
		if (playlist.IsArray()) {
			serverConfig.Playlist.clear();
			for (std::uint32_t i = 0; i < playlist.Size(); i++) {
				PlaylistEntry entry{};
				if (ReadPlaylistEntry(playlist[i], serverConfig, entry)) {
					entry.FileIndex = i;
					serverConfig.Playlist.push_back(Death::move(entry));
				}
			}
		}

		std::int64_t playlistIndex;
		if (TryGetInteger(source["PlaylistIndex"_s], playlistIndex) && playlistIndex >= -1 && playlistIndex < std::int64_t(serverConfig.Playlist.size())) {
			serverConfig.PlaylistIndex = std::int32_t(playlistIndex);
		}
	}

	bool ServerOption::ReadPlaylistEntry(const JsonValue& source, const RoundOptions& inherited, PlaylistEntry& entry)
	{
		static_cast<RoundOptions&>(entry) = inherited;
		StringView levelName = source.GetString("LevelName"_s);
		if (levelName.empty()) {
			return false;
		}
		entry.LevelName = levelName;

		for (const ServerOption& option : Options) {
			if (option.IsRound()) {
				const JsonValue& value = source[option.Name];
				if (!value.IsNull() && option.Read(value, entry) && option.Type == ServerOptionType::Mutators) {
					// Those of the server run in every round
					SmallVector<String, 0> own = Death::move(entry.Mutators);
					MutatorCatalog::Combine(inherited.Mutators, own, entry.Mutators);
				}
			}
		}
		return true;
	}

	bool ServerOption::TryGetBool(const JsonValue& value, bool& result)
	{
		double number;
		if (value.TryGet(number)) {
			result = (number != 0.0);
			return true;
		}
		return value.TryGet(result);
	}

	bool ServerOption::TryGetInteger(const JsonValue& value, std::int64_t& result)
	{
		bool isSet;
		double number;
		if (value.TryGet(result)) {
			return true;
		}
		if (value.TryGet(isSet)) {
			result = (isSet ? 1 : 0);
			return true;
		}
		// Larger numbers can't be converted
		if (!value.TryGet(number) || number <= double(INT64_MIN) || number >= -double(INT64_MIN)) {
			return false;
		}
		result = std::int64_t(number);
		return true;
	}

	StringView ServerOption::GameModeToName(MpGameMode gameMode)
	{
		for (const GameModeName& item : GameModeNames) {
			if (item.Mode == gameMode) {
				return item.Name;
			}
		}
		return {};
	}

	MpGameMode ServerOption::NameToGameMode(StringView name)
	{
		String lowercaseName = StringUtils::lowercase(name);
		for (const GameModeName& item : GameModeNames) {
			if (lowercaseName == item.Name || lowercaseName == item.Abbreviation) {
				return item.Mode;
			}
		}
		return (lowercaseName == "coop"_s ? MpGameMode::Cooperation : MpGameMode::Unknown);
	}
}

#endif
