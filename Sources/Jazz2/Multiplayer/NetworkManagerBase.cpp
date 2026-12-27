#if defined(WITH_ONLINE_MULTIPLAYER)
#	define ENET_IMPLEMENTATION
#endif
#include "NetworkManagerBase.h"

#if defined(WITH_MULTIPLAYER)

#include "ConnectionLimiter.h"
#include "INetworkHandler.h"
#include "PacketTypes.h"
#include "../../nCine/Base/Algorithms.h"
#include <Threading/Thread.h>

#include <atomic>
#if defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_APPLE)
#	include <csignal>
#endif
#include <cstring>
#include <mutex>

#include <Environment.h>
#include <Containers/GrowableArray.h>
#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringStl.h>
#include <Containers/StringStlView.h>
#include <IO/FileSystem.h>

#if defined(WITH_ONLINE_MULTIPLAYER)
#	if defined(DEATH_TARGET_ANDROID)
#		include <enet/ifaddrs-android.h>
#	elif defined(DEATH_TARGET_SWITCH)
#		include <net/if.h>
#	elif defined(DEATH_TARGET_WINDOWS)
#		include <iphlpapi.h>
#	elif defined(DEATH_TARGET_PSP)
#		include <pspnet_apctl.h>
#		include <cerrno>
#		include <pspnet_inet.h>	// sceNetInetGetErrno()
#		include <pspthreadman.h>	// sceKernelChangeThreadPriority()
#		include "../../nCine/Backends/Psp/PspNetwork.h"
#	elif defined(DEATH_TARGET_VITA)
#		include <cerrno>
#		include <psp2/net/net.h>		// sceNetErrnoLoc()
#		include <psp2/net/netctl.h>
#	elif defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_WIIU)
#		include <unistd.h>		// gethostid()
#		include <arpa/inet.h>
#	elif defined(DEATH_TARGET_DOS)
#		include "../../nCine/Backends/Dos/DosNetwork.h"
#	elif !defined(DEATH_TARGET_EMSCRIPTEN)
#		include <ifaddrs.h>
#	endif
#endif

#if defined(WITH_WEBSOCKET)
#	if defined(DEATH_TARGET_EMSCRIPTEN)
#		define EM_WS_ERR_SECURITY -1001
#		define EM_WS_ERR_DOM -1002
#		define EM_WS_ERR_MALFORMED_URL -1003
#		define EM_WS_ERR_UNKNOWN -1004

