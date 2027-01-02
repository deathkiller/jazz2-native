#pragma once

#include "ITileMapOwner.h"
#include "../ILevelHandler.h"
#include "../PitType.h"
#include "../SuspendType.h"
#include "LayerEffects.h"
#include "LayerTypes.h"
#include "TileSet.h"

#include "../../nCine/Graphics/Camera.h"
#include "../../nCine/Graphics/Viewport.h"

#include <IO/Stream.h>

using namespace Death::IO;

namespace Jazz2
{
	class LevelHandler;

	namespace Formats
	{
		class LevelReader;
		struct AnimatedTileRecord;
		struct LayerRecord;
		struct PaletteRecord;
	}

#if defined(WITH_ANGELSCRIPT)
	namespace Scripting
	{
		class LevelScriptLoader;
	}
#endif
}

/*
	Emits a tile layer's mesh grouped by the atlas slot of its tiles instead of in screen order.

	The RDP samples from 4 KB of TMEM and a paletted tileset can use only 2 KB of it (one 32x32 CI8 tile), so a
	repeated tile would be uploaded again at every place it appears. Grouping reduces that to one upload per distinct
	tile on the screen. Other backends keep the whole atlas in texture memory, so they would only pay for the
	grouping.
*/
#if defined(TILEMAP_USE_SINGLE_DRAW) && defined(WITH_RHI_RDP)
#	define TILEMAP_GROUP_MESH_BY_TILE
#endif

/*
	Hands the particles of a level (see TileMap::DestructibleDebris) to the backend as packed 32-byte records written
	during update, instead of float quads built when drawing. On the Nintendo 64, the quads of one defeated enemy took
	6 ms of a frame, mostly because of cache misses (see RHI::RDP::QuadRecord and TileMap::AppendDebrisRecord()).
*/
#if defined(TILEMAP_USE_SINGLE_DRAW) && defined(WITH_RHI_RDP)
#	define TILEMAP_DEBRIS_RECORDS
#endif

/*
	Stores a tile layer's mesh as one packed 16-byte record per tile, instead of a float quad (128 bytes of vertices
	and 12 bytes of indices).

	Every byte is written, copied into the streaming buffer and read back by the dispatch, for some thousand tiles per
	frame at 640x480 on the PowerVR. Its dispatch takes the position and texels straight from the record (see
	RHI::PVR::TileRecord). The RDP has its own records, written by the grouped emission above.
*/
#if defined(TILEMAP_USE_SINGLE_DRAW) && defined(WITH_RHI_PVR)
#	define TILEMAP_PACKED_TILE_RECORDS
#endif

/*
	Skips tiles of layers behind the sprite layer where fully opaque sprite-layer tiles cover them (see
	TileMap::OpaqueCoverage). Used only where a hidden tile is expensive:
	 - Nintendo 64: a rectangle and often a texel upload
	 - PowerVR: a polygon and the fill of all its pixels, the translucent list used for everything has no
	   hidden-surface removal
	 - Software renderer: a whole render command per tile (its tile pass would skip only the pixels)
*/
#if defined(DEATH_TARGET_N64) || defined(WITH_RHI_PVR) || defined(WITH_RHI_SOFTWARE)
#	define TILEMAP_OPAQUE_COVERAGE
#endif

/*
	Uses the opacity of each tile (TileSet::IsTileOpaque()) for the coverage above and for the opaque hint of the
	software renderer, instead of requiring a palette with no translucent color at all.

	The content loader computes the opacity only if this is defined, because it has to go through every opaque tile
	when the atlas is built. It's valid only while the palette the tile set was built with is in effect, scripts can
	apply another one (see TileSet::OpaquePaletteRevision). Not used on the Nintendo 64 yet (see the note in
	TileMap::DrawLayer()).
*/
#if (defined(TILEMAP_OPAQUE_COVERAGE) || defined(WITH_RHI_SOFTWARE)) && !defined(DEATH_TARGET_N64)
#	define TILEMAP_PER_TILE_OPACITY
#endif

/*
	Keeps static tiles of a layer's visible window in the layer's own buffers between frames.

	The window changes only when it moves by a whole tile (every 32 pixels of the layer's own scroll, which is rare
	for slow parallax layers) or when one of its tiles changes. Until then, the buffers are just drawn again with a
	new translation. Animated tiles still use the streaming path.

	The tile-mesh dispatch of the backend has to apply the model matrix of the command. Fixed-function backends read
	the vertex stream by hand, and only GX, PICA200, GS, GE and legacy GL are known to do so (see `DispatchTileMesh()`
	of their devices). The Nintendo 64 has its own cache in the packed tile format of the RDP (see LayerMeshCache).

	Walking the window and copying its quads every frame took about 1/8 of the main thread's CPU time on desktop and
	1/5 on PSP (measured in PPSSPP). On Wii U, the cache cut the layer walk and draw from 2.0 to 0.5 ms with one
	player, and the CPU time of a four-player frame from 14.7 to 6.3 ms. A rewritten buffer the GPU still reads is
	renamed there (see `Gx2BufferObject::PrepareCpuWrite()`).
*/
#if defined(TILEMAP_USE_SINGLE_DRAW) && !defined(TILEMAP_GROUP_MESH_BY_TILE) && \
	(defined(WITH_RHI_GL) || defined(WITH_RHI_D3D11) || defined(WITH_RHI_VULKAN) || defined(WITH_RHI_METAL) || \
	 defined(WITH_RHI_GX2) || defined(WITH_RHI_GX) || defined(WITH_RHI_PICA) || defined(WITH_RHI_GS) || defined(WITH_RHI_GU) || \
	 defined(WITH_RHI_LEGACYGL))
#	define TILEMAP_CACHE_LAYER_WINDOW
#endif

/*
	Draws tiles with the heat effect (see LayerTileFlags::Heat) as single quads of a separate mesh after the layer,
	with a shader that moves their rows. It costs one more draw call, only for layers that show such tiles.

	Packed tile records and the grouped emission have no room for it. Backends without the shader (the fixed-function
	ones) draw them as ordinary tiles.
*/
#if defined(TILEMAP_USE_SINGLE_DRAW) && !defined(TILEMAP_GROUP_MESH_BY_TILE) && !defined(TILEMAP_PACKED_TILE_RECORDS)
#	define TILEMAP_HEAT_TILES
#endif

namespace Jazz2::Tiles
{
	/**
		@brief Per-tile state flags of a tile placed in a layer

		Stored in each @ref LayerTile. Supports a bitwise combination of its member values.
	*/
	enum class LayerTileFlags : std::uint8_t {
		None = 0x00,			/**< None */

		FlipX = 0x01,			/**< Flipped horizontally */
		FlipY = 0x02,			/**< Flipped vertically */
		/**
			Heat effect, same as the tile type of JJ2+ --- each row of pixels is moved left or right by up to 2
			pixels, also into the neighboring tiles. The shift comes from a fixed table for the 32 rows of a tile,
			which scrolls up by one row every 4 ticks of the original game (70 per second, measured in the original).
			Used only in ordinary layers and if its shader is available, otherwise the tile is drawn as an ordinary
			one.
		*/
		Heat = 0x04,

		OneWay = 0x10,			/**< One-way collision */

		Collapsing = 0x80		/**< Runtime-only: tile is already queued in the active collapsing list */
	};

	DEATH_ENUM_FLAGS(LayerTileFlags);

	/**
		@brief Single tile placed in a tile map layer

		References a tile in the tile set (or an animated tile) with its parameters, flags, transparency, and suspend
		and destruct behavior. Destructible tiles also have an animation and its active frame (reused as a collapse
		delay or a trigger ID).
	*/
	struct LayerTile {
		// There is one for every tile of every layer, so it's packed to 12 bytes: enums have 8-bit bases and all
		// other fields are 16-bit or smaller. Tile #0 is empty, the ID has no negative sentinel.
		//
		// The ID has 16 bits as in the level format. Converted J2L levels keep it under 8192, but levels in the
		// native format (from the editor or a server) can use the whole range. A tile is never made destructible if
		// its ID doesn't fit the signed destruct field, or refers to an animated tile that doesn't exist (see
		// SetTileDestructibleEventParams()).

		/** @brief Tile ID */
		std::uint16_t TileID;
		/** @brief Tile parameters */
		std::uint16_t TileParams;
		/** @brief Animation ID for destructible tile (`-1` = none) */
		std::int16_t DestructAnimation;
		/** @brief Active frame of the animation above --- Collapsible: Delay ("wait" parameter); Trigger: Trigger ID */
		std::int16_t DestructFrameIndex;
		/** @brief Tile flags */
		LayerTileFlags Flags;
		/** @brief Tile transparency */
		std::uint8_t Alpha;
		/** @brief Suspend type of tile */
		SuspendType HasSuspendType;
		/** @brief Destruct type of tile */
		TileDestructType DestructType;
	};

	static_assert(sizeof(LayerTile) == 12, "LayerTile must stay packed, it is allocated per tile of every layer");

	/**
		@brief Tiles of a single @ref TileMapLayer, stored in blocks and in one of two forms

		Each block of @ref BlockTiles is allocated separately, so a large layer never needs one contiguous part of a
		heap fragmented by levels and menus.

		The sprite layer uses the full @ref LayerTile (12 bytes), because the collision code writes to its
		destructible, suspend and parameter fields. All other layers are only drawn, so with
		@ref CompactDrawOnlyLayers they store just the tile, its flips and alpha in 4 bytes. For example, the 1023x80
		background of a Christmas level takes 327 KB instead of 982 KB, on a console with 5.8 MB of heap for
		everything.

		A compact tile can be changed only through @ref Set(). Reading it with @ref operator[]() decodes it into one
		of a few scratch tiles, so the returned reference is valid only for the next few lookups.

		A sparse layout allocates a block when the first non-empty tile is written to it, all other blocks share a
		single empty one. Five of six original levels have an empty layer (up to 330000 tiles in a level), which has
		to be kept because JJ2+ scripts can refer to it. A layer can be sparse only if everything writes to it through
		@ref Set(), the shared block must never be written through @ref operator[]().
	*/
	class LayerLayout {
	public:
		/** @brief Base-2 logarithm of @ref BlockTiles */
		static constexpr std::size_t BlockShift = 12;
		/**
			@brief Whether layers that are only drawn use the four-byte form

			Enabled only where memory is very limited, because references returned by @ref operator[]() are then valid
			only for a short time (see the class description).
		*/
#if defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_DREAMCAST) || \
		defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_PS2)
		static constexpr bool CompactDrawOnlyLayers = true;
#else
		static constexpr bool CompactDrawOnlyLayers = false;
#endif
		/** @brief Tiles per allocated block */
		static constexpr std::size_t BlockTiles = std::size_t(1) << BlockShift;

		LayerLayout() = default;
		~LayerLayout();

		LayerLayout(const LayerLayout&) = delete;
		LayerLayout& operator=(const LayerLayout&) = delete;
		LayerLayout(LayerLayout&& other) noexcept;
		LayerLayout& operator=(LayerLayout&& other) noexcept;

		/**
		 * @brief Allocates @p count empty tiles, returns `false` if there's not enough memory
		 *
		 * An empty tile is tile 0 without any flags (see @ref TileMap::MakeLayerTile()). The four-byte form is used
		 * if @p compact. If @p sparse, blocks are allocated only when a non-empty tile is written to them (see the
		 * class description).
		 */
		bool Allocate(std::size_t count, bool compact, bool sparse = false);
		/** @brief Returns the number of tiles */
		std::size_t size() const { return _count; }
		/** @brief Returns `true` if no tiles are allocated */
		bool empty() const { return _count == 0; }
		/** @brief Returns `true` if the tiles are stored in the four-byte form */
		bool IsCompact() const { return _compact; }
		/** @brief Returns `true` if any tile has an ID other than 0, unwritten blocks of a sparse layout are skipped */
		bool HasAnyTile() const;
		/**
			@brief Returns a stamp that changes with every @ref Set() or @ref Allocate()

			If it's the same, no tile of a compact layout has changed. In the full form, tiles can also be changed
			through references returned by @ref operator[](), which the stamp doesn't detect.
		*/
		std::uint32_t GetVersion() const { return _version; }

