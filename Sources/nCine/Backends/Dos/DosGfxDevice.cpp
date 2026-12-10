#if defined(WITH_DOS)

#include "DosGfxDevice.h"
#include "DosPlatform.h"
#include "../../Application.h"
#include "../../Graphics/RHI/Rhi.h"
#include "../../../Main.h"

#include <algorithm>
#include <cstring>

#include <dpmi.h>
#include <fcntl.h>
#include <go32.h>
#include <pc.h>
#include <unistd.h>
#include <sys/movedata.h>

namespace nCine::Backends
{
	namespace
	{
		constexpr std::int32_t MaxModes = 256;

		bool _modeSet = false;

		std::uint16_t Read16(const std::uint8_t* data)
		{
			return std::uint16_t(data[0] | (data[1] << 8));
		}

		std::uint32_t Read32(const std::uint8_t* data)
		{
			return std::uint32_t(data[0]) | (std::uint32_t(data[1]) << 8) | (std::uint32_t(data[2]) << 16) | (std::uint32_t(data[3]) << 24);
		}

		// VGA mode 13h: 320x200, a byte per pixel at A000:0000, colors of a 6x7x6 cube (green has the most levels, the eye
		// tells its steps apart best), index = red * 42 + green * 6 + blue
		constexpr std::int32_t VgaWidth = 320;
		constexpr std::int32_t VgaHeight = 200;
		constexpr std::uint32_t VgaMemory = 0xA0000;
		constexpr std::int32_t VgaRedLevels = 6, VgaGreenLevels = 7, VgaBlueLevels = 6;
		// One table per cell of the 4x4 dither matrix, each with the red, green and blue part of the index
		constexpr std::size_t VgaDitherTableStride = 256 * 3;
		constexpr std::size_t VgaDitherTableSize = VgaDitherTableStride * 16;

