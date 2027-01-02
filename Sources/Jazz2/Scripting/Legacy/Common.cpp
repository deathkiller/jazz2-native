#if defined(WITH_ANGELSCRIPT)

#include "Common.h"
#include "Internal.h"
#include "Player.h"

#include "../RegularExpression.h"
#include "../../LevelHandler.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/Base/Algorithms.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <IO/FileSystem.h>

#include <Containers/DateTime.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringStl.h>

using namespace Jazz2::Tiles;

namespace Jazz2::Scripting
{
	void Unimplemented(const char* sourceName)
	{
		const char* sectionName = nullptr;
		std::int32_t lineNumber = 0;
		auto ctx = asGetActiveContext();
		if (ctx != nullptr) {
			lineNumber = ctx->GetLineNumber(0, nullptr, &sectionName);
		}

		// Many of them are called every frame, each place in the script is reported only once
		static HashMap<std::uint64_t, bool> reported;
		std::uint64_t key = (std::uint64_t(reinterpret_cast<std::uintptr_t>(sourceName)) * 0x9E3779B97F4A7C15ull) ^
			(std::uint64_t(reinterpret_cast<std::uintptr_t>(sectionName)) * 0xC2B2AE3D27D4EB4Full) ^ std::uint32_t(lineNumber);
		if (!reported.emplace(key, true).second) {
			return;
		}

		if (ctx != nullptr) {
			LOGW("{} (called from \"{}:{}\")", sourceName, sectionName, lineNumber);
		} else {
			LOGW("{}", sourceName);
		}
	}

	// Opens a file requested by a script: tries the converted content first, then the original "Source" directory
	// (where a level's custom/original files live), so scripts can load files by their original name
	std::unique_ptr<Stream> OpenScriptFile(StringView path)
	{
		if (!IsScriptFileNameSafe(path)) {
			return nullptr;
		}

		auto& resolver = ContentResolver::Get();
		if (asGetActiveContext() != nullptr) {
			if (auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>()) {
				// A client of an online game loads the file the server offered
				String ownFile = owner->FindServerFile(path);
				// A level of a pack loads the files of its pack first, a mutator those next to it or of its pack
				if (ownFile.empty()) {
					ownFile = owner->FindModuleFile(path);
					owner->OfferLoadedFile(path, ownFile);
				}
				if (!ownFile.empty() && fs::IsReadableFile(ownFile)) {
					return fs::Open(ownFile, FileAccess::Read);
				}
			}
		}
		// A file that's only in "Source" isn't looked for in the content, the last place of it is opened without looking
		// and that logs an error for every file
		if (resolver.FindContentFile(path).empty()) {
			if (fs::IsReadableFile(fs::FindPathCaseInsensitive(fs::CombinePath(resolver.GetSourcePath(), path)))) {
				return resolver.OpenSourceFile(path);
			}
			if (asGetActiveContext() != nullptr) {
				if (auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>()) {
					String sharedFile = owner->FindSharedFile(path);
					if (!sharedFile.empty()) {
						return fs::Open(sharedFile, FileAccess::Read);
					}
				}
			}
		}
		auto s = resolver.OpenContentFile(path);
		if (s != nullptr && s->IsValid()) {
			return s;
		}
		return resolver.OpenSourceFile(path);
	}

	// A filename that came from a script has to stay inside the game's own data directory. `fs::CombinePath()`
	// normalizes nothing, so without this a downloaded level could read or overwrite any file the process can
	// open just by prefixing enough `..` segments.
	bool IsScriptFileNameSafe(StringView filename)
	{
		return Formats::LevelFile::IsSafeTileSetPath(filename);
	}

	// The table of JJ2 has 1024 entries, an angle is taken of it as it wraps round - a negative one a script passes as `uint`
	// would have no precision left as a float (the strings of puppets)
	float get_sinTable(std::uint32_t angle) {
		return sinf(float(angle & 1023) * fTwoPi / 1024.0f);
	};
	float get_cosTable(std::uint32_t angle) {
		return cosf(float(angle & 1023) * fTwoPi / 1024.0f);
	};
	std::uint32_t RandWord32() {
		return Random().Next();
	}
	std::uint64_t unixTimeSec() {
		return Containers::DateTime::UtcNow().ToUnixMilliseconds() / 1000;
	}
	std::uint64_t unixTimeMs() {
		return Containers::DateTime::UtcNow().ToUnixMilliseconds();
	}

	namespace
	{
		void LogRegexError(const RegularExpression& regex)
		{
			if (!regex.GetError().empty()) {
				LOGE("Failed to process regular expression: {}", regex.GetError());
			}
		}

		// The whole match first, then the captured groups (empty for a group that didn't take part)
		void StoreRegexResults(const RegularExpression& regex, CScriptArray& results)
		{
			std::uint32_t count = regex.GetGroupCount();
			results.Resize(count);
			for (std::uint32_t i = 0; i < count; i++) {
				*static_cast<String*>(results.At(i)) = regex.GetGroup(i);
			}
		}
	}

	bool jjRegexIsValid(const String& expression)
	{
		return RegularExpression(expression, false).IsValid();
	}
	bool jjRegexMatch(const String& text, const String& expression, bool ignoreCase)
	{
		RegularExpression regex(expression, ignoreCase);
		bool success = regex.Match(text);
		LogRegexError(regex);
		return success;
	}

	bool jjRegexMatchWithResults(const String& text, const String& expression, CScriptArray& results, bool ignoreCase)
	{
		RegularExpression regex(expression, ignoreCase);
		bool success = regex.Match(text);
		LogRegexError(regex);
		StoreRegexResults(regex, results);
		return success;
	}
	bool jjRegexSearch(const String& text, const String& expression, bool ignoreCase)
	{
		RegularExpression regex(expression, ignoreCase);
		bool success = regex.Search(text);
		LogRegexError(regex);
		return success;
	}

	bool jjRegexSearchWithResults(const String& text, const String& expression, CScriptArray& results, bool ignoreCase)
	{
		RegularExpression regex(expression, ignoreCase);
		bool success = regex.Search(text);
		LogRegexError(regex);
		StoreRegexResults(regex, results);
		return success;
	}

	String jjRegexReplace(const String& text, const String& expression, const String& replacement, bool ignoreCase)
	{
		RegularExpression regex(expression, ignoreCase);
		String result = regex.Replace(text, replacement);
		LogRegexError(regex);
		return result;
	}

	std::int32_t GetFPS() {
		return (std::int32_t)theApplication().GetFrameTimer().GetAverageFps();
	}

	bool isAdmin() {
		// The machine of a server is one, a client as its first player is
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		auto* levelHandler = owner->GetLevelHandler();
		if (!levelHandler->IsLocalSession() && levelHandler->IsServer()) {
			return true;
		}
		return owner->GetLocalPlayerBackingStore(0)->get_isAdmin();
	}
}

#endif
