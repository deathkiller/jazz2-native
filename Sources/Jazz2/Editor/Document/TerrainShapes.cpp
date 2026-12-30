#include "TerrainShapes.h"

#if defined(WITH_EDITOR)

#include "DocumentChanges.h"
#include "LevelDocument.h"
#include "../../Formats/VarUint.h"

#include <algorithm>
#include <cstring>
#include <iterator>

namespace Jazz2::Editor
{
	namespace
	{
		constexpr std::uint8_t Version = 1;
		constexpr std::uint8_t FlagExistingTiles = 0x01;
		constexpr std::uint8_t FlagHanging = 0x01;
		constexpr std::uint8_t FlagBackground = 0x01;
		constexpr std::uint8_t FlagStraight = 0x01;
		constexpr std::uint8_t FlagTurned = 0x02;
		constexpr std::uint8_t FlagClipped = 0x04;
		constexpr std::uint8_t FlagFitted = 0x08;
		constexpr std::uint8_t FlagAround = 0x02;
		constexpr float TileSize = 32.0f;
		// Points farther than this are damaged, no layer is this large, and walking along them would take forever
		constexpr float MaxCoordinate = float(1 << 22);

		using Formats::ReadVarUint;
		using Formats::WriteVarUint;

		void Write32(SmallVectorImpl<std::uint8_t>& data, std::uint32_t value)
		{
			for (std::int32_t i = 0; i < 4; i++) {
				data.push_back(std::uint8_t(value >> (i * 8)));
			}
		}

		void WriteFloat(SmallVectorImpl<std::uint8_t>& data, float value)
		{
			std::uint32_t bits;
			std::memcpy(&bits, &value, sizeof(bits));
			Write32(data, bits);
		}

		void WriteTile(SmallVectorImpl<std::uint8_t>& data, const TileRef& tile)
		{
			Write32(data, std::uint32_t(tile.Index) | (std::uint32_t(tile.Source) << 16) | (std::uint32_t(tile.Flags) << 24));
		}

		// Reads the fields of a record, nothing past its end, after which everything read is zero
		class RecordReader
		{
		public:
			RecordReader(const std::uint8_t* p, const std::uint8_t* end) : _p(p), _end(end), _valid(p <= end) {}

			bool IsValid() const {
				return _valid;
			}
			std::size_t GetRemaining() const {
				return (_valid ? std::size_t(_end - _p) : 0);
			}
			const std::uint8_t* GetPosition() const {
				return _p;
			}
			void Skip(std::size_t size) {
				if (Need(size)) {
					_p += size;
				}
			}

			std::uint8_t Read8() {
				return (Need(1) ? *_p++ : std::uint8_t(0));
			}
			std::uint32_t Read32() {
				if (!Need(4)) {
					return 0;
				}
				std::uint32_t value = std::uint32_t(_p[0]) | (std::uint32_t(_p[1]) << 8) | (std::uint32_t(_p[2]) << 16) | (std::uint32_t(_p[3]) << 24);
				_p += 4;
				return value;
			}
			float ReadFloat() {
				std::uint32_t bits = Read32();
				float value;
				std::memcpy(&value, &bits, sizeof(value));
				return value;
			}
			TileRef ReadTile() {
				std::uint32_t value = Read32();
				return TileRef{ std::uint16_t(value & 0xFFFF), std::uint8_t((value >> 16) & 0xFF), std::uint8_t(value >> 24) };
			}
			std::uint32_t ReadVar() {
				std::uint32_t value = 0;
				if (_valid && !ReadVarUint(_p, _end, value)) {
					_valid = false;
				}
				return (_valid ? value : 0);
			}
			// A count of things of at least @p minSize bytes each, so a damaged one can't ask for more memory than there's data
			std::uint32_t ReadCount(std::size_t minSize) {
				std::uint32_t count = ReadVar();
				if (GetRemaining() / minSize < std::size_t(count)) {
					_valid = false;
				}
				return (_valid ? count : 0);
			}
			void ReadTiles(std::size_t count, SmallVectorImpl<TileRef>& tiles) {
				if (GetRemaining() / 4 < count) {
					_valid = false;
					return;
				}
				tiles.reserve(count);
				for (std::size_t i = 0; i < count; i++) {
					tiles.push_back(ReadTile());
				}
			}

		private:
			const std::uint8_t* _p;
			const std::uint8_t* _end;
			bool _valid;

			bool Need(std::size_t size) {
				if (_valid && std::size_t(_end - _p) < size) {
					_valid = false;
				}
				return _valid;
			}
		};

		bool IsPointValid(const Vector2f& point)
		{
			// Comparisons are false for NaN, so it's left out too
			return (point.X >= -MaxCoordinate && point.X <= MaxCoordinate && point.Y >= -MaxCoordinate && point.Y <= MaxCoordinate);
		}

