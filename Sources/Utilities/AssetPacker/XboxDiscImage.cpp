#include "XboxDiscImage.h"
#include "ContentFilter.h"

#include <algorithm>
#include <cstring>
#include <memory>

#include <Containers/Array.h>
#include <Containers/SmallVector.h>
#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/Logger.h>
#include <IO/FileSystem.h>
#include <IO/Stream.h>

using namespace Death;
using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Jazz2::AssetPacker
{
	namespace
	{
		/** @brief Name of the directory on the disc that holds the game content */
		constexpr StringView ContentDirectoryName = "Content"_s;
		/** @brief Name of the executable the console starts */
		constexpr StringView ExecutableName = "default.xbe"_s;

		constexpr std::uint32_t SectorSize = 2048;
		/** @brief The descriptor of the volume, what's in front of it isn't part of the file system */
		constexpr std::uint32_t DescriptorSector = 32;
		/** @brief Where the root directory is put, the same as `extract-xiso` does */
		constexpr std::uint32_t RootDirectorySector = 0x108;
		/** @brief The size of the image is a multiple of this */
		constexpr std::uint32_t ImageAlignment = 0x10000;

		/** @brief The descriptor begins and ends with this */
		constexpr char DescriptorMagic[] = "MICROSOFT*XBOX*MEDIA";
		constexpr std::uint32_t DescriptorMagicSize = 20;
		constexpr std::uint32_t DescriptorRootSectorField = 20;
		constexpr std::uint32_t DescriptorRootSizeField = 24;
		constexpr std::uint32_t DescriptorSecondMagic = SectorSize - DescriptorMagicSize;

		/** @brief Descriptor that makes the image look like an ISO 9660 volume with nothing on it, which has only its size */
		constexpr std::uint32_t IsoDescriptorOffset = 16 * SectorSize;
		constexpr std::uint32_t IsoVolumeSizeField = IsoDescriptorOffset + 80;

		/** @brief Size of an entry of a directory without its name, and what each of them is aligned to */
		constexpr std::uint32_t EntryHeaderSize = 14;
		constexpr std::uint32_t EntryAlignment = 4;
		/** @brief Entries refer to each other by a 16-bit number of @ref EntryAlignment units */
		constexpr std::uint32_t MaxDirectorySize = 0x10000 * EntryAlignment;
		constexpr std::size_t MaxNameLength = 255;
		/** @brief Unused space in a directory is filled with this, so an entry can't begin with it */
		constexpr std::uint8_t PaddingByte = 0xFF;
		/** @brief More nested directories than this are not on any disc, only in a damaged image */
		constexpr std::int32_t MaxDepth = 64;

		constexpr std::uint8_t AttributeDirectory = 0x10;
		constexpr std::uint8_t AttributeArchive = 0x20;

		std::uint16_t ReadU16LE(const std::uint8_t* source)
		{
			return std::uint16_t(source[0] | (source[1] << 8));
		}

		std::uint32_t ReadU32LE(const std::uint8_t* source)
		{
			return std::uint32_t(source[0]) | (std::uint32_t(source[1]) << 8) |
				(std::uint32_t(source[2]) << 16) | (std::uint32_t(source[3]) << 24);
		}

		void WriteU16LE(std::uint8_t* target, std::uint32_t value)
		{
			target[0] = std::uint8_t(value);
			target[1] = std::uint8_t(value >> 8);
		}

		void WriteU32LE(std::uint8_t* target, std::uint32_t value)
		{
			target[0] = std::uint8_t(value);
			target[1] = std::uint8_t(value >> 8);
			target[2] = std::uint8_t(value >> 16);
			target[3] = std::uint8_t(value >> 24);
		}

		void WriteU32BE(std::uint8_t* target, std::uint32_t value)
		{
			target[0] = std::uint8_t(value >> 24);
			target[1] = std::uint8_t(value >> 16);
			target[2] = std::uint8_t(value >> 8);
			target[3] = std::uint8_t(value);
		}

		std::uint32_t SectorsFor(std::uint64_t size)
		{
			return std::uint32_t((size + SectorSize - 1) / SectorSize);
		}

		/** @brief Order of the names in a directory, only the letters of ASCII have a case */
		std::int32_t CompareNames(StringView a, StringView b)
		{
			const std::size_t length = std::min(a.size(), b.size());
			for (std::size_t i = 0; i < length; i++) {
				std::uint8_t ca = std::uint8_t(a[i]);
				std::uint8_t cb = std::uint8_t(b[i]);
				if (ca >= 'a' && ca <= 'z') {
					ca -= 'a' - 'A';
				}
				if (cb >= 'a' && cb <= 'z') {
					cb -= 'a' - 'A';
				}
				if (ca != cb) {
					return (ca < cb ? -1 : 1);
				}
			}
			return (a.size() == b.size() ? 0 : (a.size() < b.size() ? -1 : 1));
		}

		/** @brief One file or directory of the disc being written */
		struct Node {
			String Name;
			std::uint8_t Attributes = 0;
			/** @brief Where the contents come from, empty if they are copied out of the image being read */
			String HostPath;
			/** @brief Where the contents are in the image being read */
			std::uint32_t SourceSector = 0;
			/** @brief Size of the contents, or of the table of a directory */
			std::uint32_t Size = 0;
			SmallVector<std::unique_ptr<Node>, 0> Children;

			/** @brief Sector assigned to the contents or to the table */
			std::uint32_t Sector = 0;
			/** @brief Where the entry is in the table of the parent directory, and those of both branches below it */
			std::uint32_t EntryOffset = 0;
			const Node* Left = nullptr;
			const Node* Right = nullptr;

			bool IsDirectory() const {
				return (Attributes & AttributeDirectory) != 0;
			}
		};

		bool ReadRange(Stream& stream, std::uint64_t offset, std::uint8_t* target, std::uint32_t size)
		{
			stream.Seek(std::int64_t(offset), SeekOrigin::Begin);
			return (stream.Read(target, size) == std::int64_t(size));
		}

		bool ReadDescriptor(Stream& stream, std::uint8_t* descriptor)
		{
			return (stream.GetSize() >= std::int64_t(DescriptorSector + 1) * SectorSize &&
				ReadRange(stream, std::uint64_t(DescriptorSector) * SectorSize, descriptor, SectorSize) &&
				std::memcmp(descriptor, DescriptorMagic, DescriptorMagicSize) == 0 &&
				std::memcmp(descriptor + DescriptorSecondMagic, DescriptorMagic, DescriptorMagicSize) == 0);
		}

		/** @brief Reads a directory of the image and everything below it */
		bool ReadDirectory(Stream& stream, Node& parent, std::uint32_t sector, std::uint32_t size, std::int32_t depth)
		{
			const std::uint64_t imageSize = std::uint64_t(stream.GetSize());
			if (size == 0) {
				return true;
			}
			if (depth > MaxDepth || size > MaxDirectorySize || std::uint64_t(sector) * SectorSize + size > imageSize) {
				LOGE("The directory at sector {} is damaged", sector);
				return false;
			}
			Array<std::uint8_t> table{NoInit, size};
			if (!ReadRange(stream, std::uint64_t(sector) * SectorSize, table.data(), size)) {
				LOGE("Cannot read the directory at sector {}", sector);
				return false;
			}
			// An empty directory has only the padding
			if (size < EntryHeaderSize || ReadU16LE(table.data()) == 0xFFFF) {
				return true;
			}

			// The branches are followed from the first entry, each of them can be reached only once
			Array<bool> visited{ValueInit, size / EntryAlignment + 1};
			SmallVector<std::uint32_t, 0> pending;
			pending.push_back(0);
			while (!pending.empty()) {
				const std::uint32_t offset = pending.back();
				pending.pop_back();
				if (offset + EntryHeaderSize > size || visited[offset / EntryAlignment]) {
					LOGE("The directory at sector {} is damaged", sector);
					return false;
				}
				visited[offset / EntryAlignment] = true;

				const std::uint8_t* entry = table.data() + offset;
				const std::uint32_t nameLength = entry[13];
				if (nameLength == 0 || offset + EntryHeaderSize + nameLength > size) {
					LOGE("The directory at sector {} is damaged", sector);
					return false;
				}
				for (std::uint32_t branch : { std::uint32_t(ReadU16LE(entry + 2)), std::uint32_t(ReadU16LE(entry)) }) {
					if (branch != 0) {
						pending.push_back(branch * EntryAlignment);
					}
				}

				auto& node = parent.Children.emplace_back(std::make_unique<Node>());
				node->Name = String(reinterpret_cast<const char*>(entry + EntryHeaderSize), nameLength);
				node->Attributes = entry[12];
				node->SourceSector = ReadU32LE(entry + 4);
				node->Size = ReadU32LE(entry + 8);
				if (node->IsDirectory()) {
					// What is going to be replaced doesn't have to be read
					const bool replaced = (depth == 0 && StringUtils::equalsIgnoreCase(node->Name, ContentDirectoryName));
					if (!replaced && !ReadDirectory(stream, *node, node->SourceSector, node->Size, depth + 1)) {
						return false;
					}
				} else if (std::uint64_t(node->SourceSector) * SectorSize + node->Size > imageSize) {
					LOGE("\"{}\" is not whole in the image", node->Name);
					return false;
				}
			}
			return true;
		}

		/** @brief Adds everything in a directory of the file system, except for what isn't put on a disc */
		bool AddDirectoryFromDisk(Node& parent, StringView hostPath, bool isTopLevel)
		{
			for (auto item : fs::Directory(hostPath)) {
				StringView itemName = fs::GetFileName(item);
				const bool isDirectory = fs::DirectoryExists(item);
				// The build for the Xbox has no level editor
				if (ContentFilter::IsLeftOut(itemName, isDirectory, isTopLevel, false)) {
					continue;
				}
				if (itemName.size() > MaxNameLength) {
					LOGE("Cannot put \"{}\" on the disc, its name is too long", item);
					return false;
				}

				auto& node = parent.Children.emplace_back(std::make_unique<Node>());
				node->Name = itemName;
				if (isDirectory) {
					node->Attributes = AttributeDirectory;
					if (!AddDirectoryFromDisk(*node, item, false)) {
						return false;
					}
					continue;
				}

				const std::int64_t size = fs::GetFileSize(item);
				if (size < 0 || size > std::int64_t(UINT32_MAX)) {
					LOGE("Cannot put \"{}\" on the disc, it is unreadable or larger than 4 GB", item);
					return false;
				}
				node->Attributes = AttributeArchive;
				node->HostPath = item;
				node->Size = std::uint32_t(size);
			}
			return true;
		}

		/** @brief Makes a balanced tree of a sorted range of entries and assigns their places in the table */
		const Node* BuildTree(ArrayView<const std::unique_ptr<Node>> nodes, std::uint32_t& tableSize)
		{
			if (nodes.empty()) {
				return nullptr;
			}
			const std::size_t middle = nodes.size() / 2;
			Node* node = nodes[middle].get();

			std::uint32_t entrySize = EntryHeaderSize + std::uint32_t(node->Name.size());
			entrySize = (entrySize + EntryAlignment - 1) / EntryAlignment * EntryAlignment;
			// An entry can't continue in the next sector
			if (tableSize / SectorSize != (tableSize + entrySize - 1) / SectorSize) {
				tableSize = SectorsFor(tableSize) * SectorSize;
			}
			node->EntryOffset = tableSize;
			tableSize += entrySize;

			node->Left = BuildTree(nodes.prefix(middle), tableSize);
			node->Right = BuildTree(nodes.exceptPrefix(middle + 1), tableSize);
			return node;
		}

		/** @brief Assigns sectors to a directory, its files and everything below it, in the order they are written in */
		bool LayOutDirectory(Node& directory, std::uint64_t& sector)
		{
			std::sort(directory.Children.begin(), directory.Children.end(), [](const std::unique_ptr<Node>& a, const std::unique_ptr<Node>& b) {
				return (CompareNames(a->Name, b->Name) < 0);
			});
			for (std::size_t i = 1; i < directory.Children.size(); i++) {
				if (CompareNames(directory.Children[i - 1]->Name, directory.Children[i]->Name) == 0) {
					LOGE("Cannot put both \"{}\" and \"{}\" on the disc, names that differ only in case name the same file there",
						directory.Children[i - 1]->Name, directory.Children[i]->Name);
					return false;
				}
			}

			std::uint32_t tableSize = 0;
			BuildTree(arrayView(directory.Children.data(), directory.Children.size()), tableSize);
			// An empty directory has a sector as well, with nothing but the padding
			directory.Size = std::max(SectorsFor(tableSize), 1u) * SectorSize;
			if (directory.Size > MaxDirectorySize) {
				LOGE("There are too many files in \"{}\"", directory.Name);
				return false;
			}
			directory.Sector = std::uint32_t(sector);
			sector += directory.Size / SectorSize;

			for (auto& child : directory.Children) {
				if (!child->IsDirectory()) {
					child->Sector = std::uint32_t(sector);
					sector += SectorsFor(child->Size);
				}
			}
			for (auto& child : directory.Children) {
				if (child->IsDirectory() && !LayOutDirectory(*child, sector)) {
					return false;
				}
			}
			if (sector > UINT32_MAX) {
				LOGE("The content is too large for a disc");
				return false;
			}
			return true;
		}

		/** @brief Writes the image from its beginning to its end, the web version can't go back in it */
		class ImageWriter
		{
		public:
			ImageWriter(Stream& source, Stream& target)
				: _source(source), _target(target), _buffer(NoInit, BufferSize), _used(0), _position(0) {}

			bool Write(const std::uint8_t* data, std::uint64_t size)
			{
				_position += size;
				while (size > 0) {
					const std::size_t chunk = std::size_t(std::min<std::uint64_t>(size, BufferSize - _used));
					std::memcpy(_buffer.data() + _used, data, chunk);
					_used += chunk;
					data += chunk;
					size -= chunk;
					if (_used == BufferSize && !Flush()) {
						return false;
					}
				}
				return true;
			}

			/** @brief Fills the image with zeros up to a sector */
			bool PadTo(std::uint32_t sector)
			{
				static const std::uint8_t zeros[SectorSize] {};
				const std::uint64_t end = std::uint64_t(sector) * SectorSize;
				while (_position < end) {
					if (!Write(zeros, std::min<std::uint64_t>(end - _position, SectorSize))) {
						return false;
					}
				}
				return (_position == end);
			}

			bool WriteDirectory(const Node& directory)
			{
				Array<std::uint8_t> table{DirectInit, directory.Size, PaddingByte};
				for (const auto& child : directory.Children) {
					std::uint8_t* entry = table.data() + child->EntryOffset;
					WriteU16LE(entry, child->Left != nullptr ? child->Left->EntryOffset / EntryAlignment : 0);
					WriteU16LE(entry + 2, child->Right != nullptr ? child->Right->EntryOffset / EntryAlignment : 0);
					WriteU32LE(entry + 4, child->Sector);
					WriteU32LE(entry + 8, child->Size);
					entry[12] = child->Attributes;
					entry[13] = std::uint8_t(child->Name.size());
					std::memcpy(entry + EntryHeaderSize, child->Name.data(), child->Name.size());
				}
				if (!PadTo(directory.Sector) || !Write(table.data(), table.size())) {
					return false;
				}

				for (const auto& child : directory.Children) {
					if (!child->IsDirectory() && !WriteFile(*child)) {
						return false;
					}
				}
				for (const auto& child : directory.Children) {
					if (child->IsDirectory() && !WriteDirectory(*child)) {
						return false;
					}
				}
				return true;
			}

			bool Flush()
			{
				const bool success = (_target.Write(_buffer.data(), std::int64_t(_used)) == std::int64_t(_used));
				_used = 0;
				return success;
			}

		private:
			static constexpr std::size_t BufferSize = 1024 * 1024;

			Stream& _source;
			Stream& _target;
			Array<std::uint8_t> _buffer;
			std::size_t _used;
			std::uint64_t _position;

			bool WriteFile(const Node& file)
			{
				if (!PadTo(file.Sector)) {
					return false;
				}

				std::unique_ptr<Stream> hostFile;
				Stream* stream = &_source;
				if (!file.HostPath.empty()) {
					hostFile = fs::Open(file.HostPath, FileAccess::Read);
					stream = hostFile.get();
				} else {
					_source.Seek(std::int64_t(file.SourceSector) * SectorSize, SeekOrigin::Begin);
				}

				Array<std::uint8_t> chunk{NoInit, std::size_t(std::min<std::uint64_t>(file.Size, BufferSize))};
				std::uint32_t left = file.Size;
				while (left > 0) {
					const std::uint32_t size = std::uint32_t(std::min<std::uint64_t>(left, chunk.size()));
					if (!stream->IsValid() || stream->Read(chunk.data(), size) != std::int64_t(size)) {
						LOGE("Cannot read \"{}\"", file.HostPath.empty() ? file.Name : file.HostPath);
						return false;
					}
					if (!Write(chunk.data(), size)) {
						return false;
					}
					left -= size;
				}
				return true;
			}
		};
	}

	bool XboxDiscImage::IsXboxImage(StringView path)
	{
		auto s = fs::Open(path, FileAccess::Read);
		std::uint8_t descriptor[SectorSize];
		return (s->IsValid() && ReadDescriptor(*s, descriptor));
	}

	bool XboxDiscImage::SwapContent(StringView sourcePath, StringView targetPath, StringView contentPath)
	{
		if (!fs::DirectoryExists(contentPath)) {
			LOGE("Content directory \"{}\" does not exist", contentPath);
			return false;
		}

		auto source = fs::Open(sourcePath, FileAccess::Read);
		if (!source->IsValid()) {
			LOGE("Cannot open \"{}\"", sourcePath);
			return false;
		}

		// Everything up to the descriptor, with it included, is taken over
		Array<std::uint8_t> header{NoInit, (DescriptorSector + 1) * SectorSize};
		std::uint8_t* descriptor = header.data() + DescriptorSector * SectorSize;
		if (!ReadDescriptor(*source, descriptor) || !ReadRange(*source, 0, header.data(), std::uint32_t(header.size()))) {
			LOGE("\"{}\" is not a disc image of the Xbox", sourcePath);
			return false;
		}

		Node root;
		root.Attributes = AttributeDirectory;
		if (!ReadDirectory(*source, root, ReadU32LE(descriptor + DescriptorRootSectorField), ReadU32LE(descriptor + DescriptorRootSizeField), 0)) {
			return false;
		}

		Node* content = nullptr;
		bool hasExecutable = false;
		for (auto& child : root.Children) {
			if (child->IsDirectory() && StringUtils::equalsIgnoreCase(child->Name, ContentDirectoryName)) {
				content = child.get();
			} else if (!child->IsDirectory() && StringUtils::equalsIgnoreCase(child->Name, ExecutableName)) {
				hasExecutable = true;
			}
		}
		if (!hasExecutable) {
			LOGE("\"{}\" has no \"{}\", so there is no game on it", sourcePath, ExecutableName);
			return false;
		}
		if (content == nullptr) {
			LOGW("\"{}\" has no \"{}\" directory, so one is being added", sourcePath, ContentDirectoryName);
			content = root.Children.emplace_back(std::make_unique<Node>()).get();
			content->Name = ContentDirectoryName;
			content->Attributes = AttributeDirectory;
		}

		LOGI("Reading \"{}\"...", contentPath);
		if (!AddDirectoryFromDisk(*content, contentPath, true)) {
			return false;
		}

		std::uint64_t endSector = RootDirectorySector;
		if (!LayOutDirectory(root, endSector)) {
			return false;
		}
		constexpr std::uint32_t AlignmentSectors = ImageAlignment / SectorSize;
		const std::uint32_t sectorCount = std::uint32_t((endSector + AlignmentSectors - 1) / AlignmentSectors * AlignmentSectors);

		WriteU32LE(descriptor + DescriptorRootSectorField, root.Sector);
		WriteU32LE(descriptor + DescriptorRootSizeField, root.Size);
		if (std::memcmp(header.data() + IsoDescriptorOffset + 1, "CD001", 5) == 0) {
			WriteU32LE(header.data() + IsoVolumeSizeField, sectorCount);
			WriteU32BE(header.data() + IsoVolumeSizeField + 4, sectorCount);
		}

		// The image is written next to the one being read and only takes its place once it is complete
		const bool inPlace = (targetPath.empty() || targetPath == sourcePath);
		String writePath = (inPlace ? String(sourcePath + ".tmp"_s) : String(targetPath));
		LOGI("Writing \"{}\"...", inPlace ? sourcePath : targetPath);
		bool success;
		{
			auto target = fs::Open(writePath, FileAccess::Write);
			if (!target->IsValid()) {
				LOGE("Cannot open \"{}\" for writing", writePath);
				return false;
			}
			ImageWriter writer(*source, *target);
			success = (writer.Write(header.data(), header.size()) && writer.WriteDirectory(root) &&
				writer.PadTo(sectorCount) && writer.Flush());
		}
		if (!success) {
			LOGE("Cannot write \"{}\"", writePath);
			fs::RemoveFile(writePath);
			return false;
		}

		if (inPlace) {
			source->Dispose();
			if (!fs::Move(writePath, sourcePath)) {
				LOGE("Cannot replace \"{}\" with the image that was written to \"{}\"", sourcePath, writePath);
				return false;
			}
		}
		return true;
	}
}
