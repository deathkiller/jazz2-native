#include "TerrainMaterials.h"

#if defined(WITH_EDITOR)

#include "RulesFile.h"
#include "SmartTileModel.h"
#include "TerrainTiles.h"
#include "../../Formats/TileSetFile.h"

#include <Containers/StringUtils.h>
#include <Core/I18n.h>
#include <Core/Json/JsonDocument.h>
#include <Core/Json/JsonValue.h>
#include <Cryptography/xxHash.h>

#include <algorithm>
#include <bitset>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

using Death::_fx;
using namespace Death::Containers;
using namespace Death::Containers::Literals;
using Death::Cryptography::xxHash3;
using Death::Json::JsonDocument;
using Death::Json::JsonElement;
using Death::Json::JsonValue;

namespace Jazz2::Editor
{
	namespace
	{
		constexpr std::int32_t Size = TerrainImage::Size;
		constexpr std::int32_t SideCount = TerrainMaterial::SideCount;
		// Most tiles in a run, and rows of the inside, that are looked for until they repeat
		constexpr std::int32_t MaxRun = 4;
		// Share of the uses of a tile a side has to be open or closed in, so some odd ones don't matter
		constexpr float MostlyOpen = 0.5f, MostlyClosed = 0.35f;
		// How far the average color of a wall or a ceiling can be from the one of the inside, and from the closest one of
		// them, so a thing of another kind the ground only touches isn't taken for its edge; grass can be of any color
		constexpr float MaxColorDistance = 45.0f, MaxColorSpread = 12.0f;
		// The same for a ceiling, it's in the shadow, and for a wall that's jagged, its cracks make it darker
		constexpr float MaxShadowColorSpread = 34.0f;

		// The most the colors can differ on average where two tiles go on with each other
		constexpr float MaxJointDifference = 62.0f;
		// How deep the collision is in a tile of a surface from which on it can be only a step on the ground, and the most it can be
		constexpr std::int32_t DeepFlat = Size / 2, MaxFlat = Size - 4;

		constexpr std::int32_t GetOpposite(std::int32_t side)
		{
			switch (side) {
				case TerrainMaterial::Top: return TerrainMaterial::Bottom;
				case TerrainMaterial::Bottom: return TerrainMaterial::Top;
				case TerrainMaterial::Left: return TerrainMaterial::Right;
				default: return TerrainMaterial::Left;
			}
		}

		constexpr bool IsVertical(std::int32_t side)
		{
			return (side == TerrainMaterial::Left || side == TerrainMaterial::Right);
		}

		std::uint32_t ToKey(const TileRef& tile)
		{
			return std::uint32_t(tile.Index) | (std::uint32_t(tile.Source) << 16) | (std::uint32_t(tile.Flags) << 24);
		}

		// A tile the levels use, with what its collision and its neighbors tell about it
		struct TileInfo
		{
			TileRef Tile;
			std::uint32_t Total;
			// How much it counts, tiles of the sprite layers do much more than those of the background
			float Weight;
			// Average color of the pixels that are seen
			float Color[3];
			// The same of those near its top
			float TopColor[3];
			// Solid and seen all over
			bool IsFull;
			// Nothing of it is solid, and enough is seen
			bool IsOpen;
			// Pixels from the side to its flat collision, -1 if it isn't flat there
			std::int32_t Flat[SideCount];
			// How rounded or jagged the picture is along the side, from 0 to 1, as rocks and roots that hang from a ceiling
			float Ragged[SideCount];
			// The collision reaches the side along most of it
			bool IsSolidAt[SideCount];
			// Pixels along the side that are solid, a bit for each
			std::uint32_t SolidLines[SideCount];
			// How often something solid is next to it
			std::uint32_t Closed[SideCount];
			// It's the same as another one with a background painted into it, and was counted with that one
			bool IsMerged;
			// That other one, itself if it isn't merged
			std::int32_t MergedInto;
			// Share of it that's solid
			float SolidShare;
			// Pixels from the side to its picture on average
			float Depth[SideCount];
			// Pixels its top goes up or down by from a column to the next one on average, spikes do a lot
			float Jagged;
			// Sides its picture ends at, as rocks do in the air, and those it reaches along most of them, a bit for each
			std::uint8_t Ending, Reaching;
			// Group of tiles that go together, -1 for a tile that isn't an inside
			std::int32_t Group;

			float GetOpenShare(std::int32_t side) const {
				if (Total == 0) {
					// The levels don't use it, its picture has to tell
					return ((Ending & (1 << side)) != 0 ? 1.0f : 0.0f);
				}
				return 1.0f - float(std::min(Closed[side], Total)) / float(Total);
			}
			// Whether the ground goes on in a tile next to it, along most of what is solid of it there, a surface can be deep in its
			// tiles below tall grass, `otherSide` is the side of the other one
			bool IsClosedBy(const TileInfo& other, std::int32_t side, std::int32_t otherSide) const {
				std::int32_t solid = std::int32_t(std::bitset<32>(SolidLines[side]).count());
				std::int32_t both = std::int32_t(std::bitset<32>(SolidLines[side] & other.SolidLines[otherSide]).count());
				return (solid > 0 ? both * 4 >= solid * 3 : other.IsSolidAt[otherSide]);
			}
		};

		// Pixel at a depth from a side, at a position along it
		std::int32_t GetPixelFrom(std::int32_t side, std::int32_t depth, std::int32_t along)
		{
			switch (side) {
				case TerrainMaterial::Top: return depth * Size + along;
				case TerrainMaterial::Bottom: return (Size - 1 - depth) * Size + along;
				case TerrainMaterial::Left: return along * Size + depth;
				default: return along * Size + Size - 1 - depth;
			}
		}

		float GetColorDistance(const float (&a)[3], const float (&b)[3])
		{
			float sum = 0.0f;
			for (std::int32_t i = 0; i < 3; i++) {
				sum += (a[i] - b[i]) * (a[i] - b[i]);
			}
			return std::sqrt(sum);
		}

		// 1 for the same average colors, less for those farther from each other
		float GetLikeness(const float (&a)[3], const float (&b)[3])
		{
			float distance = GetColorDistance(a, b) / 7.0f;
			return 1.0f / (1.0f + distance * distance);
		}

		void Measure(const TerrainImage& image, const std::uint32_t* palette, TileInfo& info)
		{
			std::int32_t solid = 0, seen = 0;
			std::uint32_t color[3] = {};
			for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
				solid += image.Solid[i];
				if (image.Pixels[i] != 0) {
					std::uint32_t pixel = (image.TrueColor ? image.Pixels[i] : palette[image.Pixels[i] & 0xFF]);
					for (std::int32_t channel = 0; channel < 3; channel++) {
						color[channel] += (pixel >> (channel * 8)) & 0xFF;
					}
					seen++;
				}
			}
			for (std::int32_t channel = 0; channel < 3; channel++) {
				info.Color[channel] = float(color[channel]) / float(std::max<std::int32_t>(seen, 1));
			}
			// From the first one that's seen in each column
			std::uint32_t top[3] = {}, topSeen = 0;
			for (std::int32_t x = 0; x < Size; x++) {
				std::int32_t y = 0;
				while (y < Size && image.Pixels[y * Size + x] == 0) {
					y++;
				}
				for (std::int32_t end = std::min(y + Size / 4, Size); y < end; y++) {
					std::uint32_t index = image.Pixels[y * Size + x], pixel = (image.TrueColor ? index : palette[index & 0xFF]);
					for (std::int32_t channel = 0; channel < 3 && index != 0; channel++) {
						top[channel] += (pixel >> (channel * 8)) & 0xFF;
					}
					topSeen += (index != 0 ? 1 : 0);
				}
			}
			for (std::int32_t channel = 0; channel < 3; channel++) {
				info.TopColor[channel] = float(top[channel]) / float(std::max<std::uint32_t>(topSeen, 1));
			}
			info.SolidShare = float(solid) / float(TerrainImage::PixelCount);
			info.IsFull = (solid == TerrainImage::PixelCount && seen == TerrainImage::PixelCount);
			info.IsOpen = (solid == 0 && seen >= Size / 2);

			for (std::int32_t side = 0; side < SideCount; side++) {
				info.Flat[side] = -1;
				std::int32_t solidAt = 0, minDepth = Size, maxDepth = 0, sum = 0, holes = 0, unseen = 0;
				info.SolidLines[side] = 0;
				for (std::int32_t along = 0; along < Size; along++) {
					solidAt += image.Solid[GetPixelFrom(side, 0, along)];
					info.SolidLines[side] |= (image.Solid[GetPixelFrom(side, 0, along)] != 0 ? 1u << along : 0u);
					std::int32_t depth = 0;
					while (depth < Size && image.Solid[GetPixelFrom(side, depth, along)] == 0) {
						depth++;
					}
					minDepth = std::min(minDepth, depth);
					maxDepth = std::max(maxDepth, depth);
					sum += depth;
					for (; depth < Size; depth++) {
						std::int32_t i = GetPixelFrom(side, depth, along);
						holes += (image.Solid[i] == 0 ? 1 : 0);
						unseen += (image.Pixels[i] == 0 ? 1 : 0);
					}
				}
				info.IsSolidAt[side] = (solidAt >= Size * 3 / 4);
				// What hangs from a ceiling or grows on a surface can take most of its tile, and the collision of rocks can be rounded
				// as they are
				bool isCeiling = (side == TerrainMaterial::Bottom);
				std::int32_t mostDepth = (isCeiling ? Size * 3 / 4 : (side == TerrainMaterial::Top ? MaxFlat : DeepFlat));
				if (maxDepth - minDepth <= (isCeiling ? 12 : 2) && maxDepth < mostDepth && holes <= Size && unseen <= Size * (side != TerrainMaterial::Top ? 8 : 2)) {
					info.Flat[side] = (sum + Size / 2) / Size;
				}
				// The first pixels of each line across that are seen, those of a straight edge are all at the same depth
				std::int32_t lowest = Size, total = 0, unseenAt = 0, unseenDepth = 0;
				std::int32_t depths[Size];
				for (std::int32_t along = 0; along < Size; along++) {
					std::int32_t& depth = depths[along];
					depth = 0;
					while (depth < Size && image.Pixels[GetPixelFrom(side, depth, along)] == 0) {
						depth++;
					}
					lowest = std::min(lowest, depth);
					unseenAt += (depth > 0 ? 1 : 0);
					unseenDepth += depth;
				}
				info.Ending |= (unseenAt >= Size * 2 / 5 && unseenDepth <= Size * (isCeiling ? 20 : 10) ? 1 << side : 0);
				info.Reaching |= (unseenAt <= Size / 4 ? 1 << side : 0);
				info.Depth[side] = float(unseenDepth) / float(Size);
				for (std::int32_t along = 1; along < Size && side == TerrainMaterial::Top; along++) {
					info.Jagged += float(std::abs(depths[along] - depths[along - 1])) / float(Size - 1);
				}
				for (std::int32_t along = 0; along < Size; along++) {
					total += std::min(depths[along] - lowest, Size / 4);
				}
				info.Ragged[side] = std::min(float(total) / float(Size * 3), 1.0f);
			}
		}

		// Share of the pixels from a row down that are of another color than the inside, not only lighter or darker, and also of
		// another one than what grows on it if its color is given
		float GetForeignShare(const TerrainImage& image, const std::uint32_t* palette, const float (&insideColor)[3], std::int32_t firstRow = 0, const float* grownColor = nullptr)
		{
			constexpr float MinDistance = 60.0f;
			std::int32_t count = 0;
			for (std::int32_t i = firstRow * Size; i < TerrainImage::PixelCount; i++) {
				std::uint32_t pixel = image.Pixels[i];
				if (pixel == 0) {
					continue;
				}
				pixel = (image.TrueColor ? pixel : palette[pixel & 0xFF]);
				float red = float(pixel & 0xFF), green = float((pixel >> 8) & 0xFF), blue = float((pixel >> 16) & 0xFF), pixelMean = (red + green + blue) / 3.0f;
				auto isForeign = [&](const float* color) {
					float mean = (color[0] + color[1] + color[2]) / 3.0f;
					float r = (red - pixelMean) - (color[0] - mean), g = (green - pixelMean) - (color[1] - mean), b = (blue - pixelMean) - (color[2] - mean);
					return (r * r + g * g + b * b > MinDistance * MinDistance);
				};
				count += (isForeign(insideColor) && (grownColor == nullptr || isForeign(grownColor)) ? 1 : 0);
			}
			return float(count) / float(TerrainImage::PixelCount);
		}

		// How often tiles are next to each other, by their indices in the list of tiles
		struct Pairs
		{
			std::unordered_map<std::uint64_t, std::uint32_t> Counts;

			static std::uint64_t MakeKey(std::int32_t first, std::int32_t second) {
				return (std::uint64_t(std::uint32_t(first)) << 32) | std::uint32_t(second);
			}
			// Counts the pairs of tiles as those of the tiles they're merged into
			void Merge(const SmallVectorImpl<std::int32_t>& targets) {
				std::unordered_map<std::uint64_t, std::uint32_t> merged;
				for (const auto& [key, count] : Counts) {
					merged[MakeKey(targets[std::size_t(key >> 32)], targets[std::size_t(std::uint32_t(key))])] += count;
				}
				Counts = Death::move(merged);
			}
			std::uint32_t Get(std::int32_t first, std::int32_t second) const {
				auto it = Counts.find(MakeKey(first, second));
				return (it != Counts.end() ? it->second : 0);
			}
		};

		// Whether the levels end ground with a tile on one side only, along a straight line, and go on with something solid on the
		// opposite one
		bool IsEdge(const TileInfo& info, std::int32_t side)
		{
			std::int32_t opposite = GetOpposite(side), lateral = (IsVertical(side) ? std::int32_t(TerrainMaterial::Top) : std::int32_t(TerrainMaterial::Left));
			return (!info.IsMerged && info.Flat[side] >= 0 && info.Total >= 3 && info.IsSolidAt[opposite] && info.GetOpenShare(side) >= MostlyOpen && info.GetOpenShare(opposite) <= MostlyClosed &&
				info.GetOpenShare(lateral) <= MostlyOpen && info.GetOpenShare(GetOpposite(lateral)) <= MostlyOpen);
		}

		// Puts things together by how often they're next to each other, each one is a group of its own at first
		class Grouping
		{
		public:
			// Group of each of the things, by the index of one of them
			SmallVector<std::int32_t, 0> Groups;
			// Groups that are left
			SmallVector<std::int32_t, 0> Left;

			explicit Grouping(std::int32_t count)
				: _count(count), _all(0.0f)
			{
				_links.resize(std::size_t(count) * std::size_t(count), 0.0f);
				_totals.resize(std::size_t(count), 0.0f);
				for (std::int32_t i = 0; i < count; i++) {
					Groups.push_back(i);
					Left.push_back(i);
				}
			}

			void Add(std::int32_t a, std::int32_t b, float uses) {
				GetLink(a, b) += uses;
				GetLink(b, a) += uses;
				_totals[std::size_t(a)] += uses;
				_totals[std::size_t(b)] += uses;
				_all += 2.0f * uses;
			}
			// How often things of both are next to each other
			float& GetLink(std::int32_t a, std::int32_t b) {
				return _links[std::size_t(a) * std::size_t(_count) + std::size_t(b)];
			}
			// Share of what is next to the smaller one that's of the other one
			float GetShare(std::int32_t a, std::int32_t b) {
				return GetLink(a, b) / std::max(std::min(_totals[std::size_t(a)], _totals[std::size_t(b)]), 1.0f);
			}
			// How much more often they're next to each other than if all was mixed up, in all
			float GetExcess(std::int32_t a, std::int32_t b) {
				return GetLink(a, b) / _all - _totals[std::size_t(a)] * _totals[std::size_t(b)] / (_all * _all);
			}
			void Merge(std::int32_t from, std::int32_t to) {
				for (std::int32_t other : Left) {
					if (other != from && other != to) {
						GetLink(to, other) += GetLink(from, other);
						GetLink(other, to) = GetLink(to, other);
					}
				}
				GetLink(to, to) += GetLink(from, from) + 2.0f * GetLink(from, to);
				_totals[std::size_t(to)] += _totals[std::size_t(from)];
				std::replace(Groups.begin(), Groups.end(), from, to);
				Left.erase(std::find(Left.begin(), Left.end(), from));
			}
			// The best two first, until there are none `getGain` is above 0 for
			template<class TGain>
			void MergeWhile(TGain&& getGain) {
				SmallVector<std::pair<float, std::int32_t>, 0> best;
				best.resize(std::size_t(_count), std::pair<float, std::int32_t>{ 0.0f, -1 });
				auto findBest = [&](std::int32_t a) {
					best[std::size_t(a)] = { 0.0f, -1 };
					for (std::int32_t b : Left) {
						float gain = (b != a && GetLink(a, b) > 0.0f ? getGain(a, b) : 0.0f);
						if (gain > best[std::size_t(a)].first) {
							best[std::size_t(a)] = { gain, b };
						}
					}
				};
				for (std::int32_t a : Left) {
					findBest(a);
				}
				while (Left.size() > 1) {
					std::int32_t to = Left[0];
					for (std::int32_t a : Left) {
						to = (best[std::size_t(a)].first > best[std::size_t(to)].first ? a : to);
					}
					std::int32_t from = best[std::size_t(to)].second;
					if (from < 0) {
						break;
					}
					Merge(from, to);
					findBest(to);
					for (std::int32_t a : Left) {
						if (a == to) {
							continue;
						}
						if (best[std::size_t(a)].second == from || best[std::size_t(a)].second == to) {
							findBest(a);
						} else if (GetLink(a, to) > 0.0f && getGain(a, to) > best[std::size_t(a)].first) {
							best[std::size_t(a)] = { getGain(a, to), to };
						}
					}
				}
			}

		private:
			std::int32_t _count;
			SmallVector<float, 0> _links, _totals;
			float _all;
		};

