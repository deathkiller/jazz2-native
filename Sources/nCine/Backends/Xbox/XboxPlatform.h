#pragma once

#include "../../../Main.h"

#if defined(DEATH_TARGET_XBOX)

#include <Containers/StringView.h>

namespace nCine::Backends
{
	/**
		@brief Startup of the original Xbox and the place where the game can write

		The window, input and audio are provided by the SDL2 port of nxdk, this only does what SDL2 expects to be done
		before it's initialized, and shows the frames of the software renderer, because SDL2 would copy each of them
		four times and it can't synchronize them with the display.
	*/
	class XboxPlatform
	{
	public:
		XboxPlatform() = delete;

		/** @brief Sets the video mode, has to be called before SDL2 is initialized */
		static void Initialize();
		/** @brief Returns to the dashboard, the console would stay on the last frame otherwise */
		static void Shutdown();
		/**
		 * @brief Stretches the frame over the whole screen and shows it on the next vertical blank
		 *
		 * @param pixels		Rows of `R, G, B, A` bytes from the top
		 * @param width			Width of the frame in pixels
		 * @param height		Height of the frame in pixels
		 * @param strideBytes	Distance between two rows
		 */
		static void PresentFrame(const std::uint8_t* pixels, std::int32_t width, std::int32_t height, std::int32_t strideBytes);
		/** @brief Writes the string to the kernel debugger */
		static void PrintDebugString(const char* string);

		/** @brief Returns `true` if the game was started from a disc and not from the hard disk */
		static bool IsRunningFromDisc();
		/**
		 * @brief Returns the directory the game can write to
		 *
		 * It's the directory of the executable (`D:/`) if it was started from the hard disk, otherwise a directory on
		 * the data partition (`E:/`), which every console has.
		 */
		static Death::Containers::StringView GetWritableDirectory();
	};
}

#endif
