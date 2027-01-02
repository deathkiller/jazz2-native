#include "ServerAdministration.h"

#if defined(WITH_MULTIPLAYER)

#include "LevelCatalog.h"
#include "MutatorCatalog.h"
#include "LevelPackTasks.h"
#include "NetworkManager.h"
#include "PlaylistPresets.h"
#include "ServerConfigDraft.h"
#include "ServerOptions.h"
#include "../ContentResolver.h"
#include "../PreferencesCache.h"
#include "../../nCine/Base/Clock.h"
#include "../../nCine/Base/TimeStamp.h"

#include <cstring>

#include <Base/Format.h>
#include <Containers/StaticArray.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/Json/JsonValue.h>
#include <IO/FileSystem.h>
#include <IO/MemoryStream.h>

using namespace Death;
using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Json;

namespace Jazz2::Multiplayer
{
	namespace
	{
		std::uint64_t GetNowMs()
		{
			return TimeStamp::Now().GetTicks() * 1000 / nCine::clock().GetFrequency();
		}

		AdminActionResult ToActionResult(ServerConfigResult result)
		{
			// Without any difference it's already as it should be
			return (result == ServerConfigResult::Saved || result == ServerConfigResult::Unchanged ? AdminActionResult::Success : AdminActionResult::NotSaved);
		}

		// How long a ban or a mute lasts and why, for the log
		String DescribeEntry(const AccessEntry& entry)
		{
			String result;
			if (entry.Until.IsValid()) {
				result = String(", until "_s + TimeToString(entry.Until));
			}
			if (!entry.Reason.empty()) {
				result = String(result + ", reason: "_s + entry.Reason);
			}
			return result;
		}

		String DescribeRound(const RoundOptions& round)
		{
			JsonValue object = JsonValue::MakeObject();
			for (const ServerOption& option : ServerOption::GetAll()) {
				JsonValue value;
				option.Write(round, value);
				if (!value.IsNull()) {
					object.Set(option.Name, Death::move(value));
				}
			}
			return object.ToString();
		}

		AdminActionResult ToActionResult(AccessResult result)
		{
			switch (result) {
				case AccessResult::Success: return AdminActionResult::Success;
				case AccessResult::InvalidAddress: return AdminActionResult::Invalid;
				case AccessResult::Yourself: return AdminActionResult::Yourself;
				case AccessResult::MoreRights: return AdminActionResult::MoreRights;
				case AccessResult::NotFound: return AdminActionResult::NotFound;
				default: return AdminActionResult::NotSaved;
			}
		}

		AdminActionResult ToActionResult(AdminGroupResult result)
		{
			switch (result) {
				case AdminGroupResult::Success: return AdminActionResult::Success;
				case AdminGroupResult::InvalidName: return AdminActionResult::Invalid;
				case AdminGroupResult::AlreadyExists: return AdminActionResult::AlreadyExists;
				case AdminGroupResult::NotFound: return AdminActionResult::NotFound;
				case AdminGroupResult::Unavailable: return AdminActionResult::Unavailable;
				case AdminGroupResult::Yourself: return AdminActionResult::Yourself;
				default: return AdminActionResult::NotSaved;
			}
		}
	}

	ServerAdministration::ServerAdministration(NetworkManager& networkManager)
		: _networkManager(networkManager), _host(nullptr), _isConfigUnreadable(false), _configRevision(0), _missingLevelsMs(0),
			_endpointsMs(0), _presetsMs(0)
	{
	}

	ServerAdministration::~ServerAdministration()
	{
		// LevelCatalog and LevelPackTasks are complete only here
	}

	const AdminGroup* ServerAdministration::FindGroup(const ServerConfiguration& serverConfig, StringView name)
	{
		String lowercaseName = StringUtils::lowercase(name);
		for (const AdminGroup& group : serverConfig.AdminGroups) {
			if (StringUtils::lowercase(group.Name) == lowercaseName) {
				return &group;
			}
		}
		return nullptr;
	}

	const AdminGroup* ServerAdministration::FindGroupByKey(const ServerConfiguration& serverConfig, const IdentityPublicKey& key)
	{
		for (const AdminGroup& group : serverConfig.AdminGroups) {
			if (group.HasKey && std::memcmp(group.Key.data(), key.data(), key.size()) == 0) {
				return &group;
			}
		}
		return nullptr;
	}

	AdminRights ServerAdministration::ResolveRights(const ServerConfiguration& serverConfig, StringView uniquePlayerId, const IdentityPublicKey* adminKey)
	{
		AdminRights rights = AdminRights::None;
		if (!uniquePlayerId.empty()) {
			auto it = serverConfig.AdminUniquePlayerIDs.find(String::nullTerminatedView(uniquePlayerId));
			if (it != serverConfig.AdminUniquePlayerIDs.end()) {
				StringView value = StringView(it->second).trimmed();
				if (value.empty()) {
					rights = AdminRights::All;
				} else if (const AdminGroup* group = FindGroup(serverConfig, value)) {
					rights = group->Rights;
				} else {
					TryParseAdminRights(value, rights);
				}
			}
		}
		if (adminKey != nullptr) {
			if (const AdminGroup* group = FindGroupByKey(serverConfig, *adminKey)) {
				rights |= group->Rights;
			}
		}
		return rights;
	}

	AdminRights ServerAdministration::ResolveRights(const ServerConfiguration& serverConfig, const PeerDescriptor& peerDesc)
	{
		String uniquePlayerId;
		if (!peerDesc.RefusesAdmin) {
			uniquePlayerId = GetPlayerId(peerDesc);
		}
		return ResolveRights(serverConfig, uniquePlayerId, peerDesc.HasAdminKey ? &peerDesc.AdminKey : nullptr);
	}

	bool ServerAdministration::CanActAgainst(AdminRights rights, const PeerDescriptor& peerDesc)
	{
		// Players of the server itself are admins without being logged in
		return CanActAgainst(rights, peerDesc.RemotePeer ? peerDesc.Rights : AdminRights::All);
	}

	bool ServerAdministration::CanActAgainst(AdminRights rights, AdminRights otherRights)
	{
		// Whoever can only watch isn't protected from other admins
		return HasAdminRights(rights, otherRights & ~AdminRights::ReadOnly);
	}

	const AccessEntry* ServerAdministration::FindPlayerBan(const ServerConfiguration& serverConfig, StringView uniquePlayerId, DateTime now)
	{
		auto it = serverConfig.BannedUniquePlayerIDs.find(String::nullTerminatedView(uniquePlayerId));
		return (it != serverConfig.BannedUniquePlayerIDs.end() && !it->second.IsExpired(now) ? &it->second : nullptr);
	}

	const BannedAddress* ServerAdministration::FindAddressBan(const ServerConfiguration& serverConfig, StringView address, DateTime now)
	{
		IpAddress parsedAddress;
		if (serverConfig.BannedIPAddresses.empty() || !IpAddress::TryParse(address, parsedAddress)) {
			return nullptr;
		}
		for (const BannedAddress& bannedAddress : serverConfig.BannedIPAddresses) {
			if (bannedAddress.IsValid && !bannedAddress.Entry.IsExpired(now) && bannedAddress.Range.Contains(parsedAddress)) {
				return &bannedAddress;
			}
		}
		return nullptr;
	}

	String ServerAdministration::GetPlayerId(const PeerDescriptor& peerDesc)
	{
		return NetworkManager::UuidToString(StaticArrayView<Uuid::Size, Uuid::Type>(const_cast<Uuid&>(peerDesc.UniquePlayerID)));
	}

	bool ServerAdministration::TryParsePlayerId(StringView value, String& uniquePlayerId)
	{
		constexpr std::size_t IdLength = 39;
		if (value.size() != IdLength) {
			return false;
		}
		for (std::size_t i = 0; i < value.size(); i++) {
			char c = value[i];
			bool isDigit = ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f'));
			if (i % 5 == 4 ? c != ':' : !isDigit) {
				return false;
			}
		}
		uniquePlayerId = StringUtils::uppercase(value);
		return true;
	}

	void ServerAdministration::OnPeerLeft(const PeerDescriptor& peerDesc)
	{
		RecentPlayer player{ peerDesc.PlayerName, GetPlayerId(peerDesc), peerDesc.RemoteAddress, DateTime::UtcNow(), peerDesc.HasAdminKey, peerDesc.AdminKey };
		for (std::size_t i = 0; i < _recentPlayers.size(); i++) {
			if (_recentPlayers[i].UniquePlayerId == player.UniquePlayerId) {
				_recentPlayers.erase(&_recentPlayers[i]);
				break;
			}
		}
		if (_recentPlayers.size() >= MaxRecentPlayers) {
			// Admins are kept the longest, somebody else could push them out by joining over and over (see CheckTargets())
			const auto& serverConfig = _networkManager.GetServerConfiguration();
			std::size_t index = 0;
			for (std::size_t i = 0; i < _recentPlayers.size(); i++) {
				const RecentPlayer& other = _recentPlayers[i];
				if (ResolveRights(serverConfig, other.UniquePlayerId, other.HasAdminKey ? &other.AdminKey : nullptr) == AdminRights::None) {
					index = i;
					break;
				}
			}
			_recentPlayers.erase(&_recentPlayers[index]);
		}
		_recentPlayers.push_back(Death::move(player));
	}

	ArrayView<const RecentPlayer> ServerAdministration::GetRecentPlayers() const
	{
		return { _recentPlayers.data(), _recentPlayers.size() };
	}

	AccessResult ServerAdministration::CheckTargets(const AdminActor& actor, Function<bool(StringView, StringView)>&& predicate)
	{
		for (auto& [peer, peerDesc] : _networkManager.GetPeers()) {
			if (!peerDesc->RemotePeer || !peerDesc->IsAuthenticated) {
				continue;
			}
			String uniquePlayerId = GetPlayerId(*peerDesc);
			if (!predicate(uniquePlayerId, peerDesc->RemoteAddress)) {
				continue;
			}
			if (uniquePlayerId == actor.UniquePlayerId) {
				return AccessResult::Yourself;
			}
			if (!CanActAgainst(actor.Rights, *peerDesc)) {
				return AccessResult::MoreRights;
			}
		}

		// An admin who isn't here right now would be locked out
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		for (const RecentPlayer& player : _recentPlayers) {
			if (predicate(player.UniquePlayerId, player.Address) && player.UniquePlayerId != actor.UniquePlayerId &&
				!CanActAgainst(actor.Rights, ResolveRights(serverConfig, player.UniquePlayerId, player.HasAdminKey ? &player.AdminKey : nullptr))) {
				return AccessResult::MoreRights;
			}
		}
		return AccessResult::Success;
	}

	AccessResult ServerAdministration::CheckTarget(const AdminActor& actor, StringView uniquePlayerId)
	{
		if (uniquePlayerId == actor.UniquePlayerId) {
			return AccessResult::Yourself;
		}
		if (!CanActAgainst(actor.Rights, ResolveRights(_networkManager.GetServerConfiguration(), uniquePlayerId, nullptr))) {
			return AccessResult::MoreRights;
		}
		return CheckTargets(actor, [uniquePlayerId](StringView otherPlayerId, StringView) {
			return (otherPlayerId == uniquePlayerId);
		});
	}

	bool ServerAdministration::ChangeAccess(Function<void(JsonValue&)>&& change)
	{
		return _networkManager.ChangeAccess([&change](JsonValue& root) {
			change(root);

			DateTime now = DateTime::UtcNow();
			for (StringView listName : { "BannedUniquePlayerIDs"_s, "BannedIPAddresses"_s, "MutedUniquePlayerIDs"_s }) {
				JsonValue* list = root.Find(listName);
				if (list == nullptr || !list->IsObject()) {
					continue;
				}
				// Removing them one by one would take a while if there are thousands of them
				JsonValue kept = JsonValue::MakeObject(list->Size());
				for (auto [key, value] : list->GetMembers()) {
					// The last one counts if a key is there more times
					const JsonValue& entry = (*list)[key];
					if (!entry.IsObject() || !AccessEntry::Read(entry).IsExpired(now)) {
						kept.Add(key, value);
					}
				}
				if (kept.Size() != list->Size()) {
					*list = Death::move(kept);
				}
			}
		});
	}

