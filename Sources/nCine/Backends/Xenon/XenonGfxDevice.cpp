#if defined(WITH_XENON)

#include "XenonGfxDevice.h"
#include "XenonGl.h"
#include "XenonTiling.h"
#include "../../Base/TimeStamp.h"
#include "../../Graphics/RHI/Rhi.h"
#include "../../../Main.h"

#include <algorithm>

extern "C"
{
#include <console/console.h>
#include <ppc/cache.h>
}

namespace nCine::Backends
{
	namespace
	{
		// Set by the display driver of libxenon, its header doesn't have it (see "console.c" there)
		struct DisplayInfo
		{
			std::uint32_t Unknown1[4];
			std::uint32_t Base;
			std::uint32_t Unknown2[8];
			std::uint32_t Width;
			std::uint32_t Height;
		};

		const volatile DisplayInfo* GetDisplayInfo()
		{
			return reinterpret_cast<const volatile DisplayInfo*>(0xec806100U);
		}

#if defined(WITH_RHI_SOFTWARE)
		constexpr std::int32_t TileSize = 32;
		constexpr std::int32_t RenderWidth = 640;

		bool IsVerticalBlank()
		{
			// The same status as `Xe_IsVBlank()` reads
			return (*reinterpret_cast<const volatile std::uint32_t*>(0xec806534U) & 0x1000) != 0;
		}

		// Bytes of the renderer are `R, G, B, A` and of the framebuffer `B, G, R, X`, both read as big-endian
		DEATH_ALWAYS_INLINE std::uint32_t RgbaToBgrx(std::uint32_t color)
		{
			return ((color & 0x0000FF00) << 16) | (color & 0x00FF0000) | ((color >> 16) & 0x0000FF00);
		}
#endif
	}

	XenonGfxDevice::XenonGfxDevice(const WindowMode& windowMode, const ContextInfo& contextInfo, const DisplayMode& displayMode)
		: IGfxDevice(windowMode, contextInfo, displayMode)
	{
		const volatile DisplayInfo* displayInfo = GetDisplayInfo();
		const std::int32_t displayWidth = std::int32_t(displayInfo->Width), displayHeight = std::int32_t(displayInfo->Height);
#if defined(WITH_RHI_SOFTWARE)
		_framebuffer = reinterpret_cast<std::uint32_t*>(std::uintptr_t(displayInfo->Base | 0x80000000U));
		_displayWidth = displayWidth;
		_displayHeight = displayHeight;
		_alignedWidth = (_displayWidth + TileSize - 1) & ~(TileSize - 1);
		_columnsSourceWidth = 0;
		// 640x360 on HDTVs, always a whole fraction of the display, so all pixels are of the same size
		const std::int32_t scale = std::max(_displayWidth / RenderWidth, 1);
#else
		XenonGlInitialize();
		constexpr std::int32_t scale = 1;
#endif
		_width = displayWidth / scale;
		_height = displayHeight / scale;
		_drawableWidth = _width;
		_drawableHeight = _height;
		_isFullscreen = true;

		_currentVideoMode.Width = std::uint32_t(_width);
		_currentVideoMode.Height = std::uint32_t(_height);
		_currentVideoMode.RefreshRate = 60.0f;
		_currentVideoMode.RedBits = 8;
		_currentVideoMode.GreenBits = 8;
		_currentVideoMode.BlueBits = 8;

		UpdateMonitors();
		InitDeviceViewport();
#if defined(WITH_RHI_LEGACYGL)
		RHI::Device::ResizeSwapchain(_width, _height);
		RHI::Device::InitializeGl();
#endif
		RHI::Device::ResizeScreenFramebuffer(_width, _height);

		LOGI("Video mode initialized: {}x{}, rendering in {}x{}", displayWidth, displayHeight, _width, _height);

		// The log would be drawn over the game
		console_close();
	}

#if defined(WITH_RHI_SOFTWARE)
	void XenonGfxDevice::UpdateColumns(std::int32_t sourceWidth)
	{
		_columnOffsets.resize_for_overwrite(std::size_t(_displayWidth));
		_columnSources.resize_for_overwrite(std::size_t(_displayWidth));
		for (std::int32_t x = 0; x < _displayWidth; x++) {
			_columnOffsets[x] = std::uint16_t(XenonTileColumnOffset(std::uint32_t(x)));
			_columnSources[x] = std::uint16_t((x * sourceWidth) / _displayWidth);
		}
		_columnsSourceWidth = sourceWidth;
	}
#endif

