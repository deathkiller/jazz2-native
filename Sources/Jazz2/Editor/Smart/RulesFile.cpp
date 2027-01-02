#include "RulesFile.h"

#if defined(WITH_EDITOR)

#include "../Files/ContentTileSetLibrary.h"
#include "../../Utils/AtomicFile.h"
#include "../../Utils/JsonFile.h"
#include "../../ContentResolver.h"
#include "../../Formats/LevelFile.h"

#include <Base/Format.h>
#include <Containers/SmallVector.h>
#include <Containers/StringConcatenable.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <IO/FileSystem.h>

#include <algorithm>
#include <cstdlib>

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::IO;
using namespace Death::Json;

namespace Jazz2::Editor
{
	namespace
	{
		// Rules larger than this aren't rules of a tile set
		constexpr std::int64_t MaxRulesSize = 16 * 1024 * 1024;

		// Whether the rules found for a tile set can be replaced, those that can't be read would lose all their parts
		bool CanReplace(StringView tileSet)
		{
			JsonDocument current;
			if (RulesFile::TryRead(tileSet, current) == RulesFile::ReadResult::Unreadable) {
				LOGE("Rules of tile set \"{}\" can't be read, they're not written over, fix or remove the file first", tileSet);
				return false;
			}
			return true;
		}

		template<class T>
		RulesFile::ReadResult ReadRules(StringView tileSet, T& doc)
		{
			String path;
			if (Formats::LevelFile::IsSafeTileSetPath(tileSet)) {
				path = ContentResolver::Get().FindContentFile(fs::CombinePath("Tilesets"_s, String(fs::ToNativeSeparators(tileSet) + ".rules"_s)));
			}
			// An empty file left behind counts as none, there's nothing in it to lose
			switch (Utils::JsonFile::Read(path, doc, MaxRulesSize, String("Rules of tile set \""_s + tileSet + "\""_s))) {
				case Utils::JsonFile::ReadResult::Ok: return RulesFile::ReadResult::Ok;
				case Utils::JsonFile::ReadResult::Unreadable: return RulesFile::ReadResult::Unreadable;
				default: return RulesFile::ReadResult::Missing;
			}
		}

		bool IsNested(const JsonValue& value)
		{
			return (value.IsArray() || value.IsObject());
		}

		// A number or anything else that isn't nested, and something as small as a tile with its flips
		bool IsSmall(const JsonValue& value)
		{
			constexpr std::size_t MaxMembers = 3;
			if (!value.IsObject()) {
				return !value.IsArray();
			}
			if (value.Size() > MaxMembers) {
				return false;
			}
			for (auto member : value.GetMembers()) {
				if (IsNested(member.Value)) {
					return false;
				}
			}
			return true;
		}

		bool IsListOfSmall(const JsonValue& value)
		{
			if (!value.IsArray()) {
				return false;
			}
			for (const JsonValue& item : value.GetElements()) {
				if (!IsSmall(item)) {
					return false;
				}
			}
			return true;
		}

		// A list of tiles, and a record with one or two of them
		bool IsOnSingleLine(const JsonValue& value)
		{
			constexpr std::int32_t MaxLists = 2;
			if (!value.IsObject()) {
				return (!value.IsArray() || IsListOfSmall(value));
			}
			std::int32_t count = 0;
			for (auto member : value.GetMembers()) {
				if (!IsNested(member.Value)) {
					continue;
				}
				if (++count > MaxLists || !(IsSmall(member.Value) || IsListOfSmall(member.Value))) {
					return false;
				}
			}
			return true;
		}

