#pragma once

#include "../../Main.h"
#include "LayerEffects.h"

#include "../../nCine/Base/BitArray.h"
#include "../../nCine/Graphics/Texture.h"

#include <memory>

#include <Containers/ArrayView.h>
#include <Containers/SmallVector.h>
#include <Containers/String.h>
#include <Containers/StringView.h>

using namespace Death::Containers;
using namespace nCine;

namespace Jazz2::Tiles
{
	/**
		@brief Represents tile set used by tile map, consists of texture and collision mask
		
		Holds the source texture and the per-tile collision masks for a single tile set, providing lookups for a
		tile's mask and texture coordinates. A tile map references one or more of these to render and collide its
		layers; textures may be true-color or indexed for palette recoloring.
	*/
	class TileSet
	{
	public:
		/** @brief Size of a tile */
		static constexpr std::int32_t DefaultTileSize = 32;
		/**
			@brief Border of duplicated edge pixels around every tile in the atlas

			A tile is copied into the atlas with its edge row and column repeated around it, so that a
			sampler reaching a texel outside the tile - which a bilinear tap does by definition, and a
			point sampler does when a tile lands on a fractional screen position - reads the tile's own
			edge instead of its neighbour's pixels. It costs (34*34)/(32*32), about 13% of every atlas.

			The Nintendo 64 drops it: there the level is drawn at 1:1 into a 320x240 framebuffer with point
			sampling and whole-pixel tile positions, so no sample can land outside the tile, and the atlas
			of a large level is among the biggest allocations on a console that has 6 MB of heap for
			everything. Any platform that scales the tile layer or samples it bilinearly needs the border.
		*/
#if defined(DEATH_TARGET_N64)
		static constexpr std::int32_t TilePadding = 0;
#else
		static constexpr std::int32_t TilePadding = 1;
#endif
		/** @brief Size one tile occupies in the atlas, including @ref TilePadding on each side */
		static constexpr std::int32_t PaddedTileSize = DefaultTileSize + 2 * TilePadding;
		/** @brief Byte size of one tile's packed collision mask (1 bit per pixel, LSB-first, row-major - the cache file format) */
		static constexpr std::int32_t MaskBytesPerTile = DefaultTileSize * DefaultTileSize / 8;

		/**
		 * @brief Creates a new instance
		 *
		 * @param path               Relative path to the source file
		 * @param tileCount          Total number of tiles
		 * @param textureDiffuse     Main (diffuse) texture, or several row-band chunks when the device
		 *                           texture-size limit forced a split (see `ContentResolver::BuildTilesetDiffuse`)
		 * @param mask               Packed collision mask of all tiles (@ref MaskBytesPerTile bytes each)
		 * @param maskSize           Size of the packed collision mask in bytes
		 * @param captionTile        Pixels of the caption tile
		 * @param tileDiffuseOpaque  Optional table marking fully opaque tiles
		 */
		TileSet(StringView path, std::uint16_t tileCount, SmallVector<std::unique_ptr<Texture>, 1>&& textureDiffuse, std::unique_ptr<std::uint8_t[]> mask, std::uint32_t maskSize, std::unique_ptr<Color[]> captionTile, const std::uint8_t* tileDiffuseOpaque = nullptr);

