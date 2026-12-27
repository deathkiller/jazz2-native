#include "ServerConfigStore.h"

#if defined(WITH_MULTIPLAYER)

#include "../PreferencesCache.h"
#include "../Utils/AtomicFile.h"

#include <Containers/String.h>
#include <Containers/StringConcatenable.h>
#include <Core/Json/JsonEditor.h>
#include <IO/FileSystem.h>

using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Json;

namespace Jazz2::Multiplayer
{
	namespace
	{
		constexpr std::int64_t MaxFileSize = 16 * 1024 * 1024;

		// Order of members of an object that is added whole
		constexpr StringView KeyOrder[] = {
			"Key"_s, "Password"_s, "Rights"_s, "Name"_s, "Reason"_s, "By"_s, "Until"_s
		};

		bool ReadText(StringView path, String& text)
		{
			if (!fs::FileExists(path)) {
				text = "{\n}\n"_s;
				return true;
			}

			auto s = fs::Open(path, FileAccess::Read);
			std::int64_t size = s->GetSize();
			if (!s->IsValid() || size <= 0 || size > MaxFileSize) {
				return false;
			}
			text = String{NoInit, std::size_t(size)};
			return (s->Read(text.data(), size) == size);
		}

		bool WriteInPlace(StringView path, StringView text)
		{
			auto s = fs::Open(path, FileAccess::Write);
			if (!s->IsValid()) {
				return false;
			}
			std::int64_t size = std::int64_t(text.size());
			return (s->Write(text.data(), size) == size && s->Flush());
		}
	}

	bool ServerConfigStore::Load(StringView path, SmallVectorImpl<ConfigurationFile>& files, bool& isIncomplete)
	{
		files.clear();
		isIncomplete = false;

		// From the root to the innermost one, each can include one other
		SmallVector<String, 0> fullPaths;
		String nextPath = path;
		while (!nextPath.empty()) {
			String fullPath = fs::CombinePath(PreferencesCache::GetDirectory(), nextPath);
			bool wasIncluded = false;
			for (const String& includedPath : fullPaths) {
				wasIncluded |= (includedPath == fullPath);
			}
			if (wasIncluded) {
				LOGW("Skipping already included configuration file \"{}\"", fullPath);
				break;
			}

			ConfigurationFile file;
			file.Path = nextPath;
			String text;
			JsonError error;
			if (!fs::FileExists(fullPath) || !ReadText(fullPath, text) || !JsonValue::Parse(text, file.Content, JsonReadFlags::Relaxed, &error) || !file.Content.IsObject()) {
				if (!error) {
					LOGE("Configuration file \"{}\" cannot be opened", fullPath);
				} else {
					LOGE("Configuration from \"{}\" cannot be parsed: {}", fullPath, error.ToString());
				}
				isIncomplete = !files.empty();
				break;
			}
			nextPath = file.Content.GetString("$include"_s);
			fullPaths.push_back(Death::move(fullPath));
			files.insert(files.begin(), Death::move(file));
		}
		return !files.empty();
	}

	ServerConfigResult ServerConfigStore::Change(StringView path, Function<void(JsonValue&)>&& change)
	{
		String fullPath = fs::CombinePath(PreferencesCache::GetDirectory(), path);

		String text;
		JsonEditor editor;
		editor.SetNameOrder(KeyOrder);
		if (!ReadText(fullPath, text) || !editor.Open(text) || !editor.GetValue().IsObject()) {
			LOGE("Configuration file \"{}\" cannot be changed, because it cannot be read: {}", fullPath, editor.GetError().ToString());
			return ServerConfigResult::Unreadable;
		}

		JsonValue current = editor.GetValue();
		change(current);
		if (current == editor.GetValue()) {
			return ServerConfigResult::Unchanged;
		}

		if (!editor.Update(current)) {
			LOGE("Configuration file \"{}\" cannot be changed", fullPath);
			return ServerConfigResult::NotWritable;
		}
		StringView changedText = editor.GetText();
		if (std::int64_t(changedText.size()) > MaxFileSize) {
			// It couldn't be read anymore
			LOGE("Configuration file \"{}\" cannot be changed, because it would be too large", fullPath);
			return ServerConfigResult::NotWritable;
		}

		if (!Utils::AtomicFile::Write(fullPath, changedText.data(), std::int64_t(changedText.size()), true, true)) {
			// A single file mounted into a container can't be replaced by another one, only its content can be
			if (!WriteInPlace(fullPath, changedText)) {
				LOGE("Configuration file \"{}\" cannot be written", fullPath);
				// It could be cut already, what was there before is better than nothing
				WriteInPlace(fullPath, text);
				return ServerConfigResult::NotWritable;
			}
		}

		LOGI("Configuration file \"{}\" was changed", fullPath);
		return ServerConfigResult::Saved;
	}
}

#endif
