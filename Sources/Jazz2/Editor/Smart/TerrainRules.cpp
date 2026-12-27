#include "TerrainRules.h"

#if defined(WITH_EDITOR)

#include "RulesFile.h"
#include "SmartTileModel.h"
#include "../Common/StampClipboard.h"

#include <Base/Format.h>
#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <Cryptography/xxHash.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>

using namespace Death::Containers;
using namespace Death::Containers::Literals;
using namespace Death::Json;
using Death::Cryptography::xxHash3;

namespace Jazz2::Editor
{
	namespace
	{
		// A key of the rules that's a number, `false` if it's anything else or out of the range, it's written by hand
		bool ParseNumberKey(StringView text, long min, long max, std::int32_t& value)
		{
			if (text.empty() || text[0] < '0' || text[0] > '9') {
				return false;
			}
			String key = String::nullTerminatedView(text);
			char* end = nullptr;
			errno = 0;
			long number = std::strtol(key.data(), &end, 10);
			if (errno != 0 || end != key.end() || number < min || number > max) {
				return false;
			}
			value = std::int32_t(number);
			return true;
		}
	}

	std::uint8_t TerrainRules::Reduce(std::uint8_t neighbors)
	{
		using N = SmartTileModel::Neighbor;
		std::uint8_t result = neighbors & std::uint8_t(N::Up | N::Left | N::Right | N::Down);
		if ((neighbors & N::UpLeft) != 0 && (neighbors & N::Up) != 0 && (neighbors & N::Left) != 0) {
			result |= N::UpLeft;
		}
		if ((neighbors & N::UpRight) != 0 && (neighbors & N::Up) != 0 && (neighbors & N::Right) != 0) {
			result |= N::UpRight;
		}
		if ((neighbors & N::DownLeft) != 0 && (neighbors & N::Down) != 0 && (neighbors & N::Left) != 0) {
			result |= N::DownLeft;
		}
		if ((neighbors & N::DownRight) != 0 && (neighbors & N::Down) != 0 && (neighbors & N::Right) != 0) {
			result |= N::DownRight;
		}
		return result;
	}

	void TerrainRules::GetPatterns(SmallVectorImpl<std::uint8_t>& patterns)
	{
		patterns.clear();
		for (std::int32_t i = 0; i < 256; i++) {
			if (Reduce(std::uint8_t(i)) == i) {
				patterns.push_back(std::uint8_t(i));
			}
		}
		// The most solid first, as ground is mostly
		std::stable_sort(patterns.begin(), patterns.end(), [](std::uint8_t a, std::uint8_t b) {
			auto bits = [](std::uint8_t v) {
				std::int32_t count = 0;
				for (; v != 0; v &= std::uint8_t(v - 1)) {
					count++;
				}
				return count;
			};
			return bits(a) > bits(b);
		});
	}

	TerrainRules::TerrainRules()
		: _current(0), _revision(0), _document(nullptr)
	{
		Clear();
		_terrains.clear();
		AddTerrain("Ground"_s);
	}

	bool TerrainRules::IsRuleTile(const LevelDocument& document, const TileRef& tile)
	{
		if (tile.IsEmpty() || tile.IsAnimated() || tile.Source == TileRef::Raw || (tile.Flags & Formats::TileRecord::ModifierMask) != 0) {
			return false;
		}
		if (tile.Source == TileRef::DefaultTileSet) {
			return true;
		}
		// A tile set the level has in itself is of this level only
		return (tile.Source <= document.ExtraTileSets.size() &&
			(document.ExtraTileSets[tile.Source - 1].Flags & Formats::ExtraTileSetRecord::Embedded) == 0);
	}

