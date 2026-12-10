#if defined(WITH_RHI_SOFTWARE)

#include "SwTileRenderer.h"
#include "SwShaderRuntime.h"	// sw::swTexture / sw::floor / sw::mod, replicated by the palette-LUT builder

#include <Containers/SmallVector.h>

#if defined(DEATH_ENABLE_NEON)
#	include <arm_neon.h>
#endif

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cstring>

using namespace Death;
using namespace Death::Containers;

namespace nCine::RHI::Software
{
	// Per-tile rasterization entry points, defined in SwTileRasterizer.cpp. Kept in this internal namespace
	// so they have external linkage across the two translation units without leaking into the public API.
	namespace TileInternal
	{
		void PrepareQuad(const DrawContext& ctx, std::int32_t viewportX, std::int32_t viewportY,
		                 std::int32_t viewportW, std::int32_t viewportH, SwTileRenderer::PreparedQuad& prep);

		void RenderCommandToTile(const DrawContext& ctx, const SwTileRenderer::PreparedQuad* prep,
		                         PrimitiveType type,
		                         std::int32_t firstVertex, std::int32_t count,
		                         std::uint8_t* tileBuffer, std::int32_t tileX, std::int32_t tileY,
		                         std::int32_t tileW, std::int32_t tileH,
		                         std::int32_t viewportX, std::int32_t viewportY,
		                         std::int32_t viewportW, std::int32_t viewportH);

		void BeginFlush();
	}

	namespace SwTileRenderer
	{
		// =====================================================================
		// Internal state
		// =====================================================================
		namespace
		{
			// Cache key of one palette LUT within a flush window. Draws sharing the palette texture (and
			// its content version), the palette row offset, the tint and the index-texture byte mapping
			// produce identical tables - and one frame of tile-layer draws submits hundreds of such
			// commands - so SubmitCommand reuses a pooled table instead of rebuilding 256 entries per draw.
			struct PaletteLutKey
			{
				const SwTexture* palette;
				// With the pointer, so that a table outliving its palette never matches another one at the same address
				std::uint32_t paletteId;
				std::uint32_t paletteVersion;
				float paletteOffset;
				float tint[4];
				std::int32_t indexByteOffset;
				std::int32_t alphaByteOffset;
				// The tint mixed in (DrawContext::paletteTintMix) instead of multiplied
				bool tintMix;
			};

			// Cache key of the palette colors a table is built from, which depend on neither the tint nor the byte
			// mapping: a burst of particles has a tint of its own for each of them, all from one palette row
			struct PaletteRowKey
			{
				const SwTexture* palette;
				std::uint32_t paletteId;
				std::uint32_t paletteVersion;
				float paletteOffset;
			};

			struct TileState
			{
				bool initialized = false;
				std::int32_t fbWidth = 0;
				std::int32_t fbHeight = 0;
				std::int32_t tilesX = 0;
				std::int32_t tilesY = 0;
				std::int32_t totalTiles = 0;

				// Viewport snapshotted into each submitted command (mirrors SwRaster's viewport so the
				// deferred vertex transform is identical to the immediate one)
				std::int32_t viewportX = 0;
				std::int32_t viewportY = 0;
				std::int32_t viewportW = 0;
				std::int32_t viewportH = 0;

				// Command arena: grows on demand up to MaxCommands and keeps both its capacity and each
				// slot's heap allocations (vertexStorage) across frames, so steady state allocates nothing -
				// exactly like the former fixed array, minus the ~3.6 MB worst-case static footprint. Slots
				// [0, commandCount) are live; growth may MOVE live slots, which is safe because the
				// self-referential ctx pointers (fragmentShaderUserData, vertexData) are fixed up in Flush.
				SmallVector<DeferredCommand, 0> commands;
				std::int32_t commandCount = 0;

				// Per-tile lists for binning, sized by SetTargetBuffer to the actual destination's tile count (kept at the
				// largest seen): an index into the commands arena, or one into batchQuads with BatchQuadBit set
				SmallVector<SmallVector<std::uint32_t, 64>, 0> tileBins;

				// The quads of the runs begun by BeginQuadBatch() in this flush window, the arena keeps its capacity as
				// the command arena does; the command of the run being added to, -1 if none
				SmallVector<BatchQuad, 0> batchQuads;
				std::int32_t batchQuadCount = 0;
				std::int32_t batchCommand = -1;

				// Palette-LUT pool of the current flush window (parallel arrays; commands store indices,
				// resolved to pointers by Flush once the pool stops growing). Reset by DiscardPending.
				SmallVector<SwPaletteLut, 0> paletteLuts;
				SmallVector<PaletteLutKey, 0> paletteLutKeys;
				// The sampled palette colors of the rows the tables were built from, 256 for each key
				SmallVector<PaletteRowKey, 0> paletteRowKeys;
				SmallVector<sw::vec4, 0> paletteRowColors;

				// Current render target buffer (stored top-down, whether a render texture or the screen)
				std::uint8_t* targetBuffer = nullptr;
				bool isRenderTarget = false;
#if defined(RHI_USE_FB16)
				// Whether targetBuffer is the RGB565 screen framebuffer (tiles are rasterized in RGBA8
				// scratch either way; only the tile <-> framebuffer copies convert)
				bool is16Bit = false;
#endif

				// Worker threads for parallel tile processing
#if defined(WITH_THREADS)
				// Upper bound on worker threads; the runtime count leaves CPU headroom (see Initialize) so
				// the main thread (which also processes tiles) keeps a core and background threads (audio
				// decode/mixer, OS, other processes) don't preempt a tile worker mid-flush. PS Vita is
				// pinned to 3 workers below.
				static constexpr std::int32_t MaxWorkers = 15;
				Threading::Thread workers[MaxWorkers];
				Mutex mutex;
				CondVariable workReady;
				CondVariable workDone;
				std::atomic<std::int32_t> workersActive{0};
				std::int32_t numSpawnedWorkers = 0; // Actual threads created — may be < MaxWorkers if spawn fails
				bool shutdownRequested = false;

				// Work distribution
				std::atomic<std::int32_t> nextTileIndex{0};
				std::int32_t flushGeneration = 0; // Incremented each Flush to prevent worker re-entry
				std::int32_t workerGeneration[MaxWorkers] = {}; // Last generation each worker processed

				// Signal and join the workers before this object's mutex / condition variables are destroyed
				// at static teardown, so they are never left blocked on a destroyed primitive (the renderer
				// keeps the pool alive for the whole process and has no explicit Shutdown() call site).
				~TileState()
				{
					if (!initialized) {
						return;
					}
					mutex.Lock();
					shutdownRequested = true;
					workReady.Broadcast();
					mutex.Unlock();
					for (std::int32_t i = 0; i < MaxWorkers; i++) {
						if (static_cast<bool>(workers[i])) {
							workers[i].Join();
						}
					}
				}
#endif
			};

			TileState g_tile;

			// Marks an entry of a tile bin that is a quad of a run (see BatchQuad), the rest of it is the quad's index
			constexpr std::uint32_t BatchQuadBit = 0x80000000u;

			// =====================================================================
			// Palette-LUT builder for the PaletteRemap fast path (see SwPaletteLut in SwRaster.h)
			// =====================================================================

