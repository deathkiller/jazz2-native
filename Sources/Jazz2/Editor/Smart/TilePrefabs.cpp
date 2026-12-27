#include "TilePrefabs.h"

#if defined(WITH_EDITOR)

#include "RulesFile.h"
#include "../Common/TileSource.h"

#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>

#include <algorithm>
#include <cstring>

using namespace Death::Containers::Literals;
using namespace Death::Json;

namespace Jazz2::Editor
{
	namespace
	{
		bool EqualsIgnoreCase(StringView a, StringView b)
		{
			if (a.size() != b.size()) {
				return false;
			}
			for (std::size_t i = 0; i < a.size(); i++) {
				char ca = a[i], cb = b[i];
				if (ca >= 'A' && ca <= 'Z') ca = char(ca - 'A' + 'a');
				if (cb >= 'A' && cb <= 'Z') cb = char(cb - 'A' + 'a');
				if (ca != cb) {
					return false;
				}
			}
			return true;
		}
	}

	bool TilePrefab::Load(StringView tileSet, SmallVectorImpl<TilePrefab>& prefabs)
	{
		prefabs.clear();
		JsonDocument doc;
		if (!RulesFile::Read(tileSet, doc)) {
			return false;
		}
		// The file can be written by hand or come with a tile set, a value of another type than expected is left out
		JsonElement list = doc["prefabs"_s];
		if (!list.IsArray()) {
			return true;
		}
		for (JsonElement item : list.GetElements()) {
			if (!item.IsObject()) {
				continue;
			}
			TilePrefab prefab;
			prefab.Name = item.GetString("name"_s);
			prefab.Width = item.GetInt32("width"_s, 0);
			prefab.Height = item.GetInt32("height"_s, 0);
			if (prefab.Width <= 0 || prefab.Height <= 0 || prefab.Width > 256 || prefab.Height > 256 ||
				!ReadTiles(item["tiles"_s], prefab.Width * prefab.Height, prefab.Tiles)) {
				continue;
			}
			// Tiles of other layers and events, by newer versions
			JsonElement layers = item["layers"_s];
			if (layers.IsArray()) {
				for (JsonElement value : layers.GetElements()) {
					LayerTiles layer;
					layer.FromLayer = std::clamp<std::int32_t>(value.GetInt32("o"_s, 0), -255, 255);
					if (layer.FromLayer != 0 && ReadTiles(value["tiles"_s], prefab.Width * prefab.Height, layer.Tiles)) {
						prefab.ExtraLayers.push_back(Death::move(layer));
					}
				}
			}
			ReadEvents(item["events"_s], Vector2i(prefab.Width, prefab.Height), prefab.Events);
			// Those off the grid by pixels, by even newer versions
			ReadEvents(item["offgrid"_s], Vector2i(prefab.Width * 32, prefab.Height * 32), prefab.OffGridEvents);
			prefabs.push_back(Death::move(prefab));
		}
		return true;
	}

	bool TilePrefab::Save(StringView tileSet, const SmallVectorImpl<TilePrefab>& prefabs)
	{
		// The other rules stay as they are, rules that can't be read aren't written over, all would be lost
		JsonValue doc;
		if (RulesFile::TryRead(tileSet, doc) == RulesFile::ReadResult::Unreadable) {
			LOGW("Prefabs of tile set \"{}\" aren't saved, the rules there can't be read, fix or remove the file first", tileSet);
			return false;
		}
		JsonValue list = JsonValue::MakeArray();
		for (const TilePrefab& prefab : prefabs) {
			JsonValue item = JsonValue::MakeObject();
			item.Set("name"_s, prefab.Name);
			item.Set("width"_s, prefab.Width);
			item.Set("height"_s, prefab.Height);
			item.Set("tiles"_s, WriteTiles(prefab.Tiles));
			if (!prefab.ExtraLayers.empty()) {
				JsonValue layers = JsonValue::MakeArray();
				for (const LayerTiles& layer : prefab.ExtraLayers) {
					JsonValue value = JsonValue::MakeObject();
					value.Set("o"_s, layer.FromLayer);
					value.Set("tiles"_s, WriteTiles(layer.Tiles));
					layers.Append(Death::move(value));
				}
				item.Set("layers"_s, Death::move(layers));
			}
			if (!prefab.Events.empty()) {
				item.Set("events"_s, WriteEvents(prefab.Events));
			}
			if (!prefab.OffGridEvents.empty()) {
				item.Set("offgrid"_s, WriteEvents(prefab.OffGridEvents));
			}
			list.Append(Death::move(item));
		}
		doc.Set("prefabs"_s, Death::move(list));
		return RulesFile::Write(tileSet, doc);
	}

