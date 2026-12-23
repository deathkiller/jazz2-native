#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "IdentityKey.h"
#include "Reason.h"
#include "SecureChannel.h"

#include <Containers/String.h>
#include <IO/MemoryStream.h>

using namespace Death::Containers;
using namespace Death::IO;

namespace Jazz2::Multiplayer
{
	/** @brief What a client tells a server about its player, sent encrypted */
	struct AuthRequest
	{
		/** @brief Public key the ID of the player is derived from, the client proved it owns it */
		IdentityPublicKey PlayerKey;
		/** @brief Whether the player doesn't want the rights of an admin its ID would give it */
		bool RefusesAdmin;
		/** @brief Whether the client proved it knows the password of an admin group */
		bool HasAdminKey;
		/** @brief Public key derived from the password of an admin group, only with @ref HasAdminKey */
		IdentityPublicKey AdminKey;
		/** @brief Password of the server */
		String ServerPassword;
		/** @brief Player name, not sanitized */
		String PlayerName;
		/** @brief Device identifier */
		String DeviceId;
		/** @brief User ID of a 3rd party authentication provider, 0 if none */
		std::uint64_t UserId;
		/** @brief Player character recolor */
		std::uint32_t FurColor;

		/** @brief Creates an empty request */
		AuthRequest();
	};

	/**
		@brief Messages a client and a server exchange before anything else

		The client sends a hello with its version and a one-time key. The server answers with the versions it accepts, its own
		one-time key and its public key, all of it signed. From then on both sides have a @ref SecureChannel, and the client
		sends an @ref AuthRequest through it, with signatures that prove who the player is. They cover everything exchanged so
		far, so a server can't use them to log in to another one.

		Methods that process a message return @ref Reason::Unknown if it's all right, otherwise why the connection should end.
	*/
	class ConnectionHandshake
	{
	public:
		ConnectionHandshake() = delete;

		/** @brief Longest password of a server in bytes */
		static constexpr std::uint32_t MaxServerPasswordLength = 256;
		/** @brief Longest name of a player in bytes */
		static constexpr std::uint32_t MaxPlayerNameLength = 32;

		/** @brief Writes the first message of a client, returns `false` if there's no source of random data */
		static bool WriteHello(MemoryStream& hello, SecureChannel& channel, std::uint64_t protocolVersion);
		/**
		 * @brief Processes the first message of a client on a server and writes the answer
		 *
		 * The version goes first in the message and is checked before anything else, so also a client that speaks an entirely
		 * different protocol gets to know why it was refused.
		 */
		static Reason ProcessHello(ArrayView<const std::uint8_t> hello, MemoryStream& response, SecureChannel& channel,
			const IdentityKey& serverKey, std::uint16_t serverPort, std::uint64_t minVersion, std::uint64_t maxVersion);
		/**
		 * @brief Processes the answer of a server on a client
		 *
		 * The server proved that it owns @p serverKey, whether it's the right server has to be decided by the caller.
		 */
		static Reason ProcessHelloResponse(ArrayView<const std::uint8_t> response, ArrayView<const std::uint8_t> hello,
			SecureChannel& channel, std::uint64_t protocolVersion, IdentityPublicKey& serverKey, std::uint16_t& serverPort);

		/** @brief Writes the authentication of a client, @p adminKey is `nullptr` if it doesn't log in as an admin */
		static void WriteAuth(MemoryStream& packet, const AuthRequest& request, const SecureChannel& channel,
			const IdentityKey& playerKey, const IdentityKey* adminKey);
		/** @brief Processes the authentication of a client on a server */
		static Reason ProcessAuth(ArrayView<const std::uint8_t> data, AuthRequest& request, const SecureChannel& channel);

		/** @brief Writes the proof that a client which is already connected knows the password of an admin group */
		static void WriteAdminLogin(MemoryStream& packet, const SecureChannel& channel, const IdentityKey& adminKey);
		/** @brief Processes the proof on a server, returns `false` if it isn't valid */
		static bool ProcessAdminLogin(ArrayView<const std::uint8_t> data, IdentityPublicKey& adminKey, const SecureChannel& channel);

		/** @brief Returns the ID of a server, its port is a part of it, so more servers can share a key */
		static StaticArray<16, std::uint8_t> GetServerId(const IdentityPublicKey& serverKey, std::uint16_t serverPort);
	};
}

#endif
