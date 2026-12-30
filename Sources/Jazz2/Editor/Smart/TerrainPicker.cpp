#include "TerrainPicker.h"

#if defined(WITH_EDITOR)

#include "SmartTileModel.h"
#include "TileShapes.h"
#include "../Common/BezierPath.h"
#include "../Common/ToolMath.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace Jazz2::Editor
{
	namespace
	{
		using ToolMath::HashCell;
		using ToolMath::IsSolidTile;
		using ToolMath::NeighborOffsets;
		using ToolMath::PositiveModulo;
		inline std::uint64_t ToKey(Vector2i cell) { return ToolMath::ToCellKey(cell); }
		inline Vector2i FromKey(std::uint64_t key) { return ToolMath::FromCellKey(key); }

		// The outline as fine points, an open one from left to right, as the tiles are laid along it column by column
		void SampleShape(const TerrainShape& shape, SmallVectorImpl<Vector2f>& line)
		{
			SmallVector<BezierPath::Point, 0> points;
			BezierPath::Sample(shape.Nodes, shape.IsClosed(), points);
			for (const BezierPath::Point& point : points) {
				line.push_back(point.Pos);
			}
			if (!shape.IsClosed() && line.size() >= 2) {
				if (line.back().X < line.front().X) {
					std::reverse(line.begin(), line.end());
				}
				for (std::size_t i = 1; i < line.size(); i++) {
					line[i].X = std::max(line[i].X, line[i - 1].X);
				}
			}
		}

		// The height of a line at a position, of the fine points of a line that goes from left to right
		float GetLineY(ArrayView<const Vector2f> line, float x)
		{
			if (line.empty()) {
				return 0.0f;
			}
			x = std::clamp(x, line.front().X, line.back().X);
			for (std::size_t i = 0; i + 1 < line.size(); i++) {
				if (x <= line[i + 1].X) {
					float span = line[i + 1].X - line[i].X;
					float t = (span > 0.0f ? (x - line[i].X) / span : 0.0f);
					return line[i].Y + (line[i + 1].Y - line[i].Y) * t;
				}
			}
			return line.back().Y;
		}

		// Where a closed line crosses a horizontal line, sorted from the left
		void GetRowCrossings(ArrayView<const Vector2f> polygon, float y, SmallVectorImpl<float>& crossings)
		{
			crossings.clear();
			for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
				const Vector2f& a = polygon[i];
				const Vector2f& b = polygon[j];
				if ((a.Y > y) != (b.Y > y)) {
					crossings.push_back(a.X + (b.X - a.X) * (y - a.Y) / (b.Y - a.Y));
				}
			}
			std::sort(crossings.begin(), crossings.end());
		}

		std::int32_t FloorDiv(std::int32_t value, std::int32_t divisor)
		{
			return (value >= 0 ? value / divisor : -((-value + divisor - 1) / divisor));
		}

		// Where a closed line crosses a vertical line, sorted from the top
		void GetCrossings(ArrayView<const Vector2f> polygon, float x, SmallVectorImpl<float>& crossings)
		{
			crossings.clear();
			for (std::size_t i = 0, j = polygon.size() - 1; i < polygon.size(); j = i++) {
				const Vector2f& a = polygon[i];
				const Vector2f& b = polygon[j];
				if ((a.X > x) != (b.X > x)) {
					crossings.push_back(a.Y + (b.Y - a.Y) * (x - a.X) / (b.X - a.X));
				}
			}
			std::sort(crossings.begin(), crossings.end());
		}

		// The tiles of a layer as they are without the shape, by their positions in the layer
		struct LayerCells
		{
			const DocumentLayer& Layer;
			Function<TileRef(Vector2i)>& GetTile;
			bool RepeatX;
			bool RepeatY;

			LayerCells(const DocumentLayer& layer, Function<TileRef(Vector2i)>& getTile)
				: Layer(layer), GetTile(getTile),
					RepeatX(!layer.IsSpriteLayer() && (layer.Record.Flags & Formats::LayerRecord::RepeatX) != 0),
					RepeatY(!layer.IsSpriteLayer() && (layer.Record.Flags & Formats::LayerRecord::RepeatY) != 0)
			{
			}

			// The tile a cell shows, wrapped around a layer that repeats, `false` outside of the layer
			bool Wrap(Vector2i cell, Vector2i& tile) const
			{
				std::int32_t width = Layer.GetWidth(), height = Layer.GetHeight();
				if (width <= 0 || height <= 0) {
					return false;
				}
				tile = cell;
				if (RepeatX) {
					tile.X = PositiveModulo(tile.X, width);
				} else if (tile.X < 0 || tile.X >= width) {
					return false;
				}
				if (RepeatY) {
					tile.Y = PositiveModulo(tile.Y, height);
				} else if (tile.Y < 0 || tile.Y >= height) {
					return false;
				}
				return true;
			}

			// Limits cells along an axis to those that can be laid, a line can't loop forever on points far away: the
			// layer and a cell around it, or a single round of a layer that repeats
			void ClampRange(std::int32_t& from, std::int32_t& to, bool horizontal) const
			{
				std::int32_t size = (horizontal ? Layer.GetWidth() : Layer.GetHeight());
				if (horizontal ? RepeatX : RepeatY) {
					to = std::min<std::int32_t>(to, from + size - 1);
				} else {
					from = std::max<std::int32_t>(from, -1);
					to = std::min<std::int32_t>(to, size);
				}
			}

			TileRef Get(Vector2i tile) const
			{
				return GetTile(tile);
			}
		};
	}

	void LayExistingTiles(const TerrainShape& shape, const DocumentLayer& layer, Function<TileRef(Vector2i)>&& getTile, Function<bool(Vector2i)>&& isPinned,
		SmartTileModel& model, const TileShapes& shapes, std::unordered_map<std::uint64_t, TileRef>& laid)
	{
		SmallVector<Vector2f, 0> line;
		SampleShape(shape, line);
		if (line.size() < 2 || shapes.GetSurfaces().empty()) {
			return;
		}
		LayerCells state(layer, getTile);
		std::unordered_map<std::uint64_t, TileRef> decided;

		bool spriteLayer = state.Layer.IsSpriteLayer();
		// Cells are positions in the layer, unwrapped; the ground made solid there, those of the surface keep the
		// pieces of ground chosen for them
		std::unordered_map<std::uint64_t, bool> solid;
		std::unordered_set<std::uint64_t> surface;
		auto cellTile = [&](Vector2i cell, TileRef& tile) {
			Vector2i wrapped;
			if (!state.Wrap(cell, wrapped)) {
				return false;
			}
			tile = state.Get(wrapped);
			return true;
		};
		auto isLeftAlone = [&](Vector2i cell) {
			Vector2i wrapped;
			return (state.Wrap(cell, wrapped) && isPinned(wrapped));
		};
		auto isSolid = [&](Vector2i cell) {
			auto it = solid.find(ToKey(cell));
			if (it != solid.end()) {
				return it->second;
			}
			TileRef tile;
			// Outside of the layer counts as solid, as the levels were learned
			return (!cellTile(cell, tile) || IsSolidTile(tile));
		};
		auto currentTile = [&](Vector2i cell, TileRef& tile) {
			auto it = decided.find(ToKey(cell));
			if (it != decided.end()) {
				tile = it->second;
				return true;
			}
			return cellTile(cell, tile);
		};
		auto getNeighbors = [&](Vector2i cell) {
			std::uint8_t neighbors = 0;
			for (std::int32_t i = 0; i < 8; i++) {
				if (isSolid(Vector2i(cell.X + NeighborOffsets[i][0], cell.Y + NeighborOffsets[i][1]))) {
					neighbors |= std::uint8_t(1 << i);
				}
			}
			return neighbors;
		};
		auto markSolid = [&](Vector2i cell) {
			if (!isLeftAlone(cell)) {
				solid[ToKey(cell)] = true;
			}
		};

		// A piece of solid ground for anything the learned tiles can't fill, the flat one the levels use the most
		TileRef fullTile = shapes.GetSurfaces().front().Tile;
		{
			float best = -1e30f;
			for (const TileShapes::Surface& s : shapes.GetSurfaces()) {
				if (s.Left < 1.0f && s.Right < 1.0f && s.Error < 0.5f && s.Tile.Flags == 0) {
					float score = std::log(1.0f + float(model.GetSurfaceUsage(s.Tile)));
					if (score > best) {
						best = score;
						fullTile = s.Tile;
					}
				}
			}
		}

		// First where the ground is, the cells its surface goes through get pieces that follow the line
		struct SurfaceCell
		{
			Vector2i Cell;
			float Left;
			float Right;
			bool Ceiling;
		};
		SmallVector<SurfaceCell, 0> surfaceCells;
		auto addSurface = [&](Vector2i cell, float left, float right, bool ceiling) {
			surfaceCells.push_back(SurfaceCell{ cell, std::clamp(left, 0.0f, 32.0f), std::clamp(right, 0.0f, 32.0f), ceiling });
			surface.insert(ToKey(cell));
		};

		if (shape.Kind == TerrainKind::Ground || shape.Kind == TerrainKind::Band) {
			std::int32_t cx1 = std::int32_t(std::floor(line.front().X / 32.0f));
			std::int32_t cx2 = std::int32_t(std::floor((line.back().X - 0.5f) / 32.0f));
			state.ClampRange(cx1, cx2, true);
			for (std::int32_t cx = cx1; cx <= cx2; cx++) {
				float yl = GetLineY(line, cx * 32.0f), yr = GetLineY(line, cx * 32.0f + 32.0f);
				std::int32_t cyTop = std::int32_t(std::floor(std::min(yl, yr) / 32.0f));
				std::int32_t cyBottom = std::int32_t(std::floor(std::max(yl, yr) / 32.0f));
				state.ClampRange(cyTop, cyBottom, false);
				std::int32_t lowest = cyTop;
				for (std::int32_t cy = cyTop; cy <= cyBottom; cy++) {
					Vector2i cell(cx, cy);
					TileRef existing;
					if (!cellTile(cell, existing)) {
						continue;
					}
					float dl = yl - cy * 32.0f, dr = yr - cy * 32.0f;
					if (dl >= 31.0f && dr >= 31.0f) {
						// The line is below the cell
						continue;
					}
					lowest = cy;
					if (isLeftAlone(cell)) {
						continue;
					}
					solid[ToKey(cell)] = true;
					if (dl >= 0.0f || dr >= 0.0f) {
						addSurface(cell, dl, dr, false);
					}
				}

				// Ground below the surface goes down to the ground that's there, a band is as thick as its depth
				for (std::int32_t depth = 1; depth <= shape.Depth - (shape.Kind == TerrainKind::Band ? 1 : 0); depth++) {
					Vector2i cell(cx, lowest + depth);
					TileRef existing;
					if (!cellTile(cell, existing) || (shape.Kind == TerrainKind::Ground && IsSolidTile(existing))) {
						break;
					}
					markSolid(cell);
				}
			}
		} else if (shape.Kind == TerrainKind::Ceiling) {
			std::int32_t cx1 = std::int32_t(std::floor(line.front().X / 32.0f));
			std::int32_t cx2 = std::int32_t(std::floor((line.back().X - 0.5f) / 32.0f));
			state.ClampRange(cx1, cx2, true);
			for (std::int32_t cx = cx1; cx <= cx2; cx++) {
				float yl = GetLineY(line, cx * 32.0f), yr = GetLineY(line, cx * 32.0f + 32.0f);
				std::int32_t cyTop = std::int32_t(std::floor(std::min(yl, yr) / 32.0f));
				std::int32_t cyBottom = std::int32_t(std::floor(std::max(yl, yr) / 32.0f));
				state.ClampRange(cyTop, cyBottom, false);
				std::int32_t highest = cyBottom;
				for (std::int32_t cy = cyBottom; cy >= cyTop; cy--) {
					Vector2i cell(cx, cy);
					TileRef existing;
					if (!cellTile(cell, existing)) {
						continue;
					}
					// Depth of the bottom of the solid part from the top of the cell
					float dl = yl - cy * 32.0f, dr = yr - cy * 32.0f;
					if (dl <= 1.0f && dr <= 1.0f) {
						// The line is above the cell
						continue;
					}
					highest = cy;
					if (isLeftAlone(cell)) {
						continue;
					}
					solid[ToKey(cell)] = true;
					if (dl < 32.0f || dr < 32.0f) {
						addSurface(cell, dl, dr, true);
					}
				}
				for (std::int32_t depth = 1; depth <= shape.Depth; depth++) {
					Vector2i cell(cx, highest - depth);
					TileRef existing;
					if (!cellTile(cell, existing) || IsSolidTile(existing)) {
						break;
					}
					markSolid(cell);
				}
			}
		} else {
			// A closed shape, the cells mostly inside of it are solid
			float minX = 1e30f, minY = 1e30f, maxX = -1e30f, maxY = -1e30f;
			for (const Vector2f& p : line) {
				minX = std::min(minX, p.X);
				minY = std::min(minY, p.Y);
				maxX = std::max(maxX, p.X);
				maxY = std::max(maxY, p.Y);
			}
			std::int32_t cx1 = std::int32_t(std::floor(minX / 32.0f)), cx2 = std::int32_t(std::floor(maxX / 32.0f));
			std::int32_t cy1 = std::int32_t(std::floor(minY / 32.0f)), cy2 = std::int32_t(std::floor(maxY / 32.0f));
			state.ClampRange(cx1, cx2, true);
			state.ClampRange(cy1, cy2, false);
			std::unordered_set<std::uint64_t> inside;
			SmallVector<float, 8> crossings;
			if (cx1 <= cx2) {
				// 4 by 4 samples in a cell, the samples of a row are inside between the crossings of the line, so each row
				// of them is found at once
				std::int32_t columns = cx2 - cx1 + 1;
				SmallVector<std::uint8_t, 0> counts;
				counts.resize(std::size_t(columns));
				for (std::int32_t cy = cy1; cy <= cy2; cy++) {
					std::fill(counts.begin(), counts.end(), std::uint8_t(0));
					for (std::int32_t sy = 0; sy < 4; sy++) {
						GetRowCrossings(line, cy * 32.0f + sy * 8.0f + 4.0f, crossings);
						for (std::size_t k = 0; k + 1 < crossings.size(); k += 2) {
							// Samples at x = 8 * s + 4 with crossings[k] <= x < crossings[k + 1]
							std::int32_t first = std::int32_t(std::ceil((crossings[k] - 4.0f) / 8.0f));
							std::int32_t last = std::int32_t(std::ceil((crossings[k + 1] - 4.0f) / 8.0f)) - 1;
							first = std::max<std::int32_t>(first, cx1 * 4);
							last = std::min<std::int32_t>(last, cx2 * 4 + 3);
							for (std::int32_t s = first; s <= last; s++) {
								counts[std::size_t(FloorDiv(s, 4) - cx1)]++;
							}
						}
					}
					for (std::int32_t cx = cx1; cx <= cx2; cx++) {
						TileRef existing;
						if (counts[std::size_t(cx - cx1)] >= 8 && cellTile(Vector2i(cx, cy), existing)) {
							inside.insert(ToKey(Vector2i(cx, cy)));
						}
					}
				}
			}
			// The edge of the shape near a cell, at the left and the right edge of the cell, the topmost or the lowest
			auto edgeDepth = [&](Vector2i cell, float x, bool top) {
				GetCrossings(line, x, crossings);
				float best = (top ? 0.0f : 32.0f);
				bool found = false;
				for (float y : crossings) {
					float depth = y - cell.Y * 32.0f;
					if (depth >= -16.0f && depth <= 48.0f) {
						if (!found || (top ? depth < best : depth > best)) {
							best = depth;
							found = true;
						}
					}
				}
				return best;
			};
			for (std::uint64_t key : inside) {
				Vector2i cell = FromKey(key);
				if (isLeftAlone(cell)) {
					continue;
				}
				solid[key] = true;
				bool openAbove = (inside.find(ToKey(Vector2i(cell.X, cell.Y - 1))) == inside.end());
				bool openBelow = (inside.find(ToKey(Vector2i(cell.X, cell.Y + 1))) == inside.end());
				if (openAbove) {
					addSurface(cell, edgeDepth(cell, cell.X * 32.0f + 0.5f, true), edgeDepth(cell, cell.X * 32.0f + 31.5f, true), false);
				} else if (openBelow) {
					addSurface(cell, edgeDepth(cell, cell.X * 32.0f + 0.5f, false), edgeDepth(cell, cell.X * 32.0f + 31.5f, false), true);
				}
			}
		}

		// Then the pieces of ground closest to the line, of those the levels use with the same neighbors, going well with
		// the one on the left, from the left
		std::sort(surfaceCells.begin(), surfaceCells.end(), [](const SurfaceCell& a, const SurfaceCell& b) {
			return (a.Cell.X != b.Cell.X ? a.Cell.X < b.Cell.X : a.Cell.Y < b.Cell.Y);
		});
		for (const SurfaceCell& target : surfaceCells) {
			std::uint8_t neighbors = getNeighbors(target.Cell);
			TileRef left;
			bool hasLeft = currentTile(Vector2i(target.Cell.X - 1, target.Cell.Y), left);
			const TileShapes::Surface* best = nullptr;
			float bestScore = -1e30f;
			for (const TileShapes::Surface& s : (target.Ceiling ? shapes.GetCeilings() : shapes.GetSurfaces())) {
				float cost = std::abs(s.Left - target.Left) + std::abs(s.Right - target.Right) + 2.0f * s.Error;
				float score = -0.15f * cost + 1.0f * std::log(1.0f + float(model.GetCount(neighbors, spriteLayer, s.Tile)));
				if (!target.Ceiling) {
					score += 0.3f * std::log(1.0f + float(model.GetSurfaceUsage(s.Tile)));
				}
				if (hasLeft) {
					score += 0.8f * std::log(1.0f + float(model.GetRightPair(left, s.Tile)));
				}
				std::uint32_t h = (HashCell(target.Cell) ^ (std::uint32_t(s.Tile.Index) * 0x9E3779B1u)) * 0x85EBCA6Bu;
				score += 0.15f * float((h >> 8) & 0xFFFF) / 65535.0f;
				if (score > bestScore) {
					bestScore = score;
					best = &s;
				}
			}
			if (best != nullptr) {
				decided[ToKey(target.Cell)] = best->Tile;
			}
		}

		// The tiles under the surface and around the ground by their neighbors, from the left and from the top
		SmallVector<std::uint64_t, 0> toChoose;
		for (const auto& [key, isCellSolid] : solid) {
			if (isCellSolid && surface.find(key) == surface.end()) {
				toChoose.push_back(key);
			}
		}
		for (const auto& [key, isCellSolid] : solid) {
			Vector2i cell = FromKey(key);
			for (std::int32_t i = 0; i < 8; i++) {
				Vector2i neighbor(cell.X + NeighborOffsets[i][0], cell.Y + NeighborOffsets[i][1]);
				TileRef tile;
				if (solid.find(ToKey(neighbor)) == solid.end() && !isLeftAlone(neighbor) && cellTile(neighbor, tile) && SmartTileModel::IsModelTile(tile)) {
					toChoose.push_back(ToKey(neighbor));
				}
			}
		}
		std::sort(toChoose.begin(), toChoose.end(), [](std::uint64_t a, std::uint64_t b) {
			Vector2i ca = FromKey(a), cb = FromKey(b);
			return (ca.Y != cb.Y ? ca.Y < cb.Y : ca.X < cb.X);
		});
		toChoose.erase(std::unique(toChoose.begin(), toChoose.end()), toChoose.end());
		for (std::uint64_t key : toChoose) {
			Vector2i cell = FromKey(key);
			std::uint8_t neighbors = getNeighbors(cell);
			TileRef existing;
			// Tiles around the new ground stay as they are if the levels use them so too
			bool isNeighbor = (solid.find(key) == solid.end() && cellTile(cell, existing));
			if (isNeighbor && model.Fits(neighbors, spriteLayer, existing)) {
				continue;
			}
			auto neighborTile = [&](std::int32_t ox, std::int32_t oy, TileRef& tile) {
				return (currentTile(Vector2i(cell.X + ox, cell.Y + oy), tile) && SmartTileModel::IsModelTile(tile));
			};
			TileRef left, up, right, down, picked;
			bool hasLeft = neighborTile(-1, 0, left), hasUp = neighborTile(0, -1, up);
			bool hasRight = neighborTile(1, 0, right), hasDown = neighborTile(0, 1, down);
			if (model.Pick(neighbors, spriteLayer, hasLeft ? &left : nullptr, hasUp ? &up : nullptr,
				hasRight ? &right : nullptr, hasDown ? &down : nullptr, HashCell(cell), picked, isNeighbor ? &existing : nullptr)) {
				decided[key] = picked;
			} else if (solid.find(key) != solid.end()) {
				decided[key] = fullTile;
			}
		}

		// A line longer than a layer that repeats goes over some of its tiles twice, the first one is kept
		for (const auto& [key, tile] : decided) {
			Vector2i wrapped;
			if (state.Wrap(FromKey(key), wrapped) && !isPinned(wrapped)) {
				laid.emplace(ToKey(wrapped), tile);
			}
		}
	}
}

#endif