		void BuildVgaDitherTable(std::uint8_t* table)
		{
			// The 4x4 Bayer matrix, the thresholds are its cells in the middle of their 1/16 steps
			constexpr std::uint8_t BayerMatrix[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
			const auto quantize = [](std::int32_t value, std::int32_t levels, std::int32_t threshold) {
				// floor(value * (levels - 1) / 255 + threshold / 32)
				const std::int32_t level = (value * (levels - 1) * 32 + threshold * 255) / (255 * 32);
				return std::min<std::int32_t>(level, levels - 1);
			};
			for (std::int32_t cell = 0; cell < 16; cell++) {
				const std::int32_t threshold = BayerMatrix[cell] * 2 + 1;
				std::uint8_t* cellTable = table + std::size_t(cell) * VgaDitherTableStride;
				for (std::int32_t value = 0; value < 256; value++) {
					cellTable[value] = std::uint8_t(quantize(value, VgaRedLevels, threshold) * VgaGreenLevels * VgaBlueLevels);
					cellTable[256 + value] = std::uint8_t(quantize(value, VgaGreenLevels, threshold) * VgaBlueLevels);
					cellTable[512 + value] = std::uint8_t(quantize(value, VgaBlueLevels, threshold));
				}
			}
		}

#if !defined(RHI_USE_FB16)
		// The row conversions of the RGBA8 screen buffer, kept out of PresentFramebuffer() so that the few
		// registers of the CPU hold the pixels instead of the state of the caller

		// A 15/16-bit pixel from two lookups, one per half of the RGBA8 pixel: red and green, then blue and alpha (the
		// alpha only indexes, all its entries are the same). Half the instructions of shifting and masking each channel.
		constexpr std::size_t HiColorTableSize = 65536 * 2;

		void BuildHiColorTable(std::uint16_t* table, bool is565)
		{
			for (std::uint32_t i = 0; i < 65536; i++) {
				const std::uint32_t r = i & 0xFF, g = i >> 8;
				table[i] = std::uint16_t(is565 ? (((r & 0xF8) << 8) | ((g & 0xFC) << 3)) : (((r & 0xF8) << 7) | ((g & 0xF8) << 2)));
				table[65536 + i] = std::uint16_t(r >> 3);
			}
		}

		DEATH_NEVER_INLINE void ConvertRowHiColor(std::uint32_t* dst, const std::uint32_t* src, std::int32_t count, const std::uint16_t* table)
		{
			// Two pixels per 32-bit store. Written out, because the compiler kept the table pointers and the first pixel
			// on the stack and back, half as many instructions again in the loop the whole screen goes through.
			const std::int32_t pairs = count >> 1;
			if (pairs > 0) {
				const std::uint32_t* end = src + std::size_t(pairs) * 2;
				__asm__ __volatile__(
					"1:\n\t"
					"movl (%%esi), %%eax\n\t"
					"movzwl %%ax, %%ebx\n\t"
					"shrl $16, %%eax\n\t"
					"movzwl (%%edx,%%ebx,2), %%ebx\n\t"
					"movzwl 0x20000(%%edx,%%eax,2), %%eax\n\t"		// table + 65536, the blue and alpha half
					"orl %%eax, %%ebx\n\t"
					"movl 4(%%esi), %%eax\n\t"
					"movzwl %%ax, %%ecx\n\t"
					"shrl $16, %%eax\n\t"
					"movzwl (%%edx,%%ecx,2), %%ecx\n\t"
					"movzwl 0x20000(%%edx,%%eax,2), %%eax\n\t"
					"orl %%eax, %%ecx\n\t"
					"shll $16, %%ecx\n\t"
					"orl %%ecx, %%ebx\n\t"
					"movl %%ebx, (%%edi)\n\t"
					"addl $8, %%esi\n\t"
					"addl $4, %%edi\n\t"
					"cmpl %[end], %%esi\n\t"
					"jb 1b"
					: "+S"(src), "+D"(dst)
					: "d"(table), [end] "m"(end)
					: "eax", "ebx", "ecx", "memory", "cc");
			}
			if (count & 1) {
				const std::uint32_t p = src[0];
				*reinterpret_cast<std::uint16_t*>(dst) = std::uint16_t(table[p & 0xFFFF] | table[65536 + (p >> 16)]);
			}
		}

		DEATH_NEVER_INLINE void ConvertRowXrgb8888(std::uint32_t* DEATH_RESTRICT dst, const std::uint32_t* DEATH_RESTRICT src, std::int32_t count)
		{
			// The bytes R, G, B, A in memory become B, G, R, X
			for (; count > 0; count--, src++, dst++) {
				*dst = __builtin_bswap32(*src) >> 8;
			}
		}

		DEATH_NEVER_INLINE void ConvertRowIndexed8(std::uint8_t* DEATH_RESTRICT dst, const std::uint32_t* DEATH_RESTRICT src, std::int32_t count, const std::uint8_t* rowTables)
		{
			// Four pixels per step, one for each column of the dither matrix, so the tables stay at fixed offsets
			const std::uint8_t* t0 = rowTables;
			const std::uint8_t* t1 = rowTables + VgaDitherTableStride;
			const std::uint8_t* t2 = rowTables + VgaDitherTableStride * 2;
			const std::uint8_t* t3 = rowTables + VgaDitherTableStride * 3;
			std::int32_t x = 0;
			for (; x + 4 <= count; x += 4) {
				std::uint32_t p = src[x];
				dst[x] = std::uint8_t(t0[p & 0xFF] + t0[256 + ((p >> 8) & 0xFF)] + t0[512 + ((p >> 16) & 0xFF)]);
				p = src[x + 1];
				dst[x + 1] = std::uint8_t(t1[p & 0xFF] + t1[256 + ((p >> 8) & 0xFF)] + t1[512 + ((p >> 16) & 0xFF)]);
				p = src[x + 2];
				dst[x + 2] = std::uint8_t(t2[p & 0xFF] + t2[256 + ((p >> 8) & 0xFF)] + t2[512 + ((p >> 16) & 0xFF)]);
				p = src[x + 3];
				dst[x + 3] = std::uint8_t(t3[p & 0xFF] + t3[256 + ((p >> 8) & 0xFF)] + t3[512 + ((p >> 16) & 0xFF)]);
			}
			for (; x < count; x++) {
				const std::uint8_t* t = rowTables + std::size_t(x & 3) * VgaDitherTableStride;
				const std::uint32_t p = src[x];
				dst[x] = std::uint8_t(t[p & 0xFF] + t[256 + ((p >> 8) & 0xFF)] + t[512 + ((p >> 16) & 0xFF)]);
			}
		}
#endif

		void RestoreTextMode()
		{
			if (_modeSet) {
				_modeSet = false;
				__dpmi_regs regs = {};
				regs.x.ax = 0x0003;
				__dpmi_int(0x10, &regs);
			}
		}
	}

	// The same sizes as Jazz2::ScreenResolutionPreset, which the options store
	const std::int32_t DosGfxDevice::ScreenModeSizes[ScreenModeSizeCount][2] = {
		{ 320, 200 }, { 320, 240 }, { 400, 300 }, { 512, 384 }, { 640, 400 }, { 640, 480 }
	};

