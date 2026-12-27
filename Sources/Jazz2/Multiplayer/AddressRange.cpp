#include "AddressRange.h"

#if defined(WITH_MULTIPLAYER)

#include <cstring>

#include <Base/Format.h>

using namespace Death;
using namespace Death::Containers::Literals;

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr std::int32_t IPv4PrefixLength = 96;
		constexpr std::uint8_t IPv4Prefix[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };

		bool TryParseNumber(StringView value, std::int32_t max, std::int32_t& result)
		{
			if (value.empty() || value.size() > 3 || (value.size() > 1 && value[0] == '0')) {
				return false;
			}
			result = 0;
			for (char c : value) {
				if (c < '0' || c > '9') {
					return false;
				}
				result = result * 10 + (c - '0');
			}
			return (result <= max);
		}

		bool TryParseIPv4(StringView value, std::uint8_t* bytes)
		{
			std::size_t start = 0;
			for (std::int32_t i = 0; i < 4; i++) {
				std::size_t end = start;
				while (end < value.size() && value[end] != '.') {
					end++;
				}
				std::int32_t number;
				if (!TryParseNumber(value.slice(start, end), 255, number)) {
					return false;
				}
				bytes[i] = std::uint8_t(number);
				if (i < 3) {
					if (end >= value.size()) {
						return false;
					}
					start = end + 1;
				} else if (end != value.size()) {
					return false;
				}
			}
			return true;
		}

		bool TryParseIPv6(StringView value, std::uint8_t* bytes)
		{
			std::uint8_t result[16] = {};
			std::size_t length = 0;
			std::int32_t gap = -1;
			std::size_t i = 0;

			if (value.hasPrefix("::"_s)) {
				gap = 0;
				i = 2;
			} else if (value.empty() || value[0] == ':') {
				return false;
			}

			while (i < value.size()) {
				std::size_t end = i;
				bool isIPv4 = false;
				while (end < value.size() && value[end] != ':') {
					isIPv4 |= (value[end] == '.');
					end++;
				}

				if (isIPv4) {
					// Only the last 4 bytes can be written as an IPv4 address
					if (end != value.size() || length > 12 || !TryParseIPv4(value.slice(i, end), &result[length])) {
						return false;
					}
					length += 4;
					break;
				}

				if (end == i || end - i > 4 || length > 14) {
					return false;
				}
				std::uint32_t group = 0;
				for (std::size_t j = i; j < end; j++) {
					char c = value[j];
					std::uint32_t digit;
					if (c >= '0' && c <= '9') {
						digit = std::uint32_t(c - '0');
					} else if (c >= 'a' && c <= 'f') {
						digit = std::uint32_t(c - 'a' + 10);
					} else if (c >= 'A' && c <= 'F') {
						digit = std::uint32_t(c - 'A' + 10);
					} else {
						return false;
					}
					group = (group << 4) | digit;
				}
				result[length++] = std::uint8_t(group >> 8);
				result[length++] = std::uint8_t(group);

				if (end == value.size()) {
					break;
				}
				i = end + 1;
				if (i == value.size()) {
					// A single colon at the end
					return false;
				}
				if (value[i] == ':') {
					if (gap >= 0) {
						return false;
					}
					gap = std::int32_t(length);
					i++;
				}
			}

			if (gap < 0) {
				if (length != 16) {
					return false;
				}
			} else {
				if (length > 14) {
					return false;
				}
				std::size_t tail = length - std::size_t(gap);
				std::memmove(&result[16 - tail], &result[gap], tail);
				std::memset(&result[gap], 0, 16 - length);
			}

			std::memcpy(bytes, result, sizeof(result));
			return true;
		}
	}

	IpAddress::IpAddress()
		: _bytes{}
	{
	}

	bool IpAddress::TryParse(StringView value, IpAddress& address)
	{
		value = value.trimmed();
		if (value.hasPrefix('[') && value.hasSuffix(']')) {
			value = value.slice(1, value.size() - 1);
			if (!value.contains(':')) {
				return false;
			}
		}

		IpAddress result;
		if (!value.contains(':')) {
			std::memcpy(&result._bytes[0], IPv4Prefix, sizeof(IPv4Prefix));
			if (!TryParseIPv4(value, &result._bytes[12])) {
				return false;
			}
		} else {
			// The scope is only a name of an interface of this machine
			if (StringView scope = value.find('%')) {
				for (char c : value.suffix(scope.end())) {
					bool isAllowed = ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.');
					if (!isAllowed) {
						return false;
					}
				}
				value = value.prefix(scope.begin());
			}
			if (!TryParseIPv6(value, result._bytes.data())) {
				return false;
			}
		}
		address = result;
		return true;
	}

	bool IpAddress::IsIPv4() const
	{
		return (std::memcmp(_bytes.data(), IPv4Prefix, sizeof(IPv4Prefix)) == 0);
	}

	IpAddress IpAddress::WithPrefix(std::int32_t prefixLength, bool fillWithOnes) const
	{
		IpAddress result = *this;
		for (std::int32_t i = 0; i < 16; i++) {
			std::int32_t keptBits = prefixLength - i * 8;
			std::uint8_t mask = std::uint8_t(keptBits >= 8 ? 0xFF : (keptBits <= 0 ? 0x00 : 0xFF << (8 - keptBits)));
			result._bytes[i] = std::uint8_t((_bytes[i] & mask) | (fillWithOnes ? std::uint8_t(~mask) : 0));
		}
		return result;
	}

	String IpAddress::ToString() const
	{
		char buffer[48];
		std::size_t length = 0;
		if (IsIPv4()) {
			length = formatInto(buffer, "{}.{}.{}.{}", _bytes[12], _bytes[13], _bytes[14], _bytes[15]);
			return String(buffer, length);
		}

		// The longest run of at least two zero groups is left out
		std::int32_t gapStart = -1, gapLength = 1;
		for (std::int32_t i = 0; i < 8; i++) {
			std::int32_t end = i;
			while (end < 8 && _bytes[end * 2] == 0 && _bytes[end * 2 + 1] == 0) {
				end++;
			}
			if (end - i > gapLength) {
				gapStart = i;
				gapLength = end - i;
			}
			if (end > i) {
				i = end - 1;
			}
		}

		for (std::int32_t i = 0; i < 8; i++) {
			if (i == gapStart) {
				buffer[length++] = ':';
				buffer[length++] = ':';
				i += gapLength - 1;
				continue;
			}
			if (i > 0 && i != gapStart + gapLength) {
				buffer[length++] = ':';
			} else if (i > 0 && gapStart < 0) {
				buffer[length++] = ':';
			}
			std::uint32_t group = (std::uint32_t(_bytes[i * 2]) << 8) | _bytes[i * 2 + 1];
			length += formatInto({ &buffer[length], sizeof(buffer) - length }, "{:x}", group);
		}
		return String(buffer, length);
	}

	bool IpAddress::operator==(const IpAddress& other) const
	{
		return (std::memcmp(_bytes.data(), other._bytes.data(), _bytes.size()) == 0);
	}

	bool IpAddress::operator!=(const IpAddress& other) const
	{
		return !operator==(other);
	}

	bool IpAddress::operator<(const IpAddress& other) const
	{
		return (std::memcmp(_bytes.data(), other._bytes.data(), _bytes.size()) < 0);
	}

	bool AddressRange::TryParse(StringView value, AddressRange& range)
	{
		value = value.trimmed();

		if (StringView separator = value.find('/')) {
			IpAddress address;
			std::int32_t prefixLength;
			StringView addressPart = value.prefix(separator.begin());
			if (!IpAddress::TryParse(addressPart, address)) {
				return false;
			}
			// An IPv4 address mapped into IPv6 has the prefix of the IPv6 one
			bool isWrittenAsIPv4 = !addressPart.contains(':');
			if (!TryParseNumber(value.suffix(separator.end()), isWrittenAsIPv4 ? 32 : 128, prefixLength)) {
				return false;
			}
			if (isWrittenAsIPv4) {
				prefixLength += IPv4PrefixLength;
			}
			range._first = address.WithPrefix(prefixLength, false);
			range._last = address.WithPrefix(prefixLength, true);
			return true;
		}

		if (StringView separator = value.find('-')) {
			IpAddress first, last;
			if (!IpAddress::TryParse(value.prefix(separator.begin()), first) || !IpAddress::TryParse(value.suffix(separator.end()), last) ||
				first.IsIPv4() != last.IsIPv4() || last < first) {
				return false;
			}
			range._first = first;
			range._last = last;
			return true;
		}

		IpAddress address;
		if (!IpAddress::TryParse(value, address)) {
			return false;
		}
		range._first = address;
		range._last = address;
		return true;
	}

	bool AddressRange::Contains(const IpAddress& address) const
	{
		return (address.IsIPv4() == (_first.IsIPv4() && _last.IsIPv4()) && !(address < _first) && !(_last < address));
	}

	bool AddressRange::IsSingleAddress() const
	{
		return (_first == _last);
	}

	String AddressRange::GetSuggestedRange(const IpAddress& address)
	{
		if (address.IsIPv4()) {
			return address.ToString();
		}

		constexpr std::int32_t NetworkPrefixLength = 64;
		return format("{}/{}", address.WithPrefix(NetworkPrefixLength, false).ToString(), NetworkPrefixLength);
	}
}

#endif
