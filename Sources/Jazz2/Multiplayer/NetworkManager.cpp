#include "NetworkManager.h"

#if defined(DEATH_TARGET_PSP)
#	include "../../nCine/Backends/Psp/PspNetwork.h"
#endif

#if defined(WITH_MULTIPLAYER)

#include "KnownServers.h"
#include "Teams.h"
#include "AdminClient.h"
#include "PacketTypes.h"
#include "ServerAdministration.h"
#include "ServerConfigStore.h"
#include "ServerDiscovery.h"
#include "ServerOptions.h"
#include "WebhookClient.h"
#include "../ContentResolver.h"
#include "../Formats/LevelFile.h"
#include "../PreferencesCache.h"
#include "../UI/Font.h"
#include "../../nCine/Base/Algorithms.h"
#include "../../nCine/Base/Random.h"

#include <float.h>
#include <cstring>

#include <Base/Memory.h>
#include <Containers/DateTime.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Containers/StringStlView.h>
#include <Core/I18n.h>
#include <IO/FileSystem.h>
#include <IO/MemoryStream.h>
#include <Utf8.h>

#if !defined(NCINE_PROTOCOL_VERSION_s)
#	define NCINE_PROTOCOL_VERSION_s DEATH_PASTE(NCINE_PROTOCOL_VERSION, _s)
#endif
#if !defined(NCINE_PROTOCOL_VERSION_MIN_s)
#	define NCINE_PROTOCOL_VERSION_MIN_s DEATH_PASTE(NCINE_PROTOCOL_VERSION_MIN, _s)
#endif
#if !defined(NCINE_PROTOCOL_VERSION_MAX_s)
#	define NCINE_PROTOCOL_VERSION_MAX_s DEATH_PASTE(NCINE_PROTOCOL_VERSION_MAX, _s)
#endif

using namespace Death;
using namespace Death::Containers::Literals;

using namespace std::string_view_literals;

namespace Jazz2::Multiplayer
{
	namespace
	{
		// IDs are only compared as they are, one typed in lowercase wouldn't ban anybody
		String ToPlayerId(StringView key)
		{
			String uniquePlayerId;
			if (!ServerAdministration::TryParsePlayerId(key.trimmed(), uniquePlayerId)) {
				LOGW("\"{}\" is not an ID of a player, it has no effect", key);
				uniquePlayerId = key;
			}
			return uniquePlayerId;
		}

		// The same in the file itself, so an entry can be changed or removed by its ID
		void NormalizePlayerIds(JsonValue& root)
		{
			for (StringView listName : { "AdminUniquePlayerIDs"_s, "WhitelistedUniquePlayerIDs"_s, "BannedUniquePlayerIDs"_s, "MutedUniquePlayerIDs"_s }) {
				JsonValue* list = root.Find(listName);
				if (list == nullptr || !list->IsObject()) {
					continue;
				}
				// The last entry of a player counts, the same as when the list is read
				JsonValue normalized = JsonValue::MakeObject(list->Size());
				bool isChanged = false;
				for (auto [name, value] : list->GetMembers()) {
					String uniquePlayerId;
					if (!ServerAdministration::TryParsePlayerId(name.trimmed(), uniquePlayerId)) {
						uniquePlayerId = name;
					}
					isChanged |= (name != uniquePlayerId);
					normalized.Set(uniquePlayerId, value);
				}
				if (isChanged) {
					*list = Death::move(normalized);
				}
			}
		}

		void ReadAccessList(const JsonValue& source, HashMap<String, String>& list)
		{
			for (auto [key, value] : source.GetMembers()) {
				if (key.empty()) {
					continue;
				}
				if (value.IsNull()) {
					// Cancels an entry of an included file
					list.erase(ToPlayerId(key));
				} else {
					list[ToPlayerId(key)] = value.AsString();
				}
			}
		}

		void ReadListedAdmins(const JsonValue& source, HashMap<String, String>& list)
		{
			for (auto [key, value] : source.GetMembers()) {
				if (key.empty()) {
					continue;
				}
				StringView rights;
				if (value.TryGet(rights)) {
					list[ToPlayerId(key)] = rights;
					continue;
				}
				// Null cancels an entry of an included file
				list.erase(ToPlayerId(key));
				if (!value.IsNull()) {
					// An empty text means all rights, nobody can get them by a mistake
					LOGW("Admin \"{}\" is ignored, because the rights aren't a text", key);
				}
			}
		}

		void ReadAccessList(const JsonValue& source, HashMap<String, AccessEntry>& list)
		{
			for (auto [key, value] : source.GetMembers()) {
				if (key.empty()) {
					continue;
				}
				if (value.IsNull()) {
					list.erase(ToPlayerId(key));
				} else {
					list[ToPlayerId(key)] = AccessEntry::Read(value);
				}
			}
		}

		void ReadBannedAddresses(const JsonValue& source, SmallVector<BannedAddress, 0>& list)
		{
			// Only an included file can have the same address, thousands of them would take a while otherwise
			std::size_t includedCount = list.size();
			for (auto [name, value] : source.GetMembers()) {
				if (source.Find(name) != &value) {
					// The last one counts if it's there more times
					continue;
				}
				String key = name.trimmed();
				for (std::size_t i = 0; i < includedCount; i++) {
					if (list[i].Key == key) {
						list.erase(&list[i]);
						includedCount--;
						break;
					}
				}
				if (key.empty() || value.IsNull()) {
					continue;
				}

				BannedAddress address;
				address.Key = key;
				address.IsValid = AddressRange::TryParse(key, address.Range);
				address.Entry = AccessEntry::Read(value);
				if (!address.IsValid) {
					LOGW("Banned address \"{}\" is not an address nor a range of them, nobody is banned by it", key);
				}
				list.push_back(Death::move(address));
			}
		}

		void ReadAnnouncements(const JsonValue& source, SmallVector<Announcement, 0>& list)
		{
			if (!source.IsArray()) {
				return;
			}
			list.clear();
			for (std::uint32_t i = 0; i < source.Size(); i++) {
				Announcement announcement;
				String error;
				if (Announcement::TryRead(source[i], announcement, error)) {
					list.push_back(Death::move(announcement));
				} else {
					LOGW("Announcement {} is ignored, because {}", i + 1, error);
				}
			}
		}

		void ReadAdminGroups(const JsonValue& source, SmallVector<AdminGroup, 0>& groups)
		{
			for (auto [key, groupValue] : source.GetMembers()) {
				String name = key.trimmed();
				if (name.empty() || name.size() > ServerAdministration::MaxGroupNameLength || IsAdminRightName(name)) {
					LOGW("Admin group \"{}\" is ignored, because its name is not allowed", name);
					continue;
				}

				// It replaces a group of an included file with the same name whole
				for (std::size_t i = 0; i < groups.size(); i++) {
					if (StringUtils::lowercase(groups[i].Name) == StringUtils::lowercase(name)) {
						groups.erase(&groups[i]);
						break;
					}
				}
				if (!groupValue.IsObject()) {
					continue;
				}

				AdminGroup group;
				group.Name = name;
				StringView value;
				if (groupValue.TryGet("Rights"_s, value) && !TryParseAdminRights(value, group.Rights)) {
					LOGW("Admin group \"{}\" has unknown rights \"{}\"", name, value);
				}
				if (groupValue.TryGet("Password"_s, value) && !value.empty()) {
					if (value.size() >= IdentityKey::MinPasswordLength && value.size() <= IdentityKey::MaxPasswordLength) {
						group.Password = value;
					} else {
						LOGW("Password of admin group \"{}\" is ignored, it has to have {} to {} characters", name,
							std::uint32_t(IdentityKey::MinPasswordLength), std::uint32_t(IdentityKey::MaxPasswordLength));
					}
				} else if (groupValue.TryGet("Key"_s, value) && !value.empty()) {
					group.HasKey = IdentityKey::TryParseKey(value, group.Key);
					if (!group.HasKey) {
						LOGW("Key of admin group \"{}\" is not valid", name);
					}
				}
				groups.push_back(Death::move(group));
			}
		}

		// Deriving a key from a password is slow, so it's done only for a password that was changed
		void KeepAdminGroupKeys(ArrayView<const AdminGroup> previousGroups, SmallVectorImpl<AdminGroup>& groups)
		{
			for (AdminGroup& group : groups) {
				for (const AdminGroup& previousGroup : previousGroups) {
					if (!group.Password.empty() && !group.HasKey && previousGroup.HasKey && previousGroup.Password == group.Password) {
						group.Key = previousGroup.Key;
						group.HasKey = true;
						break;
					}
				}
			}
		}
	}

	PeerDescriptor::PeerDescriptor()
		: IsAuthenticated(false), JoinAnnounced(false), Rights(AdminRights::None), RefusesAdmin(false), HasAdminKey(false),
			AdminKey{}, AdminLoginMs(0), OpenAdminPage(AdminPage::None), WantsAdminPlayers(false), AdminSnapshotMs(0), AdminConfigRevision(0), AdminNextActionMs(0), EnableLedgeClimb(false), ScriptsDisabled(false), VotedYes(false),
			PreferredPlayerType(PlayerType::None), FurColor(0), Points(0), ClientID(0), LevelState(PeerLevelState::Unknown), Player(nullptr),
			LastUpdated(0), LastReceivedMs(0), PacketRateBytes(0), PacketRateHasUpload(false), IsUploading(false), FloodedSeconds(0),
			IdleElapsedFrames(0.0f), LoadingElapsedFrames(0.0f), JoinCooldownFrames(0.0f), RespawnCooldownFrames(0.0f), IsSpectating(SpectateMode::None),
			CarryOver{}, HasCarryOver(false)
	{
		// The per-round game-mode statistics and team assignment are initialized by the MpPlayerState base constructor
	}

	bool PacketBudget::TryTake(float max, float perSec, std::uint64_t nowMs)
	{
		std::uint64_t elapsedMs = (nowMs > UpdatedMs ? nowMs - UpdatedMs : 0);
		Tokens = (UpdatedMs == 0 ? max : std::min(Tokens + elapsedMs * perSec / 1000.0f, max));
		UpdatedMs = std::max(UpdatedMs, nowMs);
		if (Tokens < 1.0f) {
			return false;
		}
		Tokens -= 1.0f;
		return true;
	}

	NetworkManager::NetworkManager()
		: _expectedServerId{}, _unconfirmedServerId{}, _hasExpectedServerId(false), _hasUnconfirmedServer(false), _connectionNotices(ConnectionNotices::None),
			_serverPublicKey{}, _pendingAdminSeed{}, _hasPendingAdminSeed(false), _wantsAdminLogin(false), _defaultPort(0), _lastClientID(0), _levelScriptOffered(false)
	{
	}

	bool NetworkManager::IsLevelScriptOffered() const
	{
		return _levelScriptOffered;
	}

	void NetworkManager::SetLevelScriptOffered(bool value)
	{
		_levelScriptOffered = value;
	}

