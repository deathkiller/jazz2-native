#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "Commands.h"

#include <Containers/SmallVector.h>
#include <Containers/String.h>

#include <memory>

namespace Jazz2::Editor
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Containers::ArrayView;
	using Death::Containers::SmallVector;
	using Death::Containers::SmallVectorImpl;
	using Death::Containers::String;
#endif

	/** @brief Where the ground of a terrain shape is */
	enum class TerrainKind : std::uint8_t
	{
		Ground,			/**< Below an open line, down to the ground that's there */
		Ceiling,		/**< Above an open line, its surface faces down */
		Band,			/**< A strip below an open line as thick as the depth, floating */
		Closed			/**< Inside of the outline, which goes around back to its first node */
	};

	/** @brief How the two edges at a node of a terrain shape join */
	enum class TerrainNodeKind : std::uint8_t
	{
		Corner,			/**< Each handle is moved on its own, or there are none */
		Smooth,			/**< The handles stay opposite to each other, each of its own length */
		Symmetric		/**< The handles stay opposite to each other and equally long */
	};

	/**
		@brief How exactly a shape is drawn, so how many tiles are made for it

		With less of it, the outline goes from one border of cells to the next one straight, and only through every few pixels
		of them, so the same tiles are needed again. Tiles that are nearly the same are used instead of each other as well. What
		is right at tiles that were there before stays at them with any of it.
	*/
	enum class TerrainDetail : std::uint8_t
	{
		Full,			/**< The outline is followed to a pixel, each tile is its own */
		High,			/**< Every 2 pixels */
		Medium,			/**< Every 4 pixels */
		Low,			/**< Every 8 pixels, nothing but the usual tiles of the inside is beside the edges */
		Lowest			/**< Every 16 pixels, straight edges are where the tiles of the tile set fit, slopes have a single piece of each strip */
	};

	/** @brief Which graphics an edge of a terrain shape gets */
	enum class TerrainEdgeStyle : std::uint8_t
	{
		Auto,			/**< By the direction the edge faces and by how steep it is */
		Surface,		/**< As the top of the ground */
		Wall,			/**< As a wall */
		Ceiling,		/**< As a ceiling */
		None			/**< No graphics of an edge, the inside goes up to it */
	};

	/** @brief A node of the outline of a terrain shape, with the edge that goes from it to the next one */
	struct TerrainNode
	{
		/** @brief Position in pixels of the layer */
		Vector2f Pos;
		/** @brief Handle of the edge that ends here, relative to the position, zero for none */
		Vector2f In;
		/** @brief Handle of the edge that starts here, relative to the position, zero for none */
		Vector2f Out;
		/** @brief How the edges join */
		TerrainNodeKind Kind = TerrainNodeKind::Corner;
		/** @brief Graphics of the edge that starts here */
		TerrainEdgeStyle Style = TerrainEdgeStyle::Auto;

		constexpr TerrainNode() : Pos(0.0f, 0.0f), In(0.0f, 0.0f), Out(0.0f, 0.0f) {}
		constexpr explicit TerrainNode(Vector2f pos) : Pos(pos), In(0.0f, 0.0f), Out(0.0f, 0.0f) {}

		/** @brief Returns `true` if both nodes are the same */
		bool operator==(const TerrainNode& other) const {
			return (Pos == other.Pos && In == other.In && Out == other.Out && Kind == other.Kind && Style == other.Style);
		}
		/** @brief Returns `true` if the nodes differ */
		bool operator!=(const TerrainNode& other) const {
			return !operator==(other);
		}
	};

	/**
		@brief Terrain drawn as an outline of straight lines and Bézier curves

		The outline is kept in pixels of its layer, from its tile (0, 0), so it stays with the layer however the layer
		moves in the view.
	*/
	struct TerrainShape
	{
		/** @brief Most tiles filled below an open line */
		static constexpr std::int32_t MaxDepth = 32;
		/** @brief Highest bumps in pixels */
		static constexpr std::int32_t MaxBumps = 12;
		/** @brief How far the graphics of the edges blend with the inside at most, and unless it's changed, in pixels */
		static constexpr std::int32_t MaxBlend = 32;
		/** @copydoc MaxBlend */
		static constexpr std::int32_t DefaultBlend = 16;

		/** @brief Layer of the terrain */
		std::int32_t Layer = 0;
		/** @brief Where the ground is */
		TerrainKind Kind = TerrainKind::Closed;
		/** @brief Only tiles of the tile set are laid, those whose masks follow the outline the closest, no tiles are made */
		bool ExistingTiles = false;
		/** @brief Most tiles filled from an open line, the thickness of a band */
		std::int32_t Depth = 6;
		/** @brief Index of the material in @ref TerrainData::Materials, -1 for none, as with only tiles of the tile set */
		std::int32_t Material = -1;
		/** @brief What the bumps and the decorations are random by */
		std::uint32_t Seed = 0;
		/** @brief Height of the bumps along the top of the ground and along the ceilings in pixels, 0 for none */
		std::int32_t Bumps = 0;
		/** @brief How many decorations there are along the top of the ground and along the ceilings, 0 for none to 100 */
		std::int32_t Decorations = 0;
		/** @brief How far the graphics of the edges blend with the inside and run out where the edge turns, in pixels, 0 to end sharply */
		std::int32_t Blend = DefaultBlend;
		/** @brief How exactly it's drawn, so how many tiles it needs */
		TerrainDetail Detail = TerrainDetail::Full;
		/** @brief Nodes of the outline, from left to right for an open line as it's drawn */
		SmallVector<TerrainNode, 0> Nodes;

		/** @brief Returns `true` if the outline goes around back to its first node */
		bool IsClosed() const {
			return (Kind == TerrainKind::Closed);
		}
		/** @brief Returns the number of edges, one less than the nodes for an open line */
		std::int32_t GetEdgeCount() const {
			std::int32_t count = std::int32_t(Nodes.size());
			return (count < 2 ? 0 : (IsClosed() ? count : count - 1));
		}
		/** @brief Returns the least number of nodes it can have */
		std::int32_t GetMinNodeCount() const {
			return (IsClosed() ? 3 : 2);
		}
		/** @brief Returns `true` if it's drawn the same, the nodes included */
		bool operator==(const TerrainShape& other) const;
		/** @brief Returns `true` if it's drawn otherwise */
		bool operator!=(const TerrainShape& other) const {
			return !operator==(other);
		}
	};

	/**
		@brief Graphics along an edge of terrain

		A run of tiles that repeats along the edge, and tiles further inside. @ref Tiles has @ref Length tiles next to each
		other along the edge, then those one tile deeper, and so on for @ref Rows rows.
	*/
	struct TerrainStrip
	{
		/** @brief Most tiles along the edge until they repeat */
		static constexpr std::int32_t MaxLength = 16;
		/** @brief Most tiles into the inside */
		static constexpr std::int32_t MaxRows = 3;

		/** @brief The tiles */
		SmallVector<TileRef, 0> Tiles;
		/** @brief Tiles along the edge until they repeat */
		std::int32_t Length = 0;
		/** @brief Tiles into the inside */
		std::int32_t Rows = 0;
		/**
		 * @brief Pixels of the first tiles that stick out of the edge, as grass above the collision or roots below it
		 *
		 * It can be more than a tile, the first rows of tiles are all outside then, as the ground behind the player is.
		 */
		std::int32_t Offset = 0;
		/** @brief Tiles next to each other that stay together while the others are in random order, 0 if all are in order */
		std::int32_t Group = 0;
		/** @brief Pixels below the edge that are always there, on slopes too, as the shadow under a slab, 0 to find it out by the colors */
		std::int32_t Depth = 0;
		/** @brief It's only along edges that don't lean, as bricks, the inside is just cut off on the others */
		bool IsStraight = false;
		/** @brief It ends with the tiles of the corners, turned with the edge, and doesn't run out where it turns into a wall, as with a pipe */
		bool IsTurned = false;
		/** @brief Pixels outside of the edge aren't drawn, as the wall behind that's painted into the tiles */
		bool IsClipped = false;
		/** @brief Whole groups of its tiles are between the corners of the edge, so each part of it begins and ends as they do, as with hills of grass */
		bool IsFitted = false;

		/** @brief Returns `true` if there's nothing along the edge */
		bool IsEmpty() const {
			return (Length <= 0 || Rows <= 0 || Tiles.size() < std::size_t(Length) * std::size_t(Rows));
		}
		/** @brief Returns `true` if both are the same */
		bool operator==(const TerrainStrip& other) const;
	};

	/** @brief A thing that stands on the top of terrain or hangs from its ceilings at random places */
	struct TerrainDecoration
	{
		/** @brief Most tiles on a side */
		static constexpr std::int32_t MaxSize = 4;

		/** @brief The tiles, row by row, the lowest row stands on the ground, or the highest one hangs from a ceiling */
		SmallVector<TileRef, 0> Tiles;
		/** @brief Tiles on a side */
		std::int32_t Width = 0;
		/** @copydoc Width */
		std::int32_t Height = 0;
		/** @brief It hangs from ceilings, and doesn't stand on the ground */
		bool IsHanging = false;
		/** @brief How many of the places it's chosen for it's really at, in percent, so there can be less of it than of the others */
		std::int32_t Chance = 100;

		/** @brief Returns `true` if both are the same */
		bool operator==(const TerrainDecoration& other) const;
	};

	/** @brief Tiles that are in the inside of terrain here and there instead of the usual ones, as a crack in a wall */
	struct TerrainVariation
	{
		/** @brief Most tiles on a side */
		static constexpr std::int32_t MaxSize = 4;

		/** @brief The tiles, row by row */
		SmallVector<TileRef, 0> Tiles;
		/** @brief Tiles on a side */
		std::int32_t Width = 0;
		/** @copydoc Width */
		std::int32_t Height = 0;
		/** @brief How much of the inside it takes in percent, as far as there's room for it beside the others */
		std::int32_t Chance = 0;

		/** @brief Returns `true` if both are the same */
		bool operator==(const TerrainVariation& other) const;
	};

	/** @brief A tile that is animated in levels, a whole tile of terrain becomes the animated one */
	struct TerrainAnimation
	{
		/** @brief Most frames */
		static constexpr std::int32_t MaxFrames = 64;

		/** @brief The frames, the first one is what the material has */
		SmallVector<TileRef, 0> Frames;
		/** @brief Frames in a second */
		std::int32_t Speed = 10;

		/** @brief Returns `true` if both are the same */
		bool operator==(const TerrainAnimation& other) const;
	};

	/** @brief A tile of the same ground as a material, as it's laid in levels */
	struct TerrainGroundTile
	{
		/** @brief The tile */
		TileRef Tile;
		/** @brief Sides it's an edge of the ground on, a bit for each @ref TerrainMaterial::Side, 0 for a tile of the inside */
		std::uint8_t Sides = 0;
	};

	/** @brief Graphics terrain is drawn with, taken from tiles of the tile sets of the level */
	struct TerrainMaterial
	{
		/** @brief Side of the ground a strip is along, index of @ref Strips */
		enum Side : std::int32_t
		{
			Top,			/**< The surface, which can be walked on */
			Bottom,			/**< The ceiling */
			Left,			/**< The wall that faces left */
			Right,			/**< The wall that faces right */

			SideCount
		};

		/** @brief Corner of the ground, index of @ref Corners */
		enum Corner : std::int32_t
		{
			TopLeft,		/**< Left end of a surface */
			TopRight,		/**< Right end of a surface */
			BottomLeft,		/**< Left end of a ceiling */
			BottomRight,	/**< Right end of a ceiling */

			CornerCount
		};

		/** @brief Most tiles on a side of the inside until it repeats */
		static constexpr std::int32_t MaxFillSize = 8;
		/** @brief Angle in degrees up to which an edge is a surface or a ceiling and not a wall */
		static constexpr std::int32_t DefaultMaxAngle = 70;
		/** @brief Most tiles of the same ground, see @ref Ground */
		static constexpr std::int32_t MaxGround = 400;
		/** @brief Most kinds of decorations that stand on the ground, and of those that hang from ceilings */
		static constexpr std::int32_t MaxDecorations = 8;
		/** @brief Most kinds of variations of the inside */
		static constexpr std::int32_t MaxVariations = 32;
		/** @brief Farthest a shadow can fall in pixels */
		static constexpr std::int32_t MaxShadow = 24;
		/** @brief Widest shaded outline in pixels */
		static constexpr std::int32_t MaxOutline = 12;
		/** @brief Most animated tiles */
		static constexpr std::int32_t MaxAnimations = 16;

		/** @brief Name of a material made by hand, or a name of one found automatically */
		String Name;
		/** @brief Tiles of the inside, row by row, repeated from the tile (0, 0) of the layer */
		SmallVector<TileRef, 0> Fill;
		/** @brief Tiles of the inside on a side until they repeat */
		std::int32_t FillWidth = 0;
		/** @copydoc FillWidth */
		std::int32_t FillHeight = 0;
		/** @brief What is in the inside at random places */
		SmallVector<TerrainVariation, 0> Variations;
		/** @brief Graphics along the edges, by the side of the ground they're on */
		TerrainStrip Strips[SideCount];
		/** @brief Tiles where a surface or a ceiling ends, as on the sides of an island, by @ref Corner, empty for none */
		TileRef Corners[CornerCount] = {};
		/** @brief Tiles above @ref TopLeft and @ref TopRight, if more than a tile of the surface is outside of the ground, empty for none */
		TileRef UpperCorners[2] = {};
		/**
		 * @brief Tiles of the ground where a wall begins at the end of a surface or a ceiling, by @ref Corner, empty for none
		 *
		 * The one at @ref TopRight is where a surface runs into a wall on its right. It's in the ground below that wall.
		 */
		TileRef InnerCorners[CornerCount] = {};
		/** @brief Tiles below @ref TopLeft and @ref TopRight, if the surface goes on in them, empty for none */
		TileRef LowerCorners[2] = {};
		/** @brief Tiles above @ref InnerCorners of a surface, if what sticks out of it goes over the wall in them, empty for none */
		TileRef UpperInnerCorners[2] = {};
		/** @brief Row of tiles @ref InnerCorners are in, 1 if a surface is mostly in the tiles below its edge */
		std::int32_t InnerRow = 0;
		/** @brief Walls without any graphics have those of the surface, turned to them */
		bool IsAround = false;
		/** @brief Angle in degrees up to which an edge is a surface or a ceiling and not a wall */
		std::int32_t MaxAngle = DefaultMaxAngle;
		/** @brief It's a wall behind the player, nothing of it is solid, and it's always behind terrain that is */
		bool IsBackground = false;
		/** @brief How far its shadow falls on what is behind it in pixels, down and to the right, 0 for none */
		std::int32_t Shadow = 0;
		/** @brief How wide the shade along edges without any graphics is in pixels, 0 for none */
		std::int32_t Outline = 0;
		/** @brief Tiles that are animated */
		SmallVector<TerrainAnimation, 0> Animations;
		/** @brief Things that can stand on the surface or hang from the ceilings */
		SmallVector<TerrainDecoration, 0> Decorations;
		/**
		 * @brief Tiles of the same ground, as it's laid by hand
		 *
		 * Where terrain goes on from one of them on a side it's an edge on, it's drawn as a part of the terrain, so it
		 * doesn't end there anymore. The material looks the same with any others.
		 */
		SmallVector<TerrainGroundTile, 0> Ground;

		/** @brief Returns `true` if there's nothing to draw the inside with */
		bool IsEmpty() const {
			return (FillWidth <= 0 || FillHeight <= 0 || Fill.size() < std::size_t(FillWidth) * std::size_t(FillHeight));
		}
		/** @brief Returns `true` if both draw the same, whatever their names are */
		bool HasSameGraphics(const TerrainMaterial& other) const;
	};

	/** @brief A tile terrain wrote, and what was there before */
	struct TerrainCell
	{
		/** @brief Position in the layer */
		std::int32_t X;
		/** @copydoc X */
		std::int32_t Y;
		/** @brief Tile written, the cell was changed by hand since if another one is there, it isn't written anymore then */
		TileRef Written;
		/** @brief Tile that was there before */
		TileRef Previous;
		/** @brief Shape that laid only tiles of the tile set here, the last one of more of them, -1 if the tile was drawn */
		std::int32_t Shape;
	};

	/** @brief A tile right beside terrain that isn't of it */
	struct TerrainNeighbor
	{
		/** @brief Position in the layer */
		std::int32_t X;
		/** @copydoc X */
		std::int32_t Y;
		/** @brief The tile */
		TileRef Tile;
	};

	/** @brief Tiles terrain wrote into a layer */
	struct TerrainLayer
	{
		/** @brief The layer */
		std::int32_t Layer = 0;
		/** @brief The tiles, sorted by @ref TerrainCell::Y and @ref TerrainCell::X */
		SmallVector<TerrainCell, 0> Cells;
		/** @brief Tiles beside them as they were when the terrain was drawn, the terrain there is drawn again if they change */
		SmallVector<TerrainNeighbor, 0> Neighbors;
	};

	/**
		@brief Terrain of a level: its shapes, what they're drawn with, and the tiles they wrote

		Shapes of a layer are drawn all at once, so those that overlap join. A cell belongs to the layer, not to a shape:
		it's remembered with the tile that was there before, which comes back once no shape reaches it, and a cell changed
		by hand since is left as it is.

		The tiles made for the shapes are among those the level stores in itself, @ref MadeTiles tells which of them were
		made so, they're used again for other shapes once the level doesn't show them anymore. The materials are kept with
		the level as they were when the shapes were drawn, so a part of a shape drawn again goes with the rest of it even
		if the material is another one meanwhile.

		All of it is kept in the editor-only chunk `ters`, so the exported level has only the tiles. The chunk is
		@cpp u8 @ce version (1), then four lists, each a @cpp varuint @ce count and its records, a record is
		@cpp varuint @ce size and its fields. A newer version may add fields at the end of a record, a reader skips
		those it doesn't know. A tile is @cpp u16 @ce index, @cpp u8 @ce source and @cpp u8 @ce flags.
		- materials: @cpp varuint @ce length and the name, @cpp u8 @ce width and height of the inside and its tiles, four
		  strips of @cpp u8 @ce length, rows, offset, group, depth and flags (1 straight, 2 turned, 4 clipped, 8 fitted) and
		  their tiles, four corners and the two above them, four inner corners and the two above them, the two lower corners,
		  @cpp u8 @ce row of the inner ones, angle, flags (1 background, 2 around), shadow and outline, @cpp varuint @ce count
		  of animations, each @cpp u8 @ce speed and count of frames and the frames, @cpp varuint @ce count of decorations, each
		  @cpp u8 @ce width, height, flags (1 hanging) and chance and its tiles, @cpp varuint @ce count of variations, each
		  @cpp u8 @ce width, height and chance and its tiles, @cpp varuint @ce count of tiles of the same ground, each with
		  @cpp u8 @ce sides
		- shapes: @cpp i32 @ce layer, @cpp u8 @ce kind, @cpp u8 @ce flags (1 only tiles of the tile set), @cpp u8 @ce
		  depth, @cpp i32 @ce material, @cpp u32 @ce seed, @cpp u8 @ce bumps, @cpp u8 @ce decorations, @cpp varuint @ce
		  count of nodes, each @cpp f32 @ce X, Y, X and Y of the handle of the edge before and of the one after, and
		  @cpp u8 @ce kind (low 4 bits) and style (high 4 bits), then @cpp u8 @ce blending and detail
		- layers: @cpp i32 @ce layer, @cpp varuint @ce count of cells, each @cpp i32 @ce X, Y, the tile written, the one
		  before and @cpp i32 @ce shape, then @cpp varuint @ce count of the tiles beside them, each @cpp i32 @ce X, Y and
		  the tile
		- made tiles: a single record of @cpp varuint @ce count and the tiles, none if there are none
	*/
	struct TerrainData
	{
		/** @brief Tag of the chunk it's kept in */
		static constexpr std::uint32_t Chunk = Formats::LevelFile::MakeChunkTag('t', 'e', 'r', 's');

		/** @brief Materials the shapes are drawn with */
		SmallVector<TerrainMaterial, 0> Materials;
		/** @brief Shapes, a later one is in front of those before */
		SmallVector<TerrainShape, 0> Shapes;
		/** @brief Tiles written, of each layer with any */
		SmallVector<TerrainLayer, 0> Layers;
		/** @brief Tiles made for the shapes, of a tile set the level stores in itself */
		SmallVector<TileRef, 0> MadeTiles;

		/** @brief Returns the tiles written into a layer, or `nullptr` if there are none */
		const TerrainLayer* FindLayer(std::int32_t layer) const;
		/** @brief Returns the tile written at a position of a layer, or `nullptr` if none was */
		const TerrainCell* FindCell(std::int32_t layer, std::int32_t x, std::int32_t y) const;
		/** @brief Removes a shape, the shapes after it move, and materials no shape uses anymore go too */
		void RemoveShape(std::int32_t index);
		/** @brief Returns the index of a material of the same graphics, it's added if there's none */
		std::int32_t AddMaterial(const TerrainMaterial& material);
		/** @brief Removes the materials no shape uses */
		void RemoveUnusedMaterials();

		/** @brief Reads the terrain of a level, shapes that make no sense are left out */
		static void Read(const LevelDocument& document, TerrainData& terrain);
		/** @brief Reads the terrain from bytes of the chunk */
		static void Read(ArrayView<const std::uint8_t> data, TerrainData& terrain);
		/** @brief Writes the terrain into bytes of the chunk, none if there's none */
		static void Write(const TerrainData& terrain, SmallVectorImpl<std::uint8_t>& data);

		/**
		 * @brief Follows tiles that moved to other tile references, as when the tile sets changed
		 *
		 * @p remap changes a reference in place, or returns `false` if its tile is gone, it's then the empty tile.
		 */
		static void RemapTiles(LevelDocument& document, Function<bool(TileRef&)>& remap);

		/**
		 * @brief Follows layers that were added, removed or moved
		 *
		 * @p newIndices has the new index of each layer as it was, -1 for a removed one, whose shapes are gone.
		 */
		static void RemapLayers(LevelDocument& document, ArrayView<const std::int32_t> newIndices);
		/** @brief Follows a layer that was resized, its tiles moved by @p offset, tiles outside of it aren't its own anymore */
		static void ResizeLayer(LevelDocument& document, std::int32_t layer, Vector2i size, Vector2i offset);
	};

	/**
		@brief Changes the terrain of the level, the tiles of a layer and the tiles the level stores in itself as one step

		The tiles stored in the level are swapped with the document instead of copied, so a step keeps a single copy of
		them. The level may get its first tile set of its own by it, and the tile set may get more tiles or fewer.
	*/
	class SetTerrainCommand : public EditCommand
	{
		DEATH_RUNTIME_OBJECT(EditCommand);

	public:
		/** @brief Tile set the level stores in itself, as it should be */
		struct LevelTiles
		{
			/** @brief Index in @ref LevelDocument::ExtraTileSets, it's added if it's right after the last one */
			std::int32_t Slot = -1;
			/** @brief Description of the tile set with its bytes */
			Formats::ExtraTileSetRecord Record;
		};

		/** @brief Creates a change to the given terrain, tiles and tiles of the level, each of the last two may be `nullptr` */
		SetTerrainCommand(const LevelDocument& document, const TerrainData& terrain, std::unique_ptr<SetTilesCommand> tiles,
			std::unique_ptr<LevelTiles> levelTiles, String name);

		void Do(LevelDocument& document, DocumentChanges& changes) override;
		void Undo(LevelDocument& document, DocumentChanges& changes) override;
		String GetName() const override;
		std::size_t GetMemoryUsage() const override;

	private:
		friend class CommandArchive;

		String _name;
		SmallVector<std::uint8_t, 0> _oldData;
		SmallVector<std::uint8_t, 0> _newData;
		std::unique_ptr<SetTilesCommand> _tiles;
		// The tile set as the document doesn't have it at the moment, with _hasLevelTiles off if the level then has none
		std::int32_t _slot;
		bool _hasLevelTiles;
		Formats::ExtraTileSetRecord _levelTiles;
		// Tile IDs of what the level overrides as the document doesn't have them at the moment, in its order, empty if they
		// don't change. They do only where another tile set is after the one with the tiles, its tiles get other IDs.
		SmallVector<std::uint16_t, 0> _diffuseIds;
		SmallVector<std::uint16_t, 0> _maskIds;

		explicit SetTerrainCommand(String name) : _name(Death::move(name)), _slot(-1), _hasLevelTiles(false), _levelTiles{} {}

		void SwapLevelTiles(LevelDocument& document, DocumentChanges& changes);
	};
}

#endif