		/**
			@brief Returns the tile at @p i

			The returned tile is mutable even for a const layout, but writing to it changes the layer only in the full
			form, so @ref Set() should be used instead.
		*/
		LayerTile& operator[](std::size_t i) const {
			if (!_compact) {
				return _full[i >> BlockShift][i & (BlockTiles - 1)];
			}
			LayerTile& tile = _scratch[_scratchNext++ & (ScratchCount - 1)];
			Decode(_packed[i >> BlockShift][i & (BlockTiles - 1)], tile);
			return tile;
		}
		/**
			@brief Returns the ID of the tile at @p i

			Same as `operator[](i).TileID`, but it doesn't decode the rest of a compact tile. Useful for comparing the
			IDs of a whole window every frame.
		*/
		std::uint16_t TileIDAt(std::size_t i) const {
			if (!_compact) {
				return _full[i >> BlockShift][i & (BlockTiles - 1)].TileID;
			}
			return std::uint16_t(_packed[i >> BlockShift][i & (BlockTiles - 1)]);
		}
		/**
			@brief Calls @p callback with the index of every tile with the ID @p tileId, which must not be 0

			Faster than comparing @ref TileIDAt() of all tiles, unwritten blocks of a sparse layout are skipped.
		*/
		template<class F>
		void ForEachTile(std::uint16_t tileId, F&& callback) const {
			const std::size_t blockCount = (_compact ? _packed.size() : _full.size());
			for (std::size_t n = 0; n < blockCount; n++) {
				const std::size_t first = (n << BlockShift);
				const std::size_t count = (_count - first < BlockTiles ? _count - first : BlockTiles);
				if (!_compact) {
					const LayerTile* block = _full[n];
					for (std::size_t i = 0; block != _sharedFull && i < count; i++) {
						if DEATH_UNLIKELY(block[i].TileID == tileId) {
							callback(first + i);
						}
					}
				} else {
					const std::uint32_t* block = _packed[n];
					for (std::size_t i = 0; block != _sharedPacked && i < count; i++) {
						if DEATH_UNLIKELY(std::uint16_t(block[i]) == tileId) {
							callback(first + i);
						}
					}
				}
			}
		}
		/** @brief Replaces the tile at @p i in either form */
		void Set(std::size_t i, const LayerTile& tile) {
			_version++;
			if (!_compact) {
				LayerTile* block = _full[i >> BlockShift];
				if (block == _sharedFull && !(block = OwnFullBlock(i >> BlockShift, tile))) {
					return;
				}
				block[i & (BlockTiles - 1)] = tile;
			} else {
				std::uint32_t* block = _packed[i >> BlockShift];
				const std::uint32_t packed = Encode(tile);
				if (block == _sharedPacked && !(block = OwnPackedBlock(i >> BlockShift, packed))) {
					return;
				}
				block[i & (BlockTiles - 1)] = packed;
			}
		}

	private:
		static constexpr std::uint32_t ScratchCount = 8;

		// Empty blocks shared by all sparse layouts, created on first use and never freed
		static LayerTile* _sharedFull;
		static std::uint32_t* _sharedPacked;

		// Replaces a shared block with its own one before a tile is written to it. Returns `nullptr` if the tile is
		// empty (there's nothing to write) or there's not enough memory.
		LayerTile* OwnFullBlock(std::size_t blockIndex, const LayerTile& tile);
		std::uint32_t* OwnPackedBlock(std::size_t blockIndex, std::uint32_t packed);
		void Free();

		static std::uint32_t Encode(const LayerTile& tile) {
			return std::uint32_t(tile.TileID) | (std::uint32_t(std::uint8_t(tile.Flags)) << 16) | (std::uint32_t(tile.Alpha) << 24);
		}
		static void Decode(std::uint32_t packed, LayerTile& tile) {
			tile = LayerTile {};
			tile.TileID = std::uint16_t(packed);
			tile.Flags = (LayerTileFlags)std::uint8_t(packed >> 16);
			tile.Alpha = std::uint8_t(packed >> 24);
			tile.DestructAnimation = -1;
		}