	bool ServerAdministration::RemoveEntry(StringView list, StringView key, Function<bool()>&& isStillThere)
	{
		if (!ChangeAccess([&](JsonValue& root) {
			if (JsonValue* entries = root.Find(list)) {
				entries->Remove(key);
			}
		})) {
			return false;
		}
		// An included file is never written, the entry is only cancelled
		return (!isStillThere() || ChangeAccess([&](JsonValue& root) {
			root.GetOrAdd(list).Set(key, JsonValue());
		}));
	}

	AccessResult ServerAdministration::BanPlayer(const AdminActor& actor, StringView uniquePlayerId, const AccessEntry& entry)
	{
		AccessResult result = CheckTarget(actor, uniquePlayerId);
		if (result != AccessResult::Success) {
			return result;
		}
		if (!ChangeAccess([&](JsonValue& root) {
			entry.Write(root.GetOrAdd("BannedUniquePlayerIDs"_s).GetOrAdd(uniquePlayerId));
		})) {
			return AccessResult::NotSaved;
		}
		LogAction(actor, format("banned player \"{}\" ({}){}", entry.Name, uniquePlayerId, DescribeEntry(entry)));
		return AccessResult::Success;
	}

	AccessResult ServerAdministration::BanAddress(const AdminActor& actor, StringView range, const AccessEntry& entry)
	{
		AddressRange parsedRange;
		if (!AddressRange::TryParse(range, parsedRange)) {
			return AccessResult::InvalidAddress;
		}
		AccessResult result = CheckTargets(actor, [&parsedRange](StringView, StringView playerAddress) {
			IpAddress address;
			return (IpAddress::TryParse(playerAddress, address) && parsedRange.Contains(address));
		});
		if (result != AccessResult::Success) {
			return result;
		}
		if (!ChangeAccess([&](JsonValue& root) {
			entry.Write(root.GetOrAdd("BannedIPAddresses"_s).GetOrAdd(range));
		})) {
			return AccessResult::NotSaved;
		}
		LogAction(actor, format("banned address {}{}", range, DescribeEntry(entry)));
		return AccessResult::Success;
	}

	AccessResult ServerAdministration::Unban(const AdminActor& actor, StringView value, String& removed)
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		DateTime now = DateTime::UtcNow();
		value = value.trimmed();