		void WriteMaterial(SmallVectorImpl<std::uint8_t>& data, const TerrainMaterial& material)
		{
			WriteVarUint(data, std::uint32_t(material.Name.size()));
			data.append(reinterpret_cast<const std::uint8_t*>(material.Name.data()), reinterpret_cast<const std::uint8_t*>(material.Name.data()) + material.Name.size());
			bool hasFill = !material.IsEmpty();
			data.push_back(hasFill ? std::uint8_t(material.FillWidth) : 0);
			data.push_back(hasFill ? std::uint8_t(material.FillHeight) : 0);
			for (std::size_t i = 0; hasFill && i < std::size_t(material.FillWidth) * std::size_t(material.FillHeight); i++) {
				WriteTile(data, material.Fill[i]);
			}
			for (const TerrainStrip& strip : material.Strips) {
				bool hasStrip = !strip.IsEmpty();
				data.push_back(hasStrip ? std::uint8_t(strip.Length) : 0);
				data.push_back(hasStrip ? std::uint8_t(strip.Rows) : 0);
				data.push_back(hasStrip ? std::uint8_t(strip.Offset) : 0);
				data.push_back(hasStrip ? std::uint8_t(strip.Group) : 0);
				data.push_back(hasStrip ? std::uint8_t(strip.Depth) : 0);
				data.push_back(hasStrip ? std::uint8_t((strip.IsStraight ? FlagStraight : 0) | (strip.IsTurned ? FlagTurned : 0) | (strip.IsClipped ? FlagClipped : 0) | (strip.IsFitted ? FlagFitted : 0)) : 0);
				for (std::size_t i = 0; hasStrip && i < std::size_t(strip.Length) * std::size_t(strip.Rows); i++) {
					WriteTile(data, strip.Tiles[i]);
				}
			}
			for (const TileRef& tile : material.Corners) {
				WriteTile(data, tile);
			}
			for (const TileRef& tile : material.UpperCorners) {
				WriteTile(data, tile);
			}
			for (const TileRef& tile : material.InnerCorners) {
				WriteTile(data, tile);
			}
			for (const TileRef& tile : material.UpperInnerCorners) {
				WriteTile(data, tile);
			}
			for (const TileRef& tile : material.LowerCorners) {
				WriteTile(data, tile);
			}
			data.push_back(std::uint8_t(material.InnerRow));
			data.push_back(std::uint8_t(material.MaxAngle));
			data.push_back(std::uint8_t((material.IsBackground ? FlagBackground : 0) | (material.IsAround ? FlagAround : 0)));
			data.push_back(std::uint8_t(material.Shadow));
			data.push_back(std::uint8_t(material.Outline));
			WriteVarUint(data, std::uint32_t(material.Animations.size()));
			for (const TerrainAnimation& animation : material.Animations) {
				data.push_back(std::uint8_t(animation.Speed));
				data.push_back(std::uint8_t(animation.Frames.size()));
				for (const TileRef& tile : animation.Frames) {
					WriteTile(data, tile);
				}
			}
			WriteVarUint(data, std::uint32_t(material.Decorations.size()));
			for (const TerrainDecoration& decoration : material.Decorations) {
				data.push_back(std::uint8_t(decoration.Width));
				data.push_back(std::uint8_t(decoration.Height));
				data.push_back(decoration.IsHanging ? FlagHanging : 0);
				data.push_back(std::uint8_t(decoration.Chance));
				for (std::size_t i = 0; i < std::size_t(decoration.Width) * std::size_t(decoration.Height); i++) {
					WriteTile(data, decoration.Tiles[i]);
				}
			}
			WriteVarUint(data, std::uint32_t(material.Variations.size()));
			for (const TerrainVariation& variation : material.Variations) {
				data.push_back(std::uint8_t(variation.Width));
				data.push_back(std::uint8_t(variation.Height));
				data.push_back(std::uint8_t(variation.Chance));
				for (std::size_t i = 0; i < std::size_t(variation.Width) * std::size_t(variation.Height); i++) {
					WriteTile(data, variation.Tiles[i]);
				}
			}
			WriteVarUint(data, std::uint32_t(material.Ground.size()));
			for (const TerrainGroundTile& ground : material.Ground) {
				WriteTile(data, ground.Tile);
				data.push_back(ground.Sides);
			}
		}