			// Maps a sampling-swizzle source channel to its byte offset in the gathered (4-byte expanded) texel, or a
			// negative value for the non-byte sources (Zero / One)
			inline std::int32_t SwizzleChannelByte(SwizzleChannel channel)
			{
				switch (channel) {
					case SwizzleChannel::Red:	return 0;
					case SwizzleChannel::Green:	return 1;
					case SwizzleChannel::Blue:	return 2;
					case SwizzleChannel::Alpha:	return 3;
					default:					return -3;
				}
			}

			// Validates the fast-path constraints for a PaletteRemap draw (ctx.paletteRemapHint) and returns
			// the index of a pooled SwPaletteLut for it, building one when no cached table matches. Returns -1
			// when any constraint fails - the draw then keeps the generic transpiled fragment, so the LUT is a
			// pure optimization. `ctx` must be the command's own snapshot (its userData already repointed).
			std::int32_t AcquirePaletteLut(const DrawContext& ctx)
			{
				// The parameter block is the transpiled fragment's single vPaletteOffset float
				if (ctx.fragmentShader == nullptr || ctx.fragmentShaderUserData == nullptr ||
				    ctx.fragmentShaderUserDataSize < sizeof(float)) {
					return -1;
				}
				if (!ctx.ff.hasTexture || ctx.ff.textureUnit < 0 || ctx.ff.textureUnit >= std::int32_t(MaxTextureUnits)) {
					return -1;
				}
				const SwTexture* indexTex = ctx.textures[ctx.ff.textureUnit];
				if (indexTex == nullptr || indexTex->GetPixels(0) == nullptr ||
				    indexTex->GetWidth() <= 0 || indexTex->GetHeight() <= 0) {
					return -1;
				}
				// The rasterizer's gather phases fetch raw (unswizzled) texel bytes, which the LUT indexes by.
				// A bilinear gather would average palette indices - something the fragment's own nearest
				// re-sample never sees - so the fast path requires nearest sampling. The condition mirrors
				// the quad rasterizers' useLinear exactly.
				if (indexTex->GetMagFilter() == nCine::SamplerFilter::Linear && indexTex->GetWidth() > 1 && indexTex->GetHeight() > 1) {
					return -1;
				}
				// The fragment reads the index through the texture's sampling swizzle: `.r` selects the index
				// byte and `.a` the source-alpha byte. The offsets index the gathered, 4-byte EXPANDED texel
				// (SwTexture stores R8/RG8 natively; every gather expands with 255 fill): an R8 index texture
				// keeps the identity swizzle (the expanded texel is [index,255,255,255], so `.a` reads the
				// constant 255 = opaque); an RG8 one maps `.a` to green ([index,alpha,255,255]). Zero / One
				// in `.a` fold to a constant.
				const SwizzleChannel* swizzle = indexTex->GetSwizzle();
				const std::int32_t indexByteOffset = SwizzleChannelByte(swizzle[0]);
				if (indexByteOffset < 0) {
					return -1;
				}
				std::int32_t alphaByteOffset = SwizzleChannelByte(swizzle[3]);
				if (alphaByteOffset < 0) {
					if (swizzle[3] == SwizzleChannel::One) {
						alphaByteOffset = -1;	// Constant 1.0 source alpha
					} else if (swizzle[3] == SwizzleChannel::Zero) {
						alphaByteOffset = -2;	// Constant 0.0 source alpha
					} else {
						return -1;
					}
				} else if (alphaByteOffset >= indexTex->GetBytesPerPixel()) {
					// Beyond the store, so the 255 fill (an R8 index texture), the same as a constant 1.0
					alphaByteOffset = -1;
				}
				// The fragment samples the palette on unit 1 (PaletteRemap.shader: texture_unit(1)). A missing
				// palette is fine (swTexture yields transparent black, baked below the same way), but a
				// CPU-rendered target could change without a content-version bump, so it stays generic.
				const SwTexture* palette = ctx.textures[1];
				if (palette != nullptr && palette->IsRenderTarget()) {
					return -1;
				}

				PaletteLutKey key;
				key.palette = palette;
				key.paletteId = (palette != nullptr ? palette->GetUniqueId() : 0);
				key.paletteVersion = (palette != nullptr ? palette->GetContentVersion() : 0);
				key.paletteOffset = *reinterpret_cast<const float*>(ctx.fragmentShaderUserData);
				key.tint[0] = ctx.ff.color[0];
				key.tint[1] = ctx.ff.color[1];
				key.tint[2] = ctx.ff.color[2];
				key.tint[3] = ctx.ff.color[3];
				key.indexByteOffset = indexByteOffset;
				key.alphaByteOffset = alphaByteOffset;
				key.tintMix = ctx.paletteTintMix;

				// Most draws of a window share one palette / tint (tile layers submit runs of hundreds), so a
				// most-recent-first linear scan almost always hits its first entry. Only the recent ones, a burst of
				// particles each with a tint of its own would make the scan quadratic, a table missed is just built again.
				constexpr std::int32_t MaxScannedPaletteLuts = 32;
				const std::int32_t firstScanned = std::max<std::int32_t>(std::int32_t(g_tile.paletteLutKeys.size()) - MaxScannedPaletteLuts, 0);
				for (std::int32_t i = std::int32_t(g_tile.paletteLutKeys.size()) - 1; i >= firstScanned; i--) {
					const PaletteLutKey& k = g_tile.paletteLutKeys[i];
					if (k.palette == key.palette && k.paletteId == key.paletteId && k.paletteVersion == key.paletteVersion &&
					    k.paletteOffset == key.paletteOffset &&
					    k.tint[0] == key.tint[0] && k.tint[1] == key.tint[1] &&
					    k.tint[2] == key.tint[2] && k.tint[3] == key.tint[3] &&
					    k.indexByteOffset == key.indexByteOffset && k.alphaByteOffset == key.alphaByteOffset && k.tintMix == key.tintMix) {
						return i;
					}
				}

				// Build a new table by replicating the transpiled PaletteRemap fragment for each of the 256
				// index bytes, with the identical float operations in the identical order so the results are
				// bit-exact. floor(src.r * 255 + 0.5) recovers the index byte exactly (src.r is idx / 255), so
				// per index everything but the per-pixel source-alpha factor collapses to constants.
				g_tile.paletteLutKeys.push_back(key);
				SwPaletteLut& lut = g_tile.paletteLuts.emplace_back();
				static std::uint32_t lastSerial = 0;
				lut.serial = ++lastSerial;
				lut.tintAlpha = ctx.ff.color[3];
				lut.indexByteOffset = indexByteOffset;
				lut.alphaByteOffset = alphaByteOffset;
				lut.allOpaque = true;

				// The palette colors are sampled once for a row, the tables of the other tints only multiply them
				std::int32_t rowIndex = -1;
				for (std::int32_t i = std::int32_t(g_tile.paletteRowKeys.size()) - 1; i >= 0; i--) {
					const PaletteRowKey& k = g_tile.paletteRowKeys[i];
					if (k.palette == key.palette && k.paletteId == key.paletteId && k.paletteVersion == key.paletteVersion &&
					    k.paletteOffset == key.paletteOffset) {
						rowIndex = i;
						break;
					}
				}
				if (rowIndex < 0) {
					rowIndex = std::int32_t(g_tile.paletteRowKeys.size());
					g_tile.paletteRowKeys.push_back({ key.palette, key.paletteId, key.paletteVersion, key.paletteOffset });
					g_tile.paletteRowColors.resize(g_tile.paletteRowColors.size() + 256);
					sw::vec4* rowColors = &g_tile.paletteRowColors[std::size_t(rowIndex) * 256];
					FragmentShaderInput paletteInput = {};
					paletteInput.textures = ctx.textures;
					for (std::int32_t i = 0; i < 256; i++) {
						const float srcR = i / 255.0f;
						const float palIndex = sw::floor(key.paletteOffset + 0.5f) + sw::floor(srcR * 255.0f + 0.5f);
						const float palX = (sw::mod(palIndex, 256.0f) + 0.5f) / 256.0f;
						const float palY = (sw::floor(palIndex / 256.0f) + 0.5f) / 256.0f;
						rowColors[i] = sw::swTexture(paletteInput, 1, sw::vec2(palX, palY));
					}
				}
				const sw::vec4* rowColors = &g_tile.paletteRowColors[std::size_t(rowIndex) * 256];

				// The constant source alpha baked into packed[][3]: 1.0 both for the swizzle-One case and for
				// the per-pixel case's alpha-byte-255 shortcut (255/255 == 1.0 exactly); 0.0 for swizzle-Zero
				const float bakedSrcAlpha = (alphaByteOffset == -2 ? 0.0f : 1.0f);
				for (std::int32_t i = 0; i < 256; i++) {
					const sw::vec4& color = rowColors[i];
					if (key.tintMix) {
						// The Tinted fragment, mix(original.rgb, COLOR.rgb, 0.45)
						lut.packed[i][0] = SwQuantizeColor(sw::mix(color.r, ctx.ff.color[0], 0.45f));
						lut.packed[i][1] = SwQuantizeColor(sw::mix(color.g, ctx.ff.color[1], 0.45f));
						lut.packed[i][2] = SwQuantizeColor(sw::mix(color.b, ctx.ff.color[2], 0.45f));
					} else {
						lut.packed[i][0] = SwQuantizeColor(color.r * ctx.ff.color[0]);
						lut.packed[i][1] = SwQuantizeColor(color.g * ctx.ff.color[1]);
						lut.packed[i][2] = SwQuantizeColor(color.b * ctx.ff.color[2]);
					}
					lut.packed[i][3] = SwQuantizeColor((color.a * bakedSrcAlpha) * lut.tintAlpha);
					if (lut.packed[i][3] != 255) {
						lut.allOpaque = false;
					}
					// color.a always originates from a byte (or the exact 0.0 / 1.0 of a Zero / One swizzle),
					// so this recovers it losslessly; dividing it by 255 at apply time reproduces the exact
					// float the fragment's own sample would produce
					lut.palAlphaByte[i] = std::uint8_t(std::int32_t(color.a * 255.0f + 0.5f));
				}
				return std::int32_t(g_tile.paletteLuts.size()) - 1;
			}

