#pragma once

#include "../../Main.h"

#include <Containers/StringView.h>

using namespace Death::Containers;

namespace Jazz2::AssetPacker
{
	/**
		@brief Rewrites the game content of a disc image of the original Xbox

		A disc of the Xbox is an `.iso` as well, but the file system on it isn't ISO 9660 and nothing but the console and
		tools made for it can read it. It's called XDVDFS: a descriptor in the sector 32 names the root directory, and
		every directory is a table whose entries form a binary search tree ordered by name without regard to case, which
		is how the kernel looks files up. The names are stored as they are, so there is only one hierarchy.

		This does with it the same as @ref DiscImage with the other discs: everything on the disc is taken over as it is,
		including `default.xbe`, only the `Content` directory is replaced, and the file system is written again around it,
		laid out as `extract-xiso` of nxdk does it, which makes the image in the first place (see
		`cmake/ncine_extra_sources.cmake`).
	*/
	class XboxDiscImage
	{
	public:
		/** @brief Returns `true` if the file is a disc image of the original Xbox */
		static bool IsXboxImage(StringView path);

		/**
			@brief Writes a copy of the image with its content replaced

			@param sourcePath	Image to read (`.iso`)
			@param targetPath	Image to write, which may be the same file (or empty for the same file)
			@param contentPath	Directory that becomes `Content` on the disc, whatever it is called here
		*/
		static bool SwapContent(StringView sourcePath, StringView targetPath, StringView contentPath);
	};
}
