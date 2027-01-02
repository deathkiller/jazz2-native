#include "TerrainRaster.h"

#if defined(WITH_EDITOR)

#include "../Common/BezierPath.h"
#include "../Common/ToolMath.h"
#include "../../Formats/TileSetFile.h"
#include "../../../nCine/CommonConstants.h"

#include <Cryptography/xxHash.h>

#include <algorithm>
#include <cmath>
#include <cstring>

using Death::Cryptography::xxHash3;

namespace Jazz2::Editor
{
	namespace
	{
		using ToolMath::FloorDivide;
		using ToolMath::PositiveModulo;
		using ToolMath::ToCellKey;

		// Pixels a surface can go up or down by from one column to the next and still be the same surface
		constexpr std::int32_t MaxStep = 4;
		// The least depth a strip has before it can go over into the inside, and the most it can change by per pixel
		constexpr std::int32_t MinCut = 10;
		constexpr std::int32_t MaxCutStep = 8;
		// How far the color of what is on an edge is from the inside at least, and how deep it can be
		constexpr float MinDistinct = 40.0f;
		constexpr std::int32_t MaxDistinct = 24;
		// How much a change of the depth by a pixel matters, a joint that jumps up and down is seen more than a smooth one
		constexpr std::uint32_t CutStepCost = 100;
		// A joint where something ends that is seen on one side only
		constexpr std::uint32_t MissingCost = 60000;
		// The same through something that is on a tile, as a flower
		constexpr std::uint32_t ThingCost = 40000;
		// Pixels a piece can have at most to be removed if it isn't connected with the rest
		constexpr std::int32_t MostLoose = 20;
		// And the least it has if it's only thin
		constexpr std::int32_t LeastHair = 3;
		// Where an edge gets other graphics, a strip runs out to a part of its thickness, and to so many pixels
		constexpr float ThinnestScale = 0.4f;
		constexpr std::int32_t ThinnestCut = 3;
		// Most pixels it sticks out by there
		constexpr float ThinnestOffset = 4.0f;
		// Most pixels a strip gets thicker by per pixel of the edge
		constexpr float MaxTaper = 1.25f;
		// Pixels a wall that sticks out more than what it turns into takes to come nearer to the edge, besides those of its height
		constexpr float WallTaper = 10.0f;
		// And the least of what sticks out that is left of it
		constexpr float LeastOutside = 0.1f;
		// How much deeper a surface can be drawn with each pixel from its end beside a wall
		constexpr float MitreSlope = 1.5f;
		// How much an edge can lean, in pixels per pixel, until its strip gets thinner, and where only what has to be of it is left
		constexpr float LeastLean = 0.1f;
		constexpr float MostLean = 0.3f;
		// Pixels of it left then if nothing else grows on it, about as thick as a rock
		constexpr std::int32_t TurnedCut = 18;
		// What is as good as straight, in pixels per pixel, the strip is there as it is in the tile set
		constexpr float Straight = 0.06f;
		// How much a wall has to lean over what is under it to be drawn as a ceiling
		constexpr float HangingLean = 0.3f;
		// Colors that fewer pixels of the tiles have than one of so many aren't used for mixing
		constexpr std::int32_t RareColor = 400;
		// Most pixels on both sides of a joint where the colors go over from one side to the other one
		constexpr std::int32_t MaxSeam = 8;
		// Pixels from a corner between terrain and ground that was there within which holes in the outline are filled, twice as
		// many as they're deep there
		constexpr std::int32_t InnerReach = 16;
		// How far past an edge there has to be something beside it for such a corner
		constexpr std::int32_t PastEdge = 6;
		// Pixels from ground that was there within which terrain goes over into the inside
		constexpr std::int32_t GroundReach = 10;
		// Most pixels there are of a strip in a corner between two pieces of an edge, more of them only if they're of different
		// outlines that meet there, each has its own place in the strip then
		constexpr float MostInCorner = 48.0f;
		// Pixels from the side of a wall that can be seen through, as between its stones
		constexpr std::int32_t DeepestHole = TerrainImage::Size / 2;
		// Most pixels the edge of ground laid by hand is usually away from where it's drawn, and the widest gap between it and a
		// shape that is closed, as between the stones of a wall a shape touches
		constexpr std::int32_t MaxUneven = 4;
		constexpr std::int32_t MaxGap = 8;

		std::int32_t GetSeam(std::int32_t blend)
		{
			return std::min((blend + 1) / 3, MaxSeam);
		}
		// How deep ground that was there stays as it is under a surface that's below its own
		constexpr std::int32_t KeptDepth = 2 * TerrainImage::Size;
		// How much higher or lower the ground can be on the sides of a decoration than in the middle of it
		constexpr std::int32_t MaxDecorationSlope = 14;
		// The same for what doesn't follow the ground, it would hang in the air on one side
		constexpr std::int32_t MaxStandingSlope = 4;
		// How much an edge can lean and still have a strip that's only for straight ones, in pixels per pixel
		constexpr float MostStraightLean = 0.12f;
		// How dark the outline is right at the edge, of the light that's lost in a full shadow, less so on a surface
		constexpr float OutlineStrength = 0.75f;
		constexpr float SurfaceOutlineStrength = 0.45f;
		// The most columns a surface goes over a wall, or a wall over it, and how much each of them counts
		constexpr std::int32_t MostOverWall = 20;
		constexpr std::uint32_t OverWallCost = 60;
		// How far grass runs out to a point into a wall, as in the tile sets
		constexpr std::int32_t PointedLength = 12;
		// Marks a cell without any variation of the inside
		constexpr std::uint16_t UsualTile = UINT16_MAX;
		// Share of the light that's left right at the terrain in its shadow
		constexpr float DarkestShadow = 0.22f;
		// How much deeper than it's thick a strip can be by columns or rows, on the steepest edge
		constexpr float MostStretched = 4.3f;
		// Pixels the picture of a surface begins higher above its collision at 45 degrees than on flat ground, as in the tile sets
		// of the game, only the sides of the player touch a slope, so it would seem to float above it otherwise
		constexpr float SlopeSink = 5.0f;
		// Pixels within which it gets there from flat ground
		constexpr float SlopeReach = 24.0f;
		// Not in a texture
		constexpr std::size_t NoPixel = std::size_t(-1);
		// Pixels of the tile at the end of a strip that are taken, the room it has in the strip on both sides, and the line they
		// begin at, no level is as long
		constexpr std::int32_t CapWidth = 16, CapRoom = 16, FirstCap = 1 << 24;
		// Nothing of the strip is there, as past the end of the edge
		constexpr std::int16_t NoDepth = INT16_MAX;
		// Lines of straight ground beside a slope where the strip goes only as deep as on it, and how much deeper it gets then per
		// line, so there isn't only a scrap of what is below it on a short straight piece
		constexpr float BesideSlope = 20.0f, DeeperBeside = 1.0f;
		// And the least lines with all of it between two slopes, it stays as deep as on them otherwise
		constexpr float LeastDeep = 48.0f;

		// Of two colors, one that is only a little brighter or darker is nearer than one of another hue
		std::uint32_t GetHueDifference(std::uint32_t a, std::uint32_t b)
		{
			constexpr std::int32_t HueWeight = 8;
			std::int32_t red = std::int32_t(a & 0xFF) - std::int32_t(b & 0xFF), green = std::int32_t((a >> 8) & 0xFF) - std::int32_t((b >> 8) & 0xFF),
				blue = std::int32_t((a >> 16) & 0xFF) - std::int32_t((b >> 16) & 0xFF), all = red + green + blue;
			return std::uint32_t(all * all + HueWeight * (3 * (red * red + green * green + blue * blue) - all * all));
		}

		std::uint32_t GetRandom(std::uint32_t a, std::uint32_t b, std::uint32_t salt)
		{
			std::uint32_t hash = (a * 0x8DA6B343u) ^ (b * 0xD8163841u) ^ (salt * 0x9E3779B1u);
			hash = (hash ^ (hash >> 15)) * 0x2C1B3C6Du;
			hash = (hash ^ (hash >> 12)) * 0x297A2D39u;
			return hash ^ (hash >> 15);
		}

		template<class T>
		std::uint64_t Mix(std::uint64_t hash, const T& value)
		{
			return xxHash3(&value, sizeof(value), hash);
		}

		std::uint32_t ToTileKey(const TileRef& tile)
		{
			return std::uint32_t(tile.Index) | (std::uint32_t(tile.Source) << 16) | (std::uint32_t(tile.Flags & (Formats::TileRecord::FlipX | Formats::TileRecord::FlipY)) << 24);
		}

		void AddColor(float (&color)[3], std::uint32_t pixel)
		{
			for (std::int32_t channel = 0; channel < 3; channel++) {
				color[channel] += float((pixel >> (channel * 8)) & 0xFF);
			}
		}

		// Pixel at a side of a tile, at a position along it
		std::int32_t GetPixelAt(std::int32_t side, std::int32_t along)
		{
			constexpr std::int32_t Last = TerrainImage::Size - 1;
			switch (side) {
				case TerrainMaterial::Top: return along;
				case TerrainMaterial::Bottom: return Last * TerrainImage::Size + along;
				case TerrainMaterial::Left: return along * TerrainImage::Size;
				default: return along * TerrainImage::Size + Last;
			}
		}

		// Sides of a tile that is flipped, a bit for each
		std::uint8_t SwapSides(std::uint8_t sides, std::int32_t first, std::int32_t second)
		{
			std::uint8_t others = std::uint8_t(sides & ~((1 << first) | (1 << second)));
			return std::uint8_t(others | ((sides & (1 << first)) != 0 ? 1 << second : 0) | ((sides & (1 << second)) != 0 ? 1 << first : 0));
		}

		// A step from a side of a tile to its inside
		Vector2i GetInward(std::int32_t side)
		{
			switch (side) {
				case TerrainMaterial::Top: return Vector2i(0, 1);
				case TerrainMaterial::Bottom: return Vector2i(0, -1);
				case TerrainMaterial::Left: return Vector2i(1, 0);
				default: return Vector2i(-1, 0);
			}
		}

		float GetColorDistance(const float (&a)[3], const float (&b)[3])
		{
			float sum = 0.0f;
			for (std::int32_t channel = 0; channel < 3; channel++) {
				sum += (a[channel] - b[channel]) * (a[channel] - b[channel]);
			}
			return std::sqrt(sum);
		}

		// Pixel of a row at a depth from the left or from the right side of a tile
		std::int32_t GetPixelAcross(std::int32_t side, std::int32_t depth, std::int32_t row)
		{
			return row * TerrainImage::Size + (side == TerrainMaterial::Left ? depth : TerrainImage::Size - 1 - depth);
		}

		std::uint64_t MixTiles(std::uint64_t hash, const SmallVectorImpl<TileRef>& tiles)
		{
			hash = Mix(hash, std::uint32_t(tiles.size()));
			return (tiles.empty() ? hash : xxHash3(tiles.data(), tiles.size() * sizeof(TileRef), hash));
		}

		// Lines of an edge along which a strip runs out
		std::int32_t GetTaperLength(std::int32_t blend, std::int32_t height)
		{
			return std::max(blend * 4, std::int32_t(std::ceil(float(height) / MaxTaper)));
		}

		// Without a call where the processor has no instruction for it, this is done for each pixel
		std::int32_t Floor(float value)
		{
			std::int32_t result = std::int32_t(value);
			return result - (value < float(result) ? 1 : 0);
		}

		std::int32_t Ceil(float value)
		{
			std::int32_t result = std::int32_t(value);
			return result + (value > float(result) ? 1 : 0);
		}

		// Position in a texture that repeats, most of them have a power of two of pixels
		std::int32_t Wrap(std::int32_t position, std::int32_t size)
		{
			return ((size & (size - 1)) == 0 ? position & (size - 1) : PositiveModulo(position, size));
		}

		// How much longer an edge that leans is than its lines
		float GetStretch(float lean)
		{
			return std::sqrt(1.0f + lean * lean);
		}

		// Whether a surface or a ceiling that is drawn as a wall goes the other way, as if it was turned to its side
		bool IsMirrored(std::int32_t axis, std::int32_t side, bool isFrom)
		{
			return (axis == 1 && ((side == TerrainMaterial::Bottom && !isFrom) || (side == TerrainMaterial::Top && isFrom)));
		}

		// The first pixel whose center is at a position or after it
		std::int32_t FirstPixel(float position)
		{
			return Ceil(position - 0.5f);
		}
	}

	std::int32_t TerrainRaster::Texture::GetColumn(std::int32_t line) const
	{
		if (line >= FirstCap) {
			return Length + line - FirstCap;
		}
		if (Order.empty()) {
			return Wrap(line, Length);
		}
		std::int32_t group = FloorDivide(line, GroupWidth);
		return Order[std::size_t(group & (RandomPeriod - 1))] * GroupWidth + line - group * GroupWidth;
	}

	TerrainRaster::TerrainRaster(TerrainTiles& tiles, std::int32_t layer, const TerrainData& terrain, PreviousGetter&& getPrevious)
		: _tiles(tiles), _getPrevious(Death::move(getPrevious)), _palette(tiles.GetPalette()), _layer(nullptr), _repeatX(false), _repeatY(false), _ownSegmentCount(0), _polygonCount(0), _maxOffset(0), _maxShadow(0),
			_hasBackground(false), _area(0, 0, 0, 0), _reach(0), _window(0), _reachCells(0), _firstSpans{}, _insideCell(INT32_MIN, INT32_MIN), _insideMaterial(nullptr), _insideImage(nullptr), _insideIndex(0), _leastDetail(TerrainDetail::Full), _hasMaterialTiles(false)
	{
		const LevelDocument& document = tiles.GetDocument();
		if (layer < 0 || layer >= std::int32_t(document.Layers.size())) {
			return;
		}
		_layer = &document.Layers[layer];
		_repeatX = (!_layer->IsSpriteLayer() && (_layer->Record.Flags & Formats::LayerRecord::RepeatX) != 0);
		_repeatY = (!_layer->IsSpriteLayer() && (_layer->Record.Flags & Formats::LayerRecord::RepeatY) != 0);

		AddMaterials(terrain);
		for (bool isBackground : { true, false }) {
			auto isDrawn = [&](const TerrainShape& shape) {
				return (shape.Layer == layer && !shape.ExistingTiles && shape.Material >= 0 && shape.Material < std::int32_t(_materials.size()) &&
					!GetMaterial(shape.Material).Fill.IsEmpty() && GetMaterial(shape.Material).Source.IsBackground == isBackground);
			};
			for (std::int32_t i = 0; i < std::int32_t(_materials.size()) && !isBackground && !_repeatX && !_repeatY; i++) {
				// The ground laid by hand of each of them goes behind all of the shapes
				auto first = std::find_if(terrain.Shapes.begin(), terrain.Shapes.end(), [&](const TerrainShape& shape) { return (shape.Material == i && isDrawn(shape)); });
				if (first == terrain.Shapes.end() || GetMaterial(i).Parts.empty()) {
					continue;
				}
				TerrainShape& ground = *_groundShapes.emplace_back(std::make_unique<TerrainShape>());
				ground.Layer = layer;
				ground.Material = i;
				ground.Blend = first->Blend;
				ground.Detail = first->Detail;
				for (const TerrainShape& shape : terrain.Shapes) {
					ground.Detail = (shape.Material == i && isDrawn(shape) ? std::min(ground.Detail, shape.Detail) : ground.Detail);
				}
				_shapes.push_back(Shape{ &ground, i, Mix(Mix(~GetMaterial(i).Hash, ground.Blend), ground.Detail), false, true });
			}
			for (const TerrainShape& shape : terrain.Shapes) {
				if (!isDrawn(shape)) {
					continue;
				}
				std::uint64_t hash = Mix(GetMaterial(shape.Material).Hash, shape.Kind);
				hash = Mix(hash, shape.Depth);
				hash = Mix(hash, shape.Seed);
				hash = Mix(hash, shape.Bumps);
				hash = Mix(hash, shape.Decorations);
				hash = Mix(hash, shape.Blend);
				hash = Mix(hash, shape.Detail);
				_shapes.push_back(Shape{ &shape, shape.Material, hash, isBackground, false });
				_hasBackground |= isBackground;
				_leastDetail = std::max(_leastDetail, shape.Detail);
				_maxShadow = std::max(_maxShadow, isBackground ? 0 : GetMaterial(shape.Material).Source.Shadow);
			}
		}
		AddOutlines();
		_ownSegmentCount = std::int32_t(_segments.size());
		AddGround();
		MarkCells();
	}

	TerrainRaster::~TerrainRaster()
	{
	}

	void TerrainRaster::AddMaterials(const TerrainData& terrain)
	{
		std::shared_ptr<void>& cache = _tiles.GetPrepared();
		if (cache == nullptr) {
			cache = std::make_shared<Prepared>();
		}
		_prepared = std::static_pointer_cast<Prepared>(cache);
		SmallVector<std::shared_ptr<Material>, 0>& prepared = _prepared->Materials;
		for (const TerrainMaterial& source : terrain.Materials) {
			// The same as in the last drawing, there are many of them while a node is dragged
			auto known = std::find_if(prepared.begin(), prepared.end(), [&source](const std::shared_ptr<Material>& other) {
				const SmallVector<TerrainGroundTile, 0>& ground = other->Source.Ground;
				return (other->Source.HasSameGraphics(source) && ground.size() == source.Ground.size() && std::equal(ground.begin(), ground.end(), source.Ground.begin(),
					[](const TerrainGroundTile& a, const TerrainGroundTile& b) { return (a.Tile == b.Tile && a.Sides == b.Sides); }));
			});
			if (known != prepared.end()) {
				_materials.push_back(*known);
				_maxOffset = std::max(_maxOffset, (*known)->MaxOffset);
				continue;
			}
			_materials.push_back(std::make_shared<Material>());
			Material& material = *_materials.back();
			material.Source = source;
			material.MaxSlope = std::tan(float(source.MaxAngle) * fDegToRad);
			MakeTexture(_tiles, source, -1, material.Fill);
			MakeInside(_tiles, material);
			material.Hash = MixTiles(Mix(Mix(Mix(0, source.FillWidth), source.FillHeight), source.MaxAngle), source.Fill);
			for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
				Texture& drawn = material.Strips[side];
				MakeTexture(_tiles, source, side, drawn);
				if (!drawn.IsEmpty()) {
					// By columns or rows it's thicker where the edge leans
					bool isWall = (side == TerrainMaterial::Left || side == TerrainMaterial::Right);
					float stretch = std::min(GetStretch(isWall ? 1.0f / material.MaxSlope : std::max(material.MaxSlope, 1.0f / material.MaxSlope)), MostStretched);
					drawn.Reach = std::int32_t(float(drawn.Height - drawn.Offset + MaxSeam) * stretch) + 1;
					material.MaxOffset = std::max(material.MaxOffset, std::int32_t((float(drawn.Offset) + (side == TerrainMaterial::Top ? SlopeSink : 0.0f)) * stretch) + 1);
				}
				const TerrainStrip& strip = source.Strips[side];
				material.Hash = MixTiles(Mix(Mix(Mix(Mix(material.Hash, strip.Length), strip.Rows), strip.Offset), strip.Group), strip.Tiles);
				material.Hash = Mix(Mix(Mix(material.Hash, strip.Depth), strip.IsStraight), strip.IsTurned);
				material.Hash = Mix(Mix(material.Hash, strip.IsClipped), strip.IsFitted);
			}
			for (std::int32_t corner = 0; corner < TerrainMaterial::CornerCount; corner++) {
				TileRef upper = (corner <= TerrainMaterial::TopRight ? source.UpperInnerCorners[corner] : TileRef{});
				material.Hash = Mix(Mix(material.Hash, source.InnerCorners[corner]), upper);
				if (!source.InnerCorners[corner].IsEmpty()) {
					SmallVector<TileRef, 2> tile;
					if (!upper.IsEmpty()) {
						tile.push_back(upper);
					}
					tile.push_back(source.InnerCorners[corner]);
					MakeTexture(_tiles, tile, 1, std::int32_t(tile.size()), -1, material.InnerCorners[corner]);
				}
			}
			material.Hash = Mix(Mix(Mix(material.Hash, source.Outline), source.InnerRow), source.IsAround);
			for (const TerrainAnimation& animation : source.Animations) {
				material.Hash = MixTiles(Mix(material.Hash, animation.Speed), animation.Frames);
			}
			for (const TerrainVariation& variation : source.Variations) {
				material.Hash = MixTiles(Mix(Mix(Mix(material.Hash, variation.Width), variation.Height), variation.Chance), variation.Tiles);
			}
			material.Hash = Mix(Mix(material.Hash, source.IsBackground), source.Shadow);
			for (std::int32_t corner = 0; corner < TerrainMaterial::CornerCount; corner++) {
				// From the edge to the inside, as the strip it's at the end of
				std::int32_t side = (corner >= TerrainMaterial::BottomLeft ? TerrainMaterial::Bottom : TerrainMaterial::Top);
				material.Hash = Mix(material.Hash, source.Corners[corner]);
				TileRef upper = (side == TerrainMaterial::Top ? source.UpperCorners[corner] : TileRef{});
				material.Hash = Mix(material.Hash, upper);
				TileRef lower = (side == TerrainMaterial::Top ? source.LowerCorners[corner] : TileRef{});
				material.Hash = Mix(material.Hash, lower);
				if (!material.Strips[side].IsEmpty() && !source.Corners[corner].IsEmpty()) {
					// With the tiles outside of the ground before it, as in the strip
					SmallVector<TileRef, 2> tile;
					std::int32_t outerRows = material.Strips[side].GetOuterRows() / Size;
					// Nothing hangs from a corner that's cut off below
					const TerrainImage* cut = (side == TerrainMaterial::Bottom && outerRows > 0 ? _tiles.Get(source.Corners[corner]) : nullptr);
					bool isCutOff = (cut != nullptr && std::count(std::end(cut->Solid) - Size, std::end(cut->Solid), 0) >= Size / 2);
					for (std::int32_t row = 0; row < outerRows; row++) {
						TileRef outer = (row + 1 == outerRows && !upper.IsEmpty() ? upper : source.Strips[side].Tiles[std::size_t(row) * std::size_t(source.Strips[side].Length)]);
						tile.push_back(isCutOff ? TileRef{} : outer);
					}
					tile.push_back(source.Corners[corner]);
					if (!lower.IsEmpty()) {
						tile.push_back(lower);
					}
					MakeTexture(_tiles, tile, 1, std::int32_t(tile.size()), side, material.Corners[corner]);
					bool isRight = (corner == TerrainMaterial::TopRight || corner == TerrainMaterial::BottomRight);
					std::int32_t shift = 0;
					if (side == TerrainMaterial::Top) {
						// If it's solid from where the tiles of its wall are, all of it goes over them as in the levels
						constexpr std::int32_t MostDifference = 2;
						const Texture& wall = material.Strips[isRight ? TerrainMaterial::Right : TerrainMaterial::Left];
						const TerrainImage* image = _tiles.Get(source.Corners[corner]);
						std::int32_t outside = Size;
						for (std::int32_t i = material.Strips[side].Offset % Size * Size; image != nullptr && i < TerrainImage::PixelCount; i++) {
							outside = (image->Solid[i] != 0 ? std::min(outside, isRight ? Size - 1 - i % Size : i % Size) : outside);
						}
						shift = (wall.Offset > 0 && std::abs(outside - wall.Offset) <= MostDifference ? wall.Offset : 0);
						material.OuterCorners[corner] = (shift > 0 ? material.Corners[corner] : Texture());
						material.CornerShifts[corner] = shift;
					}
					material.CornerInsets[corner] = AlignCorner(material.Corners[corner], material.Strips[side], isRight, shift);
					FindCracks(material.Corners[corner]);
				}
			}
			for (const TerrainGroundTile& ground : source.Ground) {
				material.Ground.emplace(ToTileKey(ground.Tile), ground.Sides);
				material.Hash = Mix(Mix(material.Hash, ground.Tile), ground.Sides);
			}
			for (const TerrainDecoration& decoration : source.Decorations) {
				material.Hash = MixTiles(Mix(Mix(Mix(Mix(material.Hash, decoration.Width), decoration.Height), decoration.IsHanging), decoration.Chance), decoration.Tiles);
				SmallVector<Decoration, 0>& list = material.Decorations[decoration.IsHanging ? 1 : 0];
				if (!MakeDecoration(_tiles, decoration, list.emplace_back())) {
					list.pop_back();
				}
			}
			// The strips can have indices also if the inside has colors
			{
				std::int32_t counts[256] = {}, total = 0;
				auto addColors = [&counts, &total](const Texture& texture) {
					for (std::size_t i = 0; i < texture.Pixels.size() && !texture.TrueColor; i++) {
						counts[texture.Pixels[i] & 0xFF]++;
						total += (texture.Pixels[i] != 0 ? 1 : 0);
					}
				};
				addColors(material.Fill);
				addColors(material.Inside);
				for (const Texture& texture : material.Strips) {
					addColors(texture);
				}
				for (const Texture& texture : material.Corners) {
					addColors(texture);
				}
				// Without those of a single thing in one of the tiles, as a gem, they would be seen in the ground
				for (std::int32_t i = 1; i < 256; i++) {
					if (counts[i] > total / RareColor) {
						material.Palette.push_back(std::uint8_t(i));
					}
				}
			}
			SmallVector<std::uint32_t, 0> original = material.Fill.Pixels;
			if (material.InsideMap.empty()) {
				// Those that are beside others at random are made to fit
				SmoothJoints(material, material.Fill, true);
			}
			for (std::int32_t tile = 0; tile < std::int32_t(source.Fill.size()) && !original.empty(); tile++) {
				bool isChanged = false;
				for (std::int32_t row = 0; row < Size && !isChanged; row++) {
					std::size_t first = std::size_t(tile / source.FillWidth * Size + row) * std::size_t(material.Fill.Width) + std::size_t(tile % source.FillWidth * Size);
					isChanged = !std::equal(&original[first], &original[first] + Size, &material.Fill.Pixels[first]);
				}
				material.IsFillChanged.push_back(isChanged);
			}
			FindCracks(material.Fill);
			if (!material.Inside.IsEmpty()) {
				FindCracks(material.Inside);
			}
			for (Texture& strip : material.Strips) {
				MeasureStrip(material, strip);
				FindThings(material, strip);
				SmoothJoints(material, strip, false);
				FindCracks(strip);
				FindPlainPiece(strip);
			}
			for (Texture& strip : material.Strips) {
				MeasureHeights(strip);
			}
			for (std::int32_t corner : { TerrainMaterial::TopLeft, TerrainMaterial::TopRight }) {
				material.Corners[corner].Offset = material.Strips[TerrainMaterial::Top].Offset;
				MeasureHeights(material.Corners[corner]);
			}
			AddCaps(material.Strips[TerrainMaterial::Top], material.Corners[TerrainMaterial::TopLeft], material.Corners[TerrainMaterial::TopRight]);
			AddCaps(material.Strips[TerrainMaterial::Bottom], material.Corners[TerrainMaterial::BottomLeft], material.Corners[TerrainMaterial::BottomRight]);
			for (std::int32_t i = 0; i < 2; i++) {
				const Texture& texture = (i == 0 ? material.Fill : material.Strips[TerrainMaterial::Top]);
				float (&color)[3] = material.Colors[i];
				std::fill(std::begin(color), std::end(color), 0.0f);
				std::int32_t count = 0;
				for (std::size_t j = 0; j < texture.Pixels.size() && j < std::size_t(texture.Width) * std::size_t(Size); j++) {
					if (std::uint32_t pixel = texture.Pixels[j]) {
						AddColor(color, texture.TrueColor ? pixel : _tiles.GetPalette()[pixel & 0xFF]);
						count++;
					}
				}
				for (float& channel : color) {
					channel /= float(std::max<std::int32_t>(count, 1));
				}
			}
			FindParts(material);
			_maxOffset = std::max(_maxOffset, material.MaxOffset);
		}
		prepared.clear();
		prepared.append(_materials.begin(), _materials.end());
	}

	void TerrainRaster::FindParts(Material& material)
	{
		// Pixels from the edge that are compared, and the most their average colors can differ
		constexpr std::int32_t Compared = 10, LeastSeen = Compared * Size / 3;
		static constexpr float MostDifferent = 45.0f, MostDifferentInside = 32.0f;
		// How much more often a color has to be on the edges than in the inside to tell them apart, and how many pixels of a tile
		// have to be of such colors if something of an edge is in it
		constexpr std::int32_t MuchMore = 4, LeastOfEdge = TerrainImage::PixelCount / 16;
		// Pixels of colors the material has nowhere from which on it's something else in the ground, as a door
		constexpr std::int32_t LeastForeign = TerrainImage::PixelCount / 12;
		// Pixels that can be missing in a tile of the inside
		static constexpr std::int32_t MostMissing = 2 * Size;
		const TerrainMaterial& source = material.Source;
		if (material.Ground.empty() || source.IsBackground) {
			return;
		}
		auto add = [&](const TileRef& tile, std::uint8_t sides, bool isEdge, std::int32_t side, std::int32_t row, std::int32_t column) {
			const TerrainImage* image = (tile.IsEmpty() ? nullptr : _tiles.Get(tile));
			// A tile of the inside has nothing beside it
			if (image == nullptr || (!isEdge && std::find(std::begin(image->Solid), std::end(image->Solid), std::uint8_t(0)) != std::end(image->Solid))) {
				return;
			}
			GroundPart part;
			part.Sides = sides;
			part.IsEdge = isEdge;
			part.Side = std::int8_t(side);
			part.Row = std::int8_t(row);
			part.Column = std::int8_t(column);
			part.IsInnerCorner = (isEdge && sides == 0 && side < 0);
			material.Parts.try_emplace(ToTileKey(tile), part);
		};
		auto getSides = [&material](const TileRef& tile) {
			auto it = material.Ground.find(ToTileKey(tile));
			return (it != material.Ground.end() ? it->second : std::uint8_t(0));
		};
		for (const TileRef& tile : source.Fill) {
			add(tile, 0, false, -1, -1, -1);
		}
		for (const TerrainVariation& variation : source.Variations) {
			for (const TileRef& tile : variation.Tiles) {
				add(tile, 0, false, -1, -1, -1);
			}
		}
		for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
			const TerrainStrip& strip = source.Strips[side];
			for (std::int32_t i = 0; i < strip.Length * strip.Rows && !strip.IsEmpty(); i++) {
				std::int32_t row = i / strip.Length;
				const TileRef& tile = strip.Tiles[std::size_t(i)];
				add(tile, std::uint8_t(getSides(tile) | (row == strip.Offset / Size ? 1 << side : 0)), true, side, row, i % strip.Length);
			}
		}
		std::int32_t surfaceRow = source.Strips[TerrainMaterial::Top].Offset / Size;
		for (std::int32_t corner = 0; corner < TerrainMaterial::CornerCount; corner++) {
			bool isTop = (corner <= TerrainMaterial::TopRight), isLeft = (corner == TerrainMaterial::TopLeft || corner == TerrainMaterial::BottomLeft);
			std::int32_t side = (isTop ? TerrainMaterial::Top : TerrainMaterial::Bottom), row = source.Strips[side].Offset / Size;
			std::uint8_t sides = std::uint8_t((1 << side) | (1 << (isLeft ? TerrainMaterial::Left : TerrainMaterial::Right)));
			add(source.Corners[corner], std::uint8_t(getSides(source.Corners[corner]) | sides), true, side, row, -1);
			add(source.InnerCorners[corner], getSides(source.InnerCorners[corner]), true, -1, -1, -1);
			if (isTop) {
				add(source.UpperCorners[corner], 0, true, side, surfaceRow - 1, -1);
				add(source.LowerCorners[corner], getSides(source.LowerCorners[corner]), true, side, surfaceRow + 1, -1);
				add(source.UpperInnerCorners[corner], getSides(source.UpperInnerCorners[corner]), true, -1, -1, -1);
			}
		}

		SmallVector<bool, 0> isOwn, isUsed;
		isOwn.resize(4096, false);
		isUsed.resize(4096, false);
		auto getBin = [this](std::uint32_t pixel, bool isTrueColor) {
			pixel = (isTrueColor ? pixel : _tiles.GetPalette()[pixel & 0xFF]);
			return std::size_t(((pixel >> 4) & 0xF) | ((pixel >> 8) & 0xF0) | ((pixel >> 12) & 0xF00));
		};
		// The others by how they look, the average color of what is seen from a side of them, without what isn't of the material
		auto addColors = [&](const TerrainImage& image, std::int32_t side, float (&color)[3], std::int32_t& count) {
			for (std::int32_t along = 0; along < Size; along++) {
				Vector2i inward = GetInward(side);
				std::int32_t x = (inward.X == 0 ? along : (inward.X > 0 ? 0 : Size - 1)), y = (inward.Y == 0 ? along : (inward.Y > 0 ? 0 : Size - 1));
				for (std::int32_t i = 0, seen = 0; i < Size && seen < Compared; i++, x += inward.X, y += inward.Y) {
					std::uint32_t pixel = image.Pixels[y * Size + x];
					if (pixel != 0 && isOwn[getBin(pixel, image.TrueColor)]) {
						AddColor(color, image.TrueColor ? pixel : _tiles.GetPalette()[pixel & 0xFF]);
						count++;
						seen++;
					}
				}
			}
		};
		auto getAverage = [&](const SmallVectorImpl<TileRef>& tiles, std::size_t first, std::size_t end, std::int32_t side, float (&color)[3]) {
			std::int32_t count = 0;
			for (std::size_t i = first; i < end && i < tiles.size(); i++) {
				if (const TerrainImage* image = _tiles.Get(tiles[i])) {
					addColors(*image, side, color, count);
				}
			}
			for (float& channel : color) {
				channel /= float(std::max<std::int32_t>(count, 1));
			}
			return (count > 0);
		};
		float edges[TerrainMaterial::SideCount][3] = {};
		bool hasEdge[TerrainMaterial::SideCount] = {};
		// How often each color is in the inside and on the edges, nearly the same ones are one
		SmallVector<std::int32_t, 0> counts[2];
		std::int64_t totals[2] = {};
		auto countColors = [&](std::int32_t which, const Texture& texture, std::int32_t rows) {
			for (std::size_t i = 0; i < texture.Pixels.size(); i++) {
				if (texture.Pixels[i] != 0) {
					std::size_t bin = getBin(texture.Pixels[i], texture.TrueColor);
					isUsed[bin] = true;
					if (i < std::size_t(rows) * std::size_t(texture.Width)) {
						counts[which][bin]++;
						totals[which]++;
					}
				}
			}
		};
		for (SmallVector<std::int32_t, 0>& list : counts) {
			list.resize(4096, 0);
		}
		countColors(0, material.Inside.IsEmpty() ? material.Fill : material.Inside, INT16_MAX);
		for (const Texture& corner : material.Corners) {
			countColors(1, corner, 0);
		}
		for (const Texture& strip : material.Strips) {
			countColors(1, strip, 0);
		}
		for (std::int32_t bin = 0; bin < 4096; bin++) {
			// Those right beside one are as good
			for (std::int32_t j = 0; j < 27 && isUsed[std::size_t(bin)]; j++) {
				std::int32_t r = (bin & 0xF) + j % 3 - 1, g = ((bin >> 4) & 0xF) + j / 3 % 3 - 1, b = (bin >> 8) + j / 9 - 1;
				if (r >= 0 && g >= 0 && b >= 0 && r < 16 && g < 16 && b < 16) {
					isOwn[std::size_t(r | (g << 4) | (b << 8))] = true;
				}
			}
		}
		for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
			const TerrainStrip& strip = source.Strips[side];
			std::size_t length = std::size_t(std::max<std::int32_t>(strip.Length, 0)), row = std::size_t(strip.Offset / Size);
			hasEdge[side] = (!strip.IsEmpty() && getAverage(strip.Tiles, row * length, (row + 1) * length, side, edges[side]));
			// Only if it's known how deep something else is on it
			countColors(1, material.Strips[side], material.Strips[side].Least > MinCut ? material.Strips[side].Offset + material.Strips[side].Least : 0);
		}
		auto isForeign = [&](const TerrainImage& image) {
			return (std::count_if(std::begin(image.Pixels), std::end(image.Pixels), [&](std::uint32_t pixel) { return (pixel != 0 && !isOwn[getBin(pixel, image.TrueColor)]); }) >= LeastForeign);
		};
		// The average colors of the tiles of the inside, another kind of ground the levels have beside this one isn't as good
		struct Look
		{
			float Color[3];
			std::int32_t SeenCount;
		};
		auto getLook = [this](const TerrainImage& image) {
			Look look;
			look.SeenCount = GetAverageColor(image, look.Color);
			return look;
		};
		SmallVector<Look, 0> insides;
		auto addInside = [&](const SmallVectorImpl<TileRef>& tiles) {
			for (const TileRef& tile : tiles) {
				if (const TerrainImage* image = _tiles.Get(tile)) {
					insides.push_back(getLook(*image));
				}
			}
		};
		addInside(source.Fill);
		for (const TerrainVariation& variation : source.Variations) {
			addInside(variation.Tiles);
		}
		auto isOfInside = [&](const TerrainImage& image) {
			Look look = getLook(image);
			// Something with a hole in it is rather a window
			return std::any_of(insides.begin(), insides.end(), [&look](const Look& other) {
				return (std::abs(look.SeenCount - other.SeenCount) <= MostMissing && GetColorDistance(look.Color, other.Color) <= MostDifferentInside);
			});
		};
		auto isOfEdge = [&](const TerrainImage& image) {
			std::int32_t count = 0;
			for (std::uint32_t pixel : image.Pixels) {
				if (pixel != 0) {
					std::size_t bin = getBin(pixel, image.TrueColor);
					count += (std::int64_t(counts[1][bin]) * totals[0] > std::int64_t(counts[0][bin]) * totals[1] * MuchMore ? 1 : 0);
				}
			}
			return (count >= LeastOfEdge);
		};
		for (const TerrainGroundTile& ground : source.Ground) {
			const TerrainImage* image = (material.Parts.find(ToTileKey(ground.Tile)) == material.Parts.end() ? _tiles.Get(ground.Tile) : nullptr);
			if (image == nullptr || std::find(std::begin(image->Solid), std::end(image->Solid), std::uint8_t(1)) == std::end(image->Solid)) {
				continue;
			}
			if (ground.Sides == 0) {
				// What is on an edge can go on in it, as the lower part of the grass on a slope
				bool isEdge = isOfEdge(*image);
				if (isEdge ? !isForeign(*image) : isOfInside(*image)) {
					add(ground.Tile, 0, isEdge, -1, -1, -1);
					auto known = material.Parts.find(ToTileKey(ground.Tile));
					if (known != material.Parts.end()) {
						known->second.IsInnerCorner = false;
					}
				}
				continue;
			}
			bool isSame = true;
			for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
				if ((ground.Sides & (1 << side)) != 0 && hasEdge[side]) {
					float color[3] = {};
					std::int32_t count = 0;
					addColors(*image, side, color, count);
					for (float& channel : color) {
						channel /= float(std::max<std::int32_t>(count, 1));
					}
					isSame &= (count >= LeastSeen && GetColorDistance(color, edges[side]) <= MostDifferent);
				}
			}
			if (isSame) {
				add(ground.Tile, ground.Sides, true, -1, -1, -1);
			}
		}
	}

	std::int32_t TerrainRaster::GetAverageColor(const TerrainImage& image, float (&color)[3]) const
	{
		std::fill(std::begin(color), std::end(color), 0.0f);
		std::int32_t count = 0;
		for (std::uint32_t pixel : image.Pixels) {
			if (pixel != 0) {
				AddColor(color, image.TrueColor ? pixel : _tiles.GetPalette()[pixel & 0xFF]);
				count++;
			}
		}
		for (float& channel : color) {
			channel /= float(std::max<std::int32_t>(count, 1));
		}
		return count;
	}

	bool TerrainRaster::FindPart(const Material& material, TileRef tile, GroundPart& part) const
	{
		constexpr std::uint8_t FlipX = Formats::TileRecord::FlipX, FlipY = Formats::TileRecord::FlipY;
		if (material.Parts.empty() || tile.IsEmpty() || (tile.Flags & Formats::TileRecord::ModifierMask) != 0) {
			return false;
		}
		if (tile.IsAnimated()) {
			const SmallVectorImpl<DocumentAnimation>& animations = _tiles.GetDocument().Animations;
			if (tile.Index >= animations.size() || animations[tile.Index].Frames.empty()) {
				return false;
			}
			std::uint8_t flips = std::uint8_t(tile.Flags & (FlipX | FlipY));
			tile = animations[tile.Index].Frames[0];
			tile.Flags ^= flips;
		}
		for (std::uint8_t flips : { std::uint8_t(0), FlipX, FlipY, std::uint8_t(FlipX | FlipY) }) {
			TileRef other = tile;
			other.Flags ^= flips;
			auto it = material.Parts.find(ToTileKey(other));
			if (it == material.Parts.end()) {
				continue;
			}
			part = it->second;
			if (part.IsEdge && (flips & FlipY) != 0) {
				// A ceiling upside down isn't the surface
				return false;
			}
			if (part.IsEdge && flips != 0) {
				part.Column = -1;
				part.Sides = SwapSides(part.Sides, TerrainMaterial::Left, TerrainMaterial::Right);
				if (part.Side == TerrainMaterial::Left || part.Side == TerrainMaterial::Right) {
					part.Side = std::int8_t(TerrainMaterial::Left + TerrainMaterial::Right - part.Side);
				}
			}
			return true;
		}
		return false;
	}

	bool TerrainRaster::MakeGroundTile(const Material& material, const GroundPart& part, Vector2i cell, GroundTile& tile)
	{
		// The least lines an edge has to be nearly where it usually is, it's on a slope otherwise
		constexpr std::int32_t LeastUsual = Size / 2;
		// How uneven an edge can be, with the tiles of the material that's known to be one
		constexpr std::int32_t MostUneven = Size / 3;
		const TerrainImage& image = *GetPreviousTile(cell).Image;
		tile = {};
		tile.Cell = cell;
		tile.Sides = part.Sides;
		std::uint32_t any = 0;
		for (std::int32_t y = 0; y < Size; y++) {
			tile.Rows[y] = 0;
			for (std::int32_t x = 0; x < Size; x++) {
				tile.Rows[y] |= (image.Solid[y * Size + x] != 0 ? 1u << x : 0);
			}
			any |= tile.Rows[y];
		}
		for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
			tile.Edges[side] = -1;
			tile.Uneven[side] = std::int8_t(part.Side == side ? MostUneven : MaxUneven);
			if ((part.Sides & (1 << side)) == 0 || material.Strips[side].IsEmpty()) {
				continue;
			}
			std::int32_t usual = material.Strips[side].Offset % Size, count = 0;
			for (std::int32_t along = 0; along < Size; along++) {
				Vector2i inward = GetInward(side), position = (inward.X == 0 ? Vector2i(along, inward.Y > 0 ? 0 : Size - 1) : Vector2i(inward.X > 0 ? 0 : Size - 1, along));
				std::int32_t depth = 0;
				while (depth < Size && image.Solid[position.Y * Size + position.X] == 0) {
					position += inward;
					depth++;
				}
				count += (depth < Size && std::abs(depth - usual) <= tile.Uneven[side] ? 1 : 0);
			}
			tile.Edges[side] = std::int8_t(count >= LeastUsual ? usual : -1);
		}
		return (any != 0);
	}

	bool TerrainRaster::TraceGround(std::int32_t materialIndex, SmallVectorImpl<Vector2i>& cells, SmallVectorImpl<SmallVector<GroundPoint, 0>>& outlines)
	{
		// Pixels that can be missing in a tile of the inside or in its collision, and how much its average color can differ
		constexpr std::int32_t MostMissing = 2 * Size;
		static constexpr float MostDifferentInside = 12.0f;
		outlines.clear();
		if (_layer == nullptr) {
			cells.clear();
			return false;
		}
		Material none;
		const Material& material = (materialIndex >= 0 ? GetMaterial(materialIndex) : none);
		bool isAnyKnown = std::any_of(cells.begin(), cells.end(), [&](Vector2i cell) {
			GroundPart part;
			return (_layer->Contains(cell.X, cell.Y) && GetPreviousTile(cell).Image != nullptr && FindPart(material, GetPreviousTile(cell).Tile, part));
		});
		// Not all tiles that are as good as those of the inside are known as its ground
		auto isOfInside = [&](const TerrainImage& image) {
			if (std::count(std::begin(image.Solid), std::end(image.Solid), std::uint8_t(0)) > MostMissing) {
				return false;
			}
			float color[3], other[3];
			std::int32_t seen = GetAverageColor(image, color);
			auto isLike = [&](const TileRef& tile) {
				const TerrainImage* inside = _tiles.Get(tile);
				if (inside == nullptr) {
					return false;
				}
				return (std::abs(GetAverageColor(*inside, other) - seen) <= MostMissing && GetColorDistance(color, other) <= MostDifferentInside);
			};
			return (std::any_of(material.Source.Fill.begin(), material.Source.Fill.end(), isLike) ||
				std::any_of(material.Source.Variations.begin(), material.Source.Variations.end(), [&](const TerrainVariation& variation) { return std::any_of(variation.Tiles.begin(), variation.Tiles.end(), isLike); }));
		};
		std::unordered_map<std::uint32_t, bool> isInsideByTile;
		SmallVector<GroundTile, 0> tiles;
		std::size_t kept = 0;
		for (std::size_t i = 0; i < cells.size(); i++) {
			Vector2i cell = cells[i];
			GroundPart part;
			if (!_layer->Contains(cell.X, cell.Y) || GetPreviousTile(cell).Image == nullptr) {
				continue;
			}
			bool isKnown = FindPart(material, GetPreviousTile(cell).Tile, part);
			if (isAnyKnown && !isKnown) {
				auto [it, isNew] = isInsideByTile.try_emplace(ToTileKey(GetPreviousTile(cell).Tile), false);
				if (isNew) {
					it->second = isOfInside(*GetPreviousTile(cell).Image);
				}
				if (!it->second) {
					continue;
				}
			}
			GroundTile tile;
			if (MakeGroundTile(material, part, cell, tile)) {
				if (isAnyKnown && !isKnown) {
					std::fill(std::begin(tile.Rows), std::end(tile.Rows), ~0u);
				}
				tiles.push_back(tile);
			} else if (!part.IsEdge) {
				continue;
			}
			// Also what only sticks out of the ground into the next tile, as grass
			cells[kept++] = cell;
		}
		cells.resize(kept);
		GroundOutline::Trace(ArrayView<const GroundTile>(tiles.data(), tiles.size()), outlines);
		return isAnyKnown;
	}

	void TerrainRaster::JoinWithShapes(std::int32_t materialIndex, SmallVectorImpl<GroundTile>& tiles)
	{
		// Pixels of the shapes at their edges that are left to them, so nothing of the ground can be seen from outside
		constexpr std::int32_t Kept = 3;
		// Pixels around a tile that are looked at with it
		constexpr std::int32_t Around = Size / 2;
		std::unordered_map<std::uint64_t, std::size_t> indices;
		for (std::size_t i = 0; i < tiles.size(); i++) {
			indices.emplace(ToCellKey(tiles[i].Cell), i);
		}
		// Where the shapes are, `false` if none is there
		auto findShapes = [&](GroundTile& tile) {
			std::uint32_t any = 0;
			const Span& span = GetShapes(0, tile.Cell.X);
			std::int32_t top = tile.Cell.Y * Size;
			for (std::int32_t x = 0; x < Size; x++) {
				for (const Run& run : span.Lines[x + 1].Shapes) {
					const Shape& shape = _shapes[std::size_t(run.Owner)];
					for (std::int32_t y = std::max<std::int32_t>(run.From - top, 0); y < std::min<std::int32_t>(run.To - top, Size) && !shape.IsGround && shape.Material == materialIndex; y++) {
						tile.Hidden[y] |= 1u << x;
						any = 1;
					}
				}
			}
			return (any != 0);
		};
		std::size_t count = tiles.size();
		for (std::size_t i = 0; i < count; i++) {
			findShapes(tiles[i]);
		}
		for (std::size_t i = 0; i < count; i++) {
			for (std::int32_t dy = -1; dy <= 1; dy++) {
				for (std::int32_t dx = -1; dx <= 1; dx++) {
					GroundTile beside = {};
					beside.Cell = tiles[i].Cell + Vector2i(dx, dy);
					std::fill(std::begin(beside.Edges), std::end(beside.Edges), std::int8_t(-1));
					if (_layer->Contains(beside.Cell.X, beside.Cell.Y) && indices.find(ToCellKey(beside.Cell)) == indices.end() && findShapes(beside)) {
						indices.emplace(ToCellKey(beside.Cell), tiles.size());
						tiles.push_back(beside);
					}
				}
			}
		}

		SmallVector<GroundTile, 0> sources;
		sources.append(tiles.begin(), tiles.end());
		for (GroundTile& tile : tiles) {
			// The ground and the shapes around it, a row of pixels each
			std::uint64_t ground[2 * Size] = {}, shapes[2 * Size] = {}, any = 0;
			for (std::int32_t dy = -1; dy <= 1; dy++) {
				for (std::int32_t dx = -1; dx <= 1; dx++) {
					auto it = indices.find(ToCellKey(tile.Cell + Vector2i(dx, dy)));
					std::int32_t shift = dx * Size + Around;
					for (std::int32_t y = std::max<std::int32_t>(-Around - dy * Size, 0); y < std::min<std::int32_t>(Size + Around - dy * Size, Size) && it != indices.end(); y++) {
						std::uint64_t solid = sources[it->second].Rows[y], hidden = sources[it->second].Hidden[y];
						ground[y + dy * Size + Around] |= (shift >= 0 ? solid << shift : solid >> -shift);
						shapes[y + dy * Size + Around] |= (shift >= 0 ? hidden << shift : hidden >> -shift);
						any |= hidden;
					}
				}
			}
			if (any == 0) {
				continue;
			}
			// Gaps by rows and by columns, from one to the other
			std::uint64_t gaps[2 * Size] = {}, all[2 * Size];
			for (std::int32_t y = 0; y < 2 * Size; y++) {
				std::uint64_t empty = ~(ground[y] | shapes[y]), isEmpty = empty;
				for (std::int32_t length = 1; length <= MaxGap && isEmpty != 0; length++) {
					std::uint64_t starts = isEmpty & (((ground[y] << 1) & (shapes[y] >> length)) | ((shapes[y] << 1) & (ground[y] >> length)));
					for (std::int32_t i = 0; i < length; i++) {
						gaps[y] |= starts << i;
					}
					isEmpty &= empty >> length;
				}
				isEmpty = (y > 0 ? empty : 0);
				for (std::int32_t length = 1; length <= MaxGap && y + length < 2 * Size && isEmpty != 0; length++) {
					std::uint64_t starts = isEmpty & ((ground[y - 1] & shapes[y + length]) | (shapes[y - 1] & ground[y + length]));
					for (std::int32_t i = 0; i < length; i++) {
						gaps[y + i] |= starts;
					}
					isEmpty &= ~(ground[y + length] | shapes[y + length]);
				}
			}
			for (std::int32_t y = 0; y < 2 * Size; y++) {
				all[y] = ground[y] | shapes[y] | gaps[y];
			}
			ClosedGaps closed = {};
			std::uint32_t anyClosed = 0;
			for (std::int32_t y = 0; y < Size; y++) {
				std::uint64_t inside = ~std::uint64_t(0);
				for (std::int32_t i = -Kept; i <= Kept; i++) {
					inside &= all[y + Around + i];
				}
				for (std::int32_t i = 1; i <= Kept; i++) {
					inside &= (all[y + Around] << i) & (all[y + Around] >> i);
				}
				tile.Rows[y] |= std::uint32_t((gaps[y + Around] | (inside & shapes[y + Around])) >> Around);
				closed.Rows[y] = std::uint32_t(gaps[y + Around] >> Around);
				anyClosed |= closed.Rows[y];
			}
			if (anyClosed != 0) {
				_closedGaps.emplace(ToCellKey(tile.Cell), closed);
			}
		}
	}

	void TerrainRaster::AddGround()
	{
		// Cells around those drawn again the outline is found in, what is on an edge runs out in less than that
		constexpr std::int32_t Around = 3;
		if (_groundShapes.empty() || !PrepareSpans()) {
			return;
		}
		// The material of the shape in a cell or right beside it, and how: a bit for each side it's beside, and these
		enum : std::uint8_t { InCell = 1 << TerrainMaterial::SideCount, Diagonal = InCell << 1 };
		SmallVector<std::int16_t, 0> touched;
		SmallVector<std::uint8_t, 0> touches;
		touched.resize(_previousOfArea.size(), -1);
		touches.resize(touched.size(), 0);
		for (std::int32_t cx = _area.X; cx < _area.X + _area.W; cx++) {
			if (_segmentsOf[0].find(cx) == _segmentsOf[0].end()) {
				continue;
			}
			const Span& span = GetShapes(0, cx);
			for (std::int32_t line = 0; line < Size + 2; line++) {
				for (const Run& run : span.Lines[line].Shapes) {
					if (run.From >= run.To || _shapes[std::size_t(run.Owner)].IsBackground) {
						continue;
					}
					std::int32_t first = std::max(FloorDivide(run.From - 1, Size), _area.Y), last = std::min(FloorDivide(run.To, Size), _area.Y + _area.H - 1);
					for (std::int32_t cy = first; cy <= last; cy++) {
						std::size_t i = GetAreaIndex(Vector2i(cx, cy));
						touched[i] = (touched[i] < 0 ? std::int16_t(_shapes[std::size_t(run.Owner)].Material) : touched[i]);
						if (touched[i] != _shapes[std::size_t(run.Owner)].Material) {
							continue;
						}
						std::int32_t top = cy * Size;
						bool isBeside = (run.From < top + Size && run.To > top);
						if (line == 0 || line == Size + 1) {
							touches[i] |= (isBeside ? 1 << (line == 0 ? TerrainMaterial::Left : TerrainMaterial::Right) : Diagonal);
						} else {
							touches[i] |= (isBeside ? InCell : 0) | (run.From < top && run.To >= top ? 1 << TerrainMaterial::Top : 0) | (run.From <= top + Size && run.To > top + Size ? 1 << TerrainMaterial::Bottom : 0);
						}
					}
				}
			}
		}

		// Tiles with something of an edge that a shape touches, with all that belongs to that edge
		SmallVector<Vector2i, 0> drawn;
		auto getPart = [&](Vector2i cell, std::int32_t material, GroundPart& part) {
			if (!_layer->Contains(cell.X, cell.Y) || GetPreviousTile(cell).Image == nullptr || !FindPart(GetMaterial(material), GetPreviousTile(cell).Tile, part)) {
				return false;
			}
			if (part.Side >= 0 && part.Row > GetMaterial(material).Source.Strips[part.Side].Offset / Size) {
				// The surface is in it if the levels have only the lower part of it
				Vector2i above = cell - GetInward(part.Side);
				part.Sides |= (_layer->Contains(above.X, above.Y) && GetPreviousTile(above).Tile.IsEmpty() ? 1 << part.Side : 0);
			}
			return true;
		};
		auto draw = [&](Vector2i cell, std::int32_t material) {
			PreviousTile& previous = GetPreviousTile(cell);
			previous.Ground = (previous.Ground < 0 ? material : previous.Ground);
			if (previous.Ground == material && !previous.IsGroundDrawn) {
				previous.IsGroundDrawn = true;
				drawn.push_back(cell);
			}
		};
		GroundPart part, other;
		// What goes on into a tile from an edge in another one can be drawn only with that one, or once a shape is over the edge
		auto isSurfaceKnown = [&](Vector2i cell, std::int32_t material, const GroundPart& part) {
			if (part.Sides != 0 || part.IsInnerCorner) {
				return true;
			}
			std::int32_t side = std::max<std::int32_t>(part.Side, TerrainMaterial::Top), steps = (part.Side >= 0 ? part.Row - GetMaterial(material).Source.Strips[side].Offset / Size : 1);
			Vector2i surface = cell - GetInward(side) * steps;
			GroundPart above;
			if (steps <= 0 || !_layer->Contains(surface.X, surface.Y) || GetPreviousTile(surface).Image == nullptr || getPart(surface, material, above)) {
				return true;
			}
			std::int32_t count = 0;
			if (side == TerrainMaterial::Top) {
				const TerrainImage& image = *GetPreviousTile(surface).Image;
				const Span& span = GetShapes(0, surface.X);
				for (std::int32_t x = 0; x < Size; x++) {
					std::int32_t y = 0;
					while (y < Size && image.Solid[y * Size + x] == 0) {
						y++;
					}
					count += (FindShape(span.Lines[x + 1], surface.Y * Size + y) >= 0 ? 1 : 0);
				}
			}
			return (count >= Size / 2);
		};
		for (std::int32_t y = _area.Y; y < _area.Y + _area.H; y++) {
			for (std::int32_t x = _area.X; x < _area.X + _area.W; x++) {
				Vector2i cell(x, y);
				std::int32_t material = touched[GetAreaIndex(cell)];
				if (material < 0 || !getPart(cell, material, part) || !part.IsEdge || !isSurfaceKnown(cell, material, part)) {
					continue;
				}
				// A tile that only goes on beside the shape as it does now stays as it is
				std::uint8_t touch = touches[GetAreaIndex(cell)];
				if ((touch & (InCell | part.Sides)) == 0 && !part.IsInnerCorner) {
					continue;
				}
				draw(cell, material);
				for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
					const TerrainStrip& strip = GetMaterial(material).Source.Strips[side];
					if (strip.IsEmpty() || (part.Side != side && (part.Sides & (1 << side)) == 0)) {
						continue;
					}
					// On a slope a surface can go on in the next tile
					std::int32_t row = (part.Side == side ? part.Row : strip.Offset / Size);
					for (std::int32_t i = 0; i < std::max(strip.Rows, side == TerrainMaterial::Top ? row + 2 : 0); i++) {
						Vector2i beside = cell + GetInward(side) * (i - row);
						if (i != row && getPart(beside, material, other) && other.IsEdge && isSurfaceKnown(beside, material, other)) {
							draw(beside, material);
						}
					}
				}
			}
		}
		if (drawn.empty()) {
			return;
		}
		// What is on the edges can go a little over the tiles beside them, those of the inside stay the same otherwise
		std::size_t edgeCount = drawn.size();
		for (std::size_t i = 0; i < edgeCount; i++) {
			Vector2i cell = drawn[i];
			std::int32_t material = GetPreviousTile(cell).Ground;
			for (std::int32_t dy = -1; dy <= 1; dy++) {
				for (std::int32_t dx = -1; dx <= 1; dx++) {
					Vector2i beside = cell + Vector2i(dx, dy);
					if (_layer->Contains(beside.X, beside.Y) && (GetPreviousTile(beside).Tile.IsEmpty() || (getPart(beside, material, other) && !other.IsEdge))) {
						draw(beside, material);
					}
				}
			}
		}

		// The outline of each material
		for (std::int32_t shape = 0; shape < std::int32_t(_shapes.size()); shape++) {
			if (!_shapes[std::size_t(shape)].IsGround) {
				continue;
			}
			std::int32_t index = _shapes[std::size_t(shape)].Material;
			const Material& material = GetMaterial(index);
			SmallVector<Vector2i, 0> cells;
			for (std::size_t i = 0; i < edgeCount; i++) {
				if (GetPreviousTile(drawn[i]).Ground != index) {
					continue;
				}
				for (std::int32_t dy = -Around; dy <= Around; dy++) {
					for (std::int32_t dx = -Around; dx <= Around; dx++) {
						cells.push_back(drawn[i] + Vector2i(dx, dy));
					}
				}
			}
			std::sort(cells.begin(), cells.end(), [](Vector2i a, Vector2i b) { return (a.Y != b.Y ? a.Y < b.Y : a.X < b.X); });
			cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
			SmallVector<GroundTile, 0> tiles;
			SmallVector<GroundPart, 0> parts;
			for (Vector2i cell : cells) {
				GroundTile tile;
				if (getPart(cell, index, part) && (GetPreviousTile(cell).Ground < 0 || GetPreviousTile(cell).Ground == index) && MakeGroundTile(material, part, cell, tile)) {
					GetPreviousTile(cell).Ground = index;
					tiles.push_back(tile);
					parts.push_back(part);
				}
			}
			JoinWithShapes(index, tiles);
			parts.resize(tiles.size());
			SmallVector<SmallVector<GroundPoint, 0>, 0> outlines;
			GroundOutline::Trace(ArrayView<const GroundTile>(tiles.data(), tiles.size()), outlines);
			SmallVector<OutlinePoint, 0> points;
			for (const SmallVector<GroundPoint, 0>& outline : outlines) {
				points.clear();
				for (const GroundPoint& point : outline) {
					points.push_back(OutlinePoint{ point.Pos, point.HasGraphics ? TerrainEdgeStyle::Auto : TerrainEdgeStyle::None, -1.0f });
				}
				std::size_t first = _segments.size();
				AddPolygon(shape, ArrayView<const OutlinePoint>(points.data(), points.size()), Vector2f(0.0f, 0.0f));
				// Along straight edges the strip has the tiles that are there, so it goes on from those beside them
				for (std::size_t i = 0; i < outline.size() && first + i < _segments.size(); i++) {
					Segment& segment = _segments[first + i];
					const GroundPart& known = parts[std::size_t(outline[i].Tile)];
					Vector2i cell = tiles[std::size_t(outline[i].Tile)].Cell;
					std::int32_t side = (segment.IsFlat ? (segment.To.X > segment.From.X ? TerrainMaterial::Top : TerrainMaterial::Bottom) :
						(segment.To.Y > segment.From.Y ? TerrainMaterial::Right : TerrainMaterial::Left));
					if (known.Column < 0 || known.Side != side || !outline[i].HasGraphics || !segment.IsStraight()) {
						continue;
					}
					const Texture& strip = material.Strips[side];
					float start = float((segment.IsFlat ? cell.X : cell.Y) * Size), from = (segment.IsFlat ? segment.From.X : segment.From.Y), to = (segment.IsFlat ? segment.To.X : segment.To.Y);
					if (std::min(from, to) < start || std::max(from, to) > start + float(Size)) {
						continue;
					}
					std::int32_t line = known.Column * Size;
					if (!strip.Order.empty()) {
						auto group = std::find(strip.Order.begin(), strip.Order.end(), std::uint8_t(line / strip.GroupWidth));
						if (group == strip.Order.end()) {
							continue;
						}
						line = std::int32_t(group - strip.Order.begin()) * strip.GroupWidth + line % strip.GroupWidth;
					}
					segment.Along = float(line) + from - start;
					segment.AlongScale = 1.0f;
				}
			}
		}
	}

	void TerrainRaster::MakeInside(TerrainTiles& tiles, Material& material)
	{
		const TerrainMaterial& source = material.Source;
		if (material.Fill.IsEmpty() || source.Variations.empty()) {
			return;
		}
		// The largest ones first, there's still room for them
		SmallVector<const TerrainVariation*, 0> variations;
		for (const TerrainVariation& variation : source.Variations) {
			bool isKnown = (variation.Chance > 0 && std::all_of(variation.Tiles.begin(), variation.Tiles.end(), [&tiles](const TileRef& tile) { return (tiles.Get(tile) != nullptr); }));
			if (isKnown) {
				variations.push_back(&variation);
			}
		}
		if (variations.empty()) {
			return;
		}
		std::stable_sort(variations.begin(), variations.end(), [](const TerrainVariation* a, const TerrainVariation* b) { return (a->Width * a->Height > b->Width * b->Height); });
		material.InsideTiles.append(source.Fill.begin(), source.Fill.begin() + std::size_t(source.FillWidth) * std::size_t(source.FillHeight));
		material.InsideMap.resize(std::size_t(RandomPeriod) * std::size_t(RandomPeriod), UsualTile);
		auto getCell = [&material](std::int32_t x, std::int32_t y) -> std::uint16_t& {
			return material.InsideMap[std::size_t(y & (RandomPeriod - 1)) * std::size_t(RandomPeriod) + std::size_t(x & (RandomPeriod - 1))];
		};
		for (std::size_t i = 0; i < variations.size(); i++) {
			const TerrainVariation& variation = *variations[i];
			std::int32_t first = std::int32_t(material.InsideTiles.size()), area = variation.Width * variation.Height;
			material.InsideTiles.append(variation.Tiles.begin(), variation.Tiles.begin() + area);
			for (std::int32_t y = 0; y < RandomPeriod; y++) {
				for (std::int32_t x = 0; x < RandomPeriod; x++) {
					if (std::int32_t(GetRandom(std::uint32_t(x), std::uint32_t(y), std::uint32_t(i) + 1) % 10000) * area >= variation.Chance * 100) {
						continue;
					}
					bool isFree = true;
					for (std::int32_t j = 0; j < area && isFree; j++) {
						isFree = (getCell(x + j % variation.Width, y + j / variation.Width) == UsualTile);
					}
					for (std::int32_t j = 0; j < area && isFree; j++) {
						getCell(x + j % variation.Width, y + j / variation.Width) = std::uint16_t(first + j);
					}
				}
			}
		}
		MakeTexture(tiles, material.InsideTiles, 1, std::int32_t(material.InsideTiles.size()), -1, material.Inside);
		if (material.Inside.TrueColor && !material.Fill.TrueColor) {
			material.Fill.TrueColor = true;
			for (std::uint32_t& pixel : material.Fill.Pixels) {
				pixel = (pixel != 0 ? (tiles.GetPalette()[pixel & 0xFF] | 0xFF000000u) : 0);
			}
		}
	}

	void TerrainRaster::MakeOrder(Texture& texture, std::int32_t group)
	{
		std::int32_t count = (group > 0 ? texture.Width / (group * Size) : 0);
		if (count < 2 || count > UINT8_MAX) {
			return;
		}
		texture.GroupWidth = group * Size;
		for (std::int32_t i = 0; i < RandomPeriod; i++) {
			// Never the same one twice, also where it begins again
			std::int32_t choice = std::int32_t(GetRandom(std::uint32_t(i), 0, 7) % std::uint32_t(count));
			std::int32_t before = (i > 0 ? texture.Order.back() : -1), after = (i == RandomPeriod - 1 ? texture.Order[0] : -1);
			while (choice == before || (choice == after && count > 2)) {
				choice = (choice + 1) % count;
			}
			texture.Order.push_back(std::uint8_t(choice));
		}
	}

	void TerrainRaster::MakeTexture(TerrainTiles& tiles, const TerrainMaterial& material, std::int32_t side, Texture& texture)
	{
		if (side < 0) {
			if (!material.IsEmpty()) {
				MakeTexture(tiles, material.Fill, material.FillWidth, material.FillHeight, side, texture);
			}
			return;
		}
		const TerrainStrip& strip = material.Strips[side];
		if (!strip.IsEmpty()) {
			texture.Offset = std::min<std::int32_t>(strip.Offset, strip.Rows * Size - 1);
			texture.Depth = std::min<std::int32_t>(strip.Depth, strip.Rows * Size - texture.Offset);
			texture.IsStraight = strip.IsStraight;
			texture.IsTurned = strip.IsTurned;
			texture.Fitted = (strip.IsFitted ? (strip.Group > 0 ? strip.Group : strip.Length) * Size : 0);
			MakeTexture(tiles, strip.Tiles, strip.Length, strip.Rows, side, texture);
			if (strip.IsClipped && !texture.IsEmpty()) {
				std::fill_n(texture.Pixels.begin(), std::size_t(texture.Offset) * std::size_t(texture.Width), 0u);
			}
			MakeOrder(texture, strip.Group);
		}
	}

	void TerrainRaster::MakeTexture(TerrainTiles& tiles, const SmallVectorImpl<TileRef>& source, std::int32_t length, std::int32_t rows, std::int32_t side, Texture& texture)
	{
		SmallVector<const TerrainImage*, 0> images;
		bool any = false;
		for (std::size_t i = 0; i < std::size_t(length) * std::size_t(rows); i++) {
			const TerrainImage* image = tiles.Get(source[i]);
			images.push_back(image);
			any |= (image != nullptr);
			texture.TrueColor |= (image != nullptr && image->TrueColor);
		}
		if (!any) {
			// None of its tiles is there anymore
			return;
		}
		texture.Width = texture.Length = length * Size;
		texture.Height = rows * Size;
		texture.Pixels.resize(std::size_t(texture.Width) * std::size_t(texture.Height), 0);
		for (std::int32_t v = 0; v < texture.Height; v++) {
			for (std::int32_t u = 0; u < texture.Width; u++) {
				const TerrainImage* image = images[std::size_t(v / Size) * std::size_t(length) + std::size_t(u / Size)];
				if (image == nullptr) {
					continue;
				}
				// From the edge to the inside, whichever way it is in the tiles
				std::int32_t along = u % Size, inside = v % Size, x, y;
				switch (side) {
					default: x = along; y = inside; break;
					case TerrainMaterial::Bottom: x = along; y = Size - 1 - inside; break;
					case TerrainMaterial::Left: x = inside; y = along; break;
					case TerrainMaterial::Right: x = Size - 1 - inside; y = along; break;
				}
				std::uint32_t pixel = image->Pixels[y * Size + x];
				if (texture.TrueColor && !image->TrueColor && pixel != 0) {
					pixel = (tiles.GetPalette()[pixel & 0xFF] | 0xFF000000u);
				}
				texture.Pixels[std::size_t(v) * std::size_t(texture.Width) + std::size_t(u)] = pixel;
			}
		}
	}

	const TerrainRaster::Texture& TerrainRaster::GetTexture(const Material& material, std::int32_t side, std::int32_t corner)
	{
		if (corner <= 0) {
			return material.Strips[side];
		}
		return material.Corners[(side == TerrainMaterial::Bottom ? TerrainMaterial::BottomLeft : TerrainMaterial::TopLeft) + (corner > Size ? 1 : 0)];
	}

	std::int32_t TerrainRaster::AlignCorner(Texture& texture, const Texture& strip, bool isRight, std::int32_t shift)
	{
		if (texture.IsEmpty() || texture.TrueColor != strip.TrueColor) {
			return 0;
		}
		// Below the edge, blades of grass can stick out further than the wall is
		auto isEmptyColumn = [&](std::int32_t u) {
			for (std::int32_t v = strip.Offset; v < texture.Height; v++) {
				if (texture.Pixels[std::size_t(v * Size + (isRight ? Size - 1 - u : u))] != 0) {
					return false;
				}
			}
			return true;
		};
		std::int32_t inset = shift;
		while (shift <= 0 && inset < Size && isEmptyColumn(inset)) {
			inset++;
		}
		if (inset == 0 || inset > Size * 3 / 4) {
			// There's hardly anything of it
			return 0;
		}
		for (std::int32_t v = 0; v < texture.Height; v++) {
			for (std::int32_t u = 0; u < Size; u++) {
				// What's left at the other side is never taken from the tile, it's as the edge there
				std::size_t to = std::size_t(v * Size + (isRight ? Size - 1 - u : u));
				texture.Pixels[to] = (u + inset < Size ? texture.Pixels[std::size_t(v * Size + (isRight ? Size - 1 - u - inset : u + inset))]
					: strip.Pixels[std::size_t(v) * std::size_t(strip.Width) + std::size_t(isRight ? Size - 1 - u : u)]);
			}
		}
		return inset;
	}

	bool TerrainRaster::MakeDecoration(TerrainTiles& tiles, const TerrainDecoration& source, Decoration& decoration)
	{
		if (source.Width <= 0 || source.Height <= 0 || source.Tiles.size() < std::size_t(source.Width) * std::size_t(source.Height)) {
			return false;
		}
		MakeTexture(tiles, source.Tiles, source.Width, source.Height, -1, decoration.Image);
		decoration.Columns = source.Width;
		decoration.IsHanging = source.IsHanging;
		decoration.GroundRows = 0;
		const Texture& image = decoration.Image;
		if (image.IsEmpty()) {
			return false;
		}
		for (std::int32_t y = 0; y < Size; y++) {
			std::int32_t row = (source.IsHanging ? y : Size - 1 - y), solid = 0;
			for (std::int32_t x = 0; x < image.Width; x++) {
				const TerrainImage* tile = tiles.Get(source.Tiles[std::size_t(source.IsHanging ? 0 : source.Height - 1) * std::size_t(source.Width) + std::size_t(x / Size)]);
				solid += (tile != nullptr && tile->Solid[row * Size + x % Size] != 0 ? 1 : 0);
			}
			if (solid * 4 < image.Width * 3) {
				break;
			}
			decoration.GroundRows++;
		}
		if (decoration.GroundRows >= Size) {
			// It's solid itself, as a block or a mushroom
			decoration.GroundRows = 0;
		}
		// How far up from the bottom the lowest pixel of each column is, or how far down from the top the highest one
		SmallVector<std::int32_t, 0> bottoms;
		std::int32_t lowest = INT32_MAX;
		for (std::int32_t x = 0; x < image.Width; x++) {
			std::int32_t bottom = 0;
			while (bottom < image.Height && image.Pixels[std::size_t(source.IsHanging ? bottom : image.Height - 1 - bottom) * std::size_t(image.Width) + std::size_t(x)] == 0) {
				bottom++;
			}
			bottoms.push_back(bottom);
			lowest = std::min(lowest, bottom);
		}
		if (lowest >= image.Height) {
			return false;
		}
		decoration.FirstStanding = -1;
		std::int32_t count = 0, seen = 0;
		for (std::int32_t bottom : bottoms) {
			seen += (bottom < image.Height ? 1 : 0);
			bool isStanding = (bottom <= lowest + 2);
			if (isStanding) {
				decoration.FirstStanding = (decoration.FirstStanding < 0 ? std::int32_t(decoration.IsStanding.size()) : decoration.FirstStanding);
				decoration.LastStanding = std::int32_t(decoration.IsStanding.size());
				count++;
			}
			decoration.IsStanding.push_back(isStanding);
		}
		decoration.IsFollowing = (count * 2 >= seen);
		// Grass goes up a slope, a tree or a tall stone doesn't
		decoration.MostSlope = (decoration.IsFollowing && source.Height == 1 ? MaxDecorationSlope : MaxStandingSlope);
		decoration.Chance = source.Chance;
		decoration.Middle = decoration.FirstStanding;
		for (std::int32_t left = count / 2; left > 0; ) {
			left -= (decoration.IsStanding[std::size_t(++decoration.Middle)] ? 1 : 0);
		}
		return true;
	}

	void TerrainRaster::FindCracks(Texture& texture) const
	{
		// Pixels around one that tell whether it's in something thin, a larger dark place is a thing on its own, as a hole
		constexpr std::int32_t Around = 3;
		// Added to the brightness of each pixel that's seen, so a sum of them has their count above it
		constexpr std::uint32_t One = 1 << 16;
		std::int32_t width = texture.Width, height = texture.Height;
		texture.Cracks.resize(texture.Pixels.size(), 0);
		if (texture.IsEmpty()) {
			return;
		}
		SmallVector<std::uint32_t, 0> values, rowSums, sums;
		values.resize(texture.Pixels.size(), 0);
		rowSums.resize(texture.Pixels.size(), 0);
		sums.resize(std::size_t(width), 0);
		for (std::int32_t y = 0; y < height; y++) {
			std::uint32_t* row = &values[std::size_t(y) * std::size_t(width)];
			std::uint32_t* rowSum = &rowSums[std::size_t(y) * std::size_t(width)];
			for (std::int32_t x = 0; x < width; x++) {
				std::uint32_t pixel = texture.Pixels[std::size_t(y) * std::size_t(width) + std::size_t(x)];
				row[x] = (pixel != 0 ? std::uint32_t(GetBrightness(pixel, texture.TrueColor)) + One : 0);
			}
			// Each sum from the one before, the columns go on around
			std::uint32_t sum = 0;
			for (std::int32_t dx = -Around; dx <= Around; dx++) {
				sum += row[Wrap(dx, width)];
			}
			for (std::int32_t x = 0; x < width; x++) {
				rowSum[x] = sum;
				sum += row[Wrap(x + Around + 1, width)] - row[Wrap(x - Around, width)];
			}
		}
		auto getRowSum = [&](std::int32_t y) { return &rowSums[std::size_t(std::clamp<std::int32_t>(y, 0, height - 1)) * std::size_t(width)]; };
		for (std::int32_t dy = -Around; dy <= Around; dy++) {
			const std::uint32_t* rowSum = getRowSum(dy);
			for (std::int32_t x = 0; x < width; x++) {
				sums[std::size_t(x)] += rowSum[x];
			}
		}
		for (std::int32_t y = 0; y < height; y++) {
			const std::uint32_t* row = &values[std::size_t(y) * std::size_t(width)];
			const std::uint32_t* added = getRowSum(y + Around + 1);
			const std::uint32_t* removed = getRowSum(y - Around);
			std::uint8_t* cracks = &texture.Cracks[std::size_t(y) * std::size_t(width)];
			for (std::int32_t x = 0; x < width; x++) {
				std::uint32_t& both = sums[std::size_t(x)];
				if (row[x] != 0) {
					std::int32_t sum = std::int32_t(both % One), count = std::int32_t(both / One);
					cracks[x] = (sum * 2 >= std::int32_t(row[x] - One) * count * 3 + count * 10 ? 1 : 0);
				}
				both += added[x] - removed[x];
			}
		}
	}

	void TerrainRaster::SmoothJoints(const Material& material, Texture& texture, bool wrapsRows) const
	{
		if (texture.IsEmpty()) {
			return;
		}
		// Steps from one tile to the next one are seen even if they're only as big as those in them, as they're all in a line,
		// but not those smaller than that
		constexpr float MinStep = 18.0f;
		// Pixels on both sides of the joint the colors go over in
		constexpr std::int32_t Reach = 6;
		for (bool isRow : { true, false }) {
			// Each border from what was there before any of them
			SmallVector<std::uint32_t, 0> source = texture.Pixels;
			std::int32_t across = (isRow ? texture.Height : texture.Width), along = (isRow ? texture.Width : texture.Height);
			auto toIndex = [&](std::int32_t position, std::int32_t line) {
				position = PositiveModulo(position, across);
				return std::size_t(isRow ? position : line) * std::size_t(texture.Width) + std::size_t(isRow ? line : position);
			};
			auto getStep = [&](std::int32_t a, std::int32_t b, std::int32_t line) {
				std::uint32_t pixelA = source[toIndex(a, line)], pixelB = source[toIndex(b, line)];
				return (pixelA != 0 && pixelB != 0 ? std::sqrt(float(GetDifference(pixelA, texture.TrueColor, pixelB, texture.TrueColor))) : -1.0f);
			};
			for (std::int32_t border = Size; border <= across; border += Size) {
				if (border == across && isRow && !wrapsRows) {
					break;
				}
				if (!isRow && texture.GroupWidth > 0 && border % texture.GroupWidth == 0) {
					// Another tile can follow there than the next one of the texture
					continue;
				}
				for (std::int32_t first = 0; first < along; first += Size) {
					// The next tile of a texture can be the same one, which is made to go on into itself
					float steps[2] = {};
					std::int32_t counts[2] = {};
					for (std::int32_t line = first; line < first + Size; line++) {
						for (std::int32_t offset = -Reach / 2; offset <= Reach / 2; offset++) {
							float step = getStep(border + offset - 1, border + offset, line);
							if (step >= 0.0f) {
								steps[offset == 0 ? 0 : 1] += step;
								counts[offset == 0 ? 0 : 1]++;
							}
						}
					}
					if (counts[0] == 0 || counts[1] == 0 || steps[0] / float(counts[0]) < std::max(steps[1] / float(counts[1]), MinStep)) {
						continue;
					}
					float usual = std::max(steps[1] / float(counts[1]), 1.0f);
					// What is on the edge stays as it is, grass is made to go on from one tile to the next one
					std::int32_t kept = (isRow ? 0 : texture.Least + texture.Offset);
					for (std::int32_t line = std::max(first, kept); line < first + Size; line++) {
						// As much as the colors jump there and right beside it
						float step = 0.0f;
						for (std::int32_t near = std::max(line - 1, first); near <= std::min(line + 1, first + Size - 1); near++) {
							step = std::max(step, getStep(border - 1, border, near));
						}
						float strength = std::clamp((step - usual * 0.4f) / (usual * 0.8f), 0.0f, 1.0f);
						for (std::int32_t distance = 0; distance < Reach; distance++) {
							std::size_t before = toIndex(border - 1 - distance, line), after = toIndex(border + distance, line);
							if (source[before] == 0 || source[after] == 0) {
								break;
							}
							// Half of both right at the joint
							Sample a = { source[before], texture.TrueColor, false, false }, b = { source[after], texture.TrueColor, false, false };
							std::int32_t weight = std::int32_t(strength * float((2 * (Reach - distance) - 1) * FullWeight) / float(4 * Reach) + 0.5f);
							texture.Pixels[before] = MixColors(material, a, b, weight, !texture.TrueColor).Pixel;
							texture.Pixels[after] = MixColors(material, b, a, weight, !texture.TrueColor).Pixel;
						}
					}
				}
			}
		}
	}

	void TerrainRaster::FindPlainPiece(Texture& strip) const
	{
		// How much more the end of a piece can differ from its beginning than the columns in it from each other
		constexpr float MostDifferent = 2.0f;
		if (strip.IsEmpty()) {
			return;
		}
		auto getDifference = [&](std::int32_t a, std::int32_t b) {
			float sum = 0.0f;
			for (std::int32_t row = 0; row < strip.Height; row++) {
				std::uint32_t first = strip.Pixels[std::size_t(row) * std::size_t(strip.Width) + std::size_t(a)], second = strip.Pixels[std::size_t(row) * std::size_t(strip.Width) + std::size_t(b)];
				if (first != second) {
					sum += (first != 0 && second != 0 ? std::sqrt(float(GetDifference(first, strip.TrueColor, second, strip.TrueColor))) : 255.0f);
				}
			}
			return sum;
		};
		std::int32_t width = (strip.GroupWidth > 0 ? strip.GroupWidth : Size);
		float best = 0.0f;
		for (std::int32_t start = 0; start + width <= strip.Length; start += width) {
			std::int32_t line = start;
			if (!strip.Order.empty()) {
				auto group = std::find(strip.Order.begin(), strip.Order.end(), std::uint8_t(start / width));
				if (group == strip.Order.end()) {
					continue;
				}
				line = std::int32_t(group - strip.Order.begin()) * width;
			}
			float usual = 0.0f;
			for (std::int32_t i = 0; i + 1 < width; i++) {
				usual += getDifference(start + i, start + i + 1);
			}
			float ratio = getDifference(start + width - 1, start) / std::max(usual / float(width - 1), 1.0f);
			if ((strip.PlainWidth == 0 && (ratio <= MostDifferent || !strip.Order.empty())) || (strip.PlainWidth != 0 && ratio < best)) {
				best = ratio;
				strip.PlainLine = line;
				strip.PlainWidth = width;
			}
		}
	}

	void TerrainRaster::MeasureHeights(Texture& texture)
	{
		texture.Heights.clear();
		for (std::int32_t u = 0; u < texture.Width && !texture.IsEmpty(); u++) {
			std::int32_t v = 0;
			while (v < texture.Height && texture.Pixels[std::size_t(v) * std::size_t(texture.Width) + std::size_t(u)] == 0) {
				v++;
			}
			texture.Heights.push_back(std::int16_t(texture.Offset - v));
		}
		if (!texture.Heights.empty()) {
			constexpr std::int32_t LeastRough = 2;
			SmallVector<std::int16_t, 0> sorted = texture.Heights;
			std::sort(sorted.begin(), sorted.end());
			texture.UsualHeight = sorted[sorted.size() / 2];
			texture.IsRough = (sorted[sorted.size() * 9 / 10] - sorted[sorted.size() / 10] >= LeastRough);
		}
	}

	void TerrainRaster::MeasureStrip(const Material& material, Texture& strip) const
	{
		strip.Least = MinCut;
		if (strip.IsEmpty() || material.Fill.IsEmpty()) {
			return;
		}
		if (strip.Depth > 0) {
			strip.Least = std::max(strip.Depth, MinCut);
			return;
		}
		// Average colors of rows of pixels
		struct Color
		{
			float Channels[3];
		};
		const std::uint32_t* palette = _tiles.GetPalette();
		auto getColor = [palette](const Texture& texture, std::int32_t from, std::int32_t to) {
			Color color = {};
			std::int32_t count = 0;
			for (std::size_t i = std::size_t(from) * std::size_t(texture.Width); i < std::size_t(to) * std::size_t(texture.Width); i++) {
				std::uint32_t pixel = texture.Pixels[i];
				if (pixel != 0) {
					pixel = (texture.TrueColor ? pixel : palette[pixel & 0xFF]);
					for (std::int32_t channel = 0; channel < 3; channel++) {
						color.Channels[channel] += float((pixel >> (channel * 8)) & 0xFF);
					}
					count++;
				}
			}
			for (float& channel : color.Channels) {
				channel /= float(std::max<std::int32_t>(count, 1));
			}
			return color;
		};
		// Rocks are lighter and darker here and there too, something on them has another color
		auto getDistance = [](const Color& a, const Color& b) {
			float meanA = (a.Channels[0] + a.Channels[1] + a.Channels[2]) / 3.0f, meanB = (b.Channels[0] + b.Channels[1] + b.Channels[2]) / 3.0f, sum = 0.0f;
			for (std::int32_t channel = 0; channel < 3; channel++) {
				float difference = (a.Channels[channel] - meanA) - (b.Channels[channel] - meanB);
				sum += difference * difference;
			}
			return std::sqrt(sum + (meanA - meanB) * (meanA - meanB) * 0.25f);
		};
		Color inside = getColor(material.Fill, 0, material.Fill.Height);
		std::int32_t last = std::min(strip.Height, strip.Offset + Size);
		SmallVector<float, Size> distances;
		float farthest = 0.0f;
		for (std::int32_t v = strip.Offset; v < last; v++) {
			distances.push_back(getDistance(getColor(strip, v, v + 1), inside));
			farthest = std::max(farthest, distances.back());
		}
		if (farthest < MinDistinct) {
			return;
		}
		std::int32_t depth = 0;
		while (depth < std::int32_t(distances.size()) && distances[std::size_t(depth)] >= farthest * 0.4f) {
			depth++;
		}
		// All of the tile is different then, so any place is as good
		if (depth <= MaxDistinct) {
			strip.Least = std::max(depth + 1, MinCut);
		}
	}
	void TerrainRaster::FindThings(const Material& material, Texture& strip) const
	{
		// How different the hue has to be from all colors of the inside, and how many pixels have to be together
		static constexpr float LeastDifference = 45.0f;
		constexpr std::int32_t LeastPixels = 6;
		// How much less deep it has to be with each line farther
		constexpr std::int32_t Falloff = 3;
		if (strip.IsEmpty() || material.Fill.IsEmpty()) {
			return;
		}
		const std::uint32_t* palette = _tiles.GetPalette();
		auto getColor = [palette](const Texture& texture, std::size_t i) {
			return (texture.TrueColor ? texture.Pixels[i] : palette[texture.Pixels[i] & 0xFF]) & 0x00FFFFFFu;
		};
		SmallVector<std::uint32_t, 0> inside;
		for (std::size_t i = 0; i < material.Fill.Pixels.size(); i++) {
			if (material.Fill.Pixels[i] != 0) {
				inside.push_back(getColor(material.Fill, i));
			}
		}
		std::sort(inside.begin(), inside.end());
		inside.erase(std::unique(inside.begin(), inside.end()), inside.end());
		// By the hue, rocks are lighter and darker here and there too
		auto isDifferent = [&inside](std::uint32_t color) {
			float channels[3], mean = 0.0f;
			for (std::int32_t channel = 0; channel < 3; channel++) {
				channels[channel] = float((color >> (channel * 8)) & 0xFF);
				mean += channels[channel] / 3.0f;
			}
			return std::none_of(inside.begin(), inside.end(), [&](std::uint32_t other) {
				float otherMean = (float(other & 0xFF) + float((other >> 8) & 0xFF) + float((other >> 16) & 0xFF)) / 3.0f, sum = 0.0f;
				for (std::int32_t channel = 0; channel < 3; channel++) {
					float difference = (channels[channel] - mean) - (float((other >> (channel * 8)) & 0xFF) - otherMean);
					sum += difference * difference;
				}
				return (sum < LeastDifference * LeastDifference);
			});
		};
		std::int32_t depths = strip.Height - strip.Offset;
		SmallVector<std::uint8_t, 0> isThing;
		isThing.resize(std::size_t(depths) * std::size_t(strip.Width), 0);
		std::unordered_map<std::uint32_t, bool> known;
		for (std::size_t i = 0; i < isThing.size(); i++) {
			std::size_t pixel = i + std::size_t(strip.Offset) * std::size_t(strip.Width);
			if (strip.Pixels[pixel] != 0) {
				auto [it, isNew] = known.try_emplace(getColor(strip, pixel), false);
				if (isNew) {
					it->second = isDifferent(it->first);
				}
				isThing[i] = (it->second ? 1 : 0);
			}
		}
		// All of a thing, pixel by pixel, the strip goes on around its end
		SmallVector<std::int32_t, 0> found;
		for (std::size_t first = 0; first < isThing.size(); first++) {
			if (isThing[first] == 0) {
				continue;
			}
			isThing[first] = 0;
			found.clear();
			found.push_back(std::int32_t(first));
			std::int32_t top = depths, bottom = 0;
			SmallVector<bool, 0> isIn;
			isIn.resize(std::size_t(strip.Width), false);
			for (std::size_t i = 0; i < found.size(); i++) {
				std::int32_t x = found[i] % strip.Width, y = found[i] / strip.Width;
				top = std::min(top, y);
				bottom = std::max(bottom, y + 1);
				isIn[std::size_t(x)] = true;
				for (std::int32_t ny = std::max<std::int32_t>(y - 1, 0); ny <= std::min(y + 1, depths - 1); ny++) {
					for (std::int32_t dx = -1; dx <= 1; dx++) {
						std::int32_t next = ny * strip.Width + PositiveModulo(x + dx, strip.Width);
						if (isThing[std::size_t(next)] != 0) {
							isThing[std::size_t(next)] = 0;
							found.push_back(next);
						}
					}
				}
			}
			// What is all along it is the edge itself, as grass, and what is deeper can be left out
			std::int32_t columns = std::int32_t(std::count(isIn.begin(), isIn.end(), true));
			if (std::int32_t(found.size()) < LeastPixels || columns * 4 > strip.Width * 3) {
				continue;
			}
			strip.Things.resize(strip.Pixels.size(), 0);
			for (std::int32_t x = 0; x < strip.Width; x++) {
				if (isIn[std::size_t(x)]) {
					for (std::int32_t y = std::max<std::int32_t>(top - 1, 0); y < std::min(bottom + 1, depths); y++) {
						std::uint8_t& thing = strip.Things[std::size_t(y + strip.Offset) * std::size_t(strip.Width) + std::size_t(x)];
						thing = std::max<std::uint8_t>(thing, 1);
					}
				}
			}
			for (std::int32_t pixel : found) {
				strip.Things[std::size_t(strip.Offset) * std::size_t(strip.Width) + std::size_t(pixel)] = 2;
			}
			if (bottom < strip.Least) {
				continue;
			}
			if (top >= strip.Least) {
				if (strip.ThingsAt.empty()) {
					strip.ThingsAt.resize(std::size_t(strip.Width), Vector2i(0, 0));
				}
				for (std::int32_t x = 0; x < strip.Width; x++) {
					Vector2i& thingAt = strip.ThingsAt[std::size_t(x)];
					if ((isIn[std::size_t(x)] || isIn[std::size_t(PositiveModulo(x - 1, strip.Width))] || isIn[std::size_t(PositiveModulo(x + 1, strip.Width))]) && (thingAt.Y == 0 || top < thingAt.X)) {
						thingAt = Vector2i(top, bottom);
					}
				}
				continue;
			}
			if (strip.LeastAt.empty()) {
				strip.LeastAt.resize(std::size_t(strip.Width), 0);
			}
			for (std::int32_t x = 0; x < strip.Width; x++) {
				if (!isIn[std::size_t(x)]) {
					continue;
				}
				for (std::int32_t distance = -Size; distance <= Size; distance++) {
					std::int32_t depth = bottom + 1 - std::max<std::int32_t>(std::abs(distance) - 1, 0) * Falloff;
					std::uint8_t& least = strip.LeastAt[std::size_t(PositiveModulo(x + distance, strip.Width))];
					least = std::uint8_t(std::max<std::int32_t>(least, depth));
					strip.MostLeast = std::max<std::int32_t>(strip.MostLeast, least);
				}
			}
		}
	}


	void TerrainRaster::AddOutlines()
	{
		SmallVector<BezierPath::Point, 0> points;
		SmallVector<OutlinePoint, 0> line, outline;
		SmallVector<std::int32_t, 0> edges;
		for (std::int32_t i = 0; i < std::int32_t(_shapes.size()); i++) {
			const TerrainShape& shape = *_shapes[i].Source;
			BezierPath::Sample(shape.Nodes, shape.IsClosed(), points);
			if (points.size() < 2) {
				continue;
			}
			line.clear();
			edges.clear();
			for (const BezierPath::Point& point : points) {
				line.push_back(OutlinePoint{ point.Pos, shape.Nodes[std::size_t(point.Edge)].Style, -1.0f, edges.empty() || edges.back() != point.Edge });
				edges.push_back(point.Edge);
			}
			if (shape.Bumps > 0) {
				AddBumps(shape, line, edges);
			}
			if (shape.Detail != TerrainDetail::Full) {
				SimplifyOutline(line, shape, GetMaterial(_shapes[i].Material));
				if (line.size() < 2) {
					continue;
				}
			}
			// A layer that repeats shows the shapes in every round of it
			std::int32_t roundsX = (_repeatX ? 1 : 0), roundsY = (_repeatY ? 1 : 0);
			for (std::int32_t ry = -roundsY; ry <= roundsY; ry++) {
				for (std::int32_t rx = -roundsX; rx <= roundsX; rx++) {
					Vector2f offset(float(rx * _layer->GetWidth() * Size), float(ry * _layer->GetHeight() * Size));
					if (shape.IsClosed()) {
						// The last point is the first one again
						AddPolygon(i, ArrayView<const OutlinePoint>(line.data(), line.size() - 1), offset);
						continue;
					}

					// As thick as its depth on the side of the ground, each part of the line that goes one way is an outline of its
					// own, so a line that turns back doesn't cancel itself out
					float depth = float(shape.Depth * Size) * (shape.Kind == TerrainKind::Ceiling ? -1.0f : 1.0f);
					for (std::size_t from = 0; from + 1 < line.size(); ) {
						bool isRight = (line[from + 1].Pos.X >= line[from].Pos.X);
						std::size_t to = from + 1;
						while (to + 1 < line.size() && (line[to + 1].Pos.X >= line[to].Pos.X) == isRight) {
							to++;
						}
						outline.clear();
						for (std::size_t j = from; j <= to; j++) {
							outline.push_back(line[j]);
						}
						outline.back().Style = TerrainEdgeStyle::Auto;
						outline.back().Slope = -1.0f;
						for (std::size_t j = to + 1; j-- > from; ) {
							outline.push_back(OutlinePoint{ line[j].Pos + Vector2f(0.0f, depth), TerrainEdgeStyle::Auto, -1.0f });
						}
						AddPolygon(i, outline, offset);
						from = to;
					}
				}
			}
		}
	}

	void TerrainRaster::AddBumps(const TerrainShape& shape, SmallVectorImpl<OutlinePoint>& points, ArrayView<const std::int32_t> edges)
	{
		// Pixels between two points of the bumpy surface, and from a node where there are no bumps, so the nodes stay where they are
		constexpr float Step = 3.0f, Fade = 24.0f;
		// Slopes the bumps are as high as they can be up to, and where there are none anymore
		constexpr float FullSlope = 0.45f, NoSlope = 0.95f;
		// Random by the position in the layer, so a change of a node doesn't change the bumps of the other edges
		auto getNoise = [&shape](float x, float cell, std::uint32_t salt) {
			float position = x / cell;
			std::int32_t index = Floor(position);
			float t = position - float(index);
			t = t * t * (3.0f - 2.0f * t);
			auto random = [&](std::int32_t i) {
				std::uint32_t hash = (std::uint32_t(i) * 0x8DA6B343u) ^ (shape.Seed * 0x9E3779B1u) ^ salt;
				hash = (hash ^ (hash >> 15)) * 0x2C1B3C6Du;
				hash ^= hash >> 12;
				return float(hash & 0xFFFF) / 32767.5f - 1.0f;
			};
			return random(index) * (1.0f - t) + random(index + 1) * t;
		};
		float area = 0.0f;
		for (std::size_t i = 0; i + 1 < points.size(); i++) {
			area += points[i].Pos.X * points[i + 1].Pos.Y - points[i + 1].Pos.X * points[i].Pos.Y;
		}

		SmallVector<OutlinePoint, 0> bumpy;
		for (std::size_t i = 0; i + 1 < points.size(); i++) {
			const OutlinePoint& from = points[i];
			Vector2f direction = points[i + 1].Pos - from.Pos;
			// Ceilings have bumps of their own, so a cave isn't only moved up and down by them
			bool isUp = (shape.IsClosed() ? direction.X * area > 0.0f : shape.Kind != TerrainKind::Ceiling);
			TerrainEdgeStyle style = (isUp ? TerrainEdgeStyle::Surface : TerrainEdgeStyle::Ceiling);
			std::uint32_t salt = (isUp ? 0 : 0x1F83D9ABu);
			float slope = (direction.X != 0.0f ? std::abs(direction.Y / direction.X) : NoSlope);
			bumpy.push_back(from);
			if (slope >= NoSlope || (from.Style != TerrainEdgeStyle::Auto && from.Style != style)) {
				continue;
			}
			float height = float(shape.Bumps) * std::clamp((NoSlope - slope) / (NoSlope - FullSlope), 0.0f, 1.0f);
			std::int32_t edge = edges[i];
			float startX = shape.Nodes[std::size_t(edge)].Pos.X, endX = BezierPath::GetEdgeEnd(shape.Nodes, edge).Pos.X;
			auto bump = [&](Vector2f position) {
				float fade = std::clamp(std::min(std::abs(position.X - startX), std::abs(position.X - endX)) / Fade, 0.0f, 1.0f);
				float noise = getNoise(position.X, 41.0f, 0x51ED270Bu ^ salt) * 0.7f + getNoise(position.X, 17.0f, 0xB5297A4Du ^ salt) * 0.3f;
				// Noise is hardly ever close to its limits
				return Vector2f(position.X, position.Y - std::clamp(noise * 1.6f, -1.0f, 1.0f) * height * fade);
			};
			std::int32_t steps = std::max<std::int32_t>(std::int32_t(std::abs(direction.X) / Step), 1);
			bumpy.back().Pos = bump(from.Pos);
			bumpy.back().Slope = slope;
			for (std::int32_t step = 1; step < steps; step++) {
				bumpy.push_back(OutlinePoint{ bump(from.Pos + direction * (float(step) / float(steps))), from.Style, slope });
			}
		}
		bumpy.push_back(points.back());
		points.clear();
		points.append(bumpy.begin(), bumpy.end());
	}

	void TerrainRaster::FindGroundAt(Vector2f position, bool& isAtLevel, bool& isAtSide)
	{
		auto isSolid = [&](std::int32_t x, std::int32_t y) {
			Vector2i cell;
			std::int32_t pixel;
			const TerrainImage* image = (FindPixel(x, y, cell, pixel) ? GetPreviousImage(cell) : nullptr);
			return (image != nullptr && image->Solid[pixel] != 0);
		};
		std::int32_t x = std::int32_t(std::floor(position.X + 0.5f)), y = std::int32_t(std::floor(position.Y + 0.5f));
		isAtLevel = isAtSide = false;
		// The pixels are on both sides of it, the edge can be a pixel away
		for (std::int32_t side : { -2, 1 }) {
			isAtLevel |= (isSolid(x + side, y - 2) != isSolid(x + side, y + 1));
			isAtSide |= (isSolid(x - 2, y + side) != isSolid(x + 1, y + side));
		}
	}

	void TerrainRaster::SimplifyOutline(SmallVectorImpl<OutlinePoint>& points, const TerrainShape& shape, const Material& material)
	{
		std::int32_t step = 1 << std::int32_t(shape.Detail);
		bool isClosed = shape.IsClosed();
		// Borders of the cells a point is on
		enum : std::uint8_t { OnColumn = 1, OnRow = 2, Kept = 4 };
		struct Point
		{
			OutlinePoint Source;
			std::uint8_t Flags;
		};
		static constexpr float CellSize = float(Size), Nearly = 0.01f, SharpCosine = 0.766f;
		auto getFlags = [](Vector2f position) {
			auto isOnBorder = [](float value) { return std::abs(value - std::round(value / CellSize) * CellSize) < Nearly; };
			return std::uint8_t((isOnBorder(position.X) ? OnColumn : 0) | (isOnBorder(position.Y) ? OnRow : 0));
		};
		auto isNode = [&shape](Vector2f position) {
			return std::any_of(shape.Nodes.begin(), shape.Nodes.end(), [position](const TerrainNode& node) {
				return ((node.Pos - position).SqrLength() < Nearly * Nearly);
			});
		};
		SmallVector<Point, 0> path;
		SmallVector<float, 8> crossings;
		for (std::size_t i = 0; i < points.size(); i++) {
			const OutlinePoint& from = points[i];
			bool isEnd = (i == 0 || i + 1 == points.size()), isChange = (i > 0 && from.Style != points[i - 1].Style);
			if (!isEnd || isClosed) {
				// Sharp corners stay too, however near to a border they are
				Vector2f in = from.Pos - points[i > 0 ? i - 1 : points.size() - 2].Pos, out = points[i + 1 < points.size() ? i + 1 : 1].Pos - from.Pos;
				isChange |= (Vector2f::Dot(in, out) < SharpCosine * in.Length() * out.Length());
			}
			if (i + 1 == points.size() && isClosed) {
				break;
			}
			// Flat edges are drawn by columns and steep ones by rows, the other borders would only make kinks
			Vector2f direction = (i + 1 < points.size() ? points[i + 1].Pos - from.Pos : from.Pos - points[i - 1].Pos);
			bool isFlat = (std::abs(direction.X) >= std::abs(direction.Y));
			std::uint8_t flags = std::uint8_t(getFlags(from.Pos) & (isNode(from.Pos) ? OnColumn | OnRow : (isFlat ? OnColumn : OnRow)));
			path.push_back(Point{ from, std::uint8_t(flags | ((isEnd && !isClosed) || isChange ? Kept : 0)) });
			if (i + 1 == points.size()) {
				break;
			}
			crossings.clear();
			float start = (isFlat ? from.Pos.X : from.Pos.Y), length = (isFlat ? direction.X : direction.Y);
			if (std::abs(length) >= Nearly) {
				float first = std::min(start, start + length), last = std::max(start, start + length);
				for (float border = std::ceil(first / CellSize) * CellSize; border <= last; border += CellSize) {
					float t = (border - start) / length;
					if (t > 0.0f && t < 1.0f) {
						crossings.push_back(t);
					}
				}
			}
			std::sort(crossings.begin(), crossings.end());
			for (float t : crossings) {
				Vector2f position = from.Pos + direction * t;
				if ((path.back().Source.Pos - position).SqrLength() > Nearly * Nearly) {
					path.push_back(Point{ OutlinePoint{ position, from.Style, -1.0f }, std::uint8_t(isFlat ? OnColumn : OnRow) });
				}
			}
		}
		if (path.size() < 2) {
			return;
		}
		if (isClosed) {
			// Begins where a border is crossed, so it doesn't matter which node is the first one
			std::size_t start = 0;
			while (start < path.size() && path[start].Flags == 0) {
				start++;
			}
			start %= path.size();
			path[start].Flags |= Kept;
			std::rotate(path.begin(), path.begin() + start, path.end());
			path.push_back(path[0]);
		}

		// Between them only what would be too far away
		float tolerance = std::max(float(step) * 0.5f, 1.0f);
		SmallVector<std::pair<std::size_t, std::size_t>, 16> ranges;
		for (std::size_t first = 0; first + 1 < path.size(); ) {
			std::size_t last = first + 1;
			while (last + 1 < path.size() && path[last].Flags == 0) {
				last++;
			}
			ranges.push_back({ first, last });
			first = last;
		}
		// A recursive generic lambda crashes the 64-bit compiler of v142 here
		while (!ranges.empty()) {
			auto [first, last] = ranges.back();
			ranges.pop_back();
			Vector2f a = path[first].Source.Pos, direction = path[last].Source.Pos - a;
			float length = direction.Length(), farthest = tolerance;
			std::size_t best = 0;
			for (std::size_t i = first + 1; i < last; i++) {
				Vector2f offset = path[i].Source.Pos - a;
				float distance = (length > Nearly ? std::abs(offset.X * direction.Y - offset.Y * direction.X) / length : offset.Length());
				if (distance > farthest) {
					farthest = distance;
					best = i;
				}
			}
			if (best != 0) {
				path[best].Flags |= Kept;
				ranges.push_back({ first, best });
				ranges.push_back({ best, last });
			}
		}

		// Which way it goes around the inside, so which side of it is up
		float area = 0.0f;
		for (std::size_t i = 0; i + 1 < path.size(); i++) {
			area += path[i].Source.Pos.X * path[i + 1].Source.Pos.Y - path[i + 1].Source.Pos.X * path[i].Source.Pos.Y;
		}
		// The tiles of the edges fit without any change where their collision begins on the borders of the cells
		auto snap = [](float value, std::int32_t offset, std::int32_t step) {
			return std::round((value - float(offset)) / float(step)) * float(step) + float(offset);
		};
		auto isOnBorder = [](float value) { return (std::abs(value - std::round(value / CellSize) * CellSize) < Nearly); };
		// With the least of it straight edges are only where no tiles have to be made for them
		bool isLowest = (shape.Detail == TerrainDetail::Lowest);
		SmallVector<OutlinePoint, 0> before;
		before.append(points.begin(), points.end());
		points.clear();
		for (std::size_t i = 0; i < path.size(); i++) {
			const Point& point = path[i];
			if (point.Flags == 0) {
				continue;
			}
			std::size_t last = (i > 0 ? i - 1 : (isClosed ? path.size() - 2 : i)), next = (i + 1 < path.size() ? i + 1 : (isClosed ? 1 : i));
			Vector2f in = point.Source.Pos - path[last].Source.Pos, out = path[next].Source.Pos - point.Source.Pos;
			// At a corner the flatter side tells how high it is, and the steeper one how far to the side
			bool isInFlatter = (std::abs(in.X) * std::abs(out.Y) >= std::abs(in.Y) * std::abs(out.X));
			Vector2f flat = (isInFlatter ? in : out), steep = (isInFlatter ? out : in);
			bool isUp = (isClosed ? flat.X * area > 0.0f : shape.Kind != TerrainKind::Ceiling), isRight = (steep.Y * area > 0.0f);
			OutlinePoint added = point.Source;
			added.Slope = -1.0f;
			// A node right on a border was put there, as at the end of the ground that was there, with all of a straight edge
			bool isAtNode = isNode(point.Source.Pos), isFlatStraight = (std::abs(flat.Y) < Nearly && flat.X != 0.0f), isSteepStraight = (std::abs(steep.X) < Nearly && steep.Y != 0.0f);
			bool isKept = (!isLowest && isAtNode && (point.Flags & (OnColumn | OnRow)) != 0), isAtLevel, isAtSide;
			// What goes on from something that's there has to stay right at it
			FindGroundAt(point.Source.Pos, isAtLevel, isAtSide);
			if (!isKept && !isAtSide && ((point.Flags & OnColumn) == 0 || (isLowest && isAtNode && isSteepStraight)) && (isLowest || !isSteepStraight || !isOnBorder(added.Pos.X))) {
				added.Pos.X = snap(added.Pos.X, !isClosed ? 0 : (isRight ? -material.Strips[TerrainMaterial::Right].Offset : material.Strips[TerrainMaterial::Left].Offset), isLowest && isSteepStraight ? Size : step);
			}
			if (!isKept && !isAtLevel && ((point.Flags & OnRow) == 0 || (isLowest && isAtNode && isFlatStraight)) && (isLowest || !isFlatStraight || !isOnBorder(added.Pos.Y))) {
				added.Pos.Y = snap(added.Pos.Y, isUp ? material.Strips[TerrainMaterial::Top].Offset : -material.Strips[TerrainMaterial::Bottom].Offset, isLowest && isFlatStraight ? Size : step);
			}
			if (!points.empty() && (points.back().Pos - added.Pos).SqrLength() < Nearly * Nearly) {
				points.back().Style = added.Style;
				continue;
			}
			points.push_back(added);
		}
		if (isLowest && isClosed) {
			// Something thin could be gone, or upside down
			auto getArea = [](const SmallVectorImpl<OutlinePoint>& outline) {
				float sum = 0.0f;
				for (std::size_t i = 0; i < outline.size(); i++) {
					Vector2f a = outline[i].Pos - outline[0].Pos, b = outline[i + 1 < outline.size() ? i + 1 : 0].Pos - outline[0].Pos;
					sum += a.X * b.Y - a.Y * b.X;
				}
				return sum;
			};
			float ratio = getArea(points) / std::max(std::abs(getArea(before)), 0.01f) * (area >= 0.0f ? 1.0f : -1.0f);
			if (points.size() < 4 || ratio < 0.5f) {
				points = Death::move(before);
			}
		}
	}

	void TerrainRaster::AddPolygon(std::int32_t shape, ArrayView<const OutlinePoint> points, Vector2f offset)
	{
		float maxSlope = GetMaterial(_shapes[shape].Material).MaxSlope;
		std::int32_t polygon = _polygonCount++;
		std::int32_t first = std::int32_t(_segments.size());
		for (std::size_t i = 0; i < points.size(); i++) {
			Vector2f from = points[i].Pos + offset, to = points[i + 1 < points.size() ? i + 1 : 0].Pos + offset;
			if (from == to) {
				continue;
			}
			// Bumps don't make a wall of a surface
			bool isFlat = (points[i].Slope >= 0.0f ? points[i].Slope <= maxSlope : std::abs(to.Y - from.Y) <= std::abs(to.X - from.X) * maxSlope);
			std::int32_t index = std::int32_t(_segments.size());
			_segments.push_back(Segment{ from, to, shape, polygon, points[i].Style, isFlat, first, first, points[i].IsNode });
			// A pixel more on both sides, a span has one more there too
			std::int32_t cx1 = FloorDivide(Floor(std::min(from.X, to.X) - 2.0f), Size), cx2 = FloorDivide(Floor(std::max(from.X, to.X) + 2.0f), Size);
			std::int32_t cy1 = FloorDivide(Floor(std::min(from.Y, to.Y) - 2.0f), Size), cy2 = FloorDivide(Floor(std::max(from.Y, to.Y) + 2.0f), Size);
			// Only the cells of the layer are ever asked for
			for (std::int32_t cx = std::max<std::int32_t>(cx1, 0); cx <= cx2 && cx < _layer->GetWidth(); cx++) {
				_segmentsOf[0][cx].push_back(index);
			}
			for (std::int32_t cy = std::max<std::int32_t>(cy1, 0); cy <= cy2 && cy < _layer->GetHeight(); cy++) {
				_segmentsOf[1][cy].push_back(index);
			}
		}
		for (std::size_t i = std::size_t(first); i < _segments.size(); i++) {
			_segments[i].End = std::int32_t(_segments.size());
		}
		if (first < std::int32_t(_segments.size())) {
			MeasureAlong(first);
		}
	}

	void TerrainRaster::MeasureAlong(std::int32_t first)
	{
		// How much tiles that don't follow each other as they do in the strip count, as if it was so much longer or shorter
		constexpr float OutOfOrder = 0.15f;
		// Pixels of a slope on both sides of a node for what is on it to be measured from the node, so another one doesn't move it
		constexpr float LeastAnchored = 80.0f;
		// The least a corner turns for groups of tiles to end there, how much of a group there has to be room for, and the most
		// they're stretched to be fitted
		constexpr float LeastCorner = 0.2f, LeastFitted = 0.6f, MostFitted = 1.2f;
		// How far from each other in the random order what is on two pieces next to each other begins
		constexpr std::int32_t GroupsApart = 11;
		std::int32_t count = std::int32_t(_segments.size()) - first;
		const Shape& shape = _shapes[std::size_t(_segments[std::size_t(first)].Shape)];
		const Material& material = GetMaterial(shape.Material);
		// With less detail the same tiles are needed again on a slope only if there are whole tiles for each cell
		bool isFull = (shape.Source->Detail == TerrainDetail::Full);
		auto getSegment = [&](std::int32_t i) -> Segment& { return _segments[std::size_t(first + PositiveModulo(i, count))]; };
		auto getLines = [](const Segment& segment) { return (segment.IsFlat ? segment.To.X - segment.From.X : segment.To.Y - segment.From.Y); };
		auto isNext = [&](const Segment& a, const Segment& b) { return (a.IsFlat == b.IsFlat && getLines(a) * getLines(b) > 0.0f); };
		auto getLength = [&](const Segment& segment) {
			float lines = std::abs(getLines(segment)), length = (segment.To - segment.From).Length();
			return (segment.IsStraight() ? lines : (isFull ? length : lines * std::max(std::round(length / lines), 1.0f)));
		};
		float area = 0.0f;
		for (std::int32_t i = 0; i < count; i++) {
			Vector2f from = getSegment(i).From - getSegment(0).From, to = getSegment(i).To - getSegment(0).From;
			area += from.X * to.Y - to.X * from.Y;
		}
		auto getSide = [&](const Segment& segment) {
			bool isAhead = (getLines(segment) * area > 0.0f);
			return (segment.IsFlat ? (isAhead ? TerrainMaterial::Top : TerrainMaterial::Bottom) : (isAhead ? TerrainMaterial::Right : TerrainMaterial::Left));
		};
		auto getAngle = [](const Segment& a, const Segment& b) {
			Vector2f u = a.To - a.From, v = b.To - b.From;
			return std::atan2(u.X * v.Y - u.Y * v.X, Vector2f::Dot(u, v));
		};
		// Around a corner there's more of the strip than right at the edge, as much as in the middle of what is on the outer side
		auto getCorner = [&](const Segment& a, const Segment& b) {
			float angle = getAngle(a, b);
			const Texture& strip = material.Strips[getSide(a)];
			std::int32_t thickness = (angle * area > 0.0f ? std::max<std::int32_t>(strip.UsualHeight, 0) : (strip.Depth > 0 ? strip.Depth : TurnedCut));
			return (isFull ? std::abs(angle) * float(thickness) * 0.5f : 0.0f);
		};

		std::int32_t start = 0;
		while (start < count && isNext(getSegment(start - 1), getSegment(start))) {
			start++;
		}
		for (std::int32_t begin = start, end; begin < start + count; begin = end) {
			for (end = begin + 1; end < start + count && isNext(getSegment(end - 1), getSegment(end)); end++) {
			}
			// All of one side, in the order of the lines, whichever way the outline goes
			std::int32_t length = end - begin;
			bool isAscending = (getLines(getSegment(begin)) > 0.0f);
			auto get = [&](std::int32_t i) -> Segment& { return getSegment(isAscending ? begin + i : end - 1 - i); };
			auto getStart = [&](std::int32_t i) {
				Vector2f position = (isAscending ? get(i).From : get(i).To);
				return (get(i).IsFlat ? position.X : position.Y);
			};
			auto getCornerBefore = [&](std::int32_t i) { return (i <= 0 ? 0.0f : (isAscending ? getCorner(get(i - 1), get(i)) : getCorner(get(i), get(i - 1)))); };
			auto lay = [&](std::int32_t from, std::int32_t to, float position, float scale, float jumpAt, float jumpBy) {
				for (std::int32_t i = from; i < to; i++) {
					Segment& segment = get(i);
					float all = getLength(segment) * scale;
					position += getCornerBefore(i) * scale;
					segment.Along = (isAscending ? position : position + all);
					segment.AlongScale = all / std::max(std::abs(getLines(segment)), 0.01f);
					segment.JumpAt = jumpAt;
					segment.JumpBy = jumpBy;
					position += all;
				}
			};
			const Texture& strip = material.Strips[getSide(get(0))];
			// What is on a short piece that hardly leans between two slopes is as deep as on them
			float leastDeep = 2.0f * (BesideSlope + (float(strip.Height - strip.Offset) - GetLeaningDepth(strip, 1.0f)) / DeeperBeside) + LeastDeep;
			auto isSlope = [&](std::int32_t i) { return ((get(i).To - get(i).From).Length() > std::abs(getLines(get(i))) * GetStretch(MostLean)); };
			for (std::int32_t i = 0, next; i < length; i = next) {
				float lines = 0.0f;
				for (next = i; next < length && !isSlope(next); next++) {
					lines += std::abs(getLines(get(next)));
				}
				for (std::int32_t j = i; j < next; j++) {
					get(j).IsLeaning = (i > 0 && next < length && lines < leastDeep);
				}
				if (next < length) {
					get(next++).IsLeaning = true;
				}
			}
			bool isLowest = (shape.Source->Detail == TerrainDetail::Lowest);
			for (std::int32_t i = 0; i < length; i++) {
				get(i).IsPlain = (isLowest && !get(i).IsStraight());
			}
			if (strip.Fitted > 0 && !isLowest && getSide(get(0)) == TerrainMaterial::Top) {
				// Whole groups of tiles are between the corners of it, so what they show isn't bent there, each has a half of the corner
				float group = float(strip.Fitted), least = group * LeastFitted, position = 0.0f;
				auto isCorner = [&](std::int32_t i) { return (std::abs(getAngle(get(i - 1), get(i))) >= LeastCorner); };
				auto isRoomFrom = [&](std::int32_t i) {
					float room = getLength(get(i));
					for (std::int32_t j = i + 1; j < length && room < least && !isCorner(j); j++) {
						room += getLength(get(j));
					}
					return (room >= least);
				};
				std::int32_t number = 0;
				for (std::int32_t i = 0, next; i < length; i = next) {
					float half = getCornerBefore(i) * 0.5f, all = half + getLength(get(i));
					for (next = i + 1; next < length && !(all >= least && isCorner(next) && isRoomFrom(next)); next++) {
						all += getCornerBefore(next) + getLength(get(next));
					}
					all += (next < length ? getCornerBefore(next) * 0.5f : 0.0f);
					// Rather more of them than any stretched one
					float groups = std::max(std::ceil(all / (group * MostFitted) - 0.001f), 1.0f), scale = groups * group / std::max(all, 1.0f);
					float firstGroup = (strip.Order.empty() ? 0.0f : float(number % RandomPeriod) * group);
					lay(i, next, position - half * scale, scale, position, position - firstGroup);
					position += groups * group;
					number += GroupsApart;
				}
				continue;
			}
			// Nodes on a slope with enough of it up to the nodes next to them are places as good as a straight piece
			auto isNodeAt = [&](std::int32_t i) { return (i > 0 && i < length && (isAscending ? get(i) : get(i - 1)).IsNode); };
			auto isAnchor = [&](std::int32_t i) {
				if (!isNodeAt(i) || get(i - 1).IsStraight() || get(i).IsStraight()) {
					return false;
				}
				for (std::int32_t step : { -1, 1 }) {
					float leaning = 0.0f;
					for (std::int32_t j = (step < 0 ? i - 1 : i); j >= 0 && j < length && leaning < LeastAnchored; j += step) {
						leaning += getLength(get(j));
						if (leaning < LeastAnchored && isNodeAt(step < 0 ? j : j + 1)) {
							return false;
						}
					}
					if (leaning < LeastAnchored) {
						return false;
					}
				}
				return true;
			};
			for (std::int32_t i = 0, next; i < length; i = next) {
				next = i + 1;
				if (get(i).IsStraight()) {
					get(i).Along = (get(i).IsFlat ? get(i).From.X : get(i).From.Y);
					continue;
				}
				// All that leans between two of them
				float all = getCornerBefore(i) + getLength(get(i)), lines = std::abs(getLines(get(i)));
				for (; next < length && !get(next).IsStraight() && !isAnchor(next); next++) {
					all += getCornerBefore(next) + getLength(get(next));
					lines += std::abs(getLines(get(next)));
				}
				float position = getStart(i), scale = 1.0f, jumpAt = 0.0f, jumpBy = 0.0f, last = (next < length && get(next).IsStraight() ? getCornerBefore(next) : 0.0f);
				if (next < length && i == 0) {
					position = getStart(next) - all - last;
				} else if (next < length) {
					// A whole number of tiles more than it has lines, so the straight ones have theirs on the cells
					all += last;
					float more = std::round((all - lines) / float(Size)) * float(Size);
					if (isFull) {
						float best = 1000.0f;
						for (float other = 0.0f; other < all - lines + float(Size); other += float(Size)) {
							bool isInOrder = (strip.GroupWidth > 0 || strip.Length <= 0 || std::int32_t(other) % strip.Length == 0);
							float difference = std::abs(std::log(all / std::max(lines + other, 1.0f))) + (isInOrder ? 0.0f : OutOfOrder);
							if (difference < best) {
								best = difference;
								more = other;
							}
						}
						scale = (lines + more) / std::max(all, 1.0f);
					}
					// The last tile of it is already the one the straight piece goes on with
					float group = float(std::max(strip.GroupWidth, Size));
					jumpAt = std::floor((position + lines + more) / group) * group;
					jumpBy = (jumpAt > position ? more : 0.0f);
				}
				lay(i, next, position, scale, jumpAt, jumpBy);
			}
		}
	}

	bool TerrainRaster::Segment::IsStraight() const
	{
		Vector2f direction = To - From;
		return (IsFlat ? std::abs(direction.Y) <= Straight * std::abs(direction.X) : std::abs(direction.X) <= Straight * std::abs(direction.Y));
	}

	std::int32_t TerrainRaster::GetAlong(std::int32_t segment, std::int32_t axis, std::int32_t position) const
	{
		const Segment& edge = _segments[std::size_t(segment)];
		float along = edge.Along + (float(position) + 0.5f - (axis == 0 ? edge.From.X : edge.From.Y)) * edge.AlongScale;
		return Floor(edge.GetAlong(along));
	}

	std::size_t TerrainRaster::GetAreaIndex(Vector2i cell) const
	{
		return std::size_t(cell.Y - _area.Y) * std::size_t(_area.W) + std::size_t(cell.X - _area.X);
	}

	bool TerrainRaster::PrepareSpans()
	{
		_area = Recti(0, 0, 0, 0);
		if (_ownSegmentCount == 0) {
			return false;
		}
		// Pixels from an edge within which anything of it can be seen, ground that was there can stay as it is below it too
		constexpr std::int32_t Nearly = 4;
		std::int32_t reach = KeptDepth + Nearly;
		// Lines along an edge all that is on it at a place depends on, it's cut for a whole cell, and it runs out where it ends,
		// with a tile there that depends on as much of the edge as two of it
		std::int32_t window = 3 * Size + Nearly;
		float steepest = 1.0f;
		for (const Shape& shape : _shapes) {
			const Material& material = GetMaterial(shape.Material);
			steepest = std::max({ steepest, material.MaxSlope, 1.0f / material.MaxSlope });
			for (const Texture& strip : material.Strips) {
				std::int32_t depth = strip.Height - strip.Offset, thickness = std::max(strip.Offset + std::int32_t(SlopeSink), depth);
				std::int32_t taper = (shape.Source->Blend > 0 ? GetTaperLength(shape.Source->Blend, strip.Height) : 0);
				reach = std::max(reach, thickness + Nearly);
				window = std::max(window, Size + std::max({ taper, std::int32_t(float(depth) / MitreSlope), thickness + std::int32_t(SlopeReach) }) + Nearly);
			}
			for (const SmallVector<Decoration, 0>& list : material.Decorations) {
				for (const Decoration& decoration : list) {
					if (shape.Source->Decorations > 0) {
						// It depends on the ground all along it, which can be a little higher or lower than it is, and whether there's a
						// corner under it on how far the end is
						std::int32_t offset = material.Strips[decoration.IsHanging ? TerrainMaterial::Bottom : TerrainMaterial::Top].Offset;
						reach = std::max({ reach, decoration.Image.Width + 3 * Size, decoration.Image.Height + offset + 2 * MaxDecorationSlope + Size });
					}
				}
			}
		}
		_reach = reach;
		_window = window;
		std::int32_t reachCells = reach / Size + 1;

		Vector2f min = _segments[0].From, max = min;
		for (std::int32_t i = 0; i < _ownSegmentCount; i++) {
			const Segment& segment = _segments[std::size_t(i)];
			min = Vector2f(std::min({ min.X, segment.From.X, segment.To.X }), std::min({ min.Y, segment.From.Y, segment.To.Y }));
			max = Vector2f(std::max({ max.X, segment.From.X, segment.To.X }), std::max({ max.Y, segment.From.Y, segment.To.Y }));
		}
		std::int32_t x1 = std::max<std::int32_t>(FloorDivide(Floor(min.X), Size) - reachCells, 0), x2 = std::min<std::int32_t>(FloorDivide(Floor(max.X), Size) + reachCells, _layer->GetWidth() - 1);
		std::int32_t y1 = std::max<std::int32_t>(FloorDivide(Floor(min.Y), Size) - reachCells, 0), y2 = std::min<std::int32_t>(FloorDivide(Floor(max.Y), Size) + reachCells, _layer->GetHeight() - 1);
		if (x1 > x2 || y1 > y2) {
			return false;
		}
		_area = Recti(x1, y1, x2 - x1 + 1, y2 - y1 + 1);
		// Something that changed beside an edge moves what is on it as far along it, wherever that goes
		_reachCells = 2 * reachCells + std::int32_t(float(window) * std::min(steepest, MostStretched)) / Size + 1;
		_previousOfArea.clear();
		_previousOfArea.resize(std::size_t(_area.W) * std::size_t(_area.H), nullptr);
		// Edges can be followed a little out of it
		constexpr std::int32_t Around = 4;
		_firstSpans[0] = x1 - Around;
		_firstSpans[1] = y1 - Around;
		for (std::int32_t axis = 0; axis < 2; axis++) {
			_farSpans[axis].clear();
			_spans[axis].clear();
			_spans[axis].resize(std::size_t((axis == 0 ? _area.W : _area.H) + 2 * Around));
		}
		return true;
	}

	void TerrainRaster::MarkCells()
	{
		if (!PrepareSpans()) {
			return;
		}
		std::int32_t reach = _reach, window = _window, x1 = _area.X, y1 = _area.Y, x2 = _area.X + _area.W - 1, y2 = _area.Y + _area.H - 1;
		_signatures.resize(std::size_t(_area.W) * std::size_t(_area.H), 0);
		_isNearEdge.resize(_signatures.size(), false);

		// What is on an edge depends on the edge as far as the window, and on what is on other edges near it, each of them depends
		// on its own window
		std::size_t count = _segments.size();
		SmallVector<std::uint64_t, 0> own, around, near;
		SmallVector<float, 0> lines;
		own.reserve(count);
		around.resize(count, 0);
		near.resize(count, 0);
		for (const Segment& segment : _segments) {
			std::uint64_t hash = Mix(Mix(Mix(_shapes[std::size_t(segment.Shape)].Hash, segment.From), segment.To), segment.Style);
			// All of the edge can move what is on it there
			// Only the place in the strip matters, not what is on the edge before it
			float to = segment.Along + (segment.IsFlat ? segment.To.X - segment.From.X : segment.To.Y - segment.From.Y) * segment.AlongScale;
			bool isPast = (std::min(segment.Along, to) >= segment.JumpAt);
			hash = Mix(Mix(Mix(hash, segment.GetAlong(segment.Along)), segment.AlongScale), (segment.IsLeaning ? 1 : 0) + (segment.IsPlain ? 2 : 0));
			own.push_back(isPast ? hash : Mix(Mix(hash, segment.JumpAt), segment.JumpBy));
			lines.push_back(std::abs(segment.IsFlat ? segment.To.X - segment.From.X : segment.To.Y - segment.From.Y));
		}
		auto addAround = [&](const SmallVectorImpl<std::uint64_t>& source, SmallVectorImpl<std::uint64_t>& target) {
			for (std::int32_t first = 0; first < std::int32_t(count); first = _segments[std::size_t(first)].End) {
				// Sums of those before each one, going around the polygon once more on both sides
				std::int32_t length = _segments[std::size_t(first)].End - first, from = 0, to = 0;
				SmallVector<std::uint64_t, 0> sums;
				SmallVector<float, 0> positions;
				sums.push_back(0);
				positions.push_back(0.0f);
				for (std::int32_t i = 0; i < 3 * length; i++) {
					std::size_t segment = std::size_t(first + i % length);
					sums.push_back(sums.back() + source[segment]);
					positions.push_back(positions.back() + lines[segment]);
				}
				for (std::int32_t i = length; i < 2 * length; i++) {
					while (positions[std::size_t(from + 1)] < positions[std::size_t(i)] - float(window) || i - from >= length) {
						from++;
					}
					while (to < 3 * length && (to <= i || positions[std::size_t(to)] < positions[std::size_t(i + 1)] + float(window)) && to - i <= length) {
						to++;
					}
					target[std::size_t(first + i - length)] = Mix(0, sums[std::size_t(to)] - sums[std::size_t(from)]);
				}
			}
		};
		// Whether two segments are on the same side of the same polygon, what is on it is known by the window
		auto isSameSide = [](const Segment& a, const Segment& b) {
			return (a.Polygon == b.Polygon && a.IsFlat == b.IsFlat && (a.IsFlat ? a.To.X > a.From.X : a.To.Y > a.From.Y) == (b.IsFlat ? b.To.X > b.From.X : b.To.Y > b.From.Y));
		};
		// `isAdded` to take them away again
		auto mark = [&](const SmallVectorImpl<std::uint64_t>& hashes, SmallVectorImpl<std::uint64_t>& cells, std::size_t first, std::size_t end, bool isAdded) {
			auto getCells = [&](const Segment& segment) {
				std::int32_t cx1 = FloorDivide(Floor(std::min(segment.From.X, segment.To.X)) - reach, Size), cx2 = FloorDivide(Floor(std::max(segment.From.X, segment.To.X)) + reach, Size);
				std::int32_t cy1 = FloorDivide(Floor(std::min(segment.From.Y, segment.To.Y)) - reach, Size), cy2 = FloorDivide(Floor(std::max(segment.From.Y, segment.To.Y)) + reach, Size);
				return Recti(cx1, cy1, cx2 - cx1 + 1, cy2 - cy1 + 1);
			};
			// Pieces next to each other in the same cells are taken at once, there are many of them along a curve
			for (std::size_t i = first; i < end; ) {
				Recti area = getCells(_segments[i]);
				std::uint64_t hash = 0;
				std::size_t next = i;
				for (; next < end && isSameSide(_segments[next], _segments[i]); next++) {
					Recti other = getCells(_segments[next]);
					if (other.X != area.X || other.Y != area.Y || other.W != area.W || other.H != area.H) {
						break;
					}
					hash = Mix(hash, hashes[next]);
				}
				// A long one that isn't straight along the cells is only near some of them
				Vector2f from = _segments[i].From, to = _segments[next - 1].To, direction = to - from;
				bool isLong = (next == i + 1 && std::min(area.W, area.H) > 2 * (reach / Size + 1) + 2);
				float length = std::max(direction.Length(), 1.0f), farthest = float(reach) + float(Size) * 0.71f;
				i = next;
				hash |= 1;
				for (std::int32_t cy = std::max(area.Y, y1); cy < area.Y + area.H && cy <= y2; cy++) {
					for (std::int32_t cx = std::max(area.X, x1); cx < area.X + area.W && cx <= x2; cx++) {
						if (isLong) {
							Vector2f middle((float(cx) + 0.5f) * float(Size) - from.X, (float(cy) + 0.5f) * float(Size) - from.Y);
							if (std::abs(middle.X * direction.Y - middle.Y * direction.X) > farthest * 1.5f * length) {
								continue;
							}
						}
						cells[GetAreaIndex(Vector2i(cx, cy))] += (isAdded ? hash : 0 - hash);
					}
				}
			}
		};
		addAround(own, around);
		{
			SmallVector<std::uint64_t, 0> cells;
			cells.resize(_signatures.size(), 0);
			mark(around, cells, 0, count, true);
			for (std::size_t first = 0, end; first < count; first = end) {
				for (end = first + 1; end < count && isSameSide(_segments[first], _segments[end]); end++) {
				}
				mark(around, cells, first, end, false);
				for (std::size_t i = first; i < end; i++) {
					const Segment& segment = _segments[i];
					Vector2f direction = segment.To - segment.From;
					std::int32_t steps = std::int32_t(std::max(std::abs(direction.X), std::abs(direction.Y))) / Size + 1, last = -1;
					near[i] = own[i];
					for (std::int32_t step = 0; step <= steps; step++) {
						Vector2f position = segment.From + direction * (float(step) / float(steps));
						Vector2i cell(FloorDivide(Floor(position.X), Size), FloorDivide(Floor(position.Y), Size));
						if (cell.X >= x1 && cell.Y >= y1 && cell.X <= x2 && cell.Y <= y2) {
							std::int32_t index = std::int32_t(GetAreaIndex(cell));
							near[i] = (index != last ? Mix(near[i], cells[std::size_t(index)]) : near[i]);
							last = index;
						}
					}
				}
				mark(around, cells, first, end, true);
			}
		}
		addAround(near, around);
		mark(around, _signatures, 0, std::size_t(_ownSegmentCount), true);
		for (std::size_t i = 0; i < _signatures.size(); i++) {
			_isNearEdge[i] = (_signatures[i] != 0);
		}
		if (std::size_t(_ownSegmentCount) == count) {
			return;
		}
		// The ground laid by hand only changes cells it's drawn in, or those the shapes reach
		mark(around, _signatures, std::size_t(_ownSegmentCount), count, true);
		for (std::int32_t y = y1; y <= y2; y++) {
			for (std::int32_t x = x1; x <= x2; x++) {
				std::size_t i = GetAreaIndex(Vector2i(x, y));
				const PreviousTile& previous = GetPreviousTile(Vector2i(x, y));
				if (previous.IsGroundDrawn) {
					_signatures[i] += (Mix(Mix(0x5851F42D4C957F2Dull, previous.Ground), previous.Tile) | 1);
					_isNearEdge[i] = true;
				} else if (!_isNearEdge[i]) {
					_signatures[i] = 0;
				}
			}
		}
	}

	void TerrainRaster::MarkChanged(Vector2i cell)
	{
		// An edge that ends beside it is drawn otherwise as far as edges reach, also around a layer that repeats
		std::uint64_t hash = (Mix(0x9E3779B97F4A7C15ull, cell) | 1);
		for (std::int32_t dy = -_reachCells; dy <= _reachCells; dy++) {
			for (std::int32_t dx = -_reachCells; dx <= _reachCells; dx++) {
				Vector2i other(cell.X + dx, cell.Y + dy);
				other.X = (_repeatX ? PositiveModulo(other.X, _layer->GetWidth()) : other.X);
				other.Y = (_repeatY ? PositiveModulo(other.Y, _layer->GetHeight()) : other.Y);
				if (other.X >= _area.X && other.Y >= _area.Y && other.X < _area.X + _area.W && other.Y < _area.Y + _area.H && _isNearEdge[GetAreaIndex(other)]) {
					_signatures[GetAreaIndex(other)] += hash;
				}
			}
		}
	}

	TerrainRaster::PreviousTile& TerrainRaster::GetPreviousTile(Vector2i cell)
	{
		bool isInArea = (cell.X >= _area.X && cell.Y >= _area.Y && cell.X < _area.X + _area.W && cell.Y < _area.Y + _area.H);
		if (isInArea && _previousOfArea[GetAreaIndex(cell)] != nullptr) {
			return *_previousOfArea[GetAreaIndex(cell)];
		}
		auto [it, isNew] = _previous.try_emplace(ToCellKey(cell));
		PreviousTile& previous = it->second;
		if (isInArea) {
			_previousOfArea[GetAreaIndex(cell)] = &previous;
		}
		if (isNew) {
			previous.Tile = _getPrevious(cell);
			// A tile drawn with a modifier can't be drawn into another one, it's replaced
			bool isDrawn = ((previous.Tile.Flags & Formats::TileRecord::ModifierMask) == 0);
			previous.Image = (isDrawn ? _tiles.Get(previous.Tile) : nullptr);
			previous.Adjusted = previous.Image;
			previous.IsAdjusted = (previous.Image == nullptr);
			previous.Ground = -1;
			previous.IsGroundDrawn = previous.IsInside = false;
			previous.InsideOf = nullptr;
			previous.IsPlain = -1;
		}
		return previous;
	}

	std::int32_t TerrainRaster::GetGroundSides(std::int32_t materialIndex, const TileRef& tile)
	{
		constexpr std::uint8_t FlipX = Formats::TileRecord::FlipX, FlipY = Formats::TileRecord::FlipY;
		Material& material = GetMaterial(materialIndex);
		if (material.Ground.empty() || tile.IsEmpty()) {
			return -1;
		}

		// The levels don't have to have it flipped the same way
		for (std::uint8_t flips : { std::uint8_t(0), FlipX, FlipY, std::uint8_t(FlipX | FlipY) }) {
			TileRef other = tile;
			other.Flags ^= flips;
			auto it = material.Ground.find(ToTileKey(other));
			if (it != material.Ground.end()) {
				std::uint8_t sides = it->second;
				sides = ((flips & FlipX) != 0 ? SwapSides(sides, TerrainMaterial::Left, TerrainMaterial::Right) : sides);
				return ((flips & FlipY) != 0 ? SwapSides(sides, TerrainMaterial::Top, TerrainMaterial::Bottom) : sides);
			}
		}
		// The same ground without collision, as a wall that hides a way through it
		const TerrainImage* image = _tiles.Get(tile);
		if (image == nullptr || std::find(std::begin(image->Solid), std::end(image->Solid), std::uint8_t(1)) != std::end(image->Solid)) {
			return -1;
		}
		if (!material.HasLooks) {
			material.HasLooks = true;
			for (const TerrainGroundTile& ground : material.Source.Ground) {
				if (const TerrainImage* known = _tiles.Get(ground.Tile)) {
					material.Looks.emplace(xxHash3(known->Pixels, sizeof(known->Pixels), known->TrueColor ? 1 : 0), ground.Sides);
				}
			}
		}
		auto it = material.Looks.find(xxHash3(image->Pixels, sizeof(image->Pixels), image->TrueColor ? 1 : 0));
		return (it != material.Looks.end() ? it->second : -1);
	}

	const TerrainImage* TerrainRaster::GetAdjustedImage(Vector2i cell)
	{
		PreviousTile& previous = GetPreviousTile(cell);
		if (previous.IsAdjusted) {
			return previous.Adjusted;
		}
		previous.IsAdjusted = true;
		if (previous.Ground >= 0) {
			if (previous.IsGroundDrawn) {
				KeepBehindGround(cell, previous);
			}
			return previous.Adjusted;
		}
		// What of its sides the shapes touch, or cover the last pixels at, those of the first material it's the ground of
		std::uint32_t touched[TerrainMaterial::SideCount] = {};
		// Rows beside it on the left and on the right, from InnerReach above it to as many below it
		std::uint64_t beside[2] = {};
		std::int32_t material = -1, sides = -1, other = -1;
		const Span& span = GetShapes(0, cell.X);
		std::int32_t top = cell.Y * Size;
		for (std::int32_t line = 0; line < Size + 2; line++) {
			for (const Run& run : span.Lines[line].Shapes) {
				if (run.From > top + Size + InnerReach || run.To < top - InnerReach || run.From >= run.To) {
					continue;
				}
				std::int32_t owner = _shapes[run.Owner].Material;
				if (material < 0) {
					if (owner == other) {
						continue;
					}
					sides = GetGroundSides(owner, previous.Tile);
					if (sides <= 0) {
						other = owner;
						continue;
					}
					material = owner;
				} else if (owner != material) {
					continue;
				}
				if (line == 0 || line == Size + 1) {
					std::int32_t first = std::clamp<std::int32_t>(run.From - top + InnerReach, 0, 63), last = std::clamp<std::int32_t>(run.To - top + InnerReach, 0, 63);
					beside[line == 0 ? 0 : 1] |= ((std::uint64_t(1) << last) - 1) & ~((std::uint64_t(1) << first) - 1);
				}
				std::int32_t from = std::clamp<std::int32_t>(run.From - top, 0, Size), to = std::clamp<std::int32_t>(run.To - top, 0, Size);
				if (from < to && (line <= 1 || line >= Size)) {
					std::uint32_t rows = std::uint32_t(((std::uint64_t(1) << (to - from)) - 1) << from);
					touched[line <= 1 ? TerrainMaterial::Left : TerrainMaterial::Right] |= rows;
				}
				if (line >= 1 && line <= Size) {
					std::uint32_t column = 1u << (line - 1);
					touched[TerrainMaterial::Top] |= (run.From <= top && run.To > top - 1 ? column : 0);
					touched[TerrainMaterial::Bottom] |= (run.From <= top + Size && run.To > top + Size - 1 ? column : 0);
				}
			}
		}
		if (material >= 0) {
			AdjustTile(cell, material, std::uint8_t(sides), touched, previous);
			FillHoles(cell, material, std::uint8_t(sides), beside, previous);
		}
		return previous.Adjusted;
	}

	void TerrainRaster::KeepBehindGround(Vector2i cell, PreviousTile& previous)
	{
		// Pixels around the solid ones that are seen in the other word of a row
		constexpr std::int32_t Beside = Size / 2;
		const Material& material = GetMaterial(previous.Ground);
		GroundPart part;
		if (!FindPart(material, previous.Tile, part) || !part.IsEdge) {
			return;
		}
		const TerrainImage& image = *previous.Image;
		previous.Adjusted = nullptr;
		bool isClipped = false, isOutside = (part.Side >= 0 && part.Row >= 0 && part.Row < material.Source.Strips[part.Side].Offset / Size);
		std::int32_t reach = 0;
		for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
			if (part.Side == side || (part.Sides & (1 << side)) != 0) {
				const Texture& strip = material.Strips[side];
				isClipped |= material.Source.Strips[side].IsClipped;
				for (std::int16_t height : strip.Heights) {
					reach = std::max<std::int32_t>(reach, std::min<std::int32_t>(height, Size));
				}
			}
		}
		if (isOutside && !isClipped) {
			// All of it is what sticks out of the edge
			return;
		}
		// What sticks out of the edge is drawn again with it, so only what is farther from anything solid
		std::uint64_t rows[2 * Size] = {}, around[Size] = {};
		for (std::int32_t dy = -1; dy <= 1 && !isClipped; dy++) {
			for (std::int32_t dx = -1; dx <= 1; dx++) {
				const TerrainImage* beside = (_layer->Contains(cell.X + dx, cell.Y + dy) ? GetPreviousImage(cell + Vector2i(dx, dy)) : nullptr);
				for (std::int32_t y = std::max<std::int32_t>(-Beside - dy * Size, 0); y < std::min<std::int32_t>(Size + Beside - dy * Size, Size) && beside != nullptr; y++) {
					for (std::int32_t x = std::max<std::int32_t>(-Beside - dx * Size, 0); x < std::min<std::int32_t>(Size + Beside - dx * Size, Size); x++) {
						rows[y + dy * Size + Beside] |= std::uint64_t(beside->Solid[y * Size + x] != 0 ? 1 : 0) << (x + dx * Size + Beside);
					}
				}
			}
		}
		reach = std::min(reach + 2, Beside);
		for (std::int32_t y = 0; y < Size && !isClipped; y++) {
			std::uint64_t near = 0;
			for (std::int32_t i = y + Beside - reach; i <= y + Beside + reach && i < 2 * Size; i++) {
				near |= rows[i];
			}
			for (std::int32_t i = 0; i <= reach; i++) {
				around[y] |= (near << i) | (near >> i);
			}
		}
		// A wall behind it that's painted into the tile goes on in the one above
		const TerrainImage* above = (_layer->Contains(cell.X, cell.Y - 1) ? GetPreviousImage(cell - Vector2i(0, 1)) : nullptr);
		bool isPainted[Size];
		for (std::int32_t x = 0; x < Size; x++) {
			isPainted[x] = (above != nullptr && above->Pixels[(Size - 1) * Size + x] != 0 && above->Solid[(Size - 1) * Size + x] == 0);
		}
		auto behind = std::make_unique<TerrainImage>(image);
		bool any = false;
		for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
			isPainted[i % Size] &= (image.Solid[i] == 0 && image.Pixels[i] != 0);
			bool isKept = (image.Solid[i] == 0 && (isPainted[i % Size] || ((around[i / Size] >> (i % Size + Beside)) & 1) == 0));
			behind->Pixels[i] = (isKept ? image.Pixels[i] : 0);
			behind->Solid[i] = 0;
			any |= (behind->Pixels[i] != 0);
		}
		if (any) {
			previous.Drawn = Death::move(behind);
			previous.Adjusted = previous.Drawn.get();
		}
	}

	void TerrainRaster::AdjustJoints(const TerrainImage& image, const TerrainImage& other, std::uint32_t lines, bool isColumn, std::uint8_t (&isReplaced)[TerrainImage::PixelCount]) const
	{
		// Pixels the tile that was there can go on for where the other one is already
		constexpr std::int32_t MaxReach = 12;
		constexpr std::uint32_t Impossible = UINT32_MAX / 4;
		if (lines == 0 || lines == ~0u) {
			return;
		}
		Texture textures[2];
		for (std::int32_t i = 0; i < 2; i++) {
			const TerrainImage& source = (i == 0 ? image : other);
			textures[i].Width = textures[i].Height = Size;
			textures[i].TrueColor = source.TrueColor;
			textures[i].Pixels.append(std::begin(source.Pixels), std::end(source.Pixels));
			FindCracks(textures[i]);
		}
		auto isTaken = [lines](std::int32_t line) { return (line >= 0 && line < Size && ((lines >> line) & 1) != 0); };
		for (std::int32_t start = 0; start < Size; start++) {
			for (std::int32_t direction : { 1, -1 }) {
				if (!isTaken(start) || start - direction < 0 || start - direction >= Size || isTaken(start - direction)) {
					continue;
				}
				std::int32_t reach = 0;
				while (reach < MaxReach && isTaken(start + reach * direction)) {
					reach++;
				}
				// The path along which the pixels on both sides differ the least, `reach` pixels wide
				std::uint32_t costs[Size][MaxReach], joints[Size][MaxReach];
				std::int8_t steps[Size][MaxReach];
				auto toPixel = [&](std::int32_t along, std::int32_t i) {
					std::int32_t line = start + i * direction;
					return (isColumn ? along * Size + line : line * Size + along);
				};
				for (std::int32_t along = 0; along < Size; along++) {
					for (std::int32_t i = 0; i < reach; i++) {
						std::int32_t pixel = toPixel(along, i);
						Sample over = { textures[0].Pixels[pixel], textures[0].TrueColor, textures[0].Cracks[pixel] != 0, false };
						Sample under = { textures[1].Pixels[pixel], textures[1].TrueColor, textures[1].Cracks[pixel] != 0, false };
						joints[along][i] = GetJointCost(under, over, true);
						costs[along][i] = (along == 0 ? joints[along][i] : Impossible);
						steps[along][i] = 0;
						for (std::int32_t side : { -1, 1 }) {
							std::uint32_t across = 0;
							for (std::int32_t step = 0; step <= MaxCutStep && i + step * side >= 0 && i + step * side < reach && along > 0; step++) {
								across += (step > 0 ? joints[along][i] / 2 + CutStepCost : 0);
								std::uint32_t cost = costs[along - 1][i + step * side] + across + joints[along][i];
								if (cost < costs[along][i]) {
									costs[along][i] = cost;
									steps[along][i] = std::int8_t(step * side);
								}
							}
						}
					}
				}
				std::int32_t i = std::int32_t(std::min_element(costs[Size - 1], costs[Size - 1] + reach) - costs[Size - 1]);
				for (std::int32_t along = Size - 1; along >= 0; along--) {
					for (std::int32_t j = 0; j < i; j++) {
						isReplaced[toPixel(along, j)] = 0;
					}
					i += steps[along][i];
				}
			}
		}
	}

	bool TerrainRaster::AdjustTile(Vector2i cell, std::int32_t materialIndex, std::uint8_t sides, const std::uint32_t (&touched)[TerrainMaterial::SideCount], PreviousTile& previous)
	{
		// Fewer lines than that only graze it
		constexpr std::int32_t MinTouched = 4;
		// Most lines of a side it goes on from whose collision can be otherwise in another tile
		constexpr std::int32_t MaxDifferent = 4;
		// How many more lines have to be the same for another tile than one the terrain is drawn with
		constexpr std::int32_t OtherTilePenalty = 12;
		// Columns of the end of the surface that are drawn beside a wall, and how many of them are inside of it
		constexpr std::int32_t EndWidth = 10, EndDepth = 5;
		const Material& material = GetMaterial(materialIndex);
		const TerrainImage& image = *previous.Image;
		std::uint8_t left = sides;
		std::uint32_t lines[TerrainMaterial::SideCount] = {};
		for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
			std::int32_t count = 0;
			for (std::uint32_t bits = touched[side]; bits != 0; bits &= bits - 1) {
				count++;
			}
			if ((sides & (1 << side)) != 0 && count >= MinTouched) {
				lines[side] = touched[side];
				left &= ~(1 << side);
			}
		}
		if (left == sides) {
			return false;
		}
		for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
			if (material.Strips[side].IsEmpty()) {
				// The ground has no graphics of its own there, so it ends with the inside
				left &= ~(1 << side);
			}
		}

		// The same piece of ground without the sides it doesn't end on anymore, the other sides have to go on as they did
		const TerrainImage* other = nullptr;
		TileRef otherTile = {};
		if (left != 0) {
			std::int32_t bestDifference = INT32_MAX;
			auto tryTile = [&](const TileRef& tile, std::int32_t penalty) {
				const TerrainImage* candidate = _tiles.Get(tile);
				if (candidate == nullptr) {
					return;
				}
				std::int32_t total = penalty;
				for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
					bool isTouched = (((sides & ~left) & (1 << side)) != 0);
					if (!isTouched && (left & (1 << side)) != 0) {
						continue;
					}
					std::int32_t difference = 0;
					for (std::int32_t along = 0; along < Size; along++) {
						bool isSolid = (candidate->Solid[GetPixelAt(side, along)] != 0);
						difference += (isSolid != (isTouched ? ((lines[side] >> along) & 1) != 0 : image.Solid[GetPixelAt(side, along)] != 0) ? 1 : 0);
					}
					if (!isTouched && difference > MaxDifferent) {
						return;
					}
					total += (isTouched ? difference : difference * 4);
				}
				if (total < bestDifference) {
					bestDifference = total;
					other = candidate;
					otherTile = tile;
				}
			};
			// Those the terrain is drawn with first, then those used the most
			for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
				const TerrainStrip& strip = material.Source.Strips[side];
				if (left == (1 << side) && !strip.IsEmpty()) {
					std::int32_t start = PositiveModulo(side >= TerrainMaterial::Left ? cell.Y : cell.X, strip.Length), first = material.Strips[side].GetOuterRows() / Size * strip.Length;
					for (std::int32_t i = 0; i < strip.Length; i++) {
						tryTile(strip.Tiles[std::size_t(first + (start + i) % strip.Length)], i);
					}
				}
			}
			for (const TerrainGroundTile& ground : material.Source.Ground) {
				if (ground.Sides == left) {
					tryTile(ground.Tile, OtherTilePenalty);
				}
			}
			if (other == nullptr) {
				return false;
			}
		}

		// The corner above the surface, or below the ceiling, goes with the rows at it
		for (std::int32_t side : { TerrainMaterial::Left, TerrainMaterial::Right }) {
			if (lines[side] == 0 || other == nullptr) {
				continue;
			}
			std::int32_t first = 0, last = Size - 1;
			while (first < Size - 1 && other->Solid[GetPixelAt(side, first)] == 0) {
				first++;
			}
			while (last > 0 && other->Solid[GetPixelAt(side, last)] == 0) {
				last--;
			}
			// What sticks out of the surface beside it is next to it too
			std::int32_t overhang = std::min(material.Strips[TerrainMaterial::Top].Offset % Size + 2, Size - 1);
			for (std::int32_t i = 0; i < overhang; i++) {
				lines[side] |= (lines[side] & (~lines[side] << 1)) >> 1;
			}
			for (std::int32_t near = 0; near <= 2; near++) {
				if (first + near < Size && ((lines[side] >> (first + near)) & 1) != 0) {
					lines[side] |= (1u << (first + near)) - 1;
				}
				if (last - near >= 0 && ((lines[side] >> (last - near)) & 1) != 0) {
					lines[side] |= ~((1u << (last - near)) - 1);
				}
			}
		}

		// All of it as it would be, then only what is touched is taken from it
		TerrainImage replacement = (other != nullptr ? *other : image);
		if (other == nullptr) {
			replacement.TrueColor = material.Fill.TrueColor;
			for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
				replacement.Pixels[i] = GetInside(material, cell.X * Size + i % Size, cell.Y * Size + i / Size).Pixel;
				replacement.Solid[i] = 1;
			}
		}
		previous.Drawn = std::make_unique<TerrainImage>(image);
		TerrainImage& drawn = *previous.Drawn;
		if (replacement.TrueColor != drawn.TrueColor) {
			(drawn.TrueColor ? replacement : drawn).MakeTrueColor(_tiles.GetPalette());
		}
		std::uint32_t columns = (lines[TerrainMaterial::Top] | lines[TerrainMaterial::Bottom]), rows = (lines[TerrainMaterial::Left] | lines[TerrainMaterial::Right]);
		std::uint8_t isReplaced[TerrainImage::PixelCount];
		for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
			isReplaced[i] = std::uint8_t(((columns >> (i % Size)) & 1) | ((rows >> (i / Size)) & 1));
		}
		if (rows == 0) {
			AdjustJoints(drawn, replacement, columns, true, isReplaced);
		} else if (columns == 0) {
			AdjustJoints(drawn, replacement, rows, false, isReplaced);
		}
		bool hasCollision = (std::find(std::begin(image.Solid), std::end(image.Solid), std::uint8_t(1)) != std::end(image.Solid));
		for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
			// Nothing of the end of the tile stays open where the terrain goes on
			bool isTouched = (((columns >> (i % Size)) & 1) != 0 || ((rows >> (i / Size)) & 1) != 0);
			if (isTouched && drawn.Pixels[i] == 0 && replacement.Pixels[i] != 0) {
				isReplaced[i] = 1;
			}
		}
		// What grows on the surface ends beside a wall as it does at the end of a platform
		const Texture& surface = material.Strips[TerrainMaterial::Top];
		for (std::int32_t end : { 1, 0 }) {
			const Texture& tile = material.Corners[TerrainMaterial::TopLeft + end];
			if ((sides & (1 << TerrainMaterial::Top)) == 0 || lines[TerrainMaterial::Top] == 0 || tile.IsEmpty() || tile.TrueColor != drawn.TrueColor || surface.Least <= MinCut) {
				continue;
			}
			for (std::int32_t x = 1; x < Size; x++) {
				// The first column that's touched after one that isn't, or the last one before
				bool isEnd = (end != 0 ? ((columns >> x) & 1) != 0 && ((columns >> (x - 1)) & 1) == 0 : ((columns >> x) & 1) == 0 && ((columns >> (x - 1)) & 1) != 0);
				for (std::int32_t v = 0; v < std::min(surface.Offset % Size + surface.Least, Size) && isEnd; v++) {
					for (std::int32_t u = 0; u < EndWidth; u++) {
						// From the end, which is a little inside of the wall
						std::int32_t at = (end != 0 ? x + EndDepth - 1 - u : x - EndDepth + u), pixel = v * Size + at;
						if (at < 0 || at >= Size) {
							continue;
						}
						std::uint32_t seen = tile.Pixels[std::size_t(surface.GetOuterRows() + v) * std::size_t(Size) + std::size_t(end != 0 ? Size - 1 - u : u)];
						if (seen != 0) {
							drawn.Pixels[pixel] = seen;
							isReplaced[pixel] = 0;
						} else if (((columns >> at) & 1) != 0) {
							isReplaced[pixel] = 1;
						}
					}
					// Nothing of it is behind its end
					for (std::int32_t at = (end != 0 ? x + EndDepth : x - EndDepth - 1); at >= 0 && at < Size && ((columns >> at) & 1) != 0; at += (end != 0 ? 1 : -1)) {
						isReplaced[v * Size + at] = 1;
					}
				}
			}
		}
		std::uint8_t weights[Size][Size];
		GetWeights(isReplaced, GetSeam(TerrainShape::DefaultBlend), weights);
		for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
			std::int32_t weight = weights[i / Size][i % Size];
			Sample was = { drawn.Pixels[i], drawn.TrueColor, false, drawn.Pixels[i] == 0 }, becomes = { replacement.Pixels[i], replacement.TrueColor, false, replacement.Pixels[i] == 0 };
			if (was.IsGap || becomes.IsGap) {
				drawn.Pixels[i] = (isReplaced[i] != 0 ? replacement : drawn).Pixels[i];
			} else {
				drawn.Pixels[i] = MixColors(material, was, becomes, weight, !drawn.TrueColor).Pixel;
			}
			if (hasCollision && replacement.Solid[i] != 0 && (((columns >> (i % Size)) & 1) != 0 || ((rows >> (i / Size)) & 1) != 0)) {
				drawn.Solid[i] = 1;
			}
		}
		if (drawn == image) {
			previous.Drawn = nullptr;
			return false;
		}
		if (other != nullptr && drawn == *other) {
			// All of it is that tile, so none has to be made
			_materialTiles.emplace(drawn.GetHash(), otherTile);
		}
		previous.Adjusted = previous.Drawn.get();
		return true;
	}

	void TerrainRaster::FillHoles(Vector2i cell, std::int32_t materialIndex, std::uint8_t sides, const std::uint64_t (&beside)[2], PreviousTile& previous)
	{
		const Material& material = GetMaterial(materialIndex);
		const TerrainImage& image = *previous.Adjusted;
		if (!image.TrueColor && material.Fill.TrueColor) {
			return;
		}
		// As the outline of the terrain does, the one of the ground comes closer to the corner between them
		std::unique_ptr<TerrainImage> filled;
		for (std::int32_t i = 0; i < 2; i++) {
			std::int32_t side = (i == 0 ? TerrainMaterial::Left : TerrainMaterial::Right);
			for (std::int32_t y = 0; y < Size && (sides & (1 << side)) != 0 && beside[i] != 0; y++) {
				std::int32_t distance = 0;
				while (distance < InnerReach && ((beside[i] >> (y + InnerReach - distance)) & 1) == 0 && (y + InnerReach + distance > 63 || ((beside[i] >> (y + InnerReach + distance)) & 1) == 0)) {
					distance++;
				}
				if (distance == 0 || distance >= InnerReach) {
					continue;
				}
				// Only what the ground begins behind, not above it or below it
				std::int32_t first = 0;
				while (first < Size / 2 && image.Pixels[GetPixelAcross(side, first, y)] == 0) {
					first++;
				}
				for (std::int32_t depth = distance / 2; depth < first && first < Size / 2; depth++) {
					if (filled == nullptr) {
						filled = std::make_unique<TerrainImage>(image);
					}
					std::int32_t pixel = GetPixelAcross(side, depth, y);
					std::uint32_t inside = GetInside(material, cell.X * Size + pixel % Size, cell.Y * Size + y).Pixel;
					filled->Pixels[pixel] = (image.TrueColor && !material.Fill.TrueColor ? (_tiles.GetPalette()[inside & 0xFF] | 0xFF000000u) : inside);
				}
			}
		}
		if (filled != nullptr) {
			previous.Drawn = Death::move(filled);
			previous.Adjusted = previous.Drawn.get();
		}
	}

	bool TerrainRaster::FindPixel(std::int32_t x, std::int32_t y, Vector2i& cell, std::int32_t& pixel) const
	{
		std::int32_t width = _layer->GetWidth() * Size, height = _layer->GetHeight() * Size;
		if (_repeatX) {
			x = PositiveModulo(x, width);
		}
		if (_repeatY) {
			y = PositiveModulo(y, height);
		}
		if (x < 0 || y < 0 || x >= width || y >= height) {
			return false;
		}
		cell = Vector2i(x / Size, y / Size);
		pixel = (y % Size) * Size + x % Size;
		return true;
	}

	bool TerrainRaster::IsBlocked(std::int32_t material, std::int32_t x, std::int32_t y)
	{
		Vector2i cell;
		std::int32_t pixel;
		if (!FindPixel(x, y, cell, pixel)) {
			return true;
		}
		const PreviousTile& previous = GetPreviousTile(cell);
		if (previous.Ground >= 0) {
			// It's known by its outline
			return (previous.Ground != material && previous.Image != nullptr && previous.Image->Solid[pixel] != 0);
		}
		const TerrainImage* image = GetAdjustedImage(cell);
		if (image == nullptr || image->Solid[pixel] != 0) {
			return (image != nullptr);
		}
		// Only what isn't solid anywhere can be the ground without collision
		return (image->Pixels[pixel] != 0 && std::find(std::begin(image->Solid), std::end(image->Solid), std::uint8_t(1)) == std::end(image->Solid) &&
			GetGroundSides(material, GetPreviousTile(cell).Tile) >= 0);
	}

	bool TerrainRaster::IsStandingOn(std::int32_t materialIndex, std::int32_t x, std::int32_t y)
	{
		// How far the average color of something else is from the ground at least
		constexpr float MinDistance = 45.0f;
		Vector2i cell, below;
		std::int32_t pixel, belowPixel;
		if (!FindPixel(x, y, cell, pixel) || !FindPixel(x, y + 1, below, belowPixel)) {
			return false;
		}
		const PreviousTile& previous = GetPreviousTile(cell);
		const TerrainImage* image = previous.Image;
		const TerrainImage* under = GetPreviousImage(below);
		// It has to end there, the surface can go through it too
		if (image == nullptr || image->Solid[pixel] == 0 || (under != nullptr && under->Solid[belowPixel] != 0) || GetMaterial(materialIndex).Ground.empty() ||
			GetGroundSides(materialIndex, previous.Tile) >= 0) {
			return false;
		}
		float color[3] = {};
		std::int32_t count = 0;
		for (std::uint32_t seen : image->Pixels) {
			if (seen != 0) {
				AddColor(color, image->TrueColor ? seen : _tiles.GetPalette()[seen & 0xFF]);
				count++;
			}
		}
		for (const float (&own)[3] : GetMaterial(materialIndex).Colors) {
			float distance = 0.0f;
			for (std::int32_t channel = 0; channel < 3; channel++) {
				float difference = color[channel] / float(std::max<std::int32_t>(count, 1)) - own[channel];
				distance += difference * difference;
			}
			if (distance < MinDistance * MinDistance) {
				return false;
			}
		}
		return true;
	}

	std::int32_t TerrainRaster::GetSide(const Segment& segment, std::int32_t axis, bool isFrom) const
	{
		// Columns draw what isn't steep, rows the rest
		if (segment.IsFlat != (axis == 0)) {
			return -1;
		}
		std::int32_t facing = (axis == 0 ? (isFrom ? TerrainMaterial::Top : TerrainMaterial::Bottom) : (isFrom ? TerrainMaterial::Left : TerrainMaterial::Right));
		std::int32_t side;
		switch (segment.Style) {
			default:
				side = facing;
				if (axis == 1) {
					// Under what leans over so much it's rather a ceiling, turned to it, a wall has its light from the side
					float along = segment.To.Y - segment.From.Y, lean = (segment.To.X - segment.From.X) / (along != 0.0f ? along : 0.01f);
					const Texture& ceiling = GetMaterial(_shapes[segment.Shape].Material).Strips[TerrainMaterial::Bottom];
					if ((isFrom ? lean : -lean) >= HangingLean && !ceiling.IsEmpty() && ceiling.Least <= MinCut) {
						side = TerrainMaterial::Bottom;
					}
				}
				break;
			case TerrainEdgeStyle::Surface: side = TerrainMaterial::Top; break;
			case TerrainEdgeStyle::Ceiling: side = TerrainMaterial::Bottom; break;
			case TerrainEdgeStyle::Wall: side = (facing == TerrainMaterial::Right ? TerrainMaterial::Right : TerrainMaterial::Left); break;
			case TerrainEdgeStyle::None: return -1;
		}
		const Material& material = GetMaterial(_shapes[segment.Shape].Material);
		if (axis == 1 && material.Source.IsAround && material.Strips[side].IsEmpty()) {
			side = TerrainMaterial::Top;
		}
		const Texture& strip = material.Strips[side];
		if (strip.IsStraight) {
			Vector2f direction = segment.To - segment.From;
			if (std::abs(axis == 0 ? direction.Y : direction.X) > MostStraightLean * std::abs(axis == 0 ? direction.X : direction.Y)) {
				return -1;
			}
		}
		return (strip.IsEmpty() ? -1 : side);
	}

	TerrainRaster::Span& TerrainRaster::GetShapes(std::int32_t axis, std::int32_t index)
	{
		std::uint32_t position = std::uint32_t(index - _firstSpans[axis]);
		std::unique_ptr<Span>& entry = (position < _spans[axis].size() ? _spans[axis][position] : _farSpans[axis][index]);
		if (entry != nullptr) {
			return *entry;
		}
		entry = std::make_unique<Span>();
		Span& span = *entry;
		auto it = _segmentsOf[axis].find(index);
		if (it == _segmentsOf[axis].end()) {
			return span;
		}

		struct Crossing
		{
			std::int32_t Polygon;
			float Position;
			std::int32_t Winding;
			std::int32_t Segment;
		};
		SmallVector<Crossing, 8> crossings[Size + 2];
		for (std::int32_t i : it->second) {
			const Segment& segment = _segments[i];
			float a = (axis == 0 ? segment.From.X : segment.From.Y), b = (axis == 0 ? segment.To.X : segment.To.Y);
			float va = (axis == 0 ? segment.From.Y : segment.From.X), vb = (axis == 0 ? segment.To.Y : segment.To.X);
			float origin = float(index * Size) - 0.5f;
			std::int32_t first = std::max<std::int32_t>(Ceil(std::min(a, b) - origin), 0);
			std::int32_t last = std::min<std::int32_t>(Ceil(std::max(a, b) - origin) - 1, Size + 1);
			for (std::int32_t line = first; line <= last; line++) {
				float t = (origin + float(line) - a) / (b - a);
				crossings[line].push_back(Crossing{ segment.Polygon, va + (vb - va) * t, b > a ? 1 : -1, i });
			}
		}
		for (std::int32_t i = 0; i < Size + 2; i++) {
			SmallVectorImpl<Crossing>& line = crossings[i];
			std::sort(line.begin(), line.end(), [](const Crossing& a, const Crossing& b) {
				return (a.Polygon != b.Polygon ? a.Polygon < b.Polygon : (a.Position != b.Position ? a.Position < b.Position : a.Segment < b.Segment));
			});
			std::int32_t winding = 0;
			std::size_t start = 0;
			for (std::size_t j = 0; j < line.size(); j++) {
				if (winding == 0) {
					start = j;
				}
				winding += line[j].Winding;
				if (winding == 0) {
					std::int32_t from = FirstPixel(line[start].Position), to = FirstPixel(line[j].Position);
					if (from < to) {
						span.Lines[i].Shapes.push_back(Run{ from, to, line[start].Segment, line[j].Segment, _segments[line[j].Segment].Shape, -1, -1, true, true, 0, 0 });
					}
				}
				if (j + 1 < line.size() && line[j + 1].Polygon != line[j].Polygon) {
					winding = 0;
				}
			}
		}
		if (_ownSegmentCount < std::int32_t(_segments.size())) {
			TouchShapes(span);
		}
		if (axis == 0) {
			ClipGround(span, index);
		}
		return span;
	}

	void TerrainRaster::TouchShapes(Span& span) const
	{
		constexpr std::int32_t Farthest = 2;
		for (Line& line : span.Lines) {
			for (Run& ground : line.Shapes) {
				if (!_shapes[std::size_t(ground.Owner)].IsGround) {
					continue;
				}
				for (const Run& run : line.Shapes) {
					if (_shapes[std::size_t(run.Owner)].IsGround || _shapes[std::size_t(run.Owner)].Material != _shapes[std::size_t(ground.Owner)].Material) {
						continue;
					}
					if (run.To < ground.From && ground.From - run.To <= Farthest) {
						ground.From = run.To;
					} else if (run.From > ground.To && run.From - ground.To <= Farthest) {
						ground.To = run.From;
					}
				}
			}
		}
	}

	TerrainRaster::Span& TerrainRaster::GetSpan(std::int32_t axis, std::int32_t index)
	{
		Span& span = GetShapes(axis, index);
		if (!span.IsJoined) {
			// What the edges touch depends only on the shapes, not on how they're joined
			span.IsJoined = true;
			for (std::int32_t i = 0; i < Size + 2; i++) {
				JoinShapes(span.Lines[i], axis, index * Size + i - 1);
			}
		}
		return span;
	}

	void TerrainRaster::ClipGround(Span& span, std::int32_t index)
	{
		// Ground below a line ends in the ground that was there, a little under its surface, so that is covered, and a ceiling
		// the same way in the ground above it
		for (std::int32_t i = 0; i < std::int32_t(_shapes.size()); i++) {
			bool isCeiling = (_shapes[i].Source->Kind == TerrainKind::Ceiling);
			if (!isCeiling && _shapes[i].Source->Kind != TerrainKind::Ground) {
				continue;
			}
			std::int32_t farthest = 0;
			bool isFound = false;
			for (std::int32_t line = 1; line <= Size; line++) {
				for (const Run& run : span.Lines[line].Shapes) {
					if (run.Owner == i) {
						std::int32_t surface = (isCeiling ? run.To - 1 : run.From);
						farthest = (isFound ? (isCeiling ? std::min(farthest, surface) : std::max(farthest, surface)) : surface);
						isFound = true;
					}
				}
			}
			if (!isFound) {
				continue;
			}
			std::int32_t step = (isCeiling ? -1 : 1), end = 0;
			bool isEnding = false;
			auto isSolid = [this](Vector2i cell, std::int32_t row) {
				const TerrainImage* image = (cell.Y >= 0 && cell.Y < _layer->GetHeight() ? GetPreviousImage(cell) : nullptr);
				return (image != nullptr && image->Solid[row * Size + Size / 2] != 0);
			};
			for (std::int32_t depth = 0; depth <= _shapes[i].Source->Depth && !isEnding; depth++) {
				Vector2i cell(index, FloorDivide(farthest, Size) + depth * step);
				// Ground there, not something small in the air
				if (!isSolid(cell, isCeiling ? 0 : Size - 1)) {
					continue;
				}
				std::int32_t count = (isSolid(Vector2i(cell.X, cell.Y + step), Size / 2) ? 2 : 1);
				end = (isCeiling ? cell.Y + 1 - count : cell.Y + count) * Size;
				isEnding = true;
			}
			if (!isEnding) {
				continue;
			}
			for (Line& line : span.Lines) {
				for (Run& run : line.Shapes) {
					if (run.Owner != i) {
						continue;
					}
					if (isCeiling && run.From < end) {
						run.From = std::min(end, run.To);
						run.FromOpen = false;
					} else if (!isCeiling && run.To > end) {
						run.To = std::max(end, run.From);
						run.ToOpen = false;
					}
				}
			}
		}
	}

	void TerrainRaster::JoinShapes(Line& line, std::int32_t axis, std::int32_t position)
	{
		SmallVector<Run, 4> runs;
		for (const Run& run : line.Shapes) {
			if (run.From < run.To) {
				Run& added = runs.emplace_back(run);
				added.Owner = _shapes[run.Owner].Material;
			}
		}
		std::sort(runs.begin(), runs.end(), [](const Run& a, const Run& b) {
			return (a.Owner != b.Owner ? a.Owner < b.Owner : (a.From != b.From ? a.From < b.From : a.To > b.To));
		});
		for (const Run& run : runs) {
			if (!line.Joined.empty() && line.Joined.back().Owner == run.Owner && run.From <= line.Joined.back().To) {
				Run& last = line.Joined.back();
				// Of those that start or end at the same pixel always the same one counts, wherever they are on the other side,
				// that can be too far away to be drawn again with it
				if (run.From == last.From && run.FromSegment > last.FromSegment) {
					last.FromSegment = run.FromSegment;
					last.FromOpen = run.FromOpen;
				}
				if (run.To > last.To || (run.To == last.To && run.ToSegment > last.ToSegment)) {
					last.To = run.To;
					last.ToSegment = run.ToSegment;
					last.ToOpen = run.ToOpen;
				}
				continue;
			}
			line.Joined.push_back(run);
		}
		for (Run& run : line.Joined) {
			auto isBlocked = [&](std::int32_t v) {
				return (axis == 0 ? IsBlocked(run.Owner, position, v) : IsBlocked(run.Owner, v, position));
			};
			run.FromOpen = run.FromOpen && (!isBlocked(run.From - 1) || (axis == 0 && IsStandingOn(run.Owner, position, run.From - 1)));
			run.ToOpen = run.ToOpen && !isBlocked(run.To);
			auto isGround = [&](std::int32_t v) {
				Vector2i cell;
				std::int32_t pixel;
				return (axis == 0 ? FindPixel(position, v, cell, pixel) : FindPixel(v, position, cell, pixel));
			};
			run.IsFromGround = (!run.FromOpen && isGround(run.From - 1));
			run.IsToGround = (!run.ToOpen && isGround(run.To));
			run.FromSide = std::int8_t(run.FromOpen ? GetSide(_segments[run.FromSegment], axis, true) : -1);
			run.ToSide = std::int8_t(run.ToOpen ? GetSide(_segments[run.ToSegment], axis, false) : -1);
		}
	}

	std::int32_t TerrainRaster::GetInsideIndex(const Material& material, Vector2i cell)
	{
		if (!material.InsideMap.empty() && !IsPlainInside(cell)) {
			std::uint16_t index = material.InsideMap[std::size_t(cell.Y & (RandomPeriod - 1)) * std::size_t(RandomPeriod) + std::size_t(cell.X & (RandomPeriod - 1))];
			if (index != UsualTile) {
				return index;
			}
		}
		return PositiveModulo(cell.Y, material.Source.FillHeight) * material.Source.FillWidth + PositiveModulo(cell.X, material.Source.FillWidth);
	}

	const TerrainImage* TerrainRaster::GetInsideImage(const Material& material, Vector2i cell)
	{
		if (material.Parts.empty() || _repeatX || _repeatY || !_layer->Contains(cell.X, cell.Y)) {
			return nullptr;
		}
		PreviousTile& previous = GetPreviousTile(cell);
		if (previous.Image == nullptr) {
			return nullptr;
		}
		if (previous.InsideOf != &material) {
			GroundPart part;
			previous.InsideOf = &material;
			previous.IsInside = (FindPart(material, previous.Tile, part) && !part.IsEdge);
		}
		return (previous.IsInside ? previous.Image : nullptr);
	}

	TerrainRaster::Sample TerrainRaster::GetInside(const Material& material, std::int32_t x, std::int32_t y)
	{
		Vector2i cell(FloorDivide(x, Size), FloorDivide(y, Size));
		if (_insideCell != cell || _insideMaterial != &material) {
			_insideCell = cell;
			_insideMaterial = &material;
			_insideImage = GetInsideImage(material, cell);
			_insideIndex = GetInsideIndex(material, cell);
		}
		if (_insideImage != nullptr) {
			std::uint32_t pixel = _insideImage->Pixels[(y - cell.Y * Size) * Size + x - cell.X * Size];
			if (pixel != 0) {
				return Sample{ pixel, _insideImage->TrueColor, false, false };
			}
		}
		const Texture* texture = &material.Fill;
		std::size_t i;
		if (material.InsideMap.empty()) {
			i = std::size_t(Wrap(y, texture->Height)) * std::size_t(texture->Width) + std::size_t(Wrap(x, texture->Width));
		} else {
			texture = &material.Inside;
			i = std::size_t(_insideIndex) * TerrainImage::PixelCount + std::size_t(Wrap(y, Size) * Size + Wrap(x, Size));
		}
		return Sample{ texture->Pixels[i], texture->TrueColor, texture->Cracks[i] != 0, false };
	}

	bool TerrainRaster::IsPlainInside(Vector2i cell)
	{
		// Pixels from an edge to what isn't seen with it anymore
		constexpr std::int32_t Around = Size / 2;
		if (_leastDetail < TerrainDetail::Low || !_layer->Contains(cell.X, cell.Y)) {
			return false;
		}
		PreviousTile& previous = GetPreviousTile(cell);
		if (previous.IsPlain < 0) {
			previous.IsPlain = 0;
			if (GetDetail(cell) >= TerrainDetail::Low) {
				// Only if all around it is inside too, a few places tell enough
				for (std::int32_t dy = -Around; dy <= Size + Around && previous.IsPlain == 0; dy += Around) {
					for (std::int32_t dx = -Around; dx <= Size + Around && previous.IsPlain == 0; dx += Around) {
						std::int32_t x = cell.X * Size + dx;
						previous.IsPlain = (FindShape(GetShapes(0, FloorDivide(x, Size)).Lines[PositiveModulo(x, Size) + 1], cell.Y * Size + dy) >= 0 ? 0 : 1);
					}
				}
			}
		}
		return (previous.IsPlain != 0);
	}

	bool TerrainRaster::IsBackdrop(const TerrainImage* image)
	{
		// A plant or a fence isn't one, a wall that ends there is
		constexpr std::int32_t LeastSeen = TerrainImage::PixelCount * 2 / 5;
		if (image == nullptr || std::find(std::begin(image->Solid), std::end(image->Solid), std::uint8_t(1)) != std::end(image->Solid)) {
			return false;
		}
		return (TerrainImage::PixelCount - std::int32_t(std::count(std::begin(image->Pixels), std::end(image->Pixels), 0u)) >= LeastSeen);
	}

	const TerrainRaster::Shade* TerrainRaster::GetShade(Vector2i cell)
	{
		if (_maxShadow <= 0 || _layer == nullptr) {
			return nullptr;
		}
		auto [it, isNew] = _shades.try_emplace(ToCellKey(cell));
		if (!isNew) {
			return it->second.get();
		}
		std::int32_t left = cell.X * Size, top = cell.Y * Size;
		bool isLit = IsBackdrop(GetPreviousImage(cell));
		if (!isLit && _hasBackground) {
			for (const Line& line : GetShapes(0, cell.X).Lines) {
				isLit |= std::any_of(line.Shapes.begin(), line.Shapes.end(), [&](const Run& run) { return (_shapes[run.Owner].IsBackground && run.From < top + Size && run.To > top); });
			}
		}
		if (!isLit) {
			return nullptr;
		}
		// The light comes from the left top, so what is up to the left of a pixel tells how far it is in the shadow
		static_assert(TerrainMaterial::MaxShadow + Size <= 64);
		std::int32_t shadow = 0;
		std::uint64_t isCasting[Size + TerrainMaterial::MaxShadow] = {}, any = 0;
		for (std::int32_t column = 0; column < Size + _maxShadow; column++) {
			std::int32_t x = left - _maxShadow + column;
			for (const Run& run : GetShapes(0, FloorDivide(x, Size)).Lines[PositiveModulo(x, Size) + 1].Shapes) {
				std::int32_t reach = GetMaterial(_shapes[run.Owner].Material).Source.Shadow;
				if (_shapes[run.Owner].IsBackground || _shapes[run.Owner].IsGround || reach <= 0) {
					continue;
				}
				std::int32_t from = std::max<std::int32_t>(run.From - (top - _maxShadow), 0), to = std::min<std::int32_t>(run.To - (top - _maxShadow), Size + _maxShadow);
				for (std::int32_t row = from; row < to; row++) {
					isCasting[row] |= std::uint64_t(1) << column;
				}
				if (from < to) {
					shadow = std::max(shadow, reach);
					any = 1;
				}
			}
		}
		if (any == 0) {
			return nullptr;
		}
		auto shade = std::make_unique<Shade>();
		bool isAny = false;
		for (std::int32_t y = 0; y < Size; y++) {
			std::uint32_t isDone = 0;
			std::fill(std::begin(shade->Weights[y]), std::end(shade->Weights[y]), std::uint8_t(0));
			for (std::int32_t distance = 1; distance <= shadow && isDone != ~0u; distance++) {
				std::uint32_t reached = std::uint32_t(isCasting[y + _maxShadow - distance] >> (_maxShadow - distance)) & ~isDone;
				isDone |= reached;
				float light = float(distance) / float(shadow + 1);
				std::int32_t weight = std::int32_t((1.0f - light) * float(FullWeight) + 0.5f);
				for (std::int32_t x = 0; reached != 0; x++, reached >>= 1) {
					if ((reached & 1) != 0) {
						shade->Weights[y][x] = std::uint8_t(weight);
						isAny |= (weight > 0);
					}
				}
			}
		}
		if (isAny) {
			it->second = Death::move(shade);
		}
		return it->second.get();
	}

	std::uint32_t TerrainRaster::GetShadedColor(std::uint32_t pixel, bool isTrueColor, std::int32_t weight)
	{
		std::uint8_t* known = (isTrueColor ? nullptr : &_prepared->ShadedColors[weight][pixel & 0xFF]);
		if (known != nullptr && *known != 0) {
			return *known;
		}
		std::uint32_t color = (isTrueColor ? pixel : _palette[pixel & 0xFF]), shaded = color & 0xFF000000u;
		float light = 1.0f - (1.0f - DarkestShadow) * float(weight) / float(FullWeight);
		for (std::int32_t shift = 0; shift < 24; shift += 8) {
			shaded |= std::uint32_t(float((color >> shift) & 0xFF) * light + 0.5f) << shift;
		}
		if (isTrueColor) {
			return shaded;
		}
		SmallVector<std::uint8_t, 0>& colors = _prepared->Colors;
		if (colors.empty()) {
			// Those only a few pixels have are of a single thing
			constexpr std::int32_t LeastPixels = 48;
			std::int32_t counts[256] = {};
			if (const Formats::TileSetData* tileSet = _tiles.GetTileSet(_tiles.GetDocument().Properties.DefaultTileSet)) {
				for (std::int32_t tile = 0; tile < tileSet->TileCount; tile++) {
					const std::uint8_t* pixels = &tileSet->Images[std::size_t(tile) * Formats::TileSetData::ImageBytesPerTile];
					for (std::int32_t i = 0; i < TerrainImage::PixelCount && tileSet->TrueColor[std::size_t(tile)] == 0; i++) {
						counts[pixels[i]]++;
					}
				}
			}
			for (std::int32_t i = 1; i < 256; i++) {
				if (counts[i] >= LeastPixels) {
					colors.push_back(std::uint8_t(i));
				}
			}
			if (colors.empty()) {
				colors.push_back(std::uint8_t(pixel));
			}
		}
		std::uint32_t bestDistance = UINT32_MAX;
		for (std::uint8_t index : colors) {
			std::uint32_t distance = GetHueDifference(shaded, _palette[index]);
			if (distance < bestDistance) {
				bestDistance = distance;
				*known = index;
			}
		}
		return *known;
	}

	std::uint32_t TerrainRaster::GetShadedColor(Material& material, std::uint32_t pixel, bool isTrueColor, std::int32_t weight)
	{
		if (isTrueColor || material.Palette.empty()) {
			return GetShadedColor(pixel, isTrueColor, weight);
		}
		if (material.ShadedColors.empty()) {
			material.ShadedColors.resize(std::size_t(FullWeight + 1) * 256, 0);
		}
		std::uint8_t& known = material.ShadedColors[std::size_t(weight) * 256 + (pixel & 0xFF)];
		if (known == 0) {
			std::uint32_t color = _palette[pixel & 0xFF], shaded = 0;
			float light = 1.0f - (1.0f - DarkestShadow) * float(weight) / float(FullWeight);
			for (std::int32_t shift = 0; shift < 24; shift += 8) {
				shaded |= std::uint32_t(float((color >> shift) & 0xFF) * light + 0.5f) << shift;
			}
			known = std::uint8_t(pixel);
			std::uint32_t bestDistance = GetHueDifference(shaded, color);
			for (std::uint8_t index : material.Palette) {
				std::uint32_t distance = GetHueDifference(shaded, _palette[index]);
				if (distance < bestDistance) {
					bestDistance = distance;
					known = index;
				}
			}
		}
		return known;
	}

	std::uint32_t TerrainRaster::GetDifference(std::uint32_t a, bool aTrueColor, std::uint32_t b, bool bTrueColor) const
	{
		if (a == b && aTrueColor == bTrueColor) {
			return 0;
		}
		std::uint32_t colorA = (aTrueColor ? a : _palette[a & 0xFF]), colorB = (bTrueColor ? b : _palette[b & 0xFF]);
		std::uint32_t sum = 0;
		for (std::int32_t shift = 0; shift < 24; shift += 8) {
			std::int32_t difference = std::int32_t((colorA >> shift) & 0xFF) - std::int32_t((colorB >> shift) & 0xFF);
			sum += std::uint32_t(difference * difference);
		}
		return sum;
	}

	TerrainRaster::Run* TerrainRaster::FindNext(Line& line, const Run& run, bool isFrom)
	{
		for (Run& other : line.Joined) {
			if (other.Owner == run.Owner && (isFrom ? other.FromSide == run.FromSide : other.ToSide == run.ToSide) &&
				std::abs(isFrom ? other.From - run.From : other.To - run.To) <= MaxStep) {
				return &other;
			}
		}
		return nullptr;
	}

	bool TerrainRaster::TurnsSmoothly(const Run& run, std::int32_t axis, std::int32_t position, bool isFrom, bool isAhead) const
	{
		// A corner is where it ends for real, as the end of a platform
		constexpr float MinCosine = 0.75f;
		// The turn is right there, a farther one has nothing to do with it, the edge ends for another reason, as under a shape
		constexpr float MaxDistance = 2.5f;
		std::int32_t index = (isFrom ? run.FromSegment : run.ToSegment);
		const Segment& start = _segments[index];
		float along = (axis == 0 ? start.To.X - start.From.X : start.To.Y - start.From.Y);
		std::int32_t step = ((along > 0.0f) == isAhead ? 1 : -1);
		// The line is somewhere on a short piece, the turn is at the end of one of those next to it
		for (std::int32_t i = 0; i < 6; i++) {
			std::int32_t next = index + step;
			if (next >= start.End) {
				next = start.First;
			} else if (next < start.First) {
				next = start.End - 1;
			}
			const Segment& a = _segments[index];
			const Segment& b = _segments[next];
			Vector2f between = (step > 0 ? a.To : a.From);
			if (std::abs((axis == 0 ? between.X : between.Y) - (float(position) + 0.5f)) > MaxDistance) {
				return false;
			}
			Vector2f directionA = a.To - a.From, directionB = b.To - b.From;
			if (Vector2f::Dot(directionA, directionB) < MinCosine * directionA.Length() * directionB.Length()) {
				return false;
			}
			if (a.IsFlat != b.IsFlat || a.Style != b.Style || GetSide(a, axis, isFrom) != GetSide(b, axis, isFrom)) {
				return true;
			}
			index = next;
		}
		return false;
	}

	float TerrainRaster::GetLean(std::int32_t segment, std::int32_t axis, std::int32_t position, float most) const
	{
		// Lines on both sides it's taken of, how sharp a corner ends it, and what is as good as flat
		constexpr float Reach = 8.0f, MinCosine = 0.77f, Flat = 0.06f;
		const Segment& start = _segments[segment];
		Vector2f all = start.To - start.From;
		float along = (axis == 0 ? all.X : all.Y), center = float(position) + 0.5f;
		if (std::abs(along) < 0.01f) {
			return 0.0f;
		}
		Vector2f between = GetOutlinePoint(segment, axis, center + Reach, true, MinCosine) - GetOutlinePoint(segment, axis, center - Reach, false, MinCosine);
		float length = (axis == 0 ? between.X : between.Y);
		float lean = (length > 1.0f ? (axis == 0 ? between.Y : between.X) / length : (axis == 0 ? all.Y : all.X) / along);
		return (std::abs(lean) < Flat ? 0.0f : std::clamp(lean, -most, most));
	}

	Vector2f TerrainRaster::GetOutlinePoint(std::int32_t segment, std::int32_t axis, float target, bool isAhead, float minCosine) const
	{
		const Segment& start = _segments[segment];
		auto getAlong = [axis](Vector2f point) { return (axis == 0 ? point.X : point.Y); };
		float along = getAlong(start.To) - getAlong(start.From), direction = (isAhead ? 1.0f : -1.0f);
		// Along the outline to one side, or against it
		std::int32_t step = ((along > 0.0f) == isAhead ? 1 : -1), index = segment;
		while (true) {
			const Segment& a = _segments[index];
			Vector2f from = (step > 0 ? a.From : a.To), to = (step > 0 ? a.To : a.From);
			if ((getAlong(to) - target) * direction >= 0.0f) {
				float t = (target - getAlong(from)) / (getAlong(to) - getAlong(from));
				return from + (to - from) * std::clamp(t, 0.0f, 1.0f);
			}
			std::int32_t next = index + step;
			next = (next >= start.End ? start.First : (next < start.First ? start.End - 1 : next));
			const Segment& b = _segments[next];
			Vector2f directionA = a.To - a.From, directionB = b.To - b.From;
			if (next == segment || b.IsFlat != start.IsFlat || b.Style != start.Style || (getAlong(b.To) - getAlong(b.From)) * along <= 0.0f ||
				Vector2f::Dot(directionA, directionB) < minCosine * directionA.Length() * directionB.Length()) {
				return to;
			}
			index = next;
		}
	}

	TerrainRaster::EdgeEnd TerrainRaster::FollowEdge(std::int32_t axis, std::int32_t position, const Run& run, bool isFrom, bool isAhead, std::int32_t max, SmallVectorImpl<const Run*>& runs)
	{
		runs.clear();
		const Run* last = &run;
		std::int32_t step = (isAhead ? 1 : -1);
		while (std::int32_t(runs.size()) < max) {
			position += step;
			Line& line = GetSpan(axis, FloorDivide(position, Size)).Lines[PositiveModulo(position, Size) + 1];
			const Run* next = FindNext(line, *last, isFrom);
			if (next != nullptr) {
				runs.push_back(next);
				last = next;
				continue;
			}
			if (TurnsSmoothly(*last, axis, position - step, isFrom, isAhead)) {
				return EdgeEnd::Turn;
			}
			auto isFreeAt = [&](std::int32_t v) {
				bool isFree = !(axis == 0 ? IsBlocked(run.Owner, position, v) : IsBlocked(run.Owner, v, position));
				for (const Run& other : line.Joined) {
					// It ends in front of a wall as it does without it
					bool isBehind = (GetMaterial(other.Owner).Source.IsBackground && !GetMaterial(run.Owner).Source.IsBackground);
					isFree = isFree && (isBehind || v < other.From || v >= other.To);
				}
				return isFree;
			};
			// A little inside of the edge there has to be nothing, and in a corner to the inside something also past it, which
			// isn't the end of the layer
			Vector2i cell;
			std::int32_t pixel, edge = (isFrom ? last->From : last->To - 1);
			if (!(axis == 0 ? FindPixel(position, edge, cell, pixel) : FindPixel(edge, position, cell, pixel))) {
				return EdgeEnd::None;
			}
			if (isFreeAt(isFrom ? last->From + 2 : last->To - 3)) {
				return EdgeEnd::Corner;
			}
			if (!isFreeAt(isFrom ? last->From - PastEdge : last->To + PastEdge - 1)) {
				return EdgeEnd::Inner;
			}
			return (FindRun(line.Joined, run.Owner, isFrom ? last->From + 2 : last->To - 3) != nullptr ? EdgeEnd::Leaning : EdgeEnd::None);
		}
		return EdgeEnd::None;
	}

	std::int32_t TerrainRaster::GetBrightness(std::uint32_t pixel, bool isTrueColor) const
	{
		std::uint32_t color = (isTrueColor ? pixel : _palette[pixel & 0xFF]);
		return std::int32_t((color & 0xFF) * 77 + ((color >> 8) & 0xFF) * 150 + ((color >> 16) & 0xFF) * 29) >> 8;
	}

	TerrainRaster::Sample TerrainRaster::MixColors(const Material& material, const Sample& a, const Sample& b, std::int32_t weight, bool isIndexed) const
	{
		if (weight <= 0 || a.IsGap || b.IsGap || a.Pixel == 0 || b.Pixel == 0) {
			// Nothing can be mixed with what isn't there
			return (weight * 2 >= FullWeight ? b : a);
		}
		if (weight >= FullWeight || (a.Pixel == b.Pixel && a.TrueColor == b.TrueColor)) {
			return b;
		}
		if (isIndexed && material.Palette.empty()) {
			return (weight * 2 >= FullWeight ? b : a);
		}
		isIndexed = (!a.TrueColor && !b.TrueColor && !material.Palette.empty() && (isIndexed || !material.Fill.TrueColor));
		std::uint8_t* nearest = nullptr;
		if (isIndexed) {
			SmallVector<std::uint8_t, 0>& known = material.MixedColors[weight];
			if (known.empty()) {
				known.resize(0x10000, 0);
			}
			nearest = &known[(a.Pixel & 0xFF) | ((b.Pixel & 0xFF) << 8)];
			if (*nearest != 0) {
				return Sample{ *nearest, false, a.IsCrack || b.IsCrack, false };
			}
		}
		std::uint32_t colorA = (a.TrueColor ? a.Pixel : _palette[a.Pixel & 0xFF]), colorB = (b.TrueColor ? b.Pixel : _palette[b.Pixel & 0xFF]), mixed = 0xFF000000u;
		for (std::int32_t shift = 0; shift < 24; shift += 8) {
			std::uint32_t channelA = (colorA >> shift) & 0xFF, channelB = (colorB >> shift) & 0xFF;
			mixed |= ((channelA * std::uint32_t(FullWeight - weight) + channelB * std::uint32_t(weight) + FullWeight / 2) / FullWeight) << shift;
		}
		if (!isIndexed) {
			return Sample{ mixed, true, a.IsCrack || b.IsCrack, false };
		}
		// The nearest color the ground has, others could be shown otherwise somewhere else, or change in the game
		std::uint32_t bestDistance = UINT32_MAX;
		for (std::uint8_t index : material.Palette) {
			std::uint32_t distance = GetHueDifference(mixed, _palette[index]);
			if (distance < bestDistance) {
				bestDistance = distance;
				*nearest = index;
			}
		}
		return Sample{ *nearest, false, a.IsCrack || b.IsCrack, false };
	}

	void TerrainRaster::GetWeights(const std::uint8_t (&isTaken)[TerrainImage::PixelCount], std::int32_t reach, std::uint8_t (&weights)[Size][Size], const bool* isCutOff)
	{
		// Sums of all pixels above and on the left
		std::int32_t sums[Size + 1][Size + 1] = {};
		for (std::int32_t y = 0; y < Size; y++) {
			for (std::int32_t x = 0; x < Size; x++) {
				sums[y + 1][x + 1] = sums[y][x + 1] + sums[y + 1][x] - sums[y][x] + isTaken[y * Size + x];
			}
		}
		for (std::int32_t y = 0; y < Size; y++) {
			for (std::int32_t x = 0; x < Size; x++) {
				std::int32_t x1 = std::max<std::int32_t>(x - reach, 0), y1 = std::max<std::int32_t>(y - reach, 0), x2 = std::min(x + reach + 1, Size), y2 = std::min(y + reach + 1, Size);
				std::int32_t count = sums[y2][x2] - sums[y1][x2] - sums[y2][x1] + sums[y1][x1], all = (x2 - x1) * (y2 - y1);
				for (std::int32_t row = y1; row < y2 && isCutOff != nullptr && x < reach; row++) {
					all += (isCutOff[row] ? reach - x : 0);
				}
				weights[y][x] = std::uint8_t((count * FullWeight + all / 2) / all);
			}
		}
	}

	std::uint32_t TerrainRaster::GetJointCost(const Sample& under, const Sample& over, bool isBlended) const
	{
		bool isUnderSeen = (!under.IsGap && under.Pixel != 0), isOverSeen = (!over.IsGap && over.Pixel != 0);
		if (!isUnderSeen || !isOverSeen) {
			return (isUnderSeen == isOverSeen ? 0 : MissingCost);
		}
		std::uint32_t cost = GetDifference(over.Pixel, over.TrueColor, under.Pixel, under.TrueColor);
		if (isBlended && (under.IsCrack || over.IsCrack)) {
			// A crack is as good a place as one where both are the same
			std::int32_t underBrightness = GetBrightness(under.Pixel, under.TrueColor), overBrightness = GetBrightness(over.Pixel, over.TrueColor);
			if (underBrightness < overBrightness ? under.IsCrack : over.IsCrack) {
				std::uint32_t darker = std::uint32_t(std::min(underBrightness, overBrightness));
				cost = std::min(cost, darker * darker * 3);
			}
		}
		// Better around a thing than through it
		return cost + (under.Thing != 0 || over.Thing != 0 ? ThingCost : 0);
	}

	std::size_t TerrainRaster::GetTurnedPixel(const Texture& strip, const EdgeMap::Pixel& pixel, bool isMirrored) const
	{
		// From the middle of the pixel, in parts of it
		static constexpr std::int8_t Around[][2] = { { 0, 0 }, { -5, -2 }, { 2, -5 }, { -2, 5 }, { 5, 2 } };
		constexpr std::int32_t Count = std::int32_t(Death::Containers::arraySize(Around));
		auto find = [&](std::int32_t line, std::int32_t across) {
			std::int32_t along = pixel.Along + (line * pixel.AcrossDepth - across * pixel.AcrossLine) / 127;
			std::int32_t row = EdgeMap::ToPixel(pixel.Depth + (line * pixel.AcrossLine + across * pixel.AcrossDepth) / 127) + strip.Offset, column = EdgeMap::ToPixel(along);
			return (row >= 0 && row < strip.Height ? std::size_t(row) * std::size_t(strip.Width) + std::size_t(strip.GetColumn(isMirrored ? -1 - column : column)) : NoPixel);
		};
		if (pixel.AcrossLine == 0) {
			return find(0, 0);
		}
		std::size_t found[Count];
		std::uint32_t pixels[Count];
		std::int32_t gaps = 0;
		for (std::int32_t i = 0; i < Count; i++) {
			found[i] = find(Around[i][0], Around[i][1]);
			pixels[i] = (found[i] != NoPixel ? strip.Pixels[found[i]] : 0);
			gaps += (pixels[i] == 0 ? 1 : 0);
		}
		// What is seen or not seen at most of them, then the one the others differ from the least
		if (gaps * 2 > Count) {
			for (std::int32_t i = 0; i < Count; i++) {
				if (found[i] != NoPixel && pixels[i] == 0) {
					return found[i];
				}
			}
			return NoPixel;
		}
		std::uint32_t differences[Count] = {};
		for (std::int32_t i = 1; i < Count; i++) {
			for (std::int32_t j = 0; j < i; j++) {
				if (pixels[i] != 0 && pixels[j] != 0 && pixels[i] != pixels[j]) {
					std::uint32_t difference = GetDifference(pixels[i], strip.TrueColor, pixels[j], strip.TrueColor);
					differences[i] += difference;
					differences[j] += difference;
				}
			}
		}
		std::size_t best = NoPixel;
		std::uint32_t bestDifference = UINT32_MAX;
		for (std::int32_t i = 0; i < Count; i++) {
			if (pixels[i] != 0 && differences[i] < bestDifference) {
				bestDifference = differences[i];
				best = found[i];
			}
		}
		return best;
	}

	std::size_t TerrainRaster::FindStripPixel(const Texture& strip, const Run& run, std::int32_t axis, bool isFrom, std::int32_t depth, std::int32_t position) const
	{
		std::int32_t map = (isFrom ? run.FromMap : run.ToMap);
		bool isMirrored = IsMirrored(axis, isFrom ? run.FromSide : run.ToSide, isFrom);
		if (const EdgeMap::Line* line = GetMapLine(map, position)) {
			const EdgeMap::Pixel* pixel = _maps[std::size_t(map)]->Find(*line, depth);
			return (pixel != nullptr ? GetTurnedPixel(strip, *pixel, isMirrored) : NoPixel);
		}
		std::int32_t row = depth - 1 + strip.Offset, column = GetAlong(isFrom ? run.FromSegment : run.ToSegment, axis, position);
		return (row >= 0 && row < strip.Height ? std::size_t(row) * std::size_t(strip.Width) + std::size_t(strip.GetColumn(isMirrored ? -1 - column : column)) : NoPixel);
	}

	std::int32_t TerrainRaster::GetStripDepth(const Run& run, bool isFrom, std::int32_t depth, std::int32_t position) const
	{
		std::int32_t map = (isFrom ? run.FromMap : run.ToMap);
		const EdgeMap::Line* line = GetMapLine(map, position);
		if (line == nullptr) {
			return depth;
		}
		const EdgeMap::Pixel* pixel = _maps[std::size_t(map)]->Find(*line, depth);
		return (pixel != nullptr ? EdgeMap::ToPixel(pixel->Depth) + 1 : INT32_MAX);
	}
	void TerrainRaster::AddStrip(Sample& sample, const Material& material, const Run& run, std::int32_t axis, bool isFrom, std::int32_t depth, std::int32_t along)
	{
		std::int32_t side = (isFrom ? run.FromSide : run.ToSide);
		if (side < 0 || depth > material.Strips[side].Reach) {
			// Farther than it's drawn, wherever it's cut
			return;
		}
		EnsureCuts(isFrom ? run.FromGroup : run.ToGroup);
		std::int32_t cut = (isFrom ? run.FromCut : run.ToCut), seam = (isFrom ? run.FromSeam : run.ToSeam);
		if (depth > cut + seam) {
			return;
		}
		const Texture& strip = material.Strips[side];
		std::size_t i = FindStripPixel(strip, run, axis, isFrom, depth, along);
		if (i >= strip.Pixels.size()) {
			return;
		}
		std::uint32_t pixel = strip.Pixels[i];
		if (pixel == 0) {
			std::int32_t row = std::int32_t(i / std::size_t(strip.Width)), column = std::int32_t(i % std::size_t(strip.Width));
			bool isOutside = (row < strip.Offset - strip.Heights[std::size_t(column)]);
			if ((isOutside || row - strip.GetOuterRows() < Size / 2) && depth <= cut) {
				// A gap near the edge, as between blades of grass, what was behind it is still seen
				sample = Sample{ 0, false, false, true };
			}
			return;
		}
		Sample over = { pixel, strip.TrueColor, strip.Cracks[i] != 0, false, strip.Things.empty() ? std::uint8_t(0) : strip.Things[i] };
		if (seam > 0 && depth > cut - seam) {
			// The colors of both go over into each other around the joint
			sample = MixColors(material, sample, over, (2 * (cut + seam - depth) + 1) * FullWeight / (4 * seam));
		} else {
			sample = over;
		}
	}

	void TerrainRaster::AddCorner(Sample& sample, std::int32_t patchIndex, std::int32_t corner, std::int32_t depth)
	{
		if (patchIndex < 0) {
			return;
		}
		CornerPatch& patch = *_corners[std::size_t(patchIndex)];
		if (!patch.IsCut) {
			CutCorner(patch);
		}
		std::int32_t u = (corner - 1) % Size, fromEnd = (patch.IsRight ? Size - 1 - u : u);
		std::int32_t weight = (patch.IsWhole ? (patch.Contains(fromEnd, depth - 1) ? FullWeight : 0) : patch.Weights[depth - 1][fromEnd]);
		if (weight <= 0) {
			return;
		}
		const Texture& texture = GetTexture(GetMaterial(patch.Material), patch.IsFrom ? TerrainMaterial::Top : TerrainMaterial::Bottom, corner);
		std::int32_t v = depth - 1 + GetMaterial(patch.Material).Strips[patch.IsFrom ? TerrainMaterial::Top : TerrainMaterial::Bottom].Offset;
		if (v >= texture.Height) {
			return;
		}
		std::size_t i = std::size_t(v) * std::size_t(texture.Width) + std::size_t(u);
		std::uint32_t pixel = texture.Pixels[i];
		Sample over = { pixel, texture.TrueColor, texture.Cracks[i] != 0, pixel == 0 };
		if (over.IsGap || sample.IsGap) {
			// The outline isn't blurred
			sample = (patch.Contains(fromEnd, depth - 1) ? over : sample);
		} else {
			sample = MixColors(GetMaterial(patch.Material), sample, over, weight);
		}
	}

	const SmallVectorImpl<TerrainRaster::OuterCorner>& TerrainRaster::GetOuterCorners(std::int32_t index)
	{
		auto it = _outerCorners.find(index);
		if (it != _outerCorners.end()) {
			return it->second;
		}
		SmallVector<OuterCorner, 0> found;
		Span& span = GetSpan(0, index);
		FindEdges(span, 0, index);
		for (std::int32_t line = 1; line <= Size; line++) {
			for (const Run& run : span.Lines[line].Joined) {
				const std::int32_t (&shifts)[TerrainMaterial::CornerCount] = GetMaterial(run.Owner).CornerShifts;
				if (run.FromSide != TerrainMaterial::Top || (shifts[TerrainMaterial::TopLeft] <= 0 && shifts[TerrainMaterial::TopRight] <= 0)) {
					continue;
				}
				EnsureCuts(run.FromGroup);
				// Only the last column of either end
				bool isRight = (run.FromCorner == 2 * Size);
				if ((isRight || run.FromCorner == 1) && shifts[isRight ? TerrainMaterial::TopRight : TerrainMaterial::TopLeft] > 0) {
					found.push_back(OuterCorner{ run.Owner, index * Size + line - 1 + (isRight ? 1 : 0), run.From, isRight, _segments[std::size_t(run.FromSegment)].Shape });
				}
			}
		}
		return (_outerCorners[index] = Death::move(found));
	}

	void TerrainRaster::FindOuterCorners(Vector2i cell, SmallVectorImpl<OuterCorner>& corners)
	{
		corners.clear();
		if (std::none_of(_materials.begin(), _materials.end(), [](const std::shared_ptr<Material>& material) {
			return (material->CornerShifts[TerrainMaterial::TopLeft] > 0 || material->CornerShifts[TerrainMaterial::TopRight] > 0);
		})) {
			return;
		}
		bool isGroundDrawn = IsGroundDrawn(cell);
		for (std::int32_t index = cell.X - 1; index <= cell.X + 1; index++) {
			for (const OuterCorner& corner : GetOuterCorners(index)) {
				if (!IsShownIn(corner.Shape, isGroundDrawn)) {
					continue;
				}
				const Material& material = GetMaterial(corner.Material);
				std::int32_t which = (corner.IsRight ? TerrainMaterial::TopRight : TerrainMaterial::TopLeft), shift = material.CornerShifts[which];
				std::int32_t left = (corner.IsRight ? corner.X : corner.X - shift), top = corner.Edge - material.Strips[TerrainMaterial::Top].Offset;
				if (left < (cell.X + 1) * Size && left + shift > cell.X * Size && top < (cell.Y + 1) * Size && top + material.OuterCorners[which].Height > cell.Y * Size) {
					corners.push_back(corner);
				}
			}
		}
	}

	bool TerrainRaster::GetOuterPixel(const OuterCorner& corner, std::int32_t x, std::int32_t y, std::uint32_t& pixel) const
	{
		const Material& material = GetMaterial(corner.Material);
		std::int32_t which = (corner.IsRight ? TerrainMaterial::TopRight : TerrainMaterial::TopLeft), shift = material.CornerShifts[which];
		const Texture& tile = material.OuterCorners[which];
		std::int32_t outside = (corner.IsRight ? x - corner.X : corner.X - 1 - x), v = y - corner.Edge + material.Strips[TerrainMaterial::Top].Offset;
		if (outside < 0 || outside >= shift || v < 0 || v >= tile.Height) {
			return false;
		}
		pixel = tile.Pixels[std::size_t(v) * std::size_t(tile.Width) + std::size_t(corner.IsRight ? Size - shift + outside : shift - 1 - outside)];
		return true;
	}

	const SmallVectorImpl<TerrainRaster::InnerCorner>& TerrainRaster::GetInnerCorners(std::int32_t index)
	{
		auto it = _innerCorners.find(index);
		if (it != _innerCorners.end()) {
			return it->second;
		}
		// How much higher the wall has to be than the surface, and how much both can lean so the tile fits
		constexpr std::int32_t LeastWall = Size / 2, Nearer = 3, Farther = Size / 2 - 2;
		constexpr float MostLeaning = 0.1f;
		SmallVector<InnerCorner, 0> found;
		Span& span = GetSpan(0, index);
		for (std::int32_t line = 1; line <= Size; line++) {
			for (const Run& run : span.Lines[line].Joined) {
				for (bool isFrom : { true, false }) {
					std::int32_t edge = (isFrom ? run.From : run.To);
					// What has nothing on its edge has nothing in the corner either
					const Segment& source = _segments[std::size_t(isFrom ? run.FromSegment : run.ToSegment)];
					if (!(isFrom ? run.FromOpen : run.ToOpen) || !source.IsFlat || source.Style == TerrainEdgeStyle::None) {
						continue;
					}
					for (bool isRight : { false, true }) {
						const Line& beside = span.Lines[line + (isRight ? 1 : -1)];
						bool isWall = std::any_of(beside.Joined.begin(), beside.Joined.end(), [&](const Run& other) {
							return (other.Owner == run.Owner && (isFrom ? other.From <= edge - LeastWall && other.To >= edge + MaxStep : other.To >= edge + LeastWall && other.From <= edge - MaxStep));
						});
						if (!isWall) {
							continue;
						}
						std::int32_t x = index * Size + line - 1 + (isRight ? 1 : 0);
						std::int32_t segment = (isFrom ? run.FromSegment : run.ToSegment);
						bool isWhole = (std::abs(GetLean(segment, 0, x, 1.0f)) <= MostLeaning);
						for (std::int32_t distance : { Nearer, Farther }) {
							// The wall has to stand right there
							std::int32_t y = (isFrom ? edge - distance : edge + distance - 1);
							const Line& row = GetSpan(1, FloorDivide(y, Size)).Lines[PositiveModulo(y, Size) + 1];
							isWhole = isWhole && std::any_of(row.Joined.begin(), row.Joined.end(), [&](const Run& other) { return (other.Owner == run.Owner && std::abs((isRight ? other.From : other.To) - x) <= 1); });
						}
						found.push_back(InnerCorner{ run.Owner, x, edge, isRight, isFrom, isWhole, _segments[std::size_t(segment)].Shape });
					}
				}
			}
		}
		return (_innerCorners[index] = Death::move(found));
	}

	void TerrainRaster::FindInnerCorners(Vector2i cell, SmallVectorImpl<InnerCorner>& corners)
	{
		// As far as its tiles can reach from it
		constexpr std::int32_t Reach = 2 * Size;
		corners.clear();
		for (std::int32_t index = cell.X - 1; index <= cell.X + 1; index++) {
			for (const InnerCorner& corner : GetInnerCorners(index)) {
				if (corner.X > cell.X * Size - Reach && corner.X < (cell.X + 1) * Size + Reach && corner.Y > cell.Y * Size - Reach && corner.Y < (cell.Y + 1) * Size + Reach) {
					corners.push_back(corner);
				}
			}
		}
	}

	const TerrainRaster::Texture* TerrainRaster::GetInnerTile(const InnerCorner& corner) const
	{
		const Texture& tile = GetMaterial(corner.Material).InnerCorners[(corner.IsFrom ? TerrainMaterial::TopLeft : TerrainMaterial::BottomLeft) + (corner.IsRight ? 1 : 0)];
		return (corner.IsWhole && !tile.IsEmpty() ? &tile : nullptr);
	}

	Vector2i TerrainRaster::GetInnerTilePosition(const InnerCorner& corner) const
	{
		// Where it's in the levels, beside the tiles of the wall and of the surface
		const Material& material = GetMaterial(corner.Material);
		const Texture& wall = material.Strips[corner.IsRight ? TerrainMaterial::Left : TerrainMaterial::Right];
		std::int32_t left = (corner.IsRight ? corner.X - wall.Offset % Size : corner.X + wall.Offset % Size - Size);
		if (!corner.IsFrom) {
			return Vector2i(left, corner.Y + material.Strips[TerrainMaterial::Bottom].Offset % Size - Size);
		}
		std::int32_t rows = material.InnerCorners[corner.IsRight ? TerrainMaterial::TopRight : TerrainMaterial::TopLeft].Height / Size;
		return Vector2i(left, corner.Y - material.Strips[TerrainMaterial::Top].Offset % Size + (material.Source.InnerRow - std::max<std::int32_t>(rows - 1, 0)) * Size);
	}

	TerrainRaster::EdgePoint TerrainRaster::GetEdgePoint(const Run& run, std::int32_t axis, std::int32_t position, bool isFrom)
	{
		EdgePoint point;
		std::int32_t side = (isFrom ? run.FromSide : run.ToSide), map = (isFrom ? run.FromMap : run.ToMap);
		if (side < 0) {
			return point;
		}
		EnsureCuts(isFrom ? run.FromGroup : run.ToGroup);
		map = (isFrom ? run.FromMap : run.ToMap);
		point.Strip = &GetMaterial(run.Owner).Strips[side];
		point.IsMirrored = IsMirrored(axis, side, isFrom);
		// From the first pixel below the edge, it knows how far it is from it
		const EdgeMap::Line* line = GetMapLine(map, position);
		const EdgeMap::Pixel* pixel = (line != nullptr ? _maps[std::size_t(map)]->Find(*line, 1) : nullptr);
		float depth = 0.5f, precision = float(EdgeMap::Precision);
		point.Along = float(GetAlong(isFrom ? run.FromSegment : run.ToSegment, axis, position)) + 0.5f;
		if (pixel != nullptr && pixel->Depth != NoDepth) {
			point.Across = Vector2f(float(pixel->AcrossLine), float(pixel->AcrossDepth)) / 127.0f;
			point.Along = (float(pixel->Along) + 0.5f) / precision;
			depth = (float(pixel->Depth) + 0.5f) / precision;
		}
		point.Position = Vector2f(float(position) + 0.5f, float(isFrom ? run.From : -run.To) + 0.5f) - point.Across * depth;
		std::int32_t cut = (isFrom ? run.FromCut : run.ToCut), deepest = GetStripDepth(run, isFrom, cut, position);
		point.Cut = (deepest != INT32_MAX ? deepest : cut);
		return point;
	}

	std::size_t TerrainRaster::FindPastPixel(const EdgePoint& point, std::int32_t line, std::int32_t depth, std::int32_t& row) const
	{
		if (point.Strip == nullptr) {
			row = 0;
			return NoPixel;
		}
		Vector2f offset(float(line) + 0.5f - point.Position.X, float(depth) + 0.5f - point.Position.Y);
		float along = point.Along + offset.X * point.Across.Y - offset.Y * point.Across.X, across = offset.X * point.Across.X + offset.Y * point.Across.Y;
		row = Floor(across);
		if (row < -point.Strip->Offset || row >= point.Strip->Height - point.Strip->Offset) {
			return NoPixel;
		}
		EdgeMap::Pixel pixel = { Floor(along * float(EdgeMap::Precision)), std::int16_t(Floor(across * float(EdgeMap::Precision))),
			std::int8_t(Floor(point.Across.X * 127.0f + 0.5f)), std::int8_t(Floor(point.Across.Y * 127.0f + 0.5f)) };
		return GetTurnedPixel(*point.Strip, pixel, point.IsMirrored);
	}

	TerrainRaster::Sample TerrainRaster::GetPastEdge(const InnerSeam& seam, Vector2i position) const
	{
		Vector2i pixel = seam.Corner.ToPixel(position);
		std::int32_t row;
		std::size_t i = FindPastPixel(seam.Edge, pixel.X, seam.Corner.IsFrom ? pixel.Y : -1 - pixel.Y, row);
		const Texture* strip = seam.Edge.Strip;
		if (strip == nullptr || i >= strip->Pixels.size() || row >= seam.Edge.Cut || strip->Pixels[i] == 0) {
			return Sample{ 0, false, false, true };
		}
		return Sample{ strip->Pixels[i], strip->TrueColor, strip->Cracks[i] != 0, false };
	}

	const TerrainRaster::InnerSeam& TerrainRaster::GetInnerSeam(const InnerCorner& corner)
	{
		SmallVectorImpl<std::unique_ptr<InnerSeam>>& known = _innerSeams[ToCellKey(Vector2i(corner.X, corner.Y))];
		for (const std::unique_ptr<InnerSeam>& seam : known) {
			if (seam->Corner == corner) {
				return *seam;
			}
		}
		known.push_back(std::make_unique<InnerSeam>());
		InnerSeam& seam = *known.back();
		seam.Corner = corner;
		const Material& material = GetMaterial(corner.Material);
		std::int32_t column = (corner.IsRight ? corner.X - 1 : corner.X), row = (corner.IsFrom ? corner.Y - 1 : corner.Y), rowsBelow = 0;
		Span& columns = GetSpan(0, FloorDivide(column, Size));
		FindEdges(columns, 0, FloorDivide(column, Size));
		for (const Run& run : columns.Lines[PositiveModulo(column, Size) + 1].Joined) {
			if (run.Owner == corner.Material && (corner.IsFrom ? run.From : run.To) == corner.Y) {
				seam.Edge = GetEdgePoint(run, 0, column, corner.IsFrom);
				rowsBelow = (corner.IsFrom ? run.FromCut : run.ToCut);
			}
		}
		if (seam.Edge.Strip == nullptr) {
			return seam;
		}
		Span& rows = GetSpan(1, FloorDivide(row, Size));
		FindEdges(rows, 1, FloorDivide(row, Size));
		std::int32_t nearest = Size / 2;
		for (const Run& run : rows.Lines[PositiveModulo(row, Size) + 1].Joined) {
			std::int32_t distance = std::abs((corner.IsRight ? run.From : run.To) - corner.X);
			if (run.Owner == corner.Material && distance < nearest) {
				nearest = distance;
				seam.Wall = GetEdgePoint(run, 1, row, corner.IsRight);
			}
		}

		// Rows the edge has something in, down to the tile if there's one
		std::int32_t last = rowsBelow - 1;
		seam.First = -seam.Edge.Strip->Offset - 1;
		if (const Texture* tile = GetInnerTile(corner)) {
			last = std::min(last, corner.IsFrom ? GetInnerTilePosition(corner).Y - corner.Y - 1 : corner.Y - 1 - (GetInnerTilePosition(corner).Y + tile->Height));
		}
		std::int32_t count = last - seam.First + 1, reach = std::clamp<std::int32_t>((seam.Wall.Strip != nullptr ? std::max<std::int32_t>(seam.Wall.Strip->UsualHeight, 0) : 0) + 8, 8, MostOverWall), width = 2 * reach;
		if (count <= 0) {
			return seam;
		}
		// What is there without the edge, the wall above it, or the inside below it
		auto getWall = [&](Vector2i position) {
			Vector2i pixel = corner.ToPixel(position);
			if (position.Y < 0) {
				std::int32_t depth;
				std::size_t i = FindPastPixel(seam.Wall, pixel.Y, corner.IsRight ? pixel.X : -1 - pixel.X, depth);
				const Texture* strip = seam.Wall.Strip;
				if (strip != nullptr && i < strip->Pixels.size() && depth < seam.Wall.Cut) {
					return (strip->Pixels[i] != 0 ? Sample{ strip->Pixels[i], strip->TrueColor, strip->Cracks[i] != 0, false } : Sample{ 0, false, false, true });
				}
				if (depth < 0 || (strip == nullptr && position.X < 0)) {
					return Sample{ 0, false, false, true };
				}
			}
			return GetInside(material, pixel.X, pixel.Y);
		};
		SmallVector<std::uint32_t, 0> differences, costs;
		SmallVector<std::int8_t, 0> steps;
		differences.resize(std::size_t(count) * std::size_t(width), 0);
		for (std::int32_t r = 0; r < count; r++) {
			for (std::int32_t c = 0; c < width; c++) {
				Vector2i position(c - reach, seam.First + r);
				Sample edge = GetPastEdge(seam, position);
				if (!edge.IsGap) {
					differences[std::size_t(r * width + c)] = GetJointCost(getWall(position), edge, true);
				}
			}
		}
		// Grass ends in a point there, anything else is just cut off, and the ground isn't left without what is on it
		constexpr std::uint32_t LostCost = 20000, Impossible = 100000000;
		bool isPointed = (corner.IsFrom && seam.Edge.Strip->IsRough && !seam.Edge.Strip->IsTurned);
		auto getExpected = [&](std::int32_t row) {
			float middle = float(rowsBelow) * 0.45f;
			return (isPointed ? std::max<std::int32_t>(std::int32_t(float(PointedLength) * (1.0f - std::abs(float(row) - middle) / std::max(middle, 1.0f))), 0) : 0);
		};
		// The more it's seen anywhere, the more that matters
		std::uint64_t all = 0, seen = 0;
		for (std::uint32_t difference : differences) {
			all += (difference < MissingCost ? difference : 0);
			seen += (difference > 0 && difference < MissingCost ? 1 : 0);
		}
		std::uint32_t expectedCost = OverWallCost + std::uint32_t(all / std::max<std::uint64_t>(seen, 1) / 2);
		// The joint is before one of the columns, from row to row
		std::int32_t joints = width + 1;
		costs.resize(std::size_t(count) * std::size_t(joints), 0);
		steps.resize(costs.size(), 0);
		for (std::int32_t r = 0; r < count; r++) {
			const std::uint32_t* difference = &differences[std::size_t(r * width)];
			std::int32_t expected = getExpected(seam.First + r) + reach;
			std::uint32_t lost[2 * MostOverWall + 1] = {};
			for (std::int32_t c = reach - 1; c >= 0; c--) {
				lost[c] = lost[c + 1] + (difference[c] >= MissingCost ? LostCost : 0);
			}
			for (std::int32_t j = 0; j < joints; j++) {
				std::uint32_t own = difference[std::max<std::int32_t>(j - 1, 0)] + difference[std::min(j, width - 1)] + std::uint32_t(std::abs(j - expected)) * expectedCost;
				own += (j < reach ? (seam.First + r >= 0 ? Impossible : lost[j]) : 0);
				std::uint32_t best = (r > 0 ? costs[std::size_t((r - 1) * joints + j)] : 0);
				for (std::int32_t direction = -1; direction <= 1 && r > 0; direction += 2) {
					std::uint32_t across = 0;
					for (std::int32_t step = 1; step <= MaxCutStep && j + step * direction >= 0 && j + step * direction < joints; step++) {
						across += difference[direction < 0 ? j - step : j + step - 1] / 2 + CutStepCost;
						std::uint32_t cost = costs[std::size_t((r - 1) * joints + j + step * direction)] + across;
						if (cost < best) {
							best = cost;
							steps[std::size_t(r * joints + j)] = std::int8_t(step * direction);
						}
					}
				}
				costs[std::size_t(r * joints + j)] = best + own;
			}
		}
		// What goes over the wall ends below as well
		std::uint32_t bestCost = UINT32_MAX, ending = 0;
		std::int32_t joint = reach;
		for (std::int32_t j = 0; j < joints; j++) {
			ending += (j > reach ? differences[std::size_t((count - 1) * width + j - 1)] / 2 : 0);
			std::uint32_t cost = costs[std::size_t((count - 1) * joints + j)] + ending;
			if (cost < bestCost) {
				bestCost = cost;
				joint = j;
			}
		}
		seam.Joints.resize(std::size_t(count), 0);
		for (std::int32_t r = count - 1; r >= 0; r--) {
			seam.Joints[std::size_t(r)] = std::int8_t(joint - reach);
			joint += steps[std::size_t(r * joints + joint)];
		}
		return seam;
	}

	void TerrainRaster::AddInnerCorner(Sample& sample, const InnerCorner& corner, std::int32_t x, std::int32_t y)
	{
		// Pixels along the sides in the ground within which the tile goes over into it
		constexpr std::int32_t Border = 5;
		// How much of the other side there is right beside the joint
		constexpr std::int32_t BesideJoint = FullWeight / 3;
		Vector2i position = corner.FromPixel(x, y);
		const Material& material = GetMaterial(corner.Material);
		if (const Texture* tile = GetInnerTile(corner)) {
			const Texture& wall = material.Strips[corner.IsRight ? TerrainMaterial::Left : TerrainMaterial::Right];
			Vector2i offset = Vector2i(x, y) - GetInnerTilePosition(corner);
			if (offset.Y < 0 && corner.IsFrom && position.Y >= 0 && !wall.IsEmpty()) {
				// The wall goes on down to it below the edge of the surface
				if (position.X >= 0 && position.X < wall.Least) {
					std::uint32_t pixel = wall.Pixels[std::size_t(position.X + wall.Offset) * std::size_t(wall.Width) + std::size_t(wall.GetColumn(y))];
					if (pixel != 0) {
						sample = Sample{ pixel, wall.TrueColor, false, false };
					}
				}
			} else if (offset.X >= 0 && offset.Y >= 0 && offset.X < Size && offset.Y < tile->Height) {
				std::uint32_t pixel = tile->Pixels[std::size_t(offset.Y * Size + offset.X)];
				if (pixel != 0) {
					std::int32_t inner = std::min(corner.IsRight ? Size - 1 - offset.X : offset.X, corner.IsFrom ? tile->Height - 1 - offset.Y : offset.Y);
					// In the wall above the edge too
					inner = (position.X >= 0 && position.Y < 0 && tile->Height > Size ? std::min(inner, corner.IsFrom ? offset.Y : tile->Height - 1 - offset.Y) : inner);
					Sample over = { pixel, tile->TrueColor, false, false };
					sample = (inner >= Border || sample.IsGap ? over : MixColors(material, sample, over, (2 * inner + 1) * FullWeight / (2 * Border)));
				}
				return;
			}
		}
		if (position.X < -MostOverWall - 1 || position.X > MostOverWall + 1) {
			return;
		}
		const InnerSeam& seam = GetInnerSeam(corner);
		std::uint32_t row = std::uint32_t(position.Y - seam.First);
		if (row >= seam.Joints.size()) {
			return;
		}
		std::int32_t distance = position.X - seam.Joints[row];
		if (position.X >= 0 && distance <= 0) {
			// What is on the surface goes over the wall
			Sample edge = GetPastEdge(seam, position);
			if (!edge.IsGap) {
				sample = (distance < -1 || sample.IsGap ? (distance < 0 ? edge : sample) : MixColors(material, sample, edge, distance < 0 ? FullWeight - BesideJoint : BesideJoint));
			}
		} else if (position.X < 0 && position.Y >= 0 && distance >= -1) {
			// It ends before the wall
			Sample inside = GetInside(material, x, y);
			sample = (distance > 0 || sample.IsGap ? inside : MixColors(material, inside, sample, distance < 0 ? FullWeight - BesideJoint : BesideJoint));
		}
	}

	TerrainRaster::CornerOverhang TerrainRaster::GetInnerOverhang(const InnerCorner& corner, std::int32_t x, std::int32_t y, std::uint32_t& pixel)
	{
		Vector2i position = corner.FromPixel(x, y);
		if (position.X >= 0 || position.Y >= 0) {
			return CornerOverhang::None;
		}
		if (const Texture* tile = GetInnerTile(corner)) {
			Vector2i offset = Vector2i(x, y) - GetInnerTilePosition(corner);
			if (offset.X >= 0 && offset.Y >= 0 && offset.X < Size && offset.Y < tile->Height) {
				pixel = tile->Pixels[std::size_t(offset.Y * Size + offset.X)];
				return CornerOverhang::Tile;
			}
		}
		if (position.X < -MostOverWall) {
			return CornerOverhang::None;
		}
		const InnerSeam& seam = GetInnerSeam(corner);
		std::uint32_t row = std::uint32_t(position.Y - seam.First);
		return (row < seam.Joints.size() && position.X >= seam.Joints[row] ? CornerOverhang::NoEdge : CornerOverhang::None);
	}

	bool TerrainRaster::EndsInTile(std::int32_t axis, const Run& run, bool isFrom, std::int32_t end, bool isAhead)
	{
		// A surface ends beside a wall, a wall above a surface or below a ceiling
		std::int32_t x = (axis == 0 ? (isAhead ? end + 1 : end) : (isFrom ? run.From : run.To)), y = (axis == 0 ? (isFrom ? run.From : run.To) : (isAhead ? end + 1 : end));
		bool isRight = (axis == 0 ? isAhead : isFrom), isSurface = (axis == 0 ? isFrom : isAhead);
		for (const InnerCorner& corner : GetInnerCorners(FloorDivide(isRight ? x - 1 : x, Size))) {
			if (corner.Material == run.Owner && corner.IsRight == isRight && corner.IsFrom == isSurface && std::abs(corner.X - x) <= 1 && std::abs(corner.Y - y) <= 2 && GetInnerTile(corner) != nullptr) {
				return true;
			}
		}
		return false;
	}

	bool TerrainRaster::IsBesideEmptyCorner(const Run& row, bool isFrom, std::int32_t y)
	{
		const Material& material = GetMaterial(row.Owner);
		if (material.Corners[TerrainMaterial::TopLeft].IsEmpty() && material.Corners[TerrainMaterial::TopRight].IsEmpty()) {
			return false;
		}
		std::int32_t x = (isFrom ? row.From : row.To - 1), index = FloorDivide(x, Size);
		Span& span = GetSpan(0, index);
		FindEdges(span, 0, index);
		const Run* column = FindRun(span.Lines[PositiveModulo(x, Size) + 1].Joined, row.Owner, y);
		if (column == nullptr || column->FromSide != TerrainMaterial::Top || y - column->From >= Size) {
			return false;
		}
		EnsureCuts(column->FromGroup);
		if (column->FromCorner == 0) {
			return false;
		}
		const Texture& tile = GetTexture(material, TerrainMaterial::Top, column->FromCorner);
		// The wall begins below all that's empty there
		std::int32_t offset = material.Strips[TerrainMaterial::Top].Offset;
		for (std::int32_t v = offset + y - column->From; v < std::min(tile.Height, offset + Size); v++) {
			if (tile.Pixels[std::size_t(v) * std::size_t(tile.Width) + std::size_t((column->FromCorner - 1) % Size)] == 0) {
				return true;
			}
		}
		return false;
	}

	std::int32_t TerrainRaster::GetOutlineWeight(const Material& material, const Run* row, std::int32_t x, const Run* column, std::int32_t y) const
	{
		std::int32_t width = material.Source.Outline;
		float darkest = 0.0f;
		if (width <= 0) {
			return 0;
		}
		for (std::int32_t axis = 0; axis < 2; axis++) {
			const Run* run = (axis == 0 ? column : row);
			for (bool isFrom : { true, false }) {
				if (run == nullptr || (isFrom ? run->FromSide : run->ToSide) >= 0 || !(isFrom ? run->FromOpen : run->ToOpen)) {
					continue;
				}
				std::int32_t position = (axis == 0 ? y : x), depth = (isFrom ? position - run->From : run->To - 1 - position);
				const Segment& segment = _segments[std::size_t(isFrom ? run->FromSegment : run->ToSegment)];
				if (segment.IsFlat != (axis == 0) || depth < 0 || depth >= width * 5 || _shapes[std::size_t(segment.Shape)].IsGround) {
					continue;
				}
				Vector2f direction = segment.To - segment.From;
				bool isStraight = ((axis == 0 ? direction.Y : direction.X) == 0.0f);
				if (isStraight && depth > width) {
					continue;
				}
				float distance = (float(depth) + 0.5f) * (isStraight ? 1.0f : std::abs(axis == 0 ? direction.X : direction.Y) / std::max(direction.Length(), 0.01f));
				float part = std::max(1.0f - distance / (float(width) + 0.5f), 0.0f);
				darkest = std::max(darkest, part * part * (axis == 0 && isFrom ? SurfaceOutlineStrength : OutlineStrength));
			}
		}
		return std::int32_t(darkest * float(FullWeight) + 0.5f);
	}

	bool TerrainRaster::IsBesideOverhang(const Run& row, bool isFrom, std::int32_t y)
	{
		if ((isFrom ? row.FromSide : row.ToSide) < 0) {
			return false;
		}
		const Material& material = GetMaterial(row.Owner);
		std::int32_t beside = (isFrom ? row.From - 1 : row.To);
		const SmallVectorImpl<Run>& runs = GetSpan(0, FloorDivide(beside, Size)).Lines[PositiveModulo(beside, Size) + 1].Joined;
		return std::any_of(runs.begin(), runs.end(), [&](const Run& run) {
			return (run.Owner == row.Owner && ((run.FromSide == TerrainMaterial::Top && y < run.From && run.From - y <= material.Strips[TerrainMaterial::Top].UsualHeight) ||
				(run.ToSide == TerrainMaterial::Bottom && y >= run.To && y - run.To < material.Strips[TerrainMaterial::Bottom].UsualHeight)));
		});
	}

	TerrainRaster::Sample TerrainRaster::Compose(const Material& material, std::int32_t x, std::int32_t y, const Run* row, const Run* column, std::int32_t layer)
	{
		Sample inside = GetInside(material, x, y), sample = inside;
		if (row != nullptr) {
			if (layer >= Layer::FirstWall) {
				AddStrip(sample, material, *row, 1, true, std::max<std::int32_t>(x - row->From + 1, 1), y);
			}
			if (layer >= Layer::SecondWall) {
				AddStrip(sample, material, *row, 1, false, std::max<std::int32_t>(row->To - x, 1), y);
			}
		}
		if (column != nullptr) {
			if (layer >= Layer::Ceiling) {
				AddStrip(sample, material, *column, 0, false, column->To - y, x);
			}
			if (layer >= Layer::Surface) {
				AddStrip(sample, material, *column, 0, true, y - column->From + 1, x);
			}
			if (layer >= Layer::CeilingCorners && column->To - y <= Size) {
				EnsureCuts(column->ToGroup);
				AddCorner(sample, column->ToPatch, column->ToCorner, column->To - y);
			}
			if (layer >= Layer::SurfaceCorners && y - column->From + 1 <= Size) {
				EnsureCuts(column->FromGroup);
				AddCorner(sample, column->FromPatch, column->FromCorner, y - column->From + 1);
			}
		}
		if (layer >= Layer::SurfaceCorners && !sample.IsGap) {
			// Where it ends in ground that was there, that goes on as the inside, so the walls and the surface have to as well
			std::int32_t weight = std::max(GetGroundWeight(material, column, y, row, x), GetGroundWeight(material, row, x, column, y));
			if (weight > 0) {
				sample = MixColors(material, sample, inside, weight);
			}
		}
		return sample;
	}

	std::int32_t TerrainRaster::GetGroundWeight(const Material& material, const Run* run, std::int32_t position, const Run* across, std::int32_t acrossPosition) const
	{
		if (run == nullptr) {
			return 0;
		}
		std::int32_t distance = GroundReach;
		if (run->IsFromGround) {
			distance = std::min(distance, position - run->From);
		}
		if (run->IsToGround) {
			distance = std::min(distance, run->To - 1 - position);
		}
		if (distance >= GroundReach) {
			return 0;
		}
		// What is on the edges beside it stays, as grass on the surface that comes to a wall
		std::int32_t weight = (GroundReach - distance) * FullWeight / GroundReach;
		if (across != nullptr) {
			for (bool isFrom : { true, false }) {
				std::int32_t side = (isFrom ? across->FromSide : across->ToSide);
				if (side >= 0) {
					std::int32_t depth = (isFrom ? acrossPosition - across->From : across->To - 1 - acrossPosition), kept = (material.Strips[side].Least > MinCut ? material.Strips[side].Least : MinCut / 2);
					weight = std::min(weight, std::max<std::int32_t>(depth - kept, 0) * FullWeight / GroundReach);
				}
			}
		}
		return weight;
	}

	TerrainRaster::Sample TerrainRaster::ComposeAt(std::int32_t material, std::int32_t x, std::int32_t y, const Run* column, std::int32_t layer)
	{
		std::int32_t index = FloorDivide(y, Size);
		Span& rows = GetSpan(1, index);
		FindEdges(rows, 1, index);
		return Compose(GetMaterial(material), x, y, FindRowRun(rows.Lines[PositiveModulo(y, Size) + 1].Joined, material, x), column, layer);
	}

	std::int32_t TerrainRaster::FindCorner(const Run& run, std::int32_t x, bool isRight, bool isFrom)
	{
		std::int32_t material = run.Owner, edge = (isFrom ? run.From : run.To);
		for (std::size_t i = 0; i < _corners.size(); i++) {
			const CornerPatch& patch = *_corners[i];
			if (patch.X == x && patch.Edge == edge && patch.Material == material && patch.IsRight == isRight && patch.IsFrom == isFrom) {
				return std::int32_t(i);
			}
		}
		auto patch = std::make_unique<CornerPatch>();
		patch->Material = material;
		patch->X = x;
		patch->Edge = edge;
		patch->IsRight = isRight;
		patch->IsFrom = isFrom;
		std::int32_t offset = GetMaterial(material).Strips[isFrom ? TerrainMaterial::Top : TerrainMaterial::Bottom].Offset, step = (isRight ? -1 : 1);
		patch->Inset = GetMaterial(material).CornerInsets[(isFrom ? TerrainMaterial::TopLeft : TerrainMaterial::BottomLeft) + (isRight ? 1 : 0)];
		const Texture& strip = GetMaterial(material).Strips[TerrainMaterial::Top];
		const Texture& tile = GetMaterial(material).Corners[isRight ? TerrainMaterial::TopRight : TerrainMaterial::TopLeft];
		if (isFrom && !strip.IsTurned && strip.Fitted <= 0 && _segments[std::size_t(run.FromSegment)].IsStraight() && !strip.Heights.empty() && !tile.Heights.empty()) {
			// How much higher or lower the strip goes on beside it, and how high it would end without the tile
			constexpr std::int32_t MostDifference = 8;
			std::int32_t width = Size - patch->Inset, beside = strip.Heights[std::size_t(strip.GetColumn(GetAlong(run.FromSegment, 0, x + step * width)))];
			std::int32_t atTile = tile.Heights[std::size_t(isRight ? Size - width : width - 1)], atEnd = strip.Heights[std::size_t(strip.GetColumn(GetAlong(run.FromSegment, 0, x)))];
			patch->IsUnused = (std::abs(beside - atTile) > std::max<std::int32_t>(atEnd, 0) + MostDifference);
		}
		if (PositiveModulo(x, Size) == (isRight ? Size - 1 - patch->Inset : patch->Inset) && PositiveModulo(isFrom ? edge - offset : edge + offset, Size) == 0) {
			// Flat, and with enough room for the tiles of the other corners
			std::int32_t count = 0, thickness = (GetMaterial(material).Strips[isFrom ? TerrainMaterial::Bottom : TerrainMaterial::Top].IsEmpty() ? Size : 2 * Size);
			for (; count < 2 * Size; count++) {
				std::int32_t next = x + count * step;
				const Line& line = GetSpan(0, FloorDivide(next, Size)).Lines[PositiveModulo(next, Size) + 1];
				if (std::none_of(line.Joined.begin(), line.Joined.end(), [&](const Run& run) { return (run.Owner == material && (isFrom ? run.From : run.To) == edge && run.To - run.From >= thickness); })) {
					break;
				}
			}
			// And nothing beside it, as a wall that leans out, its side would end in the middle of the ground
			const Line& outside = GetSpan(0, FloorDivide(x - step, Size)).Lines[PositiveModulo(x - step, Size) + 1];
			patch->IsWhole = (count == 2 * Size && std::none_of(outside.Joined.begin(), outside.Joined.end(), [&](const Run& run) {
				return (run.Owner == material && (isFrom ? run.From < edge + Size && run.To > edge : run.To > edge - Size && run.From < edge));
			}));
		}
		_corners.push_back(Death::move(patch));
		return std::int32_t(_corners.size()) - 1;
	}

	void TerrainRaster::CutCorner(CornerPatch& patch)
	{
		// Pixels from the corner along both edges that are always taken from the tile, at least as deep as what is on the edge
		constexpr std::int32_t Core = 10;
		// Most pixels that aren't seen along the side of the tile beside a leaning wall
		constexpr std::int32_t MostRough = 5;
		patch.IsCut = true;
		const Material& material = GetMaterial(patch.Material);
		std::int32_t side = (patch.IsFrom ? TerrainMaterial::Top : TerrainMaterial::Bottom), oppositeSide = (patch.IsFrom ? TerrainMaterial::Bottom : TerrainMaterial::Top);
		const Texture& tile = GetTexture(material, side, patch.IsRight ? Size + 1 : 1);
		std::int32_t offset = material.Strips[side].Offset, height = std::min(tile.Height - offset, Size), step = (patch.IsRight ? -1 : 1);
		if (patch.IsWhole) {
			std::fill_n(patch.Rows, height, ~0u >> patch.Inset);
			return;
		}

		// The columns from the end, the other end of something narrow has its own tile
		const Run* columns[2 * Size];
		std::int32_t count = 0;
		auto findLine = [this](std::int32_t x) -> Line& {
			std::int32_t index = FloorDivide(x, Size);
			Span& span = GetSpan(0, index);
			FindEdges(span, 0, index);
			return span.Lines[PositiveModulo(x, Size) + 1];
		};
		for (const Run& run : findLine(patch.X).Joined) {
			if (run.Owner == patch.Material && (patch.IsFrom ? run.From : run.To) == patch.Edge) {
				columns[count++] = &run;
				break;
			}
		}
		while (count > 0 && count < 2 * Size) {
			const Run* next = FindNext(findLine(patch.X + count * step), *columns[count - 1], patch.IsFrom);
			if (next == nullptr) {
				break;
			}
			columns[count++] = next;
		}
		std::int32_t width = std::min(count == 2 * Size ? Size : (count + (patch.IsRight ? 0 : 1)) / 2, Size - patch.Inset);
		if (width <= 0) {
			return;
		}

		// Where both pixels of the tile and of what is under it are, the cheapest cut between the corner and the rest
		constexpr std::int32_t MaxNodes = Size * Size;
		auto toNode = [](std::int32_t u, std::int32_t v) { return v * Size + u; };
		Sample under[MaxNodes], over[MaxNodes];
		std::uint32_t costs[MaxNodes] = {};
		// 1 in the corner, 2 out of it
		std::uint8_t fixed[MaxNodes] = {};
		std::int32_t coreDepth = std::max(material.Strips[side].Least + 2, Core);
		std::int32_t leastOther = (material.Strips[oppositeSide].IsEmpty() ? 0 : material.Strips[oppositeSide].Least);
		bool isOutsideOpen[Size];
		const Line& outside = findLine(patch.X - step);
		for (std::int32_t v = 0; v < height; v++) {
			std::int32_t y = (patch.IsFrom ? columns[0]->From + v : columns[0]->To - 1 - v);
			isOutsideOpen[v] = (FindRun(outside.Joined, patch.Material, y) == nullptr);
		}
		// What the tile has cut off can be cut off only if the terrain doesn't go on beside any of it, as next to a leaning
		// wall, otherwise only a part of it would be
		bool canCutOff = true;
		for (std::int32_t v = 0; v < height && canCutOff; v++) {
			if (tile.Pixels[std::size_t(v + offset) * std::size_t(Size) + std::size_t(patch.IsRight ? Size - 1 : 0)] != 0) {
				break;
			}
			canCutOff = isOutsideOpen[v];
		}
		// Otherwise its side can be as rough as it is, but only a little where the wall comes out from behind it
		std::int32_t mostOpen[Size] = {};
		for (std::int32_t v = height - 1, open = INT32_MAX / 2; v >= 0; v--) {
			open = (isOutsideOpen[v] ? open + 1 : 0);
			mostOpen[v] = std::min(open / 2, MostRough);
		}
		for (std::int32_t u = 0; u < width; u++) {
			const Run& column = *columns[u];
			std::int32_t x = patch.X + u * step, thickness = column.To - column.From;
			std::int32_t deepest = ((patch.IsFrom ? column.ToSide : column.FromSide) >= 0 ? std::max(thickness - leastOther, thickness / 2) : thickness);
			for (std::int32_t v = 0; v < height; v++) {
				std::int32_t node = toNode(u, v);
				std::size_t i = std::size_t(v + offset) * std::size_t(Size) + std::size_t(patch.IsRight ? Size - 1 - u : u);
				std::uint32_t pixel = tile.Pixels[i];
				over[node] = Sample{ pixel, tile.TrueColor, tile.Cracks[i] != 0, pixel == 0 };
				if (v >= deepest) {
					fixed[node] = 2;
					costs[node] = 0;
					continue;
				}
				std::int32_t y = (patch.IsFrom ? column.From + v : column.To - 1 - v);
				under[node] = ComposeAt(patch.Material, x, y, &column, patch.IsFrom ? Layer::CeilingCorners : Layer::Surface);
				costs[node] = GetJointCost(under[node], over[node], true);
				bool isLast = ((u == width - 1 && count > width) || v == height - 1);
				bool isHole = (over[node].IsGap && (!isOutsideOpen[v] || (!canCutOff && u > mostOpen[v])));
				// Below what is on the edge its side would end in the middle of the ground, where the wall comes out from behind it
				bool isInGround = (u == 0 && v >= coreDepth && !isOutsideOpen[v]);
				if (isLast || isHole || isInGround) {
					fixed[node] = 2;
				} else if (u < Core && v < coreDepth && u + v < Core + coreDepth - 6) {
					fixed[node] = 1;
				}
			}
		}
		// The colors around a joint are mixed, so it shouldn't be right beside something else either
		std::uint32_t nearCosts[MaxNodes];
		for (std::int32_t v = 0; v < Size; v++) {
			for (std::int32_t u = 0; u < Size; u++) {
				std::uint32_t most = 0;
				for (std::int32_t nv = std::max<std::int32_t>(v - 1, 0); nv <= std::min(v + 1, height - 1) && u < width; nv++) {
					for (std::int32_t nu = std::max<std::int32_t>(u - 1, 0); nu <= std::min(u + 1, width - 1); nu++) {
						most = std::max(most, costs[toNode(nu, nv)]);
					}
				}
				nearCosts[toNode(u, v)] = most;
			}
		}
		for (std::int32_t node = 0; node < MaxNodes; node++) {
			costs[node] = (costs[node] + nearCosts[node]) / 2;
		}
		// What is cut off from the tile at the corner is cut off here too
		SmallVector<std::int32_t, 0> queue;
		auto spread = [&](std::int32_t u, std::int32_t v) {
			if (u >= 0 && v >= 0 && u < width && v < height) {
				std::int32_t node = toNode(u, v);
				if (over[node].IsGap && fixed[node] == 0) {
					fixed[node] = 1;
					queue.push_back(node);
				}
			}
		};
		for (std::int32_t node = 0; node < MaxNodes; node++) {
			if (fixed[node] == 1 && over[node].IsGap) {
				queue.push_back(node);
			}
		}
		for (std::size_t i = 0; i < queue.size(); i++) {
			std::int32_t u = queue[i] % Size, v = queue[i] / Size;
			spread(u - 1, v);
			spread(u + 1, v);
			spread(u, v - 1);
			spread(u, v + 1);
		}

		// Capacities to the right [0], down [1], to the left [2] and up [3], and out of the end of the edge
		constexpr std::int32_t Steps[] = { 1, Size, -1, -Size };
		std::uint32_t capacities[4][MaxNodes] = {};
		std::uint32_t outCapacities[MaxNodes] = {};
		for (std::int32_t v = 0; v < height; v++) {
			for (std::int32_t u = 0; u < width; u++) {
				std::int32_t node = toNode(u, v);
				if (u + 1 < width) {
					capacities[0][node] = capacities[2][node + 1] = costs[node] + costs[node + 1] + CutStepCost;
				}
				if (v + 1 < height) {
					capacities[1][node] = capacities[3][node + Size] = costs[node] + costs[node + Size] + CutStepCost;
				}
				if (u == 0 && !isOutsideOpen[v]) {
					outCapacities[node] = costs[node] * 2 + CutStepCost;
				}
			}
		}
		std::int32_t levels[MaxNodes], nextStep[MaxNodes];
		auto findLevels = [&]() {
			std::fill(std::begin(levels), std::end(levels), -1);
			queue.clear();
			for (std::int32_t node = 0; node < MaxNodes; node++) {
				if (fixed[node] == 1) {
					levels[node] = 0;
					queue.push_back(node);
				}
			}
			bool isReached = false;
			for (std::size_t i = 0; i < queue.size(); i++) {
				std::int32_t node = queue[i];
				if (fixed[node] == 2 || outCapacities[node] > 0) {
					isReached = true;
					if (fixed[node] == 2) {
						continue;
					}
				}
				for (std::int32_t direction = 0; direction < 4; direction++) {
					if (capacities[direction][node] > 0 && levels[node + Steps[direction]] < 0) {
						levels[node + Steps[direction]] = levels[node] + 1;
						queue.push_back(node + Steps[direction]);
					}
				}
			}
			return isReached;
		};
		auto push = [&](auto&& self, std::int32_t node, std::uint32_t amount) -> std::uint32_t {
			if (fixed[node] == 2) {
				return amount;
			}
			if (outCapacities[node] > 0) {
				std::uint32_t passed = std::min(amount, outCapacities[node]);
				outCapacities[node] -= passed;
				return passed;
			}
			for (; nextStep[node] < 4; nextStep[node]++) {
				std::int32_t direction = nextStep[node];
				if (capacities[direction][node] == 0 || levels[node + Steps[direction]] != levels[node] + 1) {
					continue;
				}
				std::uint32_t passed = self(self, node + Steps[direction], std::min(amount, capacities[direction][node]));
				if (passed > 0) {
					capacities[direction][node] -= passed;
					capacities[(direction + 2) % 4][node + Steps[direction]] += passed;
					return passed;
				}
			}
			return 0;
		};
		while (findLevels()) {
			std::fill(std::begin(nextStep), std::end(nextStep), 0);
			bool any = false;
			for (std::int32_t node = 0; node < MaxNodes; node++) {
				if (fixed[node] != 1) {
					continue;
				}
				while (push(push, node, UINT32_MAX) > 0) {
					any = true;
				}
			}
			if (!any) {
				break;
			}
		}
		for (std::int32_t node = 0; node < MaxNodes; node++) {
			if (levels[node] >= 0 && fixed[node] != 2) {
				patch.Rows[node / Size] |= 1u << (node % Size);
			}
		}
		// Beside a leaning wall the colors go over into it as well
		bool isCutOff[Size] = {};
		for (std::int32_t v = 0; v < height; v++) {
			isCutOff[v] = !isOutsideOpen[v];
		}
		std::uint8_t isTaken[MaxNodes];
		for (std::int32_t node = 0; node < MaxNodes; node++) {
			isTaken[node] = (patch.Contains(node % Size, node / Size) ? 1 : 0);
		}
		GetWeights(isTaken, GetSeam(_shapes[_segments[patch.IsFrom ? columns[0]->FromSegment : columns[0]->ToSegment].Shape].Source->Blend), patch.Weights, isCutOff);
		for (std::int32_t node = 0; node < MaxNodes; node++) {
			std::int32_t u = node % Size, v = node / Size;
			if (u >= width || v >= height) {
				// There's nothing of the tile there
				patch.Weights[v][u] = 0;
			}
		}
	}

	void TerrainRaster::FindEdges(Span& span, std::int32_t axis, std::int32_t index)
	{
		if (span.HasEdges) {
			return;
		}
		span.HasEdges = true;
		for (bool isFrom : { true, false }) {
			for (std::int32_t first = 1; first <= Size; first++) {
				for (Run& start : span.Lines[first].Joined) {
					if ((isFrom ? start.FromSide : start.ToSide) < 0 || (first > 1 && FindNext(span.Lines[first - 1], start, isFrom) != nullptr)) {
						continue;
					}
					// One that runs into another one is cut after it, they have the same runs from there on
					Run* runs[Size];
					std::int32_t count = 0, group = -1;
					for (Run* run = &start; run != nullptr && group < 0; ) {
						group = (isFrom ? run->FromGroup : run->ToGroup);
						if (group < 0) {
							runs[count++] = run;
							run = (first + count <= Size ? FindNext(span.Lines[first + count], *run, isFrom) : nullptr);
						}
					}
					if (group < 0) {
						group = std::int32_t(_cutGroups.size());
						_cutGroups.push_back(CutGroup{ &span, axis, index, isFrom, false, false, {} });
					}
					_cutGroups[std::size_t(group)].Edges.push_back(CutGroup::Edge{ &start, first });
					for (std::int32_t i = 0; i < count; i++) {
						(isFrom ? runs[i]->FromGroup : runs[i]->ToGroup) = group;
					}
				}
			}
		}
	}

	const TerrainRaster::Texture* TerrainRaster::GetTurnedInto(const Run& run, std::int32_t axis, bool isFrom, bool isAhead) const
	{
		std::int32_t index = (isFrom ? run.FromSegment : run.ToSegment);
		const Segment& start = _segments[std::size_t(index)];
		float lines = (axis == 0 ? start.To.X - start.From.X : start.To.Y - start.From.Y);
		std::int32_t step = ((lines > 0.0f) == isAhead ? 1 : -1), side = GetSide(start, axis, isFrom);
		// Whether the inside is on the right of the outline, it's so all along it
		bool isRight = (((axis == 0) == (lines > 0.0f)) == isFrom);
		for (std::int32_t i = start.First; i < start.End; i++) {
			index += step;
			index = (index >= start.End ? start.First : (index < start.First ? start.End - 1 : index));
			const Segment& next = _segments[std::size_t(index)];
			bool isNextFrom = ((next.IsFlat ? next.To.X > next.From.X : next.To.Y < next.From.Y) == isRight);
			std::int32_t nextSide = GetSide(next, next.IsFlat ? 0 : 1, isNextFrom);
			if (next.IsFlat != start.IsFlat || next.Style != start.Style || nextSide != side) {
				return (nextSide >= 0 ? &GetMaterial(_shapes[std::size_t(next.Shape)].Material).Strips[nextSide] : nullptr);
			}
		}
		return nullptr;
	}

	void TerrainRaster::LinkEdge(const CutGroup& group, Run& start, std::int32_t first, EdgeLink& link)
	{
		Span& span = *group.Source;
		std::int32_t axis = group.Axis, position = group.Index * Size - 1;
		bool isFrom = group.IsFrom;
		link.First = link.Last = first;
		link.Runs[first] = &start;
		while (link.Last < Size) {
			Run* next = FindNext(span.Lines[link.Last + 1], *link.Runs[link.Last], isFrom);
			if (next == nullptr) {
				break;
			}
			link.Runs[++link.Last] = next;
		}
		link.Runs[0] = (first == 1 ? FindNext(span.Lines[0], start, isFrom) : nullptr);
		link.Runs[Size + 1] = (link.Last == Size ? FindNext(span.Lines[Size + 1], *link.Runs[Size], isFrom) : nullptr);
		link.Start = (link.Runs[0] != nullptr ? 0 : first);
		link.End = (link.Runs[Size + 1] != nullptr ? Size + 1 : link.Last);

		const Texture& strip = GetMaterial(start.Owner).Strips[isFrom ? start.FromSide : start.ToSide];
		std::int32_t depth = strip.Height - strip.Offset, farthest = std::max<std::int32_t>({ Size, InnerReach, std::int32_t(float(depth) / MitreSlope) + 1 });
		for (std::int32_t line = link.Start; line <= link.End; line++) {
			const Segment& segment = _segments[std::size_t(isFrom ? link.Runs[line]->FromSegment : link.Runs[line]->ToSegment)];
			std::int32_t blend = _shapes[std::size_t(segment.Shape)].Source->Blend;
			farthest = std::max(farthest, blend > 0 ? GetTaperLength(blend, strip.Height) : 0);
		}
		const Segment& segment = _segments[std::size_t(isFrom ? start.FromSegment : start.ToSegment)];
		float from = (axis == 0 ? segment.From.X : segment.From.Y), to = (axis == 0 ? segment.To.X : segment.To.Y);
		if (!segment.IsStraight() || std::min(from, to) > float(position + link.Start - farthest) || std::max(from, to) < float(position + link.End + farthest + 1)) {
			// Anything as near as the strip is thick can move it, by how the edge leans there
			farthest = std::max(farthest, std::max(strip.Offset + std::int32_t(SlopeSink), depth) + std::int32_t(SlopeReach) + 2);
		}
		link.EndBefore = FollowEdge(axis, position + link.Start, *link.Runs[link.Start], isFrom, false, farthest, link.Before);
		link.EndAfter = FollowEdge(axis, position + link.End, *link.Runs[link.End], isFrom, true, farthest, link.After);
	}

	void TerrainRaster::MakeProfile(const CutGroup& group, const EdgeLink& link, EdgeProfile& profile) const
	{
		using Piece = EdgeProfile::Piece;
		std::int32_t axis = group.Axis, side = (group.IsFrom ? link.Runs[link.First]->FromSide : link.Runs[link.First]->ToSide);
		bool isFrom = group.IsFrom;
		const Material& material = GetMaterial(link.Runs[link.First]->Owner);
		const Texture& strip = material.Strips[side];
		// Depths grow to the inside, whichever side the edge is on
		auto getDepth = [&](const Segment& segment, float line) {
			Vector2f a = (axis == 0 ? segment.From : Vector2f(segment.From.Y, segment.From.X)), b = (axis == 0 ? segment.To : Vector2f(segment.To.Y, segment.To.X));
			float depth = a.Y + (b.Y - a.Y) * (line - a.X) / (b.X - a.X);
			return (isFrom ? depth : -depth);
		};
		auto getAlong = [&](const Segment& segment, float line) { return segment.Along + (line - (axis == 0 ? segment.From.X : segment.From.Y)) * segment.AlongScale; };
		auto add = [&](const Segment& segment, Vector2f from, Vector2f to, float alongFrom, float alongTo) {
			if (to.X - from.X > 0.001f) {
				bool isStraight = (std::abs(to.Y - from.Y) <= Straight * (to.X - from.X));
				float deepest = GetLeaningDepth(strip, segment.IsLeaning ? 1.0f : std::abs(to.Y - from.Y) / (to.X - from.X));
				profile.Pieces.push_back(Piece{ from, to, alongFrom, alongTo, segment.JumpAt, segment.JumpBy, isStraight, segment.IsPlain, deepest, Vector2f(1.0f, 0.0f), 0.0f, 0.0f });
			}
		};

		float line = float(group.Index * Size - 1 + link.Start - std::int32_t(link.Before.size()));
		const Segment* last = nullptr;
		Vector2f from;
		float alongFrom = 0.0f;
		auto follow = [&](const Run* run) {
			const Segment& segment = _segments[std::size_t(isFrom ? run->FromSegment : run->ToSegment)];
			float middle = line + 0.5f, before = line - 0.5f;
			if (last == nullptr) {
				from = Vector2f(line, getDepth(segment, line));
				alongFrom = getAlong(segment, line);
			} else if (last != &segment) {
				// Where both cross each other between the two lines, or a step between them if they don't
				float a = getDepth(*last, before) - getDepth(segment, before), b = getDepth(*last, middle) - getDepth(segment, middle);
				float t = (a != b ? a / (a - b) : 0.5f);
				bool isCrossing = (t >= 0.0f && t <= 1.0f);
				float end = (isCrossing ? before + t : before), next = (isCrossing ? end : middle);
				Vector2f point(end, getDepth(*last, end)), nextPoint(next, getDepth(segment, next));
				add(*last, from, point, alongFrom, getAlong(*last, end));
				if (!isCrossing) {
					float along = getAlong(*last, end), alongNext = getAlong(segment, next);
					along = (segment.JumpBy == 0.0f ? last->GetAlong(along) : along);
					add(segment, point, nextPoint, std::abs(alongNext - along) <= MostInCorner ? along : alongNext - (next - end), alongNext);
				}
				from = (isCrossing ? point : nextPoint);
				alongFrom = getAlong(segment, next);
			}
			last = &segment;
			line += 1.0f;
		};
		for (std::size_t i = link.Before.size(); i-- > 0; ) {
			follow(link.Before[i]);
		}
		for (std::int32_t i = link.Start; i <= link.End; i++) {
			follow(link.Runs[i]);
		}
		for (const Run* run : link.After) {
			follow(run);
		}
		add(*last, from, Vector2f(line, getDepth(*last, line)), alongFrom, getAlong(*last, line));
		SmallVector<Piece, 0>& pieces = profile.Pieces;
		if (pieces.empty()) {
			return;
		}
		float ends[] = { pieces.front().From.X, pieces.back().To.X };

		// It goes on the same way past its ends
		constexpr float Past = 256.0f;
		{
			Piece before = pieces.front(), after = pieces.back();
			Vector2f slopeBefore = (before.To - before.From) / (before.To.X - before.From.X), slopeAfter = (after.To - after.From) / (after.To.X - after.From.X);
			before.AlongTo = before.AlongFrom;
			before.AlongFrom -= Past * (pieces.front().AlongTo - pieces.front().AlongFrom) / (before.To.X - before.From.X);
			before.To = before.From;
			before.From -= slopeBefore * Past;
			after.AlongFrom = after.AlongTo;
			after.AlongTo += Past * (pieces.back().AlongTo - pieces.back().AlongFrom) / (after.To.X - after.From.X);
			after.From = after.To;
			after.To += slopeAfter * Past;
			pieces.insert(pieces.begin(), before);
			pieces.push_back(after);
		}

		if (axis == 0 && isFrom && side == TerrainMaterial::Top && std::any_of(pieces.begin(), pieces.end(), [](const Piece& piece) { return !piece.IsStraight; })) {
			// On a slope it's seen a little higher than it's solid, as much as the flatter side of each place leans, so flat ground
			// stays so up to where a slope begins, but a peak isn't flat
			auto getSink = [&](float line) {
				float depth = profile.GetDepth(line), slope = std::min(std::abs(depth - profile.GetDepth(line - SlopeReach)), std::abs(profile.GetDepth(line + SlopeReach) - depth)) / SlopeReach;
				float sink = (slope < Straight ? 0.0f : SlopeSink * std::min(slope, 1.0f));
				for (std::int32_t i = 0; i < 2; i++) {
					// The tile at the end is right where the edge is
					bool hasTile = ((i == 0 ? link.EndBefore : link.EndAfter) == EdgeEnd::Corner && !material.Corners[TerrainMaterial::TopLeft + i].IsEmpty());
					sink *= (hasTile ? std::clamp(std::abs(line - ends[i]) / float(Size), 0.0f, 1.0f) : 1.0f);
				}
				return sink;
			};
			SmallVector<Piece, 0> moved;
			for (const Piece& piece : pieces) {
				float length = piece.To.X - piece.From.X, stops[6], sinks[6];
				std::int32_t count = 0;
				auto stop = [&](float line) {
					if (count == 0 || line > stops[count - 1] + 0.5f) {
						stops[count] = line;
						sinks[count++] = getSink(line);
					}
				};
				stop(piece.From.X);
				if (!piece.IsStraight && length > 8.0f) {
					bool isLong = (length > 2.0f * SlopeReach);
					stop(isLong ? piece.From.X + SlopeReach * 0.5f : piece.From.X + length * 0.25f);
					stop(isLong ? piece.From.X + SlopeReach : piece.From.X + length * 0.5f);
					if (isLong) {
						stop(piece.To.X - SlopeReach);
					}
					stop(isLong ? piece.To.X - SlopeReach * 0.5f : piece.From.X + length * 0.75f);
				}
				if (piece.To.X <= stops[count - 1] + 0.5f && count > 1) {
					count--;
				}
				stops[count] = piece.To.X;
				sinks[count++] = getSink(piece.To.X);
				for (std::int32_t i = 0; i + 1 < count; i++) {
					Piece part = piece;
					float a = (stops[i] - piece.From.X) / length, b = (stops[i + 1] - piece.From.X) / length;
					part.From = piece.From + (piece.To - piece.From) * a - Vector2f(0.0f, sinks[i]);
					part.To = piece.From + (piece.To - piece.From) * b - Vector2f(0.0f, sinks[i + 1]);
					part.AlongFrom = piece.AlongFrom + (piece.AlongTo - piece.AlongFrom) * a;
					part.AlongTo = piece.AlongFrom + (piece.AlongTo - piece.AlongFrom) * b;
					part.IsStraight = (piece.IsStraight && sinks[i] == 0.0f && sinks[i + 1] == 0.0f);
					moved.push_back(part);
				}
			}
			pieces = Death::move(moved);
		}

		float distance = 0.0f;
		for (Piece& piece : pieces) {
			Vector2f direction = piece.To - piece.From;
			piece.Length = (piece.IsStraight ? direction.X : direction.Length());
			piece.Direction = (piece.IsStraight ? Vector2f(1.0f, 0.0f) : direction / piece.Length);
			piece.Distance = distance;
			distance += piece.Length;
		}
		for (std::int32_t i = 0; i < 2; i++) {
			const Run* run = (i == 0 ? (link.Before.empty() ? link.Runs[link.Start] : link.Before.back()) : (link.After.empty() ? link.Runs[link.End] : link.After.back()));
			const Segment& segment = _segments[std::size_t(isFrom ? run->FromSegment : run->ToSegment)];
			std::int32_t blend = _shapes[std::size_t(segment.Shape)].Source->Blend;
			EdgeEnd end = (i == 0 ? link.EndBefore : link.EndAfter);
			bool isEnd = (end == EdgeEnd::Turn || (end == EdgeEnd::Corner && !segment.IsStraight()));
			profile.Ends[i] = (isEnd ? profile.GetDistance(ends[i]) : (i == 0 ? -1000000.0f : 1000000.0f));
			profile.HasCaps[i] = (isEnd && axis == 0 && strip.HasCaps[i]);
			if (end != EdgeEnd::Turn || blend <= 0) {
				continue;
			}
			// How thick a surface or a ceiling is where it runs out, a wall only comes as near to the edge as that one does
			auto getThinnest = [](const Texture& strip) { return (strip.IsTurned ? 1.0f : std::min(ThinnestScale, ThinnestOffset / float(std::max<std::int32_t>(strip.Offset, 1)))); };
			const Texture* other = GetTurnedInto(*run, axis, isFrom, i != 0);
			EdgeProfile::Turn& turn = profile.Turns[i];
			turn.Distance = profile.Ends[i];
			turn.Length = turn.OutsideLength = float(GetTaperLength(blend, strip.Height));
			if (axis == 0) {
				turn.IsThere = (!strip.IsTurned && other != &strip);
				turn.Inside = turn.Outside = getThinnest(strip);
			} else {
				float height = float(std::max<std::int32_t>(strip.UsualHeight, 1)), otherHeight = (other != nullptr ? float(std::max<std::int32_t>(other->UsualHeight, 0)) * getThinnest(*other) : 0.0f);
				turn.IsThere = (other != &strip);
				turn.OutsideLength = WallTaper + 2.0f * height;
				turn.Outside = std::clamp(otherHeight / height, LeastOutside, 1.0f);
			}
		}
	}

	float TerrainRaster::EdgeProfile::GetScale(float distance, bool isInside) const
	{
		float scale = 1.0f;
		for (std::int32_t i = 0; i < 2; i++) {
			const Turn& turn = Turns[i];
			float away = (i == 0 ? distance - turn.Distance : turn.Distance - distance), length = (isInside ? turn.Length : turn.OutsideLength);
			if (turn.IsThere && away < length) {
				float t = std::max(away / length, 0.0f), least = (isInside ? turn.Inside : turn.Outside);
				scale *= least + (1.0f - least) * t * (2.0f - t);
			}
		}
		return scale;
	}

	float TerrainRaster::EdgeProfile::GetRowsLeft(float distance, float below) const
	{
		float rows = below;
		for (std::int32_t i = 0; i < 2; i++) {
			const Turn& turn = Turns[i];
			float away = std::max(i == 0 ? distance - turn.Distance : turn.Distance - distance, 0.0f);
			if (turn.IsThere && away < turn.Length) {
				rows = std::min(rows, (float(ThinnestCut) + away * below / turn.Length) / GetScale(distance, true));
			}
		}
		return rows;
	}

	float TerrainRaster::EdgeProfile::GetDistance(float line) const
	{
		for (const Piece& piece : Pieces) {
			if (line <= piece.To.X) {
				return piece.Distance + piece.Length * (line - piece.From.X) / (piece.To.X - piece.From.X);
			}
		}
		return Pieces.back().Distance + Pieces.back().Length;
	}

	float TerrainRaster::EdgeProfile::GetDepth(float line) const
	{
		for (const Piece& piece : Pieces) {
			if (line <= piece.To.X) {
				return piece.From.Y + (piece.To.Y - piece.From.Y) * (line - piece.From.X) / (piece.To.X - piece.From.X);
			}
		}
		return Pieces.back().To.Y;
	}

	float TerrainRaster::GetLeaningDepth(const Texture& strip, float lean)
	{
		// Only what has to be of it goes along a slope, the inside isn't turned
		float all = float(strip.Height - strip.Offset), least = float(strip.Depth > 0 ? strip.Depth : (strip.Least > MinCut ? strip.Least : TurnedCut));
		return (lean <= LeastLean || least >= all ? all : least + (all - least) * std::max(1.0f - (lean - LeastLean) / (MostLean - LeastLean), 0.0f));
	}

	void TerrainRaster::AddCaps(Texture& strip, const Texture& left, const Texture& right)
	{
		if (!strip.IsTurned || strip.IsEmpty()) {
			return;
		}
		constexpr std::int32_t Room = Size + 2 * CapRoom;
		std::int32_t length = strip.Width, width = length + 2 * Room;
		auto widen = [&](auto& values, auto&& getValue) {
			auto known = values;
			if (known.empty()) {
				return;
			}
			std::int32_t rows = std::int32_t(known.size()) / length;
			values.clear();
			values.resize(std::size_t(rows) * std::size_t(width), 0);
			for (std::int32_t v = 0; v < rows; v++) {
				std::copy_n(known.begin() + std::size_t(v) * std::size_t(length), length, values.begin() + std::size_t(v) * std::size_t(width));
				for (std::int32_t i = 0; i < 2; i++) {
					const Texture& tile = (i == 0 ? left : right);
					for (std::int32_t u = 0; u < Room && v < tile.Height && tile.TrueColor == strip.TrueColor; u++) {
						values[std::size_t(v) * std::size_t(width) + std::size_t(length + i * Room + u)] = getValue(tile, v, std::clamp<std::int32_t>(u - CapRoom, 0, Size - 1));
					}
				}
			}
		};
		widen(strip.Pixels, [](const Texture& tile, std::int32_t v, std::int32_t u) { return tile.Pixels[std::size_t(v * Size + u)]; });
		widen(strip.Cracks, [](const Texture& tile, std::int32_t v, std::int32_t u) { return tile.Cracks[std::size_t(v * Size + u)]; });
		widen(strip.Things, [](const Texture&, std::int32_t, std::int32_t) { return std::uint8_t(0); });
		strip.Width = width;
		strip.HasCaps[0] = (!left.IsEmpty() && left.TrueColor == strip.TrueColor);
		strip.HasCaps[1] = (!right.IsEmpty() && right.TrueColor == strip.TrueColor);
		MeasureHeights(strip);
	}

	void TerrainRaster::AddTail(const CutGroup& group, const EdgeLink& link, const EdgeProfile& profile, bool isAfter)
	{
		bool isFrom = group.IsFrom;
		const Run& run = *link.Runs[isAfter ? link.End : link.Start];
		std::int32_t side = (isFrom ? run.FromSide : run.ToSide), column = group.Index * Size - 1 + (isAfter ? link.End : link.Start);
		const Texture& strip = GetMaterial(run.Owner).Strips[side];
		float depth = profile.GetDepth(float(isAfter ? column + 1 : column)), next = profile.GetDepth(float(isAfter ? column : column + 1));
		// Where the wall goes up from it, the strip is in the ground there, where it goes down, what sticks out is beside it
		bool isOutside = (next < depth);
		std::int32_t base = Floor(depth), count = std::min(isOutside ? strip.Offset : std::int32_t(GetLeaningDepth(strip, 1.0f)) + 1, Size);
		if (std::abs(next - depth) < LeastLean || count <= 0) {
			return;
		}
		auto tail = std::make_unique<EdgeTail>();
		tail->Owner = run.Owner;
		tail->Side = side;
		tail->Shape = _segments[std::size_t(isFrom ? run.FromSegment : run.ToSegment)].Shape;
		tail->IsFrom = isFrom;
		tail->IsOutside = isOutside;
		tail->Edge = (isFrom ? base : -base);
		tail->From = (isAfter ? column + 1 : column - count);
		tail->To = tail->From + count;
		tail->Map.Position = tail->From;
		for (std::int32_t i = 0; i < count; i++) {
			MapLine(profile, strip, float(tail->From + i) + 0.5f, float(base), INT16_MAX, tail.get(), tail->Map, tail->Map.Lines[i]);
		}
		if (!tail->Map.Pixels.empty()) {
			_tails[group.Index].push_back(Death::move(tail));
		}
	}

	const SmallVectorImpl<std::unique_ptr<TerrainRaster::EdgeTail>>& TerrainRaster::GetTails(std::int32_t index)
	{
		if (_hasTails.emplace(index, true).second) {
			Span& span = GetSpan(0, index);
			FindEdges(span, 0, index);
			for (std::int32_t line = 1; line <= Size; line++) {
				for (const Run& run : span.Lines[line].Joined) {
					for (bool isFrom : { true, false }) {
						std::int32_t group = (isFrom ? run.FromGroup : run.ToGroup);
						if (group < 0 || _cutGroups[std::size_t(group)].IsMapped) {
							continue;
						}
						for (bool isAhead : { false, true }) {
							if (FindNext(span.Lines[line + (isAhead ? 1 : -1)], run, isFrom) == nullptr && TurnsSmoothly(run, 0, index * Size + line - 1, isFrom, isAhead)) {
								EnsureMaps(group);
							}
						}
					}
				}
			}
		}
		return _tails[index];
	}

	void TerrainRaster::FindTails(Vector2i cell, SmallVectorImpl<const EdgeTail*>& tails)
	{
		tails.clear();
		bool isGroundDrawn = IsGroundDrawn(cell);
		for (std::int32_t index = cell.X - 1; index <= cell.X + 1; index++) {
			for (const std::unique_ptr<EdgeTail>& tail : GetTails(index)) {
				if (!IsShownIn(tail->Shape, isGroundDrawn)) {
					continue;
				}
				std::int32_t first = INT32_MAX, last = INT32_MIN;
				for (std::int32_t x = std::max(tail->From, cell.X * Size); x < std::min(tail->To, (cell.X + 1) * Size); x++) {
					const EdgeMap::Line& line = tail->Map.Lines[x - tail->From];
					if (line.Count > 0) {
						first = std::min(first, line.First);
						last = std::max(last, line.First + line.Count - 1);
					}
				}
				if (first <= last && std::min(tail->GetRow(first), tail->GetRow(last)) < (cell.Y + 1) * Size && std::max(tail->GetRow(first), tail->GetRow(last)) >= cell.Y * Size) {
					tails.push_back(tail.get());
				}
			}
		}
	}

	std::size_t TerrainRaster::FindTailPixel(const EdgeTail& tail, std::int32_t x, std::int32_t y) const
	{
		if (x < tail.From || x >= tail.To) {
			return NoPixel;
		}
		const EdgeMap::Pixel* pixel = tail.Map.Find(tail.Map.Lines[x - tail.From], tail.IsFrom ? y - tail.Edge + 1 : tail.Edge - y);
		return (pixel != nullptr && pixel->Depth != NoDepth ? GetTurnedPixel(GetMaterial(tail.Owner).Strips[tail.Side], *pixel, false) : NoPixel);
	}

	void TerrainRaster::MapLine(const EdgeProfile& profile, const Texture& strip, float line, float base, std::int32_t most, const EdgeTail* tail, EdgeMap& map, EdgeMap::Line& target)
	{
		constexpr std::int32_t MostPixels = 640;
		static constexpr float Nearly = 0.01f;
		using Piece = EdgeProfile::Piece;
		float above = float(strip.Offset), below = float(strip.Height - strip.Offset), reach = std::max(above + SlopeSink, below) + 1.0f;
		const SmallVector<Piece, 0>& pieces = profile.Pieces;
		std::size_t firstPiece = 0, lastPiece = pieces.size();
		while (firstPiece < lastPiece && pieces[firstPiece].To.X < line - reach) {
			firstPiece++;
		}
		while (lastPiece > firstPiece && pieces[lastPiece - 1].From.X > line + reach) {
			lastPiece--;
		}
		float stretch = 1.0f, distance = profile.GetDistance(line), beside = below, deepest = float(strip.MostLeast);
		bool isStraight = true;
		for (std::size_t i = firstPiece; i < lastPiece; i++) {
			const Piece& piece = pieces[i];
			float away = std::max({ piece.From.X - line, line - piece.To.X, 0.0f });
			stretch = std::max(stretch, 1.0f / piece.Direction.X);
			deepest = std::max(deepest, piece.Deepest);
			isStraight &= piece.IsStraight;
			// Straight ground gets deeper only little by little from a slope
			beside = std::min(beside, piece.Deepest + std::max(away - BesideSlope, 0.0f) * DeeperBeside);
			if (away <= 0.0f) {
				target.Stretch = 1.0f / piece.Direction.X;
			}
		}
		for (std::int32_t i = 0; i < 2; i++) {
			const EdgeProfile::Turn& turn = profile.Turns[i];
			isStraight &= !(profile.HasCaps[i] && (i == 0 ? distance - profile.Ends[i] : profile.Ends[i] - distance) < float(CapWidth) + reach);
			isStraight &= !(turn.IsThere && (i == 0 ? distance - turn.Distance : turn.Distance - distance) < turn.Length + reach);
		}
		if (isStraight && tail == nullptr) {
			target.Deepest = (beside < below ? std::max<std::int32_t>(Floor(beside), 1) : target.Deepest);
			return;
		}
		stretch = std::min(stretch, MostStretched);
		// Not all of the strip is there where all of the edge leans
		deepest = std::min(below, deepest + float(MaxSeam));

		// Of each pixel the piece that is the nearest to it, and around a corner the corner itself
		struct Found
		{
			float Nearest, Depth, Along, Distance;
			Vector2f Across;
			const Piece* Source;
		};
		Found found[MostPixels];
		std::int32_t first = (tail != nullptr && !tail->IsOutside ? 0 : -std::int32_t((above + SlopeSink) * stretch) - 1), last = std::min<std::int32_t>(std::int32_t(deepest * stretch) + 2, most);
		last = std::min(tail != nullptr && tail->IsOutside ? std::min<std::int32_t>(last, Size) : last, first + MostPixels - 1);
		for (std::int32_t depth = first; depth <= last; depth++) {
			found[depth - first].Nearest = reach * 2.0f;
			found[depth - first].Source = nullptr;
		}
		float middle = base - 0.5f;
		auto clip = [](float a, float b, float& from, float& to) {
			// Depths where a + b * depth isn't negative
			if (std::abs(b) < 0.00001f) {
				to = (a < -Nearly ? from - 1.0f : to);
			} else if (b > 0.0f) {
				from = std::max(from, (-Nearly - a) / b);
			} else {
				to = std::min(to, (-Nearly - a) / b);
			}
		};
		for (std::size_t i = firstPiece; i < lastPiece; i++) {
			const Piece& piece = pieces[i];
			Vector2f direction = piece.Direction, offset(line - piece.From.X, middle - piece.From.Y);
			float from = float(first), to = float(last), rate = (piece.AlongTo - piece.AlongFrom) / piece.Length;
			if (piece.IsStraight) {
				// Straight below it, as in the tile set
				offset.Y -= offset.X * (piece.To.Y - piece.From.Y) / piece.Length;
			}
			float along = offset.X * direction.X + (piece.IsStraight ? 0.0f : offset.Y * direction.Y), across = offset.Y * direction.X - offset.X * direction.Y;
			clip(along, direction.Y, from, to);
			clip(piece.Length - along, -direction.Y, from, to);
			for (std::int32_t depth = Ceil(from), end = Floor(to); depth <= end; depth++) {
				float acrossThere = across + float(depth) * direction.X;
				Found& pixel = found[depth - first];
				if (std::abs(acrossThere) < pixel.Nearest) {
					float alongThere = along + float(depth) * direction.Y;
					pixel = Found{ std::abs(acrossThere), acrossThere, piece.GetAlong(piece.AlongFrom + alongThere * rate), piece.Distance + alongThere, Vector2f(-direction.Y, direction.X), &piece };
				}
			}
		}
		for (std::size_t i = firstPiece; i + 1 < lastPiece; i++) {
			const Piece& piece = pieces[i];
			const Piece& next = pieces[i + 1];
			Vector2f a = piece.Direction, b = next.Direction, offset(line - next.From.X, middle - next.From.Y);
			float cross = a.X * b.Y - a.Y * b.X, from = float(first), to = float(last);
			if (std::abs(cross) < 0.001f || std::abs(offset.X) > reach) {
				continue;
			}
			// What the strip has between both, of tiles that are fitted the last group ends in the middle of it and another one begins
			float alongFirst = piece.GetAlong(piece.AlongTo), alongNext = next.GetAlong(next.AlongFrom), fitted = float(strip.Fitted);
			bool isJump = (strip.Fitted > 0 && (alongNext < alongFirst || alongNext > alongFirst + fitted * 0.5f)), isApart = (std::abs(alongNext - alongFirst) > MostInCorner);
			float groupEnd = (isJump ? std::ceil(alongFirst / fitted - 0.001f) * fitted : 0.0f), groupBegin = (isJump ? std::floor(alongNext / fitted + 0.001f) * fitted : 0.0f);
			auto getAlong = [&](float part) {
				if (!isJump && isApart) {
					// A half of the corner goes on from each of them
					return (part < 0.5f ? alongFirst + part * MostInCorner * 0.5f : alongNext - (1.0f - part) * MostInCorner * 0.5f);
				}
				if (!isJump) {
					return alongFirst + (alongNext - alongFirst) * part;
				}
				return (part < 0.5f ? std::min(alongFirst + (groupEnd - alongFirst) * part * 2.0f, groupEnd - 0.5f) : groupBegin + (alongNext - groupBegin) * (part * 2.0f - 1.0f));
			};
			float pastFirst = offset.X * a.X + offset.Y * a.Y, pastNext = offset.X * b.X + offset.Y * b.Y;
			clip(pastFirst, a.Y, from, to);
			clip(-pastNext, -b.Y, from, to);
			for (std::int32_t depth = Ceil(from), end = Floor(to); depth <= end; depth++) {
				Vector2f away(offset.X, offset.Y + float(depth));
				float nearest = away.Length();
				Found& pixel = found[depth - first];
				if (nearest < pixel.Nearest) {
					float side = (cross < 0.0f ? 1.0f : -1.0f), before = std::max(pastFirst + float(depth) * a.Y, 0.0f), after = std::max(-pastNext - float(depth) * b.Y, 0.0f);
					float part = (before + after > Nearly ? before / (before + after) : 0.5f);
					pixel = Found{ nearest, nearest * side, getAlong(part), next.Distance, (nearest > Nearly ? away * (side / nearest) : Vector2f(0.0f, 1.0f)), piece.IsStraight ? &next : &piece };
				}
			}
		}

		target.Start = std::int32_t(map.Pixels.size());
		map.Pixels.reserve(map.Pixels.size() + std::size_t(last - first + 1));
		bool isPlain = true;
		for (std::int32_t depth = first; depth <= last; depth++) {
			Found& pixel = found[depth - first];
			if (pixel.Source == nullptr) {
				continue;
			}
			float scale = profile.GetScale(pixel.Distance, pixel.Depth >= 0.0f), row = pixel.Depth / scale, along = (pixel.Source->IsPlain ? strip.GetPlainAlong(pixel.Along) : pixel.Along);
			bool isThere = true;
			for (std::int32_t i = 0; i < 2; i++) {
				float away = (i == 0 ? pixel.Distance - profile.Ends[i] : profile.Ends[i] - pixel.Distance);
				if (profile.HasCaps[i] && away >= 0.0f && away < float(CapWidth)) {
					along = float(FirstCap + CapRoom + i * (Size + 2 * CapRoom)) + (i == 0 ? away : float(Size) - away);
				}
				isThere &= (away >= 0.0f || !(tail != nullptr || profile.HasCaps[i] || (profile.Turns[i].IsThere && row < 0.0f)));
			}
			if (tail != nullptr && tail->IsOutside) {
				isThere &= (row < 0.0f);
			} else if (tail != nullptr) {
				// Only below the edge, and as deep as it is in the last column
				isThere &= (row >= 0.0f && row < std::min(GetLeaningDepth(strip, 1.0f), profile.GetRowsLeft(pixel.Distance, below)));
			}
			if ((row < -above || !isThere) && target.Count == 0) {
				continue;
			}
			if (row >= deepest && depth > 0) {
				break;
			}
			if (target.Count == 0) {
				target.First = depth;
			}
			if (depth > 0) {
				// Each pixel by the place of the edge it's at, so it runs out the same way wherever the line is
				float deepestThere = (pixel.Source->IsStraight ? std::min(pixel.Source->Deepest, beside) : pixel.Source->Deepest);
				target.Deepest = (row >= deepestThere ? std::min(target.Deepest, std::max<std::int32_t>(depth - 1, 1)) : target.Deepest);
				target.Last = (row >= profile.GetRowsLeft(pixel.Distance, below) ? std::min(target.Last, std::max<std::int32_t>(depth - 1, 1)) : target.Last);
			}
			isPlain &= (pixel.Source->IsStraight && scale == 1.0f && isThere && along < float(FirstCap));
			map.Pixels.push_back(EdgeMap::Pixel{ (along < float(FirstCap) ? Floor(along * float(EdgeMap::Precision)) : FirstCap * EdgeMap::Precision + Floor((along - float(FirstCap)) * float(EdgeMap::Precision))),
				(isThere ? std::int16_t(Floor(row * float(EdgeMap::Precision))) : NoDepth), std::int8_t(Floor(pixel.Across.X * 127.0f + 0.5f)), std::int8_t(Floor(pixel.Across.Y * 127.0f + 0.5f)) });
			target.Count++;
		}
		if (isPlain && tail == nullptr) {
			map.Pixels.resize(std::size_t(target.Start));
			target.Count = 0;
		}
		if (beside < below && target.Count == 0) {
			target.Deepest = std::min(target.Deepest, std::max<std::int32_t>(Floor(beside), 1));
		}
	}

	void TerrainRaster::MapEdge(const CutGroup& group, EdgeLink& link)
	{
		bool isFrom = group.IsFrom, isBent = (link.EndBefore == EdgeEnd::Turn || link.EndAfter == EdgeEnd::Turn);
		std::int32_t known = -1;
		auto look = [&](const Run* run) {
			std::int32_t segment = (isFrom ? run->FromSegment : run->ToSegment);
			if (segment != known) {
				known = segment;
				isBent |= (!_segments[std::size_t(segment)].IsStraight() || _segments[std::size_t(segment)].IsLeaning);
			}
		};
		for (std::int32_t line = link.Start; line <= link.End; line++) {
			look(link.Runs[line]);
			(isFrom ? link.Runs[line]->FromMap : link.Runs[line]->ToMap) = -1;
		}
		std::for_each(link.Before.begin(), link.Before.end(), look);
		std::for_each(link.After.begin(), link.After.end(), look);
		if (!isBent) {
			return;
		}
		EdgeProfile profile;
		MakeProfile(group, link, profile);
		if (profile.Pieces.empty()) {
			return;
		}
		const Run& start = *link.Runs[link.First];
		const Texture& strip = GetMaterial(start.Owner).Strips[isFrom ? start.FromSide : start.ToSide];
		auto map = std::make_unique<EdgeMap>();
		map->Position = group.Index * Size - 1;
		bool isAny = false;
		for (std::int32_t line = link.Start; line <= link.End; line++) {
			const Run& run = *link.Runs[line];
			MapLine(profile, strip, float(map->Position + line) + 0.5f, float(isFrom ? run.From : -run.To), run.To - run.From, nullptr, *map, map->Lines[line]);
			isAny |= (map->Lines[line].Count > 0 || map->Lines[line].Deepest < strip.Height);
		}
		if (!isAny) {
			return;
		}
		if (group.Axis == 0 && link.EndBefore == EdgeEnd::Turn && link.Before.empty() && link.Start > 0) {
			AddTail(group, link, profile, false);
		}
		if (group.Axis == 0 && link.EndAfter == EdgeEnd::Turn && link.After.empty() && link.End <= Size) {
			AddTail(group, link, profile, true);
		}
		for (std::int32_t line = link.Start; line <= link.End; line++) {
			(isFrom ? link.Runs[line]->FromMap : link.Runs[line]->ToMap) = std::int32_t(_maps.size());
		}
		_maps.push_back(Death::move(map));
	}

	void TerrainRaster::ComputeMaps(std::int32_t index)
	{
		_cutGroups[std::size_t(index)].IsMapped = true;
		// Others can be added meanwhile
		CutGroup group = _cutGroups[std::size_t(index)];
		for (const CutGroup::Edge& edge : group.Edges) {
			EdgeLink link;
			LinkEdge(group, *edge.Start, edge.Line, link);
			MapEdge(group, link);
		}
	}

	std::int32_t TerrainRaster::GetOverhang(const Run& run, std::int32_t axis, std::int32_t position, bool isFrom)
	{
		std::int32_t side = (isFrom ? run.FromSide : run.ToSide);
		if (side < 0) {
			return 0;
		}
		EnsureMaps(isFrom ? run.FromGroup : run.ToGroup);
		const EdgeMap::Line* line = GetMapLine(isFrom ? run.FromMap : run.ToMap, position);
		return (line != nullptr ? std::max<std::int32_t>(1 - line->First, 0) : GetMaterial(run.Owner).Strips[side].Offset);
	}

	void TerrainRaster::ComputeCuts(std::int32_t index)
	{
		EnsureMaps(index);
		_cutGroups[std::size_t(index)].IsCut = true;
		// Others can be added meanwhile
		CutGroup group = _cutGroups[std::size_t(index)];
		for (const CutGroup::Edge& edge : group.Edges) {
			EdgeLink link;
			LinkEdge(group, *edge.Start, edge.Line, link);
			CutEdge(group, link);
		}
	}

	void TerrainRaster::CutEdge(const CutGroup& group, EdgeLink& link)
	{
		std::int32_t axis = group.Axis, index = group.Index, first = link.First, last = link.Last;
		bool isFrom = group.IsFrom;
		// One that goes over the others is joined with them where there isn't room for both
		bool isOver = (isFrom == (axis == 0));
		std::int32_t layerUnder = (axis == 0 ? (isFrom ? Layer::Ceiling : Layer::SecondWall) : (isFrom ? Layer::Inside : Layer::FirstWall));
		auto position = [isFrom](const Run& run) { return (isFrom ? run.From : run.To); };
		const Run& start = *link.Runs[first];
		std::int32_t side = (isFrom ? start.FromSide : start.ToSide);
		const Material& material = GetMaterial(start.Owner);
		const Texture& strip = material.Strips[side];
		std::int32_t straightDepth = strip.Height - strip.Offset, minCut = std::min(strip.Least, straightDepth);
		bool isMirrored = IsMirrored(axis, side, isFrom);
		auto getMap = [&](std::int32_t line) -> const EdgeMap* {
			std::int32_t map = (isFrom ? link.Runs[line]->FromMap : link.Runs[line]->ToMap);
			return (map >= 0 ? _maps[std::size_t(map)].get() : nullptr);
		};
		// How deep the strip is at a depth of a line, and how deep a line is where the strip gets to a depth, both from the edge
		auto findPixel = [&](std::int32_t line, std::int32_t depth) -> const EdgeMap::Pixel* {
			const EdgeMap* map = getMap(line);
			return (map != nullptr ? map->Find(map->Lines[line], depth) : nullptr);
		};
		auto toLine = [&](std::int32_t line, float depth) {
			const EdgeMap* map = getMap(line);
			if (map == nullptr || map->Lines[line].Count <= 0) {
				return std::int32_t(std::min(depth, float(straightDepth)));
			}
			const EdgeMap::Line& mapped = map->Lines[line];
			std::int32_t from = std::max<std::int32_t>(mapped.First, 1), to = mapped.First + mapped.Count, limit = std::int32_t(std::min(depth, float(straightDepth)) * float(EdgeMap::Precision));
			while (from < to) {
				std::int32_t middle = (from + to) / 2;
				if (map->Find(mapped, middle)->Depth < limit) {
					from = middle + 1;
				} else {
					to = middle;
				}
			}
			return from - 1;
		};
		auto getBlend = [&](std::int32_t line) {
			const Run& run = *link.Runs[line];
			return _shapes[std::size_t(_segments[std::size_t(isFrom ? run.FromSegment : run.ToSegment)].Shape)].Source->Blend;
		};

		// Corners are only where columns are drawn, beside the walls
		std::int32_t cornerOf = (side == TerrainMaterial::Bottom ? TerrainMaterial::BottomLeft : TerrainMaterial::TopLeft);
		bool hasCorners = (axis == 0 && side == (isFrom ? TerrainMaterial::Top : TerrainMaterial::Bottom) &&
			(!material.Corners[cornerOf].IsEmpty() || !material.Corners[cornerOf + 1].IsEmpty()));
		std::int32_t before = std::int32_t(link.Before.size()), after = std::int32_t(link.After.size());
		const Run* firstRun = (link.Before.empty() ? link.Runs[link.Start] : link.Before.back());
		const Run* lastRun = (link.After.empty() ? link.Runs[link.End] : link.After.back());
		std::int32_t firstPosition = index * Size + link.Start - 1 - before, lastPosition = index * Size + link.End - 1 + after;
		bool isBeforeTile = (link.EndBefore == EdgeEnd::Inner && EndsInTile(axis, *firstRun, isFrom, firstPosition, false));
		bool isAfterTile = (link.EndAfter == EdgeEnd::Inner && EndsInTile(axis, *lastRun, isFrom, lastPosition, true));
		auto isEnding = [](EdgeEnd end) { return (end == EdgeEnd::Corner || end == EdgeEnd::Leaning); };
		auto getCorner = [&](EdgeEnd end, std::int32_t x, const Run& run, bool isRight) {
			bool isCorner = (hasCorners && isEnding(end) && !material.Corners[cornerOf + (isRight ? 1 : 0)].IsEmpty());
			// On a slope the tile of a strip that's turned is turned as well
			isCorner &= !(strip.IsTurned && !_segments[std::size_t(isFrom ? run.FromSegment : run.ToSegment)].IsStraight());
			std::int32_t found = (isCorner ? FindCorner(run, x, isRight, isFrom) : -1);
			return (found >= 0 && _corners[std::size_t(found)]->IsUnused ? -1 : found);
		};
		std::int32_t patchBefore = getCorner(link.EndBefore, firstPosition, *firstRun, false);
		std::int32_t patchAfter = getCorner(link.EndAfter, lastPosition, *lastRun, true);

		// The most a line can reach to, and the least so nothing on the strip is cut in half
		std::int32_t mosts[Size + 2], limits[Size + 2], leasts[Size + 2], deepest = 1;
		bool isTapered = false, isPlain = true;
		for (std::int32_t line = link.Start; line <= link.End; line++) {
			Run& run = *link.Runs[line];
			const EdgeMap* map = getMap(line);
			float stretch = (map != nullptr ? map->Lines[line].Stretch : 1.0f);
			std::int32_t most = std::max<std::int32_t>(toLine(line, float(straightDepth)), 1), least = std::clamp<std::int32_t>(toLine(line, float(minCut)), 1, most);
			std::int32_t oppositeSide = (isFrom ? run.ToSide : run.FromSide), thickness = run.To - run.From, limit = thickness;
			if (isOver && oppositeSide >= 0) {
				// Something thin has to have room for the edge on the other side too, but what is on this one goes first
				limit = thickness - material.Strips[oppositeSide].Least;
				if (limit < least) {
					limit = (axis == 0 && strip.Least > MinCut ? std::min(least + 1, thickness) : thickness / 2);
				}
			} else if (oppositeSide < 0 && (isFrom ? run.ToOpen : run.FromOpen)) {
				// In the corner with an edge that is drawn the other way, as with a leaning wall, each has a half of it
				limit = std::max<std::int32_t>(thickness / 2, strip.Least > MinCut ? std::min(least + 1, thickness) : 1);
			}
			limit = std::clamp<std::int32_t>(limit, 1, most);
			std::int32_t fromStart = (isEnding(link.EndBefore) ? before + line - link.Start : INT32_MAX), fromEnd = (isEnding(link.EndAfter) ? after + link.End - line : INT32_MAX);
			bool isRight = (fromStart > fromEnd);
			std::int32_t distanceToCorner = std::min(fromStart, fromEnd), patch = (isRight ? patchAfter : patchBefore);
			if (patch >= 0 && _corners[std::size_t(patch)]->IsWhole) {
				// All of the tile is there, with the tiles of the wall below it
				if (distanceToCorner < Size) {
					limit = std::min(limit, std::min(material.Corners[cornerOf + (isRight ? 1 : 0)].Height - strip.Offset, Size));
				}
			} else if (axis == 0 && distanceToCorner < straightDepth) {
				// A surface doesn't go down along a wall beside it, they meet from the corner to the inside
				limit = std::min(limit, toLine(line, float(minCut) + float(distanceToCorner) * stretch * MitreSlope));
			}
			if (patch >= 0) {
				// Not deeper than the tile right at the end, the wall begins there
				std::int32_t depth = std::min(material.Corners[cornerOf + (isRight ? 1 : 0)].Height - strip.Offset, Size) + std::int32_t(float(std::min(distanceToCorner, 4 * Size)) * MitreSlope);
				limit = std::min(limit, std::max<std::int32_t>(depth, 1));
			}
			// Neither does any strip end all at once in a corner to the inside, where the ground goes on past its end, but with a
			// tile for the corner it goes on right up to it
			std::int32_t toInner = std::min(link.EndBefore == EdgeEnd::Inner && !isBeforeTile ? before + line - link.Start : INT32_MAX, link.EndAfter == EdgeEnd::Inner && !isAfterTile ? after + link.End - line : INT32_MAX);
			if (toInner < straightDepth) {
				limit = std::min(limit, toLine(line, float(minCut) + float(toInner) * stretch * MitreSlope));
			}
			leasts[line] = least;
			if (map != nullptr && map->Lines[line].Deepest < most) {
				std::int32_t deep = map->Lines[line].Deepest;
				for (std::int32_t depth = 1; depth <= deep && (!strip.LeastAt.empty() || !strip.ThingsAt.empty()); depth += 3) {
					const EdgeMap::Pixel* pixel = findPixel(line, depth);
					std::int32_t row = (pixel != nullptr ? EdgeMap::ToPixel(pixel->Depth) : depth - 1), column = (pixel != nullptr ? EdgeMap::ToPixel(pixel->Along) :
						GetAlong(isFrom ? run.FromSegment : run.ToSegment, axis, index * Size + line - 1));
					if (column >= FirstCap) {
						continue;
					}
					column = strip.GetColumn(isMirrored ? -1 - column : column);
					if (!strip.LeastAt.empty() && strip.LeastAt[std::size_t(column)] > std::max(row, minCut)) {
						leasts[line] = std::max(leasts[line], toLine(line, float(strip.LeastAt[std::size_t(column)])));
					}
					if (!strip.ThingsAt.empty() && depth + 3 > deep) {
						// Something that would be cut in half is left out
						Vector2i thing = strip.ThingsAt[std::size_t(column)];
						if (row >= thing.X - MaxSeam && row <= thing.Y) {
							deep = std::max(toLine(line, float(thing.X - MaxSeam)), least);
						}
					}
				}
				limit = std::min(limit, std::max<std::int32_t>({ deep, leasts[line] > least ? leasts[line] : 0, 1 }));
			}
			if (strip.Depth > 0) {
				leasts[line] = std::max(leasts[line], toLine(line, float(strip.Depth)));
			}
			if (map != nullptr && map->Lines[line].Last < limit) {
				// Where the edge turns the strip runs out, so it doesn't end all at once
				isTapered = true;
				limit = map->Lines[line].Last;
			}
			limits[line] = std::max<std::int32_t>(limit, 1);
			mosts[line] = most;
			deepest = std::max(deepest, most);
			isTapered |= (limits[line] < std::min(most, straightDepth));
			isPlain &= (map == nullptr || map->Lines[line].Count <= 0);
			if (line >= first && line <= last) {
				if (patch >= 0 && distanceToCorner < Size) {
					(isFrom ? run.FromCorner : run.ToCorner) = std::uint8_t(isRight ? 1 + Size + Size - 1 - distanceToCorner : 1 + distanceToCorner);
					(isFrom ? run.FromPatch : run.ToPatch) = patch;
				}
			}
		}

		std::int32_t least = std::min(isTapered ? ThinnestCut : minCut, deepest);
		auto setCut = [&](std::int32_t line, std::int32_t depth) {
			Run& run = *link.Runs[line];
			const EdgeMap* map = getMap(line);
			(isFrom ? run.FromCut : run.ToCut) = std::int16_t(depth);
			// All of the strip goes on in the tiles below it by itself
			std::int32_t seam = (depth < mosts[line] ? std::min(std::int32_t(float(GetSeam(getBlend(line))) * (map != nullptr ? map->Lines[line].Stretch : 1.0f)), depth / 2) : 0);
			(isFrom ? run.FromSeam : run.ToSeam) = std::uint8_t(seam);
		};
		// A flat edge where the tiles of the strip have it, all of them are just as they are in the tile set
		auto isAligned = [&](std::int32_t line) {
			const Run* run = link.Runs[line];
			return (run != nullptr && PositiveModulo(isFrom ? run->From - strip.Offset : run->To + strip.Offset, Size) == 0);
		};
		bool isFlat = (first == 1 && last == Size && isPlain);
		for (std::int32_t line = first; line <= last && isFlat; line++) {
			isFlat = (isAligned(line) && position(*link.Runs[line]) == position(start) && (limits[line] + strip.Offset) % Size == 0);
		}
		if (isFlat || least >= deepest) {
			for (std::int32_t line = first; line <= last; line++) {
				setCut(line, limits[line]);
				if (isFlat) {
					(isFrom ? link.Runs[line]->FromSeam : link.Runs[line]->ToSeam) = 0;
				}
			}
			return;
		}

		std::int32_t depths = deepest - least + 1;
		auto isPossible = [&](std::int32_t line, std::int32_t depth) { return (depth <= limits[line] && depth >= std::min(leasts[line], limits[line])); };
		// How much the joint would be seen at each depth of each line, only where it can be
		constexpr std::int32_t Around = 2;
		SmallVector<std::uint32_t, 0> jointCosts;
		jointCosts.resize(std::size_t(Size + 2) * std::size_t(depths), 0);
		// The rows the pixels under the strip are in, the same ones for a whole cell
		const Span* rows = nullptr;
		std::int32_t rowsIndex = 0;
		for (std::int32_t line = link.Start; line <= link.End; line++) {
			const Run& run = *link.Runs[line];
			std::int32_t along = index * Size + line - 1, plainColumn = GetAlong(isFrom ? run.FromSegment : run.ToSegment, axis, along);
			std::uint32_t* joints = &jointCosts[std::size_t(line) * std::size_t(depths)];
			const EdgeMap* map = getMap(line);
			bool isBlended = (getBlend(line) > 0), isMapped = (map != nullptr && map->Lines[line].Count > 0);
			std::int32_t from = std::max(std::min(leasts[line], limits[line]) - Around, least), to = std::min(limits[line] + Around, deepest);
			for (std::int32_t depth = from; depth <= to; depth++) {
				std::int32_t i = depth - least, inward = (isFrom ? run.From + depth - 1 : run.To - depth);
				if (inward < run.From || inward >= run.To) {
					break;
				}
				const EdgeMap::Pixel* pixel = (isMapped ? map->Find(map->Lines[line], depth) : nullptr);
				if (isMapped && pixel == nullptr) {
					break;
				}
				std::int32_t row = (isMapped ? EdgeMap::ToPixel(pixel->Depth) : depth - 1), column = (isMapped ? EdgeMap::ToPixel(pixel->Along) : plainColumn);
				std::size_t pixelIndex = std::size_t(std::clamp<std::int32_t>(row + strip.Offset, 0, strip.Height - 1)) * std::size_t(strip.Width) + std::size_t(strip.GetColumn(isMirrored ? -1 - column : column));
				Sample over = { strip.Pixels[pixelIndex], strip.TrueColor, strip.Cracks[pixelIndex] != 0, false,
					strip.Things.empty() ? std::uint8_t(0) : strip.Things[pixelIndex] };
				if (over.Pixel == 0) {
					if (i > 0 && row >= Size / 2) {
						// It ends before, wherever it's cut
						joints[i] = joints[i - 1];
					}
					continue;
				}
				Sample under;
				if (axis == 0) {
					std::int32_t rowIndex = FloorDivide(inward, Size);
					if (rows == nullptr || rowIndex != rowsIndex) {
						Span& found = GetSpan(1, rowIndex);
						FindEdges(found, 1, rowIndex);
						rows = &found;
						rowsIndex = rowIndex;
					}
					under = Compose(material, along, inward, FindRowRun(rows->Lines[inward - rowIndex * Size + 1].Joined, start.Owner, along), &run, layerUnder);
				} else {
					under = Compose(material, inward, along, &run, nullptr, layerUnder);
				}
				joints[i] = GetJointCost(under, over, isBlended);
			}
		}
		auto getCost = [&](std::int32_t line, std::int32_t depth) {
			return jointCosts[std::size_t(line) * std::size_t(depths) + std::size_t(depth - least)];
		};
		// Where this span meets the next one, both have to have it at the same depth, which only the two lines there tell
		auto getAnchor = [&](std::int32_t a, std::int32_t b) -> std::int32_t {
			if (link.Runs[a] == nullptr || link.Runs[b] == nullptr) {
				return -1;
			}
			std::int32_t deepestThere = std::min(limits[a], limits[b]);
			if ((isAligned(a) || isAligned(b)) && deepestThere >= std::min(mosts[a], mosts[b]) && isPlain) {
				return depths - 1;
			}
			std::int32_t leastThere = std::min(std::max(leasts[a], leasts[b]), deepestThere), range = deepestThere - leastThere + 1;
			std::int32_t middle = range / 2, best = middle;
			std::uint32_t bestCost = UINT32_MAX;
			for (std::int32_t i = range / 5; i < std::max<std::int32_t>(range - range / 5, 1); i++) {
				std::int32_t depth = std::max(leastThere + i, least);
				std::uint32_t cost = getCost(a, depth) + getCost(b, depth) + std::uint32_t(std::abs(i - middle) * 40);
				if (cost < bestCost) {
					bestCost = cost;
					best = i;
				}
			}
			return std::max<std::int32_t>(leastThere + best - least, 0);
		};
		std::int32_t startAnchor = getAnchor(0, first), endAnchor = getAnchor(last, Size + 1);

		// The path along which the pixels on both sides differ the least, only between the depths it can be at, with a way from
		// those of a line to those of the next one
		constexpr std::uint32_t Impossible = UINT32_MAX / 4;
		std::int32_t length = last - first + 1, froms[Size], tos[Size];
		for (std::int32_t line = 0; line < length; line++) {
			froms[line] = std::max<std::int32_t>(std::min(leasts[first + line], limits[first + line]) - least, 0);
			tos[line] = std::max(limits[first + line] - least, froms[line]);
		}
		if (startAnchor >= 0) {
			froms[0] = std::min(froms[0], startAnchor);
			tos[0] = std::max(tos[0], startAnchor);
		}
		if (endAnchor >= 0) {
			froms[length - 1] = std::min(froms[length - 1], endAnchor);
			tos[length - 1] = std::max(tos[length - 1], endAnchor);
		}
		for (std::int32_t line = 1; line < length; line++) {
			froms[line] = std::min(froms[line], tos[line - 1] + MaxCutStep);
			tos[line] = std::max(tos[line], froms[line - 1] - MaxCutStep);
		}
		for (std::int32_t line = length - 1; line-- > 0; ) {
			froms[line] = std::min(froms[line], tos[line + 1] + MaxCutStep);
			tos[line] = std::max(tos[line], froms[line + 1] - MaxCutStep);
		}
		SmallVector<std::uint32_t, 0> costs;
		SmallVector<std::int8_t, 0> steps;
		costs.resize(std::size_t(length) * std::size_t(depths), Impossible);
		steps.resize(costs.size(), 0);
		for (std::int32_t i = 0; i < depths; i++) {
			if (startAnchor < 0 ? isPossible(first, least + i) : i == startAnchor) {
				costs[std::size_t(i)] = getCost(first, least + i);
			}
		}
		for (std::int32_t line = 1; line < length; line++) {
			const std::uint32_t* previous = &costs[std::size_t(line - 1) * std::size_t(depths)];
			std::uint32_t* now = &costs[std::size_t(line) * std::size_t(depths)];
			const std::uint32_t* joint = &jointCosts[std::size_t(first + line) * std::size_t(depths)];
			std::uint32_t leastBefore = *std::min_element(previous + froms[line - 1], previous + tos[line - 1] + 1);
			for (std::int32_t i = froms[line]; i <= tos[line]; i++) {
				std::uint32_t best = previous[i];
				std::int32_t bestStep = 0;
				bool canBeBetter = (leastBefore + CutStepCost < best);
				for (std::int32_t direction = -1; direction <= 1 && canBeBetter; direction += 2) {
					// The joint goes across the line there, between it and the one before
					std::uint32_t across = 0;
					for (std::int32_t step = 1; step <= MaxCutStep && i + step * direction >= 0 && i + step * direction < depths; step++) {
						across += joint[i + step * direction] / 2 + CutStepCost;
						if (leastBefore + across >= best) {
							// Nothing farther can be any better
							break;
						}
						if (previous[i + step * direction] + across < best) {
							best = previous[i + step * direction] + across;
							bestStep = step * direction;
						}
					}
				}
				// Out of where it can be only if there's no other way
				std::uint32_t penalty = (isPossible(first + line, least + i) ? 0 : 1000000);
				now[i] = std::min(best + joint[i] + penalty, Impossible);
				steps[std::size_t(line) * std::size_t(depths) + std::size_t(i)] = std::int8_t(bestStep);
			}
		}
		std::int32_t depth = endAnchor;
		if (depth < 0) {
			const std::uint32_t* end = &costs[std::size_t(length - 1) * std::size_t(depths)];
			depth = std::int32_t(std::min_element(end, end + depths) - end);
		}
		for (std::int32_t line = length - 1; line >= 0; line--) {
			setCut(first + line, std::min(least + depth, mosts[first + line]));
			depth += steps[std::size_t(line) * std::size_t(depths) + std::size_t(depth)];
		}
	}

	const TerrainRaster::Decoration* TerrainRaster::ChooseDecoration(const Shape& shape, bool isHanging, std::int32_t column, std::uint32_t& priority) const
	{
		const SmallVector<Decoration, 0>& list = GetMaterial(shape.Material).Decorations[isHanging ? 1 : 0];
		std::uint32_t hash = (std::uint32_t(column) * 0x9E3779B1u) ^ (shape.Source->Seed * 0x85EBCA77u) ^ (isHanging ? 0xA54FF53Au : 0x3C6EF372u);
		hash = (hash ^ (hash >> 15)) * 0x2C1B3C6Du;
		hash = (hash ^ (hash >> 12)) * 0x297A2D39u;
		hash ^= hash >> 15;
		if (list.empty() || std::int32_t((hash & 0xFFFF) * 100 / 0x10000) >= shape.Source->Decorations) {
			return nullptr;
		}
		priority = hash * 0x9E3779B1u;
		const Decoration& decoration = list[std::size_t(priority >> 16) % list.size()];
		return (std::int32_t(GetRandom(priority, 0, 9) % 100) < decoration.Chance ? &decoration : nullptr);
	}

	bool TerrainRaster::FindGround(const Decoration& decoration, std::int32_t column, const Run& surface, SmallVectorImpl<std::int32_t>& ground)
	{
		// Along the surface to both sides from the middle, all that stands has to stand on it, not on air or on a wall, and
		// all that hangs has to touch the ceiling
		bool isFrom = !decoration.IsHanging;
		auto position = [isFrom](const Run& run) { return (isFrom ? run.From : run.To); };
		std::int32_t start = position(surface), farthest = start;
		// The tile of a corner can be cut off there, so nothing would be under it
		auto isWhole = [this, isFrom](const Run& run) {
			EnsureCuts(isFrom ? run.FromGroup : run.ToGroup);
			std::int32_t corner = (isFrom ? run.FromCorner : run.ToCorner);
			if (corner == 0) {
				return true;
			}
			std::int32_t side = (isFrom ? TerrainMaterial::Top : TerrainMaterial::Bottom), u = (corner - 1) % Size;
			const Texture& texture = GetTexture(GetMaterial(run.Owner), side, corner);
			std::int32_t row = GetMaterial(run.Owner).Strips[side].Offset;
			for (std::int32_t v = row; v < std::min(row + 3, texture.Height); v++) {
				if (texture.Pixels[std::size_t(v) * std::size_t(texture.Width) + std::size_t(u)] != 0) {
					return true;
				}
			}
			return false;
		};
		ground.clear();
		ground.resize(decoration.IsStanding.size(), start);
		for (std::int32_t direction : { -1, 1 }) {
			const Run* last = &surface;
			std::int32_t end = (direction < 0 ? decoration.FirstStanding : decoration.LastStanding);
			for (std::int32_t i = decoration.Middle; i != end; ) {
				i += direction;
				std::int32_t x = column * Size + i;
				std::int32_t index = FloorDivide(x, Size);
				Span& span = GetSpan(0, index);
				FindEdges(span, 0, index);
				const Run* next = FindNext(span.Lines[PositiveModulo(x, Size) + 1], *last, isFrom);
				if (next == nullptr || std::abs(position(*next) - start) > decoration.MostSlope) {
					return false;
				}
				ground[std::size_t(i)] = position(*next);
				if (decoration.IsStanding[std::size_t(i)]) {
					if (!isWhole(*next)) {
						return false;
					}
					farthest = (isFrom ? std::max(farthest, position(*next)) : std::min(farthest, position(*next)));
				}
				last = next;
			}
		}
		for (std::int32_t i = 0; i < std::int32_t(ground.size()); i++) {
			ground[std::size_t(i)] = (decoration.IsFollowing ? ground[std::size_t(std::clamp(i, decoration.FirstStanding, decoration.LastStanding))] : farthest);
		}
		return true;
	}

	const SmallVectorImpl<TerrainRaster::PlacedDecoration>& TerrainRaster::GetDecorations(std::int32_t column)
	{
		auto it = _decorations.find(column);
		if (it != _decorations.end()) {
			return it->second;
		}
		SmallVector<PlacedDecoration, 0>& placed = _decorations[column];
		constexpr std::int32_t MaxWidth = TerrainDecoration::MaxSize;
		for (std::int32_t i = 0; i < std::int32_t(_shapes.size()); i++) {
			const Shape& shape = _shapes[i];
			if (shape.Source->Decorations <= 0) {
				continue;
			}
			for (bool isHanging : { false, true }) {
				const Texture& strip = GetMaterial(shape.Material).Strips[isHanging ? TerrainMaterial::Bottom : TerrainMaterial::Top];
				for (std::int32_t start = column - MaxWidth + 1; start <= column; start++) {
					std::uint32_t priority, otherPriority = 0;
					const Decoration* decoration = ChooseDecoration(shape, isHanging, start, priority);
					if (decoration == nullptr || start + decoration->Columns <= column) {
						continue;
					}
					// Of those that would be over each other only the one that matters the most is there, whether there's ground for
					// it or not, so it depends on nothing farther away
					bool isCovered = false;
					for (std::int32_t other = start - MaxWidth + 1; other < start + decoration->Columns && !isCovered; other++) {
						const Decoration* neighbor = (other != start ? ChooseDecoration(shape, isHanging, other, otherPriority) : nullptr);
						isCovered = (neighbor != nullptr && other + neighbor->Columns > start && (otherPriority != priority ? otherPriority > priority : other < start));
					}
					if (isCovered) {
						continue;
					}
					std::int32_t middle = start * Size + decoration->Middle;
					for (const Run& run : GetSpan(0, FloorDivide(middle, Size)).Lines[PositiveModulo(middle, Size) + 1].Joined) {
						PlacedDecoration added = { decoration, start * Size, {}, INT32_MAX, INT32_MIN };
						if ((isHanging ? run.ToSide != TerrainMaterial::Bottom : run.FromSide != TerrainMaterial::Top) ||
							_segments[isHanging ? run.ToSegment : run.FromSegment].Shape != i || !FindGround(*decoration, start, run, added.Tops)) {
							continue;
						}
						// As in the tile set, over the tile of the surface and what sticks out of it, or under those of a ceiling
						for (std::int32_t& top : added.Tops) {
							if (decoration->GroundRows > 0) {
								top += (isHanging ? -decoration->GroundRows : decoration->GroundRows - decoration->Image.Height);
							} else {
								top += (isHanging ? strip.Offset : -(strip.Offset % Size) - decoration->Image.Height);
							}
							added.Top = std::min(added.Top, top);
							added.Bottom = std::max(added.Bottom, top + decoration->Image.Height);
						}
						placed.push_back(Death::move(added));
					}
				}
			}
		}
		return placed;
	}

	const TerrainRaster::Run* TerrainRaster::FindRun(const SmallVectorImpl<Run>& runs, std::int32_t owner, std::int32_t position) const
	{
		for (const Run& run : runs) {
			if (run.Owner == owner && position >= run.From && position < run.To) {
				return &run;
			}
		}
		return nullptr;
	}

	const TerrainRaster::Run* TerrainRaster::FindRowRun(const SmallVectorImpl<Run>& runs, std::int32_t owner, std::int32_t position) const
	{
		// On a leaning edge a row can end a pixel before the columns do, that pixel is of the edge too
		const Run* run = FindRun(runs, owner, position);
		if (run == nullptr) {
			run = FindRun(runs, owner, position + 1);
		}
		return (run != nullptr ? run : FindRun(runs, owner, position - 1));
	}

	std::int32_t TerrainRaster::FindShape(const Line& line, std::int32_t position) const
	{
		// The one in front
		std::int32_t shape = -1;
		for (const Run& run : line.Shapes) {
			if (position >= run.From && position < run.To) {
				shape = std::max(shape, run.Owner);
			}
		}
		return shape;
	}

	TileRef TerrainRaster::FindTile(const TerrainImage& image)
	{
		if (!_hasMaterialTiles) {
			_hasMaterialTiles = true;
			auto add = [this](const TileRef& tile) {
				if (const TerrainImage* known = _tiles.Get(tile)) {
					_materialTiles.emplace(known->GetHash(), tile);
				}
			};
			for (const std::shared_ptr<Material>& prepared : _materials) {
				const Material& material = *prepared;
				for (const TileRef& tile : material.Source.Fill) {
					add(tile);
				}
				for (const TileRef& tile : material.InsideTiles) {
					add(tile);
				}
				for (const TileRef& tile : material.Source.UpperCorners) {
					add(tile);
				}
				for (const TileRef& tile : material.Source.InnerCorners) {
					add(tile);
				}
				for (const TileRef& tile : material.Source.UpperInnerCorners) {
					add(tile);
				}
				for (const TileRef& tile : material.Source.LowerCorners) {
					add(tile);
				}
				for (const TerrainStrip& strip : material.Source.Strips) {
					for (const TileRef& tile : strip.Tiles) {
						add(tile);
					}
				}
				for (const TileRef& tile : material.Source.Corners) {
					add(tile);
				}
				for (const TerrainDecoration& decoration : material.Source.Decorations) {
					for (const TileRef& tile : decoration.Tiles) {
						add(tile);
					}
				}
			}
		}
		auto it = _materialTiles.find(image.GetHash());
		if (it == _materialTiles.end()) {
			return TileRef{};
		}
		const TerrainImage* known = _tiles.Get(it->second);
		return (known != nullptr && *known == image ? it->second : TileRef{});
	}

	TileRef TerrainRaster::FindAnimatedTile(const TerrainImage& image) const
	{
		// Pixels of the collision that can be otherwise, a rounded corner of the tile isn't solid, but terrain is
		constexpr std::int32_t MostDifferent = TerrainImage::PixelCount / 16;
		for (const std::shared_ptr<Material>& material : _materials) {
			for (const TerrainAnimation& animation : material->Source.Animations) {
				const TerrainImage* known = (!animation.Frames.empty() ? _tiles.Get(animation.Frames[0]) : nullptr);
				if (known == nullptr || known->TrueColor != image.TrueColor) {
					continue;
				}
				std::int32_t different = 0;
				for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
					different += (known->Solid[i] != image.Solid[i] ? 1 : 0);
				}
				if (different > MostDifferent) {
					continue;
				}
				if (std::equal(std::begin(known->Pixels), std::end(known->Pixels), std::begin(image.Pixels), [](std::uint32_t a, std::uint32_t b) { return (a == 0 || a == b); })) {
					return animation.Frames[0];
				}
			}
		}
		return TileRef{};
	}

	TerrainDetail TerrainRaster::GetDetail(Vector2i cell)
	{
		if (std::none_of(_shapes.begin(), _shapes.end(), [](const Shape& shape) { return (shape.Source->Detail != TerrainDetail::Full); })) {
			return TerrainDetail::Full;
		}
		// The one that needs the most of it
		std::int32_t from = (cell.Y - 1) * Size, to = (cell.Y + 2) * Size, detail = INT32_MAX;
		for (const Line& line : GetShapes(0, cell.X).Lines) {
			for (const Run& run : line.Shapes) {
				if (run.From < to && run.To > from) {
					detail = std::min(detail, std::int32_t(_shapes[run.Owner].Source->Detail));
				}
			}
		}
		return (detail != INT32_MAX ? TerrainDetail(detail) : TerrainDetail::Full);
	}

	bool TerrainRaster::IsInside(Vector2i position)
	{
		std::int32_t shape = (_layer != nullptr ? FindShape(GetShapes(0, FloorDivide(position.X, Size)).Lines[PositiveModulo(position.X, Size) + 1], position.Y) : -1);
		return (shape >= 0 && !_shapes[std::size_t(shape)].IsGround);
	}

	std::uint64_t TerrainRaster::GetSignature(Vector2i cell)
	{
		if (cell.X < _area.X || cell.Y < _area.Y || cell.X >= _area.X + _area.W || cell.Y >= _area.Y + _area.H) {
			return 0;
		}
		// The edges near it, and the shapes it's inside of, whose edges can be far away
		std::uint64_t signature = _signatures[GetAreaIndex(cell)];
		const Line& line = GetShapes(0, cell.X).Lines[Size / 2 + 1];
		std::int32_t center = cell.Y * Size + Size / 2;
		for (const Run& run : line.Shapes) {
			if (center >= run.From && center < run.To && !_shapes[std::size_t(run.Owner)].IsGround) {
				std::uint64_t hash = _shapes[run.Owner].Hash;
				if (_materials.size() > 1) {
					// Which one is in front matters only with more materials
					hash = Mix(hash, run.Owner);
				}
				signature += (hash | 1);
			}
		}
		return signature;
	}

	bool TerrainRaster::IsSame(TerrainRaster& other, Vector2i cell)
	{
		auto isSame = [&](Vector2i cell) {
			auto [it, isNew] = other._sameCells.try_emplace(ToCellKey(cell), false);
			if (isNew) {
				bool result = (GetSignature(cell) == other.GetSignature(cell) || IsSameCell(other, cell));
				it->second = result;
				return result;
			}
			return it->second;
		};
		if (!isSame(cell)) {
			return false;
		}
		if (!IsNearOutline(cell)) {
			return true;
		}
		// Whether little pieces of it are loose depends on the cells next to it too
		for (std::int32_t y = -1; y <= 1; y++) {
			for (std::int32_t x = -1; x <= 1; x++) {
				if (_layer->Contains(cell.X + x, cell.Y + y) && !isSame(cell + Vector2i(x, y))) {
					return false;
				}
			}
		}
		return true;
	}

	bool TerrainRaster::IsNearOutline(Vector2i cell)
	{
		// As deep as a corner tile, what is on the edges can be seen through only less far
		constexpr std::int32_t Reach = Size, EdgeReach = Size * 3 / 4;
		for (std::int32_t axis = 0; axis < 2; axis++) {
			std::int32_t from = (axis == 0 ? cell.Y : cell.X) * Size, to = from + Size;
			std::int32_t index = (axis == 0 ? cell.X : cell.Y);
			Span& span = GetSpan(axis, index);
			FindEdges(span, axis, index);
			for (std::int32_t line = 1; line <= Size; line++) {
				for (const Run& run : span.Lines[line].Joined) {
					bool isFromNear = (run.From > from - Reach && run.From < to + _maxOffset), isToNear = (run.To > from - _maxOffset && run.To < to + Reach);
					if ((isFromNear && run.From > from - EdgeReach) || (isToNear && run.To < to + EdgeReach)) {
						return true;
					}
					if (isFromNear) {
						EnsureCuts(run.FromGroup);
					}
					if (isToNear) {
						EnsureCuts(run.ToGroup);
					}
					if ((isFromNear && run.FromPatch >= 0) || (isToNear && run.ToPatch >= 0)) {
						return true;
					}
				}
			}
		}
		return false;
	}

	bool TerrainRaster::IsSameMap(const TerrainRaster& other, const Run& a, const Run& b, std::int32_t axis, std::int32_t position, std::int32_t from, bool isFrom) const
	{
		if ((isFrom ? a.FromSide : a.ToSide) < 0) {
			return true;
		}
		std::int32_t mapA = (isFrom ? a.FromMap : a.ToMap), mapB = (isFrom ? b.FromMap : b.ToMap);
		const EdgeMap::Line* lineA = GetMapLine(mapA, position);
		const EdgeMap::Line* lineB = other.GetMapLine(mapB, position);
		if (lineA == nullptr && lineB == nullptr) {
			return (GetAlong(isFrom ? a.FromSegment : a.ToSegment, axis, position) == other.GetAlong(isFrom ? b.FromSegment : b.ToSegment, axis, position));
		}
		// Only those in the cell that are drawn
		std::int32_t first = (isFrom ? from - a.From + 1 : a.To - from - Size + 1), last = std::min<std::int32_t>(first + Size - 1, isFrom ? a.FromCut + a.FromSeam : a.ToCut + a.ToSeam);
		if (lineA == nullptr || lineB == nullptr) {
			const EdgeMap::Line& line = (lineA != nullptr ? *lineA : *lineB);
			return (std::max(first, line.First) > std::min(last, line.First + line.Count - 1));
		}
		std::int32_t firstA = std::max(first, lineA->First), lastA = std::min(last, lineA->First + lineA->Count - 1);
		std::int32_t firstB = std::max(first, lineB->First), lastB = std::min(last, lineB->First + lineB->Count - 1);
		if (firstA > lastA && firstB > lastB) {
			return true;
		}
		return (firstA == firstB && lastA == lastB && std::memcmp(_maps[std::size_t(mapA)]->Find(*lineA, firstA), other._maps[std::size_t(mapB)]->Find(*lineB, firstB),
			std::size_t(lastA - firstA + 1) * sizeof(EdgeMap::Pixel)) == 0);
	}

	bool TerrainRaster::IsSameCell(TerrainRaster& other, Vector2i cell)
	{
		// Pixels from the edges of a cell within which an edge can be seen in it, farther ones don't matter
		constexpr std::int32_t Reach = KeptDepth + 2 * Size;
		if (_layer == nullptr || other._layer == nullptr || IsGroundDrawn(cell) != other.IsGroundDrawn(cell) || GetDetail(cell) != other.GetDetail(cell) || IsPlainInside(cell) != other.IsPlainInside(cell)) {
			return false;
		}
		if (IsGroundDrawn(cell)) {
			// What is left of such a tile depends only on the tiles around it, which are the same
			auto a = _closedGaps.find(ToCellKey(cell)), b = other._closedGaps.find(ToCellKey(cell));
			if (GetPreviousTile(cell).Ground != other.GetPreviousTile(cell).Ground || (a != _closedGaps.end()) != (b != other._closedGaps.end()) ||
				(a != _closedGaps.end() && std::memcmp(a->second.Rows, b->second.Rows, sizeof(a->second.Rows)) != 0)) {
				return false;
			}
		} else if (IsAdjusted(cell) || other.IsAdjusted(cell)) {
			return false;
		}
		const Shade* shades[] = { GetShade(cell), other.GetShade(cell) };
		if ((shades[0] != nullptr) != (shades[1] != nullptr) || (shades[0] != nullptr && std::memcmp(shades[0], shades[1], sizeof(Shade)) != 0)) {
			return false;
		}
		TerrainRaster* rasters[] = { this, &other };
		for (std::int32_t axis = 0; axis < 2; axis++) {
			std::int32_t index = (axis == 0 ? cell.X : cell.Y), from = (axis == 0 ? cell.Y : cell.X) * Size, to = from + Size;
			Span* spans[2];
			for (std::int32_t i = 0; i < 2; i++) {
				spans[i] = &rasters[i]->GetSpan(axis, index);
				rasters[i]->FindEdges(*spans[i], axis, index);
			}
			// The next run after one that can be seen in the cell
			auto next = [&](const SmallVectorImpl<Run>& runs, std::size_t i, std::int32_t offset) {
				while (i < runs.size() && (runs[i].From >= to + offset || runs[i].To <= from - offset)) {
					i++;
				}
				return i;
			};
			auto isSameEnd = [&](const Run& a, const Run& b, bool isFrom) {
				std::int32_t endA = (isFrom ? a.From : a.To), endB = (isFrom ? b.From : b.To);
				bool isFarA = (isFrom ? from - endA > Reach : endA - to > Reach), isFarB = (isFrom ? from - endB > Reach : endB - to > Reach);
				if (isFarA && isFarB) {
					return true;
				}
				if (endA != endB || _segments[isFrom ? a.FromSegment : a.ToSegment].Shape != other._segments[isFrom ? b.FromSegment : b.ToSegment].Shape ||
					!(isFrom ? a.FromSide == b.FromSide && a.FromOpen == b.FromOpen && a.IsFromGround == b.IsFromGround : a.ToSide == b.ToSide && a.ToOpen == b.ToOpen && a.IsToGround == b.IsToGround)) {
					return false;
				}
				// It takes a while, so only if everything else is the same
				EnsureCuts(isFrom ? a.FromGroup : a.ToGroup);
				other.EnsureCuts(isFrom ? b.FromGroup : b.ToGroup);
				std::int32_t patchA = (isFrom ? a.FromPatch : a.ToPatch), patchB = (isFrom ? b.FromPatch : b.ToPatch);
				if ((patchA >= 0) != (patchB >= 0) ||
					!(isFrom ? a.FromCut == b.FromCut && a.FromSeam == b.FromSeam && a.FromCorner == b.FromCorner : a.ToCut == b.ToCut && a.ToSeam == b.ToSeam && a.ToCorner == b.ToCorner)) {
					return false;
				}
				if (patchA < 0) {
					return true;
				}
				CornerPatch& cutA = *_corners[std::size_t(patchA)];
				CornerPatch& cutB = *other._corners[std::size_t(patchB)];
				if (!cutA.IsCut) {
					CutCorner(cutA);
				}
				if (!cutB.IsCut) {
					other.CutCorner(cutB);
				}
				return (cutA.IsWhole == cutB.IsWhole && std::memcmp(cutA.Rows, cutB.Rows, sizeof(cutA.Rows)) == 0 && std::memcmp(cutA.Weights, cutB.Weights, sizeof(cutA.Weights)) == 0);
			};
			// A row is looked for a pixel farther too, see FindRowRun()
			std::int32_t offset = std::max({ _maxOffset, other._maxOffset, axis });
			auto isSameBeside = [&](const Run& a, const Run& b, std::int32_t line) {
				std::int32_t position = index * Size + line - 1;
				for (bool isFrom : { true, false }) {
					// Those too far to be seen can differ, see isSameEnd()
					bool isSameEdge = ((isFrom ? a.From : a.To) == (isFrom ? b.From : b.To) && (isFrom ? a.FromSide : a.ToSide) == (isFrom ? b.FromSide : b.ToSide));
					if (isSameEdge && !IsSameMap(other, a, b, axis, position, from, isFrom)) {
						return false;
					}
				}
				// Only what a wall sticks out by can be missing there
				bool isFromSeen = (axis != 0 && a.FromSide >= 0 && a.From < to + offset && a.From > from), isToSeen = (axis != 0 && a.ToSide >= 0 && a.To > from - offset && a.To < to);
				// Or a hole in it that's closed
				bool isFromNear = (axis != 0 && a.FromSide >= 0 && a.From < to && a.From > from - DeepestHole), isToNear = (axis != 0 && a.ToSide >= 0 && a.To > from && a.To < to + DeepestHole);
				if ((isFromNear && IsBesideOverhang(a, true, position) != other.IsBesideOverhang(b, true, position)) ||
					(isToNear && IsBesideOverhang(a, false, position) != other.IsBesideOverhang(b, false, position))) {
					return false;
				}
				return ((!isFromSeen || IsBesideEmptyCorner(a, true, position) == other.IsBesideEmptyCorner(b, true, position)) &&
					(!isToSeen || IsBesideEmptyCorner(a, false, position) == other.IsBesideEmptyCorner(b, false, position)));
			};
			for (std::int32_t line = 1; line <= Size; line++) {
				const Line& lineA = spans[0]->Lines[line];
				const Line& lineB = spans[1]->Lines[line];
				for (std::size_t a = next(lineA.Joined, 0, offset), b = next(lineB.Joined, 0, offset); a < lineA.Joined.size() || b < lineB.Joined.size(); ) {
					if (a >= lineA.Joined.size() || b >= lineB.Joined.size()) {
						return false;
					}
					const Run& runA = lineA.Joined[a];
					const Run& runB = lineB.Joined[b];
					if (runA.Owner != runB.Owner || _materials[std::size_t(runA.Owner)] != other._materials[std::size_t(runB.Owner)] || !isSameEnd(runA, runB, true) || !isSameEnd(runA, runB, false) || !isSameBeside(runA, runB, line)) {
						return false;
					}
					a = next(lineA.Joined, a + 1, offset);
					b = next(lineB.Joined, b + 1, offset);
				}
				if (axis != 0) {
					continue;
				}
				for (std::size_t a = next(lineA.Shapes, 0, 0), b = next(lineB.Shapes, 0, 0); a < lineA.Shapes.size() || b < lineB.Shapes.size(); ) {
					if (a >= lineA.Shapes.size() || b >= lineB.Shapes.size()) {
						return false;
					}
					const Run& runA = lineA.Shapes[a];
					const Run& runB = lineB.Shapes[b];
					if (runA.Owner != runB.Owner || _shapes[runA.Owner].Material != other._shapes[runB.Owner].Material || _shapes[runA.Owner].Source->Kind != other._shapes[runB.Owner].Source->Kind ||
						std::max(runA.From, from) != std::max(runB.From, from) || std::min(runA.To, to) != std::min(runB.To, to)) {
						return false;
					}
					a = next(lineA.Shapes, a + 1, 0);
					b = next(lineB.Shapes, b + 1, 0);
				}
			}
		}
		SmallVector<InnerCorner, 4> cornersA, cornersB;
		FindInnerCorners(cell, cornersA);
		other.FindInnerCorners(cell, cornersB);
		if (cornersA.size() != cornersB.size() || !std::equal(cornersA.begin(), cornersA.end(), cornersB.begin())) {
			return false;
		}
		for (const InnerCorner& corner : cornersA) {
			const InnerSeam& a = GetInnerSeam(corner);
			const InnerSeam& b = other.GetInnerSeam(corner);
			if (a.First != b.First || a.Joints.size() != b.Joints.size() || !std::equal(a.Joints.begin(), a.Joints.end(), b.Joints.begin()) || (!a.Joints.empty() && !(a.Edge == b.Edge && a.Wall == b.Wall))) {
				return false;
			}
		}
		SmallVector<const EdgeTail*, 4> tailsA, tailsB;
		FindTails(cell, tailsA);
		other.FindTails(cell, tailsB);
		if (tailsA.size() != tailsB.size() || !std::equal(tailsA.begin(), tailsA.end(), tailsB.begin(), [](const EdgeTail* a, const EdgeTail* b) {
			return (a->Owner == b->Owner && a->Side == b->Side && a->Shape == b->Shape && a->IsFrom == b->IsFrom && a->IsOutside == b->IsOutside && a->Edge == b->Edge && a->From == b->From && a->To == b->To &&
				a->Map.Pixels.size() == b->Map.Pixels.size() && std::memcmp(a->Map.Pixels.data(), b->Map.Pixels.data(), a->Map.Pixels.size() * sizeof(EdgeMap::Pixel)) == 0);
		})) {
			return false;
		}
		SmallVector<OuterCorner, 4> outerA, outerB;
		FindOuterCorners(cell, outerA);
		other.FindOuterCorners(cell, outerB);
		if (outerA.size() != outerB.size() || !std::equal(outerA.begin(), outerA.end(), outerB.begin())) {
			return false;
		}
		const SmallVectorImpl<PlacedDecoration>& listA = GetDecorations(cell.X);
		const SmallVectorImpl<PlacedDecoration>& listB = other.GetDecorations(cell.X);
		auto nextDecoration = [&cell](const SmallVectorImpl<PlacedDecoration>& list, std::size_t i) {
			while (i < list.size() && (list[i].Top >= (cell.Y + 1) * Size || list[i].Bottom <= cell.Y * Size)) {
				i++;
			}
			return i;
		};
		for (std::size_t a = nextDecoration(listA, 0), b = nextDecoration(listB, 0); a < listA.size() || b < listB.size(); ) {
			if (a >= listA.size() || b >= listB.size() || listA[a].Source != listB[b].Source || listA[a].X != listB[b].X ||
				!std::equal(listA[a].Tops.begin(), listA[a].Tops.end(), listB[b].Tops.begin(), listB[b].Tops.end())) {
				return false;
			}
			a = nextDecoration(listA, a + 1);
			b = nextDecoration(listB, b + 1);
		}
		return true;
	}

	TerrainRaster::CellKind TerrainRaster::Classify(Vector2i cell)
	{
		if (GetSignature(cell) == 0) {
			return CellKind::Outside;
		}
		if (_isNearEdge[GetAreaIndex(cell)]) {
			if (IsUntouched(cell)) {
				return CellKind::Outside;
			}
			return (IsDeepInside(cell) && GetInsideKey(cell) >= 0 ? CellKind::Inside : CellKind::Edge);
		}
		std::int32_t shape = FindShape(GetShapes(0, cell.X).Lines[Size / 2 + 1], cell.Y * Size + Size / 2);
		// A tile of the inside that was there is as good
		return (shape >= 0 && !_shapes[std::size_t(shape)].IsGround && GetInsideImage(GetMaterial(_shapes[std::size_t(shape)].Material), cell) == nullptr ? CellKind::Inside : CellKind::Outside);
	}

	std::int32_t TerrainRaster::GetInsideKey(Vector2i cell)
	{
		if (_layer == nullptr) {
			return -1;
		}
		std::int32_t shape = FindShape(GetShapes(0, cell.X).Lines[Size / 2 + 1], cell.Y * Size + Size / 2);
		if (shape < 0) {
			return -1;
		}
		const Material& material = GetMaterial(_shapes[shape].Material);
		std::int32_t index = GetInsideIndex(material, cell);
		// Only a tile solid all over is the inside as it is, or one that isn't anywhere if it's a wall behind the player
		const TerrainImage* image = _tiles.Get((material.InsideTiles.empty() ? material.Source.Fill : material.InsideTiles)[std::size_t(index)]);
		std::uint8_t other = (material.Source.IsBackground ? 1 : 0);
		if (image == nullptr || std::find(std::begin(image->Solid), std::end(image->Solid), other) != std::end(image->Solid)) {
			return -1;
		}
		return _shapes[shape].Material * UINT16_MAX + index;
	}

	TileRef TerrainRaster::GetInsideTile(Vector2i cell)
	{
		std::int32_t key = GetInsideKey(cell);
		if (key < 0) {
			return TileRef{};
		}
		const Material& material = GetMaterial(key / UINT16_MAX);
		std::size_t index = std::size_t(key % UINT16_MAX);
		if (index < material.InsideTiles.size()) {
			return material.InsideTiles[index];
		}
		return (index < material.IsFillChanged.size() && !material.IsFillChanged[index] ? material.Source.Fill[index] : TileRef{});
	}

	bool TerrainRaster::IsLaidInside(TerrainRaster& before, Vector2i cell, const TileRef& tile)
	{
		if (before.Classify(cell) != CellKind::Inside) {
			return false;
		}
		std::int32_t key = GetInsideKey(cell), keyBefore = before.GetInsideKey(cell);
		if (key < 0 || keyBefore < 0 || _materials[std::size_t(key / UINT16_MAX)] != before._materials[std::size_t(keyBefore / UINT16_MAX)]) {
			return false;
		}
		// One that was drawn there is drawn again, it can be another one now
		TileRef drawn = before.GetInsideTile(cell);
		GroundPart part;
		return (!drawn.IsEmpty() && tile != drawn && FindPart(GetMaterial(key / UINT16_MAX), tile, part) && !part.IsEdge);
	}

	bool TerrainRaster::IsUntouched(Vector2i cell)
	{
		if (IsAdjusted(cell)) {
			return false;
		}
		bool isGroundDrawn = IsGroundDrawn(cell);
		for (std::int32_t axis = 0; axis < 2; axis++) {
			// Rows tell only what sticks out of walls, the columns tell all of the inside
			if (axis == 1 && _maxOffset == 0) {
				break;
			}
			std::int32_t index = (axis == 0 ? cell.X : cell.Y), from = (axis == 0 ? cell.Y : cell.X) * Size, to = from + Size;
			Span& span = GetSpan(axis, index);
			for (std::int32_t line = 1; line <= Size; line++) {
				for (const Run& run : span.Lines[line].Shapes) {
					if (run.From < to && run.To > from && run.From < run.To && IsShownIn(run.Owner, isGroundDrawn)) {
						return false;
					}
				}
				for (const Run& run : span.Lines[line].Joined) {
					// What sticks out of an edge farther away, or doesn't
					bool isAfter = (run.From >= to);
					if ((isAfter || run.To <= from) && (isAfter ? run.From - to : from - run.To) < _maxOffset && IsShownIn(_segments[std::size_t(isAfter ? run.FromSegment : run.ToSegment)].Shape, isGroundDrawn)) {
						FindEdges(span, axis, index);
						if ((isAfter ? run.From - to : from - run.To) < GetOverhang(run, axis, index * Size + line - 1, isAfter)) {
							return false;
						}
					}
				}
			}
		}
		for (const PlacedDecoration& decoration : GetDecorations(cell.X)) {
			if (decoration.Top < (cell.Y + 1) * Size && decoration.Bottom > cell.Y * Size) {
				return false;
			}
		}
		SmallVector<OuterCorner, 4> corners;
		SmallVector<const EdgeTail*, 4> tails;
		FindOuterCorners(cell, corners);
		FindTails(cell, tails);
		return (corners.empty() && tails.empty() && GetShade(cell) == nullptr);
	}

	bool TerrainRaster::IsDeepInside(Vector2i cell)
	{
		if (GetPreviousImage(cell) != nullptr || GetShade(cell) != nullptr) {
			// Ground that was there can stay in it
			return false;
		}
		SmallVector<InnerCorner, 4> corners;
		SmallVector<OuterCorner, 4> outerCorners;
		SmallVector<const EdgeTail*, 4> tails;
		FindInnerCorners(cell, corners);
		FindOuterCorners(cell, outerCorners);
		FindTails(cell, tails);
		if (!corners.empty() || !outerCorners.empty() || !tails.empty()) {
			return false;
		}
		std::int32_t material = -1;
		for (std::int32_t axis = 0; axis < 2; axis++) {
			std::int32_t index = (axis == 0 ? cell.X : cell.Y), from = (axis == 0 ? cell.Y : cell.X) * Size, to = from + Size;
			Span& span = GetSpan(axis, index);
			FindEdges(span, axis, index);
			for (std::int32_t i = 1; i <= Size; i++) {
				const Run* covering = nullptr;
				for (const Run& run : span.Lines[i].Joined) {
					if (run.From >= to || run.To <= from) {
						// What sticks out of a shape of another material in front can reach here
						bool isAfter = (run.From >= to);
						std::int32_t distance = (isAfter ? run.From - to : from - run.To);
						if (distance < _maxOffset && distance < GetOverhang(run, axis, index * Size + i - 1, isAfter)) {
							return false;
						}
						continue;
					}
					if (covering != nullptr || run.From > from || run.To < to) {
						return false;
					}
					covering = &run;
				}
				if (covering == nullptr || (material >= 0 && covering->Owner != material)) {
					return false;
				}
				for (bool isFrom : { true, false }) {
					std::int32_t side = (isFrom ? covering->FromSide : covering->ToSide), distance = (isFrom ? from - covering->From : covering->To - to);
					if (side < 0 && distance < GetMaterial(covering->Owner).Source.Outline * 5) {
						// The outline can be seen farther on a steep edge
						return false;
					}
					if (side < 0 || distance >= std::max(GetMaterial(covering->Owner).Strips[side].Reach, Size)) {
						continue;
					}
					EnsureCuts(isFrom ? covering->FromGroup : covering->ToGroup);
					// A corner tile can be deeper than the strip beside it
					if (distance < (isFrom ? covering->FromCut + covering->FromSeam : covering->ToCut + covering->ToSeam) || ((isFrom ? covering->FromPatch : covering->ToPatch) >= 0 && distance < Size)) {
						return false;
					}
				}
				material = covering->Owner;
			}
		}
		return true;
	}

	bool TerrainRaster::Draw(Vector2i cell, TerrainImage& image)
	{
		DrawnCell now;
		DrawnCell* drawn = &now;
		auto it = _drawnCells.find(ToCellKey(cell));
		if (it != _drawnCells.end() && it->second->Image != nullptr) {
			// For a cell next to it
			drawn = it->second.get();
			image = *drawn->Image;
			drawn->Image = nullptr;
		} else {
			now.IsTouched = DrawCell(cell, image, now);
		}
		if (drawn->IsTouched) {
			RemoveLoosePieces(cell, image, *drawn);
		}
		return drawn->IsTouched;
	}

	void TerrainRaster::RemoveLoosePieces(Vector2i cell, TerrainImage& image, const DrawnCell& drawn)
	{
		std::uint32_t allSeen = ~0u, anyOwn = 0;
		for (std::int32_t y = 0; y < Size; y++) {
			allSeen &= drawn.Seen[y];
			anyOwn |= drawn.Own[y];
		}
		if (allSeen == ~0u || anyOwn == 0 || !IsNearOutline(cell)) {
			return;
		}
		auto getCell = [&](Vector2i other) -> const DrawnCell* {
			if (other == cell) {
				return &drawn;
			}
			if (!_layer->Contains(other.X, other.Y)) {
				return nullptr;
			}
			std::unique_ptr<DrawnCell>& known = _drawnCells[ToCellKey(other)];
			if (known == nullptr) {
				known = std::make_unique<DrawnCell>();
				known->Image = std::make_unique<TerrainImage>();
				known->IsTouched = DrawCell(other, *known->Image, *known);
				if (!known->IsTouched) {
					// What was there before
					const TerrainImage* previous = GetPreviousImage(other);
					for (std::int32_t i = 0; i < TerrainImage::PixelCount && previous != nullptr; i++) {
						known->Seen[i / Size] |= (previous->Pixels[i] != 0 ? 1u << (i % Size) : 0);
					}
				}
			}
			return known.get();
		};
		auto isHere = [](Vector2i position) {
			return (position.X >= 0 && position.Y >= 0 && position.X < Size && position.Y < Size);
		};
		// Those right beside it are looked into many times
		const DrawnCell* beside[3][3] = {};
		bool isKnownBeside[3][3] = {};
		auto isIn = [&](std::uint32_t (DrawnCell::*rows)[Size], Vector2i position) {
			if (isHere(position)) {
				return (((drawn.*rows)[position.Y] & (1u << position.X)) != 0);
			}
			Vector2i offset(FloorDivide(position.X, Size), FloorDivide(position.Y, Size));
			const DrawnCell* other;
			if (std::abs(offset.X) <= 1 && std::abs(offset.Y) <= 1) {
				if (!isKnownBeside[offset.Y + 1][offset.X + 1]) {
					isKnownBeside[offset.Y + 1][offset.X + 1] = true;
					beside[offset.Y + 1][offset.X + 1] = getCell(cell + offset);
				}
				other = beside[offset.Y + 1][offset.X + 1];
			} else {
				other = getCell(cell + offset);
			}
			return (other != nullptr && ((other->*rows)[position.Y - offset.Y * Size] & (1u << (position.X - offset.X * Size))) != 0);
		};

		// Pixels that are of a square of 2 pixels in this cell
		std::uint32_t isThick[Size] = {};
		for (std::int32_t y = 0; y + 1 < Size; y++) {
			std::uint32_t both = drawn.Seen[y] & drawn.Seen[y + 1], squares = both & (both >> 1);
			isThick[y] |= squares | (squares << 1);
			isThick[y + 1] |= squares | (squares << 1);
		}
		// Whether a pixel of rocks isn't of any
		auto isThin = [&](Vector2i position) {
			if (isHere(position)) {
				if ((isThick[position.Y] & (1u << position.X)) != 0) {
					return false;
				}
				if (position.X > 0 && position.Y > 0 && position.X < Size - 1 && position.Y < Size - 1) {
					return true;
				}
			}
			for (Vector2i corner : { Vector2i(-1, -1), Vector2i(0, -1), Vector2i(-1, 0), Vector2i(0, 0) }) {
				Vector2i first = position + corner;
				if (isIn(&DrawnCell::Seen, first) && isIn(&DrawnCell::Seen, first + Vector2i(1, 0)) && isIn(&DrawnCell::Seen, first + Vector2i(0, 1)) && isIn(&DrawnCell::Seen, first + Vector2i(1, 1))) {
					return false;
				}
			}
			return true;
		};
		constexpr Vector2i Steps[] = { Vector2i(1, 0), Vector2i(0, 1), Vector2i(-1, 0), Vector2i(0, -1), Vector2i(1, 1), Vector2i(-1, 1), Vector2i(-1, -1), Vector2i(1, -1) };
		// Rocks only a pixel thick are a hair, however they're connected with the rest, nothing holds by it
		auto isHair = [&](Vector2i start) {
			if (!isIn(&DrawnCell::Rock, start) || !isThin(start)) {
				return false;
			}
			Vector2i found[MostLoose];
			std::int32_t count = 1;
			found[0] = start;
			for (std::int32_t i = 0; i < count; i++) {
				for (Vector2i step : Steps) {
					Vector2i next = found[i] + step;
					if (std::find(found, found + count, next) != found + count || !isIn(&DrawnCell::Seen, next) || !isThin(next)) {
						continue;
					}
					if (count >= MostLoose || !isIn(&DrawnCell::Rock, next)) {
						return false;
					}
					found[count++] = next;
				}
			}
			return (count >= LeastHair);
		};
		std::uint32_t isRemoved[Size] = {};
		bool isAnyRemoved = false;
		for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
			std::uint32_t bit = 1u << (i % Size);
			if ((drawn.Rock[i / Size] & ~isThick[i / Size] & bit) != 0 && isHair(Vector2i(i % Size, i / Size))) {
				isRemoved[i / Size] |= bit;
				isAnyRemoved = true;
			}
		}
		// Anything that touches the rest not even by a corner, then rocks that touch it only by a corner
		for (bool isRock : { false, true }) {
			auto rows = (isRock ? &DrawnCell::Rock : &DrawnCell::Own);
			std::int32_t stepCount = (isRock ? 4 : 8);
			std::uint32_t isKnown[Size] = {}, isLarge[Size] = {};
			for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
				Vector2i start(i % Size, i / Size);
				if (((drawn.*rows)[start.Y] & ~isKnown[start.Y] & ~isRemoved[start.Y] & (1u << start.X)) == 0) {
					continue;
				}
				Vector2i found[MostLoose];
				std::int32_t count = 1;
				found[0] = start;
				bool isLoose = true;
				// The cells next to it only if all that's here is small, they have to be drawn for it
				for (bool isEverywhere : { false, true }) {
					bool isAtBorder = false;
					count = 1;
					for (std::int32_t j = 0; j < count && isLoose; j++) {
						for (std::int32_t k = 0; k < stepCount; k++) {
							Vector2i next = found[j] + Steps[k];
							if (!isHere(next) && !isEverywhere) {
								isAtBorder = true;
								continue;
							}
							if (std::find(found, found + count, next) != found + count || !isIn(&DrawnCell::Seen, next) || isHair(next)) {
								continue;
							}
							if (count >= MostLoose || !isIn(rows, next) || (isHere(next) && (isLarge[next.Y] & (1u << next.X)) != 0)) {
								isLoose = false;
								break;
							}
							found[count++] = next;
						}
					}
					if (!isLoose || !isAtBorder) {
						break;
					}
				}
				for (std::int32_t j = 0; j < count; j++) {
					if (isHere(found[j])) {
						std::uint32_t bit = 1u << found[j].X;
						isKnown[found[j].Y] |= bit;
						(isLoose ? isRemoved : isLarge)[found[j].Y] |= bit;
					}
				}
				isAnyRemoved |= isLoose;
			}
		}
		if (!isAnyRemoved || !FindTile(image).IsEmpty()) {
			// A tile of the tile set stays as it is
			return;
		}
		for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
			if ((isRemoved[i / Size] & (1u << (i % Size))) != 0) {
				image.Pixels[i] = 0;
			}
		}
	}

	bool TerrainRaster::DrawCell(Vector2i cell, TerrainImage& image, DrawnCell& drawn)
	{
		std::fill(std::begin(drawn.Seen), std::end(drawn.Seen), 0u);
		std::fill(std::begin(drawn.Own), std::end(drawn.Own), 0u);
		std::fill(std::begin(drawn.Rock), std::end(drawn.Rock), 0u);
		image.Clear();
		if (_layer == nullptr || IsUntouched(cell)) {
			return false;
		}
		Span& columns = GetSpan(0, cell.X);
		Span& rows = GetSpan(1, cell.Y);
		FindEdges(columns, 0, cell.X);
		FindEdges(rows, 1, cell.Y);
		const TerrainImage* previous = GetAdjustedImage(cell);
		// Ground laid by hand that is drawn again stays solid where it was
		bool isGroundDrawn = IsGroundDrawn(cell);
		const TerrainImage* ground = (isGroundDrawn ? GetPreviousImage(cell) : nullptr);
		auto closedGaps = (isGroundDrawn ? _closedGaps.find(ToCellKey(cell)) : _closedGaps.end());
		const Shade* shade = GetShade(cell);
		bool wasBackdrop = ((shade != nullptr || _hasBackground) && IsBackdrop(previous));
		SmallVector<const PlacedDecoration*, 8> decorations;
		for (const PlacedDecoration& decoration : GetDecorations(cell.X)) {
			if (decoration.Top < (cell.Y + 1) * Size && decoration.Bottom > cell.Y * Size) {
				decorations.push_back(&decoration);
			}
		}

		SmallVector<InnerCorner, 4> innerCorners;
		FindInnerCorners(cell, innerCorners);
		SmallVector<OuterCorner, 4> outerCorners;
		FindOuterCorners(cell, outerCorners);
		SmallVector<const EdgeTail*, 4> tails;
		FindTails(cell, tails);

		bool isTouched = IsAdjusted(cell), anyTrueColor = false;
		bool isTrueColor[TerrainImage::PixelCount];
		// The next position after one where a run starts or ends, everything stays the same until then
		auto getEnd = [](const SmallVectorImpl<Run>& runs, std::int32_t position) {
			std::int32_t end = INT32_MAX;
			for (const Run& run : runs) {
				if (run.From > position) {
					end = std::min(end, run.From);
				} else if (run.To > position) {
					end = std::min(end, run.To);
				}
			}
			return end;
		};
		// The run of each row the pixel is in, looked for again only when it ends or the material changes
		struct RowState
		{
			const Run* Found = nullptr;
			std::int32_t End = INT32_MIN;
			std::int32_t Material = -1;
		};
		RowState rowStates[Size];
		// A pixel of the shapes behind one that isn't seen there, as between blades of grass
		auto composeBehind = [&](std::int32_t shape, std::int32_t x, std::int32_t y, Sample& sample) {
			const Line& column = columns.Lines[x - cell.X * Size + 1];
			std::int32_t known = _shapes[shape].Material;
			while (sample.IsGap) {
				std::int32_t next = -1;
				for (const Run& run : column.Shapes) {
					if (y >= run.From && y < run.To && run.Owner < shape) {
						next = std::max(next, run.Owner);
					}
				}
				if (next < 0) {
					return;
				}
				shape = next;
				std::int32_t material = _shapes[next].Material;
				if (material != known) {
					known = material;
					sample = Compose(GetMaterial(material), x, y, FindRowRun(rows.Lines[y - cell.Y * Size + 1].Joined, material, x), FindRun(column.Joined, material, y), Layer::SurfaceCorners);
				}
			}
		};

		for (std::int32_t px = 0; px < Size; px++) {
			std::int32_t x = cell.X * Size + px;
			const Line& column = columns.Lines[px + 1];
			const Run* columnRun = nullptr;
			const Material* material = nullptr;
			std::int32_t shape = -1, materialIndex = -1, columnEnd = INT32_MIN;
			for (std::int32_t py = 0; py < Size; py++) {
				std::int32_t y = cell.Y * Size + py, i = py * Size + px;
				if (y >= columnEnd) {
					shape = FindShape(column, y);
					shape = (shape >= 0 && IsShownIn(shape, isGroundDrawn) ? shape : -1);
					columnEnd = getEnd(column.Shapes, y);
					materialIndex = (shape >= 0 ? _shapes[shape].Material : -1);
					material = (shape >= 0 ? &GetMaterial(materialIndex) : nullptr);
					columnRun = (shape >= 0 ? FindRun(column.Joined, materialIndex, y) : nullptr);
				}
				bool wasSolid = (previous != nullptr && previous->Solid[i] != 0);
				std::uint32_t pixel = (previous != nullptr ? previous->Pixels[i] : 0);
				bool pixelTrueColor = (previous != nullptr && previous->TrueColor), isOwn = false, isRock = false;

				bool isBackground = (shape >= 0 && _shapes[shape].IsBackground), isShaded = false;
				if (shade != nullptr && shade->Weights[py][px] != 0 && !wasSolid) {
					isShaded = true;
					if (wasBackdrop && pixel != 0) {
						pixel = GetShadedColor(pixel, pixelTrueColor, shade->Weights[py][px]);
						isTouched |= (shape < 0);
					}
				}

				if (shape >= 0) {
					isTouched = true;
					bool isClosed = (closedGaps != _closedGaps.end() && ((closedGaps->second.Rows[py] >> px) & 1) != 0);
					image.Solid[i] = (_shapes[shape].IsGround && !isClosed ? (ground != nullptr ? ground->Solid[i] : 0) : (isBackground && !wasSolid ? 0 : 1));
					// Ground that was there stays as it is where the surface is below its own surface, or a ceiling above its own one
					bool isKept = (wasSolid && pixel != 0 && columnRun != nullptr);
					if (isBackground) {
						// It's behind everything but another wall
						isKept = (pixel != 0 && !wasBackdrop);
					} else if (isKept && _shapes[shape].Source->Kind == TerrainKind::Ceiling) {
						isKept = (!columnRun->ToOpen && columnRun->To - y <= KeptDepth);
					} else if (isKept) {
						isKept = (!columnRun->FromOpen && y - columnRun->From < KeptDepth);
					}
					if (!isKept) {
						RowState& row = rowStates[py];
						if (x >= row.End || row.Material != materialIndex) {
							const Line& line = rows.Lines[py + 1];
							row.Found = FindRowRun(line.Joined, materialIndex, x);
							row.End = (row.Found != nullptr && x < row.Found->From ? row.Found->From : getEnd(line.Joined, x));
							row.Material = materialIndex;
						}
						Sample sample = Compose(*material, x, y, row.Found, columnRun, Layer::SurfaceCorners);
						std::int32_t dark = 0;
						for (const EdgeTail* tail : tails) {
							const Texture& strip = material->Strips[tail->Side];
							std::size_t found = (tail->Owner == materialIndex && !tail->IsOutside ? FindTailPixel(*tail, x, y) : NoPixel);
							if (found < strip.Pixels.size() && strip.Pixels[found] != 0) {
								sample = Sample{ strip.Pixels[found], strip.TrueColor, false, false };
							}
						}
						for (const InnerCorner& corner : innerCorners) {
							if (corner.Material == materialIndex) {
								AddInnerCorner(sample, corner, x, y);
							}
						}
						if (sample.IsGap && shape > 0 && _materials.size() > 1) {
							composeBehind(shape, x, y, sample);
							dark = 0;
						}
						if (sample.IsGap && row.Found != nullptr && ((x - row.Found->From < DeepestHole && IsBesideOverhang(*row.Found, true, y)) ||
							(row.Found->To - x <= DeepestHole && IsBesideOverhang(*row.Found, false, y)))) {
							sample = GetInside(*material, x, y);
						}
						// A tile taken as it is stays so, it can be an animated one
						bool isWhole = (columnRun != nullptr && columnRun->FromPatch >= 0 && _corners[std::size_t(columnRun->FromPatch)]->IsWhole && y - columnRun->From < Size);
						dark = (isWhole ? dark : std::max(dark, GetOutlineWeight(*material, row.Found, x, columnRun, y)));
						if (!sample.IsGap) {
							pixel = sample.Pixel;
							pixelTrueColor = sample.TrueColor;
							if (dark > 0 && pixel != 0) {
								pixel = GetShadedColor(GetMaterial(materialIndex), pixel, pixelTrueColor, dark);
							}
							if (isBackground && isShaded) {
								pixel = GetShadedColor(pixel, pixelTrueColor, shade->Weights[py][px]);
							}
							// Blades of grass, or anything else that grows on the edges, isn't of the rocks
							auto isGrown = [&](std::int32_t depth, bool isFrom) {
								std::int32_t side = (isFrom ? columnRun->FromSide : columnRun->ToSide);
								return (side >= 0 && material->Strips[side].Least > MinCut && depth <= material->Strips[side].Reach && GetStripDepth(*columnRun, isFrom, depth, x) <= material->Strips[side].Least);
							};
							isOwn = true;
							isRock = (sample.Thing != 2 && (columnRun == nullptr || (!isGrown(y - columnRun->From + 1, true) && !isGrown(columnRun->To - y, false))));
						}
					}
				} else {
					image.Solid[i] = ((ground != nullptr ? ground->Solid[i] != 0 : wasSolid) ? 1 : 0);
					if (!wasSolid) {
						for (const PlacedDecoration* decoration : decorations) {
							const Texture& source = decoration->Source->Image;
							std::int32_t u = x - decoration->X, v = y - decoration->Tops[std::size_t(u)];
							std::uint32_t over = (v >= 0 && v < source.Height ? source.Pixels[std::size_t(v) * std::size_t(source.Width) + std::size_t(u)] : 0);
							if (over != 0) {
								pixel = over;
								pixelTrueColor = source.TrueColor;
								isTouched = true;
							}
						}
					}
				}

				if ((_maxOffset > 0 || !outerCorners.empty()) && !wasSolid) {
					// What sticks out of the edges, of the shapes in front of the one here, isn't solid
					auto drawOverhang = [&](const Line& line, std::int32_t axis, std::int32_t position, std::int32_t along) {
						for (const Run& run : line.Joined) {
							std::int32_t side = -1, distance = 0, segment = 0;
							bool isFrom = (position < run.From);
							if (run.FromSide >= 0 && isFrom) {
								side = run.FromSide;
								distance = run.From - position;
								segment = run.FromSegment;
							} else if (run.ToSide >= 0 && position >= run.To) {
								side = run.ToSide;
								distance = position - run.To + 1;
								segment = run.ToSegment;
							}
							if (side < 0 || distance > _maxOffset || _segments[segment].Shape <= shape || !IsShownIn(_segments[segment].Shape, isGroundDrawn)) {
								continue;
							}
							if (distance > std::max(GetOverhang(run, axis, along, isFrom), GetMaterial(run.Owner).Strips[side].Offset) || (axis == 1 && IsBesideEmptyCorner(run, isFrom, y))) {
								continue;
							}
							EnsureCuts(isFrom ? run.FromGroup : run.ToGroup);
							std::int32_t corner = (isFrom ? run.FromCorner : run.ToCorner);
							if (corner > 0) {
								// Only as far as the tile of the corner is taken
								CornerPatch& patch = *_corners[std::size_t(isFrom ? run.FromPatch : run.ToPatch)];
								if (!patch.IsCut) {
									CutCorner(patch);
								}
								std::int32_t u = (corner - 1) % Size;
								bool isTaken = patch.Contains(patch.IsRight ? Size - 1 - u : u, 0);
								if (!isTaken && axis == 0 && isFrom && (patch.IsRight ? Size - 1 - u : u) < Size - patch.Inset) {
									// Where it's lower than the strip, as at a round end
									const Texture& tile = GetTexture(GetMaterial(run.Owner), side, corner);
									const Texture& surface = GetMaterial(run.Owner).Strips[side];
									isTaken = (!tile.Heights.empty() && !surface.Heights.empty() && tile.Heights[std::size_t(u)] < surface.Heights[std::size_t(surface.GetColumn(GetAlong(segment, 0, along)))]);
								}
								corner = (isTaken ? corner : 0);
							}
							const Texture& strip = GetTexture(GetMaterial(run.Owner), side, corner);
							std::int32_t row = GetMaterial(run.Owner).Strips[side].Offset - distance;
							std::size_t found = NoPixel;
							if (corner <= 0) {
								found = FindStripPixel(strip, run, axis, isFrom, 1 - distance, along);
							} else if (row >= 0) {
								found = std::size_t(row) * std::size_t(strip.Width) + std::size_t((corner - 1) % Size);
							}
							if (found >= strip.Pixels.size()) {
								continue;
							}
							std::uint32_t over = strip.Pixels[found];
							if (over != 0) {
								pixel = over;
								pixelTrueColor = strip.TrueColor;
								isTouched = true;
								isOwn = true;
							}
						}
					};
					// The end of a surface goes over the wall below it
					bool isAtCorner = false;
					for (const OuterCorner& corner : outerCorners) {
						std::uint32_t over;
						if ((shape >= 0 && !isBackground) || !GetOuterPixel(corner, x, y, over)) {
							continue;
						}
						isAtCorner = true;
						if (over != 0) {
							pixel = over;
							pixelTrueColor = GetMaterial(corner.Material).OuterCorners[corner.IsRight ? TerrainMaterial::TopRight : TerrainMaterial::TopLeft].TrueColor;
							isTouched = true;
							isOwn = true;
						}
					}
					// Where a surface runs into a wall is its tile, or the wall goes over the end of the surface
					CornerOverhang inner = CornerOverhang::None;
					for (const InnerCorner& corner : innerCorners) {
						std::uint32_t over = 0;
						CornerOverhang found = (corner.Shape > shape && IsShownIn(corner.Shape, isGroundDrawn) ? GetInnerOverhang(corner, x, y, over) : CornerOverhang::None);
						inner = (found != CornerOverhang::None ? found : inner);
						if (found == CornerOverhang::Tile && over != 0) {
							pixel = over;
							pixelTrueColor = GetInnerTile(corner)->TrueColor;
							isTouched = true;
							isOwn = true;
						}
					}
					if (!isAtCorner && inner != CornerOverhang::Tile) {
						drawOverhang(rows.Lines[py + 1], 1, x, y);
					}
					for (const EdgeTail* tail : tails) {
						const Texture& strip = GetMaterial(tail->Owner).Strips[tail->Side];
						std::size_t found = (tail->IsOutside && tail->Shape > shape ? FindTailPixel(*tail, x, y) : NoPixel);
						if (found < strip.Pixels.size() && strip.Pixels[found] != 0) {
							pixel = strip.Pixels[found];
							pixelTrueColor = strip.TrueColor;
							isTouched = true;
							isOwn = true;
						}
					}
					if (inner == CornerOverhang::None) {
						drawOverhang(column, 0, y, x);
					}
				}
				if (pixel == 0 && shape < 0 && ground != nullptr && ground->Solid[i] != 0) {
					// Its outline is a little simpler than it was
					pixel = ground->Pixels[i];
					pixelTrueColor = ground->TrueColor;
					isOwn = isRock = true;
				}
				image.Pixels[i] = pixel;
				if (pixel != 0) {
					drawn.Seen[py] |= 1u << px;
					drawn.Own[py] |= (isOwn ? 1u << px : 0);
					drawn.Rock[py] |= (isRock ? 1u << px : 0);
				}
				isTrueColor[i] = (pixelTrueColor && pixel != 0);
				anyTrueColor |= isTrueColor[i];
			}
		}
		if (anyTrueColor) {
			const std::uint32_t* palette = _tiles.GetPalette();
			image.TrueColor = true;
			for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
				if (!isTrueColor[i] && image.Pixels[i] != 0) {
					image.Pixels[i] = (palette[image.Pixels[i] & 0xFF] | 0xFF000000u);
				}
			}
		}
		return isTouched;
	}
}

#endif