	void TerrainRules::Load(StringView tileSet)
	{
		_terrains.clear();
		_slopes.clear();
		_current = 0;
		_revision++;
		_slopeRevision++;

		// The file can be written by hand or come with a tile set, a value of another type than expected is left out
		JsonDocument doc;
		if (RulesFile::Read(tileSet, doc)) {
			JsonElement terrains = doc["terrains"_s];
			if (terrains.IsArray()) {
				for (JsonElement value : terrains.GetElements()) {
					if (!value.IsObject()) {
						continue;
					}
					String name = value.GetString("name"_s, "Ground"_s);
					std::int32_t index = AddTerrain(name.empty() ? "Ground"_s : StringView(name));
					Terrain& terrain = _terrains[index];
					JsonElement patterns = value["patterns"_s];
					if (!patterns.IsObject()) {
						continue;
					}
					for (auto [patternName, list] : patterns.GetMembers()) {
						std::int32_t pattern;
						if (!ParseNumberKey(patternName, 0, 255, pattern)) {
							LOGW("Rules of tile set \"{}\" have a pattern \"{}\" that isn't a number from 0 to 255, it's left out", tileSet, patternName);
							continue;
						}
						if (!list.IsArray()) {
							continue;
						}
						auto& tiles = terrain.ByPattern[Reduce(std::uint8_t(pattern))];
						for (JsonElement tile : list.GetElements()) {
							if (!tile.IsObject()) {
								continue;
							}
							std::uint32_t tileIndex = tile.GetUInt32("i"_s, 0);
							if (tileIndex > UINT16_MAX) {
								continue;
							}
							RuleTile rule;
							rule.TileSet = tile.GetString("s"_s);
							rule.Index = std::uint16_t(tileIndex);
							rule.Flags = std::uint8_t(tile.GetUInt32("f"_s, 0) & 0x03);
							tiles.push_back(Death::move(rule));
						}
					}
				}
			}
			JsonElement slopes = doc["slopes"_s];
			if (slopes.IsObject()) {
				for (auto [slopeName, value] : slopes.GetMembers()) {
					std::int32_t index;
					if (!ParseNumberKey(slopeName, 1, UINT16_MAX, index)) {
						LOGW("Rules of tile set \"{}\" have a slope \"{}\" that isn't a tile from 1 to 65535, it's left out", tileSet, slopeName);
						continue;
					}
					if (!value.IsObject()) {
						continue;
					}
					SlopeTag tag;
					tag.Excluded = value.GetBool("x"_s, false);
					tag.Left = std::clamp(value.GetFloat("l"_s, 0.0f), 0.0f, 32.0f);
					tag.Right = std::clamp(value.GetFloat("r"_s, 0.0f), 0.0f, 32.0f);
					SetSlope(std::uint16_t(index), &tag);
				}
			}
		}
		if (_terrains.empty()) {
			AddTerrain("Ground"_s);
		}
		_resolved = false;
		if (_document != nullptr) {
			Resolve(*_document);
		}
	}

	bool TerrainRules::Save(StringView tileSet) const
	{
		// The other parts of the rules stay as they are, rules that can't be read aren't written over, all would be lost
		JsonValue doc;
		if (RulesFile::TryRead(tileSet, doc) == RulesFile::ReadResult::Unreadable) {
			LOGW("Terrain rules of tile set \"{}\" aren't saved, the rules there can't be read, fix or remove the file first", tileSet);
			return false;
		}
		doc.Remove("terrain"_s);

		JsonValue terrains = JsonValue::MakeArray();
		bool any = false;
		for (const Terrain& terrain : _terrains) {
			JsonValue value = JsonValue::MakeObject();
			value.Set("name"_s, terrain.Name);
			JsonValue patterns = JsonValue::MakeObject();
			for (std::int32_t i = 0; i < 256; i++) {
				if (terrain.ByPattern[i].empty()) {
					continue;
				}
				JsonValue list = JsonValue::MakeArray();
				for (const RuleTile& tile : terrain.ByPattern[i]) {
					JsonValue item = JsonValue::MakeObject();
					item.Set("i"_s, tile.Index);
					if (tile.Flags != 0) {
						item.Set("f"_s, tile.Flags);
					}
					if (!tile.TileSet.empty()) {
						item.Set("s"_s, tile.TileSet);
					}
					list.Append(Death::move(item));
				}
				patterns.Set(Death::format("{}", i), Death::move(list));
				any = true;
			}
			value.Set("patterns"_s, Death::move(patterns));
			terrains.Append(Death::move(value));
		}
		// A single terrain without any rule and without a name of its own is as if there were none
		if (!any && _terrains.size() == 1 && _terrains[0].Name == "Ground"_s) {
			doc.Remove("terrains"_s);
		} else {
			doc.Set("terrains"_s, Death::move(terrains));
		}

		if (_slopes.empty()) {
			doc.Remove("slopes"_s);
		} else {
			JsonValue slopes = JsonValue::MakeObject();
			for (const auto& [index, tag] : _slopes) {
				JsonValue value = JsonValue::MakeObject();
				if (tag.Excluded) {
					value.Set("x"_s, true);
				} else {
					value.Set("l"_s, tag.Left);
					value.Set("r"_s, tag.Right);
				}
				slopes.Set(Death::format("{}", index), Death::move(value));
			}
			doc.Set("slopes"_s, Death::move(slopes));
		}
		return RulesFile::Write(tileSet, doc);
	}