// emscripten_websocket_new doesn't correctly catch exceptions in Emscripten 5.0.7, so this wrapper
// handles it and returns error codes instead of throwing, to avoid crashing the entire application
EM_JS(EMSCRIPTEN_WEBSOCKET_T, safe_websocket_new, (const EmscriptenWebSocketCreateAttributes* attrs), {
	try {
		return _emscripten_websocket_new(attrs);
	} catch (e) {
		if (e instanceof DOMException) {
			// SecurityError: ws:// from https://
			if (e.name == 'SecurityError') return -1001;
			return -1002;
		} else if (e instanceof SyntaxError) {
			// Malformed URL
			return -1003;
		} else {
			return -1004;
		}
	}
});
#	else
#		include <ixwebsocket/IXLogger.h>
#		include <ixwebsocket/IXNetSystem.h>
#	endif
#endif

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::Multiplayer
{
	bool NetworkManagerBase::_adhocMode = false;

	static std::atomic_int32_t _initializeCount{0};

#if defined(WITH_WEBSOCKET)
	static constexpr std::uint32_t WsPingIntervalMs = 10000;

	/** @brief Returns the current monotonic time in milliseconds */
	static DEATH_ALWAYS_INLINE std::uint64_t GetCurrentTimeMs()
	{
		return Environment::QueryUnbiasedInterruptTimeAsMs();
	}

	/** @brief Formats client data as a WebSocket sub-protocol string: "death-v0x<hex>" */
	static String MakeClientSubProtocol(std::uint32_t clientData)
	{
		return format("death-v0x{:x}", clientData);
	}

	/** @brief Parses client data from a sub-protocol string of the form "death-v0x<hex>" */
	static std::uint32_t ParseProtocolClientData(StringView protocol)
	{
		const StringView prefix = "death-v0x"_s;
		if (!protocol.hasPrefix(prefix)) {
			return 0;
		}

		StringView hexPart = protocol.exceptPrefix(prefix.size());
		if (hexPart.empty()) {
			return 0;
		}

		std::uint32_t result = 0;
		for (char c : hexPart) {
			int val = -1;
			if (c >= '0' && c <= '9') val = c - '0';
			else if (c >= 'a' && c <= 'f') val = c - 'a' + 10;
			else if (c >= 'A' && c <= 'F') val = c - 'A' + 10;
			else return 0;
			result = result * 16 + static_cast<std::uint32_t>(val);
		}
		return result;
	}

	/** @brief Extracts only the host[:port] from a WebSocket URL, stripping protocol prefix, path, and query string */
	static StringView ExtractHostFromWsUrl(StringView url)
	{
		if (url.hasPrefix("wss://"_s)) {
			url = url.exceptPrefix(6);
		} else if (url.hasPrefix("ws://"_s)) {
			url = url.exceptPrefix(5);
		}
		auto end = url.findAny("/?"_s).begin();
		return url.prefix(end);
	}

	/** @brief Converts a disconnect Reason to the corresponding WebSocket close code */
	static std::uint16_t ReasonToWsCloseCode(Reason reason)
	{
		switch (reason) {
			case Reason::Disconnected:
				return 1000;	// Normal Closure
			case Reason::Kicked:
				return 1008;	// Policy Violation
			default:
				return std::uint16_t(4000) + std::uint16_t(reason);
		}
	}

	/** @brief Converts a WebSocket close code back to a disconnect Reason */
	static Reason WsCloseCodeToReason(std::uint16_t code, bool wasConnected)
	{
		switch (code) {
			case 1000:	// Normal Closure
			case 1001:	// Going Away
				return Reason::Disconnected;
			case 1002:	// Protocol Error
			case 1003:	// Unsupported Data
			case 1007:	// Invalid Payload Data
			case 1010:	// Mandatory Extension
			case 1015:	// TLS Handshake Failed
				return Reason::ProtocolViolation;
			case 1008:	// Policy Violation
				return Reason::Kicked;
			case 1012:	// Service Restart
			case 1013:	// Try Again Later
				return Reason::ServerNotReady;
			default:
				if (code >= 4000 && code < std::uint16_t(4000 + std::uint32_t(Reason::Count))) {
					return Reason(code - 4000);
				}
				return (wasConnected ? Reason::ConnectionLost : Reason::ConnectionTimedOut);
		}
	}
#endif

	NetworkManagerBase::NetworkManagerBase()
		:
#if !defined(DEATH_TARGET_EMSCRIPTEN)
		_host(nullptr), _receivedBytes(0), _sentBytes(0), _hostFailures(0),
#	if defined(WITH_ONLINE_MULTIPLAYER)
		_connectIndex(0), _connectDeadline(0), _clientReason(Reason::Unknown),
#	endif
#endif
		_state(NetworkState::None), _handler(nullptr)
	{
		InitializeBackend();
	}

	NetworkManagerBase::~NetworkManagerBase()
	{
		Dispose();
		ReleaseBackend();
	}

	void NetworkManagerBase::CreateClient(INetworkHandler* handler, StringView endpoints, std::uint16_t defaultPort, std::uint32_t clientData)
	{
		if (_handler != nullptr) {
			LOGE("Multiplayer client already created");
			return;
		}

		_state = NetworkState::Connecting;
		_clientData = clientData;
		_handler = handler;

#if defined(WITH_ONLINE_MULTIPLAYER)
#	if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		StringView firstEndpoint = endpoints.prefix(endpoints.find('|').begin());
		String proto = MakeClientSubProtocol(clientData);

		EmscriptenWebSocketCreateAttributes attrs;
		emscripten_websocket_init_create_attributes(&attrs);
		attrs.url = firstEndpoint.data();
		attrs.protocols = proto.data();
		attrs.createOnMainThread = EM_TRUE;

		// emscripten_websocket_new doesn't correctly catches exceptions in Emscripten 5.0.7
		//_emWsSocket = emscripten_websocket_new(&attrs);
		_emWsSocket = safe_websocket_new(&attrs);
		if (_emWsSocket <= 0) {
			Reason reason;
			switch (_emWsSocket) {
				case EM_WS_ERR_SECURITY:
					LOGE("WebSocket connection to \"{}\" failed due to security error (e.g., \"ws://\" from \"https://\")", firstEndpoint);
					reason = Reason::SecurityPolicyViolation;
					break;
				case EM_WS_ERR_DOM:
					LOGE("WebSocket connection to \"{}\" failed due to DOM error (e.g., browser blocked the connection)", firstEndpoint);
					reason = Reason::SecurityPolicyViolation;
					break;
				case EM_WS_ERR_MALFORMED_URL:
					LOGE("WebSocket connection to \"{}\" failed due to malformed URL", firstEndpoint);
					reason = Reason::InvalidParameter;
					break;
				default:
					LOGE("WebSocket connection to \"{}\" failed due to unknown error", firstEndpoint);
					reason = Reason::Unknown;
					break;
			}

			OnPeerDisconnected({}, reason);
			_state = NetworkState::None;
			_handler = nullptr;
			return;
		}

		_emWsUrl = firstEndpoint;
		LOGI("Connecting to \"{}\"", _emWsUrl);

		emscripten_websocket_set_onopen_callback(_emWsSocket, this, OnEmWsOpen);
		emscripten_websocket_set_onmessage_callback(_emWsSocket, this, OnEmWsMessage);
		emscripten_websocket_set_onerror_callback(_emWsSocket, this, OnEmWsError);
		emscripten_websocket_set_onclose_callback(_emWsSocket, this, OnEmWsClose);
#	else
#		if defined(WITH_WEBSOCKET)
		// If the first endpoint looks like a WebSocket URL, use IXWebSocket client
		StringView firstEndpoint = endpoints.prefix(endpoints.find('|').begin());
		if (firstEndpoint.hasPrefix("ws://"_s) || firstEndpoint.hasPrefix("wss://"_s)) {
			LOGI("Connecting to \"{}\" via WebSocket transport", firstEndpoint);

			_wsClient = std::make_shared<ix::WebSocket>();
			_wsClient->setUrl(firstEndpoint);
			_wsClient->addSubProtocol(MakeClientSubProtocol(clientData));
			_wsClient->setExtraHeaders({
				{"User-Agent", "Jazz2 Resurrection"}
			});
			_wsClient->disableAutomaticReconnection();
			_wsClient->setOnMessageCallback([this, ws = _wsClient.get()](const ix::WebSocketMessagePtr& msg) {
				if (msg->type == ix::WebSocketMessageType::Open) {
					std::unique_lock<Spinlock> lock(_wsLock);
					_wsPeers.emplace(ws, WsPeerInfo{_wsClient, {}, 0});
					_wsPendingEvents.push_back({WsQueuedEvent::Type::Open, ws, {}, _clientData, 0});
				} else if (msg->type == ix::WebSocketMessageType::Close) {
					std::unique_lock<Spinlock> lock(_wsLock);
					_wsPeers.erase(ws);
					_wsPendingEvents.push_back({WsQueuedEvent::Type::Close, ws, {}, 0, msg->closeInfo.code});
				} else if (msg->type == ix::WebSocketMessageType::Message && msg->binary) {
					if (!msg->str.empty()) {
						std::unique_lock<Spinlock> lock(_wsLock);
						_wsPendingEvents.push_back({WsQueuedEvent::Type::Message, ws, msg->str, 0, 0});
					}
				} else if (msg->type == ix::WebSocketMessageType::Error) {
					LOGE("WebSocket transport error: {}", StringView{msg->errorInfo.reason});
					std::unique_lock<Spinlock> lock(_wsLock);
					_wsPendingEvents.push_back({WsQueuedEvent::Type::Close, ws, {}, 0, 0});
				}
			});
			_wsClient->start();
			_thread = Thread(NetworkManagerBase::OnClientWsThread, this);
			return;
		}
#		endif

		_desiredEndpoints.clear();

#		if defined(DEATH_TARGET_DOS)
		if (!Backends::DosNetwork::EnsureInitialized()) {
			OnPeerDisconnected({}, Reason::ConnectionLost);
			_state = NetworkState::None;
			_handler = nullptr;
			return;
		}
#		endif

#		if defined(DEATH_TARGET_PSP)
		if (_adhocMode) {
			// An ad hoc endpoint is "GROUP/MAC": the group is joined by the client thread before it connects
			// (see OnClientThread), the MAC address is the host's, which the ad hoc arm of the transport
			// resolves into an ENetAddress of its own (see enet_psp_set_adhoc)
			StringView firstEndpoint = endpoints.prefix(endpoints.find('|').begin());
			auto parts = firstEndpoint.partition('/');
			StringView group = (parts[1].empty() ? StringView{} : parts[0]);
			StringView mac = (parts[1].empty() ? parts[0] : parts[2]);
			_adhocGroup = group;
			ENetAddress addr = {};
			String nullTerminatedMac = String::nullTerminatedView(mac);
			if (enet_address_set_host(&addr, nullTerminatedMac.data()) == 0) {
				addr.port = defaultPort;
				_desiredEndpoints.push_back(Death::move(addr));
			} else {
				LOGW("Failed to parse specified ad hoc endpoint \"{}\"", firstEndpoint);
			}
			endpoints = {};
		}
#		endif

#		if defined(DEATH_TARGET_ANDROID)
		std::int32_t ifidx = 0;
		struct ifaddrs* ifaddr;
		struct ifaddrs* ifa;
		if (getifaddrs(&ifaddr) == 0) {
			for (ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
				if (ifa->ifa_addr != nullptr && (ifa->ifa_addr->sa_family == AF_INET || ifa->ifa_addr->sa_family == AF_INET6) &&
					(ifa->ifa_flags & IFF_UP)) {
					ifidx = if_nametoindex(ifa->ifa_name);
					if (ifidx > 0) {
						LOGI("Using {} interface \"{}\" ({})", ifa->ifa_addr->sa_family == AF_INET6
							? "IPv6" : "IPv4", ifa->ifa_name, ifidx);
						break;
					}
				}
			}
			freeifaddrs(ifaddr);
		}
		if (ifidx == 0) {
			LOGI("No suitable network interface found");
			ifidx = if_nametoindex("wlan0");
		}
#		else
		std::int32_t ifidx = 0;
#		endif

		// Each one is tried for a few seconds, a server found on the local network can announce any number of them
		constexpr std::size_t MaxEndpoints = 16;
		while (endpoints && _desiredEndpoints.size() < MaxEndpoints) {
			auto p = endpoints.partition('|');
			if (p[0]) {
				StringView address; std::uint16_t port;
				if (TrySplitAddressAndPort(p[0], address, port)) {
#		if !ENET_IPV6
					// A server advertises every address it has, IPv6 ones included, and this build cannot even
					// parse those - so they are passed over quietly rather than reported as a failure every time
					if (address.contains(':')) {
						LOGD("Skipping IPv6 endpoint \"{}\", not supported on this platform", address);
						endpoints = p[2];
						continue;
					}
#		endif
					AddResolvedEndpoints(address, (port != 0 ? port : defaultPort), ifidx);
				} else {
					LOGW("Failed to parse specified endpoint \"{}\"", p[0]);
				}
			}

			endpoints = p[2];
		}

		// Everything above runs on the calling thread, name resolution included, and none of it says so in the
		// log unless it fails - so a run that stops between "Preparing connection" and the client thread's
		// first line cannot be told apart without this
		LOGD("Resolved {} endpoint(s), starting the client thread", _desiredEndpoints.size());

		_connectIndex = 0;
		_clientReason = Reason::ConnectionTimedOut;

		// With WITH_POLLED_NETWORKING the connection is advanced by Poll() instead
#		if !defined(WITH_POLLED_NETWORKING)
		_thread = Thread(NetworkManagerBase::OnClientThread, this);
		if (!_thread) {
			// Nobody would report this connection's fate otherwise - the client thread is what does, and it
			// never ran. Seen on the PSP, whose thread-stack pool ran out (see Thread::Run()); the handler
			// tears the manager down and shows the failure, the way it does for a connection that timed out.
			LOGE("[MP] Cannot start the client thread, the connection to \"{}\" is abandoned", endpoints);
			_state = NetworkState::None;
			OnPeerDisconnected({}, Reason::ConnectionTimedOut);
		}
#		endif
#	endif
#else
		// Online multiplayer (transport) is not compiled into this build
		LOGE("Online multiplayer is not available in this build");
		_state = NetworkState::None;
		_handler = nullptr;
#endif
	}

#if !defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_ONLINE_MULTIPLAYER)
	std::int32_t NetworkManagerBase::AddResolvedEndpoints(StringView host, std::uint16_t port, std::int32_t ifidx)
	{
		String nullTerminatedHost = String::nullTerminatedView(host);

		// enet_address_set_host() stops at the first address the resolver answers with, so a domain name that
		// has both an A and an AAAA record - or several A records - would reach the client as a single
		// endpoint, and the connection would fail if that one address happened to be unreachable although
		// another address of the same server would have worked. This walks the whole answer instead, and
		// every address becomes an endpoint of its own for the client thread to try in turn.
		struct addrinfo hints;
		std::memset(&hints, 0, sizeof(hints));
		hints.ai_family = AF_UNSPEC;
		// Without it the resolver answers once per socket type, so every address would arrive two or three times
		hints.ai_socktype = SOCK_DGRAM;

		struct addrinfo* resultList = nullptr;
		std::int32_t r = getaddrinfo(nullTerminatedHost.data(), nullptr, &hints, &resultList);
		if (r != 0) {
			LOGW("Failed to resolve specified address \"{}\" with error {}", nullTerminatedHost, r);
			return 0;
		}

		// The answer is walked once per address family instead of in the order the resolver returned it, so that
		// every IPv6 address of the name becomes an endpoint before any of its IPv4 ones - the resolver's own
		// order is only a hint, and the cap below would otherwise be spent on whichever family happened to come
		// back first
#	if ENET_IPV6
		constexpr std::int32_t FamilyOrder[] = { AF_INET6, AF_INET };
#	else
		constexpr std::int32_t FamilyOrder[] = { AF_INET };
#	endif

		std::int32_t added = 0, usable = 0;
		for (std::int32_t family : FamilyOrder) {
			for (struct addrinfo* result = resultList; result != nullptr && added < MaxAddressesPerHost; result = result->ai_next) {
				if (result->ai_family != family || result->ai_addr == nullptr ||
					(std::size_t)result->ai_addrlen < sizeof(struct sockaddr_in)) {
					continue;
				}

				ENetAddress addr = {};
#	if ENET_IPV6
				if (family == AF_INET) {
					// The transport carries IPv4 addresses in their IPv4-mapped form, the way ENet's own resolver does
					enet_inaddr_map4to6(((struct sockaddr_in*)result->ai_addr)->sin_addr, &addr.host);
				} else if ((std::size_t)result->ai_addrlen >= sizeof(struct sockaddr_in6)) {
					std::memcpy(&addr.host, &((struct sockaddr_in6*)result->ai_addr)->sin6_addr, sizeof(struct in6_addr));
					addr.sin6_scope_id = (std::uint16_t)((struct sockaddr_in6*)result->ai_addr)->sin6_scope_id;
				} else {
					continue;
				}
				if (addr.sin6_scope_id == 0) {
					addr.sin6_scope_id = (std::uint16_t)ifidx;
				}
#	else
				addr.host = ((struct sockaddr_in*)result->ai_addr)->sin_addr.s_addr;
#	endif
				addr.port = port;
				usable++;

				// The same address can come back more than once, and each duplicate would cost the client thread
				// another connection attempt with the full timeout behind it. Endpoints resolved earlier in this
				// connection are compared too, because a server is usually listed under both its name and its address.
				bool isDuplicate = false;
				for (const auto& existing : _desiredEndpoints) {
					if (existing.port == addr.port && enet_host_equal(existing.host, addr.host)
#	if ENET_IPV6
						&& existing.sin6_scope_id == addr.sin6_scope_id
#	endif
					) {
						isDuplicate = true;
						break;
					}
				}
				if (!isDuplicate) {
					_desiredEndpoints.push_back(addr);
					added++;
				}
			}

			if (added >= MaxAddressesPerHost) {
				break;
			}
		}

		freeaddrinfo(resultList);

		if (usable == 0) {
			// Every answer was of an address family this build cannot carry, which is not the same as the
			// name not resolving - and unlike a duplicate, it leaves nothing of the endpoint behind
			LOGW("Specified address \"{}\" resolved to no usable address", nullTerminatedHost);
		} else {
			LOGD("Resolved \"{}\" to {} address(es), {} of them new", nullTerminatedHost, usable, added);
		}
		return added;
	}
#endif

	bool NetworkManagerBase::CreateServer(INetworkHandler* handler, std::uint16_t port)
	{
#if !defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_ONLINE_MULTIPLAYER)
		if (_handler != nullptr) {
			return false;
		}

#	if defined(DEATH_TARGET_DOS)
		if (!Backends::DosNetwork::EnsureInitialized()) {
			return false;
		}
#	endif

		ENetAddress addr = {};
		addr.host = ENET_HOST_ANY;
		addr.port = port;

		_host = enet_host_create(&addr, MaxPeerCount, (std::size_t)NetworkChannel::Count, 0, 0);
		if (_host == nullptr) {
			// Not an assertion, which is compiled out without DEATH_TRACE - the port is taken by another server most likely,
			// and the network thread would be started on no host at all
			LOGE("Failed to create a server on port {}", port);
			return false;
		}
		ConfigureServerHost(_host);

		_hostFailures = 0;
		_handler = handler;
		_state = NetworkState::Listening;
		_connectedPeers.reserve(16);
#	if !defined(WITH_POLLED_NETWORKING)
		_thread = Thread(NetworkManagerBase::OnServerThread, this);
#	endif
		return true;
#else
		// Creating a server requires the online transport (not available on Emscripten or in local-only builds)
		return false;
#endif
	}

	void NetworkManagerBase::CreateLocalSession(INetworkHandler* handler)
	{
		// No socket is bound and no background thread is started; the manager just reports a local session state
		_state = NetworkState::Local;
		_handler = handler;
	}

	void NetworkManagerBase::Dispose()
	{
#if defined(WITH_ONLINE_MULTIPLAYER)
#	if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		if (_emWsSocket <= 0) {
			return;
		}
		if (_emWsPingTimerId != 0) {
			emscripten_clear_timeout(_emWsPingTimerId);
			_emWsPingTimerId = 0;
		}
		EMSCRIPTEN_WEBSOCKET_T socket = _emWsSocket;
		bool wasConnected = (_state == NetworkState::Connected);
		_emWsSocket = 0;
		_emWsRtt = 0;
		_state = NetworkState::None;
		// Delete before calling OnPeerDisconnected to prevent any callbacks firing
		emscripten_websocket_close(socket, 1000, "Client disconnecting");
		emscripten_websocket_delete(socket);
		if (wasConnected) {
			OnPeerDisconnected(Peer::FromWebSocket(1), Reason::Disconnected);
		}
#	else
#		if defined(WITH_POLLED_NETWORKING)
		// A client still resolving its first endpoint has no host yet, but its connection is running already
		if (_host == nullptr && _state != NetworkState::Connecting) {
			return;
		}
#		endif

		NetworkState prevState = _state;
		_state = NetworkState::None;
#		if defined(WITH_POLLED_NETWORKING)
		if (prevState == NetworkState::Listening) {
			FinishServer();
		} else {
			FinishClient();
		}
#		else
		static_cast<void>(prevState);
		// Also after the connection is over, the thread may still be finishing
		if (_thread) {
			_thread.Join();
		}
#		endif

		_host = nullptr;
#		if defined(DEATH_TARGET_PSP)
		if (_adhocMode) {
			// The group ends with the session it carried; the WLAN stays in ad hoc mode until the mode is switched
			Backends::PspNetwork::AdhocLeaveGroup();
		}
#		endif
#	endif
#endif

		_handler = nullptr;
	}

	void NetworkManagerBase::Poll()
	{
#if defined(WITH_POLLED_NETWORKING)
#	if defined(DEATH_TARGET_DOS)
		Backends::DosNetwork::Update();
#	endif
		switch (_state) {
			case NetworkState::Listening:
				if (_host != nullptr && !ServiceServer()) {
					FinishServer();
				}
				break;
			case NetworkState::Connecting:
			case NetworkState::Connected:
				if (!ServiceClient(0)) {
					FinishClient();
				}
				break;
			default:
				break;
		}
#endif
	}

	void NetworkManagerBase::Flush()
	{
#if defined(WITH_POLLED_NETWORKING)
		if (_host != nullptr) {
			enet_host_flush(_host);
		}
#endif
	}

	bool NetworkManagerBase::SetAdhocMode(bool enabled)
	{
#if defined(DEATH_TARGET_PSP) && defined(WITH_ONLINE_MULTIPLAYER)
		if (enabled == _adhocMode) {
			return true;
		}
		if (enabled) {
			if (!Backends::PspNetwork::AdhocBegin()) {
				return false;
			}
		} else {
			Backends::PspNetwork::AdhocEnd();
		}
		_adhocMode = enabled;
		// Sockets created from now on are PDP sockets (or BSD ones again); the existing ones are unaffected
		enet_psp_set_adhoc(enabled ? 1 : 0);
		return true;
#else
		return !enabled;
#endif
	}

	bool NetworkManagerBase::IsAdhocMode()
	{
		return _adhocMode;
	}

	NetworkState NetworkManagerBase::GetState() const
	{
		return _state;
	}

	std::uint32_t NetworkManagerBase::GetRoundTripTimeMs() const
	{
#if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		return _emWsRtt;
#elif !defined(WITH_ONLINE_MULTIPLAYER)
		return 0;
#else
		// Guard against the network thread erasing _connectedPeers (disconnect) while the UI polls the RTT
		std::unique_lock<Spinlock> lock(_lock);
		if (_state == NetworkState::Connected && !_connectedPeers.empty()) {
#	if defined(WITH_WEBSOCKET)
			if DEATH_UNLIKELY(_connectedPeers[0].IsWebSocket()) {
				return _wsRtt.load(std::memory_order_relaxed);
			}
#	endif
			return _connectedPeers[0]._enet->roundTripTime;
		}
		return 0;
#endif
	}

	std::uint32_t NetworkManagerBase::GetRoundTripTimeMs(const Peer& peer) const
	{
#if defined(DEATH_TARGET_EMSCRIPTEN) || !defined(WITH_ONLINE_MULTIPLAYER)
		return 0;
#else
#	if defined(WITH_WEBSOCKET)
		if DEATH_UNLIKELY(peer.IsWebSocket()) {
			std::unique_lock<Spinlock> lock(_wsLock);
			auto it = _wsPeers.find(peer._ws);
			if DEATH_LIKELY(it != _wsPeers.end()) {
				return it->second.rtt;
			}
			return 0;
		}
#	endif
		std::unique_lock<Spinlock> lock(_lock);
		return (IsPeerOfHost(peer) ? peer._enet->roundTripTime : 0);
#endif
	}

	std::size_t NetworkManagerBase::GetUndeliveredBytes(const Peer& peer) const
	{
#if defined(DEATH_TARGET_EMSCRIPTEN) || !defined(WITH_ONLINE_MULTIPLAYER)
		return 0;
#else
#	if defined(WITH_WEBSOCKET)
		if DEATH_UNLIKELY(peer.IsWebSocket()) {
			auto ws = FindWsPeer(peer._ws);
			return (ws != nullptr ? ws->bufferedAmount() : 0);
		}
#	endif
		std::unique_lock<Spinlock> lock(_lock);
		if (!IsPeerOfHost(peer)) {
			return 0;
		}
		std::size_t size = 0;
		for (ENetList* list : { &peer._enet->outgoingReliableCommands, &peer._enet->sentReliableCommands }) {
			for (ENetListIterator it = enet_list_begin(list); it != enet_list_end(list); it = enet_list_next(it)) {
				size += ((ENetOutgoingCommand*)it)->fragmentLength;
			}
		}
		return size;
#endif
	}

	void NetworkManagerBase::GetTraffic(std::uint64_t& receivedBytes, std::uint64_t& sentBytes) const
	{
#if defined(DEATH_TARGET_EMSCRIPTEN)
		receivedBytes = 0;
		sentBytes = 0;
#else
		std::unique_lock lock(_lock);
		receivedBytes = _receivedBytes;
		sentBytes = _sentBytes;
#endif
	}

	bool NetworkManagerBase::GetConnectionStatistics(ConnectionStatistics& stats) const
	{
		stats.RoundTripTimeVarianceMs = -1;
		stats.PacketLoss = -1.0f;
#if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		stats.RoundTripTimeMs = _emWsRtt;
		return (_emWsRtt > 0);
#elif !defined(WITH_ONLINE_MULTIPLAYER)
		stats.RoundTripTimeMs = 0;
		return false;
#else
		// The same guard as GetRoundTripTimeMs(), the network thread can erase the peer in the meantime
		std::unique_lock<Spinlock> lock(_lock);
		if (_state != NetworkState::Connected || _connectedPeers.empty()) {
			stats.RoundTripTimeMs = 0;
			return false;
		}
#	if defined(WITH_WEBSOCKET)
		if DEATH_UNLIKELY(_connectedPeers[0].IsWebSocket()) {
			stats.RoundTripTimeMs = _wsRtt.load(std::memory_order_relaxed);
			return true;
		}
#	endif
		const ENetPeer* peer = _connectedPeers[0]._enet;
		stats.RoundTripTimeMs = peer->roundTripTime;
		stats.RoundTripTimeVarianceMs = std::int32_t(peer->roundTripTimeVariance);
		stats.PacketLoss = float(peer->packetLoss) * 100.0f / float(ENET_PEER_PACKET_LOSS_SCALE);
		return true;
#endif
	}

	Array<String> NetworkManagerBase::GetServerEndpoints() const
	{
#if defined(DEATH_TARGET_EMSCRIPTEN) || !defined(WITH_ONLINE_MULTIPLAYER)
		// Creating a server is not supported on Emscripten
		return {};
#else
		Array<String> result;

		// _host and _connectedPeers are torn down by the network thread under _lock
		std::unique_lock lock(_lock);

		if (_state == NetworkState::Listening && _host != nullptr) {
			std::uint16_t port = _host->address.port;
#	if !defined(DEATH_TARGET_SWITCH)
			// Asking the system takes a few milliseconds, the network thread doesn't have to wait for it
			lock.unlock();
#	endif
#	if defined(DEATH_TARGET_SWITCH)
			struct ifconf ifc;
			struct ifreq ifr[8];
			ifc.ifc_len = sizeof(ifr);
			ifc.ifc_req = ifr;

			if (ioctl(_host->socket, SIOCGIFCONF, &ifc) >= 0) {
				std::int32_t count = ifc.ifc_len / sizeof(struct ifreq);
				LOGI("Found {} interfaces:", count);
				for (std::int32_t i = 0; i < count; i++) {
					if (ifr[i].ifr_addr.sa_family == AF_INET) { // IPv4
						auto* addrPtr = &((struct sockaddr_in*)&ifr[i].ifr_addr)->sin_addr;
						String addressString = AddressToString(*addrPtr, port);
						LOGI(" -\t{}: {}", ifr[i].ifr_name, addressString);
						if (!addressString.empty() && !addressString.hasPrefix("127.0.0.1:"_s)) {
							arrayAppend(result, Death::move(addressString));
						}
					}
#		if ENET_IPV6
					else if (ifr[i].ifr_addr.sa_family == AF_INET6) { // IPv6
						auto* addrPtr = &((struct sockaddr_in6*)&ifr[i].ifr_addr)->sin6_addr;
						//auto scopeId = ((struct sockaddr_in6*)&ifr[i].ifr_addr)->sin6_scope_id;
						String addressString = AddressToString(*addrPtr, /*scopeId*/0, port);
						LOGI(" -\t{}: {}", ifr[i].ifr_name, addressString);
						if (!addressString.empty() && !addressString.hasPrefix("[::1]:"_s)) {
							arrayAppend(result, Death::move(addressString));
						}
					}
#		endif
				}
			} else {
				LOGW("Failed to get server endpoints");
			}
#	elif defined(DEATH_TARGET_WINDOWS)
			ULONG bufferSize = 0;
			::GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, NULL, NULL, &bufferSize);
			std::unique_ptr<std::uint8_t[]> buffer = std::make_unique<std::uint8_t[]>(bufferSize);
			auto* adapterAddresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.get());

			if (::GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_PREFIX, NULL, adapterAddresses, &bufferSize) == NO_ERROR) {
				for (auto* adapter = adapterAddresses; adapter != NULL; adapter = adapter->Next) {
					for (auto* address = adapter->FirstUnicastAddress; address != NULL; address = address->Next) {
						String addressString;
						if (address->Address.lpSockaddr->sa_family == AF_INET) { // IPv4
							auto* addrPtr = &((struct sockaddr_in*)address->Address.lpSockaddr)->sin_addr;
							String addressString = AddressToString(*addrPtr, port);
							if (!addressString.empty() && !addressString.hasPrefix("127.0.0.1:"_s)) {
								arrayAppend(result, Death::move(addressString));
							}
						}
#		if ENET_IPV6
						else if (address->Address.lpSockaddr->sa_family == AF_INET6) { // IPv6
							auto* addrPtr = &((struct sockaddr_in6*)address->Address.lpSockaddr)->sin6_addr;
							//auto scopeId = ((struct sockaddr_in6*)address->Address.lpSockaddr)->sin6_scope_id;
							String addressString = AddressToString(*addrPtr, /*scopeId*/0, port);
							if (!addressString.empty() && !addressString.hasPrefix("[::1]:"_s)) {
								arrayAppend(result, Death::move(addressString));
							}
						}
#		endif
						else {
							// Unsupported address family
						}
					}
				}
			} else {
				LOGW("Failed to get server endpoints");
			}
