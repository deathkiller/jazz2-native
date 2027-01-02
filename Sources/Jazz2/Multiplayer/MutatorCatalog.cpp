#include "MutatorCatalog.h"

#if defined(WITH_MULTIPLAYER)

#include "../ContentResolver.h"
#include "../Formats/LevelFile.h"
#include "../../nCine/Base/Algorithms.h"

#if defined(WITH_LEVEL_PACKS)
#	include "../LevelPacks/LevelPackLibrary.h"
#endif

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <IO/FileSystem.h>

using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr StringView AssetPrefix = "~Mutators/"_s;

		// Where mutators are on this machine, the first one wins
		SmallVector<String, 3> GetDirectories()
		{
			auto& resolver = ContentResolver::Get();
			SmallVector<String, 3> result;
			for (StringView path : { resolver.GetUserContentPath(), resolver.GetContentPath() }) {
				if (!path.empty()) {
					result.push_back(fs::CombinePath(path, MutatorCatalog::DirectoryName));
				}
			}
			if (!resolver.GetSourcePath().empty()) {
				result.push_back(resolver.GetSourcePath());
			}
			return result;
		}

		// The item of a list for the mutator, enabled or disabled
		const String* Find(ArrayView<const String> names, StringView name)
		{
			for (const String& item : names) {
				if (MutatorCatalog::IsSame(MutatorCatalog::GetEnabledName(item), MutatorCatalog::GetEnabledName(name))) {
					return &item;
				}
			}
			return nullptr;
		}
	}

	String MutatorCatalog::GetDisabledName(StringView name)
	{
		constexpr char Prefix[] = { DisabledPrefix, '\0' };
		return String(StringView(Prefix, 1) + GetEnabledName(name));
	}

	String MutatorCatalog::NormalizeName(StringView name)
	{
		name = name.trimmed();
		bool isDisabled = IsDisabled(name);
		if (isDisabled) {
			name = name.exceptPrefix(1).trimmed();
		}
		String result = StringUtils::replaceAll(name, "\\"_s, "/"_s);
		if (result.empty() || result.size() > 200 || !Formats::LevelFile::IsSafeTileSetPath(result)) {
			return {};
		}
		for (char c : result) {
			if (std::uint8_t(c) < 0x20) {
				return {};
			}
		}
		if (!StringUtils::lowercase(result).hasSuffix(Extension)) {
			result = String(result + Extension);
		}
		return (isDisabled ? GetDisabledName(result) : result);
	}

	bool MutatorCatalog::IsSame(StringView a, StringView b)
	{
		return StringUtils::equalsIgnoreCase(a, b);
	}

	bool MutatorCatalog::AreSame(ArrayView<const String> a, ArrayView<const String> b)
	{
		if (a.size() != b.size()) {
			return false;
		}
		for (std::size_t i = 0; i < a.size(); i++) {
			if (!IsSame(a[i], b[i])) {
				return false;
			}
		}
		return true;
	}

	void MutatorCatalog::Combine(ArrayView<const String> inherited, ArrayView<const String> own, SmallVectorImpl<String>& result, bool withDisabled)
	{
		SmallVector<String, 0> combined;
		for (const String& name : inherited) {
			if (Find(combined, name) == nullptr) {
				const String* ownName = Find(own, name);
				bool isDisabled = IsDisabled(ownName != nullptr ? *ownName : name);
				combined.push_back(isDisabled ? GetDisabledName(name) : String(GetEnabledName(name)));
			}
		}
		for (const String& name : own) {
			if (Find(combined, name) == nullptr) {
				combined.push_back(name);
			}
		}
		result.clear();
		for (String& name : combined) {
			if (withDisabled || !IsDisabled(name)) {
				result.push_back(Death::move(name));
			}
		}
	}

	void MutatorCatalog::GetDifference(ArrayView<const String> inherited, ArrayView<const String> wanted, SmallVectorImpl<String>& own)
	{
		own.clear();
		for (const String& name : wanted) {
			const String* inheritedName = Find(inherited, name);
			if (inheritedName == nullptr || IsDisabled(*inheritedName) != IsDisabled(name)) {
				own.push_back(name);
			}
		}
		for (const String& name : inherited) {
			if (!IsDisabled(name) && Find(wanted, name) == nullptr) {
				own.push_back(GetDisabledName(name));
			}
		}
	}

	bool MutatorCatalog::TryFind(StringView name, String& fullPath, String& packPath)
	{
		packPath = {};
		String normalized = NormalizeName(name);
		if (normalized.empty() || IsDisabled(normalized)) {
			return false;
		}
#if defined(WITH_LEVEL_PACKS)
		auto& library = LevelPacks::LevelPackLibrary::Get();
		if (normalized.hasPrefix('+')) {
			fullPath = library.FindOriginalFile(normalized, fs::GetFileName(normalized));
			packPath = normalized;
			return (!fullPath.empty() && fs::IsReadableFile(fullPath));
		}
#endif
		for (const String& directory : GetDirectories()) {
			fullPath = fs::FindPathCaseInsensitive(fs::CombinePath(directory, fs::ToNativeSeparators(normalized)));
			if (!fullPath.empty() && fs::IsReadableFile(fullPath)) {
				return true;
			}
		}
#if defined(WITH_LEVEL_PACKS)
		if (!normalized.contains('/')) {
			for (const auto& pack : library.GetPacks()) {
				if (pack->FindFile(StringUtils::lowercase(normalized)) != nullptr) {
					packPath = String(pack->GetEpisodePrefix() + "/"_s + normalized);
					fullPath = library.FindOriginalFile(packPath, normalized);
					if (!fullPath.empty() && fs::IsReadableFile(fullPath)) {
						return true;
					}
				}
			}
			packPath = {};
		}
#endif
		return false;
	}

	void MutatorCatalog::ReadDescription(StringView fullPath, AdminMutator& mutator)
	{
		// The directives are at the beginning of the file
		constexpr std::int32_t MaxLength = 16 * 1024;

		auto s = fs::Open(fullPath, FileAccess::Read);
		if (!s->IsValid()) {
			return;
		}
		String content{NoInit, std::size_t(std::min<std::int64_t>(s->GetSize(), MaxLength))};
		std::int64_t size = s->Read(content.data(), std::int64_t(content.size()));
		StringView rest = content.prefix(std::size_t(std::max<std::int64_t>(size, 0)));
		while (!rest.empty()) {
			StringView end = rest.find('\n');
			StringView line = (end != nullptr ? rest.prefix(end.begin()) : rest).trimmed();
			rest = (end != nullptr ? rest.suffix(end.end()) : StringView());
			if (!line.hasPrefix("#pragma"_s)) {
				continue;
			}
			line = line.exceptPrefix(7).trimmed();
			String* target = (line.hasPrefix("name"_s) ? &mutator.Title : line.hasPrefix("description"_s) ? &mutator.Description : nullptr);
			StringView first = (target != nullptr ? line.findAny("\"'"_s) : StringView());
			if (first == nullptr) {
				continue;
			}
			StringView value = line.suffix(first.end());
			StringView last = value.findLast(first[0]);
			if (last == nullptr) {
				continue;
			}
			// Texts of JJ2+ aren't in UTF-8, whatever isn't a letter of English is left out
			String text = value.prefix(last.begin());
			std::size_t length = 0;
			for (std::size_t i = 0; i < text.size() && length < 500; i++) {
				if (std::uint8_t(text[i]) >= 0x20 && std::uint8_t(text[i]) < 0x7F) {
					text[length++] = text[i];
				}
			}
			*target = text.prefix(length);
		}
	}

	void MutatorCatalog::GetAll(SmallVectorImpl<AdminMutator>& mutators)
	{
		mutators.clear();
		auto contains = [&mutators](StringView name) {
			for (const AdminMutator& mutator : mutators) {
				if (IsSame(mutator.Name, name)) {
					return true;
				}
			}
			return false;
		};
		auto add = [&](StringView name, StringView fullPath, StringView source) {
			if (!contains(name) && mutators.size() < AdminSnapshot::MaxItems) {
				AdminMutator& mutator = mutators.emplace_back();
				mutator.Name = name;
				mutator.Source = source;
				ReadDescription(fullPath, mutator);
			}
		};
		auto isMutator = [](StringView path) { return (fs::GetExtension(path) == Extension.exceptPrefix(1)); };

		StringView sourcePath = ContentResolver::Get().GetSourcePath();
		for (const String& directory : GetDirectories()) {
			for (auto item : fs::Directory(directory, fs::EnumerationOptions::SkipDirectories)) {
				if (isMutator(item)) {
					add(fs::GetFileName(item), item, {});
				}
			}
			if (directory == sourcePath) {
				continue;
			}
			// Each can have a directory of its own with the files it needs
			for (auto subdirectory : fs::Directory(directory, fs::EnumerationOptions::SkipFiles)) {
				for (auto item : fs::Directory(subdirectory, fs::EnumerationOptions::SkipDirectories)) {
					if (isMutator(item)) {
						add(String(fs::GetFileName(subdirectory) + "/"_s + fs::GetFileName(item)), item, {});
					}
				}
			}
		}
		std::size_t ownCount = mutators.size();
#if defined(WITH_LEVEL_PACKS)
		auto& library = LevelPacks::LevelPackLibrary::Get();
		for (const auto& pack : library.GetPacks()) {
			for (const auto& file : pack->Files) {
				if (isMutator(file.Name)) {
					String name = String(pack->GetEpisodePrefix() + "/"_s + file.Name);
					add(name, library.FindOriginalFile(name, file.Name), pack->Title);
				}
			}
		}
#endif
		auto isLess = [](const AdminMutator& a, const AdminMutator& b) {
			return (StringUtils::lowercase(a.GetDisplayName()) < StringUtils::lowercase(b.GetDisplayName()));
		};
		nCine::sort(mutators.begin(), mutators.begin() + ownCount, isLess);
		nCine::sort(mutators.begin() + ownCount, mutators.end(), isLess);
	}

	String MutatorCatalog::GetAssetPath(StringView mutatorName, StringView fileName)
	{
		String name = StringUtils::replaceAll(fileName, "\\"_s, "/"_s);
		return String(AssetPrefix + StringUtils::lowercase(fs::GetFileNameWithoutExtension(mutatorName)) + "/"_s + name);
	}

	String MutatorCatalog::FindAsset(StringView assetPath)
	{
		if (!assetPath.hasPrefix(AssetPrefix) || !Formats::LevelFile::IsSafeTileSetPath(assetPath)) {
			return {};
		}
		auto parts = assetPath.exceptPrefix(AssetPrefix.size()).partition('/');
		if (parts[2].empty()) {
			return {};
		}
		for (const String& directory : GetDirectories()) {
			for (bool isInDirectory : { false, true }) {
				String path = fs::FindPathCaseInsensitive(fs::CombinePath(isInDirectory ? fs::CombinePath(directory, parts[0]) : directory, fs::ToNativeSeparators(parts[2])));
				if (!path.empty() && fs::IsReadableFile(path)) {
					return path;
				}
			}
		}
		return {};
	}
}

#endif