		bool _compact = false;
		// Own blocks, or the shared empty one (see Allocate())
		SmallVector<LayerTile*, 0> _full;
		SmallVector<std::uint32_t*, 0> _packed;
		std::uint32_t _version = 0;
		std::size_t _count = 0;
		mutable LayerTile _scratch[ScratchCount] = {};
		mutable std::uint32_t _scratchNext = 0;
	};

	/**
		@brief Single tile map layer

		Contains a grid of @ref LayerTile entries, its size, @ref LayerDescription and visibility. A @ref TileMap has
		an ordered list of layers: one is the main sprite layer used for collisions, the others are foreground and
		parallax background.
	*/
	struct TileMapLayer {
		/** @brief Layer layout size */
		Vector2i LayoutSize;
		/** @brief Layer layout */
		LayerLayout Layout;
		/** @brief Layer description */
		LayerDescription Description;
		/** @brief Layer visibility */
		bool Visible;
		/**
		 * @brief Own texture of a textured layer as palette indices row by row, or empty
		 *
		 * It's @ref Formats::LayerPropertiesChunk::TextureSize pixels wide and high, and replaces the tiles at the
		 * top left of the layer (see @ref Formats::LayerPropertiesChunk::Entry::Texture).
		 */
		SmallVector<std::uint8_t, 0> TexturePixels;
		/** @brief Revision of @ref TexturePixels, unique among all layers, the texture is created again if it changes */
		std::uint32_t TextureRevision = 0;
		/**
		 * @brief How far the texture of the layer has moved by its auto speeds, in its pixels
		 *
		 * Used by reflections and by textured layers whose texture moves separately from the layer. For a tile menu,
		 * X is how far it has turned and Y how far it has zoomed.
		 */
		Vector2f TextureOffset;
		/** @brief How far the waves of @ref LayerRendererType::Wave have moved, in periods, from 0 to 1 */
		float WavePhase = 0.0f;
		/** @brief Name of the layer, which scripts can use to find it, or empty (see @ref Formats::LayerPropertiesChunk) */
		String Name;
		/**
		 * @brief Number of the layer in the original game (1 to 8 from the front), or 0 if it has none
		 *
		 * Scripts of JJ2+ use it to refer to layers (see @ref Formats::LayerPropertiesChunk).
		 */
		std::uint8_t OriginalNumber = 0;
		/**
		 * @brief Tiles changed by @ref TileMap::SetTile() since the level was loaded, one bit per tile, row by row
		 *
		 * Used only for layers loaded from the level, empty until the first change.
		 */
		SmallVector<std::uint64_t, 0> ChangedTiles;
	};

	/** @brief Single frame of an @ref AnimatedTile, references a static tile in the tile set */
	struct AnimatedTileFrame {
		/** @brief Tile ID */
		std::uint16_t TileID;
		/** @brief Only @ref LayerTileFlags::Heat is used, other flags of frames are ignored */
		LayerTileFlags Flags = LayerTileFlags::None;
	};

	/**
		@brief Animated tile that cycles through a list of @ref AnimatedTileFrame

		Supports extra delays (fixed and random), and forward-only or ping-pong (forward then backward) animation.
	*/
	struct AnimatedTile {
		/** @brief Individual tiles (frames) */
		SmallVector<AnimatedTileFrame, 0> Tiles;
		/** @brief Fixed number of extra frames the last frame is shown for */
		std::int16_t Delay;
		/** @brief Maximum number of random extra frames the last frame is shown for */
		std::int16_t DelayJitter;
		/** @brief Fixed number of extra frames the last frame is shown for before playing backward (if @ref IsPingPong is enabled) */
		std::int32_t PingPongDelay;
		/** @brief Current frame of the animation */
		std::int32_t CurrentTileIdx;
		/** @brief Duration of animation frame */
		float FrameDuration;
		/** @brief Frames left until the animation advances */
		float FramesLeft;
		/** @brief Whether the animation plays forward and then backward */
		bool IsPingPong;
		/** @brief Whether the animation currently plays forward (if @ref IsPingPong is enabled) */
		bool Forwards;
	};

	/** @brief How layers of a tile map are placed relative to the view */
	enum class LayerPlacement : std::uint8_t
	{
		/** @brief As in the game, by the current view */
		Gameplay,
		/**
			@brief As in the game, but by a view of @ref TileMapViewOptions::ReferenceViewSize with the same center

			Layers are placed as for a player at the center, and then extended to fill the current view. When the
			level editor is zoomed out, it shows more of every layer instead of moving the layers apart.
		*/
		ReferenceView
	};

	/** @brief Image drawn in place of the tiles of a layer, see @ref ITileMapLayerOverride */
	struct TileMapLayerImage
	{
		/** @brief Image, not indexed */
		Texture* Image;
		/** @brief Area of the level where it's drawn */
		Rectf Rect;
		/** @brief Part of the image to draw, from its top left corner (the whole image by default) */
		Vector2f TexScale = Vector2f(1.0f, 1.0f);
	};

	/** @brief Draws images in place of the tiles of layers, used by the level editor for views from far away */
	class ITileMapLayerOverride
	{
	public:
		virtual ~ITileMapLayerOverride() = default;

		/**
		 * @brief Called for each visible tile layer that is drawn, @p origin is the position of its tile (0, 0) in the level
		 *
		 * Returns `true` to draw @p images at the depth of the layer instead of its tiles. Areas without an image yet
		 * are returned in @p tileAreas and drawn as tiles. They are in tiles of the layer relative to its tile (0,
		 * 0), can go past its size if it repeats, and must not overlap any image.
		 */
		virtual bool OverrideLayer(std::int32_t layerIndex, Vector2f origin, const Rectf& cullingRect, SmallVectorImpl<TileMapLayerImage>& images,
			SmallVectorImpl<Recti>& tileAreas) = 0;
	};

	/**
		@brief Options of how a tile map is shown

		The defaults show it as in the game, the level editor changes them.
	*/
	struct TileMapViewOptions
	{
		/** @brief Draws images in place of the tiles of layers (not owned) */
		ITileMapLayerOverride* LayerOverride = nullptr;
		/** @brief How layers are placed relative to the view */
		LayerPlacement Placement = LayerPlacement::Gameplay;
		/** @brief Size of the view used by @ref LayerPlacement::ReferenceView */
		Vector2i ReferenceViewSize;
		/**
			@brief How much layers are aligned with the sprite layer, from 0 to 1

			At 1, tile (0, 0) of every layer is at the world position (0, 0) regardless of its speed and offset, so
			each layer can be edited in the same grid as the sprite layer.
		*/
		float FlatAmount = 0.0f;
		/** @brief Whether black bars are drawn at the sides of a level narrower than the view */
		bool DrawSideBars = true;
		/** @brief Whether layers with automatic speed stay at their offset instead of moving */
		bool PauseLayerMovement = false;
	};

	/**
		@brief Renderable tile map with multiple layers

		Scene node that owns and draws the layers and tile sets of a level. It also advances animated tiles, handles
		collisions, destructible/collapsing/trigger tiles and debris, and notifies its @ref ITileMapOwner of the
		resulting events.
	*/
	class TileMap : public SceneNode // , public IResumable
	{
#if defined(WITH_ANGELSCRIPT)
		friend class Scripting::LevelScriptLoader;
#endif

	public:
		/** @{ @name Constants */

		/** @brief Maximum number of triggers */
		static constexpr std::int32_t TriggerCount = 32;
		/** @brief Hardcoded offset for layer positioning */
		static constexpr std::int32_t HardcodedOffset = LayerDescription::HardcodedOffset;

		/** @brief Mask of the tile index in a packed tile value (see @ref GetTile()) */
		static constexpr std::uint16_t TileIndexMask = 0x0FFF;
		/** @brief Flag of a packed tile value flipped horizontally */
		static constexpr std::uint16_t TileFlagFlipX = 0x1000;
		/** @brief Flag of a packed tile value flipped vertically */
		static constexpr std::uint16_t TileFlagFlipY = 0x2000;
		/** @brief Flag of a packed tile value of an animated tile (the index is relative to the first animated tile) */
		static constexpr std::uint16_t TileFlagAnimated = 0x4000;
		/** @brief Alpha of tiles marked as translucent in the level file, also used by everything else that shows tiles */
		static constexpr std::uint8_t TranslucentTileAlpha = 192;

		/** @} */

		/** @brief Flags that modify behaviour of @ref DestructibleDebris, supports a bitwise combination of its member values */
		enum class DebrisFlags {
			None = 0x00,				/**< None */
			Disappear = 0x01,			/**< Debris disappears over time */
			Bounce = 0x02,				/**< Debris bounces off solid tiles */
			AdditiveBlending = 0x04,	/**< Debris is rendered with additive blending */
			VanishAtRest = 0x08			/**< Debris fades out once it bounces too weakly (with @ref DebrisFlags::Bounce) */
		};

		DEATH_PRIVATE_ENUM_FLAGS(DebrisFlags);

		/** @brief Visual debris (particle effect) */
		struct DestructibleDebris {
			// What every update reads comes first, the rest is needed only by particles that change their color or bounce
			/** @brief Position */
			Vector2f Pos;
			/** @brief Speed */
			Vector2f Speed;
			/** @brief Acceleration */
			Vector2f Acceleration;

			/** @brief Time remaining until disposal */
			float Time;
			/** @brief Behavior flags */
			DebrisFlags Flags;

			/** @brief Scale */
			float Scale;
			/** @brief Scale change speed */
			float ScaleSpeed;

			/** @brief Alpha */
			float Alpha;
			/** @brief Alpha change speed */
			float AlphaSpeed;

			/** @brief Angle */
			float Angle;
			/** @brief Angle change speed */
			float AngleSpeed;

			/** @brief Size of the drawn area */
			Vector2f Size;
			/**
				@brief Offset of the drawn area from the center of its logical frame cell

				Trimmed sprite frames cover only a part of their cell, without the offset they would be stretched over
				the whole cell (see @ref GenericGraphicResource::GetFrameOffset()). Zero for debris with its own small
				quad.
			*/
			Vector2f FrameOffset;

			/** @brief Diffuse texture */
			Texture* DiffuseTexture;
			/**
			 * @brief Flat palette offset if @ref DiffuseTexture is an indexed sprite, which is recolored when drawn
			 *
			 * `-1` if the texture has baked colors (e.g., a tileset texture) and has to use the plain Sprite shader.
			 */
			std::int32_t PaletteOffset = -1;
			/** @brief Depth (layer) */
			std::uint16_t Depth;

#if defined(TILEMAP_DEBRIS_RECORDS)
			/** @brief Whether the fields below are filled in, done by the first update */
			bool HasRecord = false;
			/** @brief Whether @ref TintSpeed isn't zero */
			bool TintChanges = false;
			/** @brief Texture rectangle as in @ref RHI::RDP::QuadRecord, it never changes */
			std::uint16_t RecordTexX, RecordTexY, RecordTexW, RecordTexH;
			/** @brief @ref Tint as in @ref RHI::RDP::QuadRecord */
			std::uint8_t RecordTint[3];
#endif

			/** @brief Color multiplier (RGB) */
			Vector3f Tint = Vector3f(1.0f, 1.0f, 1.0f);
			/** @brief Color multiplier change speed, each channel is clamped to `[0, 1]` */
			Vector3f TintSpeed;

			/** @brief Fraction of speed kept when bouncing off a solid tile (with @ref DebrisFlags::Bounce) */
			float Elasticity = 0.8f;

			/** @brief Texture horizontal scale */
			float TexScaleX;
			/** @brief Texture horizontal bias */
			float TexBiasX;
			/** @brief Texture vertical scale */
			float TexScaleY;
			/** @brief Texture vertical bias */
			float TexBiasY;
		};

		/**
		 * @brief Creates a new instance
		 *
		 * @param tileSetPath   Relative path to the main tile set
		 * @param captionTileId  Tile used to render the level-preview caption thumbnail
		 * @param applyPalette   Whether to apply the tile set's palette to the live sprite palette
		 */
		TileMap(StringView tileSetPath, std::uint16_t captionTileId, bool applyPalette);
		~TileMap();

		/** @brief Returns `true` if all used tile sets are loaded */
		bool IsValid() const;

		/** @brief Sets an owner of tile map */
		void SetOwner(ITileMapOwner* owner);
		/** @brief Returns size of tile map in tiles */
		Vector2i GetSize() const;
		/** @brief Returns size of tile map in pixels */
		Vector2i GetLevelBounds() const;
		/** @brief Returns pit type */
		PitType GetPitType() const;
		/** @brief Sets pit type */
		void SetPitType(PitType value);

		void OnUpdate(float timeMult) override;
		/** @brief Called at the end of each frame */
		void OnEndFrame();
		bool OnDraw(RenderQueue& renderQueue) override;

		/** @brief Returns `true` if the mask of a tile on the main (sprite) layer is completely empty */
		bool IsTileEmpty(std::int32_t tx, std::int32_t ty);
		/** @brief Returns `true` if the tile on the main (sprite) layer can be destroyed by the player (read-only, no side effects) */
		bool IsTileDestructible(std::int32_t tx, std::int32_t ty);
		/** @brief Returns `true` if the destructible tile on the main (sprite) layer is already destroyed (shows its last destruction frame) */
		bool IsTileDestroyed(std::int32_t tx, std::int32_t ty);
		/** @brief Returns `true` if the tile on the main (sprite) layer is a one-way platform (passable from below) */
		bool IsTileOneWay(std::int32_t tx, std::int32_t ty);
		/**
		 * @brief Returns `true` if the tile on the main (sprite) layer is completely solid and always stays so
		 *
		 * Returns `false` for animated, one-way, destructible, collapsing and trigger tiles regardless of their
		 * current state, and for tiles outside of the level.
		 */
		bool IsTilePermanentlySolid(std::int32_t tx, std::int32_t ty);
		/** @brief Returns `true` if the given ~1/3 corner of the tile's collision mask is empty (cornerX/cornerY: -1 = left/top, +1 = right/bottom) */
		bool IsTileCornerEmpty(std::int32_t tx, std::int32_t ty, std::int32_t cornerX, std::int32_t cornerY);
		/** @brief Returns `true` if the tile's collision mask is neither fully empty nor fully filled (e.g., a slope or a thin solid band) */
		bool IsTilePartiallySolid(std::int32_t tx, std::int32_t ty);
		/** @brief Returns `true` if the main (sprite) layer draws the given pixel of the level, regardless of its mask */
		bool IsTilePixelDrawn(std::int32_t x, std::int32_t y);
		/** @brief Returns `true` if the tile on the main (sprite) layer is controlled by a trigger (toggled solid/empty by a trigger crate) */
		bool IsTileTrigger(std::int32_t tx, std::int32_t ty);
		/** @brief Returns `true` if the mask of tiles on the main (sprite) layer intersecting a given AABB is empty */
		bool IsTileEmpty(const AABBf& aabb, TileCollisionParams& params);
		/**
			@brief Returns `true` if the collision mask of the main (sprite) layer is empty at a single point

			Faster version of @ref IsTileEmpty() for very small objects, mainly debris, of which there can be hundreds
			after an enemy dies. It tests only one mask bit of one tile and ignores destructible and collapsing tile
			handling.
		*/
		bool IsTilePointEmpty(std::int32_t x, std::int32_t y, bool downwards);
		/** @brief Returns `true` if tiles on the main (sprite) layer intersecting a given AABB can be destroyed */
		bool CanBeDestroyed(const AABBf& aabb, TileCollisionParams& params);
		/** @brief Returns suspend state of a given position */
		SuspendType GetTileSuspendState(float x, float y);
		/**
			@brief Returns suspend state of the closest attachment point around a given position

			Searches the whole tolerance box around `[x, y]`, so vines and hooks only one tile wide aren't too hard to
			grab. The lowest reachable row is used, and the column closest to `[x, y]` in it. `snapOffset` receives
			the offset that aligns the given position with the attachment point.

			Either vertical tolerance can be negative to move that edge of the box past `y` to the other side.
		*/
		SuspendType GetTileSuspendState(float x, float y, float toleranceX, float toleranceUp, float toleranceDown, Vector2f& snapOffset);
		/** @brief Returns the frame of the destructible animation a given tile is at, -1 if it isn't destructible */
		std::int32_t GetDestructibleTileFrame(std::int32_t tx, std::int32_t ty) const;
		/** @brief Advances destructible animation of a given tile */
		bool AdvanceDestructibleTileAnimation(std::int32_t tx, std::int32_t ty, std::int32_t amount);

		/**
		 * @brief Adds an additional tile set as a continuation of the previous one
		 *
		 * With @p trueColorPalette, 8-bit tiles are drawn as true color tiles in its 256 colors (see
		 * @ref ContentResolver::RequestTileSet()).
		 */
		void AddTileSet(StringView tileSetPath, std::uint16_t offset, std::uint16_t count, const std::uint8_t* paletteRemapping = nullptr,
			const std::uint32_t* trueColorPalette = nullptr);
		/** @brief Adds an additional tile set from a stream (e.g., stored in the level) as a continuation of the previous one */
		void AddTileSet(Stream& s, StringView name, std::uint16_t offset, std::uint16_t count, const std::uint8_t* paletteRemapping = nullptr);
		/**
		 * @brief Adds tiles of a tile set after all other tiles while the level is played
		 *
		 * Meant for scripts. Tiles from @p offset of the tile set get tile IDs from @ref GetLoadedTileCount() on. If
		 * they don't fit before the animated tiles, the animated tiles are moved behind them, as JJ2+ has room for
		 * 4096 tiles in any level. Returns `false` and adds nothing if there are more or the tile set can't be
		 * loaded.
		 *
		 * With @p trueColorPalette, 8-bit tiles are drawn as true color tiles in its 256 colors (see
		 * @ref ContentResolver::RequestTileSet()).
		 */
		bool AppendTileSet(StringView tileSetPath, std::uint16_t offset, std::uint16_t count, const std::uint8_t* paletteRemapping = nullptr,
			const std::uint32_t* trueColorPalette = nullptr);
		/**
		 * @brief Turns the empty tile IDs after the last tile set into real, transparent tiles, up to @p tileId
		 *
		 * JJ2+ has room for tiles there and scripts save images into them (see @ref GetLoadedTileCount()). Returns
		 * `false` if @p tileId isn't below 4096. Animated tiles are moved behind them as in @ref AppendTileSet().
		 */
		bool AppendBlankTiles(std::int32_t tileId);
		/**
		 * @brief Makes sure there are at least @p count tiles, transparent ones are added after the last tile set
		 *
		 * Unlike with @ref AppendBlankTiles(), the animated tiles stay where they are, so the tiles have to fit before
		 * them, `false` is returned if they don't. The level editor shows tiles this way that the level gets while it's
		 * edited, without loading it again.
		 */
		bool EnsureTileCount(std::int32_t count, bool indexed);
		/**
		 * @brief Moves the animated tiles so their tile IDs start at @p firstId, which can only be higher than where they are
		 *
		 * Tiles of all layers follow them. Returns `false` if there aren't enough tile IDs. The level editor makes room this
		 * way for tiles it only shows for a while, the level itself stays as it is.
		 */
		bool MoveAnimatedTiles(std::int32_t firstId);
		/** @brief Reads the next layer of a level (its description and tiles) and adds it */
		void LoadLayer(Formats::LevelReader& reader);
		/**
		 * @brief Adds an empty, hidden layer after the others, returns its index or `-1` if there's not enough memory
		 *
		 * Meant for scripts, tiles are written with @ref SetTile(). Only layers drawn tile by tile are supported (see
		 * @ref LayerDescription::IsSpriteLayerRenderer()). Others (textured background, x-ray, blur, reflection) are
		 * drawn as ordinary tiles, because only layers of the level can use them.
		 */
		std::int32_t AddLayer(Vector2i size, const LayerDescription& description);
		/** @brief Replaces a layer added by @ref AddLayer() with an empty, hidden one */
		bool ResetLayer(std::int32_t layerIndex, Vector2i size, const LayerDescription& description);
		/** @brief Returns `true` if there was not enough memory to load the layers (the level can't be played) */
		bool HasLoadFailed() const { return _loadFailed; }
		/**
		 * @brief Sets animated tiles of the level
		 *
		 * Tile IDs from @p animatedTilesOffset up refer to them in the given order. An animated tile without frames
		 * shows the empty tile, so the next ones keep their IDs.
		 */
		void SetAnimatedTiles(std::uint16_t animatedTilesOffset, ArrayView<const Formats::AnimatedTileRecord> animatedTiles);
		/** @brief Draws the textured background of the level again after its tiles changed */
		void InvalidateTexturedBackground();
		/** @brief Returns the number of animated tiles */
		std::int32_t GetAnimatedTileCount() const {
			return std::int32_t(_animatedTiles.size());
		}
		/** @brief Changes timing and frames of an animated tile, it continues from its current position */
		void SetAnimatedTile(std::int32_t index, const Formats::AnimatedTileRecord& animatedTile);
		/**
		 * @brief Creates a layer tile from a tile of a level file
		 *
		 * The flags contain flips in the low nibble and a modifier in the high one (see @ref Formats::TileRecord).
		 */
		static LayerTile MakeLayerTile(std::uint8_t fileFlags, std::uint16_t tileId);
		/** @brief Sets tile event flags */
		void SetTileEventFlags(std::int32_t x, std::int32_t y, EventType tileEvent, std::uint8_t* tileParams);
		/** @brief Overrides the diffuse texture of the specified tile */
		bool OverrideTileDiffuse(std::int32_t tileId, StaticArrayView<TileSet::PaddedTileSize * TileSet::PaddedTileSize, std::uint32_t> tileDiffuse);
		/**
		 * @brief Returns `true` if the tileset containing the given tile stores indexed (palette) diffuse
		 *
		 * If so, an overridden tile must contain palette indices (red channel) instead of baked colors.
		 */
		bool IsTileSetIndexed(std::int32_t tileId);
		/** @brief Overrides the collision mask of the specified tile */
		bool OverrideTileMask(std::int32_t tileId, StaticArrayView<TileSet::DefaultTileSize * TileSet::DefaultTileSize, const std::uint8_t> tileMask);

		/** @brief Returns a caption tile */
		StaticArrayView<TileSet::DefaultTileSize * TileSet::DefaultTileSize, Color> GetCaptionTile() const {
			// The tileset can be missing after a failed repack (see PruneTilesetAtlas()), callers already handle the
			// empty view
			if (_tileSets.empty() || _tileSets[0].Data == nullptr) {
				return {};
			}
			return _tileSets[0].Data->GetCaptionTile();
		}

		/** @brief Returns relative paths of all used tile sets, or only of those the level file names with @p ofLevelOnly */
		Array<StringView> GetUsedTileSetPaths(bool ofLevelOnly = false) const;

		/** @{ @name Debris budget */

		/**
			@brief Maximum number of live debris particles, or `0` if unlimited

			Besides 100 bytes in @ref _debrisList, a visible particle needs a pooled @ref RenderCommand (~840 bytes on
			the Dreamcast, see @ref RentRenderCommand()) and instance uniforms in two other pools, all of which grow
			to their peak usage. That's roughly 1.3 KB per particle, and one boss death creates over a thousand of
			them, more than the free heap of the consoles. Desktop has enough memory, so it's unlimited there.
		*/
#if defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_GAMECUBE) || \
		defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_AMIGAOS) || defined(DEATH_TARGET_DOS) || defined(DEATH_TARGET_XBOX)
		static constexpr std::int32_t MaxDebrisCount = 448;