#	elif defined(DEATH_TARGET_VITA)
			// Same as on the PSP below - there is no interface list to walk, and the one address the stack
			// has is reported already formatted, here by sceNetCtlInetGetInfo()
			SceNetCtlInfo info;
			struct in_addr vitaAddr;
			if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &info) == 0 &&
				inet_aton(info.ip_address, &vitaAddr) == 1) {
				String addressString = AddressToString(vitaAddr, port);
				LOGI("Found 1 interface:");
				LOGI(" -\t{}", addressString);
				if (!addressString.empty() && !addressString.hasPrefix("127.0.0.1:"_s)) {
					arrayAppend(result, Death::move(addressString));
				}
			} else {
				LOGW("Failed to get server endpoints");
			}
#	elif defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_DOS)
			// The same single address as on the two Sony handhelds - libctru has no interface list either, and
			// reports the one address the WLAN got as gethostid() (0.0.0.0 while the console is offline); wut
			// on the Wii U is the same, its gethostid() asks nn::ac for the assigned address, and so does Watt-32
			struct in_addr ctrAddr;
			ctrAddr.s_addr = std::uint32_t(::gethostid());
			if (ctrAddr.s_addr != 0 && ctrAddr.s_addr != INADDR_NONE) {
				String addressString = AddressToString(ctrAddr, port);
				LOGI("Found 1 interface:");
				LOGI(" -\t{}", addressString);
				if (!addressString.empty() && !addressString.hasPrefix("127.0.0.1:"_s)) {
					arrayAppend(result, Death::move(addressString));
				}
			} else {
				LOGW("Failed to get server endpoints");
			}
#	elif defined(DEATH_TARGET_PSP)
			if (_adhocMode) {
				// In ad hoc mode the console is reached by its MAC address, in the group named after the server
				std::uint8_t mac[6];
				char macString[Backends::PspNetwork::MacAddressStringLength + 1];
				if (Backends::PspNetwork::GetMacAddress(mac)) {
					Backends::PspNetwork::FormatMacAddress(mac, macString, sizeof(macString));
					String addressString = format("{}:{}", macString, port);
					LOGI("Found 1 interface (ad hoc):");
					LOGI(" -\t{}", addressString);
					arrayAppend(result, Death::move(addressString));
				} else {
					LOGW("Failed to get server endpoints");
				}
				return result;
			}
			// There is no interface list to walk on this console: the stack has exactly one address, the one
			// the access point handed out, and sceNetApctlGetInfo() reports it already formatted
			union SceNetApctlInfo info;
			struct in_addr addr;
			if (sceNetApctlGetInfo(PSP_NET_APCTL_INFO_IP, &info) == 0 && inet_aton(info.ip, &addr) == 1) {
				String addressString = AddressToString(addr, port);
				LOGI("Found 1 interface:");
				LOGI(" -\t{}", addressString);
				if (!addressString.empty() && !addressString.hasPrefix("127.0.0.1:"_s)) {
					arrayAppend(result, Death::move(addressString));
				}
			} else {
				LOGW("Failed to get server endpoints");
			}
