#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "TerrainRaster.h"
#include "../Common/BezierRegion.h"

#include <memory>
#include <unordered_map>

namespace Jazz2::Editor
{
	class SmartTileModel;
	class TileShapes;

	/**
		@brief Finds out what a change of terrain changes in a level, and makes an undoable step of it

		It's made for a level as it is, and has to be made again once the level changes. The change can be tried many times
		then, as while a node is dragged (see @ref Compute()), only the cells that come out otherwise are drawn.

		Tiles made for terrain are kept among those the level stores in itself. The same image is stored once, a tile of
		the material is taken where it's the same, and a tile that was made before and isn't used by anything in the level
		anymore is made into another one. Tiles made by hand are never changed. Shapes with less detail (see
		@ref TerrainDetail) also take tiles that are only nearly the same, and once many tiles aren't used anymore, the others
		are moved to their places.
	*/
	class TerrainBuilder
	{
	public:
		/** @brief Why a change can't be made */
		enum class Error : std::uint8_t
		{
			None,				/**< It can */
			TooManyTiles,		/**< The level can't refer to so many tiles */
			TooManyTileSets,	/**< The level has no room for a tile set of its own */
			PartlyUsedTileSet,	/**< The level takes only a part of the tiles it stores in itself, new ones at the end wouldn't be taken */
			CannotStore			/**< The tiles can't be written or read */
		};

		/** @brief What a cell becomes */
		struct Change
		{
			/** @brief Position in the layer */
			Vector2i Cell;
			/** @brief The tile, unless it has to be made */
			TileRef Tile;
			/** @brief Index of the image a tile has to be made of, see @ref Layout::Images, -1 for none */
			std::int32_t Image;
			/** @brief Whether terrain is there then, otherwise the cell gets back what was there */
			bool IsTerrain;
			/** @brief Index of the shape that laid a tile of the tile set there, -1 if it was drawn */
			std::int32_t Shape;
			/** @brief Tile that was there before any terrain */
			TileRef Previous;
		};

		/** @brief What a change of terrain changes in a layer */
		struct Layout
		{
			/** @brief The layer */
			std::int32_t Layer = -1;
			/** @brief Cells that change, each once */
			SmallVector<Change, 0> Changes;
			/** @brief Images tiles have to be made of, each only once */
			SmallVector<std::unique_ptr<TerrainImage>, 0> Images;
		};

		/** @brief Creates it for a level, @p model and @p shapes are for shapes that lay only tiles of the tile set, they may be `nullptr` */
		TerrainBuilder(const LevelDocument& document, TerrainTiles::TileSetGetter&& getTileSet, SmartTileModel* model, const TileShapes* shapes);
		~TerrainBuilder();

		/** @brief Returns the terrain as the level has it */
		const TerrainData& GetTerrain() const {
			return _terrain;
		}
		/** @brief Returns the tiles of the level as it shows them */
		TerrainTiles& GetTiles() {
			return _tiles;
		}

		/**
		 * @brief Finds the edge of the ground nearest to a position in a layer, so a shape can begin right at it
		 *
		 * It's the ground without any terrain, by its collision. Where a surface ends at the side of a tile, its end is
		 * preferred. Returns `false` if there's nothing within @p reach.
		 */
		bool FindEdge(std::int32_t layer, Vector2f position, float reach, Vector2f& found);
		/**
		 * @brief Returns how many tiles at and around positions in a layer are the ground of a material, without any terrain
		 *
		 * @p surfaceCount gets how many of them are those its surface is drawn with.
		 */
		std::int32_t CountGround(std::int32_t layer, ArrayView<const Vector2f> positions, const TerrainMaterial& material, std::int32_t* surfaceCount = nullptr) const;
		/**
		 * @brief Makes outlines of shapes of ground laid by hand in some cells of a layer, so it can be changed by them
		 *
		 * All of its sides are there, and holes in it, those without any graphics of an edge have none in the shapes either. Where
		 * the ground ends at the border of the layer, the outline goes on outside of it, so there's no edge. Only the cells with something of the ground are left in @p cells, @p material is
		 * the one it's of, or `nullptr` for anything solid. Returns `false` if there's no ground.
		 */
		bool TraceGround(std::int32_t layer, SmallVectorImpl<Vector2i>& cells, const TerrainMaterial* material, SmallVectorImpl<BezierRegion::Outline>& outlines);
		/**
		 * @brief Makes tiles of a layer a part of terrain, as if it had written them
		 *
		 * They stay as they are until something of the shapes near them changes.
		 */
		void AddCells(TerrainData& terrain, std::int32_t layer, ArrayView<const TerrainCell> cells) const;

