#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "GroundOutline.h"
#include "TerrainTiles.h"
#include "../Document/TerrainShapes.h"
#include "../../../nCine/Primitives/Rect.h"

#include <cmath>
#include <memory>
#include <unordered_map>

namespace Jazz2::Editor
{
	/**
		@brief Draws the shapes of terrain of a layer into its cells

		The inside of a shape is the inside of its material, repeated from the corner of the layer. Along the edges are the
		strips of the material, on straight edges just as they are in the tile set. Where an edge leans they're turned with
		it, each pixel is the one as far from the edge and as far along it, so a strip is as thick everywhere and nothing on
		it is stretched, and all colors are of the palette. An edge up to the angle of the material is a surface or a ceiling,
		drawn by columns, a steeper one is a wall, drawn by rows. Where an edge ends beside nothing, as on the side of an
		island, is the tile of the corner. Each of them is put over those before it and cut where the difference is seen the
		least, and the colors on both sides of the cut are mixed into the nearest ones the material has. The collision is
		exactly the inside of the outline.

		Shapes of the same material join where they overlap. Ground laid by hand of the same tiles (see
		@ref TerrainMaterial::Ground) is joined with them too: its outline near the shapes is found (see @ref GroundOutline),
		and its tiles that have something of an edge on them are drawn again with it where a shape touches them, so what is
		along the edges goes on from one to the other, and nothing of them is left inside. Its other tiles stay as they are,
		also inside of the shapes.

		Any other tiles that were there before are drawn where the shapes don't reach, and no edge is drawn where a shape
		touches their collision. Those that only look as the ground without any collision don't end where a shape touches them
		anymore. On something else that's there, as a block, the surface goes on under it.

		A material can be a wall behind the player (see @ref TerrainMaterial::IsBackground), its shapes are always behind the
		others and nothing of them is solid. The shadow of the terrain falls on such a wall, and on tiles that were there before
		and look as one, as far as the material of the terrain has it.

		Decorations stand on the surface, and hang from ceilings, in columns of cells chosen at random. Those on something
		narrow, as a tree, stay as they are, those as wide on the ground as they are, as a bush, follow it as grass does. On
		flat ground along the cells all of them are just the tiles of the tile set.

		Every cell is drawn on its own from what is around it only, so it always comes out the same, whichever cells are
		drawn with it. @ref GetSignature() tells whether it would come out the same with other shapes.
	*/
	class TerrainRaster
	{
	public:
		/** @brief What a cell is */
		enum class CellKind : std::uint8_t
		{
			Outside,		/**< No shape reaches it */
			Inside,			/**< Only the inside of a shape, see @ref GetInsideTile() and @ref GetInsideKey() */
			Edge			/**< Anything else, it has to be drawn, see @ref Draw() */
		};

		/** @brief Returns the tile a cell of the layer had before any terrain */
		using PreviousGetter = Function<TileRef(Vector2i)>;

		/** @brief Creates it for the shapes of a layer, those that lay only tiles of the tile set or have no material are left out */
		TerrainRaster(TerrainTiles& tiles, std::int32_t layer, const TerrainData& terrain, PreviousGetter&& getPrevious);
		~TerrainRaster();

		TerrainRaster(const TerrainRaster&) = delete;
		TerrainRaster& operator=(const TerrainRaster&) = delete;

		/** @brief Returns the cells the shapes can reach, within the layer */
		const Recti& GetArea() const {
			return _area;
		}
		/** @brief Returns a number of everything of the shapes a cell depends on, 0 if no shape is near it */
		std::uint64_t GetSignature(Vector2i cell);
		/**
		 * @brief Returns whether a cell comes out the same as with other shapes
		 *
		 * It's for cells whose signatures differ, only a few of those really change. Both have to be made of the same tiles,
		 * and over the same tiles that were there before.
		 */
		bool IsSame(TerrainRaster& other, Vector2i cell);
		/** @brief Tells that a tile that isn't of the terrain is another one than for the raster it's compared with, cells around it have another signature then */
		void MarkChanged(Vector2i cell);
		/** @brief Returns what a cell is */
		CellKind Classify(Vector2i cell);
		/** @brief Returns the tile of a cell that's inside of a shape, the empty tile if it isn't any single tile */
		TileRef GetInsideTile(Vector2i cell);
		/**
		 * @brief Returns a number of what is in a cell that's inside of a shape, all cells of the same one look the same
		 *
		 * It's -1 if the inside isn't solid all over there.
		 */
		std::int32_t GetInsideKey(Vector2i cell);
		/**
		 * @brief Returns whether a tile that's in a cell can stay there, one of ground laid by hand that was made into a shape
		 *
		 * The cell has to be inside both with these shapes and with those before, then the ground looks there as it did.
		 */
		bool IsLaidInside(TerrainRaster& before, Vector2i cell, const TileRef& tile);
		/** @brief Draws a cell with the tile that was there before, returns `false` if nothing of the shapes is in it */
		bool Draw(Vector2i cell, TerrainImage& image);
		/** @brief Returns the tile of a material that looks and collides the same as an image, or the empty tile if there's none */
		TileRef FindTile(const TerrainImage& image);
		/**
		 * @brief Returns an animated tile of the materials that looks like an image, or the empty tile
		 *
		 * What was behind it can be seen where the tile is empty, it can't be a part of an animated one.
		 */
		TileRef FindAnimatedTile(const TerrainImage& image) const;
		/** @brief Returns how exactly a cell has to be drawn, by the shapes that are in it or beside it */
		TerrainDetail GetDetail(Vector2i cell);
		/** @brief Returns whether a position in pixels of the layer is inside of a shape */
		bool IsInside(Vector2i position);
		/**
		 * @brief Finds the outlines of ground laid by hand in some cells, the solid side is on the right of them
		 *
		 * Edges of the tiles of the material with an index go straight through what is uneven on them. Anything else that's
		 * solid isn't the ground if it doesn't look as its inside, as a pillar or a window, unless none of the tiles is of the
		 * material, or the index is -1.
		 * Returns `false` then, it isn't known where the edges have graphics. Only the cells with something of the ground are
		 * left in @p cells.
		 */
		bool TraceGround(std::int32_t materialIndex, SmallVectorImpl<Vector2i>& cells, SmallVectorImpl<SmallVector<GroundPoint, 0>>& outlines);

	private:
		static constexpr std::int32_t Size = TerrainImage::Size;
		static constexpr std::int32_t FullWeight = 16;
		// Cells on a side after which random things of a material repeat, a power of two
		static constexpr std::int32_t RandomPeriod = 64;