		// Takes apart kinds of ground that only touch each other, however long their border is, `inside` are tiles that were taken
		// for one kind, `kinds` gets a number from 0 for each of them. Tiles of one kind are next to each other more often than their
		// share of all tiles makes them be. Each kind has to have its own surface, what is only deeper in the ground isn't another one.
		std::int32_t FindKinds(const SmallVectorImpl<TileInfo>& infos, const Pairs (&pairs)[2], const SmallVectorImpl<std::int32_t>& inside, SmallVectorImpl<std::int32_t>& kinds)
		{
			// Share of the neighbors of a kind that are of another one from which on both are the same
			constexpr float MostShared = 0.2f;
			// Share of all surfaces that lie on a kind and how many there are at least, and the share of what is below them that is of it
			constexpr float LeastSurface = 0.05f, LeastOwn = 0.7f;
			constexpr float LeastSurfaceUses = 12.0f;
			std::int32_t count = std::int32_t(inside.size());
			std::unordered_map<std::int32_t, std::int32_t> places;
			for (std::int32_t i = 0; i < count; i++) {
				places.emplace(inside[std::size_t(i)], i);
			}
			Grouping grouping(count);
			for (const Pairs& direction : pairs) {
				for (const auto& [key, uses] : direction.Counts) {
					auto a = places.find(std::int32_t(std::uint32_t(key >> 32))), b = places.find(std::int32_t(std::uint32_t(key)));
					if (a != places.end() && b != places.end()) {
						grouping.Add(a->second, b->second, float(uses));
					}
				}
			}
			grouping.MergeWhile([&](std::int32_t a, std::int32_t b) { return grouping.GetExcess(a, b); });
			grouping.MergeWhile([&](std::int32_t a, std::int32_t b) { return std::max(grouping.GetShare(a, b) - MostShared, 0.0f); });

			// The surfaces that lie on each of them, and how much of what is below those is really of it
			while (grouping.Left.size() > 1) {
				SmallVector<float, 0> uses, own, below;
				uses.resize(inside.size(), 0.0f);
				own.resize(inside.size(), 0.0f);
				below.resize(inside.size(), 0.0f);
				float allUses = 0.0f;
				for (std::size_t i = 0; i < infos.size(); i++) {
					if (!IsEdge(infos[i], TerrainMaterial::Top)) {
						continue;
					}
					SmallVector<float, 0> counts;
					counts.resize(inside.size(), 0.0f);
					float sum = 0.0f;
					for (std::int32_t j = 0; j < count; j++) {
						float found = float(pairs[1].Get(std::int32_t(i), inside[std::size_t(j)]));
						counts[std::size_t(grouping.Groups[std::size_t(j)])] += found;
						sum += found;
					}
					std::size_t kind = std::size_t(std::max_element(counts.begin(), counts.end()) - counts.begin());
					if (sum > 0.0f) {
						float weight = infos[i].Weight * float(infos[i].Total);
						uses[kind] += weight;
						own[kind] += counts[kind];
						below[kind] += sum;
						allUses += weight;
					}
				}
				// The one with the least of a surface goes to the one it touches the most
				std::int32_t weakest = -1;
				for (std::int32_t kind : grouping.Left) {
					bool isOwn = (uses[std::size_t(kind)] >= std::max(LeastSurface * allUses, LeastSurfaceUses) && own[std::size_t(kind)] >= LeastOwn * below[std::size_t(kind)]);
					if (!isOwn && (weakest < 0 || uses[std::size_t(kind)] < uses[std::size_t(weakest)])) {
						weakest = kind;
					}
				}
				if (weakest < 0) {
					break;
				}
				std::int32_t to = -1;
				for (std::int32_t kind : grouping.Left) {
					to = (kind != weakest && (to < 0 || grouping.GetLink(weakest, kind) > grouping.GetLink(weakest, to)) ? kind : to);
				}
				grouping.Merge(weakest, to);
			}
			kinds.clear();
			for (std::int32_t group : grouping.Groups) {
				kinds.push_back(std::int32_t(std::find(grouping.Left.begin(), grouping.Left.end(), group) - grouping.Left.begin()));
			}
			return std::int32_t(grouping.Left.size());
		}

		// Average distance of the colors where a tile goes on with another one along a side, negative if one ends where the
		// other one doesn't, `maxGaps` are the most lines that can be seen on one side only
		float GetJointDifference(const TerrainImage& first, const TerrainImage& second, const std::uint32_t* palette, std::int32_t side, std::int32_t maxGaps = 7)
		{
			std::int32_t gaps = 0, count = 0;
			float sum = 0.0f;
			for (std::int32_t depth = 0; depth < Size; depth++) {
				std::uint32_t a = first.Pixels[GetPixelFrom(side, depth, Size - 1)], b = second.Pixels[GetPixelFrom(side, depth, 0)];
				if (a == 0 || b == 0) {
					gaps += ((a == 0) != (b == 0) ? 1 : 0);
					continue;
				}
				a = (first.TrueColor ? a : palette[a & 0xFF]);
				b = (second.TrueColor ? b : palette[b & 0xFF]);
				float colorA[3], colorB[3];
				for (std::int32_t channel = 0; channel < 3; channel++) {
					colorA[channel] = float((a >> (channel * 8)) & 0xFF);
					colorB[channel] = float((b >> (channel * 8)) & 0xFF);
				}
				sum += GetColorDistance(colorA, colorB);
				count++;
			}
			return (gaps <= maxGaps && count > 0 ? sum / float(count) : -1.0f);
		}

		// Whether a tile can go on with another one, as well as the levels have it with others
		bool GoTogether(const TerrainImage& first, const TerrainImage& second, const std::uint32_t* palette, std::int32_t side)
		{
			float difference = GetJointDifference(first, second, palette, side);
			return (difference >= 0.0f && difference <= MaxJointDifference);
		}

		// What can be seen in a row of pixels of a thing
		struct ThingRow
		{
			// The first pixel and the one after the last one, both are 0 if there's none, and how many there are
			std::int32_t From, To, Count;

			std::int32_t GetWidth() const {
				return To - From;
			}
		};

		// Rows of pixels of a thing, from the ground it stands on, or from the ceiling it hangs from
		void GetThingRows(TerrainTiles& tiles, const TerrainDecoration& thing, SmallVectorImpl<ThingRow>& rows)
		{
			std::int32_t width = thing.Width * Size, height = thing.Height * Size;
			rows.clear();
			for (std::int32_t row = 0; row < height; row++) {
				std::int32_t y = (thing.IsHanging ? row : height - 1 - row);
				ThingRow& ends = rows.emplace_back(ThingRow{});
				for (std::int32_t x = 0; x < width; x++) {
					const TerrainImage* image = tiles.Get(thing.Tiles[std::size_t(y / Size) * std::size_t(thing.Width) + std::size_t(x / Size)]);
					if (image != nullptr && image->Pixels[(y % Size) * Size + x % Size] != 0) {
						ends.From = (ends.Count == 0 ? x : ends.From);
						ends.To = x + 1;
						ends.Count++;
					}
				}
			}
		}

		// Whether a thing is a board on a post, by its rows from the ground, so it tells the player something
		bool IsSign(const SmallVectorImpl<ThingRow>& rows, std::int32_t first, std::int32_t last)
		{
			// Rows of the board at least, those just above the ground the post is looked for in, and pixels its sides can be uneven by
			constexpr std::int32_t LeastBoard = 10, PostRows = 6, MostUneven = 2;
			// Of the widest row, how wide the others of the board are at least, and the post at most, and how much of it is straight
			constexpr float LeastWide = 0.7f, MostPost = 0.4f, LeastStraight = 0.8f;
			// The same for a post that is seen above the board too, as with an arrow, that can be of any shape then, but it ends all at
			// once there, by so much of the widest row
			constexpr std::int32_t LeastWidth = 16, LeastAbove = 4, MostUnevenAbove = 3;
			constexpr float MostPostAbove = 0.5f, LeastEnd = 0.3f;
			std::int32_t widest = 0, leastPost = INT32_MAX, mostPost = 0;
			for (std::int32_t i = first; i <= last; i++) {
				std::int32_t width = rows[std::size_t(i)].GetWidth();
				widest = std::max(widest, width);
				leastPost = (i < first + PostRows ? std::min(leastPost, width) : leastPost);
				mostPost = (i < first + PostRows ? std::max(mostPost, width) : mostPost);
			}
			if (float(leastPost) > MostPost * float(widest)) {
				return false;
			}
			SmallVector<std::int32_t, 0> sides[2];
			std::int32_t end = last;
			for (std::int32_t i = first; i <= last; i++) {
				const ThingRow& row = rows[std::size_t(i)];
				if (float(row.GetWidth()) >= LeastWide * float(widest)) {
					sides[0].push_back(row.From);
					sides[1].push_back(row.To);
				}
				end = (float(row.GetWidth()) > MostPostAbove * float(widest) ? i : end);
			}
			if (last - end >= LeastAbove && widest >= LeastWidth && float(mostPost) <= MostPost * float(widest)) {
				std::int32_t least = INT32_MAX, most = 0;
				for (std::int32_t i = end + 1; i <= end + LeastAbove; i++) {
					least = std::min(least, rows[std::size_t(i)].GetWidth());
					most = std::max(most, rows[std::size_t(i)].GetWidth());
				}
				return (most - least <= MostUnevenAbove && float(rows[std::size_t(end)].GetWidth() - most) >= LeastEnd * float(widest));
			}
			// It's as wide right at its end, what grows is round there
			if (std::int32_t(sides[0].size()) < LeastBoard || float(rows[std::size_t(std::max(last - MostUneven, first))].GetWidth()) < LeastWide * float(widest)) {
				return false;
			}
			for (SmallVector<std::int32_t, 0>& side : sides) {
				std::sort(side.begin(), side.end());
				std::int32_t middle = side[side.size() / 2];
				std::ptrdiff_t straight = std::count_if(side.begin(), side.end(), [&](std::int32_t x) { return (std::abs(x - middle) <= MostUneven); });
				if (float(straight) < LeastStraight * float(side.size())) {
					return false;
				}
			}
			return true;
		}

		// Whether a thing can be anywhere on the ground by its picture, and it isn't only a part of something, or something that
		// makes sense only where the level has it
		bool IsWholeThing(TerrainTiles& tiles, const TerrainDecoration& thing)
		{
			// Share of the pixels along a side of the block that can be seen
			constexpr float MaxSeen = 0.4f;
			// Pixels it can be above the ground
			constexpr std::int32_t MaxGap = 2;
			// How thin and how tall a pole to swing on is, and the share of its rows that are equally wide, those of a vine aren't
			constexpr std::int32_t PoleWidth = 8, PoleHeight = 24;
			constexpr float MostlyEven = 0.7f;
			// Pixels at the end of the last tile from which on it's cut off there, if they're a half of how wide it is
			constexpr std::int32_t LeastCut = 8;
			SmallVector<ThingRow, 0> rows;
			GetThingRows(tiles, thing, rows);
			std::int32_t width = thing.Width * Size, height = std::int32_t(rows.size()), first = 0, last = height - 1, from = width, to = 0, left = 0, right = 0, widest = 0;
			while (first < height && rows[std::size_t(first)].Count == 0) {
				first++;
			}
			while (last > first && rows[std::size_t(last)].Count == 0) {
				last--;
			}
			if (first > MaxGap) {
				return false;
			}
			for (std::int32_t i = first; i <= last; i++) {
				const ThingRow& row = rows[std::size_t(i)];
				from = (row.Count > 0 ? std::min(from, row.From) : from);
				to = std::max(to, row.To);
				widest = std::max(widest, row.Count);
				left += (row.Count > 0 && row.From == 0 ? 1 : 0);
				right += (row.To == width ? 1 : 0);
			}
			// It ends on its own, it isn't cut off
			if (float(rows.back().Count) > MaxSeen * float(width) || float(std::max(left, right)) > MaxSeen * float(height) || (rows.back().Count >= LeastCut && rows.back().Count * 2 >= widest)) {
				return false;
			}
			if (to - from <= PoleWidth && last - first + 1 >= PoleHeight) {
				std::int32_t counts[PoleWidth + 1] = {};
				for (std::int32_t i = first; i <= last; i++) {
					counts[rows[std::size_t(i)].GetWidth()]++;
				}
				if (float(*std::max_element(std::begin(counts), std::end(counts))) >= MostlyEven * float(last - first + 1)) {
					return false;
				}
			}
			return (thing.IsHanging || !IsSign(rows, first, last));
		}

		// Things that stand on a surface, or hang from a ceiling, tiles that aren't solid and are the most often together with the
		// same ones
		void FindDecorations(TerrainTiles& tiles, const SmallVectorImpl<TileInfo>& infos, const Pairs (&pairs)[2], const SmallVectorImpl<std::int32_t>& surface, const SmallVectorImpl<std::int32_t>& taken, bool isHanging,
			SmallVectorImpl<TerrainDecoration>& decorations)
		{
			// Pixels the picture of the ground can begin farther from the tiles next to it on average, nothing in those stands on it
			// otherwise, all that seems to is painted into the ground there
			constexpr float MostEmptyRows = 6.0f;
			float emptyRows = 0.0f;
			for (std::int32_t tile : surface) {
				emptyRows += infos[std::size_t(tile)].Depth[isHanging ? TerrainMaterial::Bottom : TerrainMaterial::Top] / float(surface.size());
			}
			if (surface.empty() || emptyRows > MostEmptyRows) {
				return;
			}
			constexpr std::int32_t MaxSize = TerrainDecoration::MaxSize;
			// Share of the uses of both tiles they have to be next to each other in to belong together
			constexpr float MostlyTogether = 0.6f;
			// Share of the uses of a tile it has to stand on the ground in, some are used on many kinds of it
			constexpr float OftenOnGround = 0.3f;
			// Pixels in a line it goes on with into a tile next to it at least, and the share of the uses of the tile it does so in for
			// a thing to be only a part of something
			constexpr std::int32_t LeastJoined = 3;
			constexpr float OftenJoined = 0.3f;
			// Rows of the ground that can be painted into a thing, it goes on beside it
			constexpr std::int32_t MostGroundRows = Size / 4;

			auto areTogether = [&](std::int32_t direction, std::int32_t first, std::int32_t second) {
				std::uint32_t count = pairs[direction].Get(first, second);
				return (float(count) >= MostlyTogether * float(std::max(infos[std::size_t(first)].Total, infos[std::size_t(second)].Total)));
			};
			// Whether the levels have something next to a tile that goes on from it, the ground painted into it doesn't count,
			// `isBetween` for a side that is in the middle of the thing
			auto isCutOff = [&](std::int32_t tile, std::int32_t side, std::int32_t groundRows, bool isBetween) {
				const TerrainImage* image = tiles.Get(infos[std::size_t(tile)].Tile);
				// The most pixels in a line that are seen in both, or only in the first one
				auto getJoined = [&](const TerrainImage* other) {
					std::int32_t most = 0, count = 0;
					for (std::int32_t along = 0; along < Size; along++) {
						bool isGround = (IsVertical(side) && (isHanging ? along : Size - 1 - along) < groundRows);
						bool isSeen = (!isGround && image->Pixels[GetPixelFrom(side, 0, along)] != 0 && (other == nullptr || other->Pixels[GetPixelFrom(GetOpposite(side), 0, along)] != 0));
						count = (isSeen ? count + 1 : 0);
						most = std::max(most, count);
					}
					return most;
				};
				std::int32_t own = getJoined(nullptr);
				if (own < LeastJoined || own >= (isBetween ? Size / 2 : Size * 3 / 4)) {
					return (own >= LeastJoined);
				}
				std::uint32_t uses = 0;
				const Pairs& direction = pairs[IsVertical(side) ? 0 : 1];
				bool isFirst = (side == TerrainMaterial::Right || side == TerrainMaterial::Bottom);
				for (std::size_t i = 0; i < infos.size(); i++) {
					std::uint32_t count = (isFirst ? direction.Get(tile, std::int32_t(i)) : direction.Get(std::int32_t(i), tile));
					const TerrainImage* other = (count > 0 ? tiles.Get(infos[i].Tile) : nullptr);
					if (other == nullptr) {
						continue;
					}
					// One that is there all along the side is a background or a wall
					std::int32_t seen = 0;
					for (std::int32_t along = 0; along < Size; along++) {
						seen += (other->Pixels[GetPixelFrom(GetOpposite(side), 0, along)] != 0 ? 1 : 0);
					}
					uses += (seen <= Size * 3 / 4 && getJoined(other) >= LeastJoined ? count : 0);
				}
				return (float(uses) >= OftenJoined * float(infos[std::size_t(tile)].Total));
			};
			struct Candidate
			{
				std::uint32_t Count;
				TerrainDecoration Decoration;
			};
			SmallVector<Candidate, 0> found;
			SmallVector<std::int32_t, 0> open;
			SmallVector<std::uint32_t, 0> standing;
			for (std::size_t i = 0; i < infos.size(); i++) {
				std::uint32_t count = 0;
				if (infos[i].IsOpen && !infos[i].IsMerged && std::find(taken.begin(), taken.end(), std::int32_t(i)) == taken.end()) {
					for (std::int32_t ground : surface) {
						count += (isHanging ? pairs[1].Get(ground, std::int32_t(i)) : pairs[1].Get(std::int32_t(i), ground));
					}
					open.push_back(std::int32_t(i));
				}
				bool isStanding = (count >= 2 && infos[i].Total >= 3 && float(count) >= OftenOnGround * float(infos[i].Total));
				standing.push_back(isStanding ? count : 0);
			}

			SmallVector<bool, 0> isDone;
			isDone.resize(infos.size(), false);
			for (std::size_t i = 0; i < infos.size(); i++) {
				if (standing[i] == 0 || isDone[i]) {
					continue;
				}
				// All that belongs to it, beside it and above it, or below it
				struct Part
				{
					std::int32_t Tile;
					std::int32_t X, Y;
				};
				SmallVector<Part, 0> parts;
				parts.push_back(Part{ std::int32_t(i), 0, 0 });
				isDone[i] = true;
				std::int32_t left = 0, right = 0, end = 0, away = (isHanging ? 1 : -1);
				std::uint32_t count = 0;
				bool isSmall = true;
				for (std::size_t j = 0; j < parts.size() && isSmall; j++) {
					Part part = parts[j];
					count += (part.Y == 0 ? standing[std::size_t(part.Tile)] : 0);
					for (std::int32_t tile : open) {
						if (isDone[std::size_t(tile)]) {
							continue;
						}
						Part next = { tile, part.X, part.Y };
						if (areTogether(0, part.Tile, tile)) {
							next.X++;
						} else if (areTogether(0, tile, part.Tile)) {
							next.X--;
						} else if (isHanging ? areTogether(1, part.Tile, tile) : areTogether(1, tile, part.Tile)) {
							next.Y += away;
						} else if (part.Y != 0 && (isHanging ? areTogether(1, tile, part.Tile) : areTogether(1, part.Tile, tile))) {
							next.Y -= away;
						} else {
							continue;
						}
						isDone[std::size_t(tile)] = true;
						left = std::min(left, next.X);
						right = std::max(right, next.X);
						end = std::max(end, next.Y * away);
						parts.push_back(next);
					}
					// Something larger is more of a place than a thing, a part of it alone would look broken
					isSmall = (right - left < MaxSize && end < MaxSize);
				}
				if (!isSmall) {
					continue;
				}
				Candidate candidate = {};
				candidate.Count = count;
				TerrainDecoration& decoration = candidate.Decoration;
				decoration.Width = right - left + 1;
				decoration.Height = end + 1;
				decoration.IsHanging = isHanging;
				std::int32_t top = (isHanging ? 0 : -end);
				decoration.Tiles.resize(std::size_t(decoration.Width) * std::size_t(decoration.Height), TileRef{});
				for (const Part& part : parts) {
					decoration.Tiles[std::size_t(part.Y - top) * std::size_t(decoration.Width) + std::size_t(part.X - left)] = infos[std::size_t(part.Tile)].Tile;
				}
				if (!IsWholeThing(tiles, decoration)) {
					continue;
				}
				SmallVector<ThingRow, 0> rows;
				GetThingRows(tiles, decoration, rows);
				std::int32_t groundRows = 0;
				while (groundRows < MostGroundRows && rows[std::size_t(groundRows)].Count * 4 >= decoration.Width * Size * 3) {
					groundRows++;
				}
				bool isPart = std::any_of(parts.begin(), parts.end(), [&](const Part& part) {
					// One that reaches from the ground up to a ceiling stands and doesn't hang, or is a pillar
					if (std::abs(part.Y) == end && infos[std::size_t(part.Tile)].GetOpenShare(isHanging ? TerrainMaterial::Bottom : TerrainMaterial::Top) < MostlyOpen) {
						return true;
					}
					for (std::int32_t side = 0; side < SideCount; side++) {
						std::int32_t x = part.X + (side == TerrainMaterial::Right ? 1 : (side == TerrainMaterial::Left ? -1 : 0));
						std::int32_t y = part.Y + (side == TerrainMaterial::Bottom ? 1 : (side == TerrainMaterial::Top ? -1 : 0));
						bool isTaken = std::any_of(parts.begin(), parts.end(), [x, y](const Part& other) { return (other.X == x && other.Y == y); });
						bool isBetween = (x >= left && x <= right && y >= top && y < top + decoration.Height);
						// Where it stands or hangs it goes on into the ground
						bool isAtGround = (part.Y == 0 && side == (isHanging ? TerrainMaterial::Top : TerrainMaterial::Bottom));
						if (!isTaken && !isAtGround && isCutOff(part.Tile, side, part.Y == 0 ? groundRows : 0, isBetween)) {
							return true;
						}
					}
					return false;
				});
				if (!isPart) {
					found.push_back(Death::move(candidate));
				}
			}
			std::stable_sort(found.begin(), found.end(), [](const Candidate& a, const Candidate& b) { return a.Count > b.Count; });
			for (std::size_t i = 0; i < found.size() && i < std::size_t(TerrainMaterial::MaxDecorations); i++) {
				decorations.push_back(Death::move(found[i].Decoration));
			}
		}