	DosGfxDevice::DosGfxDevice(const WindowMode& windowMode, const ContextInfo& contextInfo, const DisplayMode& displayMode)
		: IGfxDevice(windowMode, contextInfo, displayMode), _modeCount(0), _vbeVersion(0), _videoMemory(0),
			_pixelLayout(PixelLayout::Rgb565), _bytesPerPixel(2), _bytesPerRow(0), _swapInterval(displayMode.HasVSync() ? 1 : 0),
			_framebufferSelector(-1), _framebufferAddress(0), _framebufferSize(0), _windowAddress(0), _windowSize(0),
			_windowGranularity(0), _currentBank(-1), _pageCount(1), _drawPage(0), _presentedWidth(0), _presentedHeight(0),
			_consoleOutput(-1), _hiColorLayout(PixelLayout::Xrgb8888)
	{
		const ModeInfo* mode = (EnumerateModes() ? PickMode(windowMode.Width, windowMode.Height) : nullptr);
		if (mode == nullptr || !SetMode(*mode)) {
			// The 256 colors of plain VGA then, the sizes of VESA aren't offered anymore
			if (_modeCount > 0) {
				LOGW("VESA mode cannot be set, falling back to VGA");
				_modeCount = 0;
			}
			FATAL_ASSERT_MSG(SetVgaMode(), "Cannot set a video mode (a VGA or VESA graphics card is required)");
		}

		// The BIOS would draw anything written to the console over the picture
		if (::isatty(STDOUT_FILENO)) {
			const std::int32_t nullDevice = ::open("NUL", O_WRONLY);
			if (nullDevice >= 0) {
				_consoleOutput = ::dup(STDOUT_FILENO);
				::dup2(nullDevice, STDOUT_FILENO);
				::close(nullDevice);
			}
		}

		_isFullscreen = true;
		UpdateCurrentVideoMode();
		UpdateMonitors();
		InitDeviceViewport();
	}

	DosGfxDevice::~DosGfxDevice()
	{
		RestoreTextMode();
		if (_consoleOutput >= 0) {
			::dup2(_consoleOutput, STDOUT_FILENO);
			::close(_consoleOutput);
		}
		ReleaseMode();
	}

	bool DosGfxDevice::EnumerateModes()
	{
		std::uint8_t block[512] = {};
		__dpmi_regs regs = {};

		// "VBE2" asks the BIOS for the VBE 2.0 fields
		dosmemput("VBE2", 4, __tb);
		regs.x.ax = 0x4F00;
		regs.x.es = __tb >> 4;
		regs.x.di = __tb & 0x0F;
		__dpmi_int(0x10, &regs);
		dosmemget(__tb, sizeof(block), block);
		if (regs.x.ax != 0x004F || std::memcmp(block, "VESA", 4) != 0) {
			LOGE("VESA BIOS extensions not found");
			return false;
		}

		_vbeVersion = Read16(block + 0x04);
		_videoMemory = std::uint32_t(Read16(block + 0x12)) * 65536u;
		char oemName[64] = {};
		dosmemget(Read16(block + 0x08) * 16 + Read16(block + 0x06), sizeof(oemName) - 1, oemName);
		LOGI("VESA BIOS {}.{} ({}), {} KB of video memory", _vbeVersion >> 8, _vbeVersion & 0xFF, oemName, _videoMemory / 1024);
		if (_videoMemory == 0) {
			// The DOS box of Windows runs the BIOS of the card against video hardware it only emulates, the modes it
			// lists can't be shown
			LOGW("VESA BIOS reports no video memory, its modes are not used");
			return false;
		}

		// The list can be inside the transfer buffer, which the next call overwrites
		std::uint16_t modes[MaxModes];
		std::int32_t listed = 0;
		const std::uint32_t modeListAddress = Read16(block + 0x10) * 16 + Read16(block + 0x0E);
		for (; listed < MaxModes; listed++) {
			dosmemget(modeListAddress + listed * 2, 2, &modes[listed]);
			if (modes[listed] == 0xFFFF) {
				break;
			}
		}

		_modes = std::make_unique<ModeInfo[]>(std::size_t(std::max<std::int32_t>(listed, 1)));
		_modeCount = 0;
		for (std::int32_t i = 0; i < listed; i++) {
			regs = {};
			regs.x.ax = 0x4F01;
			regs.x.cx = modes[i];
			regs.x.es = __tb >> 4;
			regs.x.di = __tb & 0x0F;
			__dpmi_int(0x10, &regs);
			if (regs.x.ax != 0x004F) {
				continue;
			}
			dosmemget(__tb, 256, block);

			// Supported graphics mode with the direct color memory model
			const std::uint16_t attributes = Read16(block + 0x00);
			if ((attributes & 0x11) != 0x11 || block[0x1B] != 6) {
				continue;
			}

			ModeInfo mode = {};
			mode.Mode = modes[i];
			mode.Width = Read16(block + 0x12);
			mode.Height = Read16(block + 0x14);
			mode.BytesPerRow = Read16(block + 0x10);
			if (mode.Width < 320 || mode.Height < 200) {
				continue;
			}

			const std::uint8_t bitsPerPixel = block[0x19];
			const std::uint8_t redSize = block[0x1F], redPosition = block[0x20];
			const std::uint8_t greenSize = block[0x21], greenPosition = block[0x22];
			const std::uint8_t blueSize = block[0x23], bluePosition = block[0x24];
			if (redSize == 5 && redPosition == 11 && greenSize == 6 && greenPosition == 5 && blueSize == 5 && bluePosition == 0) {
				mode.Layout = PixelLayout::Rgb565;
			} else if (redSize == 5 && redPosition == 10 && greenSize == 5 && greenPosition == 5 && blueSize == 5 && bluePosition == 0) {
				mode.Layout = PixelLayout::Rgb555;
			} else if (bitsPerPixel == 32 && redSize == 8 && redPosition == 16 && greenSize == 8 && greenPosition == 8 && blueSize == 8 && bluePosition == 0) {
				mode.Layout = PixelLayout::Xrgb8888;
			} else {
				continue;
			}

			mode.FramebufferBase = Read32(block + 0x28);
			mode.HasFramebuffer = (_vbeVersion >= 0x0200 && (attributes & 0x80) != 0 && mode.FramebufferBase != 0);
			mode.WindowAddress = Read16(block + 0x08) * 16;
			mode.WindowSize = Read16(block + 0x06) * 1024;
			mode.WindowGranularity = Read16(block + 0x04) * 1024;
			// Window A has to exist and be writable
			mode.HasWindow = ((attributes & 0x40) == 0 && (block[0x02] & 0x05) == 0x05 && mode.WindowAddress != 0 &&
				mode.WindowSize != 0 && mode.WindowGranularity != 0);
			if (!mode.HasFramebuffer && !mode.HasWindow) {
				continue;
			}
			if (mode.HasFramebuffer && _vbeVersion >= 0x0300 && Read16(block + 0x32) != 0) {
				mode.BytesPerRow = Read16(block + 0x32);
			}
			_modes[_modeCount++] = mode;
		}

		if (_modeCount == 0) {
			LOGE("No 15-bit, 16-bit or 32-bit VESA mode found");
			return false;
		}
		return true;
	}