		for (const BannedAddress& address : serverConfig.BannedIPAddresses) {
			if (address.Key == value) {
				removed = address.Key;
				if (!RemoveEntry("BannedIPAddresses"_s, removed, [&]() {
					for (const BannedAddress& other : serverConfig.BannedIPAddresses) {
						if (other.Key == removed) {
							return true;
						}
					}
					return false;
				})) {
					return AccessResult::NotSaved;
				}
				LogAction(actor, format("removed the ban of address {}", removed));
				return AccessResult::Success;
			}
		}
		String uniquePlayerId;
		if (!TryParsePlayerId(value, uniquePlayerId)) {
			// The player isn't connected, only the name written with the ban can be used
			String name = StringUtils::lowercase(value);
			for (const auto& [bannedId, entry] : serverConfig.BannedUniquePlayerIDs) {
				if (!entry.IsExpired(now) && StringUtils::lowercase(entry.Name) == name) {
					if (!uniquePlayerId.empty()) {
						return AccessResult::NotFound;
					}
					uniquePlayerId = bannedId;
				}
			}
		}
		if (uniquePlayerId.empty() || !serverConfig.BannedUniquePlayerIDs.contains(uniquePlayerId)) {
			// An ID of a player looks like an IPv6 address, so ranges are the last
			if (const BannedAddress* address = FindAddressBan(serverConfig, value, now)) {
				removed = address->Key;
			}
			return AccessResult::NotFound;
		}
		removed = uniquePlayerId;
		if (!RemoveEntry("BannedUniquePlayerIDs"_s, uniquePlayerId, [&]() {
			return serverConfig.BannedUniquePlayerIDs.contains(uniquePlayerId);
		})) {
			return AccessResult::NotSaved;
		}
		LogAction(actor, format("removed the ban of player {}", uniquePlayerId));
		return AccessResult::Success;
	}

	AccessResult ServerAdministration::MutePlayer(const AdminActor& actor, StringView uniquePlayerId, const AccessEntry& entry)
	{
		AccessResult result = CheckTarget(actor, uniquePlayerId);
		if (result != AccessResult::Success) {
			return result;
		}

		if (!entry.Until.IsValid()) {
			if (_sessionMutes.size() >= MaxSessionMutes && !_sessionMutes.contains(String(uniquePlayerId))) {
				return AccessResult::NotSaved;
			}
			_sessionMutes[String(uniquePlayerId)] = entry;
		} else {
			if (!ChangeAccess([&](JsonValue& root) {
				entry.Write(root.GetOrAdd("MutedUniquePlayerIDs"_s).GetOrAdd(uniquePlayerId));
			})) {
				return AccessResult::NotSaved;
			}
			_sessionMutes.erase(String(uniquePlayerId));
		}
		LogAction(actor, format("muted player \"{}\" ({}){}", entry.Name, uniquePlayerId, DescribeEntry(entry)));
		return AccessResult::Success;
	}

	AccessResult ServerAdministration::UnmutePlayer(const AdminActor& actor, StringView uniquePlayerId)
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		String key = uniquePlayerId;
		bool wasMuted = (_sessionMutes.erase(key) != 0);
		if (serverConfig.MutedUniquePlayerIDs.contains(key)) {
			if (!RemoveEntry("MutedUniquePlayerIDs"_s, key, [&]() {
				return serverConfig.MutedUniquePlayerIDs.contains(key);
			})) {
				return AccessResult::NotSaved;
			}
			wasMuted = true;
		}
		if (!wasMuted) {
			return AccessResult::NotFound;
		}
		LogAction(actor, format("unmuted player {}", key));
		return AccessResult::Success;
	}

	AdminActionResult ServerAdministration::EditAccess(const AdminActor& actor, AdminListItem::Kind kind, StringView key, const AdminEntryEdit& edit)
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		String oldKey = key;
		StringView oldList;
		AccessEntry entry;
		bool isThere = false, isBan = false;
		switch (kind) {
			case AdminListItem::Kind::BannedPlayer: {
				auto it = serverConfig.BannedUniquePlayerIDs.find(oldKey);
				if (it != serverConfig.BannedUniquePlayerIDs.end()) {
					entry = it->second;
					isThere = true;
				}
				oldList = "BannedUniquePlayerIDs"_s;
				isBan = true;
				break;
			}
			case AdminListItem::Kind::BannedAddress:
			case AdminListItem::Kind::InvalidAddress: {
				for (const BannedAddress& address : serverConfig.BannedIPAddresses) {
					if (address.Key == oldKey) {
						entry = address.Entry;
						isThere = true;
						break;
					}
				}
				oldList = "BannedIPAddresses"_s;
				isBan = true;
				break;
			}
			case AdminListItem::Kind::MutedPlayer: {
				// The same right as for muting
				if (!HasAdminRights(actor.Rights, AdminRights::Players)) {
					return AdminActionResult::NotAllowed;
				}
				if (const AccessEntry* mute = FindMute(oldKey)) {
					entry = *mute;
					isThere = true;
				}
				oldList = "MutedUniquePlayerIDs"_s;
				break;
			}
			case AdminListItem::Kind::Whitelisted: {
				auto it = serverConfig.WhitelistedUniquePlayerIDs.find(oldKey);
				if (it != serverConfig.WhitelistedUniquePlayerIDs.end()) {
					entry.Reason = it->second;
					isThere = true;
				}
				oldList = "WhitelistedUniquePlayerIDs"_s;
				break;
			}
			default: return AdminActionResult::Invalid;
		}
		if (!isThere || (isBan && entry.IsExpired(DateTime::UtcNow()))) {
			return AdminActionResult::NotFound;
		}
		if ((kind != AdminListItem::Kind::Whitelisted && entry.Name != edit.PreviousName) || entry.Reason != edit.PreviousText) {
			return AdminActionResult::Conflict;
		}

		// A ban can be changed from a player to an address and back
		String newKey;
		StringView newList = oldList;
		bool isPlayerId = TryParsePlayerId(edit.Key.trimmed(), newKey);
		AddressRange range;
		if (isBan && !isPlayerId) {
			newKey = edit.Key.trimmed();
			if (!AddressRange::TryParse(newKey, range)) {
				return AdminActionResult::Invalid;
			}
		} else if (!isPlayerId) {
			return AdminActionResult::Invalid;
		}
		if (isBan) {
			newList = (isPlayerId ? "BannedUniquePlayerIDs"_s : "BannedIPAddresses"_s);
		}
		bool isMoved = (newKey != oldKey || newList != oldList);
		if (isMoved) {
			bool alreadyExists;
			if (kind == AdminListItem::Kind::Whitelisted) {
				alreadyExists = serverConfig.WhitelistedUniquePlayerIDs.contains(newKey);
			} else if (kind == AdminListItem::Kind::MutedPlayer) {
				alreadyExists = (FindMute(newKey) != nullptr);
			} else if (isPlayerId) {
				alreadyExists = serverConfig.BannedUniquePlayerIDs.contains(newKey);
			} else {
				alreadyExists = false;
				for (const BannedAddress& address : serverConfig.BannedIPAddresses) {
					alreadyExists |= (address.Key == newKey);
				}
			}
			if (alreadyExists) {
				return AdminActionResult::AlreadyExists;
			}
		}
		if (kind != AdminListItem::Kind::Whitelisted) {
			AccessResult result = (isPlayerId ? CheckTarget(actor, newKey) : CheckTargets(actor, [&range](StringView, StringView playerAddress) {
				IpAddress address;
				return (IpAddress::TryParse(playerAddress, address) && range.Contains(address));
			}));
			if (result != AccessResult::Success) {
				return ToActionResult(result);
			}
		} else if (isMoved) {
			AccessResult result = CheckTarget(actor, oldKey);
			if (result != AccessResult::Success && result != AccessResult::Yourself) {
				return ToActionResult(result);
			}
		}

		String name = NetworkManager::SanitizeText(edit.Name), text = NetworkManager::SanitizeText(edit.Text);
		if (name.size() > AdminAction::MaxTextLength || text.size() > AdminAction::MaxTextLength) {
			return AdminActionResult::Invalid;
		}
		entry.Name = name;
		entry.Reason = text;
		if (edit.DurationSecs >= 0) {
			entry.Until = (edit.DurationSecs > 0 ? GetEndTime(DateTime::UtcNow(), TimeSpan::FromSeconds(edit.DurationSecs)) : DateTime());
		}

		// A mute without an end lasts until the server is stopped, unless the configuration has it that way and that wasn't changed
		bool staysInFile = (edit.DurationSecs < 0 && serverConfig.MutedUniquePlayerIDs.contains(oldKey) && !_sessionMutes.contains(oldKey));
		bool isSessionMute = (kind == AdminListItem::Kind::MutedPlayer && !entry.Until.IsValid() && !staysInFile);

		// The new one is written first, so nobody gets in between, and if it can't be, the previous one stays
		if (isSessionMute) {
			_sessionMutes[newKey] = entry;
		} else {
			if (!ChangeAccess([&](JsonValue& root) {
				JsonValue& value = root.GetOrAdd(newList).GetOrAdd(newKey);
				if (kind == AdminListItem::Kind::Whitelisted) {
					value = text;
				} else {
					entry.Write(value);
				}
			})) {
				return AdminActionResult::NotSaved;
			}
			if (kind == AdminListItem::Kind::MutedPlayer) {
				_sessionMutes.erase(newKey);
			}
		}
		if (kind == AdminListItem::Kind::MutedPlayer) {
			if (isMoved) {
				_sessionMutes.erase(oldKey);
			}
			if ((isMoved || isSessionMute) && serverConfig.MutedUniquePlayerIDs.contains(oldKey) &&
				!RemoveEntry(oldList, oldKey, [&]() { return serverConfig.MutedUniquePlayerIDs.contains(oldKey); })) {
				return AdminActionResult::NotSaved;
			}
		} else if (isMoved && !RemoveEntry(oldList, oldKey, [&]() {
			if (kind == AdminListItem::Kind::Whitelisted) {
				return serverConfig.WhitelistedUniquePlayerIDs.contains(oldKey);
			}
			if (kind == AdminListItem::Kind::BannedPlayer) {
				return serverConfig.BannedUniquePlayerIDs.contains(oldKey);
			}
			for (const BannedAddress& address : serverConfig.BannedIPAddresses) {
				if (address.Key == oldKey) {
					return true;
				}
			}
			return false;
		})) {
			return AdminActionResult::NotSaved;
		}

		StringView what = (kind == AdminListItem::Kind::Whitelisted ? "the whitelist entry"_s : kind == AdminListItem::Kind::MutedPlayer ? "the mute"_s : "the ban"_s);
		LogAction(actor, format("changed {} of {}{}{}", what, oldKey, isMoved ? String(" to "_s + newKey) : String(), DescribeEntry(entry)));
		return AdminActionResult::Success;
	}

	const AccessEntry* ServerAdministration::FindMute(StringView uniquePlayerId) const
	{
		const auto& mutedPlayers = _networkManager.GetServerConfiguration().MutedUniquePlayerIDs;
		String key = uniquePlayerId;
		auto it = _sessionMutes.find(key);
		if (it != _sessionMutes.end()) {
			return &it->second;
		}
		auto it2 = mutedPlayers.find(key);
		return (it2 != mutedPlayers.end() && !it2->second.IsExpired(DateTime::UtcNow()) ? &it2->second : nullptr);
	}

	AnnouncementScheduler& ServerAdministration::GetAnnouncements()
	{
		return _announcements;
	}

	void ServerAdministration::UpdateAnnouncements()
	{
		const auto& announcements = _networkManager.GetServerConfiguration().Announcements;
		_announcements.SetAnnouncements({ announcements.data(), announcements.size() }, DateTime::UtcNow());
	}

	void ServerAdministration::LogAction(const AdminActor& actor, StringView action)
	{
		// Parts of it are typed by admins, none of them can add another line
		String text = NetworkManager::SanitizeText(action);
		LOGI("Admin \"{}\" {}", actor.Name, text);

		String path = GetLogPath();
		constexpr std::int64_t MaxLogSize = 1024 * 1024;
		if (fs::GetFileSize(path) >= MaxLogSize) {
			// Replaces the older one. If that fails, the log only goes on growing.
			fs::Move(path, GetOldLogPath());
		}

		auto s = fs::Open(path, fs::FileExists(path) ? FileAccess::ReadWrite : FileAccess::Write);
		if (!s->IsValid()) {
			return;
		}
		s->Seek(0, SeekOrigin::End);
		String line = format("{} {} ({}) {}\n", TimeToString(DateTime::UtcNow()), actor.Name,
			actor.UniquePlayerId.empty() ? String("console"_s) : actor.UniquePlayerId, text);
		s->Write(line.data(), std::int64_t(line.size()));
	}

	void ServerAdministration::OnPeerJoined(const Peer& peer, PeerDescriptor& peerDesc)
	{
		// The configuration could change since the network thread authenticated the peer
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		peerDesc.Rights = ResolveRights(serverConfig, peerDesc);

		bool isKeyRefused = (peerDesc.HasAdminKey && FindGroupByKey(serverConfig, peerDesc.AdminKey) == nullptr);
		if (isKeyRefused) {
			peerDesc.HasAdminKey = false;
		}
		if (isKeyRefused || peerDesc.Rights != AdminRights::None) {
			SendStatus(peer, peerDesc, isKeyRefused ? AdminLoginResult::InvalidPassword : AdminLoginResult::Unknown);
		}
	}

	void ServerAdministration::HandleRequest(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		auto peerDesc = _networkManager.GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Channel == nullptr || data.empty()) {
			return;
		}

		// Whoever administers the server isn't idle, also if the player in the game does nothing
		if (peerDesc->Rights != AdminRights::None) {
			peerDesc->IdleElapsedFrames = 0.0f;
		}

		switch ((AdminRequestType)data[0]) {
			case AdminRequestType::Login: {
				Login(peer, *peerDesc, data.exceptPrefix(1));
				break;
			}
			case AdminRequestType::Logout: {
				peerDesc->RefusesAdmin = true;
				peerDesc->HasAdminKey = false;
				ApplyRights(peer, *peerDesc, AdminLoginResult::LoggedOut);
				break;
			}
			case AdminRequestType::OpenPage: {
				// Some pages are read from the disk again when they're opened, the others at least right away
				constexpr float MaxPagesAtOnce = 10.0f, PagesPerSec = 4.0f;

				AdminPage page = (data.size() >= 2 && data[1] < std::uint8_t(AdminPage::Count) ? AdminPage(data[1]) : AdminPage::None);
				peerDesc->OpenAdminPage = (CanOpenAdminPage(peerDesc->Rights, page) ? page : AdminPage::None);
				MemoryStream request(data.exceptPrefix(std::min<std::size_t>(data.size(), 2)));
				peerDesc->AdminConfigRevision = (request.GetSize() > 0 ? request.ReadVariableUint64() : 0);
				peerDesc->WantsAdminPlayers = (request.GetPosition() < request.GetSize() && request.ReadValue<std::uint8_t>() != 0);
				if (peerDesc->PageBudget.TryTake(MaxPagesAtOnce, PagesPerSec, GetNowMs())) {
					peerDesc->AdminSnapshotMs = 0;
					OnPageOpened(peerDesc->OpenAdminPage);
				}
				break;
			}
			case AdminRequestType::Execute: {
				// Not right away, more of them can come at once and changing the configuration file takes a while
				constexpr std::uint32_t MaxWaitingRequests = 50;

				std::uint32_t waitingCount = 0;
				for (const ActionRequest& request : _requests) {
					waitingCount += (request.SenderDesc == peerDesc ? 1 : 0);
				}
				if (peerDesc->Rights == AdminRights::None) {
					// Everybody can send it, so nothing of it is kept
					MemoryStream request(data.exceptPrefix(1));
					SendResult(peer, *peerDesc, request.ReadVariableUint32(), AdminActionResult::NotAllowed, {});
				} else if (waitingCount < MaxWaitingRequests) {
					Array<std::uint8_t> copy{NoInit, data.size() - 1};
					std::memcpy(copy.data(), data.data() + 1, copy.size());
					_requests.push_back(ActionRequest{ peer, peerDesc, Death::move(copy) });
				} else {
					MemoryStream request(data.exceptPrefix(1));
					SendResult(peer, *peerDesc, request.ReadVariableUint32(), AdminActionResult::Unavailable, {});
				}
				break;
			}
#if defined(WITH_LEVEL_PACKS)
			case AdminRequestType::Upload: {
				GetLevelPackTasks().HandleUpload(peer, peerDesc, data.exceptPrefix(1));
				break;
			}
#endif
			default: {
				LOGD("[MP] ClientPacketType::AdminRequest [{}] - Unknown type ({})", peer, data[0]);
				break;
			}
		}
	}

	void ServerAdministration::Login(const Peer& peer, PeerDescriptor& peerDesc, ArrayView<const std::uint8_t> data)
	{
		constexpr std::uint64_t MinLoginIntervalMs = 1000;

		bool hasKey = false;
		IdentityPublicKey key{};
		if (!data.empty()) {
			std::uint64_t nowMs = GetNowMs();
			if (nowMs - peerDesc.AdminLoginMs < MinLoginIntervalMs || !_networkManager.CheckLoginAllowed(peerDesc.RemoteAddress)) {
				SendStatus(peer, peerDesc, AdminLoginResult::TooManyAttempts);
				return;
			}
			peerDesc.AdminLoginMs = nowMs;

			hasKey = ConnectionHandshake::ProcessAdminLogin(data, key, *peerDesc.Channel);
			if (!hasKey || FindGroupByKey(_networkManager.GetServerConfiguration(), key) == nullptr) {
				LOGW("Peer \"{}\" ({}) [{}] tried to log in as an admin with a wrong password", peerDesc.PlayerName, peerDesc.RemoteAddress, peer);
				_networkManager.ReportFailedLogin(peerDesc.RemoteAddress);
				SendStatus(peer, peerDesc, AdminLoginResult::InvalidPassword);
				return;
			}
		}

		// Without a password, the player only wants back the rights of its ID
		peerDesc.RefusesAdmin = false;
		if (hasKey) {
			peerDesc.HasAdminKey = true;
			peerDesc.AdminKey = key;
		}
		if (ResolveRights(_networkManager.GetServerConfiguration(), peerDesc) == AdminRights::None) {
			SendStatus(peer, peerDesc, AdminLoginResult::NotAdmin);
			return;
		}
		ApplyRights(peer, peerDesc, AdminLoginResult::LoggedIn);
	}

	void ServerAdministration::UpdateRights()
	{
		for (auto& [peer, peerDesc] : _networkManager.GetPeers()) {
			// The others get their rights once they join
			if (peerDesc->RemotePeer && peerDesc->IsAuthenticated && peerDesc->JoinAnnounced &&
				ResolveRights(_networkManager.GetServerConfiguration(), *peerDesc) != peerDesc->Rights) {
				ApplyRights(peer, *peerDesc, AdminLoginResult::Unknown);
			}
		}
	}

	void ServerAdministration::ApplyRights(const Peer& peer, PeerDescriptor& peerDesc, AdminLoginResult result)
	{
		AdminRights previousRights = peerDesc.Rights;
		peerDesc.Rights = ResolveRights(_networkManager.GetServerConfiguration(), peerDesc);
		if (peerDesc.Rights == previousRights) {
			// Anybody can ask for it over and over, the log would be full of it
		} else if (peerDesc.Rights != AdminRights::None) {
			LOGI("Peer \"{}\" ({}) [{}] is an admin with rights \"{}\" now", peerDesc.PlayerName, peerDesc.RemoteAddress, peer,
				AdminRightsToString(peerDesc.Rights));
		} else {
			LOGI("Peer \"{}\" ({}) [{}] isn't an admin anymore", peerDesc.PlayerName, peerDesc.RemoteAddress, peer);
		}
		SendStatus(peer, peerDesc, result);
	}

	void ServerAdministration::SendStatus(const Peer& peer, const PeerDescriptor& peerDesc, AdminLoginResult result)
	{
		MemoryStream packet(8);
		packet.WriteValue<std::uint8_t>((std::uint8_t)AdminResponseType::Status);
		packet.WriteValue<std::uint8_t>((std::uint8_t)result);
		packet.WriteVariableUint32((std::uint32_t)peerDesc.Rights);
		_networkManager.SendPrivate(peer, peerDesc, (std::uint8_t)ServerPacketType::AdminResponse, packet);
	}

	void ServerAdministration::SetHost(IAdministrationHost* host, std::weak_ptr<void> reference)
	{
		_host = host;
		_hostReference = Death::move(reference);
	}

	IAdministrationHost* ServerAdministration::GetHost() const
	{
		return (_hostReference.expired() ? nullptr : _host);
	}

	AdminActor ServerAdministration::GetActor(const PeerDescriptor& peerDesc)
	{
		return AdminActor{ peerDesc.PlayerName, peerDesc.Rights, GetPlayerId(peerDesc) };
	}

	std::shared_ptr<PeerDescriptor> ServerAdministration::FindConnectedPlayer(StringView uniquePlayerId, Peer& peer)
	{
		for (auto& [otherPeer, otherPeerDesc] : _networkManager.GetPeers()) {
			if (otherPeerDesc->RemotePeer && otherPeerDesc->IsAuthenticated && GetPlayerId(*otherPeerDesc) == uniquePlayerId) {
				peer = otherPeer;
				return otherPeerDesc;
			}
		}
		return nullptr;
	}

	String ServerAdministration::GetKnownName(StringView uniquePlayerId)
	{
		Peer peer;
		if (auto peerDesc = FindConnectedPlayer(uniquePlayerId, peer)) {
			return peerDesc->PlayerName;
		}
		for (const RecentPlayer& player : _recentPlayers) {
			if (player.UniquePlayerId == uniquePlayerId) {
				return player.Name;
			}
		}
		return {};
	}

	void ServerAdministration::Update()
	{
		constexpr std::uint64_t SnapshotIntervalMs = 1000;
		// Changing the configuration file takes a while, then the rest waits for the next frame
		constexpr float MaxActionMsPerFrame = 10.0f;
		// A single admin can take only a part of the time of the server, others don't wait for it
		constexpr float DelayAfterAction = 4.0f;
		// Unless it's a lot of them at once, nobody should wait after a few clicks
		constexpr std::uint64_t AllowedDelayMs = 4 * 1000;

#if defined(WITH_LEVEL_PACKS)
		if (_levelPacks != nullptr && _levelPacks->Update()) {
			OnLevelPacksChanged();
		}
#endif

		TimeStamp startTime = TimeStamp::Now();
		for (std::size_t i = 0; i < _requests.size() && startTime.GetMillisecondsSince() < MaxActionMsPerFrame; ) {
			if (GetNowMs() + AllowedDelayMs < _requests[i].SenderDesc->AdminNextActionMs) {
				i++;
				continue;
			}
			ActionRequest request = Death::move(_requests[i]);
			_requests.erase(&_requests[i]);
			// Whoever sent it could leave meanwhile, nobody else must do it with other rights
			if (_networkManager.GetPeerDescriptor(request.Sender) == request.SenderDesc && request.SenderDesc->IsAuthenticated) {
				TimeStamp actionTime = TimeStamp::Now();
				ExecuteRequest(request.Sender, *request.SenderDesc, request.Data);
				std::uint64_t delayMs = std::uint64_t(actionTime.GetMillisecondsSince() * DelayAfterAction);
				request.SenderDesc->AdminNextActionMs = std::max(request.SenderDesc->AdminNextActionMs, GetNowMs()) + delayMs;
			}
		}

		std::uint64_t nowMs = GetNowMs();
		for (auto& [peer, peerDesc] : _networkManager.GetPeers()) {
			if ((peerDesc->OpenAdminPage == AdminPage::None && !peerDesc->WantsAdminPlayers) || !peerDesc->RemotePeer || !peerDesc->IsAuthenticated ||
				(peerDesc->AdminSnapshotMs != 0 && nowMs - peerDesc->AdminSnapshotMs < SnapshotIntervalMs)) {
				continue;
			}
			if (!CanOpenAdminPage(peerDesc->Rights, peerDesc->OpenAdminPage)) {
				peerDesc->OpenAdminPage = AdminPage::None;
			}
			if (!HasAdminRights(peerDesc->Rights, AdminRights::Spectate)) {
				peerDesc->WantsAdminPlayers = false;
			}

			peerDesc->AdminSnapshotMs = nowMs;
			if (peerDesc->OpenAdminPage != AdminPage::None) {
				SendSnapshot(peer, *peerDesc, peerDesc->OpenAdminPage);
			}
			if (peerDesc->WantsAdminPlayers && peerDesc->OpenAdminPage != AdminPage::Players) {
				SendSnapshot(peer, *peerDesc, AdminPage::Players);
			}
		}
	}

	void ServerAdministration::SendSnapshot(const Peer& peer, PeerDescriptor& peerDesc, AdminPage page)
	{
		AdminSnapshot snapshot;
		FillSnapshot(page, peerDesc.Rights, peerDesc.AdminConfigRevision, snapshot);
		if (snapshot.ConfigRevision != 0) {
			peerDesc.AdminConfigRevision = snapshot.ConfigRevision;
		}
		MemoryStream packet(512);
		packet.WriteValue<std::uint8_t>((std::uint8_t)AdminResponseType::Snapshot);
		snapshot.Write(packet);
		_networkManager.SendPrivate(peer, peerDesc, (std::uint8_t)ServerPacketType::AdminResponse, packet);
	}

	void ServerAdministration::ExecuteRequest(const Peer& peer, PeerDescriptor& peerDesc, ArrayView<const std::uint8_t> data)
	{

		MemoryStream request(data);
		std::uint32_t number = request.ReadVariableUint32();
		AdminAction action;
		AdminActionResult result = AdminActionResult::Invalid;
		String output;
		if (AdminAction::TryRead(request, action)) {
			result = Execute(GetActor(peerDesc), action, output);
		}
		// What changed is shown right away
		peerDesc.AdminSnapshotMs = 0;
		SendResult(peer, peerDesc, number, result, output);
	}

	void ServerAdministration::SendResult(const Peer& peer, const PeerDescriptor& peerDesc, std::uint32_t number, AdminActionResult result, StringView output)
	{
		MemoryStream packet(16);
		packet.WriteValue<std::uint8_t>((std::uint8_t)AdminResponseType::ActionResult);
		packet.WriteVariableUint32(number);
		packet.WriteValue<std::uint8_t>((std::uint8_t)result);
		packet.WriteVariableUint32((std::uint32_t)output.size());
		if (!output.empty()) {
			packet.Write(output.data(), std::int64_t(output.size()));
		}
		// It can be the new password of a group
		_networkManager.SendPrivate(peer, peerDesc, (std::uint8_t)ServerPacketType::AdminResponse, packet);
	}

	AdminActionResult ServerAdministration::Execute(const AdminActor& actor, const AdminAction& action, String& output)
	{
		if (!action.IsAllowed(actor.Rights)) {
			return AdminActionResult::NotAllowed;
		}

		// Everything about a connected player
		Peer targetPeer;
		std::shared_ptr<PeerDescriptor> target = FindConnectedPlayer(action.Target, targetPeer);
		IAdministrationHost* host = GetHost();
		// A part of the configuration is checked by itself
		String text = (action.GetMaxTextLength() == AdminAction::MaxTextLength ? NetworkManager::SanitizeText(action.Text) : String());
		String uniquePlayerId;
		bool isPlayerId = TryParsePlayerId(action.Target, uniquePlayerId);

		auto createEntry = [&]() {
			AccessEntry entry;
			entry.Name = GetKnownName(uniquePlayerId);
			entry.Reason = text;
			entry.By = actor.Name;
			if (action.DurationSecs > 0) {
				entry.Until = GetEndTime(DateTime::UtcNow(), TimeSpan::FromSeconds(action.DurationSecs));
			}
			return entry;
		};
		auto checkTarget = [&]() {
			return (target == nullptr ? AdminActionResult::NotFound : uniquePlayerId == actor.UniquePlayerId ? AdminActionResult::Yourself :
				!CanActAgainst(actor.Rights, *target) ? AdminActionResult::MoreRights : AdminActionResult::Success);
		};
		auto describeTarget = [&]() {
			return format("\"{}\" ({})", target->PlayerName, uniquePlayerId);
		};

		switch (action.Type) {
			case AdminActionType::Message: {
				if (target == nullptr) {
					return AdminActionResult::NotFound;
				}
				if (text.empty()) {
					return AdminActionResult::Invalid;
				}
				if (host == nullptr) {
					return AdminActionResult::Unavailable;
				}
				host->SendAdminMessage(targetPeer, actor.Name, text);
				return AdminActionResult::Success;
			}
			case AdminActionType::Mute: {
				return (isPlayerId ? ToActionResult(MutePlayer(actor, uniquePlayerId, createEntry())) : AdminActionResult::Invalid);
			}
			case AdminActionType::Unmute: {
				return (isPlayerId ? ToActionResult(UnmutePlayer(actor, uniquePlayerId)) : AdminActionResult::Invalid);
			}
			case AdminActionType::SetTeam: {
				AdminActionResult result = checkTarget();
				if (result != AdminActionResult::Success && result != AdminActionResult::Yourself) {
					return result;
				}
				if (host == nullptr || !host->MovePlayerToTeam(*target, action.Value)) {
					return AdminActionResult::Unavailable;
				}
				LogAction(actor, format("moved player {} to team {}", describeTarget(), action.Value + 1));
				return AdminActionResult::Success;
			}
			case AdminActionType::Kill: {
				AdminActionResult result = checkTarget();
				if (result != AdminActionResult::Success && result != AdminActionResult::Yourself) {
					return result;
				}
				if (host == nullptr || !host->KillPlayer(*target)) {
					return AdminActionResult::Unavailable;
				}
				LogAction(actor, format("killed player {}", describeTarget()));
				return AdminActionResult::Success;
			}
			case AdminActionType::Kick: {
				AdminActionResult result = checkTarget();
				if (result != AdminActionResult::Success) {
					return result;
				}
				LogAction(actor, format("kicked player {}", describeTarget()));
				_networkManager.Kick(targetPeer, Reason::Kicked);
				return AdminActionResult::Success;
			}
			case AdminActionType::FocusSpectators: {
				if (!action.Target.empty() && target == nullptr) {
					return AdminActionResult::NotFound;
				}
				return (host != nullptr && host->FocusSpectatorsOn(target.get()) ? AdminActionResult::Success : AdminActionResult::Unavailable);
			}
			case AdminActionType::Announce: {
				if (text.empty()) {
					return AdminActionResult::Invalid;
				}
				if (action.DurationSecs > 0) {
					if (_announcements.AddOnce(text, action.Value != 0, DateTime::UtcNow() + TimeSpan::FromSeconds(action.DurationSecs)) == 0) {
						return AdminActionResult::Unavailable;
					}
				} else if (host != nullptr) {
					host->ShowAnnouncement(text, action.Value != 0);
				} else {
					return AdminActionResult::Unavailable;
				}
				LogAction(actor, format("announced: {}", text));
				return AdminActionResult::Success;
			}
			case AdminActionType::BanPlayer: {
				return (isPlayerId ? ToActionResult(BanPlayer(actor, uniquePlayerId, createEntry())) : AdminActionResult::Invalid);
			}
			case AdminActionType::BanAddress: {
				return ToActionResult(BanAddress(actor, action.Target.trimmed(), createEntry()));
			}
			case AdminActionType::Unban: {
				String removed;
				return ToActionResult(Unban(actor, action.Target, removed));
			}
			case AdminActionType::AddToWhitelist: {
				if (!isPlayerId) {
					return AdminActionResult::Invalid;
				}
				String comment = (text.empty() ? GetKnownName(uniquePlayerId) : text);
				if (!ChangeAccess([&](JsonValue& root) {
					root.GetOrAdd("WhitelistedUniquePlayerIDs"_s).Set(uniquePlayerId, comment);
				})) {
					return AdminActionResult::NotSaved;
				}
				LogAction(actor, format("added player {} to the whitelist", uniquePlayerId));
				return AdminActionResult::Success;
			}
			case AdminActionType::RemoveFromWhitelist: {
				const auto& whitelist = _networkManager.GetServerConfiguration().WhitelistedUniquePlayerIDs;
				if (!whitelist.contains(action.Target)) {
					return AdminActionResult::NotFound;
				}
				// Everybody can remove itself, admins can join also without it
				AccessResult result = CheckTarget(actor, action.Target);
				if (result != AccessResult::Success && result != AccessResult::Yourself) {
					return ToActionResult(result);
				}
				if (!RemoveEntry("WhitelistedUniquePlayerIDs"_s, action.Target, [&]() { return whitelist.contains(action.Target); })) {
					return AdminActionResult::NotSaved;
				}
				LogAction(actor, format("removed player {} from the whitelist", action.Target));
				return AdminActionResult::Success;
			}
			case AdminActionType::EditAccess: {
				AdminEntryEdit edit;
				return (AdminEntryEdit::TryFromData(action.Text, edit) ? EditAccess(actor, AdminListItem::Kind(action.Value), action.Target, edit) : AdminActionResult::Invalid);
			}
			case AdminActionType::AddGroup: {
				AdminRights rights;
				if (!TryParseAdminRights(text, rights)) {
					return AdminActionResult::Invalid;
				}
				String name = NetworkManager::SanitizeText(action.Target);
				AdminGroupResult result = AddGroup(name, rights, output);
				if (result == AdminGroupResult::Success) {
					LogAction(actor, format("added admin group \"{}\" with rights \"{}\"", name, AdminRightsToString(rights)));
				}
				return ToActionResult(result);
			}
			case AdminActionType::ResetGroupPassword: {
				AdminGroupResult result = ResetGroupPassword(actor, action.Target, output);
				if (result == AdminGroupResult::Success) {
					LogAction(actor, format("changed the password of admin group \"{}\"", action.Target));
				}
				return ToActionResult(result);
			}
			case AdminActionType::RemoveGroup: {
				AdminGroupResult result = RemoveGroup(actor, action.Target);
				if (result == AdminGroupResult::Success) {
					LogAction(actor, format("removed admin group \"{}\"", action.Target));
				}
				return ToActionResult(result);
			}
			case AdminActionType::EditAdmin: {
				AdminEntryEdit edit;
				return (AdminEntryEdit::TryFromData(action.Text, edit) ? EditAdmin(actor, AdminListItem::Kind(action.Value), action.Target, edit) : AdminActionResult::Invalid);
			}
			case AdminActionType::RemoveAdmin: return RemoveAdmin(actor, action.Target);
			case AdminActionType::LogOutAdmin: {
				AdminActionResult result = checkTarget();
				if (result != AdminActionResult::Success) {
					return result;
				}
				target->RefusesAdmin = true;
				target->HasAdminKey = false;
				LogAction(actor, format("logged out admin {}", describeTarget()));
				ApplyRights(targetPeer, *target, AdminLoginResult::Unknown);
				return AdminActionResult::Success;
			}
			case AdminActionType::ChangeConfig: return ChangeConfig(actor, action.Text, output);
			case AdminActionType::ChangeRound: return ChangeRound(actor, action.Target, action.Text);
			case AdminActionType::RestartRound: {
				if (host == nullptr || !host->RestartRound({})) {
					return AdminActionResult::Unavailable;
				}
				LogAction(actor, "restarted the round"_s);
				return AdminActionResult::Success;
			}
			case AdminActionType::NextRound: {
				if (host == nullptr || !host->StartNextRound()) {
					return AdminActionResult::Unavailable;
				}
				LogAction(actor, "moved to the next round"_s);
				return AdminActionResult::Success;
			}
			case AdminActionType::SkipCountdown: {
				return (host != nullptr && host->SkipCountdown() ? AdminActionResult::Success : AdminActionResult::Unavailable);
			}
			case AdminActionType::CancelPoll: {
				return (host != nullptr && host->CancelPoll() ? AdminActionResult::Success : AdminActionResult::Unavailable);
			}
			case AdminActionType::PlayEntry: {
				std::uint32_t fileIndex = stou32(action.Target.data(), action.Target.size());
				const auto& playlist = _networkManager.GetServerConfiguration().Playlist;
				bool isThere = false;
				for (const PlaylistEntry& entry : playlist) {
					isThere |= (entry.FileIndex == fileIndex && entry.LevelName == action.Text);
				}
				if (!isThere) {
					return AdminActionResult::NotFound;
				}
				if (host == nullptr || !host->PlayPlaylistEntry(fileIndex)) {
					return AdminActionResult::Unavailable;
				}
				LogAction(actor, format("played entry {} of the playlist, level \"{}\"", fileIndex + 1, text));
				return AdminActionResult::Success;
			}
			case AdminActionType::GetLevels: {
				if (_levels == nullptr) {
					_levels = std::make_unique<LevelCatalog>();
				}
				return (_levels->TryGet(output) ? AdminActionResult::Success : AdminActionResult::NotReady);
			}
			case AdminActionType::GetMutators: {
				SmallVector<AdminMutator, 0> mutators;
				MutatorCatalog::GetAll(mutators);
				output = AdminMutator::ToText(mutators);
				return AdminActionResult::Success;
			}
			case AdminActionType::GetLevelInfo: {
				AdminLevelInfo info;
				if (!LevelCatalog::TryGetInfo(action.Target, info)) {
					return AdminActionResult::NotFound;
				}
				output = info.ToData();
				return AdminActionResult::Success;
			}
			case AdminActionType::GetPreset:
			case AdminActionType::SavePreset:
			case AdminActionType::RenamePreset:
			case AdminActionType::RemovePreset: return ExecutePresetAction(actor, action, output);
			case AdminActionType::InstallPack:
			case AdminActionType::RemovePack:
			case AdminActionType::CancelPackTask: {
#if defined(WITH_LEVEL_PACKS)
				return ExecutePackAction(actor, action);
#else
				return AdminActionResult::Unavailable;
#endif
			}
			default: return AdminActionResult::Invalid;
		}
	}

	AdminActionResult ServerAdministration::ChangeConfig(const AdminActor& actor, StringView text, String& output)
	{
		SmallVector<ServerConfigChange, 0> changes;
		if (!ServerConfigChange::TryFromText(text, changes)) {
			// What isn't valid in a list can stay there
			SmallVector<ConfigurationFile, 0> files;
			bool isIncomplete;
			if (!ServerConfigStore::Load(_networkManager.GetServerConfiguration().FilePath, files, isIncomplete) ||
				!ServerConfigChange::TryFromText(text, changes, files)) {
				return AdminActionResult::Invalid;
			}
		}
		if (changes.empty()) {
			return AdminActionResult::Invalid;
		}
		for (const ServerConfigChange& change : changes) {
			// A file on another computer would be opened as the user the server runs as, only who can edit the file can do that
			StringView path = change.Value.AsString();
			if ((change.Name == "WsCertPath"_s || change.Name == "WsKeyPath"_s) &&
				path.size() >= 2 && (path[0] == '/' || path[0] == '\\') && (path[1] == '/' || path[1] == '\\')) {
				return AdminActionResult::Invalid;
			}
		}

		bool hasConflict = false, isRoundAffected = false;
		ServerConfigResult result = _networkManager.ChangeConfiguration([&](JsonValue& root) {
			for (const ServerConfigChange& change : changes) {
				const ServerOption* option = ServerOption::Find(change.Name);
				// Nobody knows what a secret one was before
				if ((option == nullptr || !option->HasFlag(ServerOptionFlags::Secret)) &&
					ServerConfigChange::GetRevision(change.Name, root[change.Name]) != change.BaseRevision) {
					hasConflict = true;
					return;
				}
			}
			for (const ServerConfigChange& change : changes) {
				if (change.Value.IsNull()) {
					root.Remove(change.Name);
				} else {
					root.Set(change.Name, change.Value);
				}
			}
		}, isRoundAffected);

		UpdateConfigText();
		if (hasConflict) {
			return AdminActionResult::Conflict;
		}
		if (result == ServerConfigResult::Saved) {
			_missingLevelsMs = 0;
			String names;
			for (const ServerConfigChange& change : changes) {
				names = (names.empty() ? change.Name : String(names + ", "_s + change.Name));
			}
			LogAction(actor, format("changed the configuration: {}", names));
			if (IAdministrationHost* host = GetHost()) {
				host->OnConfigurationChanged();
			}
		}
		if (isRoundAffected) {
			output = "round"_s;
		}
		return ToActionResult(result);
	}

	AdminActionResult ServerAdministration::ChangeRound(const AdminActor& actor, StringView levelName, StringView text)
	{
		JsonValue changes;
		if (!JsonValue::Parse(text.empty() ? "{}"_s : text, changes, JsonReadFlags::Relaxed) || !changes.IsObject()) {
			return AdminActionResult::Invalid;
		}
		IAdministrationHost* host = GetHost();
		if (host == nullptr) {
			return AdminActionResult::Unavailable;
		}

		const ServerConfiguration& serverConfig = _networkManager.GetServerConfiguration();
		RoundOptions round = serverConfig;
		const RoundOptions* waitingRound = _networkManager.GetNextRoundOptions();
		RoundOptions nextRound = (waitingRound != nullptr ? *waitingRound : round);
		bool isLive = levelName.empty();
		String names;
		for (auto change : changes.GetMembers()) {
			const ServerOption* option = ServerOption::Find(change.Name);
			if (option == nullptr || !option->IsRound()) {
				return AdminActionResult::Invalid;
			}
		}
		// In the order they have to be read in, whatever the order of the changes is
		for (const ServerOption& option : ServerOption::GetAll()) {
			const JsonValue* value = changes.Find(option.Name);
			if (value == nullptr) {
				continue;
			}
			if (value->IsNull() && option.Type == ServerOptionType::OptionalBool) {
				// The game mode decides again
				RoundOptions unset{};
				option.Copy(unset, round);
			} else if (!option.Read(*value, round)) {
				return AdminActionResult::Invalid;
			}
			option.Copy(round, nextRound);
			isLive &= option.HasFlag(ServerOptionFlags::Live);
			names = (names.empty() ? String(option.Name) : String(names + ", "_s + option.Name));
		}
		if (names.empty() && levelName.empty()) {
			return AdminActionResult::Success;
		}

		if (isLive) {
			host->UpdateRoundOptions(round);
			if (waitingRound != nullptr) {
				_networkManager.SetNextRoundOptions(nextRound);
			}
		} else {
			if (!levelName.empty() && !ContentResolver::Get().LevelExists(ContentResolver::Get().ResolveLevelName(levelName))) {
				return AdminActionResult::NotFound;
			}
			_networkManager.SetNextRoundOptions(nextRound);
			if (!host->RestartRound(levelName)) {
				return AdminActionResult::Unavailable;
			}
		}
		if (!levelName.empty()) {
			names = (names.empty() ? format("level \"{}\"", NetworkManager::SanitizeText(levelName)) : format("{}, level \"{}\"", names, NetworkManager::SanitizeText(levelName)));
		}
		LogAction(actor, format("changed the round: {}", names));
		return AdminActionResult::Success;
	}

	AdminActionResult ServerAdministration::ExecutePresetAction(const AdminActor& actor, const AdminAction& action, String& output)
	{
		if (!PlaylistPresets::IsValidName(action.Target)) {
			return AdminActionResult::Invalid;
		}
		if (action.Type == AdminActionType::GetPreset) {
			JsonValue content;
			AdminActionResult result = PlaylistPresets::Load(action.Target, content);
			if (result == AdminActionResult::Success) {
				output = content.ToString();
			}
			return result;
		}

		if (const auto& saved = _networkManager.GetServerConfiguration().Saved) {
			// Files the configuration includes are never changed
			for (const ConfigurationFile& file : saved->Files) {
				if (StringUtils::lowercase(StringUtils::replaceAll(file.Path, "\\"_s, "/"_s)) == StringUtils::lowercase(PlaylistPresets::GetPath(action.Target))) {
					return AdminActionResult::Unavailable;
				}
			}
		}

		AdminActionResult result;
		String description;
		switch (action.Type) {
			case AdminActionType::SavePreset: {
				JsonValue content;
				if (!JsonValue::Parse(action.Text, content, JsonReadFlags::Relaxed)) {
					return AdminActionResult::Invalid;
				}
				result = PlaylistPresets::Save(action.Target, content, action.Value != 0);
				description = format("saved playlist \"{}\"", action.Target);
				break;
			}
			case AdminActionType::RenamePreset: {
				result = PlaylistPresets::Rename(action.Target, action.Text);
				description = format("renamed playlist \"{}\" to \"{}\"", action.Target, action.Text);
				break;
			}
			default: {
				result = PlaylistPresets::Remove(action.Target);
				description = format("removed playlist \"{}\"", action.Target);
				break;
			}
		}
		if (result == AdminActionResult::Success) {
			UpdatePresets(true);
			LogAction(actor, description);
		}
		return result;
	}

	void ServerAdministration::UpdatePresets(bool isChanged)
	{
		// All of the files have to be read, they can also be changed by hand
		constexpr std::uint64_t IntervalMs = 15 * 1000;

		std::uint64_t nowMs = GetNowMs();
		if (isChanged || _presetsMs == 0 || nowMs - _presetsMs >= IntervalMs) {
			_presetsMs = nowMs;
			PlaylistPresets::GetAll(_presets);
		}
	}

	AdminActionResult ServerAdministration::SaveCurrentPlaylist(const AdminActor& actor, StringView name)
	{
		UpdateConfigText();
		ServerConfigDraft draft;
		if (!draft.Load(_configText, _configRevision)) {
			return AdminActionResult::Invalid;
		}
		JsonValue content = JsonValue::MakeObject();
		content.Set("Playlist"_s, draft.GetValue(ServerConfigDraft::Playlist));
		content.Set("RandomizePlaylist"_s, draft.GetValue("RandomizePlaylist"_s));
		AdminActionResult result = PlaylistPresets::Save(name, content, false);
		if (result == AdminActionResult::Success) {
			UpdatePresets(true);
			LogAction(actor, format("saved playlist \"{}\"", name));
		}
		return result;
	}

	AdminActionResult ServerAdministration::LoadPreset(const AdminActor& actor, StringView name)
	{
		JsonValue content;
		AdminActionResult result = PlaylistPresets::Load(name, content);
		if (result != AdminActionResult::Success) {
			return result;
		}
		bool isRoundAffected;
		ServerConfigResult configResult = _networkManager.ChangeConfiguration([&content](JsonValue& root) {
			root.Set("Playlist"_s, content["Playlist"_s]);
			if (content.Contains("RandomizePlaylist"_s)) {
				root.Set("RandomizePlaylist"_s, content["RandomizePlaylist"_s]);
			}
		}, isRoundAffected);
		result = ToActionResult(configResult);
		if (result == AdminActionResult::Success) {
			_missingLevelsMs = 0;
			UpdateConfigText();
			LogAction(actor, format("loaded playlist \"{}\"", name));
		}
		return result;
	}