		void AppendValue(SmallVectorImpl<char>& text, const JsonValue& value, std::int32_t indent, bool isSingleLine)
		{
			auto append = [&text](StringView part) { text.append(part.begin(), part.end()); };
			bool isObject = value.IsObject(), isFirst = true;
			if (!isObject && !value.IsArray()) {
				append(value.ToString());
				return;
			}
			isSingleLine |= (indent > 0 && IsOnSingleLine(value));
			auto beginLine = [&text](std::int32_t tabs) {
				text.push_back('\n');
				text.resize(text.size() + std::size_t(tabs), '\t');
			};
			auto beginItem = [&]() {
				if (!isFirst) {
					append(isSingleLine ? ", "_s : ","_s);
				}
				if (!isSingleLine) {
					beginLine(indent + 1);
				}
				isFirst = false;
			};
			append(isObject ? "{"_s : "["_s);
			if (isObject) {
				for (auto member : value.GetMembers()) {
					beginItem();
					append(JsonValue(member.Name).ToString());
					append(": "_s);
					AppendValue(text, member.Value, indent + 1, isSingleLine);
				}
			} else {
				for (const JsonValue& item : value.GetElements()) {
					beginItem();
					AppendValue(text, item, indent + 1, isSingleLine);
				}
			}
			if (!isSingleLine && !isFirst) {
				beginLine(indent);
			}
			append(isObject ? "}"_s : "]"_s);
		}
	}

	RulesFile::ReadResult RulesFile::TryRead(StringView tileSet, JsonDocument& doc)
	{
		return ReadRules(tileSet, doc);
	}

	RulesFile::ReadResult RulesFile::TryRead(StringView tileSet, JsonValue& doc)
	{
		return ReadRules(tileSet, doc);
	}

	bool RulesFile::Read(StringView tileSet, JsonDocument& doc)
	{
		return (TryRead(tileSet, doc) == ReadResult::Ok);
	}

	bool RulesFile::Read(StringView tileSet, JsonValue& doc)
	{
		return (TryRead(tileSet, doc) == ReadResult::Ok);
	}

	String RulesFile::GetWritablePath(StringView tileSet, bool create)
	{
		if (!Formats::LevelFile::IsSafeTileSetPath(tileSet)) {
			return {};
		}
		String tileSetPath = ContentTileSetLibrary::GetWritablePath(tileSet, create);
		if (tileSetPath.size() <= 4) {
			return {};
		}
		return String(tileSetPath.exceptSuffix(std::size_t(4))) + ".rules"_s;
	}

	bool RulesFile::Write(StringView tileSet, const JsonValue& doc)
	{
		if (!CanReplace(tileSet)) {
			return false;
		}
		String path = GetWritablePath(tileSet, true);
		if (path.empty()) {
			return false;
		}
		// The rules that were there stay whole if the new ones can't be written, and are kept as .bak
		String text = ToText(doc);
		return Utils::AtomicFile::Write(path, text.data(), std::int64_t(text.size()), true);
	}

	bool RulesFile::Stage(StringView tileSet, const JsonValue& doc, String& path)
	{
		path = {};
		if (!CanReplace(tileSet)) {
			return false;
		}
		String target = GetWritablePath(tileSet, true);
		if (target.empty()) {
			return false;
		}
		String text = ToText(doc);
		if (!Utils::AtomicFile::Stage(target, [&text](Stream& s) { return (s.Write(text.data(), std::int64_t(text.size())) == std::int64_t(text.size())); })) {
			return false;
		}
		path = Death::move(target);
		return true;
	}

	String RulesFile::ToText(const JsonValue& doc)
	{
		SmallVector<char, 0> text;
		AppendValue(text, doc, 0, false);
		text.push_back('\n');
		return String(text.data(), text.size());
	}

	JsonValue RulesFile::MakeTile(std::uint16_t index, std::uint8_t flags, StringView tileSet)
	{
		if (flags == 0 && tileSet.empty()) {
			return JsonValue(index);
		}
		JsonValue value = JsonValue::MakeObject();
		if (!tileSet.empty()) {
			value.Set("s"_s, tileSet);
		}
		value.Set("i"_s, index);
		if (flags != 0) {
			value.Set("f"_s, flags);
		}
		return value;
	}

