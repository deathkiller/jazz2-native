#include "ConnectionLimiter.h"

#if defined(WITH_MULTIPLAYER)

#include "AddressRange.h"
#include "../../nCine/Base/Algorithms.h"

#include <algorithm>

#include <Containers/SmallVector.h>

using namespace Death::Containers::Literals;

namespace Jazz2::Multiplayer
{
	String ConnectionLimiter::GetNetwork(StringView address)
	{
		IpAddress parsedAddress;
		return (IpAddress::TryParse(address, parsedAddress) ? AddressRange::GetSuggestedRange(parsedAddress) : String(address));
	}

	bool ConnectionLimiter::IsPrivateAddress(StringView address)
	{
		// Behind a proxy or in a container, all players can have the same one of these
		if (address.hasPrefix("127."_s) || address.hasPrefix("10."_s) || address.hasPrefix("192.168."_s) || address.hasPrefix("169.254."_s)) {
			return true;
		}
		if (address.hasPrefix("172."_s)) {
			std::uint32_t second = stou32(address.data() + 4, address.exceptPrefix(4).partition('.')[0].size());
			return (second >= 16 && second <= 31);
		}
		StringView address6 = (address.hasPrefix('[') ? address.exceptPrefix(1) : address);
		return (address6.hasPrefix("::1"_s) || address6.hasPrefix("fe80:"_s) || address6.hasPrefix("fc"_s) || address6.hasPrefix("fd"_s));
	}

	ConnectionLimiter::ConnectionLimiter()
		: _cleanedMs(0)
	{
	}

	ConnectionLimit ConnectionLimiter::AddConnection(StringView address, std::uint64_t nowMs)
	{
		Network* network = FindNetwork(address, nowMs);
		if (network == nullptr) {
			return ConnectionLimit::Allowed;
		}

		network->Connections = std::max(network->Connections - (nowMs - network->ConnectionsUpdatedMs) * ConnectionsPerSec / 1000.0f, 0.0f);
		network->ConnectionsUpdatedMs = nowMs;
		if (network->Connections > MaxConnections - 1.0f) {
			bool wasRefused = network->IsRefused;
			network->IsRefused = true;
			return (wasRefused ? ConnectionLimit::RefusedAgain : ConnectionLimit::Refused);
		}
		network->Connections += 1.0f;
		network->IsRefused = false;
		return ConnectionLimit::Allowed;
	}

	bool ConnectionLimiter::IsLoginAllowed(StringView address, std::uint64_t nowMs) const
	{
		auto it = _networks.find(GetNetwork(address));
		return (it == _networks.end() || it->second.FailedLogins < MaxFailedLogins || nowMs - it->second.FailedSinceMs >= FailedLoginsMs);
	}

	void ConnectionLimiter::AddFailedLogin(StringView address, std::uint64_t nowMs)
	{
		if (Network* network = FindNetwork(address, nowMs)) {
			if (nowMs - network->FailedSinceMs >= FailedLoginsMs) {
				network->FailedLogins = 0;
			}
			if (network->FailedLogins == 0) {
				network->FailedSinceMs = nowMs;
			}
			network->FailedLogins++;
		}
	}

	ConnectionLimiter::Network* ConnectionLimiter::FindNetwork(StringView address, std::uint64_t nowMs)
	{
		if (IsPrivateAddress(address)) {
			return nullptr;
		}

		ForgetOldNetworks(nowMs);
		String name = GetNetwork(address);
		auto it = _networks.find(name);
		if (it == _networks.end()) {
			if (_networks.size() >= MaxNetworks) {
				return nullptr;
			}
			it = _networks.emplace(Death::move(name), Network{ 0.0f, nowMs, 0, nowMs, false }).first;
		}
		return &it->second;
	}

	void ConnectionLimiter::ForgetOldNetworks(std::uint64_t nowMs)
	{
		constexpr std::uint64_t IntervalMs = 5 * 1000;
		constexpr std::uint64_t MaxConnectionsMs = std::uint64_t(MaxConnections / ConnectionsPerSec * 1000.0f);

		if (nowMs - _cleanedMs < IntervalMs) {
			return;
		}
		_cleanedMs = nowMs;

		SmallVector<String, 0> oldNetworks;
		for (const auto& [name, network] : _networks) {
			if (nowMs - network.ConnectionsUpdatedMs >= MaxConnectionsMs && nowMs - network.FailedSinceMs >= FailedLoginsMs) {
				oldNetworks.push_back(name);
			}
		}
		for (const String& name : oldNetworks) {
			_networks.erase(name);
		}
	}
}

#endif
