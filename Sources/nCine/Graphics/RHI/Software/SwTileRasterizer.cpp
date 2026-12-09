#if defined(WITH_RHI_SOFTWARE)

#include "SwTileRenderer.h"
#include "SwScanlineOps.h"
#include "../../../Base/Algorithms.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

using namespace Death::Containers;

namespace nCine::RHI::Software
{
	// The sampler/filter enums live in the parent nCine namespace; pull them in so the ported rasterizer
	// bodies can name them unqualified (this TU never sees any legacy shadow of the same names)
	using nCine::SamplerFilter;
	using nCine::SamplerWrapping;

	// Per-tile rasterization, called from SwTileRenderer::ProcessTile. All the sampling / blend / vertex
	// helpers below are file-local (internal linkage) copies of the immediate rasterizer's math kept in
	// SwRaster.cpp — the tile path is standalone, so nothing crosses the TU boundary except
	// RenderCommandToTile (external linkage), which SwTileRenderer.cpp forward-declares and calls.
	namespace TileInternal
	{
		// =====================================================================
		// Fixed-point / integer texel wrapping helpers
		// =====================================================================

		static inline std::int32_t WrapTexelFix(std::int32_t coordFix, std::int32_t texDim, SamplerWrapping mode)
		{
			std::int32_t idx = coordFix >> 16;
			switch (mode) {
				case SamplerWrapping::Repeat:
					// A power of two wraps with a mask (negative coordinates included), without the division
					if ((texDim & (texDim - 1)) == 0) {
						return idx & (texDim - 1);
					}
					idx = idx % texDim;
					if (idx < 0) idx += texDim;
					return idx;
				case SamplerWrapping::MirroredRepeat: {
					std::int32_t period = texDim * 2;
					idx = idx % period;
					if (idx < 0) idx += period;
					if (idx >= texDim) idx = period - 1 - idx;
					return idx;
				}
				default:
					if (idx < 0) return 0;
					if (idx >= texDim) return texDim - 1;
					return idx;
			}
		}

		static inline std::int32_t NormalizeRepeatFix(std::int32_t coordFix, std::int32_t texDimFix)
		{
			if ((texDimFix & (texDimFix - 1)) == 0) {
				return coordFix & (texDimFix - 1);
			}
			coordFix = coordFix % texDimFix;
			if (coordFix < 0) coordFix += texDimFix;
			return coordFix;
		}

		static inline std::int32_t AdvanceRepeatFix(std::int32_t coordFix, std::int32_t step, std::int32_t texDimFix)
		{
			coordFix += step;
			if (coordFix >= texDimFix) coordFix -= texDimFix;
			else if (coordFix < 0) coordFix += texDimFix;
			return coordFix;
		}

		static inline std::int32_t WrapTexelCoord(std::int32_t idx, std::int32_t texDim, SamplerWrapping mode)
		{
			switch (mode) {
				case SamplerWrapping::Repeat:
					if ((texDim & (texDim - 1)) == 0) {
						return idx & (texDim - 1);
					}
					idx = idx % texDim;
					if (idx < 0) idx += texDim;
					return idx;
				case SamplerWrapping::MirroredRepeat: {
					std::int32_t period = texDim * 2;
					idx = idx % period;
					if (idx < 0) idx += period;
					if (idx >= texDim) idx = period - 1 - idx;
					return idx;
				}
				default:
					if (idx < 0) return 0;
					if (idx >= texDim) return texDim - 1;
					return idx;
			}
		}

		// Float UV wrap for the generic triangle path - a verbatim copy of SwRaster.cpp's WrapUV so a
		// deferred triangle samples exactly like an immediate one (the two paths must stay bit-identical:
		// the same draw may take either depending on the deferral queue's state).
		static inline float WrapUV(float t, SamplerWrapping mode)
		{
			switch (mode) {
				case SamplerWrapping::Repeat:
					t -= std::floor(t);
					return t;
				case SamplerWrapping::MirroredRepeat: {
					float f = std::floor(t);
					t -= f;
					if (static_cast<std::int32_t>(f) & 1) t = 1.0f - t;
					return t;
				}
				default: // ClampToEdge
					if (t < 0.0f) return 0.0f;
					if (t > 1.0f) return 1.0f;
					return t;
			}
		}

		// =====================================================================
		// Bilinear sampling from 16.16 fixed-point UV coordinates
		// =====================================================================

		struct BilinearRowCtx
		{
			const std::uint8_t* row0;
			const std::uint8_t* row1;
			std::int32_t ify;
			std::int32_t fy;
		};

		static inline BilinearRowCtx PrepareBilinearRow(const std::uint8_t* texPixels, std::int32_t texW, std::int32_t texH, std::int32_t texBpp,
		                                                std::int32_t vFix, SamplerWrapping wrapT)
		{
			const std::int32_t vf = vFix - (1 << 15);
			std::int32_t y0 = vf >> 16;
			const std::int32_t fy = (vf & 0xFFFF) >> 8;
			std::int32_t y1 = WrapTexelCoord(y0 + 1, texH, wrapT);
			y0 = WrapTexelCoord(y0, texH, wrapT);
			// The two weights add up to 256, a texel sampled at its center comes out as it is
			return {
				texPixels + static_cast<std::size_t>(y0) * texW * texBpp,
				texPixels + static_cast<std::size_t>(y1) * texW * texBpp,
				256 - fy, fy
			};
		}

		static inline void SampleBilinearFixRow(const BilinearRowCtx& row, std::int32_t texW, std::int32_t texBpp,
		                                        std::int32_t uFix, SamplerWrapping wrapS,
		                                        std::uint8_t* out)
		{
			const std::int32_t uf = uFix - (1 << 15);
			std::int32_t x0 = uf >> 16;
			const std::int32_t fx = (uf & 0xFFFF) >> 8;
			std::int32_t x1 = WrapTexelCoord(x0 + 1, texW, wrapS);
			x0 = WrapTexelCoord(x0, texW, wrapS);

			const std::uint8_t* c00 = row.row0 + x0 * texBpp;
			const std::uint8_t* c10 = row.row0 + x1 * texBpp;
			const std::uint8_t* c01 = row.row1 + x0 * texBpp;
			const std::uint8_t* c11 = row.row1 + x1 * texBpp;
			std::uint8_t e00[4], e10[4], e01[4], e11[4];
			if DEATH_UNLIKELY(texBpp != 4) {
				SwExpandTexel(e00, c00, texBpp); c00 = e00;
				SwExpandTexel(e10, c10, texBpp); c10 = e10;
				SwExpandTexel(e01, c01, texBpp); c01 = e01;
				SwExpandTexel(e11, c11, texBpp); c11 = e11;
			}

			const std::int32_t ifx = 256 - fx;
			const std::int32_t w00 = ifx * row.ify;
			const std::int32_t w10 = fx * row.ify;
			const std::int32_t w01 = ifx * row.fy;
			const std::int32_t w11 = fx * row.fy;

			out[0] = static_cast<std::uint8_t>((c00[0] * w00 + c10[0] * w10 + c01[0] * w01 + c11[0] * w11) >> 16);
			out[1] = static_cast<std::uint8_t>((c00[1] * w00 + c10[1] * w10 + c01[1] * w01 + c11[1] * w11) >> 16);
			out[2] = static_cast<std::uint8_t>((c00[2] * w00 + c10[2] * w10 + c01[2] * w01 + c11[2] * w11) >> 16);
			out[3] = static_cast<std::uint8_t>((c00[3] * w00 + c10[3] * w10 + c01[3] * w01 + c11[3] * w11) >> 16);
		}

		// SampleBilinearFixRow() along a row of a 4-byte texture. Its four-weight sum factors into
		// ifx * (c00 * ify + c01 * fy) + fx * (c10 * ify + c11 * fy), the same integer, and the two vertical halves stay the
		// same for every pixel between the same two texel columns - most of them when the texture is magnified - so they're
		// worked out once for those, only the horizontal half per pixel.
		// The right column of a pixel is the left one of the next pixel one texel further, which it takes over, and with
		// fx == 0 the right column has no weight at all, so it isn't worked out until a pixel needs it.
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
		// With the detail reduced, a texture magnified more than twice across (a soft glow stretched over the screen) is
		// filtered only in every second, fourth or eighth screen column, as much as it's magnified, and the pixels between
		// are interpolated from those - the same as the filter as long as no texel edge lies between two of them. Returns
		// the binary logarithm of that step, 0 for a texture filtered in every column.
		static std::int32_t MagnifiedSampleShift(std::int32_t dtxFix)
		{
			const std::int32_t step = (dtxFix < 0 ? -dtxFix : dtxFix);
			return (step < 8192 ? 3 : (step < 16384 ? 2 : (step < 32768 ? 1 : 0)));
		}

		// a + (b - a) * t / 2^shift for each byte, two of them to a multiply (no lane gets past 255 * 8)
		static inline std::uint32_t LerpBytes(std::uint32_t a, std::uint32_t b, std::uint32_t t, std::int32_t shift)
		{
			const std::uint32_t it = (1u << shift) - t;
			const std::uint32_t low = (((a & 0x00FF00FFu) * it + (b & 0x00FF00FFu) * t) >> shift) & 0x00FF00FFu;
			const std::uint32_t high = ((((a >> 8) & 0x00FF00FFu) * it + ((b >> 8) & 0x00FF00FFu) * t) << (8 - shift)) & 0xFF00FF00u;
			return low | high;
		}

		// The pixels of a span between its sampled screen columns (see MagnifiedSampleShift()), from the column at or before
		// its first pixel to the one at or after its last; sampleAt(i) gives the pixel i of the span, which may lie outside it
		template<class SampleFn>
		static inline void InterpolateSampledColumns(std::uint32_t* out, std::int32_t count, std::int32_t screenX, std::int32_t shift, SampleFn sampleAt)
		{
			const std::int32_t step = (1 << shift);
			std::int32_t base = -(screenX & (step - 1));
			std::uint32_t a = sampleAt(base);
			while (base < count) {
				const std::uint32_t b = sampleAt(base + step);
				const std::int32_t from = std::max<std::int32_t>(base, 0), to = std::min<std::int32_t>(base + step, count);
				for (std::int32_t i = from; i < to; i++) {
					out[i] = LerpBytes(a, b, std::uint32_t(i - base), shift);
				}
				a = b;
				base += step;
			}
		}
#endif

		static DEATH_NEVER_INLINE void GatherBilinearRowRgba(const BilinearRowCtx& row, std::int32_t texW, std::int32_t txFix, std::int32_t dtxFix,
			SamplerWrapping wrapS, std::uint8_t* out, std::int32_t count, std::int32_t screenX)
		{
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			const std::int32_t sampleShift = MagnifiedSampleShift(dtxFix);
#else
			static_cast<void>(screenX);
#endif
			// Texel for pixel (text and pictures placed on whole pixels): fx and fy are 0 for every pixel, so the sum is
			// the top left texel times 256 * 256, the texel itself
			if (dtxFix == 65536 && row.fy == 0 && (((txFix - (1 << 15)) & 0xFFFF) >> 8) == 0) {
				for (std::int32_t i = 0; i < count; i++, txFix += dtxFix, out += 4) {
					std::memcpy(out, row.row0 + WrapTexelCoord((txFix - (1 << 15)) >> 16, texW, wrapS) * 4, 4);
				}
				return;
			}

			const auto blendColumn = [&row](std::int32_t column, std::int32_t* dst) {
				const std::uint8_t* c0 = row.row0 + column * 4;
				const std::uint8_t* c1 = row.row1 + column * 4;
				for (std::int32_t c = 0; c < 4; c++) {
					dst[c] = c0[c] * row.ify + c1[c] * row.fy;
				}
			};

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			if (sampleShift != 0) {
				// Only the sampled columns go through the filter (see MagnifiedSampleShift()), the loop below took a turn
				// with all its state in memory for each pixel
				InterpolateSampledColumns(reinterpret_cast<std::uint32_t*>(out), count, screenX, sampleShift, [&](std::int32_t i) {
					const std::int32_t uf = txFix + i * dtxFix - (1 << 15);
					const std::int32_t fx = (uf & 0xFFFF) >> 8;
					std::int32_t top[4], bottom[4];
					blendColumn(WrapTexelCoord(uf >> 16, texW, wrapS), top);
					std::uint8_t pixel[4];
					if (fx == 0) {
						for (std::int32_t c = 0; c < 4; c++) {
							pixel[c] = static_cast<std::uint8_t>(top[c] >> 8);
						}
					} else {
						blendColumn(WrapTexelCoord((uf >> 16) + 1, texW, wrapS), bottom);
						const std::int32_t ifx = 256 - fx;
						for (std::int32_t c = 0; c < 4; c++) {
							pixel[c] = static_cast<std::uint8_t>((top[c] * ifx + bottom[c] * fx) >> 16);
						}
					}
					std::uint32_t word;
					std::memcpy(&word, pixel, sizeof(word));
					return word;
				});
				return;
			}
#endif

			std::int32_t lastX = INT32_MIN;
			bool hasBottom = false;
			std::int32_t top[4] = {}, bottom[4] = {};
			for (std::int32_t i = 0; i < count; i++, txFix += dtxFix, out += 4) {
				const std::int32_t uf = txFix - (1 << 15);
				const std::int32_t x = uf >> 16;
				const std::int32_t fx = (uf & 0xFFFF) >> 8;
				if (x != lastX) {
					if (x == lastX + 1 && hasBottom) {
						std::memcpy(top, bottom, sizeof(top));
					} else {
						blendColumn(WrapTexelCoord(x, texW, wrapS), top);
					}
					lastX = x;
					hasBottom = false;
				}
				if (fx == 0) {
					// (top * 256 + bottom * 0) >> 16
					out[0] = static_cast<std::uint8_t>(top[0] >> 8);
					out[1] = static_cast<std::uint8_t>(top[1] >> 8);
					out[2] = static_cast<std::uint8_t>(top[2] >> 8);
					out[3] = static_cast<std::uint8_t>(top[3] >> 8);
					continue;
				}
				if (!hasBottom) {
					blendColumn(WrapTexelCoord(x + 1, texW, wrapS), bottom);
					hasBottom = true;
				}
				const std::int32_t ifx = 256 - fx;
				out[0] = static_cast<std::uint8_t>((top[0] * ifx + bottom[0] * fx) >> 16);
				out[1] = static_cast<std::uint8_t>((top[1] * ifx + bottom[1] * fx) >> 16);
				out[2] = static_cast<std::uint8_t>((top[2] * ifx + bottom[2] * fx) >> 16);
				out[3] = static_cast<std::uint8_t>((top[3] * ifx + bottom[3] * fx) >> 16);
			}
		}

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
		// GatherBilinearRowRgba(), TintScanline() and the contributions of the additive pair (see
		// AdditiveContributionScanline() below) of a texture magnified at least twice across with the detail reduced:
		// the three of them only for each sampled column, the pixels between are interpolated from those
		static DEATH_NEVER_INLINE void GatherAdditiveContributionRow(const BilinearRowCtx& row, std::int32_t texW, std::int32_t txFix,
			std::int32_t dtxFix, SamplerWrapping wrapS, std::uint8_t* out, std::int32_t count, std::int32_t screenX, bool tinted,
			const std::int32_t* tint)
		{
			const auto div255 = [](std::int32_t x) { return (x + 1 + (x >> 8)) >> 8; };
			InterpolateSampledColumns(reinterpret_cast<std::uint32_t*>(out), count, screenX, std::max<std::int32_t>(MagnifiedSampleShift(dtxFix), 1), [&](std::int32_t i) {
				const std::int32_t uf = txFix + i * dtxFix - (1 << 15);
				const std::int32_t x = uf >> 16;
				const std::int32_t fx = (uf & 0xFFFF) >> 8;
				const std::uint8_t* c00 = row.row0 + WrapTexelCoord(x, texW, wrapS) * 4;
				const std::uint8_t* c01 = row.row1 + WrapTexelCoord(x, texW, wrapS) * 4;
				std::int32_t pixel[4];
				if (fx == 0) {
					for (std::int32_t c = 0; c < 4; c++) {
						pixel[c] = (c00[c] * row.ify + c01[c] * row.fy) >> 8;
					}
				} else {
					const std::uint8_t* c10 = row.row0 + WrapTexelCoord(x + 1, texW, wrapS) * 4;
					const std::uint8_t* c11 = row.row1 + WrapTexelCoord(x + 1, texW, wrapS) * 4;
					const std::int32_t ifx = 256 - fx;
					for (std::int32_t c = 0; c < 4; c++) {
						pixel[c] = ((c00[c] * row.ify + c01[c] * row.fy) * ifx + (c10[c] * row.ify + c11[c] * row.fy) * fx) >> 16;
					}
				}
				if (tinted) {
					for (std::int32_t c = 0; c < 4; c++) {
						pixel[c] = (pixel[c] * tint[c]) >> 8;
					}
				}
				const std::int32_t a = pixel[3];
				const std::uint8_t bytes[4] = { std::uint8_t(div255(pixel[0] * a)), std::uint8_t(div255(pixel[1] * a)),
					std::uint8_t(div255(pixel[2] * a)), std::uint8_t(div255(a * a)) };
				std::uint32_t word;
				std::memcpy(&word, bytes, sizeof(word));
				return word;
			});
		}
#endif