#elif defined(DEATH_TARGET_N64)
		// Half of the other consoles, because 8 MB of RDRAM is half the heap of the smallest of them
		static constexpr std::int32_t MaxDebrisCount = 224;
#else
		static constexpr std::int32_t MaxDebrisCount = 0;
#endif
		/**
			@brief Maximum number of live debris particles used by weather, or `0` if unlimited

			Weather creates particles every frame and they live for about 3 seconds, so there are `intensity * ~190`
			of them. Without this limit, weather would use up @ref MaxDebrisCount and leave nothing for death bursts,
			which are more important.
		*/
#if defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_GAMECUBE) || \
		defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_AMIGAOS) || defined(DEATH_TARGET_DOS) || defined(DEATH_TARGET_XBOX)
		static constexpr std::int32_t MaxWeatherDebrisCount = 128;
#elif defined(DEATH_TARGET_N64)
		// Half of the others, see MaxDebrisCount
		static constexpr std::int32_t MaxWeatherDebrisCount = 64;
#else
		static constexpr std::int32_t MaxWeatherDebrisCount = 0;
#endif
		/**
			@brief Rounding step of the depth of weather particles

			The depth depends on the particle size, so almost every particle would have its own depth and couldn't be
			batched with others. With only a few levels, the whole weather takes a few draws. Used on consoles that
			limit their particles (see @ref MaxWeatherDebrisCount), on the PSP and on the Xbox 360.
		*/
#if defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_GAMECUBE) || \
		defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_AMIGAOS) || defined(DEATH_TARGET_DOS) || defined(DEATH_TARGET_XBOX) || defined(DEATH_TARGET_XBOX360)
		static constexpr std::int32_t WeatherDepthStep = 40;
#else
		static constexpr std::int32_t WeatherDepthStep = 1;
#endif
		/**
			@brief Whether snowflakes rotate as they fall

			Disabled on the Nintendo 64: a rotated particle is two triangles instead of one rectangle, which costs
			about 4 times more, and the rotation of a few pixels isn't visible.
		*/
#if defined(DEATH_TARGET_N64)
		static constexpr bool WeatherDebrisSpins = false;
#else
		static constexpr bool WeatherDebrisSpins = true;
#endif
		/**
			@brief Maximum number of particles created by one @ref CreateParticleDebris(), or `0` if unlimited

			The sprite frame is split in fixed steps, so the count grows with its area, up to 1131 particles for
			Devan's demon form (154x115). To stay under the limit, the step is increased, so the particles are bigger
			but still cover the whole sprite (see @ref GetParticleDebrisStep()).
		*/
#if defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_GAMECUBE) || \
		defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_AMIGAOS) || defined(DEATH_TARGET_DOS) || defined(DEATH_TARGET_XBOX)
		static constexpr std::int32_t MaxParticleDebrisPerBurst = 256;
#elif defined(DEATH_TARGET_N64)
		// Half of the others, see MaxDebrisCount
		static constexpr std::int32_t MaxParticleDebrisPerBurst = 128;
#else
		static constexpr std::int32_t MaxParticleDebrisPerBurst = 0;