		// A strip or an inside of a material as one image; a strip has rows from the edge to the inside and columns along the
		// edge, whichever side it's of
		struct Texture
		{
			std::int32_t Width = 0;
			std::int32_t Height = 0;
			std::int32_t Offset = 0;
			// How deep it has to be drawn at least, what is on the edge ends there, as grass does
			std::int32_t Least = 0;
			// Pixels below the edge it can reach to by columns or rows, where the edge leans the most
			std::int32_t Reach = 0;
			// Of TerrainStrip
			std::int32_t Depth = 0;
			bool IsStraight = false;
			bool IsTurned = false;
			// Lines of the edge a group of its tiles is spread over if whole ones are fitted to it, 0 otherwise
			std::int32_t Fitted = 0;
			// How high above the edge each of its columns begins, negative if it's below it, and how high most of them do
			SmallVector<std::int16_t, 0> Heights;
			std::int32_t UsualHeight = 0;
			// They differ from each other, as blades of grass or snow
			bool IsRough = false;
			// How deep each line of it has to be drawn so a thing on it is whole, as a small plant between rocks, empty if there's
			// none, and the deepest of them
			SmallVector<std::uint8_t, 0> LeastAt;
			std::int32_t MostLeast = 0;
			// Where the first thing that isn't on the edge begins in each line and ends, 0 if there's none
			SmallVector<Vector2i, 0> ThingsAt;
			// Pixels of such things are 2, those around them that belong to them 1, empty if there are none
			SmallVector<std::uint8_t, 0> Things;
			bool TrueColor = false;
			SmallVector<std::uint32_t, 0> Pixels;
			// Dark pixels between lighter ones, as between rocks, a joint isn't seen there
			SmallVector<std::uint8_t, 0> Cracks;
			// Columns of pixels that stay together, and which of them are where along the edge, empty if all are in order
			std::int32_t GroupWidth = 0;
			SmallVector<std::uint8_t, 0> Order;

			bool IsEmpty() const {
				return Pixels.empty();
			}
			// Columns until it repeats, and whether the tiles of its ends are after them, see AddCaps()
			std::int32_t Length = 0;
			bool HasCaps[2] = {};

			// The line where a piece of it begins that goes on with itself, and how long it is, the only one on slopes with the least
			// detail, 0 if there's none
			std::int32_t PlainLine = 0;
			std::int32_t PlainWidth = 0;

			// Column of pixels at a line of the edge
			std::int32_t GetColumn(std::int32_t line) const;
			// Position in the strip on a slope with the least detail
			float GetPlainAlong(float along) const {
				return (PlainWidth > 0 ? float(PlainLine) + along - std::floor(along / float(PlainWidth)) * float(PlainWidth) : along);
			}
			// Rows of the tiles that are all outside of the ground
			std::int32_t GetOuterRows() const {
				return Offset / Size * Size;
			}
		};
		// A decoration with what of it touches the ground, or the ceiling it hangs from
		struct Decoration
		{
			Texture Image;
			std::int32_t Columns;
			bool IsHanging;
			// Rows of pixels at its lower end that are solid, or at its upper one, the ground is painted into it there
			std::int32_t GroundRows;
			// Columns of pixels that reach down to its lowest ones, or up to its highest ones, and the one in the middle of them
			SmallVector<bool, 0> IsStanding;
			std::int32_t FirstStanding, LastStanding, Middle;
			// It stands on most of its width, so it follows the ground
			bool IsFollowing;
			// How much higher or lower the ground can be on its sides than in the middle of it
			std::int32_t MostSlope;
			// Percent of the places it's chosen for it's at
			std::int32_t Chance;
		};
		// What a tile laid by hand is of the ground of a material
		struct GroundPart
		{
			// Sides it has graphics of an edge on, a bit for each
			std::uint8_t Sides = 0;
			// Something of an edge is on it, it's not only of the inside
			bool IsEdge = false;
			// It's where a surface or a ceiling runs into a wall
			bool IsInnerCorner = false;
			// The strip it's in, its row and its column there, -1 if it isn't just one of its tiles
			std::int8_t Side = -1, Row = -1, Column = -1;
		};
		struct Material
		{
			TerrainMaterial Source;
			// The most pixels any strip sticks out of its edge
			std::int32_t MaxOffset = 0;
			Texture Fill;
			// Whether the tiles of the inside look otherwise than in the tile set, as they go over into each other
			SmallVector<bool, 0> IsFillChanged;
			// Tiles of the inside with those of the variations after them, as an image of one below another, and which of them is in
			// each cell, UsualTile if it's the one that repeats there, both are empty if there are no variations
			SmallVector<TileRef, 0> InsideTiles;
			Texture Inside;
			SmallVector<std::uint16_t, 0> InsideMap;
			Texture Strips[TerrainMaterial::SideCount];
			Texture Corners[TerrainMaterial::CornerCount];
			// Columns of the corner tiles beside their walls that are empty, the tiles are moved by that, so it's not seen
			std::int32_t CornerInsets[TerrainMaterial::CornerCount] = {};
			// Columns of the corner tiles of a surface that are outside of the ground, as those of their walls, and the tiles as they
			// are in the tile set then
			std::int32_t CornerShifts[TerrainMaterial::CornerCount] = {};
			Texture OuterCorners[TerrainMaterial::CornerCount];
			// Of TerrainMaterial::InnerCorners, as they are in the tile set, with those above them
			Texture InnerCorners[TerrainMaterial::CornerCount];
			// Those that stand on the ground, and those that hang
			SmallVector<Decoration, 0> Decorations[2];
			// Sides of the tiles of the same ground, by the tiles, and by how they look, found out once it's asked for
			std::unordered_map<std::uint32_t, std::uint8_t> Ground;
			std::unordered_map<std::uint64_t, std::uint8_t> Looks;
			bool HasLooks = false;
			// What is known of the tiles that can be joined with the terrain, those that look otherwise aren't there
			std::unordered_map<std::uint32_t, GroundPart> Parts;
			// Average colors of the inside and of the surface
			float Colors[2][3];
			// Colors its tiles have, two of them are mixed into the nearest one of these
			SmallVector<std::uint8_t, 0> Palette;
			// Those mixed already, by how much of the second one there is, then by both of them, 0 for those that aren't yet
			mutable SmallVector<std::uint8_t, 0> MixedColors[FullWeight];
			// Those in a shade, by how dark it is and then by the color, 0 for those that aren't known yet
			SmallVector<std::uint8_t, 0> ShadedColors;
			// Tangent of the steepest surface
			float MaxSlope;
			std::uint64_t Hash;
		};
		struct Shape
		{
			const TerrainShape* Source;
			std::int32_t Material;
			std::uint64_t Hash;
			bool IsBackground;
			// The ground laid by hand near the others, it's seen only in cells that are drawn again, see AddGround()
			bool IsGround;
		};
		// How dark the shadow on what is behind the terrain is in a cell, of FullWeight
		struct Shade
		{
			std::uint8_t Weights[Size][Size];
		};
		// Everything prepared that stays for the next drawing, see TerrainTiles::GetPrepared()
		struct Prepared
		{
			SmallVector<std::shared_ptr<Material>, 0> Materials;
			// Colors tiles of the tile set have, a shadow is of the nearest ones, found out once they're needed
			SmallVector<std::uint8_t, 0> Colors;
			// Colors in a shadow, by how dark it is, 0 for those that aren't known yet
			std::uint8_t ShadedColors[FullWeight + 1][256] = {};
		};
		// A straight piece of an outline, the outlines go around the inside
		struct Segment
		{
			Vector2f From, To;
			std::int32_t Shape;
			std::int32_t Polygon;
			TerrainEdgeStyle Style;
			// Drawn by columns, it's not steeper than the steepest surface
			bool IsFlat;
			// First segment of its polygon, and the one after the last one
			std::int32_t First, End;
			// It starts at a node of the shape
			bool IsNode = false;
			// The strip is only as deep there as on a slope, also on a short piece between two of them
			bool IsLeaning = false;
			// It's always the same piece of the strip, see Texture::PlainLine
			bool IsPlain = false;
			// Position in the strip where the segment starts, and how much of it there is per line, and from where on it's so much
			// less, so what is on a slope goes on where the straight edge after it has it
			float Along = 0.0f, AlongScale = 1.0f;
			float JumpAt = 0.0f, JumpBy = 0.0f;