		// Float-coordinate bilinear sample for the generic triangle path - a verbatim copy of
		// SwRaster.cpp's SampleBilinearFloat (see WrapUV above for why the copies must match).
		static inline void SampleBilinearFloat(const std::uint8_t* texPixels, std::int32_t texW, std::int32_t texH, std::int32_t texBpp,
		                                       float u, float v,
		                                       SamplerWrapping wrapS, SamplerWrapping wrapT,
		                                       std::uint8_t* out)
		{
			const float uf = u * texW - 0.5f;
			const float vf = v * texH - 0.5f;

			std::int32_t x0 = static_cast<std::int32_t>(std::floor(uf));
			std::int32_t y0 = static_cast<std::int32_t>(std::floor(vf));

			std::int32_t fx = static_cast<std::int32_t>((uf - x0) * 256.0f + 0.5f);
			std::int32_t fy = static_cast<std::int32_t>((vf - y0) * 256.0f + 0.5f);
			if (fx < 0) fx = 0; if (fx > 256) fx = 256;
			if (fy < 0) fy = 0; if (fy > 256) fy = 256;

			std::int32_t x1 = WrapTexelCoord(x0 + 1, texW, wrapS);
			std::int32_t y1 = WrapTexelCoord(y0 + 1, texH, wrapT);
			x0 = WrapTexelCoord(x0, texW, wrapS);
			y0 = WrapTexelCoord(y0, texH, wrapT);

			const std::uint8_t* c00 = texPixels + (static_cast<std::size_t>(y0) * texW + x0) * texBpp;
			const std::uint8_t* c10 = texPixels + (static_cast<std::size_t>(y0) * texW + x1) * texBpp;
			const std::uint8_t* c01 = texPixels + (static_cast<std::size_t>(y1) * texW + x0) * texBpp;
			const std::uint8_t* c11 = texPixels + (static_cast<std::size_t>(y1) * texW + x1) * texBpp;
			std::uint8_t e00[4], e10[4], e01[4], e11[4];
			if DEATH_UNLIKELY(texBpp != 4) {
				SwExpandTexel(e00, c00, texBpp); c00 = e00;
				SwExpandTexel(e10, c10, texBpp); c10 = e10;
				SwExpandTexel(e01, c01, texBpp); c01 = e01;
				SwExpandTexel(e11, c11, texBpp); c11 = e11;
			}

			const std::int32_t ifx = 256 - fx;
			const std::int32_t ify = 256 - fy;
			const std::int32_t w00 = ifx * ify;
			const std::int32_t w10 = fx * ify;
			const std::int32_t w01 = ifx * fy;
			const std::int32_t w11 = fx * fy;

			out[0] = static_cast<std::uint8_t>((c00[0] * w00 + c10[0] * w10 + c01[0] * w01 + c11[0] * w11) >> 16);
			out[1] = static_cast<std::uint8_t>((c00[1] * w00 + c10[1] * w10 + c01[1] * w01 + c11[1] * w11) >> 16);
			out[2] = static_cast<std::uint8_t>((c00[2] * w00 + c10[2] * w10 + c01[2] * w01 + c11[2] * w11) >> 16);
			out[3] = static_cast<std::uint8_t>((c00[3] * w00 + c10[3] * w10 + c01[3] * w01 + c11[3] * w11) >> 16);
		}

		static inline void SampleBilinearFix(const std::uint8_t* texPixels, std::int32_t texW, std::int32_t texH, std::int32_t texBpp,
		                                     std::int32_t uFix, std::int32_t vFix,
		                                     SamplerWrapping wrapS, SamplerWrapping wrapT,
		                                     std::uint8_t* out)
		{
			const std::int32_t uf = uFix - (1 << 15);
			const std::int32_t vf = vFix - (1 << 15);
			std::int32_t x0 = uf >> 16;
			std::int32_t y0 = vf >> 16;
			const std::int32_t fx = (uf & 0xFFFF) >> 8;
			const std::int32_t fy = (vf & 0xFFFF) >> 8;
			std::int32_t x1 = WrapTexelCoord(x0 + 1, texW, wrapS);
			std::int32_t y1 = WrapTexelCoord(y0 + 1, texH, wrapT);
			x0 = WrapTexelCoord(x0, texW, wrapS);
			y0 = WrapTexelCoord(y0, texH, wrapT);

			const std::uint8_t* c00 = texPixels + (static_cast<std::size_t>(y0) * texW + x0) * texBpp;
			const std::uint8_t* c10 = texPixels + (static_cast<std::size_t>(y0) * texW + x1) * texBpp;
			const std::uint8_t* c01 = texPixels + (static_cast<std::size_t>(y1) * texW + x0) * texBpp;
			const std::uint8_t* c11 = texPixels + (static_cast<std::size_t>(y1) * texW + x1) * texBpp;
			std::uint8_t f00[4], f10[4], f01[4], f11[4];
			if DEATH_UNLIKELY(texBpp != 4) {
				SwExpandTexel(f00, c00, texBpp); c00 = f00;
				SwExpandTexel(f10, c10, texBpp); c10 = f10;
				SwExpandTexel(f01, c01, texBpp); c01 = f01;
				SwExpandTexel(f11, c11, texBpp); c11 = f11;
			}

			const std::int32_t ifx = 256 - fx;
			const std::int32_t ify = 256 - fy;
			const std::int32_t w00 = ifx * ify;
			const std::int32_t w10 = fx * ify;
			const std::int32_t w01 = ifx * fy;
			const std::int32_t w11 = fx * fy;

			out[0] = static_cast<std::uint8_t>((c00[0] * w00 + c10[0] * w10 + c01[0] * w01 + c11[0] * w11) >> 16);
			out[1] = static_cast<std::uint8_t>((c00[1] * w00 + c10[1] * w10 + c01[1] * w01 + c11[1] * w11) >> 16);
			out[2] = static_cast<std::uint8_t>((c00[2] * w00 + c10[2] * w10 + c01[2] * w01 + c11[2] * w11) >> 16);
			out[3] = static_cast<std::uint8_t>((c00[3] * w00 + c10[3] * w10 + c01[3] * w01 + c11[3] * w11) >> 16);
		}

		// Scanline blending and tinting use the CPU-dispatched implementations shared with the immediate
		// rasterizer (SwScanlineOps.h): the previous per-TU copies here were NEON-or-scalar, which left the
		// x86 desktop build running the hottest inner loops scalar while SwRaster.cpp's SSE2/AVX2 code idled.

		// A scanline of index bytes stored as their table entries, four per step. Its own function, so that the
		// registers hold the pixels instead of the state of the caller (on a CPU with few of them).
		static DEATH_NEVER_INLINE void CopyLutScanline(std::uint8_t* DEATH_RESTRICT dst, const std::uint8_t* DEATH_RESTRICT srcIdx, std::int32_t count,
			const std::uint8_t (*DEATH_RESTRICT packed)[4])
		{
			std::int32_t i = 0;
			for (; i + 4 <= count; i += 4, dst += 16) {
				std::uint32_t c0, c1, c2, c3;
				std::memcpy(&c0, packed[srcIdx[i]], 4);
				std::memcpy(&c1, packed[srcIdx[i + 1]], 4);
				std::memcpy(&c2, packed[srcIdx[i + 2]], 4);
				std::memcpy(&c3, packed[srcIdx[i + 3]], 4);
				std::memcpy(dst, &c0, 4);
				std::memcpy(dst + 4, &c1, 4);
				std::memcpy(dst + 8, &c2, 4);
				std::memcpy(dst + 12, &c3, 4);
			}
			for (; i < count; i++, dst += 4) {
				std::memcpy(dst, packed[srcIdx[i]], 4);
			}
		}

#if !defined(WITH_THREADS)
		/*
			Rows of an R8 index texture already looked up through a palette table, for the draws whose pixel is the table
			entry itself (blending off, one texel a pixel): those copy the row instead of looking every pixel up again,
			frame after frame, and most of a level is such tiles of one tile set under one table. A row is filled when a
			draw first reads it. Keyed by the identity and content version of the texture and the serial of the table (a
			palette that changes, at runtime too, makes a new table), one texture at a time and only up to a size. Not
			in a threaded build, whose workers would fill the same row at once.
		*/
		struct ExpandedIndexTexture
		{
			std::uint32_t TextureId;
			std::uint32_t TextureVersion;
			std::uint32_t LutSerial;
			std::int32_t Width;
			std::int32_t Height;
			std::unique_ptr<std::uint32_t[]> Pixels;
			std::size_t PixelCapacity;
			std::unique_ptr<std::uint8_t[]> RowFilled;
			std::int32_t RowCapacity;
			// The flush it was last read in, another texture or table doesn't take it over in the same one
			std::uint32_t LastFlush;
		};

		ExpandedIndexTexture g_expandedTexture;
		std::uint32_t g_flushSerial;

#	if defined(RHI_SOFTWARE_REDUCED_DETAIL)
		// The tile of the flush whose every even row and the odd row below it held the same pixels after the last command
		// drawn into it, see DrawAffineQuadTile(), and whether that holds for the command being drawn now
		struct PairedRowsTile
		{
			std::int32_t TileX, TileY;
			std::uint32_t Flush;
			bool Valid;
		};
		PairedRowsTile g_pairedRowsTile;
		bool g_pairedRowsBefore;
#	endif

		// Returns the rows of the texture under the table, or nullptr if they can't be kept
		static ExpandedIndexTexture* AcquireExpandedTexture(const SwTexture* texture, const SwPaletteLut& lut, std::int32_t texW, std::int32_t texH)
		{
#	if defined(DEATH_TARGET_DOS)
			// 8 MB at most, a PC has the memory: the atlas of a level with over a thousand tiles (1020x1088) didn't fit in 4 MB,
			// and its tiles were all looked up again in every frame
			constexpr std::size_t MaxTexels = 2048 * 1024;
#	else
			// 4 MB at most
			constexpr std::size_t MaxTexels = 1024 * 1024;
#	endif

			ExpandedIndexTexture& e = g_expandedTexture;
			if (texture == nullptr || lut.serial == 0) {
				return nullptr;
			}
			if (e.TextureId != texture->GetUniqueId() || e.TextureVersion != texture->GetContentVersion() || e.LutSerial != lut.serial ||
				e.Width != texW || e.Height != texH) {
				const std::size_t texels = std::size_t(texW) * std::size_t(texH);
				// Two keys taking turns would refill rows all the time, the second one goes the slow way instead
				if (texels > MaxTexels || (e.LastFlush == g_flushSerial && e.LutSerial != 0)) {
					return nullptr;
				}
				if (texels > e.PixelCapacity) {
					e.Pixels.reset(new std::uint32_t[texels]);
					e.PixelCapacity = texels;
				}
				if (texH > e.RowCapacity) {
					e.RowFilled.reset(new std::uint8_t[texH]);
					e.RowCapacity = texH;
				}
				std::memset(e.RowFilled.get(), 0, std::size_t(texH));
				e.TextureId = texture->GetUniqueId();
				e.TextureVersion = texture->GetContentVersion();
				e.LutSerial = lut.serial;
				e.Width = texW;
				e.Height = texH;
			}

			e.LastFlush = g_flushSerial;
			return &e;
		}

		// Returns row srcY of the texture under the table, filling it from texRow first if no draw has read it yet
		static DEATH_ALWAYS_INLINE const std::uint32_t* GetExpandedRow(ExpandedIndexTexture& e, const SwPaletteLut& lut, const std::uint8_t* texRow, std::int32_t srcY)
		{
			std::uint32_t* row = e.Pixels.get() + std::size_t(srcY) * std::size_t(e.Width);
			if (!e.RowFilled[srcY]) {
				CopyLutScanline(reinterpret_cast<std::uint8_t*>(row), texRow, e.Width, lut.packed);
				e.RowFilled[srcY] = 1;
			}
			return row;
		}
#endif

		// The fast blend pair over a staged scanline whose colors are all black (a black tint: shadows, dimmed frames), the
		// same bytes as BlendScanlineSrcAlpha(): each channel is dst * (255 - sA) >> 8, the alpha sA * 255 more, two
		// channels to a multiply (no lane gets past 255 * 255)
		static void BlendScanlineDarken(std::uint8_t* dst, const std::uint8_t* src, std::int32_t count)
		{
			for (; count > 0; count--, dst += 4, src += 4) {
				const std::uint32_t sA = src[3];
				if (sA == 0) {
					continue;
				}
				const std::uint32_t inv = 255 - sA;
				std::uint32_t d;
				std::memcpy(&d, dst, sizeof(d));
#	if defined(DEATH_TARGET_BIG_ENDIAN)
				const std::uint32_t low = (((d & 0x00FF00FFu) * inv + sA * 255) >> 8) & 0x00FF00FFu;
				const std::uint32_t high = (((d >> 8) & 0x00FF00FFu) * inv) & 0xFF00FF00u;
#	else
				const std::uint32_t low = (((d & 0x00FF00FFu) * inv) >> 8) & 0x00FF00FFu;
				const std::uint32_t high = (((d >> 8) & 0x00FF00FFu) * inv + ((sA * 255) << 16)) & 0xFF00FF00u;
#	endif
				const std::uint32_t result = low | high;
				std::memcpy(dst, &result, sizeof(result));
			}
		}

		// The premultiplied pair over a staged scanline, the same bytes as the per-pixel path: src + dst * (255 - srcAlpha) / 255
		// for each channel, a transparent texel leaves the destination alone and an opaque one replaces it
		static void BlendScanlinePremultiplied(std::uint8_t* dst, const std::uint8_t* src, std::int32_t count)
		{
			// (t + 1 + (t >> 8)) >> 8 is t / 255 for every t up to 255 * 255
			const auto div255 = [](std::int32_t t) { return (t + 1 + (t >> 8)) >> 8; };
			for (; count > 0; count--, dst += 4, src += 4) {
				const std::int32_t sA = src[3];
				if (sA == 0) {
					continue;
				}
				if (sA == 255) {
					std::memcpy(dst, src, 4);
					continue;
				}
				const std::int32_t inv = 255 - sA;
				dst[0] = static_cast<std::uint8_t>(std::min<std::int32_t>(src[0] + div255(dst[0] * inv), 255));
				dst[1] = static_cast<std::uint8_t>(std::min<std::int32_t>(src[1] + div255(dst[1] * inv), 255));
				dst[2] = static_cast<std::uint8_t>(std::min<std::int32_t>(src[2] + div255(dst[2] * inv), 255));
				dst[3] = static_cast<std::uint8_t>(std::min<std::int32_t>(sA + div255(dst[3] * inv), 255));
			}
		}

		// One factor of the blend for a channel of a pixel, 0 to 255; a color factor of the alpha channel is the alpha
		static DEATH_ALWAYS_INLINE std::int32_t BlendFactorValue(SwBlendFactor factor, std::int32_t srcChannel, std::int32_t dstChannel,
			std::int32_t srcAlpha, std::int32_t dstAlpha)
		{
			switch (factor) {
				case SwBlendFactor::Zero:				return 0;
				case SwBlendFactor::One:				return 255;
				case SwBlendFactor::SrcColor:			return srcChannel;
				case SwBlendFactor::OneMinusSrcColor:	return 255 - srcChannel;
				case SwBlendFactor::DstColor:			return dstChannel;
				case SwBlendFactor::OneMinusDstColor:	return 255 - dstChannel;
				case SwBlendFactor::SrcAlpha:			return srcAlpha;
				case SwBlendFactor::OneMinusSrcAlpha:	return 255 - srcAlpha;
				case SwBlendFactor::DstAlpha:			return dstAlpha;
				case SwBlendFactor::OneMinusDstAlpha:	return 255 - dstAlpha;
				default:								return 255;
			}
		}

		// A pixel under any pair of blend factors in integers, src * srcFactor + dst * dstFactor saturating at 255. The color
		// factors (the multiplied and the screened layers of JJ2+) were taken as One before, a multiplied layer was drawn over.
		static DEATH_ALWAYS_INLINE void BlendPixelGenericFactors(std::uint8_t* dst, const std::uint8_t* src, SwBlendFactor srcFactor, SwBlendFactor dstFactor)
		{
			const std::int32_t sA = src[3], dA = dst[3];
			for (std::int32_t c = 0; c < 4; c++) {
				const std::int32_t s = src[c], d = dst[c];
				const std::int32_t t = s * BlendFactorValue(srcFactor, s, d, sA, dA) + d * BlendFactorValue(dstFactor, s, d, sA, dA);
				// (t + 1 + (t >> 8)) >> 8 is t / 255 for every t up to 255 * 255, anything above saturates anyway
				dst[c] = static_cast<std::uint8_t>(t >= 255 * 255 ? 255 : (t + 1 + (t >> 8)) >> 8);
			}
		}

