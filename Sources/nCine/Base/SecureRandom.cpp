#include "SecureRandom.h"
#include "../../Main.h"

#include <algorithm>
#include <cstring>

#if defined(DEATH_TARGET_WINDOWS)
#	include <CommonWindows.h>
#	include <bcrypt.h>
#	if defined(DEATH_TARGET_MSVC)
#		pragma comment(lib, "bcrypt.lib")
#	endif
#elif defined(DEATH_TARGET_APPLE)
#	include <stdlib.h>
#elif defined(DEATH_TARGET_EMSCRIPTEN)
#	include <unistd.h>
#elif defined(DEATH_TARGET_SWITCH)
// Only <switch.h> declares it as a C function
extern "C" {
#	include <switch/kernel/random.h>
}
#elif defined(DEATH_TARGET_3DS)
// Not self-contained, and only <3ds.h> declares it as C functions
extern "C" {
#	include <3ds/types.h>
#	include <3ds/result.h>
#	include <3ds/services/ps.h>
}
#elif defined(DEATH_TARGET_VITA)
#	include <psp2/kernel/rng.h>
#elif defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_UNIX)
#	include <errno.h>
#	include <fcntl.h>
#	include <unistd.h>
#else
#	define NCINE_COLLECT_ENTROPY
#	include "Clock.h"
#	include "Random.h"
#	include <chrono>
#	include <Cryptography/Sha256.h>
#endif

namespace nCine
{
#if defined(NCINE_COLLECT_ENTROPY)
	namespace
	{
		constexpr std::uint32_t InitialSamples = 16384;
		constexpr std::uint32_t RefreshSamples = 512;

		// Hashes the state together with the time each step of a varying work took
		void MixTimers(std::uint8_t (&state)[Cryptography::Sha256::DigestLength], std::uint32_t samples)
		{
			Cryptography::Sha256 hash;
			hash.Update(state, sizeof(state));

			const auto wallTime = std::chrono::system_clock::now().time_since_epoch().count();
			hash.Update(&wallTime, sizeof(wallTime));
			const void* address = &hash;
			hash.Update(&address, sizeof(address));

			volatile std::uint32_t sink = Random().Next();
			for (std::uint32_t i = 0; i < samples; i++) {
				const std::uint64_t now = nCine::clock().Now();
				hash.Update(&now, sizeof(now));
				for (std::uint32_t j = 0, n = (sink ^ std::uint32_t(now)) & 0x3F; j < n; j++) {
					sink = sink * 1664525u + 1013904223u;
				}
			}
			const std::uint32_t last = sink;
			hash.Update(&last, sizeof(last));
			hash.Finish(state);
		}
	}
#endif

	bool SecureRandom::Fill(Containers::ArrayView<std::uint8_t> data)
	{
		if (data.empty()) {
			return true;
		}

		bool success = false;
#if defined(DEATH_TARGET_WINDOWS)
		success = (::BCryptGenRandom(nullptr, data.data(), ULONG(data.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0);
#elif defined(DEATH_TARGET_APPLE)
		::arc4random_buf(data.data(), data.size());
		success = true;
#elif defined(DEATH_TARGET_EMSCRIPTEN)
		// At most 256 bytes can be requested at once
		success = true;
		for (std::size_t i = 0; i < data.size() && success; i += 256) {
			success = (::getentropy(data.data() + i, std::min<std::size_t>(data.size() - i, 256)) == 0);
		}
#elif defined(DEATH_TARGET_SWITCH)
		::randomGet(data.data(), data.size());
		success = true;
#elif defined(DEATH_TARGET_3DS)
		if (R_SUCCEEDED(::psInit())) {
			success = R_SUCCEEDED(::PS_GenerateRandomBytes(data.data(), data.size()));
			::psExit();
		}
#elif defined(DEATH_TARGET_VITA)
		// At most 64 bytes can be requested at once
		success = true;
		for (std::size_t i = 0; i < data.size() && success; i += 64) {
			success = (::sceKernelGetRandomNumber(data.data() + i, SceSize(std::min<std::size_t>(data.size() - i, 64))) >= 0);
		}
#elif defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_UNIX)
		std::int32_t fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
		if (fd >= 0) {
			std::size_t filled = 0;
			while (filled < data.size()) {
				ssize_t bytesRead = ::read(fd, data.data() + filled, data.size() - filled);
				if (bytesRead > 0) {
					filled += std::size_t(bytesRead);
				} else if (bytesRead == 0 || errno != EINTR) {
					break;
				}
			}
			::close(fd);
			success = (filled == data.size());
		}
#else
		static std::uint8_t state[Cryptography::Sha256::DigestLength];
		static bool initialized = false;
		if (!initialized) {
			initialized = true;
			LOGW("This system has no known source of random data for keys, timers are used instead");
			MixTimers(state, InitialSamples);
		}

		std::uint32_t counter = 0;
		for (std::size_t i = 0; i < data.size(); counter++) {
			std::uint8_t block[Cryptography::Sha256::DigestLength];
			Cryptography::Sha256 hash;
			hash.Update("block", 5);
			hash.Update(state, sizeof(state));
			hash.Update(&counter, sizeof(counter));
			hash.Finish(block);
			std::size_t length = std::min<std::size_t>(data.size() - i, sizeof(block));
			std::memcpy(data.data() + i, block, length);
			i += length;
		}
		// The previous state can't be restored from the new one, so neither can be the data already given out
		MixTimers(state, RefreshSamples);
		success = true;
#endif

		if DEATH_UNLIKELY(!success) {
			LOGE("Failed to get random data from the system");
			std::memset(data.data(), 0, data.size());
		}
		return success;
	}

	bool SecureRandom::IsSystemProvided()
	{
#if defined(NCINE_COLLECT_ENTROPY)
		return false;
#else
		return true;
#endif
	}
}
