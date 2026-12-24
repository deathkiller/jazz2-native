#include "PlaylistPresets.h"

#if defined(WITH_MULTIPLAYER)

#include "ServerConfigDraft.h"
#include "../PreferencesCache.h"
#include "../Utils/JsonFile.h"
#include "../../nCine/Base/Algorithms.h"

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <IO/FileSystem.h>

using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr std::int64_t MaxFileSize = 16 * 1024 * 1024;

		bool ReadContent(StringView path, Json::Value& content)
		{
			Json::Value source;
			if (Utils::JsonFile::Read(path, source, MaxFileSize, "Saved playlist"_s) != Utils::JsonFile::ReadResult::Ok ||
				!ServerConfigChange::IsValueValid(ServerConfigDraft::Playlist, source["Playlist"])) {
				return false;
			}
			content = Json::Value(Json::objectValue);
			content["Playlist"] = source["Playlist"];
			if (source["RandomizePlaylist"].isBool()) {
				content["RandomizePlaylist"] = source["RandomizePlaylist"];
			}
			return true;
		}
	}

	bool PlaylistPresets::IsValidName(StringView name)
	{
		static constexpr StringView ReservedNames[] = { "con"_s, "prn"_s, "aux"_s, "nul"_s, "com"_s, "lpt"_s };

		if (name.empty() || name.size() > MaxNameLength || name[0] == ' ' || name[0] == '.' || name.back() == ' ' || name.back() == '.') {
			return false;
		}
		for (char c : name) {
			if (std::uint8_t(c) < 0x20 || c == 0x7F || "<>:\"/\\|?*"_s.contains(c)) {
				return false;
			}
		}
		// Devices of Windows, with a number or without it, and with any extension
		String base = StringUtils::lowercase(name.partition('.')[0]);
		for (StringView reservedName : ReservedNames) {
			if (base == reservedName || (base.size() == 4 && base.hasPrefix(reservedName) && base[3] >= '0' && base[3] <= '9')) {
				return false;
			}
		}
		return true;
	}

	String PlaylistPresets::GetPath(StringView name)
	{
		return "Playlists/"_s + name + ".json"_s;
	}

	String PlaylistPresets::GetFullPath(StringView name)
	{
		return fs::CombinePath({ PreferencesCache::GetDirectory(), "Playlists"_s, String(name + ".json"_s) });
	}

	void PlaylistPresets::GetAll(SmallVectorImpl<AdminPreset>& presets)
	{
		presets.clear();
		for (auto item : fs::Directory(fs::CombinePath(PreferencesCache::GetDirectory(), "Playlists"_s), fs::EnumerationOptions::SkipDirectories)) {
			StringView name = fs::GetFileNameWithoutExtension(item);
			Json::Value content;
			if (fs::GetExtension(item) != "json"_s || !IsValidName(name) || !ReadContent(item, content)) {
				continue;
			}
			presets.push_back(AdminPreset{ name, content["Playlist"].size(), false });
		}
		nCine::sort(presets.begin(), presets.end(), [](const AdminPreset& a, const AdminPreset& b) {
			return (StringUtils::lowercase(a.Name) < StringUtils::lowercase(b.Name));
		});
	}

	AdminActionResult PlaylistPresets::Load(StringView name, Json::Value& content)
	{
		if (!IsValidName(name)) {
			return AdminActionResult::Invalid;
		}
		String path = GetFullPath(name);
		return (!fs::FileExists(path) ? AdminActionResult::NotFound : ReadContent(path, content) ? AdminActionResult::Success : AdminActionResult::Invalid);
	}

	AdminActionResult PlaylistPresets::Save(StringView name, const Json::Value& content, bool replaces)
	{
		if (!IsValidName(name) || !content.isObject() || !ServerConfigChange::IsValueValid(ServerConfigDraft::Playlist, content["Playlist"]) || content["Playlist"].empty()) {
			return AdminActionResult::Invalid;
		}
		String path = GetFullPath(name);
		if (fs::FileExists(path)) {
			if (!replaces) {
				return AdminActionResult::AlreadyExists;
			}
		} else {
			std::size_t count = 0;
			for (auto item : fs::Directory(fs::GetDirectoryName(path), fs::EnumerationOptions::SkipDirectories)) {
				count += (fs::GetExtension(item) == "json"_s ? 1 : 0);
			}
			if (count >= MaxCount) {
				return AdminActionResult::Unavailable;
			}
		}

		Json::Value target(Json::objectValue);
		target["Playlist"] = content["Playlist"];
		if (content["RandomizePlaylist"].isBool()) {
			target["RandomizePlaylist"] = content["RandomizePlaylist"];
		}
		fs::CreateDirectories(fs::GetDirectoryName(path));
		return (Utils::JsonFile::Write(path, target) ? AdminActionResult::Success : AdminActionResult::NotSaved);
	}

	AdminActionResult PlaylistPresets::Rename(StringView name, StringView newName)
	{
		if (!IsValidName(name) || !IsValidName(newName)) {
			return AdminActionResult::Invalid;
		}
		String path = GetFullPath(name), newPath = GetFullPath(newName);
		if (!fs::FileExists(path)) {
			return AdminActionResult::NotFound;
		}
		if (fs::FileExists(newPath)) {
			// Only the letter case can change too, unless the file system tells both names apart and has both files
			bool hasPrevious = false, hasNew = false;
			for (auto item : fs::Directory(fs::GetDirectoryName(path), fs::EnumerationOptions::SkipDirectories)) {
				if (fs::GetExtension(item) == "json"_s) {
					hasPrevious |= (fs::GetFileNameWithoutExtension(item) == name);
					hasNew |= (fs::GetFileNameWithoutExtension(item) == newName);
				}
			}
			if (StringUtils::lowercase(name) != StringUtils::lowercase(newName) || (name != newName && hasPrevious && hasNew)) {
				return AdminActionResult::AlreadyExists;
			}
		}
		return (fs::Move(path, newPath) ? AdminActionResult::Success : AdminActionResult::NotSaved);
	}

	AdminActionResult PlaylistPresets::Remove(StringView name)
	{
		if (!IsValidName(name)) {
			return AdminActionResult::Invalid;
		}
		String path = GetFullPath(name);
		if (!fs::FileExists(path)) {
			return AdminActionResult::NotFound;
		}
		return (fs::RemoveFile(path) ? AdminActionResult::Success : AdminActionResult::NotSaved);
	}
}

#endif