#endif

		/** @brief Returns number of live debris particles */
		std::int32_t GetDebrisCount() const {
			return (std::int32_t)_debrisList.size();
		}
		/**
		 * @brief Returns the step used to split a sprite frame of a given size into particles
		 *
		 * It's `debrisSize + 1` (particle size and one pixel gap), or more if @ref MaxParticleDebrisPerBurst would be
		 * exceeded. The particle size is then the returned step minus one.
		 */
		static std::int32_t GetParticleDebrisStep(std::int32_t debrisSize, std::int32_t frameWidth, std::int32_t frameHeight);

		/** @} */

		/**
		 * @brief Creates a generic debris
		 *
		 * All methods creating debris respect @ref PreferencesCache::Particles: nothing is created if particles are
		 * disabled, and bursts (@ref CreateParticleDebris(), @ref CreateSpriteDebris()) are halved at low quality.
		 * The limits above are applied on top of that.
		 */
		void CreateDebris(const DestructibleDebris& debris);
		/** @brief Creates a tile debris */
		void CreateTileDebris(std::int32_t tileId, std::int32_t x, std::int32_t y);
		/** @brief Creates a particle debris from a sprite frame, an indexed one is drawn with the palette row @p paletteOffset */
		void CreateParticleDebris(const GenericGraphicResource* base, std::int32_t paletteOffset, Vector3f pos, Vector2f force, std::int32_t currentFrame, bool isFacingLeft);
		/**
		 * @brief Creates a sprite debris
		 *
		 * Pieces bouncing off a solid tile keep @p elasticity of their speed (see
		 * @ref DestructibleDebris::Elasticity). With @p vanishAtRest, they fade out instead of staying on the ground
		 * (see @ref DebrisFlags::VanishAtRest).
		 */
		void CreateSpriteDebris(const GraphicResource* res, Vector3f pos, std::int32_t count, float elasticity = 0.8f, bool vanishAtRest = false);

		/** @brief Returns state of a given trigger */
		bool GetTrigger(std::uint8_t triggerId);
		/** @brief Sets state of a given trigger */
		void SetTrigger(std::uint8_t triggerId, bool newState);
		/** @brief Turns a trigger tile of the sprite layer into an ordinary one in its current state, the caller has to switch it from then on */
		void ClearTileTrigger(std::int32_t x, std::int32_t y);
		/** @brief Returns the tile of the sprite layer as placed in the level (e.g., the animated tile of a scenery or trigger), packed as in @ref GetTile() */
		std::uint16_t GetPlacedTile(std::int32_t x, std::int32_t y) const;
		/** @brief Returns the tile a trigger tile shows for a given trigger state (second frame if animated, otherwise none), packed as in @ref GetTile() */
		std::uint16_t GetTriggeredTile(std::uint16_t tileValue, bool triggerOn) const;

		/** @brief Returns number of layers */
		std::int32_t GetLayerCount() const {
			return (std::int32_t)_layers.size();
		}
		/** @brief Returns the options of how the tile map is shown */
		const TileMapViewOptions& GetViewOptions() const {
			return _viewOptions;
		}
		/** @brief Sets the options of how the tile map is shown, the defaults show it as in the game */
		void SetViewOptions(const TileMapViewOptions& options) {
			_viewOptions = options;
		}
		/** @brief Returns size of a given layer in tiles, or an empty vector if the layer doesn't exist */
		Vector2i GetLayerSize(std::int32_t layerIndex) const;
		/**
		 * @brief Returns the tile at the given coordinates on a given layer as a packed value
		 *
		 * The low 12 bits are the tile index (see @ref TileIndexMask), combined with @ref TileFlagFlipX,
		 * @ref TileFlagFlipY and @ref TileFlagAnimated. Returns `0` if the layer or coordinates are out of range.
		 */
		std::uint16_t GetTile(std::int32_t layerIndex, std::int32_t x, std::int32_t y) const;
		/**
		 * @brief Sets the tile at the given coordinates on a given layer from a packed value
		 *
		 * The value is packed as in @ref GetTile(). Other state of the tile (transparency, collision flags) is
		 * preserved. Returns `false` if out of range.
		 */
		bool SetTile(std::int32_t layerIndex, std::int32_t x, std::int32_t y, std::uint16_t tileValue);
		/**
		 * @brief Sets transparency and heat effect of all placed tiles with a given ID that isn't animated
		 *
		 * Tile types of the original game also apply to all tiles with the same ID (see
		 * @ref Formats::TileRecord::ModifierMask).
		 */
		void SetTileModifier(std::int32_t tileId, std::uint8_t alpha, bool heat);

		/** @brief Returns the renderer type of a given layer, or @ref LayerRendererType::Default if the layer doesn't exist */
		LayerRendererType GetLayerRendererType(std::int32_t layerIndex) const;
		/**
			@brief Changes the renderer type of a given layer

			Meant for tools such as an editor. @ref LayerRendererType::XRay, @ref LayerRendererType::BlurBehind and
			@ref LayerRendererType::Reflection can need additional render passes, the owner is then notified (see
			@ref ITileMapOwner::OnLayerEffectsChanged()). If the backend can't show them, they are reduced as when a
			level is loaded, which is irreversible for x-ray layers. Returns `false` if the layer doesn't exist or is
			the sprite layer.
		*/
		bool SetLayerRendererType(std::int32_t layerIndex, LayerRendererType type);

		/** @brief Creates a layer description from a layer of a level file */
		static LayerDescription MakeLayerDescription(const Formats::LayerRecord& record);
		/**
		 * @brief Replaces a tile of a layer as if it was loaded from the level file
		 *
		 * Meant for the level editor. Unlike @ref SetTile(), nothing of the replaced tile is kept, neither its state
		 * nor changes made by events of the level. Returns `false` if out of range.
		 */
		bool ReplaceLayerTile(std::int32_t layerIndex, std::int32_t x, std::int32_t y, const LayerTile& tile);
		/** @brief Returns the description of a layer, or `nullptr` if the layer doesn't exist */
		const LayerDescription* GetLayerDescription(std::int32_t layerIndex) const;
		/**
		 * @brief Changes how a layer is placed and drawn, and whether it's visible
		 *
		 * Meant for the level editor. The renderer type is changed as by @ref SetLayerRendererType(). If a layer
		 * becomes @ref LayerRendererType::Sky, @ref LayerRendererType::Tunnel, @ref LayerRendererType::Cylinder or
		 * @ref LayerRendererType::Reflection, the viewport has to be initialized again. The description of the sprite
		 * layer can't be changed, only how it's drawn by @ref SetSpriteLayerRenderer(). Returns `false` if the layer
		 * doesn't exist.
		 */
		bool SetLayerDescription(std::int32_t layerIndex, const LayerDescription& description, bool visible);
		/**
		 * @brief Sets own texture of a textured layer, which replaces the tiles at its top left
		 *
		 * @p pixels are @ref Formats::LayerPropertiesChunk::TextureSize ×
		 * @ref Formats::LayerPropertiesChunk::TextureSize palette indices row by row. They stay indexed, so the
		 * texture follows the palette as tiles do. If empty, the tiles are used again. The texture is drawn in its
		 * own size if set before the viewport is initialized, as when the level is loaded. Returns `false` if the
		 * layer doesn't exist or the pixels have a different size.
		 */
		bool SetLayerTexture(std::int32_t layerIndex, ArrayView<const std::uint8_t> pixels);
		/** @brief Returns own texture of a layer (see @ref SetLayerTexture()), empty if it has none or the layer doesn't exist */
		ArrayView<const std::uint8_t> GetLayerTexture(std::int32_t layerIndex) const {
			return (layerIndex >= 0 && layerIndex < (std::int32_t)_layers.size() ? ArrayView<const std::uint8_t>(_layers[layerIndex].TexturePixels) : nullptr);
		}
		/**
		 * @brief Changes how the sprite layer is drawn, its placement stays the same
		 *
		 * Only renderer types supported by the sprite layer are used (see
		 * @ref LayerDescription::IsSpriteLayerRenderer()), with any other type it's drawn as ordinary tiles. The
		 * color has the same meaning as for other layers. Used by the loader (from
		 * @ref Formats::LayerPropertiesChunk) and by the level editor. Returns `false` if there's no sprite layer.
		 */
		bool SetSpriteLayerRenderer(LayerRendererType type, const Vector4f& color);
		/**
		 * @brief Sets additional palettes of the level, used by layers of @ref LayerRendererType::PaletteMapping
		 *
		 * Each one has 256 colors packed as `0xAABBGGRR`, index 0 is always transparent.
		 */
		void SetAdditionalPalettes(ArrayView<const Formats::PaletteRecord> palettes);
		/** @brief Returns number of additional palettes of the level */
		std::int32_t GetAdditionalPaletteCount() const;
		/** @brief Returns index of an additional palette of the level by its name, or -1 if there's none */
		std::int32_t FindAdditionalPalette(StringView name) const;
		/**
		 * @brief Sets a palette made by a script, used by layers of @ref LayerRendererType::PaletteMapping
		 *
		 * It has 256 colors packed as `0xAABBGGRR` and takes the place of the additional palette of the same index.
		 */
		void SetMappingPalette(std::uint8_t index, const std::uint32_t* colors);
		/** @brief Returns colors of a palette of @ref LayerRendererType::PaletteMapping, or `nullptr` if there's none */
		const std::uint32_t* GetMappingPalette(std::uint8_t index) const;
		/**
		 * @brief Changes the order of layers, they keep all their state
		 *
		 * Meant for the level editor. @p order contains the old index of a layer for each new index, and has to
		 * contain every index exactly once, otherwise nothing is changed and `false` is returned. Depths of the
		 * layers stay the same.
		 */
		bool ReorderLayers(ArrayView<const std::int32_t> order);
		/** @brief Returns `true` if a layer is visible */
		bool IsLayerVisible(std::int32_t layerIndex) const;
		/** @brief Returns the name of a layer (see @ref TileMapLayer::Name), empty if it has none or the layer doesn't exist */
		StringView GetLayerName(std::int32_t layerIndex) const;
		/** @brief Returns the number of a layer in the original game (see @ref TileMapLayer::OriginalNumber), 0 if it has none */
		std::uint8_t GetLayerOriginalNumber(std::int32_t layerIndex) const;
		/** @brief Returns the depth of the nearest visible layer in front of a layer, `0` if there is none */
		std::uint16_t GetDepthInFrontOfLayer(std::int32_t layerIndex) const;
		/** @brief Sets the name of a layer and its number in the original game, both are used only by scripts */
		void SetLayerIdentity(std::int32_t layerIndex, StringView name, std::uint8_t originalNumber);
		/**
		 * @brief Returns the texture and texture coordinates used to draw a tile
		 *
		 * The tile ID is the same as in the level file, an animated tile is resolved to its current frame. The
		 * texture coordinates have the layout used by sprite shaders (horizontal scale and offset, then vertical). An
		 * indexed texture contains palette indices, which are recolored by the first palette. Returns `false` if the
		 * tile doesn't exist.
		 */
		bool GetTileQuad(std::int32_t tileId, LayerTileFlags flags, Texture*& texture, Vector4f& texCoords, bool& indexed);
		/**
		 * @brief Returns the texture and texture coordinates used to draw a tile of the tile sets
		 *
		 * Same as @ref GetTileQuad(), but the tile ID always counts tiles of the default tile set and then the extra
		 * ones, even past the first animated tile. A tile the level can't address yet is then drawn as itself, never
		 * as an animated tile. Returns `false` if no tile set has the tile.
		 */
		bool GetStaticTileQuad(std::int32_t tileId, LayerTileFlags flags, Texture*& texture, Vector4f& texCoords, bool& indexed);
		/**
		 * @brief Returns the position of tile (0, 0) of a layer in the level, for a view with a given center and size
		 *
		 * The current view options are applied. A position in the level then lies on the tile
		 * @cpp (position - origin) / 32 @ce of the layer, repeated if the layer repeats.
		 */
		Vector2f GetLayerOrigin(std::int32_t layerIndex, Vector2f viewCenter, Vector2f viewSize) const;
		/** @brief Returns the position of tile (0, 0) of a layer in the level for a view as in the game, regardless of the view options */
		Vector2f GetGameplayLayerOrigin(std::int32_t layerIndex, const Rectf& view) const;
		/** @brief Returns the number of tile sets, including the default one */
		std::int32_t GetTileSetCount() const;
		/** @brief Returns the number of tiles used from a tile set */
		std::int32_t GetTileSetTileCount(std::int32_t index) const;
		/** @brief Returns the number of tiles of all tile sets, which is also the first tile ID of animated tiles */
		std::int32_t GetStaticTileCount() const {
			return std::int32_t(_animatedTilesOffset);
		}
		/** @brief Returns the number of tiles provided by the tile sets, IDs from it up to @ref GetStaticTileCount() are empty tiles */
		std::int32_t GetLoadedTileCount() const;
		/** @brief Returns the tile currently shown by an animated tile, or the tile itself if it isn't animated */
		std::int32_t ResolveStaticTileId(std::int32_t tileId) const;
		/** @brief Returns the packed collision mask of a tile that isn't animated (@ref TileSet::MaskBytesPerTile bytes), or `nullptr` */
		const std::uint8_t* GetStaticTileMask(std::int32_t tileId);

#if defined(TILEMAP_LAYER_EFFECTS) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Returns `true` if any layer is a @ref LayerRendererType::XRay layer */
		bool HasXRayLayers() const;
		/** @brief Returns `true` if any layer is a @ref LayerRendererType::BlurBehind layer */
		bool HasBlurBehindLayers() const;
		/** @brief Returns `true` if a @ref LayerRendererType::BlurBehind layer has a reflecting or displacing tile, which needs a sharp copy of the scene behind it */
		bool BlurBehindLayersNeedSharpCopy();
		/** @brief Returns `true` if any layer is a @ref LayerRendererType::Reflection layer, which needs a sharp copy of the scene behind it */
		bool HasReflectionLayers() const;
		/** @brief Returns `true` if a sharp copy of the scene behind is needed by a keyed layer (see @ref LayerBlend::ChromaKey), a translucent textured layer or keyed sprites (see @ref RequestKeyedSprites()) */
		bool HasChromaKeyLayers() const;
		/** @brief Notifies the owner (only once) that keyed sprites need a sharp copy of the scene behind them from now on */
		void RequestKeyedSprites();
#endif

		/** @brief Creates a checkpoint for eventual rollback */
		void CreateCheckpointForRollback();
		/** @brief Rolls back to the last checkpoint, @p keepsSetTiles leaves the tiles changed by @ref SetTile() as they are */
		void RollbackToCheckpoint(bool keepsSetTiles = false);

		/**
		 * @brief Initializes tile map state from a stream
		 *
		 * Returns `false` and changes nothing if the state belongs to a sprite layer of a different size (e.g., the
		 * level was changed since). The rest of the state in the stream can't be read then either.
		 */
		bool InitializeFromStream(Stream& src);
		/** @brief Serializes tile map state to a stream */
		void SerializeResumableToStream(Stream& dest, bool fromCheckpoint = false);
		/** @brief Restores complete live state of the sprite layer (including the last checkpoint) from a snapshot */
		bool InitializeSnapshotFromStream(Stream& src);
		/** @brief Serializes complete live state of the sprite layer (including the last checkpoint) to a snapshot */
		void SerializeSnapshotToStream(Stream& dest);

		/**
			@brief Repacks the tileset's atlas to contain only tiles used by the level

			Called after layers, animated tiles and events are loaded, because the used tiles aren't known before
			that. Does nothing if the platform can hold the whole atlas.
		*/
		void PruneTilesetAtlas();

		/** @brief Called when the viewport needs to be initialized (e.g., when the resolution is changed) */
		void OnInitializeViewport();

	private:
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Doxygen 1.12.0 outputs also private structs/unions even if it shouldn't
		struct TileSetPart {
			std::unique_ptr<TileSet> Data;
			std::int32_t Offset;
			std::int32_t Count;
			// First mesh slot of the texture chunks in its atlas, see _meshSlots
			std::int32_t MeshSlotBase = 0;
			// Stored in the level itself, so its name isn't a file in "Tilesets/"
			bool Embedded = false;
			// Added by a script while the level is played, the level file doesn't name it
			bool AddedByScript = false;
			// Maps 256 colors of the file to the palette of the level, `nullptr` if they're the same
			std::unique_ptr<std::uint8_t[]> PaletteRemapping;
			// 256 colors used to draw 8-bit tiles as true color, `nullptr` if they follow the palette of the level
			std::unique_ptr<std::uint32_t[]> TrueColorPalette;
		};

		// Sprite-layer tile as it was at the last checkpoint. Only tiles that can change are saved: destructible ones
		// (shot, collapsing or controlled by a trigger) and those overwritten by scripts with SetTile(). A copy of
		// the whole layer would take megabytes on a large level.
		//
		// The list is sorted by index, so only the first saved value of each tile is kept (the one from the
		// checkpoint), and SerializeResumableToStream() can merge it with the live layer.
		struct RollbackTile {
			std::uint32_t TileIndex;
			LayerTile Tile;
		};

		// Renders tiles at the top left of a layer (or its own texture) into a texture. With `drawsIndices`, indexed
		// tiles are rendered as palette indices instead of colors, needed by ripples of a reflection. With `source`,
		// tiles of that area of the layer are rendered instead, never its own texture.
		class TexturedBackgroundPass : public SceneNode
		{
			friend class TileMap;

		public:
			// With `withAlpha`, the texture stays transparent where the tiles are, needed by a tile menu
			TexturedBackgroundPass(TileMap* owner, std::int32_t layerIndex, bool drawsIndices, const Recti& source = {}, bool withAlpha = false)
				: _owner(owner), _layerIndex(layerIndex), _source(source), _imageRevision(0), _drawsIndices(drawsIndices), _withAlpha(withAlpha),
					_alreadyRendered(false)
			{
			}
			~TexturedBackgroundPass() override;

			void Initialize();
			// Draws the texture again after the tiles changed, returns `false` if it needs a pass of a different size
			bool Invalidate();

			bool OnDraw(RenderQueue& renderQueue) override;

		private:
			TileMap* _owner;
			std::int32_t _layerIndex;
			Recti _source;
			std::unique_ptr<Texture> _target;
			std::unique_ptr<Viewport> _view;
			std::unique_ptr<Camera> _camera;
			SmallVector<std::unique_ptr<RenderCommand>, 0> _renderCommands;
			// Own texture of the layer (still indexed), and the revision of the pixels it was created from
			std::unique_ptr<Texture> _image;
			std::uint32_t _imageRevision;
			bool _drawsIndices;
			bool _withAlpha;
			bool _alreadyRendered;

			// Returns the size of the rendered texture
			Vector2i GetTargetSize() const;
		};