		bool ReadMaterial(RecordReader& r, TerrainMaterial& material)
		{
			std::uint32_t nameLength = r.ReadCount(1);
			material.Name = String(reinterpret_cast<const char*>(r.GetPosition()), nameLength);
			r.Skip(nameLength);
			material.FillWidth = r.Read8();
			material.FillHeight = r.Read8();
			r.ReadTiles(std::size_t(material.FillWidth) * std::size_t(material.FillHeight), material.Fill);
			bool valid = (material.FillWidth <= TerrainMaterial::MaxFillSize && material.FillHeight <= TerrainMaterial::MaxFillSize);
			for (TerrainStrip& strip : material.Strips) {
				strip.Length = r.Read8();
				strip.Rows = r.Read8();
				strip.Offset = std::min<std::int32_t>(r.Read8(), std::max<std::int32_t>(strip.Rows * Formats::LevelFile::TileSize - 1, 0));
				strip.Group = std::min<std::int32_t>(r.Read8(), strip.Length);
				strip.Depth = std::min<std::int32_t>(r.Read8(), std::max<std::int32_t>(strip.Rows * Formats::LevelFile::TileSize - strip.Offset, 0));
				std::uint8_t stripFlags = r.Read8();
				strip.IsStraight = ((stripFlags & FlagStraight) != 0);
				strip.IsTurned = ((stripFlags & FlagTurned) != 0);
				strip.IsClipped = ((stripFlags & FlagClipped) != 0);
				strip.IsFitted = ((stripFlags & FlagFitted) != 0);
				r.ReadTiles(std::size_t(strip.Length) * std::size_t(strip.Rows), strip.Tiles);
				valid &= (strip.Length <= TerrainStrip::MaxLength && strip.Rows <= TerrainStrip::MaxRows);
			}
			for (TileRef& tile : material.Corners) {
				tile = r.ReadTile();
			}
			for (TileRef& tile : material.UpperCorners) {
				tile = r.ReadTile();
			}
			for (TileRef& tile : material.InnerCorners) {
				tile = r.ReadTile();
			}
			for (TileRef& tile : material.UpperInnerCorners) {
				tile = r.ReadTile();
			}
			for (TileRef& tile : material.LowerCorners) {
				tile = r.ReadTile();
			}
			material.InnerRow = std::min<std::int32_t>(r.Read8(), 1);
			material.MaxAngle = std::clamp<std::int32_t>(r.Read8(), 1, 89);
			std::uint8_t flags = r.Read8();
			material.IsBackground = ((flags & FlagBackground) != 0);
			material.IsAround = ((flags & FlagAround) != 0);
			material.Shadow = std::min<std::int32_t>(r.Read8(), TerrainMaterial::MaxShadow);
			material.Outline = std::min<std::int32_t>(r.Read8(), TerrainMaterial::MaxOutline);
			std::uint32_t animationCount = r.ReadCount(2);
			for (std::uint32_t i = 0; i < animationCount && r.IsValid(); i++) {
				TerrainAnimation& animation = material.Animations.emplace_back();
				animation.Speed = std::max<std::int32_t>(r.Read8(), 1);
				std::uint8_t frameCount = r.Read8();
				r.ReadTiles(frameCount, animation.Frames);
				valid &= (frameCount > 0 && frameCount <= TerrainAnimation::MaxFrames);
			}
			valid &= (material.Animations.size() <= std::size_t(TerrainMaterial::MaxAnimations));
			std::uint32_t decorationCount = r.ReadCount(4);
			for (std::uint32_t i = 0; i < decorationCount && r.IsValid(); i++) {
				TerrainDecoration& decoration = material.Decorations.emplace_back();
				decoration.Width = r.Read8();
				decoration.Height = r.Read8();
				decoration.IsHanging = ((r.Read8() & FlagHanging) != 0);
				decoration.Chance = std::min<std::int32_t>(r.Read8(), 100);
				r.ReadTiles(std::size_t(decoration.Width) * std::size_t(decoration.Height), decoration.Tiles);
				valid &= (decoration.Width > 0 && decoration.Height > 0 && decoration.Width <= TerrainDecoration::MaxSize && decoration.Height <= TerrainDecoration::MaxSize);
			}
			std::uint32_t variationCount = r.ReadCount(3);
			for (std::uint32_t i = 0; i < variationCount && r.IsValid(); i++) {
				TerrainVariation& variation = material.Variations.emplace_back();
				variation.Width = r.Read8();
				variation.Height = r.Read8();
				variation.Chance = std::min<std::int32_t>(r.Read8(), 100);
				r.ReadTiles(std::size_t(variation.Width) * std::size_t(variation.Height), variation.Tiles);
				valid &= (variation.Width > 0 && variation.Height > 0 && variation.Width <= TerrainVariation::MaxSize && variation.Height <= TerrainVariation::MaxSize);
			}
			valid &= (material.Variations.size() <= std::size_t(TerrainMaterial::MaxVariations));
			std::uint32_t groundCount = r.ReadCount(5);
			for (std::uint32_t i = 0; i < groundCount && r.IsValid(); i++) {
				TerrainGroundTile& ground = material.Ground.emplace_back();
				ground.Tile = r.ReadTile();
				ground.Sides = r.Read8();
			}
			valid &= (material.Ground.size() <= std::size_t(TerrainMaterial::MaxGround));
			valid &= (material.Decorations.size() <= std::size_t(TerrainMaterial::MaxDecorations) * 2);
			return (r.IsValid() && valid);
		}

		void WriteShape(SmallVectorImpl<std::uint8_t>& data, const TerrainShape& shape)
		{
			Write32(data, std::uint32_t(shape.Layer));
			data.push_back(std::uint8_t(shape.Kind));
			data.push_back(shape.ExistingTiles ? FlagExistingTiles : 0);
			data.push_back(std::uint8_t(shape.Depth));
			Write32(data, std::uint32_t(shape.Material));
			Write32(data, shape.Seed);
			data.push_back(std::uint8_t(shape.Bumps));
			data.push_back(std::uint8_t(shape.Decorations));
			WriteVarUint(data, std::uint32_t(shape.Nodes.size()));
			for (const TerrainNode& node : shape.Nodes) {
				for (const Vector2f& point : { node.Pos, node.In, node.Out }) {
					WriteFloat(data, point.X);
					WriteFloat(data, point.Y);
				}
				data.push_back(std::uint8_t(std::uint8_t(node.Kind) | (std::uint8_t(node.Style) << 4)));
			}
			data.push_back(std::uint8_t(shape.Blend));
			data.push_back(std::uint8_t(shape.Detail));
		}