	bool RulesFile::ChangeTiles(JsonValue& doc, Function<std::int32_t(StringView, std::int32_t)>&& change)
	{
		bool isChanged = false;
		// Returns `false` if the tile is gone, it's empty then; an empty one and anything that isn't a tile stay as they are
		auto changeTile = [&](JsonValue& tile, StringView tileSetKey) {
			bool isObject = tile.IsObject();
			std::int32_t index = (isObject ? tile.GetInt32("i"_s, 0) : (tile.IsNumber() ? tile.AsInt32(0) : 0));
			if (index <= 0) {
				return true;
			}
			std::int32_t newIndex = std::max<std::int32_t>(change(isObject ? tile.GetString(tileSetKey) : StringView(), index), 0);
			if (newIndex != index) {
				if (isObject) {
					tile.Set("i"_s, newIndex);
				} else {
					tile = JsonValue(newIndex);
				}
				isChanged = true;
			}
			return (newIndex > 0);
		};
		auto changeList = [&](JsonValue* tiles) {
			if (tiles != nullptr && tiles->IsArray()) {
				for (JsonValue& tile : tiles->GetElements()) {
					changeTile(tile, "s"_s);
				}
			}
		};

		if (JsonValue* terrains = doc.Find("terrains"_s)) {
			for (JsonValue& terrain : terrains->GetElements()) {
				JsonValue* patterns = terrain.Find("patterns"_s);
				if (patterns == nullptr) {
					continue;
				}
				for (auto [name, list] : patterns->GetMembers()) {
					if (!list.IsArray()) {
						continue;
					}
					// The tiles alternate, so the others go on without one that's gone
					JsonValue kept = JsonValue::MakeArray(list.Size());
					for (JsonValue& tile : list.GetElements()) {
						if (changeTile(tile, "s"_s)) {
							kept.Append(Death::move(tile));
						}
					}
					list = Death::move(kept);
				}
			}
		}
		if (JsonValue* materials = doc.Find("materials"_s)) {
			for (JsonValue& material : materials->GetElements()) {
				for (StringView part : { "fill"_s, "top"_s, "bottom"_s, "left"_s, "right"_s, "corners"_s, "upperCorners"_s, "lowerCorners"_s, "innerCorners"_s, "ground"_s }) {
					if (JsonValue* tiles = material.Find(part)) {
						changeList(tiles->Find("tiles"_s));
						changeList(tiles->Find("upper"_s));
					}
				}
				for (StringView part : { "variations"_s, "decorations"_s, "animations"_s }) {
					if (JsonValue* records = material.Find(part)) {
						for (JsonValue& record : records->GetElements()) {
							changeList(record.Find("tiles"_s));
						}
					}
				}
			}
		}
		if (JsonValue* prefabs = doc.Find("prefabs"_s)) {
			auto changePrefab = [&](JsonValue* tiles) {
				if (tiles != nullptr && tiles->IsArray()) {
					for (JsonValue& tile : tiles->GetElements()) {
						if (!changeTile(tile, "set"_s)) {
							// Not painted anymore, as it isn't in the level either
							tile = nullptr;
						}
					}
				}
			};
			for (JsonValue& prefab : prefabs->GetElements()) {
				changePrefab(prefab.Find("tiles"_s));
				if (JsonValue* layers = prefab.Find("layers"_s)) {
					for (JsonValue& layer : layers->GetElements()) {
						changePrefab(layer.Find("tiles"_s));
					}
				}
			}
		}
		if (JsonValue* slopes = doc.Find("slopes"_s); slopes != nullptr && slopes->IsObject()) {
			JsonValue moved = JsonValue::MakeObject(slopes->Size());
			for (auto [name, slope] : slopes->GetMembers()) {
				std::int32_t index = std::atoi(String::nullTerminatedView(name).data());
				std::int32_t newIndex = (index > 0 ? change(StringView(), index) : -1);
				isChanged |= (newIndex != index);
				if (newIndex > 0) {
					moved.Set(Death::format("{}", newIndex), Death::move(slope));
				}
			}
			*slopes = Death::move(moved);
		}
		return isChanged;
	}
}

#endif
