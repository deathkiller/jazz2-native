#include "ServerDiscovery.h"

#if defined(WITH_MULTIPLAYER)

#include "NetworkManager.h"
#include "PacketTypes.h"
#include "../PreferencesCache.h"
#include "../PlatformWebRequest.h"
#include "../../nCine/Application.h"
#include "../../nCine/Base/Algorithms.h"
#include "../../nCine/Base/FrameTimer.h"

#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringStl.h>
#include <Containers/StringStlView.h>
#include <Containers/StringUtils.h>
#include <IO/MemoryStream.h>

#if !defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_ONLINE_MULTIPLAYER)
#	include <Threading/Thread.h>
#	if defined(DEATH_TARGET_WINDOWS) || defined(WITH_CURL)
		// WebRequest exists only where it has an HTTP backend (WinHTTP or libcurl), without one the
		// public-server-list functions below compile to no-ops
#		include <IO/WebRequest.h>
#	endif
#endif

#if defined(DEATH_TARGET_ANDROID)
#	include <enet/ifaddrs-android.h>
#elif defined(DEATH_TARGET_SWITCH) && ENET_IPV6
// `ipv6_mreq` is not defined in Switch SDK, but it doesn't work well anyway
struct ipv6_mreq {
	struct in6_addr ipv6mr_multiaddr; /* IPv6 multicast address */
	unsigned int    ipv6mr_interface; /* Interface index */
};
#elif defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX)
#	include <ifaddrs.h>
#	include <net/if.h>
#elif defined(DEATH_TARGET_WINDOWS)
#	include <iphlpapi.h>
#	include <Utf8.h>
#endif

#if defined(DEATH_TARGET_PSP) && defined(WITH_ONLINE_MULTIPLAYER)
#	include "../../nCine/Backends/Psp/PspNetwork.h"
#elif defined(DEATH_TARGET_DOS) && defined(WITH_ONLINE_MULTIPLAYER)
#	include "../../nCine/Backends/Dos/DosNetwork.h"
#endif

#include <jsoncpp/json.h>

using namespace std::string_view_literals;
using namespace Death::Containers::Literals;
#if !defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_ONLINE_MULTIPLAYER)
using namespace Death::IO;
#endif
using namespace nCine;

/** @brief @ref Death::Containers::StringView from @ref NCINE_PROTOCOL_VERSION */
#define NCINE_PROTOCOL_VERSION_s DEATH_PASTE(NCINE_PROTOCOL_VERSION, _s)
/** @brief @ref Death::Containers::StringView from @ref NCINE_PROTOCOL_VERSION_MIN */
#define NCINE_PROTOCOL_VERSION_MIN_s DEATH_PASTE(NCINE_PROTOCOL_VERSION_MIN, _s)
/** @brief @ref Death::Containers::StringView from @ref NCINE_PROTOCOL_VERSION_MAX */
#define NCINE_PROTOCOL_VERSION_MAX_s DEATH_PASTE(NCINE_PROTOCOL_VERSION_MAX, _s)

namespace Jazz2::Multiplayer
{
#if ENET_IPV6
	static std::int32_t GetDefaultIPv6MulticastIfIndex()
	{
#	if defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_UNIX)
		std::int32_t ifidx = 0;
		struct ifaddrs* ifaddr;
		struct ifaddrs* ifa;
		if (getifaddrs(&ifaddr) == 0) {
			for (ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
				// Prefer first adapter that is up, not loopback, supports multicast
				if (ifa->ifa_addr != nullptr && (ifa->ifa_addr->sa_family == AF_INET || ifa->ifa_addr->sa_family == AF_INET6) &&
					(ifa->ifa_flags & IFF_UP) && !(ifa->ifa_flags & IFF_LOOPBACK) && (ifa->ifa_flags & IFF_MULTICAST)) {
					ifidx = if_nametoindex(ifa->ifa_name);
					if (ifidx > 0) {
						LOGI("Using {} interface \"{}\" ({}) for local discovery", ifa->ifa_addr->sa_family == AF_INET6
							? "IPv6" : "IPv4", ifa->ifa_name, ifidx);
						break;
					}
				}
			}
			freeifaddrs(ifaddr);
		}
		if (ifidx == 0) {
			LOGI("No suitable network interface found for local discovery");
			ifidx = if_nametoindex("wlan0");
		}
		return ifidx;
#	elif defined(DEATH_TARGET_WINDOWS)
		ULONG bufferSize = 0;
		::GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, NULL, NULL, &bufferSize);
		std::unique_ptr<std::uint8_t[]> buffer = std::make_unique<std::uint8_t[]>(bufferSize);
		auto* adapterAddresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.get());

		if (::GetAdaptersAddresses(AF_INET6, GAA_FLAG_INCLUDE_PREFIX, NULL, adapterAddresses, &bufferSize) == NO_ERROR) {
			for (auto* adapter = adapterAddresses; adapter != nullptr; adapter = adapter->Next) {
				// Prefer first adapter that is up, not loopback, supports multicast
				if (adapter->OperStatus == IfOperStatusUp && adapter->IfType != IF_TYPE_SOFTWARE_LOOPBACK &&
					!(adapter->Flags & IP_ADAPTER_NO_MULTICAST)) {
					LOGI("Using IPv6 interface \"{}\" ({}:{}) for local discovery", Utf8::FromUtf16(adapter->FriendlyName),
						adapter->AdapterName, (std::int32_t)adapter->Ipv6IfIndex);
					return (std::int32_t)adapter->Ipv6IfIndex;
				}
			}
		}
		LOGI("No suitable network interface found for local discovery");
		return 0;
#	else
		return 0;
#	endif
	}
#endif

#if defined(WITH_POLLED_NETWORKING)
	SmallVector<ServerDiscovery*, 2> ServerDiscovery::_instances;
#endif

	ServerDiscovery::ServerDiscovery(NetworkManager* server)
		: _server(server), _observer(nullptr), _onlineSuccess(false)
#if !defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_ONLINE_MULTIPLAYER)
			, _delayCount(30)	// Delay for 15 seconds before starting to send discovery responses
			, _useLocalNetwork(server->GetServerConfiguration().AllowLocalDiscovery), _usePublicList(!server->GetServerConfiguration().IsPrivate)
#endif
	{
		DEATH_DEBUG_ASSERT(server != nullptr, "server is null", );

#if defined(WITH_POLLED_NETWORKING)
		_finished = false;
		OpenSockets();
		_lastStepTime = TimeStamp::Now();
		_instances.push_back(this);
#elif !defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_ONLINE_MULTIPLAYER)
		_finished = false;
		_thread = Thread(ServerDiscovery::OnServerThread, this);
		if (!_thread) {
			_finished = true;
		}
#endif
	}

	ServerDiscovery::ServerDiscovery(IServerObserver* observer)
		: _server(nullptr), _observer(observer), _onlineSuccess(false)
#if defined(DEATH_TARGET_EMSCRIPTEN)
			, _pendingFetch(nullptr), _refreshTimerId(0)
#elif defined(WITH_ONLINE_MULTIPLAYER)
			, _delayCount(0), _useLocalNetwork(true), _usePublicList(true)