#	else
			struct ifaddrs* ifAddrStruct = nullptr;
			if (getifaddrs(&ifAddrStruct) == 0) {
				for (struct ifaddrs* ifa = ifAddrStruct; ifa != nullptr; ifa = ifa->ifa_next) {
					if (ifa->ifa_addr == nullptr) {
						continue;
					}

					if (ifa->ifa_addr->sa_family == AF_INET) { // IPv4
						auto* addrPtr = &((struct sockaddr_in*)ifa->ifa_addr)->sin_addr;
						String addressString = AddressToString(*addrPtr, port);
						if (!addressString.empty() && !addressString.hasPrefix("127.0.0.1:"_s)) {
							arrayAppend(result, Death::move(addressString));
						}
					}
#		if ENET_IPV6
					else if (ifa->ifa_addr->sa_family == AF_INET6) { // IPv6
						auto* addrPtr = &((struct sockaddr_in6*)ifa->ifa_addr)->sin6_addr;
						//auto scopeId = ((struct sockaddr_in6*)ifa->ifa_addr)->sin6_scope_id;
						String addressString = AddressToString(*addrPtr, /*scopeId*/0, port);
						if (!addressString.empty() && !addressString.hasPrefix("[::1]:"_s)) {
							arrayAppend(result, Death::move(addressString));
						}
					}
#		endif
				}
				freeifaddrs(ifAddrStruct);
			} else {
				LOGW("Failed to get server endpoints");
			}
#	endif
		} else {
			if (!_connectedPeers.empty()
#	if defined(WITH_WEBSOCKET)
				&& !_connectedPeers[0].IsWebSocket()
#	endif
			) {
				String addressString = AddressToString(_connectedPeers[0]._enet->address, true);
				if (!addressString.empty() && !addressString.hasPrefix("[::1]:"_s)) {
					arrayAppend(result, Death::move(addressString));
				}
			}
		}

		return result;
#endif
	}

	std::uint16_t NetworkManagerBase::GetServerPort() const
	{
#if defined(DEATH_TARGET_EMSCRIPTEN) || !defined(WITH_ONLINE_MULTIPLAYER)
		// Creating a server is not supported on Emscripten
		return 0;
#else
		// _host and _connectedPeers are torn down by the network thread under _lock
		std::unique_lock lock(_lock);
		if (_state == NetworkState::Listening && _host != nullptr) {
			return _host->address.port;
		} else if (!_connectedPeers.empty()
#	if defined(WITH_WEBSOCKET)
			&& !_connectedPeers[0].IsWebSocket()
#	endif
		) {
			return _connectedPeers[0]._enet->address.port;
		} else {
			return 0;
		}
#endif
	}

	void NetworkManagerBase::SendTo(const Peer& peer, NetworkChannel channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		if DEATH_UNLIKELY(_state == NetworkState::Local) {
			// Local session has no peers to send to
			return;
		}
#if defined(WITH_ONLINE_MULTIPLAYER)
#	if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		if DEATH_LIKELY(_emWsSocket > 0) {
			SmallVector<std::uint8_t, 128> buf(1 + data.size());
			buf[0] = packetType;
			if (!data.empty()) {
				std::memcpy(buf.data() + 1, data.data(), data.size());
			}
			emscripten_websocket_send_binary(_emWsSocket, buf.data(), buf.size());
		}
#	else
#		if defined(WITH_WEBSOCKET)
		// An empty peer has no ENet handle either, it stands for the server the client is connected to (see below)
		if DEATH_UNLIKELY(peer && peer.IsWebSocket()) {
			SendToWsPeer(peer._ws, packetType, data);
			return;
		}
#		endif

		enet_uint32 flags;
		if (channel == NetworkChannel::Main) {
			flags = ENET_PACKET_FLAG_RELIABLE;
		} else {
			flags = ENET_PACKET_FLAG_UNSEQUENCED;
		}

		ENetPacket* packet = enet_packet_create(packetType, data.data(), data.size(), flags);

		bool success = false;
		{
			// The target is resolved under the lock too, so the network thread can't tear down
			// _connectedPeers/_host between the check and the send
			std::unique_lock lock(_lock);
			ENetPeer* target;
			if (peer == nullptr) {
				target = (_state == NetworkState::Connected && !_connectedPeers.empty()
#		if defined(WITH_WEBSOCKET)
					&& !_connectedPeers[0].IsWebSocket()
#		endif
					? _connectedPeers[0]._enet : nullptr);
			} else {
				target = (IsPeerOfHost(peer) ? peer._enet : nullptr);
			}
			if DEATH_LIKELY(target != nullptr) {
				success = enet_peer_send(target, std::uint8_t(channel), packet) >= 0;
			}
		}

		if DEATH_UNLIKELY(!success) {
			enet_packet_destroy(packet);
		}
#	endif
#endif
	}

	void NetworkManagerBase::SendTo(Function<bool(const Peer&)>&& predicate, NetworkChannel channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		if DEATH_UNLIKELY(_state == NetworkState::Local) {
			// Local session has no peers to send to
			return;
		}
#if defined(WITH_ONLINE_MULTIPLAYER)
#	if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		if DEATH_LIKELY(_emWsSocket > 0) {
			Peer serverPeer = Peer::FromWebSocket(1);
			if (predicate(serverPeer)) {
				SmallVector<std::uint8_t, 128> buffer(1 + data.size());
				buffer[0] = packetType;
				if (!data.empty()) {
					std::memcpy(buffer.data() + 1, data.data(), data.size());
				}
				emscripten_websocket_send_binary(_emWsSocket, buffer.data(), buffer.size());
			}
		}
#	else
		enet_uint32 flags;
		if (channel == NetworkChannel::Main) {
			flags = ENET_PACKET_FLAG_RELIABLE;
		} else {
			flags = ENET_PACKET_FLAG_UNSEQUENCED;
		}

		// The predicate is evaluated without holding _lock - predicates commonly call GetPeerDescriptor(),
		// which takes the derived class lock, and holding _lock across that would invert the lock order
		// against callers that hold the derived lock while sending/kicking (deadlock with spinlocks)
		SmallVector<Peer, 16> targets;
		{
			std::unique_lock lock(_lock);
			targets.assign(_connectedPeers.begin(), _connectedPeers.end());
		}

		SmallVector<Peer, 16> enetTargets;
#		if defined(WITH_WEBSOCKET)
		SmallVector<ix::WebSocket*, 16> wsTargets;
#		endif
		for (const Peer& p : targets) {
			if (predicate(p)) {
#		if defined(WITH_WEBSOCKET)
				if DEATH_UNLIKELY(p.IsWebSocket()) {
					wsTargets.push_back(p._ws);
				} else
#		endif
				{
					enetTargets.push_back(p);
				}
			}
		}

		ENetPacket* enetPacket = nullptr;
		bool enetPacketSent = false;
		if (!enetTargets.empty()) {
			std::unique_lock lock(_lock);
			for (const Peer& p : enetTargets) {
				// Re-check the peer is still connected - it may have been torn down while the predicate ran unlocked
				bool stillConnected = false;
				for (const Peer& c : _connectedPeers) {
					if (c == p) {
						stillConnected = true;
						break;
					}
				}
				if DEATH_UNLIKELY(!stillConnected) {
					continue;
				}
				if DEATH_UNLIKELY(enetPacket == nullptr) {
					enetPacket = enet_packet_create(packetType, data.data(), data.size(), flags);
				}
				if DEATH_LIKELY(enet_peer_send(p._enet, std::uint8_t(channel), enetPacket) >= 0) {
					enetPacketSent = true;
				}
			}
		}

		if (enetPacket != nullptr && !enetPacketSent) {
			enet_packet_destroy(enetPacket);
		}

#		if defined(WITH_WEBSOCKET)
		if (!wsTargets.empty()) {
			std::string wsPacket(1 + data.size(), '\0');
			wsPacket[0] = (char)packetType;
			if (!data.empty()) {
				std::memcpy(&wsPacket[1], data.data(), data.size());
			}
			for (ix::WebSocket* ws : wsTargets) {
				if (auto socket = FindWsPeer(ws)) {
					SendToWs(*socket, wsPacket);
				}
			}
		}
#		endif
#	endif
#endif
	}

	void NetworkManagerBase::SendTo(AllPeersT, NetworkChannel channel, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		if DEATH_UNLIKELY(_state == NetworkState::Local) {
			// Local session has no peers to send to
			return;
		}
#if defined(WITH_ONLINE_MULTIPLAYER)
#	if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		if DEATH_LIKELY(_emWsSocket > 0) {
			SmallVector<std::uint8_t, 128> buffer(1 + data.size());
			buffer[0] = packetType;
			if (!data.empty()) {
				std::memcpy(buffer.data() + 1, data.data(), data.size());
			}
			emscripten_websocket_send_binary(_emWsSocket, buffer.data(), buffer.size());
		}
#	else
		enet_uint32 flags;
		if (channel == NetworkChannel::Main) {
			flags = ENET_PACKET_FLAG_RELIABLE;
		} else {
			flags = ENET_PACKET_FLAG_UNSEQUENCED;
		}

		ENetPacket* enetPacket = nullptr;
		bool enetPacketSent = false;
#		if defined(WITH_WEBSOCKET)
		SmallVector<ix::WebSocket*, 16> wsTargets;
#		endif

		{
			std::unique_lock lock(_lock);
			for (const Peer& p : _connectedPeers) {
#		if defined(WITH_WEBSOCKET)
				if DEATH_UNLIKELY(p.IsWebSocket()) {
					wsTargets.push_back(p._ws);
				} else
#		endif
				{
					if DEATH_UNLIKELY(enetPacket == nullptr) {
						enetPacket = enet_packet_create(packetType, data.data(), data.size(), flags);
					}
					if DEATH_LIKELY(enet_peer_send(p._enet, std::uint8_t(channel), enetPacket) >= 0) {
						enetPacketSent = true;
					}
				}
			}
		}

		if (enetPacket != nullptr && !enetPacketSent) {
			enet_packet_destroy(enetPacket);
		}

#		if defined(WITH_WEBSOCKET)
		if (!wsTargets.empty()) {
			std::string wsPacket(1 + data.size(), '\0');
			wsPacket[0] = (char)packetType;
			if (!data.empty()) {
				std::memcpy(&wsPacket[1], data.data(), data.size());
			}
			for (ix::WebSocket* ws : wsTargets) {
				if (auto socket = FindWsPeer(ws)) {
					SendToWs(*socket, wsPacket);
				}
			}
		}
#		endif
#	endif
#endif
	}

	void NetworkManagerBase::Kick(const Peer& peer, Reason reason)
	{
		if DEATH_UNLIKELY(_state == NetworkState::Local) {
			// Local session has no peers to kick
			return;
		}
#if defined(WITH_ONLINE_MULTIPLAYER)
#	if !defined(DEATH_TARGET_EMSCRIPTEN)
		if (peer && _state == NetworkState::Listening) {
			// Remembered until the peer is gone, because the disconnect doesn't bring the reason back
			// (see TakeKickReason()) - the first kick counts, as that's the one the peer is told about
			std::unique_lock lock(_lock);
			bool alreadyKicked = false;
			for (const KickedPeer& kicked : _kickedPeers) {
				if (kicked.Target == peer) {
					alreadyKicked = true;
					break;
				}
			}
			if (!alreadyKicked) {
				_kickedPeers.push_back({ peer, reason });
			}
		}
#	endif
#	if defined(WITH_WEBSOCKET) && !defined(DEATH_TARGET_EMSCRIPTEN)
		if DEATH_UNLIKELY(peer.IsWebSocket()) {
			if (auto socket = FindWsPeer(peer._ws)) {
				socket->close(ReasonToWsCloseCode(reason), ReasonToString(reason));
			}
			return;
		}
#	endif
#	if !defined(DEATH_TARGET_EMSCRIPTEN)
		if DEATH_LIKELY(peer != nullptr) {
			std::unique_lock lock(_lock);
			if DEATH_LIKELY(IsPeerOfHost(peer)) {
				DisconnectPeer(peer._enet, reason);
			}
		}
#	endif
#endif
	}

