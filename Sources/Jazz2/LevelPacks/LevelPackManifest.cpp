#include "LevelPackManifest.h"

#if defined(WITH_LEVEL_PACKS)

#include "../Utils/JsonFile.h"

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>

#include <iterator>

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::Json;
using namespace Jazz2::Utils;

namespace Jazz2::LevelPacks
{
	namespace
	{
		constexpr std::int64_t MaxManifestSize = 16 * 1024 * 1024;

		static const StringView FileKindNames[] = {
			"Other"_s, "Level"_s, "TileSet"_s, "Episode"_s, "Script"_s, "Music"_s
		};

		LevelPackFileKind ParseFileKind(StringView name)
		{
			for (std::size_t i = 0; i < std::size(FileKindNames); i++) {
				if (name == FileKindNames[i]) {
					return LevelPackFileKind(i);
				}
			}
			return LevelPackFileKind::Other;
		}
	}

	bool LevelPackManifest::Read(StringView path)
	{
		JsonDocument document;
		if (JsonFile::Read(path, document, MaxManifestSize, "Level pack"_s) != JsonFile::ReadResult::Ok) {
			return false;
		}
		JsonElement doc = document;
		if (doc.GetInt32("Version"_s, 0) != FormatVersion) {
			LOGW("Level pack \"{}\" has an unsupported version", path);
			return false;
		}

		Id = doc.GetString("Id"_s);
		if (Id.empty()) {
			return false;
		}
		Source = doc.GetString("Source"_s);
		Title = doc.GetString("Title"_s);
		Authors = doc.GetString("Authors"_s);
		Description = doc.GetString("Description"_s);
		Version = doc.GetString("PackVersion"_s);
		ArchiveName = doc.GetString("ArchiveName"_s);
		ArchiveSha256 = doc.GetString("ArchiveSha256"_s);
		InstalledAt = doc.GetInt64("InstalledAt"_s);
		CacheVersion = doc.GetUInt32("CacheVersion"_s, 0);

		Files.clear();
		JsonElement files = doc["Files"_s];
		if (files.IsArray()) {
			for (JsonElement item : files.GetElements()) {
				LevelPackFile& file = Files.emplace_back();
				file.Name = item.GetString("Name"_s);
				file.Key = item.GetString("Key"_s);
				file.Sha256 = item.GetString("Sha256"_s);
				file.Size = item.GetUInt64("Size"_s);
				file.Kind = ParseFileKind(item.GetString("Kind"_s));
				if (file.Name.empty()) {
					Files.pop_back();
				}
			}
		}

		Levels.clear();
		JsonElement levels = doc["Levels"_s];
		if (levels.IsArray()) {
			for (JsonElement item : levels.GetElements()) {
				LevelPackLevel& level = Levels.emplace_back();
				level.Name = item.GetString("Name"_s);
				level.DisplayName = item.GetString("DisplayName"_s);
				if (level.Name.empty()) {
					Levels.pop_back();
				}
			}
		}

		Episodes.clear();
		JsonElement episodes = doc["Episodes"_s];
		if (episodes.IsArray()) {
			for (JsonElement item : episodes.GetElements()) {
				LevelPackEpisode& episode = Episodes.emplace_back();
				episode.Name = item.GetString("Name"_s);
				episode.DisplayName = item.GetString("DisplayName"_s);
				episode.FirstLevel = item.GetString("FirstLevel"_s);
				if (episode.Name.empty()) {
					Episodes.pop_back();
				}
			}
		}

		MissingAssets.clear();
		JsonElement missing = doc["MissingAssets"_s];
		if (missing.IsArray()) {
			for (JsonElement item : missing.GetElements()) {
				StringView name = item.AsString();
				if (!name.empty()) {
					MissingAssets.push_back(name);
				}
			}
		}
		return true;
	}

	bool LevelPackManifest::Write(StringView path) const
	{
		JsonValue doc = JsonValue::MakeObject();
		doc.Set("Version"_s, FormatVersion);
		doc.Set("Id"_s, Id);
		doc.Set("Source"_s, Source);
		doc.Set("Title"_s, Title);
		doc.Set("Authors"_s, Authors);
		doc.Set("Description"_s, Description);
		doc.Set("PackVersion"_s, Version);
		doc.Set("ArchiveName"_s, ArchiveName);
		doc.Set("ArchiveSha256"_s, ArchiveSha256);
		doc.Set("InstalledAt"_s, InstalledAt);
		doc.Set("CacheVersion"_s, CacheVersion);

		JsonValue files = JsonValue::MakeArray();
		for (const LevelPackFile& file : Files) {
			JsonValue item = JsonValue::MakeObject();
			item.Set("Name"_s, file.Name);
			item.Set("Key"_s, file.Key);
			item.Set("Sha256"_s, file.Sha256);
			item.Set("Size"_s, file.Size);
			item.Set("Kind"_s, FileKindNames[std::size_t(file.Kind)]);
			files.Append(Death::move(item));
		}
		doc.Set("Files"_s, Death::move(files));

		JsonValue levels = JsonValue::MakeArray();
		for (const LevelPackLevel& level : Levels) {
			JsonValue item = JsonValue::MakeObject();
			item.Set("Name"_s, level.Name);
			item.Set("DisplayName"_s, level.DisplayName);
			levels.Append(Death::move(item));
		}
		doc.Set("Levels"_s, Death::move(levels));

		JsonValue episodes = JsonValue::MakeArray();
		for (const LevelPackEpisode& episode : Episodes) {
			JsonValue item = JsonValue::MakeObject();
			item.Set("Name"_s, episode.Name);
			item.Set("DisplayName"_s, episode.DisplayName);
			item.Set("FirstLevel"_s, episode.FirstLevel);
			episodes.Append(Death::move(item));
		}
		doc.Set("Episodes"_s, Death::move(episodes));

		JsonValue missing = JsonValue::MakeArray();
		for (const String& name : MissingAssets) {
			missing.Append(name);
		}
		doc.Set("MissingAssets"_s, Death::move(missing));

		return JsonFile::Write(path, doc);
	}

	String LevelPackManifest::GetEpisodePrefix() const
	{
		return String("+"_s + Id);
	}

	std::uint64_t LevelPackManifest::GetTotalSize() const
	{
		std::uint64_t size = 0;
		for (const LevelPackFile& file : Files) {
			size += file.Size;
		}
		return size;
	}

	std::uint32_t LevelPackManifest::GetMutatorCount() const
	{
		std::uint32_t count = 0;
		for (const LevelPackFile& file : Files) {
			count += (file.Name.hasSuffix(".mut"_s) ? 1 : 0);
		}
		return count;
	}

	const LevelPackFile* LevelPackManifest::FindFile(StringView name) const
	{
		for (const LevelPackFile& file : Files) {
			if (StringUtils::equalsIgnoreCase(file.Name, name)) {
				return &file;
			}
		}
		return nullptr;
	}
}

#endif