#endif
	{
		DEATH_DEBUG_ASSERT(observer != nullptr, "observer is null", );

#if defined(DEATH_TARGET_EMSCRIPTEN)
		DownloadPublicServerListAsync();
#elif defined(WITH_POLLED_NETWORKING)
		_finished = false;
		OpenSockets();
		_instances.push_back(this);
#elif defined(WITH_ONLINE_MULTIPLAYER)
		_finished = false;
		_thread = Thread(ServerDiscovery::OnClientThread, this);
		if (!_thread) {
			_finished = true;
		}
#endif
	}

	ServerDiscovery::~ServerDiscovery()
	{
		Stop();
	}

	void ServerDiscovery::Stop()
	{
		if (_stopped) {
			return;
		}
		_stopped = true;

#if defined(WITH_POLLED_NETWORKING)
		NetworkManager* server = _server;
#endif
		_server = nullptr;
		_observer = nullptr;

#if defined(DEATH_TARGET_EMSCRIPTEN)
		if (_refreshTimerId != 0) {
			emscripten_clear_timeout(_refreshTimerId);
			_refreshTimerId = 0;
		}
		if (_pendingFetch != nullptr) {
			emscripten_fetch_close(_pendingFetch);
			_pendingFetch = nullptr;
		}
#elif defined(WITH_POLLED_NETWORKING)
		for (std::size_t i = 0; i < _instances.size(); i++) {
			if (_instances[i] == this) {
				_instances.eraseUnordered(i);
				break;
			}
		}
		if (server != nullptr) {
			DelistFromPublicServerList(server);
		}
		CloseSockets();
		_finished = true;

		NetworkManagerBase::ReleaseBackend();
#elif defined(WITH_ONLINE_MULTIPLAYER)
		_thread.Join();

		NetworkManagerBase::ReleaseBackend();
#endif
	}

	void ServerDiscovery::RequestStop()
	{
		// The thread loops on these two, so clearing them is what ends it - the same thing Stop() does before
		// it waits; everything else Stop() does is left to the Stop() that follows
		_server = nullptr;
		_observer = nullptr;
#if defined(WITH_POLLED_NETWORKING)
		_finished = true;
#endif
	}

#if defined(WITH_POLLED_NETWORKING)
	void ServerDiscovery::PollAll()
	{
#	if defined(DEATH_TARGET_DOS)
		if (!_instances.empty()) {
			Backends::DosNetwork::Update();
		}
#	endif
		// By index, because a callback can stop another instance
		for (std::size_t i = 0; i < _instances.size(); i++) {
			ServerDiscovery* instance = _instances[i];
			if (instance->_server != nullptr) {
				if (instance->_lastStepTime.GetMillisecondsSince() >= 500.0f) {
					instance->_lastStepTime = TimeStamp::Now();
					instance->StepServer(instance->_server);
				}
			} else {
				for (std::int32_t n = 0; n < 8 && instance->_observer != nullptr; n++) {
					if (!instance->StepClient(instance->_observer)) {
						break;
					}
				}
			}
		}
	}
#endif

	bool ServerDiscovery::HasFinished() const
	{
		return _finished.load(std::memory_order_acquire);
	}

	void ServerDiscovery::SetStatusProvider(std::weak_ptr<IServerStatusProvider> statusProvider)
	{
		std::unique_lock<Spinlock> lock(_statusProviderLock);
		_statusProvider = Death::move(statusProvider);
	}

	std::shared_ptr<IServerStatusProvider> ServerDiscovery::GetStatusProvider()
	{
		std::unique_lock<Spinlock> lock(_statusProviderLock);
		return _statusProvider.lock();
	}

#if defined(DEATH_TARGET_EMSCRIPTEN)

	void ServerDiscovery::DownloadPublicServerListAsync()
	{
		if (_observer == nullptr) {
			return;
		}

		LOGD("Downloading public server list…");

		String url = "https://de4th.dev/jazz2/servers?fetch&v=2&d="_s + PreferencesCache::GetDeviceID();
		String urlNt = String::nullTerminatedView(url);

		emscripten_fetch_attr_t attr;
		emscripten_fetch_attr_init(&attr);
		std::strcpy(attr.requestMethod, "GET");
		attr.attributes = EMSCRIPTEN_FETCH_LOAD_TO_MEMORY;
		attr.onsuccess = OnFetchSuccess;
		attr.onerror = OnFetchError;
		attr.userData = this;

		if (_pendingFetch != nullptr) {
			_pendingFetch->userData = nullptr;
		}
		_pendingFetch = emscripten_fetch(&attr, urlNt.data());
	}

	void ServerDiscovery::OnFetchSuccess(emscripten_fetch_t* fetch)
	{
		ServerDiscovery* _this = static_cast<ServerDiscovery*>(fetch->userData);
		fetch->userData = nullptr;
		if (_this == nullptr) {
			return;
		}

		_this->_pendingFetch = nullptr;

		IServerObserver* observer = _this->_observer;
		if (observer != nullptr && fetch->numBytes > 0) {
			Json::CharReaderBuilder builder;
			auto reader = std::unique_ptr<Json::CharReader>(builder.newCharReader());
			Json::Value doc; std::string errors;
			if (reader->parse(fetch->data, fetch->data + fetch->numBytes, &doc, &errors) && doc.isObject() && doc["s"].isArray()) {
				LOGI("Downloaded public server list with {} entries ({} bytes)",
					(std::uint32_t)doc["s"].size(), (std::uint32_t)fetch->numBytes);

				for (auto serverItem : doc["s"]) {
					if (!serverItem.isObject()) {
						continue;
					}
					std::string_view serverName, serverUuid, serverEndpoints;
					if (serverItem["n"].get(serverName) == Json::SUCCESS && !serverName.empty() &&
						serverItem["u"].get(serverUuid) == Json::SUCCESS && !serverUuid.empty() &&
						serverItem["e"].get(serverEndpoints) == Json::SUCCESS && !serverEndpoints.empty()) {

						std::int64_t currentPlayers = 0, maxPlayers = 0;
						serverItem["c"].get(currentPlayers);
						serverItem["m"].get(maxPlayers);

						std::string_view version, minVersion, maxVersion;
						serverItem["v"].get(version);
						serverItem["vmin"].get(minVersion);
						serverItem["vmax"].get(maxVersion);

						std::int64_t serverFlags = 0;
						serverItem["h"].get(serverFlags);

						ServerDescription discoveredServer {};
						discoveredServer.Version = version;
						if (!minVersion.empty() && !maxVersion.empty()) {
							discoveredServer.MinSupportedVersion = parseVersion(StringView(minVersion));
							discoveredServer.MaxSupportedVersion = parseVersion(StringView(maxVersion));
						}
						discoveredServer.Name = serverName;
						discoveredServer.EndpointString = serverEndpoints;
						discoveredServer.Flags = (std::uint32_t)serverFlags;
						discoveredServer.CurrentPlayerCount = (std::uint32_t)currentPlayers;
						discoveredServer.MaxPlayerCount = (std::uint32_t)maxPlayers;

						std::int64_t wsPort = 0;
						serverItem["w"].get(wsPort);
						discoveredServer.WsPort = (std::uint16_t)wsPort;
						bool wsSecure = false;
						serverItem["wss"].get(wsSecure);
						discoveredServer.WsSecure = wsSecure;

						LOGD("-\tFound server \"{}\" at {}", discoveredServer.Name, discoveredServer.EndpointString);
						observer->OnServerFound(Death::move(discoveredServer));
					}
				}
			} else {
				LOGE("Failed to parse public server list: {}", StringView(errors));
			}
		} else if (fetch->numBytes == 0) {
			LOGE("Failed to download public server list (empty response)");
		}

		// TODO: It seems that the callback is triggered only with readyState==4
		//if (fetch->readyState == 4 /*DONE*/) {
			emscripten_fetch_close(fetch);
		//}

		// Schedule next refresh after 60 seconds
		if (_this->_observer != nullptr && _this->_refreshTimerId == 0) {
			_this->_refreshTimerId = emscripten_set_timeout(OnRefreshTimer, 60000.0, _this);
		}
	}

	void ServerDiscovery::OnFetchError(emscripten_fetch_t* fetch)
	{
		ServerDiscovery* _this = static_cast<ServerDiscovery*>(fetch->userData);
		fetch->userData = nullptr;
		if (_this == nullptr || fetch->status == 0xFFFF) {
			return;
		}

		_this->_pendingFetch = nullptr;

		LOGE("Failed to download public server list (HTTP {})", (std::int32_t)fetch->status);

		emscripten_fetch_close(fetch);

		// Retry after 60 seconds
		if (_this->_observer != nullptr && _this->_refreshTimerId == 0) {
			_this->_refreshTimerId = emscripten_set_timeout(OnRefreshTimer, 60000.0, _this);
		}
	}

	void ServerDiscovery::OnRefreshTimer(void* userData)
	{
		ServerDiscovery* _this = static_cast<ServerDiscovery*>(userData);
		_this->_refreshTimerId = 0;
		if (_this->_observer != nullptr) {
			_this->DownloadPublicServerListAsync();
		}
	}

