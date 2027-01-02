#include "GroundOutline.h"

#if defined(WITH_EDITOR)

#include "../Common/ToolMath.h"
#include "../Document/TerrainShapes.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <utility>

namespace Jazz2::Editor
{
	namespace
	{
		constexpr std::int32_t Size = 32;

		// A straight piece of the sides of solid pixels in a tile, with the solid side on its right
		struct PixelEdge
		{
			Vector2i From, To;
			std::int32_t Tile;
			std::int32_t Side;
			bool IsUsed;
			// It's beside something in front of it
			bool IsHidden;
		};

		// A point where two of them meet
		struct Corner
		{
			Vector2f Pos;
			std::int32_t Tile;
			// Of the piece that starts there, and whether it's where it usually is
			std::int32_t Side;
			bool IsUsual;
			bool HasGraphics;
			bool IsKept;
		};

		// Calls a function with the first and the last bit + 1 of each row of bits that are set
		template<class TFunc>
		void ForEachRun(std::uint32_t bits, TFunc&& callback)
		{
			for (std::int32_t from = 0; from < Size && (bits >> from) != 0; ) {
				if (((bits >> from) & 1) == 0) {
					from++;
					continue;
				}
				std::int32_t to = from + 1;
				while (to < Size && ((bits >> to) & 1) != 0) {
					to++;
				}
				callback(from, to);
				from = to;
				if (from >= Size) {
					break;
				}
			}
		}

		void FindPixelEdges(ArrayView<const GroundTile> tiles, SmallVectorImpl<PixelEdge>& edges)
		{
			std::unordered_map<std::uint64_t, const GroundTile*> tilesByCell;
			for (const GroundTile& tile : tiles) {
				tilesByCell.emplace(ToolMath::ToCellKey(tile.Cell), &tile);
			}
			for (std::int32_t i = 0; i < std::int32_t(tiles.size()); i++) {
				const GroundTile& tile = tiles[std::size_t(i)];
				static constexpr std::uint32_t None[Size] = {};
				auto getTile = [&](std::int32_t dx, std::int32_t dy) -> const GroundTile* {
					auto it = tilesByCell.find(ToolMath::ToCellKey(tile.Cell + Vector2i(dx, dy)));
					return (it != tilesByCell.end() ? it->second : nullptr);
				};
				const GroundTile* above = getTile(0, -1);
				const GroundTile* below = getTile(0, 1);
				const GroundTile* left = getTile(-1, 0);
				const GroundTile* right = getTile(1, 0);
				const std::uint32_t* leftRows = (left != nullptr ? left->Rows : None);
				const std::uint32_t* rightRows = (right != nullptr ? right->Rows : None);
				Vector2i origin = tile.Cell * Size;
				// Whether a pixel that can be right beside the tile is hidden
				auto isHiddenAt = [&](std::int32_t x, std::int32_t y) {
					const GroundTile* other = (x < 0 ? left : (x >= Size ? right : (y < 0 ? above : (y >= Size ? below : &tile))));
					return (other != nullptr && ((other->Hidden[y & (Size - 1)] >> (x & (Size - 1))) & 1) != 0);
				};
				auto add = [&](Vector2i from, Vector2i to, std::int32_t side) {
					std::int32_t length = std::abs(to.X - from.X) + std::abs(to.Y - from.Y);
					Vector2i step = (to - from) / length;
					// The pixel on the other side of it at its beginning
					Vector2i beside = from;
					switch (side) {
						case TerrainMaterial::Top: beside.Y--; break;
						case TerrainMaterial::Bottom: beside.X--; break;
						case TerrainMaterial::Left: beside.X--; beside.Y--; break;
						default: break;
					}
					// Each part of it that is hidden, or isn't, is one of its own
					for (std::int32_t first = 0, last; first < length; first = last) {
						bool isHidden = isHiddenAt(beside.X + step.X * first, beside.Y + step.Y * first);
						for (last = first + 1; last < length && isHiddenAt(beside.X + step.X * last, beside.Y + step.Y * last) == isHidden; last++) {
						}
						edges.push_back(PixelEdge{ origin + from + step * first, origin + from + step * last, i, side, false, isHidden });
					}
				};
				// Those on the sides by columns
				std::uint32_t isLeft[Size] = {}, isRight[Size] = {};
				for (std::int32_t y = 0; y < Size; y++) {
					std::uint32_t row = tile.Rows[y];
					ForEachRun(row & ~(y > 0 ? tile.Rows[y - 1] : (above != nullptr ? above->Rows[Size - 1] : 0)), [&](std::int32_t from, std::int32_t to) {
						add(Vector2i(from, y), Vector2i(to, y), TerrainMaterial::Top);
					});
					ForEachRun(row & ~(y < Size - 1 ? tile.Rows[y + 1] : (below != nullptr ? below->Rows[0] : 0)), [&](std::int32_t from, std::int32_t to) {
						add(Vector2i(to, y + 1), Vector2i(from, y + 1), TerrainMaterial::Bottom);
					});
					std::uint32_t startsHere = row & ~((row << 1) | (leftRows[y] >> (Size - 1)));
					std::uint32_t endsHere = row & ~((row >> 1) | ((rightRows[y] & 1) << (Size - 1)));
					for (std::int32_t x = 0; x < Size && (startsHere | endsHere) != 0; x++, startsHere >>= 1, endsHere >>= 1) {
						isLeft[x] |= (startsHere & 1) << y;
						isRight[x] |= (endsHere & 1) << y;
					}
				}
				for (std::int32_t x = 0; x < Size; x++) {
					ForEachRun(isLeft[x], [&](std::int32_t from, std::int32_t to) {
						add(Vector2i(x, to), Vector2i(x, from), TerrainMaterial::Left);
					});
					ForEachRun(isRight[x], [&](std::int32_t from, std::int32_t to) {
						add(Vector2i(x + 1, from), Vector2i(x + 1, to), TerrainMaterial::Right);
					});
				}
			}
		}

