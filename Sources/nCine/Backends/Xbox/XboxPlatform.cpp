#include "XboxPlatform.h"

#if defined(DEATH_TARGET_XBOX)

#include <cstring>

#include <hal/video.h>
#include <hal/xbox.h>
#include <nxdk/mount.h>
#include <nxdk/path.h>
#include <windows.h>

using namespace Death::Containers;
using namespace Death::Containers::Literals;

namespace nCine::Backends
{
	namespace
	{
		constexpr std::int32_t ScreenWidth = 640;
		constexpr std::int32_t ScreenHeight = 480;

		// The first one is allocated by nxdk when the mode is set
		std::uint8_t* _framebuffers[2] = {};
		std::int32_t _backBuffer = 1;
		DWORD _lastFlipTime = 0;

		DEATH_ALWAYS_INLINE std::uint32_t RgbaToXrgb(std::uint32_t color)
		{
			return (color & 0xFF00FF00) | ((color & 0x000000FF) << 16) | ((color & 0x00FF0000) >> 16);
		}
	}

	void XboxPlatform::Initialize()
	{
		// Every console and every cable can do 480i/480p
		XVideoSetMode(ScreenWidth, ScreenHeight, 32, REFRESH_DEFAULT);

#if defined(WITH_RHI_SOFTWARE)
		constexpr std::size_t FramebufferSize = ScreenWidth * ScreenHeight * 4;
		_framebuffers[0] = XVideoGetFB();
		_framebuffers[1] = static_cast<std::uint8_t*>(MmAllocateContiguousMemoryEx(FramebufferSize, 0, 0x7FFFFFFF, 0x1000,
			PAGE_READWRITE | PAGE_WRITECOMBINE));
		if (_framebuffers[1] == nullptr) {
			// The frames will be drawn to the visible one
			_framebuffers[1] = _framebuffers[0];
		}
#endif
	}

	void XboxPlatform::PresentFrame(const std::uint8_t* pixels, std::int32_t width, std::int32_t height, std::int32_t strideBytes)
	{
		// The buffer to draw to is still visible until the first vertical blank after the last flip
		constexpr DWORD LongestRefreshMs = 20;
		if (GetTickCount() - _lastFlipTime <= LongestRefreshMs) {
			XVideoWaitForVBlank();
		}

		// The memory is write-combined, so it has to be written in order and never read
		std::uint32_t* dst = reinterpret_cast<std::uint32_t*>(_framebuffers[_backBuffer]);
		if (width * 2 == ScreenWidth && height * 2 == ScreenHeight) {
			for (std::int32_t y = 0; y < ScreenHeight; y++) {
				const std::uint32_t* src = reinterpret_cast<const std::uint32_t*>(pixels + (y >> 1) * strideBytes);
				for (std::int32_t x = 0; x < width; x++) {
					const std::uint32_t color = RgbaToXrgb(src[x]);
					*dst++ = color;
					*dst++ = color;
				}
			}
		} else {
			const std::uint32_t stepX = (std::uint32_t(width) << 16) / ScreenWidth;
			const std::uint32_t stepY = (std::uint32_t(height) << 16) / ScreenHeight;
			for (std::int32_t y = 0; y < ScreenHeight; y++) {
				const std::uint32_t* src = reinterpret_cast<const std::uint32_t*>(pixels + std::int32_t((y * stepY) >> 16) * strideBytes);
				for (std::uint32_t x = 0, srcX = 0; x < ScreenWidth; x++, srcX += stepX) {
					*dst++ = RgbaToXrgb(src[srcX >> 16]);
				}
			}
		}
		XVideoFlushFB();

		// `XVideoSetFB()` takes a physical address, but it also gives it to functions of nxdk that draw failed assertions
		// on the screen, which would crash then
		*reinterpret_cast<volatile std::uint32_t*>(0xFD600800) = std::uint32_t(MmGetPhysicalAddress(_framebuffers[_backBuffer]));
		_lastFlipTime = GetTickCount();
		_backBuffer ^= 1;
	}

	void XboxPlatform::Shutdown()
	{
		XLaunchXBE(nullptr);
	}

	void XboxPlatform::PrintDebugString(const char* string)
	{
		DbgPrint("%s", string);
	}

	bool XboxPlatform::IsRunningFromDisc()
	{
		static const bool isDisc = []() {
			constexpr char Prefix[] = "\\Device\\CdRom0\\";
			char path[MAX_PATH] = {};
			nxGetCurrentXbeNtPath(path);
			return (::_strnicmp(path, Prefix, sizeof(Prefix) - 1) == 0);
		}();
		return isDisc;
	}

	StringView XboxPlatform::GetWritableDirectory()
	{
		if (!IsRunningFromDisc()) {
			return "D:/"_s;
		}

		static const bool isMounted = (nxIsDriveMounted('E') || nxMountDrive('E', "\\Device\\Harddisk0\\Partition1\\"));
		return (isMounted ? "E:/Jazz2/"_s : ""_s);
	}
}

#endif