#elif defined(WITH_ONLINE_MULTIPLAYER)

	ENetSocket ServerDiscovery::TryCreateLocalSocket(const char* multicastAddress, ENetAddress& parsedAddress)
	{
#	if ENET_IPV6
		std::int32_t ifidx = GetDefaultIPv6MulticastIfIndex();

		ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
		if (socket == ENET_SOCKET_NULL) {
#		if defined(DEATH_TARGET_WINDOWS)
			std::int32_t error = ::WSAGetLastError();
#		else
			std::int32_t error = errno;
#		endif
			LOGE("Failed to create socket for local server discovery (error: {})", error);
			return ENET_SOCKET_NULL;
		}

		// Restricted to IPv6 on purpose: the IPv4 half of discovery is a socket of its own on the same port
		// (see TryCreateLocalBroadcastSocket()), and a dual-stack socket would be claiming its addresses too -
		// which is a failed bind on one platform and a coin toss over who receives what on the next
		enet_socket_set_option(socket, ENET_SOCKOPT_IPV6_V6ONLY, 1);

		std::int32_t on = 1, hops = 3;
		if (setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof(on)) != 0 ||
			setsockopt(socket, IPPROTO_IPV6, IPV6_MULTICAST_IF, (const char*)&ifidx, sizeof(ifidx)) != 0 ||
			setsockopt(socket, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, (const char*)&hops, sizeof(hops)) != 0 ||
			setsockopt(socket, IPPROTO_IPV6, IPV6_MULTICAST_LOOP, (const char*)&on, sizeof(on)) != 0) {
#		if defined(DEATH_TARGET_WINDOWS)
			std::int32_t error = ::WSAGetLastError();
#		else
			std::int32_t error = errno;
#		endif
			LOGE("Failed to enable multicast on socket for local server discovery (error: {})", error);
			enet_socket_destroy(socket);
			return ENET_SOCKET_NULL;
		}

		struct sockaddr_in6 saddr;
		std::memset(&saddr, 0, sizeof(saddr));
		saddr.sin6_family = AF_INET6;
		saddr.sin6_port = htons(DiscoveryPort);
		saddr.sin6_addr = in6addr_any;

		if (bind(socket, (struct sockaddr*)&saddr, sizeof(saddr))) {
#		if defined(DEATH_TARGET_WINDOWS)
			std::int32_t error = ::WSAGetLastError();
#		else
			std::int32_t error = errno;
#		endif
			LOGE("Failed to bind socket for local server discovery (error: {})", error);
			enet_socket_destroy(socket);
			return ENET_SOCKET_NULL;
		}

		std::int32_t result = inet_pton(AF_INET6, multicastAddress, &parsedAddress.host);
		if (result != 1) {
#		if defined(DEATH_TARGET_WINDOWS)
			std::int32_t error = ::WSAGetLastError();
#		else
			std::int32_t error = errno;
#		endif
			LOGE("Failed to parse multicast address for local server discovery (result: {}, error: {})", result, error);
			enet_socket_destroy(socket);
			return ENET_SOCKET_NULL;
		}

		parsedAddress.sin6_scope_id = ifidx;
		parsedAddress.port = DiscoveryPort;

		struct ipv6_mreq mreq;
		std::memcpy(&mreq.ipv6mr_multiaddr, &parsedAddress.host, sizeof(parsedAddress.host));
		mreq.ipv6mr_interface = ifidx;

		if (setsockopt(socket, IPPROTO_IPV6, IPV6_JOIN_GROUP, (char*)&mreq, sizeof(mreq))) {
#		if defined(DEATH_TARGET_WINDOWS)
			std::int32_t error = ::WSAGetLastError();
#		else
			std::int32_t error = errno;
#		endif
			LOGE("Failed to join multicast group on socket for local server discovery (error: {})", error);
			enet_socket_destroy(socket);
			return ENET_SOCKET_NULL;
		}
#	else
		// The IPv4-only platforms (see ENET_IPV6=0 in the build) have no multicast group to join, so this goes
		// over the broadcast address instead: everyone binds the discovery port, requests go to
		// 255.255.255.255 and reach the same link ff02::1 does. A build with IPv6 opens a second socket for
		// this same conversation (see TryCreateLocalBroadcastSocket()), which is how the two sides of the
		// address families find each other. The multicast address the caller names is an IPv6 literal with no
		// IPv4 equivalent to parse, hence it is unused.
		static_cast<void>(multicastAddress);

#		if defined(DEATH_TARGET_PSP)
		if (Backends::PspNetwork::IsAdhocActive()) {
			// In ad hoc mode the group is the announcement - a scan is what finds it (see AdhocScan) - and
			// every socket is a PDP socket addressed by MAC, so there is no broadcast address to send to
			return ENET_SOCKET_NULL;
		}
