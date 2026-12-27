#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"
#include "../../nCine/Base/HashMap.h"

#include <Containers/String.h>
#include <Containers/StringView.h>

using namespace Death::Containers;
using namespace nCine;

namespace Jazz2::Multiplayer
{
	/** @brief What @ref ConnectionLimiter thinks about a new connection */
	enum class ConnectionLimit : std::uint8_t
	{
		Allowed,		/**< The connection is allowed */
		Refused,		/**< There were too many of them, and it's the first one refused after an allowed one */
		RefusedAgain	/**< The same, but another one was refused just before */
	};

	/**
		@brief Limits how often somebody can connect and fail to log in

		Counts by networks, not by addresses, because everybody has at least a whole /64 network of IPv6 addresses to choose
		from. An IPv4 address is a network of its own. Addresses that can be shared by all the players aren't limited.
	*/
	class ConnectionLimiter
	{
	public:
		/** @{ @name Constants */

		/** @brief How many connections of a network can come at once */
		static constexpr float MaxConnections = 32.0f;
		/** @brief How many more can come each second after that */
		static constexpr float ConnectionsPerSec = 0.5f;
		/** @brief How many logins of a network can fail within @ref FailedLoginsMs */
		static constexpr std::uint32_t MaxFailedLogins = 5;
		/** @brief Time in milliseconds after which failed logins are forgotten */
		static constexpr std::uint64_t FailedLoginsMs = 60 * 1000;
		/** @brief How many networks are remembered at most, the other ones aren't limited meanwhile */
		static constexpr std::size_t MaxNetworks = 4096;

		/** @} */

		/** @brief Returns the network an address belongs to, or the address itself if it isn't valid */
		static String GetNetwork(StringView address);
		/** @brief Returns `true` if many players can share the address without anybody being behind it */
		static bool IsPrivateAddress(StringView address);

		/** @brief Creates a new instance */
		ConnectionLimiter();

		/** @brief Counts a new connection of an address and returns whether it's allowed */
		ConnectionLimit AddConnection(StringView address, std::uint64_t nowMs);
		/** @brief Returns `false` if there were too many failed logins from the network of an address lately */
		bool IsLoginAllowed(StringView address, std::uint64_t nowMs) const;
		/** @brief Counts a failed login of an address */
		void AddFailedLogin(StringView address, std::uint64_t nowMs);

	private:
#ifndef DOXYGEN_GENERATING_OUTPUT
		struct Network {
			float Connections;
			std::uint64_t ConnectionsUpdatedMs;
			std::uint32_t FailedLogins;
			std::uint64_t FailedSinceMs;
			bool IsRefused;
		};
#endif

		HashMap<String, Network> _networks;
		std::uint64_t _cleanedMs;

		// Returns `nullptr` if the address isn't limited
		Network* FindNetwork(StringView address, std::uint64_t nowMs);
		void ForgetOldNetworks(std::uint64_t nowMs);
	};
}

#endif
