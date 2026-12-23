#include "LevelCatalog.h"

#if defined(WITH_MULTIPLAYER)

#include "../ContentResolver.h"
#include "../Formats/LevelFile.h"
#include "../Formats/LevelPreview.h"
#include "../UI/Font.h"
#include "../../nCine/Base/Algorithms.h"
#include "../../nCine/Base/Clock.h"
#include "../../nCine/Base/HashMap.h"
#include "../../nCine/Base/TimeStamp.h"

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
	LevelCatalog::LevelCatalog()
		: _readMs(0), _isRunning(false), _isDone(false), _isCancelled(false)
	{
	}

	LevelCatalog::~LevelCatalog()
	{
		_isCancelled = true;
#if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
		_thread.Join();
#endif
	}

	bool LevelCatalog::TryGet(String& text)
	{
		// Levels can be added while the server runs
		constexpr std::uint64_t MaxAgeMs = 60 * 1000;

		std::uint64_t nowMs = TimeStamp::Now().GetTicks() * 1000 / nCine::clock().GetFrequency();
		if (_isRunning && _isDone.load(std::memory_order_acquire)) {
#if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
			_thread.Join();
#endif
			_isRunning = false;
			_readMs = nowMs;
		}
		if (!_isRunning && (_readMs == 0 || nowMs - _readMs > MaxAgeMs)) {
			auto& resolver = ContentResolver::Get();
			_paths.clear();
			// The first file with a name wins, the same way as when it's loaded
			for (StringView path : { resolver.GetUserContentPath(), resolver.GetContentPath(), resolver.GetCachePath() }) {
				if (!path.empty()) {
					_paths.push_back(path);
				}
			}
#if defined(WITH_LEVEL_PACKS)
			_paths.push_back(resolver.GetLevelPacksCachePath());
#endif
			_isDone = false;
#if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
			_isRunning = true;
			_thread = Death::Threading::Thread([](void* arg) {
				static_cast<LevelCatalog*>(arg)->Read();
			}, this);
#else
			Read();
			_readMs = nowMs;
#endif
		}
		if (_isRunning) {
			return false;
		}
		text = _text;
		return true;
	}

	String LevelCatalog::CleanTitle(StringView title)
	{
		String result = UI::Font::StripFormatting(title);
		for (char& c : result) {
			if (std::uint8_t(c) < 0x20) {
				c = ' ';
			}
		}
		return result;
	}

	bool LevelCatalog::TryGetInfo(StringView levelName, AdminLevelInfo& info)
	{
		auto& resolver = ContentResolver::Get();
		// It also refuses names that lead elsewhere
		if (!resolver.LevelExists(levelName)) {
			return false;
		}
		String path = resolver.FindContentFile(fs::CombinePath("Episodes"_s, String(fs::ToNativeSeparators(levelName) + ".j2l"_s)));
		Formats::LevelProperties properties;
		SmallVector<std::uint8_t, 0> preview;
		if (!Formats::LevelPreview::ReadData(path, properties, preview)) {
			return false;
		}
		info.Title = CleanTitle(properties.DisplayName);
		info.Author = CleanTitle(properties.Author);
		info.TileSet = properties.DefaultTileSet;
		info.Music = properties.Music;
		info.NextLevel = properties.NextLevel;
		String scriptPath = fs::FindPathCaseInsensitive(String(path.exceptSuffix(".j2l"_s.size()) + ".j2as"_s));
		if (fs::IsReadableFile(scriptPath)) {
			info.Script = fs::GetFileName(scriptPath);
		}
		info.Preview = String(reinterpret_cast<const char*>(preview.data()), preview.size());
		return true;
	}

	void LevelCatalog::SortLevels(SmallVectorImpl<FoundLevel>& levels, const nCine::HashMap<String, String>& firstLevels)
	{
		constexpr std::uint32_t NotReached = UINT32_MAX;

		nCine::HashMap<String, std::size_t> indices;
		for (std::size_t i = 0; i < levels.size(); i++) {
			levels[i].Order = NotReached;
			indices.emplace(StringUtils::lowercase(levels[i].Level.Name), i);
		}
		// Next levels are written with their episode, or without it if it's the same one
		auto find = [&](StringView episode, StringView name) {
			if (name.empty() || name[0] == ':') {
				return levels.size();
			}
			auto it = indices.find(StringUtils::lowercase(name.contains('/') ? String(name) : String(episode + name)));
			return (it != indices.end() && levels[it->second].Level.Name.hasPrefix(episode) ? it->second : levels.size());
		};

		for (const auto& [episode, firstLevel] : firstLevels) {
			std::uint32_t order = 0;
			SmallVector<std::size_t, 0> path;
			for (std::size_t i = find(episode, firstLevel); i < levels.size() && levels[i].Order == NotReached; i = find(episode, levels[i].NextLevel)) {
				if (path.empty()) {
					levels[i].Level.Flags |= AdminLevel::FirstFlag;
				}
				levels[i].Order = 0;
				path.push_back(i);
			}
			// Secret and bonus levels come after the level that leads to them, until they return to the path
			for (std::size_t main : path) {
				levels[main].Order = order++;
				for (const String* side : { &levels[main].SecretLevel, &levels[main].BonusLevel }) {
					for (std::size_t i = find(episode, *side); i < levels.size() && levels[i].Order == NotReached; i = find(episode, levels[i].NextLevel)) {
						levels[i].Order = order++;
					}
				}
			}
		}

		nCine::sort(levels.begin(), levels.end(), [](const FoundLevel& a, const FoundLevel& b) {
			// Levels of an episode follow it
			StringView episodeA = a.Level.Name.prefix(a.Level.Name.find('/').end()), episodeB = b.Level.Name.prefix(b.Level.Name.find('/').end());
			if (episodeA != episodeB) {
				return (episodeA < episodeB);
			}
			if (a.Level.IsEpisode() != b.Level.IsEpisode()) {
				return a.Level.IsEpisode();
			}
			return (a.Order != b.Order ? a.Order < b.Order : a.Level.Name < b.Level.Name);
		});
	}

	void LevelCatalog::Read()
	{
		SmallVector<FoundLevel, 0> levels;
		nCine::HashMap<String, bool> foundLevels;
		// Episodes with a slash and the levels they begin with
		nCine::HashMap<String, String> firstLevels;
		for (const String& path : _paths) {
			for (auto episode : fs::Directory(fs::CombinePath(path, "Episodes"_s), fs::EnumerationOptions::SkipFiles)) {
				StringView episodeName = fs::GetFileName(episode);
				// Scripts are next to the levels, found by the way
				nCine::HashMap<String, bool> scripts;
				std::size_t firstIndex = levels.size();
				for (auto item : fs::Directory(episode, fs::EnumerationOptions::SkipDirectories)) {
					if (_isCancelled.load(std::memory_order_relaxed)) {
						return;
					}
					auto extension = fs::GetExtension(item);
					if (extension == "j2as"_s) {
						scripts.try_emplace(StringUtils::lowercase(fs::GetFileNameWithoutExtension(item)), true);
						continue;
					}
					if (extension != "j2l"_s) {
						continue;
					}
					FoundLevel found;
					AdminLevel& level = found.Level;
					level.Flags = 0;
					level.Name = episodeName + "/"_s + fs::GetFileNameWithoutExtension(item);
					if (!foundLevels.try_emplace(level.Name, true).second) {
						continue;
					}
					auto s = fs::Open(item, FileAccess::Read);
					Formats::LevelHeader header;
					if (!s->IsValid() || !Formats::LevelFile::ReadHeader(*s, header)) {
						continue;
					}
					// The title comes first, so nothing else has to be read
					Formats::LevelReader reader(*s, header);
					Formats::LevelProperties properties;
					reader.ReadProperties(properties);
					level.Title = CleanTitle(properties.DisplayName);
					found.NextLevel = properties.NextLevel;
					found.SecretLevel = properties.SecretLevel;
					found.BonusLevel = properties.BonusLevel;
					levels.push_back(Death::move(found));
				}
				for (std::size_t i = firstIndex; i < levels.size(); i++) {
					if (scripts.contains(StringUtils::lowercase(StringView(levels[i].Level.Name).exceptPrefix(episodeName.size() + 1)))) {
						levels[i].Level.Flags |= AdminLevel::ScriptFlag;
					}
				}
			}
			for (auto item : fs::Directory(fs::CombinePath(path, "Episodes"_s), fs::EnumerationOptions::SkipDirectories)) {
				if (_isCancelled.load(std::memory_order_relaxed)) {
					return;
				}
				if (fs::GetExtension(item) != "j2e"_s) {
					continue;
				}
				// The images would be loaded as textures, which only the main thread can do
				auto episode = ContentResolver::Get().GetEpisodeByPath(item, false);
				if (episode && foundLevels.try_emplace(String(episode->Name + "/"_s), true).second) {
					String name = String(episode->Name + "/"_s);
					levels.push_back(FoundLevel{ AdminLevel{ name, CleanTitle(episode->DisplayName), 0 }, {}, {}, {}, 0 });
					firstLevels.try_emplace(name, episode->FirstLevel);
				}
			}
		}
#if defined(WITH_LEVEL_PACKS)
		for (const auto& pack : LevelPacks::LevelPackLibrary::Get().GetPacks()) {
			String name = String(pack->GetEpisodePrefix() + "/"_s);
			if (foundLevels.try_emplace(name, true).second) {
				levels.push_back(FoundLevel{ AdminLevel{ name, CleanTitle(pack->Title), 0 }, {}, {}, {}, 0 });
			}
		}
#endif
		SortLevels(levels, firstLevels);
		SmallVector<AdminLevel, 0> sorted;
		for (FoundLevel& level : levels) {
			sorted.push_back(Death::move(level.Level));
		}
		_text = AdminLevel::ToText(sorted);
		_isDone.store(true, std::memory_order_release);
	}
}

#endif