			// Per-tile scratch buffer (each worker uses its own slice; slot 0 belongs to the main thread,
			// slots 1..MaxWorkers to the workers): 32x32x4 = 4096 bytes per slice, so each slice also starts
			// on its own cache line
#if defined(WITH_THREADS)
			alignas(SW_ALIGN_STATIC(64)) std::uint8_t g_tileScratch[TileState::MaxWorkers + 1][TileSize * TileSize * 4];
#else
			alignas(SW_ALIGN_STATIC(64)) std::uint8_t g_tileScratch[1][TileSize * TileSize * 4];
#endif

			// =====================================================================
			// Tile clear
			// =====================================================================
			inline void ClearTileBuffer(std::uint8_t* tile, std::int32_t pixelCount, std::uint32_t clearColor)
			{
#if defined(DEATH_ENABLE_NEON)
				uint32x4_t pattern = vdupq_n_u32(clearColor);
				std::int32_t i = 0;
				std::uint32_t* dst32 = reinterpret_cast<std::uint32_t*>(tile);
				for (; i + 16 <= pixelCount; i += 16) {
					vst1q_u32(dst32 + i, pattern);
					vst1q_u32(dst32 + i + 4, pattern);
					vst1q_u32(dst32 + i + 8, pattern);
					vst1q_u32(dst32 + i + 12, pattern);
				}
				for (; i + 4 <= pixelCount; i += 4) {
					vst1q_u32(dst32 + i, pattern);
				}
				for (; i < pixelCount; i++) {
					dst32[i] = clearColor;
				}
#else
				SwFill32(reinterpret_cast<std::uint32_t*>(tile), clearColor, static_cast<std::size_t>(pixelCount));
#endif
			}

			// =====================================================================
			// Copy tile buffer back to framebuffer
			// =====================================================================
			inline void CopyTileToFramebuffer(const std::uint8_t* tile, std::uint8_t* fb,
			                                  std::int32_t tileX, std::int32_t tileY,
			                                  std::int32_t tileW, std::int32_t tileH,
			                                  std::int32_t fbWidth, std::int32_t fbHeight)
			{
				for (std::int32_t row = 0; row < tileH; row++) {
					const std::uint8_t* src = tile + row * TileSize * 4;
					const std::int32_t dstY = tileY + row;
					if DEATH_UNLIKELY(dstY < 0 || dstY >= fbHeight) {
						continue;
					}
#if defined(RHI_USE_FB16)
					if (g_tile.is16Bit) {
						// Tiles are rasterized as RGBA8; the 565 conversion happens once here, per copied row
						SwStoreFbSpan565(fb + (dstY * fbWidth + tileX) * 2, src, tileW);
						continue;
					}
#endif
					std::uint8_t* dst = fb + (dstY * fbWidth + tileX) * 4;
					SwCopy32(reinterpret_cast<std::uint32_t*>(dst), reinterpret_cast<const std::uint32_t*>(src), std::size_t(tileW));
				}
			}

			// =====================================================================
			// Copy framebuffer region into tile buffer (for read-modify-write blending)
			// =====================================================================
			inline void CopyFramebufferToTile(std::uint8_t* tile, const std::uint8_t* fb,
			                                  std::int32_t tileX, std::int32_t tileY,
			                                  std::int32_t tileW, std::int32_t tileH,
			                                  std::int32_t fbWidth, std::int32_t fbHeight)
			{
				const std::int32_t rowBytes = tileW * 4;
				for (std::int32_t row = 0; row < tileH; row++) {
					std::uint8_t* dst = tile + row * TileSize * 4;
					const std::int32_t srcY = tileY + row;
					if DEATH_UNLIKELY(srcY < 0 || srcY >= fbHeight) {
						std::memset(dst, 0, rowBytes);
						continue;
					}
#if defined(RHI_USE_FB16)
					if (g_tile.is16Bit) {
						SwLoadFbSpan565(dst, fb + (srcY * fbWidth + tileX) * 2, tileW);
						continue;
					}
#endif
					const std::uint8_t* src = fb + (srcY * fbWidth + tileX) * 4;
					SwCopy32(reinterpret_cast<std::uint32_t*>(dst), reinterpret_cast<const std::uint32_t*>(src), std::size_t(tileW));
				}
			}