		// Pixels of a corner tile looked at to tell whether it's rounded
		constexpr std::int32_t CornerSize = 4;
		// Most pixels at its side that are counted as an end of what grows on it, more of them are something else
		constexpr std::int32_t MostOutline = 8;

		// Tiles where a surface or a ceiling ends beside a wall, open on two sides next to each other
		void FindCorners(TerrainTiles& tiles, const SmallVectorImpl<TileInfo>& infos, const Pairs (&pairs)[2], const SmallVectorImpl<std::int32_t>& inside,
			const SmallVector<std::int32_t, 0> (&edges)[SideCount], const float (&raggedEdges)[SideCount], const float (&insideColor)[3], TerrainMaterial& material,
			SmallVectorImpl<TerrainGroundTile>& made)
		{
			// How well a tile goes on with the tiles of a strip or of the inside, 0 if it doesn't, up to 1 if it does as well as
			// they do with each other
			auto getFit = [&tiles](const TerrainImage& image, const TileRef* others, std::size_t count, std::int32_t across, bool isFirst) {
				float best = 0.0f, usual = 0.0f;
				for (std::size_t i = 0; i < count; i++) {
					const TerrainImage* first = tiles.Get(others[i]);
					const TerrainImage* second = tiles.Get(others[(i + 1) % count]);
					usual = std::max(usual, first != nullptr && second != nullptr ? GetJointDifference(*first, *second, tiles.GetPalette(), across) : 0.0f);
				}
				usual = std::max(usual, 20.0f);
				for (std::size_t i = 0; i < count; i++) {
					if (const TerrainImage* other = tiles.Get(others[i])) {
						float difference = GetJointDifference(isFirst ? image : *other, isFirst ? *other : image, tiles.GetPalette(), across);
						best = std::max(best, difference >= 0.0f && difference <= MaxJointDifference ? std::min(usual / std::max(difference, 1.0f), 1.0f) : 0.0f);
					}
				}
				return best;
			};
			bool isLevelCorner[TerrainMaterial::CornerCount] = {};
			for (std::int32_t corner = 0; corner < TerrainMaterial::CornerCount; corner++) {
				bool isBottom = (corner >= TerrainMaterial::BottomLeft), isRight = ((corner & 1) != 0);
				std::int32_t sideV = (isBottom ? TerrainMaterial::Bottom : TerrainMaterial::Top), sideH = (isRight ? TerrainMaterial::Right : TerrainMaterial::Left);
				// It has to look like the edge that ends there
				const SmallVector<std::int32_t, 0>& ending = edges[sideV];
				float color[3];
				std::copy(std::begin(insideColor), std::end(insideColor), std::begin(color));
				if (!ending.empty()) {
					std::int32_t common = *std::max_element(ending.begin(), ending.end(), [&infos](std::int32_t a, std::int32_t b) { return infos[std::size_t(a)].Total < infos[std::size_t(b)].Total; });
					std::copy(std::begin(infos[std::size_t(common)].Color), std::end(infos[std::size_t(common)].Color), std::begin(color));
				}
				float bestWeight = 0.0f;
				for (std::size_t i = 0; i < infos.size(); i++) {
					const TileInfo& info = infos[i];
					if (info.IsMerged || !info.IsSolidAt[GetOpposite(sideV)] || !info.IsSolidAt[GetOpposite(sideH)] ||
						GetColorDistance(info.Color, color) > MaxColorDistance || (isBottom && raggedEdges[sideV] - info.Ragged[sideV] > 0.35f)) {
						continue;
					}
					const TerrainStrip& strip = material.Strips[sideV];
					const TerrainStrip& wall = material.Strips[sideH];
					const TerrainImage& image = *tiles.Get(info.Tile);
					// It has to go on with the strip, and with the wall or the inside
					float beside = getFit(image, strip.Tiles.data(), strip.IsEmpty() ? 0 : std::size_t(strip.Length), TerrainMaterial::Top, !isRight);
					float below = std::max(getFit(image, wall.Tiles.data(), wall.IsEmpty() ? 0 : std::size_t(wall.Length), TerrainMaterial::Left, !isBottom),
						getFit(image, material.Fill.data(), material.Fill.size(), TerrainMaterial::Left, !isBottom));
					// As high as the edge, apart from its end, where the collision can be rounded as well
					bool isLevel = true;
					for (std::int32_t along = 0; along < Size * 2 / 3 && isLevel; along++) {
						std::int32_t depth = 0;
						while (depth < Size && image.Solid[GetPixelFrom(sideV, depth, isRight ? along : Size - 1 - along)] == 0) {
							depth++;
						}
						isLevel = (std::abs(depth - strip.Offset) <= (isBottom ? 4 : 2));
					}
					// One made for the corner ends in the air on both sides
					bool isEnding = ((info.Ending & (1 << sideH)) != 0);
					bool isMade = (isEnding && (isBottom ? (info.Ending & (1 << sideV)) != 0 : isLevel) && beside > 0.0f && below > 0.0f &&
						(info.Reaching & (1 << GetOpposite(sideV))) != 0 && (info.Reaching & (1 << GetOpposite(sideH))) != 0);
					// The edge or the inside goes on from it on the other two sides in the levels
					std::uint32_t count = 0, drawn = 0, besideAll = 0;
					if (info.Total >= 2 && info.GetOpenShare(sideV) >= MostlyOpen && info.GetOpenShare(sideH) >= MostlyOpen) {
						auto add = [&](const SmallVectorImpl<std::int32_t>& others, bool isBeside) {
							for (std::int32_t other : others) {
								std::int32_t tile = std::int32_t(i);
								count += (isBeside ? (isRight ? pairs[0].Get(other, tile) : pairs[0].Get(tile, other)) : (isBottom ? pairs[1].Get(other, tile) : pairs[1].Get(tile, other)));
							}
						};
						add(ending, true);
						// The edge can have tiles of other kinds too, with other corners
						besideAll = count;
						for (std::int32_t other : ending) {
							bool isDrawn = (!strip.IsEmpty() && std::find(strip.Tiles.begin(), strip.Tiles.begin() + strip.Length, infos[std::size_t(other)].Tile) != strip.Tiles.begin() + strip.Length);
							drawn += (isDrawn ? (isRight ? pairs[0].Get(other, std::int32_t(i)) : pairs[0].Get(std::int32_t(i), other)) : 0);
						}
						add(inside, true);
						add(edges[sideH], false);
						add(inside, false);
					}
					if (count < 2 && !isMade) {
						continue;
					}
					if (isMade) {
						made.push_back(TerrainGroundTile{ info.Tile, std::uint8_t((1 << sideV) | (1 << sideH)) });
					}
					if (!isBottom && !strip.IsEmpty()) {
						// What grows on the surface has to be on the corner too
						float nearest = MaxColorDistance;
						for (std::int32_t other : ending) {
							if (std::find(strip.Tiles.begin(), strip.Tiles.begin() + strip.Length, infos[std::size_t(other)].Tile) != strip.Tiles.begin() + strip.Length) {
								nearest = std::min(nearest, GetColorDistance(info.TopColor, infos[std::size_t(other)].TopColor));
							}
						}
						if (nearest >= MaxColorDistance) {
							continue;
						}
						below *= 1.0f - 0.5f * nearest / MaxColorDistance;
					}
					// Pixels right in the corner that aren't seen, it's rounded or cut off there, an edge that only stops isn't an end
					std::int32_t unseen = 0;
					for (std::int32_t v = 0; v < CornerSize; v++) {
						for (std::int32_t u = 0; u < CornerSize; u++) {
							std::int32_t x = (isRight ? Size - 1 - u : u), y = (isBottom ? Size - 1 - v : v + (isLevel ? strip.Offset : 0));
							unseen += (image.Pixels[y * Size + x] == 0 ? 1 : 0);
						}
					}
					bool isRounded = (unseen >= CornerSize * CornerSize / 3);
					// What grows on it has to end there by itself too, not to be cut off along the side
					std::int32_t outline = 0;
					for (std::int32_t v = 0; v < Size / 3 && isLevel && !isBottom; v++) {
						for (std::int32_t u = 0; u < 3; u++) {
							outline += (image.Pixels[std::min(v + strip.Offset, Size - 1) * Size + (isRight ? Size - 1 - u : u)] == 0 ? 1 : 0);
						}
					}
					// Holes in the outline, with something again farther out of the corner, it's not made to end there on both sides
					std::int32_t holes = 0;
					for (std::int32_t v = 0; v < Size && isBottom; v++) {
						bool isSeen = false;
						for (std::int32_t u = 0; u < Size; u++) {
							std::int32_t pixel = (isBottom ? Size - 1 - v : v) * Size + (isRight ? Size - 1 - u : u);
							isSeen |= (image.Pixels[pixel] != 0);
							holes += (isSeen && image.Pixels[pixel] == 0 ? 1 : 0);
						}
					}
					float weight = (isMade ? 4.0f : 0.0f) + (count >= 2 ? info.Weight * float(count) * info.GetOpenShare(sideV) * info.GetOpenShare(sideH) : 0.0f);
					weight *= (0.1f + beside * beside) * (0.1f + below * below) * (1.0f + 2.0f * info.Ragged[sideH]) * (isRounded ? 4.0f : (isEnding ? 1.0f : 0.05f)) * (1.0f + float(std::min(outline, MostOutline)) * 0.5f);
					weight /= 1.0f + float(holes) / 8.0f;
					if (!isBottom && besideAll > 0) {
						weight *= 0.25f + 0.75f * float(drawn) / float(besideAll);
					}
					// One that's hardly ever beside this ground is of another one
					if (count < 2 && info.Total >= 4) {
						weight *= 0.25f;
					} else if (!isBottom && count >= 2) {
						weight *= std::min(float(count) / float(info.Total), 1.0f);
					}
					// A side cut in much deeper than the wall below it has something else there, as a ledge
					float wallDepth = 0.0f;
					for (std::int32_t other : edges[sideH]) {
						if (!wall.IsEmpty() && infos[std::size_t(other)].Tile == wall.Tiles[0]) {
							wallDepth = infos[std::size_t(other)].Depth[sideH];
						}
					}
					float deeper = std::max(info.Depth[sideH] - wallDepth - 1.5f, 0.0f);
					if (!isBottom && info.Total < 2) {
						weight /= 1.0f + deeper * deeper;
					}
					if (info.Total < 2) {
						// Below what grows on it, nothing but the inside should be there
						float lower[3] = {};
						std::int32_t seen = 0;
						for (std::int32_t pixel = (isBottom ? 0 : Size * 2 / 3) * Size; pixel < TerrainImage::PixelCount; pixel++) {
							if (std::uint32_t index = image.Pixels[pixel]) {
								std::uint32_t value = (image.TrueColor ? index : tiles.GetPalette()[index & 0xFF]);
								for (std::int32_t channel = 0; channel < 3; channel++) {
									lower[channel] += float((value >> (channel * 8)) & 0xFF);
								}
								seen++;
							}
						}
						for (float& channel : lower) {
							channel /= float(std::max<std::int32_t>(seen, 1));
						}
						weight *= GetLikeness(lower, isBottom ? color : insideColor);
					}
					// What grows on the surface hangs over its end only a little, more of it would be cut off below the tile
					if (GetForeignShare(image, tiles.GetPalette(), insideColor, isBottom ? 0 : Size * 2 / 3) > 0.004f) {
						weight *= 0.1f;
					}
					if (!isLevel) {
						// Rather one that ends as high as the edge than one that slopes down
						weight *= (isRounded ? 0.25f : 0.1f);
					}
					if (weight > bestWeight) {
						bestWeight = weight;
						material.Corners[corner] = info.Tile;
						isLevelCorner[corner] = isLevel;
					}
				}
			}
			// A platform doesn't slope down on one side only
			for (std::int32_t corner : { TerrainMaterial::TopLeft, TerrainMaterial::TopRight }) {
				if (isLevelCorner[corner ^ 1] && !isLevelCorner[corner]) {
					material.Corners[corner] = material.Corners[corner ^ 1];
					material.Corners[corner].Flags ^= Formats::TileRecord::FlipX;
				}
			}
		}

		// Lets the tiles of an edge be in random order if each of them can be beside any other one, together with more tiles of the
		// same edge the levels have beside them, `edges` are those from the best one, returns whether it's so
		bool MixRun(TerrainTiles& tiles, const SmallVectorImpl<TileInfo>& infos, const Pairs& pairs, const SmallVectorImpl<std::int32_t>& edges, std::int32_t side, SmallVectorImpl<std::int32_t>& run)
		{
			// Most tiles of a strip then, the least it takes to be random, and how often the levels have another one with those there
			constexpr std::size_t MostMixed = 8, LeastMixed = 3;
			constexpr std::uint32_t LeastUses = 2;
			// How often the levels have it of how often they have those on average, one with something on it is rather rare
			constexpr float MostlyUsual = 0.4f;
			// How much worse than those that follow each other they can fit, colors differ by that much on average anywhere
			constexpr float MostWorse = 1.25f, LeastDifference = 20.0f;
			// Lines at a joint that are seen in one of both only, and how much more or less rounded than the first one they can be
			constexpr std::int32_t MostGaps = 2;
			constexpr float MostUneven = 0.4f;
			auto getImage = [&](std::int32_t tile) -> const TerrainImage& { return *tiles.Get(infos[std::size_t(tile)].Tile); };
			float usual = 0.0f;
			for (std::size_t i = 0; i < run.size(); i++) {
				usual = std::max(usual, GetJointDifference(getImage(run[i]), getImage(run[(i + 1) % run.size()]), tiles.GetPalette(), side));
			}
			float limit = std::max(usual * MostWorse, LeastDifference);
			auto fits = [&](std::int32_t first, std::int32_t second) {
				float difference = GetJointDifference(getImage(first), getImage(second), tiles.GetPalette(), side, MostGaps);
				return (difference >= 0.0f && difference <= limit);
			};
			SmallVector<std::int32_t, 0> mixed;
			auto fitsAll = [&](std::int32_t tile) {
				return std::all_of(mixed.begin(), mixed.end(), [&](std::int32_t other) { return (fits(tile, other) && fits(other, tile)); });
			};
			auto getWeight = [&](std::int32_t tile) { return infos[std::size_t(tile)].Weight * float(infos[std::size_t(tile)].Total); };
			float weight = 0.0f;
			for (std::int32_t tile : run) {
				if (!fitsAll(tile)) {
					return false;
				}
				mixed.push_back(tile);
				weight += getWeight(tile) / float(run.size());
			}
			for (std::size_t i = 0; i < edges.size() && mixed.size() < MostMixed; i++) {
				std::int32_t tile = edges[i];
				const TileInfo& info = infos[std::size_t(tile)];
				const TileInfo& first = infos[std::size_t(run[0])];
				std::uint32_t uses = 0;
				for (std::int32_t other : mixed) {
					uses += pairs.Get(tile, other) + pairs.Get(other, tile);
				}
				// The same grass can be there once more with a background painted into it, that would be seen above it here and there
				bool endsSame = (((info.Ending ^ first.Ending) | (info.Reaching ^ first.Reaching)) & (1 << side)) == 0;
				if (endsSame && uses >= LeastUses && getWeight(tile) >= weight * MostlyUsual && std::find(mixed.begin(), mixed.end(), tile) == mixed.end() &&
					std::abs(info.Ragged[side] - first.Ragged[side]) <= MostUneven && fitsAll(tile)) {
					mixed.push_back(tile);
				}
			}
			if (mixed.size() < LeastMixed) {
				return false;
			}
			run.assign(mixed.begin(), mixed.end());
			return true;
		}

		// Leaves out tiles of a surface that aren't of the kind there's the most of, if one of another kind is only the most used
		// single one, as spikes on ground whose grass is of many tiles, `edges` are those from the best one
		template<class TWeight>
		void KeepUsualSurface(const SmallVectorImpl<TileInfo>& infos, SmallVectorImpl<std::int32_t>& edges, TWeight&& getWeight)
		{
			// How many times more of it there has to be, and which share of all, ground of many colors stays as it is
			constexpr float MuchMore = 1.5f, MostOfAll = 0.6f;
			auto isSame = [&infos](std::int32_t a, std::int32_t b) {
				return (GetColorDistance(infos[std::size_t(a)].TopColor, infos[std::size_t(b)].TopColor) <= MaxColorDistance);
			};
			auto getSum = [&](std::int32_t kind) {
				float sum = 0.0f;
				for (std::int32_t tile : edges) {
					sum += (isSame(kind, tile) ? getWeight(infos[std::size_t(tile)]) : 0.0f);
				}
				return sum;
			};
			std::int32_t best = edges[0];
			float first = getSum(edges[0]), most = first, all = 0.0f;
			for (std::int32_t tile : edges) {
				float sum = getSum(tile);
				all += getWeight(infos[std::size_t(tile)]);
				if (sum > most) {
					most = sum;
					best = tile;
				}
			}
			if (most > first * MuchMore && most > all * MostOfAll) {
				edges.erase(std::remove_if(edges.begin(), edges.end(), [&](std::int32_t tile) { return !isSame(best, tile); }), edges.end());
			}
		}