	void TilePrefab::ReadEvents(JsonElement events, Vector2i limit, SmallVectorImpl<PrefabEvent>& result)
	{
		if (!events.IsArray()) {
			return;
		}
		for (JsonElement value : events.GetElements()) {
			std::int32_t x = value.GetInt32("x"_s, -1), y = value.GetInt32("y"_s, -1);
			std::uint32_t type = value.GetUInt32("type"_s, 0);
			if (x < 0 || y < 0 || x >= limit.X || y >= limit.Y || type == 0 || type > UINT16_MAX) {
				continue;
			}
			PrefabEvent& event = result.emplace_back();
			event.Offset = Vector2i(x, y);
			std::memset(&event.Event, 0, sizeof(event.Event));
			event.Event.Type = std::uint16_t(type);
			event.Event.Flags = std::uint8_t(value.GetUInt32("flags"_s, 0) & 0xFF);
			event.Event.GeneratorFlags = std::uint8_t(value.GetUInt32("gen"_s, 0) & 0xFF);
			event.Event.GeneratorDelay = std::uint8_t(value.GetUInt32("delay"_s, 0) & 0xFF);
			JsonElement params = value["p"_s];
			std::int32_t count = 0;
			for (JsonElement param : params.GetElements()) {
				if (count >= Formats::LevelFile::EventParamsSize) {
					break;
				}
				event.Event.Params[count++] = std::uint8_t(param.AsUInt32() & 0xFF);
			}
		}
	}

	JsonValue TilePrefab::WriteEvents(const SmallVectorImpl<PrefabEvent>& events)
	{
		JsonValue list = JsonValue::MakeArray();
		for (const PrefabEvent& event : events) {
			JsonValue value = JsonValue::MakeObject();
			value.Set("x"_s, event.Offset.X);
			value.Set("y"_s, event.Offset.Y);
			value.Set("type"_s, event.Event.Type);
			value.Set("flags"_s, event.Event.Flags);
			value.Set("gen"_s, event.Event.GeneratorFlags);
			value.Set("delay"_s, event.Event.GeneratorDelay);
			JsonValue params = JsonValue::MakeArray();
			for (std::int32_t j = 0; j < Formats::LevelFile::EventParamsSize; j++) {
				params.Append(event.Event.Params[j]);
			}
			value.Set("p"_s, Death::move(params));
			list.Append(Death::move(value));
		}
		return list;
	}

	bool TilePrefab::ReadTiles(JsonElement tiles, std::int32_t count, SmallVectorImpl<Tile>& result)
	{
		if (!tiles.IsArray() || tiles.Size() != std::size_t(count)) {
			return false;
		}
		for (JsonElement value : tiles.GetElements()) {
			Tile& tile = result.emplace_back();
			std::uint32_t index = value.GetUInt32("i"_s, 0);
			if (!value.IsObject() || index > UINT16_MAX) {
				continue;
			}
			tile.Present = true;
			tile.TileSet = value.GetString("set"_s);
			tile.Index = std::uint16_t(index);
			tile.Flags = std::uint8_t(value.GetUInt32("f"_s, 0) & 0xFF);
		}
		return true;
	}

	JsonValue TilePrefab::WriteTiles(const SmallVectorImpl<Tile>& tiles)
	{
		JsonValue list = JsonValue::MakeArray();
		for (const Tile& tile : tiles) {
			if (!tile.Present) {
				list.Append(nullptr);
				continue;
			}
			JsonValue value = JsonValue::MakeObject();
			if (!tile.TileSet.empty()) {
				value.Set("set"_s, tile.TileSet);
			}
			value.Set("i"_s, tile.Index);
			if (tile.Flags != 0) {
				value.Set("f"_s, tile.Flags);
			}
			list.Append(Death::move(value));
		}
		return list;
	}

	std::int32_t TilePrefab::TilesFromStamp(const LevelDocument& document, const TileStamp& stamp, SmallVectorImpl<Tile>& result)
	{
		std::int32_t dropped = 0;
		for (std::size_t i = 0; i < stamp.Tiles.size(); i++) {
			Tile& tile = result.emplace_back();
			const TileRef& source = stamp.Tiles[i];
			if (i >= stamp.Present.size() || !stamp.Present[i] || source.Source == TileRef::Animated || source.Source == TileRef::Raw) {
				continue;
			}
			// By the index in the file of the tile set, so another level that takes another part of it finds it too
			TileSource resolved;
			if (!ResolveTileSource(document, source.Source, resolved)) {
				continue;
			}
			if (resolved.IsEmbedded()) {
				// A tile set the level has in itself is of this level only, another level would take its own tiles instead
				dropped++;
				continue;
			}
			if (resolved.Extra != nullptr) {
				tile.TileSet = resolved.Name;
			}
			tile.Index = std::uint16_t(source.Index + resolved.Offset);
			tile.Present = true;
			tile.Flags = source.Flags;
		}
		return dropped;
	}

