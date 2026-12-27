#include "JsonFile.h"

#if defined(WITH_EDITOR) || defined(WITH_LEVEL_PACKS) || defined(WITH_MULTIPLAYER) || defined(WITH_ANGELSCRIPT_TOOLS)

#include "AtomicFile.h"

#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <Core/Json/JsonWriter.h>
#include <IO/FileSystem.h>

using namespace Death::IO;
using namespace Death::Json;

namespace Jazz2::Utils
{
	JsonFile::ReadResult JsonFile::Read(StringView path, JsonDocument& document, std::int64_t maxSize, StringView what)
	{
		document.Clear();
		if (path.empty() || !fs::FileExists(path)) {
			return ReadResult::Missing;
		}
		auto s = fs::Open(path, FileAccess::Read);
		if (!s->IsValid()) {
			LOGW("{} cannot be opened", what);
			return ReadResult::Unreadable;
		}
		if (s->GetSize() == 0) {
			// Nothing in it, as an empty file left behind, there's nothing to lose
			return ReadResult::Missing;
		}
		if (!document.Load(*s, JsonReadFlags::Relaxed, maxSize)) {
			LOGW("{} cannot be read: {}", what, document.GetError().ToString());
			return ReadResult::Unreadable;
		}
		if (!document.GetRoot().IsObject()) {
			LOGW("{} cannot be read, it isn't an object", what);
			document.Clear();
			return ReadResult::Unreadable;
		}
		return ReadResult::Ok;
	}

	JsonFile::ReadResult JsonFile::Read(StringView path, JsonValue& value, std::int64_t maxSize, StringView what)
	{
		JsonDocument document;
		ReadResult result = Read(path, document, maxSize, what);
		value = (result == ReadResult::Ok ? JsonValue(document.GetRoot()) : JsonValue::MakeObject());
		return result;
	}

	bool JsonFile::Write(StringView path, const JsonValue& value, bool keepBackup, bool isPrivate)
	{
		JsonWriter writer{JsonWriteFlags::Indented};
		value.WriteTo(writer);
		StringView text = writer.GetText();
		return AtomicFile::Write(path, text.data(), std::int64_t(text.size()), keepBackup, isPrivate);
	}

	bool JsonFile::Stage(StringView path, const JsonValue& value)
	{
		return AtomicFile::Stage(path, [&value](Stream& s) {
			JsonWriter writer{s, JsonWriteFlags::Indented};
			value.WriteTo(writer);
			return writer.Flush();
		});
	}
}

#endif