#		endif

		ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_DATAGRAM);
		if (socket == ENET_SOCKET_NULL) {
			LOGE("Failed to create socket for local server discovery (error: {})", errno);
			return ENET_SOCKET_NULL;
		}

		// Reusing the address is what lets a server and the client looking for it share the port on one
		// device, the way the multicast arm above does
		if (enet_socket_set_option(socket, ENET_SOCKOPT_REUSEADDR, 1) < 0 ||
			enet_socket_set_option(socket, ENET_SOCKOPT_BROADCAST, 1) < 0) {
			LOGE("Failed to enable broadcast on socket for local server discovery (error: {})", errno);
			enet_socket_destroy(socket);
			return ENET_SOCKET_NULL;
		}

		ENetAddress bindAddress = {};
		bindAddress.host = ENET_HOST_ANY;
		bindAddress.port = DiscoveryPort;
		if (enet_socket_bind(socket, &bindAddress) < 0) {
			LOGE("Failed to bind socket for local server discovery (error: {})", errno);
			enet_socket_destroy(socket);
			return ENET_SOCKET_NULL;
		}

		parsedAddress = {};
		parsedAddress.host = ENET_HOST_BROADCAST;
		parsedAddress.port = DiscoveryPort;
#	endif

		return socket;
	}

#	if ENET_IPV6
	// The IPv4 addresses below live in an ENetAddress in their IPv4-mapped form (::ffff:a.b.c.d), which is the
	// only shape an address of this family has in an IPv6 build - the last four bytes of the host are the
	// address the AF_INET socket actually needs
	static void SockAddrFromAddressV4(const ENetAddress& address, struct sockaddr_in& out)
	{
		std::memset(&out, 0, sizeof(out));
		out.sin_family = AF_INET;
		out.sin_port = htons(address.port);
		std::memcpy(&out.sin_addr.s_addr, ((const std::uint8_t*)&address.host) + 12, 4);
	}

	static void AddressFromSockAddrV4(const struct sockaddr_in& in, ENetAddress& out)
	{
		out = {};
		std::memcpy(&out.host, &enet_v4_anyaddr, sizeof(out.host));
		std::memcpy(((std::uint8_t*)&out.host) + 12, &in.sin_addr.s_addr, 4);
		out.port = ntohs(in.sin_port);
	}

	ENetSocket ServerDiscovery::TryCreateLocalBroadcastSocket(ENetAddress& parsedAddress)
	{
		// A socket of its own and not the multicast one above: an IPv4-only peer cannot be reached over the
		// multicast group at all, and while a dual-stack socket receives IPv4 datagrams, sending to the IPv4
		// broadcast address through one is not something every platform allows. So this is plain AF_INET,
		// which every platform does agree about.
		ENetSocket socket = ::socket(AF_INET, SOCK_DGRAM, 0);
		if (socket == ENET_SOCKET_NULL) {
#		if defined(DEATH_TARGET_WINDOWS)
			std::int32_t error = ::WSAGetLastError();
#		else
			std::int32_t error = errno;
#		endif
			LOGW("Failed to create IPv4 socket for local server discovery (error: {})", error);
			return ENET_SOCKET_NULL;
		}

		std::int32_t on = 1;
		if (setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof(on)) != 0 ||
			setsockopt(socket, SOL_SOCKET, SO_BROADCAST, (const char*)&on, sizeof(on)) != 0) {
#		if defined(DEATH_TARGET_WINDOWS)
			std::int32_t error = ::WSAGetLastError();
#		else
			std::int32_t error = errno;
#		endif
			LOGW("Failed to enable broadcast on IPv4 socket for local server discovery (error: {})", error);
			enet_socket_destroy(socket);
			return ENET_SOCKET_NULL;
		}

		struct sockaddr_in saddr;
		std::memset(&saddr, 0, sizeof(saddr));
		saddr.sin_family = AF_INET;
		saddr.sin_port = htons(DiscoveryPort);
		saddr.sin_addr.s_addr = INADDR_ANY;

		if (bind(socket, (struct sockaddr*)&saddr, sizeof(saddr))) {
#		if defined(DEATH_TARGET_WINDOWS)
			std::int32_t error = ::WSAGetLastError();
#		else
			std::int32_t error = errno;
#		endif
			LOGW("Failed to bind IPv4 socket for local server discovery (error: {})", error);
			enet_socket_destroy(socket);
			return ENET_SOCKET_NULL;
		}

		// enet_v4_noaddr is ::ffff:255.255.255.255 - the broadcast address in the mapped form above
		parsedAddress = {};
		std::memcpy(&parsedAddress.host, &enet_v4_noaddr, sizeof(parsedAddress.host));
		parsedAddress.port = DiscoveryPort;
		return socket;
	}
