#include "DosArchive.h"

#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/Logger.h>
#include <IO/FileSystem.h>

#if defined(WITH_ZIP_ARCHIVES)
#	include "../../Jazz2/Utils/ZipArchive.h"
#	include "../../Jazz2/Utils/ZipWriter.h"

#	include <Containers/SmallVector.h>
#	include <IO/MemoryStream.h>

#	include <cstring>
#	include <memory>
#endif

using namespace Death;
using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Jazz2::AssetPacker
{
	bool DosArchive::IsZipArchive(StringView path)
	{
		// The signature of a local file header, an empty archive starts with its end record and can't hold the game anyway
		auto s = fs::Open(path, FileAccess::Read);
		std::uint8_t signature[4];
		return (s->IsValid() && s->Read(signature, sizeof(signature)) == std::int64_t(sizeof(signature)) &&
			signature[0] == 'P' && signature[1] == 'K' && signature[2] == 3 && signature[3] == 4);
	}

#if defined(WITH_ZIP_ARCHIVES)
	namespace
	{
		/** @brief Name of the directory next to the executable that holds the game content */
		constexpr StringView ContentDirectoryName = "Content"_s;
		/** @brief Name of the directory of the original files the level scripts read, in the converted tree and next to the executable */
		constexpr StringView SourceDirectoryName = "Source"_s;
		/** @brief Name of the list of the long names of both, in the converted tree and next to the executable */
		constexpr StringView LongNameMapFile = "LONGNAME.MAP"_s;

		/** @brief The mark the MS-DOS build of the game carries in its executable, as `Sources/Main.cpp` defines it, the version follows */
		constexpr StringView BuildMarker = "Jazz2 Resurrection for MS-DOS, version "_s;

		/** @brief Largest executable read to tell what it is, one with debug symbols is over 200 MB */
		constexpr std::uint64_t MaxExecutableSize = 256 * 1024 * 1024;
		/** @brief Largest file taken over from the archive as it is */
		constexpr std::uint64_t MaxEntrySize = 512 * 1024 * 1024;

		/** @brief Size of a page of an MS-DOS executable, the unit its header gives its size in */
		constexpr std::uint32_t MzPageSize = 512;
		/** @brief Machine word of a COFF image for the i386, which a DJGPP program is behind its stub */
		constexpr std::uint16_t CoffI386Magic = 0x014C;

		/** @brief Where the MS-DOS build of the game is in an archive */
		struct GameLocation
		{
			/** @brief Path of the game directory in the archive, empty or with `/` at the end */
			String Directory;
			/** @brief Version of the game the executable says it is */
			String Version;
		};

		std::uint16_t ReadUint16(const std::uint8_t* data)
		{
			return std::uint16_t(data[0] | (data[1] << 8));
		}

		/**
			@brief Returns the version of the game an executable is the MS-DOS build of, or an empty view if it isn't

			An MS-DOS executable whose size, as its header gives it, is the DJGPP stub, followed by an i386 COFF image
			that carries @ref BuildMarker.
		*/
		StringView GetBuildVersion(const std::uint8_t* data, std::size_t size)
		{
			if (size < 64 || data[0] != 'M' || data[1] != 'Z') {
				return {};
			}
			const std::uint32_t bytesInLastPage = ReadUint16(data + 2);
			const std::uint32_t pageCount = ReadUint16(data + 4);
			if (pageCount == 0 || bytesInLastPage >= MzPageSize) {
				return {};
			}
			const std::size_t stubSize = std::size_t(pageCount) * MzPageSize - (bytesInLastPage != 0 ? MzPageSize - bytesInLastPage : 0);
			if (stubSize + 20 > size || ReadUint16(data + stubSize) != CoffI386Magic) {
				return {};
			}

			StringView image(reinterpret_cast<const char*>(data + stubSize), size - stubSize);
			StringView found = image.find(BuildMarker);
			if (found.empty()) {
				return {};
			}
			// Up to the terminating zero, whatever the version looks like
			StringView rest = image.suffix(found.end());
			std::size_t length = 0;
			while (length < rest.size() && length < 64 && rest[length] != '\0') {
				length++;
			}
			return (length > 0 ? rest.prefix(length) : "unknown"_s);
		}

		/** @brief Looks for the executable of the MS-DOS build among the files of the archive */
		bool FindGame(const Utils::ZipArchive& archive, GameLocation& location)
		{
			for (const Utils::ZipEntry& entry : archive.GetEntries()) {
				if (entry.IsDirectory() || entry.IsEncrypted() || entry.Size < 64 || entry.Size > MaxExecutableSize ||
					!StringUtils::lowercase(entry.Name).hasSuffix(".exe"_s)) {
					continue;
				}
				MemoryStream executable(std::int64_t(entry.Size));
				if (archive.Extract(entry, executable, MaxExecutableSize) != Utils::ZipError::None) {
					continue;
				}
				StringView version = GetBuildVersion(executable.GetBuffer(), std::size_t(executable.GetSize()));
				if (version.empty()) {
					continue;
				}
				StringView name = entry.Name;
				StringView slash = name.findLast('/');
				location.Directory = (slash.empty() ? String() : String(name.prefix(slash.end())));
				location.Version = version;
				return true;
			}
			return false;
		}

		/** @brief Whether a path of the archive is in a directory of the game directory */
		bool IsInDirectory(StringView name, StringView gameDirectory, StringView directoryName)
		{
			if (!name.hasPrefix(gameDirectory)) {
				return false;
			}
			StringView relative = name.exceptPrefix(gameDirectory.size());
			StringView slash = relative.find('/');
			return (!slash.empty() && StringUtils::lowercase(relative.prefix(slash.begin())) == StringUtils::lowercase(directoryName));
		}

		/**
			@brief Adds the files of a directory and everything under it to the archive

			A directory of the top level named @p separateTree and the list of long names there are left out, they go
			somewhere else.
		*/
		bool AddDirectory(Utils::ZipWriter& writer, StringView hostPath, StringView archivePath, std::size_t& fileCount, StringView separateTree = {})
		{
			for (auto item : fs::Directory(hostPath)) {
				if (!separateTree.empty()) {
					String itemName = StringUtils::lowercase(fs::GetFileName(item));
					if (fs::DirectoryExists(item) ? itemName == StringUtils::lowercase(separateTree) : itemName == StringUtils::lowercase(LongNameMapFile)) {
						continue;
					}
				}
				String name = String(archivePath + "/"_s + fs::GetFileName(item));
				if (fs::DirectoryExists(item)) {
					if (!AddDirectory(writer, item, name, fileCount)) {
						return false;
					}
					continue;
				}

				auto s = fs::Open(item, FileAccess::Read);
				const std::int64_t size = s->GetSize();
				if (!s->IsValid() || size < 0 || std::uint64_t(size) > MaxEntrySize) {
					LOGE("Cannot read \"{}\"", item);
					return false;
				}
				std::unique_ptr<std::uint8_t[]> data = std::make_unique<std::uint8_t[]>(std::size_t(size > 0 ? size : 1));
				if (s->Read(data.get(), size) != size || !writer.AddFile(name, arrayView(data.get(), std::size_t(size)))) {
					LOGE("Cannot put \"{}\" into the archive", item);
					return false;
				}
				fileCount++;
			}
			return true;
		}
	}

	bool DosArchive::IsDosArchive(StringView path)
	{
		if (!IsZipArchive(path)) {
			return false;
		}

		Utils::ZipArchive archive;
		GameLocation location;
		return (archive.Open(path) == Utils::ZipError::None && FindGame(archive, location));
	}

	bool DosArchive::SwapContent(StringView sourcePath, StringView targetPath, StringView contentPath)
	{
		if (!fs::DirectoryExists(contentPath)) {
			LOGE("Content directory \"{}\" does not exist", contentPath);
			return false;
		}

		Utils::ZipArchive archive;
		Utils::ZipError error = archive.Open(sourcePath);
		if (error != Utils::ZipError::None) {
			LOGE("Cannot open \"{}\": {}", sourcePath, Utils::ZipArchive::GetErrorDescription(error));
			return false;
		}
		GameLocation location;
		if (!FindGame(archive, location)) {
			LOGE("\"{}\" does not contain the MS-DOS build of the game", sourcePath);
			return false;
		}
		LOGI("\"{}\" holds the MS-DOS build of version {}{}", fs::GetFileName(sourcePath), location.Version,
			location.Directory.empty() ? String() : String(" in \""_s + location.Directory.exceptSuffix(1) + "\""_s));

		// The archive is read while the new one is written, so rewriting it in place goes through another file
		const bool inPlace = (targetPath.empty() || targetPath == sourcePath);
		String writePath = (inPlace ? String(sourcePath + ".new"_s) : String(targetPath));
		bool success;
		std::size_t takenOver = 0, contentFiles = 0;
		{
			auto target = fs::Open(writePath, FileAccess::Write);
			if (!target->IsValid()) {
				LOGE("Cannot create \"{}\"", writePath);
				return false;
			}
			Utils::ZipWriter writer(*target);

			// The original files the level scripts read are in the converted tree, the game has them next to "Content", and the
			// list of the long names of both next to the executable
			String sourceTree = fs::FindPathCaseInsensitive(fs::CombinePath(contentPath, SourceDirectoryName));
			const bool hasSourceTree = fs::DirectoryExists(sourceTree);
			String longNameMap = fs::FindPathCaseInsensitive(fs::CombinePath(contentPath, LongNameMapFile));
			const String archivedLongNameMap = StringUtils::lowercase(String(location.Directory + LongNameMapFile));

			success = true;
			for (const Utils::ZipEntry& entry : archive.GetEntries()) {
				// The list of the content that was there goes with it
				if (entry.IsDirectory() || IsInDirectory(entry.Name, location.Directory, ContentDirectoryName) ||
					(hasSourceTree && IsInDirectory(entry.Name, location.Directory, SourceDirectoryName)) ||
					StringUtils::lowercase(entry.Name) == archivedLongNameMap) {
					continue;
				}
				MemoryStream data(std::int64_t(entry.Size));
				error = archive.Extract(entry, data, MaxEntrySize);
				if (error != Utils::ZipError::None) {
					LOGE("Cannot read \"{}\" from the archive: {}", entry.Name, Utils::ZipArchive::GetErrorDescription(error));
					success = false;
					break;
				}
				if (!writer.AddFile(entry.Name, arrayView(data.GetBuffer(), std::size_t(data.GetSize())))) {
					LOGE("Cannot put \"{}\" into the archive", entry.Name);
					success = false;
					break;
				}
				takenOver++;
			}

			if (success) {
				success = AddDirectory(writer, contentPath, String(location.Directory + ContentDirectoryName), contentFiles, SourceDirectoryName);
			}
			if (success && hasSourceTree) {
				success = AddDirectory(writer, sourceTree, String(location.Directory + SourceDirectoryName), contentFiles);
			}
			if (success && fs::FileExists(longNameMap)) {
				auto s = fs::Open(longNameMap, FileAccess::Read);
				const std::int64_t size = s->GetSize();
				std::unique_ptr<std::uint8_t[]> data = std::make_unique<std::uint8_t[]>(std::size_t(size > 0 ? size : 1));
				if (!s->IsValid() || size < 0 || s->Read(data.get(), size) != size ||
					!writer.AddFile(String(location.Directory + LongNameMapFile), arrayView(data.get(), std::size_t(size)))) {
					LOGE("Cannot put \"{}\" into the archive", longNameMap);
					success = false;
				} else {
					contentFiles++;
				}
			}
			if (success && !writer.Finish()) {
				LOGE("Cannot write \"{}\"", writePath);
				success = false;
			}
		}

		if (!success) {
			fs::RemoveFile(writePath);
			return false;
		}
		if (inPlace && !(fs::RemoveFile(sourcePath) && fs::Move(writePath, sourcePath))) {
			LOGE("Cannot replace \"{}\", the new archive is \"{}\"", sourcePath, writePath);
			return false;
		}

		LOGI("Wrote \"{}\": {} files of the game and {} files of content", inPlace ? sourcePath : targetPath, takenOver, contentFiles);
		return true;
	}
#else
	bool DosArchive::IsDosArchive(StringView path)
	{
		return false;
	}

	bool DosArchive::SwapContent(StringView sourcePath, StringView targetPath, StringView contentPath)
	{
		LOGE("This build of the tool cannot read ZIP archives");
		return false;
	}
#endif
}