			// It goes straight ahead, or as good as that
			bool IsStraight() const;
			// Position in the strip as it's drawn
			float GetAlong(float along) const {
				return along - (along >= JumpAt ? JumpBy : 0.0f);
			}
		};
		// Where the pixels around an edge are in its strip, if it leans or turns nearby, by the lines of a span and the ones next
		// to it. It's where the edge is the nearest, so the strip is as thick everywhere and nothing on it is bent.
		struct EdgeMap
		{
			// Parts of a pixel the positions are in
			static constexpr std::int32_t Precision = 16;

			struct Pixel
			{
				// Position of its middle along the strip, and below the edge of it
				std::int32_t Along;
				std::int16_t Depth;
				// Which way it's deeper, by lines and by depths, of 127
				std::int8_t AcrossLine, AcrossDepth;
			};
			struct Line
			{
				// Depths it has pixels for, 1 is right below the edge, none if the strip is there just as it is in the tile set
				std::int32_t First = 0, Count = 0;
				std::int32_t Start = 0;
				// Pixels of the edge there
				float Stretch = 1.0f;
				// The last depths the strip is at, by how the edge leans there or beside it, and where it runs out
				std::int32_t Deepest = INT16_MAX, Last = INT16_MAX;
			};

			// Position of the first line
			std::int32_t Position = 0;
			Line Lines[Size + 2];
			SmallVector<Pixel, 0> Pixels;

			static std::int32_t ToPixel(std::int32_t position) {
				return (position >= 0 ? position : position - (Precision - 1)) / Precision;
			}
			const Pixel* Find(const Line& line, std::int32_t depth) const {
				std::uint32_t i = std::uint32_t(depth - line.First);
				return (i < std::uint32_t(line.Count) ? &Pixels[std::size_t(line.Start) + i] : nullptr);
			}
		};
		// An edge as it's seen, piece by piece, by lines and by depths, from as far as it matters
		struct EdgeProfile
		{
			struct Piece
			{
				Vector2f From, To;
				// Position in the strip, see Segment
				float AlongFrom, AlongTo, JumpAt, JumpBy;
				// It goes on straight ahead, or as good as that
				bool IsStraight;
				bool IsPlain;
				// How deep the strip goes there
				float Deepest;
				Vector2f Direction;
				float Length;
				// Pixels along the edge to where it starts
				float Distance;

				float GetAlong(float along) const {
					return along - (along >= JumpAt ? JumpBy : 0.0f);
				}
			};
			// Where the edge turns into one that has other graphics, by the pixels along it, how thick the strip is there inside of
			// the edge and outside of it, and in how many pixels it gets there
			struct Turn
			{
				bool IsThere = false;
				float Distance = 0.0f, Length = 0.0f, OutsideLength = 0.0f;
				float Inside = 1.0f, Outside = 1.0f;
			};

			SmallVector<Piece, 0> Pieces;
			Turn Turns[2];
			// Where it ends, by the pixels along it, and whether it ends there with a tile that's turned with it
			float Ends[2];
			bool HasCaps[2] = {};

			// How thick the strip is at a distance along the edge, on one side of it
			float GetScale(float distance, bool isInside) const;
			// Rows of the strip that are left at a distance along the edge where it runs out, `below` are all of those in the ground
			float GetRowsLeft(float distance, float below) const;
			// Pixels along the edge at a line, and the depth of the edge there
			float GetDistance(float line) const;
			float GetDepth(float line) const;
		};
		// The end of a surface whose tile is partly outside of the ground
		struct OuterCorner
		{
			std::int32_t Material;
			// The outer side of the wall below it, and where the surface is
			std::int32_t X, Edge;
			bool IsRight;
			// Shape the surface is of
			std::int32_t Shape;

			bool operator==(const OuterCorner& other) const {
				return (Material == other.Material && X == other.X && Edge == other.Edge && IsRight == other.IsRight && Shape == other.Shape);
			}
		};
		// Where a surface or a ceiling runs into a wall
		struct InnerCorner
		{
			std::int32_t Material;
			// Between the last column of the edge and the first one of the wall, and between the edge and the ground
			std::int32_t X, Y;
			// Which side of the edge the wall is on
			bool IsRight;
			// At a surface, not at a ceiling
			bool IsFrom;
			// Flat and upright, so its tile fits there
			bool IsWhole;
			// Shape the edge is of
			std::int32_t Shape;

