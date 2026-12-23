#pragma once

#include <cstdint>

#include <Containers/ArrayView.h>

using namespace Death;

namespace nCine
{
	/**
		@brief Random data for keys and other secrets

		Unlike @ref RandomGenerator, the data can't be predicted, they come from the cryptographic source of the system.
		Where no such source is known (see @ref IsSystemProvided()), they're derived from the jitter of timers, which is
		much weaker, and it's logged once.
	*/
	class SecureRandom
	{
	public:
		SecureRandom() = delete;

		/** @brief Fills the buffer with random data, returns `false` and clears it if the source failed */
		static bool Fill(Containers::ArrayView<std::uint8_t> data);
		/** @brief Returns `true` if random data come from the system */
		static bool IsSystemProvided();
	};
}