		bool ReadShape(RecordReader& r, TerrainShape& shape)
		{
			shape.Layer = std::int32_t(r.Read32());
			shape.Kind = TerrainKind(std::min<std::uint8_t>(r.Read8(), std::uint8_t(TerrainKind::Closed)));
			shape.ExistingTiles = ((r.Read8() & FlagExistingTiles) != 0);
			shape.Depth = std::clamp<std::int32_t>(r.Read8(), 1, UINT8_MAX);
			shape.Material = std::int32_t(r.Read32());
			shape.Seed = r.Read32();
			shape.Bumps = std::min<std::int32_t>(r.Read8(), TerrainShape::MaxBumps);
			shape.Decorations = std::min<std::int32_t>(r.Read8(), 100);
			std::uint32_t nodeCount = r.ReadCount(25);
			bool valid = true;
			shape.Nodes.reserve(nodeCount);
			for (std::uint32_t i = 0; i < nodeCount; i++) {
				TerrainNode& node = shape.Nodes.emplace_back();
				for (Vector2f* point : { &node.Pos, &node.In, &node.Out }) {
					point->X = r.ReadFloat();
					point->Y = r.ReadFloat();
					valid &= IsPointValid(*point);
				}
				std::uint8_t bits = r.Read8();
				node.Kind = TerrainNodeKind(std::min<std::uint8_t>(bits & 0x0F, std::uint8_t(TerrainNodeKind::Symmetric)));
				node.Style = TerrainEdgeStyle(std::min<std::uint8_t>(bits >> 4, std::uint8_t(TerrainEdgeStyle::None)));
			}
			shape.Blend = std::min<std::int32_t>(r.Read8(), TerrainShape::MaxBlend);
			shape.Detail = TerrainDetail(std::min<std::uint8_t>(r.Read8(), std::uint8_t(TerrainDetail::Lowest)));
			if (r.IsValid() && (!valid || std::int32_t(shape.Nodes.size()) < shape.GetMinNodeCount())) {
				LOGW("Terrain shape of layer {} has damaged nodes, it's left out", shape.Layer);
			}
			return (r.IsValid() && valid && std::int32_t(shape.Nodes.size()) >= shape.GetMinNodeCount());
		}

		void WriteCells(SmallVectorImpl<std::uint8_t>& data, const TerrainLayer& layer)
		{
			Write32(data, std::uint32_t(layer.Layer));
			WriteVarUint(data, std::uint32_t(layer.Cells.size()));
			for (const TerrainCell& cell : layer.Cells) {
				Write32(data, std::uint32_t(cell.X));
				Write32(data, std::uint32_t(cell.Y));
				WriteTile(data, cell.Written);
				WriteTile(data, cell.Previous);
				Write32(data, std::uint32_t(cell.Shape));
			}
			WriteVarUint(data, std::uint32_t(layer.Neighbors.size()));
			for (const TerrainNeighbor& neighbor : layer.Neighbors) {
				Write32(data, std::uint32_t(neighbor.X));
				Write32(data, std::uint32_t(neighbor.Y));
				WriteTile(data, neighbor.Tile);
			}
		}

		bool IsCellBefore(const TerrainCell& a, const TerrainCell& b)
		{
			return (a.Y != b.Y ? a.Y < b.Y : a.X < b.X);
		}

		bool ReadCells(RecordReader& r, TerrainLayer& layer)
		{
			layer.Layer = std::int32_t(r.Read32());
			std::uint32_t cellCount = r.ReadCount(20);
			layer.Cells.reserve(cellCount);
			for (std::uint32_t i = 0; i < cellCount; i++) {
				TerrainCell& cell = layer.Cells.emplace_back();
				cell.X = std::int32_t(r.Read32());
				cell.Y = std::int32_t(r.Read32());
				cell.Written = r.ReadTile();
				cell.Previous = r.ReadTile();
				cell.Shape = std::int32_t(r.Read32());
			}
			std::uint32_t neighborCount = (r.GetRemaining() > 0 ? r.ReadCount(12) : 0);
			layer.Neighbors.reserve(neighborCount);
			for (std::uint32_t i = 0; i < neighborCount; i++) {
				TerrainNeighbor& neighbor = layer.Neighbors.emplace_back();
				neighbor.X = std::int32_t(r.Read32());
				neighbor.Y = std::int32_t(r.Read32());
				neighbor.Tile = r.ReadTile();
			}
			// They're found by a binary search
			if (!std::is_sorted(layer.Cells.begin(), layer.Cells.end(), IsCellBefore)) {
				std::sort(layer.Cells.begin(), layer.Cells.end(), IsCellBefore);
			}
			return r.IsValid();
		}

		template<class T, class TWrite>
		void WriteList(SmallVectorImpl<std::uint8_t>& data, const SmallVectorImpl<T>& list, TWrite&& write)
		{
			WriteVarUint(data, std::uint32_t(list.size()));
			SmallVector<std::uint8_t, 0> record;
			for (const T& item : list) {
				record.clear();
				write(record, item);
				WriteVarUint(data, std::uint32_t(record.size()));
				data.append(record.begin(), record.end());
			}
		}