			// =====================================================================
			// Process a single tile: read back if needed, render all binned commands, copy back
			// =====================================================================
			void ProcessTile(std::int32_t tileIndex, std::int32_t workerIndex)
			{
				const std::int32_t tileCol = tileIndex % g_tile.tilesX;
				const std::int32_t tileRow = tileIndex / g_tile.tilesX;
				const std::int32_t tileX = tileCol * TileSize;
				const std::int32_t tileY = tileRow * TileSize;
				const std::int32_t tileW = std::min(TileSize, g_tile.fbWidth - tileX);
				const std::int32_t tileH = std::min(TileSize, g_tile.fbHeight - tileY);

				if DEATH_UNLIKELY(tileW <= 0 || tileH <= 0) {
					return;
				}

				const auto& bin = g_tile.tileBins[tileIndex];
				if (bin.empty()) {
					return; // No commands touch this tile - nothing to do
				}

				// Thread-local scratch buffer
				std::uint8_t* tileBuf = g_tileScratch[workerIndex];

				// Reverse-painter cull: the last command that overwrites this whole tile independent of the
				// destination (opaqueOverwrite + full cover, see SwTileRenderer.h) makes everything before it
				// invisible here - each earlier pixel is overwritten - so the walk starts at that command and
				// the framebuffer read-back is skipped entirely. In a side-scroller this is the common tile:
				// solid ground/foreground covers it and the parallax layers behind cost nothing. Subsumes the
				// former first-command rule (a non-blended background covering the tile), which as a bonus
				// wrongly fired for an affine quad - a rotated quad does not cover its bounding box, so the
				// tile corners outside it kept stale scratch; opaqueOverwrite is axis-aligned only.
				// The commands don't have to cover it alone: the walk adds each one's rectangle to a per-row mask
				// of the tile, so the solid level tiles that together cover a tile they aren't aligned with count too.
				std::size_t firstCmd = 0;
				bool needsReadBack = true;
				std::uint32_t coveredRows[TileSize] = {};
				const std::uint32_t fullRow = (tileW >= 32 ? 0xFFFFFFFFu : ((1u << tileW) - 1));
				std::int32_t fullRowCount = 0;
				for (std::size_t i = bin.size(); i > 0;) {
					const std::uint32_t entry = bin[--i];
					bool overwrites;
					std::int32_t coverMinX, coverMinY, coverMaxX, coverMaxY;
					if ((entry & BatchQuadBit) != 0) {
						const BatchQuad& quad = g_tile.batchQuads[entry & ~BatchQuadBit];
						overwrites = quad.opaqueOverwrite;
						coverMinX = quad.coverMinX; coverMinY = quad.coverMinY;
						coverMaxX = quad.coverMaxX; coverMaxY = quad.coverMaxY;
					} else {
						const DeferredCommand& cmd = g_tile.commands[entry];
						overwrites = cmd.opaqueOverwrite;
						coverMinX = cmd.coverMinX; coverMinY = cmd.coverMinY;
						coverMaxX = cmd.coverMaxX; coverMaxY = cmd.coverMaxY;
					}
					if (!overwrites) {
						continue;
					}
					const std::int32_t x0 = std::max(coverMinX, tileX) - tileX;
					const std::int32_t x1 = std::min(coverMaxX, tileX + tileW - 1) - tileX;
					const std::int32_t y0 = std::max(coverMinY, tileY) - tileY;
					const std::int32_t y1 = std::min(coverMaxY, tileY + tileH - 1) - tileY;
					if (x0 > x1 || y0 > y1) {
						continue;
					}
					const std::int32_t width = x1 - x0 + 1;
					const std::uint32_t bits = (width >= 32 ? 0xFFFFFFFFu : ((1u << width) - 1) << x0);
					for (std::int32_t y = y0; y <= y1; y++) {
						if (coveredRows[y] != fullRow) {
							coveredRows[y] |= bits;
							if (coveredRows[y] == fullRow) {
								fullRowCount++;
							}
						}
					}
					if (fullRowCount == tileH) {
						firstCmd = i;
						needsReadBack = false;
						break;
					}
				}

				if (needsReadBack) {
					// Initialize the tile with current framebuffer contents (needed for correct blending)
					CopyFramebufferToTile(tileBuf, g_tile.targetBuffer,
					                      tileX, tileY, tileW, tileH,
					                      g_tile.fbWidth, g_tile.fbHeight);
				}

				// Render the visible suffix of the commands binned to this tile, a quad of a run with the context of its command
				for (std::size_t k = firstCmd; k < bin.size(); k++) {
					const std::uint32_t entry = bin[k];
					if ((entry & BatchQuadBit) != 0) {
						const BatchQuad& quad = g_tile.batchQuads[entry & ~BatchQuadBit];
						const DeferredCommand& cmd = g_tile.commands[quad.command];
						TileInternal::RenderCommandToTile(
							cmd.ctx, &quad.prep, PrimitiveType::TriangleStrip, 0, 4,
							tileBuf, tileX, tileY, tileW, tileH,
							cmd.viewportX, cmd.viewportY, cmd.viewportW, cmd.viewportH);
						continue;
					}
					const DeferredCommand& cmd = g_tile.commands[entry];
					TileInternal::RenderCommandToTile(
						cmd.ctx, &cmd.prep, cmd.primType, cmd.firstVertex, cmd.count,
						tileBuf, tileX, tileY, tileW, tileH,
						cmd.viewportX, cmd.viewportY, cmd.viewportW, cmd.viewportH);
				}

				// Copy the tile back to the framebuffer
				CopyTileToFramebuffer(tileBuf, g_tile.targetBuffer,
				                      tileX, tileY, tileW, tileH,
				                      g_tile.fbWidth, g_tile.fbHeight);
			}

#if defined(WITH_THREADS)
			// =====================================================================
			// Worker thread function: process tiles from a shared atomic counter
			// =====================================================================
			void WorkerThreadFunc(void* arg)
			{
				const std::int32_t workerIndex = static_cast<std::int32_t>(reinterpret_cast<std::intptr_t>(arg));

				while (true) {
					// Wait for new work (generation must advance)
					g_tile.mutex.Lock();
					while (g_tile.workerGeneration[workerIndex] == g_tile.flushGeneration && !g_tile.shutdownRequested) {
						g_tile.workReady.Wait(g_tile.mutex);
					}
					if DEATH_UNLIKELY(g_tile.shutdownRequested) {
						g_tile.mutex.Unlock();
						return;
					}
					g_tile.workerGeneration[workerIndex] = g_tile.flushGeneration;
					g_tile.mutex.Unlock();

					// Process tiles using an atomic counter (work-stealing pattern)
					while (true) {
						std::int32_t idx = g_tile.nextTileIndex.fetch_add(1, std::memory_order_relaxed);
						if (idx >= g_tile.totalTiles) {
							break;
						}
						ProcessTile(idx, workerIndex + 1); // +1 because the main thread uses slot 0
					}

					// Signal completion
					std::atomic_thread_fence(std::memory_order_release); // Ensure all tile writes are pushed out
					g_tile.mutex.Lock();
					g_tile.workersActive--;
					if (g_tile.workersActive == 0) {
						g_tile.workDone.Signal();
					}
					g_tile.mutex.Unlock();
				}
			}
#endif
		}

		// =====================================================================
		// Public API
		// =====================================================================