	const DosGfxDevice::ModeInfo* DosGfxDevice::PickMode(std::int32_t requestedWidth, std::int32_t requestedHeight) const
	{
		const auto layoutPriority = [](PixelLayout layout) {
			return (layout == PixelLayout::Rgb565 ? 2 : (layout == PixelLayout::Rgb555 ? 1 : 0));
		};

		// A size asked for (the one picked in the options) is taken as it is, in the cheapest pixel layout
		const ModeInfo* best = nullptr;
		if (requestedWidth > 0 && requestedHeight > 0) {
			for (std::int32_t i = 0; i < _modeCount; i++) {
				const ModeInfo& mode = _modes[i];
				if (mode.Width == requestedWidth && mode.Height == requestedHeight && (best == nullptr ||
					layoutPriority(mode.Layout) * 2 + (mode.HasFramebuffer ? 1 : 0) > layoutPriority(best->Layout) * 2 + (best->HasFramebuffer ? 1 : 0))) {
					best = &mode;
				}
			}
			if (best != nullptr) {
				return best;
			}
		}

		// Screen pixels the preset can afford to copy every frame
		std::int32_t budget;
		switch (DosPlatform::GetPerformanceClass()) {
			case DosPlatform::PerformanceClass::Ultra:
			case DosPlatform::PerformanceClass::High: budget = 640 * 480; break;
			case DosPlatform::PerformanceClass::Medium: budget = 400 * 300; break;
			default: budget = 320 * 240; break;
		}
		if (requestedWidth > 0 && requestedHeight > 0 && requestedWidth * requestedHeight > budget) {
			budget = requestedWidth * requestedHeight;
		}

		const ModeInfo* smallest = nullptr;
		std::int64_t bestScore = 0;
		for (std::int32_t i = 0; i < _modeCount; i++) {
			const ModeInfo& mode = _modes[i];
			const std::int64_t pixels = std::int64_t(mode.Width) * mode.Height;
			if (smallest == nullptr || pixels < std::int64_t(smallest->Width) * smallest->Height) {
				smallest = &mode;
			}
			if (pixels > budget) {
				continue;
			}

			// The game's viewport rule: clamp to the 720x405 box, then restore the aspect ratio of the screen
			std::int32_t logicalWidth = std::min<std::int32_t>(mode.Width, 720);
			std::int32_t logicalHeight = std::min<std::int32_t>(mode.Height, 405);
			if (std::int64_t(logicalWidth) * mode.Height > std::int64_t(mode.Width) * logicalHeight) {
				logicalWidth = std::int32_t((std::int64_t(logicalHeight) * mode.Width) / mode.Height);
			} else {
				logicalHeight = std::int32_t((std::int64_t(logicalWidth) * mode.Height) / mode.Width);
			}

			// Logical fidelity first, then fewer screen pixels to copy, then the cheapest pixel layout
			const std::int64_t score = (std::int64_t(logicalWidth) * logicalHeight * 16 - pixels) * 8 + layoutPriority(mode.Layout) * 2 + (mode.HasFramebuffer ? 1 : 0);
			if (best == nullptr || score > bestScore) {
				best = &mode;
				bestScore = score;
			}
		}

		// Nothing inside the budget, the smallest mode there is
		return (best != nullptr ? best : smallest);
	}