#if defined(WITH_LEVEL_PACKS)
	LevelPackTasks& ServerAdministration::GetLevelPackTasks()
	{
		if (_levelPacks == nullptr) {
			_levelPacks = std::make_unique<LevelPackTasks>(_networkManager, *this);
		}
		return *_levelPacks;
	}

	AdminActionResult ServerAdministration::RemoveLevelPack(const AdminActor& actor, StringView id)
	{
		IAdministrationHost* host = GetHost();
		if (host == nullptr) {
			// The next level is loading, it could be of the pack
			return AdminActionResult::Unavailable;
		}
		AdminRound round;
		host->FillRound(round);
		AdminActionResult result = GetLevelPackTasks().Remove(actor, id, round.LevelName);
		if (result == AdminActionResult::Success) {
			OnLevelPacksChanged();
		}
		return result;
	}

	AdminActionResult ServerAdministration::ExecutePackAction(const AdminActor& actor, const AdminAction& action)
	{
		switch (action.Type) {
			case AdminActionType::InstallPack: return GetLevelPackTasks().InstallArchive(actor, action.Target);
			case AdminActionType::RemovePack: return RemoveLevelPack(actor, action.Target);
			default: return GetLevelPackTasks().Cancel(actor);
		}
	}

	void ServerAdministration::OnLevelPacksChanged()
	{
		// Other levels are there now, they have to be found again
		_levels = nullptr;
		_missingLevelsMs = 0;
		RefreshPage(AdminPage::Packs);
	}