		void Initialize()
		{
			// Idempotent: the device calls this before every draw, so once the pool is up and the state is
			// reset, subsequent calls must be true no-ops (resetting commandCount/targetBuffer here would
			// discard the frame's batched draws and break batching).
			if (g_tile.initialized) {
				return;
			}

#if defined(WITH_THREADS)
			g_tile.shutdownRequested = false;
			g_tile.workersActive = 0;
			g_tile.numSpawnedWorkers = 0;
			g_tile.flushGeneration = 0;
			std::memset(g_tile.workerGeneration, 0, sizeof(g_tile.workerGeneration));

			// Spawn worker threads
#if defined(DEATH_TARGET_VITA)
			// Vita has 4 cores: core 0 (OS) + cores 1-3 (app). Force 3 workers.
			const std::int32_t numWorkers = 3;
#else
			// Leave scheduling headroom instead of saturating every logical CPU: the flush barrier waits
			// for ALL workers, so with `workers + main == logical CPUs` any other runnable thread (audio
			// decode/mixer, OS, a browser in the background) preempts one worker for a scheduler quantum
			// and stalls the whole frame - measured on a 16-thread CPU as random 10-60 ms frame spikes
			// several times per second. Reserving 1 logical CPU for the main thread (it rasterizes tiles
			// too) plus a quarter of the CPUs (at least 2) for everything else eliminated the spikes with
			// an unchanged median frame time (the extra workers bought nothing once the CPU was saturated).
			// Small machines keep at least the 3 workers the tile renderer always used there.
			const std::int32_t logicalCpus = static_cast<std::int32_t>(Threading::Thread::GetProcessorCount());
			const std::int32_t reservedCpus = std::max(2, logicalCpus / 4);
			const std::int32_t numWorkers = std::clamp(
				logicalCpus - 1 - reservedCpus,
				std::min(3, logicalCpus - 1),
				static_cast<std::int32_t>(TileState::MaxWorkers));
#endif

			for (std::int32_t i = 0; i < numWorkers; i++) {
				g_tile.workers[i] = Threading::Thread(WorkerThreadFunc,
					reinterpret_cast<void*>(static_cast<std::intptr_t>(i)));
				// Only count workers that actually started
				if (static_cast<bool>(g_tile.workers[i])) {
					g_tile.numSpawnedWorkers++;
				}
			}
#endif
			g_tile.initialized = true;
			g_tile.fbWidth = 0;
			g_tile.fbHeight = 0;
			g_tile.totalTiles = 0;
			g_tile.commandCount = 0;
			g_tile.targetBuffer = nullptr;
		}

		void Shutdown()
		{
			if DEATH_UNLIKELY(!g_tile.initialized) {
				return;
			}

#if defined(WITH_THREADS)
			// Signal workers to exit
			g_tile.mutex.Lock();
			g_tile.shutdownRequested = true;
			g_tile.workReady.Broadcast();
			g_tile.mutex.Unlock();

			// Join all workers
			for (std::int32_t i = 0; i < TileState::MaxWorkers; i++) {
				if (static_cast<bool>(g_tile.workers[i])) {
					g_tile.workers[i].Join();
				}
			}
			// mutex/workReady/workDone are destroyed automatically by their destructors
#endif
			g_tile.initialized = false;
		}

		bool IsActive()
		{
			return g_tile.initialized;
		}

		void SetViewport(std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height)
		{
			g_tile.viewportX = x;
			g_tile.viewportY = y;
			g_tile.viewportW = width;
			g_tile.viewportH = height;
		}

		void SetTargetBuffer(std::uint8_t* buffer, std::int32_t width, std::int32_t height, bool isRenderTarget)
		{
			if DEATH_UNLIKELY(!g_tile.initialized) {
				return;
			}

			// The device sets the same target before every draw; do nothing (and never flush) when nothing
			// changed so consecutive draws to the same surface keep batching into one flush.
			if (buffer == g_tile.targetBuffer && width == g_tile.fbWidth &&
			    height == g_tile.fbHeight && isRenderTarget == g_tile.isRenderTarget) {
				return;
			}

			// The target is actually changing: flush whatever is still queued for the old one first
			if (g_tile.commandCount > 0) {
				Flush();
			}

			// Sanity guard only (the bin table below is sized dynamically); a nonsensical target disables
			// the layer until the next valid one
			if DEATH_UNLIKELY(width > MaxSurfaceDimension || height > MaxSurfaceDimension || width <= 0 || height <= 0) {
				g_tile.targetBuffer = nullptr;
				g_tile.fbWidth = 0;
				g_tile.fbHeight = 0;
				g_tile.totalTiles = 0;
				g_tile.isRenderTarget = false;
				return;
			}

			g_tile.targetBuffer = buffer;
			g_tile.isRenderTarget = isRenderTarget;
#if defined(RHI_USE_FB16)
			// On the software backend a target that is not a render texture IS the screen framebuffer - the only
			// 16-bit surface
			g_tile.is16Bit = !isRenderTarget;
#endif
			g_tile.fbWidth = width;
			g_tile.fbHeight = height;
			g_tile.tilesX = (width + TileSize - 1) >> TileSizeShift;
			g_tile.tilesY = (height + TileSize - 1) >> TileSizeShift;
			g_tile.totalTiles = g_tile.tilesX * g_tile.tilesY;
			// Grow the bin table to the actual destination's tile count (never shrunk: bins keep their
			// heap capacity so steady state allocates nothing; the largest target seen wins)
			if (std::int32_t(g_tile.tileBins.size()) < g_tile.totalTiles) {
				g_tile.tileBins.resize(g_tile.totalTiles);
			}
		}

		namespace
		{
			/*
				Classifies a destination-independent full write (the reverse-painter cull's trigger, see
				DeferredCommand::opaqueOverwrite). Only an axis-aligned procedural quad qualifies - it writes every
				pixel of its drawn rectangle - and only when nothing it writes depends on the destination: blending off
				(whatever the source, the write replaces the pixel), or the fast blend pair with a source that is
				provably opaque everywhere (src-over with alpha 255 is the same replace).
			*/
			bool ClassifyOverwrite(const DrawContext& ctx, const PreparedQuad& prep, std::int32_t paletteLutIndex,
				std::int32_t& coverMinX, std::int32_t& coverMinY, std::int32_t& coverMaxX, std::int32_t& coverMaxY)
			{
				if (!prep.valid || !prep.axisAligned) {
					return false;
				}
				bool overwrites = !prep.useBlend;
				if (!overwrites && prep.useFastBlend) {
					if (prep.constantFill) {
						overwrites = (prep.constColor[3] >= 255);
					} else if (paletteLutIndex >= 0) {
						// Every LUT entry opaque and the source alpha a constant 1 - each sampled texel,
						// whatever its index, lands on an opaque entry
						const SwPaletteLut& lut = g_tile.paletteLuts[paletteLutIndex];
						overwrites = (lut.allOpaque && lut.alphaByteOffset == -1);
					}
				}
				if (!overwrites) {
					return false;
				}
				// The axis-aligned rasterizer writes exactly [int(fxMin), int(fxMax - 0.5)] per axis (tile-clipped); the
				// binning AABB rounds the max edges up to int(fxMax), which may claim one pixel column/row the rasterizer
				// never writes - fine for binning (conservative) but not for a cover test, so the cull gets its own exact
				// rectangle
				coverMinX = static_cast<std::int32_t>(prep.fxMin);
				coverMaxX = static_cast<std::int32_t>(prep.fxMax - 0.5f);
				coverMinY = static_cast<std::int32_t>(prep.fyMin);
				coverMaxY = static_cast<std::int32_t>(prep.fyMax - 0.5f);
				if DEATH_UNLIKELY(ctx.scissorEnabled) {
					// The scissor rectangle is top-down, matching tile coordinates
					coverMinX = std::max<std::int32_t>(coverMinX, ctx.scissorRect.X);
					coverMaxX = std::min<std::int32_t>(coverMaxX, ctx.scissorRect.X + ctx.scissorRect.W - 1);
					coverMinY = std::max<std::int32_t>(coverMinY, ctx.scissorRect.Y);
					coverMaxY = std::min<std::int32_t>(coverMaxY, ctx.scissorRect.Y + ctx.scissorRect.H - 1);
				}
				return (coverMinX <= coverMaxX && coverMinY <= coverMaxY);
			}