		// The saturating sum of each of the four bytes at once
		static DEATH_ALWAYS_INLINE std::uint32_t AddBytesSaturated(std::uint32_t a, std::uint32_t b)
		{
			// The sum of the low 7 bits of each byte can't carry into the next byte, the carry out of the top bit is the majority of
			// the two top bits and that carry
			const std::uint32_t low = (a & 0x7F7F7F7Fu) + (b & 0x7F7F7F7Fu);
			const std::uint32_t carry = ((a & b) | ((a | b) & low)) & 0x80808080u;
			const std::uint32_t sum = low ^ ((a ^ b) & 0x80808080u);
			return sum | ((carry >> 7) * 0xFFu);
		}

		// Any pair of blend factors over a staged scanline, a transparent texel leaves the destination alone as in the other blends
		static void BlendScanlineGenericFactors(std::uint8_t* dst, const std::uint8_t* src, std::int32_t count, SwBlendFactor srcFactor, SwBlendFactor dstFactor)
		{
			if (srcFactor == SwBlendFactor::One && dstFactor == SwBlendFactor::One) {
				// The sum of the two, which (s * 255 + d * 255) / 255 above is, saturating, a dodged layer of JJ2+
				for (; count > 0; count--, dst += 4, src += 4) {
					if (src[3] != 0) {
						std::uint32_t a, b;
						std::memcpy(&a, dst, sizeof(a));
						std::memcpy(&b, src, sizeof(b));
						const std::uint32_t result = AddBytesSaturated(a, b);
						std::memcpy(dst, &result, sizeof(result));
					}
				}
				return;
			}
			// (t + 1 + (t >> 8)) >> 8 is t / 255 for every t up to 255 * 255, anything above saturates anyway
			const auto divide255 = [](std::int32_t t) {
				return static_cast<std::uint8_t>(t >= 255 * 255 ? 255 : (t + 1 + (t >> 8)) >> 8);
			};
			if (srcFactor == SwBlendFactor::DstColor && dstFactor == SwBlendFactor::OneMinusSrcAlpha) {
				// Multiplied, s * d + d * (255 - srcAlpha) of the loop below is d * (s + 255 - srcAlpha)
				for (; count > 0; count--, dst += 4, src += 4) {
					const std::int32_t sA = src[3];
					if (sA != 0) {
						const std::int32_t inv = 255 - sA;
						dst[0] = divide255(dst[0] * (src[0] + inv));
						dst[1] = divide255(dst[1] * (src[1] + inv));
						dst[2] = divide255(dst[2] * (src[2] + inv));
						dst[3] = divide255(dst[3] * (sA + inv));
					}
				}
				return;
			}
			if (srcFactor == SwBlendFactor::One && dstFactor == SwBlendFactor::OneMinusSrcColor) {
				// Screened, s * 255 + d * (255 - s)
				for (; count > 0; count--, dst += 4, src += 4) {
					if (src[3] != 0) {
						for (std::int32_t c = 0; c < 4; c++) {
							const std::int32_t s = src[c];
							dst[c] = divide255(s * 255 + dst[c] * (255 - s));
						}
					}
				}
				return;
			}
			for (; count > 0; count--, dst += 4, src += 4) {
				if (src[3] != 0) {
					BlendPixelGenericFactors(dst, src, srcFactor, dstFactor);
				}
			}
		}

		// The additive pair over a staged scanline, a transparent texel leaves the destination alone
		static void BlendScanlineAdditive(std::uint8_t* dst, const std::uint8_t* src, std::int32_t count)
		{
			for (std::int32_t i = 0; i < count; i++, dst += 4, src += 4) {
				if (src[3] != 0) {
					SwBlendAdditivePixel(dst, src[0], src[1], src[2], src[3]);
				}
			}
		}

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
		// BlendScanlineAdditive() in two halves, for a staged scanline blended into more than one row: the bytes the
		// additive pair adds, floor(src * srcAlpha / 255) as SwBlendAdditivePixel() works them out, replace the source
		// in place, and are then added to each row
		static void AdditiveContributionScanline(std::uint8_t* buf, std::int32_t count)
		{
			const auto div255 = [](std::int32_t x) { return (x + 1 + (x >> 8)) >> 8; };
			for (; count > 0; count--, buf += 4) {
				const std::int32_t a = buf[3];
				buf[0] = static_cast<std::uint8_t>(div255(buf[0] * a));
				buf[1] = static_cast<std::uint8_t>(div255(buf[1] * a));
				buf[2] = static_cast<std::uint8_t>(div255(buf[2] * a));
				buf[3] = static_cast<std::uint8_t>(div255(a * a));
			}
		}

		// Adds the bytes of AdditiveContributionScanline() to the destination, each saturating at 255, all four at once
		static void AddScanlineSaturated(std::uint8_t* dst, const std::uint8_t* add, std::int32_t count)
		{
			for (; count > 0; count--, dst += 4, add += 4) {
				std::uint32_t a, b;
				std::memcpy(&b, add, sizeof(b));
				if (b == 0) {
					continue;
				}
				std::memcpy(&a, dst, sizeof(a));
				const std::uint32_t result = AddBytesSaturated(a, b);
				std::memcpy(dst, &result, sizeof(result));
			}
		}
#endif

		// =====================================================================
		// PaletteRemap LUT fast path
		// Applies the per-command table SwTileRenderer::SubmitCommand baked (ctx.paletteLut) in place of
		// the transpiled fragment: the whole palette + tint math collapses to indexing by the raw texel's
		// index byte. Output is bit-identical to the fragment (the table replicates its float math).
		// =====================================================================

		static inline void ApplyPaletteLutPixel(const SwPaletteLut& lut, std::uint8_t* px)
		{
			// Read both source bytes before writing: the index/alpha offsets may address any of the four
			const std::uint8_t* entry = lut.packed[px[lut.indexByteOffset]];
			if (lut.alphaByteOffset >= 0) {
				// Per-pixel source alpha (RG8 index textures: swizzle maps .a to the texel's alpha byte).
				// The 255 / 0 shortcuts are exact: 255/255 == 1.0 is the factor baked into entry[3], and a
				// zero source alpha multiplies through to a quantized 0.
				const std::uint8_t alphaByte = px[lut.alphaByteOffset];
				const std::uint8_t idx = px[lut.indexByteOffset];
				px[0] = entry[0];
				px[1] = entry[1];
				px[2] = entry[2];
				if (alphaByte == 255) {
					px[3] = entry[3];
				} else if (alphaByte == 0) {
					px[3] = 0;
				} else {
					// Exactly the fragment's (palette.a * src.a) * tint.a, quantized like packColor
					const float palA = lut.palAlphaByte[idx] / 255.0f;
					const float srcA = alphaByte / 255.0f;
					px[3] = SwQuantizeColor((palA * srcA) * lut.tintAlpha);
				}
			} else {
				// Constant source alpha: the entire output pixel is the 4-byte table entry
				px[0] = entry[0];
				px[1] = entry[1];
				px[2] = entry[2];
				px[3] = entry[3];
			}
		}

		static void ApplyPaletteLutScanline(const SwPaletteLut& lut, std::uint8_t* scanBuf, std::int32_t width)
		{
			if (lut.alphaByteOffset < 0) {
				const std::int32_t indexByteOffset = lut.indexByteOffset;
				for (std::int32_t i = 0; i < width; i++) {
					std::uint8_t* px = &scanBuf[i * 4];
					std::memcpy(px, lut.packed[px[indexByteOffset]], 4);
				}
			} else {
				for (std::int32_t i = 0; i < width; i++) {
					ApplyPaletteLutPixel(lut, &scanBuf[i * 4]);
				}
			}
		}

		// Fused gather + palette LUT for one texel of a nearest-sampled PaletteRemap draw: reads the index
		// (and source-alpha) byte straight from the texture STORE and writes the final LUT'd pixel, skipping
		// the intermediate 4-byte expansion the two-pass gather-then-ApplyPaletteLut pair produced. The
		// store-byte selection mirrors SwExpandTexel exactly (a LUT byte offset beyond the store width reads
		// the constant 255 fill), so the output is bit-identical to the two-pass path for every store width.
		static DEATH_ALWAYS_INLINE void FusedPaletteLutTexel(const SwPaletteLut& lut, const std::uint8_t* DEATH_RESTRICT src,
		                                                     std::int32_t texBpp, std::uint8_t* DEATH_RESTRICT dst)
		{
			const std::uint8_t idx = (lut.indexByteOffset < texBpp ? src[lut.indexByteOffset] : std::uint8_t(255));
			const std::uint8_t* entry = lut.packed[idx];
			if (lut.alphaByteOffset < 0) {
				// Constant source alpha: the entire output pixel is the 4-byte table entry
				std::memcpy(dst, entry, 4);
			} else {
				const std::uint8_t alphaByte = (lut.alphaByteOffset < texBpp ? src[lut.alphaByteOffset] : std::uint8_t(255));
				dst[0] = entry[0];
				dst[1] = entry[1];
				dst[2] = entry[2];
				if (alphaByte == 255) {
					dst[3] = entry[3];
				} else if (alphaByte == 0) {
					dst[3] = 0;
				} else {
					// Exactly the fragment's (palette.a * src.a) * tint.a, quantized like packColor
					const float palA = lut.palAlphaByte[idx] / 255.0f;
					const float srcA = alphaByte / 255.0f;
					dst[3] = SwQuantizeColor((palA * srcA) * lut.tintAlpha);
				}
			}
		}

		// Fused gather + palette LUT + fast blend for one texel: FusedPaletteLutTexel's output blended
		// straight over the destination pixel with the SrcAlpha / OneMinusSrcAlpha pair (or stored as-is
		// when blending is off), replacing the scanline staging + BlendScanlineSrcAlpha pass. The blend
		// math and its 0 / 255 alpha shortcuts are byte-for-byte the scalar reference of the SIMD scanline
		// blenders (see SwRaster.cpp's quantization contract), so the result is bit-identical to the
		// two-pass form - and a transparent texel never touches the destination at all.
		static DEATH_ALWAYS_INLINE void FusedPaletteLutBlendTexel(const SwPaletteLut& lut, const std::uint8_t* DEATH_RESTRICT src,
		                                                          std::int32_t texBpp, std::uint8_t* DEATH_RESTRICT dst, bool useFastBlend)
		{
			if (!useFastBlend) {
				// Blending disabled: the LUT output is the final pixel
				FusedPaletteLutTexel(lut, src, texBpp, dst);
				return;
			}
			const std::uint8_t idx = (lut.indexByteOffset < texBpp ? src[lut.indexByteOffset] : std::uint8_t(255));
			const std::uint8_t* entry = lut.packed[idx];
			std::int32_t sA;
			if (lut.alphaByteOffset < 0) {
				sA = entry[3];
			} else {
				const std::uint8_t alphaByte = (lut.alphaByteOffset < texBpp ? src[lut.alphaByteOffset] : std::uint8_t(255));
				if (alphaByte == 255) {
					sA = entry[3];
				} else if (alphaByte == 0) {
					sA = 0;
				} else {
					// Exactly the fragment's (palette.a * src.a) * tint.a, quantized like packColor
					const float palA = lut.palAlphaByte[idx] / 255.0f;
					const float srcA = alphaByte / 255.0f;
					sA = SwQuantizeColor((palA * srcA) * lut.tintAlpha);
				}
			}
			if (sA == 0) {
				return;
			}
			if (sA >= 255) {
				dst[0] = entry[0];
				dst[1] = entry[1];
				dst[2] = entry[2];
				dst[3] = std::uint8_t(sA);
				return;
			}
			const std::int32_t inv = 255 - sA;
			dst[0] = static_cast<std::uint8_t>((entry[0] * sA + dst[0] * inv) >> 8);
			dst[1] = static_cast<std::uint8_t>((entry[1] * sA + dst[1] * inv) >> 8);
			dst[2] = static_cast<std::uint8_t>((entry[2] * sA + dst[2] * inv) >> 8);
			dst[3] = static_cast<std::uint8_t>((sA * 255 + dst[3] * inv) >> 8);
		}

		// =====================================================================
		// Vertex fetch — identical transform to SwRaster::FetchVertex (procedural sprite quad or interleaved
		// clip-space vertices), only parameterized on the viewport so it stays thread-safe during a flush.
		// =====================================================================
		static Vertex2D FetchVertex(const DrawContext& ctx, std::int32_t index,
		                            std::int32_t viewportX, std::int32_t viewportY,
		                            std::int32_t viewportW, std::int32_t viewportH)
		{
			Vertex2D out = { 0, 0, 0, 0, 1, 1, 1, 1 };

			if DEATH_LIKELY(ctx.vertexData == nullptr) {
				const float ax = ((index & ~1) == 0) ? 1.0f : 0.0f;
				const float ay = (index & 1) ? 1.0f : 0.0f;

				const float wx = ax * ctx.ff.spriteSize[0];
				const float wy = ay * ctx.ff.spriteSize[1];

				const float* m = ctx.ff.mvpMatrix;
				out.x = m[0] * wx + m[4] * wy + m[12];
				out.y = m[1] * wx + m[5] * wy + m[13];

				out.u = ax * ctx.ff.texRect[0] + ctx.ff.texRect[1];
				out.v = ay * ctx.ff.texRect[2] + ctx.ff.texRect[3];

				out.r = ctx.ff.color[0];
				out.g = ctx.ff.color[1];
				out.b = ctx.ff.color[2];
				out.a = ctx.ff.color[3];
			} else {
				// General path: interleaved clip-space vertices [x, y, u, v] (device pre-transforms positions)
				std::int32_t stride = ctx.vertexStride;
				if DEATH_UNLIKELY(stride <= 0) stride = 4 * static_cast<std::int32_t>(sizeof(float));
				const std::uint8_t* base = static_cast<const std::uint8_t*>(ctx.vertexData);
				const float* f = reinterpret_cast<const float*>(base + static_cast<std::size_t>(index) * stride);
				out.x = f[0];
				out.y = f[1];
				out.u = f[2];
				out.v = f[3];

				out.r = ctx.ff.color[0];
				out.g = ctx.ff.color[1];
				out.b = ctx.ff.color[2];
				out.a = ctx.ff.color[3];
			}

			// Viewport transform: NDC [-1,+1] → screen pixel coordinates
			out.x = (out.x + 1.0f) * 0.5f * static_cast<float>(viewportW) + static_cast<float>(viewportX);
			out.y = (1.0f - out.y) * 0.5f * static_cast<float>(viewportH) + static_cast<float>(viewportY);

			// Snap to the pixel grid when within epsilon of an integer (matches the immediate path)
			constexpr float SnapEps = 1.0f / 128.0f;
			// The same rounding as SwRaster::FetchVertex()
			float rxSnap = roundFast(out.x);
			float rySnap = roundFast(out.y);
			if (std::fabs(out.x - rxSnap) < SnapEps) out.x = rxSnap;
			if (std::fabs(out.y - rySnap) < SnapEps) out.y = rySnap;

			return out;
		}

