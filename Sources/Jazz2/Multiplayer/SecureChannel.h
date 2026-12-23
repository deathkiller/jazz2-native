#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <Containers/Array.h>
#include <Containers/ArrayView.h>
#include <Containers/StaticArray.h>

using namespace Death::Containers;

namespace Jazz2::Multiplayer
{
	/** @brief Side of a @ref SecureChannel */
	enum class SecureChannelRole : std::uint8_t
	{
		Client,		/**< Client */
		Server		/**< Server */
	};

	/**
		@brief Encrypts packets between a client and a server

		Both sides exchange one-time public keys first. The keys that encrypt the packets are derived from them and from
		everything that was exchanged, so nobody who only listens can read the packets, not even once the identities of both
		sides are known. Who the other side is has to be proved separately, by a signature of @ref GetTranscript().

		Each direction has its own key and counts its packets. A packet that was changed, repeated or came out of order is
		refused, one that was lost is not a problem.
	*/
	class SecureChannel
	{
	public:
		/** @brief Size of a one-time public key in bytes */
		static constexpr std::size_t KeySize = 32;
		/** @brief Size of the transcript in bytes */
		static constexpr std::size_t TranscriptSize = 64;
		/** @brief How many bytes longer an encrypted packet is, including the packet type */
		static constexpr std::size_t Overhead = 8 + 16 + 1;

		/** @brief Creates a channel for one side of a connection */
		explicit SecureChannel(SecureChannelRole role);
		~SecureChannel();

		SecureChannel(const SecureChannel&) = delete;
		SecureChannel& operator=(const SecureChannel&) = delete;

		/** @brief Creates a one-time key, returns `false` if there's no source of random data */
		bool Begin(StaticArray<KeySize, std::uint8_t>& publicKey);
		/**
		 * @brief Derives the keys, packets can be encrypted from now on
		 *
		 * @param remotePublicKey	One-time public key of the other side
		 * @param clientHello		Everything the client sent, including its one-time public key
		 * @param serverHello		Everything the server sent up to its signature, including its one-time public key
		 *
		 * Returns `false` if the key of the other side is not acceptable or @ref Begin() wasn't called.
		 */
		bool Complete(const StaticArray<KeySize, std::uint8_t>& remotePublicKey, ArrayView<const std::uint8_t> clientHello,
			ArrayView<const std::uint8_t> serverHello);
		/** @brief Returns `true` if packets can be encrypted */
		bool IsReady() const {
			return _isReady;
		}
		/** @brief Returns the hash of everything that was exchanged, both sides sign it to prove who they are */
		ArrayView<const std::uint8_t> GetTranscript() const;

		/**
		 * @brief Encrypts a packet
		 *
		 * Packets have to be sent in the order they were encrypted in, so the caller keeps a lock over both.
		 */
		bool Seal(std::uint8_t packetType, ArrayView<const std::uint8_t> data, Array<std::uint8_t>& sealed);
		/** @brief Decrypts a packet, returns `false` if it isn't from the other side or was already received */
		bool Open(ArrayView<const std::uint8_t> sealed, std::uint8_t& packetType, Array<std::uint8_t>& data);

	private:
		SecureChannelRole _role;
		bool _hasOneTimeKey;
		bool _isReady;
		std::uint8_t _oneTimeKey[KeySize];
		std::uint8_t _sendKey[32];
		std::uint8_t _receiveKey[32];
		std::uint8_t _transcript[TranscriptSize];
		std::uint64_t _sentCount;
		std::uint64_t _receivedCount;
	};
}

#endif