	bool DosGfxDevice::SetMode(const ModeInfo& mode)
	{
		_pixelLayout = mode.Layout;
		_bytesPerPixel = (mode.Layout == PixelLayout::Xrgb8888 ? 4 : 2);
		_bytesPerRow = mode.BytesPerRow;

		// Three pages where they fit (a frame is never written into the page still on the screen), two otherwise
		const std::uint32_t pageSize = std::uint32_t(_bytesPerRow) * std::uint32_t(mode.Height);
		_pageCount = std::int32_t(std::min<std::uint32_t>(3, pageSize > 0 ? _videoMemory / pageSize : 1));
		if (_pageCount < 1) {
			_pageCount = 1;
		}

		bool useFramebuffer = false;
		if (mode.HasFramebuffer) {
			__dpmi_meminfo mapping = {};
			mapping.address = mode.FramebufferBase;
			mapping.size = (pageSize * std::uint32_t(_pageCount) + 4095) & ~4095u;
			if (__dpmi_physical_address_mapping(&mapping) == 0) {
				const std::int32_t selector = __dpmi_allocate_ldt_descriptors(1);
				if (selector >= 0 && __dpmi_set_segment_base_address(selector, mapping.address) == 0 &&
					__dpmi_set_segment_limit(selector, mapping.size - 1) == 0) {
					_framebufferSelector = selector;
					_framebufferAddress = mapping.address;
					_framebufferSize = mapping.size;
					useFramebuffer = true;
				} else {
					if (selector >= 0) {
						__dpmi_free_ldt_descriptor(selector);
					}
					__dpmi_free_physical_address_mapping(&mapping);
				}
			}
		}
		if (!useFramebuffer) {
			if (!mode.HasWindow) {
				LOGE("Cannot map the linear framebuffer of mode 0x{:x}", mode.Mode);
				return false;
			}
			_windowAddress = mode.WindowAddress;
			_windowSize = mode.WindowSize;
			_windowGranularity = mode.WindowGranularity;
		}

		__dpmi_regs regs = {};
		regs.x.ax = 0x4F02;
		regs.x.bx = mode.Mode | (useFramebuffer ? 0x4000 : 0);
		__dpmi_int(0x10, &regs);
		if (regs.x.ax != 0x004F) {
			LOGE("Setting mode 0x{:x} failed", mode.Mode);
			ReleaseMode();
			return false;
		}
		if (!_modeSet) {
			_modeSet = true;
			DosPlatform::AddRestoreHandler(RestoreTextMode);
		}

		_width = mode.Width;
		_height = mode.Height;
		_drawableWidth = _width;
		_drawableHeight = _height;
		_currentBank = -1;
		_presentedWidth = 0;
		_presentedHeight = 0;
#if !defined(RHI_USE_FB16)
		if (_pixelLayout != PixelLayout::Xrgb8888 && (_hiColorTable == nullptr || _hiColorLayout != _pixelLayout)) {
			if (_hiColorTable == nullptr) {
				_hiColorTable = std::make_unique<std::uint16_t[]>(HiColorTableSize);
			}
			BuildHiColorTable(_hiColorTable.get(), _pixelLayout == PixelLayout::Rgb565);
			_hiColorLayout = _pixelLayout;
		}
#endif

		if (_pageCount > 1) {
			// The first page stays on the screen if the BIOS can't move the display start
			regs = {};
			regs.x.ax = 0x4F07;
			__dpmi_int(0x10, &regs);
			if (regs.x.ax != 0x004F) {
				_pageCount = 1;
			}
		}
		_drawPage = (_pageCount > 1 ? 1 : 0);
		_rowBuffer = std::make_unique<std::uint8_t[]>(std::size_t(_bytesPerRow));

		LOGI("Video mode initialized: 0x{:x}, {}x{} {} ({}, {} page{})", mode.Mode, _width, _height,
			mode.Layout == PixelLayout::Rgb565 ? "RGB565" : (mode.Layout == PixelLayout::Rgb555 ? "RGB555" : "XRGB8888"),
			useFramebuffer ? "linear framebuffer" : "banked", _pageCount, _pageCount != 1 ? "s" : "");
		return true;
	}