		// =====================================================================
		// Submit-time preparation of a procedural quad command (see PreparedQuad in SwTileRenderer.h)
		// Runs everything the tile rasterizers used to re-derive per binned tile - the four FetchVertex
		// transforms, the texture / tint / blend derivation and the axis-aligned / affine setup - exactly
		// once per command, with the identical expressions so the per-tile rasterization is bit-identical.
		// Leaves prep.valid == false for a quad the rasterizers would reject as a no-op, so SubmitCommand
		// can discard the command without binning it.
		// =====================================================================
		void PrepareQuad(const DrawContext& ctx, std::int32_t viewportX, std::int32_t viewportY,
		                 std::int32_t viewportW, std::int32_t viewportH, SwTileRenderer::PreparedQuad& prep)
		{
			prep.valid = false;
			prep.constantFill = false;

			Vertex2D v0, v1, v2, v3;
			const float* m = ctx.ff.mvpMatrix;
			if (ctx.vertexData == nullptr && m[1] == 0.0f && m[4] == 0.0f) {
				// Not rotated, so x depends on the corner's column only and y on its row only (the terms of the other
				// one are zero), the same for u and v: two corners give all four, with the values FetchVertex() gives
				v0 = FetchVertex(ctx, 0, viewportX, viewportY, viewportW, viewportH);	// Column 1, row 0
				v3 = FetchVertex(ctx, 3, viewportX, viewportY, viewportW, viewportH);	// Column 0, row 1
				v1 = v0;
				v1.y = v3.y;
				v1.v = v3.v;
				v2 = v3;
				v2.y = v0.y;
				v2.v = v0.v;
			} else {
				v0 = FetchVertex(ctx, 0, viewportX, viewportY, viewportW, viewportH);
				v1 = FetchVertex(ctx, 1, viewportX, viewportY, viewportW, viewportH);
				v2 = FetchVertex(ctx, 2, viewportX, viewportY, viewportW, viewportH);
				v3 = FetchVertex(ctx, 3, viewportX, viewportY, viewportW, viewportH);
			}
			prep.v[0] = v0;
			prep.v[1] = v1;
			prep.v[2] = v2;
			prep.v[3] = v3;

			// Check axis-aligned (same tolerance as the immediate path)
			prep.axisAligned = (std::fabs(v0.x - v1.x) < 0.5f && std::fabs(v2.x - v3.x) < 0.5f &&
			                    std::fabs(v0.y - v2.y) < 0.5f && std::fabs(v1.y - v3.y) < 0.5f);

			// Screen-space bounding box (the axis-aligned setup and both tile clips read it)
			prep.fxMin = std::min({v0.x, v1.x, v2.x, v3.x});
			prep.fxMax = std::max({v0.x, v1.x, v2.x, v3.x});
			prep.fyMin = std::min({v0.y, v1.y, v2.y, v3.y});
			prep.fyMax = std::max({v0.y, v1.y, v2.y, v3.y});

			// Texture info
			const SwTexture* tex = (ctx.ff.hasTexture && ctx.ff.textureUnit < static_cast<std::int32_t>(MaxTextureUnits)
			                ? ctx.textures[ctx.ff.textureUnit] : nullptr);
			prep.texPixels = (tex != nullptr ? tex->GetPixels(0) : nullptr);
			prep.texW = (tex != nullptr ? tex->GetWidth() : 0);
			prep.texH = (tex != nullptr ? tex->GetHeight() : 0);
			prep.texBpp = (tex != nullptr ? tex->GetBytesPerPixel() : 4);
			prep.wrapS = (tex != nullptr ? tex->GetWrapS() : SamplerWrapping::ClampToEdge);
			prep.wrapT = (tex != nullptr ? tex->GetWrapT() : SamplerWrapping::ClampToEdge);
			prep.useLinear = (tex != nullptr && tex->GetMagFilter() == SamplerFilter::Linear && prep.texW > 1 && prep.texH > 1);

			// PARANOID GUARD (was per tile): a zero-dimension texture causes % 0 (division by zero) in
			// WrapTexelFix / NormalizeRepeatFix, which kills the worker thread on ARM.
			if DEATH_UNLIKELY(prep.texPixels != nullptr && (prep.texW <= 0 || prep.texH <= 0)) {
				return; // malformed texture — skip the entire draw call
			}

			// Tint color
			prep.tR = static_cast<std::int32_t>(std::min(1.0f, ctx.ff.color[0]) * 255.0f + 0.5f);
			prep.tG = static_cast<std::int32_t>(std::min(1.0f, ctx.ff.color[1]) * 255.0f + 0.5f);
			prep.tB = static_cast<std::int32_t>(std::min(1.0f, ctx.ff.color[2]) * 255.0f + 0.5f);
			prep.tA = static_cast<std::int32_t>(std::min(1.0f, ctx.ff.color[3]) * 255.0f + 0.5f);
			prep.whiteTint = (prep.tR >= 255 && prep.tG >= 255 && prep.tB >= 255 && prep.tA >= 255);

			prep.useBlend = ctx.blendingEnabled;
			prep.useFastBlend = (prep.useBlend &&
				ctx.blendSrc == SwBlendFactor::SrcAlpha &&
				ctx.blendDst == SwBlendFactor::OneMinusSrcAlpha);
			prep.useAddBlend = (prep.useBlend &&
				ctx.blendSrc == SwBlendFactor::SrcAlpha &&
				ctx.blendDst == SwBlendFactor::One);
			prep.usePremultipliedBlend = (prep.useBlend &&
				ctx.blendSrc == SwBlendFactor::One &&
				ctx.blendDst == SwBlendFactor::OneMinusSrcAlpha);

			// Constant-color solid fill: the hint promises the fragment writes packColor(vColor) regardless
			// of position or texel, so evaluate it exactly once here (bit-identical by construction) and let
			// the rasterizers fill / blend the constant instead of calling it per pixel
			if DEATH_UNLIKELY(ctx.constantColorHint && prep.texPixels == nullptr && ctx.fragmentShader != nullptr) {
				std::uint8_t px4[4] = { 255, 255, 255, 255 };
				FragmentShaderInput fsInput;
				fsInput.rgba = px4;
				fsInput.u = 0.0f;
				fsInput.v = 0.0f;
				fsInput.x = 0;
				fsInput.y = 0;
				fsInput.texWidth = prep.texW;
				fsInput.texHeight = prep.texH;
				fsInput.textures = ctx.textures;
				fsInput.color = ctx.ff.color;
				fsInput.userData = ctx.fragmentShaderUserData;
				ctx.fragmentShader(fsInput);
				std::memcpy(prep.constColor, px4, sizeof(prep.constColor));
				prep.constantFill = true;
			}

			if (prep.axisAligned) {
				prep.fullW = prep.fxMax - prep.fxMin;
				prep.fullH = prep.fyMax - prep.fyMin;
				if (prep.fullW < 0.5f || prep.fullH < 0.5f) {
					return; // degenerate — the axis-aligned rasterizer draws nothing
				}

				// UV corners
				prep.uLeft  = (v2.x <= v0.x) ? v2.u : v0.u;
				prep.uRight = (v2.x <= v0.x) ? v0.u : v2.u;
				prep.vTop   = (v0.y <= v1.y) ? v0.v : v1.v;
				prep.vBot   = (v0.y <= v1.y) ? v1.v : v0.v;

				// Fixed-point UV setup
				prep.texWFix = prep.texW << 16;
				prep.dtxFix = (prep.texPixels != nullptr ? static_cast<std::int32_t>((prep.uRight - prep.uLeft) * prep.texW * 65536.0f / prep.fullW) : 0);
				if (prep.dtxFix == 65535) {
					// A 1:1 step truncated just below one texel (by the float rounding of the UVs)
					prep.dtxFix = 65536;
				}
				prep.dtyFix = (prep.texPixels != nullptr ? static_cast<std::int32_t>((prep.vBot - prep.vTop) * prep.texH * 65536.0f / prep.fullH) : 0);
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
				// With the detail reduced a texture drawn one texel a pixel (the text and the icons of the HUD) is sampled at
				// the nearest texel: the filter only blurs it by the part of a pixel it's off, and costs the most of its draws
				if (prep.useLinear && prep.dtxFix >= 65535 && prep.dtxFix <= 65537 && prep.dtyFix >= 65535 && prep.dtyFix <= 65537) {
					prep.useLinear = false;
				}
#endif

				prep.useRepeatS = (prep.wrapS == SamplerWrapping::Repeat);
				prep.useRepeatT = (prep.wrapT == SamplerWrapping::Repeat);
				prep.useClampS = (prep.wrapS == SamplerWrapping::ClampToEdge);
				prep.useScanBuf = (prep.texPixels != nullptr);
			} else {
				// Compute affine UV mapping from the first triangle (v0, v1, v2)
				const float e1x = v2.x - v0.x, e1y = v2.y - v0.y;
				const float e2x = v1.x - v0.x, e2y = v1.y - v0.y;
				const float det = e1x * e2y - e1y * e2x;
				if (std::fabs(det) < 1e-6f) {
					return; // degenerate — the affine rasterizer draws nothing
				}
				const float invDet = 1.0f / det;

				const float du_s = v2.u - v0.u, du_t = v1.u - v0.u;
				const float dv_s = v2.v - v0.v, dv_t = v1.v - v0.v;

				const float ds_dx = e2y * invDet, ds_dy = -e2x * invDet;
				const float dt_dx = -e1y * invDet, dt_dy = e1x * invDet;

				prep.dudx = du_s * ds_dx + du_t * dt_dx;
				prep.dudy = du_s * ds_dy + du_t * dt_dy;
				prep.dvdx = dv_s * ds_dx + dv_t * dt_dx;
				prep.dvdy = dv_s * ds_dy + dv_t * dt_dy;

				// Edge functions for coverage testing (two triangles forming the quad)
				prep.t1w0dx = v1.y - v2.y;
				prep.t1w1dx = v2.y - v0.y;
				prep.t1w2dx = v0.y - v1.y;
				const float area1 = (v2.x - v1.x) * (v0.y - v1.y) - (v2.y - v1.y) * (v0.x - v1.x);

				prep.t2w0dx = v1.y - v3.y;
				prep.t2w1dx = v3.y - v2.y;
				prep.t2w2dx = v2.y - v1.y;
				const float area2 = (v3.x - v1.x) * (v2.y - v1.y) - (v3.y - v1.y) * (v2.x - v1.x);

				if (std::fabs(area1) < 1e-6f && std::fabs(area2) < 1e-6f) {
					return; // degenerate — the affine rasterizer draws nothing
				}
				prep.tri1Valid = (std::fabs(area1) >= 1e-6f);
				prep.tri2Valid = (std::fabs(area2) >= 1e-6f);
				prep.sign1 = (area1 > 0.0f);
				prep.sign2 = (area2 > 0.0f);

				// The outline v0 -> v1 -> v3 -> v2 turns the same way at every corner (any affine sprite)
				const float c0 = (v1.x - v0.x) * (v3.y - v1.y) - (v1.y - v0.y) * (v3.x - v1.x);
				const float c1 = (v3.x - v1.x) * (v2.y - v3.y) - (v3.y - v1.y) * (v2.x - v3.x);
				const float c2 = (v2.x - v3.x) * (v0.y - v2.y) - (v2.y - v3.y) * (v0.x - v2.x);
				const float c3 = (v0.x - v2.x) * (v1.y - v0.y) - (v0.y - v2.y) * (v1.x - v0.x);
				prep.convex = (prep.tri1Valid && prep.tri2Valid &&
					((c0 > 0.0f && c1 > 0.0f && c2 > 0.0f && c3 > 0.0f) || (c0 < 0.0f && c1 < 0.0f && c2 < 0.0f && c3 < 0.0f)));

				prep.dudxFix = (prep.texPixels != nullptr ? static_cast<std::int32_t>(prep.dudx * prep.texW * 65536.0f) : 0);
				prep.dvdxFix = (prep.texPixels != nullptr ? static_cast<std::int32_t>(prep.dvdx * prep.texH * 65536.0f) : 0);
			}

			prep.valid = true;
		}

