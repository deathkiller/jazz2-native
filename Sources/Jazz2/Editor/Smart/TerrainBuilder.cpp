#include "TerrainBuilder.h"

#if defined(WITH_EDITOR)

#include "SmartTileModel.h"
#include "TerrainPicker.h"
#include "TileShapes.h"
#include "../Common/BezierPath.h"
#include "../Common/TileSource.h"
#include "../Common/ToolMath.h"
#include "../Imaging/TileImages.h"
#include "../../Formats/TileSetFile.h"

#include <IO/MemoryStream.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <unordered_map>

using namespace Death::IO;

namespace Jazz2::Editor
{
	namespace
	{
		using ToolMath::FromCellKey;
		using ToolMath::ToCellKey;

		constexpr std::int32_t Size = TerrainImage::Size;
		// Tiles that aren't used anymore that can stay between the others at most
		constexpr std::int32_t MostUnused = 16;

		std::int32_t FindLevelTileSet(const LevelDocument& document)
		{
			for (std::int32_t i = 0; i < std::int32_t(document.ExtraTileSets.size()); i++) {
				if ((document.ExtraTileSets[i].Flags & Formats::ExtraTileSetRecord::Embedded) != 0) {
					return i;
				}
			}
			return -1;
		}

		// Cells a shape that lays tiles of the tile set can change, with those around it
		Recti GetShapeCells(const TerrainShape& shape)
		{
			SmallVector<BezierPath::Point, 0> points;
			BezierPath::Sample(shape.Nodes, shape.IsClosed(), points);
			Rectf bounds = BezierPath::GetBounds(points);
			std::int32_t x1 = std::int32_t(std::floor(bounds.X / Size)) - 1, x2 = std::int32_t(std::floor((bounds.X + bounds.W) / Size)) + 1;
			std::int32_t y1 = std::int32_t(std::floor(bounds.Y / Size)) - 1, y2 = std::int32_t(std::floor((bounds.Y + bounds.H) / Size)) + 1;
			if (shape.Kind == TerrainKind::Ceiling) {
				y1 -= shape.Depth;
			} else if (!shape.IsClosed()) {
				y2 += shape.Depth;
			}
			return Recti(x1, y1, x2 - x1 + 1, y2 - y1 + 1);
		}

		// Tiles right beside cells of terrain, `getTile` returns the tile of a cell that isn't one of them
		template<class TFunc>
		void FindNeighbors(const DocumentLayer& layer, const SmallVectorImpl<TerrainCell>& cells, TFunc&& getTile, SmallVectorImpl<TerrainNeighbor>& neighbors)
		{
			neighbors.clear();
			std::int32_t width = layer.GetWidth(), height = layer.GetHeight();
			bool repeatX = (!layer.IsSpriteLayer() && (layer.Record.Flags & Formats::LayerRecord::RepeatX) != 0);
			bool repeatY = (!layer.IsSpriteLayer() && (layer.Record.Flags & Formats::LayerRecord::RepeatY) != 0);
			SmallVector<bool, 0> isKnown;
			isKnown.resize(cells.empty() ? 0 : std::size_t(width) * std::size_t(height), false);
			for (const TerrainCell& cell : cells) {
				if (layer.Contains(cell.X, cell.Y)) {
					isKnown[std::size_t(cell.Y) * std::size_t(width) + std::size_t(cell.X)] = true;
				}
			}
			for (const TerrainCell& cell : cells) {
				for (std::int32_t dy = -1; dy <= 1; dy++) {
					for (std::int32_t dx = -1; dx <= 1; dx++) {
						std::int32_t x = (repeatX ? ToolMath::PositiveModulo(cell.X + dx, width) : cell.X + dx);
						std::int32_t y = (repeatY ? ToolMath::PositiveModulo(cell.Y + dy, height) : cell.Y + dy);
						if (!layer.Contains(x, y) || isKnown[std::size_t(y) * std::size_t(width) + std::size_t(x)]) {
							continue;
						}
						isKnown[std::size_t(y) * std::size_t(width) + std::size_t(x)] = true;
						TileRef tile = getTile(Vector2i(x, y));
						if (!tile.IsEmpty()) {
							neighbors.push_back(TerrainNeighbor{ x, y, tile });
						}
					}
				}
			}
			std::sort(neighbors.begin(), neighbors.end(), [](const TerrainNeighbor& a, const TerrainNeighbor& b) { return (a.Y != b.Y ? a.Y < b.Y : a.X < b.X); });
		}

		bool Overlaps(const Recti& a, const Recti& b)
		{
			return (a.X < b.X + b.W && b.X < a.X + a.W && a.Y < b.Y + b.H && b.Y < a.Y + a.H);
		}
	}

	TerrainBuilder::TerrainBuilder(const LevelDocument& document, TerrainTiles::TileSetGetter&& getTileSet, SmartTileModel* model, const TileShapes* shapes)
		: _document(document), _tiles(document, Death::move(getTileSet)), _model(model), _shapes(shapes), _currentLayer(-1), _hasLooks(false)
	{
		TerrainData::Read(document, _terrain);
	}

	TerrainBuilder::~TerrainBuilder()
	{
	}

	TileRef TerrainBuilder::GetPrevious(std::int32_t layerIndex, Vector2i cell) const
	{
		const DocumentLayer& layer = _document.Layers[layerIndex];
		if (!layer.Contains(cell.X, cell.Y)) {
			return TileRef{};
		}
		// Also of a cell changed by hand since, it's in the middle of terrain, which would be drawn otherwise around it only
		// where something else changed too
		const TerrainCell* written = _terrain.FindCell(layerIndex, cell.X, cell.Y);
		return (written != nullptr ? written->Previous : layer.GetTile(cell.X, cell.Y));
	}

	std::unique_ptr<TerrainRaster> TerrainBuilder::MakeRaster(const TerrainData& terrain, std::int32_t layer, bool asDrawn)
	{
		return std::make_unique<TerrainRaster>(_tiles, layer, terrain, [this, layer, asDrawn](Vector2i cell) {
			auto it = (asDrawn ? _changedNeighbors.find(ToCellKey(cell)) : _changedNeighbors.end());
			return (it != _changedNeighbors.end() ? it->second : GetPrevious(layer, cell));
		});
	}

	void TerrainBuilder::FindChangedNeighbors(std::int32_t layerIndex)
	{
		_changedNeighbors.clear();
		const TerrainLayer* written = _terrain.FindLayer(layerIndex);
		if (written == nullptr) {
			return;
		}
		const DocumentLayer& layer = _document.Layers[layerIndex];
		SmallVector<TerrainNeighbor, 0> neighbors;
		FindNeighbors(layer, written->Cells, [&layer](Vector2i cell) { return layer.GetTile(cell.X, cell.Y); }, neighbors);
		// Nothing was there where no tile is known
		for (const TerrainNeighbor& neighbor : neighbors) {
			_changedNeighbors.emplace(ToCellKey(Vector2i(neighbor.X, neighbor.Y)), TileRef{});
		}
		for (const TerrainNeighbor& neighbor : written->Neighbors) {
			if (layer.Contains(neighbor.X, neighbor.Y) && _terrain.FindCell(layerIndex, neighbor.X, neighbor.Y) == nullptr) {
				_changedNeighbors[ToCellKey(Vector2i(neighbor.X, neighbor.Y))] = neighbor.Tile;
			}
		}
		for (auto it = _changedNeighbors.begin(); it != _changedNeighbors.end(); ) {
			Vector2i cell = FromCellKey(it->first);
			it = (it->second == layer.GetTile(cell.X, cell.Y) ? _changedNeighbors.erase(it) : std::next(it));
		}
	}

