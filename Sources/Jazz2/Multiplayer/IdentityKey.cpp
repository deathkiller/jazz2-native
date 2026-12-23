#include "IdentityKey.h"

#if defined(WITH_MULTIPLAYER)

#include "../../nCine/Base/SecureRandom.h"

#include <cstring>
#include <memory>
#include <new>

#include <Containers/String.h>
#include <monocypher/monocypher.h>

namespace Jazz2::Multiplayer
{
	namespace
	{
		// Letters and digits that can't be mistaken for one another
		constexpr char PasswordAlphabet[] = "abcdefghjkmnpqrstuvwxyz23456789";
		constexpr std::uint32_t PasswordAlphabetSize = sizeof(PasswordAlphabet) - 1;
		constexpr std::size_t PasswordGroupCount = 5;
		constexpr std::size_t PasswordGroupLength = 4;

		// Argon2id, 8 MB and 3 passes
		constexpr std::uint32_t PasswordMemoryBlocks = 8 * 1024;
		constexpr std::uint32_t PasswordPasses = 3;

		constexpr std::size_t HashSize = 64;

		// Every purpose hashes the message with a key of its own
		void HashMessage(std::uint8_t (&hash)[HashSize], IdentityPurpose purpose, ArrayView<const std::uint8_t> message)
		{
			const char* label;
			switch (purpose) {
				case IdentityPurpose::Server: label = "Jazz2 server identity"; break;
				case IdentityPurpose::Player: label = "Jazz2 player identity"; break;
				default: label = "Jazz2 admin identity"; break;
			}
			crypto_blake2b_keyed(hash, sizeof(hash), reinterpret_cast<const std::uint8_t*>(label), std::strlen(label),
				message.data(), message.size());
		}
	}

	IdentityKey::IdentityKey(const IdentitySeed& seed)
	{
		// The seed passed in is wiped
		std::uint8_t seedCopy[32];
		std::memcpy(seedCopy, seed.data(), sizeof(seedCopy));
		crypto_eddsa_key_pair(_secretKey, _publicKey.data(), seedCopy);
	}

	IdentityKey::~IdentityKey()
	{
		crypto_wipe(_secretKey, sizeof(_secretKey));
	}

	IdentitySignature IdentityKey::Sign(IdentityPurpose purpose, ArrayView<const std::uint8_t> message) const
	{
		std::uint8_t hash[HashSize];
		HashMessage(hash, purpose, message);
		IdentitySignature signature;
		crypto_eddsa_sign(signature.data(), _secretKey, hash, sizeof(hash));
		return signature;
	}

	bool IdentityKey::Verify(const IdentityPublicKey& publicKey, IdentityPurpose purpose, ArrayView<const std::uint8_t> message,
		const IdentitySignature& signature)
	{
		std::uint8_t hash[HashSize];
		HashMessage(hash, purpose, message);
		return (crypto_eddsa_check(signature.data(), publicKey.data(), hash, sizeof(hash)) == 0);
	}

	bool IdentityKey::CreateSeed(IdentitySeed& seed)
	{
		return nCine::SecureRandom::Fill(seed);
	}

	bool IdentityKey::IsSeedValid(const IdentitySeed& seed)
	{
		static constexpr std::uint8_t Empty[32] = {};
		return (crypto_verify32(seed.data(), Empty) != 0);
	}

	bool IdentityKey::CreateSeedFromPassword(StringView password, const IdentityPublicKey& serverKey, IdentitySeed& seed)
	{
		if (password.empty() || password.size() > MaxPasswordLength) {
			return false;
		}

		constexpr std::size_t WorkAreaWords = std::size_t(PasswordMemoryBlocks) * 1024 / sizeof(std::uint64_t);
		std::unique_ptr<std::uint64_t[]> workArea(new(std::nothrow) std::uint64_t[WorkAreaWords]);
		if (workArea == nullptr) {
			LOGE("Not enough memory to process the password");
			return false;
		}

		crypto_argon2_config config = { CRYPTO_ARGON2_ID, PasswordMemoryBlocks, PasswordPasses, 1 };
		crypto_argon2_inputs inputs = { reinterpret_cast<const std::uint8_t*>(password.data()), serverKey.data(),
			std::uint32_t(password.size()), std::uint32_t(serverKey.size()) };
		crypto_argon2(seed.data(), std::uint32_t(seed.size()), workArea.get(), config, inputs, crypto_argon2_no_extras);
		return true;
	}

	String IdentityKey::CreatePassword()
	{
		String result{NoInit, PasswordGroupCount * (PasswordGroupLength + 1) - 1};
		std::size_t length = 0;
		for (std::size_t i = 0; i < PasswordGroupCount * PasswordGroupLength; ) {
			std::uint8_t value;
			if (!nCine::SecureRandom::Fill(arrayView(&value, 1))) {
				return {};
			}
			// Values that would make some characters more likely are thrown away
			if (value >= 256 - (256 % PasswordAlphabetSize)) {
				continue;
			}
			if (i > 0 && i % PasswordGroupLength == 0) {
				result[length++] = '-';
			}
			result[length++] = PasswordAlphabet[value % PasswordAlphabetSize];
			i++;
		}
		return result;
	}

	StaticArray<16, std::uint8_t> IdentityKey::GetId(const IdentityPublicKey& publicKey)
	{
		StaticArray<16, std::uint8_t> id;
		crypto_blake2b(id.data(), id.size(), publicKey.data(), publicKey.size());
		return id;
	}

	String IdentityKey::KeyToString(const IdentityPublicKey& publicKey)
	{
		constexpr char HexDigits[] = "0123456789abcdef";
		String result{NoInit, publicKey.size() * 2};
		for (std::size_t i = 0; i < publicKey.size(); i++) {
			result[i * 2] = HexDigits[publicKey[i] >> 4];
			result[i * 2 + 1] = HexDigits[publicKey[i] & 0x0F];
		}
		return result;
	}

	bool IdentityKey::TryParseKey(StringView value, IdentityPublicKey& publicKey)
	{
		value = value.trimmed();
		if (value.size() != publicKey.size() * 2) {
			return false;
		}

		for (std::size_t i = 0; i < value.size(); i++) {
			char c = value[i];
			std::uint8_t digit;
			if (c >= '0' && c <= '9') {
				digit = std::uint8_t(c - '0');
			} else if (c >= 'a' && c <= 'f') {
				digit = std::uint8_t(c - 'a' + 10);
			} else if (c >= 'A' && c <= 'F') {
				digit = std::uint8_t(c - 'A' + 10);
			} else {
				return false;
			}
			publicKey[i / 2] = std::uint8_t(i % 2 == 0 ? digit << 4 : publicKey[i / 2] | digit);
		}
		return true;
	}
}

#endif