	void XenonGfxDevice::Update()
	{
#if defined(WITH_RHI_LEGACYGL)
		RHI::Device::PresentFrame();
		XenonGlSwapBuffers();
#else
		// Render any draws the tile renderer deferred this frame, and drop unconsumed lighting entries
		RHI::Device::FlushSoftwareRenderer();
		RHI::Device::EndFrame();

		const auto fb = RHI::Device::GetScreenFramebuffer();
		if (fb.pixels == nullptr || fb.width <= 0 || fb.height <= 0) {
			return;
		}
		if (_columnsSourceWidth != fb.width) {
			UpdateColumns(fb.width);
		}

		// The copy goes from the top and starts with the vertical blank, so it stays ahead of the scanout. The status
		// could never change if the display was turned off, so the wait is limited.
		const TimeStamp waitStart = TimeStamp::Now();
		while (!IsVerticalBlank() && waitStart.GetMillisecondsSince() < 20.0f) {
		}

		for (std::int32_t y = 0; y < _displayHeight; y++) {
			const std::int32_t sourceY = (y * fb.height) / _displayHeight;
			const std::uint32_t* src = reinterpret_cast<const std::uint32_t*>(reinterpret_cast<const std::uint8_t*>(fb.pixels) + sourceY * fb.strideBytes);
			std::uint32_t* dst = _framebuffer + XenonTileRowOffset(std::uint32_t(y), std::uint32_t(_alignedWidth));
			const std::uint32_t swizzle = XenonTileRowSwizzle(std::uint32_t(y));
			for (std::int32_t x = 0; x < _displayWidth; x++) {
				dst[_columnOffsets[x] ^ swizzle] = RgbaToBgrx(src[_columnSources[x]]);
			}

			// A row of tiles is one block of memory, and the display doesn't see the cache
			if ((y & (TileSize - 1)) == TileSize - 1 || y == _displayHeight - 1) {
				memdcbst(_framebuffer + (y / TileSize) * TileSize * _alignedWidth, TileSize * _alignedWidth * 4);
			}
		}
#endif
	}

	void XenonGfxDevice::SetSwapInterval(int interval)
	{
		// Always synchronized with the display
		static_cast<void>(interval);
	}

	void XenonGfxDevice::SetResolution(bool fullscreen, int width, int height)
	{
		static_cast<void>(fullscreen);
		static_cast<void>(width);
		static_cast<void>(height);
	}

	void XenonGfxDevice::SetWindowPosition(int x, int y)
	{
		static_cast<void>(x);
		static_cast<void>(y);
	}

	void XenonGfxDevice::SetWindowSize(int width, int height)
	{
		static_cast<void>(width);
		static_cast<void>(height);
	}

	void XenonGfxDevice::SetWindowTitle(StringView windowTitle)
	{
		static_cast<void>(windowTitle);
	}

	void XenonGfxDevice::SetWindowIcon(StringView windowIconFilename)
	{
		static_cast<void>(windowIconFilename);
	}

	const IGfxDevice::VideoMode& XenonGfxDevice::GetCurrentVideoMode(unsigned int monitorIndex) const
	{
		static_cast<void>(monitorIndex);
		return _currentVideoMode;
	}

	void XenonGfxDevice::SetResolutionInternal(int width, int height)
	{
		static_cast<void>(width);
		static_cast<void>(height);
	}

	void XenonGfxDevice::UpdateMonitors()
	{
		_numMonitors = 1;
		_monitors[0].Name = "Xenos";
		_monitors[0].Position = Vector2i(0, 0);
		_monitors[0].Scale = Vector2f(1.0f, 1.0f);
		_monitors[0].VideoModeCount = 1;
		_monitors[0].VideoModes[0] = _currentVideoMode;
	}
}

#endif