	TileStamp TilePrefab::TilesToStamp(const LevelDocument& document, const SmallVectorImpl<Tile>& tiles, std::int32_t width, std::int32_t height)
	{
		TileStamp stamp;
		stamp.Width = width;
		stamp.Height = height;
		for (const Tile& tile : tiles) {
			TileRef ref{};
			bool present = tile.Present;
			if (present && !tile.TileSet.empty()) {
				// By the name in any case, as the rules find tile sets, never one the level has in itself
				present = false;
				for (std::size_t i = 0; i < document.ExtraTileSets.size() && i < TileRef::LastExtraTileSet; i++) {
					const Formats::ExtraTileSetRecord& extra = document.ExtraTileSets[i];
					if ((extra.Flags & Formats::ExtraTileSetRecord::Embedded) == 0 && EqualsIgnoreCase(extra.Name, tile.TileSet) &&
						tile.Index >= extra.Offset && tile.Index < extra.Offset + extra.Count) {
						ref = TileRef{ std::uint16_t(tile.Index - extra.Offset), std::uint8_t(i + 1), tile.Flags };
						present = true;
						break;
					}
				}
			} else if (present) {
				// A tile past the end of the tile set, imported again with fewer tiles, would be saved as another tile
				ref = TileRef{ tile.Index, TileRef::DefaultTileSet, tile.Flags };
				if (!StampClipboard::HasTile(document, ref)) {
					ref = TileRef{};
					present = false;
				}
			}
			stamp.Tiles.push_back(ref);
			stamp.Present.push_back(present);
		}
		return stamp;
	}

	TilePrefab TilePrefab::FromStamp(const LevelDocument& document, const TileStamp& stamp, StringView name)
	{
		TilePrefab prefab;
		prefab.Name = name;
		prefab.Width = stamp.Width;
		prefab.Height = stamp.Height;
		prefab.DroppedTiles = TilesFromStamp(document, stamp, prefab.Tiles);
		return prefab;
	}

	TileStamp TilePrefab::ToStamp(const LevelDocument& document) const
	{
		return TilesToStamp(document, Tiles, Width, Height);
	}

	TilePrefab TilePrefab::FromLayered(const LevelDocument& document, const LayeredStamp& stamp, std::int32_t mainLayer, StringView name)
	{
		TilePrefab prefab;
		prefab.Name = name;
		prefab.Width = stamp.Width;
		prefab.Height = stamp.Height;
		bool hasMain = false;
		for (const LayeredStamp::Layer& layer : stamp.Layers) {
			if (layer.FromSpriteLayer == mainLayer && !hasMain) {
				prefab.DroppedTiles += TilesFromStamp(document, layer.Tiles, prefab.Tiles);
				hasMain = true;
			} else if (layer.FromSpriteLayer != mainLayer) {
				LayerTiles& extra = prefab.ExtraLayers.emplace_back();
				extra.FromLayer = layer.FromSpriteLayer - mainLayer;
				prefab.DroppedTiles += TilesFromStamp(document, layer.Tiles, extra.Tiles);
			}
		}
		if (!hasMain) {
			// The layer it's used on gets nothing of its own
			prefab.Tiles.resize(std::size_t(stamp.Width) * std::size_t(stamp.Height));
		}
		for (const EventStamp::Item& item : stamp.Events.Items) {
			if (item.Offset.X >= 0 && item.Offset.Y >= 0 && item.Offset.X < stamp.Width && item.Offset.Y < stamp.Height) {
				prefab.Events.push_back(PrefabEvent{ item.Offset, item.Event });
			}
		}
		for (const EventStamp::OffGridItem& item : stamp.Events.OffGrid) {
			if (item.Offset.X >= 0 && item.Offset.Y >= 0 && item.Offset.X < stamp.Width * 32 && item.Offset.Y < stamp.Height * 32) {
				prefab.OffGridEvents.push_back(PrefabEvent{ item.Offset, item.Event });
			}
		}
		return prefab;
	}

	LayeredStamp TilePrefab::ToLayered(const LevelDocument& document, std::int32_t mainLayer) const
	{
		LayeredStamp stamp;
		stamp.Width = Width;
		stamp.Height = Height;
		LayeredStamp::Layer& main = stamp.Layers.emplace_back();
		main.FromSpriteLayer = mainLayer;
		main.Tiles = TilesToStamp(document, Tiles, Width, Height);
		for (const LayerTiles& extra : ExtraLayers) {
			LayeredStamp::Layer& layer = stamp.Layers.emplace_back();
			layer.FromSpriteLayer = mainLayer + extra.FromLayer;
			layer.Tiles = TilesToStamp(document, extra.Tiles, Width, Height);
		}
		for (const PrefabEvent& event : Events) {
			EventStamp::Item& item = stamp.Events.Items.emplace_back();
			item.Offset = event.Offset;
			item.Event = event.Event;
		}
		// Linked identifiers of both kinds are remapped when it's pasted, see RemapLinkedIds()
		for (const PrefabEvent& event : OffGridEvents) {
			EventStamp::OffGridItem& item = stamp.Events.OffGrid.emplace_back();
			item.Offset = event.Offset;
			item.Event = event.Event;
		}
		return stamp;
	}
}

#endif
