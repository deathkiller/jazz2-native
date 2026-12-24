#pragma once

#include <cstdint>

namespace nCine::Backends
{
	/**
		@brief Layout of the tiled framebuffer of the Xbox 360

		The position of a pixel is `XenonTileRowOffset(y, width) + (XenonTileColumnOffset(x) ^ XenonTileRowSwizzle(y))`,
		which gives the same result as `console_pset32()` of libxenon, but the parts can be computed only once per row
		and column. The width has to be a multiple of 32.
	*/
	constexpr std::uint32_t XenonTileColumnOffset(std::uint32_t x)
	{
		return ((x >> 5) << 10) + (x & 3) + (((x & 31) >> 2) << 3);
	}

	/** @brief Offset of the row, see @ref XenonTileColumnOffset() */
	constexpr std::uint32_t XenonTileRowOffset(std::uint32_t y, std::uint32_t width)
	{
		return (y >> 5) * 32 * width + ((y & 1) << 2) + (((y & 31) >> 1) << 6);
	}

	/** @brief Bits of the column offset flipped in the row, see @ref XenonTileColumnOffset() */
	constexpr std::uint32_t XenonTileRowSwizzle(std::uint32_t y)
	{
		return (y & 8) << 2;
	}
}