#endif

	void ServerAdministration::RefreshPage(AdminPage page)
	{
		for (auto& [peer, peerDesc] : _networkManager.GetPeers()) {
			if (peerDesc->OpenAdminPage == page) {
				peerDesc->AdminSnapshotMs = 0;
			}
		}
	}

	void ServerAdministration::OnPageOpened(AdminPage page)
	{
		if (UsesConfiguration(page)) {
			UpdateConfigText();
		}
	}

	void ServerAdministration::UpdateConfigText()
	{
		SmallVector<ConfigurationFile, 0> files;
		bool isIncomplete;
		_isConfigUnreadable = false;
		if (!ServerConfigStore::Load(_networkManager.GetServerConfiguration().FilePath, files, isIncomplete)) {
			if (fs::FileExists(fs::CombinePath(PreferencesCache::GetDirectory(), _networkManager.GetServerConfiguration().FilePath))) {
				// Somebody made a mistake in it, nothing can be saved then
				_isConfigUnreadable = true;
				if (!_configText.empty()) {
					return;
				}
			}
			// It doesn't have to exist yet
			files.push_back(ConfigurationFile{ _networkManager.GetServerConfiguration().FilePath, JsonValue::MakeObject() });
		}
		_configText = ServerConfigDraft::Describe(files, PreferencesCache::EnableReforgedGameplay);
		if (_configText.size() > AdminSnapshot::MaxConfigLength) {
			LOGW("Configuration of the server is too large to be edited");
			_configText = {};
		}
		// FNV-1a, it only has to change with the text
		std::uint64_t revision = 0xcbf29ce484222325ull;
		for (char c : _configText) {
			revision = (revision ^ std::uint8_t(c)) * 0x100000001b3ull;
		}
		_configRevision = std::max<std::uint64_t>(revision, 1);
	}

	void ServerAdministration::FindMissingLevels()
	{
		constexpr std::uint64_t IntervalMs = 30 * 1000;

		std::uint64_t nowMs = GetNowMs();
		if (_missingLevelsMs != 0 && nowMs - _missingLevelsMs < IntervalMs) {
			return;
		}
		_missingLevelsMs = nowMs;
		_missingLevels.clear();
		HashMap<String, bool> foundLevels;
		auto& resolver = ContentResolver::Get();
		for (const PlaylistEntry& entry : _networkManager.GetServerConfiguration().Playlist) {
			if (foundLevels.try_emplace(entry.LevelName, true).second && !resolver.LevelExists(resolver.ResolveLevelName(entry.LevelName))) {
				_missingLevels.push_back(entry.LevelName);
			}
		}
	}

	void ServerAdministration::FillRound(bool withOptions, AdminSnapshot& snapshot)
	{
		const ServerConfiguration& serverConfig = _networkManager.GetServerConfiguration();
		AdminRound& round = snapshot.Round;
		if (IAdministrationHost* host = GetHost()) {
			host->FillRound(round);
		}
		bool usesPlaylist = (serverConfig.PlaylistIndex >= 0 && serverConfig.PlaylistIndex < std::int32_t(serverConfig.Playlist.size()));
		round.PlaylistEntry = (usesPlaylist ? serverConfig.Playlist[serverConfig.PlaylistIndex].FileIndex + 1 : 0);
		round.HasNextOptions = (_networkManager.GetNextRoundOptions() != nullptr);
		if (withOptions) {
			round.Options = DescribeRound(serverConfig);
			round.SavedOptions = (usesPlaylist ? DescribeRound(serverConfig.Playlist[serverConfig.PlaylistIndex]) :
				serverConfig.Saved != nullptr ? DescribeRound(serverConfig.Saved->Values) : round.Options);
		}
	}

	void ServerAdministration::FillAnnouncements(AdminSnapshot& snapshot)
	{
		DateTime now = DateTime::UtcNow();
		for (const AnnouncementScheduler::Item& item : _announcements.GetItems()) {
			if (item.NextTime.IsValid()) {
				snapshot.Announcements.push_back(AdminAnnouncement{ item.Content.Message,
					std::uint32_t(std::clamp<std::int64_t>((item.NextTime - now).GetTotalSeconds(), 0, UINT32_MAX)), item.Number != 0 });
			}
		}
	}

	void ServerAdministration::UpdateEndpoints()
	{
		// Asking the system for them takes a few milliseconds
		constexpr std::uint64_t IntervalMs = 30 * 1000;

		std::uint64_t nowMs = GetNowMs();
		if (_endpointsMs != 0 && nowMs - _endpointsMs < IntervalMs) {
			return;
		}
		_endpointsMs = nowMs;
		_endpoints.clear();
		for (const String& endpoint : _networkManager.GetServerEndpoints()) {
			// Link-local ones work only with a name of an interface, nobody can connect to them as they are
			if (!endpoint.hasPrefix("[fe80:"_s) && !endpoint.hasPrefix("169.254."_s)) {
				_endpoints.push_back(endpoint);
			}
		}
	}

	void ServerAdministration::FillSnapshot(AdminPage page, AdminRights rights, std::uint64_t knownRevision, AdminSnapshot& snapshot)
	{
		snapshot = AdminSnapshot();
		snapshot.Page = page;
		switch (page) {
			case AdminPage::Overview: {
				const auto& serverConfig = _networkManager.GetServerConfiguration();
				AdminOverview& overview = snapshot.Overview;
				overview.ServerName = serverConfig.ServerName;
				overview.Version = NCINE_VERSION;
				overview.IsPrivate = serverConfig.IsPrivate;
				_networkManager.GetTraffic(overview.ReceivedBytes, overview.SentBytes);
				overview.UptimeSecs = std::uint64_t(DateTime::UtcNow().ToUnixMilliseconds() / 1000) - serverConfig.StartUnixTimestamp;
				overview.PlayerCount = _networkManager.GetPeerCount();
				overview.MaxPlayerCount = serverConfig.MaxPlayerCount;
				overview.GameMode = NetworkManager::GameModeToString(serverConfig.GameMode);
				overview.PlaylistCount = std::uint32_t(serverConfig.Playlist.size());
				overview.PlaylistPosition = (serverConfig.PlaylistIndex >= 0 && !serverConfig.Playlist.empty() ? std::uint32_t(serverConfig.PlaylistIndex + 1) : 0);
				if (HasAdminRights(rights, AdminRights::ViewConfig)) {
					overview.ConfigPath = serverConfig.FilePath;
					UpdateEndpoints();
					overview.Endpoints.append(_endpoints.begin(), _endpoints.end());
					if (serverConfig.IsIncomplete) {
						overview.Warnings.push_back(AdminWarning{ AdminWarningType::IncompleteConfig, {} });
					}
					if (_isConfigUnreadable) {
						overview.Warnings.push_back(AdminWarning{ AdminWarningType::UnreadableConfig, {} });
					}
					FindMissingLevels();
					for (const String& levelName : _missingLevels) {
						overview.Warnings.push_back(AdminWarning{ AdminWarningType::MissingLevel, levelName });
					}
				}
				if (HasAdminRights(rights, AdminRights::Bans)) {
					for (const BannedAddress& address : serverConfig.BannedIPAddresses) {
						if (!address.IsValid) {
							overview.Warnings.push_back(AdminWarning{ AdminWarningType::InvalidAddress, address.Key });
						}
					}
				}
				if (IAdministrationHost* host = GetHost()) {
					host->FillOverview(overview);
				}
				break;
			}
			case AdminPage::Players: FillPlayers(rights, snapshot); break;
			case AdminPage::Bans: FillBans(snapshot); break;
			case AdminPage::Admins: FillAdmins(snapshot); break;
			case AdminPage::Log: FillLog(snapshot); break;
			case AdminPage::Round: FillRound(true, snapshot); break;
			case AdminPage::Playlist: {
				FillRound(false, snapshot);
				UpdatePresets(false);
				snapshot.Presets.append(_presets.begin(), _presets.end());
				if (const auto& saved = _networkManager.GetServerConfiguration().Saved) {
					for (AdminPreset& preset : snapshot.Presets) {
						for (const ConfigurationFile& file : saved->Files) {
							preset.IsIncluded |= (StringUtils::lowercase(StringUtils::replaceAll(file.Path, "\\"_s, "/"_s)) == StringUtils::lowercase(PlaylistPresets::GetPath(preset.Name)));
						}
					}
				}
				break;
			}
			case AdminPage::Announcements: FillAnnouncements(snapshot); break;
#if defined(WITH_LEVEL_PACKS)
			case AdminPage::Packs: {
				AdminRound round;
				if (IAdministrationHost* host = GetHost()) {
					host->FillRound(round);
				}
				GetLevelPackTasks().FillState(round.LevelName, snapshot.LevelPacks);
				break;
			}
#endif
			default: break;
		}

		if (UsesConfiguration(page)) {
			if (_configRevision == 0) {
				UpdateConfigText();
			}
			snapshot.ConfigRevision = _configRevision;
			if (_configRevision != knownRevision) {
				snapshot.Config = _configText;
			}
		}
	}

	void ServerAdministration::FillPlayers(AdminRights rights, AdminSnapshot& snapshot)
	{
		IAdministrationHost* host = GetHost();
		bool canSeeAddresses = HasAdminRights(rights, AdminRights::Bans);
		bool canSeeList = HasAdminRights(rights, AdminRights::ViewPlayers);

		snapshot.TeamCount = (host != nullptr ? host->GetTeamCountForAdmins() : 0);
		for (auto& [peer, peerDesc] : _networkManager.GetPeers()) {
			bool isRemote = peerDesc->RemotePeer.IsValid();
			if (isRemote ? !peerDesc->IsAuthenticated.load() : peerDesc->Player == nullptr) {
				continue;
			}

			AdminPlayer player;
			player.Name = peerDesc->PlayerName;
			player.Points = peerDesc->Points;
			if (isRemote) {
				player.UniquePlayerId = GetPlayerId(*peerDesc);
				player.Rights = peerDesc->Rights;
				player.PingMs = _networkManager.GetRoundTripTimeMs(peerDesc->RemotePeer);
				if (canSeeAddresses) {
					player.Address = peerDesc->RemoteAddress;
				}
				if (FindMute(player.UniquePlayerId) != nullptr) {
					player.Flags |= AdminPlayer::MutedFlag;
				}
			} else {
				player.Rights = AdminRights::All;
				player.Flags |= AdminPlayer::LocalFlag;
			}
			if (host != nullptr) {
				host->FillPlayer(*peerDesc, player);
			}
			if (!canSeeList) {
				// Only what a spectator sees above the players
				AdminPlayer watched;
				watched.Name = Death::move(player.Name);
				watched.PlayerIndex = player.PlayerIndex;
				watched.Team = player.Team;
				watched.Character = player.Character;
				watched.Flags = (player.Flags & ~AdminPlayer::MutedFlag);
				watched.PingMs = player.PingMs;
				watched.IdleSecs = player.IdleSecs;
				watched.Health = player.Health;
				watched.MaxHealth = player.MaxHealth;
				player = Death::move(watched);
			}
			snapshot.Players.push_back(Death::move(player));
		}
		if (!canSeeList) {
			return;
		}

		DateTime now = DateTime::UtcNow();
		for (std::size_t i = _recentPlayers.size(); i > 0; i--) {
			const RecentPlayer& recentPlayer = _recentPlayers[i - 1];
			bool isBack = false;
			for (const AdminPlayer& player : snapshot.Players) {
				if (player.UniquePlayerId == recentPlayer.UniquePlayerId && (player.Flags & AdminPlayer::LeftFlag) == 0) {
					isBack = true;
					break;
				}
			}
			if (isBack) {
				continue;
			}
			AdminPlayer player;
			player.UniquePlayerId = recentPlayer.UniquePlayerId;
			player.Name = recentPlayer.Name;
			player.Flags = AdminPlayer::LeftFlag;
			player.LeftSecs = std::uint32_t(std::max<std::int64_t>((now - recentPlayer.LeftTime).GetTotalSeconds(), 0));
			if (canSeeAddresses) {
				player.Address = recentPlayer.Address;
			}
			if (FindMute(player.UniquePlayerId) != nullptr) {
				player.Flags |= AdminPlayer::MutedFlag;
			}
			snapshot.Players.push_back(Death::move(player));
		}
	}

	void ServerAdministration::FillBans(AdminSnapshot& snapshot)
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		DateTime now = DateTime::UtcNow();
		auto addEntry = [&](AdminListItem::Kind type, StringView key, const AccessEntry& entry, std::uint32_t value) {
			if (entry.IsExpired(now)) {
				return;
			}
			AdminListItem item;
			item.Type = type;
			item.Key = key;
			item.Name = entry.Name;
			item.Text = entry.Reason;
			item.By = entry.By;
			item.SecsLeft = (entry.Until.IsValid() ? std::max<std::int64_t>((entry.Until - now).GetTotalSeconds(), 1) : 0);
			item.Value = value;
			snapshot.Items.push_back(Death::move(item));
		};

		for (const auto& [uniquePlayerId, entry] : serverConfig.BannedUniquePlayerIDs) {
			addEntry(AdminListItem::Kind::BannedPlayer, uniquePlayerId, entry, 0);
		}
		for (const BannedAddress& address : serverConfig.BannedIPAddresses) {
			addEntry(address.IsValid ? AdminListItem::Kind::BannedAddress : AdminListItem::Kind::InvalidAddress, address.Key, address.Entry, 0);
		}
		for (const auto& [uniquePlayerId, entry] : _sessionMutes) {
			addEntry(AdminListItem::Kind::MutedPlayer, uniquePlayerId, entry, 0);
		}
		for (const auto& [uniquePlayerId, entry] : serverConfig.MutedUniquePlayerIDs) {
			if (_sessionMutes.find(uniquePlayerId) == _sessionMutes.end()) {
				addEntry(AdminListItem::Kind::MutedPlayer, uniquePlayerId, entry, 0);
			}
		}
		for (const auto& [uniquePlayerId, comment] : serverConfig.WhitelistedUniquePlayerIDs) {
			AdminListItem item;
			item.Type = AdminListItem::Kind::Whitelisted;
			item.Key = uniquePlayerId;
			item.Name = GetKnownName(uniquePlayerId);
			item.Text = comment;
			snapshot.Items.push_back(Death::move(item));
		}
	}

	void ServerAdministration::FillAdmins(AdminSnapshot& snapshot)
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		auto peers = _networkManager.GetPeers();
		for (const AdminGroup& group : serverConfig.AdminGroups) {
			AdminListItem item;
			item.Type = AdminListItem::Kind::Group;
			item.Key = group.Name;
			item.Text = AdminRightsToString(group.Rights);
			item.Value = (group.HasKey ? 1 : 0);
			for (auto& [peer, peerDesc] : peers) {
				if (group.HasKey && peerDesc->RemotePeer && peerDesc->HasAdminKey &&
					std::memcmp(peerDesc->AdminKey.data(), group.Key.data(), group.Key.size()) == 0) {
					item.Name = (item.Name.empty() ? peerDesc->PlayerName : String(item.Name + ", "_s + peerDesc->PlayerName));
				}
			}
			snapshot.Items.push_back(Death::move(item));
		}
		for (const auto& [uniquePlayerId, rights] : serverConfig.AdminUniquePlayerIDs) {
			AdminListItem item;
			item.Type = AdminListItem::Kind::Admin;
			item.Key = uniquePlayerId;
			item.Name = GetKnownName(uniquePlayerId);
			item.Text = (rights.empty() ? String("*"_s) : rights);
			snapshot.Items.push_back(Death::move(item));
		}
	}

	String ServerAdministration::GetLogPath()
	{
		return fs::CombinePath(PreferencesCache::GetDirectory(), "Jazz2.Server.Admin.log"_s);
	}

	String ServerAdministration::GetOldLogPath()
	{
		return fs::CombinePath(PreferencesCache::GetDirectory(), "Jazz2.Server.Admin.old.log"_s);
	}

	void ServerAdministration::FillLog(AdminSnapshot& snapshot)
	{
		// Only the end of it
		constexpr std::int64_t MaxTailSize = 48 * 1024;
		constexpr std::size_t MaxLines = 300;

		std::int64_t sizeLeft = MaxTailSize;
		// The end of the older log goes before one that has just been started
		for (const String& path : { GetLogPath(), GetOldLogPath() }) {
			if (sizeLeft <= 0 || snapshot.LogLines.size() >= MaxLines) {
				break;
			}
			if (!fs::FileExists(path)) {
				continue;
			}
			auto s = fs::Open(path, FileAccess::Read);
			std::int64_t size = s->GetSize();
			if (!s->IsValid() || size <= 0) {
				continue;
			}
			std::int64_t tailSize = std::min(size, sizeLeft);
			s->Seek(size - tailSize, SeekOrigin::Begin);
			String text{NoInit, std::size_t(tailSize)};
			if (s->Read(text.data(), tailSize) != tailSize) {
				continue;
			}
			sizeLeft -= tailSize;

			StringView rest = text;
			if (tailSize < size) {
				// The first line isn't whole
				rest = rest.partition('\n')[2];
			}
			SmallVector<String, 0> lines;
			while (!rest.empty()) {
				auto parts = rest.partition('\n');
				if (!parts[0].empty()) {
					lines.push_back(parts[0]);
				}
				rest = parts[2];
			}
			for (String& line : snapshot.LogLines) {
				lines.push_back(Death::move(line));
			}
			snapshot.LogLines = Death::move(lines);
		}
		if (snapshot.LogLines.size() > MaxLines) {
			snapshot.LogLines.erase(snapshot.LogLines.begin(), snapshot.LogLines.end() - MaxLines);
		}
	}
	bool ServerAdministration::CreateGroupPassword(String& password, String& key)
	{
		if (!IdentityKey::IsSeedValid(PreferencesCache::ServerIdentitySeed)) {
			return false;
		}

		IdentitySeed seed;
		password = IdentityKey::CreatePassword();
		if (password.empty() || !IdentityKey::CreateSeedFromPassword(password, IdentityKey(PreferencesCache::ServerIdentitySeed).GetPublicKey(), seed)) {
			return false;
		}
		key = IdentityKey::KeyToString(IdentityKey(seed).GetPublicKey());
		return true;
	}

	AdminGroupResult ServerAdministration::AddGroup(StringView name, AdminRights rights, String& password)
	{
		if (name.empty() || name.size() > MaxGroupNameLength || IsAdminRightName(name)) {
			return AdminGroupResult::InvalidName;
		}
		if (FindGroup(_networkManager.GetServerConfiguration(), name) != nullptr) {
			return AdminGroupResult::AlreadyExists;
		}

		String key;
		if (!CreateGroupPassword(password, key)) {
			return AdminGroupResult::Unavailable;
		}
		return (_networkManager.ChangeAccess([name, rights, &key](JsonValue& root) {
			JsonValue group = JsonValue::MakeObject();
			group.Set("Key"_s, key);
			group.Set("Rights"_s, AdminRightsToString(rights));
			root.GetOrAdd("AdminGroups"_s).Set(name, Death::move(group));
		}) ? AdminGroupResult::Success : AdminGroupResult::NotSaved);
	}

	AdminGroupResult ServerAdministration::ResetGroupPassword(const AdminActor& actor, StringView name, String& password)
	{
		const AdminGroup* group = FindGroup(_networkManager.GetServerConfiguration(), name);
		if (group == nullptr) {
			return AdminGroupResult::NotFound;
		}

		String key;
		IdentityPublicKey newKey;
		if (!CreateGroupPassword(password, key) || !IdentityKey::TryParseKey(key, newKey)) {
			return AdminGroupResult::Unavailable;
		}

		// The admin stays logged in, otherwise nobody would see the new password
		IdentityPublicKey oldKey = group->Key;
		SmallVector<std::shared_ptr<PeerDescriptor>, 1> kept;
		if (group->HasKey && !actor.UniquePlayerId.empty()) {
			for (auto& [peer, peerDesc] : _networkManager.GetPeers()) {
				if (peerDesc->RemotePeer && peerDesc->IsAuthenticated && peerDesc->HasAdminKey && GetPlayerId(*peerDesc) == actor.UniquePlayerId &&
					std::memcmp(peerDesc->AdminKey.data(), oldKey.data(), oldKey.size()) == 0) {
					peerDesc->AdminKey = newKey;
					kept.push_back(peerDesc);
				}
			}
		}
		if (_networkManager.ChangeAccess([groupName = group->Name, rights = group->Rights, &key](JsonValue& root) {
			// A group of an included file is written whole, it replaces the included one
			JsonValue& value = root.GetOrAdd("AdminGroups"_s).GetOrAdd(groupName);
			if (!value.IsObject()) {
				value = JsonValue::MakeObject();
				value.Set("Rights"_s, AdminRightsToString(rights));
			}
			value.Set("Key"_s, key);
			value.Remove("Password"_s);
		})) {
			return AdminGroupResult::Success;
		}
		for (auto& peerDesc : kept) {
			peerDesc->AdminKey = oldKey;
		}
		return AdminGroupResult::NotSaved;
	}

	AdminGroupResult ServerAdministration::RemoveGroup(const AdminActor& actor, StringView name)
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		const AdminGroup* group = FindGroup(serverConfig, name);
		if (group == nullptr) {
			return AdminGroupResult::NotFound;
		}

		String groupName = group->Name;
		if (!WouldStayAdmin(actor, [&groupName](ServerConfiguration& changed) {
			for (std::size_t i = 0; i < changed.AdminGroups.size(); i++) {
				if (changed.AdminGroups[i].Name == groupName) {
					changed.AdminGroups.erase(&changed.AdminGroups[i]);
					break;
				}
			}
		})) {
			return AdminGroupResult::Yourself;
		}

		// Those listed in it would get the rights of any other group with the same name later
		SmallVector<String, 0> members;
		GetGroupMembers(groupName, members);
		if (!_networkManager.ChangeAccess([&](JsonValue& root) {
			if (JsonValue* groups = root.Find("AdminGroups"_s)) {
				groups->Remove(groupName);
			}
			if (JsonValue* admins = root.Find("AdminUniquePlayerIDs"_s)) {
				for (const String& uniquePlayerId : members) {
					admins->Remove(uniquePlayerId);
				}
			}
		})) {
			return AdminGroupResult::NotSaved;
		}

		// What is still there comes from an included file, which is never written
		bool isStillThere = (FindGroup(serverConfig, groupName) != nullptr);
		GetGroupMembers(groupName, members);
		if (!isStillThere && members.empty()) {
			return AdminGroupResult::Success;
		}
		return (_networkManager.ChangeAccess([&](JsonValue& root) {
			if (isStillThere) {
				root.GetOrAdd("AdminGroups"_s).Set(groupName, JsonValue());
			}
			for (const String& uniquePlayerId : members) {
				root.GetOrAdd("AdminUniquePlayerIDs"_s).Set(uniquePlayerId, JsonValue());
			}
		}) ? AdminGroupResult::Success : AdminGroupResult::NotSaved);
	}

	void ServerAdministration::GetGroupMembers(StringView groupName, SmallVectorImpl<String>& uniquePlayerIds) const
	{
		uniquePlayerIds.clear();
		String lowercaseName = StringUtils::lowercase(groupName);
		for (const auto& [uniquePlayerId, value] : _networkManager.GetServerConfiguration().AdminUniquePlayerIDs) {
			if (StringUtils::lowercase(StringView(value).trimmed()) == lowercaseName) {
				uniquePlayerIds.push_back(uniquePlayerId);
			}
		}
	}

	AdminGroupResult ServerAdministration::EditGroup(StringView name, StringView newName, AdminRights rights)
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		const AdminGroup* group = FindGroup(serverConfig, name);
		if (group == nullptr) {
			return AdminGroupResult::NotFound;
		}
		if (newName.empty() || newName.size() > MaxGroupNameLength || IsAdminRightName(newName)) {
			return AdminGroupResult::InvalidName;
		}
		const AdminGroup* sameName = FindGroup(serverConfig, newName);
		if (sameName != nullptr && sameName != group) {
			return AdminGroupResult::AlreadyExists;
		}

		// Kept for the second change, the first one replaces the configuration
		String oldName = group->Name;
		String groupKey = (group->HasKey ? IdentityKey::KeyToString(group->Key) : String());
		bool isRenamed = (newName != oldName);
		SmallVector<String, 0> members;
		if (isRenamed) {
			GetGroupMembers(oldName, members);
		}
		if (!_networkManager.ChangeAccess([&](JsonValue& root) {
			JsonValue& groups = root.GetOrAdd("AdminGroups"_s);
			JsonValue value = groups[oldName];
			if (!value.IsObject()) {
				// A group of an included file is written whole, it replaces the included one
				value = JsonValue::MakeObject();
				if (!groupKey.empty()) {
					value.Set("Key"_s, groupKey);
				}
			}
			value.Set("Rights"_s, AdminRightsToString(rights));
			if (isRenamed) {
				groups.Remove(oldName);
			}
			groups.Set(newName, Death::move(value));
			// Those who are listed with the name of the group stay in it
			for (const String& uniquePlayerId : members) {
				root.GetOrAdd("AdminUniquePlayerIDs"_s).Set(uniquePlayerId, newName);
			}
		})) {
			return AdminGroupResult::NotSaved;
		}
		bool isPreviousThere = false;
		for (const AdminGroup& changedGroup : _networkManager.GetServerConfiguration().AdminGroups) {
			isPreviousThere |= (isRenamed && changedGroup.Name == oldName);
		}
		if (!isPreviousThere) {
			return AdminGroupResult::Success;
		}
		// It's still there because of an included file, which is never written
		return (_networkManager.ChangeAccess([&oldName](JsonValue& root) {
			root.GetOrAdd("AdminGroups"_s).Set(oldName, JsonValue());
		}) ? AdminGroupResult::Success : AdminGroupResult::NotSaved);
	}

	bool ServerAdministration::WouldStayAdmin(const AdminActor& actor, Function<void(ServerConfiguration&)>&& change)
	{
		Peer peer;
		auto peerDesc = FindConnectedPlayer(actor.UniquePlayerId, peer);
		if (peerDesc == nullptr || !peerDesc->RemotePeer) {
			// The console and the player who runs the server
			return true;
		}
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		ServerConfiguration changed{};
		changed.AdminGroups = serverConfig.AdminGroups;
		changed.AdminUniquePlayerIDs = serverConfig.AdminUniquePlayerIDs;
		change(changed);
		return HasAdminRights(ResolveRights(changed, *peerDesc), AdminRights::All);
	}

	AdminActionResult ServerAdministration::EditAdmin(const AdminActor& actor, AdminListItem::Kind kind, StringView key, const AdminEntryEdit& edit)
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		StringView value = edit.Text.trimmed();
		AdminRights rights = AdminRights::None;

		if (kind == AdminListItem::Kind::Group) {
			const AdminGroup* group = FindGroup(serverConfig, key);
			if (group == nullptr) {
				return AdminActionResult::NotFound;
			}
			if (AdminRightsToString(group->Rights) != edit.PreviousText) {
				return AdminActionResult::Conflict;
			}
			if (!TryParseAdminRights(value, rights) || rights == AdminRights::None) {
				return AdminActionResult::Invalid;
			}
			String oldName = group->Name;
			if (!WouldStayAdmin(actor, [&oldName, rights](ServerConfiguration& changed) {
				for (AdminGroup& changedGroup : changed.AdminGroups) {
					if (changedGroup.Name == oldName) {
						changedGroup.Rights = rights;
					}
				}
			})) {
				return AdminActionResult::Yourself;
			}
			String newName = NetworkManager::SanitizeText(edit.Key).trimmed();
			AdminGroupResult result = EditGroup(oldName, newName, rights);
			if (result == AdminGroupResult::Success) {
				LogAction(actor, format("changed admin group \"{}\"{}, rights \"{}\"", oldName, newName != oldName ? format(" to \"{}\"", newName) : String(), AdminRightsToString(rights)));
			}
			return ToActionResult(result);
		}
		if (kind != AdminListItem::Kind::Admin) {
			return AdminActionResult::Invalid;
		}

		String uniquePlayerId;
		if (!TryParsePlayerId(key.empty() ? edit.Key.trimmed() : key, uniquePlayerId)) {
			return AdminActionResult::Invalid;
		}
		auto it = serverConfig.AdminUniquePlayerIDs.find(uniquePlayerId);
		bool isThere = (it != serverConfig.AdminUniquePlayerIDs.end());
		if (key.empty()) {
			if (isThere) {
				return AdminActionResult::AlreadyExists;
			}
		} else if (!isThere) {
			return AdminActionResult::NotFound;
		} else if ((it->second.empty() ? "*"_s : StringView(it->second)) != edit.PreviousText) {
			return AdminActionResult::Conflict;
		}
		if (const AdminGroup* group = FindGroup(serverConfig, value)) {
			value = group->Name;
		} else if (!TryParseAdminRights(value, rights) || rights == AdminRights::None) {
			return AdminActionResult::Invalid;
		}
		String newValue = (rights != AdminRights::None ? AdminRightsToString(rights) : String(value));
		if (!WouldStayAdmin(actor, [&](ServerConfiguration& changed) { changed.AdminUniquePlayerIDs[uniquePlayerId] = newValue; })) {
			return AdminActionResult::Yourself;
		}
		if (!_networkManager.ChangeAccess([&](JsonValue& root) {
			root.GetOrAdd("AdminUniquePlayerIDs"_s).Set(uniquePlayerId, newValue);
		})) {
			return AdminActionResult::NotSaved;
		}
		LogAction(actor, format("{} admin {}, rights \"{}\"", isThere ? "changed"_s : "added"_s, uniquePlayerId, newValue));
		return AdminActionResult::Success;
	}

	AdminActionResult ServerAdministration::RemoveAdmin(const AdminActor& actor, StringView uniquePlayerId)
	{
		const auto& serverConfig = _networkManager.GetServerConfiguration();
		String key = uniquePlayerId;
		if (!serverConfig.AdminUniquePlayerIDs.contains(key)) {
			return AdminActionResult::NotFound;
		}
		if (!WouldStayAdmin(actor, [&key](ServerConfiguration& changed) { changed.AdminUniquePlayerIDs.erase(key); })) {
			return AdminActionResult::Yourself;
		}
		if (!RemoveEntry("AdminUniquePlayerIDs"_s, key, [&]() { return serverConfig.AdminUniquePlayerIDs.contains(key); })) {
			return AdminActionResult::NotSaved;
		}
		LogAction(actor, format("removed admin {}", key));
		return AdminActionResult::Success;
	}
}

#endif