			// Bins an entry into the tiles its inclusive screen rectangle overlaps (clamped to the valid tile range)
			void BinEntry(std::uint32_t entry, std::int32_t screenMinX, std::int32_t screenMinY, std::int32_t screenMaxX, std::int32_t screenMaxY)
			{
				const std::int32_t tileMinCol = std::max<std::int32_t>(0, screenMinX >> TileSizeShift);
				const std::int32_t tileMaxCol = std::min(g_tile.tilesX - 1, screenMaxX >> TileSizeShift);
				const std::int32_t tileMinRow = std::max<std::int32_t>(0, screenMinY >> TileSizeShift);
				const std::int32_t tileMaxRow = std::min(g_tile.tilesY - 1, screenMaxY >> TileSizeShift);
				for (std::int32_t row = tileMinRow; row <= tileMaxRow; row++) {
					for (std::int32_t col = tileMinCol; col <= tileMaxCol; col++) {
						g_tile.tileBins[row * g_tile.tilesX + col].push_back(entry);
					}
				}
			}
		}

		bool SubmitCommand(const DrawContext& ctx, PrimitiveType type,
		                   std::int32_t firstVertex, std::int32_t count)
		{
			if DEATH_UNLIKELY(!g_tile.initialized || g_tile.targetBuffer == nullptr) {
				return false;
			}

			// Line and point primitives are rasterized only by the immediate path (SwRaster) - they are
			// rare (the HUD weapon wheel's arcs) and a tile-clipped line walk is not worth its complexity
			// here. Declining makes the caller flush the queue first, so the draw order is preserved.
			if DEATH_UNLIKELY(type == PrimitiveType::Points || type == PrimitiveType::Lines ||
			                  type == PrimitiveType::LineLoop || type == PrimitiveType::LineStrip) {
				return false;
			}

			// An effect's fragment-callback parameter block (fragmentShaderUserData) lives on the caller's
			// stack in SwDevice::Dispatch and dies when the draw returns, whereas a deferred draw outlives it.
			// We snapshot the block into the command below (it is trivially copyable) to make the deferred
			// draw self-contained; decline the draw — SwRaster then rasterizes it immediately — when the block
			// can't be snapshotted (no declared size, or larger than the per-command storage).
			if (ctx.fragmentShader != nullptr && ctx.fragmentShaderUserData != nullptr) {
				if (ctx.fragmentShaderUserDataSize == 0 ||
				    ctx.fragmentShaderUserDataSize > MaxFragmentShaderUserDataSize) {
					return false;
				}
			}

			if DEATH_UNLIKELY(g_tile.commandCount >= MaxCommands) {
				// Buffer full - flush and retry, or fall back to immediate
				Flush();
				if (g_tile.commandCount >= MaxCommands) return false;
			}

			// Use the viewport snapshot for the NDC→screen transform (mirrors SwRaster::SetViewport). Fall
			// back to the full buffer when no explicit viewport was set (matches SwDevice::Dispatch).
			std::int32_t vpX = g_tile.viewportX;
			std::int32_t vpY = g_tile.viewportY;
			std::int32_t vpW = g_tile.viewportW;
			std::int32_t vpH = g_tile.viewportH;
			if (vpW <= 0 || vpH <= 0) {
				vpX = 0;
				vpY = 0;
				vpW = g_tile.fbWidth;
				vpH = g_tile.fbHeight;
			}

			// Acquire a command slot, growing the arena on demand (geometric growth, capacity and each
			// slot's heap allocations retained across frames). Growth may move the live slots below cmdIdx;
			// that is safe because their self-referential ctx pointers are only fixed up (and dereferenced)
			// at Flush. A discarded command simply never increments commandCount, so the slot is reused by
			// the next submission.
			const std::int32_t cmdIdx = g_tile.commandCount;
			if (cmdIdx >= std::int32_t(g_tile.commands.size())) {
				g_tile.commands.emplace_back();
			}
			DeferredCommand& cmd = g_tile.commands[cmdIdx];
			cmd.ctx = ctx;
			// Snapshot the fragment-callback parameter block into the command's own storage (ctx points at
			// caller-stack memory, which is still alive here). cmd.ctx.fragmentShaderUserData keeps the
			// caller pointer for the submit-time consumers below (PrepareQuad's constant-fill evaluation,
			// AcquirePaletteLut); Flush repoints it at userDataStorage before any deferred dereference.
			if (ctx.fragmentShader != nullptr && ctx.fragmentShaderUserData != nullptr) {
				std::memcpy(cmd.userDataStorage, ctx.fragmentShaderUserData, ctx.fragmentShaderUserDataSize);
			}
			// Snapshot a general draw's vertices the same way: ctx.vertexData points into the device's
			// per-draw scratch buffer, which the next draw overwrites, whereas the deferred draw outlives
			// it. The repoint at vertexStorage likewise happens in Flush.
			if (ctx.vertexData != nullptr) {
				const std::int32_t strideFloats = (ctx.vertexStride > 0 ? ctx.vertexStride / std::int32_t(sizeof(float)) : 4);
				const std::size_t floatCount = (std::size_t(firstVertex) + std::size_t(count)) * std::size_t(strideFloats);
				const float* src = static_cast<const float*>(ctx.vertexData);
				cmd.vertexStorage.assign(src, src + floatCount);
			}
			// scissorRect is top-down, like the tile rows (see RhiFwd.h), so the tile rasterizer uses it directly
			// as a pixel-row clip

			// Compute the screen-space AABB from the draw command
			std::int32_t screenMinX, screenMinY, screenMaxX, screenMaxY;
			bool accurateBounds;

			if DEATH_LIKELY(type == PrimitiveType::TriangleStrip && count == 4 && firstVertex == 0 && ctx.vertexData == nullptr) {
				// Procedural sprite quad: run the submit-time preparation (the four FetchVertex transforms
				// plus the texture / tint / blend / UV-step derivation the tile rasterizers used to redo per
				// binned tile, see PreparedQuad) and take the binning bounds from the exact screen-space
				// vertices the rasterizer will consume.
				TileInternal::PrepareQuad(cmd.ctx, vpX, vpY, vpW, vpH, cmd.prep);
				if DEATH_UNLIKELY(!cmd.prep.valid) {
					return true; // Degenerate quad - accepted but discarded (it draws nothing on any path)
				}
				screenMinX = std::max<std::int32_t>(0, static_cast<std::int32_t>(cmd.prep.fxMin));
				screenMinY = std::max<std::int32_t>(0, static_cast<std::int32_t>(cmd.prep.fyMin));
				screenMaxX = std::min(g_tile.fbWidth - 1, static_cast<std::int32_t>(cmd.prep.fxMax));
				screenMaxY = std::min(g_tile.fbHeight - 1, static_cast<std::int32_t>(cmd.prep.fyMax));
				accurateBounds = true;
			} else if (cmd.ctx.vertexData != nullptr) {
				// General vertex-fed draw: bin by the transformed vertices' bounding box (the same NDC ->
				// screen mapping the rasterizer's vertex fetch applies, padded a pixel for its snap).
				// accurateBounds stays false - an AABB does not promise the geometry covers it, and the
				// read-back-skip optimization must only fire for full-cover draws.
				cmd.prep.valid = false;
				const std::int32_t strideFloats = (cmd.ctx.vertexStride > 0 ? cmd.ctx.vertexStride / std::int32_t(sizeof(float)) : 4);
				const float* v = static_cast<const float*>(cmd.ctx.vertexData) + std::size_t(firstVertex) * std::size_t(strideFloats);
				float fxMin = FLT_MAX, fxMax = -FLT_MAX, fyMin = FLT_MAX, fyMax = -FLT_MAX;
				for (std::int32_t i = 0; i < count; i++, v += strideFloats) {
					const float sx = (v[0] + 1.0f) * 0.5f * static_cast<float>(vpW) + static_cast<float>(vpX);
					const float sy = (1.0f - v[1]) * 0.5f * static_cast<float>(vpH) + static_cast<float>(vpY);
					fxMin = std::min(fxMin, sx);
					fxMax = std::max(fxMax, sx);
					fyMin = std::min(fyMin, sy);
					fyMax = std::max(fyMax, sy);
				}
				screenMinX = std::max<std::int32_t>(0, static_cast<std::int32_t>(fxMin) - 1);
				screenMinY = std::max<std::int32_t>(0, static_cast<std::int32_t>(fyMin) - 1);
				screenMaxX = std::min(g_tile.fbWidth - 1, static_cast<std::int32_t>(fxMax) + 1);
				screenMaxY = std::min(g_tile.fbHeight - 1, static_cast<std::int32_t>(fyMax) + 1);
				accurateBounds = false;
			} else {
				// For non-procedural quads, use full framebuffer bounds (conservative)
				cmd.prep.valid = false;
				screenMinX = 0;
				screenMinY = 0;
				screenMaxX = g_tile.fbWidth - 1;
				screenMaxY = g_tile.fbHeight - 1;
				accurateBounds = false;
			}

			// Scissor clip - the rectangle is top-down, like the tile rows and the framebuffer rows
			if DEATH_UNLIKELY(ctx.scissorEnabled) {
				std::int32_t scY0 = ctx.scissorRect.Y;
				std::int32_t scY1 = ctx.scissorRect.Y + ctx.scissorRect.H - 1;
				screenMinX = std::max<std::int32_t>(screenMinX, ctx.scissorRect.X);
				screenMinY = std::max(screenMinY, scY0);
				screenMaxX = std::min<std::int32_t>(screenMaxX, ctx.scissorRect.X + ctx.scissorRect.W - 1);
				screenMaxY = std::min(screenMaxY, scY1);
			}

			if DEATH_UNLIKELY(screenMinX > screenMaxX || screenMinY > screenMaxY) {
				return true; // Command is fully clipped - accepted but discarded
			}

			// PaletteRemap fast path: bake the command's palette row + tint into a pooled 256-entry LUT the
			// tile rasterizer indexes instead of calling the transpiled fragment per pixel. -1 (constraint
			// not met) keeps the generic fragment. Runs at submit time, while the caller's userData pointer
			// is still alive.
			// A quad of a few pixels (a particle, a snowflake) runs the fragment for each of them for less than the
			// table's 256 entries cost, each of those particles has a tint of its own, so its table is never reused.
			constexpr float MinPaletteLutArea = 64.0f;
			const bool smallQuad = (cmd.prep.valid && (cmd.prep.fxMax - cmd.prep.fxMin) * (cmd.prep.fyMax - cmd.prep.fyMin) < MinPaletteLutArea);
			cmd.paletteLutIndex = (ctx.paletteRemapHint && !smallQuad ? AcquirePaletteLut(cmd.ctx) : -1);

			cmd.opaqueOverwrite = (accurateBounds && ClassifyOverwrite(cmd.ctx, cmd.prep, cmd.paletteLutIndex,
				cmd.coverMinX, cmd.coverMinY, cmd.coverMaxX, cmd.coverMaxY));

			cmd.primType = type;
			cmd.firstVertex = firstVertex;
			cmd.count = count;
			cmd.viewportX = vpX;
			cmd.viewportY = vpY;
			cmd.viewportW = vpW;
			cmd.viewportH = vpH;
			cmd.screenMinX = screenMinX;
			cmd.screenMinY = screenMinY;
			cmd.screenMaxX = screenMaxX;
			cmd.screenMaxY = screenMaxY;
			cmd.boundsAreAccurate = accurateBounds;
			g_tile.commandCount++;

			BinEntry(std::uint32_t(cmdIdx), screenMinX, screenMinY, screenMaxX, screenMaxY);
			return true;
		}