		// =====================================================================
		// Tile-local axis-aligned quad rasterizer
		// Renders only the portion of the quad that intersects the tile. The destination buffer is the tile
		// (TileSize stride), not the full framebuffer. The per-command state (vertices, texture / tint /
		// blend derivation, fixed-point UV steps) comes precomputed in `prep` (see PrepareQuad); only the
		// tile clip and the row walk remain per-tile, evaluated with the identical expressions.
		// =====================================================================
		static void DrawAxisAlignedQuadTile(const DrawContext& ctx, const SwTileRenderer::PreparedQuad& prep,
		                                   std::uint8_t* tileBuf, std::int32_t tileX, std::int32_t tileY,
		                                   std::int32_t tileW, std::int32_t tileH)
		{
			// Clip to tile bounds (in framebuffer coordinates)
			std::int32_t xMin = std::max(tileX, static_cast<std::int32_t>(prep.fxMin));
			std::int32_t xMax = std::min(tileX + tileW - 1, static_cast<std::int32_t>(prep.fxMax - 0.5f));
			std::int32_t yMin = std::max(tileY, static_cast<std::int32_t>(prep.fyMin));
			std::int32_t yMax = std::min(tileY + tileH - 1, static_cast<std::int32_t>(prep.fyMax - 0.5f));

			// Also apply scissor (scissorRect is top-down, like the tile rows)
			if DEATH_UNLIKELY(ctx.scissorEnabled) {
				xMin = std::max<std::int32_t>(xMin, ctx.scissorRect.X);
				xMax = std::min<std::int32_t>(xMax, ctx.scissorRect.X + ctx.scissorRect.W - 1);
				yMin = std::max<std::int32_t>(yMin, ctx.scissorRect.Y);
				yMax = std::min<std::int32_t>(yMax, ctx.scissorRect.Y + ctx.scissorRect.H - 1);
			}
			if DEATH_UNLIKELY(xMin > xMax || yMin > yMax) return;

			// Precomputed per-command state (local names kept so the loops below stay verbatim)
			const std::uint8_t* texPixels = prep.texPixels;
			const std::int32_t texW = prep.texW;
			const std::int32_t texH = prep.texH;
			const std::int32_t texBpp = prep.texBpp;
			const SamplerWrapping wrapS = prep.wrapS;
			const SamplerWrapping wrapT = prep.wrapT;
			const bool useLinear = prep.useLinear;
			const std::int32_t tR = prep.tR, tG = prep.tG, tB = prep.tB, tA = prep.tA;
			const bool whiteTint = prep.whiteTint;
			const bool useBlend = prep.useBlend;
			const bool useFastBlend = prep.useFastBlend;
			const std::int32_t texWFix = prep.texWFix;
			const std::int32_t dtxFix = prep.dtxFix;
			const std::int32_t dtyFix = prep.dtyFix;
			const bool useRepeatS = prep.useRepeatS;
			const bool useRepeatT = prep.useRepeatT;

			const std::int32_t txBase = (texPixels != nullptr ? static_cast<std::int32_t>((prep.uLeft + (xMin + 0.5f - prep.fxMin) * (prep.uRight - prep.uLeft) / prep.fullW) * texW * 65536.0f) : 0);
			std::int32_t tyFix = (texPixels != nullptr ? static_cast<std::int32_t>((prep.vTop + (yMin + 0.5f - prep.fyMin) * (prep.vBot - prep.vTop) / prep.fullH) * texH * 65536.0f) : 0);

			const bool uvSafeX = (prep.useClampS && txBase >= 0 && (txBase + dtxFix * (xMax - xMin)) >= 0 &&
			                      (txBase >> 16) < texW && ((txBase + dtxFix * (xMax - xMin)) >> 16) < texW);

			const std::int32_t scanWidth = xMax - xMin + 1;

			// Constant-color solid fill (no texture): the fragment output is the per-command constant
			// prep.constColor, so skip per-pixel work entirely - a plain 32-bit pattern fill when the write
			// is opaque, the constant-source SIMD blend otherwise (both bit-identical to the per-pixel
			// path, including its destination-alpha convention). Generic (non-fast) blend factors fall
			// through to the per-pixel loop below, which consumes the constant in place of the fragment.
			if DEATH_UNLIKELY(prep.constantFill && (useFastBlend || !useBlend)) {
				if (useFastBlend && prep.constColor[3] == 0) {
					return; // Fully transparent: the per-pixel path would skip every pixel
				}
				const bool opaqueFill = (!useBlend || prep.constColor[3] >= 255);
				std::uint32_t pattern;
				std::memcpy(&pattern, prep.constColor, sizeof(pattern));
				for (std::int32_t py = yMin; py <= yMax; py++) {
					const std::int32_t localRow = py - tileY;
					const std::int32_t localCol = xMin - tileX;
					// PARANOID: float→int rounding can push these just outside the tile
					if DEATH_UNLIKELY(localRow < 0 || localRow >= tileH || localCol < 0 || localCol >= tileW) continue;
					std::uint8_t* dstRow = tileBuf + (localRow * SwTileRenderer::TileSize + localCol) * 4;
					if (opaqueFill) {
						std::uint32_t* dst32 = reinterpret_cast<std::uint32_t*>(dstRow);
						for (std::int32_t i = 0; i < scanWidth; i++) {
							dst32[i] = pattern;
						}
					} else {
						BlendScanlineConstSrcAlpha(dstRow, scanWidth, prep.constColor);
					}
				}
				return;
			}

			// Scanline buffer for tint+blend (fits within the tile width = max 32 pixels)
			alignas(16) std::uint8_t scanBuf[SwTileRenderer::TileSize * 4];
			const bool useScanBuf = prep.useScanBuf;
			// The tint leaves only black in the scanline, which the blend then only darkens the destination with
			const bool blackTint = (!whiteTint && tR == 0 && tG == 0 && tB == 0 && ctx.paletteLut == nullptr && ctx.fragmentShader == nullptr &&
				ctx.spanShader == nullptr);
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			// With the detail reduced, a texture filtered and magnified more than twice down the screen (a soft glow) is
			// sampled in every second screen row, more than eight times (a dimmed frame) in every fourth: the rows between
			// blend the scanline the sampled row left in the buffer - every row of the quad in this tile samples the same
			// columns. Not through a fragment shader, which can depend on the row.
			const bool reuseOddRows = (useLinear && texBpp == 4 && dtyFix > -32768 && dtyFix < 32768 &&
				ctx.paletteLut == nullptr && ctx.fragmentShader == nullptr && ctx.spanShader == nullptr);
			const std::int32_t reusedRowMask = (dtyFix > -8192 && dtyFix < 8192 ? 3 : 1);
			// The sampled row whose scanline is in the buffer
			std::int32_t gatheredRow = INT32_MIN;
			// The last row a span shader wrote whole and opaque, see DrawContext::spanShaderRowPairs
			std::int32_t opaqueSpanRow = INT32_MIN;
#endif

			// Cache ctx.fragmentShader into a local to defeat compiler aliasing pessimism (fsInput.textures
			// aliases with ctx through FragmentShaderInput). Flush() already waits on workersActive before
			// returning, so ctx is guaranteed not to be overwritten while workers run.
			const FragmentShaderFn cachedShader = ctx.fragmentShader;

			// An R8 index texture through the palette table, one texel a pixel, every row of it inside the texture (the
			// tiles of the layers): the decisions the loop below takes for every row come out the same for all of them,
			// so they're taken once - the source rows simply follow one another, the pixels are the same
			if (useScanBuf && (useFastBlend || !useBlend) && ctx.paletteLut != nullptr && texPixels != nullptr && !useLinear && texBpp == 1 &&
				uvSafeX && dtxFix == 65536 && dtyFix == 65536 && ctx.paletteLut->indexByteOffset == 0 && ctx.paletteLut->alphaByteOffset < 0) {
				const std::int32_t firstSrcY = tyFix >> 16;
				const std::int32_t rows = yMax - yMin + 1;
				const std::int32_t firstLocalRow = yMin - tileY;
				const std::int32_t localCol = xMin - tileX;
				if (firstSrcY >= 0 && firstSrcY + rows <= texH && firstLocalRow >= 0 && firstLocalRow + rows <= tileH && localCol >= 0 && localCol < tileW) {
					const SwPaletteLut& lut = *ctx.paletteLut;
					const std::int32_t srcX = std::max<std::int32_t>(0, std::min<std::int32_t>(texW - 1, txBase >> 16));
					std::uint8_t* dstRow = tileBuf + (firstLocalRow * SwTileRenderer::TileSize + localCol) * 4;
					const std::uint8_t* texRow = texPixels + std::size_t(firstSrcY) * std::size_t(texW);
					if (useFastBlend) {
						for (std::int32_t i = 0; i < rows; i++, dstRow += SwTileRenderer::TileSize * 4, texRow += texW) {
							FusedLutBlendScanline(dstRow, texRow + srcX, scanWidth, lut.packed);
						}
						return;
					}
					// Blending off (a tile hinted opaque), each pixel is its table entry
#if !defined(WITH_THREADS)
					if (ExpandedIndexTexture* expanded = AcquireExpandedTexture(ctx.textures[ctx.ff.textureUnit], lut, texW, texH)) {
						for (std::int32_t i = 0; i < rows; i++, dstRow += SwTileRenderer::TileSize * 4, texRow += texW) {
							SwCopy32(reinterpret_cast<std::uint32_t*>(dstRow), GetExpandedRow(*expanded, lut, texRow, firstSrcY + i) + srcX, std::size_t(scanWidth));
						}
						return;
					}
#endif
					for (std::int32_t i = 0; i < rows; i++, dstRow += SwTileRenderer::TileSize * 4, texRow += texW) {
						CopyLutScanline(dstRow, texRow + srcX, scanWidth, lut.packed);
					}
					return;
				}
			}

			for (std::int32_t py = yMin; py <= yMax; py++, tyFix += dtyFix) {
				// Tile-local row offset
				const std::int32_t localRow = py - tileY;
				const std::int32_t localCol = xMin - tileX;
				// PARANOID: float→int rounding can push these just outside the tile
				if DEATH_UNLIKELY(localRow < 0 || localRow >= tileH || localCol < 0 || localCol >= tileW) continue;
				std::uint8_t* dstRow = tileBuf + (localRow * SwTileRenderer::TileSize + localCol) * 4;

				// Get source Y
				std::int32_t srcY = 0;
				if (texPixels != nullptr) {
					srcY = (useRepeatT)
						? WrapTexelFix(tyFix, texH, SamplerWrapping::Repeat)
						: WrapTexelFix(tyFix, texH, wrapT);
				}
				const std::uint8_t* texRow = (texPixels != nullptr ? texPixels + static_cast<std::size_t>(srcY) * texW * texBpp : nullptr);

#if defined(DEATH_TARGET_ARM)
				// Prefetch the next texture row
				if (texPixels != nullptr) {
					__builtin_prefetch(texPixels + static_cast<std::size_t>(WrapTexelFix(tyFix + dtyFix, texH, wrapT)) * texW * texBpp, 0, 1);
				}
#endif

				if (useScanBuf) {
					std::int32_t txFix = txBase;
					if (useRepeatS && !useLinear) {
						txFix = NormalizeRepeatFix(txFix, texWFix);
					}

					// All phases fused for PaletteRemap: gather the index byte straight from the store, look
					// the final pixel up in the LUT and blend (or store) it straight into the destination
					// row - a native R8 index draw (tile layers, most sprites) reads 1 byte and conditionally
					// writes 4 per pixel, with no staging round trip (the former form staged 4 bytes per
					// pixel here and re-read them in a separate scanline blend pass), and a transparent texel
					// never touches the destination. Only for the fast pair or with blending off, the other blends take the two passes
					// below.
					// AcquirePaletteLut guarantees the guards (nearest sampling, a bound non-empty texture),
					// they are re-checked only so an impossible state falls back to the generic path.
					if DEATH_UNLIKELY(ctx.paletteLut != nullptr && texRow != nullptr && !useLinear && (useFastBlend || !useBlend)) {
						const SwPaletteLut& lut = *ctx.paletteLut;
						if (uvSafeX && dtxFix == 65536) {
							// uvSafeX guarantees (srcX + scanWidth - 1) < texW, so the full scanline is in-bounds
							const std::int32_t srcX = std::max<std::int32_t>(0, std::min<std::int32_t>(texW - 1, txFix >> 16));
							const std::uint8_t* src = &texRow[srcX * texBpp];
							if (useFastBlend && texBpp == 1 && lut.indexByteOffset == 0 && lut.alphaByteOffset < 0) {
								// The dominant draw (1:1 R8 indices, constant source alpha, fast blend) runs
								// through the CPU-dispatched scanline op - AVX2 gathers 8 LUT entries per step
								FusedLutBlendScanline(dstRow, src, scanWidth, lut.packed);
							} else if (!useFastBlend && texBpp == 1 && lut.indexByteOffset == 0 && lut.alphaByteOffset < 0) {
								// Blending off (a tile hinted opaque), each pixel is its table entry
#if !defined(WITH_THREADS)
								if (ExpandedIndexTexture* expanded = AcquireExpandedTexture(ctx.textures[ctx.ff.textureUnit], lut, texW, texH)) {
									SwCopy32(reinterpret_cast<std::uint32_t*>(dstRow), GetExpandedRow(*expanded, lut, texRow, srcY) + srcX, std::size_t(scanWidth));
								} else
#endif
								{
									CopyLutScanline(dstRow, src, scanWidth, lut.packed);
								}
							} else {
								for (std::int32_t i = 0; i < scanWidth; i++) {
									FusedPaletteLutBlendTexel(lut, src + i * texBpp, texBpp, &dstRow[i * 4], useFastBlend);
								}
							}
						} else if (uvSafeX) {
							for (std::int32_t i = 0; i < scanWidth; i++) {
								const std::int32_t srcX = std::max<std::int32_t>(0, std::min<std::int32_t>(texW - 1, txFix >> 16));
								FusedPaletteLutBlendTexel(lut, &texRow[srcX * texBpp], texBpp, &dstRow[i * 4], useFastBlend);
								txFix += dtxFix;
							}
						} else if (useRepeatS) {
							for (std::int32_t i = 0; i < scanWidth; i++) {
								const std::int32_t srcX = txFix >> 16;
								FusedPaletteLutBlendTexel(lut, &texRow[srcX * texBpp], texBpp, &dstRow[i * 4], useFastBlend);
								txFix = AdvanceRepeatFix(txFix, dtxFix, texWFix);
							}
						} else {
							for (std::int32_t i = 0; i < scanWidth; i++) {
								const std::int32_t srcX = WrapTexelFix(txFix, texW, wrapS);
								FusedPaletteLutBlendTexel(lut, &texRow[srcX * texBpp], texBpp, &dstRow[i * 4], useFastBlend);
								txFix += dtxFix;
							}
						}
						continue;	// The destination row is final - phases 2 and 3 have nothing left to do
					}

					// A shader with a row form does phases 1 and 2 in one call, and takes no texels gathered for it
					if DEATH_UNLIKELY(ctx.spanShader != nullptr && ctx.paletteLut == nullptr) {
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
						if (ctx.spanShaderRowPairs && (py & 1) != 0 && opaqueSpanRow == py - 1) {
							// The row above holds the colors of this one (see DrawContext::spanShaderRowPairs), as they are
							SwCopy32(dstRow, dstRow - SwTileRenderer::TileSize * 4, std::size_t(scanWidth));
							continue;
						}
#endif
						SpanShaderInput span;
						span.rgba = scanBuf;
						span.count = scanWidth;
						span.txBase = txBase;
						span.dtxFix = dtxFix;
						span.invTexWidth = 1.0f / static_cast<float>(texW > 0 ? texW : 1);
						span.v = tyFix / 65536.0f / static_cast<float>(texH > 0 ? texH : 1);
						span.x = xMin;
						span.y = py;
						span.texWidth = texW;
						span.texHeight = texH;
						span.textures = ctx.textures;
						span.color = ctx.ff.color;
						span.userData = ctx.fragmentShaderUserData;
						bool spanOpaque = false;
						span.opaque = &spanOpaque;
						ctx.spanShader(span);
						if (((useFastBlend || prep.usePremultipliedBlend) && spanOpaque) || !useBlend) {
							// Every source alpha 255, which the blend would copy
							SwCopy32(dstRow, scanBuf, std::size_t(scanWidth));
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
							opaqueSpanRow = py;
#endif
						} else if (useFastBlend) {
							BlendScanlineSrcAlpha(dstRow, scanBuf, scanWidth);
						} else if (prep.useAddBlend) {
							BlendScanlineAdditive(dstRow, scanBuf, scanWidth);
						} else if (prep.usePremultipliedBlend) {
							BlendScanlinePremultiplied(dstRow, scanBuf, scanWidth);
						} else {
							BlendScanlineGenericFactors(dstRow, scanBuf, scanWidth, ctx.blendSrc, ctx.blendDst);
						}
						continue;
					}

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
					// The scanline of a row above in the same group of rows is still in the buffer, tinted, only phase 3 is left
					const bool reusedRow = (reuseOddRows && gatheredRow < py && (gatheredRow & ~reusedRowMask) == (py & ~reusedRowMask));
					if (reuseOddRows && prep.useAddBlend && dtxFix > -32768 && dtxFix < 32768) {
						// A soft glow, magnified both ways: the three phases at once, see GatherAdditiveContributionRow()
						if (!reusedRow) {
							gatheredRow = py;
							const BilinearRowCtx brow = PrepareBilinearRow(texPixels, texW, texH, texBpp, tyFix, wrapT);
							const std::int32_t tint[4] = { tR, tG, tB, tA };
							GatherAdditiveContributionRow(brow, texW, txFix, dtxFix, wrapS, scanBuf, scanWidth, xMin, !whiteTint, tint);
						}
						AddScanlineSaturated(dstRow, scanBuf, scanWidth);
						continue;
					}
					if (!reusedRow) {
						gatheredRow = py;
#endif
					// Phase 1: gather texels (narrow native stores expand to the 4-byte working form here)
					if (useLinear) {
						const BilinearRowCtx brow = PrepareBilinearRow(texPixels, texW, texH, texBpp, tyFix, wrapT);
						if (texBpp == 4) {
							GatherBilinearRowRgba(brow, texW, txFix, dtxFix, wrapS, scanBuf, scanWidth, xMin);
						} else {
							for (std::int32_t i = 0; i < scanWidth; ++i) {
								SampleBilinearFixRow(brow, texW, texBpp, txFix, wrapS, &scanBuf[i * 4]);
								txFix += dtxFix;
							}
						}
					} else if (texRow != nullptr) {
						if (uvSafeX && dtxFix == 65536) {
							// uvSafeX guarantees (srcX + scanWidth - 1) < texW, so the full scanline is
							// in-bounds; direct memcpy (4-byte stores) or a SIMD expand run
							const std::int32_t srcX = std::max<std::int32_t>(0, std::min<std::int32_t>(texW - 1, txFix >> 16));
							SwExpandTexelRun(scanBuf, &texRow[srcX * texBpp], scanWidth, texBpp);
						} else if (uvSafeX) {
							for (std::int32_t i = 0; i < scanWidth; i++) {
								const std::int32_t srcX = std::max<std::int32_t>(0, std::min<std::int32_t>(texW - 1, txFix >> 16));
								SwExpandTexel(&scanBuf[i * 4], &texRow[srcX * texBpp], texBpp);
								txFix += dtxFix;
							}
						} else if (useRepeatS) {
							for (std::int32_t i = 0; i < scanWidth; i++) {
								const std::int32_t srcX = txFix >> 16;
								SwExpandTexel(&scanBuf[i * 4], &texRow[srcX * texBpp], texBpp);
								txFix = AdvanceRepeatFix(txFix, dtxFix, texWFix);
							}
						} else {
							for (std::int32_t i = 0; i < scanWidth; i++) {
								const std::int32_t srcX = WrapTexelFix(txFix, texW, wrapS);
								SwExpandTexel(&scanBuf[i * 4], &texRow[srcX * texBpp], texBpp);
								txFix += dtxFix;
							}
						}
					}

					// Phase 2: palette LUT, fragment shader or tint
					if DEATH_UNLIKELY(ctx.paletteLut != nullptr) {
						// PaletteRemap fallback for states the fused path above declined (it cannot occur for
						// a LUT the submit-time validation accepted; kept so the two-pass result is always
						// available): the gather already fetched the expanded texels, each pixel is a lookup.
						ApplyPaletteLutScanline(*ctx.paletteLut, scanBuf, scanWidth);
					} else if DEATH_UNLIKELY(cachedShader != nullptr && ctx.gatheredSpanShader != nullptr) {
						// A row form that takes the texels gathered above
						SpanShaderInput span;
						span.rgba = scanBuf;
						span.count = scanWidth;
						span.txBase = txBase;
						span.dtxFix = dtxFix;
						span.invTexWidth = 1.0f / static_cast<float>(texW > 0 ? texW : 1);
						span.v = tyFix / 65536.0f / static_cast<float>(texH > 0 ? texH : 1);
						span.x = xMin;
						span.y = py;
						span.texWidth = texW;
						span.texHeight = texH;
						span.textures = ctx.textures;
						span.color = ctx.ff.color;
						span.userData = ctx.fragmentShaderUserData;
						span.opaque = nullptr;
						ctx.gatheredSpanShader(span);
					} else if DEATH_UNLIKELY(cachedShader != nullptr) {
						FragmentShaderInput fsInput;
						fsInput.v = tyFix / 65536.0f / static_cast<float>(texH > 0 ? texH : 1);
						fsInput.texWidth = texW;
						fsInput.texHeight = texH;
						fsInput.textures = ctx.textures;
						fsInput.color = ctx.ff.color;
						fsInput.userData = ctx.fragmentShaderUserData;
						const float invTexW = 1.0f / static_cast<float>(texW > 0 ? texW : 1);
						std::int32_t txFixShader = txBase;
						for (std::int32_t i = 0; i < scanWidth; i++) {
							fsInput.rgba = &scanBuf[i * 4];
							fsInput.u = txFixShader / 65536.0f * invTexW;
							fsInput.x = xMin + i;
							fsInput.y = py;
							cachedShader(fsInput);
							txFixShader += dtxFix;
						}
					} else if DEATH_UNLIKELY(!whiteTint) {
						TintScanline(scanBuf, scanWidth, tR, tG, tB, tA);
					}
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
					}
#endif

					// Phase 3: blend or copy
					if (useFastBlend) {
						if (blackTint) {
							BlendScanlineDarken(dstRow, scanBuf, scanWidth);
						} else {
							BlendScanlineSrcAlpha(dstRow, scanBuf, scanWidth);
						}
					} else if (prep.useAddBlend) {
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
						if (reuseOddRows) {
							// The row below takes the same bytes, worked out once
							if (!reusedRow) {
								AdditiveContributionScanline(scanBuf, scanWidth);
							}
							AddScanlineSaturated(dstRow, scanBuf, scanWidth);
						} else
#endif
						BlendScanlineAdditive(dstRow, scanBuf, scanWidth);
					} else if (prep.usePremultipliedBlend) {
						BlendScanlinePremultiplied(dstRow, scanBuf, scanWidth);
					} else if (useBlend) {
						BlendScanlineGenericFactors(dstRow, scanBuf, scanWidth, ctx.blendSrc, ctx.blendDst);
					} else {
						std::memcpy(dstRow, scanBuf, static_cast<std::size_t>(scanWidth) * 4);
					}
				} else {
					// Per-pixel path
					std::int32_t txFix = txBase;
					if (useRepeatS && texPixels != nullptr && !useLinear) {
						txFix = NormalizeRepeatFix(txFix, texWFix);
					}

					for (std::int32_t px = xMin; px <= xMax; px++, dstRow += 4) {
						std::int32_t sR, sG, sB, sA;
						if (useLinear && texPixels != nullptr) {
							std::uint8_t raw[4];
							SampleBilinearFix(texPixels, texW, texH, texBpp, txFix, tyFix, wrapS, wrapT, raw);
							txFix += dtxFix;
							sR = raw[0]; sG = raw[1]; sB = raw[2]; sA = raw[3];
						} else if (texRow != nullptr) {
							std::int32_t srcX;
							if (useRepeatS) {
								srcX = txFix >> 16;
								txFix = AdvanceRepeatFix(txFix, dtxFix, texWFix);
							} else if (uvSafeX) {
								srcX = txFix >> 16;
								txFix += dtxFix;
							} else {
								srcX = WrapTexelFix(txFix, texW, wrapS);
								txFix += dtxFix;
							}
							std::uint8_t raw[4];
							SwExpandTexel(raw, &texRow[srcX * texBpp], texBpp);
							sR = raw[0]; sG = raw[1]; sB = raw[2]; sA = raw[3];
						} else {
							sR = 255; sG = 255; sB = 255; sA = 255;
							txFix += dtxFix;
						}

						if DEATH_UNLIKELY(ctx.paletteLut != nullptr) {
							// PaletteRemap fast path (see the scanline variant above)
							std::uint8_t px4[4] = {
								static_cast<std::uint8_t>(sR), static_cast<std::uint8_t>(sG),
								static_cast<std::uint8_t>(sB), static_cast<std::uint8_t>(sA)
							};
							ApplyPaletteLutPixel(*ctx.paletteLut, px4);
							sR = px4[0]; sG = px4[1]; sB = px4[2]; sA = px4[3];
						} else if DEATH_UNLIKELY(prep.constantFill) {
							// Solid fill under generic blend factors: consume the precomputed constant
							// (identical to what the fragment would write) instead of calling it per pixel
							sR = prep.constColor[0]; sG = prep.constColor[1]; sB = prep.constColor[2]; sA = prep.constColor[3];
						} else if DEATH_UNLIKELY(cachedShader != nullptr) {
							std::uint8_t px4[4] = {
								static_cast<std::uint8_t>(sR), static_cast<std::uint8_t>(sG),
								static_cast<std::uint8_t>(sB), static_cast<std::uint8_t>(sA)
							};
							FragmentShaderInput fsInput;
							fsInput.rgba = px4;
							fsInput.u = (txFix - dtxFix) / 65536.0f / static_cast<float>(texW > 0 ? texW : 1);
							fsInput.v = tyFix / 65536.0f / static_cast<float>(texH > 0 ? texH : 1);
							fsInput.x = px;
							fsInput.y = py;
							fsInput.texWidth = texW;
							fsInput.texHeight = texH;
							fsInput.textures = ctx.textures;
							fsInput.color = ctx.ff.color;
							fsInput.userData = ctx.fragmentShaderUserData;
							cachedShader(fsInput);
							sR = px4[0]; sG = px4[1]; sB = px4[2]; sA = px4[3];
						} else if (!whiteTint) {
							sR = (sR * tR) >> 8;
							sG = (sG * tG) >> 8;
							sB = (sB * tB) >> 8;
							sA = (sA * tA) >> 8;
						}

						if (useBlend) {
							if (sA == 0) continue;
							if (useFastBlend) {
								if (sA >= 255) {
									dstRow[0] = static_cast<std::uint8_t>(sR);
									dstRow[1] = static_cast<std::uint8_t>(sG);
									dstRow[2] = static_cast<std::uint8_t>(sB);
									dstRow[3] = static_cast<std::uint8_t>(sA);
								} else {
									const std::int32_t inv = 255 - sA;
									dstRow[0] = static_cast<std::uint8_t>((sR * sA + dstRow[0] * inv) >> 8);
									dstRow[1] = static_cast<std::uint8_t>((sG * sA + dstRow[1] * inv) >> 8);
									dstRow[2] = static_cast<std::uint8_t>((sB * sA + dstRow[2] * inv) >> 8);
									dstRow[3] = static_cast<std::uint8_t>((sA * 255 + dstRow[3] * inv) >> 8);
								}
							} else if (prep.useAddBlend) {
								SwBlendAdditivePixel(dstRow, sR, sG, sB, sA);
							} else if (prep.usePremultipliedBlend) {
								// src + dst * (1 - srcAlpha) in integers, the floats below for each pixel took a tenth of a frame
								// on a slow machine; (t + 1 + (t >> 8)) >> 8 is t / 255 for every t up to 255 * 255
								const std::int32_t inv = 255 - sA;
								std::int32_t t = dstRow[0] * inv;
								dstRow[0] = static_cast<std::uint8_t>(std::min<std::int32_t>(sR + ((t + 1 + (t >> 8)) >> 8), 255));
								t = dstRow[1] * inv;
								dstRow[1] = static_cast<std::uint8_t>(std::min<std::int32_t>(sG + ((t + 1 + (t >> 8)) >> 8), 255));
								t = dstRow[2] * inv;
								dstRow[2] = static_cast<std::uint8_t>(std::min<std::int32_t>(sB + ((t + 1 + (t >> 8)) >> 8), 255));
								t = dstRow[3] * inv;
								dstRow[3] = static_cast<std::uint8_t>(std::min<std::int32_t>(sA + ((t + 1 + (t >> 8)) >> 8), 255));
							} else {
								const std::uint8_t src[4] = { static_cast<std::uint8_t>(sR), static_cast<std::uint8_t>(sG),
									static_cast<std::uint8_t>(sB), static_cast<std::uint8_t>(sA) };
								BlendPixelGenericFactors(dstRow, src, ctx.blendSrc, ctx.blendDst);
							}
						} else {
							dstRow[0] = static_cast<std::uint8_t>(sR);
							dstRow[1] = static_cast<std::uint8_t>(sG);
							dstRow[2] = static_cast<std::uint8_t>(sB);
							dstRow[3] = static_cast<std::uint8_t>(sA);
						}
					}
				}
			}
		}