#if !defined(DEATH_TARGET_EMSCRIPTEN)
#	if defined(WITH_ONLINE_MULTIPLAYER)
	bool NetworkManagerBase::IsPeerOfHost(const Peer& peer) const
	{
		return (peer._enet != nullptr && _host != nullptr && peer._enet >= _host->peers && peer._enet < _host->peers + _host->peerCount);
	}

	void NetworkManagerBase::DisconnectPeer(_ENetPeer* peer, Reason reason)
	{
		// A peer that doesn't acknowledge it would hold its slot for half a minute, and there is only so many of them
		constexpr std::uint32_t MinTimeoutMs = 1500;
		constexpr std::uint32_t MaxTimeoutMs = 3000;
		enet_peer_timeout(peer, 0, MinTimeoutMs, MaxTimeoutMs);
		enet_peer_disconnect(peer, std::uint32_t(reason));
	}

	void NetworkManagerBase::ConfigureServerHost(_ENetHost* host)
	{
		// The largest packets of a client are those of level scripts (32 kB) and the validation of assets
		host->maximumIncomingPacketSize = 256 * 1024;
		host->maximumWaitingData = 1024 * 1024;
		// They wait only for one that got lost, and the server has to look through them
		host->maximumWaitingCommands = 1024;
	}
#	endif

	Reason NetworkManagerBase::TakeKickReason(const Peer& peer, Reason reason)
	{
		// ENet reports a disconnect the server started with no reason at all (the data of the event is the one
		// the remote side sent, and a peer acknowledging a disconnect sends none), and the WebSocket close code
		// is whatever the client answered with, so the reason the server kicked the peer for is kept aside
		std::unique_lock lock(_lock);
		for (std::size_t i = 0; i < _kickedPeers.size(); i++) {
			if (_kickedPeers[i].Target == peer) {
				reason = _kickedPeers[i].KickReason;
				_kickedPeers.eraseUnordered(i);
				break;
			}
		}
		return reason;
	}

	bool NetworkManagerBase::IsKicked(const Peer& peer) const
	{
		std::unique_lock lock(_lock);
		for (const KickedPeer& kicked : _kickedPeers) {
			if (kicked.Target == peer) {
				return true;
			}
		}
		return false;
	}

	void NetworkManagerBase::ForgetKickReason(const Peer& peer)
	{
		// A peer kicked before it was fully connected is reset by ENet without any disconnect event, and its
		// handle is then reused by the next connection, which mustn't inherit the kick
		std::unique_lock lock(_lock);
		for (std::size_t i = 0; i < _kickedPeers.size(); i++) {
			if (_kickedPeers[i].Target == peer) {
				_kickedPeers.eraseUnordered(i);
				break;
			}
		}
	}
#endif


	String NetworkManagerBase::AddressToString(const struct in_addr& address, std::uint16_t port)
	{
#if (defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)) || !defined(WITH_ONLINE_MULTIPLAYER)
		// TODO: Implement this properly on Emscripten
		return {};
#else
		char addressString[64];

		if (inet_ntop(AF_INET, &address, addressString, sizeof(addressString) - 1) == NULL) {
			return {};
		}

		std::size_t addressLength = strnlen(addressString, sizeof(addressString));
		if (port != 0) {
			addressLength = addressLength + formatInto({ &addressString[addressLength], sizeof(addressString) - addressLength }, ":{}", port);
		}
		return String(addressString, addressLength);
#endif
	}

#if ENET_IPV6
	String NetworkManagerBase::AddressToString(const struct in6_addr& address, std::uint16_t scopeId, std::uint16_t port)
	{
#	if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		// TODO: Implement this properly on Emscripten
		return {};
#	else
		char addressString[92];
		std::size_t addressLength = 0;

		if (IN6_IS_ADDR_V4MAPPED(&address)) {
			struct in_addr buf;
#		if defined(WITH_ONLINE_MULTIPLAYER)
			enet_inaddr_map6to4(&address, &buf);
#		else
			// enet_inaddr_map6to4 just extracts the embedded IPv4 (the last 4 bytes of the v4-mapped IPv6 address)
			std::memcpy(&buf, reinterpret_cast<const std::uint8_t*>(&address) + 12, sizeof(buf));
#		endif

			if (inet_ntop(AF_INET, &buf, addressString, sizeof(addressString) - 1) == NULL) {
				return {};
			}

			addressLength = strnlen(addressString, sizeof(addressString));
		} else {
			if (inet_ntop(AF_INET6, (void*)&address, &addressString[1], sizeof(addressString) - 3) == NULL) {
				return {};
			}

			addressString[0] = '[';
			addressLength = strnlen(addressString, sizeof(addressString));

			if (scopeId != 0) {
				addressLength += formatInto({ &addressString[addressLength], sizeof(addressString) - addressLength }, "%{}", scopeId);
			}

			addressString[addressLength] = ']';
			addressLength++;
		}

		if (port != 0) {
			addressLength += formatInto({ &addressString[addressLength], sizeof(addressString) - addressLength }, ":{}", port);
		}
		return String(addressString, addressLength);
#	endif
	}
#endif

#if !defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_ONLINE_MULTIPLAYER)
	String NetworkManagerBase::AddressToString(const ENetAddress& address, bool includePort)
	{
#	if defined(DEATH_TARGET_PSP)
		if (_adhocMode) {
			// An ad hoc address is a MAC address behind the ENetAddress, which only the transport can spell out
			char name[Backends::PspNetwork::MacAddressStringLength + 1];
			if (enet_address_get_host_ip(&address, name, sizeof(name)) == 0) {
				return (includePort && address.port != 0 ? format("{}:{}", name, address.port) : String(name));
			}
			return {};
		}
#	endif
#	if ENET_IPV6
		return AddressToString(address.host, address.sin6_scope_id, includePort ? address.port : 0);
#	else
		return AddressToString(*(const struct in_addr*)&address.host, includePort ? address.port : 0);
#	endif
	}
#endif

	String NetworkManagerBase::AddressToString(const Peer& peer) const
	{
#if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		return ExtractHostFromWsUrl(_emWsUrl);
#else
#	if defined(WITH_WEBSOCKET)
		if DEATH_UNLIKELY(peer.IsWebSocket()) {
			std::unique_lock<Spinlock> lock(_wsLock);
			auto it = _wsPeers.find(peer._ws);
			if DEATH_LIKELY(it != _wsPeers.end()) {
				return it->second.address;
			}
			return {};
		}
#	endif

#	if defined(WITH_ONLINE_MULTIPLAYER)
		std::unique_lock<Spinlock> lock(_lock);
		if DEATH_LIKELY(IsPeerOfHost(peer)) {
			return AddressToString(peer._enet->address);
		}
#	endif
		return {};
#endif
	}

	bool NetworkManagerBase::IsAddressValid(StringView address)
	{
#if (defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)) || !defined(WITH_ONLINE_MULTIPLAYER)
		// TODO: Implement this properly on Emscripten
		return true;
#else
		auto nullTerminatedAddress = String::nullTerminatedView(address);
#	if ENET_IPV6
		struct sockaddr_in sa;
		struct sockaddr_in6 sa6;
		return (inet_pton(AF_INET6, nullTerminatedAddress.data(), &(sa6.sin6_addr)) == 1)
			|| (inet_pton(AF_INET, nullTerminatedAddress.data(), &(sa.sin_addr)) == 1);
#	else
		struct sockaddr_in sa;
		return (inet_pton(AF_INET, nullTerminatedAddress.data(), &(sa.sin_addr)) == 1);
#	endif
#endif
	}

	bool NetworkManagerBase::IsDomainValid(StringView domain)
	{
		if (domain.empty() || domain.size() > 253) {
			return false;
		}

		while (!domain.empty()) {
			StringView end = domain.find('.');
			StringView part = domain.prefix(end.begin());
			if (part.size() < 1 || part.size() > 63) {
				return false;
			}

			for (char c : part) {
				if (!isalnum(c) && c != '-') {
					return false;
				}
			}

			// Part can't start or end with hyphen
			if (part[0] == '-' || part[part.size() - 1] == '-') {
				return false;
			}

			if (end.begin() == domain.end()) {
				break;
			}
			domain = domain.suffix(end.begin() + 1);
		}

		return true;
	}

	bool NetworkManagerBase::TrySplitAddressAndPort(StringView input, StringView& address, std::uint16_t& port)
	{
		StringView trimmed = input.trimmed();

		// Unwraps the brackets of an IPv6 address, if there are any, and reports whether the result is non-empty
		auto assignAddress = [&address](StringView value) {
			value = value.trimmed();
			if (value.hasPrefix('[') && value.hasSuffix(']')) {
				value = value.slice(1, value.size() - 1);
			}
			address = value;
			return !address.empty();
		};

		auto portSep = trimmed.findLast(':');
		if (!portSep) {
			// Address (or hostname) only
			port = 0;
			return assignAddress(trimmed);
		}

		StringView portString = trimmed.suffix(portSep.begin() + 1);
		if (portString.contains(']')) {
			// The last colon is inside the brackets, so it's a bracketed IPv6 address without port (or some garbage)
			port = 0;
			return assignAddress(trimmed);
		}

		if (!trimmed.contains(']')) {
			// No brackets at all, so if there is more than one colon, it must be an unbracketed IPv6 address,
			// because a hostname or an IPv4 address can never contain one
			std::size_t colonCount = 0;
			for (char c : trimmed) {
				if (c == ':') {
					colonCount++;
				}
			}
			if (colonCount > 1) {
				port = 0;
				return assignAddress(trimmed);
			}
		}

		// Address (or hostname) and port
		if (!assignAddress(trimmed.prefix(portSep.begin()))) {
			return false;
		}

		portString = portString.trimmed();
		port = std::uint16_t(stou32(portString.data(), portString.size()));
		return true;
	}

	const char* NetworkManagerBase::ReasonToString(Reason reason)
	{
		switch (reason) {
			case Reason::Disconnected: return "Client disconnected by user"; break;
			case Reason::InvalidParameter: return "Invalid parameter specified"; break;
			case Reason::IncompatibleVersion: return "Incompatible client version"; break;
			case Reason::ProtocolViolation: return "Protocol violation"; break;
			case Reason::SecurityPolicyViolation: return "Security policy violation"; break;
			case Reason::AuthFailed: return "Authentication failed"; break;
			case Reason::InvalidPassword: return "Invalid password specified"; break;
			case Reason::InvalidPlayerName: return "Invalid player name specified"; break;
			case Reason::NotInWhitelist: return "Client is not in server whitelist"; break;
			case Reason::Requires3rdPartyAuthProvider: return "Server requires 3rd party authentication provider"; break;
			case Reason::ServerIsFull: return "Server is full or busy"; break;
			case Reason::ServerNotReady: return "Server is not ready yet"; break;
			case Reason::ServerStopped: return "Server is stopped for unknown reason"; break;
			case Reason::ServerStoppedForMaintenance: return "Server is stopped for maintenance"; break;
			case Reason::ServerStoppedForReconfiguration: return "Server is stopped for reconfiguration"; break;
			case Reason::ServerStoppedForUpdate: return "Server is stopped for update"; break;
			case Reason::ConnectionLost: return "Connection lost"; break;
			case Reason::ConnectionTimedOut: return "Connection timed out"; break;
			case Reason::Kicked: return "Kicked by server"; break;
			case Reason::Banned: return "Banned by server"; break;
			case Reason::CheatingDetected: return "Cheating detected"; break;
			case Reason::AssetStreamingNotAllowed: return "Downloading of assets is not allowed"; break;
			case Reason::Idle: return "Inactivity"; break;
			case Reason::ScriptsNotAllowed: return "Level scripts are not allowed"; break;
			case Reason::ServerIdentityMismatch: return "Identity of the server is different"; break;
			default: return "Unknown reason"; break;
		}
	}

	ConnectionResult NetworkManagerBase::OnPeerConnected(const Peer& peer, std::uint32_t clientData)
	{
		return _handler->OnPeerConnected(peer, clientData);
	}

	void NetworkManagerBase::OnPeerDisconnected(const Peer& peer, Reason reason)
	{
		_handler->OnPeerDisconnected(peer, reason);

#if !defined(DEATH_TARGET_EMSCRIPTEN)
		if (peer && _state == NetworkState::Listening) {
			std::unique_lock lock(_lock);
			for (std::size_t i = 0; i < _connectedPeers.size(); i++) {
				if (peer == _connectedPeers[i]) {
					_connectedPeers.eraseUnordered(i);
					break;
				}
			}
		}
#endif
	}

	void NetworkManagerBase::InitializeBackend()
	{
#if defined(WITH_WEBSOCKET) && !defined(DEATH_TARGET_EMSCRIPTEN) && defined(DEATH_TRACE)
		// The WebSocket library writes to standard output on its own, which on a dedicated server means
		// its messages miss the timestamps, the log file and everything else attached to the game's log.
		// Attached only once - the sink outlives every server, and messages can arrive from any thread.
		// Without tracing there is nothing to attach it to, so the library keeps its own output.
		static const bool logCallbackAttached = []() {
			ix::setLogCallback([](ix::LogLevel level, const char* functionName, const std::string& message) {
				// Anybody who connects can cause them, and mostly on the thread of a connection (see StartWsServer())
				constexpr std::uint32_t WindowMs = 60 * 1000, MaxMessages = 20;
				static std::atomic<std::uint32_t> windowStartMs{0}, messageCount{0};
				std::uint32_t nowMs = std::uint32_t(GetCurrentTimeMs());
				if (nowMs - windowStartMs.load(std::memory_order_relaxed) >= WindowMs) {
					windowStartMs.store(nowMs, std::memory_order_relaxed);
					messageCount.store(0, std::memory_order_relaxed);
				}
				if (messageCount.fetch_add(1, std::memory_order_relaxed) >= MaxMessages) {
					return;
				}

				TraceLevel traceLevel;
				switch (level) {
					case ix::LogLevel::Error: traceLevel = TraceLevel::Error; break;
					case ix::LogLevel::Warning: traceLevel = TraceLevel::Warning; break;
					case ix::LogLevel::Info: traceLevel = TraceLevel::Info; break;
					default: traceLevel = TraceLevel::Debug; break;
				}

				// The macros behind LOGE() and friends would report this callback as the source, so the
				// entry point they build on is used directly with the library's own function name.
				__DEATH_TRACE(traceLevel, functionName, message.c_str());
			});
			return true;
		}();
		static_cast<void>(logCallbackAttached);
#endif

#if !defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_ONLINE_MULTIPLAYER)
		if (++_initializeCount == 1) {
#	if defined(DEATH_TARGET_UNIX) || defined(DEATH_TARGET_APPLE)
			// A connection closed by the other side while a TLS library writes to it would end the whole process
			std::signal(SIGPIPE, SIG_IGN);
#	endif
			std::int32_t error = enet_initialize();
			DEATH_ASSERT(error == 0, ("enet_initialize() failed with error {}", error), );
		}
#endif
	}

	void NetworkManagerBase::ReleaseBackend()
	{
#if !defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_ONLINE_MULTIPLAYER)
		if (--_initializeCount == 0) {
			enet_deinitialize();
		}
#endif
	}