#	endif

	// An address of a family ENet was not compiled for cannot go through enet_socket_send()/receive(): both
	// build a sockaddr of ENet's own family. The IPv4 half of discovery therefore does its own two calls, and
	// on the platforms where ENet is already IPv4 there is nothing to distinguish and the flag does nothing.
	static std::int32_t SendDiscoveryPacket(ENetSocket socket, const ENetAddress& address, const void* data, std::size_t length, bool ipv4)
	{
#	if ENET_IPV6
		if (ipv4) {
			struct sockaddr_in sin;
			SockAddrFromAddressV4(address, sin);
			return (std::int32_t)sendto(socket, (const char*)data, (int)length, 0, (struct sockaddr*)&sin, sizeof(sin));
		}
#	else
		static_cast<void>(ipv4);
#	endif

		ENetBuffer sendbuf;
		sendbuf.data = (void*)data;
		sendbuf.dataLength = length;
		return enet_socket_send(socket, &address, &sendbuf, 1);
	}

	static std::int32_t ReceiveDiscoveryPacket(ENetSocket socket, ENetAddress& address, void* data, std::size_t length, bool ipv4)
	{
#	if ENET_IPV6
		if (ipv4) {
			struct sockaddr_in sin;
#		if defined(DEATH_TARGET_WINDOWS)
			int sinLength = sizeof(sin);
#		else
			socklen_t sinLength = sizeof(sin);
#		endif
			std::int32_t result = (std::int32_t)recvfrom(socket, (char*)data, (int)length, 0, (struct sockaddr*)&sin, &sinLength);
			if (result > 0) {
				AddressFromSockAddrV4(sin, address);
			}
			return result;
		}
#	else
		static_cast<void>(ipv4);
#	endif

		ENetBuffer recvbuf;
		recvbuf.data = data;
		recvbuf.dataLength = length;
		return enet_socket_receive(socket, &address, &recvbuf, 1);
	}

	void ServerDiscovery::SendLocalDiscoveryRequest(ENetSocket socket, const ENetAddress& address, bool ipv4)
	{
		if (socket == ENET_SOCKET_NULL) {
			return;
		}

		MemoryStream packet(9);
		packet.WriteValueAsLE<std::uint64_t>(PacketSignature);
		packet.WriteValue<std::uint8_t>((std::uint8_t)BroadcastPacketType::DiscoveryRequest);

		std::size_t length = packet.GetSize();
		std::int32_t result = SendDiscoveryPacket(socket, address, packet.GetBuffer(), length, ipv4);
		if (result != (std::int32_t)length) {
#	if defined(DEATH_TARGET_WINDOWS)
			std::int32_t error = ::WSAGetLastError();
#	else
			std::int32_t error = errno;
#	endif
			LOGE("Failed to send local discovery request (result: {}, error: {})", result, error);
		}
	}

	void ServerDiscovery::DownloadPublicServerList(IServerObserver* observer)
	{
#	if defined(DEATH_TARGET_WINDOWS) || defined(WITH_CURL)
		LOGD("Downloading public server list…");

		String url = "https://de4th.dev/jazz2/servers?fetch&v=2&d="_s + PreferencesCache::GetDeviceID();
		auto request = WebSession::GetDefault().CreateRequest(url);
		ApplyPlatformWebRequestOptions(request);
		auto result = request.Execute();
		if (result) {
			auto s = request.GetResponse().GetStream();
			auto size = s->GetSize();
			auto buffer = std::make_unique<char[]>(size);
			s->Read(buffer.get(), size);

			Json::CharReaderBuilder builder;
			auto reader = std::unique_ptr<Json::CharReader>(builder.newCharReader());
			Json::Value doc; std::string errors;
			if (reader->parse(buffer.get(), buffer.get() + size, &doc, &errors) && doc.isObject() && doc["s"].isArray()) {
				LOGI("Downloaded public server list with {} entries ({} bytes)", (std::uint32_t)doc["s"].size(), (std::uint32_t)size);

				for (auto serverItem : doc["s"]) {
					if (!serverItem.isObject()) {
						continue;
					}
					std::string_view serverName, serverUuid, serverEndpoints;
					if (serverItem["n"].get(serverName) == Json::SUCCESS && !serverName.empty() &&
						serverItem["u"].get(serverUuid) == Json::SUCCESS && !serverUuid.empty() &&
						serverItem["e"].get(serverEndpoints) == Json::SUCCESS && !serverEndpoints.empty()) {

						std::int64_t currentPlayers = 0, maxPlayers = 0;
						serverItem["c"].get(currentPlayers);
						serverItem["m"].get(maxPlayers);

						std::string_view version, minVersion, maxVersion;
						serverItem["v"].get(version);
						serverItem["vmin"].get(minVersion);
						serverItem["vmax"].get(maxVersion);

						std::int64_t serverFlags = 0;
						serverItem["h"].get(serverFlags);

						ServerDescription discoveredServer{};
						discoveredServer.Version = version;
						if (!minVersion.empty() && !maxVersion.empty()) {
							discoveredServer.MinSupportedVersion = parseVersion(StringView(minVersion));
							discoveredServer.MaxSupportedVersion = parseVersion(StringView(maxVersion));
						}
						discoveredServer.Name = serverName;
						discoveredServer.EndpointString = serverEndpoints;
						discoveredServer.Name = serverName;
						discoveredServer.Flags = (std::uint32_t)serverFlags;
						discoveredServer.CurrentPlayerCount = (std::uint32_t)currentPlayers;
						discoveredServer.MaxPlayerCount = (std::uint32_t)maxPlayers;
#	if defined(WITH_WEBSOCKET)
						std::int64_t wsPort = 0;
						serverItem["w"].get(wsPort);
						discoveredServer.WsPort = (std::uint16_t)wsPort;
						bool wsSecure = false;
						serverItem["wss"].get(wsSecure);
						discoveredServer.WsSecure = wsSecure;
#	endif
						LOGD("-\tFound server \"{}\" at {}", discoveredServer.Name, discoveredServer.EndpointString);
						observer->OnServerFound(Death::move(discoveredServer));
					}
				}
			} else {
				LOGE("Failed to parse public server list: {}", StringView(errors));
			}
		} else {
			LOGE("Failed to download public server list: {}", result.error);
		}
#	else
		// WebRequest has no HTTP backend on this platform (no WinHTTP, no libcurl), so the public
		// server list is unreachable - the same availability condition as the update check in Main.cpp
		static_cast<void>(observer);
#	endif
	}

	// Anybody on the local network can send anything, so the length may not match what follows
	static String ReadString(MemoryStream& packet, std::uint8_t length)
	{
		String result{NoInit, (std::size_t)std::min<std::int64_t>(length, packet.GetSize() - packet.GetPosition())};
		packet.Read(result.data(), (std::int64_t)result.size());
		return result;
	}

	bool ServerDiscovery::ProcessLocalDiscoveryResponses(ENetSocket socket, ServerDescription& discoveredServer, std::int32_t timeoutMs, bool ipv4)
	{
		if (socket == ENET_SOCKET_NULL) {
			return false;
		}

		ENetSocketSet set;
		ENET_SOCKETSET_EMPTY(set);
		ENET_SOCKETSET_ADD(set, socket);
		if (enet_socketset_select(socket, &set, NULL, timeoutMs) <= 0) {
			return false;
		}

		ENetAddress endpoint;
		std::uint8_t buffer[512];
		const std::int32_t bytesRead = ReceiveDiscoveryPacket(socket, endpoint, buffer, sizeof(buffer), ipv4);
		if (bytesRead <= 0) {
			return false;
		}

		MemoryStream packet(buffer, bytesRead);
		std::uint64_t signature = packet.ReadValueAsLE<std::uint64_t>();
		BroadcastPacketType packetType = (BroadcastPacketType)packet.ReadValue<std::uint8_t>();
		if (signature != PacketSignature || packetType != BroadcastPacketType::DiscoveryResponse) {
			return false;
		}

		// Override the port, because it points to the discovery service, not the actual server
		endpoint.port = packet.ReadValueAsLE<std::uint16_t>();

		discoveredServer.EndpointString = NetworkManagerBase::AddressToString(endpoint, true);
		if (discoveredServer.EndpointString.empty()) {
			return false;
		}

		if DEATH_UNLIKELY(packet.Read(discoveredServer.UniqueServerID, sizeof(discoveredServer.UniqueServerID)) != sizeof(discoveredServer.UniqueServerID)) {
			return false;
		}

		std::uint8_t versionLength = packet.ReadValue<std::uint8_t>();
		discoveredServer.Version = ReadString(packet, versionLength);

		std::uint8_t nameLength = packet.ReadValue<std::uint8_t>();
		discoveredServer.Name = ReadString(packet, nameLength);

		discoveredServer.Flags = packet.ReadVariableUint32() | 0x80000000u /*Local*/;
		discoveredServer.GameMode = (MpGameMode)packet.ReadValue<std::uint8_t>();
		discoveredServer.CurrentPlayerCount = packet.ReadVariableUint32();
		discoveredServer.MaxPlayerCount = packet.ReadVariableUint32();

		nameLength = packet.ReadValue<std::uint8_t>();
		discoveredServer.LevelName = ReadString(packet, nameLength);

		// The WebSocket block is read (and skipped) even without the transport, as the version range comes after it.
		// Both are optional, an older server may have sent neither.
		if (packet.GetSize() - packet.GetPosition() >= 2) {
			std::uint16_t wsPort = packet.ReadValueAsLE<std::uint16_t>();
			std::uint8_t wsFlags = 0;
			if (wsPort != 0 && packet.GetSize() - packet.GetPosition() >= 1) {
				wsFlags = packet.ReadValue<std::uint8_t>();
			}
#	if defined(WITH_WEBSOCKET)
			discoveredServer.WsPort = wsPort;
			discoveredServer.WsSecure = (wsFlags & 0x01) != 0;
#	endif
			if (packet.GetSize() - packet.GetPosition() >= 2) {
				discoveredServer.MinSupportedVersion = packet.ReadVariableUint64();
				discoveredServer.MaxSupportedVersion = packet.ReadVariableUint64();
			}
		}

		LOGD("Found local server \"{}\" at {}", discoveredServer.Name, discoveredServer.EndpointString);
		return true;
	}

	bool ServerDiscovery::ProcessLocalDiscoveryRequests(ENetSocket socket, std::int32_t timeoutMs, bool ipv4)
	{
		if (socket == ENET_SOCKET_NULL) {
			return false;
		}

		// Foreign packets are skipped, but only a few of them, there is more to do than to answer requests
		constexpr std::int32_t MaxSkippedPackets = 64;
		for (std::int32_t i = 0; i < MaxSkippedPackets; i++) {
			ENetSocketSet set;
			ENET_SOCKETSET_EMPTY(set);
			ENET_SOCKETSET_ADD(set, socket);
			if (enet_socketset_select(socket, &set, NULL, timeoutMs) <= 0) {
				return false;
			}

			ENetAddress endpoint;
			std::uint8_t buffer[512];
			const std::int32_t bytesRead = ReceiveDiscoveryPacket(socket, endpoint, buffer, sizeof(buffer), ipv4);
			if (bytesRead <= 0) {
				continue;
			}

			MemoryStream packet(buffer, bytesRead);
			std::uint64_t signature = packet.ReadValueAsLE<std::uint64_t>();
			BroadcastPacketType packetType = (BroadcastPacketType)packet.ReadValue<std::uint8_t>();
			if (signature == PacketSignature && packetType == BroadcastPacketType::DiscoveryRequest) {
				return true;
			}
		}
		return false;
	}

	void ServerDiscovery::SendLocalDiscoveryResponse(ENetSocket socket, const ENetAddress& address, NetworkManager* server, bool ipv4)
	{
		if (socket == ENET_SOCKET_NULL) {
			return;
		}

		// If server name is empty, it's hidden and shouldn't respond to discovery messages
		auto serverInfo = server->GetPublicServerInfo();
		if (!serverInfo.Name.empty()) {
			const auto& id = serverInfo.UniqueServerID;

			MemoryStream packet(512);
			packet.WriteValueAsLE<std::uint64_t>(PacketSignature);
			packet.WriteValue<std::uint8_t>((std::uint8_t)BroadcastPacketType::DiscoveryResponse);
			packet.WriteValueAsLE<std::uint16_t>(server->GetServerPort());
			packet.Write(id.data(), id.size());

			StringView serverVersion = NCINE_PROTOCOL_VERSION_s;
			serverVersion = serverVersion.prefix(serverVersion.find('-').begin());
			packet.WriteValue<std::uint8_t>((std::uint8_t)serverVersion.size());
			packet.Write(serverVersion.data(), (std::uint8_t)serverVersion.size());

			// The whole response has to fit in a single datagram
			constexpr std::size_t MaxTextLength = 128;
			std::uint8_t nameLength = (std::uint8_t)std::min(serverInfo.Name.size(), MaxTextLength);
			packet.WriteValue<std::uint8_t>(nameLength);
			packet.Write(serverInfo.Name.data(), nameLength);

			packet.WriteVariableUint32(serverInfo.Flags);
			packet.WriteValue<std::uint8_t>((std::uint8_t)serverInfo.GameMode);

			packet.WriteVariableUint32(server->GetPeerCount());
			packet.WriteVariableUint32(serverInfo.MaxPlayerCount);

			if (auto statusProvider = GetStatusProvider()) {
				auto levelDisplayName = statusProvider->GetLevelDisplayName().trimmed();
				std::uint8_t levelNameLength = (std::uint8_t)std::min(levelDisplayName.size(), MaxTextLength);
				packet.WriteValue<std::uint8_t>(levelNameLength);
				packet.Write(levelDisplayName.data(), levelNameLength);
			} else {
				packet.WriteValue<std::uint8_t>(0);
			}

#	if defined(WITH_WEBSOCKET)
			packet.WriteValueAsLE<std::uint16_t>(serverInfo.WsPort);
			if (serverInfo.WsPort != 0) {
				std::uint8_t wsFlags = 0;
				if (serverInfo.WsSecure) {
					wsFlags |= 0x01;	// TLS/WSS
				}
				packet.WriteValue<std::uint8_t>(wsFlags);
			}
#	else
			// No WebSocket port, written anyway so the version range below is always found at the same place
			packet.WriteValueAsLE<std::uint16_t>(0);
#	endif

			// Appended, so older clients that stop reading earlier are not affected
			constexpr std::uint64_t minVersion = parseVersion(NCINE_PROTOCOL_VERSION_MIN_s);
			constexpr std::uint64_t maxVersion = parseVersion(NCINE_PROTOCOL_VERSION_MAX_s);
			packet.WriteVariableUint64(minVersion);
			packet.WriteVariableUint64(maxVersion);

			// Answered to the same group or broadcast address the request came in on, so every client on that
			// side of the network hears it, not only the one that asked
			std::size_t length = packet.GetSize();
			std::int32_t result = SendDiscoveryPacket(socket, address, packet.GetBuffer(), length, ipv4);
			if (result != (std::int32_t)length) {
#	if defined(DEATH_TARGET_WINDOWS)
				std::int32_t error = ::WSAGetLastError();
#	else
				std::int32_t error = errno;
#	endif
				LOGE("Failed to send local discovery response (result: {}, error: {})", result, error);
			}
		}
	}

	void ServerDiscovery::PublishToPublicServerList(NetworkManager* server)
	{
#	if defined(DEATH_TARGET_WINDOWS) || defined(WITH_CURL)
		_onlineSuccess = false;

		auto serverInfo = server->GetPublicServerInfo();
		if (serverInfo.Name.empty()) {
			return;
		}

		String serverName = StringUtils::replaceAll(StringUtils::replaceAll(StringUtils::replaceAll(serverInfo.Name,
			"\\"_s, "\\\\"_s), "\""_s, "\\\""_s), "\f"_s, "\\f"_s);

		char input[2048];
		std::size_t length = formatInto(input, "{{\"n\":\"{}\",\"u\":\"", serverName);

		const auto& id = serverInfo.UniqueServerID;
		length += formatInto({ input + length, sizeof(input) - length },
			"{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}",
			id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7], id[8], id[9], id[10], id[11], id[12], id[13], id[14], id[15]);

		length += formatInto({ input + length, sizeof(input) - length }, "\",\"e\":\"");

		if (!serverInfo.AddressOverrides.empty()) {
			bool isFirst = true;
			for (const auto& addressOverride : serverInfo.AddressOverrides) {
				StringView address; std::uint16_t port;
				if (!NetworkManagerBase::TrySplitAddressAndPort(addressOverride, address, port)) {
					continue;
				}
				if (length > 1228) { // It's usually enough for all the overrides
					break;
				}
				if (isFirst) {
					isFirst = false;
				} else {
					length += formatInto({ input + length, sizeof(input) - length }, "|");
				}

				String addressEscaped = StringUtils::replaceAll(StringUtils::replaceAll(address,
					"\\"_s, "\\\\"_s), "\""_s, "\\\""_s);
				if (port == 0) {
					port = server->GetServerPort();
				}
				// Bare IPv6 address must be enclosed in brackets, otherwise the appended port can't be told apart from it
				if (address.contains(':')) {
					length += formatInto({ input + length, sizeof(input) - length }, "[{}]:{}", addressEscaped, port);
				} else {
					length += formatInto({ input + length, sizeof(input) - length }, "{}:{}", addressEscaped, port);
				}
			}
		} else {
			bool isFirst = true;
			auto endpoints = server->GetServerEndpoints();
			for (auto& endpoint : endpoints) {
				if (length > 1228) { // It's usually enough for all the endpoints
					break;
				}
				if (isFirst) {
					isFirst = false;
				} else {
					length += formatInto({ input + length, sizeof(input) - length }, "|");
				}

				length += formatInto({ input + length, sizeof(input) - length }, "{}", endpoint);
			}
		}

		std::int32_t serverLoad = (std::int32_t)(theApplication().GetFrameTimer().GetLastFrameDuration() * 1000.0f);
		if (serverLoad > 400) {
			serverLoad = -1;
		}

		String levelDisplayName;
		if (auto statusProvider = GetStatusProvider()) {
			levelDisplayName = StringUtils::replaceAll(StringUtils::replaceAll(StringUtils::replaceAll(statusProvider->GetLevelDisplayName().trimmed(),
				"\\"_s, "\\\\"_s), "\""_s, "\\\""_s), "\f"_s, "\\f"_s);
		}

		length += formatInto({ input + length, sizeof(input) - length },
			"\",\"v\":\"{}\",\"vmin\":\"{}\",\"vmax\":\"{}\",\"d\":\"{}\",\"p\":{},\"m\":{},\"s\":{},\"l\":{},\"g\":{},\"h\":{},\"f\":\"{}\"",
			NCINE_PROTOCOL_VERSION, NCINE_PROTOCOL_VERSION_MIN, NCINE_PROTOCOL_VERSION_MAX, PreferencesCache::GetDeviceID(),
			server->GetPeerCount(), serverInfo.MaxPlayerCount, serverInfo.StartUnixTimestamp, serverLoad,
			serverInfo.GameMode, serverInfo.Flags, levelDisplayName);

