#pragma once

#if defined(WITH_DOS)

#include "../../Graphics/IGfxDevice.h"
#include "../../Primitives/Vector2.h"

#include <memory>

namespace nCine
{
	class MainApplication;
}

namespace nCine::Backends
{
	/**
		@brief The `IGfxDevice` implementation for MS-DOS (VESA BIOS extensions, or plain VGA)

		Sets a 15/16-bit (or 32-bit) VESA mode picked by the performance preset, or the one of the size asked
		for, and copies the Software RHI's screen buffer into it every frame, through the linear framebuffer
		where the card has one and through the banked window otherwise. Where video memory holds more than
		one page, each frame goes to a hidden page that is then shown, so nothing waits for the vertical
		retrace. A logical buffer smaller than the screen is centered. The sizes of @ref ScreenModeSizes the
		card has are the video modes of the monitor, @ref SetResolution() switches to one while running.

		Without a usable VESA mode (a plain VGA card, or the DOS box of Windows, whose BIOS reports no video
		memory) it falls back to the 320x200 256-color mode 13h of VGA, with a fixed 6x7x6 color cube and
		ordered dithering.
	*/
	class DosGfxDevice : public IGfxDevice
	{
	public:
		/** @brief Number of entries of @ref ScreenModeSizes */
		static constexpr std::int32_t ScreenModeSizeCount = 6;
		/** @brief Screen sizes offered to choose from, as width and height, where the card has a mode of them */
		static const std::int32_t ScreenModeSizes[ScreenModeSizeCount][2];

		DosGfxDevice(const WindowMode& windowMode, const ContextInfo& contextInfo, const DisplayMode& displayMode);
		~DosGfxDevice() override;

		DosGfxDevice(const DosGfxDevice&) = delete;
		DosGfxDevice& operator=(const DosGfxDevice&) = delete;

		void SetSwapInterval(int interval) override;
		void SetResolution(bool fullscreen, int width = 0, int height = 0) override;
		void SetWindowPosition(int x, int y) override;
		void SetWindowSize(int width, int height) override;
		void SetWindowTitle(StringView windowTitle) override;
		void SetWindowIcon(StringView windowIconFilename) override;

		const VideoMode& GetCurrentVideoMode(unsigned int monitorIndex) const override;

	protected:
		void SetResolutionInternal(int width, int height) override;

		void UpdateMonitors() override;

	private:
		enum class PixelLayout
		{
			Rgb565,
			Rgb555,
			Xrgb8888,
			// VGA mode 13h, indices of the color cube set by SetVgaMode()
			Indexed8
		};

		// A graphics mode the BIOS listed that the device can draw into
		struct ModeInfo
		{
			std::uint16_t Mode;
			std::int32_t Width, Height, BytesPerRow;
			PixelLayout Layout;
			bool HasFramebuffer, HasWindow;
			std::uint32_t FramebufferBase, WindowAddress, WindowSize, WindowGranularity;
		};

		void Update() override;

		bool EnumerateModes();
		const ModeInfo* PickMode(std::int32_t requestedWidth, std::int32_t requestedHeight) const;
		bool SetMode(const ModeInfo& mode);
		bool SetVgaMode();
		void ReleaseMode();
		void UpdateCurrentVideoMode();
		void PresentFramebuffer();
		void WriteScreen(std::uint32_t offset, const void* data, std::uint32_t size);

		std::unique_ptr<ModeInfo[]> _modes;
		std::int32_t _modeCount;
		std::uint16_t _vbeVersion;
		std::uint32_t _videoMemory;

		PixelLayout _pixelLayout;
		std::int32_t _bytesPerPixel;
		std::int32_t _bytesPerRow;
		std::int32_t _swapInterval;
		// Linear framebuffer
		std::int32_t _framebufferSelector;
		std::uint32_t _framebufferAddress;
		std::uint32_t _framebufferSize;
		// Banked window
		std::uint32_t _windowAddress;
		std::uint32_t _windowSize;
		std::uint32_t _windowGranularity;
		std::int32_t _currentBank;
		// Pages of video memory the frames rotate through, 1 without page flipping
		std::int32_t _pageCount;
		std::int32_t _drawPage;
		std::int32_t _presentedWidth;
		std::int32_t _presentedHeight;
		// Standard output of the console, put aside while the video mode is set
		std::int32_t _consoleOutput;
		std::unique_ptr<std::uint8_t[]> _rowBuffer;
		// The conversion of the RGBA8 screen buffer into a 15/16-bit mode, see BuildHiColorTable(), and the layout it is for
		std::unique_ptr<std::uint16_t[]> _hiColorTable;
		PixelLayout _hiColorLayout;
		// The dithered conversion of a channel into a part of the VGA color index, see BuildVgaDitherTable()
		std::unique_ptr<std::uint8_t[]> _vgaDitherTable;

		friend class ::nCine::MainApplication;
	};
}

#endif
