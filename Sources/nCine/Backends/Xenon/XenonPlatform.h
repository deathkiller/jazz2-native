#pragma once

#include "../../../Main.h"

#if defined(DEATH_TARGET_XBOX360)

#include <Containers/StringView.h>

namespace nCine::Backends
{
	/**
		@brief Startup of the Xbox 360 hardware and the place where the game data are

		The game runs directly on the hardware through libxenon, so there is no system that would do anything of this.
	*/
	class XenonPlatform
	{
	public:
		XenonPlatform() = delete;

		/** @brief Starts the display, the processor at full speed, USB and disk drives */
		static void Initialize();

		/**
		 * @brief Returns the root of the first device with the game data, for example `uda:/Jazz2/`
		 *
		 * libxenon doesn't say where the executable was started from, so all devices are searched for a directory
		 * `Jazz2` that contains `Content`.
		 */
		static Death::Containers::StringView GetRootDirectory();
	};
}

#endif