	bool DosGfxDevice::SetVgaMode()
	{
		__dpmi_regs regs = {};
		regs.x.ax = 0x0013;
		__dpmi_int(0x10, &regs);
		// A BIOS without the mode leaves the current one set
		regs = {};
		regs.h.ah = 0x0F;
		__dpmi_int(0x10, &regs);
		if ((regs.h.al & 0x7F) != 0x13) {
			LOGE("Setting VGA mode 0x13 failed");
			return false;
		}
		if (!_modeSet) {
			_modeSet = true;
			DosPlatform::AddRestoreHandler(RestoreTextMode);
		}

		// The color cube into the 6-bit DAC, through the BIOS, which the DOS box of Windows also takes in a window
		std::uint8_t palette[256 * 3] = {};
		for (std::int32_t r = 0; r < VgaRedLevels; r++) {
			for (std::int32_t g = 0; g < VgaGreenLevels; g++) {
				for (std::int32_t b = 0; b < VgaBlueLevels; b++) {
					std::uint8_t* entry = palette + (r * VgaGreenLevels * VgaBlueLevels + g * VgaBlueLevels + b) * 3;
					entry[0] = std::uint8_t((r * 63 + (VgaRedLevels - 1) / 2) / (VgaRedLevels - 1));
					entry[1] = std::uint8_t((g * 63 + (VgaGreenLevels - 1) / 2) / (VgaGreenLevels - 1));
					entry[2] = std::uint8_t((b * 63 + (VgaBlueLevels - 1) / 2) / (VgaBlueLevels - 1));
				}
			}
		}
		dosmemput(palette, sizeof(palette), __tb);
		regs = {};
		regs.x.ax = 0x1012;
		regs.x.bx = 0;
		regs.x.cx = 256;
		regs.x.es = __tb >> 4;
		regs.x.dx = __tb & 0x0F;
		__dpmi_int(0x10, &regs);

		if (_vgaDitherTable == nullptr) {
			_vgaDitherTable = std::make_unique<std::uint8_t[]>(VgaDitherTableSize);
			BuildVgaDitherTable(_vgaDitherTable.get());
		}

		_pixelLayout = PixelLayout::Indexed8;
		_bytesPerPixel = 1;
		_bytesPerRow = VgaWidth;
		_pageCount = 1;
		_drawPage = 0;
		_width = VgaWidth;
		_height = VgaHeight;
		_drawableWidth = _width;
		_drawableHeight = _height;
		_presentedWidth = 0;
		_presentedHeight = 0;
		_rowBuffer = std::make_unique<std::uint8_t[]>(std::size_t(_bytesPerRow));

		LOGI("Video mode initialized: VGA 0x13, {}x{} 256 colors (dithered)", _width, _height);
		return true;
	}

	void DosGfxDevice::ReleaseMode()
	{
		if (_framebufferSelector >= 0) {
			__dpmi_free_ldt_descriptor(_framebufferSelector);
			__dpmi_meminfo mapping = {};
			mapping.address = _framebufferAddress;
			mapping.size = _framebufferSize;
			__dpmi_free_physical_address_mapping(&mapping);
			_framebufferSelector = -1;
		}
	}

	void DosGfxDevice::UpdateCurrentVideoMode()
	{
		_currentVideoMode.Width = std::uint32_t(_width);
		_currentVideoMode.Height = std::uint32_t(_height);
		_currentVideoMode.RefreshRate = 60.0f;
		switch (_pixelLayout) {
			case PixelLayout::Rgb565: _currentVideoMode.RedBits = 5; _currentVideoMode.GreenBits = 6; _currentVideoMode.BlueBits = 5; break;
			case PixelLayout::Rgb555: _currentVideoMode.RedBits = 5; _currentVideoMode.GreenBits = 5; _currentVideoMode.BlueBits = 5; break;
			case PixelLayout::Xrgb8888: _currentVideoMode.RedBits = 8; _currentVideoMode.GreenBits = 8; _currentVideoMode.BlueBits = 8; break;
			// The 6-bit DAC of VGA, though only a few levels of it are in the palette
			case PixelLayout::Indexed8: _currentVideoMode.RedBits = 6; _currentVideoMode.GreenBits = 6; _currentVideoMode.BlueBits = 6; break;
		}
	}

	void DosGfxDevice::Update()
	{
		RHI::Device::FlushSoftwareRenderer();
		RHI::Device::EndFrame();
		PresentFramebuffer();
	}