		// Where an edge of a tile usually is, `false` if it's somewhere else there
		bool FindUsual(const GroundTile& tile, const PixelEdge& edge, std::int32_t& position)
		{
			std::int32_t offset = tile.Edges[edge.Side];
			if (offset < 0 || edge.IsHidden) {
				return false;
			}
			std::int32_t where;
			switch (edge.Side) {
				case TerrainMaterial::Top: position = tile.Cell.Y * Size + offset; where = edge.From.Y; break;
				case TerrainMaterial::Bottom: position = (tile.Cell.Y + 1) * Size - offset; where = edge.From.Y; break;
				case TerrainMaterial::Left: position = tile.Cell.X * Size + offset; where = edge.From.X; break;
				default: position = (tile.Cell.X + 1) * Size - offset; where = edge.From.X; break;
			}
			return (std::abs(where - position) <= tile.Uneven[edge.Side]);
		}

		// Leaves only the points without which the outline would be too far from where it was
		void Simplify(SmallVectorImpl<Corner>& corners)
		{
			constexpr float Tolerance = 1.5f;
			std::size_t count = corners.size(), first = 0;
			while (first < count && !corners[first].IsKept) {
				first++;
			}
			first %= count;
			// Two of them at least, far from each other, it goes around
			std::size_t farthest = first;
			for (std::size_t i = 0; i < count; i++) {
				if ((corners[i].Pos - corners[first].Pos).SqrLength() > (corners[farthest].Pos - corners[first].Pos).SqrLength()) {
					farthest = i;
				}
			}
			corners[first].IsKept = true;
			corners[farthest].IsKept = true;
			SmallVector<std::pair<std::size_t, std::size_t>, 16> ranges;
			for (std::size_t from = first; from < first + count; ) {
				std::size_t to = from + 1;
				while (to < first + count && !corners[to % count].IsKept) {
					to++;
				}
				ranges.push_back({ from, to });
				from = to;
			}
			while (!ranges.empty()) {
				auto [from, to] = ranges.back();
				ranges.pop_back();
				Vector2f start = corners[from % count].Pos, direction = corners[to % count].Pos - start;
				float length = direction.Length(), most = Tolerance;
				std::size_t best = 0;
				for (std::size_t i = from + 1; i < to; i++) {
					Vector2f offset = corners[i % count].Pos - start;
					// Also how far it goes past the ends, as around the end of a ledge
					float along = (length > 0.01f ? Vector2f::Dot(offset, direction) / length : 0.0f);
					float distance = (along <= 0.0f ? offset.Length() : (along >= length ? (offset - direction).Length() : std::abs(offset.X * direction.Y - offset.Y * direction.X) / length));
					if (distance > most) {
						most = distance;
						best = i;
					}
				}
				if (best != 0) {
					corners[best % count].IsKept = true;
					ranges.push_back({ from, best });
					ranges.push_back({ best, to });
				}
			}
		}
	}