	std::uint64_t TerrainRules::GetExtraTileSetsKey(const LevelDocument& document)
	{
		// Called whenever the rules are used, several times a frame, so nothing is allocated for it
		std::uint64_t hash = 0;
		for (const Formats::ExtraTileSetRecord& tileSet : document.ExtraTileSets) {
			// The name in any case, lowercased in pieces
			char name[64];
			std::size_t length = 0;
			for (char c : tileSet.Name) {
				name[length++] = (c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c);
				if (length == sizeof(name)) {
					hash = xxHash3(name, length, hash);
					length = 0;
				}
			}
			hash = xxHash3(name, length, hash);
			const std::uint32_t values[] = { std::uint32_t(tileSet.Name.size()), std::uint32_t(tileSet.Offset), std::uint32_t(tileSet.Count),
				(tileSet.Flags & Formats::ExtraTileSetRecord::Embedded) != 0 ? 1u : 0u };
			hash = xxHash3(values, sizeof(values), hash);
		}
		return hash;
	}

	void TerrainRules::Resolve(const LevelDocument& document)
	{
		_document = &document;
		// The tile set imported again with fewer tiles leaves tiles of the rules out too
		std::int32_t defaultTileCount = document.DefaultTileCount;
		std::uint64_t key = xxHash3(&defaultTileCount, sizeof(defaultTileCount), GetExtraTileSetsKey(document));
		if (_resolved && key == _resolvedFor) {
			return;
		}
		_resolved = true;
		_resolvedFor = key;
		for (Terrain& terrain : _terrains) {
			ResolveTerrain(terrain);
		}
		_revision++;
	}

	void TerrainRules::ResolveTerrain(Terrain& terrain) const
	{
		terrain.Resolved.clear();
		terrain.Resolved.resize(256);
		for (std::int32_t pattern = 0; pattern < 256; pattern++) {
			for (const RuleTile& tile : terrain.ByPattern[pattern]) {
				if (tile.TileSet.empty()) {
					// A tile past the end of the tile set would be saved as another tile, it's kept but not used
					TileRef ref{ tile.Index, TileRef::DefaultTileSet, tile.Flags };
					if (_document == nullptr || StampClipboard::HasTile(*_document, ref)) {
						terrain.Resolved[pattern].push_back(ref);
					}
					continue;
				}
				if (_document == nullptr) {
					continue;
				}
				// The first slot of the tile set that has the tile, if the level has the tile set at all
				for (std::size_t slot = 0; slot < _document->ExtraTileSets.size(); slot++) {
					const Formats::ExtraTileSetRecord& record = _document->ExtraTileSets[slot];
					if ((record.Flags & Formats::ExtraTileSetRecord::Embedded) == 0 && StringUtils::lowercase(record.Name) == StringUtils::lowercase(tile.TileSet) &&
						tile.Index >= record.Offset && tile.Index < record.Offset + record.Count) {
						terrain.Resolved[pattern].push_back(TileRef{ std::uint16_t(tile.Index - record.Offset), std::uint8_t(slot + 1), tile.Flags });
						break;
					}
				}
			}
		}
	}

	StringView TerrainRules::GetTerrainName(std::int32_t index) const
	{
		return (index >= 0 && index < std::int32_t(_terrains.size()) ? StringView(_terrains[index].Name) : StringView());
	}