		// Calls @p read with each record, what a newer version added to it is skipped, returns `false` if the rest is damaged
		template<class TRead>
		bool ReadList(RecordReader& r, TRead&& read)
		{
			std::uint32_t count = r.ReadCount(1);
			for (std::uint32_t i = 0; i < count; i++) {
				std::uint32_t size = r.ReadCount(1);
				if (!r.IsValid()) {
					break;
				}
				RecordReader record(r.GetPosition(), r.GetPosition() + size);
				read(record);
				r.Skip(size);
			}
			return r.IsValid();
		}

		// Calls @p func with every tile reference terrain keeps
		template<class TFunc>
		void ForEachTile(TerrainData& terrain, TFunc&& func)
		{
			for (TerrainMaterial& material : terrain.Materials) {
				for (TileRef& tile : material.Fill) {
					func(tile);
				}
				for (TerrainStrip& strip : material.Strips) {
					for (TileRef& tile : strip.Tiles) {
						func(tile);
					}
				}
				for (TileRef& tile : material.Corners) {
					func(tile);
				}
				for (TileRef& tile : material.UpperCorners) {
					func(tile);
				}
				for (TileRef& tile : material.InnerCorners) {
					func(tile);
				}
				for (TileRef& tile : material.UpperInnerCorners) {
					func(tile);
				}
				for (TileRef& tile : material.LowerCorners) {
					func(tile);
				}
				for (TerrainAnimation& animation : material.Animations) {
					for (TileRef& tile : animation.Frames) {
						func(tile);
					}
				}
				for (TerrainVariation& variation : material.Variations) {
					for (TileRef& tile : variation.Tiles) {
						func(tile);
					}
				}
				for (TerrainGroundTile& ground : material.Ground) {
					func(ground.Tile);
				}
				for (TerrainDecoration& decoration : material.Decorations) {
					for (TileRef& tile : decoration.Tiles) {
						func(tile);
					}
				}
			}
			for (TerrainLayer& layer : terrain.Layers) {
				for (TerrainCell& cell : layer.Cells) {
					func(cell.Written);
					func(cell.Previous);
				}
				for (TerrainNeighbor& neighbor : layer.Neighbors) {
					func(neighbor.Tile);
				}
			}
		}

		// Gives overrides other tile IDs and takes those they had, they stay sorted as the file has them
		template<class T>
		void SwapTileIds(SmallVectorImpl<T>& overrides, SmallVectorImpl<std::uint16_t>& ids)
		{
			if (ids.empty() || ids.size() != overrides.size()) {
				return;
			}
			SmallVector<std::size_t, 0> order;
			for (std::size_t i = 0; i < ids.size(); i++) {
				std::swap(overrides[i].TileId, ids[i]);
				order.push_back(i);
			}
			auto isBefore = [&overrides](std::size_t a, std::size_t b) { return overrides[a].TileId < overrides[b].TileId; };
			if (std::is_sorted(order.begin(), order.end(), isBefore)) {
				return;
			}
			std::stable_sort(order.begin(), order.end(), isBefore);
			SmallVector<T, 0> sorted;
			SmallVector<std::uint16_t, 0> sortedIds;
			for (std::size_t i : order) {
				sorted.push_back(Death::move(overrides[i]));
				sortedIds.push_back(ids[i]);
			}
			overrides = Death::move(sorted);
			ids = Death::move(sortedIds);
		}