	NetworkManager::~NetworkManager()
	{
		// The base class does it too, but only its own part
		NetworkManager::Dispose();

		auto& resolver = ContentResolver::Get();
		resolver.OverridePathHandler(nullptr);
	}

	void NetworkManager::CreateClient(INetworkHandler* handler, StringView endpoint, std::uint16_t defaultPort, std::uint32_t clientData)
	{
		_peerDesc.emplace(Peer{}, std::make_shared<PeerDescriptor>());
		_serverConfig = std::make_unique<ServerConfiguration>();

		auto& resolver = ContentResolver::Get();
		resolver.OverridePathHandler([this](StringView path) {
			return OnOverrideContentPath(path);
		});

		_endpoint = endpoint;
		_defaultPort = defaultPort;
		NetworkManagerBase::CreateClient(handler, endpoint, defaultPort, clientData);
	}

	bool NetworkManager::CreateServer(INetworkHandler* handler, ServerConfiguration&& serverConfig)
	{
#if defined(DEATH_TARGET_EMSCRIPTEN)
		// Creating a server is not supported on Emscripten
		return false;
#else
		_peerDesc.emplace(Peer{}, std::make_shared<PeerDescriptor>());
		_serverConfig = std::make_unique<ServerConfiguration>(Death::move(serverConfig));

		if (!IdentityKey::IsSeedValid(PreferencesCache::ServerIdentitySeed)) {
			LOGE("Server cannot be created without an identity");
			return false;
		}

		// Server port is part of Unique Server ID
		std::uint16_t serverPort = _serverConfig->ServerPort;
		_serverKey = std::make_unique<IdentityKey>(PreferencesCache::ServerIdentitySeed);
		_serverConfig->UniqueServerID = ConnectionHandshake::GetServerId(_serverKey->GetPublicKey(), serverPort);

		_serverConfig->StartUnixTimestamp = DateTime::UtcNow().ToUnixMilliseconds() / 1000;
		_administration = std::make_unique<ServerAdministration>(*this);
		_administration->UpdateAnnouncements();

#	if defined(DEATH_TARGET_PSP)
		if (_serverConfig->AdhocMode) {
			// The console becomes the ad hoc group other consoles find by scanning: the group carries the
			// server's name (as far as the firmware's 8 alphanumeric characters allow), and has to exist
			// before the transport binds its PDP socket in it
			if (!SetAdhocMode(true)) {
				return false;
			}
			char groupName[9];
			Backends::PspNetwork::MakeAdhocGroupName(_serverConfig->ServerName, groupName);
			if (!Backends::PspNetwork::AdhocCreateGroup(groupName)) {
				return false;
			}
		} else {
			SetAdhocMode(false);
		}
#	endif

		bool result = NetworkManagerBase::CreateServer(handler, serverPort);

		if (result) {
#	if defined(WITH_WEBSOCKET)
			if (_serverConfig->WsPort != 0) {
				StartWsServer(_serverConfig->WsPort, _serverConfig->WsCertPath, _serverConfig->WsKeyPath);
			}
#	endif
			// An ad hoc server is found by scanning for its group; there is no internet to publish it on and
			// no IP network to broadcast into, so it runs no discovery of its own
			if ((!_serverConfig->IsPrivate || _serverConfig->AllowLocalDiscovery) && !_serverConfig->AdhocMode) {
				_discovery = std::make_unique<ServerDiscovery>(this);
			}
			if (!_serverConfig->WebhookUrl.empty()) {
				_webhook = std::make_shared<WebhookClient>(this);
				_webhook->OnServerStarted();
			}
		}

		return result;
#endif
	}

	bool NetworkManager::CreateLocalServer(INetworkHandler* handler, ServerConfiguration&& serverConfig)
	{
		_peerDesc.emplace(Peer{}, std::make_shared<PeerDescriptor>());
		_serverConfig = std::make_unique<ServerConfiguration>(Death::move(serverConfig));
		_serverConfig->StartUnixTimestamp = DateTime::UtcNow().ToUnixMilliseconds() / 1000;

		// No socket, no server discovery and no content path override (all content is local)
		NetworkManagerBase::CreateLocalSession(handler);
		return true;
	}

	void NetworkManager::Dispose()
	{
		if (_adminClient != nullptr) {
			_adminClient->Detach();
			_adminClient = nullptr;
		}

		_discovery = nullptr;

		if (_webhook != nullptr) {
			_webhook->OnServerStopping();
			// The destructor flushes still pending events and stops the delivery thread
			_webhook = nullptr;
		}

		NetworkManagerBase::Dispose();

#if defined(WITH_THREADS)
		// They finish by themselves, because the server doesn't listen anymore
		for (Thread& thread : _threads) {
			thread.Join();
		}
		_threads.clear();
#endif
	}

	ServerConfiguration& NetworkManager::GetServerConfiguration() const
	{
		return *_serverConfig;
	}

	bool NetworkManager::CheckPacketRate(const Peer& peer, std::size_t size)
	{
		// Far above what any client sends (about 30 updates per second, more only with weapons of level scripts)
		constexpr std::uint32_t MaxPacketsPerSecond = 500;
		constexpr std::uint32_t MaxBytesPerSecond = 512 * 1024;
		// Only an admin whose upload was accepted, the server decides how fast it goes, see LevelPackTasks::Update()
		constexpr std::uint32_t MaxUploadBytesPerSecond = 4 * 1024 * 1024;
		constexpr std::uint32_t MaxFloodedSeconds = 5;

		auto peerDesc = GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr) {
			// Rejected or already disconnected, its last packets can still be on the way
			return false;
		}

		std::uint64_t nowMs = TimeStamp::Now().GetTicks() * 1000 / nCine::clock().GetFrequency();
		peerDesc->LastReceivedMs = std::uint32_t(nowMs);

		// The rest is accessed only by the network thread
		bool isUploading = peerDesc->IsUploading.load(std::memory_order_relaxed);
		std::uint32_t maxBytes = (peerDesc->PacketRateHasUpload ? MaxUploadBytesPerSecond : MaxBytesPerSecond);
		if (nowMs - peerDesc->PacketRateWindowStart >= 1000) {
			bool wasFlooded = (peerDesc->PacketRateCount > MaxPacketsPerSecond || peerDesc->PacketRateBytes > maxBytes);
			peerDesc->FloodedSeconds = (wasFlooded ? peerDesc->FloodedSeconds + 1 : 0);
			peerDesc->PacketRateWindowStart = nowMs;
			peerDesc->PacketRateCount = 0;
			peerDesc->PacketRateBytes = 0;
			peerDesc->PacketRateHasUpload = false;
			if (peerDesc->FloodedSeconds >= MaxFloodedSeconds) {
				LOGW("Peer kicked \"{}\" ({}) [{}]: Too many packets", peerDesc->PlayerName, AddressToString(peer), peer);
				Kick(peer, Reason::ProtocolViolation);
				return false;
			}
		}