		// One shaded pixel of a span, stored or under the fast blend pair exactly as the generic body does
		static DEATH_ALWAYS_INLINE void StoreSpanPixel(std::uint8_t* dstPx, std::int32_t sR, std::int32_t sG, std::int32_t sB, std::int32_t sA, bool useBlend)
		{
			if (!useBlend || sA >= 255) {
				dstPx[0] = static_cast<std::uint8_t>(sR);
				dstPx[1] = static_cast<std::uint8_t>(sG);
				dstPx[2] = static_cast<std::uint8_t>(sB);
				dstPx[3] = static_cast<std::uint8_t>(sA);
			} else if (sA != 0) {
				const std::int32_t inv = 255 - sA;
				dstPx[0] = static_cast<std::uint8_t>((sR * sA + dstPx[0] * inv) >> 8);
				dstPx[1] = static_cast<std::uint8_t>((sG * sA + dstPx[1] * inv) >> 8);
				dstPx[2] = static_cast<std::uint8_t>((sB * sA + dstPx[2] * inv) >> 8);
				dstPx[3] = static_cast<std::uint8_t>((sA * 255 + dstPx[3] * inv) >> 8);
			}
		}

		// The untinted RGBA span of DrawAffineQuadTile(), mostly opaque or fully transparent texels (an opaque one is
		// copied whole). Its own function, so that the registers hold the coordinates instead of the state of the caller.
		// With the detail reduced it returns whether every pixel of the span was written whole, with an opaque texel or
		// with blending off (see DrawAffineQuadTile()), false otherwise.
		static DEATH_NEVER_INLINE bool AffineSpanRgba(std::uint8_t* dstPx, std::int32_t count, const std::uint8_t* texPixels,
			std::int32_t uFix, std::int32_t vFix, std::int32_t dudxFix, std::int32_t dvdxFix, std::int32_t maskU, std::int32_t maskV,
			std::int32_t texWShift, bool useBlend, std::int32_t screenX)
		{
			static_cast<void>(screenX);
#if defined(DEATH_TARGET_DOS)
			// Written out for the x86, the compiler kept both coordinates in memory. V is held shifted left by the row
			// length, so a texel is ((v >> 16) & (maskV << shift)) + ((u >> 16) & maskU): its fractional bits that land
			// below the row are masked off, the same texel as below. A span of opaque and transparent texels (all
			// there is in most of them) runs through here, a blended texel goes to the loop below for one pixel.
			// V wrapped into one period of the texture first, so that the shifted value can't overflow.
			const std::int32_t texHFix = (maskV + 1) << 16;
			const std::int64_t vReach = std::int64_t(texHFix) + std::abs(std::int64_t(dvdxFix) * count);
			if (useBlend && texWShift <= 15 && vReach < (std::int64_t(1) << (31 - texWShift))) {
				const std::int32_t rowLength = std::int32_t(1) << texWShift;
				std::int32_t vShifted = (vFix % texHFix) * rowLength;
				const std::int32_t dvShifted = dvdxFix * rowLength;
				const std::int32_t maskVShifted = maskV * rowLength;
				const auto texelAt = [&](std::int32_t u, std::int32_t v) {
					return texPixels + (((v >> 16) & maskVShifted) + ((u >> 16) & maskU)) * 4;
				};
				const auto storeTexel = [](std::uint8_t* dst, const std::uint8_t* texel) {
					if (texel[3] >= 255) {
						std::memcpy(dst, texel, 4);
					} else if (texel[3] != 0) {
						StoreSpanPixel(dst, texel[0], texel[1], texel[2], texel[3], true);
					}
				};
#	if defined(RHI_SOFTWARE_REDUCED_DETAIL)
				// With the detail reduced, a pixel in an odd screen column takes the texel of the one to its left, so the
				// loop steps by two pixels with one texel. A transparent texel clears the flag of a span written whole.
				std::int32_t allOpaque = 1;
				const auto storeTexelOf = [&](std::uint8_t* dst, const std::uint8_t* texel) {
					if (texel[3] < 255) {
						allOpaque = 0;
					}
					storeTexel(dst, texel);
				};
				if ((screenX & 1) != 0) {
					storeTexelOf(dstPx, texelAt(uFix - dudxFix, vShifted - dvShifted));
					uFix += dudxFix;
					vShifted += dvShifted;
					dstPx += 4;
					count--;
				}
				const std::int32_t du2 = dudxFix * 2, dv2 = dvShifted * 2;
				std::int32_t pairs = count >> 1;
				while (pairs > 0) {
					std::int32_t left = pairs;
					__asm__ __volatile__(
						"1:\n\t"
						"movl %%edx, %%eax\n\t"
						"movl %%ebx, %%ecx\n\t"
						"sarl $16, %%eax\n\t"
						"sarl $16, %%ecx\n\t"
						"andl %[maskV], %%eax\n\t"
						"andl %[maskU], %%ecx\n\t"
						"addl %%ecx, %%eax\n\t"
						"movl (%%esi,%%eax,4), %%eax\n\t"
						"cmpl $0xFF000000, %%eax\n\t"
						"jb 2f\n\t"
						"movl %%eax, (%%edi)\n\t"
						"movl %%eax, 4(%%edi)\n\t"
						"3:\n\t"
						"addl %[du], %%ebx\n\t"
						"addl %[dv], %%edx\n\t"
						"addl $8, %%edi\n\t"
						"decl %[left]\n\t"
						"jnz 1b\n\t"
						"jmp 4f\n\t"
						"2:\n\t"
						"testl $0xFF000000, %%eax\n\t"
						"jnz 4f\n\t"
						"movl $0, %[allOpaque]\n\t"
						"jmp 3b\n\t"
						"4:"
						: "+b"(uFix), "+d"(vShifted), "+D"(dstPx), [left] "+m"(left), [allOpaque] "+m"(allOpaque)
						: "S"(texPixels), [maskV] "m"(maskVShifted), [maskU] "m"(maskU), [du] "m"(du2), [dv] "m"(dv2)
						: "eax", "ecx", "memory", "cc");
					pairs = left;
					if (pairs > 0) {
						// A blended texel, for the two pixels the loop stopped at
						const std::uint8_t* texel = texelAt(uFix, vShifted);
						storeTexelOf(dstPx, texel);
						storeTexelOf(dstPx + 4, texel);
						uFix += du2;
						vShifted += dv2;
						dstPx += 8;
						pairs--;
					}
				}
				if ((count & 1) != 0) {
					storeTexelOf(dstPx, texelAt(uFix, vShifted));
				}
				return (allOpaque != 0);
#	endif
				while (count > 0) {
					std::int32_t left = count;
					__asm__ __volatile__(
						"1:\n\t"
						"movl %%edx, %%eax\n\t"
						"movl %%ebx, %%ecx\n\t"
						"sarl $16, %%eax\n\t"
						"sarl $16, %%ecx\n\t"
						"andl %[maskV], %%eax\n\t"
						"andl %[maskU], %%ecx\n\t"
						"addl %%ecx, %%eax\n\t"
						"movl (%%esi,%%eax,4), %%eax\n\t"
						"cmpl $0xFF000000, %%eax\n\t"
						"jb 2f\n\t"
						"movl %%eax, (%%edi)\n\t"
						"3:\n\t"
						"addl %[du], %%ebx\n\t"
						"addl %[dv], %%edx\n\t"
						"addl $4, %%edi\n\t"
						"decl %[left]\n\t"
						"jnz 1b\n\t"
						"jmp 4f\n\t"
						"2:\n\t"
						"testl $0xFF000000, %%eax\n\t"
						"jz 3b\n\t"
						"4:"
						: "+b"(uFix), "+d"(vShifted), "+D"(dstPx), [left] "+m"(left)
						: "S"(texPixels), [maskV] "m"(maskVShifted), [maskU] "m"(maskU), [du] "m"(dudxFix), [dv] "m"(dvShifted)
						: "eax", "ecx", "memory", "cc");
					count = left;
					if (count > 0) {
						// A blended texel, the pixel the loop stopped at
						storeTexel(dstPx, texelAt(uFix, vShifted));
						uFix += dudxFix;
						vShifted += dvShifted;
						dstPx += 4;
						count--;
					}
				}
				return false;
			}
#endif
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			// With the detail reduced, a pixel in an odd screen column takes the texel of the one to its left
			const std::uint8_t* texel = nullptr;
			bool allOpaque = true;
			for (std::int32_t i = 0; i < count; i++, dstPx += 4, uFix += dudxFix, vFix += dvdxFix) {
				const bool oddColumn = (((screenX + i) & 1) != 0);
				if (!oddColumn || i == 0) {
					const std::int32_t u = (oddColumn ? uFix - dudxFix : uFix);
					const std::int32_t v = (oddColumn ? vFix - dvdxFix : vFix);
					texel = texPixels + ((((v >> 16) & maskV) << texWShift) + ((u >> 16) & maskU)) * 4;
				}
				const std::int32_t sA = texel[3];
				if (!useBlend || sA >= 255) {
					std::memcpy(dstPx, texel, 4);
				} else {
					allOpaque = false;
					if (sA != 0) {
						StoreSpanPixel(dstPx, texel[0], texel[1], texel[2], sA, true);
					}
				}
			}
			return allOpaque;
#else
			for (; count > 0; count--, dstPx += 4) {
				const std::uint8_t* texel = texPixels + ((((vFix >> 16) & maskV) << texWShift) + ((uFix >> 16) & maskU)) * 4;
				uFix += dudxFix;
				vFix += dvdxFix;
				const std::int32_t sA = texel[3];
				if (!useBlend || sA >= 255) {
					std::memcpy(dstPx, texel, 4);
				} else if (sA != 0) {
					StoreSpanPixel(dstPx, texel[0], texel[1], texel[2], sA, true);
				}
			}
			return false;
#endif
		}