		/** @brief Finds out what changes in a layer with the shapes and the materials of @p terrain, the rest of it doesn't matter */
		void Compute(const TerrainData& terrain, std::int32_t layer, Layout& layout);
		/**
		 * @brief Makes an undoable step of what @ref Compute() found out
		 *
		 * @p used are tiles that are used outside of the level, as by the brush, they aren't made into others. Returns
		 * `nullptr` and why if it can't be made.
		 */
		std::unique_ptr<SetTerrainCommand> MakeCommand(const TerrainData& terrain, const Layout& layout, ArrayView<const TileRef> used, String name, Error& error);
		/**
		 * @brief Finds animated tiles that whole tiles of the terrain should be, but the level doesn't have them yet
		 *
		 * Once they're added to the end of its animated tiles, the tiles in @p layout are changed by @ref UseAnimations().
		 */
		void FindMissingAnimations(const TerrainData& changed, const Layout& layout, SmallVectorImpl<TerrainAnimation>& animations) const;
		/** @brief Changes tiles that are animated in their material to the animated ones, if the level has them */
		void UseAnimations(const TerrainData& changed, Layout& layout) const;

		/** @brief Returns how many of the tiles made for terrain it uses, or would use after a change of a layer if it's given */
		std::int32_t GetMadeTileCount(const Layout* changed = nullptr);

	private:
		const LevelDocument& _document;
		TerrainTiles _tiles;
		SmartTileModel* _model;
		const TileShapes* _shapes;
		TerrainData _terrain;
		// The shapes of the layer changed last as the level has them, they're compared with many times
		std::unique_ptr<TerrainRaster> _current;
		std::int32_t _currentLayer;

		// Tiles beside the terrain of that layer as they were when it was drawn, those that are other ones now, by their cells
		std::unordered_map<std::uint64_t, TileRef> _changedNeighbors;

		// With `asDrawn` over the tiles that were beside the terrain when it was drawn
		std::unique_ptr<TerrainRaster> MakeRaster(const TerrainData& terrain, std::int32_t layer, bool asDrawn = false);
		void FindChangedNeighbors(std::int32_t layer);
		TileRef GetPrevious(std::int32_t layer, Vector2i cell) const;
		// A tile that can be used instead of a similar one, with what tells the most of them apart quickly
		struct Look
		{
			TileRef Tile;
			// Index of the image it has to be made of, -1 if it's there
			std::int32_t Image;
			// Average colors of parts of it, and how many of its pixels aren't seen
			float Parts[16][3];
			std::int32_t UnseenCount;
		};
		// Those made for the terrain, once they're needed
		SmallVector<Look, 0> _looks;
		bool _hasLooks;
		// Tiles made for the terrain by how they look, once they're needed
		std::unordered_multimap<std::uint64_t, std::uint16_t> _madeByLook;

		Look MakeLook(const TerrainImage& image, const TileRef& tile, std::int32_t index);
		// The tile that looks and collides the most as an image, if it's as near as the detail allows, `nullptr` otherwise
		const Look* FindSimilar(const TerrainImage& image, TerrainDetail detail, ArrayView<const Look> looks, const Layout& layout, float& difference);
		// Indices the shapes of the level have in other terrain, -1 for those that aren't there or changed
		void MatchShapes(const TerrainData& terrain, SmallVectorImpl<std::int32_t>& indices) const;
		// `moved` gets the tiles that are somewhere else then
		bool StoreTiles(const Layout& layout, ArrayView<const TileRef> used, TerrainData& terrain, SmallVectorImpl<TileRef>& images,
			std::unordered_map<std::uint16_t, std::uint16_t>& moved, std::unique_ptr<SetTerrainCommand::LevelTiles>& levelTiles, Error& error);
	};
}

#endif