			bool operator==(const InnerCorner& other) const {
				return (Material == other.Material && X == other.X && Y == other.Y && IsRight == other.IsRight && IsFrom == other.IsFrom && IsWhole == other.IsWhole && Shape == other.Shape);
			}
			// Columns from the wall, negative beside it, and rows from the edge, negative outside of the ground
			Vector2i FromPixel(std::int32_t x, std::int32_t y) const {
				return Vector2i(IsRight ? x - X : X - 1 - x, IsFrom ? y - Y : Y - 1 - y);
			}
			Vector2i ToPixel(Vector2i position) const {
				return Vector2i(IsRight ? X + position.X : X - 1 - position.X, IsFrom ? Y + position.Y : Y - 1 - position.Y);
			}
		};
		// Where an edge ends, so what is on it can go on past it the same way
		struct EdgePoint
		{
			const Texture* Strip = nullptr;
			// By the line and by the depth, which grow to the inside
			Vector2f Position = Vector2f(0.0f, 0.0f), Across = Vector2f(0.0f, 1.0f);
			float Along = 0.0f;
			bool IsMirrored = false;
			// Rows of the strip that are there below the edge
			std::int32_t Cut = 0;

			bool operator==(const EdgePoint& other) const {
				return (Strip == other.Strip && Position == other.Position && Across == other.Across && Along == other.Along && IsMirrored == other.IsMirrored && Cut == other.Cut);
			}
		};
		// How far what is on a surface or a ceiling goes over the wall it runs into, cut where the difference is seen the least
		struct InnerSeam
		{
			InnerCorner Corner;
			EdgePoint Edge, Wall;
			// First row, see InnerCorner::FromPixel(), and for each one the first column the edge doesn't go over anymore, the wall
			// goes over the edge if it's negative
			std::int32_t First = 0;
			SmallVector<std::int8_t, 0> Joints;
		};
		// Pixels of a column or of a row inside of a shape or of the shapes of a material, From to To - 1, with what is at
		// both ends
		struct Run
		{
			std::int32_t From, To;
			std::int32_t FromSegment, ToSegment;
			// Shape, or material of the shapes joined
			std::int32_t Owner;
			// Strip at the ends, -1 for none, and how deep it goes until the inside begins
			std::int8_t FromSide, ToSide;
			// Nothing solid was there before next to the end
			bool FromOpen, ToOpen;
			std::int16_t FromCut, ToCut;
			// Where its pixels are around there, index of _maps, -1 if it's just as it is in the tile set
			std::int32_t FromMap = -1, ToMap = -1;
			// Pixels on both sides of the end of the strip where its colors go over into those under it
			std::uint8_t FromSeam = 0, ToSeam = 0;
			// Column of the corner tile drawn there instead of the strip, counted from 1, those of the right one after the left one
			std::uint8_t FromCorner = 0, ToCorner = 0;
			// Which corner it is, index of _corners
			std::int32_t FromPatch = -1, ToPatch = -1;
			// It ends in ground that was there
			bool IsFromGround = false, IsToGround = false;
			// What the ends are cut with, indices of _cutGroups, -1 if there's nothing to cut
			std::int32_t FromGroup = -1, ToGroup = -1;
		};
		// A corner tile at the end of an edge, cut out where it differs the least from what is around it
		struct CornerPatch
		{
			std::int32_t Material;
			// The last column of the edge, and where the edge is there
			std::int32_t X, Edge;
			// Columns the tile is moved by, so many less of it there are, see Material::CornerInsets
			std::int32_t Inset;
			bool IsRight;
			// At the end of a surface, not of a ceiling
			bool IsFrom;
			// It's on the cells as the tiles are, so all of the tile is taken
			bool IsWhole;
			// It doesn't fit beside what the strip has there, which ends better by itself
			bool IsUnused;
			bool IsCut;
			// Columns from the end that are taken from the tile, a bit for each, by the depth
			std::uint32_t Rows[Size];
			// How much of the tile is seen in each pixel around where it's cut, of FullWeight
			std::uint8_t Weights[Size][Size];

			bool Contains(std::int32_t fromEnd, std::int32_t depth) const {
				return (depth >= 0 && depth < Size && ((Rows[depth] >> fromEnd) & 1) != 0);
			}
		};
		// A pixel of the terrain
		struct Sample
		{
			std::uint32_t Pixel;
			bool TrueColor;
			bool IsCrack;
			// Nothing of the terrain is seen there, what was behind it is
			bool IsGap;
			// Of Texture::Things
			std::uint8_t Thing = 0;
		};
		// What the pixels are put together from, each over those before it
		enum Layer : std::int32_t
		{
			Inside,
			FirstWall,
			SecondWall,
			Ceiling,
			Surface,
			CeilingCorners,
			SurfaceCorners
		};
		struct Line
		{
			SmallVector<Run, 2> Shapes;
			SmallVector<Run, 2> Joined;
		};
		// Columns or rows of pixels of a column or a row of cells, with one more on both sides
		struct Span
		{
			Line Lines[Size + 2];
			bool IsJoined = false;
			bool HasEdges = false;
		};
		// Edges of a span that run into each other, they're cut only once any of them is needed, most of a span can be far away
		struct CutGroup
		{
			struct Edge
			{
				Run* Start;
				std::int32_t Line;
			};
			Span* Source;
			std::int32_t Axis, Index;
			bool IsFrom;
			bool IsMapped;
			bool IsCut;
			SmallVector<Edge, 1> Edges;
		};
		// What of a surface or a ceiling is past its last column, where it turns into a wall it still has the strip on its side
		struct EdgeTail
		{
			std::int32_t Owner, Side, Shape;
			bool IsFrom;
			// It's what sticks out of the edge, where the wall goes away from it, and not what is in the ground
			bool IsOutside;
			// Where the depths are counted from, and the first column with the one after the last one
			std::int32_t Edge, From, To;
			EdgeMap Map;

			// Row a depth is in
			std::int32_t GetRow(std::int32_t depth) const {
				return (IsFrom ? Edge + depth - 1 : Edge - depth);
			}
		};
		// How an edge ends
		enum class EdgeEnd
		{
			// It's farther away, or it goes on under another shape or in ground that was there
			None,
			// It turns into one that has other graphics
			Turn,
			// There's nothing beside it, as on the side of an island
			Corner,
			// There's something solid beside it, as a wall that goes on up or down from there
			Inner,
			// The terrain goes on beside it a little deeper, as where a wall that leans out begins
			Leaning
		};
		// An edge of a span from one line to the next one, with what is on both sides of the span as far as it matters
		struct EdgeLink
		{
			// Of the lines of the span, and of the ones next to it
			Run* Runs[Size + 2] = {};
			// Lines of the span it goes through, and the same with the ones next to it
			std::int32_t First = 0, Last = 0, Start = 0, End = 0;
			// The runs farther away on both sides, the nearest ones first, and how it ends after them
			SmallVector<const Run*, 0> Before, After;
			EdgeEnd EndBefore = EdgeEnd::None, EndAfter = EdgeEnd::None;
		};