	void GroundOutline::Trace(ArrayView<const GroundTile> tiles, SmallVectorImpl<SmallVector<GroundPoint, 0>>& outlines)
	{
		// A side of a tile as long as that without any graphics on it isn't a part of a slope that has them on another one
		constexpr std::int32_t LongSide = 12;
		SmallVector<PixelEdge, 0> edges;
		FindPixelEdges(tiles, edges);
		// Two of them start at the same point where solid pixels touch only by their corners
		std::unordered_map<std::uint64_t, std::pair<std::int32_t, std::int32_t>> edgesByStart;
		for (std::int32_t i = 0; i < std::int32_t(edges.size()); i++) {
			auto [it, isNew] = edgesByStart.try_emplace(ToolMath::ToCellKey(edges[std::size_t(i)].From), std::pair<std::int32_t, std::int32_t>{ i, -1 });
			if (!isNew) {
				it->second.second = i;
			}
		}

		SmallVector<Corner, 0> corners;
		SmallVector<std::int32_t, 0> loop;
		for (std::int32_t start = 0; start < std::int32_t(edges.size()); start++) {
			if (edges[std::size_t(start)].IsUsed) {
				continue;
			}
			loop.clear();
			for (std::int32_t i = start; i >= 0; ) {
				PixelEdge& edge = edges[std::size_t(i)];
				edge.IsUsed = true;
				loop.push_back(i);
				auto it = edgesByStart.find(ToolMath::ToCellKey(edge.To));
				std::int32_t next = -1;
				if (it != edgesByStart.end()) {
					Vector2i direction = edge.To - edge.From;
					for (std::int32_t other : { it->second.first, it->second.second }) {
						if (other < 0 || edges[std::size_t(other)].IsUsed) {
							continue;
						}
						// The one on the right stays on the same solid pixels
						Vector2i turned = edges[std::size_t(other)].To - edges[std::size_t(other)].From;
						bool isRight = (direction.X * turned.Y - direction.Y * turned.X > 0);
						next = (next < 0 || isRight ? other : next);
					}
				}
				i = next;
			}

			// The points, with edges that are nearly where they usually are right there
			std::size_t count = loop.size();
			corners.clear();
			for (std::int32_t i : loop) {
				const PixelEdge& edge = edges[std::size_t(i)];
				const GroundTile& tile = tiles[std::size_t(edge.Tile)];
				std::int32_t length = std::abs(edge.To.X - edge.From.X) + std::abs(edge.To.Y - edge.From.Y);
				bool hasGraphics = ((tile.Sides & (1 << edge.Side)) != 0 || (tile.Sides != 0 && length < LongSide));
				corners.push_back(Corner{ Vector2f(float(edge.From.X), float(edge.From.Y)), edge.Tile, edge.Side, false, hasGraphics, false });
			}
			for (std::size_t i = 0; i < count; i++) {
				const PixelEdge& edge = edges[std::size_t(loop[i])];
				std::int32_t usual;
				if (!FindUsual(tiles[std::size_t(edge.Tile)], edge, usual)) {
					continue;
				}
				corners[i].IsUsual = true;
				bool isFlat = (edge.Side == TerrainMaterial::Top || edge.Side == TerrainMaterial::Bottom);
				for (std::size_t end : { i, (i + 1) % count }) {
					(isFlat ? corners[end].Pos.Y : corners[end].Pos.X) = float(usual);
				}
			}
			// Little steps that aren't there anymore
			std::size_t left = 0;
			for (std::size_t i = 0; i < count; i++) {
				if (corners[i].Pos != corners[(i + 1) % count].Pos) {
					corners[left++] = corners[i];
				}
			}
			corners.resize(left);
			count = left;
			for (std::size_t i = 0; i < count; i++) {
				// Where something else begins, or where it goes on the same way in the next tile
				const Corner& last = corners[i > 0 ? i - 1 : count - 1];
				corners[i].IsKept = (corners[i].HasGraphics != last.HasGraphics || (corners[i].IsUsual && last.IsUsual && corners[i].Side == last.Side && corners[i].Tile != last.Tile));
			}
			if (count < 3) {
				continue;
			}
			Simplify(corners);
			SmallVector<GroundPoint, 0>& outline = outlines.emplace_back();
			for (const Corner& corner : corners) {
				if (corner.IsKept && (outline.empty() || outline.back().Pos != corner.Pos)) {
					outline.push_back(GroundPoint{ corner.Pos, corner.Tile, corner.HasGraphics });
				}
			}
			while (outline.size() > 1 && outline.back().Pos == outline[0].Pos) {
				outline.pop_back();
			}
			if (outline.size() < 3) {
				outlines.pop_back();
			}
		}
	}
}

#endif