		// What was sent before the upload ended still counts as a part of it
		peerDesc->PacketRateHasUpload |= isUploading;
		maxBytes = (peerDesc->PacketRateHasUpload ? MaxUploadBytesPerSecond : MaxBytesPerSecond);
		bool wasAllowed = (peerDesc->PacketRateCount <= MaxPacketsPerSecond && peerDesc->PacketRateBytes <= maxBytes);
		peerDesc->PacketRateCount++;
		peerDesc->PacketRateBytes += (std::uint32_t)std::min<std::size_t>(size, MaxUploadBytesPerSecond + 1);
		bool isAllowed = (peerDesc->PacketRateCount <= MaxPacketsPerSecond && peerDesc->PacketRateBytes <= maxBytes);
		if (wasAllowed && !isAllowed) {
			LOGW("Peer \"{}\" [{}] exceeded the packet rate limit, dropping further packets this second", peerDesc->PlayerName, peer);
		}
		return isAllowed;
	}

	std::uint32_t NetworkManager::GetPeerCount()
	{
		// The map is read under the lock too - this is called from the discovery thread while
		// the network thread inserts/erases peers
		std::unique_lock<Spinlock> l(_lock);

		return CountPlayers();
	}

	std::uint32_t NetworkManager::CountPlayers() const
	{
		// Count remote and local splitscreen peers plus the local host if it has a player, instead
		// of size() - 1, which assumes the local descriptor is always present and would underflow to
		// UINT32_MAX if it ever went missing (the count is reported to the public server list as-is).
		// Remote ones only once they authenticate, otherwise anybody could fill the server with idle connections.
		std::uint32_t count = 0;
		for (auto& [peer, peerDesc] : _peerDesc) {
			// A lost connection its player came back from stays here until it's closed, only its address tells it from a local one
			bool isRemote = (peerDesc->RemotePeer || !peerDesc->RemoteAddress.empty());
			if (isRemote ? peerDesc->IsAuthenticated.load() : (peer.IsValid() || peerDesc->Player != nullptr)) {
				count++;
			}
		}
		return count;
	}

	NetworkManager::PeerList NetworkManager::GetPeers()
	{
		PeerList peers;
		std::unique_lock<Spinlock> l(_lock);
		peers.reserve(_peerDesc.size());
		for (auto& [peer, peerDesc] : _peerDesc) {
			peers.emplace_back(peer, peerDesc);
		}
		return peers;
	}

	std::shared_ptr<PeerDescriptor> NetworkManager::GetPeerDescriptor(LocalPeerT)
	{
		std::unique_lock<Spinlock> l(_lock);
		auto it = _peerDesc.find(Peer{});
		return (it != _peerDesc.end() ? it->second : nullptr);
	}

	std::shared_ptr<PeerDescriptor> NetworkManager::GetPeerDescriptor(LocalPeerT, std::int32_t index)
	{
		Peer key = (index <= 0 ? Peer{} : Peer::Local(index));
		std::unique_lock<Spinlock> l(_lock);
		auto it = _peerDesc.find(key);
		return (it != _peerDesc.end() ? it->second : nullptr);
	}

	std::shared_ptr<PeerDescriptor> NetworkManager::AddLocalPlayer(std::int32_t index)
	{
		Peer key = (index <= 0 ? Peer{} : Peer::Local(index));
		std::unique_lock<Spinlock> l(_lock);
		auto it = _peerDesc.find(key);
		if (it != _peerDesc.end()) {
			return it->second;
		}
		// RemotePeer stays empty so the player is treated as local everywhere
		auto desc = std::make_shared<PeerDescriptor>();
		_peerDesc.emplace(key, desc);
		return desc;
	}

	std::shared_ptr<PeerDescriptor> NetworkManager::GetPeerDescriptor(const Peer& peer)
	{
		if (!peer) {
			return nullptr;
		}

		std::unique_lock<Spinlock> l(_lock);
		auto it = _peerDesc.find(peer);
		return (it != _peerDesc.end() ? it->second : nullptr);
	}

	bool NetworkManager::HasInboundConnections() const
	{
		if DEATH_UNLIKELY(GetState() == NetworkState::Local) {
			// A local session binds no socket, so it can never have inbound connections. The peer map still holds
			// one synthetic descriptor per local splitscreen player (see AddLocalPlayer()), so the size check below
			// would report them as connected clients and make the server broadcast state nobody can receive.
			return false;
		}

		std::unique_lock<Spinlock> l(_lock);
		// Local peer is always present
		return (_peerDesc.size() > 1);
	}

	NetworkManager::RefreshResult NetworkManager::RefreshServerConfiguration()
	{
		auto saved = ReloadConfigurationFiles();
		if (saved == nullptr) {
			return RefreshResult::Failed;
		}
		auto isPlaylistUsed = [this]() {
			return (_serverConfig->PlaylistIndex >= 0 && _serverConfig->PlaylistIndex < std::int32_t(_serverConfig->Playlist.size()));
		};
		bool wasPlaylistUsed = isPlaylistUsed(), isEntryFound = false;
		bool isRoundAffected = ApplySavedConfiguration(Death::move(saved), ReloadScope::Everything, &isEntryFound);
		return (wasPlaylistUsed && isPlaylistUsed() && !isEntryFound ? RefreshResult::RoundRemoved
			: (isRoundAffected ? RefreshResult::RoundChanged : RefreshResult::RoundUnchanged));
	}

	bool NetworkManager::ChangeAccess(Function<void(JsonValue&)>&& change)
	{
		// Nothing is written if it couldn't be used then
		if (_serverConfig->FilePath.empty() || (fs::FileExists(fs::CombinePath(PreferencesCache::GetDirectory(), _serverConfig->FilePath)) && ReloadConfigurationFiles() == nullptr)) {
			return false;
		}
		ServerConfigResult result = ServerConfigStore::Change(_serverConfig->FilePath, [&change](JsonValue& root) {
			NormalizePlayerIds(root);
			change(root);
		});
		if (result != ServerConfigResult::Saved && result != ServerConfigResult::Unchanged) {
			return false;
		}
		auto saved = ReloadConfigurationFiles();
		if (saved == nullptr) {
			return false;
		}
		ApplySavedConfiguration(Death::move(saved), ReloadScope::AccessLists);
		return true;
	}

	ServerConfigResult NetworkManager::ChangeConfiguration(Function<void(JsonValue&)>&& change, bool& isRoundAffected)
	{
		isRoundAffected = false;
		if (_serverConfig->FilePath.empty()) {
			return ServerConfigResult::NotWritable;
		}
		if (fs::FileExists(fs::CombinePath(PreferencesCache::GetDirectory(), _serverConfig->FilePath)) && ReloadConfigurationFiles() == nullptr) {
			return ServerConfigResult::Unreadable;
		}
		ServerConfigResult result = ServerConfigStore::Change(_serverConfig->FilePath, Death::move(change));
		if (result != ServerConfigResult::Saved) {
			return result;
		}
		auto saved = ReloadConfigurationFiles();
		if (saved == nullptr) {
			return ServerConfigResult::Unreadable;
		}
		isRoundAffected = ApplySavedConfiguration(Death::move(saved), ReloadScope::Changes);
		return result;
	}

	std::shared_ptr<SavedConfiguration> NetworkManager::ReloadConfigurationFiles() const
	{
		if (_serverConfig->FilePath.empty()) {
			return nullptr;
		}

		auto saved = std::make_shared<SavedConfiguration>();
		if (!LoadSavedConfiguration(_serverConfig->FilePath, *saved, _serverConfig->AdminGroups) ||
			(saved->Values.IsIncomplete && !_serverConfig->IsIncomplete)) {
			// A typo in any of the files must not cancel all bans
			LOGE("Server configuration cannot be reloaded, the current one stays");
			return nullptr;
		}
		return saved;
	}

	bool NetworkManager::ReplacePlaylist(const ServerConfiguration& previous, ServerConfiguration& serverConfig, const ServerConfiguration& reloaded)
	{
		SmallVector<PlaylistEntry, 0> playlist = Death::move(serverConfig.Playlist);
		std::int32_t index = serverConfig.PlaylistIndex;
		bool isUsed = (index >= 0 && index < std::int32_t(playlist.size()));
		serverConfig.Playlist = reloaded.Playlist;

		bool isSame = (playlist.size() == reloaded.Playlist.size() && previous.Playlist.size() == reloaded.Playlist.size());
		for (std::size_t i = 0; i < reloaded.Playlist.size() && isSame; i++) {
			isSame = (previous.Playlist[i].LevelName == reloaded.Playlist[i].LevelName && previous.Playlist[i].FileIndex == reloaded.Playlist[i].FileIndex);
		}
		if (isSame && reloaded.RandomizePlaylist) {
			// Only the rules could change, the random order goes on
			for (std::size_t i = 0; i < playlist.size(); i++) {
				for (const PlaylistEntry& entry : reloaded.Playlist) {
					if (entry.FileIndex == playlist[i].FileIndex) {
						serverConfig.Playlist[i] = entry;
						break;
					}
				}
			}
			return isUsed;
		}
		if (!isUsed || reloaded.Playlist.empty()) {
			serverConfig.PlaylistIndex = -1;
			return false;
		}

		// The nearest entry with the same level, and with the same game mode if there's any
		const PlaylistEntry& running = playlist[index];
		std::int32_t found = -1;
		std::int64_t foundDistance = INT64_MAX;
		for (std::int32_t i = 0; i < std::int32_t(reloaded.Playlist.size()); i++) {
			const PlaylistEntry& entry = reloaded.Playlist[i];
			if (entry.LevelName != running.LevelName) {
				continue;
			}
			std::int64_t distance = std::abs(std::int64_t(entry.FileIndex) - std::int64_t(running.FileIndex)) + (entry.GameMode != running.GameMode ? INT32_MAX : 0);
			if (distance < foundDistance) {
				foundDistance = distance;
				found = i;
			}
		}

		std::int32_t last = std::int32_t(reloaded.Playlist.size()) - 1;
		if (reloaded.RandomizePlaylist) {
			Random().Shuffle<PlaylistEntry>(serverConfig.Playlist);
			// Without the entry, the last one is considered played, so a new random order follows
			serverConfig.PlaylistIndex = last;
			for (std::size_t i = 0; i < serverConfig.Playlist.size() && found >= 0; i++) {
				if (serverConfig.Playlist[i].FileIndex == reloaded.Playlist[found].FileIndex) {
					std::swap(serverConfig.Playlist[0], serverConfig.Playlist[i]);
					serverConfig.PlaylistIndex = 0;
					break;
				}
			}
		} else {
			// Without the entry, the one that was after it comes next
			serverConfig.PlaylistIndex = (found >= 0 ? found : running.FileIndex == 0 ? last : std::min(std::int32_t(running.FileIndex) - 1, last));
		}
		return (found >= 0);
	}

	bool NetworkManager::ApplySavedConfiguration(std::shared_ptr<SavedConfiguration>&& saved, ReloadScope scope, bool* isEntryFound)
	{
		// Changed aside and swapped in under the lock, because the network and discovery threads read it meanwhile
		ServerConfiguration serverConfig = *_serverConfig;
		const ServerConfiguration& reloaded = saved->Values;
		// Only the files say who has access, so what was removed from them is really gone
		serverConfig.AdminGroups = reloaded.AdminGroups;
		serverConfig.AdminUniquePlayerIDs = reloaded.AdminUniquePlayerIDs;
		serverConfig.WhitelistedUniquePlayerIDs = reloaded.WhitelistedUniquePlayerIDs;
		serverConfig.BannedUniquePlayerIDs = reloaded.BannedUniquePlayerIDs;
		serverConfig.BannedIPAddresses = reloaded.BannedIPAddresses;
		serverConfig.MutedUniquePlayerIDs = reloaded.MutedUniquePlayerIDs;

		bool isRoundAffected = false;
		if (scope != ReloadScope::AccessLists) {
			std::shared_ptr<const SavedConfiguration> previousSaved = serverConfig.Saved;
			const ServerConfiguration& previous = (previousSaved != nullptr ? previousSaved->Values : *_serverConfig);
			// What a local game changed in it doesn't come from the files, and it can't be told apart
			bool usesEverything = (scope == ReloadScope::Everything && GetState() == NetworkState::Listening);
			serverConfig.Announcements = reloaded.Announcements;
			serverConfig.IsIncomplete = reloaded.IsIncomplete;

			for (const ServerOption& option : ServerOption::GetAll()) {
				if (!option.IsRound() && !option.HasFlag(ServerOptionFlags::Restart) && (usesEverything || !option.IsEqual(previous, reloaded))) {
					option.Copy(reloaded, serverConfig);
				}
			}
			if (serverConfig.WelcomeMessage == reloaded.WelcomeMessage) {
				serverConfig.WelcomeMessageFormat = reloaded.WelcomeMessageFormat;
			}

			bool wasPlaylistUsed = (serverConfig.PlaylistIndex >= 0 && serverConfig.PlaylistIndex < std::int32_t(serverConfig.Playlist.size()));
			RoundOptions previousRound = (wasPlaylistUsed ? serverConfig.Playlist[serverConfig.PlaylistIndex] : static_cast<const RoundOptions&>(previous));
			bool isPlaylistUsed = ReplacePlaylist(previous, serverConfig, reloaded);
			if (isEntryFound != nullptr) {
				*isEntryFound = isPlaylistUsed;
			}
			const RoundOptions& reloadedRound = (isPlaylistUsed ? serverConfig.Playlist[serverConfig.PlaylistIndex] : wasPlaylistUsed ? previousRound : static_cast<const RoundOptions&>(reloaded));

			// Rules of the running round don't change under the hands of the players, only when they were asked for
			auto nextRound = std::make_unique<RoundOptions>(_nextRoundOptions != nullptr ? *_nextRoundOptions : static_cast<const RoundOptions&>(serverConfig));
			for (const ServerOption& option : ServerOption::GetAll()) {
				if (!option.IsRound()) {
					continue;
				}
				// The game mode can be chosen in the menu, so the one in the file isn't the one that is wanted
				if (!option.IsEqual(previousRound, reloadedRound) || (usesEverything && !wasPlaylistUsed && option.Type != ServerOptionType::GameMode)) {
					option.Copy(reloadedRound, *nextRound);
				}
				isRoundAffected |= !option.IsEqual(*nextRound, serverConfig);
			}
			if (scope == ReloadScope::Everything) {
				static_cast<RoundOptions&>(serverConfig) = *nextRound;
				nextRound = nullptr;
			}
			_nextRoundOptions = (isRoundAffected ? Death::move(nextRound) : nullptr);
			serverConfig.Saved = Death::move(saved);
		}

		{
			std::unique_lock<Spinlock> l(_lock);
			std::swap(*_serverConfig, serverConfig);
		}

		// Apply webhook-related changes
		if (_webhook != nullptr) {
			// It stays also without an address, because releasing it waits until what it's sending right now is sent
			_webhook->UpdateConfiguration();
		} else if (!_serverConfig->WebhookUrl.empty() && GetState() == NetworkState::Listening) {
			auto webhook = std::make_shared<WebhookClient>(this);
			std::unique_lock<Spinlock> l(_lock);
			_webhook = Death::move(webhook);
		}

		KickBannedPeers();
		if (_administration != nullptr) {
			_administration->UpdateRights();
			_administration->UpdateAnnouncements();
		}
		return isRoundAffected;
	}

	void NetworkManager::SetNextRoundOptions(const RoundOptions& round)
	{
		_nextRoundOptions = std::make_unique<RoundOptions>(round);
	}

	bool NetworkManager::ApplyNextRoundOptions()
	{
		if (_nextRoundOptions == nullptr) {
			return false;
		}
		static_cast<RoundOptions&>(*_serverConfig) = *_nextRoundOptions;
		_nextRoundOptions = nullptr;
		return true;
	}

	void NetworkManager::DiscardNextRoundOptions()
	{
		_nextRoundOptions = nullptr;
	}

	const RoundOptions* NetworkManager::GetNextRoundOptions() const
	{
		return _nextRoundOptions.get();
	}

	ServerAdministration* NetworkManager::GetAdministration() const
	{
		return _administration.get();
	}

	std::shared_ptr<AdminClient> NetworkManager::GetAdminClient()
	{
		if (_adminClient == nullptr) {
			_adminClient = std::make_shared<AdminClient>(*this);
		}
		return _adminClient;
	}

	void NetworkManager::KickBannedPeers()
	{
		// Check if any newly banned player should be kicked. The peers are collected under the lock, but kicked
		// after releasing it - Kick() takes the base class lock, and holding this lock across it would invert
		// the lock order against the send paths
		SmallVector<Peer, 8> peersToKick;
		DateTime now = DateTime::UtcNow();
		{
			std::unique_lock<Spinlock> l(_lock);
			for (auto& pair : _peerDesc) {
				if (pair.second->RemotePeer) {
					StringView address = pair.second->RemoteAddress;
					if (ServerAdministration::FindAddressBan(*_serverConfig, address, now) != nullptr) {
						LOGW("Peer kicked \"{}\" [{}] ({}): Banned by IP address", pair.second->PlayerName, pair.second->RemotePeer, address);
						peersToKick.push_back(pair.second->RemotePeer);
						continue;
					}

					auto uniquePlayerId = UuidToString(pair.second->UniquePlayerID);
					if (ServerAdministration::FindPlayerBan(*_serverConfig, uniquePlayerId, now) != nullptr) {
						LOGW("Peer kicked \"{}\" [{}] ({}): Banned by unique player ID", pair.second->PlayerName, pair.second->RemotePeer, address);
						peersToKick.push_back(pair.second->RemotePeer);
						continue;
					}
				}
			}
		}
		for (const Peer& peer : peersToKick) {
			Kick(peer, Reason::Banned);
		}
	}

	void NetworkManager::SetStatusProvider(std::weak_ptr<IServerStatusProvider> statusProvider)
	{
		if (_discovery != nullptr) {
			_discovery->SetStatusProvider(Death::move(statusProvider));
		}
	}

	std::shared_ptr<WebhookClient> NetworkManager::GetWebhook() const
	{
		std::unique_lock<Spinlock> l(_lock);
		return _webhook;
	}

	void NetworkManager::SetServerName(StringView value)
	{
		String serverName = value;
		String welcomeMessage = FillWelcomeMessage(_serverConfig->WelcomeMessageFormat, serverName);
		{
			std::unique_lock<Spinlock> l(_lock);
			_serverConfig->ServerName = Death::move(serverName);
			if (!welcomeMessage.empty()) {
				_serverConfig->WelcomeMessage = Death::move(welcomeMessage);
			}
		}
		if (_webhook != nullptr) {
			_webhook->UpdateConfiguration();
		}
	}

	void NetworkManager::SetWelcomeMessage(StringView value)
	{
		String welcomeMessage = value;
		std::unique_lock<Spinlock> l(_lock);
		if (_serverConfig->WelcomeMessage != welcomeMessage) {
			_serverConfig->WelcomeMessage = Death::move(welcomeMessage);
			_serverConfig->WelcomeMessageFormat = {};
		}
	}

	String NetworkManager::FillWelcomeMessage(StringView value, StringView serverName)
	{
		auto playerName = PreferencesCache::GetEffectivePlayerName();
		if (playerName.empty()) {
			playerName = "Unknown"_s;
		}
		return StringUtils::replaceAll(StringUtils::replaceAll(value, "{PlayerName}"_s, playerName), "{ServerName}"_s, serverName);
	}

	PublicServerInfo NetworkManager::GetPublicServerInfo() const
	{
		PublicServerInfo info{};
		std::unique_lock<Spinlock> l(_lock);
		info.Name = _serverConfig->ServerName;
		info.AddressOverrides = _serverConfig->ServerAddressOverrides;
		info.UniqueServerID = _serverConfig->UniqueServerID;
		info.StartUnixTimestamp = _serverConfig->StartUnixTimestamp;
		info.MaxPlayerCount = _serverConfig->MaxPlayerCount;
		if (!_serverConfig->ServerPassword.empty()) {
			info.Flags |= 0x01;	// Password-protected
		}
		if (!_serverConfig->WhitelistedUniquePlayerIDs.empty()) {
			info.Flags |= 0x02;	// Whitelisted
		}
		if (_serverConfig->ReforgedGameplay) {
			info.Flags |= 0x04;	// Reforged gameplay
		}
		info.GameMode = _serverConfig->GameMode;
#if defined(WITH_WEBSOCKET)
		info.WsPort = _serverConfig->WsPort;
		info.WsSecure = !_serverConfig->WsCertPath.empty();
#endif
		return info;
	}

	ServerConfiguration NetworkManager::CreateDefaultServerConfiguration()
	{
		return LoadServerConfigurationFromFile("Jazz2.Server.config"_s);
	}

	ServerConfiguration NetworkManager::LoadServerConfigurationFromFile(StringView path)
	{
		auto saved = std::make_shared<SavedConfiguration>();
		LoadSavedConfiguration(path, *saved, {});

		ServerConfiguration serverConfig = saved->Values;
		serverConfig.Saved = Death::move(saved);
		return serverConfig;
	}

	bool NetworkManager::LoadSavedConfiguration(StringView path, SavedConfiguration& saved, ArrayView<const AdminGroup> knownGroups)
	{
		ServerConfiguration& serverConfig = saved.Values;
		ServerOption::SetDefaults(serverConfig, PreferencesCache::EnableReforgedGameplay);
		serverConfig.FilePath = path;

		bool result = ServerConfigStore::Load(path, saved.Files, serverConfig.IsIncomplete);
		for (const ConfigurationFile& file : saved.Files) {
			LOGI("Loaded configuration from \"{}\"{}", file.Path, &file == &saved.Files.back() ? "" : " because of $include directive");
			const JsonValue& content = file.Content;
			ServerOption::ReadAll(content, serverConfig);
			ReadAdminGroups(content["AdminGroups"_s], serverConfig.AdminGroups);
			ReadListedAdmins(content["AdminUniquePlayerIDs"_s], serverConfig.AdminUniquePlayerIDs);
			ReadAccessList(content["WhitelistedUniquePlayerIDs"_s], serverConfig.WhitelistedUniquePlayerIDs);
			ReadAccessList(content["BannedUniquePlayerIDs"_s], serverConfig.BannedUniquePlayerIDs);
			ReadBannedAddresses(content["BannedIPAddresses"_s], serverConfig.BannedIPAddresses);
			ReadAccessList(content["MutedUniquePlayerIDs"_s], serverConfig.MutedUniquePlayerIDs);
			ReadAnnouncements(content["Announcements"_s], serverConfig.Announcements);
		}
		// Only then, so it inherits the options of the root file also if it comes from an included one
		for (const ConfigurationFile& file : saved.Files) {
			ServerOption::ReadPlaylist(file.Content, serverConfig);
		}

		KeepAdminGroupKeys(knownGroups, serverConfig.AdminGroups);
		VerifyServerConfiguration(serverConfig);
		return result;
	}

	void NetworkManager::ApplyPlaylistEntry(ServerConfiguration& serverConfig, const PlaylistEntry& playlistEntry)
	{
		static_cast<RoundOptions&>(serverConfig) = playlistEntry;
	}

	String NetworkManager::OnOverrideContentPath(StringView path)
	{
		if DEATH_UNLIKELY(!Formats::LevelFile::IsSafeTileSetPath(path)) {
			return {};
		}

		String fullPath = fs::FindPathCaseInsensitive(GetDownloadedAssetPath(_serverConfig->UniqueServerID, path));
		if (!fs::IsReadableFile(fullPath)) {
			return {};
		}

		LOGI("Overriding path \"{}\" to \"{}\"", path, fullPath);
		return fullPath;
	}

	void NetworkManager::VerifyServerConfiguration(ServerConfiguration& serverConfig)
	{
		// Set default values
		if (serverConfig.ServerName.empty()) {
			serverConfig.ServerName = ServerOption::DefaultServerName;
		}
		if (serverConfig.WelcomeMessage.empty()) {
			serverConfig.WelcomeMessage = ServerOption::DefaultWelcomeMessage;
		}
		if (serverConfig.ServerPort == 0) {
			serverConfig.ServerPort = DefaultPort;
		}
		if (serverConfig.MaxPlayerCount == 0) {
			serverConfig.MaxPlayerCount = MaxPeerCount;
		}
		if (serverConfig.TeamCount < 2) {
			serverConfig.TeamCount = 2;
		} else if (serverConfig.TeamCount > MaxTeamCount) {
			serverConfig.TeamCount = MaxTeamCount;
		}
		if (serverConfig.MaxTeamSizeDiff < 1) {
			serverConfig.MaxTeamSizeDiff = 1;
		}

		// Replace variables in parameters
		auto playerName = PreferencesCache::GetEffectivePlayerName();
		if (playerName.empty()) {
			playerName = "Unknown"_s;
		}

		serverConfig.ServerName = StringUtils::replaceAll(serverConfig.ServerName, "{PlayerName}"_s, playerName);
		//serverConfig.ServerName = StringUtils::replaceAll(serverConfig.ServerName, "\\f"_s, "\f"_s);

		// Kept, so the message has the right name also if the server is renamed later
		serverConfig.WelcomeMessageFormat = serverConfig.WelcomeMessage;
		serverConfig.WelcomeMessage = FillWelcomeMessage(serverConfig.WelcomeMessage, serverConfig.ServerName);
		//serverConfig.WelcomeMessage = StringUtils::replaceAll(serverConfig.WelcomeMessage, "\\f"_s, "\f"_s);

		for (AdminGroup& group : serverConfig.AdminGroups) {
			if (!group.Password.empty() && !group.HasKey && IdentityKey::IsSeedValid(PreferencesCache::ServerIdentitySeed)) {
				IdentitySeed seed;
				if (IdentityKey::CreateSeedFromPassword(group.Password, IdentityKey(PreferencesCache::ServerIdentitySeed).GetPublicKey(), seed)) {
					group.Key = IdentityKey(seed).GetPublicKey();
					group.HasKey = true;
				}
			}
		}
		for (const auto& [adminId, adminRights] : serverConfig.AdminUniquePlayerIDs) {
			AdminRights rights;
			StringView value = StringView(adminRights).trimmed();
			if (!value.empty() && ServerAdministration::FindGroup(serverConfig, value) == nullptr && !TryParseAdminRights(value, rights)) {
				LOGW("Admin \"{}\" has unknown rights or group \"{}\"", adminId, value);
			}
		}

#if defined(DEATH_DEBUG)
		String uniquePlayerId = NetworkManager::UuidToString(PreferencesCache::UniquePlayerID);
		serverConfig.AdminUniquePlayerIDs.emplace(uniquePlayerId, "*"_s);
#endif
	}

	StringView NetworkManager::GameModeToString(MpGameMode mode)
	{
		switch (mode) {
			case MpGameMode::Battle: return "Battle"_s;
			case MpGameMode::TeamBattle: return "Team Battle"_s;
			case MpGameMode::Race: return "Race"_s;
			case MpGameMode::TeamRace: return "Team Race"_s;
			case MpGameMode::TreasureHunt: return "Treasure Hunt"_s;
			case MpGameMode::TeamTreasureHunt: return "Team Treasure Hunt"_s;
			case MpGameMode::CaptureTheFlag: return "Capture The Flag"_s;
			case MpGameMode::Cooperation: return "Cooperation"_s;
			case MpGameMode::RoastTag: return "Roast Tag"_s;
			case MpGameMode::LastRabbitStanding: return "Last Rabbit Standing"_s;
			case MpGameMode::ExtendedLastRabbitStanding: return "Extended Last Rabbit Standing"_s;
			case MpGameMode::Pestilence: return "Pestilence"_s;
			case MpGameMode::TeamLastRabbitStanding: return "Team Last Rabbit Standing"_s;
			case MpGameMode::Jailbreak: return "Jailbreak"_s;
			case MpGameMode::DeathCaptureTheFlag: return "Death Capture The Flag"_s;
			case MpGameMode::FlagRun: return "Flag Run"_s;
			case MpGameMode::Domination: return "Domination"_s;
			case MpGameMode::HeadHunters: return "Head Hunters"_s;
			default: return "Unknown"_s;
		}
	}

	MpGameMode NetworkManager::StringToGameMode(StringView value)
	{
		return ServerOption::NameToGameMode(value);
	}

	String NetworkManager::SanitizeText(StringView text)
	{
		String stripped = UI::Font::StripFormatting(text);
		String result{NoInit, stripped.size()};
		std::size_t length = 0;
		for (std::size_t i = 0; i < stripped.size(); ) {
			auto [character, next] = Utf8::NextChar(stripped, i);
			if (character == U'\n' || character == U'\r' || character == U'\t') {
				result[length++] = ' ';
			} else if (character >= U' ' && character < U'\x00110000' && (character < U'\x0000007f' || character > U'\x0000009f')) {
				std::memcpy(&result[length], &stripped[i], next - i);
				length += next - i;
			}
			i = next;
		}
		return result.prefix(length).trimmed();
	}

	String NetworkManager::UuidToString(StaticArrayView<Uuid::Size, Uuid::Type> uuid)
	{
		String uuidStr{NoInit, 39};
		DEATH_UNUSED std::size_t uuidStrLength = formatInto(MutableStringView(uuidStr), "{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}",
			uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7], uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);
		DEATH_DEBUG_ASSERT(uuidStr.size() == uuidStrLength);
		return uuidStr;
	}

	String NetworkManager::GetServerDirectoryName(StaticArrayView<Uuid::Size, Uuid::Type> serverId)
	{
		char uuidStr[33];
		std::size_t uuidStrLength = formatInto(uuidStr, "{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}{:.2x}",
			serverId[0], serverId[1], serverId[2], serverId[3], serverId[4], serverId[5], serverId[6], serverId[7], serverId[8], serverId[9], serverId[10], serverId[11], serverId[12], serverId[13], serverId[14], serverId[15]);
		return String(uuidStr, uuidStrLength);
	}

	String NetworkManager::GetDownloadedAssetPath(StaticArrayView<Uuid::Size, Uuid::Type> serverId, StringView path)
	{
		String nativePath = fs::ToNativeSeparators(path);
#if defined(DEATH_TARGET_DOS)
		// MS-DOS cuts every name to 8.3, so names that differ only further on would be the same file
		String shortPath;
		StringView remaining = nativePath;
		while (!remaining.empty()) {
			auto parts = remaining.partition(fs::PathSeparator[0]);
			StringView component = parts[0];
			StringView dot = component.findLast('.');
			StringView name = (dot != nullptr ? component.prefix(dot.begin()) : component);
			StringView extension = (dot != nullptr ? component.suffix(dot.end()) : StringView());
			bool fits = (!name.empty() && name.size() <= 8 && extension.size() <= 3 && !name.contains('.'));
			for (char c : component) {
				if (c == ' ' || c == '+' || c == ',' || c == ';' || c == '=' || c == '[' || c == ']') {
					fits = false;
					break;
				}
			}
			String shortComponent;
			if (fits) {
				shortComponent = component;
			} else {
				std::uint32_t hash = 2166136261u;
				for (char c : component) {
					hash = (hash ^ std::uint8_t(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c)) * 16777619u;
				}
				char hashStr[9];
				formatInto(hashStr, "{:.8x}", hash);
				shortComponent = (extension.empty() ? String(hashStr, 8) : String(StringView(hashStr, 8) + "."_s + extension));
			}
			shortPath = (shortPath.empty() ? shortComponent : fs::CombinePath(shortPath, shortComponent));
			remaining = parts[2];
		}
		nativePath = Death::move(shortPath);
#endif
		return fs::CombinePath({ ContentResolver::Get().GetCachePath(), "Downloads"_s, GetServerDirectoryName(serverId), nativePath });
	}

	ConnectionResult NetworkManager::AcceptServerPeer(const Peer& peer, std::uint32_t clientData)
	{
		if ((clientData & 0xFFF00000) != 0xDEA00000 || (clientData & 0x000FFFFF) > TransportProtocolVersion) {
			// Connected client is newer than server, reject it
			LOGI("Peer kicked ({}) [{}]: Incompatible protocol version", AddressToString(peer), peer);
			return Reason::IncompatibleVersion;
		}

		const auto& serverConfig = GetServerConfiguration();
		std::uint32_t peerCount = GetPeerCount();
		if (peerCount >= serverConfig.MaxPlayerCount && !HasLostConnection()) {
			// It could be a player back from a lost connection otherwise, HandleAuth() decides once it knows who it is.
			// The connecting peer is not counted yet, so reject already when the count reaches the limit
			LOGI("Peer kicked ({}) [{}]: Server is full ({}/{} players)", AddressToString(peer),
				peer, peerCount, serverConfig.MaxPlayerCount);
			return Reason::ServerIsFull;
		}

		return true;
	}

	bool NetworkManager::HandleServerPacket(const Peer& peer, std::uint8_t& packetType, ArrayView<const std::uint8_t>& data, Array<std::uint8_t>& buffer)
	{
		if DEATH_UNLIKELY(!CheckPacketRate(peer, data.size())) {
			return true;
		}

		if (packetType == (std::uint8_t)ClientPacketType::Secure || IsSecurePacket(false, packetType)) {
			auto peerDesc = GetPeerDescriptor(peer);
			if DEATH_UNLIKELY(peerDesc == nullptr || !DecryptPacket(false, peerDesc->Channel.get(), packetType, data, buffer)) {
				LOGW("Peer kicked ({}) [{}]: Invalid encrypted packet", AddressToString(peer), peer);
				Kick(peer, Reason::ProtocolViolation);
				return true;
			}
		}

		switch ((ClientPacketType)packetType) {
			case ClientPacketType::Ping: {
				SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::Pong, {});
				return true;
			}
			case ClientPacketType::Hello: {
				HandleHello(peer, data);
				return true;
			}
			case ClientPacketType::Auth: {
				// The level handler is given the authentication too
				return !HandleAuth(peer, data);
			}
			default: {
				return false;
			}
		}
	}

	void NetworkManager::HandleHello(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		constexpr std::uint64_t minVersion = parseVersion(NCINE_PROTOCOL_VERSION_MIN_s);
		constexpr std::uint64_t maxVersion = parseVersion(NCINE_PROTOCOL_VERSION_MAX_s);

		auto peerDesc = GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->Channel != nullptr) {
			// Only the first one counts
			LOGD("[MP] ClientPacketType::Hello [{}] - Unexpected packet", peer);
			return;
		}

		// The version is compared in full, patch included. `NCINE_PROTOCOL_VERSION` is a hand-maintained literal that moves
		// only when the wire format does, so any version outside the range the server was built to talk to is incompatible.
		MemoryStream response(192);
		auto channel = std::make_shared<SecureChannel>(SecureChannelRole::Server);
		Reason result = ConnectionHandshake::ProcessHello(data, response, *channel, *_serverKey, GetServerPort(), minVersion, maxVersion);
		if (result != Reason::Unknown) {
			LOGI("Peer kicked ({}) [{}]: {}", AddressToString(peer), peer, ReasonToString(result));
			Kick(peer, result);
			return;
		}

		peerDesc->Channel = Death::move(channel);
		SendTo(peer, NetworkChannel::Main, (std::uint8_t)ServerPacketType::HelloResponse, response);
	}

	bool NetworkManager::HandleAuth(const Peer& peer, ArrayView<const std::uint8_t> data)
	{
		auto peerDesc = GetPeerDescriptor(peer);
		if DEATH_UNLIKELY(peerDesc == nullptr || peerDesc->IsAuthenticated) {
			// Only the first one counts, another one would start joining over and spawn a second player
			LOGD("[MP] ClientPacketType::Auth [{}] - Unexpected packet", peer);
			return false;
		}

		if DEATH_UNLIKELY(!CheckLoginAllowed(peerDesc->RemoteAddress)) {
			LOGW("Peer kicked ({}) [{}]: Too many failed logins from the same address", AddressToString(peer), peer);
			Kick(peer, Reason::ServerNotReady);
			return false;
		}

		AuthRequest request;
		Reason requestResult = (peerDesc->Channel != nullptr ? ConnectionHandshake::ProcessAuth(data, request, *peerDesc->Channel) : Reason::ProtocolViolation);
		String playerName = (requestResult == Reason::Unknown ? SanitizeText(request.PlayerName) : String());
		if (requestResult == Reason::Unknown && playerName.empty()) {
			requestResult = Reason::InvalidPlayerName;
		}
		if (requestResult != Reason::Unknown) {
			LOGI("Peer kicked ({}) [{}]: {}", AddressToString(peer), peer, ReasonToString(requestResult));
			ReportFailedLogin(peerDesc->RemoteAddress);
			Kick(peer, requestResult);
			return false;
		}

		// The ID can't be somebody else's, the client proved that it owns the key the ID is derived from
		Uuid uuid = IdentityKey::GetId(request.PlayerKey);
		String uniquePlayerId = UuidToString(uuid);
		LOGD("[MP] ClientPacketType::Auth [{}] - uuid: \"{}\"", peer, uniquePlayerId);

		// The place of the lost connection is going to be free
		bool isReturning = (FindLostConnection(peer, uuid) != nullptr);

		Reason rejectReason = Reason::Unknown;
		AdminRights rights = AdminRights::None;
		bool isAdminKeyValid = true;
		bool canBeAdmin = false;
		{
			// The configuration belongs to the main thread, which changes it only under this lock
			std::unique_lock<Spinlock> l(_lock);
			if (ServerAdministration::FindPlayerBan(*_serverConfig, uniquePlayerId, DateTime::UtcNow()) != nullptr) {
				rejectReason = Reason::Banned;
			} else if (!_serverConfig->WhitelistedUniquePlayerIDs.empty() && !_serverConfig->WhitelistedUniquePlayerIDs.contains(uniquePlayerId) &&
				// Nobody can lock admins out by the whitelist, also if they don't want to be admins right now
				ServerAdministration::ResolveRights(*_serverConfig, uniquePlayerId, request.HasAdminKey ? &request.AdminKey : nullptr) == AdminRights::None) {
				rejectReason = Reason::NotInWhitelist;
			} else if (!_serverConfig->ServerPassword.empty() && request.ServerPassword != _serverConfig->ServerPassword) {
				rejectReason = Reason::InvalidPassword;
			} else if (_serverConfig->RequiresDiscordAuth && request.UserId == 0) {
				// TODO: Check playerUserId for whitelist (Reason::NotInWhitelist)
				rejectReason = Reason::Requires3rdPartyAuthProvider;
			} else if (CountPlayers() >= std::uint64_t(_serverConfig->MaxPlayerCount) + (isReturning ? 1 : 0)) {
				// The last free place could be taken since this peer connected
				rejectReason = Reason::ServerIsFull;
			}
			canBeAdmin = ((ServerAdministration::ResolveRights(*_serverConfig, uniquePlayerId, request.HasAdminKey ? &request.AdminKey : nullptr) & ~AdminRights::ReadOnly) != AdminRights::None);
			isAdminKeyValid = (!request.HasAdminKey || ServerAdministration::FindGroupByKey(*_serverConfig, request.AdminKey) != nullptr);
			rights = ServerAdministration::ResolveRights(*_serverConfig, request.RefusesAdmin ? StringView() : StringView(uniquePlayerId),
				request.HasAdminKey ? &request.AdminKey : nullptr);
		}
		if (rejectReason != Reason::Unknown) {
			if (rejectReason == Reason::InvalidPassword) {
				ReportFailedLogin(peerDesc->RemoteAddress);
			}
			LOGI("Peer kicked \"{}\" ({}) [{}]: {}", playerName, AddressToString(peer), peer, ReasonToString(rejectReason));
			Kick(peer, rejectReason);
			return false;
		}
		if (!RestoreSuspicion(*peerDesc, uniquePlayerId, canBeAdmin)) {
			LOGI("Peer kicked \"{}\" ({}) [{}]: Temporarily banned for cheating", playerName, AddressToString(peer), peer);
			Kick(peer, Reason::Banned);
			return false;
		}
		if (!isAdminKeyValid) {
			LOGW("Peer \"{}\" ({}) [{}] tried to log in as an admin with a wrong password", playerName, AddressToString(peer), peer);
			ReportFailedLogin(peerDesc->RemoteAddress);
		}

		peerDesc->UniquePlayerID = Death::move(uuid);
		// Checked again by the main thread when the player joins, see ServerAdministration::OnPeerJoined()
		peerDesc->Rights = rights;
		peerDesc->RefusesAdmin = request.RefusesAdmin;
		peerDesc->HasAdminKey = request.HasAdminKey;
		peerDesc->AdminKey = request.AdminKey;
		peerDesc->PlayerName = Death::move(playerName);
		peerDesc->FurColor = request.FurColor;

		RestoreProgression(peer, *peerDesc);

		LOGI("Peer authenticated as \"{}\" ({}){} [{}]", peerDesc->PlayerName, AddressToString(peer),
			peerDesc->IsAdmin() ? " [Admin]" : "", peer);

		// The main thread doesn't touch the peer until now
		peerDesc->IsAuthenticated = true;
		return true;
	}

	bool NetworkManager::CheckLoginAllowed(StringView address)
	{
		std::uint64_t nowMs = TimeStamp::Now().GetTicks() * 1000 / nCine::clock().GetFrequency();
		std::unique_lock<Spinlock> l(_lock);
		return _connectionLimiter.IsLoginAllowed(address, nowMs);
	}

	void NetworkManager::ReportFailedLogin(StringView address)
	{
		std::uint64_t nowMs = TimeStamp::Now().GetTicks() * 1000 / nCine::clock().GetFrequency();
		std::unique_lock<Spinlock> l(_lock);
		_connectionLimiter.AddFailedLogin(address, nowMs);
	}

	bool NetworkManager::IsSecurePacket(bool fromServer, std::uint8_t packetType)
	{
		if (fromServer) {
			switch ((ServerPacketType)packetType) {
				case ServerPacketType::AdminResponse:
				case ServerPacketType::ChatMessage:
				case ServerPacketType::ServerMessage:
					return true;
				default:
					return false;
			}
		} else {
			switch ((ClientPacketType)packetType) {
				case ClientPacketType::AdminRequest:
				case ClientPacketType::Auth:
				case ClientPacketType::ChatMessage:
					return true;
				default:
					return false;
			}
		}
	}

	bool NetworkManager::SendSecure(const Peer& peer, const std::shared_ptr<SecureChannel>& channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		if DEATH_UNLIKELY(channel == nullptr) {
			// The peer is gone or the handshake isn't finished, it's never sent as it is
			return false;
		}

		constexpr std::uint8_t clientSecure = (std::uint8_t)ClientPacketType::Secure;
		constexpr std::uint8_t serverSecure = (std::uint8_t)ServerPacketType::Secure;

		Array<std::uint8_t> sealed;
		std::unique_lock<Spinlock> l(_secureLock);
		if DEATH_UNLIKELY(!channel->Seal(packetType, data, sealed)) {
			return false;
		}
		if (GetState() == NetworkState::Listening) {
			NetworkManagerBase::SendTo(peer, NetworkChannel::Main, serverSecure, sealed);
		} else {
			// The server is the only peer of a client
			NetworkManagerBase::SendTo(AllPeers, NetworkChannel::Main, clientSecure, sealed);
		}
		return true;
	}

	void NetworkManager::SendTo(const Peer& peer, NetworkChannel channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		bool isServer = (GetState() == NetworkState::Listening);
		if (!IsSecurePacket(isServer, packetType)) {
			NetworkManagerBase::SendTo(peer, channel, packetType, data);
			return;
		}

		if (isServer) {
			if (auto peerDesc = GetPeerDescriptor(peer)) {
				SendSecure(peer, peerDesc->Channel, packetType, data);
			}
		} else {
			SendSecure(peer, _serverChannel, packetType, data);
		}
	}

	void NetworkManager::SendTo(Function<bool(const Peer&)>&& predicate, NetworkChannel channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		if (!IsSecurePacket(GetState() == NetworkState::Listening, packetType)) {
			NetworkManagerBase::SendTo(Death::move(predicate), channel, packetType, data);
			return;
		}

		// Every peer has keys of its own
		for (auto& [peer, peerDesc] : GetPeers()) {
			if (peerDesc->RemotePeer && peerDesc->IsAuthenticated && predicate(peer)) {
				SendSecure(peer, peerDesc->Channel, packetType, data);
			}
		}
	}

	void NetworkManager::SendTo(AllPeersT, NetworkChannel channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		bool isServer = (GetState() == NetworkState::Listening);
		if (!IsSecurePacket(isServer, packetType)) {
			NetworkManagerBase::SendTo(AllPeers, channel, packetType, data);
		} else if (isServer) {
			SendTo([](const Peer&) { return true; }, channel, packetType, data);
		} else {
			SendSecure({}, _serverChannel, packetType, data);
		}
	}

	void NetworkManager::SendPrivate(const Peer& peer, const PeerDescriptor& peerDesc, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		if (GetPeerDescriptor(peer).get() == &peerDesc) {
			SendSecure(peer, peerDesc.Channel, packetType, data);
		}
	}