#	if defined(WITH_WEBSOCKET)
		if (serverInfo.WsPort != 0) {
			length += formatInto({ input + length, sizeof(input) - length },
				",\"w\":{},\"wss\":{}", serverInfo.WsPort, serverInfo.WsSecure ? "true" : "false");
		}
#	endif

		length += formatInto({ input + length, sizeof(input) - length }, "}}");

		auto request = WebSession::GetDefault().CreateRequest("https://de4th.dev/jazz2/servers"_s);
		ApplyPlatformWebRequestOptions(request);
		request.SetMethod("POST"_s);
		request.SetData(StringView(input, length), "application/json"_s);
		if (auto result = request.Execute()) {
			auto s = request.GetResponse().GetStream();
			auto size = s->GetSize();
			auto buffer = std::make_unique<char[]>(size);
			s->Read(buffer.get(), size);

			Json::CharReaderBuilder builder;
			auto reader = std::unique_ptr<Json::CharReader>(builder.newCharReader());
			Json::Value doc; std::string errors;
			if (reader->parse(buffer.get(), buffer.get() + size, &doc, &errors) && doc.isObject()) {
				std::int64_t result = -1; std::string_view endpoints;
				if (doc["r"].get(result) == Json::SUCCESS && result == 0 &&
					doc["e"].get(endpoints) == Json::SUCCESS && !endpoints.empty()) {
					_onlineSuccess = true;
					LOGD("Server published with following endpoints: {}", StringView(endpoints));
				} else {
					LOGE("Failed to publish the server: Request rejected ({})", result);
				}
			} else {
				LOGE("Failed to publish the server: Response cannot be parsed: {}", StringView(errors));
			}
		} else {
			LOGE("Failed to publish the server: {}", result.error);
		}