		/** @brief Relative path to source file */
		String FilePath;
		/** @brief Main (diffuse) texture(s): a single texture normally, consecutive row-band chunks when the device texture-size limit forced a split */
		SmallVector<std::unique_ptr<Texture>, 1> TextureDiffuse;
		/** @brief Number of tiles per row */
		std::int32_t TilesPerRow;
		/** @brief Number of tiles covered by each diffuse texture chunk (0 when untextured/headless) */
		std::int32_t TilesPerTexture;
		/**
		 * @brief Whether @ref TextureDiffuse stores raw palette indices instead of baked colors
		 *
		 * Indexed tiles (red channel holds the index) are recolored at draw time through the palette shaders. `false`
		 * for tilesets containing 32-bit true-color tiles.
		 */
		bool IsIndexed = false;
		/**
		 * @brief Revision of the sprite palette the tiles were built with, see @ref ContentResolver::GetSpritePaletteRevision()
		 *
		 * @ref IsTileOpaque() of an indexed tile set holds only while the revision is still the same.
		 */
		std::uint32_t OpaquePaletteRevision;
		/**
		 * @brief Maps a tile ID to the slot it occupies in the diffuse texture, or `nullptr` when they are the same
		 *
		 * A tileset describes every tile its author drew, but a level references only a part of them - under half,
		 * on the levels measured. Where memory is scarce the atlas holds only the referenced tiles, packed
		 * together, and this table says where each ID ended up. Slot 0 is left blank and is what every pruned or
		 * out-of-range ID maps to, so a tile that appears later (a script placing one, say) draws as empty rather
		 * than sampling whatever happens to sit at its old position.
		 */
		std::unique_ptr<std::uint16_t[]> AtlasSlot;
		/** @brief Total number of tiles */
		std::int32_t TileCount;

		/**
		 * @brief Returns the atlas slot a tile ID occupies, which is the ID itself unless the atlas was packed
		 *
		 * Anything that treats an ID as a position in the diffuse texture - the UV maths, and the chunk index
		 * when the atlas was split - has to go through this first. One array load; the per-tile collision data
		 * stays indexed by the original ID.
		 */
		std::int32_t MapToAtlasSlot(std::int32_t tileId) const
		{
			if (AtlasSlot == nullptr) {
				return tileId;
			}
			return (tileId >= 0 && tileId < TileCount ? (std::int32_t)AtlasSlot[tileId] : 0);
		}

		/**
		 * @brief Resolves the diffuse texture chunk containing @p tileId, rebasing the ID into the chunk's
		 *        local space (mirrors `TileMap::ResolveTileSet`)
		 *
		 * The returned texture's tile grid starts at the rebased @p tileId 0, so the usual
		 * `(tileId % TilesPerRow, tileId / TilesPerRow)` UV math applies against ITS size. Returns `nullptr`
		 * when untextured (headless) or out of range.
		 */
		Texture* ResolveTextureDiffuse(std::int32_t& tileId) const
		{
			if (TextureDiffuse.empty()) {
				return nullptr;
			}
			tileId = MapToAtlasSlot(tileId);
			if (tileId >= TilesPerTexture && TilesPerTexture > 0) {
				std::int32_t chunk = tileId / TilesPerTexture;
				if (chunk >= std::int32_t(TextureDiffuse.size())) {
					return nullptr;
				}
				tileId -= chunk * TilesPerTexture;
				return TextureDiffuse[chunk].get();
			}
			return TextureDiffuse[0].get();
		}

		/** @brief Returns the number of diffuse texture chunks (1 unless the device texture-size limit forced a split) */
		std::int32_t GetTextureCount() const
		{
			return std::int32_t(TextureDiffuse.size());
		}

		/** @brief Returns the packed mask (@ref MaskBytesPerTile bytes, 1 bit per pixel) for the specified tile */
		const std::uint8_t* GetTileMask(std::int32_t tileId) const
		{
			// One unsigned comparison covers a negative ID too, the mask has room for every tile (see the constructor)
			if (std::uint32_t(tileId) >= std::uint32_t(TileCount)) {
				return nullptr;
			}

			return &_mask[tileId * MaskBytesPerTile];
		}

		/** @brief Returns one row of a packed tile mask as a 32-bit word (bit `x` set = column `x` solid) */
		static std::uint32_t GetTileMaskRow(const std::uint8_t* packedMask, std::int32_t y)
		{
			const std::uint8_t* row = packedMask + y * (DefaultTileSize / 8);
			return std::uint32_t(row[0]) | (std::uint32_t(row[1]) << 8) | (std::uint32_t(row[2]) << 16) | (std::uint32_t(row[3]) << 24);
		}