#if defined(WITH_THREADS)
	void NetworkManager::AddThread(Thread&& thread)
	{
		for (std::size_t i = _threads.size(); i > 0; i--) {
			if (!_threads[i - 1].IsRunning()) {
				_threads.eraseUnordered(i - 1);
			}
		}
		_threads.push_back(Death::move(thread));
	}
#endif

	bool NetworkManager::DecryptPacket(bool fromServer, SecureChannel* channel, std::uint8_t& packetType, ArrayView<const std::uint8_t>& data, Array<std::uint8_t>& buffer)
	{
		std::uint8_t secureType = (fromServer ? (std::uint8_t)ServerPacketType::Secure : (std::uint8_t)ClientPacketType::Secure);
		if (packetType != secureType) {
			return !IsSecurePacket(fromServer, packetType);
		}

		std::uint8_t innerType;
		if (channel == nullptr || !channel->Open(data, innerType, buffer) || !IsSecurePacket(fromServer, innerType)) {
			return false;
		}
		packetType = innerType;
		data = buffer;
		return true;
	}

	void NetworkManager::SetExpectedServerId(const Uuid& serverId)
	{
		_expectedServerId = serverId;
		_hasExpectedServerId = true;
	}

	bool NetworkManager::SendHello(const Peer& peer)
	{
		constexpr std::uint64_t currentVersion = parseVersion(NCINE_PROTOCOL_VERSION_s);

		MemoryStream hello(64);
		auto channel = std::make_shared<SecureChannel>(SecureChannelRole::Client);
		if (!IdentityKey::IsSeedValid(PreferencesCache::PlayerIdentitySeed) || !ConnectionHandshake::WriteHello(hello, *channel, currentVersion)) {
			LOGE("Cannot connect to the server without an identity of the player");
			return false;
		}

		_serverChannel = Death::move(channel);
		_hello = Array<std::uint8_t>{NoInit, std::size_t(hello.GetSize())};
		std::memcpy(_hello.data(), hello.GetBuffer(), _hello.size());
		SendTo(peer, NetworkChannel::Main, (std::uint8_t)ClientPacketType::Hello, hello);
		return true;
	}

	Reason NetworkManager::HandleHelloResponse(const Peer& peer, ArrayView<const std::uint8_t> data, const AuthRequest& request)
	{
		constexpr std::uint64_t currentVersion = parseVersion(NCINE_PROTOCOL_VERSION_s);

		if DEATH_UNLIKELY(_serverChannel == nullptr || _serverChannel->IsReady()) {
			return Reason::ProtocolViolation;
		}

		IdentityPublicKey serverKey;
		std::uint16_t serverPort;
		Reason result = ConnectionHandshake::ProcessHelloResponse(data, _hello, *_serverChannel, currentVersion, serverKey, serverPort);
		if (result != Reason::Unknown) {
			LOGW("Leaving the server: {}", ReasonToString(result));
			return result;
		}

		Uuid serverId = ConnectionHandshake::GetServerId(serverKey, serverPort);
		if (_hasExpectedServerId && std::memcmp(serverId.data(), _expectedServerId.data(), serverId.size()) != 0) {
			LOGW("Leaving the server: Its ID is \"{}\" instead of \"{}\"", UuidToString(serverId), UuidToString(_expectedServerId));
			return Reason::ServerIdentityMismatch;
		}
		if (!_hasExpectedServerId && KnownServers::CheckIdentity(_endpoint, serverId) == ServerIdentityState::Changed) {
			// A server that was installed again has another identity too, but only the player can tell, nothing is sent to it until then
			LOGW("Leaving the server: Another one was at \"{}\" the last time, its ID is \"{}\" now", _endpoint, UuidToString(serverId));
			std::unique_lock<Spinlock> l(_lock);
			_unconfirmedServerId = serverId;
			_hasUnconfirmedServer = true;
			return Reason::ServerIdentityMismatch;
		}
		_serverConfig->UniqueServerID = serverId;
		_serverPublicKey = serverKey;

		// Whether the player wants to be an admin there is remembered from the last time
		AuthRequest authRequest = request;
		authRequest.RefusesAdmin = KnownServers::IsAdminRefused(serverId);
		std::unique_ptr<IdentityKey> adminKey;
		IdentitySeed adminSeed;
		if (KnownServers::TryGetAdminKey(serverId, adminSeed)) {
			adminKey = std::make_unique<IdentityKey>(adminSeed);
		}

		MemoryStream packet(512);
		IdentityKey playerKey(PreferencesCache::PlayerIdentitySeed);
		ConnectionHandshake::WriteAuth(packet, authRequest, *_serverChannel, playerKey, adminKey.get());
		SendTo(peer, NetworkChannel::Main, (std::uint8_t)ClientPacketType::Auth, packet);
		return Reason::Unknown;
	}

	bool NetworkManager::TryGetUnconfirmedServer(UnconfirmedServer& server) const
	{
		std::unique_lock<Spinlock> l(_lock);
		if (!_hasUnconfirmedServer) {
			return false;
		}
		server.Endpoint = _endpoint;
		server.Password = _serverConfig->ServerPassword;
		server.ServerId = _unconfirmedServerId;
		server.DefaultPort = _defaultPort;
		return true;
	}

	ConnectionNotices NetworkManager::TakeConnectionNotices()
	{
		std::unique_lock<Spinlock> l(_lock);
		ConnectionNotices notices = _connectionNotices;
		_connectionNotices = ConnectionNotices::None;
		return notices;
	}

	bool NetworkManager::LoginAsAdmin(StringView password)
	{
		if (_serverChannel == nullptr || !_serverChannel->IsReady()) {
			return false;
		}

		MemoryStream packet(128);
		packet.WriteValue<std::uint8_t>((std::uint8_t)AdminRequestType::Login);
		_hasPendingAdminSeed = false;
		if (!password.empty()) {
			if (!IdentityKey::CreateSeedFromPassword(password, _serverPublicKey, _pendingAdminSeed)) {
				return false;
			}
			_hasPendingAdminSeed = true;
			ConnectionHandshake::WriteAdminLogin(packet, *_serverChannel, IdentityKey(_pendingAdminSeed));
		}
		_wantsAdminLogin = true;
		SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::AdminRequest, packet);
		return true;
	}

	void NetworkManager::LogoutAsAdmin()
	{
		MemoryStream packet(1);
		packet.WriteValue<std::uint8_t>((std::uint8_t)AdminRequestType::Logout);
		SendTo(AllPeers, NetworkChannel::Main, (std::uint8_t)ClientPacketType::AdminRequest, packet);
	}

	bool NetworkManager::HandleAdminResponse(ArrayView<const std::uint8_t> data, AdminLoginResult& result)
	{
		MemoryStream packet(data);
		AdminResponseType type = (AdminResponseType)packet.ReadValue<std::uint8_t>();
		if (type != AdminResponseType::Status) {
			if (data.empty() || !GetAdminClient()->OnResponse(type, data.exceptPrefix(1))) {
				LOGW("[MP] ServerPacketType::AdminResponse - Invalid data (type: {})", (std::uint32_t)type);
			}
			return false;
		}

		result = (AdminLoginResult)packet.ReadValue<std::uint8_t>();
		AdminRights rights = AdminRights(packet.ReadVariableUint32()) & AdminRights::All;
		if (auto peerDesc = GetPeerDescriptor(LocalPeer)) {
			peerDesc->Rights = rights;
		}

		if (result == AdminLoginResult::NotAdmin && !_wantsAdminLogin) {
			// The player is asked for the password then, a server can't do that by itself
			return false;
		}
		if (result != AdminLoginResult::Unknown) {
			_wantsAdminLogin = false;
		}

		const Uuid& serverId = _serverConfig->UniqueServerID;
		switch (result) {
			case AdminLoginResult::LoggedIn: {
				if (_hasPendingAdminSeed) {
					KnownServers::SetAdminKey(serverId, _pendingAdminSeed);
				} else {
					KnownServers::SetAdminRefused(serverId, false);
				}
				_hasPendingAdminSeed = false;
				break;
			}
			case AdminLoginResult::LoggedOut: {
				KnownServers::SetAdminRefused(serverId, true);
				break;
			}
			case AdminLoginResult::InvalidPassword: {
				if (!_hasPendingAdminSeed) {
					// Not the one typed by the player, but the one saved after a previous login
					KnownServers::RemoveAdminKey(serverId);
					std::unique_lock<Spinlock> l(_lock);
					_connectionNotices |= ConnectionNotices::AdminLoginRefused;
				}
				_hasPendingAdminSeed = false;
				break;
			}
			default: break;
		}
		return true;
	}

	bool NetworkManager::DecryptPacketFromServer(std::uint8_t& packetType, ArrayView<const std::uint8_t>& data, Array<std::uint8_t>& buffer)
	{
		return DecryptPacket(true, _serverChannel.get(), packetType, data, buffer);
	}

	String NetworkManager::GetSuspectNetwork(StringView address)
	{
		return (ConnectionLimiter::IsPrivateAddress(address) ? String{} : ConnectionLimiter::GetNetwork(address));
	}

	bool NetworkManager::IsKickedOff(Reason reason)
	{
		// Only the kicks of a player the server or an admin removed from the game - a join the server turned down
		// (not ready yet, missing assets, ...) is not the player's doing, so a retained progression survives it
		switch (reason) {
			case Reason::Kicked:
			case Reason::Banned:
			case Reason::CheatingDetected:
			case Reason::Idle:
				return true;
			default:
				return false;
		}
	}

	ConnectionResult NetworkManager::OnPeerConnected(const Peer& peer, std::uint32_t clientData)
	{
		bool isListening = (GetState() == NetworkState::Listening);

		if (isListening) {
			auto address = AddressToString(peer);
			std::unique_lock<Spinlock> l(_lock);
			bool isBanned = (ServerAdministration::FindAddressBan(*_serverConfig, address, DateTime::UtcNow()) != nullptr);
			l.unlock();
			if (isBanned) {
				LOGI("Peer kicked \"<unknown>\" [{}] ({}): Banned by IP address", peer, address);
				return Reason::Banned;
			}

			if (!ConnectionLimiter::IsPrivateAddress(address)) {
				// Enough for everybody behind a shared address, but nobody can take all the places alone
				constexpr std::uint32_t MaxPeersPerNetwork = 16;
				String network = ConnectionLimiter::GetNetwork(address);
				std::uint32_t sameNetworkCount = 0;
				for (auto& [otherPeer, otherPeerDesc] : GetPeers()) {
					if (otherPeerDesc->RemotePeer && ConnectionLimiter::GetNetwork(otherPeerDesc->RemoteAddress) == network) {
						sameNetworkCount++;
					}
				}
				std::uint64_t nowMs = TimeStamp::Now().GetTicks() * 1000 / nCine::clock().GetFrequency();
				l.lock();
				ConnectionLimit limit = _connectionLimiter.AddConnection(address, nowMs);
				l.unlock();
				if (limit != ConnectionLimit::Allowed || sameNetworkCount >= MaxPeersPerNetwork) {
					if (limit != ConnectionLimit::RefusedAgain) {
						LOGW("Peer kicked \"<unknown>\" [{}] ({}): Too many connections from the same address", peer, address);
					}
					return Reason::ServerIsFull;
				}
			}
		}

		ConnectionResult result = NetworkManagerBase::OnPeerConnected(peer, clientData);

		if (result && isListening) {
			std::unique_lock<Spinlock> l(_lock);
			auto [peerDesc, inserted] = _peerDesc.emplace(peer, std::make_shared<PeerDescriptor>());
			peerDesc->second->RemotePeer = peer;
			peerDesc->second->RemoteAddress = AddressToString(peer);
			peerDesc->second->ConnectedSince = TimeStamp::Now();
			if (inserted) {
				// Never 0, that's the server
				_lastClientID = (_lastClientID == UINT32_MAX ? 1 : _lastClientID + 1);
				peerDesc->second->ClientID = _lastClientID;
			}
		}

		return result;
	}

	void NetworkManager::OnPeerDisconnected(const Peer& peer, Reason reason)
	{
		NetworkManagerBase::OnPeerDisconnected(peer, reason);

		// The peer must be valid - looking up an empty peer would match the local descriptor and erase it
		if (GetState() == NetworkState::Listening && peer) {
			String playerName;
			std::uint32_t playerCount = 0;
			std::shared_ptr<PeerDescriptor> peerDesc;
			std::shared_ptr<WebhookClient> webhook;

			std::unique_lock<Spinlock> l(_lock);
			auto it = _peerDesc.find(peer);
			if (it != _peerDesc.end()) {
				peerDesc = it->second;
				_peerDesc.erase(it);

				// Only authenticated peers have a name and should be reported to the webhook
				webhook = _webhook;
				if (webhook != nullptr) {
					playerName = peerDesc->PlayerName;
					playerCount = CountPlayers();
				}

			}
			l.unlock();

			// Left before its player spawned, the level handler retains the others once it took their player out of the game
			if (peerDesc != nullptr && peerDesc->Player == nullptr && (peerDesc->HasCarryOver || peerDesc->Points > 0)) {
				RetainDisconnectedPeer(peerDesc, reason);
			}

			if (webhook != nullptr && !playerName.empty()) {
				webhook->OnPlayerDisconnected(playerName, reason, playerCount, _serverConfig->MaxPlayerCount);
			}
		}
	}

	void NetworkManager::RetainDisconnectedPeer(const std::shared_ptr<PeerDescriptor>& peerDesc, Reason reason)
	{
		std::unique_lock<Spinlock> l(_lock);
		std::int32_t reconnectWindowSecs = (_serverConfig != nullptr ? _serverConfig->ReconnectWindowSecs : 0);

		// Drop any retained descriptors that have outlived the reconnect window
		SmallVector<String, 0> expired;
		for (auto& [uuid, desc] : _disconnectedPeers) {
			if (desc->DisconnectedSince.GetSecondsSince() > reconnectWindowSecs) {
				expired.push_back(uuid);
			}
		}
		for (auto& uuid : expired) {
			_disconnectedPeers.erase(uuid);
		}

		// A window of zero (or less) disables reconnect resume entirely
		if ((!peerDesc->HasCarryOver && peerDesc->Points == 0) || reconnectWindowSecs <= 0) {
			return;
		}
		if (IsKickedOff(reason)) {
			// Removed from the game for what the player did, so a reconnect starts over instead of
			// resuming where the kick left off
			LOGI("Progression of \"{}\" discarded: {}", peerDesc->PlayerName, ReasonToString(reason));
			return;
		}
		peerDesc->DisconnectedSince = TimeStamp::Now();
		_disconnectedPeers[UuidToString(peerDesc->UniquePlayerID)] = peerDesc;
	}

	std::shared_ptr<PeerDescriptor> NetworkManager::ReclaimDisconnectedPeer(StaticArrayView<Uuid::Size, Uuid::Type> uuid)
	{
		std::unique_lock<Spinlock> l(_lock);
		auto it = _disconnectedPeers.find(UuidToString(uuid));
		if (it == _disconnectedPeers.end()) {
			return nullptr;
		}

		std::shared_ptr<PeerDescriptor> peerDesc = it->second;
		_disconnectedPeers.erase(it);
		std::int32_t reconnectWindowSecs = (_serverConfig != nullptr ? _serverConfig->ReconnectWindowSecs : 0);
		if (reconnectWindowSecs <= 0 || peerDesc->DisconnectedSince.GetSecondsSince() > reconnectWindowSecs) {
			return nullptr;
		}
		return peerDesc;
	}

	void NetworkManager::RestoreProgression(const Peer& peer, PeerDescriptor& peerDesc)
	{
		// Reconnect: if this player disconnected recently (and no new round invalidated it), restore
		// their progression (weapons, lives, score, gems) and championship points so they resume
		if (auto previous = ReclaimDisconnectedPeer(peerDesc.UniquePlayerID)) {
			// The championship goes on also in the next rounds
			peerDesc.Points = previous->Points;
			if (previous->HasCarryOver) {
				peerDesc.CarryOver = previous->CarryOver;
				peerDesc.HasCarryOver = true;
				// It's still the same round (see ClearDisconnectedPeerStates()), so leaving it doesn't clear deaths, lives or roles
				static_cast<MpPlayerState&>(peerDesc) = static_cast<const MpPlayerState&>(*previous);
				// A player who left while spectating carries the spectator actor's type in the snapshot,
				// which is not a character: spawning it as one produced a player that looked like a
				// spectator while neither side had it marked as one (the pause menu offered "Spectate"
				// to someone already spectating). The character is the one chosen before spectating,
				// and the spectate state itself is restored so the join spawns a spectator again.
				if (previous->CarryOver.Type != PlayerType::Spectate) {
					peerDesc.PreferredPlayerType = previous->CarryOver.Type;
				} else if (previous->PreferredPlayerType != PlayerType::Spectate) {
					peerDesc.PreferredPlayerType = previous->PreferredPlayerType;
				}
				peerDesc.IsSpectating = previous->IsSpectating;
				LOGI("Peer \"{}\" [{}] reconnected, restoring progression{}", peerDesc.PlayerName, peer,
					(peerDesc.IsSpectating & SpectateMode::Mask) != SpectateMode::None ? " (as spectator)" : "");
			}
		}
	}

	std::shared_ptr<PeerDescriptor> NetworkManager::FindLostConnection(const Peer& peer, StaticArrayView<Uuid::Size, Uuid::Type> uuid) const
	{
		std::unique_lock<Spinlock> l(_lock);
		for (auto& [otherPeer, otherPeerDesc] : _peerDesc) {
			if (otherPeer != peer && IsConnectionLost(*otherPeerDesc) &&
				std::memcmp(otherPeerDesc->UniquePlayerID.data(), uuid.data(), Uuid::Size) == 0) {
				return otherPeerDesc;
			}
		}
		return nullptr;
	}

	bool NetworkManager::HasLostConnection() const
	{
		std::unique_lock<Spinlock> l(_lock);
		for (auto& [peer, peerDesc] : _peerDesc) {
			if (IsConnectionLost(*peerDesc)) {
				return true;
			}
		}
		return false;
	}

	bool NetworkManager::IsConnectionLost(const PeerDescriptor& peerDesc)
	{
		// A player sends about 30 updates per second
		constexpr std::int32_t LostConnectionMs = 2000;

		// The network thread can write a newer time in the meantime, the difference is negative then
		std::uint32_t nowMs = std::uint32_t(TimeStamp::Now().GetTicks() * 1000 / nCine::clock().GetFrequency());
		return (peerDesc.RemotePeer && peerDesc.IsAuthenticated && std::int32_t(nowMs - peerDesc.LastReceivedMs) >= LostConnectionMs);
	}

	NetworkManager::SuspicionRecord* NetworkManager::FindSuspicionRecord(StringView uniquePlayerId)
	{
		for (auto& record : _suspicionRecords) {
			if (record.UniquePlayerID == uniquePlayerId) {
				return &record;
			}
		}
		return nullptr;
	}

	void NetworkManager::RememberSuspicion(PeerDescriptor& peerDesc, float suspicion, bool kicked)
	{
		constexpr float MinSuspicion = 1.0f;
		// Kicks further from each other don't belong together
		constexpr float KickWindowSecs = 60.0f * 60.0f;
		constexpr std::size_t MaxRecords = 256;

		float retentionSecs = std::max(KickWindowSecs, (float)(_serverConfig != nullptr ? _serverConfig->AntiCheatBanTimeSecs : 0));
		String uniquePlayerId = UuidToString(peerDesc.UniquePlayerID);
		String network = GetSuspectNetwork(peerDesc.RemoteAddress);

		std::unique_lock<Spinlock> l(_lock);

		SmallVector<SuspicionRecord, 0> records;
		for (auto& record : _suspicionRecords) {
			if ((record.KickCount > 0 ? record.KickedSince : record.Since).GetSecondsSince() <= retentionSecs) {
				records.push_back(Death::move(record));
			}
		}
		_suspicionRecords = Death::move(records);

		if (!kicked && suspicion < MinSuspicion) {
			return;
		}

		// Another player ID is easy to get, so previous kicks from the same address count too
		std::uint32_t kickCount = 0;
		for (const auto& record : _suspicionRecords) {
			if ((record.UniquePlayerID == uniquePlayerId || (!network.empty() && record.Network == network)) &&
				record.KickCount > 0 && record.KickedSince.GetSecondsSince() <= KickWindowSecs) {
				kickCount = std::max(kickCount, record.KickCount);
			}
		}

		auto* record = FindSuspicionRecord(uniquePlayerId);
		if (record == nullptr) {
			if (_suspicionRecords.size() >= MaxRecords) {
				_suspicionRecords.erase(_suspicionRecords.begin());
			}
			record = &_suspicionRecords.emplace_back();
		}
		record->UniquePlayerID = Death::move(uniquePlayerId);
		record->Network = Death::move(network);
		record->Suspicion = suspicion;
		record->Since = TimeStamp::Now();
		if (kicked) {
			record->KickCount = kickCount + 1;
			record->KickedSince = record->Since;
		}
	}

	bool NetworkManager::RestoreSuspicion(PeerDescriptor& peerDesc, StringView uniquePlayerId, bool isAdmin)
	{
		// How many times a player has to be kicked for cheating to be banned
		constexpr std::uint32_t BanKickCount = 2;
		// A player that was kicked starts halfway to the next one for this time, but new evidence is needed anyway
		constexpr float KickedSuspicion = 6.0f;
		constexpr float KickedSecs = 30.0f * 60.0f;

		std::unique_lock<Spinlock> l(_lock);
		if (isAdmin || _serverConfig->AntiCheat == AntiCheatMode::Disabled) {
			return true;
		}

		std::int32_t banTimeSecs = _serverConfig->AntiCheatBanTimeSecs;
		String network = GetSuspectNetwork(peerDesc.RemoteAddress);
		float suspicion = 0.0f;
		for (const auto& record : _suspicionRecords) {
			bool isSamePlayer = (record.UniquePlayerID == uniquePlayerId);
			if (!isSamePlayer && (network.empty() || record.Network != network)) {
				continue;
			}
			if (banTimeSecs > 0 && record.KickCount >= BanKickCount && record.KickedSince.GetSecondsSince() < banTimeSecs) {
				return false;
			}
			float recordSuspicion = record.Suspicion - record.Since.GetSecondsSince() * PeerDescriptor::SuspicionDecayPerSec;
			if (record.KickCount > 0 && record.KickedSince.GetSecondsSince() < KickedSecs) {
				recordSuspicion = KickedSuspicion;
			}
			// It may be somebody else in the same network
			suspicion = std::max(suspicion, isSamePlayer ? recordSuspicion : recordSuspicion * 0.5f);
		}
		if (suspicion > 0.0f) {
			Clock& c = nCine::clock();
			std::uint64_t nowMs = c.Now() * 1000 / c.GetFrequency();
			peerDesc.AntiCheat.Suspicion = suspicion;
			peerDesc.AntiCheat.SuspicionUpdatedMs = nowMs;
			peerDesc.AntiCheat.IncidentStartMs = nowMs;
		}
		return true;
	}

	void NetworkManager::ClearDisconnectedPeerStates()
	{
		std::unique_lock<Spinlock> l(_lock);
		for (auto& [uuid, peerDesc] : _disconnectedPeers) {
			peerDesc->HasCarryOver = false;
		}
	}

	void NetworkManager::ClearDisconnectedPeerPoints()
	{
		std::unique_lock<Spinlock> l(_lock);
		for (auto& [uuid, peerDesc] : _disconnectedPeers) {
			peerDesc->Points = 0;
		}
	}
}

#endif