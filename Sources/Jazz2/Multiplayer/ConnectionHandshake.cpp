#include "ConnectionHandshake.h"

#if defined(WITH_MULTIPLAYER)

#include <cstring>

#include <Base/Memory.h>

using namespace Death;

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr char GameId[] = { 'J', '2', 'R', ' ' };

		// Flags of the answer of a server
		constexpr std::uint8_t VersionRangeFollows = 0x01;

		// Flags of the authentication
		constexpr std::uint8_t RefusesAdminFlag = 0x01;
		constexpr std::uint8_t HasAdminKeyFlag = 0x02;

		bool CanRead(const MemoryStream& packet, std::int64_t bytes)
		{
			return (bytes >= 0 && bytes <= packet.GetSize() - packet.GetPosition());
		}

		template<std::size_t size>
		bool TryRead(MemoryStream& packet, StaticArray<size, std::uint8_t>& value)
		{
			if (!CanRead(packet, std::int64_t(size))) {
				return false;
			}
			packet.Read(value.data(), std::int64_t(size));
			return true;
		}

		bool TryRead(MemoryStream& packet, std::uint32_t length, String& value)
		{
			if (!CanRead(packet, length)) {
				return false;
			}
			value = String{NoInit, length};
			packet.Read(value.data(), length);
			return true;
		}

		template<std::size_t size>
		void Write(MemoryStream& packet, const StaticArray<size, std::uint8_t>& value)
		{
			packet.Write(value.data(), std::int64_t(size));
		}

		ArrayView<const std::uint8_t> GetWritten(const MemoryStream& packet)
		{
			return { packet.GetBuffer(), std::size_t(packet.GetSize()) };
		}
	}

	AuthRequest::AuthRequest()
		: PlayerKey{}, RefusesAdmin(false), HasAdminKey(false), AdminKey{}, UserId(0), FurColor(0)
	{
	}

	bool ConnectionHandshake::WriteHello(MemoryStream& hello, SecureChannel& channel, std::uint64_t protocolVersion)
	{
		StaticArray<SecureChannel::KeySize, std::uint8_t> oneTimeKey;
		if (!channel.Begin(oneTimeKey)) {
			return false;
		}

		hello.Write(GameId, sizeof(GameId));
		hello.WriteVariableUint64(protocolVersion);
		Write(hello, oneTimeKey);
		return true;
	}

	Reason ConnectionHandshake::ProcessHello(ArrayView<const std::uint8_t> hello, MemoryStream& response, SecureChannel& channel,
		const IdentityKey& serverKey, std::uint16_t serverPort, std::uint64_t minVersion, std::uint64_t maxVersion)
	{
		MemoryStream packet(hello);
		char gameId[sizeof(GameId)] = {};
		packet.Read(gameId, sizeof(gameId));
		std::uint64_t protocolVersion = packet.ReadVariableUint64();
		if (std::memcmp(gameId, GameId, sizeof(GameId)) != 0 || protocolVersion < minVersion || protocolVersion > maxVersion) {
			return Reason::IncompatibleVersion;
		}

		StaticArray<SecureChannel::KeySize, std::uint8_t> clientOneTimeKey, serverOneTimeKey;
		if (!TryRead(packet, clientOneTimeKey) || packet.GetPosition() != packet.GetSize()) {
			// The same version, but not the same format
			return Reason::IncompatibleVersion;
		}
		if (!channel.Begin(serverOneTimeKey)) {
			return Reason::ServerNotReady;
		}

		response.WriteValue<std::uint8_t>(VersionRangeFollows);
		response.WriteVariableUint64(minVersion);
		response.WriteVariableUint64(maxVersion);
		response.WriteValueAsLE<std::uint16_t>(serverPort);
		Write(response, serverKey.GetPublicKey());
		Write(response, serverOneTimeKey);

		if (!channel.Complete(clientOneTimeKey, hello, GetWritten(response))) {
			return Reason::ProtocolViolation;
		}

		Write(response, serverKey.Sign(IdentityPurpose::Server, channel.GetTranscript()));
		return Reason::Unknown;
	}

	Reason ConnectionHandshake::ProcessHelloResponse(ArrayView<const std::uint8_t> response, ArrayView<const std::uint8_t> hello,
		SecureChannel& channel, std::uint64_t protocolVersion, IdentityPublicKey& serverKey, std::uint16_t& serverPort)
	{
		MemoryStream packet(response);
		std::uint8_t flags = packet.ReadValue<std::uint8_t>();
		std::uint64_t minVersion = packet.ReadVariableUint64();
		std::uint64_t maxVersion = packet.ReadVariableUint64();
		// It's the server that decides, but only the client can leave a server that let it in by mistake
		if ((flags & VersionRangeFollows) == 0 || protocolVersion < minVersion || protocolVersion > maxVersion) {
			return Reason::IncompatibleVersion;
		}

		StaticArray<SecureChannel::KeySize, std::uint8_t> serverOneTimeKey;
		IdentitySignature signature;
		if (!CanRead(packet, sizeof(std::uint16_t))) {
			return Reason::ProtocolViolation;
		}
		serverPort = packet.ReadValueAsLE<std::uint16_t>();
		if (!TryRead(packet, serverKey) || !TryRead(packet, serverOneTimeKey)) {
			return Reason::ProtocolViolation;
		}
		std::size_t signedSize = std::size_t(packet.GetPosition());
		if (!TryRead(packet, signature) || packet.GetPosition() != packet.GetSize()) {
			return Reason::ProtocolViolation;
		}

		if (!channel.Complete(serverOneTimeKey, hello, response.prefix(signedSize)) ||
			!IdentityKey::Verify(serverKey, IdentityPurpose::Server, channel.GetTranscript(), signature)) {
			return Reason::AuthFailed;
		}
		return Reason::Unknown;
	}

	void ConnectionHandshake::WriteAuth(MemoryStream& packet, const AuthRequest& request, const SecureChannel& channel,
		const IdentityKey& playerKey, const IdentityKey* adminKey)
	{
		std::uint8_t flags = 0;
		if (request.RefusesAdmin) {
			flags |= RefusesAdminFlag;
		}
		if (adminKey != nullptr) {
			flags |= HasAdminKeyFlag;
		}
		packet.WriteValue<std::uint8_t>(flags);

		Write(packet, playerKey.GetPublicKey());
		Write(packet, playerKey.Sign(IdentityPurpose::Player, channel.GetTranscript()));
		if (adminKey != nullptr) {
			WriteAdminLogin(packet, channel, *adminKey);
		}

		packet.WriteVariableUint32(std::uint32_t(request.ServerPassword.size()));
		packet.Write(request.ServerPassword.data(), std::int64_t(request.ServerPassword.size()));

		DEATH_DEBUG_ASSERT(request.PlayerName.size() <= MaxPlayerNameLength);
		packet.WriteValue<std::uint8_t>(std::uint8_t(request.PlayerName.size()));
		packet.Write(request.PlayerName.data(), std::int64_t(request.PlayerName.size()));

		StringView deviceId = request.DeviceId;
		if (deviceId.size() > UINT8_MAX) {
			deviceId = deviceId.prefix(UINT8_MAX);
		}
		packet.WriteValue<std::uint8_t>(std::uint8_t(deviceId.size()));
		packet.Write(deviceId.data(), std::int64_t(deviceId.size()));

		packet.WriteVariableUint64(request.UserId);
		packet.WriteValueAsLE<std::uint32_t>(request.FurColor);
	}

	Reason ConnectionHandshake::ProcessAuth(ArrayView<const std::uint8_t> data, AuthRequest& request, const SecureChannel& channel)
	{
		if (!channel.IsReady()) {
			return Reason::ProtocolViolation;
		}

		MemoryStream packet(data);
		std::uint8_t flags = packet.ReadValue<std::uint8_t>();
		request.RefusesAdmin = ((flags & RefusesAdminFlag) != 0);
		request.HasAdminKey = ((flags & HasAdminKeyFlag) != 0);

		IdentitySignature signature;
		if (!TryRead(packet, request.PlayerKey) || !TryRead(packet, signature)) {
			return Reason::ProtocolViolation;
		}
		if (!IdentityKey::Verify(request.PlayerKey, IdentityPurpose::Player, channel.GetTranscript(), signature)) {
			return Reason::AuthFailed;
		}
		if (request.HasAdminKey) {
			if (!TryRead(packet, request.AdminKey) || !TryRead(packet, signature)) {
				return Reason::ProtocolViolation;
			}
			if (!IdentityKey::Verify(request.AdminKey, IdentityPurpose::Admin, channel.GetTranscript(), signature)) {
				return Reason::AuthFailed;
			}
		}

		// The lengths come from a peer that isn't let in yet, so they're bounded before anything is allocated
		std::uint32_t passwordLength = packet.ReadVariableUint32();
		if (passwordLength > MaxServerPasswordLength || !TryRead(packet, passwordLength, request.ServerPassword)) {
			return Reason::InvalidPassword;
		}
		std::uint8_t playerNameLength = packet.ReadValue<std::uint8_t>();
		if (playerNameLength == 0 || playerNameLength > MaxPlayerNameLength || !TryRead(packet, playerNameLength, request.PlayerName)) {
			return Reason::InvalidPlayerName;
		}
		std::uint8_t deviceIdLength = packet.ReadValue<std::uint8_t>();
		if (!TryRead(packet, deviceIdLength, request.DeviceId)) {
			return Reason::ProtocolViolation;
		}
		request.UserId = packet.ReadVariableUint64();
		if (!CanRead(packet, sizeof(std::uint32_t))) {
			return Reason::ProtocolViolation;
		}
		request.FurColor = packet.ReadValueAsLE<std::uint32_t>();
		return Reason::Unknown;
	}

	void ConnectionHandshake::WriteAdminLogin(MemoryStream& packet, const SecureChannel& channel, const IdentityKey& adminKey)
	{
		Write(packet, adminKey.GetPublicKey());
		Write(packet, adminKey.Sign(IdentityPurpose::Admin, channel.GetTranscript()));
	}

	bool ConnectionHandshake::ProcessAdminLogin(ArrayView<const std::uint8_t> data, IdentityPublicKey& adminKey, const SecureChannel& channel)
	{
		MemoryStream packet(data);
		IdentitySignature signature;
		return (channel.IsReady() && TryRead(packet, adminKey) && TryRead(packet, signature) && packet.GetPosition() == packet.GetSize() &&
			IdentityKey::Verify(adminKey, IdentityPurpose::Admin, channel.GetTranscript(), signature));
	}

	StaticArray<16, std::uint8_t> ConnectionHandshake::GetServerId(const IdentityPublicKey& serverKey, std::uint16_t serverPort)
	{
		StaticArray<16, std::uint8_t> id = IdentityKey::GetId(serverKey);
		std::uint16_t serverPortLE = Memory::AsLE(serverPort);
		std::memcpy(&id[id.size() - sizeof(serverPortLE)], &serverPortLE, sizeof(serverPortLE));
		return id;
	}
}

#endif
