#pragma once

#if defined(WITH_XENON)

#include "../../Graphics/IGfxDevice.h"
#include "../../Primitives/Vector2.h"

#include <Containers/SmallVector.h>

namespace nCine
{
	class MainApplication;
}

namespace nCine::Backends
{
	/**
		@brief The `IGfxDevice` implementation for the Xbox 360 (libxenon)

		The framebuffer is set up by @ref XenonPlatform::Initialize(), its size depends on the connected display, 1280x720
		in most cases. The hardware accelerated renderer uses its native resolution (see `XenonGl.h`). The software renderer
		draws in 640x360 and the frame is stretched while it's copied by the CPU, because the framebuffer is split into tiles
		of 32x32 pixels.
	*/
	class XenonGfxDevice : public IGfxDevice
	{
	public:
		XenonGfxDevice(const WindowMode& windowMode, const ContextInfo& contextInfo, const DisplayMode& displayMode);
		~XenonGfxDevice() override = default;

		XenonGfxDevice(const XenonGfxDevice&) = delete;
		XenonGfxDevice& operator=(const XenonGfxDevice&) = delete;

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
		void Update() override;

#if defined(WITH_RHI_SOFTWARE)
		void UpdateColumns(std::int32_t sourceWidth);

		std::uint32_t* _framebuffer;
		std::int32_t _displayWidth;
		std::int32_t _displayHeight;
		// Width of the framebuffer in memory, rounded up to whole tiles
		std::int32_t _alignedWidth;
		// Offset in a row of tiles and the source column of each screen column
		SmallVector<std::uint16_t, 0> _columnOffsets;
		SmallVector<std::uint16_t, 0> _columnSources;
		std::int32_t _columnsSourceWidth;
#endif

		friend class ::nCine::MainApplication;
	};
}

#endif