#if defined(DEATH_TARGET_EMSCRIPTEN)

	EM_BOOL NetworkManagerBase::OnEmWsOpen(int eventType, const EmscriptenWebSocketOpenEvent* e, void* userData)
	{
		LOGI("WebSocket connection opened");

		NetworkManagerBase* _this = static_cast<NetworkManagerBase*>(userData);
		if (_this->_emWsSocket <= 0 || _this->_handler == nullptr) {
			return EM_TRUE;
		}
		_this->_state = NetworkState::Connected;
		Peer serverPeer = Peer::FromWebSocket(1);
		ConnectionResult result = _this->OnPeerConnected(serverPeer, _this->_clientData);
		if (!result.IsSuccessful()) {
			EMSCRIPTEN_WEBSOCKET_T socket = _this->_emWsSocket;
			_this->_emWsSocket = 0;
			_this->_state = NetworkState::None;
			emscripten_websocket_close(socket, ReasonToWsCloseCode(result.FailureReason), ReasonToString(result.FailureReason));
			emscripten_websocket_delete(socket);
			_this->_handler = nullptr;
		} else {
			// Schedule the first periodic Ping
			_this->_emWsPingTimerId = emscripten_set_timeout(OnEmWsPingTimer, (double)WsPingIntervalMs, _this);
		}
		return EM_TRUE;
	}

	EM_BOOL NetworkManagerBase::OnEmWsMessage(int eventType, const EmscriptenWebSocketMessageEvent* e, void* userData)
	{
		NetworkManagerBase* _this = static_cast<NetworkManagerBase*>(userData);
		if (_this->_emWsSocket <= 0 || _this->_handler == nullptr) {
			return EM_TRUE;
		}
		if (!e->isText && e->numBytes >= 1) {
			std::uint8_t pktType = (std::uint8_t)e->data[0];
			if DEATH_UNLIKELY(pktType == (std::uint8_t)ServerPacketType::Pong && e->numBytes >= 1 + 8) {
				// Intercept Pong: compute RTT from echoed timestamp
				std::uint64_t sentTime;
				std::memcpy(&sentTime, e->data + 1, 8);
				std::uint64_t rtt = GetCurrentTimeMs() - sentTime;
				_this->_emWsRtt = (std::uint32_t)rtt;
			} else {
				_this->_handler->OnPacketReceived(Peer::FromWebSocket(1), 0,
					pktType, arrayView((const std::uint8_t*)e->data + 1, e->numBytes - 1));
			}
		}
		return EM_TRUE;
	}

	EM_BOOL NetworkManagerBase::OnEmWsError(int eventType, const EmscriptenWebSocketErrorEvent* e, void* userData)
	{
		LOGE("WebSocket connection error");
		return EM_TRUE;
	}

	EM_BOOL NetworkManagerBase::OnEmWsClose(int eventType, const EmscriptenWebSocketCloseEvent* e, void* userData)
	{
		NetworkManagerBase* _this = static_cast<NetworkManagerBase*>(userData);
		if (_this->_emWsSocket <= 0 || _this->_handler == nullptr) {
			return EM_TRUE;
		}
		if (_this->_emWsPingTimerId != 0) {
			emscripten_clear_timeout(_this->_emWsPingTimerId);
			_this->_emWsPingTimerId = 0;
		}
		EMSCRIPTEN_WEBSOCKET_T socket = _this->_emWsSocket;
		bool wasConnected = (_this->_state == NetworkState::Connected);
		_this->_emWsSocket = 0;
		_this->_emWsRtt = 0;
		_this->_state = NetworkState::None;
		emscripten_websocket_delete(socket);
		_this->OnPeerDisconnected(
			wasConnected ? Peer::FromWebSocket(1) : Peer{},
			WsCloseCodeToReason(e->code, wasConnected));
		_this->_handler = nullptr;
		return EM_TRUE;
	}

	void NetworkManagerBase::OnEmWsPingTimer(void* userData)
	{
		NetworkManagerBase* _this = static_cast<NetworkManagerBase*>(userData);
		_this->_emWsPingTimerId = 0;
		if (_this->_emWsSocket <= 0 || _this->_state != NetworkState::Connected) {
			return;
		}

		std::uint64_t now = GetCurrentTimeMs();
		std::uint32_t lastRtt = _this->_emWsRtt;
		std::uint8_t pingBuf[1 + 8 + 4];
		pingBuf[0] = (std::uint8_t)ClientPacketType::Ping;
		std::memcpy(pingBuf + 1, &now, 8);
		std::memcpy(pingBuf + 9, &lastRtt, 4);
		emscripten_websocket_send_binary(_this->_emWsSocket, pingBuf, sizeof(pingBuf));

		// Reschedule
		_this->_emWsPingTimerId = emscripten_set_timeout(OnEmWsPingTimer, (double)WsPingIntervalMs, _this);
	}