#endif

		ITileMapOwner* _owner;
		// Layers loaded from the level come first, see TileMapLayer::ChangedTiles
		std::int32_t _loadedLayerCount;
		bool _loadFailed = false;
		TileMapViewOptions _viewOptions;
		// Images drawn in place of the current layer (see TileMapViewOptions::LayerOverride), and its areas still
		// drawn as tiles
		SmallVector<TileMapLayerImage, 0> _layerImages;
		SmallVector<Recti, 0> _layerTileAreas;
		PitType _pitType;

		// What every collision test starts with is kept together
		std::int32_t _sprLayerIndex;
		std::uint32_t _animatedTilesOffset;
		SmallVector<TileMapLayer, 0> _layers;
		SmallVector<TileSetPart, 2> _tileSets;
		SmallVector<RollbackTile, 0> _sprLayerForRollback;
		/// Whether a checkpoint was ever taken. @ref _sprLayerForRollback can't tell, it's empty (but valid) if the
		/// level has no destructible tile.
		bool _hasRollbackCheckpoint;
		SmallVector<AnimatedTile, 0> _animatedTiles;
		// For each animation of the level, the one derived from it for x-ray layers (see GetXRayUnmaskedAnimation()),
		// or `0` if there's none. Empty until the first one is derived.
		SmallVector<std::int32_t, 0> _xrayUnmaskedAnims;
		SmallVector<Vector2i, 0> _activeCollapsingTiles;
		// Number of frames each frame of a collapse animation is shown for, only for collapsing tiles
		struct CollapseFramePeriod {
			std::int32_t TileIndex;
			std::uint8_t Frames;
		};
		SmallVector<CollapseFramePeriod, 0> _collapseFramePeriods;
		// Used if a collapsing tile has no FPS, equals 8 ticks of the original game
		static constexpr std::uint8_t DefaultCollapseFramePeriod = 7;
		float _collapsingTimer;
		// Kept so the atlas can be repacked once the used tiles are known (see PruneTilesetAtlas())
		String _tileSetPath;
		std::uint16_t _captionTileId;
		// Whether the level overrode graphics or mask of any tile. Such an atlas must not be repacked, or the
		// overrides would be lost.
		bool _tilesOverridden;
		// Whether the main tileset was loaded without its atlas (masks only), which is built later (see
		// PruneTilesetAtlas())
		bool _diffuseDeferred;
		BitArray _triggerState;
		BitArray _triggerStateForRollback;

		/// Cached instance-block uniforms of one pooled per-tile render command
		struct TileCommandUniforms
		{
			RHI::UniformCache* TexRect = nullptr;
			RHI::UniformCache* SpriteSize = nullptr;
			RHI::UniformCache* Color = nullptr;
			RHI::UniformCache* PaletteOffset = nullptr;
		};

		SmallVector<DestructibleDebris, 0> _debrisList;
		SmallVector<std::unique_ptr<RenderCommand>, 0> _renderCommands;
		/// Uniforms of the pooled command at the same index. Finding them by name needs a linear scan, which used to
		/// take most of the time with one command per tile, so it's done only when the shader of the command changes
		/// (see @ref RentRenderCommand).
		SmallVector<TileCommandUniforms, 0> _renderCommandUniforms;
		std::int32_t _renderCommandsCount;
		/// Highest number of commands rented in one frame since the pool was last trimmed, and how many frames ago
		/// that was. Used only on consoles with limited memory (see @ref OnEndFrame()).
		std::int32_t _renderCommandsPeak;
		std::int32_t _renderCommandsPeakAge;
		/// Row of the shared palette used by layers whose renderer needs its own palette (given by the type and its
		/// parameter)
		struct LayerPaletteRow
		{
			std::int32_t PaletteOffset;
			std::uint32_t LastUsedFrame;
			LayerRendererType Type;
			std::uint8_t Param;
			bool Premultiplied;
		};
		SmallVector<LayerPaletteRow, 0> _layerPaletteRows;
		/// Additional palettes of the level, see LayerRendererType::PaletteMapping
		SmallVector<std::unique_ptr<std::uint32_t[]>, 0> _additionalPalettes;
		SmallVector<String, 0> _additionalPaletteNames;
		/// Palettes made by a script by the same indices, `nullptr` for those it didn't make
		SmallVector<std::unique_ptr<std::uint32_t[]>, 0> _mappingPalettes;

#if defined(TILEMAP_USE_SINGLE_DRAW)
		// Per-frame pools for merged meshes, used instead of one command per tile and particle. Each drawn layer and
		// debris group has its own vertex buffer. It's split into chunks that fit the shared array buffer (64 KB),
		// with one command per chunk (usually just one). Both pools grow on demand and reset in OnEndFrame().
		//
		// Commands point to the buffers until the render queue is flushed, so a buffer is never reused within a
		// frame, not even for another viewport.
		SmallVector<SmallVector<float, 0>, 0> _meshVertices;
		SmallVector<std::unique_ptr<RenderCommand>, 0> _meshCommands;

		/// One texture chunk of a tile set atlas. Chunks of all tile sets are numbered one after another, starting at
		/// @ref TileSetPart::MeshSlotBase of each set. A layer mesh has one vertex buffer for each slot it uses.
		struct MeshSlot
		{
			TileSet* Set;
			std::int32_t Chunk;

			Texture* GetTexture() const {
				return Set->TextureDiffuse[Chunk].get();
			}
		};
		SmallVector<MeshSlot, 8> _meshSlots;

		std::int32_t _meshVerticesCount = 0;
		std::int32_t _meshCommandCount = 0;
		/// Highest number of vertex buffers rented in one frame since the pool was last trimmed. It's trimmed
		/// together with the command pool, so they share the age counter (see @ref OnEndFrame()).
		std::int32_t _meshVerticesPeak = 0;

		/// Batch of debris quads that have everything outside the vertex stream in common, so they can share a single
		/// draw. A death burst is usually just one group (one sprite at one depth).
		struct DebrisMeshGroup
		{
			Texture* DiffuseTexture;
			std::int32_t PaletteOffset;
			std::uint16_t Depth;
			bool AdditiveBlending;
			std::int32_t VerticesIndex;
		};

		SmallVector<DebrisMeshGroup, 4> _debrisMeshGroups;

#	if defined(TILEMAP_DEBRIS_RECORDS)
		/// Records of particles that share a draw (see @ref DebrisMeshGroup), rebuilt by every @ref UpdateDebris().
		/// Empty groups keep their buffer for reuse.
		struct DebrisRecordGroup
		{
			Texture* DiffuseTexture;
			std::int32_t PaletteOffset;
			std::uint16_t Depth;
			bool AdditiveBlending;
			SmallVector<float, 0> Records;
		};

		SmallVector<DebrisRecordGroup, 0> _debrisRecordGroups;
#	endif

#	if defined(TILEMAP_GROUP_MESH_BY_TILE)
		/// Visible tile of the current layer, held back until the layer can be emitted grouped by atlas slot (see
		/// @ref DrawLayer()). It has everything needed for `RHI::RDP::TileRecord` and the grouping key, so the texel
		/// position (two integer divisions) isn't computed again.
		struct MeshTileEntry
		{
			std::uint16_t TexX, TexY;	//< Top-left texel of the tile in its atlas chunk
			std::uint8_t Alpha;			//< The tile's own alpha (LayerTile::Alpha)
			std::uint8_t Flags;			//< `RHI::RDP::TileRecord::FlipX` / `FlipY`
			std::uint16_t Slot;			//< Packed atlas slot the tile samples, the grouping key
			std::uint16_t Chunk;		//< Atlas chunk (texture) that slot lives in
			std::uint16_t Xo, Yo;		//< Cell of the layer's window the tile sits in (see LayerMeshCache)
			std::int32_t LayoutIndex;	//< Index of the tile in the layer's layout
			bool Animated;				//< An animated tile: never cached, resolved every frame
		};

		/// Maximum number of tiles in a grouped layer, given by the type of @ref _meshTileOrder. Larger layers are
		/// emitted ungrouped, but a viewport usually shows only a few hundred tiles.
		constexpr static std::uint32_t MaxGroupedMeshTiles = 65535;

		/// Held-back tiles of the current layer, reused across layers and frames (a few KB at most)
		SmallVector<MeshTileEntry, 0> _meshTileEntries;
		/// Indices into @ref _meshTileEntries in grouped order, and counting-sort buckets used to create them
		SmallVector<std::uint16_t, 0> _meshTileOrder;
		SmallVector<std::uint16_t, 0> _meshTileBuckets;

		void EmitTileRuns(RenderQueue& renderQueue, const Texture& texture, bool indexed, std::int32_t x1i, std::int32_t y1i,
			const Vector4f& color, std::uint16_t depth, std::uint32_t firstEntry, std::uint32_t entryCount);
#	endif
#endif

		// Texture used by a textured layer or a reflection, or one of the two parts of the sprite layer used by a
		// tile menu (see LayerRendererType::TileMenu). Created only for layers that need it (see
		// UpdateTexturedLayers()).
		struct LayerPass {
			std::int32_t LayerIndex;
			Recti Source;
			bool DrawsIndices;
			bool WithAlpha;
			std::unique_ptr<TexturedBackgroundPass> Pass;
		};
		SmallVector<LayerPass, 0> _layerPasses;
		// Passes no layer needs anymore, kept until the end of the frame that may still use them (see OnEndFrame())
		SmallVector<std::unique_ptr<TexturedBackgroundPass>, 0> _retiredLayerPasses;
		// Revision of the sprite palette used by textured backgrounds, they're drawn again when it changes
		std::uint32_t _texturedPaletteRevision = 0;
		// Whether any layer is keyed (see HasChromaKeyLayers()). Textured layers are then neither dithered nor
		// filtered, because their colors have to stay exact (see UpdateTexturedLayers()).
		bool _hasKeyedLayers = false;
		// Last value assigned to TileMapLayer::TextureRevision
		std::uint32_t _lastTextureRevision = 0;
		// Whether the passes were already set up with the viewports. If a layer becomes the textured background
		// later, they have to be set up again (see UpdateTexturedLayers()).
		bool _viewportsInitialized = false;

