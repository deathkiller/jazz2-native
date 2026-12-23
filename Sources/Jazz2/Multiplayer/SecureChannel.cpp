#include "SecureChannel.h"

#if defined(WITH_MULTIPLAYER)

#include "../../nCine/Base/SecureRandom.h"

#include <cstring>

#include <monocypher/monocypher.h>

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr std::size_t CounterSize = 8;
		constexpr std::size_t MacSize = 16;
		constexpr std::size_t NonceSize = 24;

		void WriteUint64LE(std::uint8_t* dest, std::uint64_t value)
		{
			for (std::int32_t i = 0; i < 8; i++) {
				dest[i] = std::uint8_t(value >> (i * 8));
			}
		}

		std::uint64_t ReadUint64LE(const std::uint8_t* src)
		{
			std::uint64_t value = 0;
			for (std::int32_t i = 0; i < 8; i++) {
				value |= std::uint64_t(src[i]) << (i * 8);
			}
			return value;
		}

		// The length goes first, so bytes can't be moved from one part to the other
		void UpdateWithLength(crypto_blake2b_ctx& ctx, ArrayView<const std::uint8_t> data)
		{
			std::uint8_t length[8];
			WriteUint64LE(length, data.size());
			crypto_blake2b_update(&ctx, length, sizeof(length));
			crypto_blake2b_update(&ctx, data.data(), data.size());
		}
	}

	SecureChannel::SecureChannel(SecureChannelRole role)
		: _role(role), _hasOneTimeKey(false), _isReady(false), _oneTimeKey{}, _sendKey{}, _receiveKey{}, _transcript{},
			_sentCount(0), _receivedCount(0)
	{
	}

	SecureChannel::~SecureChannel()
	{
		crypto_wipe(_oneTimeKey, sizeof(_oneTimeKey));
		crypto_wipe(_sendKey, sizeof(_sendKey));
		crypto_wipe(_receiveKey, sizeof(_receiveKey));
	}

	bool SecureChannel::Begin(StaticArray<KeySize, std::uint8_t>& publicKey)
	{
		if (_isReady || !nCine::SecureRandom::Fill(_oneTimeKey)) {
			return false;
		}

		crypto_x25519_public_key(publicKey.data(), _oneTimeKey);
		_hasOneTimeKey = true;
		return true;
	}

	bool SecureChannel::Complete(const StaticArray<KeySize, std::uint8_t>& remotePublicKey, ArrayView<const std::uint8_t> clientHello,
		ArrayView<const std::uint8_t> serverHello)
	{
		if (_isReady || !_hasOneTimeKey) {
			return false;
		}

		static constexpr char TranscriptLabel[] = "Jazz2 Resurrection secure channel 1";

		std::uint8_t sharedSecret[32];
		crypto_x25519(sharedSecret, _oneTimeKey, remotePublicKey.data());
		crypto_wipe(_oneTimeKey, sizeof(_oneTimeKey));
		_hasOneTimeKey = false;

		// Some public keys give the same secret for every key of the other side
		static constexpr std::uint8_t Zero[32] = {};
		if DEATH_UNLIKELY(crypto_verify32(sharedSecret, Zero) == 0) {
			return false;
		}

		crypto_blake2b_ctx ctx;
		crypto_blake2b_init(&ctx, sizeof(_transcript));
		crypto_blake2b_update(&ctx, reinterpret_cast<const std::uint8_t*>(TranscriptLabel), sizeof(TranscriptLabel) - 1);
		UpdateWithLength(ctx, clientHello);
		UpdateWithLength(ctx, serverHello);
		crypto_blake2b_final(&ctx, _transcript);

		std::uint8_t keys[64];
		crypto_blake2b_keyed(keys, sizeof(keys), sharedSecret, sizeof(sharedSecret), _transcript, sizeof(_transcript));
		bool isClient = (_role == SecureChannelRole::Client);
		std::memcpy(isClient ? _sendKey : _receiveKey, &keys[0], 32);
		std::memcpy(isClient ? _receiveKey : _sendKey, &keys[32], 32);
		crypto_wipe(sharedSecret, sizeof(sharedSecret));
		crypto_wipe(keys, sizeof(keys));

		_isReady = true;
		return true;
	}

	ArrayView<const std::uint8_t> SecureChannel::GetTranscript() const
	{
		return arrayView(_transcript);
	}

	bool SecureChannel::Seal(std::uint8_t packetType, ArrayView<const std::uint8_t> data, Array<std::uint8_t>& sealed)
	{
		if DEATH_UNLIKELY(!_isReady) {
			return false;
		}

		// Counted from 1, so the first packet is newer than none
		_sentCount++;

		std::uint8_t nonce[NonceSize] = {};
		WriteUint64LE(nonce, _sentCount);

		sealed = Array<std::uint8_t>{NoInit, Overhead + data.size()};
		std::memcpy(&sealed[0], nonce, CounterSize);

		crypto_aead_ctx ctx;
		std::uint8_t* mac = &sealed[CounterSize];
		std::uint8_t* content = &sealed[CounterSize + MacSize];
		// The type is encrypted together with the data, so it's put in front of them first
		content[0] = packetType;
		if (!data.empty()) {
			std::memcpy(&content[1], data.data(), data.size());
		}
		crypto_aead_init_x(&ctx, _sendKey, nonce);
		crypto_aead_write(&ctx, content, mac, nullptr, 0, content, 1 + data.size());
		crypto_wipe(&ctx, sizeof(ctx));
		return true;
	}

	bool SecureChannel::Open(ArrayView<const std::uint8_t> sealed, std::uint8_t& packetType, Array<std::uint8_t>& data)
	{
		if DEATH_UNLIKELY(!_isReady || sealed.size() < Overhead) {
			return false;
		}

		std::uint64_t counter = ReadUint64LE(sealed.data());
		if DEATH_UNLIKELY(counter <= _receivedCount) {
			return false;
		}

		std::uint8_t nonce[NonceSize] = {};
		WriteUint64LE(nonce, counter);

		std::size_t contentSize = sealed.size() - CounterSize - MacSize;
		Array<std::uint8_t> content{NoInit, contentSize};
		if DEATH_UNLIKELY(crypto_aead_unlock(content.data(), sealed.data() + CounterSize, _receiveKey, nonce, nullptr, 0,
				sealed.data() + CounterSize + MacSize, contentSize) != 0) {
			return false;
		}

		// Only a genuine packet moves the counter
		_receivedCount = counter;
		packetType = content[0];
		data = Array<std::uint8_t>{NoInit, contentSize - 1};
		if (contentSize > 1) {
			std::memcpy(data.data(), &content[1], contentSize - 1);
		}
		return true;
	}
}

#endif