		bool BeginQuadBatch(const DrawContext& ctx)
		{
			if DEATH_UNLIKELY(!g_tile.initialized || g_tile.targetBuffer == nullptr || ctx.vertexData != nullptr) {
				return false;
			}
			// The parameter block is kept as SubmitCommand() keeps it
			if (ctx.fragmentShader != nullptr && ctx.fragmentShaderUserData != nullptr &&
				(ctx.fragmentShaderUserDataSize == 0 || ctx.fragmentShaderUserDataSize > MaxFragmentShaderUserDataSize)) {
				return false;
			}
			if DEATH_UNLIKELY(g_tile.commandCount >= MaxCommands) {
				Flush();
				if (g_tile.commandCount >= MaxCommands) {
					return false;
				}
			}

			std::int32_t vpX = g_tile.viewportX, vpY = g_tile.viewportY, vpW = g_tile.viewportW, vpH = g_tile.viewportH;
			if (vpW <= 0 || vpH <= 0) {
				vpX = 0;
				vpY = 0;
				vpW = g_tile.fbWidth;
				vpH = g_tile.fbHeight;
			}

			// The command holds the context the quads share, it isn't binned itself (see AddBatchQuad())
			const std::int32_t cmdIdx = g_tile.commandCount;
			if (cmdIdx >= std::int32_t(g_tile.commands.size())) {
				g_tile.commands.emplace_back();
			}
			DeferredCommand& cmd = g_tile.commands[cmdIdx];
			cmd.ctx = ctx;
			if (ctx.fragmentShader != nullptr && ctx.fragmentShaderUserData != nullptr) {
				std::memcpy(cmd.userDataStorage, ctx.fragmentShaderUserData, ctx.fragmentShaderUserDataSize);
			}
			cmd.paletteLutIndex = (ctx.paletteRemapHint ? AcquirePaletteLut(cmd.ctx) : -1);
			cmd.prep.valid = false;
			cmd.opaqueOverwrite = false;
			cmd.primType = PrimitiveType::TriangleStrip;
			cmd.firstVertex = 0;
			cmd.count = 4;
			cmd.viewportX = vpX;
			cmd.viewportY = vpY;
			cmd.viewportW = vpW;
			cmd.viewportH = vpH;
			cmd.screenMinX = 0;
			cmd.screenMinY = 0;
			cmd.screenMaxX = -1;
			cmd.screenMaxY = -1;
			cmd.boundsAreAccurate = false;
			g_tile.commandCount++;
			g_tile.batchCommand = cmdIdx;
			return true;
		}