		// =====================================================================
		// Tile-local affine quad rasterizer (rotated/scaled sprites)
		// The per-command state (vertices, UV gradients, edge-function increments, texture / tint / blend
		// derivation) comes precomputed in `prep` (see PrepareQuad); only the tile clip and the row walk
		// remain per-tile, evaluated with the identical expressions.
		// =====================================================================
		static void DrawAffineQuadTile(const DrawContext& ctx, const SwTileRenderer::PreparedQuad& prep,
		                               std::uint8_t* tileBuf, std::int32_t tileX, std::int32_t tileY,
		                               std::int32_t tileW, std::int32_t tileH)
		{
			// Precomputed per-command state (local names kept so the loops below stay verbatim)
			const Vertex2D v0 = prep.v[0], v1 = prep.v[1], v2 = prep.v[2], v3 = prep.v[3];
			const float dudx = prep.dudx, dudy = prep.dudy;
			const float dvdx = prep.dvdx, dvdy = prep.dvdy;
			const float t1_w0_dx = prep.t1w0dx, t1_w1_dx = prep.t1w1dx, t1_w2_dx = prep.t1w2dx;
			const float t2_w0_dx = prep.t2w0dx, t2_w1_dx = prep.t2w1dx, t2_w2_dx = prep.t2w2dx;
			const bool sign1 = prep.sign1;
			const bool sign2 = prep.sign2;

			// Clip to tile bounds
			std::int32_t xMin = tileX, xMax = tileX + tileW - 1;
			std::int32_t yMin = tileY, yMax = tileY + tileH - 1;

			// Also clip to the quad bounding box
			xMin = std::max(xMin, static_cast<std::int32_t>(prep.fxMin));
			xMax = std::min(xMax, static_cast<std::int32_t>(prep.fxMax));
			yMin = std::max(yMin, static_cast<std::int32_t>(prep.fyMin));
			yMax = std::min(yMax, static_cast<std::int32_t>(prep.fyMax));

			if (ctx.scissorEnabled) {
				xMin = std::max<std::int32_t>(xMin, ctx.scissorRect.X);
				xMax = std::min<std::int32_t>(xMax, ctx.scissorRect.X + ctx.scissorRect.W - 1);
				yMin = std::max<std::int32_t>(yMin, ctx.scissorRect.Y);
				yMax = std::min<std::int32_t>(yMax, ctx.scissorRect.Y + ctx.scissorRect.H - 1);
			}
			if (xMin > xMax || yMin > yMax) return;

			const std::uint8_t* texPixels = prep.texPixels;
			const std::int32_t texW = prep.texW;
			const std::int32_t texH = prep.texH;
			const std::int32_t texBpp = prep.texBpp;
			const SamplerWrapping wrapS = prep.wrapS;
			const SamplerWrapping wrapT = prep.wrapT;
			const bool useLinear = prep.useLinear;
			const std::int32_t tR = prep.tR, tG = prep.tG, tB = prep.tB, tA = prep.tA;
			const bool whiteTint = prep.whiteTint;
			const bool useBlend = prep.useBlend;
			const bool useFastBlend = prep.useFastBlend;
			const std::int32_t dudxFix = prep.dudxFix;
			const std::int32_t dvdxFix = prep.dvdxFix;

			const FragmentShaderFn cachedShader = ctx.fragmentShader;

			// Fully transparent solid fill under the fast blend: every pixel would be skipped
			if DEATH_UNLIKELY(prep.constantFill && useFastBlend && prep.constColor[3] == 0) {
				return;
			}

			auto covered = [&prep, sign1, sign2](float a0, float a1, float a2, float b0, float b1, float b2) {
				return (prep.tri1Valid && ((a0 >= 0.0f) == sign1) && ((a1 >= 0.0f) == sign1) && ((a2 >= 0.0f) == sign1)) ||
					(prep.tri2Valid && ((b0 >= 0.0f) == sign2) && ((b1 >= 0.0f) == sign2) && ((b2 >= 0.0f) == sign2));
			};

			// Nearest-sampled texture repeating with a power-of-two size (the menu's rotated layers), either an
			// R8 / RG8 index texture through the palette table or a plain RGBA8 one with an optional tint:
			// the covered span is shaded by a loop of its own, without the generic body's branches
			const SwPaletteLut* lut = ctx.paletteLut;
			const bool plainSpan = (lut == nullptr && cachedShader == nullptr && !prep.constantFill && texBpp == 4);
			const bool lutSpan = (lut != nullptr && texBpp <= 2 && lut->indexByteOffset < texBpp && lut->alphaByteOffset < texBpp);
			const bool fastSpan = (prep.convex && texPixels != nullptr && !useLinear && (lutSpan || plainSpan) &&
				(useFastBlend || !useBlend) && wrapS == SamplerWrapping::Repeat && wrapT == SamplerWrapping::Repeat &&
				(texW & (texW - 1)) == 0 && (texH & (texH - 1)) == 0);
			std::int32_t texWShift = 0;
			while (fastSpan && (1 << texWShift) < texW) {
				texWShift++;
			}

			// A convex quad that holds the pixel centres a pixel around the piece holds the whole piece: every row then spans
			// it from xMin to xMax, what the row scans below would find, so they're skipped (the big rotated layers)
			bool coversPiece = false;
			if (prep.convex) {
				const auto inside = [&](float x, float y) {
					return covered((v2.x - v1.x) * (y - v1.y) - (v2.y - v1.y) * (x - v1.x),
						(v0.x - v2.x) * (y - v2.y) - (v0.y - v2.y) * (x - v2.x),
						(v1.x - v0.x) * (y - v0.y) - (v1.y - v0.y) * (x - v0.x),
						(v3.x - v1.x) * (y - v1.y) - (v3.y - v1.y) * (x - v1.x),
						(v2.x - v3.x) * (y - v3.y) - (v2.y - v3.y) * (x - v3.x),
						(v1.x - v2.x) * (y - v2.y) - (v1.y - v2.y) * (x - v2.x));
				};
				const float left = xMin - 0.5f, right = xMax + 1.5f, top = yMin - 0.5f, bottom = yMax + 1.5f;
				coversPiece = (inside(left, top) && inside(right, top) && inside(left, bottom) && inside(right, bottom));
			}
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			// The last row the span below wrote whole, and its pixels
			std::int32_t wholeRow = INT32_MIN, wholeRowFrom = 0, wholeRowTo = -1;
			// When every pair of rows of the tile is the same before this command (see RenderCommandToTile()), a row it draws
			// over the whole tile gives the one below the same pixels too, opaque or not. When it copies every odd row of the
			// whole tile, the pairs are the same after it as well.
			const bool wholeTile = (coversPiece && fastSpan && whiteTint && xMin == tileX && xMax == tileX + tileW - 1 &&
				yMin == tileY && yMax == tileY + tileH - 1);
#	if defined(WITH_THREADS)
			static_cast<void>(wholeTile);
			const bool pairedBefore = false;
#	else
			const bool pairedBefore = (wholeTile && g_pairedRowsBefore);
#	endif
			std::int32_t spanRow = INT32_MIN;
			std::int32_t oddRows = 0, copiedOddRows = 0;
#endif

			for (std::int32_t py = yMin; py <= yMax; py++) {
				const float pyCtr = py + 0.5f;
				const std::int32_t localRow = py - tileY;

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
				// The row copied below, before the coordinates of it are worked out: one that covers the piece spans all of it
				if (coversPiece && (py & 1) != 0) {
					oddRows++;
					if ((wholeRow == py - 1 && wholeRowFrom == xMin && wholeRowTo == xMax) || (pairedBefore && spanRow == py - 1)) {
						std::uint8_t* dstPx = tileBuf + (localRow * SwTileRenderer::TileSize + (xMin - tileX)) * 4;
						SwCopy32(dstPx, dstPx - SwTileRenderer::TileSize * 4, std::size_t(xMax - xMin + 1));
						copiedOddRows++;
						continue;
					}
				}
#endif

				// Edge functions at start of row
				float px0f = xMin + 0.5f;
				float t1_w0 = 0.0f, t1_w1 = 0.0f, t1_w2 = 0.0f, t2_w0 = 0.0f, t2_w1 = 0.0f, t2_w2 = 0.0f;
				if (!coversPiece) {
					t1_w0 = (v2.x - v1.x) * (pyCtr - v1.y) - (v2.y - v1.y) * (px0f - v1.x);
					t1_w1 = (v0.x - v2.x) * (pyCtr - v2.y) - (v0.y - v2.y) * (px0f - v2.x);
					t1_w2 = (v1.x - v0.x) * (pyCtr - v0.y) - (v1.y - v0.y) * (px0f - v0.x);
					t2_w0 = (v3.x - v1.x) * (pyCtr - v1.y) - (v3.y - v1.y) * (px0f - v1.x);
					t2_w1 = (v2.x - v3.x) * (pyCtr - v3.y) - (v2.y - v3.y) * (px0f - v3.x);
					t2_w2 = (v1.x - v2.x) * (pyCtr - v2.y) - (v1.y - v2.y) * (px0f - v2.x);
				}

				// UV at start of row
				float relX = px0f - v0.x;
				float relY = pyCtr - v0.y;
				float uStart = v0.u + dudx * relX + dudy * relY;
				float vStart = v0.v + dvdx * relX + dvdy * relY;

				std::int32_t uFix = (texPixels != nullptr ? static_cast<std::int32_t>(uStart * texW * 65536.0f) : 0);
				std::int32_t vFix = (texPixels != nullptr ? static_cast<std::int32_t>(vStart * texH * 65536.0f) : 0);

				std::int32_t pxFrom = xMin, pxTo = xMax;
				bool tested = true;
				if (prep.convex) {
					// A convex quad crosses the row as one span: find both of its ends, then shade it without
					// the edge tests (which also closes any rounding crack along the shared diagonal)
					while (!coversPiece && pxFrom <= xMax && !covered(t1_w0, t1_w1, t1_w2, t2_w0, t2_w1, t2_w2)) {
						t1_w0 += t1_w0_dx; t1_w1 += t1_w1_dx; t1_w2 += t1_w2_dx;
						t2_w0 += t2_w0_dx; t2_w1 += t2_w1_dx; t2_w2 += t2_w2_dx;
						pxFrom++;
					}
					if (pxFrom > xMax) continue;

					if (!coversPiece) {
						const float pxRf = xMax + 0.5f;
						float r1_0 = (v2.x - v1.x) * (pyCtr - v1.y) - (v2.y - v1.y) * (pxRf - v1.x);
						float r1_1 = (v0.x - v2.x) * (pyCtr - v2.y) - (v0.y - v2.y) * (pxRf - v2.x);
						float r1_2 = (v1.x - v0.x) * (pyCtr - v0.y) - (v1.y - v0.y) * (pxRf - v0.x);
						float r2_0 = (v3.x - v1.x) * (pyCtr - v1.y) - (v3.y - v1.y) * (pxRf - v1.x);
						float r2_1 = (v2.x - v3.x) * (pyCtr - v3.y) - (v2.y - v3.y) * (pxRf - v3.x);
						float r2_2 = (v1.x - v2.x) * (pyCtr - v2.y) - (v1.y - v2.y) * (pxRf - v2.x);
						while (pxTo > pxFrom && !covered(r1_0, r1_1, r1_2, r2_0, r2_1, r2_2)) {
							r1_0 -= t1_w0_dx; r1_1 -= t1_w1_dx; r1_2 -= t1_w2_dx;
							r2_0 -= t2_w0_dx; r2_1 -= t2_w1_dx; r2_2 -= t2_w2_dx;
							pxTo--;
						}
					}

					uFix += (pxFrom - xMin) * dudxFix;
					vFix += (pxFrom - xMin) * dvdxFix;
					tested = false;

					if (fastSpan) {
						// The same texel, palette / tint and blend as the generic body below
						const std::int32_t maskU = texW - 1, maskV = texH - 1;
						std::uint8_t* dstPx = tileBuf + (localRow * SwTileRenderer::TileSize + (pxFrom - tileX)) * 4;
						if (lutSpan) {
							const std::uint8_t (*packed)[4] = lut->packed;
							const std::int32_t indexByteOffset = lut->indexByteOffset;
							const std::int32_t alphaByteOffset = lut->alphaByteOffset;
							for (std::int32_t px = pxFrom; px <= pxTo; px++, dstPx += 4) {
								const std::uint8_t* texel = texPixels + ((((vFix >> 16) & maskV) << texWShift) + ((uFix >> 16) & maskU)) * texBpp;
								uFix += dudxFix; vFix += dvdxFix;
								const std::uint8_t idx = texel[indexByteOffset];
								const std::uint8_t* entry = packed[idx];
								std::int32_t sA = entry[3];
								if (alphaByteOffset >= 0) {
									// Per-pixel source alpha, exactly as ApplyPaletteLutPixel()
									const std::uint8_t alphaByte = texel[alphaByteOffset];
									if (alphaByte == 0) {
										sA = 0;
									} else if (alphaByte != 255) {
										const float palA = lut->palAlphaByte[idx] / 255.0f;
										const float srcA = alphaByte / 255.0f;
										sA = SwQuantizeColor((palA * srcA) * lut->tintAlpha);
									}
								}
								StoreSpanPixel(dstPx, entry[0], entry[1], entry[2], sA, useBlend);
							}
						} else if (whiteTint) {
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
							// With the detail reduced, an odd row takes the texels of the row above where that one came out whole
							// over the same pixels: it's copied (an opaque layer turned on the screen, as in the menu)
							if ((py & 1) != 0 && wholeRow == py - 1 && wholeRowFrom == pxFrom && wholeRowTo == pxTo) {
								SwCopy32(dstPx, dstPx - SwTileRenderer::TileSize * 4, std::size_t(pxTo - pxFrom + 1));
								continue;
							}
							if (AffineSpanRgba(dstPx, pxTo - pxFrom + 1, texPixels, uFix, vFix, dudxFix, dvdxFix, maskU, maskV, texWShift, useBlend, pxFrom)) {
								wholeRow = py;
								wholeRowFrom = pxFrom;
								wholeRowTo = pxTo;
							}
							spanRow = py;
#else
							AffineSpanRgba(dstPx, pxTo - pxFrom + 1, texPixels, uFix, vFix, dudxFix, dvdxFix, maskU, maskV, texWShift, useBlend, pxFrom);
#endif
						} else {
							for (std::int32_t px = pxFrom; px <= pxTo; px++, dstPx += 4) {
								const std::uint8_t* texel = texPixels + ((((vFix >> 16) & maskV) << texWShift) + ((uFix >> 16) & maskU)) * 4;
								uFix += dudxFix; vFix += dvdxFix;
								StoreSpanPixel(dstPx, (texel[0] * tR) >> 8, (texel[1] * tG) >> 8, (texel[2] * tB) >> 8, (texel[3] * tA) >> 8, useBlend);
							}
						}
						continue;
					}
				}

				for (std::int32_t px = pxFrom; px <= pxTo; px++) {
					if (!tested || covered(t1_w0, t1_w1, t1_w2, t2_w0, t2_w1, t2_w2)) {
						const std::int32_t localCol = px - tileX;
						// PARANOID: float→int rounding can push these just outside the tile
						if DEATH_UNLIKELY(localRow < 0 || localRow >= tileH || localCol < 0 || localCol >= tileW) goto NextPixel;
						{
							std::uint8_t* dstPx = tileBuf + (localRow * SwTileRenderer::TileSize + localCol) * 4;

							std::int32_t sR, sG, sB, sA;
							if (texPixels != nullptr) {
								if (useLinear) {
									std::uint8_t raw[4];
									SampleBilinearFix(texPixels, texW, texH, texBpp, uFix, vFix, wrapS, wrapT, raw);
									sR = raw[0]; sG = raw[1]; sB = raw[2]; sA = raw[3];
								} else {
									std::int32_t srcX = std::max<std::int32_t>(0, std::min<std::int32_t>(texW - 1, WrapTexelFix(uFix, texW, wrapS)));
									std::int32_t srcY = std::max<std::int32_t>(0, std::min<std::int32_t>(texH - 1, WrapTexelFix(vFix, texH, wrapT)));
									std::uint8_t raw[4];
									SwExpandTexel(raw, texPixels + (static_cast<std::size_t>(srcY) * texW + srcX) * texBpp, texBpp);
									sR = raw[0]; sG = raw[1]; sB = raw[2]; sA = raw[3];
								}
							} else {
								sR = 255; sG = 255; sB = 255; sA = 255;
							}

							// Palette LUT, constant fill, tint or shader
							if DEATH_UNLIKELY(ctx.paletteLut != nullptr) {
								// PaletteRemap fast path (see the scanline variant above); rotated palette
								// sprites land here
								std::uint8_t px4[4] = {
									static_cast<std::uint8_t>(sR), static_cast<std::uint8_t>(sG),
									static_cast<std::uint8_t>(sB), static_cast<std::uint8_t>(sA)
								};
								ApplyPaletteLutPixel(*ctx.paletteLut, px4);
								sR = px4[0]; sG = px4[1]; sB = px4[2]; sA = px4[3];
							} else if DEATH_UNLIKELY(prep.constantFill) {
								// Rotated solid fill: consume the precomputed constant (identical to what
								// the fragment would write) instead of calling it per pixel
								sR = prep.constColor[0]; sG = prep.constColor[1]; sB = prep.constColor[2]; sA = prep.constColor[3];
							} else if DEATH_UNLIKELY(cachedShader != nullptr) {
								std::uint8_t px4[4] = {
									static_cast<std::uint8_t>(sR), static_cast<std::uint8_t>(sG),
									static_cast<std::uint8_t>(sB), static_cast<std::uint8_t>(sA)
								};
								FragmentShaderInput fsInput;
								fsInput.rgba = px4;
								fsInput.u = uFix / 65536.0f / static_cast<float>(texW > 0 ? texW : 1);
								fsInput.v = vFix / 65536.0f / static_cast<float>(texH > 0 ? texH : 1);
								fsInput.x = px;
								fsInput.y = py;
								fsInput.texWidth = texW;
								fsInput.texHeight = texH;
								fsInput.textures = ctx.textures;
								fsInput.color = ctx.ff.color;
								fsInput.userData = ctx.fragmentShaderUserData;
								cachedShader(fsInput);
								sR = px4[0]; sG = px4[1]; sB = px4[2]; sA = px4[3];
							} else if DEATH_UNLIKELY(!whiteTint) {
								sR = (sR * tR) >> 8;
								sG = (sG * tG) >> 8;
								sB = (sB * tB) >> 8;
								sA = (sA * tA) >> 8;
							}

							// Blend
							if (useBlend) {
								if (sA == 0) goto NextPixel;
								if (useFastBlend) {
									if (sA >= 255) {
										dstPx[0] = static_cast<std::uint8_t>(sR);
										dstPx[1] = static_cast<std::uint8_t>(sG);
										dstPx[2] = static_cast<std::uint8_t>(sB);
										dstPx[3] = static_cast<std::uint8_t>(sA);
									} else {
										const std::int32_t inv = 255 - sA;
										dstPx[0] = static_cast<std::uint8_t>((sR * sA + dstPx[0] * inv) >> 8);
										dstPx[1] = static_cast<std::uint8_t>((sG * sA + dstPx[1] * inv) >> 8);
										dstPx[2] = static_cast<std::uint8_t>((sB * sA + dstPx[2] * inv) >> 8);
										dstPx[3] = static_cast<std::uint8_t>((sA * 255 + dstPx[3] * inv) >> 8);
									}
								} else if (prep.useAddBlend) {
									SwBlendAdditivePixel(dstPx, sR, sG, sB, sA);
								} else {
									const std::uint8_t src[4] = { static_cast<std::uint8_t>(sR), static_cast<std::uint8_t>(sG), static_cast<std::uint8_t>(sB), static_cast<std::uint8_t>(sA) };
									BlendPixelGenericFactors(dstPx, src, ctx.blendSrc, ctx.blendDst);
								}
							} else {
								dstPx[0] = static_cast<std::uint8_t>(sR);
								dstPx[1] = static_cast<std::uint8_t>(sG);
								dstPx[2] = static_cast<std::uint8_t>(sB);
								dstPx[3] = static_cast<std::uint8_t>(sA);
							}
						}
					}

				NextPixel:
					if (tested) {
						t1_w0 += t1_w0_dx; t1_w1 += t1_w1_dx; t1_w2 += t1_w2_dx;
						t2_w0 += t2_w0_dx; t2_w1 += t2_w1_dx; t2_w2 += t2_w2_dx;
					}
					uFix += dudxFix; vFix += dvdxFix;
				}
			}

#if defined(RHI_SOFTWARE_REDUCED_DETAIL) && !defined(WITH_THREADS)
			if (wholeTile && oddRows > 0 && copiedOddRows == oddRows) {
				g_pairedRowsTile.TileX = tileX;
				g_pairedRowsTile.TileY = tileY;
				g_pairedRowsTile.Flush = g_flushSerial;
				g_pairedRowsTile.Valid = true;
			}
#endif
		}