	void TerrainRules::RenameTerrain(std::int32_t index, StringView name)
	{
		if (index >= 0 && index < std::int32_t(_terrains.size()) && !name.empty()) {
			_terrains[index].Name = name;
			_revision++;
		}
	}

	std::int32_t TerrainRules::AddTerrain(StringView name)
	{
		Terrain& terrain = _terrains.emplace_back();
		terrain.Name = name;
		terrain.ByPattern.resize(256);
		terrain.Resolved.resize(256);
		_revision++;
		return std::int32_t(_terrains.size()) - 1;
	}

	void TerrainRules::RemoveTerrain(std::int32_t index)
	{
		if (_terrains.size() <= 1 || index < 0 || index >= std::int32_t(_terrains.size())) {
			return;
		}
		_terrains.erase(_terrains.begin() + index);
		_current = std::min(_current, std::int32_t(_terrains.size()) - 1);
		_revision++;
	}

	void TerrainRules::SetCurrentTerrain(std::int32_t index)
	{
		if (index >= 0 && index < std::int32_t(_terrains.size()) && index != _current) {
			_current = index;
			_revision++;
		}
	}

	const SmallVector<TileRef, 0>* TerrainRules::Find(std::uint8_t neighbors) const
	{
		const Terrain& terrain = _terrains[_current];
		const auto& tiles = terrain.Resolved[Reduce(neighbors)];
		return (tiles.empty() ? nullptr : &tiles);
	}

	void TerrainRules::Set(std::uint8_t pattern, ArrayView<const TileRef> tiles)
	{
		Terrain& terrain = _terrains[_current];
		std::uint8_t reduced = Reduce(pattern);
		auto& list = terrain.ByPattern[reduced];
		list.clear();
		for (const TileRef& tile : tiles) {
			if (tile.Source == TileRef::DefaultTileSet) {
				if (!tile.IsEmpty() && (tile.Flags & Formats::TileRecord::ModifierMask) == 0) {
					list.push_back(RuleTile{ String(), tile.Index, std::uint8_t(tile.Flags & 0x03) });
				}
			} else if (_document != nullptr && IsRuleTile(*_document, tile)) {
				const Formats::ExtraTileSetRecord& record = _document->ExtraTileSets[tile.Source - 1];
				list.push_back(RuleTile{ record.Name, std::uint16_t(tile.Index + record.Offset), std::uint8_t(tile.Flags & 0x03) });
			}
		}
		ResolveTerrain(terrain);
		_revision++;
	}

	void TerrainRules::Clear()
	{
		if (_terrains.empty()) {
			return;
		}
		Terrain& terrain = _terrains[_current];
		for (auto& list : terrain.ByPattern) {
			list.clear();
		}
		for (auto& list : terrain.Resolved) {
			list.clear();
		}
		_revision++;
	}

	std::int32_t TerrainRules::GetCount() const
	{
		std::int32_t count = 0;
		for (const auto& list : _terrains[_current].ByPattern) {
			count += (list.empty() ? 0 : 1);
		}
		return count;
	}

	const TerrainRules::SlopeTag* TerrainRules::FindSlope(std::uint16_t index) const
	{
		auto it = std::lower_bound(_slopes.begin(), _slopes.end(), index, [](const auto& item, std::uint16_t value) { return item.first < value; });
		return (it != _slopes.end() && it->first == index ? &it->second : nullptr);
	}

	void TerrainRules::SetSlope(std::uint16_t index, const SlopeTag* tag)
	{
		auto it = std::lower_bound(_slopes.begin(), _slopes.end(), index, [](const auto& item, std::uint16_t value) { return item.first < value; });
		bool exists = (it != _slopes.end() && it->first == index);
		if (tag == nullptr) {
			if (exists) {
				_slopes.erase(it);
			}
		} else if (exists) {
			it->second = *tag;
		} else {
			_slopes.insert(it, { index, *tag });
		}
		_revision++;
		_slopeRevision++;
	}

	void TerrainRules::GetSlopeTiles(SmallVectorImpl<std::uint16_t>& tiles) const
	{
		tiles.clear();
		for (const auto& item : _slopes) {
			tiles.push_back(item.first);
		}
	}
}

#endif