		/** @brief Returns whether pixel `(x, y)` of a packed tile mask is solid */
		static bool IsTileMaskBitSet(const std::uint8_t* packedMask, std::int32_t x, std::int32_t y)
		{
			// Bit index is y * 32 + x with LSB-first bytes, so the bit-within-byte is just x & 7
			return ((packedMask[(y * DefaultTileSize + x) >> 3] >> (x & 7)) & 1) != 0;
		}

		/** @brief Bit of @ref GetTileMaskFlags(), see @ref IsTileMaskEmpty() */
		static constexpr std::uint8_t TileMaskEmpty = 0x01;
		/** @brief Bit of @ref GetTileMaskFlags(), see @ref IsTileMaskFilled() */
		static constexpr std::uint8_t TileMaskFilled = 0x02;
		/** @brief Bit of @ref GetTileMaskFlags(), see @ref IsColumnContiguous() */
		static constexpr std::uint8_t TileMaskColumnContiguous = 0x04;

		/** @brief Returns all that is known about the mask of a tile at once, a tile out of range is empty */
		std::uint8_t GetTileMaskFlags(std::int32_t tileId) const
		{
			return (std::uint32_t(tileId) < std::uint32_t(TileCount) ? _maskFlags[tileId] : TileMaskEmpty);
		}

		/** @brief Returns `true` if the mask of a tile is completely empty */
		bool IsTileMaskEmpty(std::int32_t tileId) const
		{
			return (GetTileMaskFlags(tileId) & TileMaskEmpty) != 0;
		}

		/** @brief Returns `true` if the mask of a tile is completely filled (non-empty) */
		bool IsTileMaskFilled(std::int32_t tileId) const
		{
			return (GetTileMaskFlags(tileId) & TileMaskFilled) != 0;
		}

		/**
		 * @brief Returns `true` if every column of the tile's mask is vertically contiguous (no gaps)
		 *
		 * Contiguity allows replacing the per-pixel collision scan with an exact per-column span test.
		 */
		bool IsColumnContiguous(std::int32_t tileId) const
		{
			return (GetTileMaskFlags(tileId) & TileMaskColumnContiguous) != 0;
		}

		/**
		 * @brief Returns per-column solid spans for a tile
		 *
		 * 2 bytes per column (first solid row, last solid row); a first row of `0xFF` marks an empty column. Only
		 * meaningful when @ref IsColumnContiguous() returns `true`.
		 */
		const std::uint8_t* GetColumnSpans(std::int32_t tileId) const
		{
			return &_columnSpans[tileId * DefaultTileSize * 2];
		}

		/** @brief Returns `true` if the texture of a tile is completely opaque (non-transparent) */
		bool IsTileFilled(std::int32_t tileId) const
		{
			if (tileId >= TileCount) {
				return false;
			}

			return _isTileFilled[tileId];
		}

		/**
		 * @brief Returns `true` if a tile draws every pixel fully opaque with the palette the tile set was built with
		 *
		 * Stricter than @ref IsTileFilled() for an indexed tile set, whose tiles are recolored from the palette
		 * at draw time: a filled tile only uses no transparent texel, while an opaque one also uses no translucent
		 * palette colour. Holds for as long as that palette is in effect, see @ref OpaquePaletteRevision. The content
		 * loader works it out for indexed tiles only where the tile map reads it (`TILEMAP_PER_TILE_OPACITY`), and
		 * leaves it `false` elsewhere.
		 */
		bool IsTileOpaque(std::int32_t tileId) const
		{
			if (tileId >= TileCount) {
				return false;
			}

			return _isTileOpaque[tileId];
		}

#if defined(TILEMAP_LAYER_EFFECTS) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Bit of @ref GetTileEffectInfo() set for a tile with a reflection --- a visible texel with some blue */
		static constexpr std::uint8_t TileEffectReflective = 0x80;
		/** @brief Bit of @ref GetTileEffectInfo() set for a tile that displaces --- a visible texel with red or green other than 128 */
		static constexpr std::uint8_t TileEffectDisplaces = 0x40;
		/** @brief Bits of @ref GetTileEffectInfo() holding the first visible row of the tile, @ref DefaultTileSize if it has none */
		static constexpr std::uint8_t TileEffectTopRowMask = 0x3F;