		// A decoration on the ground, with where its columns of pixels start and what they all are between
		struct PlacedDecoration
		{
			const Decoration* Source;
			std::int32_t X;
			SmallVector<std::int32_t, 0> Tops;
			std::int32_t Top, Bottom;
		};

		TerrainTiles& _tiles;
		PreviousGetter _getPrevious;
		const std::uint32_t* _palette;
		const DocumentLayer* _layer;
		bool _repeatX;
		bool _repeatY;
		std::shared_ptr<Prepared> _prepared;
		SmallVector<std::shared_ptr<Material>, 0> _materials;
		// Those behind the player first, a later one is in front
		SmallVector<Shape, 0> _shapes;
		// Those of the ground laid by hand, without any nodes, one for each material
		SmallVector<std::unique_ptr<TerrainShape>, 0> _groundShapes;
		SmallVector<Segment, 0> _segments;
		// Those of the shapes themselves, the ones of the ground laid by hand are after them
		std::int32_t _ownSegmentCount;
		std::int32_t _polygonCount;
		// The most pixels any strip sticks out of its edge, and the farthest a shadow falls
		std::int32_t _maxOffset;
		std::int32_t _maxShadow;
		bool _hasBackground;
		Recti _area;
		// Pixels from an edge within which anything of it can be seen, and lines along it that what is on it depends on
		std::int32_t _reach;
		std::int32_t _window;
		// Cells an edge is near enough to be seen within
		std::int32_t _reachCells;
		// Of the cells of the area, what they depend on, and whether an edge is near enough to be seen in them
		SmallVector<std::uint64_t, 0> _signatures;
		SmallVector<bool, 0> _isNearEdge;
		// Segments by the column [0] and by the row [1] of cells they go through
		std::unordered_map<std::int32_t, SmallVector<std::int32_t, 0>> _segmentsOf[2];
		// Those of the area and a little around it, by the index from the first one, and the others
		SmallVector<std::unique_ptr<Span>, 0> _spans[2];
		std::unordered_map<std::int32_t, std::unique_ptr<Span>> _farSpans[2];
		std::int32_t _firstSpans[2];
		SmallVector<CutGroup, 0> _cutGroups;
		SmallVector<std::unique_ptr<EdgeMap>, 0> _maps;
		// By the column of cells the edge ends in
		std::unordered_map<std::int32_t, SmallVector<std::unique_ptr<EdgeTail>, 0>> _tails;
		std::unordered_map<std::int32_t, bool> _hasTails;
		SmallVector<std::unique_ptr<CornerPatch>, 0> _corners;
		// By the column of cells the edge ends in
		std::unordered_map<std::int32_t, SmallVector<InnerCorner, 0>> _innerCorners;
		std::unordered_map<std::int32_t, SmallVector<OuterCorner, 0>> _outerCorners;
		// By the position of the corner
		std::unordered_map<std::uint64_t, SmallVector<std::unique_ptr<InnerSeam>, 1>> _innerSeams;
		// Pixels of a cell before loose pieces are removed from it, those that are seen, those of them that are of the terrain,
		// and those that are of its rocks, not of what grows on them
		struct DrawnCell
		{
			std::uint32_t Seen[Size];
			std::uint32_t Own[Size];
			std::uint32_t Rock[Size];
			// Whether anything of the terrain is in it, and how it looks, until it's asked for
			bool IsTouched = false;
			std::unique_ptr<TerrainImage> Image;
		};
		// Only of cells looked into from those next to them
		std::unordered_map<std::uint64_t, std::unique_ptr<DrawnCell>> _drawnCells;
		// By the cells, `nullptr` for those without any
		std::unordered_map<std::uint64_t, std::unique_ptr<Shade>> _shades;
		// What IsSameCell() returned for the raster this one is compared with
		std::unordered_map<std::uint64_t, bool> _sameCells;
		// Decorations by the columns of cells they are in
		std::unordered_map<std::int32_t, SmallVector<PlacedDecoration, 0>> _decorations;
		// Tile of a cell that was there before
		struct PreviousTile
		{
			TileRef Tile;
			const TerrainImage* Image;
			// The same after terrain touched it, the image itself if nothing changes
			const TerrainImage* Adjusted;
			std::unique_ptr<TerrainImage> Drawn;
			bool IsAdjusted;
			// Material whose ground it is, if it's a part of the shape of that, -1 otherwise
			std::int32_t Ground;
			// That shape is drawn in it instead of the tile
			bool IsGroundDrawn;
			// Whether it's only of the inside of the material it was asked for the last time
			bool IsInside;
			const Material* InsideOf;
			// Whether the inside is without its variations there, -1 if it isn't known yet
			std::int8_t IsPlain;
		};
		std::unordered_map<std::uint64_t, PreviousTile> _previous;
		// Pixels between ground laid by hand and the shapes that are closed, by rows
		struct ClosedGaps
		{
			std::uint32_t Rows[Size];
		};
		std::unordered_map<std::uint64_t, ClosedGaps> _closedGaps;
		// The same by the cells of the area, `nullptr` for those that weren't asked for yet
		SmallVector<PreviousTile*, 0> _previousOfArea;
		// The last one of GetInside()
		Vector2i _insideCell;
		const Material* _insideMaterial;
		const TerrainImage* _insideImage;
		std::int32_t _insideIndex;
		// The least detail of all shapes
		TerrainDetail _leastDetail;
		// Tiles of the materials by the hashes of their images, see FindTile()
		std::unordered_map<std::uint64_t, TileRef> _materialTiles;
		bool _hasMaterialTiles;