	std::int32_t TerrainBuilder::GetMadeTileCount(const Layout* changed)
	{
		SmallVector<bool, 0> isUsed;
		std::int32_t count = 0;
		for (const TileRef& tile : _terrain.MadeTiles) {
			if (tile.Index >= isUsed.size()) {
				isUsed.resize(std::size_t(tile.Index) + 1, true);
			}
			isUsed[tile.Index] = false;
		}
		auto use = [&](const TileRef& tile) {
			if (!_terrain.MadeTiles.empty() && tile.Source == _terrain.MadeTiles[0].Source && tile.Index < isUsed.size() && !isUsed[tile.Index]) {
				isUsed[tile.Index] = true;
				count++;
			}
		};
		std::unordered_map<std::uint64_t, const Change*> changes;
		if (changed != nullptr) {
			for (const Change& change : changed->Changes) {
				changes.emplace(ToCellKey(change.Cell), &change);
				if (change.IsTerrain && change.Image < 0) {
					use(change.Tile);
				}
			}
		}
		for (const TerrainLayer& layer : _terrain.Layers) {
			for (const TerrainCell& cell : layer.Cells) {
				if (changed == nullptr || layer.Layer != changed->Layer || changes.find(ToCellKey(Vector2i(cell.X, cell.Y))) == changes.end()) {
					use(cell.Written);
				}
			}
		}
		if (changed == nullptr || changed->Images.empty()) {
			return count;
		}
		// The same image can be somewhere else already, as of a shape that's moved by whole tiles
		if (_madeByLook.empty()) {
			for (const TileRef& tile : _terrain.MadeTiles) {
				if (const TerrainImage* image = _tiles.Get(tile)) {
					_madeByLook.emplace(image->GetHash(), tile.Index);
				}
			}
		}
		for (const std::unique_ptr<TerrainImage>& image : changed->Images) {
			auto range = _madeByLook.equal_range(image->GetHash());
			auto it = std::find_if(range.first, range.second, [&](const auto& made) {
				return (*_tiles.Get(TileRef{ made.second, _terrain.MadeTiles[0].Source, 0 }) == *image);
			});
			if (it == range.second) {
				count++;
			} else {
				use(TileRef{ it->second, _terrain.MadeTiles[0].Source, 0 });
			}
		}
		return count;
	}

