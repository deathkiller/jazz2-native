#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../Main.h"

#include <Containers/ArrayView.h>
#include <Containers/StaticArray.h>
#include <Containers/StringView.h>

using namespace Death::Containers;

namespace Jazz2::Multiplayer
{
	/** @brief Secret an @ref IdentityKey is made from */
	using IdentitySeed = StaticArray<32, std::uint8_t>;
	/** @brief Public part of an @ref IdentityKey */
	using IdentityPublicKey = StaticArray<32, std::uint8_t>;
	/** @brief Signature made by an @ref IdentityKey */
	using IdentitySignature = StaticArray<64, std::uint8_t>;

	/** @brief What a signature of an @ref IdentityKey proves, one can't be used in place of another */
	enum class IdentityPurpose : std::uint8_t
	{
		Server,		/**< The server owns its key */
		Player,		/**< The player owns the key its ID is derived from */
		Admin		/**< The player knows the password of an admin group */
	};

	/**
		@brief Key that proves who a player, a server or an admin is

		The secret never leaves the machine. The other side knows only the public key and checks a signature of what both
		sides exchanged when they connected, so a signature given to one server is worthless for any other.
	*/
	class IdentityKey
	{
	public:
		/** @brief Shortest password an admin group may have, in bytes */
		static constexpr std::size_t MinPasswordLength = 12;
		/** @brief Longest password an admin group may have, in bytes */
		static constexpr std::size_t MaxPasswordLength = 128;

		/** @brief Creates the key that belongs to a seed */
		explicit IdentityKey(const IdentitySeed& seed);
		~IdentityKey();

		IdentityKey(const IdentityKey&) = delete;
		IdentityKey& operator=(const IdentityKey&) = delete;

		/** @brief Returns the public key */
		const IdentityPublicKey& GetPublicKey() const {
			return _publicKey;
		}

		/** @brief Signs a message */
		IdentitySignature Sign(IdentityPurpose purpose, ArrayView<const std::uint8_t> message) const;
		/** @brief Returns `true` if the message was signed for the purpose by the owner of the public key */
		static bool Verify(const IdentityPublicKey& publicKey, IdentityPurpose purpose, ArrayView<const std::uint8_t> message,
			const IdentitySignature& signature);

		/** @brief Fills a new random seed, returns `false` if there's no source of random data */
		static bool CreateSeed(IdentitySeed& seed);
		/** @brief Returns `false` for a seed that was never filled, its key would be known to everybody */
		static bool IsSeedValid(const IdentitySeed& seed);
		/**
		 * @brief Derives a seed from a password of an admin group
		 *
		 * Deliberately slow and uses several megabytes of memory, so don't call it repeatedly. The same password gives a
		 * different seed for every server. Returns `false` if there isn't enough memory.
		 */
		static bool CreateSeedFromPassword(StringView password, const IdentityPublicKey& serverKey, IdentitySeed& seed);
		/** @brief Creates a random password that is easy to read and type */
		static String CreatePassword();
		/** @brief Returns the ID that belongs to a public key */
		static StaticArray<16, std::uint8_t> GetId(const IdentityPublicKey& publicKey);

		/** @brief Converts a public key to the string representation */
		static String KeyToString(const IdentityPublicKey& publicKey);
		/** @brief Converts the string representation back to a public key, returns `false` if it isn't one */
		static bool TryParseKey(StringView value, IdentityPublicKey& publicKey);

	private:
		std::uint8_t _secretKey[64];
		IdentityPublicKey _publicKey;
	};
}

#endif