		/** @brief Returns the bits of @ref GetTileEffectInfo() a visible texel of a given color sets, red in the lowest byte */
		static constexpr std::uint8_t GetTexelEffectBits(std::uint32_t rgba)
		{
			return std::uint8_t((((rgba >> 16) & 0xFF) != 0 ? TileEffectReflective : 0) |
				((rgba & 0xFF) != 0x80 || ((rgba >> 8) & 0xFF) != 0x80 ? TileEffectDisplaces : 0));
		}

		/**
			@brief Returns what a blur-behind layer needs to know about a tile

			The first visible row of the tile in the bits of @ref TileEffectTopRowMask, which is where the mirror
			line of a reflection that starts with this tile lies, @ref TileEffectReflective if the tile has a
			reflection at all and @ref TileEffectDisplaces if it moves what is behind it (see
			@ref LayerRendererType::BlurBehind). Worked out when the tile set is built, with the palette in effect then.
		*/
		std::uint8_t GetTileEffectInfo(std::int32_t tileId) const
		{
			if (_tileEffectInfo == nullptr || tileId < 0 || tileId >= TileCount) {
				return DefaultTileSize;
			}
			return _tileEffectInfo[tileId];
		}

		/** @brief Sets the table returned by @ref GetTileEffectInfo(), one byte per tile */
		void SetTileEffectInfo(std::unique_ptr<std::uint8_t[]> tileEffectInfo)
		{
			_tileEffectInfo = Death::move(tileEffectInfo);
		}
#endif

		/**
		 * @brief Returns whether a pixel of a tile is drawn (not transparent)
		 *
		 * By the visibility mask of the tiles if the content loader made one (see @ref SetTileVisibleMask()), by whether
		 * the whole tile is drawn otherwise.
		 */
		bool IsTilePixelVisible(std::int32_t tileId, std::int32_t x, std::int32_t y) const
		{
			if (tileId < 0 || tileId >= TileCount) {
				return false;
			}
			if (_visibleMask == nullptr) {
				return _isTileFilled[tileId];
			}
			return IsTileMaskBitSet(&_visibleMask[std::size_t(tileId) * MaskBytesPerTile], x, y);
		}

		/** @brief Sets the visibility mask of the tiles, packed as the collision mask (@ref MaskBytesPerTile bytes each) */
		void SetTileVisibleMask(std::unique_ptr<std::uint8_t[]> visibleMask)
		{
			_visibleMask = Death::move(visibleMask);
		}

		/** @brief Returns a caption tile */
		StaticArrayView<DefaultTileSize * DefaultTileSize, Color> GetCaptionTile() const
		{
			return staticArrayView<DefaultTileSize * DefaultTileSize>(_captionTile.get());
		}

		/** @brief Overrides the diffuse texture of the specified tile */
		bool OverrideTileDiffuse(std::int32_t tileId, StaticArrayView<PaddedTileSize * PaddedTileSize, std::uint32_t> tileDiffuse);
		/** @brief Overrides the collision mask of the specified tile */
		bool OverrideTileMask(std::int32_t tileId, StaticArrayView<DefaultTileSize * DefaultTileSize, const std::uint8_t> tileMask);

	private:
		// What a collision test reads is next to the tile count. One byte of flags per tile, see GetTileMaskFlags()
		std::unique_ptr<std::uint8_t[]> _maskFlags;
		std::unique_ptr<std::uint8_t[]> _columnSpans;
		std::unique_ptr<uint8_t[]> _mask;
		// Which pixels of the tiles are drawn, see IsTilePixelVisible()
		std::unique_ptr<std::uint8_t[]> _visibleMask;
		std::unique_ptr<Color[]> _captionTile;
		BitArray _isTileFilled;
		BitArray _isTileOpaque;
#if defined(TILEMAP_LAYER_EFFECTS)
		std::unique_ptr<std::uint8_t[]> _tileEffectInfo;
#endif
	};
}