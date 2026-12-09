#pragma once

#include "../../Main.h"

#include <Containers/StringView.h>

using namespace Death::Containers;

namespace Jazz2::AssetPacker
{
	/**
		@brief Rewrites the game content of a ZIP archive of the MS-DOS build

		The MS-DOS build is handed out as a ZIP archive of its game directory, the executable next to `Content` (see
		`cmake/ncine_extra_sources.cmake`), with only the game's own base content in it. This writes a copy of the
		archive with that directory replaced by a tree prepared by `convert --target=dos`, whose `Source` (the original
		files the level scripts read) goes next to it instead, and everything else --- the executable, the DPMI host
		and whatever else is in there --- taken over as it is.

		The archive is recognized by the executable in it, not by any name: a DJGPP program (an MS-DOS stub followed
		by an i386 COFF image) that carries the mark the MS-DOS build of the game is given (see `Sources/Main.cpp`).
		The directory it's in is the game directory, so an archive of a folder that holds it works as well.
	*/
	class DosArchive
	{
	public:
		/** @brief Returns `true` if the file is a ZIP archive, whatever is in it */
		static bool IsZipArchive(StringView path);

		/** @brief Returns `true` if the file is a ZIP archive with the MS-DOS build of the game in it */
		static bool IsDosArchive(StringView path);

		/**
			@brief Writes a copy of the archive with its content replaced

			@param sourcePath	Archive to read (`.zip`)
			@param targetPath	Archive to write, which may be the same file (or empty for the same file)
			@param contentPath	Directory that becomes `Content` next to the executable, whatever it is called here
		*/
		static bool SwapContent(StringView sourcePath, StringView targetPath, StringView contentPath);
	};
}