#else
#	if defined(WITH_WEBSOCKET)

	bool NetworkManagerBase::StartWsServer(std::uint16_t wsPort, StringView certPath, StringView keyPath)
	{
		if (wsPort == 0) {
			return false;
		}

		DEATH_ASSERT(_wsServer == nullptr, "WebSocket transport already started", false);

		// A client that doesn't read anything for so many seconds is disconnected
		constexpr std::int32_t SendTimeoutSecs = 10;
		constexpr std::int32_t TcpBacklog = 64;
		_wsServer = std::make_unique<ix::WebSocketServer>(wsPort, "0.0.0.0", TcpBacklog,
			ix::SocketServer::kDefaultMaxConnections, ix::WebSocketServer::kDefaultHandShakeTimeoutSecs,
			ix::SocketServer::kDefaultAddressFamily, -1, SendTimeoutSecs);
		_wsServer->setServerName("Jazz2 Resurrection");
		// Called on a single thread. Most of what connects here never becomes a peer, so it's counted apart from them
		_wsServer->setConnectionFilterCallback([limiter = std::make_shared<ConnectionLimiter>()](const std::string& remoteIp, std::size_t connectionCount) {
			constexpr std::size_t MaxConnectionsPerAddress = 24;
			return ((connectionCount < MaxConnectionsPerAddress || ConnectionLimiter::IsPrivateAddress(remoteIp)) &&
				limiter->AddConnection(remoteIp, GetCurrentTimeMs()) == ConnectionLimit::Allowed);
		});

#		if defined(WITH_WEBSOCKET_TLS)
		bool useTls = false;
		if (!certPath.empty() && !keyPath.empty()) {
			useTls = true;
			if (!fs::FileExists(certPath)) {
				LOGE("Cannot find TLS certificate file at \"{}\", falling back to non-TLS WebSocket transport", certPath);
				useTls = false;
			}
			if (!fs::FileExists(keyPath)) {
				LOGE("Cannot find TLS key file at \"{}\", falling back to non-TLS WebSocket transport", keyPath);
				useTls = false;
			}
		}

		if (useTls) {
			ix::SocketTLSOptions tlsOptions;
			tlsOptions.certFile = certPath;
			tlsOptions.keyFile = keyPath;
			tlsOptions.caFile = "NONE";
			tlsOptions.tls = true;
			tlsOptions.autoDetect = true;
			_wsServer->setTLSOptions(tlsOptions);
			LOGI("WebSocket transport starting with TLS on port {}", wsPort);
		} else
#		endif
		{
			LOGI("WebSocket transport starting on port {}", wsPort);
		}

		// Select the application-level sub-protocol carrying client data if present
		_wsServer->setProtocolSelectionCallback([](const std::vector<std::string>& requestedProtocols,
			std::string& selectedProtocol) -> bool {
			for (const auto& p : requestedProtocols) {
				if (p.rfind("death-v0x", 0) == 0) {
					selectedProtocol = p;
					return true;
				}
			}
			// No specific protocol requested, reject the connection
			return false;
		});

		_wsServer->setOnConnectionCallback([this](std::weak_ptr<ix::WebSocket> weakSocket, std::shared_ptr<ix::ConnectionState> state) {
			auto socket = weakSocket.lock();
			if (socket == nullptr) {
				return;
			}
			ix::WebSocket* wsPtr = socket.get();
			// Every connection has its own thread, nothing is logged here - the trace backend keeps a queue for each thread
			// that has ever logged something as long as it's busy (see ProcessWsQueue(), the handler logs both)
			socket->setOnMessageCallback([this, weakSocket, wsPtr, state, windowStartMs = std::uint64_t(0), frameCount = 0](const ix::WebSocketMessagePtr& msg) mutable {
				ix::WebSocket& ws = *wsPtr;
				if (msg->type == ix::WebSocketMessageType::Message || msg->type == ix::WebSocketMessageType::Fragment ||
					msg->type == ix::WebSocketMessageType::Ping || msg->type == ix::WebSocketMessageType::Pong) {
					// Most of them never become a packet that could be counted, but a thread is busy with them anyway
					constexpr std::int32_t MaxFramesPerSecond = 2000;
					std::uint64_t nowMs = GetCurrentTimeMs();
					if (nowMs - windowStartMs >= 1000) {
						windowStartMs = nowMs;
						frameCount = 0;
					}
					if DEATH_UNLIKELY(++frameCount > MaxFramesPerSecond) {
						if (frameCount == MaxFramesPerSecond + 1) {
							ws.close(ReasonToWsCloseCode(Reason::ProtocolViolation), ReasonToString(Reason::ProtocolViolation));
						}
						return;
					}
				}

				if (msg->type == ix::WebSocketMessageType::Open) {
					const std::string remoteIp = state->getRemoteIp();
					std::uint32_t peerClientData = ParseProtocolClientData(msg->openInfo.protocol);

					{
						std::unique_lock<Spinlock> lock(_wsLock);
						_wsPeers.emplace(&ws, WsPeerInfo{weakSocket.lock(), String(remoteIp.data(), remoteIp.size()), 0});
						_wsPendingEvents.push_back({WsQueuedEvent::Type::Open, &ws, {}, peerClientData, 0});
					}
				} else if (msg->type == ix::WebSocketMessageType::Close) {
					{
						std::unique_lock<Spinlock> lock(_wsLock);
						_wsPeers.erase(&ws);
						_wsPendingEvents.push_back({WsQueuedEvent::Type::Close, &ws, {}, 0, std::uint16_t(msg->closeInfo.code)});
					}
				} else if (msg->type == ix::WebSocketMessageType::Message && msg->binary) {
					if (!msg->str.empty()) {
						std::unique_lock<Spinlock> lock(_wsLock);
						_wsPendingEvents.push_back({WsQueuedEvent::Type::Message, &ws, msg->str});
					}

				} else if (msg->type == ix::WebSocketMessageType::Error) {
					LOGE("WebSocket transport error: {}", StringView{msg->errorInfo.reason});
				}
			});
		});

		auto res = _wsServer->listen();
		if (!res.first) {
			LOGE("WebSocket transport failed to listen on port {}: {}", wsPort, StringView{res.second});
			_wsServer = nullptr;
			return false;
		}

		_wsServer->start();
		return true;
	}

	void NetworkManagerBase::ProcessWsQueue(INetworkHandler* handler)
	{
		SmallVector<WsQueuedEvent, 0> pending;
		{
			std::unique_lock<Spinlock> lock(_wsLock);
			std::swap(pending, _wsPendingEvents);
		}

		for (auto& ev : pending) {
			switch (ev.type) {
				case WsQueuedEvent::Type::Open: {
					Peer wsPeer = Peer::FromWebSocket(ev.peer);
					// The socket may live at the address of one that was kicked before
					ForgetKickReason(wsPeer);
					ConnectionResult result = OnPeerConnected(wsPeer, ev.clientData);
					if (result.IsSuccessful()) {
						std::unique_lock lock(_lock);
						_connectedPeers.push_back(wsPeer);
					} else {
						// Reject the connection (the client may have already disconnected between queuing this event
						// and processing it)
						if (auto socket = FindWsPeer(ev.peer)) {
							socket->close(ReasonToWsCloseCode(result.FailureReason), ReasonToString(result.FailureReason));
						}
					}
					break;
				}
				case WsQueuedEvent::Type::Close: {
					Peer wsPeer = Peer::FromWebSocket(ev.peer);
					OnPeerDisconnected(wsPeer, TakeKickReason(wsPeer, WsCloseCodeToReason(ev.closeCode, true)));
					break;
				}
				case WsQueuedEvent::Type::Message: {
					// Closing the socket doesn't take back what was already queued, ENet drops the rest by itself
					if DEATH_LIKELY(ev.data.size() >= 1 && !IsKicked(Peer::FromWebSocket(ev.peer))) {
						std::uint8_t pktType = (std::uint8_t)ev.data[0];
						if DEATH_UNLIKELY(pktType == (std::uint8_t)ClientPacketType::Ping && ev.data.size() >= 1 + 8 + 4) {
							// Intercept Ping: read timestamp + reported RTT, update per-peer RTT, echo Pong
							std::uint64_t timestamp;
							std::uint32_t reportedRtt;
							std::memcpy(&timestamp, ev.data.data() + 1, 8);
							std::memcpy(&reportedRtt, ev.data.data() + 9, 4);
							std::shared_ptr<ix::WebSocket> socket;
							{
								std::unique_lock<Spinlock> lock(_wsLock);
								auto it = _wsPeers.find(ev.peer);
								if DEATH_LIKELY(it != _wsPeers.end()) {
									it->second.rtt = reportedRtt;
									socket = it->second.socket;
								}
							}
							if DEATH_LIKELY(socket != nullptr) {
								// Echo timestamp back as Pong
								std::uint8_t pong[1 + 8];
								pong[0] = (std::uint8_t)ServerPacketType::Pong;
								std::memcpy(pong + 1, &timestamp, 8);
								SendToWs(*socket, std::string(reinterpret_cast<const char*>(pong), sizeof(pong)));
							}
						} else {
							handler->OnPacketReceived(Peer::FromWebSocket(ev.peer), 0,
								pktType, arrayView((const std::uint8_t*)ev.data.data() + 1, ev.data.size() - 1));
						}
					}
					break;
				}
			}
		}
	}

	bool NetworkManagerBase::SendToWsPeer(ix::WebSocket* ws, std::uint8_t packetType, ArrayView<const std::uint8_t> data)
	{
		std::string packet(1 + data.size(), '\0');
		packet[0] = (char)packetType;
		if (!data.empty()) {
			std::memcpy(&packet[1], data.data(), data.size());
		}

		auto socket = FindWsPeer(ws);
		if DEATH_UNLIKELY(socket == nullptr) {
			return false;
		}
		SendToWs(*socket, packet);
		return true;
	}

	std::shared_ptr<ix::WebSocket> NetworkManagerBase::FindWsPeer(ix::WebSocket* ws) const
	{
		std::unique_lock<Spinlock> lock(_wsLock);
		auto it = _wsPeers.find(ws);
		return (it != _wsPeers.end() ? it->second.socket : nullptr);
	}

	void NetworkManagerBase::SendToWs(ix::WebSocket& ws, const std::string& packet)
	{
		constexpr std::size_t MaxBufferedSize = 16 * 1024 * 1024;
		if DEATH_UNLIKELY(ws.bufferedAmount() > MaxBufferedSize) {
			ws.close(ReasonToWsCloseCode(Reason::ConnectionLost), ReasonToString(Reason::ConnectionLost));
			return;
		}
		ws.sendBinary(packet);
	}

	void NetworkManagerBase::OnClientWsThread(void* param)
	{
		Thread::SetCurrentName("Multiplayer WebSocket client");

		NetworkManagerBase* _this = static_cast<NetworkManagerBase*>(param);
		INetworkHandler* handler = _this->_handler;

		bool wasConnected = false;
		ix::WebSocket* serverPeer = nullptr;
		Reason disconnectReason = Reason::ConnectionTimedOut;
		_this->_wsPingLastTime = 0;

		while (_this->_state != NetworkState::None) {
			Thread::Sleep(ProcessingIntervalMs);

			SmallVector<WsQueuedEvent, 0> pending;
			{
				std::unique_lock<Spinlock> lock(_this->_wsLock);
				std::swap(pending, _this->_wsPendingEvents);
			}

			for (auto& ev : pending) {
				switch (ev.type) {
					case WsQueuedEvent::Type::Open: {
						wasConnected = true;
						serverPeer = ev.peer;
						disconnectReason = Reason::Unknown;
						_this->_state = NetworkState::Connected;
						_this->_wsPingLastTime = GetCurrentTimeMs();
						Peer connectedPeer = Peer::FromWebSocket(ev.peer);
						{
							std::unique_lock lock(_this->_lock);
							_this->_connectedPeers.push_back(connectedPeer);
						}
						ConnectionResult result = _this->OnPeerConnected(connectedPeer, ev.clientData);
						if (!result.IsSuccessful()) {
							ev.peer->close(ReasonToWsCloseCode(result.FailureReason), ReasonToString(result.FailureReason));
						}
						break;
					}
					case WsQueuedEvent::Type::Close: {
						disconnectReason = WsCloseCodeToReason(ev.closeCode, wasConnected);
						_this->_state = NetworkState::None;
						break;
					}
					case WsQueuedEvent::Type::Message: {
						if (ev.data.size() >= 1) {
							std::uint8_t pktType = (std::uint8_t)ev.data[0];
							if DEATH_UNLIKELY(pktType == (std::uint8_t)ServerPacketType::Pong && ev.data.size() >= 1 + 8) {
								// Intercept Pong: compute RTT from echoed timestamp
								std::uint64_t sentTime;
								std::memcpy(&sentTime, ev.data.data() + 1, 8);
								std::uint64_t rtt = GetCurrentTimeMs() - sentTime;
								_this->_wsRtt.store((std::uint32_t)rtt, std::memory_order_relaxed);
							} else {
								handler->OnPacketReceived(Peer::FromWebSocket(ev.peer), 0,
									pktType, arrayView((const std::uint8_t*)ev.data.data() + 1, ev.data.size() - 1));
							}
						}
						break;
					}
				}
			}

			// Send periodic Ping to the server while connected
			if (wasConnected && serverPeer != nullptr && _this->_state == NetworkState::Connected) {
				std::uint64_t now = GetCurrentTimeMs();
				if DEATH_UNLIKELY(now - _this->_wsPingLastTime >= WsPingIntervalMs) {
					_this->_wsPingLastTime = now;
					std::uint32_t lastRtt = _this->_wsRtt.load(std::memory_order_relaxed);
					std::uint8_t pingBuf[1 + 8 + 4];
					pingBuf[0] = (std::uint8_t)ClientPacketType::Ping;
					std::memcpy(pingBuf + 1, &now, 8);
					std::memcpy(pingBuf + 9, &lastRtt, 4);
					serverPeer->sendBinary(std::string(reinterpret_cast<const char*>(pingBuf), sizeof(pingBuf)));
				}
			}
		}

		{
			std::unique_lock lock(_this->_lock);
			_this->_connectedPeers.clear();
		}

		if (wasConnected) {
			_this->OnPeerDisconnected(Peer::FromWebSocket(serverPeer), disconnectReason);
		} else {
			_this->OnPeerDisconnected({}, disconnectReason);
		}

		// Stopped here, so it can't call back anymore when the lists it uses are destroyed
		std::shared_ptr<ix::WebSocket> client;
		{
			std::unique_lock<Spinlock> lock(_this->_wsLock);
			std::swap(client, _this->_wsClient);
		}
		client->stop();
		{
			std::unique_lock<Spinlock> lock(_this->_wsLock);
			_this->_wsPeers.clear();
			_this->_wsPendingEvents.clear();
		}

		_this->_wsRtt.store(0, std::memory_order_relaxed);
		_this->_handler = nullptr;

		LOGD("WebSocket client thread exited");
	}
#	endif