#if defined(TILEMAP_OPAQUE_COVERAGE)
		/**
			@brief Screen cells covered by fully opaque tiles of the sprite layer in this frame

			Rebuilt by DrawLayer() for the sprite layer, which is therefore drawn first in OnDraw(). Layers behind it
			then skip every tile that lies completely on covered cells (see the note in DrawLayer()). There's one bit
			per cell with the size of a sprite-layer tile, a 640x480 view has 23x18 of them.
		*/
		struct OpaqueCoverage {
			static constexpr std::int32_t MaxCols = 32;
			static constexpr std::int32_t MaxRows = 24;
			std::int32_t OriginX, OriginY;		//< Screen position of cell (0, 0)
			std::int32_t Cols, Rows;
			std::uint16_t Depth;				//< Depth of the covering layer; only layers behind it are culled
			bool Valid;
			std::uint32_t RowBits[MaxRows];
		};
		OpaqueCoverage _opaqueCoverage = {};
#endif
#if defined(WITH_RHI_SOFTWARE) || defined(DEATH_TARGET_N64) || (defined(TILEMAP_OPAQUE_COVERAGE) && defined(WITH_ANGELSCRIPT))
		/// Whether all non-zero entries of the sprite palette are fully opaque, checked once per OnDraw() (see
		/// DrawLayer())
		bool _spritePaletteOpaque = true;
#endif

#if defined(DEATH_TARGET_N64)
		/// Incremented whenever the rebuilt coverage differs from the previous one, which invalidates caches of the
		/// culled layers
		std::uint32_t _coverageStamp = 0;

		/**
			@brief Static tiles of a layer's window, kept between frames

			The window changes only every 32 pixels of the layer's own scroll, so its quads are written once into a
			VBO owned by the layer, and then just drawn again with a new translation (see the note in DrawLayer()).
			Animated tiles are stored as cells and resolved every frame in the streaming path. A copy of the tile IDs
			is used to detect destroyed or triggered tiles.
		*/
		struct LayerMeshCache {
			struct AnimatedCell {
				std::uint16_t Xo, Yo;
				std::int32_t LayoutIndex;
			};
			struct Chunk {
				std::unique_ptr<RenderCommand> Command;
				std::uint32_t VboFloats = 0;			//< Capacity of the command's own VBO (written through a mapping)
				std::int32_t QuadCount = 0;
			};
			bool Valid = false;
			bool Covering = false, Culled = false, PaletteOpaque = true;
			std::int32_t TileAbsX = 0, TileAbsY = 0, Cols = 0, Rows = 0;
			std::int32_t CullShiftX = 0, CullShiftY = 0;
			std::uint32_t CoverageStamp = 0;
			std::uint32_t LayoutVersion = 0;		//< The layout's stamp (LayerLayout::GetVersion()) WindowIds were last checked against
			SmallVector<std::uint16_t, 0> WindowIds;
			SmallVector<AnimatedCell, 0> Animated;
			SmallVector<Chunk, 1> Chunks;
			OpaqueCoverage Coverage = {};
		};
		SmallVector<LayerMeshCache, 0> _layerMeshCaches;

		bool LayerMeshWindowUnchanged(const TileMapLayer& layer, const LayerMeshCache& cache, std::int32_t tileAbsX, std::int32_t tileAbsY,
			std::int32_t tileXs, std::int32_t tileYs) const;
		void BuildLayerMeshCache(LayerMeshCache& cache, TileSet& tileSet);
		void AddCachedLayerMesh(RenderQueue& renderQueue, LayerMeshCache& cache, std::int32_t x1i, std::int32_t y1i, const Vector4f& color, std::uint16_t depth);
		void PushAnimatedMeshEntries(const TileMapLayer& layer, const LayerMeshCache& cache, TileSet& tileSet);
#endif

#if defined(TILEMAP_CACHE_LAYER_WINDOW)
		/**
			@brief Static tiles of a layer's window in one viewport, kept between frames

			See the note above `TILEMAP_CACHE_LAYER_WINDOW`. Each viewport has its own cache, because splitscreen
			draws every layer once per viewport with a different window. Quads are relative to the window's origin, so
			they are just drawn again with a new translation. A copy of the tiles (ID, flags and alpha) is used to
			detect destroyed, triggered or script-placed tiles. Animated tiles are stored as cells and resolved every
			frame.
		*/
		struct LayerWindowCache {
			struct AnimatedCell {
				std::uint16_t Xo, Yo;
				std::int32_t LayoutIndex;
			};
			// Part of a chunk that fits into one draw, with its own VBO. A window seen from far away can have more
			// quads than one draw takes.
			struct Piece {
				std::unique_ptr<RenderCommand> Command;
				std::uint32_t CapacityQuads = 0;
				std::uint32_t QuadCount = 0;
			};
			// Quads of one mesh slot, see TileMap::MeshSlot
			struct Chunk {
				SmallVector<Piece, 1> Pieces;
				// Host copy the VBOs of all pieces are uploaded from. Kept as long as the VBOs, because without
				// buffer mapping a whole VBO is uploaded from it (see Geometry::CommitVertices()).
				SmallVector<float, 0> Vertices;
				const Texture* DiffuseTexture = nullptr;
				std::uint32_t QuadCount = 0;
			};
			const Viewport* Owner = nullptr;
			std::int32_t LayerIndex = -1;
			std::uint32_t LastUsedFrame = 0;
			bool Valid = false;
			bool Unaligned = false;
			bool RepeatX = false, RepeatY = false;
			const TileSet* TileSetData = nullptr;
			Vector2i LayoutSize;
			std::int32_t TileAbsX = 0, TileAbsY = 0, Cols = 0, Rows = 0;
			SmallVector<std::uint32_t, 0> Window;
			SmallVector<AnimatedCell, 0> Animated;
			SmallVector<Chunk, 1> Chunks;
		};
		SmallVector<std::unique_ptr<LayerWindowCache>, 0> _layerWindowCaches;
		/// Counts frames for @ref LayerWindowCache::LastUsedFrame, advanced in @ref OnEndFrame()
		std::uint32_t _layerWindowFrame = 0;

		/** @brief Returns the window cache of a layer for the current viewport, reuses one that is no longer drawn */
		LayerWindowCache& GetLayerWindowCache(std::int32_t layerIndex);
		/** @brief Returns `true` if the tiles in the window are the same as when the cache was built */
		bool LayerWindowUnchanged(const TileMapLayer& layer, const LayerWindowCache& cache, std::int32_t tileAbsY,
			std::int32_t tileXs, std::int32_t tileYs) const;
		/** @brief Uploads the window's quads collected in @ref LayerWindowCache::Chunk::Vertices, in pieces of one draw each */
		void UploadLayerWindowCache(LayerWindowCache& cache);
		/** @brief Appends current frames of the window's animated tiles to the streamed meshes of the mesh slots */
		void AppendAnimatedWindowTiles(const TileMapLayer& layer, const LayerWindowCache& cache,
			float originX, float originY, SmallVectorImpl<std::int32_t>& chunkVertices);

		/** @brief Packs everything that affects the appearance of a layer tile, for @ref LayerWindowCache::Window */
		static std::uint32_t PackWindowTile(const LayerTile& tile) {
			return std::uint32_t(tile.TileID) | (std::uint32_t(std::uint8_t(tile.Flags)) << 16) | (std::uint32_t(tile.Alpha) << 24);
		}
#endif

		// The layer is placed by `placementRect` (its parallax) and tiles covering `cullingRect` are drawn. Both are
		// the same unless the view options say otherwise (see TileMapViewOptions).
		void DrawLayer(RenderQueue& renderQueue, TileMapLayer& layer, const Rectf& cullingRect, const Rectf& placementRect, Vector2f viewCenter);
		// Draws a textured background, a tile menu or a reflection as a whole. Returns `false` if the layer should be
		// drawn as tiles instead, because its pass or texture isn't available. `layerOffsets` are its draw offsets.
		bool DrawTexturedLayer(RenderQueue& renderQueue, TileMapLayer& layer, const Rectf& cullingRect, const Rectf& placementRect,
			Vector2f viewCenter, Vector2f layerOffsets);
		// Draws images in place of the tiles of a layer (see TileMapViewOptions::LayerOverride), `layerOrigin` is the
		// position of its tile (0, 0) in the view. Returns `true` if there are any, tiles are then drawn only in
		// `_layerTileAreas`.
		bool DrawLayerImages(RenderQueue& renderQueue, const TileMapLayer& layer, LayerRendererType rendererType, const Vector4f& layerColor,
			const Rectf& cullingRect, Vector2f layerOrigin);
		// Returns the color of a tinted layer, its description has a palette index in red and the strength in alpha
		static Vector4f ResolveTintColor(const Vector4f& description);
		// Returns the palette offset used to draw a layer with a palette-shifted, alpha map or palette mapping
		// renderer, or 0 (the sprite palette) if nothing changes or no row is free. Layers that are screened or
		// multiplied are `premultiplied`, which needs a row even if nothing else changes.
		std::int32_t AcquireLayerPalette(LayerRendererType type, std::uint8_t param, bool premultiplied = false);
		// Releases palette rows not used by any layer in this or the previous frame, or all of them with `all`
		void ReleaseLayerPalettes(bool all);
		// With `keyed`, a textured background gets the translucent or keyed variant of its shader if there is one
		// (see LayerBlend). With `plus`, a sky or a tunnel gets the variant with the perspective of JJ2+ (see
		// LayerDescription::HasPlusPerspective()).
		RenderCommand* RentRenderCommand(LayerRendererType type, bool indexed = false, TileCommandUniforms** uniforms = nullptr, bool keyed = false,
			bool plus = false);
#if defined(TILEMAP_USE_SINGLE_DRAW)
		// Appends two triangles of one tile to a layer mesh (6 vertices, 8 floats each: position.xy, texcoords.xy,
		// color.rgba). The color is (1,1,1,alpha), the layer tint is applied by the instance color of the command.
		static void AppendTileQuad(SmallVector<float, 0>& vertices, float x, float y, float size,
			float texScaleX, float texBiasX, float texScaleY, float texBiasY, float alpha);
		// Appends two triangles of one particle in the same layout, its rotation, scale and frame offset are already
		// applied to the corners
		static void AppendDebrisQuad(SmallVector<float, 0>& vertices, const DestructibleDebris& debris);
#	if defined(TILEMAP_DEBRIS_RECORDS)
		// Works out what never changes in the packed record of a particle
		static void PrepareDebrisRecord(DestructibleDebris& debris);
		// Appends the packed record of one particle to its group. Index of the last group is kept in `lastGroup`.
		void AppendDebrisRecord(DestructibleDebris& debris, std::size_t& lastGroup);
#	endif
		// Rents a mesh vertex buffer from the per-frame pool. Returns its index instead of a pointer, because the
		// pool can reallocate.
		std::int32_t RentMeshVertices();
		// Emits a mesh as one or more render commands (split into chunks up to 64 KB), moved by `translation` (the
		// vertices are usually in world space already)
		void EmitMesh(RenderQueue& renderQueue, SmallVector<float, 0>& vertices, const Texture& texture, bool indexed,
			std::uint16_t paletteOffset, const Vector4f& color, std::uint16_t depth, RenderCommand::Type type, bool additiveBlending,
			Vector2f translation = Vector2f(0.0f, 0.0f));