		Material& GetMaterial(std::int32_t index) const {
			return *_materials[std::size_t(index)];
		}
		void AddMaterials(const TerrainData& terrain);
		// Puts the variations of the inside at random places
		static void MakeInside(TerrainTiles& tiles, Material& material);
		// Puts the tiles of the ends of a strip that's turned with the edge after it, so they can be turned as well
		static void AddCaps(Texture& strip, const Texture& left, const Texture& right);
		// Puts groups of tiles of a strip in random order
		static void MakeOrder(Texture& texture, std::int32_t group);
		static void MakeTexture(TerrainTiles& tiles, const TerrainMaterial& material, std::int32_t side, Texture& texture);
		static void MakeTexture(TerrainTiles& tiles, const SmallVectorImpl<TileRef>& source, std::int32_t length, std::int32_t rows, std::int32_t side, Texture& texture);
		// The strip of a side, or the corner tile there, see Run::FromCorner
		static const Texture& GetTexture(const Material& material, std::int32_t side, std::int32_t corner);
		// Moves the pixels of a corner tile, so its wall begins right at its side, returns by how many columns, `shift` are those
		// that are outside, 0 to leave out only empty ones
		static std::int32_t AlignCorner(Texture& texture, const Texture& strip, bool isRight, std::int32_t shift);
		static bool MakeDecoration(TerrainTiles& tiles, const TerrainDecoration& source, Decoration& decoration);
		static void MeasureHeights(Texture& texture);
		// Finds out how deep a strip looks otherwise than the inside
		void MeasureStrip(const Material& material, Texture& strip) const;
		// Finds things on a strip that shouldn't be cut in half, by their colors
		void FindThings(const Material& material, Texture& strip) const;
		void FindCracks(Texture& texture) const;
		// Lets the tiles of a texture go over into each other where they don't fit, `wrapsRows` if the first row follows the last one
		void SmoothJoints(const Material& material, Texture& texture, bool wrapsRows) const;
		void AddOutlines();
		// A point of an outline, with the straight piece that starts there
		struct OutlinePoint
		{
			Vector2f Pos;
			TerrainEdgeStyle Style;
			// Slope of the edge without bumps, of the piece itself if negative
			float Slope;
			bool IsNode = false;
		};
		static void AddBumps(const TerrainShape& shape, SmallVectorImpl<OutlinePoint>& points, ArrayView<const std::int32_t> edges);
		// Lets an outline go from one border of cells to the next one straight, through every few pixels of them, see
		// TerrainDetail, only what would be too far from that stays between them, and what is right at ground that was there
		void SimplifyOutline(SmallVectorImpl<OutlinePoint>& points, const TerrainShape& shape, const Material& material);
		// Whether a position is at the top or the bottom of something solid that was there, or at a side of it
		void FindGroundAt(Vector2f position, bool& isAtLevel, bool& isAtSide);
		void AddPolygon(std::int32_t shape, ArrayView<const OutlinePoint> points, Vector2f offset);
		// Finds out what the tiles of the same ground are, only those that look as the material draws them
		void FindParts(Material& material);
		// The same for a tile of a level, also a flipped one
		bool FindPart(const Material& material, TileRef tile, GroundPart& part) const;
		// Average color of what is seen of an image, returns how many pixels that are
		std::int32_t GetAverageColor(const TerrainImage& image, float (&color)[3]) const;
		// Adds the outline of the ground laid by hand near the shapes, for cells that have to be drawn again with them
		void AddGround();
		// Describes a tile of such ground for its outline, `false` if nothing of it is solid
		bool MakeGroundTile(const Material& material, const GroundPart& part, Vector2i cell, GroundTile& tile);
		// Lets such ground go on a little under the shapes, also where there's a narrow gap between them
		void JoinWithShapes(std::int32_t material, SmallVectorImpl<GroundTile>& tiles);
		// Leaves only what is behind the ground of a tile that is drawn again, as the wall of a cave painted into it
		void KeepBehindGround(Vector2i cell, PreviousTile& previous);
		bool IsGroundDrawn(Vector2i cell) {
			return GetPreviousTile(cell).IsGroundDrawn;
		}
		// Whether something of an edge can be seen in a cell, the one of the ground laid by hand only if it's drawn there
		bool IsShownIn(std::int32_t shape, bool isGroundDrawn) const {
			return (isGroundDrawn || !_shapes[std::size_t(shape)].IsGround);
		}
		// Finds the cells the shapes can reach, and begins with their columns and rows
		bool PrepareSpans();
		void MarkCells();
		PreviousTile& GetPreviousTile(Vector2i cell);
		// As it was, or as it is once terrain goes on from it
		const TerrainImage* GetPreviousImage(Vector2i cell) {
			return GetPreviousTile(cell).Image;
		}
		const TerrainImage* GetAdjustedImage(Vector2i cell);
		bool IsAdjusted(Vector2i cell) {
			const TerrainImage* image = GetAdjustedImage(cell);
			return (image != GetPreviousImage(cell));
		}
		// Draws a tile without the edges on the sides terrain goes on from, each with a bit for each row or column
		// Lets the lines taken from another tile begin where the joint is seen the least, `isColumn` if they're columns
		void AdjustJoints(const TerrainImage& image, const TerrainImage& other, std::uint32_t lines, bool isColumn, std::uint8_t (&isReplaced)[TerrainImage::PixelCount]) const;
		bool AdjustTile(Vector2i cell, std::int32_t material, std::uint8_t sides, const std::uint32_t (&touched)[TerrainMaterial::SideCount], PreviousTile& previous);
		// Fills holes in the outline of a tile near a corner between it and the terrain beside it
		void FillHoles(Vector2i cell, std::int32_t material, std::uint8_t sides, const std::uint64_t (&beside)[2], PreviousTile& previous);
		// Sides a tile is an edge of the same ground on, -1 if it's something else
		std::int32_t GetGroundSides(std::int32_t material, const TileRef& tile);
		// The cell and the pixel in it at a position in the layer, `false` if it's outside of it
		bool FindPixel(std::int32_t x, std::int32_t y, Vector2i& cell, std::int32_t& pixel) const;
		// Something solid was there before, or something that looks as the ground, or it's outside of the layer
		bool IsBlocked(std::int32_t material, std::int32_t x, std::int32_t y);
		// Something solid that stands on the ground was there before, not a part of it
		bool IsStandingOn(std::int32_t material, std::int32_t x, std::int32_t y);
		// Only the shapes, without what they touch
		Span& GetShapes(std::int32_t axis, std::int32_t index);
		Span& GetSpan(std::int32_t axis, std::int32_t index);
		void ClipGround(Span& span, std::int32_t index);
		// Lets ground laid by hand go up to the shapes, its outline is a little simpler than it is
		void TouchShapes(Span& span) const;