		// Called by SwTileRenderer::Flush() before the tiles of a flush are rasterized
		void BeginFlush()
		{
#if !defined(WITH_THREADS)
			g_flushSerial++;
#endif
		}

		// =====================================================================
		// Main entry point: render a single command into the tile buffer
		// =====================================================================
		void RenderCommandToTile(const DrawContext& ctx, const SwTileRenderer::PreparedQuad* prep,
		                         PrimitiveType type,
		                         std::int32_t firstVertex, std::int32_t count,
		                         std::uint8_t* tileBuffer, std::int32_t tileX, std::int32_t tileY,
		                         std::int32_t tileW, std::int32_t tileH,
		                         std::int32_t viewportX, std::int32_t viewportY,
		                         std::int32_t viewportW, std::int32_t viewportH)
		{
#if defined(RHI_SOFTWARE_REDUCED_DETAIL) && !defined(WITH_THREADS)
			// The commands of a tile are drawn one after another, each one but a rotated quad that keeps the rows in
			// pairs leaves them as it likes
			g_pairedRowsBefore = (g_pairedRowsTile.Valid && g_pairedRowsTile.TileX == tileX && g_pairedRowsTile.TileY == tileY &&
				g_pairedRowsTile.Flush == g_flushSerial);
			g_pairedRowsTile.Valid = false;
#endif
			// Fast path: procedural 4-vertex quad (most common case). SubmitCommand prepared the vertices
			// and derived state once per command; a caller without a prepared command derives one locally.
			if DEATH_LIKELY(type == PrimitiveType::TriangleStrip && count == 4 && firstVertex == 0 &&
							ctx.vertexData == nullptr) {
				SwTileRenderer::PreparedQuad localPrep;
				if DEATH_UNLIKELY(prep == nullptr) {
					PrepareQuad(ctx, viewportX, viewportY, viewportW, viewportH, localPrep);
					prep = &localPrep;
				}
				if DEATH_UNLIKELY(!prep->valid) {
					return; // degenerate quad — draws nothing on any path
				}
				if (prep->axisAligned) {
					DrawAxisAlignedQuadTile(ctx, *prep, tileBuffer, tileX, tileY, tileW, tileH);
				} else {
					DrawAffineQuadTile(ctx, *prep, tileBuffer, tileX, tileY, tileW, tileH);
				}
				return;
			}

			// Generic triangle rasterization path (per-pixel, tile-clipped)
			SmallVector<std::int32_t, 6> indices;
			if (type == PrimitiveType::TriangleStrip || type == PrimitiveType::Triangles || type == PrimitiveType::TriangleFan) {
				indices.resize(static_cast<std::size_t>(count));
				for (std::int32_t i = 0; i < count; ++i) {
					indices[i] = firstVertex + i;
				}
			}

			auto rasterTri = [&](Vertex2D va, Vertex2D vb, Vertex2D vc) {
				// Simplified triangle rasterizer clipped to the tile
				float w0_dx = vb.y - vc.y, w0_dy = vc.x - vb.x;
				float w1_dx = vc.y - va.y, w1_dy = va.x - vc.x;
				float w2_dx = va.y - vb.y, w2_dy = vb.x - va.x;
				float area = (vc.x - vb.x) * (va.y - vb.y) - (vc.y - vb.y) * (va.x - vb.x);
				if DEATH_UNLIKELY(std::fabs(area) < 1e-6f) {
					return;
				}
				// Orientation-normalize so the interior is positive for every winding, then decide the
				// exact w == 0 edge pixels with a top-left fill rule (include when the normalized edge
				// gradient points right, or straight down for horizontal edges). Two strip triangles
				// sharing a diagonal then cover each of its pixels exactly once - the previous symmetric
				// ">= vs sign" rule made both triangles exclude (or both include) the shared edge,
				// leaving a one-pixel crack (or a double-blend seam) across mesh strips.
				const float orient = (area > 0.0f ? 1.0f : -1.0f);
				area *= orient;
				w0_dx *= orient; w0_dy *= orient;
				w1_dx *= orient; w1_dy *= orient;
				w2_dx *= orient; w2_dy *= orient;
				const float invArea = 1.0f / area;
				const bool incl0 = (w0_dx > 0.0f || (w0_dx == 0.0f && w0_dy > 0.0f));
				const bool incl1 = (w1_dx > 0.0f || (w1_dx == 0.0f && w1_dy > 0.0f));
				const bool incl2 = (w2_dx > 0.0f || (w2_dx == 0.0f && w2_dy > 0.0f));

				std::int32_t minX = std::max(tileX, static_cast<std::int32_t>(std::min({va.x, vb.x, vc.x})));
				std::int32_t maxX = std::min(tileX + tileW - 1, static_cast<std::int32_t>(std::max({va.x, vb.x, vc.x})));
				std::int32_t minY = std::max(tileY, static_cast<std::int32_t>(std::min({va.y, vb.y, vc.y})));
				std::int32_t maxY = std::min(tileY + tileH - 1, static_cast<std::int32_t>(std::max({va.y, vb.y, vc.y})));

				if DEATH_UNLIKELY(ctx.scissorEnabled) {
					minX = std::max<std::int32_t>(minX, ctx.scissorRect.X);
					maxX = std::min<std::int32_t>(maxX, ctx.scissorRect.X + ctx.scissorRect.W - 1);
					minY = std::max<std::int32_t>(minY, ctx.scissorRect.Y);
					maxY = std::min<std::int32_t>(maxY, ctx.scissorRect.Y + ctx.scissorRect.H - 1);
				}
				if DEATH_UNLIKELY(minX > maxX || minY > maxY) {
					return;
				}

				const SwTexture* tex = (ctx.ff.hasTexture && ctx.ff.textureUnit < static_cast<std::int32_t>(MaxTextureUnits)
				                ? ctx.textures[ctx.ff.textureUnit] : nullptr);
				const std::uint8_t* texPixels = (tex != nullptr ? tex->GetPixels(0) : nullptr);
				const std::int32_t texW = (tex != nullptr ? tex->GetWidth() : 0);
				const std::int32_t texH = (tex != nullptr ? tex->GetHeight() : 0);
				const std::int32_t texBpp = (tex != nullptr ? tex->GetBytesPerPixel() : 4);
				if DEATH_UNLIKELY(texPixels != nullptr && (texW <= 0 || texH <= 0)) {
					texPixels = nullptr;	// Malformed texture - treat as untextured (see PrepareQuad's guard)
				}
				const SamplerWrapping wrapS = (tex != nullptr ? tex->GetWrapS() : SamplerWrapping::ClampToEdge);
				const SamplerWrapping wrapT = (tex != nullptr ? tex->GetWrapT() : SamplerWrapping::ClampToEdge);
				const bool useLinear = (tex != nullptr && tex->GetMagFilter() == SamplerFilter::Linear && texW > 1 && texH > 1);

				const std::int32_t tR = static_cast<std::int32_t>(std::min(1.0f, ctx.ff.color[0]) * 255.0f + 0.5f);
				const std::int32_t tG = static_cast<std::int32_t>(std::min(1.0f, ctx.ff.color[1]) * 255.0f + 0.5f);
				const std::int32_t tB = static_cast<std::int32_t>(std::min(1.0f, ctx.ff.color[2]) * 255.0f + 0.5f);
				const std::int32_t tA = static_cast<std::int32_t>(std::min(1.0f, ctx.ff.color[3]) * 255.0f + 0.5f);
				const bool useBlend = ctx.blendingEnabled;
				const bool useFastBlend = (useBlend && ctx.blendSrc == SwBlendFactor::SrcAlpha && ctx.blendDst == SwBlendFactor::OneMinusSrcAlpha);
				const FragmentShaderFn cachedShader = ctx.fragmentShader;

				const float px0f = minX + 0.5f, py0f = minY + 0.5f;
				float w0_row = orient * ((vc.x - vb.x) * (py0f - vb.y) - (vc.y - vb.y) * (px0f - vb.x));
				float w1_row = orient * ((va.x - vc.x) * (py0f - vc.y) - (va.y - vc.y) * (px0f - vc.x));
				float w2_row = orient * ((vb.x - va.x) * (py0f - va.y) - (vb.y - va.y) * (px0f - va.x));

				for (std::int32_t py = minY; py <= maxY; py++) {
					float w0 = w0_row, w1 = w1_row, w2 = w2_row;
					for (std::int32_t px = minX; px <= maxX; ++px, w0 += w0_dx, w1 += w1_dx, w2 += w2_dx) {
						if ((w0 < 0.0f || (w0 == 0.0f && !incl0)) ||
						    (w1 < 0.0f || (w1 == 0.0f && !incl1)) ||
						    (w2 < 0.0f || (w2 == 0.0f && !incl2))) {
							continue;
						}

						const float b0 = w0 * invArea, b1 = w1 * invArea, b2 = w2 * invArea;
						float u = b0 * va.u + b1 * vb.u + b2 * vc.u;
						float vv = b0 * va.v + b1 * vb.v + b2 * vc.v;

						// The sampling below is a verbatim copy of the immediate path's RasterizeTriangle
						// (SwRaster.cpp) so a deferred triangle produces the same bytes as an immediate one
						std::int32_t sR, sG, sB, sA;
						if (texPixels != nullptr && useLinear) {
							u = WrapUV(u, wrapS);
							vv = WrapUV(vv, wrapT);
							std::uint8_t raw[4];
							SampleBilinearFloat(texPixels, texW, texH, texBpp, u, vv, wrapS, wrapT, raw);
							sR = raw[0]; sG = raw[1]; sB = raw[2]; sA = raw[3];
						} else if (texPixels != nullptr) {
							u = WrapUV(u, wrapS);
							vv = WrapUV(vv, wrapT);
							const std::int32_t srcX = std::max<std::int32_t>(0, std::min<std::int32_t>(texW - 1, static_cast<std::int32_t>(u * (texW - 1) + 0.5f)));
							const std::int32_t srcY = std::max<std::int32_t>(0, std::min<std::int32_t>(texH - 1, static_cast<std::int32_t>(vv * (texH - 1) + 0.5f)));
							std::uint8_t raw[4];
							SwExpandTexel(raw, texPixels + (srcY * texW + srcX) * texBpp, texBpp);
							sR = raw[0]; sG = raw[1]; sB = raw[2]; sA = raw[3];
						} else {
							sR = 255; sG = 255; sB = 255; sA = 255;
						}

						// Apply the transpiled fragment or the vertex-color tint (same as the immediate path)
						if DEATH_UNLIKELY(cachedShader != nullptr) {
							std::uint8_t px4[4] = {
								static_cast<std::uint8_t>(sR), static_cast<std::uint8_t>(sG),
								static_cast<std::uint8_t>(sB), static_cast<std::uint8_t>(sA)
							};
							FragmentShaderInput fsInput;
							fsInput.rgba = px4;
							fsInput.u = u;
							fsInput.v = vv;
							fsInput.x = px;
							fsInput.y = py;
							fsInput.texWidth = texW;
							fsInput.texHeight = texH;
							fsInput.textures = ctx.textures;
							fsInput.color = ctx.ff.color;
							fsInput.userData = ctx.fragmentShaderUserData;
							cachedShader(fsInput);
							sR = px4[0]; sG = px4[1]; sB = px4[2]; sA = px4[3];
						} else {
							sR = (sR * tR) >> 8; sG = (sG * tG) >> 8;
							sB = (sB * tB) >> 8; sA = (sA * tA) >> 8;
						}

						const std::int32_t localRow = py - tileY;
						const std::int32_t localCol = px - tileX;
						std::uint8_t* dstPx = tileBuffer + (localRow * SwTileRenderer::TileSize + localCol) * 4;

						if (useBlend) {
							if (sA == 0) continue;
							if (useFastBlend) {
								if (sA >= 255) {
									dstPx[0] = static_cast<std::uint8_t>(sR); dstPx[1] = static_cast<std::uint8_t>(sG);
									dstPx[2] = static_cast<std::uint8_t>(sB); dstPx[3] = static_cast<std::uint8_t>(sA);
								} else {
									const std::int32_t inv = 255 - sA;
									dstPx[0] = static_cast<std::uint8_t>((sR * sA + dstPx[0] * inv) >> 8);
									dstPx[1] = static_cast<std::uint8_t>((sG * sA + dstPx[1] * inv) >> 8);
									dstPx[2] = static_cast<std::uint8_t>((sB * sA + dstPx[2] * inv) >> 8);
									dstPx[3] = static_cast<std::uint8_t>((sA * 255 + dstPx[3] * inv) >> 8);
								}
							} else if (ctx.blendSrc == SwBlendFactor::SrcAlpha && ctx.blendDst == SwBlendFactor::One) {
								SwBlendAdditivePixel(dstPx, sR, sG, sB, sA);
							} else {
								const std::uint8_t src[4] = { static_cast<std::uint8_t>(sR), static_cast<std::uint8_t>(sG), static_cast<std::uint8_t>(sB), static_cast<std::uint8_t>(sA) };
								BlendPixelGenericFactors(dstPx, src, ctx.blendSrc, ctx.blendDst);
							}
						} else {
							dstPx[0] = static_cast<std::uint8_t>(sR); dstPx[1] = static_cast<std::uint8_t>(sG);
							dstPx[2] = static_cast<std::uint8_t>(sB); dstPx[3] = static_cast<std::uint8_t>(sA);
						}
					}
					w0_row += w0_dy; w1_row += w1_dy; w2_row += w2_dy;
				}
			};

			// Dispatch based on primitive type
			switch (type) {
				case PrimitiveType::Triangles:
					for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
						rasterTri(FetchVertex(ctx, indices[i], viewportX, viewportY, viewportW, viewportH),
						          FetchVertex(ctx, indices[i + 1], viewportX, viewportY, viewportW, viewportH),
						          FetchVertex(ctx, indices[i + 2], viewportX, viewportY, viewportW, viewportH));
					}
					break;
				case PrimitiveType::TriangleStrip:
					for (std::size_t i = 0; i + 2 < indices.size(); i++) {
						if (i & 1) {
							rasterTri(FetchVertex(ctx, indices[i], viewportX, viewportY, viewportW, viewportH),
							          FetchVertex(ctx, indices[i + 2], viewportX, viewportY, viewportW, viewportH),
							          FetchVertex(ctx, indices[i + 1], viewportX, viewportY, viewportW, viewportH));
						} else {
							rasterTri(FetchVertex(ctx, indices[i], viewportX, viewportY, viewportW, viewportH),
							          FetchVertex(ctx, indices[i + 1], viewportX, viewportY, viewportW, viewportH),
							          FetchVertex(ctx, indices[i + 2], viewportX, viewportY, viewportW, viewportH));
						}
					}
					break;
				case PrimitiveType::TriangleFan:
					for (std::size_t i = 1; i + 1 < indices.size(); i++) {
						rasterTri(FetchVertex(ctx, indices[0], viewportX, viewportY, viewportW, viewportH),
						          FetchVertex(ctx, indices[i], viewportX, viewportY, viewportW, viewportH),
						          FetchVertex(ctx, indices[i + 1], viewportX, viewportY, viewportW, viewportH));
					}
					break;
				default:
					break;
			}
		}
	}
}

#endif