		// Tiles the levels have in the inside here and there instead of those that repeat, only those that fit anywhere in it
		void FindVariations(TerrainTiles& tiles, const SmallVectorImpl<TileInfo>& infos, const Pairs (&pairs)[2], const SmallVectorImpl<std::int32_t>& inside,
			const SmallVectorImpl<std::int32_t>& block, const float (&insideColor)[3], TerrainMaterial& material)
		{
			// How often the levels have it on each side of those that repeat at least
			constexpr std::uint32_t LeastUses = 2;
			// How much worse than those that repeat it can fit, colors differ by that much on average anywhere
			constexpr float MostWorse = 1.25f, LeastDifference = 20.0f;
			// How far from the usual colors it can be, each pixel or all of it, and how many of them, a window, a gem or a hole would
			// be all over the ground
			static constexpr float MostDistance = 30.0f, MostPixelDistance = 45.0f, MostForeign = 0.01f;
			// How much of the inside each one can take, in percent
			constexpr float MostChance = 30.0f;
			std::int32_t width = material.FillWidth, height = material.FillHeight;
			auto getImage = [&](std::int32_t tile) -> const TerrainImage& { return *tiles.Get(infos[std::size_t(tile)].Tile); };
			auto getTile = [&](std::int32_t x, std::int32_t y) { return block[std::size_t((y + height) % height * width + (x + width) % width)]; };
			float usual[2] = {}, all = 0.0f;
			for (std::int32_t y = 0; y < height; y++) {
				for (std::int32_t x = 0; x < width; x++) {
					usual[0] = std::max(usual[0], GetJointDifference(getImage(getTile(x, y)), getImage(getTile(x + 1, y)), tiles.GetPalette(), TerrainMaterial::Top));
					usual[1] = std::max(usual[1], GetJointDifference(getImage(getTile(x, y)), getImage(getTile(x, y + 1)), tiles.GetPalette(), TerrainMaterial::Left));
				}
			}
			for (std::int32_t tile : inside) {
				all += infos[std::size_t(tile)].Weight * float(infos[std::size_t(tile)].Total);
			}
			// What the ground has anywhere else isn't foreign, as roots that stick out of its walls, nearly the same colors are as one
			auto getColor = [&tiles](const TerrainImage& image, std::int32_t i) { return (image.TrueColor ? image.Pixels[i] : tiles.GetPalette()[image.Pixels[i] & 0xFF]) & 0x00F8F8F8u; };
			SmallVector<std::uint32_t, 0> colors;
			auto addColors = [&](const SmallVectorImpl<TileRef>& list) {
				for (const TileRef& tile : list) {
					const TerrainImage* image = tiles.Get(tile);
					for (std::int32_t i = 0; i < TerrainImage::PixelCount && image != nullptr; i++) {
						if (image->Pixels[i] != 0) {
							colors.push_back(getColor(*image, i));
						}
					}
				}
				std::sort(colors.begin(), colors.end());
				colors.erase(std::unique(colors.begin(), colors.end()), colors.end());
			};
			addColors(material.Fill);
			for (const TerrainStrip& strip : material.Strips) {
				addColors(strip.Tiles);
			}
			std::unordered_map<std::uint32_t, bool> isKnown;
			auto hasForeign = [&](std::int32_t tile) {
				std::int32_t count = 0;
				for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
					std::uint32_t color = getColor(getImage(tile), i);
					auto [it, isNew] = isKnown.try_emplace(color, false);
					if (isNew) {
						it->second = std::any_of(colors.begin(), colors.end(), [color](std::uint32_t other) {
							std::int32_t sum = 0;
							for (std::int32_t shift = 0; shift < 24; shift += 8) {
								std::int32_t difference = std::int32_t((color >> shift) & 0xFF) - std::int32_t((other >> shift) & 0xFF);
								sum += difference * difference;
							}
							return (float(sum) <= MostPixelDistance * MostPixelDistance);
						});
					}
					count += (it->second ? 0 : 1);
				}
				return (float(count) > MostForeign * float(TerrainImage::PixelCount));
			};
			for (std::int32_t tile : inside) {
				const TileInfo& info = infos[std::size_t(tile)];
				if (material.Variations.size() >= std::size_t(TerrainMaterial::MaxVariations) || std::find(block.begin(), block.end(), tile) != block.end() ||
					GetColorDistance(info.Color, insideColor) > MostDistance) {
					continue;
				}
				auto fits = [&](std::int32_t first, std::int32_t second, std::int32_t direction) {
					float difference = GetJointDifference(getImage(first), getImage(second), tiles.GetPalette(), direction == 0 ? TerrainMaterial::Top : TerrainMaterial::Left);
					return (pairs[direction].Get(first, second) >= LeastUses && difference >= 0.0f && difference <= std::max(usual[direction] * MostWorse, LeastDifference));
				};
				bool isFitting = true;
				for (std::int32_t i = 0; i < width * height && isFitting; i++) {
					std::int32_t x = i % width, y = i / width;
					isFitting = (fits(getTile(x - 1, y), tile, 0) && fits(tile, getTile(x + 1, y), 0) && fits(getTile(x, y - 1), tile, 1) && fits(tile, getTile(x, y + 1), 1));
				}
				std::int32_t chance = std::int32_t(std::min(info.Weight * float(info.Total) * 100.0f / std::max(all, 1.0f), MostChance) + 0.5f);
				if (isFitting && chance > 0 && !hasForeign(tile)) {
					TerrainVariation& variation = material.Variations.emplace_back();
					variation.Width = variation.Height = 1;
					variation.Chance = chance;
					variation.Tiles.push_back(info.Tile);
				}
			}
		}

		// Tiles made for where a surface or a ceiling runs into a wall, in the ground beside them, the levels hardly have them
		// anywhere else
		void FindInnerCorners(TerrainTiles& tiles, const SmallVectorImpl<TileInfo>& infos, const Pairs (&pairs)[2], const SmallVector<std::int32_t, 0> (&edges)[SideCount], const float (&insideColor)[3],
			TerrainMaterial& material)
		{
			// Share of the uses of a tile it's there in, also beside the tiles the edge is drawn with, how often it is at least, and the
			// share of those another one is above it in
			constexpr float MostlyThere = 0.6f, OftenDrawn = 0.4f, OftenAbove = 0.4f;
			constexpr std::uint32_t LeastUses = 3;
			// Share of a tile that has to be solid, and of its uses with a surface above it at most, it's a step then
			constexpr float LeastSolid = 0.7f, MostSteps = 0.3f;
			// Share of its pixels that are neither of the colors of the inside nor of those of the edge at most
			constexpr float MostForeign = 0.02f;
			auto isTaken = [&material](const TileRef& tile) {
				bool isTaken = (std::find(material.Fill.begin(), material.Fill.end(), tile) != material.Fill.end() ||
					std::find(std::begin(material.Corners), std::end(material.Corners), tile) != std::end(material.Corners));
				for (const TerrainStrip& strip : material.Strips) {
					isTaken |= (std::find(strip.Tiles.begin(), strip.Tiles.end(), tile) != strip.Tiles.end());
				}
				return isTaken;
			};
			// The sum of how often a tile is next to any of the others, before them or after them
			auto count = [](const Pairs& direction, const SmallVectorImpl<std::int32_t>& others, std::int32_t tile, bool isAfter) {
				std::uint32_t sum = 0;
				for (std::int32_t other : others) {
					sum += (isAfter ? direction.Get(other, tile) : direction.Get(tile, other));
				}
				return sum;
			};
			const TerrainStrip& surface = material.Strips[TerrainMaterial::Top];
			auto findTile = [&infos](const TileRef& tile) {
				auto it = std::find_if(infos.begin(), infos.end(), [&tile](const TileInfo& info) { return (info.Tile == tile); });
				return std::int32_t(it != infos.end() ? it - infos.begin() : -1);
			};
			// Where a surface is deep in its tiles, what it has in the ground is mostly in those below them
			SmallVector<std::int32_t, 0> below;
			for (std::size_t i = 0; i < infos.size() && !surface.IsEmpty() && surface.Offset >= DeepFlat; i++) {
				bool isBelow = (!infos[i].IsMerged && infos[i].Total > 0 && float(count(pairs[1], edges[TerrainMaterial::Top], std::int32_t(i), true)) >= MostlyThere * float(infos[i].Total));
				if (isBelow) {
					below.push_back(std::int32_t(i));
				}
			}
			std::int32_t found[2][TerrainMaterial::CornerCount];
			float weights[2] = {}, grownColors[2][3] = {};
			auto isForeign = [&](const TileInfo& info, bool isBottom) {
				return (GetForeignShare(*tiles.Get(info.Tile), tiles.GetPalette(), insideColor, 0, grownColors[isBottom ? 1 : 0]) > MostForeign);
			};
			for (std::int32_t row = 0; row < 2; row++) {
				for (std::int32_t corner = 0; corner < TerrainMaterial::CornerCount; corner++) {
					bool isBottom = (corner >= TerrainMaterial::BottomLeft), isRight = ((corner & 1) != 0);
					std::int32_t sideV = (isBottom ? TerrainMaterial::Bottom : TerrainMaterial::Top);
					const SmallVector<std::int32_t, 0>& beside = (row == 0 || isBottom ? edges[sideV] : below);
					const TerrainStrip& strip = material.Strips[sideV];
					std::int32_t face = (isRight ? TerrainMaterial::Left : TerrainMaterial::Right);
					found[row][corner] = -1;
					// Those the edge is drawn with, and the colors it has
					SmallVector<std::int32_t, 0> drawn;
					float (&grownColor)[3] = grownColors[isBottom ? 1 : 0];
					std::fill(std::begin(grownColor), std::end(grownColor), 0.0f);
					for (std::int32_t i = 0; i < strip.Length && !strip.IsEmpty(); i++) {
						std::int32_t first = findTile(strip.Tiles[std::size_t(i)]), other = (row == 0 || isBottom ? first : findTile(strip.Tiles[std::size_t(strip.Length + i)]));
						if (first >= 0 && other >= 0) {
							drawn.push_back(other);
							for (std::int32_t channel = 0; channel < 3; channel++) {
								grownColor[channel] += (isBottom ? infos[std::size_t(first)].Color[channel] : infos[std::size_t(first)].TopColor[channel]);
							}
						}
					}
					for (float& channel : grownColor) {
						channel /= float(std::max<std::size_t>(drawn.size(), 1));
					}
					float bestWeight = 0.0f;
					for (std::size_t i = 0; i < infos.size() && !material.Strips[sideV].IsEmpty() && !beside.empty(); i++) {
						const TileInfo& info = infos[i];
						if (info.IsMerged || info.Total < LeastUses || info.SolidShare < LeastSolid || isTaken(info.Tile) || info.GetOpenShare(TerrainMaterial::Top) > MostlyClosed ||
							info.GetOpenShare(TerrainMaterial::Bottom) > MostlyClosed || info.GetOpenShare(isRight ? TerrainMaterial::Right : TerrainMaterial::Left) > MostlyClosed) {
							continue;
						}
						std::uint32_t uses = count(pairs[0], beside, std::int32_t(i), isRight), steps = count(pairs[1], edges[sideV], std::int32_t(i), !isBottom);
						float share = float(uses) / float(info.Total);
						if (uses < LeastUses || share < MostlyThere || float(steps) > MostSteps * float(info.Total) || float(uses) * share <= bestWeight ||
							float(count(pairs[0], drawn, std::int32_t(i), isRight)) < OftenDrawn * float(uses)) {
							continue;
						}
						// Below a wall that is upright beside the edge, not below a slope that begins there
						std::uint32_t walls = 0;
						for (std::size_t j = 0; j < infos.size(); j++) {
							walls += (infos[j].Flat[face] >= 0 ? (isBottom ? pairs[1].Get(std::int32_t(i), std::int32_t(j)) : pairs[1].Get(std::int32_t(j), std::int32_t(i))) : 0);
						}
						if (float(walls) >= MostlyThere * float(info.Total) && !isForeign(info, isBottom)) {
							bestWeight = float(uses) * share;
							found[row][corner] = std::int32_t(i);
						}
					}
					weights[row] += (isBottom ? 0.0f : bestWeight);
				}
			}
			material.InnerRow = (weights[1] > weights[0] ? 1 : 0);
			bool isForeignAbove[2] = {};
			for (std::int32_t corner = 0; corner < TerrainMaterial::CornerCount; corner++) {
				std::int32_t tile = found[material.InnerRow][corner];
				if (tile < 0) {
					continue;
				}
				material.InnerCorners[corner] = infos[std::size_t(tile)].Tile;
				float bestWeight = 0.0f;
				for (std::size_t i = 0; i < infos.size() && corner < TerrainMaterial::BottomLeft; i++) {
					// The same for what is above it
					std::uint32_t uses = (infos[i].IsMerged ? 0 : pairs[1].Get(std::int32_t(i), tile));
					float share = float(uses) / float(std::max<std::uint32_t>(infos[i].Total, 1));
					if (uses >= LeastUses && share >= MostlyThere && float(uses) >= OftenAbove * float(infos[std::size_t(tile)].Total) && !isTaken(infos[i].Tile) && float(uses) * share > bestWeight) {
						bestWeight = float(uses) * share;
						material.UpperInnerCorners[corner] = infos[i].Tile;
						// With something else on it neither the one below it is only for the corner
						isForeignAbove[corner] = isForeign(infos[i], false);
					}
				}
				if (corner < TerrainMaterial::BottomLeft && isForeignAbove[corner]) {
					material.InnerCorners[corner] = material.UpperInnerCorners[corner] = TileRef{};
				}
			}
			// One the levels have only on one side, the other one is the same mirrored
			auto mirror = [](TileRef& tile, const TileRef& other) {
				if (tile.IsEmpty() && !other.IsEmpty()) {
					tile = other;
					tile.Flags ^= Formats::TileRecord::FlipX;
				}
			};
			for (std::int32_t corner = 0; corner < TerrainMaterial::CornerCount; corner++) {
				bool isMirrored = material.InnerCorners[corner].IsEmpty();
				mirror(material.InnerCorners[corner], material.InnerCorners[corner ^ 1]);
				if (isMirrored && corner < TerrainMaterial::BottomLeft) {
					mirror(material.UpperInnerCorners[corner], material.UpperInnerCorners[corner ^ 1]);
				}
			}
		}

		// The run of tiles the levels have the most often one after another that goes on with its first one again
		void FindRun(const SmallVectorImpl<std::int32_t>& candidates, const Pairs& pairs, SmallVectorImpl<std::int32_t>& run)
		{
			run.clear();
			if (candidates.empty()) {
				return;
			}
			constexpr std::size_t MaxCandidates = 12;
			std::size_t count = std::min(candidates.size(), MaxCandidates);
			float bestScore = -1e30f;
			std::int32_t path[MaxRun];
			auto extend = [&](auto&& self, std::int32_t length, float score) -> void {
				if (std::uint32_t closing = pairs.Get(path[length - 1], path[0])) {
					// Longer runs repeat less, as long as they're about as usual
					float total = (score + std::log(float(closing))) / float(length) + 0.35f * float(length);
					if (total > bestScore) {
						bestScore = total;
						run.assign(path, path + length);
					}
				}
				if (length >= MaxRun) {
					return;
				}
				for (std::size_t i = 0; i < count; i++) {
					std::uint32_t pair = pairs.Get(path[length - 1], candidates[i]);
					if (pair == 0 || std::find(path, path + length, candidates[i]) != path + length) {
						continue;
					}
					path[length] = candidates[i];
					self(self, length + 1, score + std::log(float(pair)));
				}
			};
			for (std::size_t i = 0; i < count; i++) {
				path[0] = candidates[i];
				extend(extend, 1, 0.0f);
			}
			if (run.empty()) {
				run.push_back(candidates[0]);
			}
		}

		// Takes apart kinds of surfaces of one ground that only take turns along it, as little snow and a lot of it, `surfaces` gets
		// the usual one with all that isn't clearly of another kind, then the others
		void FindSurfaces(const SmallVectorImpl<TileInfo>& infos, const Pairs& pairs, const SmallVectorImpl<std::int32_t>& edges, SmallVectorImpl<SmallVector<std::int32_t, 0>>& surfaces)
		{
			// Share of the uses of a tile it's beside another one in for both to be of one kind
			constexpr float LeastBeside = 0.1f;
			// How much of a kind there has to be next to the one there's the most of, and at all, and how often its tiles follow each other
			constexpr float LeastShare = 0.2f, LeastUses = 24.0f, LeastFollowing = 0.5f;
			// How jagged it can be, spikes and posts aren't a surface
			static constexpr float MostJagged = 1.5f;
			// How many times more there has to be of the one there's the most of to be the usual one instead of the one of the best run
			constexpr float MuchMore = 1.5f;
			surfaces.clear();
			std::int32_t count = std::int32_t(edges.size());
			auto getFollowing = [&](std::int32_t a, std::int32_t b) { return pairs.Get(edges[std::size_t(a)], edges[std::size_t(b)]); };
			Grouping grouping(count);
			for (std::int32_t a = 0; a < count; a++) {
				for (std::int32_t b = 0; b < count; b++) {
					if (std::uint32_t uses = getFollowing(a, b)) {
						grouping.Add(a, b, float(uses));
					}
				}
			}
			grouping.MergeWhile([&](std::int32_t a, std::int32_t b) { return std::max(grouping.GetShare(a, b) - LeastBeside, 0.0f); });
			const SmallVectorImpl<std::int32_t>& kinds = grouping.Groups;
			struct Surface
			{
				std::int32_t Kind;
				float Weight;
				std::uint32_t Total, Following;
				// The tile of it that's used the most
				std::int32_t Best;
			};
			SmallVector<Surface, 0> found;
			auto getWeight = [&infos](std::int32_t tile) { return infos[std::size_t(tile)].Weight * float(infos[std::size_t(tile)].Total); };
			for (std::int32_t i = 0; i < count; i++) {
				std::int32_t kind = kinds[std::size_t(i)], tile = edges[std::size_t(i)];
				auto it = std::find_if(found.begin(), found.end(), [kind](const Surface& surface) { return surface.Kind == kind; });
				if (it == found.end()) {
					found.push_back(Surface{ kind, 0.0f, 0, 0, tile });
					it = found.end() - 1;
				}
				it->Weight += getWeight(tile);
				it->Total += infos[std::size_t(tile)].Total;
				it->Best = (getWeight(tile) > getWeight(it->Best) ? tile : it->Best);
				for (std::int32_t j = 0; j < count; j++) {
					it->Following += (kinds[std::size_t(j)] == kind ? getFollowing(i, j) : 0);
				}
			}
			surfaces.emplace_back().append(edges.begin(), edges.end());
			if (found.empty()) {
				return;
			}
			std::stable_sort(found.begin(), found.end(), [](const Surface& a, const Surface& b) { return a.Weight > b.Weight; });
			float mostWeight = found[0].Weight;
			SmallVector<std::int32_t, 0> sorted;
			SmallVector<std::int32_t, MaxRun> run;
			sorted.append(edges.begin(), edges.end());
			std::sort(sorted.begin(), sorted.end(), [&](std::int32_t a, std::int32_t b) { return (getWeight(a) != getWeight(b) ? getWeight(a) > getWeight(b) : a < b); });
			FindRun(sorted, pairs, run);
			std::int32_t runKind = kinds[std::size_t(std::find(edges.begin(), edges.end(), run[0]) - edges.begin())];
			auto isJagged = [&infos](const Surface& surface) { return (infos[std::size_t(surface.Best)].Jagged > MostJagged); };
			auto usual = std::find_if(found.begin(), found.end(), [runKind](const Surface& surface) { return surface.Kind == runKind; });
			if (usual->Weight * MuchMore < mostWeight) {
				usual = found.begin();
			}
			if (isJagged(*usual)) {
				auto other = std::find_if(found.begin(), found.end(), [&](const Surface& surface) { return (!isJagged(surface) && surface.Weight >= LeastShare * mostWeight); });
				usual = (other != found.end() ? other : usual);
			}
			std::rotate(found.begin(), usual, usual + 1);
			for (std::size_t i = 1; i < found.size(); i++) {
				const Surface& surface = found[i];
				bool isOther = (surface.Weight >= std::max(LeastShare * mostWeight, LeastUses) && float(surface.Following) >= LeastFollowing * float(surface.Total) &&
					std::all_of(found.begin(), found.begin() + std::ptrdiff_t(i), [&](const Surface& other) {
						return (GetColorDistance(infos[std::size_t(surface.Best)].TopColor, infos[std::size_t(other.Best)].TopColor) > MaxColorDistance);
					}));
				if (!isOther) {
					continue;
				}
				SmallVector<std::int32_t, 0> tiles;
				for (std::size_t j = 0; j < edges.size(); j++) {
					if (kinds[j] == surface.Kind) {
						tiles.push_back(edges[j]);
						surfaces[0].erase(std::find(surfaces[0].begin(), surfaces[0].end(), edges[j]));
					}
				}
				if (!isJagged(surface)) {
					surfaces.push_back(Death::move(tiles));
				}
			}
		}

		// Whether what touches the ground in a tile outside of it ends there by itself and is low, a background doesn't, and the player
		// would be deep in anything higher
		bool IsLowOutside(const TerrainImage& image, const TileInfo& info, std::int32_t side)
		{
			// Pixels along the edge it touches it at, and those it can go on at on the other side
			constexpr std::int32_t LeastTouching = Size / 4, MostReaching = Size / 8;
			// How high it can be above the ground on average, and how deep below it
			constexpr float MostAbove = 12.0f, MostBelow = 20.0f;
			std::int32_t touching = 0, reaching = 0;
			for (std::int32_t along = 0; along < Size; along++) {
				touching += (image.Pixels[GetPixelFrom(GetOpposite(side), 0, along)] != 0 ? 1 : 0);
				reaching += (image.Pixels[GetPixelFrom(side, 0, along)] != 0 ? 1 : 0);
			}
			return (touching >= LeastTouching && reaching <= MostReaching && float(Size) - info.Depth[side] <= (side == TerrainMaterial::Top ? MostAbove : MostBelow));
		}

		// Tiles the levels nearly always have outside of those of an edge, as the tops of snow above it or roots below a ceiling, so
		// they belong to it and aren't things that are only here and there, `outer` is empty if any tile of the edge is without one
		void FindOuterRow(TerrainTiles& tiles, const SmallVectorImpl<TileInfo>& infos, const Pairs& pairs, std::int32_t side, const SmallVectorImpl<std::int32_t>& run, bool isMixed, SmallVectorImpl<std::int32_t>& outer)
		{
			// Share of the uses of a tile of the edge it's there in, and of all of them together, and how often at least
			constexpr float LeastThere = 0.5f, MostlyThere = 0.6f;
			constexpr std::uint32_t LeastUses = 8;
			// Lines at a joint that can be seen in one of both only
			constexpr std::int32_t MostGaps = 4;
			std::uint32_t uses = 0, total = 0;
			outer.clear();
			for (std::int32_t tile : run) {
				std::int32_t best = -1;
				std::uint32_t bestCount = 0;
				for (std::size_t i = 0; i < infos.size(); i++) {
					std::uint32_t count = (!infos[i].IsOpen ? 0 : (side == TerrainMaterial::Top ? pairs.Get(std::int32_t(i), tile) : pairs.Get(tile, std::int32_t(i))));
					if (count > bestCount) {
						bestCount = count;
						best = std::int32_t(i);
					}
				}
				if (bestCount < LeastUses || !IsLowOutside(*tiles.Get(infos[std::size_t(best)].Tile), infos[std::size_t(best)], side) || float(bestCount) < LeastThere * float(infos[std::size_t(tile)].Total) || float(bestCount) < LeastThere * float(infos[std::size_t(best)].Total)) {
					outer.clear();
					return;
				}
				uses += bestCount;
				total += infos[std::size_t(tile)].Total;
				outer.push_back(best);
			}
			auto goesOn = [&](std::int32_t first, std::int32_t second) {
				const TerrainImage& a = *tiles.Get(infos[std::size_t(first)].Tile);
				const TerrainImage& b = *tiles.Get(infos[std::size_t(second)].Tile);
				std::int32_t gaps = 0;
				for (std::int32_t depth = 0; depth < Size; depth++) {
					gaps += ((a.Pixels[GetPixelFrom(side, depth, Size - 1)] != 0) != (b.Pixels[GetPixelFrom(side, depth, 0)] != 0) ? 1 : 0);
				}
				return (gaps <= MostGaps);
			};
			bool isFitting = (float(uses) >= MostlyThere * float(total));
			for (std::size_t i = 0; i < outer.size() && isFitting; i++) {
				for (std::size_t j = 0; j < outer.size() && isFitting; j++) {
					isFitting = ((!isMixed && j != (i + 1) % outer.size()) || goesOn(outer[i], outer[j]));
				}
			}
			if (!isFitting) {
				outer.clear();
			}
		}

		// What the levels mostly have above the tile of a corner, the empty tile if nothing
		TileRef FindAboveCorner(const SmallVectorImpl<TileInfo>& infos, const Pairs& pairs, std::int32_t corner)
		{
			constexpr float MostlyThere = 0.5f;
			constexpr std::uint32_t LeastUses = 2;
			TileRef best = {};
			std::uint32_t bestCount = 0;
			for (std::size_t i = 0; i < infos.size(); i++) {
				std::uint32_t count = (infos[i].IsOpen ? pairs.Get(std::int32_t(i), corner) : 0);
				if (count > bestCount) {
					bestCount = count;
					best = infos[i].Tile;
				}
			}
			return (bestCount >= LeastUses && float(bestCount) >= MostlyThere * float(infos[std::size_t(corner)].Total) ? best : TileRef{});
		}

		// Tiles of the strips that are the edge itself, and those of the corners, with the sides they're on
		template<class TFunc>
		void AddEdgeGround(const TerrainMaterial& material, TFunc&& add)
		{
			for (std::int32_t side = 0; side < SideCount; side++) {
				const TerrainStrip& strip = material.Strips[side];
				for (std::int32_t i = 0; i < strip.Length && !strip.IsEmpty(); i++) {
					add(strip.Tiles[std::size_t(strip.Offset / Size * strip.Length + i)], std::uint8_t(1 << side));
				}
			}
			for (std::int32_t corner = 0; corner < TerrainMaterial::CornerCount; corner++) {
				add(material.Corners[corner], std::uint8_t((1 << (corner >= TerrainMaterial::BottomLeft ? TerrainMaterial::Bottom : TerrainMaterial::Top)) |
					(1 << ((corner & 1) != 0 ? TerrainMaterial::Right : TerrainMaterial::Left))));
			}
		}

		// All tiles of the same ground, with the sides the levels end it on with them, `made` are those known by their pictures
		void FindGround(const SmallVectorImpl<TileInfo>& infos, const Pairs (&pairs)[2], const SmallVectorImpl<std::int32_t>& inside,
			const SmallVector<std::int32_t, 0> (&edges)[SideCount], ArrayView<const TerrainGroundTile> made, TerrainMaterial& material)
		{
			std::unordered_set<std::uint32_t> known;
			auto add = [&](const TileRef& tile, std::uint8_t sides) {
				if (!tile.IsEmpty() && material.Ground.size() < std::size_t(TerrainMaterial::MaxGround) && known.insert(ToKey(tile)).second) {
					material.Ground.push_back(TerrainGroundTile{ tile, sides });
				}
			};
			// What the terrain is drawn with goes first, it ends where it's drawn, a tile of the inside can be above what hangs from it
			AddEdgeGround(material, [&](const TileRef& tile, std::uint8_t sides) {
				if (std::find(material.Fill.begin(), material.Fill.end(), tile) == material.Fill.end()) {
					add(tile, sides);
				}
			});
			for (const TerrainGroundTile& ground : made) {
				add(ground.Tile, ground.Sides);
			}
			for (std::int32_t side = 0; side < SideCount; side++) {
				for (std::int32_t tile : edges[side]) {
					if (infos[std::size_t(tile)].Total < 2) {
						add(infos[std::size_t(tile)].Tile, std::uint8_t(1 << side));
					}
				}
			}
			// Those close to the inside, then those beside them, a corner can touch only edges
			SmallVector<bool, 0> isGround;
			isGround.resize(infos.size(), false);
			SmallVector<std::int32_t, 0> near;
			for (std::int32_t tile : inside) {
				isGround[std::size_t(tile)] = true;
				near.push_back(tile);
			}
			for (const SmallVector<std::int32_t, 0>& side : edges) {
				for (std::int32_t tile : side) {
					if (!isGround[std::size_t(tile)]) {
						isGround[std::size_t(tile)] = true;
						near.push_back(tile);
					}
				}
			}
			SmallVector<std::pair<std::uint32_t, std::int32_t>, 0> found;
			for (std::size_t i = 0; i < infos.size(); i++) {
				const TileInfo& info = infos[i];
				if (info.IsMerged || info.IsOpen || (info.SolidShare < 0.35f && !isGround[i]) || info.Total < 2) {
					continue;
				}
				std::uint32_t count = 0;
				for (std::int32_t other : near) {
					std::int32_t tile = std::int32_t(i);
					count += pairs[0].Get(tile, other) + pairs[0].Get(other, tile) + pairs[1].Get(tile, other) + pairs[1].Get(other, tile);
				}
				// Other kinds of ground touch it here and there too
				if (isGround[i] || (count >= 2 && float(count) >= 0.4f * float(info.Total))) {
					found.push_back({ info.Total, std::int32_t(i) });
				}
			}
			std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return (a.first != b.first ? a.first > b.first : a.second < b.second); });
			for (const auto& [total, target] : found) {
				const TileInfo& info = infos[std::size_t(target)];
				std::uint8_t sides = 0;
				for (std::int32_t side = 0; side < SideCount; side++) {
					sides |= (info.GetOpenShare(side) >= MostlyOpen ? 1 << side : 0);
				}
				// Those with a background painted into them are the same
				for (std::size_t i = 0; i < infos.size(); i++) {
					if (infos[i].MergedInto == target) {
						add(infos[i].Tile, sides);
					}
				}
			}
		}

		// Tiles that hang from a ceiling the levels have no tiles of their own for, the inside just ends there with them below it, as
		// with roots, `fringe` is empty if there are none
		void FindFringe(TerrainTiles& tiles, const SmallVectorImpl<TileInfo>& infos, const Pairs (&pairs)[2], const SmallVectorImpl<std::int32_t>& inside, const SmallVectorImpl<std::int32_t>& block, SmallVectorImpl<std::int32_t>& fringe)
		{
			// Share of the uses of a tile it hangs there in, how often at least, and the share of all ceilings that have something there
			constexpr float MostlyThere = 0.6f, LeastShare = 0.25f;
			constexpr std::uint32_t LeastUses = 8;
			// Pixels at its sides that have to be seen so it goes on there and isn't an end of it, and those at the ceiling
			constexpr std::int32_t LeastBeside = 2, LeastTouching = Size / 2;
			fringe.clear();
			SmallVector<std::int32_t, 0> hanging;
			std::uint32_t uses = 0, ceilings = 0;
			for (std::size_t i = 0; i < infos.size(); i++) {
				std::uint32_t count = 0, blockCount = 0;
				for (std::int32_t tile : inside) {
					count += pairs[1].Get(tile, std::int32_t(i));
				}
				for (std::int32_t tile : block) {
					blockCount += pairs[1].Get(tile, std::int32_t(i));
				}
				ceilings += (infos[i].SolidShare > 0.0f ? blockCount : 0);
				if (!infos[i].IsOpen || count < LeastUses || float(count) < MostlyThere * float(infos[i].Total)) {
					continue;
				}
				uses += count;
				const TerrainImage& image = *tiles.Get(infos[i].Tile);
				std::int32_t touching = 0, left = 0, right = 0;
				for (std::int32_t along = 0; along < Size; along++) {
					touching += (image.Pixels[along] != 0 ? 1 : 0);
					left += (image.Pixels[along * Size] != 0 ? 1 : 0);
					right += (image.Pixels[along * Size + Size - 1] != 0 ? 1 : 0);
				}
				if (touching >= LeastTouching && left >= LeastBeside && right >= LeastBeside && IsLowOutside(image, infos[i], TerrainMaterial::Bottom)) {
					hanging.push_back(std::int32_t(i));
				}
			}
			// What isn't above anything solid is a ceiling
			std::uint32_t total = 0;
			for (std::int32_t tile : block) {
				total += infos[std::size_t(tile)].Total;
			}
			ceilings = total - std::min(ceilings, total);
			if (hanging.empty() || float(uses) < LeastShare * float(ceilings)) {
				return;
			}
			std::sort(hanging.begin(), hanging.end(), [&infos](std::int32_t a, std::int32_t b) { return (infos[std::size_t(a)].Total != infos[std::size_t(b)].Total ? infos[std::size_t(a)].Total > infos[std::size_t(b)].Total : a < b); });
			SmallVector<std::int32_t, MaxRun> run;
			FindRun(hanging, pairs[0], run);
			fringe.append(run.begin(), run.end());
		}
	}

	void TerrainMaterials::Detect(TerrainTiles& tiles, const SmartTileModel& model, SmallVectorImpl<Entry>& found)
	{
		found.clear();
		SmallVector<SmartTileModel::TileUsage, 0> used;
		model.GetUsedTiles(used);
		SmallVector<TileInfo, 0> infos;
		std::unordered_map<std::uint32_t, std::int32_t> indices;
		for (const SmartTileModel::TileUsage& usage : used) {
			const TerrainImage* image = tiles.Get(usage.Tile);
			if (image == nullptr) {
				continue;
			}
			TileInfo info = {};
			info.Tile = usage.Tile;
			info.Total = usage.SpriteCount + usage.OtherCount;
			info.Weight = (float(usage.SpriteCount) + 0.1f * float(usage.OtherCount)) / float(info.Total);
			info.Group = -1;
			Measure(*image, tiles.GetPalette(), info);
			indices.emplace(ToKey(usage.Tile), std::int32_t(infos.size()));
			infos.push_back(info);
		}

		// What is next to each tile, by its collision, not only by whether there's a tile
		Pairs pairs[2];
		for (std::int32_t direction = 0; direction < 2; direction++) {
			bool isRight = (direction == 0);
			SmallVector<SmartTileModel::TilePair, 0> list;
			model.GetTilePairs(isRight, list);
			std::int32_t sideOfFirst = (isRight ? TerrainMaterial::Right : TerrainMaterial::Bottom), sideOfSecond = GetOpposite(sideOfFirst);
			for (const SmartTileModel::TilePair& pair : list) {
				auto first = indices.find(ToKey(pair.First)), second = indices.find(ToKey(pair.Second));
				if (first == indices.end() || second == indices.end()) {
					continue;
				}
				pairs[direction].Counts[Pairs::MakeKey(first->second, second->second)] = pair.Count;
				TileInfo& a = infos[std::size_t(first->second)];
				TileInfo& b = infos[std::size_t(second->second)];
				a.Closed[sideOfFirst] += (a.IsClosedBy(b, sideOfFirst, sideOfSecond) ? pair.Count : 0);
				b.Closed[sideOfSecond] += (b.IsClosedBy(a, sideOfSecond, sideOfFirst) ? pair.Count : 0);
			}
		}

		auto isInside = [](const TileInfo& info) {
			return (info.IsFull && info.Total >= 4 && info.GetOpenShare(TerrainMaterial::Top) <= MostlyClosed && info.GetOpenShare(TerrainMaterial::Bottom) <= MostlyClosed &&
				info.GetOpenShare(TerrainMaterial::Left) <= MostlyClosed && info.GetOpenShare(TerrainMaterial::Right) <= MostlyClosed);
		};
		// A tile with a background painted into it counts as the same one without it, that is what terrain is drawn with, so
		// what is behind it is seen, whether that's a background or nothing
		{
			SmallVector<std::int32_t, 0> targets;
			std::size_t count = infos.size();
			for (std::size_t i = 0; i < count; i++) {
				targets.push_back(std::int32_t(i));
				std::uint8_t openSides = 0;
				for (std::int32_t side = 0; side < SideCount; side++) {
					openSides |= (infos[i].GetOpenShare(side) >= MostlyOpen ? 1 << side : 0);
				}
				// One that already ends where nothing goes on from it has no background
				bool isClear = ((openSides & ~infos[i].Ending) == 0);
				TileRef twin = (isClear || isInside(infos[i]) ? TileRef{} : tiles.FindClearTwin(infos[i].Tile, openSides));
				if (twin.IsEmpty()) {
					continue;
				}
				auto it = indices.find(ToKey(twin));
				if (it == indices.end()) {
					TileInfo info = {};
					info.Tile = twin;
					info.Group = -1;
					Measure(*tiles.Get(twin), tiles.GetPalette(), info);
					it = indices.emplace(ToKey(twin), std::int32_t(infos.size())).first;
					infos.push_back(info);
				}
				targets[i] = it->second;
				TileInfo& source = infos[i];
				TileInfo& target = infos[std::size_t(it->second)];
				target.Weight = (target.Weight * float(target.Total) + source.Weight * float(source.Total)) / float(target.Total + source.Total);
				target.Total += source.Total;
				for (std::int32_t side = 0; side < SideCount; side++) {
					target.Closed[side] += source.Closed[side];
				}
				source.IsMerged = true;
			}
			while (targets.size() < infos.size()) {
				targets.push_back(std::int32_t(targets.size()));
			}
			// The one merged into can be merged itself
			for (std::int32_t& target : targets) {
				for (std::int32_t steps = 0; targets[std::size_t(target)] != target && steps < 4; steps++) {
					target = targets[std::size_t(target)];
				}
			}
			for (Pairs& direction : pairs) {
				direction.Merge(targets);
			}
			// The levels tell what is ground, but hardly ever use all of its tiles, those made for its sides and corners are
			// known by their pictures too
			for (std::int32_t i = 1; i < tiles.GetDocument().DefaultTileCount && i <= UINT16_MAX; i++) {
				TileRef tile = { std::uint16_t(i), 0, 0 };
				const TerrainImage* image = (indices.find(ToKey(tile)) == indices.end() ? tiles.Get(tile) : nullptr);
				if (image == nullptr) {
					continue;
				}
				TileInfo info = {};
				info.Tile = tile;
				info.Group = -1;
				Measure(*image, tiles.GetPalette(), info);
				if (info.Ending != 0 && info.SolidShare >= 0.6f) {
					indices.emplace(ToKey(tile), std::int32_t(infos.size()));
					targets.push_back(std::int32_t(infos.size()));
					infos.push_back(info);
				}
			}
			for (std::size_t i = 0; i < infos.size(); i++) {
				infos[i].MergedInto = targets[i];
			}
		}

		// Tiles of an inside, in groups of those next to each other
		SmallVector<std::int32_t, 0> parents;
		for (std::size_t i = 0; i < infos.size(); i++) {
			parents.push_back(std::int32_t(i));
		}
		auto findRoot = [&parents](std::int32_t i) {
			while (parents[std::size_t(i)] != i) {
				parents[std::size_t(i)] = parents[std::size_t(parents[std::size_t(i)])];
				i = parents[std::size_t(i)];
			}
			return i;
		};
		for (const Pairs& direction : pairs) {
			for (const auto& [key, count] : direction.Counts) {
				std::int32_t a = std::int32_t(std::uint32_t(key >> 32)), b = std::int32_t(std::uint32_t(key));
				// Kinds of ground touch here and there too, tiles of the same one do all the time
				if (a != b && isInside(infos[std::size_t(a)]) && isInside(infos[std::size_t(b)]) &&
					float(count) >= 0.08f * float(std::min(infos[std::size_t(a)].Total, infos[std::size_t(b)].Total))) {
					parents[std::size_t(findRoot(a))] = findRoot(b);
				}
			}
		}
		// Two kinds are taken for one by that where their border is long
		{
			std::unordered_map<std::int32_t, SmallVector<std::int32_t, 0>> grounds;
			for (std::size_t i = 0; i < infos.size(); i++) {
				if (!infos[i].IsMerged && isInside(infos[i])) {
					grounds[findRoot(std::int32_t(i))].push_back(std::int32_t(i));
				}
			}
			SmallVector<std::int32_t, 0> kinds;
			for (const auto& [root, inside] : grounds) {
				std::int32_t count = FindKinds(infos, pairs, inside, kinds);
				for (std::int32_t kind = 0; kind < count && count > 1; kind++) {
					std::int32_t first = inside[std::size_t(std::find(kinds.begin(), kinds.end(), kind) - kinds.begin())];
					for (std::size_t i = 0; i < inside.size(); i++) {
						if (kinds[i] == kind) {
							parents[std::size_t(inside[i])] = first;
						}
					}
				}
			}
		}
		struct Group
		{
			std::int32_t Root;
			float Weight;
			SmallVector<std::int32_t, 0> Inside;
			SmallVector<std::int32_t, 0> Edges[SideCount];
		};
		SmallVector<Group, 0> groups;
		float totalWeight = 0.0f;
		auto getInsideWeight = [](const TileInfo& info) {
			float weight = info.Weight * float(info.Total);
			for (std::int32_t side = 0; side < SideCount; side++) {
				weight *= 1.0f - info.GetOpenShare(side);
			}
			return weight;
		};
		for (std::size_t i = 0; i < infos.size(); i++) {
			if (infos[i].IsMerged || !isInside(infos[i])) {
				continue;
			}
			std::int32_t root = findRoot(std::int32_t(i));
			auto it = std::find_if(groups.begin(), groups.end(), [root](const Group& group) { return group.Root == root; });
			if (it == groups.end()) {
				groups.push_back(Group{ root, 0.0f, {}, {} });
				it = groups.end() - 1;
			}
			float weight = getInsideWeight(infos[i]);
			it->Weight += weight;
			it->Inside.push_back(std::int32_t(i));
			totalWeight += weight;
		}
		std::sort(groups.begin(), groups.end(), [](const Group& a, const Group& b) { return (a.Weight != b.Weight ? a.Weight > b.Weight : a.Root < b.Root); });
		std::size_t kept = 0;
		while (kept < groups.size() && kept < std::size_t(MaxFound) && groups[kept].Weight >= totalWeight * 0.02f) {
			kept++;
		}
		groups.erase(groups.begin() + kept, groups.end());
		for (std::size_t i = 0; i < groups.size(); i++) {
			for (std::int32_t tile : groups[i].Inside) {
				infos[std::size_t(tile)].Group = std::int32_t(i);
			}
		}

		// Tiles deeper inside than a tile at an edge, by how often, the levels tell which ground an edge is of by them
		auto getInner = [&pairs](std::int32_t side, std::int32_t tile, std::int32_t inner) {
			const Pairs& direction = pairs[IsVertical(side) ? 0 : 1];
			bool isFirst = (side == TerrainMaterial::Top || side == TerrainMaterial::Left);
			return (isFirst ? direction.Get(tile, inner) : direction.Get(inner, tile));
		};
		// Whether what sticks out of a wall or a ceiling goes on outside of it, in ground or in a single tile that is always there, as
		// with a wall behind it that's painted into both
		auto isHalf = [&](std::size_t i, std::int32_t side) {
			// Pixels it sticks out by at least for that, and the share of the uses the other tile is there in
			constexpr std::int32_t LeastOutside = 8;
			constexpr float MostlyThere = 0.6f;
			const TileInfo& info = infos[i];
			if (side == TerrainMaterial::Top || info.Flat[side] < LeastOutside || (info.Reaching & (1 << side)) == 0) {
				return false;
			}
			std::uint32_t ground = 0, most = 0;
			for (std::size_t j = 0; j < infos.size(); j++) {
				std::uint32_t count = getInner(GetOpposite(side), std::int32_t(i), std::int32_t(j));
				ground += (infos[j].SolidShare > 0.0f ? count : 0);
				most = std::max(most, infos[j].IsOpen ? count : 0u);
			}
			return (float(std::max(ground, most)) >= MostlyThere * float(info.Total));
		};
		for (std::size_t i = 0; i < infos.size(); i++) {
			const TileInfo& info = infos[i];
			for (std::int32_t side = 0; side < SideCount; side++) {
				if (!IsEdge(info, side) || isHalf(i, side)) {
					continue;
				}
				std::int32_t bestGroup = -1;
				std::uint32_t bestCount = 0;
				for (std::size_t g = 0; g < groups.size(); g++) {
					std::uint32_t count = 0;
					for (std::int32_t inner : groups[g].Inside) {
						count += getInner(side, std::int32_t(i), inner);
					}
					if (count > bestCount) {
						bestCount = count;
						bestGroup = std::int32_t(g);
					}
				}
				if (bestGroup >= 0) {
					groups[std::size_t(bestGroup)].Edges[side].push_back(std::int32_t(i));
				}
			}
		}

		// A ground with more kinds of surfaces makes a material of each, all the rest is the same
		for (std::size_t i = 0, count = groups.size(); i < count; i++) {
			SmallVector<SmallVector<std::int32_t, 0>, 0> surfaces;
			FindSurfaces(infos, pairs[0], groups[i].Edges[TerrainMaterial::Top], surfaces);
			for (std::size_t j = 1; j < surfaces.size() && groups.size() < std::size_t(MaxFound); j++) {
				Group other = groups[i];
				other.Edges[TerrainMaterial::Top] = Death::move(surfaces[j]);
				groups.push_back(Death::move(other));
			}
			groups[i].Edges[TerrainMaterial::Top] = Death::move(surfaces[0]);
		}

		for (Group& group : groups) {
			Entry entry = {};
			entry.Usage = std::uint32_t(group.Weight);
			TerrainMaterial& material = entry.Material;
			auto byWeight = [&infos](auto&& getWeight) {
				return [&infos, getWeight](std::int32_t a, std::int32_t b) {
					float weightA = getWeight(infos[std::size_t(a)]), weightB = getWeight(infos[std::size_t(b)]);
					return (weightA != weightB ? weightA > weightB : a < b);
				};
			};

			// Rows of a run each below the one before, as many until the first one can follow again
			std::sort(group.Inside.begin(), group.Inside.end(), byWeight(getInsideWeight));
			SmallVector<std::int32_t, MaxRun> run;
			FindRun(group.Inside, pairs[0], run);
			SmallVector<std::int32_t, 0> block;
			block.append(run.begin(), run.end());
			std::int32_t width = std::int32_t(run.size()), height = 1;
			float bestScore = -1e30f;
			auto getRowScore = [&](std::int32_t from, std::int32_t to) {
				float score = 0.0f;
				for (std::int32_t x = 0; x < width; x++) {
					std::uint32_t count = pairs[1].Get(block[std::size_t(from * width + x)], block[std::size_t(to * width + x)]);
					if (count == 0) {
						return -1.0f;
					}
					score += std::log(float(count));
				}
				return score / float(width);
			};
			float score = 0.0f;
			for (std::int32_t rows = 1; rows <= MaxRun; rows++) {
				if (rows > 1) {
					bool isRow = true;
					for (std::int32_t x = 0; x < width; x++) {
						std::int32_t above = block[std::size_t((rows - 2) * width + x)], best = -1;
						std::uint32_t bestCount = 0;
						for (std::int32_t inner : group.Inside) {
							// It has to go on from the tile on the left too
							if (x > 0 && pairs[0].Get(block[std::size_t((rows - 1) * width + x - 1)], inner) == 0) {
								continue;
							}
							std::uint32_t count = pairs[1].Get(above, inner);
							if (count > bestCount) {
								bestCount = count;
								best = inner;
							}
						}
						isRow &= (best >= 0);
						block.push_back(best);
						if (best < 0) {
							break;
						}
					}
					if (!isRow || pairs[0].Get(block[std::size_t(rows * width - 1)], block[std::size_t((rows - 1) * width)]) == 0) {
						break;
					}
					score += std::max(getRowScore(rows - 2, rows - 1), 0.0f);
				}
				float closing = getRowScore(rows - 1, 0);
				if (closing >= 0.0f) {
					float total = (score + closing) / float(rows) + 0.35f * float(rows);
					if (total > bestScore) {
						bestScore = total;
						height = rows;
					}
				}
			}
			// The least part of it that repeats
			auto repeatsEvery = [&](std::int32_t w, std::int32_t h) {
				for (std::int32_t y = 0; y < height; y++) {
					for (std::int32_t x = 0; x < width; x++) {
						if (block[std::size_t(y * width + x)] != block[std::size_t((y % h) * width + x % w)]) {
							return false;
						}
					}
				}
				return true;
			};
			std::int32_t periodX = 1, periodY = 1;
			while (periodX < width && (width % periodX != 0 || !repeatsEvery(periodX, height))) {
				periodX++;
			}
			while (periodY < height && (height % periodY != 0 || !repeatsEvery(width, periodY))) {
				periodY++;
			}
			SmallVector<std::int32_t, 0> period;
			for (std::int32_t y = 0; y < periodY; y++) {
				for (std::int32_t x = 0; x < periodX; x++) {
					period.push_back(block[std::size_t(y * width + x)]);
				}
			}
			block = Death::move(period);
			width = periodX;
			height = periodY;
			float insideColor[3] = {};
			for (std::int32_t tile : block) {
				for (std::int32_t channel = 0; channel < 3; channel++) {
					insideColor[channel] += infos[std::size_t(tile)].Color[channel] / float(block.size());
				}
			}
			material.FillWidth = width;
			material.FillHeight = height;
			for (std::int32_t i = 0; i < width * height; i++) {
				material.Fill.push_back(infos[std::size_t(block[std::size_t(i)])].Tile);
			}

			// Tiles that end in the air on one side only are made for that side, whether the levels use them or not
			auto isMadeFor = [](const TileInfo& info, std::int32_t side) {
				return ((info.Ending & (1 << side)) != 0 && (info.Reaching | (1 << side)) == (1 << SideCount) - 1);
			};
			auto fitsInside = [&](const TileInfo& info, std::int32_t side) {
				if (GetColorDistance(info.Color, insideColor) > MaxShadowColorSpread) {
					return false;
				}
				const TerrainImage* image = tiles.Get(info.Tile);
				bool isFirst = (side == TerrainMaterial::Top || side == TerrainMaterial::Left);
				std::int32_t across = (IsVertical(side) ? std::int32_t(TerrainMaterial::Top) : std::int32_t(TerrainMaterial::Left));
				return std::any_of(block.begin(), block.end(), [&](std::int32_t tile) {
					const TerrainImage* inner = tiles.Get(infos[std::size_t(tile)].Tile);
					return GoTogether(isFirst ? *image : *inner, isFirst ? *inner : *image, tiles.GetPalette(), across);
				});
			};
			for (std::size_t i = 0; i < infos.size(); i++) {
				const TileInfo& info = infos[i];
				for (std::int32_t side : { TerrainMaterial::Bottom, TerrainMaterial::Left, TerrainMaterial::Right }) {
					SmallVector<std::int32_t, 0>& edges = group.Edges[side];
					// Those used only a few times weren't taken above
					if (!info.IsMerged && info.Total < 3 && info.Flat[side] >= 0 && info.IsSolidAt[GetOpposite(side)] && isMadeFor(info, side) && fitsInside(info, side) &&
						std::find(edges.begin(), edges.end(), std::int32_t(i)) == edges.end()) {
						edges.push_back(std::int32_t(i));
					}
				}
			}

			SmallVector<std::int32_t, 0> allEdges[SideCount];
			auto isBelowSurface = [&](std::int32_t tile) {
				std::uint32_t count = 0;
				for (std::int32_t surface : allEdges[TerrainMaterial::Top]) {
					count += pairs[1].Get(surface, tile);
				}
				return (float(count) >= MostlyOpen * float(infos[std::size_t(tile)].Total));
			};
			// Anything can hang from any tile that is a ceiling, not only from those the ceilings are drawn with
			SmallVector<std::int32_t, 0> ceilings = group.Edges[TerrainMaterial::Bottom];
			std::copy(std::begin(group.Edges), std::end(group.Edges), std::begin(allEdges));
			float raggedEdges[SideCount] = {};
			// What is outside of the tiles of each side
			SmallVector<std::int32_t, 0> outerRows[SideCount];
			for (std::int32_t side = 0; side < SideCount; side++) {
				SmallVector<std::int32_t, 0>& edges = group.Edges[side];
				if (side == TerrainMaterial::Bottom && std::none_of(edges.begin(), edges.end(), [&infos](std::int32_t i) { return (infos[std::size_t(i)].Total >= 3); })) {
					FindFringe(tiles, infos, pairs, group.Inside, block, outerRows[side]);
					if (!outerRows[side].empty()) {
						TerrainStrip& strip = material.Strips[side];
						strip.Length = std::int32_t(outerRows[side].size());
						strip.Rows = 1;
						for (std::int32_t i = 0; i < strip.Length; i++) {
							strip.Tiles.push_back(material.Fill[std::size_t(i) % material.Fill.size()]);
						}
						continue;
					}
				}
				std::int32_t across = (IsVertical(side) ? std::int32_t(TerrainMaterial::Top) : std::int32_t(TerrainMaterial::Left));
				bool isEdgeFirst = (side == TerrainMaterial::Top || side == TerrainMaterial::Left);
				auto getJoint = [&](const TileRef& tile) {
					float sum = 0.0f;
					for (const TileRef& inner : material.Fill) {
						float difference = GetJointDifference(*tiles.Get(isEdgeFirst ? tile : inner), *tiles.Get(isEdgeFirst ? inner : tile), tiles.GetPalette(), across);
						sum += (difference >= 0.0f ? difference : MaxJointDifference);
					}
					return sum / float(material.Fill.size());
				};
				float usualJoint = 0.0f;
				for (const TileRef& inner : material.Fill) {
					usualJoint += getJoint(inner) / float(material.Fill.size());
				}
				if (side != TerrainMaterial::Top) {
					// One of any color is of the same ground if it goes over into the inside and into itself, and is mostly beside it
					auto goesOver = [&](std::int32_t i) {
						constexpr float LeastDifference = 8.0f, MostDifference = 20.0f, MostOwnDifference = 45.0f;
						const TileInfo& info = infos[std::size_t(i)];
						std::uint32_t count = 0;
						// Walls can have tiles of their own beside them in the ground
						const SmallVectorImpl<std::int32_t>& beside = (IsVertical(side) ? group.Inside : block);
						for (std::int32_t inner : beside) {
							count += getInner(side, i, inner);
						}
						const TerrainImage& image = *tiles.Get(info.Tile);
						float own = GetJointDifference(image, image, tiles.GetPalette(), side);
						return (float(count) >= MostlyOpen * float(info.Total) && own >= 0.0f && own <= MostOwnDifference && getJoint(info.Tile) <= std::clamp(usualJoint * 1.25f, LeastDifference, MostDifference));
					};
					float closest = MaxColorDistance;
					for (std::int32_t i : edges) {
						closest = std::min(closest, GetColorDistance(infos[std::size_t(i)].Color, insideColor));
					}
					edges.erase(std::remove_if(edges.begin(), edges.end(), [&](std::int32_t i) {
						bool isShadow = (side == TerrainMaterial::Bottom || infos[std::size_t(i)].Ragged[side] > 0.1f);
						return (GetColorDistance(infos[std::size_t(i)].Color, insideColor) > std::min(closest + (isShadow ? MaxShadowColorSpread : MaxColorSpread), MaxColorDistance) && !goesOver(i));
					}), edges.end());
				}
				if (edges.empty()) {
					continue;
				}
				bool anyMade = (side != TerrainMaterial::Top && std::any_of(edges.begin(), edges.end(), [&](std::int32_t i) { return isMadeFor(infos[std::size_t(i)], side); }));
				auto getEdgeWeight = [&, side, anyMade](const TileInfo& info) {
					float weight = info.Weight * float(info.Total) * info.GetOpenShare(side);
					if (anyMade) {
						if (isMadeFor(info, side)) {
							// Also if it's never used, but one that sticks out of the edge is of another kind then
							weight += (info.Flat[side] <= 2 ? 4.0f : 1.0f);
						} else if ((info.Ending & ~(1 << side)) != 0) {
							// It ends on another side too, it's for a corner
							weight *= 0.05f;
						}
					}
					if (side != TerrainMaterial::Top) {
						// Ground ends with any tile of the inside here and there, a tile made for ceilings or for walls is hardly anywhere
						// else
						float open = info.GetOpenShare(side);
						weight *= open * open * (1.0f + 4.0f * info.Ragged[side]);
						if (IsVertical(side) && GetForeignShare(*tiles.Get(info.Tile), tiles.GetPalette(), insideColor) > 0.01f) {
							// A leaf or anything else on it would be repeated all the way up
							weight *= 0.05f;
						}
						if (IsVertical(side) && info.Total < 3) {
							// No level tells that it's only the ground, it can be a wall with a window as well
							weight *= GetLikeness(info.Color, insideColor);
						}
						// A sharp edge where it goes on into the inside would be seen all along it
						float joint = getJoint(info.Tile), most = std::max(usualJoint * 1.5f, 20.0f);
						if (joint > most) {
							weight *= (most / joint) * (most / joint) * (most / joint);
						}
					}
					return weight;
				};
				std::sort(edges.begin(), edges.end(), byWeight(getEdgeWeight));
				// Those of the same depth as the one used the most, the others would make steps. One that's deep in its tiles can be only
				// a step as well, it has to be used more than all of the others.
				auto shallow = std::find_if(edges.begin(), edges.end(), [&](std::int32_t i) { return (infos[std::size_t(i)].Flat[side] < DeepFlat); });
				auto deep = std::find_if(edges.begin(), edges.end(), [&](std::int32_t i) { return (infos[std::size_t(i)].Flat[side] >= DeepFlat); });
				auto getWeightOf = [&](std::int32_t offset) {
					float sum = 0.0f;
					for (std::int32_t i : edges) {
						sum += (infos[std::size_t(i)].Flat[side] == offset ? getEdgeWeight(infos[std::size_t(i)]) : 0.0f);
					}
					return sum;
				};
				std::int32_t offset = infos[std::size_t(shallow != edges.end() ? *shallow : *deep)].Flat[side];
				if (shallow != edges.end() && deep != edges.end() && getWeightOf(infos[std::size_t(*deep)].Flat[side]) > getWeightOf(offset)) {
					offset = infos[std::size_t(*deep)].Flat[side];
				}
				edges.erase(std::remove_if(edges.begin(), edges.end(), [&](std::int32_t i) { return infos[std::size_t(i)].Flat[side] != offset; }), edges.end());
				if (side == TerrainMaterial::Top) {
					// Where the ground has something on it, those that look as the inside there would leave holes in it
					float distinct = GetColorDistance(infos[std::size_t(edges[0])].TopColor, insideColor);
					edges.erase(std::remove_if(edges.begin(), edges.end(), [&](std::int32_t i) {
						return (GetColorDistance(infos[std::size_t(i)].TopColor, insideColor) < distinct * 0.4f);
					}), edges.end());
					KeepUsualSurface(infos, edges, getEdgeWeight);
					FindRun(edges, pairs[0], run);
				} else {
					// Ceilings and walls are short in the levels, so they don't tell enough about what goes with what, the borders of the tiles do
					run.clear();
					run.push_back(edges[0]);
					float least = getEdgeWeight(infos[std::size_t(edges[0])]) * 0.3f, ragged = infos[std::size_t(edges[0])].Ragged[side];
					while (run.size() < std::size_t(MaxRun)) {
						const TerrainImage* first = tiles.Get(infos[std::size_t(run.front())].Tile);
						const TerrainImage* last = tiles.Get(infos[std::size_t(run.back())].Tile);
						std::int32_t best = -1;
						float bestWeight = least;
						for (std::int32_t tile : edges) {
							const TerrainImage* image = tiles.Get(infos[std::size_t(tile)].Tile);
							// Rounded ones and flat ones don't mix
							if (std::find(run.begin(), run.end(), tile) != run.end() || std::abs(infos[std::size_t(tile)].Ragged[side] - ragged) > 0.4f || !GoTogether(*last, *image, tiles.GetPalette(), side) || !GoTogether(*image, *first, tiles.GetPalette(), side)) {
								continue;
							}
							float weight = getEdgeWeight(infos[std::size_t(tile)]) * (1.0f + float(pairs[IsVertical(side) ? 1 : 0].Get(run.back(), tile)));
							if (weight > bestWeight) {
								bestWeight = weight;
								best = tile;
							}
						}
						if (best < 0) {
							break;
						}
						run.push_back(best);
					}
				}
				raggedEdges[side] = infos[std::size_t(run[0])].Ragged[side];
				// One of so many uses of a tile there has to be the same one behind it to be taken
				constexpr std::uint32_t LeastBelow = 4;
				TerrainStrip& strip = material.Strips[side];
				SmallVector<std::int32_t, MaxRun> ordered;
				ordered.append(run.begin(), run.end());
				strip.Group = (MixRun(tiles, infos, pairs[IsVertical(side) ? 1 : 0], edges, side, run) ? 1 : 0);
				if (!IsVertical(side)) {
					FindOuterRow(tiles, infos, pairs[1], side, run, strip.Group != 0, outerRows[side]);
					if (strip.Group != 0 && outerRows[side].empty()) {
						// They can go on one after another only as the levels have them
						FindOuterRow(tiles, infos, pairs[1], side, ordered, false, outerRows[side]);
						if (!outerRows[side].empty()) {
							run.assign(ordered.begin(), ordered.end());
							strip.Group = 0;
						}
					}
				}
				strip.Length = std::int32_t(run.size());
				strip.Rows = 2;
				strip.Offset = offset;
				for (std::int32_t tile : run) {
					strip.Tiles.push_back(infos[std::size_t(tile)].Tile);
				}
				for (std::size_t i = 0; i < run.size(); i++) {
					// Once or here and there is no evidence, any tile of the inside is as good then
					std::int32_t tile = run[i], best = block[i % block.size()];
					std::uint32_t bestCount = std::max<std::uint32_t>(side != TerrainMaterial::Top ? 1 : 0, infos[std::size_t(tile)].Total / LeastBelow);
					for (std::int32_t inner : group.Inside) {
						std::uint32_t count = getInner(side, tile, inner);
						// Where the ground is thin, what is below its surface is right beside its other edges too, and what is only a part of
						// something larger would end there
						bool isFitting = (count > bestCount && (isBelowSurface(inner) ? side == TerrainMaterial::Top : getJoint(infos[std::size_t(inner)].Tile) <= std::max(usualJoint * 1.5f, 20.0f)));
						if (isFitting) {
							bestCount = count;
							best = inner;
						}
					}
					strip.Tiles.push_back(infos[std::size_t(best)].Tile);
				}
			}
			FindVariations(tiles, infos, pairs, group.Inside, block, insideColor, material);
			SmallVector<TerrainGroundTile, 0> made;
			FindCorners(tiles, infos, pairs, group.Inside, allEdges, raggedEdges, insideColor, material, made);
			FindInnerCorners(tiles, infos, pairs, allEdges, insideColor, material);
			for (std::int32_t side : { TerrainMaterial::Top, TerrainMaterial::Bottom }) {
				if (outerRows[side].empty()) {
					continue;
				}
				TerrainStrip& strip = material.Strips[side];
				SmallVector<TileRef, 0> rows;
				for (std::int32_t tile : outerRows[side]) {
					rows.push_back(infos[std::size_t(tile)].Tile);
				}
				rows.append(strip.Tiles.begin(), strip.Tiles.end());
				strip.Tiles = Death::move(rows);
				strip.Rows++;
				strip.Offset += Size;
				for (std::int32_t corner = 0; corner < 2 && side == TerrainMaterial::Top; corner++) {
					auto it = std::find_if(infos.begin(), infos.end(), [&](const TileInfo& info) { return (info.Tile == material.Corners[corner]); });
					if (!material.Corners[corner].IsEmpty() && it != infos.end()) {
						material.UpperCorners[corner] = FindAboveCorner(infos, pairs[1], std::int32_t(it - infos.begin()));
					}
				}
			}
			FindDecorations(tiles, infos, pairs, group.Edges[TerrainMaterial::Top], outerRows[TerrainMaterial::Top], false, material.Decorations);
			FindDecorations(tiles, infos, pairs, ceilings, outerRows[TerrainMaterial::Bottom], true, material.Decorations);
			// A wall the levels have only on one side, the other one is the same mirrored
			for (std::int32_t side : { TerrainMaterial::Left, TerrainMaterial::Right }) {
				const TerrainStrip& other = material.Strips[GetOpposite(side)];
				if (material.Strips[side].IsEmpty() && !other.IsEmpty()) {
					TerrainStrip mirrored = other;
					for (TileRef& tile : mirrored.Tiles) {
						tile.Flags ^= Formats::TileRecord::FlipX;
					}
					material.Strips[side] = Death::move(mirrored);
				}
			}
			for (std::int32_t corner = 0; corner < TerrainMaterial::CornerCount; corner++) {
				const TileRef& other = material.Corners[corner ^ 1];
				if (material.Corners[corner].IsEmpty() && !other.IsEmpty()) {
					material.Corners[corner] = other;
					material.Corners[corner].Flags ^= Formats::TileRecord::FlipX;
				}
			}
			FindGround(infos, pairs, group.Inside, allEdges, made, material);
			found.push_back(Death::move(entry));
		}
		// Ground that can be walked on first
		std::stable_sort(found.begin(), found.end(), [](const Entry& a, const Entry& b) {
			return (!a.Material.Strips[TerrainMaterial::Top].IsEmpty() && b.Material.Strips[TerrainMaterial::Top].IsEmpty());
		});
	}

	namespace
	{
		// A tile as the rules keep it, by the tile set it's in, `false` if they can't
		bool WriteTile(const LevelDocument& document, const TileRef& tile, JsonValue& value)
		{
			if (tile.Source != TileRef::DefaultTileSet && !TerrainRules::IsRuleTile(document, tile)) {
				return false;
			}
			std::uint16_t index = tile.Index;
			StringView name;
			if (tile.Source != TileRef::DefaultTileSet) {
				const Formats::ExtraTileSetRecord& tileSet = document.ExtraTileSets[std::size_t(tile.Source) - 1];
				index = std::uint16_t(index + tileSet.Offset);
				name = tileSet.Name;
			}
			value = RulesFile::MakeTile(index, std::uint8_t(tile.Flags & (Formats::TileRecord::FlipX | Formats::TileRecord::FlipY)), name);
			return true;
		}

		// The empty tile if it isn't in any tile set of the level
		TileRef ReadTile(const LevelDocument& document, JsonElement value)
		{
			std::uint32_t index = (value.IsObject() ? value.GetUInt32("i"_s, 0) : std::uint32_t(std::max<std::int32_t>(value.AsInt32(0), 0)));
			if (!value.IsObject()) {
				return (index <= UINT16_MAX && (document.DefaultTileCount < 0 || std::int32_t(index) < document.DefaultTileCount) ? TileRef{ std::uint16_t(index), TileRef::DefaultTileSet, 0 } : TileRef{});
			}
			std::uint8_t flags = std::uint8_t(value.GetUInt32("f"_s, 0) & (Formats::TileRecord::FlipX | Formats::TileRecord::FlipY));
			StringView tileSet = value.GetString("s"_s);
			if (tileSet.empty()) {
				bool isKnown = (index <= UINT16_MAX && (document.DefaultTileCount < 0 || std::int32_t(index) < document.DefaultTileCount));
				return (isKnown ? TileRef{ std::uint16_t(index), TileRef::DefaultTileSet, flags } : TileRef{});
			}
			for (std::size_t i = 0; i < document.ExtraTileSets.size() && i < TileRef::LastExtraTileSet; i++) {
				const Formats::ExtraTileSetRecord& record = document.ExtraTileSets[i];
				if ((record.Flags & Formats::ExtraTileSetRecord::Embedded) == 0 && index >= record.Offset && index < std::uint32_t(record.Offset) + record.Count &&
					StringUtils::lowercase(record.Name) == StringUtils::lowercase(tileSet)) {
					return TileRef{ std::uint16_t(index - record.Offset), std::uint8_t(i + 1), flags };
				}
			}
			return TileRef{};
		}

		bool ReadTiles(const LevelDocument& document, JsonElement value, std::int32_t width, std::int32_t height, SmallVectorImpl<TileRef>& tiles)
		{
			tiles.clear();
			if (!value.IsArray()) {
				return false;
			}
			bool any = false;
			for (JsonElement tile : value.GetElements()) {
				tiles.push_back(ReadTile(document, tile));
				any |= !tiles.back().IsEmpty();
				if (tiles.size() >= std::size_t(width) * std::size_t(height)) {
					return any;
				}
			}
			return false;
		}

		// Tiles that are empty in `known` too, as those of tile sets the level doesn't have, stay as they're stored
		JsonValue WriteTiles(const LevelDocument& document, ArrayView<const TileRef> tiles, ArrayView<const TileRef> known = {}, const JsonElement& stored = {})
		{
			JsonValue list = JsonValue::MakeArray();
			bool isSameSize = (tiles.size() == known.size() && stored.IsArray() && stored.Size() >= known.size());
			for (std::size_t i = 0; i < tiles.size(); i++) {
				JsonValue value;
				if (isSameSize && tiles[i].IsEmpty() && known[i].IsEmpty()) {
					value = JsonValue(stored[i]);
				} else if (!WriteTile(document, tiles[i], value)) {
					value = JsonValue(0);
				}
				list.Append(Death::move(value));
			}
			return list;
		}

		constexpr StringView SideNames[SideCount] = { "top"_s, "bottom"_s, "left"_s, "right"_s };

		std::int32_t ReadSize(const JsonElement& value, StringView name, std::int32_t max)
		{
			return std::int32_t(std::clamp<std::uint32_t>(value.GetUInt32(name, 1), 1, std::uint32_t(max)));
		}

		// `decorations` gets the index each decoration that was read has among those stored, `variations` the same of the variations
		void ReadMaterial(const LevelDocument& document, const JsonElement& value, TerrainMaterial& material, SmallVectorImpl<std::int32_t>& decorations, SmallVectorImpl<std::int32_t>& variations)
		{
			material.Name = value.GetString("name"_s);
			material.MaxAngle = std::clamp<std::int32_t>(std::int32_t(value.GetUInt32("angle"_s, TerrainMaterial::DefaultMaxAngle)), 10, 80);
			material.IsBackground = value.GetBool("background"_s, false);
			material.Shadow = std::int32_t(std::min<std::uint32_t>(value.GetUInt32("shadow"_s, 0), TerrainMaterial::MaxShadow));
			material.Outline = std::int32_t(std::min<std::uint32_t>(value.GetUInt32("outline"_s, 0), TerrainMaterial::MaxOutline));
			material.IsAround = value.GetBool("around"_s, false);
			JsonElement fill = value["fill"_s];
			if (fill.IsObject()) {
				std::int32_t width = ReadSize(fill, "w"_s, TerrainMaterial::MaxFillSize), height = ReadSize(fill, "h"_s, TerrainMaterial::MaxFillSize);
				if (ReadTiles(document, fill["tiles"_s], width, height, material.Fill)) {
					material.FillWidth = width;
					material.FillHeight = height;
				}
			}
			for (std::int32_t side = 0; side < SideCount; side++) {
				JsonElement source = value[SideNames[side]];
				if (!source.IsObject()) {
					continue;
				}
				TerrainStrip strip;
				strip.Length = ReadSize(source, "n"_s, TerrainStrip::MaxLength);
				strip.Rows = ReadSize(source, "r"_s, TerrainStrip::MaxRows);
				strip.Offset = std::int32_t(std::min<std::uint32_t>(source.GetUInt32("o"_s, 0), std::uint32_t(strip.Rows * Size - 1)));
				strip.Group = std::int32_t(std::min<std::uint32_t>(source.GetUInt32("random"_s, 0), std::uint32_t(strip.Length)));
				strip.Depth = std::int32_t(std::min<std::uint32_t>(source.GetUInt32("depth"_s, 0), std::uint32_t(strip.Rows * Size - strip.Offset)));
				strip.IsStraight = source.GetBool("straight"_s, false);
				strip.IsTurned = source.GetBool("turned"_s, false);
				strip.IsClipped = source.GetBool("clipped"_s, false);
				strip.IsFitted = source.GetBool("fitted"_s, false);
				if (ReadTiles(document, source["tiles"_s], strip.Length, strip.Rows, strip.Tiles)) {
					material.Strips[side] = Death::move(strip);
				}
			}
			JsonElement corners = value["corners"_s];
			if (corners.IsObject()) {
				SmallVector<TileRef, 0> list;
				if (ReadTiles(document, corners["tiles"_s], 2, 2, list)) {
					std::copy(list.begin(), list.end(), std::begin(material.Corners));
				}
			}
			JsonElement upperCorners = value["upperCorners"_s];
			if (upperCorners.IsObject()) {
				SmallVector<TileRef, 0> list;
				if (ReadTiles(document, upperCorners["tiles"_s], 2, 1, list)) {
					std::copy(list.begin(), list.end(), std::begin(material.UpperCorners));
				}
			}
			JsonElement innerCorners = value["innerCorners"_s];
			if (innerCorners.IsObject()) {
				SmallVector<TileRef, 0> list;
				if (ReadTiles(document, innerCorners["tiles"_s], 2, 2, list)) {
					std::copy(list.begin(), list.end(), std::begin(material.InnerCorners));
				}
				if (ReadTiles(document, innerCorners["upper"_s], 2, 1, list)) {
					std::copy(list.begin(), list.end(), std::begin(material.UpperInnerCorners));
				}
				material.InnerRow = std::int32_t(std::min<std::uint32_t>(innerCorners.GetUInt32("row"_s, 0), 1));
			}
			JsonElement lowerCorners = value["lowerCorners"_s];
			if (lowerCorners.IsObject()) {
				SmallVector<TileRef, 0> list;
				if (ReadTiles(document, lowerCorners["tiles"_s], 2, 1, list)) {
					std::copy(list.begin(), list.end(), std::begin(material.LowerCorners));
				}
			}
			JsonElement animations = value["animations"_s];
			if (animations.IsArray()) {
				for (JsonElement source : animations.GetElements()) {
					if (!source.IsObject() || !source["tiles"_s].IsArray() || material.Animations.size() >= std::size_t(TerrainMaterial::MaxAnimations)) {
						continue;
					}
					TerrainAnimation animation;
					animation.Speed = std::int32_t(std::clamp<std::uint32_t>(source.GetUInt32("speed"_s, 10), 1, 100));
					bool isKnown = true;
					for (JsonElement tile : source["tiles"_s].GetElements()) {
						if (animation.Frames.size() < std::size_t(TerrainAnimation::MaxFrames)) {
							animation.Frames.push_back(ReadTile(document, tile));
							isKnown &= !animation.Frames.back().IsEmpty();
						}
					}
					if (isKnown && animation.Frames.size() > 1) {
						material.Animations.push_back(Death::move(animation));
					}
				}
			}
			JsonElement others = value["variations"_s];
			if (others.IsArray()) {
				std::int32_t index = 0;
				for (JsonElement source : others.GetElements()) {
					TerrainVariation variation;
					if (source.IsObject() && material.Variations.size() < std::size_t(TerrainMaterial::MaxVariations)) {
						variation.Width = ReadSize(source, "w"_s, TerrainVariation::MaxSize);
						variation.Height = ReadSize(source, "h"_s, TerrainVariation::MaxSize);
						variation.Chance = std::int32_t(std::min<std::uint32_t>(source.GetUInt32("chance"_s, 0), 100));
						if (ReadTiles(document, source["tiles"_s], variation.Width, variation.Height, variation.Tiles)) {
							material.Variations.push_back(Death::move(variation));
							variations.push_back(index);
						}
					}
					index++;
				}
			}
			JsonElement ground = value["ground"_s];
			if (ground.IsObject() && ground["tiles"_s].IsArray() && ground["sides"_s].IsArray()) {
				for (JsonElement tile : ground["tiles"_s].GetElements()) {
					if (material.Ground.size() < std::size_t(TerrainMaterial::MaxGround)) {
						material.Ground.push_back(TerrainGroundTile{ ReadTile(document, tile), 0 });
					}
				}
				std::size_t i = 0;
				for (JsonElement sides : ground["sides"_s].GetElements()) {
					if (i < material.Ground.size()) {
						material.Ground[i++].Sides = std::uint8_t(sides.AsInt32(0) & ((1 << SideCount) - 1));
					}
				}
			}
			JsonElement things = value["decorations"_s];
			if (things.IsArray()) {
				std::int32_t index = 0;
				for (JsonElement source : things.GetElements()) {
					TerrainDecoration decoration;
					if (source.IsObject()) {
						decoration.IsHanging = source.GetBool("hanging"_s, false);
					}
					std::size_t count = std::size_t(std::count_if(material.Decorations.begin(), material.Decorations.end(), [&decoration](const TerrainDecoration& other) { return other.IsHanging == decoration.IsHanging; }));
					if (source.IsObject() && count < std::size_t(TerrainMaterial::MaxDecorations)) {
						decoration.Width = ReadSize(source, "w"_s, TerrainDecoration::MaxSize);
						decoration.Height = ReadSize(source, "h"_s, TerrainDecoration::MaxSize);
						decoration.Chance = std::int32_t(std::min<std::uint32_t>(source.GetUInt32("chance"_s, 100), 100));
						if (ReadTiles(document, source["tiles"_s], decoration.Width, decoration.Height, decoration.Tiles)) {
							material.Decorations.push_back(Death::move(decoration));
							decorations.push_back(index);
						}
					}
					index++;
				}
			}
		}

		// Writes a material over the one it was before, if there's any, see TerrainMaterials::Write()
		JsonValue WriteMaterial(const LevelDocument& document, const TerrainMaterial& material, const JsonElement& stored)
		{
			// As it was read, only what differs from it was changed
			TerrainMaterial known;
			SmallVector<std::int32_t, 0> knownDecorations, knownVariations;
			bool isNew = !stored.IsObject();
			if (!isNew) {
				ReadMaterial(document, stored, known, knownDecorations, knownVariations);
				if (known.Ground.empty()) {
					TerrainMaterials::AddOwnGround(known);
				}
			}
			JsonValue value = (isNew ? JsonValue::MakeObject() : JsonValue(stored));
			value.Set("name"_s, material.Name);
			if (material.MaxAngle != known.MaxAngle) {
				value.Set("angle"_s, material.MaxAngle);
			}
			if (material.IsBackground != known.IsBackground) {
				value.Set("background"_s, material.IsBackground);
			}
			if (material.Shadow != known.Shadow) {
				value.Set("shadow"_s, material.Shadow);
			}
			if (material.Outline != known.Outline) {
				value.Set("outline"_s, material.Outline);
			}
			if (material.IsAround != known.IsAround) {
				value.Set("around"_s, material.IsAround);
			}
			if (!std::equal(material.Animations.begin(), material.Animations.end(), known.Animations.begin(), known.Animations.end())) {
				JsonValue animations = JsonValue::MakeArray();
				for (const TerrainAnimation& animation : material.Animations) {
					JsonValue target = JsonValue::MakeObject();
					target.Set("speed"_s, animation.Speed);
					target.Set("tiles"_s, WriteTiles(document, animation.Frames));
					animations.Append(Death::move(target));
				}
				value.Set("animations"_s, Death::move(animations));
			}
			if (!std::equal(material.Variations.begin(), material.Variations.end(), known.Variations.begin(), known.Variations.end())) {
				JsonElement storedVariations = stored["variations"_s];
				JsonValue variations = JsonValue::MakeArray();
				for (const TerrainVariation& variation : material.Variations) {
					auto it = std::find(known.Variations.begin(), known.Variations.end(), variation);
					if (it != known.Variations.end()) {
						variations.Append(JsonValue(storedVariations[std::size_t(knownVariations[std::size_t(it - known.Variations.begin())])]));
						continue;
					}
					JsonValue target = JsonValue::MakeObject();
					target.Set("w"_s, variation.Width);
					target.Set("h"_s, variation.Height);
					target.Set("chance"_s, variation.Chance);
					target.Set("tiles"_s, WriteTiles(document, variation.Tiles));
					variations.Append(Death::move(target));
				}
				// Those the level can't show weren't removed
				for (std::int32_t i = 0; i < std::int32_t(storedVariations.Size()); i++) {
					if (std::find(knownVariations.begin(), knownVariations.end(), i) == knownVariations.end()) {
						variations.Append(JsonValue(storedVariations[std::size_t(i)]));
					}
				}
				value.Set("variations"_s, Death::move(variations));
			}
			bool isSameFill = (material.FillWidth == known.FillWidth && material.FillHeight == known.FillHeight);
			if (!isSameFill || !std::equal(material.Fill.begin(), material.Fill.end(), known.Fill.begin(), known.Fill.end())) {
				if (material.IsEmpty()) {
					value.Remove("fill"_s);
				} else {
					JsonValue fill = JsonValue::MakeObject();
					fill.Set("w"_s, material.FillWidth);
					fill.Set("h"_s, material.FillHeight);
					fill.Set("tiles"_s, WriteTiles(document, material.Fill, isSameFill ? ArrayView<const TileRef>(known.Fill) : ArrayView<const TileRef>(), stored["fill"_s]["tiles"_s]));
					value.Set("fill"_s, Death::move(fill));
				}
			}
			for (std::int32_t side = 0; side < SideCount; side++) {
				const TerrainStrip& strip = material.Strips[side];
				const TerrainStrip& knownStrip = known.Strips[side];
				if (strip == knownStrip) {
					continue;
				}
				if (strip.IsEmpty()) {
					value.Remove(SideNames[side]);
					continue;
				}
				bool isSameSize = (strip.Length == knownStrip.Length && strip.Rows == knownStrip.Rows);
				JsonValue target = JsonValue::MakeObject();
				target.Set("n"_s, strip.Length);
				target.Set("r"_s, strip.Rows);
				if (strip.Offset != 0) {
					target.Set("o"_s, strip.Offset);
				}
				if (strip.Group != 0) {
					target.Set("random"_s, strip.Group);
				}
				if (strip.Depth != 0) {
					target.Set("depth"_s, strip.Depth);
				}
				if (strip.IsStraight) {
					target.Set("straight"_s, true);
				}
				if (strip.IsTurned) {
					target.Set("turned"_s, true);
				}
				if (strip.IsClipped) {
					target.Set("clipped"_s, true);
				}
				if (strip.IsFitted) {
					target.Set("fitted"_s, true);
				}
				target.Set("tiles"_s, WriteTiles(document, strip.Tiles, isSameSize ? ArrayView<const TileRef>(knownStrip.Tiles) : ArrayView<const TileRef>(), stored[SideNames[side]]["tiles"_s]));
				value.Set(SideNames[side], Death::move(target));
			}
			if (!std::equal(std::begin(material.Corners), std::end(material.Corners), std::begin(known.Corners))) {
				JsonValue target = JsonValue::MakeObject();
				target.Set("tiles"_s, WriteTiles(document, material.Corners, known.Corners, stored["corners"_s]["tiles"_s]));
				value.Set("corners"_s, Death::move(target));
			}
			if (!std::equal(std::begin(material.UpperCorners), std::end(material.UpperCorners), std::begin(known.UpperCorners))) {
				JsonValue target = JsonValue::MakeObject();
				target.Set("tiles"_s, WriteTiles(document, material.UpperCorners, known.UpperCorners, stored["upperCorners"_s]["tiles"_s]));
				value.Set("upperCorners"_s, Death::move(target));
			}
			if (!std::equal(std::begin(material.InnerCorners), std::end(material.InnerCorners), std::begin(known.InnerCorners)) ||
				!std::equal(std::begin(material.UpperInnerCorners), std::end(material.UpperInnerCorners), std::begin(known.UpperInnerCorners)) || material.InnerRow != known.InnerRow) {
				JsonValue target = JsonValue::MakeObject();
				target.Set("tiles"_s, WriteTiles(document, material.InnerCorners, known.InnerCorners, stored["innerCorners"_s]["tiles"_s]));
				if (std::any_of(std::begin(material.UpperInnerCorners), std::end(material.UpperInnerCorners), [](const TileRef& tile) { return !tile.IsEmpty(); })) {
					target.Set("upper"_s, WriteTiles(document, material.UpperInnerCorners, known.UpperInnerCorners, stored["innerCorners"_s]["upper"_s]));
				}
				if (material.InnerRow != 0) {
					target.Set("row"_s, material.InnerRow);
				}
				value.Set("innerCorners"_s, Death::move(target));
			}
			if (!std::equal(std::begin(material.LowerCorners), std::end(material.LowerCorners), std::begin(known.LowerCorners))) {
				JsonValue target = JsonValue::MakeObject();
				target.Set("tiles"_s, WriteTiles(document, material.LowerCorners, known.LowerCorners, stored["lowerCorners"_s]["tiles"_s]));
				value.Set("lowerCorners"_s, Death::move(target));
			}
			auto isSameGround = [](const TerrainGroundTile& a, const TerrainGroundTile& b) { return (a.Tile == b.Tile && a.Sides == b.Sides); };
			if (!std::equal(material.Ground.begin(), material.Ground.end(), known.Ground.begin(), known.Ground.end(), isSameGround)) {
				SmallVector<TileRef, 0> tiles, knownTiles;
				JsonValue sides = JsonValue::MakeArray();
				for (const TerrainGroundTile& ground : material.Ground) {
					tiles.push_back(ground.Tile);
					sides.Append(std::int32_t(ground.Sides));
				}
				for (const TerrainGroundTile& ground : known.Ground) {
					knownTiles.push_back(ground.Tile);
				}
				JsonValue target = JsonValue::MakeObject();
				target.Set("tiles"_s, WriteTiles(document, tiles, knownTiles, stored["ground"_s]["tiles"_s]));
				target.Set("sides"_s, Death::move(sides));
				value.Set("ground"_s, Death::move(target));
			}
			if (!std::equal(material.Decorations.begin(), material.Decorations.end(), known.Decorations.begin(), known.Decorations.end())) {
				JsonElement storedDecorations = stored["decorations"_s];
				JsonValue decorations = JsonValue::MakeArray();
				for (const TerrainDecoration& decoration : material.Decorations) {
					auto it = std::find(known.Decorations.begin(), known.Decorations.end(), decoration);
					if (it != known.Decorations.end()) {
						decorations.Append(JsonValue(storedDecorations[std::size_t(knownDecorations[std::size_t(it - known.Decorations.begin())])]));
						continue;
					}
					JsonValue target = JsonValue::MakeObject();
					target.Set("w"_s, decoration.Width);
					target.Set("h"_s, decoration.Height);
					if (decoration.IsHanging) {
						target.Set("hanging"_s, true);
					}
					if (decoration.Chance != 100) {
						target.Set("chance"_s, decoration.Chance);
					}
					target.Set("tiles"_s, WriteTiles(document, decoration.Tiles));
					decorations.Append(Death::move(target));
				}
				// Those the level can't show weren't removed
				for (std::int32_t i = 0; i < std::int32_t(storedDecorations.Size()); i++) {
					if (std::find(knownDecorations.begin(), knownDecorations.end(), i) == knownDecorations.end()) {
						decorations.Append(JsonValue(storedDecorations[std::size_t(i)]));
					}
				}
				value.Set("decorations"_s, Death::move(decorations));
			}
			return value;
		}
	}

	void TerrainMaterials::Read(const LevelDocument& document, const JsonElement& list, SmallVectorImpl<TerrainMaterial>& materials)
	{
		materials.clear();
		if (!list.IsArray()) {
			return;
		}
		SmallVector<std::int32_t, 0> decorations, variations;
		for (JsonElement value : list.GetElements()) {
			if (value.IsObject()) {
				decorations.clear();
				variations.clear();
				ReadMaterial(document, value, materials.emplace_back(), decorations, variations);
				if (materials.back().Ground.empty()) {
					AddOwnGround(materials.back());
				}
			}
		}
	}

	void TerrainMaterials::AddOwnGround(TerrainMaterial& material)
	{
		std::unordered_set<std::uint32_t> known;
		for (const TerrainGroundTile& ground : material.Ground) {
			known.insert(ToKey(ground.Tile));
		}
		auto add = [&](const TileRef& tile, std::uint8_t sides) {
			if (!tile.IsEmpty() && material.Ground.size() < std::size_t(TerrainMaterial::MaxGround) && known.insert(ToKey(tile)).second) {
				material.Ground.push_back(TerrainGroundTile{ tile, sides });
			}
		};
		AddEdgeGround(material, add);
		for (const TileRef& tile : material.Fill) {
			add(tile, 0);
		}
		for (const TerrainVariation& variation : material.Variations) {
			for (const TileRef& tile : variation.Tiles) {
				add(tile, 0);
			}
		}
	}

	JsonValue TerrainMaterials::Write(const LevelDocument& document, const SmallVectorImpl<TerrainMaterial>& materials, ArrayView<const std::int32_t> sources, const JsonElement& stored)
	{
		SmallVector<JsonElement, 0> known;
		if (stored.IsArray()) {
			for (JsonElement value : stored.GetElements()) {
				if (value.IsObject()) {
					known.push_back(value);
				}
			}
		}
		JsonValue list = JsonValue::MakeArray();
		for (std::size_t i = 0; i < materials.size(); i++) {
			std::int32_t source = (i < sources.size() ? sources[i] : -1);
			list.Append(WriteMaterial(document, materials[i], source >= 0 && source < std::int32_t(known.size()) ? known[std::size_t(source)] : JsonElement()));
		}
		return list;
	}

	bool TerrainMaterials::Load(StringView tileSet, const LevelDocument& document, SmallVectorImpl<TerrainMaterial>& materials)
	{
		materials.clear();
		// The file can be written by hand or come with a tile set, a value of another type than expected is left out
		JsonDocument doc;
		if (!RulesFile::Read(tileSet, doc)) {
			return false;
		}
		Read(document, doc["materials"_s], materials);
		return (!materials.empty() && doc["onlyMaterials"_s].AsBool(false));
	}

	bool TerrainMaterials::Save(StringView tileSet, const LevelDocument& document, const SmallVectorImpl<TerrainMaterial>& materials, ArrayView<const std::int32_t> sources)
	{
		// The other parts of the rules stay as they are, rules that can't be read aren't written over, all would be lost
		JsonValue doc;
		JsonDocument stored;
		if (RulesFile::TryRead(tileSet, doc) == RulesFile::ReadResult::Unreadable || RulesFile::TryRead(tileSet, stored) == RulesFile::ReadResult::Unreadable) {
			LOGW("Terrain materials of tile set \"{}\" aren't saved, the rules there can't be read, fix or remove the file first", tileSet);
			return false;
		}
		if (materials.empty()) {
			doc.Remove("materials"_s);
		} else {
			doc.Set("materials"_s, Write(document, materials, sources, stored["materials"_s]));
		}
		return RulesFile::Write(tileSet, doc);
	}

	String TerrainMaterials::GetUnusedName(const LevelDocument& document, const SmallVectorImpl<TerrainMaterial>& materials)
	{
		// Terrain can still be drawn with a material that was removed, it's found by its name to be drawn again
		TerrainData terrain;
		TerrainData::Read(document, terrain);
		for (std::size_t number = materials.size() + 1; ; number++) {
			// TRANSLATORS: Name of a material of terrain made by hand without a name of its own, {} is its number
			String name = _fx("editor", "Material {}", number);
			auto hasName = [&name](const TerrainMaterial& material) { return (material.Name == name); };
			if (std::none_of(materials.begin(), materials.end(), hasName) && std::none_of(terrain.Materials.begin(), terrain.Materials.end(), hasName)) {
				return name;
			}
		}
	}

	void TerrainMaterials::Update(TerrainTiles& tiles, const SmartTileModel& model)
	{
		const LevelDocument& document = tiles.GetDocument();
		StringView tileSet = document.Properties.DefaultTileSet;
		// The levels are learned one by one. The level being edited is learned too, all the time, what's found shouldn't
		// change under the hands because of that, it matters only while no other level uses the tile set.
		std::uint64_t key = std::uint64_t(std::uint32_t(model.GetLevelCount())) << 1 | (model.IsReady() ? 1 : 0);
		if (model.GetLevelCount() == 0) {
			key = xxHash3(&key, sizeof(key), model.GetRevision());
		}
		for (const Formats::ExtraTileSetRecord& record : document.ExtraTileSets) {
			if ((record.Flags & Formats::ExtraTileSetRecord::Embedded) == 0) {
				key = xxHash3(record.Name.data(), record.Name.size(), key + record.Offset);
				key += record.Count;
			}
		}
		if (_tileSet == tileSet && _key == key && _revision != 0) {
			return;
		}
		_tileSet = tileSet;
		_key = key;

		SmallVector<Entry, 0> entries, found;
		SmallVector<TerrainMaterial, 0> custom;
		bool isOnly = Load(tileSet, document, custom);
		for (TerrainMaterial& material : custom) {
			entries.push_back(Entry{ Death::move(material), true, 0 });
		}
		if (!isOnly) {
			Detect(tiles, model, found);
		}
		for (Entry& entry : found) {
			bool isKnown = std::any_of(entries.begin(), entries.end(), [&entry](const Entry& other) { return other.Material.HasSameGraphics(entry.Material); });
			if (!isKnown) {
				entries.push_back(Death::move(entry));
			}
		}
		_entries = Death::move(entries);
		_revision++;
	}

	void TerrainMaterials::Invalidate()
	{
		_tileSet = {};
		_key = 0;
	}

	String TerrainMaterials::GetLabel(std::int32_t index) const
	{
		if (index < 0 || index >= std::int32_t(_entries.size())) {
			return {};
		}
		std::int32_t number = 1;
		for (std::int32_t i = 0; i < index; i++) {
			number += (_entries[i].IsCustom == _entries[index].IsCustom ? 1 : 0);
		}
		if (!_entries[index].IsCustom) {
			// TRANSLATORS: Name of a material of terrain found in the tile set, {} is its number
			return _fx("editor", "Found {}", number);
		}
		// TRANSLATORS: Name of a material of terrain made by hand without a name of its own, {} is its number
		return (_entries[index].Material.Name.empty() ? _fx("editor", "Material {}", number) : _entries[index].Material.Name);
	}

	std::int32_t TerrainMaterials::Find(const TerrainMaterial& material) const
	{
		for (std::size_t i = 0; i < _entries.size(); i++) {
			if (_entries[i].Material.HasSameGraphics(material)) {
				return std::int32_t(i);
			}
		}
		return -1;
	}
}

#endif