#endif
#if defined(TILEMAP_HEAT_TILES)
		/** @brief Tiles with the heat effect in the current layer, merged into one mesh per texture */
		struct HeatMeshGroup {
			const Texture* DiffuseTexture;
			bool Indexed;
			std::int32_t VerticesIndex;
		};

		SmallVector<HeatMeshGroup, 2> _heatMeshGroups;
		/// Separate pool, so commands of ordinary layers never get the heat shader
		SmallVector<std::unique_ptr<RenderCommand>, 0> _heatMeshCommands;
		std::int32_t _heatMeshCommandCount = 0;
		/// How long the heat effect has run, in ticks of the original game (70 per second), modulo one period of its
		/// table (128)
		float _heatTicks = 0.0f;

		/** @brief Returns `true` if a tile is drawn with the heat effect, an animated tile is checked by its current frame */
		bool IsHeatTile(const LayerTile& tile) const;
		/** @brief Appends a tile with the heat effect (resolved to a single frame) to the heat mesh, returns `false` if it can't be drawn this way */
		bool AppendHeatTile(std::int32_t tileId, LayerTileFlags flags, float alpha, float x, float y);
		/** @brief Emits heat meshes of the current layer */
		void EmitHeatMeshes(RenderQueue& renderQueue, const Vector4f& color, std::uint16_t depth, std::uint16_t paletteOffset);
#endif
#if defined(TILEMAP_LAYER_EFFECTS)
		/** @brief How a group of tiles of a special layer is drawn */
		enum class EffectMeshKind : std::uint8_t {
			Unmasked,		//< Current frame of x-ray tiles as an ordinary layer mesh, if there is no mask in this frame
			XRay,			//< Current frame and mask frame of x-ray tiles, chosen per pixel by the mask (12-float vertices)
			Blur,			//< Tiles of a blur-behind layer, they give the amount of blur behind them
			ChromaKey		//< Tiles of a chroma key layer, drawn where the scene behind them has the key color
		};

		/** @brief Tiles of a special layer merged into one mesh, one per texture and kind */
		struct EffectMeshGroup {
			const Texture* DiffuseTexture;
			bool Indexed;
			EffectMeshKind Kind;
			std::int32_t VerticesIndex;
		};

		/** @brief Type of the special layer drawn by @ref DrawLayer() */
		enum class EffectLayerType : std::uint8_t {
			None,			//< Ordinary layer
			XRay,			//< Layer of @ref LayerRendererType::XRay
			BlurBehind,		//< Layer of @ref LayerRendererType::BlurBehind
			ChromaKey		//< Layer of tiles with @ref LayerBlend::ChromaKey
		};

		/** @brief State of the special layer drawn by @ref DrawLayer() */
		struct EffectLayerState {
			EffectLayerType Type = EffectLayerType::None;
			LayerEffectsTarget* Target = nullptr;
			std::uint16_t Depth = 0;
			bool MaskAvailable = false;
			// Palette color a chroma key layer is drawn over
			Vector3f KeyColor;
			// Blend mode of a layer of tiles used instead of the key (see LayerBlend::Darken)
			float BlendMode;
		};

		/** @brief Column of the window of the current blur layer: the last row with a reflective tile, and the mirror line of that tile */
		struct ReflectionColumn {
			std::int32_t Row;
			float AxisY;
		};

		EffectLayerState _effectLayer;
		// Whether sprites are drawn keyed, see RequestKeyedSprites()
		bool _keyedSprites = false;
		// What the owner was last told about needs of the special layers, see NotifyLayerEffectsChanged(), -1 if
		// never
		std::int32_t _notifiedLayerEffects = -1;
		// Whether to notify the owner at the end of the frame, see OnEndFrame()
		bool _layerEffectsChanged = false;
		SmallVector<EffectMeshGroup, 4> _effectMeshGroups;
		SmallVector<ReflectionColumn, 0> _reflectionColumns;
		/// Separate pool, so commands of ordinary layers never see the third texture used here
		SmallVector<std::unique_ptr<RenderCommand>, 0> _effectMeshCommands;
		std::int32_t _effectMeshCommandCount = 0;
		/// Separate pool for reflections, one command per viewport
		SmallVector<std::unique_ptr<RenderCommand>, 0> _reflectionCommands;
		std::int32_t _reflectionCommandCount = 0;
		/// Quads that dither the scene behind the sprite layer, one command per viewport
		SmallVector<std::unique_ptr<RenderCommand>, 0> _backgroundDitherCommands;
		std::int32_t _backgroundDitherCommandCount = 0;

		/** @brief Prepares drawing of a special layer, returns `false` if it can't be drawn in the current viewport */
		bool BeginEffectLayer(const TileMapLayer& layer, EffectLayerType type);
		/** @brief Appends an x-ray tile at the given position, returns `false` if it isn't an x-ray tile and should be drawn as usual */
		bool AppendXRayTile(const LayerTile& tile, float x, float y);
		/** @brief Appends a tile (resolved to a single frame) to the mesh of a given kind, @p axisY is the mirror line of a blur tile */
		void AppendEffectTile(EffectMeshKind kind, std::int32_t tileId, LayerTileFlags flags, float alpha, float x, float y, float axisY = 0.0f);
		/** @brief Appends one tile of a blur layer with 9-float vertices of `TileMapMeshBlur` (layout of a layer mesh and the mirror line) */
		static void AppendBlurTileQuad(SmallVector<float, 0>& vertices, float x, float y, float size,
			float texScaleX, float texBiasX, float texScaleY, float texBiasY, float alpha, float axisY);
		/** @brief Returns `true` if a tile has a reflection, and its first visible row */
		bool IsTileReflective(std::int32_t tileId, std::int32_t& topRow);
		/**
			@brief Returns the mirror line of the reflection for a tile of the current blur layer

			It's the first visible row of the topmost tile in the uninterrupted column of reflective tiles above it,
			in the coordinates of @p tileTopY (where the tile is drawn). It's taken from the previous row of the
			window, or found in the layout above the window for the first tile of a run.
		*/
		float GetReflectionAxis(const TileMapLayer& layer, std::int32_t tileX, std::int32_t tileY, std::int32_t column,
			std::int32_t row, std::int32_t tileId, float tileTopY);
		/** @brief Returns the vertex buffer of the mesh group for a given texture and kind, rents it if needed */
		std::int32_t GetEffectMeshGroup(const Texture* texture, bool indexed, EffectMeshKind kind);
		/** @brief Emits meshes of the current special layer */
		void EmitEffectMeshes(RenderQueue& renderQueue, const Vector4f& color, std::uint16_t depth);
		/** @brief Emits one x-ray or blur mesh, split into as many commands as the shared buffers need */
		void EmitEffectMesh(RenderQueue& renderQueue, SmallVector<float, 0>& vertices, const Texture& texture, bool indexed,
			EffectMeshKind kind, const Vector4f& color, std::uint16_t depth);
		/** @brief Resolves a tile to its texture, and scale and bias of its texture coordinates */
		bool ResolveTileQuad(std::int32_t tileId, LayerTileFlags flags, Texture*& texture, bool& indexed,
			float& texScaleX, float& texBiasX, float& texScaleY, float& texBiasY);
		/** @brief Derives animations shown outside the mask by x-ray tiles of a layer, see @ref GetXRayUnmaskedAnimation() */
		void PrepareXRayLayer(const TileMapLayer& layer);
		/** @brief Draws a reflection layer below its horizon inside @p area of the view, with its @p texture moved by @p shift pixels */
		void DrawReflection(RenderQueue& renderQueue, const Rectf& cullingRect, const Rectf& area, const TileMapLayer& layer, Texture* texture, Vector2f shift);
		/** @brief Draws the scene behind the sprite layer again in colors of the 16-bit renderer of JJ2+, see @ref DitheringScope::BehindSprites */
		void DrawBackgroundDither(RenderQueue& renderQueue, const Rectf& cullingRect);
		/** @brief Notifies the owner about the passes needed by special layers, only if they changed since the last time */
		void NotifyLayerEffectsChanged();
#else
		/** @brief Replaces animated tiles of an x-ray layer with what they show outside the mask, see @ref LayerRendererType::XRay */
		void ReduceXRayLayer(TileMapLayer& layer);
#endif
		/**
			@brief Returns the animation shown by an x-ray tile outside the mask, derives it if needed

			It has all frames of a given animation with at least three frames, except the last one, which is the mask.
			It's appended to @ref _animatedTiles, so it plays like the level's own animations. Returns `-1` if the
			given animation is itself derived.
		*/
		std::int32_t GetXRayUnmaskedAnimation(std::int32_t animIndex);

#if defined(TILEMAP_PACKED_TILE_RECORDS)
		// Emits a layer mesh of packed tile records (see `TILEMAP_PACKED_TILE_RECORDS`) as one or more point-list
		// render commands
		void EmitTileRecords(RenderQueue& renderQueue, SmallVector<float, 0>& records, const Texture& texture, bool indexed,
			const Vector4f& color, std::uint16_t depth);
#endif

		void SaveTileForRollback(std::uint32_t tileIndex, const LayerTile& tile);
		// Makes room for `count` tiles before the animated tiles by moving their IDs, returns `false` if there aren't
		// enough tile IDs
		bool ReserveStaticTiles(std::int32_t count);

		static void WriteLayerTile(Stream& dest, const LayerTile& tile);
		static void ReadLayerTile(Stream& src, LayerTile& tile);

		bool AdvanceDestructibleTileAnimation(LayerTile& tile, std::int32_t tx, std::int32_t ty, std::int32_t& amount, StringView soundName);
		void AdvanceCollapsingTileTimers(float timeMult);
		void AdvanceCollapsingTiles();
		void SetTileDestructibleEventParams(LayerTile& tile, TileDestructType type, std::uint16_t tileParams);
		std::int32_t GetTileDestructibleFrameCount(const LayerTile& tile);

		void UpdateDebris(float timeMult);
		void DrawDebris(RenderQueue& renderQueue);

		// Draws a textured layer inside `area` of the view, its texture is moved by `x` and `y`. The horizon, center
		// or vanishing point is a fraction of `reference`. Both rectangles are relative to the top left of the view.
		void RenderTexturedBackground(RenderQueue& renderQueue, const Rectf& cullingRect, Vector2f viewCenter, TileMapLayer& layer,
			Texture& texture, const Rectf& area, const Rectf& reference, float x, float y);
		// Draws a tile menu inside `area` of the view, its three layers turn and zoom around a point of `reference`
		// (see LayerRendererType::TileMenu)
		void DrawMenuBackground(RenderQueue& renderQueue, const Rectf& cullingRect, const TileMapLayer& layer, const Rectf& area, const Rectf& reference);
		// Creates passes for layers that need one and removes those no longer needed, after a renderer type changed
		void UpdateTexturedLayers();
		// Returns the texture of the pass of a layer (or its area), `nullptr` if there's none yet
		Texture* GetLayerPassTarget(std::int32_t layerIndex, bool drawsIndices, const Recti& source = {}) const;
		// Returns the size of the texture of a textured layer in pixels, either its own or the tiles at its top left
		static Vector2i GetLayerTextureSize(const TileMapLayer& layer);

		TileSet* ResolveTileSet(std::int32_t& tileId);
		// Also returns the first mesh slot of the tile set, see MeshSlot
		TileSet* ResolveTileSet(std::int32_t& tileId, std::int32_t& meshSlotBase);
#if defined(TILEMAP_USE_SINGLE_DRAW)
		// Assigns numbers to texture chunks of all tile sets, see MeshSlot
		void UpdateMeshSlots();
#endif
		static void FillAnimatedTile(AnimatedTile& animTile, const Formats::AnimatedTileRecord& record);
		std::int32_t ResolveTileID(const LayerTile& tile) const;
		// See IsTileEmpty(), only the variant for destructible tiles can change any of them
		template<bool CanBeDestructible>
		bool IsAreaEmpty(const AABBf& aabb, TileCollisionParams& params);
		bool IsDestructibleAreaEmpty(const AABBf& aabb, TileCollisionParams& params);
		// Drops the last added tile set if there are too many tiles with it
		void LimitExtraTileSets();
		/** @brief Loads the whole atlas of the main tileset if it was deferred (see @ref _diffuseDeferred) */
		void LoadDeferredDiffuse();
		// Initializes an empty, hidden layer, see AddLayer()
		bool InitializeLayer(TileMapLayer& layer, Vector2i size, const LayerDescription& description);
		// Has to be called when layers change their order or contents, because the caches are stored by layer index
		void InvalidateLayerCaches();
	};
}