#	if defined(WITH_ONLINE_MULTIPLAYER)
	bool NetworkManagerBase::ServiceClient(std::uint32_t connectTimeoutMs)
	{
		ENetEvent ev{};

		while (_state == NetworkState::Connecting) {
			// A host exists only while an endpoint is being tried
			if (_host == nullptr) {
				if (_connectIndex >= std::int32_t(_desiredEndpoints.size())) {
					return false;
				}

				ENetAddress& addr = _desiredEndpoints[_connectIndex];
				LOGI("Connecting to {} ({}/{})", AddressToString(addr, true), _connectIndex + 1, _desiredEndpoints.size());

				_host = enet_host_create(nullptr, 1, std::size_t(NetworkChannel::Count), 0, 0);
				if (_host == nullptr) {
					LOGE("Failed to create multiplayer client");
					_clientReason = Reason::InvalidParameter;
					return false;
				}

				if (enet_host_connect(_host, &addr, std::size_t(NetworkChannel::Count), _clientData) == nullptr) {
					enet_host_destroy(_host);
					_host = nullptr;
					_connectIndex++;
					continue;
				}
				_connectDeadline = enet_time_get() + 10000;
			}

			std::int32_t result = enet_host_service(_host, &ev, connectTimeoutMs);
			if (result > 0 && ev.type == ENET_EVENT_TYPE_CONNECT) {
				{
					// The main thread may already be iterating _connectedPeers in SendTo() under _lock
					std::unique_lock lock(_lock);
					_connectedPeers.push_back(Peer(ev.peer));
				}
				_clientReason = Reason::Unknown;
				_state = NetworkState::Connected;
				OnPeerConnected(ev.peer, ev.data);
				break;
			}

			if (result < 0 || (result > 0 && (ev.type == ENET_EVENT_TYPE_DISCONNECT || ev.type == ENET_EVENT_TYPE_DISCONNECT_TIMEOUT)) ||
				std::int32_t(enet_time_get() - _connectDeadline) >= 0) {
				// This endpoint failed, the next one gets a new host
				LOGW("Cannot connect to {} (result {}, event {})", AddressToString(_desiredEndpoints[_connectIndex], true),
					result, result > 0 ? std::int32_t(ev.type) : 0);
				enet_host_destroy(_host);
				_host = nullptr;
				_connectIndex++;
				continue;
			}

			if (connectTimeoutMs == 0) {
				return true;
			}
		}

		while DEATH_LIKELY(_state == NetworkState::Connected) {
			std::int32_t result;
			{
				std::unique_lock lock(_lock);
				result = enet_host_service(_host, &ev, 0);
			}

			if DEATH_UNLIKELY(result <= 0) {
				if DEATH_UNLIKELY(result < 0) {
#if defined(DEATH_TARGET_PSP)
					// The socket error behind it, which the firmware keeps separately from the C library's errno
					LOGE("[MP] enet_host_service() returned {} (socket error {}, errno {})", result, sceNetInetGetErrno(), errno);
#elif defined(DEATH_TARGET_VITA)
					// The firmware's own error code (SCE_NET_ERROR_*), which newlib's wrappers map onto errno
					LOGE("[MP] enet_host_service() returned {} (socket error 0x{:.8x}, errno {})", result, std::uint32_t(*sceNetErrnoLoc()), errno);
#elif defined(DEATH_TARGET_3DS)
					// The socket call that failed logs its own errno (see enet_socket_send/receive in enet.h)
					LOGE("[MP] enet_host_service() returned {} (errno {})", result, errno);
#else
					LOGE("[MP] enet_host_service() returned {}", result);
#endif
					_clientReason = Reason::ConnectionLost;
					return false;
				}
				return true;
			}

			switch (ev.type) {
				case ENET_EVENT_TYPE_RECEIVE: {
					// A valid packet carries at least the 1-byte packet-type prefix. Drop empty packets so the
					// data[0] read and exceptPrefix(1) slice below can't run out of bounds - a malicious or buggy
					// peer can legally send a zero-length packet, and exceptPrefix(1) on it would otherwise yield a
					// SIZE_MAX-length view in release builds (the bounds check is compiled out).
					if (ev.packet->dataLength >= 1) {
						auto data = arrayView(ev.packet->data, ev.packet->dataLength);
						_handler->OnPacketReceived(ev.peer, ev.channelID, data[0], data.exceptPrefix(1));
					}
					enet_packet_destroy(ev.packet);
					break;
				}
				case ENET_EVENT_TYPE_DISCONNECT:
					_state = NetworkState::None;
					_clientReason = (Reason)ev.data;
					break;
				case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT:
					_state = NetworkState::None;
					_clientReason = Reason::ConnectionLost;
					break;
			}
		}

		return false;
	}

	void NetworkManagerBase::FinishClient()
	{
		Reason reason = _clientReason;
		if DEATH_UNLIKELY(!_connectedPeers.empty()) {
			// Called before taking _lock, because the handler acquires its own lock internally
			OnPeerDisconnected(_connectedPeers[0], reason);
		} else {
			if (reason == Reason::ConnectionTimedOut) {
				LOGE("Failed to connect to the server");
			}
			_state = NetworkState::None;
			OnPeerDisconnected({}, reason);
		}

		{
			// Serialize the teardown with the main-thread send paths, which use _connectedPeers/_host under _lock
			std::unique_lock lock(_lock);
			for (const Peer& p : _connectedPeers) {
				enet_peer_disconnect_now(p._enet, (std::uint32_t)Reason::Disconnected);
			}
			_connectedPeers.clear();

			if (_host != nullptr) {
				enet_host_destroy(_host);
				_host = nullptr;
			}
		}
		_handler = nullptr;

		LOGD("[MP] Client connection closed: {} ({})", NetworkManagerBase::ReasonToString(reason), reason);
	}

	bool NetworkManagerBase::ServiceServer()
	{
		ENetEvent ev{};
		while DEATH_LIKELY(_state != NetworkState::None) {
			std::int32_t result;
			{
				std::unique_lock lock(_lock);
				result = enet_host_service(_host, &ev, 0);
				// ENet counts only in 32 bits
				_receivedBytes += _host->totalReceivedData;
				_sentBytes += _host->totalSentData;
				_host->totalReceivedData = 0;
				_host->totalSentData = 0;
			}

			if DEATH_UNLIKELY(result <= 0) {
				if DEATH_UNLIKELY(result < 0) {
					// Everybody would be disconnected by that, so only once the socket keeps failing for a while
					constexpr std::uint32_t MaxHostFailures = 3000 / ProcessingIntervalMs;
					if (_hostFailures++ == 0) {
						LOGE("[MP] enet_host_service() returned {}", result);
					}
					if (_hostFailures < MaxHostFailures) {
#		if defined(WITH_WEBSOCKET)
						ProcessWsQueue(_handler);
#		endif
						return true;
					}
					_hostFailures = 0;
					LOGE("Multiplayer server keeps failing, recreating it");

					// Server failed, try to recreate it, the peers of the other transport stay connected
					SmallVector<Peer, 1> peersSnapshot;
					{
						std::unique_lock lock(_lock);
						peersSnapshot.assign(_connectedPeers.begin(), _connectedPeers.end());
					}
					for (const Peer& p : peersSnapshot) {
#		if defined(WITH_WEBSOCKET)
						if DEATH_LIKELY(!p.IsWebSocket())
#		endif
						{
							OnPeerDisconnected(p, TakeKickReason(p, Reason::ConnectionLost));
						}
					}
					ENetAddress addr = _host->address;
					while (true) {
						{
							std::unique_lock lock(_lock);
							if (_host != nullptr) {
								enet_host_destroy(_host);
							}
							_host = enet_host_create(&addr, MaxPeerCount, std::size_t(NetworkChannel::Count), 0, 0);
							if (_host != nullptr) {
								ConfigureServerHost(_host);
								break;
							}
						}

						LOGE("Failed to recreate multiplayer server");
#		if defined(WITH_POLLED_NETWORKING)
						return false;
#		else
						// The network may come back, a server that gave up would only look like it still runs
						Thread::Sleep(1000);
						if (_state == NetworkState::None) {
							return false;
						}
#		endif
					}
				} else {
					_hostFailures = 0;
				}
#		if defined(WITH_WEBSOCKET)
				ProcessWsQueue(_handler);
#		endif
				return true;
			}

			_hostFailures = 0;

			switch (ev.type) {
				case ENET_EVENT_TYPE_CONNECT: {
					ForgetKickReason(ev.peer);
					ConnectionResult result = OnPeerConnected(ev.peer, ev.data);
					if DEATH_LIKELY(result.IsSuccessful()) {
						std::unique_lock lock(_lock);
						bool alreadyExists = false;
						for (std::size_t i = 0; i < _connectedPeers.size(); i++) {
							if (Peer(ev.peer) == _connectedPeers[i]) {
								alreadyExists = true;
								break;
							}
						}
						if DEATH_UNLIKELY(alreadyExists) {
							LOGW("Peer is already connected [{:.8x}]", std::uint64_t(ev.peer));
						} else {
							_connectedPeers.push_back(Peer(ev.peer));
						}
					} else {
						std::unique_lock lock(_lock);
						DisconnectPeer(ev.peer, result.FailureReason);
					}
					break;
				}
				case ENET_EVENT_TYPE_RECEIVE: {
					// A valid packet carries at least the 1-byte packet-type prefix. Drop empty packets so the
					// data[0] read and exceptPrefix(1) slice below can't run out of bounds - a malicious or buggy
					// peer can legally send a zero-length packet, and exceptPrefix(1) on it would otherwise yield a
					// SIZE_MAX-length view in release builds (the bounds check is compiled out).
					if (ev.packet->dataLength >= 1) {
						auto data = arrayView(ev.packet->data, ev.packet->dataLength);
						_handler->OnPacketReceived(ev.peer, ev.channelID, data[0], data.exceptPrefix(1));
					}
					enet_packet_destroy(ev.packet);
					break;
				}
				case ENET_EVENT_TYPE_DISCONNECT:
					OnPeerDisconnected(ev.peer, TakeKickReason(ev.peer, Reason(ev.data)));
					break;
				case ENET_EVENT_TYPE_DISCONNECT_TIMEOUT:
					OnPeerDisconnected(ev.peer, TakeKickReason(ev.peer, Reason::ConnectionLost));
					break;
			}

#		if defined(WITH_WEBSOCKET)
			ProcessWsQueue(_handler);
#		endif
		}

		return false;
	}

	void NetworkManagerBase::FinishServer()
	{
		{
			// Serialize the teardown with the main-thread send paths, which use _connectedPeers/_host under _lock
			std::unique_lock lock(_lock);
			for (const Peer& p : _connectedPeers) {
#		if defined(WITH_WEBSOCKET)
				if DEATH_LIKELY(!p.IsWebSocket())
#		endif
				{
					enet_peer_disconnect_now(p._enet, std::uint32_t(Reason::ServerStopped));
				}
			}
			_connectedPeers.clear();
			_kickedPeers.clear();

			if (_host != nullptr) {
				enet_host_destroy(_host);
				_host = nullptr;
			}
		}
		_handler = nullptr;

#		if defined(WITH_WEBSOCKET)
		if (_wsServer != nullptr) {
			_wsServer->stop();
			_wsServer = nullptr;
		}
		{
			std::unique_lock<Spinlock> lock(_wsLock);
			_wsPeers.clear();
			_wsPendingEvents.clear();
		}
#		endif
	}

#		if defined(WITH_THREADS)
	void NetworkManagerBase::OnClientThread(void* param)
	{
		Thread::SetCurrentName("Multiplayer client");

#if defined(DEATH_TARGET_PSP)
		// Nothing on this console has joined an access point yet, and the wait for one belongs on a thread
		// that is not the main one - which is this one. Held for as long as this connection lives, so the
		// radio goes down again when the player leaves the game. Ad hoc mode joins a group instead and needs
		// no access point at all, hence the condition.
		Backends::PspNetwork::ScopedConnection connection(!_adhocMode);
		if (_adhocMode) {
			// The ad hoc group takes the place of the access point: it is joined here, on this thread, for
			// the same reason - it is seconds of work. A group that cannot be joined leaves nothing to
			// connect to, and the connection then fails the way an unreachable server does.
			NetworkManagerBase* self = static_cast<NetworkManagerBase*>(param);
			String group = String::nullTerminatedView(self->_adhocGroup);
			if (group.empty() || !Backends::PspNetwork::AdhocJoinGroup(group.data())) {
				self->_desiredEndpoints.clear();
			}
		}
		// Above the main thread (32): the kernel never preempts a running thread for one of equal or lower
		// priority, so at the default this thread only ran while the main one waited for the vblank - the
		// packets queued during a frame went out a frame late and the acknowledgements came back later still,
		// which measured as a 200-300 ms ping where every other platform sees 20. It sleeps between polls
		// (ProcessingIntervalMs) and in every wait, so the higher priority takes nothing from the game.
		sceKernelChangeThreadPriority(0, 24);
#endif

		NetworkManagerBase* _this = static_cast<NetworkManagerBase*>(param);
		while (_this->ServiceClient(1000)) {
			Thread::Sleep(ProcessingIntervalMs);
		}
		_this->FinishClient();
	}

	void NetworkManagerBase::OnServerThread(void* param)
	{
		Thread::SetCurrentName("Multiplayer server");

#if defined(DEATH_TARGET_PSP)
		// Nothing on this console has joined an access point yet, and the wait for one belongs on a thread
		// that is not the main one - which is this one. Held for as long as this server is hosted; an ad hoc
		// server created its group before it started and needs no access point.
		Backends::PspNetwork::ScopedConnection connection(!_adhocMode);
#endif

		NetworkManagerBase* _this = static_cast<NetworkManagerBase*>(param);
		while (_this->ServiceServer()) {
			Thread::Sleep(ProcessingIntervalMs);
		}
		_this->FinishServer();

		LOGD("[MP] Server thread exited");
	}
#		endif
#	endif

#endif

}

#endif