		template<class T>
		bool AreEqual(const SmallVectorImpl<T>& a, const SmallVectorImpl<T>& b)
		{
			return (a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin()));
		}
	}

	bool TerrainShape::operator==(const TerrainShape& other) const
	{
		return (Layer == other.Layer && Kind == other.Kind && ExistingTiles == other.ExistingTiles && Depth == other.Depth && Material == other.Material &&
			Seed == other.Seed && Bumps == other.Bumps && Decorations == other.Decorations && Blend == other.Blend && Detail == other.Detail && AreEqual(Nodes, other.Nodes));
	}

	bool TerrainStrip::operator==(const TerrainStrip& other) const
	{
		return ((IsEmpty() && other.IsEmpty()) || (Length == other.Length && Rows == other.Rows && Offset == other.Offset && Group == other.Group && Depth == other.Depth &&
			IsStraight == other.IsStraight && IsTurned == other.IsTurned && IsClipped == other.IsClipped && IsFitted == other.IsFitted && AreEqual(Tiles, other.Tiles)));
	}

	bool TerrainDecoration::operator==(const TerrainDecoration& other) const
	{
		return (Width == other.Width && Height == other.Height && IsHanging == other.IsHanging && Chance == other.Chance && AreEqual(Tiles, other.Tiles));
	}

	bool TerrainAnimation::operator==(const TerrainAnimation& other) const
	{
		return (Speed == other.Speed && AreEqual(Frames, other.Frames));
	}

	bool TerrainVariation::operator==(const TerrainVariation& other) const
	{
		return (Width == other.Width && Height == other.Height && Chance == other.Chance && AreEqual(Tiles, other.Tiles));
	}

	bool TerrainMaterial::HasSameGraphics(const TerrainMaterial& other) const
	{
		return (FillWidth == other.FillWidth && FillHeight == other.FillHeight && MaxAngle == other.MaxAngle && IsBackground == other.IsBackground && Shadow == other.Shadow &&
			Outline == other.Outline && std::equal(std::begin(InnerCorners), std::end(InnerCorners), std::begin(other.InnerCorners)) && AreEqual(Animations, other.Animations) &&
			std::equal(std::begin(LowerCorners), std::end(LowerCorners), std::begin(other.LowerCorners)) && InnerRow == other.InnerRow && IsAround == other.IsAround &&
			std::equal(std::begin(UpperInnerCorners), std::end(UpperInnerCorners), std::begin(other.UpperInnerCorners)) &&
			AreEqual(Fill, other.Fill) && AreEqual(Variations, other.Variations) && std::equal(Strips, Strips + SideCount, other.Strips) &&
			std::equal(Corners, Corners + CornerCount, other.Corners) && std::equal(std::begin(UpperCorners), std::end(UpperCorners), std::begin(other.UpperCorners)) &&
			AreEqual(Decorations, other.Decorations));
	}

	const TerrainLayer* TerrainData::FindLayer(std::int32_t layer) const
	{
		for (const TerrainLayer& entry : Layers) {
			if (entry.Layer == layer) {
				return &entry;
			}
		}
		return nullptr;
	}

	const TerrainCell* TerrainData::FindCell(std::int32_t layer, std::int32_t x, std::int32_t y) const
	{
		const TerrainLayer* entry = FindLayer(layer);
		if (entry == nullptr) {
			return nullptr;
		}
		TerrainCell key = {};
		key.X = x;
		key.Y = y;
		auto it = std::lower_bound(entry->Cells.begin(), entry->Cells.end(), key, IsCellBefore);
		return (it != entry->Cells.end() && it->X == x && it->Y == y ? it : nullptr);
	}

	void TerrainData::RemoveShape(std::int32_t index)
	{
		if (index < 0 || index >= std::int32_t(Shapes.size())) {
			return;
		}
		Shapes.erase(Shapes.begin() + index);
		for (TerrainLayer& layer : Layers) {
			for (TerrainCell& cell : layer.Cells) {
				if (cell.Shape == index) {
					cell.Shape = -1;
				} else if (cell.Shape > index) {
					cell.Shape--;
				}
			}
		}
		RemoveUnusedMaterials();
	}

	std::int32_t TerrainData::AddMaterial(const TerrainMaterial& material)
	{
		for (std::size_t i = 0; i < Materials.size(); i++) {
			if (Materials[i].HasSameGraphics(material)) {
				Materials[i].Name = material.Name;
				return std::int32_t(i);
			}
		}
		Materials.push_back(material);
		return std::int32_t(Materials.size()) - 1;
	}

	void TerrainData::RemoveUnusedMaterials()
	{
		for (std::int32_t i = std::int32_t(Materials.size()) - 1; i >= 0; i--) {
			bool isUsed = std::any_of(Shapes.begin(), Shapes.end(), [i](const TerrainShape& shape) { return shape.Material == i; });
			if (isUsed) {
				continue;
			}
			Materials.erase(Materials.begin() + i);
			for (TerrainShape& shape : Shapes) {
				if (shape.Material > i) {
					shape.Material--;
				}
			}
		}
	}

	void TerrainData::Read(const LevelDocument& document, TerrainData& terrain)
	{
		const Formats::ChunkRecord* chunk = document.FindChunk(Chunk);
		Read(chunk != nullptr ? ArrayView<const std::uint8_t>(chunk->Data) : ArrayView<const std::uint8_t>(), terrain);
	}

	void TerrainData::Read(ArrayView<const std::uint8_t> data, TerrainData& terrain)
	{
		terrain = TerrainData();
		RecordReader r(data.data(), data.data() + data.size());
		// A newer version only adds fields to the records, so any version but 0 is read
		if (data.empty() || r.Read8() == 0) {
			return;
		}
		// Shapes refer to materials by their index and cells to shapes, so one left out still takes its place at first
		SmallVector<bool, 0> isShapeValid;
		ReadList(r, [&terrain](RecordReader& record) {
			TerrainMaterial material;
			if (!ReadMaterial(record, material)) {
				LOGW("Material of terrain is damaged, its shapes have none");
				material = TerrainMaterial();
			}
			terrain.Materials.push_back(Death::move(material));
		}) && ReadList(r, [&terrain, &isShapeValid](RecordReader& record) {
			TerrainShape shape;
			isShapeValid.push_back(ReadShape(record, shape));
			terrain.Shapes.push_back(Death::move(shape));
		}) && ReadList(r, [&terrain](RecordReader& record) {
			TerrainLayer layer;
			if (ReadCells(record, layer)) {
				terrain.Layers.push_back(Death::move(layer));
			}
		}) && ReadList(r, [&terrain](RecordReader& record) {
			record.ReadTiles(record.ReadCount(4), terrain.MadeTiles);
		});

		for (TerrainShape& shape : terrain.Shapes) {
			if (shape.Material < 0 || shape.Material >= std::int32_t(terrain.Materials.size())) {
				shape.Material = -1;
			}
		}
		std::int32_t shapeCount = std::int32_t(terrain.Shapes.size());
		for (TerrainLayer& layer : terrain.Layers) {
			for (TerrainCell& cell : layer.Cells) {
				if (cell.Shape < 0 || cell.Shape >= shapeCount) {
					cell.Shape = -1;
				}
			}
		}
		for (std::int32_t i = shapeCount - 1; i >= 0; i--) {
			if (!isShapeValid[std::size_t(i)]) {
				terrain.RemoveShape(i);
			}
		}
	}

	void TerrainData::Write(const TerrainData& terrain, SmallVectorImpl<std::uint8_t>& data)
	{
		data.clear();
		bool hasCells = std::any_of(terrain.Layers.begin(), terrain.Layers.end(), [](const TerrainLayer& layer) { return !layer.Cells.empty(); });
		if (terrain.Shapes.empty() && !hasCells && terrain.MadeTiles.empty()) {
			// No terrain, no chunk
			return;
		}
		data.push_back(Version);
		WriteList(data, terrain.Materials, WriteMaterial);
		WriteList(data, terrain.Shapes, WriteShape);
		SmallVector<const TerrainLayer*, 0> layers;
		for (const TerrainLayer& layer : terrain.Layers) {
			if (!layer.Cells.empty()) {
				layers.push_back(&layer);
			}
		}
		WriteList(data, layers, [](SmallVectorImpl<std::uint8_t>& record, const TerrainLayer* layer) { WriteCells(record, *layer); });
		if (terrain.MadeTiles.empty()) {
			WriteVarUint(data, 0);
		} else {
			SmallVector<std::uint8_t, 0> record;
			WriteVarUint(record, std::uint32_t(terrain.MadeTiles.size()));
			for (const TileRef& tile : terrain.MadeTiles) {
				WriteTile(record, tile);
			}
			WriteVarUint(data, 1);
			WriteVarUint(data, std::uint32_t(record.size()));
			data.append(record.begin(), record.end());
		}
	}

	void TerrainData::RemapTiles(LevelDocument& document, Function<bool(TileRef&)>& remap)
	{
		if (document.FindChunk(Chunk) == nullptr) {
			return;
		}
		TerrainData terrain;
		Read(document, terrain);
		bool changed = false;
		ForEachTile(terrain, [&remap, &changed](TileRef& tile) {
			TileRef before = tile;
			if (!remap(tile)) {
				tile = TileRef{};
			}
			changed |= (tile != before);
		});
		// A made tile that's gone can't be used again
		SmallVector<TileRef, 0> made;
		for (TileRef tile : terrain.MadeTiles) {
			TileRef before = tile;
			bool kept = remap(tile);
			changed |= (!kept || tile != before);
			if (kept && !tile.IsEmpty()) {
				made.push_back(tile);
			}
		}
		if (changed) {
			terrain.MadeTiles = Death::move(made);
			SmallVector<std::uint8_t, 0> data;
			Write(terrain, data);
			document.SetChunk(Chunk, data);
		}
	}

	void TerrainData::RemapLayers(LevelDocument& document, ArrayView<const std::int32_t> newIndices)
	{
		if (document.FindChunk(Chunk) == nullptr) {
			return;
		}
		TerrainData terrain;
		Read(document, terrain);
		auto remap = [&newIndices](std::int32_t& layer) {
			layer = (layer >= 0 && layer < std::int32_t(newIndices.size()) ? newIndices[layer] : -1);
			return (layer >= 0);
		};
		SmallVector<TerrainLayer, 0> layers;
		for (TerrainLayer& layer : terrain.Layers) {
			if (remap(layer.Layer)) {
				layers.push_back(Death::move(layer));
			}
		}
		terrain.Layers = Death::move(layers);
		for (std::int32_t i = std::int32_t(terrain.Shapes.size()) - 1; i >= 0; i--) {
			if (!remap(terrain.Shapes[i].Layer)) {
				terrain.RemoveShape(i);
			}
		}
		SmallVector<std::uint8_t, 0> data;
		Write(terrain, data);
		document.SetChunk(Chunk, data);
	}

	void TerrainData::ResizeLayer(LevelDocument& document, std::int32_t layer, Vector2i size, Vector2i offset)
	{
		if (document.FindChunk(Chunk) == nullptr) {
			return;
		}
		TerrainData terrain;
		Read(document, terrain);
		bool changed = false;
		for (TerrainShape& shape : terrain.Shapes) {
			if (shape.Layer == layer) {
				changed = true;
				for (TerrainNode& node : shape.Nodes) {
					node.Pos += Vector2f(offset.X * TileSize, offset.Y * TileSize);
				}
			}
		}
		for (TerrainLayer& entry : terrain.Layers) {
			if (entry.Layer != layer) {
				continue;
			}
			changed = true;
			SmallVector<TerrainCell, 0> cells;
			for (TerrainCell& cell : entry.Cells) {
				cell.X += offset.X;
				cell.Y += offset.Y;
				if (cell.X >= 0 && cell.Y >= 0 && cell.X < size.X && cell.Y < size.Y) {
					cells.push_back(cell);
				}
			}
			entry.Cells = Death::move(cells);
			SmallVector<TerrainNeighbor, 0> neighbors;
			for (TerrainNeighbor& neighbor : entry.Neighbors) {
				neighbor.X += offset.X;
				neighbor.Y += offset.Y;
				if (neighbor.X >= 0 && neighbor.Y >= 0 && neighbor.X < size.X && neighbor.Y < size.Y) {
					neighbors.push_back(neighbor);
				}
			}
			entry.Neighbors = Death::move(neighbors);
		}
		if (changed) {
			SmallVector<std::uint8_t, 0> data;
			Write(terrain, data);
			document.SetChunk(Chunk, data);
		}
	}

	SetTerrainCommand::SetTerrainCommand(const LevelDocument& document, const TerrainData& terrain, std::unique_ptr<SetTilesCommand> tiles,
		std::unique_ptr<LevelTiles> levelTiles, String name)
		: _name(Death::move(name)), _tiles(Death::move(tiles)), _slot(-1), _hasLevelTiles(false), _levelTiles{}
	{
		if (const Formats::ChunkRecord* chunk = document.FindChunk(TerrainData::Chunk)) {
			_oldData.append(chunk->Data.begin(), chunk->Data.end());
		}
		TerrainData::Write(terrain, _newData);
		if (_tiles != nullptr) {
			_tiles->Seal();
		}
		if (levelTiles != nullptr && levelTiles->Slot >= 0 && levelTiles->Slot <= std::int32_t(document.ExtraTileSets.size())) {
			_slot = levelTiles->Slot;
			_hasLevelTiles = true;
			_levelTiles = Death::move(levelTiles->Record);
			std::int32_t firstId = document.GetSourceBaseId(std::uint8_t(_slot + 1));
			if (_slot + 1 < std::int32_t(document.ExtraTileSets.size()) && document.ExtraTileSets[_slot].Count != _levelTiles.Count && firstId >= 0) {
				// The tiles of the tile sets after it move, what the level overrides of them moves with them
				firstId += document.ExtraTileSets[_slot].Count;
				std::int32_t endId = document.GetStaticTileCount(), moved = std::int32_t(_levelTiles.Count) - std::int32_t(document.ExtraTileSets[_slot].Count);
				auto addId = [=](SmallVectorImpl<std::uint16_t>& ids, std::int32_t tileId) {
					ids.push_back(std::uint16_t(tileId >= firstId && tileId < endId ? tileId + moved : tileId));
				};
				for (const Formats::TileDiffuseOverride& tile : document.DiffuseOverrides) {
					addId(_diffuseIds, tile.TileId);
				}
				for (const Formats::TileMaskOverride& tile : document.MaskOverrides) {
					addId(_maskIds, tile.TileId);
				}
			}
		}
	}

	void SetTerrainCommand::SwapLevelTiles(LevelDocument& document, DocumentChanges& changes)
	{
		std::int32_t count = std::int32_t(document.ExtraTileSets.size());
		if (_slot < 0 || _slot > count) {
			return;
		}
		if (_slot == count) {
			if (!_hasLevelTiles) {
				return;
			}
			document.ExtraTileSets.push_back(Death::move(_levelTiles));
			_levelTiles = {};
			_hasLevelTiles = false;
			changes.Add(DocumentChangeKind::LevelTiles | DocumentChangeKind::TileOverrides);
			return;
		}
		if (!_hasLevelTiles) {
			// The level had no tile set of its own before, it's the last one still, as every change since was undone
			_levelTiles = Death::move(document.ExtraTileSets.back());
			document.ExtraTileSets.pop_back();
			_hasLevelTiles = true;
			changes.Add(DocumentChangeKind::LevelTiles);
			return;
		}
		Formats::ExtraTileSetRecord& record = document.ExtraTileSets[_slot];
		changes.Add(DocumentChangeKind::TileOverrides);
		if (record.Flags != _levelTiles.Flags) {
			// The colors the tile set is drawn in, which the runtime takes when it's loaded
			changes.Add(DocumentChangeKind::TileSets);
		}
		if (record.Count != _levelTiles.Count) {
			changes.Add(DocumentChangeKind::LevelTiles);
		}
		std::swap(record, _levelTiles);
		SwapTileIds(document.DiffuseOverrides, _diffuseIds);
		SwapTileIds(document.MaskOverrides, _maskIds);
	}

	void SetTerrainCommand::Do(LevelDocument& document, DocumentChanges& changes)
	{
		// The tiles are there before the layer refers to them
		SwapLevelTiles(document, changes);
		if (_tiles != nullptr) {
			_tiles->Do(document, changes);
		}
		document.SetChunk(TerrainData::Chunk, _newData);
		changes.Add(DocumentChangeKind::Chunks);
	}

	void SetTerrainCommand::Undo(LevelDocument& document, DocumentChanges& changes)
	{
		if (_tiles != nullptr) {
			_tiles->Undo(document, changes);
		}
		SwapLevelTiles(document, changes);
		document.SetChunk(TerrainData::Chunk, _oldData);
		changes.Add(DocumentChangeKind::Chunks);
	}

	String SetTerrainCommand::GetName() const
	{
		return _name;
	}

	std::size_t SetTerrainCommand::GetMemoryUsage() const
	{
		return sizeof(SetTerrainCommand) + _name.size() + _oldData.size() + _newData.size() + _levelTiles.Data.size() + (_diffuseIds.size() + _maskIds.size()) * sizeof(std::uint16_t) +
			(_tiles != nullptr ? _tiles->GetMemoryUsage() : 0);
	}
}

#endif