		void AddBatchQuad(const FFState& ff)
		{
			if DEATH_UNLIKELY(g_tile.batchCommand < 0) {
				return;
			}
			DeferredCommand& cmd = g_tile.commands[g_tile.batchCommand];
			// Everything but these is the same for the quads of the run, the context of the command stands for each of them
			cmd.ctx.ff = ff;

			if (g_tile.batchQuadCount >= std::int32_t(g_tile.batchQuads.size())) {
				g_tile.batchQuads.emplace_back();
			}
			BatchQuad& quad = g_tile.batchQuads[g_tile.batchQuadCount];
			TileInternal::PrepareQuad(cmd.ctx, cmd.viewportX, cmd.viewportY, cmd.viewportW, cmd.viewportH, quad.prep);
			if DEATH_UNLIKELY(!quad.prep.valid) {
				return;
			}

			// The same bounds and clip as a quad submitted by itself (see SubmitCommand())
			std::int32_t screenMinX = std::max<std::int32_t>(0, static_cast<std::int32_t>(quad.prep.fxMin));
			std::int32_t screenMinY = std::max<std::int32_t>(0, static_cast<std::int32_t>(quad.prep.fyMin));
			std::int32_t screenMaxX = std::min(g_tile.fbWidth - 1, static_cast<std::int32_t>(quad.prep.fxMax));
			std::int32_t screenMaxY = std::min(g_tile.fbHeight - 1, static_cast<std::int32_t>(quad.prep.fyMax));
			if DEATH_UNLIKELY(cmd.ctx.scissorEnabled) {
				screenMinX = std::max<std::int32_t>(screenMinX, cmd.ctx.scissorRect.X);
				screenMinY = std::max<std::int32_t>(screenMinY, cmd.ctx.scissorRect.Y);
				screenMaxX = std::min<std::int32_t>(screenMaxX, cmd.ctx.scissorRect.X + cmd.ctx.scissorRect.W - 1);
				screenMaxY = std::min<std::int32_t>(screenMaxY, cmd.ctx.scissorRect.Y + cmd.ctx.scissorRect.H - 1);
			}
			if DEATH_UNLIKELY(screenMinX > screenMaxX || screenMinY > screenMaxY) {
				return;
			}

			quad.command = g_tile.batchCommand;
			quad.opaqueOverwrite = ClassifyOverwrite(cmd.ctx, quad.prep, cmd.paletteLutIndex,
				quad.coverMinX, quad.coverMinY, quad.coverMaxX, quad.coverMaxY);
			BinEntry(BatchQuadBit | std::uint32_t(g_tile.batchQuadCount), screenMinX, screenMinY, screenMaxX, screenMaxY);
			g_tile.batchQuadCount++;
		}

		void EndQuadBatch()
		{
			g_tile.batchCommand = -1;
		}

		void Flush()
		{
			if DEATH_UNLIKELY(!g_tile.initialized || g_tile.commandCount == 0) {
				return;
			}

			// The target buffer must have been set via SetTargetBuffer()
			if (g_tile.targetBuffer == nullptr || g_tile.totalTiles == 0) {
				DiscardPending();
				return;
			}


			// Fix up the per-command pointers now that submissions are done for this window and neither the
			// command arena nor the LUT pool grows any further, so everything stays stable for every worker:
			// - palette-LUT pool indices resolve into pointers
			// - the self-referential ctx pointers (fragment userData, general-draw vertices) repoint at the
			//   command's own storage; they held the submit-time caller pointers (dead by now, but never
			//   dereferenced since) because arena growth may have MOVED the commands after submission
			for (std::int32_t i = 0; i < g_tile.commandCount; i++) {
				DeferredCommand& cmd = g_tile.commands[i];
				cmd.ctx.paletteLut = (cmd.paletteLutIndex >= 0 ? &g_tile.paletteLuts[cmd.paletteLutIndex] : nullptr);
				if (cmd.ctx.fragmentShader != nullptr && cmd.ctx.fragmentShaderUserData != nullptr) {
					cmd.ctx.fragmentShaderUserData = cmd.userDataStorage;
				}
				if (cmd.ctx.vertexData != nullptr) {
					cmd.ctx.vertexData = cmd.vertexStorage.data();
				}
			}
			TileInternal::BeginFlush();

#if defined(WITH_THREADS)
			// Multi-threaded tile processing using an atomic work counter
			g_tile.nextTileIndex.store(0, std::memory_order_relaxed);

			g_tile.mutex.Lock();
			g_tile.flushGeneration++;
			// Set the active count based on the successfully spawned threads
			g_tile.workersActive.store(g_tile.numSpawnedWorkers, std::memory_order_release);
			g_tile.workReady.Broadcast();
			g_tile.mutex.Unlock();

			// The main thread also processes tiles (worker slot 0)
			while (true) {
				std::int32_t idx = g_tile.nextTileIndex.fetch_add(1, std::memory_order_relaxed);
				if (idx >= g_tile.totalTiles) break;
				ProcessTile(idx, 0);
			}

			// Wait for all workers to finish
			g_tile.mutex.Lock();
			while (g_tile.workersActive.load(std::memory_order_acquire) > 0) {
				g_tile.workDone.Wait(g_tile.mutex);
			}
			g_tile.mutex.Unlock();

			// Ensure all worker pixel writes are globally visible before the engine moves on to
			// DiscardPending or flipping buffers.
			std::atomic_thread_fence(std::memory_order_acquire);
#else
			// Single-threaded fallback: process tiles sequentially
			for (std::int32_t i = 0; i < g_tile.totalTiles; i++) {
				ProcessTile(i, 0);
			}
#endif

			// Reset for the next frame
			DiscardPending();
		}

		void DiscardPending()
		{
			g_tile.commandCount = 0;
			g_tile.batchQuadCount = 0;
			g_tile.batchCommand = -1;
			for (std::int32_t i = 0; i < g_tile.totalTiles; i++) {
				g_tile.tileBins[i].clear();
			}
			// No command refers to the palette LUTs any more, but the next ones draw with the same palettes, so the
			// tables are kept: a key holds the identity and the content version of its palette, a table is found again
			// only while both match. A pool grown by a tint that changes every frame is dropped as a whole.
			constexpr std::size_t MaxKeptPaletteLuts = 64;
			if (g_tile.paletteLuts.size() > MaxKeptPaletteLuts) {
				g_tile.paletteLuts.clear();
				g_tile.paletteLutKeys.clear();
			}
			// The same for the palette rows, 4 KB each
			constexpr std::size_t MaxKeptPaletteRows = 16;
			if (g_tile.paletteRowKeys.size() > MaxKeptPaletteRows) {
				g_tile.paletteRowKeys.clear();
				g_tile.paletteRowColors.clear();
			}
		}

		std::int32_t GetPendingCommandCount()
		{
			return g_tile.commandCount;
		}
	}
}

#endif