	TerrainBuilder::Look TerrainBuilder::MakeLook(const TerrainImage& image, const TileRef& tile, std::int32_t index)
	{
		constexpr std::int32_t PartSize = Size / 4;
		Look look = {};
		look.Tile = tile;
		look.Image = index;
		const std::uint32_t* palette = _tiles.GetPalette();
		for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
			std::uint32_t pixel = image.Pixels[i];
			if (pixel == 0) {
				look.UnseenCount++;
				continue;
			}
			pixel = (image.TrueColor ? pixel : palette[pixel & 0xFF]);
			float (&part)[3] = look.Parts[i / Size / PartSize * 4 + i % Size / PartSize];
			for (std::int32_t channel = 0; channel < 3; channel++) {
				part[channel] += float((pixel >> (channel * 8)) & 0xFF) / float(PartSize * PartSize);
			}
		}
		return look;
	}

	const TerrainBuilder::Look* TerrainBuilder::FindSimilar(const TerrainImage& image, TerrainDetail detail, ArrayView<const Look> looks, const Layout& layout, float& difference)
	{
		// By the detail, the most the colors can differ on average, the pixels of the collision, and those of it on the borders,
		// where the tiles beside it go on
		constexpr float MostColors[] = { 0.0f, 3.0f, 6.0f, 10.0f, 20.0f };
		constexpr std::int32_t MostSolid[] = { 0, 4, 8, 12, 24 }, MostAtBorder[] = { 0, 1, 1, 2, 3 };
		// How much a pixel that's seen only in one of them counts, and how much more the borders can differ
		constexpr float UnseenDifference = 150.0f, BorderRatio = 1.5f;
		// Nor can any small part of it be something else, as a few pixels of grass in rocks, by blocks of 4 pixels
		constexpr float MostInBlock[] = { 0.0f, 12.0f, 16.0f, 20.0f, 36.0f };
		constexpr std::int32_t BlockSize = 4, BlockCount = Size / BlockSize;
		constexpr std::int32_t BorderCount = 4 * (Size - 1);
		std::int32_t level = std::int32_t(detail);
		float most = MostColors[level] * float(TerrainImage::PixelCount);
		if (difference < most) {
			most = difference;
		}
		float mostParts = 16.0f * (MostColors[level] * 1.5f + 2.0f), mostColorsAtBorder = MostColors[level] * BorderRatio * float(BorderCount);
		const std::uint32_t* palette = _tiles.GetPalette();
		Look look = MakeLook(image, TileRef{}, -1);
		const Look* best = nullptr;
		for (const Look& other : looks) {
			// Parts that differ more than all of it can
			if (std::abs(other.UnseenCount - look.UnseenCount) > TerrainImage::PixelCount / 16) {
				continue;
			}
			float parts = 0.0f;
			for (std::int32_t i = 0; i < 16 && parts <= mostParts; i++) {
				float sum = 0.0f;
				for (std::int32_t channel = 0; channel < 3; channel++) {
					float channelDifference = look.Parts[i][channel] - other.Parts[i][channel];
					sum += channelDifference * channelDifference;
				}
				parts += std::sqrt(sum);
			}
			if (parts > mostParts) {
				continue;
			}
			const TerrainImage* candidate = (other.Image >= 0 ? layout.Images[std::size_t(other.Image)].get() : _tiles.Get(other.Tile));
			if (candidate == nullptr || candidate->TrueColor != image.TrueColor) {
				continue;
			}
			float all = 0.0f, atBorder = 0.0f;
			std::int32_t solid = 0, solidAtBorder = 0;
			float blocks[BlockCount * BlockCount] = {};
			// Only until it can't be similar enough anymore
			auto isSimilar = [&]() { return (all < most && solid <= MostSolid[level] && solidAtBorder <= MostAtBorder[level] && atBorder <= mostColorsAtBorder); };
			bool isBlockOther = false;
			for (std::int32_t j = 0; j < TerrainImage::PixelCount && !isBlockOther && isSimilar(); j++) {
				// Spread over all of it, so most of the others are recognized by the first few pixels
				std::int32_t i = (j * 397) % TerrainImage::PixelCount;
				std::int32_t x = i % Size, y = i / Size;
				bool isBorder = (x == 0 || y == 0 || x == Size - 1 || y == Size - 1);
				if (image.Solid[i] != candidate->Solid[i]) {
					solid++;
					solidAtBorder += (isBorder ? 1 : 0);
				}
				std::uint32_t a = image.Pixels[i], b = candidate->Pixels[i];
				if (a == b) {
					continue;
				}
				float pixel = UnseenDifference;
				if (a != 0 && b != 0) {
					a = (image.TrueColor ? a : palette[a & 0xFF]);
					b = (image.TrueColor ? b : palette[b & 0xFF]);
					float sum = 0.0f;
					for (std::int32_t shift = 0; shift < 24; shift += 8) {
						float channelDifference = float((a >> shift) & 0xFF) - float((b >> shift) & 0xFF);
						sum += channelDifference * channelDifference;
					}
					pixel = std::sqrt(sum);
				}
				all += pixel;
				atBorder += (isBorder ? pixel : 0.0f);
				float& block = blocks[y / BlockSize * BlockCount + x / BlockSize];
				block += pixel;
				isBlockOther = (block > MostInBlock[level] * float(BlockSize * BlockSize));
			}
			if (!isBlockOther && isSimilar()) {
				most = difference = all;
				best = &other;
			}
		}
		return best;
	}

	bool TerrainBuilder::FindEdge(std::int32_t layerIndex, Vector2f position, float reach, Vector2f& found)
	{
		if (layerIndex < 0 || layerIndex >= std::int32_t(_document.Layers.size())) {
			return false;
		}
		const DocumentLayer& layer = _document.Layers[layerIndex];
		auto isSolid = [&](std::int32_t x, std::int32_t y) {
			Vector2i cell(ToolMath::FloorDivide(x, Size), ToolMath::FloorDivide(y, Size));
			if (!layer.Contains(cell.X, cell.Y)) {
				return false;
			}
			const TerrainImage* image = _tiles.Get(GetPrevious(layerIndex, cell));
			return (image != nullptr && image->Solid[ToolMath::PositiveModulo(y, Size) * Size + ToolMath::PositiveModulo(x, Size)] != 0);
		};
		std::int32_t x = std::int32_t(std::round(position.X)), y = std::int32_t(std::round(position.Y)), most = std::int32_t(reach);
		std::int32_t border = ToolMath::FloorDivide(x + Size / 2, Size) * Size;
		if (std::abs(border - x) <= most) {
			// A surface or a ceiling that ends at the side of a tile
			for (std::int32_t distance = 0; distance <= most; distance++) {
				for (std::int32_t edge : { y - distance, y + distance }) {
					for (std::int32_t column : { border - 1, border }) {
						bool isBelow = isSolid(column, edge), isAbove = isSolid(column, edge - 1);
						if (isBelow != isAbove && !isSolid(2 * border - 1 - column, isBelow ? edge : edge - 1)) {
							found = Vector2f(float(border), float(edge));
							return true;
						}
					}
				}
			}
		}
		for (std::int32_t distance = 0; distance <= most; distance++) {
			for (std::int32_t offset : { -distance, distance }) {
				// Surfaces are more common than walls to begin at
				if (isSolid(x, y + offset) != isSolid(x, y + offset - 1)) {
					found = Vector2f(float(x), float(y + offset));
					return true;
				}
				if (isSolid(x + offset, y) != isSolid(x + offset - 1, y)) {
					found = Vector2f(float(x + offset), float(y));
					return true;
				}
			}
		}
		return false;
	}

	std::int32_t TerrainBuilder::CountGround(std::int32_t layerIndex, ArrayView<const Vector2f> positions, const TerrainMaterial& material, std::int32_t* surfaceCount) const
	{
		const TerrainStrip& surface = material.Strips[TerrainMaterial::Top];
		ArrayView<const TileRef> surfaceTiles = (!surface.IsEmpty() ? ArrayView<const TileRef>(surface.Tiles.data() + surface.Offset / Size * surface.Length, std::size_t(surface.Length)) : ArrayView<const TileRef>());
		auto isSame = [](const TileRef& a, const TileRef& b) { return (a.Index == b.Index && a.Source == b.Source); };
		std::int32_t count = 0;
		if (surfaceCount != nullptr) {
			*surfaceCount = 0;
		}
		for (const Vector2f& position : positions) {
			Vector2i center(std::int32_t(std::floor(position.X / float(Size))), std::int32_t(std::floor(position.Y / float(Size))));
			for (std::int32_t y = center.Y - 1; y <= center.Y + 1; y++) {
				for (std::int32_t x = center.X - 1; x <= center.X + 1; x++) {
					TileRef tile = GetPrevious(layerIndex, Vector2i(x, y));
					if (tile.IsEmpty() || std::none_of(material.Ground.begin(), material.Ground.end(), [&](const TerrainGroundTile& ground) { return isSame(ground.Tile, tile); })) {
						continue;
					}
					count++;
					if (surfaceCount != nullptr && (std::any_of(surfaceTiles.begin(), surfaceTiles.end(), [&](const TileRef& other) { return isSame(other, tile); }) ||
						isSame(material.Corners[TerrainMaterial::TopLeft], tile) || isSame(material.Corners[TerrainMaterial::TopRight], tile))) {
						(*surfaceCount)++;
					}
				}
			}
		}
		return count;
	}

	bool TerrainBuilder::TraceGround(std::int32_t layerIndex, SmallVectorImpl<Vector2i>& cells, const TerrainMaterial* material, SmallVectorImpl<BezierRegion::Outline>& outlines)
	{
		// Pixels the outline goes outside of the layer, more than what is along any edge, and the least hole that's kept in square pixels
		constexpr float Outside = 3.0f * Size, LeastHole = 128.0f;
		outlines.clear();
		if (layerIndex < 0 || layerIndex >= std::int32_t(_document.Layers.size())) {
			return false;
		}
		// Only what it knows of the tiles is needed, without any shapes
		TerrainData terrain;
		terrain.Materials = _terrain.Materials;
		std::int32_t materialIndex = (material != nullptr ? terrain.AddMaterial(*material) : -1);
		SmallVector<SmallVector<GroundPoint, 0>, 0> traced;
		bool isKnown = MakeRaster(terrain, layerIndex)->TraceGround(materialIndex, cells, traced);

		const DocumentLayer& layer = _document.Layers[layerIndex];
		bool repeatX = (!layer.IsSpriteLayer() && (layer.Record.Flags & Formats::LayerRecord::RepeatX) != 0);
		bool repeatY = (!layer.IsSpriteLayer() && (layer.Record.Flags & Formats::LayerRecord::RepeatY) != 0);
		float right = float(layer.GetWidth() * Size), bottom = float(layer.GetHeight() * Size);
		// Away from the border of the layer a position is at
		auto getAway = [&](Vector2f position) {
			return Vector2f(repeatX ? 0.0f : (position.X <= 0.0f ? -Outside : (position.X >= right ? Outside : 0.0f)),
				repeatY ? 0.0f : (position.Y <= 0.0f ? -Outside : (position.Y >= bottom ? Outside : 0.0f)));
		};
		auto isAlongBorder = [&](Vector2f from, Vector2f to) {
			Vector2f a = getAway(from), b = getAway(to);
			return ((a.X != 0.0f && a.X == b.X && from.X == to.X) || (a.Y != 0.0f && a.Y == b.Y && from.Y == to.Y));
		};
		SmallVector<BezierRegion::Outline, 0> loops;
		for (const SmallVector<GroundPoint, 0>& points : traced) {
			BezierRegion::Outline loop;
			std::size_t count = points.size();
			for (std::size_t i = 0; i < count; i++) {
				Vector2f position = points[i].Pos;
				bool isAfter = isAlongBorder(points[i > 0 ? i - 1 : count - 1].Pos, position), isBefore = isAlongBorder(position, points[i + 1 < count ? i + 1 : 0].Pos);
				if (!isAfter) {
					loop.emplace_back(position);
				}
				if (isAfter || isBefore) {
					loop.emplace_back(position + getAway(position));
				}
				if (isAfter && !isBefore) {
					loop.emplace_back(position);
				}
				// Something else is beside it there, or it's just cut off
				loop.back().Style = (isKnown && !points[i].HasGraphics ? TerrainEdgeStyle::None : TerrainEdgeStyle::Auto);
			}
			float area = BezierRegion::GetSignedArea(loop);
			if (area > 0.0f || area <= -LeastHole) {
				loops.push_back(Death::move(loop));
			}
		}
		return (BezierRegion::FromLoops(loops, outlines) && !outlines.empty());
	}

	void TerrainBuilder::AddCells(TerrainData& terrain, std::int32_t layerIndex, ArrayView<const TerrainCell> cells) const
	{
		auto target = std::find_if(terrain.Layers.begin(), terrain.Layers.end(), [layerIndex](const TerrainLayer& other) { return (other.Layer == layerIndex); });
		if (target == terrain.Layers.end()) {
			terrain.Layers.emplace_back().Layer = layerIndex;
			target = terrain.Layers.end() - 1;
		}
		target->Cells.append(cells.begin(), cells.end());
		std::sort(target->Cells.begin(), target->Cells.end(), [](const TerrainCell& a, const TerrainCell& b) { return (a.Y != b.Y ? a.Y < b.Y : a.X < b.X); });
		const DocumentLayer& layer = _document.Layers[layerIndex];
		FindNeighbors(layer, target->Cells, [&layer](Vector2i cell) { return layer.GetTile(cell.X, cell.Y); }, target->Neighbors);
	}

	void TerrainBuilder::MatchShapes(const TerrainData& terrain, SmallVectorImpl<std::int32_t>& indices) const
	{
		indices.clear();
		SmallVector<bool, 0> isTaken;
		isTaken.resize(terrain.Shapes.size(), false);
		for (std::size_t i = 0; i < _terrain.Shapes.size(); i++) {
			std::int32_t found = -1;
			// At the same place first, the most of them stay where they are
			for (std::size_t j = 0; j < terrain.Shapes.size() && found < 0; j++) {
				std::size_t k = (i + j) % terrain.Shapes.size();
				if (!isTaken[k] && terrain.Shapes[k] == _terrain.Shapes[i]) {
					isTaken[k] = true;
					found = std::int32_t(k);
				}
			}
			indices.push_back(found);
		}
	}

	void TerrainBuilder::Compute(const TerrainData& terrain, std::int32_t layerIndex, Layout& layout)
	{
		layout.Layer = layerIndex;
		layout.Changes.clear();
		layout.Images.clear();
		if (layerIndex < 0 || layerIndex >= std::int32_t(_document.Layers.size())) {
			return;
		}
		const DocumentLayer& layer = _document.Layers[layerIndex];
		if (_current == nullptr || _currentLayer != layerIndex) {
			FindChangedNeighbors(layerIndex);
			_current = MakeRaster(_terrain, layerIndex, true);
			_currentLayer = layerIndex;
		}
		std::unique_ptr<TerrainRaster> changed = MakeRaster(terrain, layerIndex);
		for (const auto& [key, tile] : _changedNeighbors) {
			changed->MarkChanged(FromCellKey(key));
		}

		// Shapes that lay tiles of the tile set have to be laid again if they changed, or if they overlap one that did, all
		// they laid goes away first
		SmallVector<std::int32_t, 0> newIndices;
		MatchShapes(terrain, newIndices);
		SmallVector<bool, 0> isLaidAgain;
		isLaidAgain.resize(terrain.Shapes.size(), true);
		SmallVector<Recti, 0> changedAreas;
		for (std::size_t i = 0; i < _terrain.Shapes.size(); i++) {
			const TerrainShape& shape = _terrain.Shapes[i];
			if (newIndices[i] >= 0) {
				isLaidAgain[std::size_t(newIndices[i])] = false;
			} else if (shape.ExistingTiles && shape.Layer == layerIndex) {
				changedAreas.push_back(GetShapeCells(shape));
			}
		}
		auto isLaid = [&terrain, layerIndex](std::size_t i) { return (terrain.Shapes[i].ExistingTiles && terrain.Shapes[i].Layer == layerIndex); };
		for (std::size_t i = 0; i < terrain.Shapes.size(); i++) {
			if (isLaid(i) && isLaidAgain[i]) {
				changedAreas.push_back(GetShapeCells(terrain.Shapes[i]));
			}
		}
		for (bool isDone = false; !isDone; ) {
			isDone = true;
			for (std::size_t i = 0; i < terrain.Shapes.size(); i++) {
				if (!isLaid(i) || isLaidAgain[i]) {
					continue;
				}
				Recti cells = GetShapeCells(terrain.Shapes[i]);
				if (std::any_of(changedAreas.begin(), changedAreas.end(), [&cells](const Recti& area) { return Overlaps(area, cells); })) {
					isLaidAgain[i] = true;
					changedAreas.push_back(cells);
					isDone = false;
				}
			}
		}

		// What the cells become, by their keys, those that aren't there stay as they are
		std::unordered_map<std::uint64_t, Change> changes;
		auto isPinned = [&](Vector2i cell) {
			const TerrainCell* written = _terrain.FindCell(layerIndex, cell.X, cell.Y);
			return (written != nullptr && written->Written != layer.GetTile(cell.X, cell.Y));
		};
		auto release = [&](Vector2i cell) {
			TileRef previous = GetPrevious(layerIndex, cell);
			changes[ToCellKey(cell)] = Change{ cell, previous, -1, false, -1, previous };
		};
		const TerrainLayer* written = _terrain.FindLayer(layerIndex);
		if (written != nullptr) {
			for (const TerrainCell& cell : written->Cells) {
				// A cell changed by hand is still known, so it isn't laid over later either
				if (cell.Shape < 0 || !layer.Contains(cell.X, cell.Y) || isPinned(Vector2i(cell.X, cell.Y))) {
					continue;
				}
				std::int32_t shape = newIndices[std::size_t(cell.Shape)];
				if (shape < 0 || isLaidAgain[std::size_t(shape)]) {
					release(Vector2i(cell.X, cell.Y));
				}
			}
		}

		std::unordered_map<std::uint64_t, std::int32_t> imageIndices;
		auto image = std::make_unique<TerrainImage>();
		// With less detail also tiles that are only nearly the same, of the materials, those made before and the new ones
		bool isSimilarUsed = std::any_of(terrain.Shapes.begin(), terrain.Shapes.end(), [layerIndex](const TerrainShape& shape) {
			return (shape.Layer == layerIndex && !shape.ExistingTiles && shape.Detail != TerrainDetail::Full);
		});
		SmallVector<Look, 0> materialLooks, newLooks;
		if (isSimilarUsed) {
			auto add = [this](SmallVectorImpl<Look>& looks, const TileRef& tile) {
				if (const TerrainImage* known = _tiles.Get(tile)) {
					looks.push_back(MakeLook(*known, tile, -1));
				}
			};
			if (!_hasLooks) {
				_hasLooks = true;
				for (const TileRef& tile : _terrain.MadeTiles) {
					add(_looks, tile);
				}
			}
			for (const TerrainMaterial& material : terrain.Materials) {
				for (const TileRef& tile : material.Fill) {
					add(materialLooks, tile);
				}
				for (const TerrainVariation& variation : material.Variations) {
					for (const TileRef& tile : variation.Tiles) {
						add(materialLooks, tile);
					}
				}
				for (const TerrainStrip& strip : material.Strips) {
					for (const TileRef& tile : strip.Tiles) {
						add(materialLooks, tile);
					}
				}
				for (const TileRef& tile : material.Corners) {
					add(materialLooks, tile);
				}
			}
		}
		auto findSimilar = [&](Vector2i cell, TileRef& tile, std::int32_t& imageIndex) {
			TerrainDetail detail = (isSimilarUsed ? changed->GetDetail(cell) : TerrainDetail::Full);
			if (detail == TerrainDetail::Full) {
				return false;
			}
			const Look* best = nullptr;
			float difference = std::numeric_limits<float>::max();
			for (const SmallVectorImpl<Look>* looks : { &materialLooks, &_looks, &newLooks }) {
				if (const Look* found = FindSimilar(*image, detail, ArrayView<const Look>(looks->data(), looks->size()), layout, difference)) {
					best = found;
				}
			}
			if (best == nullptr) {
				return false;
			}
			tile = best->Tile;
			imageIndex = best->Image;
			return true;
		};
		// What cells that are only inside of a shape become, by TerrainRaster::GetInsideKey() and their detail
		struct Inside
		{
			TileRef Tile;
			std::int32_t Image;
		};
		std::unordered_map<std::int32_t, Inside> insides;
		auto drawCell = [&](Vector2i cell) {
			if (isPinned(cell)) {
				return;
			}
			TileRef previous = GetPrevious(layerIndex, cell);
			TerrainRaster::CellKind kind = changed->Classify(cell);
			TileRef tile = {};
			std::int32_t imageIndex = -1, insideKey = -1;
			if (kind == TerrainRaster::CellKind::Inside) {
				const TileRef& shown = layer.GetTile(cell.X, cell.Y);
				bool isKept = (_terrain.FindCell(layerIndex, cell.X, cell.Y) != nullptr && changed->IsLaidInside(*_current, cell, shown));
				tile = (isKept ? shown : changed->GetInsideTile(cell));
				if (tile.IsEmpty()) {
					// The same as in another cell, a large shape has many of them
					insideKey = changed->GetInsideKey(cell);
					if (insideKey >= 0) {
						insideKey = insideKey * (std::int32_t(TerrainDetail::Lowest) + 1) + std::int32_t(changed->GetDetail(cell));
					}
					auto known = insides.find(insideKey);
					if (insideKey >= 0 && known != insides.end()) {
						tile = known->second.Tile;
						imageIndex = known->second.Image;
					} else {
						kind = TerrainRaster::CellKind::Edge;
					}
				}
			}
			if (kind == TerrainRaster::CellKind::Edge) {
				if (!changed->Draw(cell, *image)) {
					kind = TerrainRaster::CellKind::Outside;
				} else {
					const TerrainImage* before = _tiles.Get(previous);
					if (before != nullptr ? *before == *image : image->IsEmpty()) {
						// As if there were no terrain
						kind = TerrainRaster::CellKind::Outside;
					} else {
						tile = changed->FindAnimatedTile(*image);
						if (tile.IsEmpty()) {
							tile = changed->FindTile(*image);
						}
						if (tile.IsEmpty()) {
							// The tile that's there already, or a new one
							const TileRef& current = layer.GetTile(cell.X, cell.Y);
							const TerrainImage* shown = (_terrain.FindCell(layerIndex, cell.X, cell.Y) != nullptr ? _tiles.Get(current) : nullptr);
							std::uint64_t hash = image->GetHash();
							auto it = imageIndices.find(hash);
							if (shown != nullptr && *shown == *image) {
								tile = current;
							} else if (it != imageIndices.end()) {
								imageIndex = it->second;
							} else if (!findSimilar(cell, tile, imageIndex)) {
								imageIndex = std::int32_t(layout.Images.size());
								imageIndices.emplace(hash, imageIndex);
								if (isSimilarUsed) {
									newLooks.push_back(MakeLook(*image, TileRef{}, imageIndex));
								}
								layout.Images.push_back(Death::move(image));
								image = std::make_unique<TerrainImage>();
							}
						}
					}
				}
			}
			if (kind == TerrainRaster::CellKind::Outside) {
				release(cell);
			} else {
				if (insideKey >= 0) {
					insides.emplace(insideKey, Inside{ tile, imageIndex });
				}
				changes[ToCellKey(cell)] = Change{ cell, tile, imageIndex, true, -1, previous };
			}
		};
		// Drawn again only where something the cell depends on changed, and where a tile laid by a shape went away
		SmallVector<std::uint64_t, 0> released;
		for (const auto& [key, change] : changes) {
			released.push_back(key);
		}
		for (std::uint64_t key : released) {
			drawCell(FromCellKey(key));
		}
		Recti areas[] = { _current->GetArea(), changed->GetArea() };
		for (std::int32_t i = 0; i < 2; i++) {
			const Recti& area = areas[i];
			for (std::int32_t y = area.Y; y < area.Y + area.H; y++) {
				for (std::int32_t x = area.X; x < area.X + area.W; x++) {
					Vector2i cell(x, y);
					bool isDone = (i == 1 && x >= areas[0].X && y >= areas[0].Y && x < areas[0].X + areas[0].W && y < areas[0].Y + areas[0].H);
					if (isDone || _current->GetSignature(cell) == changed->GetSignature(cell)) {
						continue;
					}
					// Tiles laid by a shape are over those drawn
					const TerrainCell* owned = _terrain.FindCell(layerIndex, x, y);
					if ((owned == nullptr || owned->Shape < 0) && changes.find(ToCellKey(cell)) == changes.end() && !_current->IsSame(*changed, cell)) {
						drawCell(cell);
					}
				}
			}
		}

		// The shapes that lay tiles of the tile set over all of it, one after another
		if (_model != nullptr && _shapes != nullptr) {
			for (std::size_t i = 0; i < terrain.Shapes.size(); i++) {
				if (!isLaid(i) || !isLaidAgain[i]) {
					continue;
				}
				std::unordered_map<std::uint64_t, TileRef> laid;
				LayExistingTiles(terrain.Shapes[i], layer, [&](Vector2i cell) {
					auto it = changes.find(ToCellKey(cell));
					return (it != changes.end() && it->second.Image < 0 ? it->second.Tile : layer.GetTile(cell.X, cell.Y));
				}, isPinned, *_model, *_shapes, laid);
				for (const auto& [key, tile] : laid) {
					Vector2i cell = FromCellKey(key);
					changes[key] = Change{ cell, tile, -1, true, std::int32_t(i), GetPrevious(layerIndex, cell) };
				}
			}
		}

		// Always in the same order, so the same change gives the same level
		SmallVector<std::uint64_t, 0> keys;
		keys.reserve(changes.size());
		for (const auto& [key, change] : changes) {
			keys.push_back(key);
		}
		std::sort(keys.begin(), keys.end());
		for (std::uint64_t key : keys) {
			const Change& change = changes[key];
			// Left out if it's all the same, whoever wrote it
			const TerrainCell* owned = _terrain.FindCell(layerIndex, change.Cell.X, change.Cell.Y);
			bool isSameTile = (change.Image < 0 && change.Tile == layer.GetTile(change.Cell.X, change.Cell.Y));
			if (isSameTile && change.IsTerrain == (owned != nullptr)) {
				std::int32_t shape = (owned != nullptr && owned->Shape >= 0 ? newIndices[std::size_t(owned->Shape)] : -1);
				if (owned == nullptr || shape == change.Shape) {
					continue;
				}
			}
			layout.Changes.push_back(change);
		}
		// Images only cells that stay as they are had
		SmallVector<std::int32_t, 0> imageMap;
		imageMap.resize(layout.Images.size(), -1);
		SmallVector<std::unique_ptr<TerrainImage>, 0> images;
		for (Change& change : layout.Changes) {
			if (change.Image < 0) {
				continue;
			}
			std::int32_t& index = imageMap[std::size_t(change.Image)];
			if (index < 0) {
				index = std::int32_t(images.size());
				images.push_back(Death::move(layout.Images[std::size_t(change.Image)]));
			}
			change.Image = index;
		}
		layout.Images = Death::move(images);
	}

	bool TerrainBuilder::StoreTiles(const Layout& layout, ArrayView<const TileRef> used, TerrainData& terrain, SmallVectorImpl<TileRef>& images,
		std::unordered_map<std::uint16_t, std::uint16_t>& moved, std::unique_ptr<SetTerrainCommand::LevelTiles>& levelTiles, Error& error)
	{
		if (layout.Images.empty() && terrain.MadeTiles.empty()) {
			return true;
		}
		std::int32_t slot = FindLevelTileSet(_document);
		bool isNew = (slot < 0);
		Formats::TileSetData data;
		std::uint8_t flags = Formats::ExtraTileSetRecord::Embedded;
		std::uint16_t offset = 0;
		if (isNew) {
			if (layout.Images.empty()) {
				return true;
			}
			slot = std::int32_t(_document.ExtraTileSets.size());
			if (slot >= std::int32_t(TileRef::LastExtraTileSet)) {
				error = Error::TooManyTileSets;
				return false;
			}
			std::memcpy(data.Palette, _tiles.GetPalette(), sizeof(data.Palette));
			data.Resize(0);
		} else {
			const Formats::ExtraTileSetRecord& record = _document.ExtraTileSets[slot];
			const Formats::TileSetData* stored = _tiles.GetTileSet(record.Name);
			if (stored == nullptr) {
				error = Error::CannotStore;
				return false;
			}
			if (std::int32_t(record.Offset) + std::int32_t(record.Count) < stored->TileCount) {
				error = Error::PartlyUsedTileSet;
				return false;
			}
			data = *stored;
			flags = record.Flags;
			offset = record.Offset;
			if ((flags & Formats::ExtraTileSetRecord::Remapped) != 0 && (flags & Formats::ExtraTileSetRecord::TrueColor) == 0) {
				// The new tiles are in the palette of the level, so the others have to be too
				for (std::int32_t i = 0; i < data.TileCount; i++) {
					std::uint8_t* pixels = &data.Images[std::size_t(i) * Formats::TileSetData::ImageBytesPerTile];
					for (std::int32_t p = 0; p < TerrainImage::PixelCount && data.TrueColor[std::size_t(i)] == 0; p++) {
						pixels[p] = (pixels[p] != 0 ? record.Remapping[pixels[p]] : 0);
					}
				}
				flags &= ~Formats::ExtraTileSetRecord::Remapped;
			}
		}
		std::uint8_t source = std::uint8_t(slot + 1);
		std::int32_t oldCount = data.TileCount;

		// Which tiles are used by anything after the change
		// Only the cells of terrain of the layer can get them from another place
		SmallVector<bool, 0> isUsed, isMade, isFixed;
		isUsed.resize(std::size_t(oldCount), false);
		isFixed.resize(std::size_t(oldCount), false);
		isMade.resize(std::size_t(oldCount), false);
		auto markUsed = [&](const TileRef& tile) {
			std::size_t index = std::size_t(offset) + tile.Index;
			if (tile.Source == source && index < isUsed.size()) {
				isUsed[index] = true;
				isFixed[index] = true;
			}
		};
		auto markMovable = [&](const TileRef& tile) {
			std::size_t index = std::size_t(offset) + tile.Index;
			if (tile.Source == source && index < isUsed.size()) {
				isUsed[index] = true;
			}
		};
		const TerrainLayer& written = terrain.Layers.back();
		std::unordered_map<std::uint64_t, const Change*> changes;
		for (const Change& change : layout.Changes) {
			changes.emplace(ToCellKey(change.Cell), &change);
			if (change.Image < 0) {
				(change.IsTerrain ? markMovable(change.Tile) : markUsed(change.Tile));
			}
		}
		for (std::int32_t i = 0; i < std::int32_t(_document.Layers.size()); i++) {
			const DocumentLayer& layer = _document.Layers[i];
			for (std::int32_t y = 0; y < layer.GetHeight(); y++) {
				for (std::int32_t x = 0; x < layer.GetWidth(); x++) {
					const TileRef& tile = layer.GetTile(x, y);
					if (tile.Source == source && (i != layout.Layer || changes.find(ToCellKey(Vector2i(x, y))) == changes.end())) {
						auto cell = (i == layout.Layer ? std::lower_bound(written.Cells.begin(), written.Cells.end(), Vector2i(x, y), [](const TerrainCell& a, Vector2i b) {
							return (a.Y != b.Y ? a.Y < b.Y : a.X < b.X);
						}) : written.Cells.end());
						bool isWritten = (cell != written.Cells.end() && cell->X == x && cell->Y == y && cell->Written == tile);
						(isWritten ? markMovable(tile) : markUsed(tile));
					}
				}
			}
		}
		for (const DocumentAnimation& animation : _document.Animations) {
			for (const TileRef& frame : animation.Frames) {
				markUsed(frame);
			}
		}
		for (const TileRef& tile : used) {
			markUsed(tile);
		}
		// Those the level overrides were changed by hand, they look otherwise than they're stored
		SmallVector<bool, 0> isOverridden;
		isOverridden.resize(std::size_t(oldCount), false);
		auto markOverridden = [&](std::uint16_t tileId) {
			TileRef tile = _document.FromTileId(tileId, 0);
			markUsed(tile);
			if (tile.Source == source && std::size_t(offset) + tile.Index < isOverridden.size()) {
				isOverridden[std::size_t(offset) + tile.Index] = true;
			}
		};
		for (const Formats::TileDiffuseOverride& tile : _document.DiffuseOverrides) {
			markOverridden(tile.TileId);
		}
		for (const Formats::TileMaskOverride& tile : _document.MaskOverrides) {
			markOverridden(tile.TileId);
		}
		for (const TerrainLayer& layer : terrain.Layers) {
			for (const TerrainCell& cell : layer.Cells) {
				markUsed(cell.Previous);
			}
		}
		for (const TerrainMaterial& material : terrain.Materials) {
			for (const TileRef& tile : material.Fill) {
				markUsed(tile);
			}
			for (const TerrainStrip& strip : material.Strips) {
				for (const TileRef& tile : strip.Tiles) {
					markUsed(tile);
				}
			}
			for (const TileRef& tile : material.Corners) {
				markUsed(tile);
			}
			for (const TileRef& tile : material.UpperCorners) {
				markUsed(tile);
			}
			for (const TileRef& tile : material.UpperInnerCorners) {
				markUsed(tile);
			}
			for (const TileRef& tile : material.InnerCorners) {
				markUsed(tile);
			}
			for (const TileRef& tile : material.LowerCorners) {
				markUsed(tile);
			}
			for (const TerrainAnimation& animation : material.Animations) {
				for (const TileRef& tile : animation.Frames) {
					markUsed(tile);
				}
			}
			for (const TerrainVariation& variation : material.Variations) {
				for (const TileRef& tile : variation.Tiles) {
					markUsed(tile);
				}
			}
			for (const TerrainDecoration& decoration : material.Decorations) {
				for (const TileRef& tile : decoration.Tiles) {
					markUsed(tile);
				}
			}
		}
		for (const TileRef& tile : terrain.MadeTiles) {
			std::size_t index = std::size_t(offset) + tile.Index;
			if (tile.Source == source && index < isMade.size()) {
				isMade[index] = true;
			}
		}

		// The same tile if there's one already, then one that isn't used anymore, then a new one
		Formats::TileSetData fresh;
		fresh.Resize(std::int32_t(layout.Images.size()));
		for (std::size_t i = 0; i < layout.Images.size(); i++) {
			layout.Images[i]->CopyTo(fresh, std::int32_t(i));
		}
		bool isChanged = false;
		SmallVector<std::int32_t, 0> targets;
		targets.resize(layout.Images.size(), -1);
		if (!layout.Images.empty()) {
			std::unordered_multimap<std::uint64_t, std::int32_t> known;
			for (std::int32_t i = offset; i < oldCount; i++) {
				if (!isOverridden[std::size_t(i)]) {
					known.emplace(HashTileOf(data, i), i);
				}
			}
			auto isSame = [&](std::int32_t a, std::int32_t b) {
				std::size_t imageBytes = std::size_t(Formats::TileSetData::ImageBytesPerTile), maskBytes = std::size_t(Formats::TileSetData::MaskBytesPerTile);
				std::size_t pixelBytes = (fresh.TrueColor[std::size_t(a)] != 0 ? imageBytes : std::size_t(TerrainImage::PixelCount));
				return (fresh.TrueColor[std::size_t(a)] == data.TrueColor[std::size_t(b)] &&
					std::memcmp(&fresh.Images[std::size_t(a) * imageBytes], &data.Images[std::size_t(b) * imageBytes], pixelBytes) == 0 &&
					std::memcmp(&fresh.Masks[std::size_t(a) * maskBytes], &data.Masks[std::size_t(b) * maskBytes], maskBytes) == 0);
			};
			for (std::size_t i = 0; i < targets.size(); i++) {
				auto range = known.equal_range(HashTileOf(fresh, std::int32_t(i)));
				for (auto it = range.first; it != range.second; ++it) {
					if (isSame(std::int32_t(i), it->second)) {
						targets[i] = it->second;
						isUsed[std::size_t(it->second)] = true;
						break;
					}
				}
			}
			std::int32_t nextFree = offset;
			for (std::size_t i = 0; i < targets.size(); i++) {
				if (targets[i] >= 0) {
					continue;
				}
				while (nextFree < oldCount && (isUsed[std::size_t(nextFree)] || !isMade[std::size_t(nextFree)])) {
					nextFree++;
				}
				targets[i] = nextFree++;
			}
		}
		std::int32_t newCount = oldCount;
		for (std::int32_t target : targets) {
			newCount = std::max(newCount, target + 1);
		}
		std::int64_t added = std::int64_t(newCount - oldCount);
		if (std::int64_t(std::max<std::int32_t>(_document.GetStaticTileCount(), 0)) + added + std::int64_t(_document.Animations.size()) > std::int64_t(UINT16_MAX) + 1 ||
			newCount > UINT16_MAX) {
			error = Error::TooManyTiles;
			return false;
		}
		if (newCount != oldCount) {
			data.Resize(newCount);
			isUsed.resize(std::size_t(newCount), true);
			for (std::int32_t i = oldCount; i < newCount; i++) {
				terrain.MadeTiles.push_back(TileRef{ std::uint16_t(i - offset), source, 0 });
				isMade.push_back(true);
			}
			isChanged = true;
		}
		for (std::size_t i = 0; i < targets.size(); i++) {
			std::size_t imageBytes = std::size_t(Formats::TileSetData::ImageBytesPerTile), maskBytes = std::size_t(Formats::TileSetData::MaskBytesPerTile);
			std::size_t target = std::size_t(targets[i]);
			if (data.TrueColor[target] != fresh.TrueColor[i] || std::memcmp(&data.Images[target * imageBytes], &fresh.Images[i * imageBytes], imageBytes) != 0 ||
				std::memcmp(&data.Masks[target * maskBytes], &fresh.Masks[i * maskBytes], maskBytes) != 0) {
				std::memcpy(&data.Images[target * imageBytes], &fresh.Images[i * imageBytes], imageBytes);
				std::memcpy(&data.Masks[target * maskBytes], &fresh.Masks[i * maskBytes], maskBytes);
				data.TrueColor[target] = fresh.TrueColor[i];
				isChanged = true;
			}
			isUsed[target] = true;
			images.push_back(TileRef{ std::uint16_t(targets[i] - offset), source, 0 });
		}

		// If there are many of them that aren't used anymore, those at the end take their places
		std::int32_t freeCount = 0, madeCount = 0;
		for (std::int32_t i = offset; i < newCount; i++) {
			madeCount += (isMade[std::size_t(i)] ? 1 : 0);
			freeCount += (isMade[std::size_t(i)] && !isUsed[std::size_t(i)] ? 1 : 0);
		}
		isFixed.resize(isUsed.size(), false);
		if (freeCount > std::max(madeCount / 8, MostUnused)) {
			for (std::int32_t from = newCount - 1, to = offset; to < from; ) {
				if (!isMade[std::size_t(from)] || !isUsed[std::size_t(from)] || isFixed[std::size_t(from)]) {
					from--;
				} else if (!isMade[std::size_t(to)] || isUsed[std::size_t(to)]) {
					to++;
				} else {
					std::size_t imageBytes = std::size_t(Formats::TileSetData::ImageBytesPerTile), maskBytes = std::size_t(Formats::TileSetData::MaskBytesPerTile);
					std::memcpy(&data.Images[std::size_t(to) * imageBytes], &data.Images[std::size_t(from) * imageBytes], imageBytes);
					std::memcpy(&data.Masks[std::size_t(to) * maskBytes], &data.Masks[std::size_t(from) * maskBytes], maskBytes);
					data.TrueColor[std::size_t(to)] = data.TrueColor[std::size_t(from)];
					isUsed[std::size_t(to)] = true;
					isUsed[std::size_t(from)] = false;
					moved.emplace(std::uint16_t(from - offset), std::uint16_t(to - offset));
					isChanged = true;
				}
			}
			for (TileRef& image : images) {
				auto it = moved.find(image.Index);
				image.Index = (it != moved.end() ? it->second : image.Index);
			}
		}

		// Tiles at the end that aren't used anymore go away, one stays, a tile set can't be without any
		std::int32_t kept = newCount;
		while (kept > std::int32_t(offset) + 1 && isMade[std::size_t(kept - 1)] && !isUsed[std::size_t(kept - 1)]) {
			kept--;
		}
		if (kept != newCount) {
			data.Resize(kept);
			terrain.MadeTiles.erase(std::remove_if(terrain.MadeTiles.begin(), terrain.MadeTiles.end(), [&](const TileRef& tile) {
				return (tile.Source == source && std::int32_t(offset) + tile.Index >= kept);
			}), terrain.MadeTiles.end());
			isChanged = true;
		}
		if (!isChanged) {
			return true;
		}

		if (data.HasTrueColorTiles() && (flags & Formats::ExtraTileSetRecord::Remapped) == 0) {
			flags |= Formats::ExtraTileSetRecord::TrueColor;
		}
		MemoryStream stream(65536);
		if (!Formats::TileSetFile::Write(stream, data)) {
			error = Error::CannotStore;
			return false;
		}
		levelTiles = std::make_unique<SetTerrainCommand::LevelTiles>();
		levelTiles->Slot = slot;
		if (isNew) {
			levelTiles->Record = {};
			levelTiles->Record.Name = LevelTileSetName;
		} else {
			// All but the tiles, which are given to it below
			const Formats::ExtraTileSetRecord& record = _document.ExtraTileSets[slot];
			levelTiles->Record.Name = record.Name;
			levelTiles->Record.AlternatePalette = record.AlternatePalette;
			std::memcpy(levelTiles->Record.Remapping, record.Remapping, sizeof(record.Remapping));
		}
		levelTiles->Record.Flags = flags;
		levelTiles->Record.Offset = offset;
		levelTiles->Record.Count = std::uint16_t(data.TileCount - offset);
		levelTiles->Record.Data.resize_for_overwrite(std::size_t(stream.GetSize()));
		std::memcpy(levelTiles->Record.Data.data(), stream.GetBuffer(), levelTiles->Record.Data.size());
		return true;
	}

	namespace
	{
		// The animation of a tile of any material, with the flags it has to have as an animated one
		const TerrainAnimation* FindAnimation(const TerrainData& terrain, const TileRef& tile, std::uint8_t& flags)
		{
			if (tile.IsEmpty() || tile.IsAnimated()) {
				return nullptr;
			}
			for (const TerrainMaterial& material : terrain.Materials) {
				for (const TerrainAnimation& animation : material.Animations) {
					if (!animation.Frames.empty() && animation.Frames[0].Index == tile.Index && animation.Frames[0].Source == tile.Source) {
						flags = std::uint8_t(tile.Flags ^ animation.Frames[0].Flags);
						return &animation;
					}
				}
			}
			return nullptr;
		}

		std::int32_t FindAnimated(const LevelDocument& document, const TerrainAnimation& animation)
		{
			for (std::size_t i = 0; i < document.Animations.size(); i++) {
				const SmallVectorImpl<TileRef>& frames = document.Animations[i].Frames;
				if (frames.size() == animation.Frames.size() && std::equal(frames.begin(), frames.end(), animation.Frames.begin())) {
					return std::int32_t(i);
				}
			}
			return -1;
		}
	}

	void TerrainBuilder::FindMissingAnimations(const TerrainData& changed, const Layout& layout, SmallVectorImpl<TerrainAnimation>& animations) const
	{
		for (const Change& change : layout.Changes) {
			std::uint8_t flags;
			const TerrainAnimation* animation = (change.IsTerrain && change.Image < 0 ? FindAnimation(changed, change.Tile, flags) : nullptr);
			if (animation != nullptr && FindAnimated(_document, *animation) < 0 && std::find(animations.begin(), animations.end(), *animation) == animations.end()) {
				animations.push_back(*animation);
			}
		}
	}

	void TerrainBuilder::UseAnimations(const TerrainData& changed, Layout& layout) const
	{
		for (Change& change : layout.Changes) {
			std::uint8_t flags = 0;
			const TerrainAnimation* animation = (change.IsTerrain && change.Image < 0 ? FindAnimation(changed, change.Tile, flags) : nullptr);
			std::int32_t index = (animation != nullptr ? FindAnimated(_document, *animation) : -1);
			if (index >= 0) {
				change.Tile = TileRef{ std::uint16_t(index), TileRef::Animated, flags };
			}
		}
	}

	std::unique_ptr<SetTerrainCommand> TerrainBuilder::MakeCommand(const TerrainData& changed, const Layout& layout, ArrayView<const TileRef> used, String name, Error& error)
	{
		error = Error::None;
		if (layout.Layer < 0 || layout.Layer >= std::int32_t(_document.Layers.size())) {
			error = Error::CannotStore;
			return nullptr;
		}
		// The cells as the level has them, with the changes, the shapes and the materials as they should be
		TerrainData terrain;
		terrain.Materials = changed.Materials;
		terrain.Shapes = changed.Shapes;
		terrain.MadeTiles = _terrain.MadeTiles;
		SmallVector<std::int32_t, 0> newIndices;
		MatchShapes(changed, newIndices);
		std::unordered_map<std::uint64_t, const Change*> changes;
		for (const Change& change : layout.Changes) {
			changes.emplace(ToCellKey(change.Cell), &change);
		}
		const DocumentLayer& layer = _document.Layers[layout.Layer];
		TerrainLayer target;
		target.Layer = layout.Layer;
		for (const TerrainLayer& source : _terrain.Layers) {
			TerrainLayer copied;
			copied.Layer = source.Layer;
			copied.Neighbors = source.Neighbors;
			for (TerrainCell cell : source.Cells) {
				if (cell.Shape >= 0) {
					cell.Shape = newIndices[std::size_t(cell.Shape)];
				}
				if (source.Layer == layout.Layer) {
					if (changes.find(ToCellKey(Vector2i(cell.X, cell.Y))) != changes.end()) {
						continue;
					}
					target.Cells.push_back(cell);
				} else {
					copied.Cells.push_back(cell);
				}
			}
			if (source.Layer != layout.Layer) {
				terrain.Layers.push_back(Death::move(copied));
			}
		}
		for (const Change& change : layout.Changes) {
			if (change.IsTerrain) {
				target.Cells.push_back(TerrainCell{ change.Cell.X, change.Cell.Y, change.Tile, change.Previous, change.Shape });
			}
		}
		std::sort(target.Cells.begin(), target.Cells.end(), [](const TerrainCell& a, const TerrainCell& b) {
			return (a.Y != b.Y ? a.Y < b.Y : a.X < b.X);
		});
		terrain.Layers.push_back(Death::move(target));

		SmallVector<TileRef, 0> images;
		std::unique_ptr<SetTerrainCommand::LevelTiles> levelTiles;
		std::unordered_map<std::uint16_t, std::uint16_t> moved;
		if (!StoreTiles(layout, used, terrain, images, moved, levelTiles, error)) {
			return nullptr;
		}
		std::int32_t levelTileSet = FindLevelTileSet(_document);
		auto follow = [&moved, levelTileSet](TileRef tile) {
			auto it = (tile.Source == std::uint8_t(levelTileSet + 1) && levelTileSet >= 0 ? moved.find(tile.Index) : moved.end());
			tile.Index = (it != moved.end() ? it->second : tile.Index);
			return tile;
		};
		auto tiles = std::make_unique<SetTilesCommand>(_document, layout.Layer, name);
		for (const Change& change : layout.Changes) {
			TileRef tile = (change.Image >= 0 ? images[std::size_t(change.Image)] : (change.IsTerrain ? follow(change.Tile) : change.Tile));
			tiles->Set(change.Cell.X, change.Cell.Y, tile);
		}
		for (TerrainCell& cell : terrain.Layers.back().Cells) {
			auto it = changes.find(ToCellKey(Vector2i(cell.X, cell.Y)));
			if (it != changes.end()) {
				cell.Written = (it->second->Image >= 0 ? images[std::size_t(it->second->Image)] : follow(cell.Written));
			} else if (!moved.empty() && layer.GetTile(cell.X, cell.Y) == cell.Written) {
				TileRef tile = follow(cell.Written);
				if (tile != cell.Written) {
					cell.Written = tile;
					tiles->Set(cell.X, cell.Y, tile);
				}
			}
		}
		tiles->Seal();
		// Cells changed by hand aren't of terrain any longer once no shape is near them, until then they stay known, the
		// terrain around was drawn without them
		std::unique_ptr<TerrainRaster> raster = MakeRaster(changed, layout.Layer);
		TerrainLayer& cells = terrain.Layers.back();
		cells.Cells.erase(std::remove_if(cells.Cells.begin(), cells.Cells.end(), [&](const TerrainCell& cell) {
			if (changes.find(ToCellKey(Vector2i(cell.X, cell.Y))) != changes.end() || layer.GetTile(cell.X, cell.Y) == cell.Written) {
				return false;
			}
			return (cell.Shape < 0 && raster->GetSignature(Vector2i(cell.X, cell.Y)) == 0);
		}), cells.Cells.end());
		// All of the terrain goes with what is beside it now
		FindNeighbors(layer, cells.Cells, [&](Vector2i cell) {
			auto it = changes.find(ToCellKey(cell));
			return (it != changes.end() ? it->second->Tile : layer.GetTile(cell.X, cell.Y));
		}, cells.Neighbors);
		terrain.RemoveUnusedMaterials();
		return std::make_unique<SetTerrainCommand>(_document, terrain, tiles->IsEmpty() ? nullptr : Death::move(tiles), Death::move(levelTiles), Death::move(name));
	}
}

#endif