		void JoinShapes(Line& line, std::int32_t axis, std::int32_t position);
		std::int32_t GetSide(const Segment& segment, std::int32_t axis, bool isFrom) const;
		// Finds the edges of a span, so its runs can be cut
		void FindEdges(Span& span, std::int32_t axis, std::int32_t index);
		// Has to be called before anything of a run is used that depends on where its end is cut
		void EnsureCuts(std::int32_t group) {
			if (group >= 0 && !_cutGroups[std::size_t(group)].IsCut) {
				ComputeCuts(group);
			}
		}
		void ComputeCuts(std::int32_t group);
		// The same for where the pixels around the ends of a run are, see EdgeMap
		void EnsureMaps(std::int32_t group) {
			if (group >= 0 && !_cutGroups[std::size_t(group)].IsMapped) {
				ComputeMaps(group);
			}
		}
		void ComputeMaps(std::int32_t group);
		// Follows an edge from the run it starts at on a line
		void LinkEdge(const CutGroup& group, Run& start, std::int32_t first, EdgeLink& link);
		void MapEdge(const CutGroup& group, EdgeLink& link);
		void CutEdge(const CutGroup& group, EdgeLink& link);
		void MakeProfile(const CutGroup& group, const EdgeLink& link, EdgeProfile& profile) const;
		// Pixels of a line around an edge, `base` is where it's solid from, and `most` how deep it goes, `tail` for a line past
		// the last one of the edge
		static void MapLine(const EdgeProfile& profile, const Texture& strip, float line, float base, std::int32_t most, const EdgeTail* tail, EdgeMap& map, EdgeMap::Line& target);
		// How deep a strip goes where the edge leans
		static float GetLeaningDepth(const Texture& strip, float lean);
		void AddTail(const CutGroup& group, const EdgeLink& link, const EdgeProfile& profile, bool isAfter);
		// Those that can be seen in a cell
		void FindTails(Vector2i cell, SmallVectorImpl<const EdgeTail*>& tails);
		// Index of the pixel of a tail in its strip, not in it if there's nothing
		std::size_t FindTailPixel(const EdgeTail& tail, std::int32_t x, std::int32_t y) const;
		const SmallVectorImpl<std::unique_ptr<EdgeTail>>& GetTails(std::int32_t index);
		// The line of a map at a position, `nullptr` if the strip is there just as it is in the tile set
		const EdgeMap::Line* GetMapLine(std::int32_t map, std::int32_t position) const {
			if (map < 0) {
				return nullptr;
			}
			const EdgeMap& found = *_maps[std::size_t(map)];
			const EdgeMap::Line& line = found.Lines[position - found.Position];
			return (line.Count > 0 ? &line : nullptr);
		}
		// Pixels an edge can be seen above it at a line
		std::int32_t GetOverhang(const Run& run, std::int32_t axis, std::int32_t position, bool isFrom);
		// Strip the outline goes on with after the end of an edge that turns, `nullptr` if it has none there
		const Texture* GetTurnedInto(const Run& run, std::int32_t axis, bool isFrom, bool isAhead) const;
		// The same edge on the next line, `nullptr` if it doesn't go on there
		static Run* FindNext(Line& line, const Run& run, bool isFrom);
		// Whether the outline goes on smoothly from an edge into one that has other graphics right after a line, or before it
		bool TurnsSmoothly(const Run& run, std::int32_t axis, std::int32_t position, bool isFrom, bool isAhead) const;
		// How much an edge leans around a line, without its little steps, in pixels per line
		float GetLean(std::int32_t segment, std::int32_t axis, std::int32_t position, float most) const;
		// Position in the strip at a line of an edge
		std::int32_t GetAlong(std::int32_t segment, std::int32_t axis, std::int32_t position) const;
		// Lets the strips go on along all of a polygon, on the cells where it's straight, and as long as the edge where it leans
		void MeasureAlong(std::int32_t first);
		const SmallVectorImpl<OuterCorner>& GetOuterCorners(std::int32_t index);
		void FindOuterCorners(Vector2i cell, SmallVectorImpl<OuterCorner>& corners);
		// Pixel of the part of such a tile that is outside, `false` if it doesn't reach there
		bool GetOuterPixel(const OuterCorner& corner, std::int32_t x, std::int32_t y, std::uint32_t& pixel) const;
		const SmallVectorImpl<InnerCorner>& GetInnerCorners(std::int32_t index);
		// Those that can be seen in a cell
		void FindInnerCorners(Vector2i cell, SmallVectorImpl<InnerCorner>& corners);
		// A color in a shade, one of those the material has
		std::uint32_t GetShadedColor(Material& material, std::uint32_t pixel, bool isTrueColor, std::int32_t weight);
		// Puts such a corner over a pixel of the ground, its tile, or what goes over from one edge to the other one
		void AddInnerCorner(Sample& sample, const InnerCorner& corner, std::int32_t x, std::int32_t y);
		// What such a corner changes of a pixel beside the ground
		enum class CornerOverhang
		{
			None,
			// The pixel is of the tile there
			Tile,
			// The edge ends before it
			NoEdge
		};
		CornerOverhang GetInnerOverhang(const InnerCorner& corner, std::int32_t x, std::int32_t y, std::uint32_t& pixel);
		const Texture* GetInnerTile(const InnerCorner& corner) const;
		// Left top pixel of the tile
		Vector2i GetInnerTilePosition(const InnerCorner& corner) const;
		const InnerSeam& GetInnerSeam(const InnerCorner& corner);
		EdgePoint GetEdgePoint(const Run& run, std::int32_t axis, std::int32_t position, bool isFrom);
		// Index of the pixel of a strip past the end of an edge, and its row from the edge
		std::size_t FindPastPixel(const EdgePoint& point, std::int32_t line, std::int32_t depth, std::int32_t& row) const;
		// What an edge has at a position from the corner past its end, a gap if there's nothing
		Sample GetPastEdge(const InnerSeam& seam, Vector2i position) const;
		// Whether an edge ends in a corner that has a tile, `end` is its last line and `isAhead` the way it's followed
		bool EndsInTile(std::int32_t axis, const Run& run, bool isFrom, std::int32_t end, bool isAhead);
		// Whether a wall is beside a part of a corner tile that is empty, as where the end of a surface is round
		bool IsBesideEmptyCorner(const Run& row, bool isFrom, std::int32_t y);
		// How dark the outline is in a pixel, along edges without a strip
		std::int32_t GetOutlineWeight(const Material& material, const Run* row, std::int32_t x, const Run* column, std::int32_t y) const;
		// Goes along the outline from a segment to a line on one side of it, up to where it ends or turns more than that
		Vector2f GetOutlinePoint(std::int32_t segment, std::int32_t axis, float target, bool isAhead, float minCosine) const;
		// Goes along an edge from a line until it ends, or for so many lines, and returns how it ends
		EdgeEnd FollowEdge(std::int32_t axis, std::int32_t position, const Run& run, bool isFrom, bool isAhead, std::int32_t max, SmallVectorImpl<const Run*>& runs);
		// Colors of two pixels put together, `weight` is how much of the second one, of FullWeight
		// With `isIndexed` two palette indices always give an index, for a tile that has only those
		Sample MixColors(const Material& material, const Sample& a, const Sample& b, std::int32_t weight, bool isIndexed = false) const;
		// Weights around a joint, by how many of the pixels near each one are taken
		// `isCutOff` tells the rows where nothing is taken on the left of the pixels
		static void GetWeights(const std::uint8_t (&isTaken)[TerrainImage::PixelCount], std::int32_t reach, std::uint8_t (&weights)[Size][Size], const bool* isCutOff = nullptr);
		// How much a joint is seen at a pixel between what is under it and what is over it
		std::uint32_t GetJointCost(const Sample& under, const Sample& over, bool isBlended) const;
		// Index of the pixel of a strip at an edge, 1 is right below it, not in the strip if there's nothing
		std::size_t FindStripPixel(const Texture& strip, const Run& run, std::int32_t axis, bool isFrom, std::int32_t depth, std::int32_t position) const;
		// The most usual one of the pixels of a strip around a place in it
		std::size_t GetTurnedPixel(const Texture& strip, const EdgeMap::Pixel& pixel, bool isMirrored) const;
		// Rows of a strip that are above the pixel at an edge
		std::int32_t GetStripDepth(const Run& run, bool isFrom, std::int32_t depth, std::int32_t position) const;
		// Draws a cell without looking at those next to it
		bool DrawCell(Vector2i cell, TerrainImage& image, DrawnCell& drawn);
		// Removes little pieces of the terrain that aren't connected with the rest of it, as in a sharp corner
		void RemoveLoosePieces(Vector2i cell, TerrainImage& image, const DrawnCell& drawn);
		// Whether something can be seen through the terrain in a cell, as at its edges, nothing is loose anywhere else
		bool IsNearOutline(Vector2i cell);
		bool IsSameCell(TerrainRaster& other, Vector2i cell);
		void AddStrip(Sample& sample, const Material& material, const Run& run, std::int32_t axis, bool isFrom, std::int32_t depth, std::int32_t along);
		// How much of the inside alone is seen where a line ends in ground that was there, of FullWeight
		std::int32_t GetGroundWeight(const Material& material, const Run* run, std::int32_t position, const Run* across, std::int32_t acrossPosition) const;
		void AddCorner(Sample& sample, std::int32_t patch, std::int32_t corner, std::int32_t depth);
		// Whether something that's on another edge is beside a side of a row of pixels, as on a surface a wall stands on, so nothing
		// can be seen through the wall there
		bool IsBesideOverhang(const Run& row, bool isFrom, std::int32_t y);
		// A pixel of a material with all layers up to one, at the row and the column that go through it, whose edges have to be found
		Sample Compose(const Material& material, std::int32_t x, std::int32_t y, const Run* row, const Run* column, std::int32_t layer);
		// The same anywhere
		Sample ComposeAt(std::int32_t material, std::int32_t x, std::int32_t y, const Run* column, std::int32_t layer);
		// At the last run of an edge, `x` is its column
		std::int32_t FindCorner(const Run& run, std::int32_t x, bool isRight, bool isFrom);
		void CutCorner(CornerPatch& patch);
		std::int32_t GetBrightness(std::uint32_t pixel, bool isTrueColor) const;
		// Whether the inside is without its variations in a cell, with little detail each of them would need tiles of its own there
		bool IsPlainInside(Vector2i cell);
		// Finds a piece of a strip that goes on with itself
		void FindPlainPiece(Texture& strip) const;
		// Index of the tile of the inside in a cell, of Source.Fill, or of InsideTiles if there are any
		std::int32_t GetInsideIndex(const Material& material, Vector2i cell);
		// Pixel of the inside alone, as it is in a tile laid by hand that has nothing else on it
		Sample GetInside(const Material& material, std::int32_t x, std::int32_t y);
		const TerrainImage* GetInsideImage(const Material& material, Vector2i cell);
		// Whether a tile that was there before looks as a wall behind the player
		static bool IsBackdrop(const TerrainImage* image);
		// The shadow that falls on what is behind the terrain in a cell, `nullptr` if there's none
		const Shade* GetShade(Vector2i cell);
		std::uint32_t GetShadedColor(std::uint32_t pixel, bool isTrueColor, std::int32_t weight);
		std::uint32_t GetDifference(std::uint32_t a, bool aTrueColor, std::uint32_t b, bool bTrueColor) const;
		// Decoration of a shape that wants to start in a column of cells, `nullptr` for none, and how much it matters
		const Decoration* ChooseDecoration(const Shape& shape, bool isHanging, std::int32_t column, std::uint32_t& priority) const;
		// Lets a decoration down to the surface at a run, or up to the ceiling, `false` if it can't be there
		bool FindGround(const Decoration& decoration, std::int32_t column, const Run& surface, SmallVectorImpl<std::int32_t>& ground);
		const SmallVectorImpl<PlacedDecoration>& GetDecorations(std::int32_t column);
		const Run* FindRun(const SmallVectorImpl<Run>& runs, std::int32_t owner, std::int32_t position) const;
		// The one of a row at a pixel a column is solid at
		const Run* FindRowRun(const SmallVectorImpl<Run>& runs, std::int32_t owner, std::int32_t position) const;
		std::int32_t FindShape(const Line& line, std::int32_t position) const;
		std::size_t GetAreaIndex(Vector2i cell) const;
		// Nothing of the shapes is in a cell, as over a surface
		bool IsUntouched(Vector2i cell);
		// Only the inside of a material is in a cell, deeper than any strip goes
		bool IsDeepInside(Vector2i cell);
		// Whether the pixels an edge has in a cell are at the same places of the strip, `from` is the first one there
		bool IsSameMap(const TerrainRaster& other, const Run& a, const Run& b, std::int32_t axis, std::int32_t position, std::int32_t from, bool isFrom) const;
	};
}

#endif