	void DosGfxDevice::PresentFramebuffer()
	{
		const auto fb = RHI::Device::GetScreenFramebuffer();
		if (fb.pixels == nullptr || fb.width <= 0 || fb.height <= 0) {
			return;
		}

		const std::int32_t copyWidth = std::min<std::int32_t>(fb.width, _width);
		const std::int32_t copyHeight = std::min<std::int32_t>(fb.height, _height);
		const std::int32_t offsetX = (_width - copyWidth) / 2;
		const std::int32_t offsetY = (_height - copyHeight) / 2;

		// The borders are cleared in every page, and they stay black until the logical size changes
		const std::uint32_t pageSize = std::uint32_t(_bytesPerRow) * std::uint32_t(_height);
		if (_presentedWidth != copyWidth || _presentedHeight != copyHeight) {
			_presentedWidth = copyWidth;
			_presentedHeight = copyHeight;
			std::memset(_rowBuffer.get(), 0, std::size_t(_bytesPerRow));
			for (std::int32_t page = 0; page < _pageCount; page++) {
				for (std::int32_t y = 0; y < _height; y++) {
					WriteScreen(std::uint32_t(page) * pageSize + std::uint32_t(y) * _bytesPerRow, _rowBuffer.get(), std::uint32_t(_bytesPerRow));
				}
			}
		}

		const std::uint32_t pageOffset = std::uint32_t(_drawPage) * pageSize;
		if (_swapInterval > 0 && _pageCount == 1) {
			// Start copying at the vertical retrace to stay ahead of the beam, give up on a card that never reports it
			const std::uint64_t timeout = DosPlatform::TimerTicks() + DosPlatform::TimerFrequency() / 20;
			while ((inportb(0x3DA) & 0x08) != 0 && DosPlatform::TimerTicks() < timeout) {
			}
			while ((inportb(0x3DA) & 0x08) == 0 && DosPlatform::TimerTicks() < timeout) {
			}
		}

		for (std::int32_t y = 0; y < copyHeight; y++) {
#if defined(RHI_USE_FB16)
			const std::uint16_t* source = reinterpret_cast<const std::uint16_t*>(fb.pixels + std::size_t(y) * fb.strideBytes);
			const void* row = source;
			switch (_pixelLayout) {
				case PixelLayout::Rgb565:
					break;
				case PixelLayout::Rgb555: {
					std::uint16_t* converted = reinterpret_cast<std::uint16_t*>(_rowBuffer.get());
					for (std::int32_t x = 0; x < copyWidth; x++) {
						const std::uint16_t p = source[x];
						converted[x] = std::uint16_t(((p >> 1) & 0x7FE0) | (p & 0x001F));
					}
					row = converted;
					break;
				}
				case PixelLayout::Xrgb8888: {
					std::uint32_t* converted = reinterpret_cast<std::uint32_t*>(_rowBuffer.get());
					for (std::int32_t x = 0; x < copyWidth; x++) {
						const std::uint32_t p = source[x];
						const std::uint32_t r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
						converted[x] = (((r << 3) | (r >> 2)) << 16) | (((g << 2) | (g >> 4)) << 8) | ((b << 3) | (b >> 2));
					}
					row = converted;
					break;
				}
				case PixelLayout::Indexed8: {
					std::uint8_t* converted = _rowBuffer.get();
					const std::uint8_t* rowTables = _vgaDitherTable.get() + std::size_t((y + offsetY) & 3) * 4 * VgaDitherTableStride;
					for (std::int32_t x = 0; x < copyWidth; x++) {
						const std::uint32_t p = source[x];
						const std::uint32_t r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
						const std::uint8_t* t = rowTables + std::size_t(x & 3) * VgaDitherTableStride;
						converted[x] = std::uint8_t(t[(r << 3) | (r >> 2)] + t[256 + ((g << 2) | (g >> 4))] + t[512 + ((b << 3) | (b >> 2))]);
					}
					row = converted;
					break;
				}
			}
#else
			// The screen buffer is RGBA8, which is converted only here, once per pixel
			const std::uint32_t* source = reinterpret_cast<const std::uint32_t*>(fb.pixels + std::size_t(y) * fb.strideBytes);
			const void* row = _rowBuffer.get();
			switch (_pixelLayout) {
				case PixelLayout::Rgb565:
				case PixelLayout::Rgb555: ConvertRowHiColor(reinterpret_cast<std::uint32_t*>(_rowBuffer.get()), source, copyWidth, _hiColorTable.get()); break;
				case PixelLayout::Xrgb8888: ConvertRowXrgb8888(reinterpret_cast<std::uint32_t*>(_rowBuffer.get()), source, copyWidth); break;
				case PixelLayout::Indexed8: ConvertRowIndexed8(_rowBuffer.get(), source, copyWidth,
					_vgaDitherTable.get() + std::size_t((y + offsetY) & 3) * 4 * VgaDitherTableStride); break;
			}
#endif
			WriteScreen(pageOffset + std::uint32_t(y + offsetY) * _bytesPerRow + std::uint32_t(offsetX) * _bytesPerPixel, row, std::uint32_t(copyWidth) * _bytesPerPixel);
		}

		if (_pageCount > 1) {
			// The card takes the new start address at the next vertical retrace, the frame never tears
			__dpmi_regs regs = {};
			regs.x.ax = 0x4F07;
			regs.x.dx = std::uint16_t(_drawPage * _height);
			__dpmi_int(0x10, &regs);
			_drawPage = (_drawPage + 1) % _pageCount;
		}
	}