#	else
		// See DownloadPublicServerList() - without an HTTP backend the server can only stay unlisted
		static_cast<void>(server);
#	endif
	}

	void ServerDiscovery::DelistFromPublicServerList(NetworkManager* server)
	{
#	if defined(DEATH_TARGET_WINDOWS) || defined(WITH_CURL)
		if (!_onlineSuccess) {
			return;
		}

		_onlineSuccess = false;

		auto serverInfo = server->GetPublicServerInfo();
		if (serverInfo.Name.empty()) {
			return;
		}

		String serverName = StringUtils::replaceAll(StringUtils::replaceAll(StringUtils::replaceAll(serverInfo.Name,
			"\\"_s, "\\\\"_s), "\""_s, "\\\""_s), "\f"_s, "\\f"_s);

		char input[2048];
		std::size_t length = formatInto(input, "{{\"n\":\"{}\",\"u\":\"", serverName);

		const auto& id = serverInfo.UniqueServerID;
		length += formatInto({ input + length, sizeof(input) - length },
			"{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}",
			id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7], id[8], id[9], id[10], id[11], id[12], id[13], id[14], id[15]);

		length += formatInto({ input + length, sizeof(input) - length }, "\",\"e\":null,\"v\":\"{}\",\"d\":\"{}\"}}",
			NCINE_PROTOCOL_VERSION_s, PreferencesCache::GetDeviceID());

		auto request = WebSession::GetDefault().CreateRequest("https://de4th.dev/jazz2/servers"_s);
		ApplyPlatformWebRequestOptions(request);
		request.SetMethod("POST"_s);
		request.SetData(StringView(input, length), "application/json"_s);
		if (auto result = request.Execute()) {
			auto s = request.GetResponse().GetStream();
			auto size = s->GetSize();
			auto buffer = std::make_unique<char[]>(size);
			s->Read(buffer.get(), size);

			Json::CharReaderBuilder builder;
			auto reader = std::unique_ptr<Json::CharReader>(builder.newCharReader());
			Json::Value doc; std::string errors;
			if (reader->parse(buffer.get(), buffer.get() + size, &doc, &errors) && doc.isObject()) {
				std::int64_t result = -1;
				if (doc["r"].get(result) == Json::SUCCESS && result == 0) {
					LOGD("Server delisted successfully");
				} else {
					LOGE("Failed to delist the server: Request rejected ({})", result);
				}
			} else {
				LOGE("Failed to delist the server: Response cannot be parsed: {}", StringView(errors));
			}
		} else {
			LOGE("Failed to delist the server: {}", result.error);
		}
#	else
		// See DownloadPublicServerList() - a server that could never be published has nothing to delist
		static_cast<void>(server);
