#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <Containers/StaticArray.h>
#include <Containers/String.h>
#include <Containers/StringView.h>

using namespace Death::Containers;

namespace Jazz2::Multiplayer
{
	/**
		@brief IPv4 or IPv6 address

		An IPv4 address is kept as the IPv6 address it's mapped to, so an address is the same whichever way it was written.
	*/
	class IpAddress
	{
	public:
		/** @brief Creates an unspecified IPv6 address */
		IpAddress();

		/** @brief Parses an address, an IPv6 one may be in brackets and may have a scope, returns `false` if it isn't one */
		static bool TryParse(StringView value, IpAddress& address);

		/** @brief Returns `true` if it's an IPv4 address */
		bool IsIPv4() const;
		/** @brief Returns the address with everything after the first @p prefixLength bits set to zero, or to one */
		IpAddress WithPrefix(std::int32_t prefixLength, bool fillWithOnes) const;
		/** @brief Returns the string representation, an IPv6 address without brackets */
		String ToString() const;

		/** @brief Equality operator */
		bool operator==(const IpAddress& other) const;
		/** @brief Inequality operator */
		bool operator!=(const IpAddress& other) const;
		/** @brief Less-than operator, compares addresses as numbers */
		bool operator<(const IpAddress& other) const;

	private:
		StaticArray<16, std::uint8_t> _bytes;
	};

	/**
		@brief Range of IPv4 or IPv6 addresses

		Written as a single address, an address with the length of its prefix (`203.0.113.0/24`, `2001:db8:1:2::/64`), or the
		first and the last address (`198.51.100.10-198.51.100.60`).
	*/
	class AddressRange
	{
	public:
		/** @brief Parses a range, returns `false` if it isn't one */
		static bool TryParse(StringView value, AddressRange& range);

		/** @brief Returns `true` if the address is in the range, an IPv4 address is never in a range of IPv6 ones */
		bool Contains(const IpAddress& address) const;
		/** @brief Returns `true` if the range has only one address */
		bool IsSingleAddress() const;

		/**
		 * @brief Returns the range that should be banned together with an address
		 *
		 * An IPv4 address alone. An IPv6 address with the rest of its /64 network, because a player can choose any of it.
		 */
		static String GetSuggestedRange(const IpAddress& address);

	private:
		IpAddress _first;
		IpAddress _last;
	};
}

#endif