	void DosGfxDevice::WriteScreen(std::uint32_t offset, const void* data, std::uint32_t size)
	{
		if (_pixelLayout == PixelLayout::Indexed8) {
			// The whole screen of mode 13h is in the first 64 KB, no banks
			dosmemput(data, size, VgaMemory + offset);
			return;
		}
		if (_framebufferSelector >= 0) {
			movedata(_my_ds(), reinterpret_cast<std::uintptr_t>(data), _framebufferSelector, offset, size);
			return;
		}

		const std::uint8_t* source = static_cast<const std::uint8_t*>(data);
		while (size > 0) {
			const std::int32_t bank = std::int32_t(offset / _windowGranularity);
			const std::uint32_t offsetInWindow = offset - std::uint32_t(bank) * _windowGranularity;
			const std::uint32_t chunk = std::min<std::uint32_t>(size, _windowSize - offsetInWindow);
			if (_currentBank != bank) {
				_currentBank = bank;
				__dpmi_regs regs = {};
				regs.x.ax = 0x4F05;
				regs.x.dx = std::uint16_t(bank);
				__dpmi_int(0x10, &regs);
			}
			dosmemput(source, chunk, _windowAddress + offsetInWindow);
			source += chunk;
			offset += chunk;
			size -= chunk;
		}
	}

	void DosGfxDevice::SetSwapInterval(int interval)
	{
		_swapInterval = interval;
	}

	void DosGfxDevice::SetResolution(bool fullscreen, int width, int height)
	{
		static_cast<void>(fullscreen);
		if (width <= 0 || height <= 0 || (width == _width && height == _height)) {
			return;
		}
		const ModeInfo* mode = PickMode(width, height);
		if (mode == nullptr || mode->Width != width || mode->Height != height) {
			return;
		}

		ReleaseMode();
		if (!SetMode(*mode)) {
			// Back to what the preset picks, a screen there has to be
			const ModeInfo* fallback = PickMode(0, 0);
			if (fallback == nullptr || !SetMode(*fallback)) {
				FATAL_ASSERT_MSG(SetVgaMode(), "Cannot set a video mode");
			}
		}
		UpdateCurrentVideoMode();
		UpdateMonitors();
		// The screen buffer and everything laid out on it follow the new size
		theApplication().ResizeScreenViewport(_drawableWidth, _drawableHeight);
	}

	void DosGfxDevice::SetWindowPosition(int x, int y)
	{
		static_cast<void>(x);
		static_cast<void>(y);
	}

	void DosGfxDevice::SetWindowSize(int width, int height)
	{
		static_cast<void>(width);
		static_cast<void>(height);
	}

	void DosGfxDevice::SetWindowTitle(StringView windowTitle)
	{
		static_cast<void>(windowTitle);
	}

	void DosGfxDevice::SetWindowIcon(StringView windowIconFilename)
	{
		static_cast<void>(windowIconFilename);
	}

	const IGfxDevice::VideoMode& DosGfxDevice::GetCurrentVideoMode(unsigned int monitorIndex) const
	{
		static_cast<void>(monitorIndex);
		return _currentVideoMode;
	}

	void DosGfxDevice::SetResolutionInternal(int width, int height)
	{
		static_cast<void>(width);
		static_cast<void>(height);
	}

	void DosGfxDevice::UpdateMonitors()
	{
		_numMonitors = 1;
		_monitors[0].Name = (_pixelLayout == PixelLayout::Indexed8 ? "VGA" : "VESA");
		_monitors[0].Position = Vector2i(0, 0);
		_monitors[0].Scale = Vector2f(1.0f, 1.0f);

		// The sizes to choose from that the card has, from the smallest, the current one always among them
		std::uint32_t count = 0;
		bool hasCurrent = false;
		for (std::int32_t i = 0; i < ScreenModeSizeCount; i++) {
			const std::int32_t width = ScreenModeSizes[i][0], height = ScreenModeSizes[i][1];
			bool available = false;
			for (std::int32_t j = 0; j < _modeCount && !available; j++) {
				available = (_modes[j].Width == width && _modes[j].Height == height);
			}
			if (width == _width && height == _height) {
				hasCurrent = true;
				_monitors[0].VideoModes[count++] = _currentVideoMode;
			} else if (available) {
				VideoMode& videoMode = _monitors[0].VideoModes[count++];
				videoMode = _currentVideoMode;
				videoMode.Width = std::uint32_t(width);
				videoMode.Height = std::uint32_t(height);
			}
		}
		if (!hasCurrent) {
			_monitors[0].VideoModes[count++] = _currentVideoMode;
		}
		_monitors[0].VideoModeCount = count;
	}
}

#endif