#	endif
	}

	void ServerDiscovery::OpenSockets()
	{
		NetworkManagerBase::InitializeBackend();

		if (!_useLocalNetwork) {
			return;
		}

#	if defined(DEATH_TARGET_DOS)
		if (!Backends::DosNetwork::EnsureInitialized()) {
			return;
		}
#	endif

		_socket = TryCreateLocalSocket("ff02::1", _localMulticastAddress);
#	if ENET_IPV6
		_socketV4 = TryCreateLocalBroadcastSocket(_localBroadcastAddress);
#	endif
	}

	void ServerDiscovery::CloseSockets()
	{
		if (_socket != ENET_SOCKET_NULL) {
			enet_socket_destroy(_socket);
			_socket = ENET_SOCKET_NULL;
		}
#	if ENET_IPV6
		if (_socketV4 != ENET_SOCKET_NULL) {
			enet_socket_destroy(_socketV4);
			_socketV4 = ENET_SOCKET_NULL;
		}
#	endif
	}

	bool ServerDiscovery::StepClient(IServerObserver* observer)
	{
		if (_lastLocalRequestTime.GetSecondsSince() > 10) {
			_lastLocalRequestTime = TimeStamp::Now();
			// Asked over every address family the platform has, because a server reachable on one of them
			// is not reachable on the other - a server that answers both is folded back into one entry by
			// the observer (see ServerSelectSection::OnServerFound)
			SendLocalDiscoveryRequest(_socket, _localMulticastAddress, false);
#	if ENET_IPV6
			SendLocalDiscoveryRequest(_socketV4, _localBroadcastAddress, true);
#	endif
		}

		if (_lastOnlineRequestTime.GetSecondsSince() > 60) {
			_lastOnlineRequestTime = TimeStamp::Now();
			DownloadPublicServerList(observer);
		}

		ServerDescription discoveredServer{};
		bool found = ProcessLocalDiscoveryResponses(_socket, discoveredServer, 0, false);
#	if ENET_IPV6
		if (!found) {
			// A refused packet can leave fields behind it, and none of them belong to the next answer
			discoveredServer = {};
			found = ProcessLocalDiscoveryResponses(_socketV4, discoveredServer, 0, true);
		}
#	endif
		if (found) {
			observer->OnServerFound(Death::move(discoveredServer));
		}
		return found;
	}

	void ServerDiscovery::StepServer(NetworkManager* server)
	{
		_delayCount--;
		if (_delayCount > 0) {
			return;
		}
		_delayCount = 10;

		// Each address family is answered on its own, and throttled on its own: a client asking over
		// one of them must not swallow the answer a client on the other one is waiting for
		constexpr std::int32_t MaxRequestsPerStep = 64;
		for (std::int32_t i = 0; i < MaxRequestsPerStep && _localMulticastAddress.port != 0 && ProcessLocalDiscoveryRequests(_socket, 0, false); i++) {
			if (_lastLocalRequestTime.GetSecondsSince() > 15) {
				_lastLocalRequestTime = TimeStamp::Now();
				SendLocalDiscoveryResponse(_socket, _localMulticastAddress, server, false);
			}
		}
#	if ENET_IPV6
		for (std::int32_t i = 0; i < MaxRequestsPerStep && _localBroadcastAddress.port != 0 && ProcessLocalDiscoveryRequests(_socketV4, 0, true); i++) {
			if (_lastLocalRequestTimeV4.GetSecondsSince() > 15) {
				_lastLocalRequestTimeV4 = TimeStamp::Now();
				SendLocalDiscoveryResponse(_socketV4, _localBroadcastAddress, server, true);
			}
		}
#	endif

		if (_usePublicList && _lastOnlineRequestTime.GetSecondsSince() > 300) {
			_lastOnlineRequestTime = TimeStamp::Now();
			PublishToPublicServerList(server);
		}
	}

#	if defined(WITH_THREADS)
	void ServerDiscovery::OnClientThread(void* param)
	{
		ServerDiscovery* _this = static_cast<ServerDiscovery*>(param);
		// Marks the thread finished on every way out of here (the ad hoc arm below returns early), which is
		// what HasFinished() reports to a caller that cannot afford to join
		struct FinishedGuard {
			std::atomic<bool>& Finished;
			~FinishedGuard() { Finished.store(true, std::memory_order_release); }
		} finishedGuard{_this->_finished};

#if defined(DEATH_TARGET_PSP)
		if (NetworkManagerBase::IsAdhocMode()) {
			// In ad hoc mode there is no network to broadcast into and no internet to ask: the servers in reach
			// are the ad hoc groups the consoles hosting them created, and a scan of the air finds them. Each
			// group is listed as a server whose endpoint names the group and the host's MAC address (see
			// NetworkManagerBase::SetAdhocMode() for the form); the scan is a few seconds of radio work, so it
			// repeats at a leisurely pace.
			IServerObserver* adhocObserver = _this->_observer;
			while (_this->_observer != nullptr) {
				Backends::PspNetwork::AdhocGroup groups[16];
				std::int32_t count = Backends::PspNetwork::AdhocScan(groups, std::int32_t(arraySize(groups)));
				for (std::int32_t i = 0; i < count && _this->_observer != nullptr; i++) {
					char mac[Backends::PspNetwork::MacAddressStringLength + 1];
					Backends::PspNetwork::FormatMacAddress(groups[i].Mac, mac, sizeof(mac));

					ServerDescription desc{};
					desc.Name = groups[i].Name;
					desc.EndpointString = String(groups[i].Name) + "/"_s + mac;
					desc.Flags = 0x80000000u;	// Local
					desc.IsCompatible = true;
					adhocObserver->OnServerFound(Death::move(desc));
				}
				for (std::int32_t waited = 0; waited < 5000 && _this->_observer != nullptr; waited += 250) {
					Thread::Sleep(250);
				}
			}
			return;
		}

		// Nothing on this console has joined an access point yet, and the wait for one belongs on a thread
		// that is not the main one - which is this one. Held for as long as this thread looks for servers,
		// so the radio is up while the server list is open and goes down again when it is closed.
		Backends::PspNetwork::ScopedConnection connection;
#endif

		IServerObserver* observer = _this->_observer;

		_this->OpenSockets();

		while (_this->_observer != nullptr) {
			if (!_this->StepClient(observer)) {
				// No responses, sleep for a while
				Thread::Sleep(500);
			}
		}

		_this->CloseSockets();

		LOGD("Server discovery thread exited");
	}

	void ServerDiscovery::OnServerThread(void* param)
	{
		ServerDiscovery* _this = static_cast<ServerDiscovery*>(param);
		// Marks the thread finished on every way out of here (the ad hoc arm below returns early), which is
		// what HasFinished() reports to a caller that cannot afford to join
		struct FinishedGuard {
			std::atomic<bool>& Finished;
			~FinishedGuard() { Finished.store(true, std::memory_order_release); }
		} finishedGuard{_this->_finished};

#if defined(DEATH_TARGET_PSP)
		// Nothing on this console has joined an access point yet, and the wait for one belongs on a thread
		// that is not the main one - which is this one. Held for as long as this server is announced.
		Backends::PspNetwork::ScopedConnection connection;
#endif

		NetworkManager* server = _this->_server;

		_this->OpenSockets();

		while (_this->_server != nullptr) {
			_this->StepServer(server);
			Thread::Sleep(500);
		}

		_this->DelistFromPublicServerList(server);
		_this->CloseSockets();

		LOGD("Server discovery thread exited");
	}
#	endif

#endif

}

#endif