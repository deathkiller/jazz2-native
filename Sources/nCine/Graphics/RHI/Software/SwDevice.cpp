#include "SwDevice.h"
#include "SwBuffer.h"
#include "SwRaster.h"
#include "SwScanlineOps.h"
#include "SwShaderProgram.h"
#include "SwRenderTarget.h"
#include "SwTileRenderer.h"
#include "../../../Base/Algorithms.h"
#include "../../../Base/FrameStatistics.h"
#include "SwTexture.h"

#include "../../../../Shaders/Generated/ShaderCompilerTypes.h"
#include "../../../../Shaders/Generated/SwGeneratedShaders.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <Containers/StringStl.h>

namespace nCine::RHI::Software
{
	namespace
	{
		/*
			Row forms of generated fragment shaders (see SpanShaderInput).

			The textured background of a level is a quad the size of the view whose shader depends mostly on the
			row: depth, fade and texture row are the same along it, only the texel column changes. The generated
			fragment worked all of that out for every pixel, 17 ms of a 20 ms frame at 720x405.

			The row form evaluates the same expressions in the same order, the row's part once, so its output is
			byte-identical (a debug build compares every span). A run of pixels on one texel is shaded once. A
			texture with no fast case (not 4 bytes a texel, or with a swizzle) goes through the fragment.
		*/
		struct ByteToUnit
		{
			float Values[256];
			ByteToUnit() {
				for (std::int32_t i = 0; i < 256; i++) {
					// Verbatim division, see sw::swTexture()
					Values[i] = i / 255.0f;
				}
			}
		};
		const ByteToUnit byteToUnit;

		inline std::uint8_t QuantizeUnit(float v)
		{
			// sw::packColor()'s quantization
			v = (v < 0.0f) ? 0.0f : (v > 1.0f ? 1.0f : v);
			const std::int32_t i = static_cast<std::int32_t>(v * 255.0f + 0.5f);
			return static_cast<std::uint8_t>((i < 0) ? 0 : (i > 255 ? 255 : i));
		}

		// Whether two values of whole 32-bit words hold the same bits, compared a word at a time: memcmp() of some C
		// libraries (DJGPP's) goes byte by byte, ten instructions for each
		template<class T>
		inline bool SameWords(const T& a, const T& b)
		{
			static_assert(sizeof(T) % sizeof(std::uint32_t) == 0, "Only whole words can be compared");
			const std::uint8_t* pa = reinterpret_cast<const std::uint8_t*>(&a);
			const std::uint8_t* pb = reinterpret_cast<const std::uint8_t*>(&b);
			for (std::size_t i = 0; i < sizeof(T); i += sizeof(std::uint32_t)) {
				std::uint32_t wa, wb;
				std::memcpy(&wa, pa + i, sizeof(wa));
				std::memcpy(&wb, pb + i, sizeof(wb));
				if (wa != wb) {
					return false;
				}
			}
			return true;
		}

		// The bytes R, G, B and A of a pixel in memory order as one word, put together in a register instead of in memory
		inline std::uint32_t PackPixelWord(std::uint32_t r, std::uint32_t g, std::uint32_t b, std::uint32_t a)
		{
#	if defined(DEATH_TARGET_BIG_ENDIAN)
			return (r << 24) | (g << 16) | (b << 8) | a;
#	else
			return r | (g << 8) | (b << 16) | (a << 24);
#	endif
		}

		// The nearest integer, halfway cases to the even one. On MS-DOS one instruction of the x87, its float to integer
		// truncation is three more and two switches of its control word.
		inline std::int32_t RoundToInt(float x)
		{
#	if defined(DEATH_TARGET_DOS)
			std::int32_t result;
			__asm__("fistpl %0" : "=m"(result) : "t"(x) : "st");
			return result;
#	else
			return std::int32_t(x < 0.0f ? x - 0.5f : x + 0.5f);
#	endif
		}

		// Whether two floats hold the same bits, without the compare of the x87
		inline bool SameBits(float a, float b)
		{
			std::uint32_t wa, wb;
			std::memcpy(&wa, &a, sizeof(wa));
			std::memcpy(&wb, &b, sizeof(wb));
			return (wa == wb);
		}

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
		// What the spans of one row of the sky take with the detail reduced, see TexturedBackgroundSpan()
		struct SkyRowParams
		{
			const std::uint8_t* TexRow;
			std::int32_t ColumnMask, WidthMask;
			// Texture columns for each texel of the quad and the column of its texel 0, in 16.16
			std::int32_t ColumnScaleFix, ColumnOffsetFix;
			std::int32_t Multiplier, AddR, AddG, AddB;
			bool NeedsClamp;
			std::uint8_t Alpha;
		};

		// One span of the sky with the detail reduced: a pixel in an odd screen column takes the color of the one to its
		// left, so the loop goes by pairs; a span starting in an odd column takes the one to its left too, so that the
		// tiles agree where they meet
		DEATH_NEVER_INLINE void ShadeSkySpan(const SpanShaderInput& in, const SkyRowParams& row)
		{
			const std::int32_t stepFix = std::int32_t((std::int64_t(in.dtxFix) * row.ColumnScaleFix) >> 16);
			std::int32_t columnFix = (std::int32_t((std::int64_t(in.txBase) * row.ColumnScaleFix) >> 16) + row.ColumnOffsetFix) & row.ColumnMask;
			const std::uint8_t* texRow = row.TexRow;
			const std::int32_t widthMask = row.WidthMask;
			const std::int32_t multiplier = row.Multiplier, addR = row.AddR, addG = row.AddG, addB = row.AddB;
			const bool needsClamp = row.NeedsClamp;
			const std::uint32_t alphaBits = PackPixelWord(0, 0, 0, row.Alpha);
			std::int32_t lastTx = -1;
			std::uint32_t lastPixel = 0;
			const auto pixelAt = [&](std::int32_t sampleFix) {
				const std::int32_t tx = (sampleFix >> 16) & widthMask;
				if (tx != lastTx) {
					lastTx = tx;
					const std::uint8_t* texel = texRow + static_cast<std::size_t>(tx) * 4;
					std::int32_t r = (texel[0] * multiplier + addR) >> 16;
					std::int32_t g = (texel[1] * multiplier + addG) >> 16;
					std::int32_t b = (texel[2] * multiplier + addB) >> 16;
					if (needsClamp) {
						r = (r < 0 ? 0 : (r > 255 ? 255 : r));
						g = (g < 0 ? 0 : (g > 255 ? 255 : g));
						b = (b < 0 ? 0 : (b > 255 ? 255 : b));
					}
					lastPixel = PackPixelWord(std::uint32_t(r), std::uint32_t(g), std::uint32_t(b), 0) | alphaBits;
				}
				return lastPixel;
			};

			std::uint32_t* out = reinterpret_cast<std::uint32_t*>(in.rgba);
			std::int32_t i = 0;
			if ((in.x & 1) != 0) {
				out[0] = pixelAt(columnFix - stepFix);
				columnFix += stepFix;
				i = 1;
			}
			std::int32_t stepPairFix = stepFix * 2;
#	if defined(DEATH_TARGET_DOS)
			// Written out for the x86, the compiler kept the column and the pixel in memory. Without a clamp each channel is
			// below 256 << 16, so it lands in its byte by a shift or a mask (bytes R, G, B, A in memory).
			std::int32_t pairs = (in.count - i) >> 1;
			if (!needsClamp && pairs > 0) {
				std::uint32_t* dst = out + i;
				i += pairs * 2;
				__asm__ __volatile__(
					"1:\n\t"
					"movl %%ebx, %%edx\n\t"
					"sarl $16, %%edx\n\t"
					"andl %[mask], %%edx\n\t"
					"cmpl %[lastTx], %%edx\n\t"
					"je 3f\n\t"
					"movl %%edx, %[lastTx]\n\t"
					"leal (%%esi,%%edx,4), %%edx\n\t"
					"movzbl 2(%%edx), %%eax\n\t"
					"imull %[mul], %%eax\n\t"
					"addl %[addB], %%eax\n\t"
					"andl $0xFFFF0000, %%eax\n\t"
					"orl %[alpha], %%eax\n\t"
					"movl %%eax, %[pixel]\n\t"
					"movzbl 1(%%edx), %%eax\n\t"
					"imull %[mul], %%eax\n\t"
					"addl %[addG], %%eax\n\t"
					"shrl $8, %%eax\n\t"
					"andl $0xFF00, %%eax\n\t"
					"orl %%eax, %[pixel]\n\t"
					"movzbl (%%edx), %%eax\n\t"
					"imull %[mul], %%eax\n\t"
					"addl %[addR], %%eax\n\t"
					"shrl $16, %%eax\n\t"
					"orl %[pixel], %%eax\n\t"
					"movl %%eax, %[pixel]\n\t"
					"jmp 4f\n\t"
					"3:\n\t"
					"movl %[pixel], %%eax\n\t"
					"4:\n\t"
					"movl %%eax, (%%edi)\n\t"
					"movl %%eax, 4(%%edi)\n\t"
					"addl $8, %%edi\n\t"
					"addl %[step], %%ebx\n\t"
					"decl %%ecx\n\t"
					"jnz 1b"
					: "+b"(columnFix), "+c"(pairs), "+D"(dst), [lastTx] "+m"(lastTx), [pixel] "+m"(lastPixel)
					: "S"(texRow), [mask] "m"(widthMask), [mul] "m"(multiplier), [addR] "m"(addR), [addG] "m"(addG), [addB] "m"(addB),
						[alpha] "m"(alphaBits), [step] "m"(stepPairFix)
					: "eax", "edx", "memory", "cc");
			}
#	endif
			for (; i + 1 < in.count; i += 2, columnFix += stepPairFix) {
				const std::uint32_t pixel = pixelAt(columnFix);
				out[i] = pixel;
				out[i + 1] = pixel;
			}
			if (i < in.count) {
				out[i] = pixelAt(columnFix);
			}
			if (in.opaque != nullptr) {
				*in.opaque = (row.Alpha == 255);
			}
		}
#endif

		template<class Uniforms, FragmentShaderFn Fragment>
		void TexturedBackgroundSpan(const SpanShaderInput& in)
		{
			using namespace sw;
			const SwTexture* tex = in.textures[0];
			const std::uint8_t* pixels = (tex != nullptr ? tex->GetPixels(0) : nullptr);
			const SwizzleChannel* swizzle = (tex != nullptr ? tex->GetSwizzle() : nullptr);
			const bool direct = (pixels != nullptr && tex->GetWidth() > 0 && tex->GetHeight() > 0 && tex->GetBytesPerPixel() == 4 &&
				swizzle[0] == SwizzleChannel::Red && swizzle[1] == SwizzleChannel::Green &&
				swizzle[2] == SwizzleChannel::Blue && swizzle[3] == SwizzleChannel::Alpha);
			if DEATH_UNLIKELY(!direct) {
				FragmentShaderInput fsInput;
				fsInput.v = in.v;
				fsInput.y = in.y;
				fsInput.texWidth = in.texWidth;
				fsInput.texHeight = in.texHeight;
				fsInput.textures = in.textures;
				fsInput.color = in.color;
				fsInput.userData = in.userData;
				std::int32_t txFix = in.txBase;
				for (std::int32_t i = 0; i < in.count; i++, txFix += in.dtxFix) {
					fsInput.rgba = &in.rgba[i * 4];
					fsInput.u = txFix / 65536.0f * in.invTexWidth;
					fsInput.x = in.x + i;
					Fragment(fsInput);
				}
				return;
			}

			// A copy, so that nothing written to the pixels can be taken for a change of the uniforms
			const Uniforms unis = *static_cast<const Uniforms*>(in.userData);
			const float opacity = in.color[3];

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
#	if !defined(WITH_THREADS)
			// With the detail reduced a pixel in an odd screen row takes the color of the one above: the span the same
			// draw gave for the row above (see below) is the same one when it starts and steps the same, and it's copied
			struct LastSpan
			{
				std::int32_t X, Y, Count, TxBase, DtxFix;
				const SwTexture* Texture;
				std::uint32_t TextureVersion;
				float Opacity;
				bool Opaque;
				Uniforms Unis;
				std::uint32_t Pixels[SwTileRenderer::TileSize];
			};
			static LastSpan lastSpan = {};
			static bool hasLastSpan = false;
			if ((in.y & 1) != 0 && hasLastSpan && lastSpan.Y == in.y - 1 && lastSpan.X == in.x && lastSpan.Count == in.count &&
				lastSpan.TxBase == in.txBase && lastSpan.DtxFix == in.dtxFix && lastSpan.Texture == tex &&
				lastSpan.TextureVersion == tex->GetContentVersion() && SameBits(lastSpan.Opacity, opacity) && SameWords(lastSpan.Unis, unis)) {
				std::memcpy(in.rgba, lastSpan.Pixels, std::size_t(in.count) * 4);
				if (in.opaque != nullptr) {
					*in.opaque = lastSpan.Opaque;
				}
				return;
			}
			const auto keepSpan = [&](bool opaque) {
				hasLastSpan = (in.count <= SwTileRenderer::TileSize);
				if (hasLastSpan) {
					lastSpan.X = in.x;
					lastSpan.Y = in.y;
					lastSpan.Count = in.count;
					lastSpan.TxBase = in.txBase;
					lastSpan.DtxFix = in.dtxFix;
					lastSpan.Texture = tex;
					lastSpan.TextureVersion = tex->GetContentVersion();
					lastSpan.Opacity = opacity;
					lastSpan.Opaque = opaque;
					lastSpan.Unis = unis;
					std::memcpy(lastSpan.Pixels, in.rgba, std::size_t(in.count) * 4);
				}
			};
#	else
			const auto keepSpan = [](bool) {};
#	endif

			// The terms of a row are the same for all of its spans, which the tiles of a band of rows draw one after the
			// other: the band keeps them for each of its rows, the spans of a row after the first take them from there
			struct SkyRow
			{
				std::int32_t Y, DtxFix;
				float V, InvTexWidth, Opacity;
				const SwTexture* Texture;
				std::uint32_t TextureVersion;
				Uniforms Unis;
				SkyRowParams Params;
				bool Valid;
			};
#	if defined(WITH_THREADS)
			SkyRow row = {};
#	else
			static SkyRow rows[SwTileRenderer::TileSize] = {};
			SkyRow& row = rows[in.y & (SwTileRenderer::TileSize - 1)];
#	endif
			if (row.Valid && row.Y == in.y && row.DtxFix == in.dtxFix && SameBits(row.V, in.v) && SameBits(row.InvTexWidth, in.invTexWidth) &&
				SameBits(row.Opacity, opacity) && row.Texture == tex && row.TextureVersion == tex->GetContentVersion() && SameWords(row.Unis, unis)) {
				ShadeSkySpan(in, row.Params);
				keepSpan(row.Params.Alpha == 255);
				return;
			}
#endif

			// legacyWarp() of TexturedBackground.shader as generated, the terms of the row
			const float horizonY = clamp(0.5f + unis.uHorizonOffset.y, 0.0f, 1.0f);
			const float aboveHorizon = in.v <= horizonY ? 1.0f : 0.0f;
			const float fromHorizon = aboveHorizon > 0.5f ? (horizonY - in.v) / max(horizonY, 0.0001f) : (in.v - horizonY) / max(1.0f - horizonY, 0.0001f);
			const float distance = 1.3f - fromHorizon;
			const float horizonDepth = distance;
			const float correction = unis.uViewSize.x * 9.0f / (unis.uViewSize.y * 16.0f);
			const float shiftX = unis.uShift.x / 256.0f;
			const float depthScale = 0.5f + 1.5f * horizonDepth;
			const float texturePosY = unis.uShift.y / 256.0f + (2.0f * aboveHorizon - 1.0f) * 0.5f * (1.0f - fromHorizon) * 1.4f * distance;
			const float horizonOpacity = clamp(distance * distance - 0.3f, 0.0f, 1.0f);
			// fragment(): mix(texColor, horizonColor, t) is texColor * (1 - t) + horizonColor * t
			const float t = horizonOpacity * (1.0f - unis.uHorizonOffset.z);
			const float texelWeight = 1.0f - t;
			const float horizonR = unis.uHorizonColor.x * t, horizonG = unis.uHorizonColor.y * t, horizonB = unis.uHorizonColor.z * t;
			const std::uint8_t alpha = QuantizeUnit(opacity);

			// swTexture(): the row of the texture is the same along the span
			const std::int32_t width = tex->GetWidth(), height = tex->GetHeight();
			const float widthF = static_cast<float>(width);
			const SamplerWrapping wrapS = tex->GetWrapS();
			// The sky repeats, so most columns wrap, through a division per pixel in wrapTexel(). For a width
			// that is a power of two the wrapped column is its low bits.
			const bool maskS = (wrapS == SamplerWrapping::Repeat && (width & (width - 1)) == 0);
			const std::int32_t widthMask = width - 1;
			const std::int32_t ty = detail::wrapTexel(detail::floorToInt(texturePosY * static_cast<float>(height)), height, tex->GetWrapT());
			const std::uint8_t* texRow = pixels + static_cast<std::size_t>(ty) * static_cast<std::size_t>(tex->GetStrideBytes());
			const float* unit = byteToUnit.Values;

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			if (maskS) {
				// With the detail reduced the column is stepped along the row in 16.16 instead of worked out in floats for
				// every pixel - it's a + b * i of the pixel i of the span, wrapped once - and a texel is converted in
				// integers, channel = (byte * multiplier + add) >> 16 for the same mix as QuantizeUnit() below. A column
				// can change a pixel off and a channel come out a step off.
				const float columnScale = depthScale * correction * widthF * in.invTexWidth;
				float offset = (shiftX - (0.5f + unis.uHorizonOffset.x) * depthScale * correction) * widthF;
				offset -= floorFast(offset / widthF) * widthF;
				row.Y = in.y;
				row.DtxFix = in.dtxFix;
				row.V = in.v;
				row.InvTexWidth = in.invTexWidth;
				row.Opacity = opacity;
				row.Texture = tex;
				row.TextureVersion = tex->GetContentVersion();
				row.Unis = unis;
				SkyRowParams& params = row.Params;
				params.TexRow = texRow;
				params.ColumnMask = (widthMask << 16) | 0xFFFF;
				params.WidthMask = widthMask;
				params.ColumnScaleFix = RoundToInt(columnScale * 65536.0f);
				params.ColumnOffsetFix = RoundToInt(offset * 65536.0f);
				params.Multiplier = RoundToInt(texelWeight * opacity * 65536.0f);
				params.AddR = RoundToInt((horizonR * opacity * 255.0f + 0.5f) * 65536.0f);
				params.AddG = RoundToInt((horizonG * opacity * 255.0f + 0.5f) * 65536.0f);
				params.AddB = RoundToInt((horizonB * opacity * 255.0f + 0.5f) * 65536.0f);
				// Without a clamp where no byte can leave the range, as in most rows
				const std::int32_t maxAdd = std::max(params.AddR, std::max(params.AddG, params.AddB));
				params.NeedsClamp = (params.Multiplier < 0 || std::min(params.AddR, std::min(params.AddG, params.AddB)) < 0 ||
					std::int64_t(255) * params.Multiplier + maxAdd >= (std::int64_t(256) << 16));
				params.Alpha = alpha;
				row.Valid = true;
				ShadeSkySpan(in, params);
				keepSpan(alpha == 255);
				return;
			}
			row.Valid = false;
#endif

			std::uint8_t* out = in.rgba;
			std::int32_t txFix = in.txBase;
			std::int32_t lastTx = INT32_MIN;
			std::uint32_t lastPixel = 0;
			for (std::int32_t i = 0; i < in.count; i++, txFix += in.dtxFix, out += 4) {
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
				// With the detail reduced a pixel in an odd screen column takes the color of the one to its left.
				// It goes by the column on the screen, not in the span, so the tiles agree where they meet.
				const std::int32_t source = i - ((in.x + i) & 1);
				if (source != i && i != 0) {
					std::memcpy(out, &lastPixel, sizeof(lastPixel));
					continue;
				}
				const float u = (in.txBase + source * in.dtxFix) / 65536.0f * in.invTexWidth;
#else
				const float u = txFix / 65536.0f * in.invTexWidth;
#endif
				const float texturePosX = shiftX + (u - 0.5f - unis.uHorizonOffset.x) * depthScale * correction;
				const std::int32_t column = detail::floorToInt(texturePosX * widthF);
				const std::int32_t tx = (maskS ? (column & widthMask) : detail::wrapTexel(column, width, wrapS));
				if (tx != lastTx) {
					lastTx = tx;
					const std::uint8_t* texel = texRow + static_cast<std::size_t>(tx) * 4;
					std::uint8_t pixel[4];
					pixel[0] = QuantizeUnit((unit[texel[0]] * texelWeight + horizonR) * opacity);
					pixel[1] = QuantizeUnit((unit[texel[1]] * texelWeight + horizonG) * opacity);
					pixel[2] = QuantizeUnit((unit[texel[2]] * texelWeight + horizonB) * opacity);
					pixel[3] = alpha;
					std::memcpy(&lastPixel, pixel, sizeof(lastPixel));
				}
				std::memcpy(out, &lastPixel, sizeof(lastPixel));
			}

#if defined(DEATH_DEBUG) && !defined(RHI_SOFTWARE_REDUCED_DETAIL)
			// The fragment this stands for has to agree on every byte
			{
				FragmentShaderInput fsInput;
				fsInput.v = in.v;
				fsInput.y = in.y;
				fsInput.texWidth = in.texWidth;
				fsInput.texHeight = in.texHeight;
				fsInput.textures = in.textures;
				fsInput.color = in.color;
				fsInput.userData = in.userData;
				std::int32_t checkFix = in.txBase;
				for (std::int32_t i = 0; i < in.count; i++, checkFix += in.dtxFix) {
					std::uint8_t expected[4] = {};
					fsInput.rgba = expected;
					fsInput.u = checkFix / 65536.0f * in.invTexWidth;
					fsInput.x = in.x + i;
					Fragment(fsInput);
					DEATH_DEBUG_ASSERT(std::memcmp(expected, &in.rgba[i * 4], 4) == 0, "A row form of a shader differs from its fragment", );
				}
			}
#endif
		}

		/*
			The JJ2+ wave over a textured background moves a row by the horizontal wave at its texture row, which is
			one cos() for the whole span, and a column by the vertical wave at its texture column, which depends on
			nothing else - a table of the 256 columns keeps it for as long as the wave is the same. The fragment took
			a sin() and a cos() for every pixel of the view. The texel is read directly, the fragment samples its
			center with the nearest filtering of swTexture(), so the output is byte-identical.
		*/
		template<class Uniforms, FragmentShaderFn Fragment>
		void TexturedBackgroundWaveSpan(const SpanShaderInput& in)
		{
			using namespace sw;
			constexpr std::int32_t TextureSize = 256;
			constexpr float Tau = 6.28318530718f;
			const SwTexture* tex = in.textures[0];
			const std::uint8_t* pixels = (tex != nullptr ? tex->GetPixels(0) : nullptr);
			const SwizzleChannel* swizzle = (tex != nullptr ? tex->GetSwizzle() : nullptr);
			const bool direct = (pixels != nullptr && tex->GetWidth() == TextureSize && tex->GetHeight() == TextureSize && tex->GetBytesPerPixel() == 4 &&
				swizzle[0] == SwizzleChannel::Red && swizzle[1] == SwizzleChannel::Green &&
				swizzle[2] == SwizzleChannel::Blue && swizzle[3] == SwizzleChannel::Alpha);
			if DEATH_UNLIKELY(!direct) {
				FragmentShaderInput fsInput;
				fsInput.v = in.v;
				fsInput.y = in.y;
				fsInput.texWidth = in.texWidth;
				fsInput.texHeight = in.texHeight;
				fsInput.textures = in.textures;
				fsInput.color = in.color;
				fsInput.userData = in.userData;
				std::int32_t txFix = in.txBase;
				for (std::int32_t i = 0; i < in.count; i++, txFix += in.dtxFix) {
					fsInput.rgba = &in.rgba[i * 4];
					fsInput.u = txFix / 65536.0f * in.invTexWidth;
					fsInput.x = in.x + i;
					Fragment(fsInput);
				}
				return;
			}

			const Uniforms* unis = static_cast<const Uniforms*>(in.userData);
			const float opacity = in.color[3];
			const std::uint8_t alpha = QuantizeUnit(opacity);
			const float* unit = byteToUnit.Values;

			// The row's texture row and the horizontal wave at it, mod() of a whole number is its low bits
			const std::int32_t posY = detail::floorToInt(unis->uShift.y + in.v * unis->uViewSize.y) & (TextureSize - 1);
			const std::int32_t movedX = detail::floorToInt(unis->uWave.x * sw::cos(Tau * (float(posY) * unis->uWave.z + unis->uWavePhase.x)));

			// The vertical wave at each texture column
#	if defined(WITH_THREADS)
			// The tiles are drawn by several threads at once, so without the table, only a run on one column is worked out once
			std::int32_t lastColumn = -1, lastMovedY = 0;
			const auto movedYAt = [&](std::int32_t column) {
				if (column != lastColumn) {
					lastColumn = column;
					lastMovedY = detail::floorToInt(unis->uWave.y * sw::sin(Tau * (float(column) * unis->uWave.w + unis->uWavePhase.y)));
				}
				return lastMovedY;
			};
#	else
			struct WaveColumns
			{
				float Amplitude, Frequency, Phase;
				bool Valid;
				std::int16_t MovedY[TextureSize];
			};
			static WaveColumns columns = {};
			if (!columns.Valid || !SameBits(columns.Amplitude, unis->uWave.y) || !SameBits(columns.Frequency, unis->uWave.w) ||
				!SameBits(columns.Phase, unis->uWavePhase.y)) {
				columns.Amplitude = unis->uWave.y;
				columns.Frequency = unis->uWave.w;
				columns.Phase = unis->uWavePhase.y;
				columns.Valid = true;
				for (std::int32_t column = 0; column < TextureSize; column++) {
					columns.MovedY[column] = std::int16_t(detail::floorToInt(unis->uWave.y * sw::sin(Tau * (float(column) * unis->uWave.w + unis->uWavePhase.y))));
				}
			}
			const auto movedYAt = [&](std::int32_t column) {
				return std::int32_t(columns.MovedY[column]);
			};
#	endif

			std::uint32_t* out = reinterpret_cast<std::uint32_t*>(in.rgba);
			const std::uint8_t* lastTexel = nullptr;
			std::uint32_t lastPixel = 0;
			for (std::int32_t i = 0; i < in.count; i++) {
#	if defined(RHI_SOFTWARE_REDUCED_DETAIL)
				// With the detail reduced a pixel in an odd screen column takes the color of the one to its left, by the
				// column on the screen, so the tiles agree where they meet
				if (((in.x + i) & 1) != 0 && i != 0) {
					out[i] = lastPixel;
					continue;
				}
				const std::int32_t source = i - ((in.x + i) & 1);
				const float u = (in.txBase + source * in.dtxFix) / 65536.0f * in.invTexWidth;
#	else
				const float u = (in.txBase + i * in.dtxFix) / 65536.0f * in.invTexWidth;
#	endif
				const std::int32_t posX = detail::floorToInt(unis->uShift.x + u * unis->uViewSize.x) & (TextureSize - 1);
				const std::int32_t texelX = (posX + movedX) & (TextureSize - 1);
				const std::int32_t texelY = (posY + movedYAt(posX)) & (TextureSize - 1);
				// V runs up the layer
				const std::uint8_t* texel = pixels + std::size_t(TextureSize - 1 - texelY) * std::size_t(tex->GetStrideBytes()) + std::size_t(texelX) * 4;
				if (texel != lastTexel) {
					lastTexel = texel;
					lastPixel = PackPixelWord(QuantizeUnit(unit[texel[0]] * opacity), QuantizeUnit(unit[texel[1]] * opacity),
						QuantizeUnit(unit[texel[2]] * opacity), alpha);
				}
				out[i] = lastPixel;
			}
			if (in.opaque != nullptr) {
				*in.opaque = (alpha == 255);
			}

#	if defined(DEATH_DEBUG) && !defined(RHI_SOFTWARE_REDUCED_DETAIL)
			// The fragment this stands for has to agree on every byte
			FragmentShaderInput fsInput;
			fsInput.v = in.v;
			fsInput.y = in.y;
			fsInput.texWidth = in.texWidth;
			fsInput.texHeight = in.texHeight;
			fsInput.textures = in.textures;
			fsInput.color = in.color;
			fsInput.userData = in.userData;
			std::int32_t checkFix = in.txBase;
			for (std::int32_t i = 0; i < in.count; i++, checkFix += in.dtxFix) {
				std::uint8_t expected[4] = {};
				fsInput.rgba = expected;
				fsInput.u = checkFix / 65536.0f * in.invTexWidth;
				fsInput.x = in.x + i;
				Fragment(fsInput);
				DEATH_DEBUG_ASSERT(std::memcmp(expected, &in.rgba[i * 4], 4) == 0, "A row form of a shader differs from its fragment", );
			}
#	endif
		}

		/*
			The sky in the perspective of JJ2+ depends on the row as the other one does (see TexturedBackgroundSpan()):
			depth, fade and texture row are the same along it, only the texel column changes. The same expressions in the
			same order, so the output is byte-identical.
		*/
		template<class Uniforms, FragmentShaderFn Fragment>
		void TexturedBackgroundPlusSpan(const SpanShaderInput& in)
		{
			using namespace sw;
			const SwTexture* tex = in.textures[0];
			const std::uint8_t* pixels = (tex != nullptr ? tex->GetPixels(0) : nullptr);
			const SwizzleChannel* swizzle = (tex != nullptr ? tex->GetSwizzle() : nullptr);
			const bool direct = (pixels != nullptr && tex->GetWidth() > 0 && tex->GetHeight() > 0 && tex->GetBytesPerPixel() == 4 &&
				swizzle[0] == SwizzleChannel::Red && swizzle[1] == SwizzleChannel::Green &&
				swizzle[2] == SwizzleChannel::Blue && swizzle[3] == SwizzleChannel::Alpha);
			if DEATH_UNLIKELY(!direct) {
				FragmentShaderInput fsInput;
				fsInput.v = in.v;
				fsInput.y = in.y;
				fsInput.texWidth = in.texWidth;
				fsInput.texHeight = in.texHeight;
				fsInput.textures = in.textures;
				fsInput.color = in.color;
				fsInput.userData = in.userData;
				std::int32_t txFix = in.txBase;
				for (std::int32_t i = 0; i < in.count; i++, txFix += in.dtxFix) {
					fsInput.rgba = &in.rgba[i * 4];
					fsInput.u = txFix / 65536.0f * in.invTexWidth;
					fsInput.x = in.x + i;
					Fragment(fsInput);
				}
				return;
			}

			const Uniforms* unis = static_cast<const Uniforms*>(in.userData);
			const float opacity = in.color[3];
			const std::uint8_t alpha = QuantizeUnit(opacity);
			const float* unit = byteToUnit.Values;

			// plusWarp() of TexturedBackground.shader as generated, the terms of the row
			const float pixelY = in.v * unis->uViewSize.y - 0.5f;
			const float row = pixelY - sw::floor((0.5f + unis->uHorizonOffset.y) * unis->uViewSize.y);
			const float below = sw::step(0.0f, row);
			const float distance = sw::abs(row) + 8.0f;
			const float texelY = unis->uShift.y + 128.0f + (1.0f - 2.0f * below) * 15360.0f / distance;
			const float rows = row / 141.0f;
			const float horizonOpacity = sw::clamp(1.0f - rows * rows, 0.0f, 1.0f);
			const float centerX = (0.5f + unis->uHorizonOffset.x) * unis->uViewSize.x;
			// fragment(): mix(texColor, horizonColor, t) is texColor * (1 - t) + horizonColor * t
			const float t = horizonOpacity * (1.0f - unis->uHorizonOffset.z);
			const float texelWeight = 1.0f - t;
			const float horizonR = unis->uHorizonColor.x * t, horizonG = unis->uHorizonColor.y * t, horizonB = unis->uHorizonColor.z * t;

			// swTexture(): the row of the texture is the same along the span
			const std::int32_t width = tex->GetWidth(), height = tex->GetHeight();
			const float widthF = static_cast<float>(width);
			const SamplerWrapping wrapS = tex->GetWrapS();
			const bool maskS = (wrapS == SamplerWrapping::Repeat && (width & (width - 1)) == 0);
			const std::int32_t widthMask = width - 1;
			const std::int32_t ty = detail::wrapTexel(detail::floorToInt((1.0f - texelY / 256.0f) * static_cast<float>(height)), height, tex->GetWrapT());
			const std::uint8_t* texRow = pixels + static_cast<std::size_t>(ty) * static_cast<std::size_t>(tex->GetStrideBytes());

#	if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			if (maskS) {
				// With the detail reduced the column is stepped along the row in 16.16 and a texel is converted in integers, as
				// in the other sky (see TexturedBackgroundSpan()): texelX is a + b * u of the texture coordinate u of the pixel
				const float columnScale = unis->uViewSize.x * 60.0f / distance * widthF / 256.0f * in.invTexWidth;
				float offset = (unis->uShift.x - (0.5f + centerX) * 60.0f / distance) * widthF / 256.0f;
				offset -= floorFast(offset / widthF) * widthF;
				SkyRowParams params;
				params.TexRow = texRow;
				params.ColumnMask = (widthMask << 16) | 0xFFFF;
				params.WidthMask = widthMask;
				params.ColumnScaleFix = RoundToInt(columnScale * 65536.0f);
				params.ColumnOffsetFix = RoundToInt(offset * 65536.0f);
				params.Multiplier = RoundToInt(texelWeight * opacity * 65536.0f);
				params.AddR = RoundToInt((horizonR * opacity * 255.0f + 0.5f) * 65536.0f);
				params.AddG = RoundToInt((horizonG * opacity * 255.0f + 0.5f) * 65536.0f);
				params.AddB = RoundToInt((horizonB * opacity * 255.0f + 0.5f) * 65536.0f);
				const std::int32_t maxAdd = std::max(params.AddR, std::max(params.AddG, params.AddB));
				params.NeedsClamp = (params.Multiplier < 0 || std::min(params.AddR, std::min(params.AddG, params.AddB)) < 0 ||
					std::int64_t(255) * params.Multiplier + maxAdd >= (std::int64_t(256) << 16));
				params.Alpha = alpha;
				ShadeSkySpan(in, params);
				return;
			}
#	endif

			std::uint32_t* out = reinterpret_cast<std::uint32_t*>(in.rgba);
			std::int32_t lastTx = INT32_MIN;
			std::uint32_t lastPixel = 0;
			for (std::int32_t i = 0; i < in.count; i++) {
#	if defined(RHI_SOFTWARE_REDUCED_DETAIL)
				// With the detail reduced a pixel in an odd screen column takes the color of the one to its left, by the
				// column on the screen, so the tiles agree where they meet
				if (((in.x + i) & 1) != 0 && i != 0) {
					out[i] = lastPixel;
					continue;
				}
				const std::int32_t source = i - ((in.x + i) & 1);
				const float u = (in.txBase + source * in.dtxFix) / 65536.0f * in.invTexWidth;
#	else
				const float u = (in.txBase + i * in.dtxFix) / 65536.0f * in.invTexWidth;
#	endif
				const float pixelX = u * unis->uViewSize.x - 0.5f;
				const float texelX = unis->uShift.x + (pixelX - centerX) * 60.0f / distance;
				const std::int32_t column = detail::floorToInt(texelX / 256.0f * widthF);
				const std::int32_t tx = (maskS ? (column & widthMask) : detail::wrapTexel(column, width, wrapS));
				if (tx != lastTx) {
					lastTx = tx;
					const std::uint8_t* texel = texRow + static_cast<std::size_t>(tx) * 4;
					lastPixel = PackPixelWord(QuantizeUnit((unit[texel[0]] * texelWeight + horizonR) * opacity),
						QuantizeUnit((unit[texel[1]] * texelWeight + horizonG) * opacity),
						QuantizeUnit((unit[texel[2]] * texelWeight + horizonB) * opacity), alpha);
				}
				out[i] = lastPixel;
			}
			if (in.opaque != nullptr) {
				*in.opaque = (alpha == 255);
			}

#	if defined(DEATH_DEBUG) && !defined(RHI_SOFTWARE_REDUCED_DETAIL)
			// The fragment this stands for has to agree on every byte
			FragmentShaderInput fsInput;
			fsInput.v = in.v;
			fsInput.y = in.y;
			fsInput.texWidth = in.texWidth;
			fsInput.texHeight = in.texHeight;
			fsInput.textures = in.textures;
			fsInput.color = in.color;
			fsInput.userData = in.userData;
			std::int32_t checkFix = in.txBase;
			for (std::int32_t i = 0; i < in.count; i++, checkFix += in.dtxFix) {
				std::uint8_t expected[4] = {};
				fsInput.rgba = expected;
				fsInput.u = checkFix / 65536.0f * in.invTexWidth;
				fsInput.x = in.x + i;
				Fragment(fsInput);
				DEATH_DEBUG_ASSERT(std::memcmp(expected, &in.rgba[i * 4], 4) == 0, "A row form of a shader differs from its fragment", );
			}
#	endif
		}

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
		// The texture position and the fade of a tunnel (the generated legacyTunnel() or plusTunnel()), with the fade
		// already multiplied by its strength
		template<class Uniforms, sw::vec3 (*Tunnel)(const FragmentShaderInput&, sw::vec2)>
		sw::vec3 TunnelWarp(const FragmentShaderInput& in, sw::vec2 uv)
		{
			const sw::vec3 warp = Tunnel(in, uv);
			return sw::vec3(warp.x, warp.y, warp.z * static_cast<const Uniforms*>(in.userData)->uTunnel.z);
		}

		// The texture position and the fade of a cylinder, as the generated fragment works them out
		template<class Uniforms>
		sw::vec3 CylinderWarp(const FragmentShaderInput& in, sw::vec2 uv)
		{
			using namespace sw;
			const Uniforms* unis = static_cast<const Uniforms*>(in.userData);
			const vec2 pixel = uv * unis->uViewSize - vec2(0.5f);
			const float row = pixel.y - floor(unis->uCylinder.y * unis->uViewSize.y);
			const float rowCos = cos(3.14159265359f * row / unis->uViewSize.y);
			const float halfSize = step(0.5f, unis->uCylinder.w);
			const vec2 texel = vec2(unis->uShift.x * 0.25f + (pixel.x - unis->uCylinder.x * unis->uViewSize.x) *
				mix(128.0f * (2.0f + rowCos), 256.0f * (1.0f + 2.0f * rowCos), halfSize) / unis->uViewSize.x,
				unis->uShift.y + 128.0f + 128.0f * halfSize + (pixel.y - 0.5f * unis->uViewSize.y) * (256.0f + 256.0f * halfSize) / unis->uViewSize.y);
			const float angle = 3.14159265359f * row / unis->uViewSize.y;
			const float fade = clamp(1.0f - angle * angle, 0.0f, 1.0f) * 0.65f;
			return vec3(texel.x / 256.0f, 1.0f - texel.y / 256.0f, fade * unis->uCylinder.z);
		}

		/*
			A tunnel or a cylinder with the detail reduced: the texture position and the fade come from the fragment's own
			expressions only at every eighth column of the screen and are stepped in 16.16 between them, the color is
			worked out in integers as the sky's (see ShadeSkySpan()). The fragment took atan(), a square root and a
			division for every pixel of the view, a level with a tunnel was the slowest there was. Near the center of a
			tunnel, where the texture runs into the distance, the steps miss the detail the fragment would show. The
			texture repeats, so the angle that jumps by a whole turn on the left of the center is taken the short way.
		*/
		template<class Uniforms, FragmentShaderFn Fragment, sw::vec3 (*Warp)(const FragmentShaderInput&, sw::vec2)>
		void WarpedBackgroundSpan(const SpanShaderInput& in)
		{
			using namespace sw;
			constexpr std::int32_t StepShift = 3;
			constexpr std::int32_t Step = (1 << StepShift);

			const SwTexture* tex = in.textures[0];
			const std::uint8_t* pixels = (tex != nullptr ? tex->GetPixels(0) : nullptr);
			const SwizzleChannel* swizzle = (tex != nullptr ? tex->GetSwizzle() : nullptr);
			const std::int32_t width = (tex != nullptr ? tex->GetWidth() : 0), height = (tex != nullptr ? tex->GetHeight() : 0);
			const bool direct = (pixels != nullptr && width > 0 && height > 0 && width <= 4096 && height <= 4096 &&
				(width & (width - 1)) == 0 && (height & (height - 1)) == 0 && tex->GetBytesPerPixel() == 4 &&
				tex->GetWrapS() == SamplerWrapping::Repeat && tex->GetWrapT() == SamplerWrapping::Repeat &&
				swizzle[0] == SwizzleChannel::Red && swizzle[1] == SwizzleChannel::Green &&
				swizzle[2] == SwizzleChannel::Blue && swizzle[3] == SwizzleChannel::Alpha);
			FragmentShaderInput fsInput;
			fsInput.v = in.v;
			fsInput.y = in.y;
			fsInput.texWidth = in.texWidth;
			fsInput.texHeight = in.texHeight;
			fsInput.textures = in.textures;
			fsInput.color = in.color;
			fsInput.userData = in.userData;
			if DEATH_UNLIKELY(!direct) {
				std::int32_t txFix = in.txBase;
				for (std::int32_t i = 0; i < in.count; i++, txFix += in.dtxFix) {
					fsInput.rgba = &in.rgba[i * 4];
					fsInput.u = txFix / 65536.0f * in.invTexWidth;
					fsInput.x = in.x + i;
					Fragment(fsInput);
				}
				return;
			}

			const Uniforms* unis = static_cast<const Uniforms*>(in.userData);
			const float opacity = clamp(in.color[3], 0.0f, 1.0f);
			const std::uint32_t alphaBits = PackPixelWord(0, 0, 0, QuantizeUnit(opacity));
			const float horizon[3] = { clamp(unis->uHorizonColor.x, 0.0f, 1.0f), clamp(unis->uHorizonColor.y, 0.0f, 1.0f),
				clamp(unis->uHorizonColor.z, 0.0f, 1.0f) };
			const std::int32_t widthFix = (width << 16), heightFix = (height << 16);
			const std::int32_t stride = tex->GetStrideBytes();

			struct Sample
			{
				std::int32_t X, Y, Multiplier, Add[3];
			};
			// The terms at a column of the screen, the texel in 16.16 within the texture and the color as (byte * multiplier + add) >> 16
			const auto sampleAt = [&](std::int32_t screenX) {
				fsInput.u = (in.txBase + (screenX - in.x) * in.dtxFix) / 65536.0f * in.invTexWidth;
				const vec3 warp = Warp(fsInput, vec2(fsInput.u, in.v));
				float fx = warp.x * float(width), fy = warp.y * float(height);
				fx -= floorFast(fx / float(width)) * float(width);
				fy -= floorFast(fy / float(height)) * float(height);
				const float t = clamp(warp.z, 0.0f, 1.0f);
				Sample sample;
				sample.X = std::min(RoundToInt(fx * 65536.0f), widthFix - 1);
				sample.Y = std::min(RoundToInt(fy * 65536.0f), heightFix - 1);
				sample.Multiplier = RoundToInt((1.0f - t) * opacity * 65536.0f);
				for (std::int32_t c = 0; c < 3; c++) {
					sample.Add[c] = RoundToInt((horizon[c] * t * opacity * 255.0f + 0.5f) * 65536.0f);
				}
				return sample;
			};
			// The difference of two texel positions the short way around the texture
			const auto wrapDelta = [](std::int32_t delta, std::int32_t size) {
				if (delta > size / 2) {
					delta -= size;
				} else if (delta < -size / 2) {
					delta += size;
				}
				return delta;
			};

			std::uint32_t* out = reinterpret_cast<std::uint32_t*>(in.rgba);
			const std::int32_t end = in.x + in.count;
			std::int32_t from = (in.x >> StepShift) << StepShift;
			Sample a = sampleAt(from);
			for (; from < end; from += Step) {
				const Sample b = sampleAt(from + Step);
				// A pixel in an odd column of the screen takes the color of the one to its left, so the texel steps by two
				const std::int32_t stepX = (wrapDelta(b.X - a.X, widthFix) >> StepShift) * 2, stepY = (wrapDelta(b.Y - a.Y, heightFix) >> StepShift) * 2;
				// The fade changes slowly, the middle of the step holds for all of it
				const std::int32_t m = (a.Multiplier + b.Multiplier) >> 1;
				const std::int32_t r = (a.Add[0] + b.Add[0]) >> 1, g = (a.Add[1] + b.Add[1]) >> 1, bl = (a.Add[2] + b.Add[2]) >> 1;
				const std::int32_t first = std::max(from, in.x), last = std::min(from + Step, end);
				const std::int32_t k = (first - from) >> 1;
				std::int32_t x = a.X + stepX * k, y = a.Y + stepY * k;
				std::uint32_t pixel = 0;
				std::int32_t i = first;
				if ((i & 1) != 0) {
					// The left one is in the span before, it's worked out again (k counts it)
					const std::uint8_t* texel = pixels + std::size_t((y >> 16) & (height - 1)) * std::size_t(stride) + std::size_t((x >> 16) & (width - 1)) * 4;
					out[i - in.x] = PackPixelWord(std::uint32_t((texel[0] * m + r) >> 16), std::uint32_t((texel[1] * m + g) >> 16),
						std::uint32_t((texel[2] * m + bl) >> 16), 0) | alphaBits;
					x += stepX; y += stepY;
					i++;
				}
				for (; i < last; i += 2) {
					// The texel swTexture() reads, the texture repeats both ways
					const std::uint8_t* texel = pixels + std::size_t((y >> 16) & (height - 1)) * std::size_t(stride) + std::size_t((x >> 16) & (width - 1)) * 4;
					pixel = PackPixelWord(std::uint32_t((texel[0] * m + r) >> 16), std::uint32_t((texel[1] * m + g) >> 16),
						std::uint32_t((texel[2] * m + bl) >> 16), 0) | alphaBits;
					out[i - in.x] = pixel;
					if (i + 1 < last) {
						out[i + 1 - in.x] = pixel;
					}
					x += stepX; y += stepY;
				}
				a = b;
			}
			if (in.opaque != nullptr) {
				*in.opaque = (alphaBits == PackPixelWord(0, 0, 0, 255));
			}
		}
#endif

		/*
			The circle the levels open and close with covers the whole view, and its fragment hashes every pixel
			through sin() for the noise of the edge. Only the ring between the inner and the outer radius takes
			the noise: inside it the ease is exactly 0, so the pixel is transparent whatever the noise, and outside
			it exactly 1, which the noise (at least 1) only pushes past the clamp to an opaque black. Those two
			cases are written straight away, the ring goes through the fragment, so the output is byte-identical.
		*/
		void TransitionSpan(const SpanShaderInput& in)
		{
			using namespace sw;
			const Transition_Uniforms* unis = static_cast<const Transition_Uniforms*>(in.userData);
			const float progressInner = unis->vProgressTime - 0.22f;

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			/*
				With the detail reduced the ring takes its distance from the center exactly at every fourth pixel and
				stepped in between, its ease from a table, and its noise from a hash of the pixel instead of sin() of
				its coordinates - the same speckle, another pattern. The fragment's floats took a tenth of a second a
				frame on a slow machine while the circle opened.
			*/
			struct EaseTable
			{
				std::uint8_t Values[256];
				EaseTable() {
					for (std::int32_t i = 0; i < 256; i++) {
						float time = (i / 255.0f) * 2.0f;
						const float ease = (time < 1.0f ? 0.5f * time * time : -0.5f * ((time - 1.0f) * (time - 3.0f) - 1.0f));
						Values[i] = std::uint8_t(std::clamp(ease, 0.0f, 1.0f) * 255.0f + 0.5f);
					}
				}
			};
			static const EaseTable easeTable;

			const float ringWidth = unis->vProgressTime - progressInner;
			const float toRing = 255.0f / ringWidth;
			const float uStep = in.dtxFix / 65536.0f * in.invTexWidth * unis->vCorrection.x;
			const float uStart = (in.txBase / 65536.0f * in.invTexWidth - 0.5f) * unis->vCorrection.x;
			const float vOffset = (in.v - 0.5f) * unis->vCorrection.y;
			const float v2 = vOffset * vOffset;
			// The distance along a row is convex, its largest at an end and its smallest where u is 0 or at an end
			const float uEnd = uStart + uStep * float(in.count - 1);
			const float maxDistance = std::sqrt(std::max(uStart * uStart, uEnd * uEnd) + v2);
			const float uNearest = ((uStart <= 0.0f) == (uEnd <= 0.0f) ? std::min(std::abs(uStart), std::abs(uEnd)) : 0.0f);
			const float minDistance = std::sqrt(uNearest * uNearest + v2);
			std::uint32_t* ringOut = reinterpret_cast<std::uint32_t*>(in.rgba);
			if (maxDistance <= progressInner) {
				SwFill32(ringOut, 0, std::size_t(in.count));
				return;
			}
			if (minDistance >= unis->vProgressTime) {
				SwFill32(ringOut, PackPixelWord(0, 0, 0, 255), std::size_t(in.count));
				if (in.opaque != nullptr) {
					*in.opaque = true;
				}
				return;
			}
			const auto ringAt = [&](std::int32_t i) {
				const float u = uStart + uStep * float(i);
				const float t = (std::sqrt(u * u + v2) - progressInner) * toRing;
				return RoundToInt(std::clamp(t, 0.0f, 255.0f) * 256.0f);
			};
			std::int32_t ring = ringAt(0);
			for (std::int32_t i = 0; i < in.count; i += 4) {
				const std::int32_t n = std::min<std::int32_t>(4, in.count - i);
				const std::int32_t ringNext = ringAt(i + 4);
				const std::int32_t ringStep = (ringNext - ring) / 4;
				for (std::int32_t k = 0; k < n; k++, ring += ringStep) {
					std::uint32_t hash = std::uint32_t(in.x + i + k) * 0x9E3779B1u ^ std::uint32_t(in.y) * 0x85EBCA77u;
					hash ^= hash >> 15;
					hash *= 0x2C1B3C6Du;
					hash ^= hash >> 12;
					// 1 + rand * 0.1
					const std::uint32_t alpha = (std::uint32_t(easeTable.Values[std::clamp<std::int32_t>(ring >> 8, 0, 255)]) * (256u + ((hash & 0xFFu) * 26u >> 8))) >> 8;
					ringOut[i + k] = PackPixelWord(0, 0, 0, std::min<std::uint32_t>(alpha, 255));
				}
				ring = ringNext;
			}
			return;
#endif

			FragmentShaderInput fsInput;
			fsInput.v = in.v;
			fsInput.y = in.y;
			fsInput.texWidth = in.texWidth;
			fsInput.texHeight = in.texHeight;
			fsInput.textures = in.textures;
			fsInput.color = in.color;
			fsInput.userData = in.userData;

			std::uint8_t* out = in.rgba;
			std::int32_t txFix = in.txBase;
			for (std::int32_t i = 0; i < in.count; i++, txFix += in.dtxFix, out += 4) {
				const float u = txFix / 65536.0f * in.invTexWidth;
				const vec2 uv = (vec2(u, in.v) - vec2(0.5f)) * unis->vCorrection;
				const float distance = length(uv);
				if (distance <= progressInner) {
					out[0] = 0; out[1] = 0; out[2] = 0; out[3] = 0;
				} else if (distance >= unis->vProgressTime) {
					out[0] = 0; out[1] = 0; out[2] = 0; out[3] = 255;
				} else {
					fsInput.rgba = out;
					fsInput.u = u;
					fsInput.x = in.x + i;
					Transition_Fragment(fsInput);
				}
			}

#if defined(DEATH_DEBUG)
			// The fragment this stands for has to agree on every byte
			std::int32_t checkFix = in.txBase;
			for (std::int32_t i = 0; i < in.count; i++, checkFix += in.dtxFix) {
				std::uint8_t expected[4] = {};
				fsInput.rgba = expected;
				fsInput.u = checkFix / 65536.0f * in.invTexWidth;
				fsInput.x = in.x + i;
				Transition_Fragment(fsInput);
				DEATH_DEBUG_ASSERT(std::memcmp(expected, &in.rgba[i * 4], 4) == 0, "A row form of a shader differs from its fragment", );
			}
#endif
		}

		// Returns the row form of a generated fragment shader, or `nullptr` if it has none
		SpanShaderFn FindSpanShader(FragmentShaderFn fragment)
		{
			if (fragment == &Transition_Fragment) {
				return &TransitionSpan;
			}
			if (fragment == &TexturedBackground_Fragment) {
				return &TexturedBackgroundSpan<TexturedBackground_Uniforms, &TexturedBackground_Fragment>;
			}
			if (fragment == &TexturedBackground_DITHER_Fragment) {
				return &TexturedBackgroundSpan<TexturedBackground_DITHER_Uniforms, &TexturedBackground_DITHER_Fragment>;
			}
			if (fragment == &TexturedBackground_PLUS_Fragment) {
				return &TexturedBackgroundPlusSpan<TexturedBackground_PLUS_Uniforms, &TexturedBackground_PLUS_Fragment>;
			}
			if (fragment == &TexturedBackground_PLUS_DITHER_Fragment) {
				return &TexturedBackgroundPlusSpan<TexturedBackground_PLUS_DITHER_Uniforms, &TexturedBackground_PLUS_DITHER_Fragment>;
			}
			if (fragment == &TexturedBackgroundWave_Fragment) {
				return &TexturedBackgroundWaveSpan<TexturedBackgroundWave_Uniforms, &TexturedBackgroundWave_Fragment>;
			}
			if (fragment == &TexturedBackgroundWave_DITHER_Fragment) {
				return &TexturedBackgroundWaveSpan<TexturedBackgroundWave_DITHER_Uniforms, &TexturedBackgroundWave_DITHER_Fragment>;
			}
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			if (fragment == &TexturedBackgroundTunnel_Fragment) {
				return &WarpedBackgroundSpan<TexturedBackgroundTunnel_Uniforms, &TexturedBackgroundTunnel_Fragment,
					&TunnelWarp<TexturedBackgroundTunnel_Uniforms, &TexturedBackgroundTunnel_legacyTunnel>>;
			}
			if (fragment == &TexturedBackgroundTunnel_DITHER_Fragment) {
				return &WarpedBackgroundSpan<TexturedBackgroundTunnel_DITHER_Uniforms, &TexturedBackgroundTunnel_DITHER_Fragment,
					&TunnelWarp<TexturedBackgroundTunnel_DITHER_Uniforms, &TexturedBackgroundTunnel_DITHER_legacyTunnel>>;
			}
			if (fragment == &TexturedBackgroundTunnel_PLUS_Fragment) {
				return &WarpedBackgroundSpan<TexturedBackgroundTunnel_PLUS_Uniforms, &TexturedBackgroundTunnel_PLUS_Fragment,
					&TunnelWarp<TexturedBackgroundTunnel_PLUS_Uniforms, &TexturedBackgroundTunnel_PLUS_plusTunnel>>;
			}
			if (fragment == &TexturedBackgroundTunnel_PLUS_DITHER_Fragment) {
				return &WarpedBackgroundSpan<TexturedBackgroundTunnel_PLUS_DITHER_Uniforms, &TexturedBackgroundTunnel_PLUS_DITHER_Fragment,
					&TunnelWarp<TexturedBackgroundTunnel_PLUS_DITHER_Uniforms, &TexturedBackgroundTunnel_PLUS_DITHER_plusTunnel>>;
			}
			if (fragment == &TexturedBackgroundCylinder_Fragment) {
				return &WarpedBackgroundSpan<TexturedBackgroundCylinder_Uniforms, &TexturedBackgroundCylinder_Fragment,
					&CylinderWarp<TexturedBackgroundCylinder_Uniforms>>;
			}
			if (fragment == &TexturedBackgroundCylinder_DITHER_Fragment) {
				return &WarpedBackgroundSpan<TexturedBackgroundCylinder_DITHER_Uniforms, &TexturedBackgroundCylinder_DITHER_Fragment,
					&CylinderWarp<TexturedBackgroundCylinder_DITHER_Uniforms>>;
			}
#endif
			return nullptr;
		}

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
		/*
			The Colorized shader the text is drawn with, over the texels the rasterizer gathered, in integers with the
			detail reduced: gray * dye is (r + g + b) / 255 * 0.5 * (1 + (color - 0.5) * 4) for each color channel, so its
			byte is the sum of the three channels times half the dye, and the alpha the texel's times the dye, each
			rounded once in 16.16. A channel can come out a step off. The fragment's per-pixel floats and conversions
			took more of the frame of a menu than its text has pixels.
		*/
		template<FragmentShaderFn Fragment>
		void ColorizedGatheredSpan(const SpanShaderInput& in)
		{
			const SwTexture* tex = in.textures[0];
			const SwizzleChannel* swizzle = (tex != nullptr && tex->GetPixels(0) != nullptr && tex->GetWidth() > 0 && tex->GetHeight() > 0
				? tex->GetSwizzle() : nullptr);
			if DEATH_UNLIKELY(swizzle == nullptr || swizzle[0] != SwizzleChannel::Red || swizzle[1] != SwizzleChannel::Green ||
				swizzle[2] != SwizzleChannel::Blue || swizzle[3] != SwizzleChannel::Alpha) {
				// swTexturePrimary() doesn't read the gathered texel as it is, the fragment does it for each pixel
				FragmentShaderInput fsInput;
				fsInput.v = in.v;
				fsInput.y = in.y;
				fsInput.texWidth = in.texWidth;
				fsInput.texHeight = in.texHeight;
				fsInput.textures = in.textures;
				fsInput.color = in.color;
				fsInput.userData = in.userData;
				std::int32_t txFix = in.txBase;
				for (std::int32_t i = 0; i < in.count; i++, txFix += in.dtxFix) {
					fsInput.rgba = &in.rgba[i * 4];
					fsInput.u = txFix / 65536.0f * in.invTexWidth;
					fsInput.x = in.x + i;
					Fragment(fsInput);
				}
				return;
			}

			const auto factor = [](float dye, float scale) {
				return std::int32_t(dye * scale * 65536.0f);
			};
			const std::int32_t kR = factor(1.0f + (in.color[0] - 0.5f) * 4.0f, 0.5f);
			const std::int32_t kG = factor(1.0f + (in.color[1] - 0.5f) * 4.0f, 0.5f);
			const std::int32_t kB = factor(1.0f + (in.color[2] - 0.5f) * 4.0f, 0.5f);
			const std::int32_t kA = factor(1.0f + (in.color[3] - 0.5f) * 4.0f, 1.0f);
			const auto channel = [](std::int32_t value, std::int32_t k) {
				const std::int32_t v = (value * k + 32768) >> 16;
				return std::uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v));
			};
			std::uint8_t* px = in.rgba;
			for (std::int32_t i = in.count; i > 0; i--, px += 4) {
				const std::int32_t sum = px[0] + px[1] + px[2];
				px[0] = channel(sum, kR);
				px[1] = channel(sum, kG);
				px[2] = channel(sum, kB);
				px[3] = channel(px[3], kA);
			}
		}
#endif

		// Whether the row form of a fragment shader gives an odd screen row the colors of the row above (see
		// DrawContext::spanShaderRowPairs)
		bool SpanShaderTakesRowPairs(FragmentShaderFn fragment)
		{
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			return (fragment == &TexturedBackground_Fragment || fragment == &TexturedBackground_DITHER_Fragment ||
				fragment == &TexturedBackground_PLUS_Fragment || fragment == &TexturedBackground_PLUS_DITHER_Fragment ||
				fragment == &TexturedBackgroundWave_Fragment || fragment == &TexturedBackgroundWave_DITHER_Fragment ||
				fragment == &TexturedBackgroundTunnel_Fragment || fragment == &TexturedBackgroundTunnel_DITHER_Fragment ||
				fragment == &TexturedBackgroundTunnel_PLUS_Fragment || fragment == &TexturedBackgroundTunnel_PLUS_DITHER_Fragment ||
				fragment == &TexturedBackgroundCylinder_Fragment || fragment == &TexturedBackgroundCylinder_DITHER_Fragment);
#else
			static_cast<void>(fragment);
			return false;
#endif
		}

		// Returns the row form of a generated fragment shader that takes the gathered texels (see
		// DrawContext::gatheredSpanShader), or `nullptr` if it has none
		SpanShaderFn FindGatheredSpanShader(FragmentShaderFn fragment)
		{
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			if (fragment == &Colorized_Fragment) {
				return &ColorizedGatheredSpan<&Colorized_Fragment>;
			}
			if (fragment == &BatchedColorized_Fragment) {
				return &ColorizedGatheredSpan<&BatchedColorized_Fragment>;
			}
#else
			static_cast<void>(fragment);
#endif
			return nullptr;
		}

		// The DefaultSprite / DefaultBatchedSprites instance layout is a hard contract of the shader family
		// (std140 offsets within the InstanceBlock / each batched Instance), so the effect reads members
		// at these fixed byte offsets instead of chasing per-member reflection (the batched reflection only
		// exposes the "instances" array as one symbolic struct member)
		constexpr std::uint32_t kModelMatrixOffset = 0;
		constexpr std::uint32_t kColorOffset = 64;
		constexpr std::uint32_t kTexRectOffset = 80;
		constexpr std::uint32_t kSpriteSizeOffset = 96;
		// The palette shaders park a flat palette index in the std140 tail padding after spriteSize
		constexpr std::uint32_t kPaletteOffsetOffset = 104;
		// The no-texture sprite family (Sprite_NoTexture / Batched_Sprites_NoTexture) drops texRect from the
		// instance block, so spriteSize sits directly after color (offset 80, not 96) and there is no palette tail
		constexpr std::uint32_t kSpriteSizeNoTexOffset = 80;

		const float IdentityMatrix[16] = {
			1, 0, 0, 0,
			0, 1, 0, 0,
			0, 0, 1, 0,
			0, 0, 0, 1
		};

		// Column-major 4x4 multiply: out = a * b (element (col c, row r) is stored at index c*4 + r)
		void Mat4Mul(const float* a, const float* b, float* out)
		{
			for (int c = 0; c < 4; c++) {
				for (int r = 0; r < 4; r++) {
					float sum = 0.0f;
					for (int k = 0; k < 4; k++) {
						sum += a[k * 4 + r] * b[c * 4 + k];
					}
					out[c * 4 + r] = sum;
				}
			}
		}

		// The part of Mat4Mul() a procedural quad is transformed with: the x and y rows of the x, y and translation
		// columns (FetchVertex() reads nothing else), the same sums in the same order. The rest of out is left alone,
		// FFState starts it as the identity.
		void Mat4MulQuadXY(const float* a, const float* b, float* out)
		{
			for (int c = 0; c < 4; c++) {
				if (c == 2) {
					continue;
				}
				for (int r = 0; r < 2; r++) {
					float sum = 0.0f;
					for (int k = 0; k < 4; k++) {
						sum += a[k * 4 + r] * b[c * 4 + k];
					}
					out[c * 4 + r] = sum;
				}
			}
		}

		/**
			@brief The projection*view product of the last draw, rebuilt only when either input changed

			The product changes a handful of times a frame (a camera move, a viewport switch) while a frame
			runs a few hundred dispatches, so comparing 128 bytes replaces the 64 multiplies of the full
			product almost every time. Compared by VALUE, not by pointer - the matrices are rewritten in
			place when the camera moves.
		*/
		inline const float* CachedProjView(const float* projMat, const float* viewMat)
		{
			static float cachedPv[16];
			static float cachedProj[16];
			static float cachedView[16];
			static bool cachedValid = false;
			if (!cachedValid || std::memcmp(projMat, cachedProj, sizeof(cachedProj)) != 0 ||
					std::memcmp(viewMat, cachedView, sizeof(cachedView)) != 0) {
				std::memcpy(cachedProj, projMat, sizeof(cachedProj));
				std::memcpy(cachedView, viewMat, sizeof(cachedView));
				Mat4Mul(projMat, viewMat, cachedPv);
				cachedValid = true;
			}
			return cachedPv;
		}

		// Column-major 4x4 times a column vector: out = m * v
		void Mat4Vec4(const float* m, const float* v, float* out)
		{
			for (int r = 0; r < 4; r++) {
				out[r] = m[0 * 4 + r] * v[0] + m[1 * 4 + r] * v[1] + m[2 * 4 + r] * v[2] + m[3 * 4 + r] * v[3];
			}
		}

		// Maps a pipeline-neutral blend factor onto the rasterizer-local mirror the engine specializes. The
		// two enums list the same factors, so this is a plain meaning-preserving translation; factors the CPU
		// blenders never see fall back to One.
		SwBlendFactor MapBlend(nCine::BlendingFactor factor)
		{
			switch (factor) {
				case nCine::BlendingFactor::Zero:				return SwBlendFactor::Zero;
				case nCine::BlendingFactor::One:				return SwBlendFactor::One;
				case nCine::BlendingFactor::SrcColor:			return SwBlendFactor::SrcColor;
				case nCine::BlendingFactor::OneMinusSrcColor:	return SwBlendFactor::OneMinusSrcColor;
				case nCine::BlendingFactor::SrcAlpha:			return SwBlendFactor::SrcAlpha;
				case nCine::BlendingFactor::OneMinusSrcAlpha:	return SwBlendFactor::OneMinusSrcAlpha;
				case nCine::BlendingFactor::DstAlpha:			return SwBlendFactor::DstAlpha;
				case nCine::BlendingFactor::OneMinusDstAlpha:	return SwBlendFactor::OneMinusDstAlpha;
				case nCine::BlendingFactor::DstColor:			return SwBlendFactor::DstColor;
				case nCine::BlendingFactor::OneMinusDstColor:	return SwBlendFactor::OneMinusDstColor;
				default:										return SwBlendFactor::One;
			}
		}

	}

	SwDevice::BlendingState SwDevice::_blending;
	SwDevice::DepthTestState SwDevice::_depthTest;
	SwDevice::CullFaceState SwDevice::_cullFace;
	SwDevice::ScissorState SwDevice::_scissor;
	Recti SwDevice::_viewport(0, 0, 0, 0);
	Colorf SwDevice::_clearColor(0.0f, 0.0f, 0.0f, 0.0f);

	SwShaderProgram* SwDevice::_currentProgram = nullptr;
	const SwTexture* SwDevice::_boundTextures[SwDevice::MaxTextureUnits] = {};
	SwDevice::UniformRange SwDevice::_boundUniformRanges[SwDevice::MaxUniformBindings] = {};
	SwRenderTarget* SwDevice::_currentRenderTarget = nullptr;
	std::uint8_t* SwDevice::_defaultFbPixels = nullptr;
	std::int32_t SwDevice::_defaultFbWidth = 0;
	std::int32_t SwDevice::_defaultFbHeight = 0;
	std::int32_t SwDevice::_defaultFbStride = 0;
	std::vector<std::uint8_t> SwDevice::_screenPixels;
	std::vector<std::uint8_t> SwDevice::_windowPixels;
	Framebuffer SwDevice::_windowFramebuffer;
	Framebuffer SwDevice::_sceneFramebuffer;
	bool SwDevice::_windowPassDrawn = false;
	bool SwDevice::_windowPassPresented = false;
	std::vector<SwDevice::PendingSoftwareLight> SwDevice::_pendingSoftwareLights;
	std::vector<SwDevice::PendingSoftwareLight> SwDevice::_pendingSoftwareWater;

	void SwDevice::SetBlendingEnabled(bool enabled)
	{
		_blending.Enabled = enabled;
	}

	void SwDevice::SetBlendingFactors(nCine::BlendingFactor srcRgb, nCine::BlendingFactor dstRgb, nCine::BlendingFactor srcAlpha, nCine::BlendingFactor dstAlpha)
	{
		_blending.SrcRgb = srcRgb;
		_blending.DstRgb = dstRgb;
		_blending.SrcAlpha = srcAlpha;
		_blending.DstAlpha = dstAlpha;
	}

	SwDevice::BlendingState SwDevice::GetBlendingState()
	{
		return _blending;
	}

	void SwDevice::SetBlendingState(const BlendingState& state)
	{
		_blending = state;
	}

	void SwDevice::SetDepthTestEnabled(bool enabled)
	{
		_depthTest.TestEnabled = enabled;
	}

	void SwDevice::SetDepthMaskEnabled(bool enabled)
	{
		_depthTest.MaskEnabled = enabled;
	}

	SwDevice::DepthTestState SwDevice::GetDepthTestState()
	{
		return _depthTest;
	}

	void SwDevice::SetDepthTestState(const DepthTestState& state)
	{
		_depthTest = state;
	}

	void SwDevice::SetCullFaceEnabled(bool enabled)
	{
		_cullFace.Enabled = enabled;
	}

	SwDevice::CullFaceState SwDevice::GetCullFaceState()
	{
		return _cullFace;
	}

	void SwDevice::SetCullFaceState(const CullFaceState& state)
	{
		_cullFace = state;
	}

	SwDevice::ScissorState SwDevice::GetScissorState()
	{
		return _scissor;
	}

	void SwDevice::SetScissorState(const ScissorState& state)
	{
		_scissor = state;
	}

	void SwDevice::SetScissor(const Recti& rect)
	{
		_scissor.Enabled = true;
		_scissor.Rect = rect;
	}

	void SwDevice::SetScissorTestEnabled(bool enabled)
	{
		_scissor.Enabled = enabled;
	}

	Recti SwDevice::GetViewport()
	{
		return _viewport;
	}

	void SwDevice::SetViewport(const Recti& rect)
	{
		_viewport = rect;
	}

	void SwDevice::InitViewport(std::int32_t x, std::int32_t y, std::int32_t width, std::int32_t height)
	{
		_viewport = Recti(x, y, width, height);
	}

	Colorf SwDevice::GetClearColor()
	{
		return _clearColor;
	}

	void SwDevice::SetClearColor(const Colorf& color)
	{
		_clearColor = color;
	}

	void SwDevice::Clear(ClearFlags flags)
	{
		// The software backend is 2D, so only the color buffer is meaningful
		if ((flags & ClearFlags::Color) == ClearFlags::None) {
			return;
		}
		Framebuffer fb;
		if (!ResolveFramebuffer(fb)) {
			return;
		}
		// Clear fills the whole store; the flag only tells a render texture from the (possibly RGB565) screen
		SwRaster::SetColorBuffer(fb.pixels, fb.width, fb.height, _currentRenderTarget != nullptr);
		SwRaster::Clear(_clearColor.R, _clearColor.G, _clearColor.B, _clearColor.A);
	}

	void SwDevice::DrawArrays(PrimitiveType primitive, std::int32_t firstVertex, std::int32_t numVertices)
	{
		Dispatch(primitive, firstVertex, numVertices);
	}

	void SwDevice::DrawArraysInstanced(PrimitiveType primitive, std::int32_t firstVertex, std::int32_t numVertices, std::int32_t numInstances)
	{
		static_cast<void>(numInstances);
		// The sprite path batches into one non-instanced draw; hardware instancing is unused here
		Dispatch(primitive, firstVertex, numVertices);
	}

	void SwDevice::DrawElements(PrimitiveType primitive, std::uint32_t numIndices, IndexFormat indexFormat, std::uintptr_t indexOffset, std::int32_t baseVertex)
	{
		static_cast<void>(indexFormat);
		static_cast<void>(indexOffset);
		Dispatch(primitive, baseVertex, std::int32_t(numIndices));
	}

	void SwDevice::DrawElementsInstanced(PrimitiveType primitive, std::uint32_t numIndices, IndexFormat indexFormat, std::uintptr_t indexOffset, std::int32_t numInstances, std::int32_t baseVertex)
	{
		static_cast<void>(indexFormat);
		static_cast<void>(indexOffset);
		static_cast<void>(numInstances);
		Dispatch(primitive, baseVertex, std::int32_t(numIndices));
	}

	FenceHandle SwDevice::InsertFence()
	{
		return nullptr;
	}

	void SwDevice::DeleteFence(FenceHandle& fence)
	{
		fence = nullptr;
	}

	bool SwDevice::ClientWaitFence(FenceHandle fence, std::uint64_t timeoutNs)
	{
		static_cast<void>(fence);
		static_cast<void>(timeoutNs);
		return true;
	}

	void SwDevice::SetupInitialState()
	{
		_blending = BlendingState{};
		_depthTest = DepthTestState{};
		_cullFace = CullFaceState{};
		_scissor = ScissorState{};
	}

	void SwDevice::BindProgram(SwShaderProgram* program)
	{
		_currentProgram = program;
	}

	SwShaderProgram* SwDevice::CurrentProgram()
	{
		return _currentProgram;
	}

	void SwDevice::BindTexture(std::uint32_t unit, const SwTexture* texture)
	{
		if (unit < MaxTextureUnits) {
			_boundTextures[unit] = texture;
		}
	}

	void SwDevice::UnbindTexture(const SwTexture* texture)
	{
		// Called from ~SwTexture so a destroyed texture never lingers as a dangling pointer in _boundTextures (a
		// later deferred draw reads it in Dispatch and would dereference freed memory - the same class of crash the
		// D3D11 backend hit during splitscreen level changes). Clears every unit it may be bound to.
		for (std::uint32_t unit = 0; unit < MaxTextureUnits; unit++) {
			if (_boundTextures[unit] == texture) {
				_boundTextures[unit] = nullptr;
			}
		}
	}

	const SwTexture* SwDevice::GetBoundTexture(std::uint32_t unit)
	{
		return (unit < MaxTextureUnits ? _boundTextures[unit] : nullptr);
	}

	void SwDevice::BindUniformRange(std::uint32_t index, const std::uint8_t* data, std::uint32_t size)
	{
		if (index < MaxUniformBindings) {
			_boundUniformRanges[index].Data = data;
			_boundUniformRanges[index].Size = size;
		}
	}

	void SwDevice::SetRenderTarget(SwRenderTarget* renderTarget)
	{
		_currentRenderTarget = renderTarget;
	}

	void SwDevice::UnbindRenderTarget(const SwRenderTarget* renderTarget)
	{
		// Called from ~SwRenderTarget so a destroyed target can't dangle as _currentRenderTarget (ResolveFramebuffer
		// and Dispatch dereference it). Reverts to the default framebuffer (nullptr); the pipeline binds a fresh
		// target before the next off-screen draw.
		if (_currentRenderTarget == renderTarget) {
			_currentRenderTarget = nullptr;
		}
	}

	void SwDevice::SetDefaultFramebuffer(const Framebuffer& framebuffer)
	{
		_defaultFbPixels = framebuffer.pixels;
		_defaultFbWidth = framebuffer.width;
		_defaultFbHeight = framebuffer.height;
		_defaultFbStride = framebuffer.strideBytes;
	}

	void SwDevice::ResizeScreenFramebuffer(std::int32_t width, std::int32_t height)
	{
		if (width <= 0 || height <= 0) {
			return;
		}
#if defined(RHI_USE_FB16)
		// 16-bit mode: the screen buffer stores native-endian RGB565 (2 bytes per pixel - half the memory
		// and present bandwidth); render-target textures stay RGBA8 (see SwRaster.h)
		constexpr std::size_t ScreenBpp = 2;
#else
		constexpr std::size_t ScreenBpp = 4;
#endif
		const std::size_t required = std::size_t(width) * std::size_t(height) * ScreenBpp;
		if (_screenPixels.size() != required) {
			_screenPixels.assign(required, 0);
		}
		Framebuffer fb;
		fb.pixels = _screenPixels.data();
		fb.width = width;
		fb.height = height;
		fb.strideBytes = width * std::int32_t(ScreenBpp);
		SetDefaultFramebuffer(fb);
	}

	Framebuffer SwDevice::GetDefaultFramebuffer()
	{
		Framebuffer fb;
		fb.pixels = _defaultFbPixels;
		fb.width = _defaultFbWidth;
		fb.height = _defaultFbHeight;
		fb.strideBytes = _defaultFbStride;
		return fb;
	}

	Framebuffer SwDevice::GetScreenFramebuffer()
	{
		return (_windowPassPresented ? _windowFramebuffer : GetDefaultFramebuffer());
	}

	void SwDevice::BeginWindowPass(std::int32_t width, std::int32_t height)
	{
#if defined(RHI_USE_FB16)
		using ScreenPixel = std::uint16_t;
#else
		using ScreenPixel = std::uint32_t;
#endif
		const Framebuffer scene = GetDefaultFramebuffer();
		if (scene.pixels == nullptr || width <= 0 || height <= 0 || (width == scene.width && height == scene.height)) {
			return;
		}

		// The scene has to be complete before it's stretched
		FlushSoftwareRenderer();

		_windowPixels.resize(std::size_t(width) * std::size_t(height) * sizeof(ScreenPixel));
		_windowFramebuffer.pixels = _windowPixels.data();
		_windowFramebuffer.width = width;
		_windowFramebuffer.height = height;
		_windowFramebuffer.strideBytes = width * std::int32_t(sizeof(ScreenPixel));

		// Every pixel takes the one under its center, as the window backend does when it stretches the scene itself
		static std::vector<std::int32_t> sourceColumns;
		sourceColumns.resize(std::size_t(width));
		for (std::int32_t x = 0; x < width; x++) {
			sourceColumns[x] = std::int32_t((std::int64_t(2 * x + 1) * scene.width) / (2 * width));
		}
		std::int32_t lastSourceY = -1;
		for (std::int32_t y = 0; y < height; y++) {
			std::uint8_t* row = _windowFramebuffer.pixels + std::size_t(y) * _windowFramebuffer.strideBytes;
			const std::int32_t sourceY = std::int32_t((std::int64_t(2 * y + 1) * scene.height) / (2 * height));
			if (sourceY == lastSourceY) {
				std::memcpy(row, row - _windowFramebuffer.strideBytes, std::size_t(_windowFramebuffer.strideBytes));
				continue;
			}
			lastSourceY = sourceY;
			const ScreenPixel* DEATH_RESTRICT src = reinterpret_cast<const ScreenPixel*>(scene.pixels + std::size_t(sourceY) * scene.strideBytes);
			ScreenPixel* DEATH_RESTRICT dst = reinterpret_cast<ScreenPixel*>(row);
			for (std::int32_t x = 0; x < width; x++) {
				dst[x] = src[sourceColumns[x]];
			}
		}

		_sceneFramebuffer = scene;
		_windowPassDrawn = true;
		SetDefaultFramebuffer(_windowFramebuffer);
	}

	void SwDevice::EndWindowPass()
	{
		if (_sceneFramebuffer.pixels != nullptr) {
			SetDefaultFramebuffer(_sceneFramebuffer);
			_sceneFramebuffer = Framebuffer();
		}
	}

	void SwDevice::FlushSoftwareRenderer()
	{
		if (!FrameStatistics::IsEnabled()) {
			SwRaster::Flush();
			return;
		}

		// The draws the tile renderer deferred are rasterized here, on every worker at once, which is the nearest
		// this backend has to a GPU time; a frame can flush more than once (before a render target is sampled),
		// and the flushes of one frame add up
		const TimeStamp start = TimeStamp::Now();
		SwRaster::Flush();
		FrameStatistics::AddCounter("Raster", start.GetMillisecondsSince(), FrameStatistics::Unit::Milliseconds);
	}

	void SwDevice::EndFrame()
	{
		if (!_pendingSoftwareLights.empty()) {
			// A queued lightmap was not consumed by a Combine draw this frame (the draw was culled or skipped);
			// drop the leftovers so they cannot desync the FIFO pairing or dangle into the next frame
			static bool warnedLeftoverLights = false;
			if (!warnedLeftoverLights) {
				warnedLeftoverLights = true;
				LOGW("{} software-lighting entr{} left unconsumed at frame end - dropping", _pendingSoftwareLights.size(), _pendingSoftwareLights.size() == 1 ? "y" : "ies");
			}
			_pendingSoftwareLights.clear();
		}
		// The water of a scene that wasn't drawn (or whose draw was culled) is simply dropped
		_pendingSoftwareWater.clear();

		_windowPassPresented = _windowPassDrawn;
		_windowPassDrawn = false;
		if (!_windowPassPresented && !_windowPixels.empty()) {
			_windowFramebuffer = Framebuffer();
			_windowPixels = std::vector<std::uint8_t>();
		}
	}

	void SwDevice::SetPendingSoftwareWater(std::int32_t vpX, std::int32_t vpY, std::int32_t vpW, std::int32_t vpH,
		float waterLevelPx, float waterTime, float waterCamY)
	{
		PendingSoftwareLight entry;
		entry.VpX = vpX;
		entry.VpY = vpY;
		entry.VpW = vpW;
		entry.VpH = vpH;
		entry.WaterActive = true;
		entry.WaterInScene = true;
		entry.WaterLevelPx = waterLevelPx;
		entry.WaterTime = waterTime;
		entry.WaterCamY = waterCamY;
		_pendingSoftwareWater.push_back(entry);
	}

	void SwDevice::SetPendingSoftwareLighting(const float* lightmap, std::int32_t lmW, std::int32_t lmH, std::int32_t scale,
		std::int32_t vpX, std::int32_t vpY, std::int32_t vpW, std::int32_t vpH, float ambR, float ambG, float ambB,
		bool waterActive, float waterLevelPx, float waterTime, float waterCamY, bool waterInScene)
	{
		PendingSoftwareLight entry;
		entry.Lightmap = lightmap;
		entry.LmW = lmW;
		entry.LmH = lmH;
		entry.Scale = (scale > 0 ? scale : 1);
		entry.VpX = vpX;
		entry.VpY = vpY;
		entry.VpW = vpW;
		entry.VpH = vpH;
		entry.AmbR = ambR;
		entry.AmbG = ambG;
		entry.AmbB = ambB;
		entry.WaterActive = waterActive;
		entry.WaterInScene = waterInScene;
		entry.WaterLevelPx = waterLevelPx;
		entry.WaterTime = waterTime;
		entry.WaterCamY = waterCamY;
		// Pushed in Visit/OnDraw order; the matching Combine draws are dispatched in that same order, so the queue
		// is consumed front-to-back (see ApplyPendingSoftwareLighting)
		_pendingSoftwareLights.push_back(entry);
	}

	void SwDevice::SetPendingLightmapSpans(const std::int32_t* litSpans, float unlitLevel, float unlitBrightness)
	{
		if (!_pendingSoftwareLights.empty()) {
			_pendingSoftwareLights.back().LitSpans = litSpans;
			// The same test as the combine's for a texel (see ApplyPendingSoftwareLighting())
			_pendingSoftwareLights.back().UnlitChangesPixels = (unlitLevel < 1.0f || unlitBrightness > 0.0f);
			_pendingSoftwareLights.back().UnlitLevel = unlitLevel;
			_pendingSoftwareLights.back().UnlitBrightness = unlitBrightness;
		}
	}

	// Shifts one row of RGBA8 pixels horizontally in place with edge clamping: out(x) = in(clamp(x + shift,
	// 0, count - 1)) - the per-row equivalent of the water shader's clamped uv.x displacement. A memmove plus
	// an edge-pixel fill, so it stays cheap even at full viewport width.
	static void ShiftRowHorizontal(std::uint8_t* row, std::int32_t count, std::int32_t shift)
	{
		if (shift == 0 || count <= 0) {
			return;
		}
		std::uint8_t edge[4];
		if (shift >= count || shift <= -count) {
			// Degenerate shift: the whole row clamps to one edge pixel
			std::memcpy(edge, row + (shift > 0 ? (std::size_t)(count - 1) * 4 : 0), 4);
			for (std::int32_t x = 0; x < count; x++) {
				std::memcpy(row + (std::size_t)x * 4, edge, 4);
			}
			return;
		}
		if (shift > 0) {
			std::memmove(row, row + (std::size_t)shift * 4, (std::size_t)(count - shift) * 4);
			std::memcpy(edge, row + (std::size_t)(count - shift - 1) * 4, 4);
			for (std::int32_t x = count - shift; x < count; x++) {
				std::memcpy(row + (std::size_t)x * 4, edge, 4);
			}
		} else {
			const std::int32_t s = -shift;
			std::memmove(row + (std::size_t)s * 4, row, (std::size_t)(count - s) * 4);
			std::memcpy(edge, row + (std::size_t)s * 4, 4);
			for (std::int32_t x = 0; x < s; x++) {
				std::memcpy(row + (std::size_t)x * 4, edge, 4);
			}
		}
	}

	// The water of one row below the waterline, counted bottom-up inside the viewport (see ApplyPendingSoftwareLighting())
	static void ApplyUnderwaterRow(std::uint8_t* px, std::int32_t vpW, std::int32_t y, float waterRowLimit, float invVpH,
		float waveAmplitudePx, float wavePhaseBase, float wavePhasePerRow)
	{
		constexpr float WaterColorR = 0.4f, WaterColorG = 0.6f, WaterColorB = 0.8f;

		// Horizontal wave displacement, constant per row
		const float phase = wavePhaseBase + wavePhasePerRow * (float)y;
		const std::int32_t shift = (std::int32_t)std::lround(waveAmplitudePx * sinApprox(phase));
		ShiftRowHorizontal(px, vpW, shift);

		// Water tint + surface glow folded into one constant blend: out = main * 0.6 * (1 - glow) +
		// (waterColor * 0.4 * (1 - glow) + glow). Solving out = mix(main, src, a) for the blend kernel
		// gives a = 0.4 + 0.6 * glow and src = (waterColor * 0.4 * (1 - glow) + glow) / a, with src
		// always inside [0, 1] because it is a convex combination of waterColor and white.
		const float topDist = (waterRowLimit - (float)y) * invVpH;
		const float topGradient = std::max(1.0f - topDist, 0.0f);
		float glow = 0.2f * topGradient * topGradient;
		if (waterRowLimit - (float)y < 1.0f) {
			glow += 0.2f;	// The waterline row itself gets an extra highlight
		}
		const float a = 0.4f + 0.6f * glow;
		const float tintScale = 0.4f * (1.0f - glow) / a;
		const float glowTerm = glow / a;
		std::uint8_t tintBlend[4];
		tintBlend[0] = (std::uint8_t)std::clamp<std::int32_t>((std::int32_t)((WaterColorR * tintScale + glowTerm) * 255.0f + 0.5f), 0, 255);
		tintBlend[1] = (std::uint8_t)std::clamp<std::int32_t>((std::int32_t)((WaterColorG * tintScale + glowTerm) * 255.0f + 0.5f), 0, 255);
		tintBlend[2] = (std::uint8_t)std::clamp<std::int32_t>((std::int32_t)((WaterColorB * tintScale + glowTerm) * 255.0f + 0.5f), 0, 255);
		tintBlend[3] = (std::uint8_t)std::clamp<std::int32_t>((std::int32_t)(a * 255.0f + 0.5f), 1, 254);
		BlendScanlineConstSrcAlpha(px, vpW, tintBlend);
	}

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
	namespace
	{
		/*
			The combine of one lightmap texel in integers, with the detail reduced. The float kernel's
			mix(c / 255 * lit + core, ambient, darkT), scaled to bytes and rounded, is c * lit * (1 - darkT) plus a constant
			per channel: both are worked out once per texel, a pixel is then a multiply and an add per channel instead of
			the clamps and conversions of the floats. Rounded once per texel in 16.16, a channel can come out a step off.
		*/
		struct FixedLightTexel
		{
			std::int32_t Multiplier;
			std::int32_t Add[3];
			// Whether a channel can go below 0 or past the saturation table, so that it needs the clamps
			bool Clamp;
		};

		// A channel of a brightening texel past 255 is cut back by a lookup instead of compares
		constexpr std::int32_t SaturationSize = 1024;
		struct SaturationTable
		{
			std::uint8_t Values[SaturationSize];
			SaturationTable() {
				for (std::int32_t i = 0; i < SaturationSize; i++) {
					Values[i] = std::uint8_t(i < 255 ? i : 255);
				}
			}
		};
		const SaturationTable saturation;

		/*
			The light between the centers of the texels is interpolated, as the original game does with its cells of
			8x8 pixels: down the screen the terms of each column of texels, across it the terms of the pixels between
			two columns. A part of a row between two texels at the reset value goes through the tables of that value,
			one between two texels that change nothing is left alone, only the parts near a light are interpolated.
		*/
		enum class LightTexelKind : std::uint8_t
		{
			Unchanged,
			Unlit,
			Lit
		};

		struct LightTexel
		{
			FixedLightTexel Terms;
			LightTexelKind Kind;
		};

		// A part of a row of the screen from the center of the column Left to the center of the column Right (the same
		// column before the first center and after the last one)
		struct LightSpan
		{
			std::int32_t X, Count, Left, Right;
			bool Unlit;
		};

		// The terms of a texel that changes nothing, (c * 65536 + 32768) >> 16 is c
		const FixedLightTexel UnchangedLightTerms = { 65536, { 32768, 32768, 32768 }, false };

		// The two rows of the map the rows of the screen being combined lie between, their spans, the columns the spans
		// interpolate and the terms of those columns for the row of the screen
		std::vector<LightTexel> _lightRows[2];
		std::vector<LightSpan> _lightSpans;
		std::vector<std::int32_t> _lerpedLightColumns;
		std::vector<std::uint8_t> _lightColumnLerped;
		std::vector<FixedLightTexel> _lightColumns;
		FixedLightTexel _unlitLightTerms;
		// The texels no light reached hold the reset value of the map, in a dimmed level most of the view: for that one
		// texel the three channels are tables, a pixel is then three lookups
		alignas(4) std::uint8_t _unlitLightTable[3][256];
		bool _hasUnlitLightTable;
		std::uint32_t _unlitLightBits[2];
#	if defined(DEATH_TARGET_DOS)
		// Red and green together, as the 16-bit word they make in memory, so that a pixel is two lookups. Built again only
		// when their tables change, 64K entries are about a millisecond of the emulated Pentium.
		std::uint16_t _unlitLightPairs[65536];
		alignas(4) std::uint8_t _unlitLightPairsFrom[2][256];
		bool _unlitLightPairsValid = false;
#	endif

		inline std::uint8_t FixedLightChannel(std::int32_t c, std::int32_t multiplier, std::int32_t add)
		{
			const std::int32_t v = (c * multiplier + add) >> 16;
			return std::uint8_t(v < 0 ? 0 : (v > 255 ? 255 : v));
		}

		// Returns false for a texel that changes nothing
		bool PrepareFixedLightTexel(const float* texel, float ambR, float ambG, float ambB, FixedLightTexel& out)
		{
			const float r = std::clamp(texel[0], 0.0f, 1.0f);
			const float g = std::clamp(texel[1], 0.0f, 1.0f);
			const float darkT = std::clamp(1.0f - r, 0.0f, 1.0f);
			if (darkT <= 0.0f && g <= 0.0f) {
				return false;
			}
			const float lit = 1.0f + 0.607f * g;
			const float core = 0.2f * g + (g > 0.7f ? g - 0.7f : 0.0f);
			const float keep = 1.0f - darkT;
			out.Multiplier = RoundToInt(lit * keep * 65536.0f);
			// With the rounding of the float kernel's `* 255 + 0.5`
			out.Add[0] = RoundToInt(((core * keep + ambR * darkT) * 255.0f + 0.5f) * 65536.0f);
			out.Add[1] = RoundToInt(((core * keep + ambG * darkT) * 255.0f + 0.5f) * 65536.0f);
			out.Add[2] = RoundToInt(((core * keep + ambB * darkT) * 255.0f + 0.5f) * 65536.0f);
			// Neither term is ever negative with an ambient color in range, then only the saturation table is needed
			const std::int32_t minAdd = std::min(out.Add[0], std::min(out.Add[1], out.Add[2]));
			const std::int32_t maxAdd = std::max(out.Add[0], std::max(out.Add[1], out.Add[2]));
			out.Clamp = (out.Multiplier < 0 || minAdd < 0 ||
				std::int64_t(255) * out.Multiplier + maxAdd >= (std::int64_t(SaturationSize) << 16));
			return true;
		}

		void PrepareUnlitLightTable(float unlitLevel, float unlitBrightness, float ambR, float ambG, float ambB)
		{
			const float unlitTexel[2] = { unlitLevel, unlitBrightness };
			std::memcpy(_unlitLightBits, unlitTexel, sizeof(_unlitLightBits));
			FixedLightTexel& t = _unlitLightTerms;
			_hasUnlitLightTable = PrepareFixedLightTexel(unlitTexel, ambR, ambG, ambB, t);
			if (_hasUnlitLightTable) {
				for (std::int32_t c = 0; c < 256; c++) {
					_unlitLightTable[0][c] = FixedLightChannel(c, t.Multiplier, t.Add[0]);
					_unlitLightTable[1][c] = FixedLightChannel(c, t.Multiplier, t.Add[1]);
					_unlitLightTable[2][c] = FixedLightChannel(c, t.Multiplier, t.Add[2]);
				}
#	if defined(DEATH_TARGET_DOS)
				if (!_unlitLightPairsValid || std::memcmp(_unlitLightPairsFrom, _unlitLightTable, sizeof(_unlitLightPairsFrom)) != 0) {
					std::memcpy(_unlitLightPairsFrom, _unlitLightTable, sizeof(_unlitLightPairsFrom));
					_unlitLightPairsValid = true;
					std::uint16_t* pair = _unlitLightPairs;
					for (std::int32_t g = 0; g < 256; g++) {
						const std::uint16_t green = std::uint16_t(_unlitLightTable[1][g] << 8);
						for (std::int32_t r = 0; r < 256; r++) {
							*pair++ = std::uint16_t(green | _unlitLightTable[0][r]);
						}
					}
				}
#	endif
			}
		}

		// The texels of a row of the map, those outside first to last (the span the lights reached) hold the reset value
		void PrepareLightTexelRow(const float* texels, std::int32_t mapWidth, std::int32_t first, std::int32_t last,
			float ambR, float ambG, float ambB, std::vector<LightTexel>& out)
		{
			out.resize(std::size_t(mapWidth));
			const LightTexel reset = (_hasUnlitLightTable ? LightTexel{ _unlitLightTerms, LightTexelKind::Unlit }
				: LightTexel{ UnchangedLightTerms, LightTexelKind::Unchanged });
			for (std::int32_t i = 0; i < mapWidth; i++) {
				LightTexel& texel = out[i];
				if (i < first || i > last) {
					texel = reset;
					continue;
				}
				std::uint32_t bits[2];
				std::memcpy(bits, &texels[i * 2], sizeof(bits));
				if (_hasUnlitLightTable && bits[0] == _unlitLightBits[0] && bits[1] == _unlitLightBits[1]) {
					texel = reset;
				} else if (PrepareFixedLightTexel(&texels[i * 2], ambR, ambG, ambB, texel.Terms)) {
					texel.Kind = LightTexelKind::Lit;
				} else {
					texel = { UnchangedLightTerms, LightTexelKind::Unchanged };
				}
			}
		}

		// The spans of the rows of the screen between the two rows of the map in _lightRows, the centers of texel i at
		// i * scale + scale / 2
		void PrepareLightSpans(std::int32_t mapWidth, std::int32_t scale, std::int32_t width)
		{
			_lightSpans.clear();
			_lerpedLightColumns.clear();
			_lightColumnLerped.assign(std::size_t(mapWidth), 0);
			const auto kindOf = [](std::int32_t column) {
				const LightTexelKind a = _lightRows[0][column].Kind, b = _lightRows[1][column].Kind;
				return (a == b ? a : LightTexelKind::Lit);
			};
			const auto addSpan = [&](std::int32_t from, std::int32_t to, std::int32_t left, std::int32_t right) {
				to = std::min(to, width);
				if (from >= to) {
					return;
				}
				const LightTexelKind leftKind = kindOf(left), rightKind = kindOf(right);
				if (leftKind == LightTexelKind::Unchanged && rightKind == LightTexelKind::Unchanged) {
					return;
				}
				const bool unlit = (leftKind == LightTexelKind::Unlit && rightKind == LightTexelKind::Unlit);
				if (unlit && !_lightSpans.empty() && _lightSpans.back().Unlit && _lightSpans.back().X + _lightSpans.back().Count == from) {
					_lightSpans.back().Count += to - from;
					return;
				}
				_lightSpans.push_back({ from, to - from, left, right, unlit });
				if (!unlit) {
					for (std::int32_t column : { left, right }) {
						if (_lightColumnLerped[column] == 0) {
							_lightColumnLerped[column] = 1;
							_lerpedLightColumns.push_back(column);
						}
					}
				}
			};
			const std::int32_t half = scale / 2;
			addSpan(0, half, 0, 0);
			for (std::int32_t i = 0; i + 1 < mapWidth && i * scale + half < width; i++) {
				addSpan(i * scale + half, (i + 1) * scale + half, i, i + 1);
			}
			addSpan((mapWidth - 1) * scale + half, width, mapWidth - 1, mapWidth - 1);
		}

		DEATH_NEVER_INLINE void ApplyUnlitLightTable(std::uint8_t* px, std::int32_t count)
		{
#if defined(DEATH_TARGET_DOS)
			// Two pixels a turn, red and green through the table of pairs; the compiler cleared the index register
			// before each load
			std::int32_t pairs = count >> 1;
			if (pairs > 0) {
				__asm__ __volatile__(
					"1:\n\t"
					"movzwl (%%esi), %%eax\n\t"
					"movzbl 2(%%esi), %%ebx\n\t"
					"movw (%%edi,%%eax,2), %%ax\n\t"
					"movb (%%edx,%%ebx), %%bl\n\t"
					"movw %%ax, (%%esi)\n\t"
					"movb %%bl, 2(%%esi)\n\t"
					"movzwl 4(%%esi), %%eax\n\t"
					"movzbl 6(%%esi), %%ebx\n\t"
					"movw (%%edi,%%eax,2), %%ax\n\t"
					"movb (%%edx,%%ebx), %%bl\n\t"
					"movw %%ax, 4(%%esi)\n\t"
					"movb %%bl, 6(%%esi)\n\t"
					"addl $8, %%esi\n\t"
					"decl %%ecx\n\t"
					"jnz 1b"
					: "+S"(px), "+c"(pairs)
					: "D"(_unlitLightPairs), "d"(&_unlitLightTable[2][0])
					: "eax", "ebx", "memory", "cc");
				count &= 1;
			}
#endif
			for (; count > 0; count--, px += 4) {
				px[0] = _unlitLightTable[0][px[0]];
				px[1] = _unlitLightTable[1][px[1]];
				px[2] = _unlitLightTable[2][px[2]];
			}
		}

		// x / (1 << shift) rounded toward zero as the division rounds it, without the tens of cycles a division takes on a Pentium
		inline std::int32_t DivideByShift(std::int32_t x, std::int32_t shift)
		{
			return (x + ((x >> 31) & ((1 << shift) - 1))) >> shift;
		}

		// The pixels of a span from the terms a at its first pixel towards the terms b `1 << lengthShift` pixels further
		DEATH_NEVER_INLINE void ApplyLerpLightSpan(std::uint8_t* px, std::int32_t count, const FixedLightTexel& a, const FixedLightTexel& b, std::int32_t lengthShift)
		{
			std::int32_t multiplier = a.Multiplier, addR = a.Add[0], addG = a.Add[1], addB = a.Add[2];
			const std::int32_t stepM = DivideByShift(b.Multiplier - multiplier, lengthShift), stepR = DivideByShift(b.Add[0] - addR, lengthShift);
			const std::int32_t stepG = DivideByShift(b.Add[1] - addG, lengthShift), stepB = DivideByShift(b.Add[2] - addB, lengthShift);
			// Terms between two that need no clamp need none either
			if (!a.Clamp && !b.Clamp) {
				const std::uint8_t* sat = saturation.Values;
				for (; count > 0; count--, px += 4) {
					px[0] = sat[(px[0] * multiplier + addR) >> 16];
					px[1] = sat[(px[1] * multiplier + addG) >> 16];
					px[2] = sat[(px[2] * multiplier + addB) >> 16];
					multiplier += stepM;
					addR += stepR;
					addG += stepG;
					addB += stepB;
				}
			} else {
				for (; count > 0; count--, px += 4) {
					px[0] = FixedLightChannel(px[0], multiplier, addR);
					px[1] = FixedLightChannel(px[1], multiplier, addG);
					px[2] = FixedLightChannel(px[2], multiplier, addB);
					multiplier += stepM;
					addR += stepR;
					addG += stepG;
					addB += stepB;
				}
			}
		}

		// The row of CombineLightingScanline() from the spans above, `step` rows of the screen of `1 << scaleShift` past the
		// center of the first row of the map
		void CombineLightingScanlineLerp(std::uint8_t* px, std::int32_t step, std::int32_t scaleShift)
		{
			for (std::int32_t column : _lerpedLightColumns) {
				const FixedLightTexel& a = _lightRows[0][column].Terms;
				const FixedLightTexel& b = _lightRows[1][column].Terms;
				FixedLightTexel& terms = _lightColumns[column];
				terms.Multiplier = a.Multiplier + DivideByShift((b.Multiplier - a.Multiplier) * step, scaleShift);
				terms.Add[0] = a.Add[0] + DivideByShift(b.Add[0] - a.Add[0], scaleShift) * step;
				terms.Add[1] = a.Add[1] + DivideByShift(b.Add[1] - a.Add[1], scaleShift) * step;
				terms.Add[2] = a.Add[2] + DivideByShift(b.Add[2] - a.Add[2], scaleShift) * step;
				terms.Clamp = (a.Clamp || b.Clamp);
			}
			for (const LightSpan& span : _lightSpans) {
				if (span.Unlit) {
					ApplyUnlitLightTable(px + std::size_t(span.X) * 4, span.Count);
				} else {
					ApplyLerpLightSpan(px + std::size_t(span.X) * 4, span.Count, _lightColumns[span.Left], _lightColumns[span.Right], scaleShift);
				}
			}
		}
	}
#endif

#if defined(RHI_USE_FB16)
	// RGBA8 staging row for the RGB565 screen framebuffer, used by ApplyPendingSoftwareLighting below (its
	// row kernels operate on 4-byte pixels). Main-thread-only, like the whole Combine intercept. Sized for
	// the widest surface the tile renderer accepts.
	alignas(SW_ALIGN_STATIC(32)) static std::uint8_t g_fb16RowStage[8192 * 4];
#endif

	void SwDevice::ApplyPendingSoftwareLighting()
	{
		if (_pendingSoftwareLights.empty()) {
			// No lighting queued for this Combine draw: the scene stays as rasterized (fully lit)
			return;
		}
		const PendingSoftwareLight light = _pendingSoftwareLights.front();
		_pendingSoftwareLights.erase(_pendingSoftwareLights.begin());

		const bool hasLighting = (light.Lightmap != nullptr && light.LmW > 0 && light.LmH > 0);
		const bool hasWater = light.WaterActive;
		if (!hasLighting && !hasWater) {
			return;
		}

		// The scene viewport rasterized straight into the screen back-buffer and deferred its tiles to the tile
		// renderer; drain them so the buffer holds the finished scene before it is read back and modified here. The
		// HUD is dispatched after this Combine draw, so it is not affected (it re-defers and is flushed at present).
		FlushSoftwareRenderer();
		const Framebuffer fb = GetDefaultFramebuffer();
		if (fb.pixels == nullptr) {
			return;
		}

		// Clamp the viewport rectangle to the actual screen buffer (the compositor submits the unclamped rect)
		const std::int32_t vpX = std::max<std::int32_t>(0, light.VpX);
		const std::int32_t vpY = std::max<std::int32_t>(0, light.VpY);
		const std::int32_t vpW = std::min(light.VpW, fb.width - vpX);
		const std::int32_t vpH = std::min(light.VpH, fb.height - vpY);
		if (vpW <= 0 || vpH <= 0) {
			return;
		}

		const std::int32_t scale = light.Scale;
		const std::int32_t lmW = light.LmW;
		const std::int32_t lmH = light.LmH;
		const float ambR = light.AmbR;
		const float ambG = light.AmbG;
		const float ambB = light.AmbB;
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
		_hasUnlitLightTable = false;
		if (hasLighting && light.LitSpans != nullptr) {
			PrepareUnlitLightTable(light.UnlitLevel, light.UnlitBrightness, ambR, ambG, ambB);
		}
#endif

		// Water precompute. This is the lightweight CPU replacement of the CombineWithWaterLow shader: a per-row
		// horizontal sine displacement, the constant water tint mix(main, (0.4, 0.6, 0.8), 0.4), a surface glow
		// band (0.2 * topGradient^2 plus 0.2 on the waterline row, approximated as a mix toward white instead of
		// the shader's saturating add) and the shader's extra darkness above deep water (uWaterLevel < 0.4). The
		// High-quality extras (noise displacement, chromatic aberration, light rays, wavy surface shape) are
		// dropped - both quality settings share this effect on the software backend.
		//
		// Rows are counted bottom-up inside the viewport here (row = camY - worldY + vpH/2, the convention the
		// lightmap uses), so the underwater part (worldY > waterY) is the row range [0, waterRowLimit) and the
		// waterline sits at row waterRowLimit. The buffer itself is top-down like every store (see RhiFwd.h), so
		// row y lives vpH - 1 - y rows below the viewport's top edge.
		const float invVpH = 1.0f / (float)vpH;
		float waterRowLimit = 0.0f;
		std::int32_t belowEndExcl = 0;
		float waveAmplitudePx = 0.0f, wavePhaseBase = 0.0f, wavePhasePerRow = 0.0f;
		std::uint8_t aboveWaterBlend[4] = {};
		if (hasWater) {
			waterRowLimit = (float)vpH - light.WaterLevelPx;
			belowEndExcl = std::min(vpH, (std::int32_t)std::ceil(waterRowLimit));
			// Shader: uv.x += 0.008 * sin(uTime * 16 + uvWorld.y * 20), uvWorld.y = (camY + vpH - row) / vpH
			waveAmplitudePx = 0.008f * (float)vpW;
			wavePhaseBase = light.WaterTime * 16.0f + (light.WaterCamY + (float)vpH) * invVpH * 20.0f;
			wavePhasePerRow = -20.0f * invVpH;
			// Shader: when the waterline is in the top 40% of the view, the above-water part is darkened toward
			// the ambient colour by (0.4 - uWaterLevel) - deep water dims the world above it
			const float waterLevelNorm = light.WaterLevelPx * invVpH;
			if (waterLevelNorm < 0.4f) {
				const std::int32_t a = (std::int32_t)((0.4f - waterLevelNorm) * 255.0f + 0.5f);
				aboveWaterBlend[0] = (std::uint8_t)std::clamp<std::int32_t>((std::int32_t)(ambR * 255.0f + 0.5f), 0, 255);
				aboveWaterBlend[1] = (std::uint8_t)std::clamp<std::int32_t>((std::int32_t)(ambG * 255.0f + 0.5f), 0, 255);
				aboveWaterBlend[2] = (std::uint8_t)std::clamp<std::int32_t>((std::int32_t)(ambB * 255.0f + 0.5f), 0, 255);
				aboveWaterBlend[3] = (std::uint8_t)std::clamp<std::int32_t>(a, 0, 254);
			}
		}

		// In-place combine over the viewport region, matching the core of Combine(WithWater).shader with the
		// (heavy, blur-dependent) grayscale night-vision term dropped:
		//   main = water tint/waves (underwater rows only)
		//   lit  = main * (1 + 0.607 g) + 0.2 g + max(g - 0.7, 0)
		//   out  = mix(lit, ambientRGB, clamp(1 - r, 0, 1))  (+ above-deep-water darkness)
		// The water colour ops run before the lighting mix, in the same order as the shader. The half-resolution
		// lightmap is sampled point-wise (both channels clamped to [0,1] to match the shader path's RG8 lighting
		// buffer, so a negative Brightness stays a no-op instead of becoming a "black light"), and a fully lit
		// texel leaves the scene pixel as-is. The row cores are the CPU-dispatched SIMD kernels (the lighting one
		// bit-identical to the scalar loop it replaced, see SwScanlineOps.h).
#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
		// The rows of the map in _lightRows
		std::int32_t lightRowPair[2] = { -1, -1 };
		// The interpolation divides by the scale, which is a power of two with the detail reduced (see CombineRenderer)
		std::int32_t scaleShift = 0;
		while ((2 << scaleShift) <= scale) {
			scaleShift++;
		}
		DEATH_DEBUG_ASSERT((1 << scaleShift) == scale, "The scale of the light map has to be a power of two", );
#else
		std::int32_t activeFirst = 0, activeLast = -1;
#endif
		for (std::int32_t y = 0; y < vpH; y++) {
			const std::size_t fbRow = (std::size_t)(vpY + vpH - 1 - y);
			std::uint8_t* px;
#if defined(RHI_USE_FB16)
			// The screen framebuffer is RGB565 in this mode; stage each touched row as RGBA8 so the row
			// kernels below (wave shift, water tint, lighting combine) stay unchanged, then store it back
			std::uint8_t* fbRow16 = fb.pixels + fbRow * fb.strideBytes + (std::size_t)vpX * 2;
			SwLoadFbSpan565(g_fb16RowStage, fbRow16, vpW);
			px = g_fb16RowStage;
#else
			px = fb.pixels + fbRow * fb.strideBytes + (std::size_t)vpX * 4;
#endif

			const bool isUnderwaterRow = (hasWater && y < belowEndExcl);
			// The water drawn in the middle of the scene leaves only the darkness above it to this pass
			if (isUnderwaterRow && !light.WaterInScene) {
				ApplyUnderwaterRow(px, vpW, y, waterRowLimit, invVpH, waveAmplitudePx, wavePhaseBase, wavePhasePerRow);
			}

#if defined(RHI_SOFTWARE_REDUCED_DETAIL)
			if (hasLighting) {
				// The two rows of the map the row lies between, the center of row r at r * scale + scale / 2 from the bottom
				const std::int32_t half = scale / 2;
				std::int32_t r0 = 0, r1 = 0, step = 0;
				if (y >= half) {
					r0 = (y - half) / scale;
					step = (y - half) - r0 * scale;
					r1 = r0 + 1;
					if (r1 >= lmH) {
						r0 = r1 = lmH - 1;
						step = 0;
					}
				}
				if (r0 != lightRowPair[0] || r1 != lightRowPair[1]) {
					const auto prepareRow = [&](std::int32_t r, std::vector<LightTexel>& out) {
						std::int32_t first = 0, last = lmW - 1;
						if (light.LitSpans != nullptr) {
							first = light.LitSpans[r * 2];
							last = light.LitSpans[r * 2 + 1];
						}
						PrepareLightTexelRow(light.Lightmap + (std::size_t)r * lmW * 2, lmW, first, last, ambR, ambG, ambB, out);
					};
					if (r0 == lightRowPair[1] && r0 != r1) {
						std::swap(_lightRows[0], _lightRows[1]);
					} else {
						prepareRow(r0, _lightRows[0]);
					}
					if (r1 == r0) {
						_lightRows[1] = _lightRows[0];
					} else {
						prepareRow(r1, _lightRows[1]);
					}
					lightRowPair[0] = r0;
					lightRowPair[1] = r1;
					_lightColumns.resize(std::size_t(lmW));
					PrepareLightSpans(lmW, scale, vpW);
				}
				CombineLightingScanlineLerp(px, step, scaleShift);
			}
#else
			if (hasLighting) {
				const std::int32_t lmY = std::min(y / scale, lmH - 1);
				const float* texelBase = light.Lightmap + (std::size_t)lmY * lmW * 2;
				// A fully lit texel with no brightness leaves its pixels as they are (see the kernel), in a level at
				// full ambient light that is most of the view. The kernel is given only the pixels from the first
				// texel of the row that changes something to the last, the same pixels come out.
				if (y % scale == 0 || y == 0) {
					// r < 1 or g > 0, compared as the bits of the floats: for anything but a NaN the order of the
					// integers is the order of the values, without a compare of the FPU per texel
					const auto changesPixels = [texelBase](std::int32_t x) {
						std::int32_t r, g;
						std::memcpy(&r, &texelBase[x * 2], sizeof(r));
						std::memcpy(&g, &texelBase[x * 2 + 1], sizeof(g));
						return (r < 0x3F800000 || g > 0);
					};
					// Where the texels the lights didn't reach change nothing, the changing ones are all in the lit span
					std::int32_t scanFirst = 0, scanLast = lmW - 1;
					if (light.LitSpans != nullptr && !light.UnlitChangesPixels) {
						scanFirst = std::max<std::int32_t>(scanFirst, light.LitSpans[lmY * 2]);
						scanLast = std::min<std::int32_t>(scanLast, light.LitSpans[lmY * 2 + 1]);
					}
					activeFirst = lmW;
					activeLast = -1;
					for (std::int32_t x = scanFirst; x <= scanLast; x++) {
						if (changesPixels(x)) {
							activeFirst = x;
							break;
						}
					}
					for (std::int32_t x = scanLast; x >= activeFirst; x--) {
						if (changesPixels(x)) {
							activeLast = x;
							break;
						}
					}
				}
				if (activeFirst <= activeLast) {
					const std::int32_t pxFirst = activeFirst * scale;
					// The last texel of the map also covers whatever of the row lies past it
					const std::int32_t pxEnd = (activeLast >= lmW - 1 ? vpW : std::min((activeLast + 1) * scale, vpW));
					if (pxFirst < pxEnd) {
						CombineLightingScanline(px + (std::size_t)pxFirst * 4, pxEnd - pxFirst, texelBase + (std::size_t)activeFirst * 2,
							lmW - activeFirst, scale, ambR, ambG, ambB);
					}
				}
			}
#endif

			if (hasWater && !isUnderwaterRow && aboveWaterBlend[3] != 0) {
				BlendScanlineConstSrcAlpha(px, vpW, aboveWaterBlend);
			}

#if defined(RHI_USE_FB16)
			SwStoreFbSpan565(fbRow16, g_fb16RowStage, vpW);
#endif
		}
	}

	void SwDevice::ApplyPendingSoftwareWater()
	{
		if (_pendingSoftwareWater.empty()) {
			return;
		}
		// The scene being drawn is the one of the viewport it's drawn into
		std::size_t index = 0;
		for (std::size_t i = 0; i < _pendingSoftwareWater.size(); i++) {
			if (_pendingSoftwareWater[i].VpX == _viewport.X && _pendingSoftwareWater[i].VpY == _viewport.Y) {
				index = i;
				break;
			}
		}
		const PendingSoftwareLight water = _pendingSoftwareWater[index];
		_pendingSoftwareWater.erase(_pendingSoftwareWater.begin() + std::ptrdiff_t(index));

		// What is drawn so far has to be in the buffer, and what is drawn next goes over the water
		FlushSoftwareRenderer();
		const Framebuffer fb = GetDefaultFramebuffer();
		if (fb.pixels == nullptr) {
			return;
		}

		const std::int32_t vpX = std::max<std::int32_t>(0, water.VpX);
		const std::int32_t vpY = std::max<std::int32_t>(0, water.VpY);
		const std::int32_t vpW = std::min(water.VpW, fb.width - vpX);
		const std::int32_t vpH = std::min(water.VpH, fb.height - vpY);
		if (vpW <= 0 || vpH <= 0) {
			return;
		}

		// The same rows as ApplyPendingSoftwareLighting() would tint, only those below the waterline are touched
		const float invVpH = 1.0f / (float)vpH;
		const float waterRowLimit = (float)vpH - water.WaterLevelPx;
		const std::int32_t belowEndExcl = std::min(vpH, (std::int32_t)std::ceil(waterRowLimit));
		const float waveAmplitudePx = 0.008f * (float)vpW;
		const float wavePhaseBase = water.WaterTime * 16.0f + (water.WaterCamY + (float)vpH) * invVpH * 20.0f;
		const float wavePhasePerRow = -20.0f * invVpH;
		for (std::int32_t y = 0; y < belowEndExcl; y++) {
			const std::size_t fbRow = (std::size_t)(vpY + vpH - 1 - y);
#if defined(RHI_USE_FB16)
			std::uint8_t* fbRow16 = fb.pixels + fbRow * fb.strideBytes + (std::size_t)vpX * 2;
			SwLoadFbSpan565(g_fb16RowStage, fbRow16, vpW);
			ApplyUnderwaterRow(g_fb16RowStage, vpW, y, waterRowLimit, invVpH, waveAmplitudePx, wavePhaseBase, wavePhasePerRow);
			SwStoreFbSpan565(fbRow16, g_fb16RowStage, vpW);
#else
			std::uint8_t* px = fb.pixels + fbRow * fb.strideBytes + (std::size_t)vpX * 4;
			ApplyUnderwaterRow(px, vpW, y, waterRowLimit, invVpH, waveAmplitudePx, wavePhaseBase, wavePhasePerRow);
#endif
		}
	}

	bool SwDevice::ResolveFramebuffer(Framebuffer& out)
	{
		if (_currentRenderTarget != nullptr) {
			SwTexture* texture = _currentRenderTarget->GetColorTexture(0);
			if (texture != nullptr && texture->MutablePixels() != nullptr) {
				out.pixels = texture->MutablePixels();
				out.width = texture->GetWidth();
				out.height = texture->GetHeight();
				out.strideBytes = texture->GetStrideBytes();
				return true;
			}
		}
		if (_defaultFbPixels != nullptr) {
			out.pixels = _defaultFbPixels;
			out.width = _defaultFbWidth;
			out.height = _defaultFbHeight;
			out.strideBytes = _defaultFbStride;
			return true;
		}
		return false;
	}

	namespace
	{
		/**
			General vertex-fed dispatch of the MeshSprite family (called from SwDevice::Dispatch when the
			bound program declares real vertex attributes). Reads the interleaved vertices of
			[firstVertex, firstVertex + numVertices) from the bound vertex buffer, transforms them on the
			CPU exactly like the DefaultMeshSprite vertex shader (aPosition scaled by the instance's
			spriteSize through modelMatrix and the projection; aTexCoords mapped through texRect) and
			issues one general clip-space [x, y, u, v] draw per instance run (batched draws carry a
			per-vertex aMeshIndex; a run is a maximal span of one index, so each run keeps its own
			instance color / texRect / constant varyings).
		*/
		void DispatchMeshVerticesImpl(PrimitiveType primitive, std::int32_t firstVertex, std::int32_t numVertices,
			const SwGeneratedShaderInfo& generatedShader, SwShaderProgram* program, const float* pv,
			const std::uint8_t* blockData, std::uint32_t blockDataSize, std::uint32_t instanceStride,
			std::int32_t uTextureUnit, const SwTexture* const* boundTextures,
			bool blendOn, SwBlendFactor bsrc, SwBlendFactor bdst, bool scissorEnabled, const Recti& scissorRect)
		{
			SwVertexFormat::Attribute* posAttr = program->GetAttribute("aPosition");
			SwVertexFormat::Attribute* texAttr = program->GetAttribute("aTexCoords");
			SwVertexFormat::Attribute* idxAttr = program->GetAttribute("aMeshIndex");
			if (texAttr != nullptr && (!texAttr->IsEnabled() || texAttr->GetVbo() != posAttr->GetVbo())) {
				texAttr = nullptr;
			}
			if (idxAttr != nullptr && (!idxAttr->IsEnabled() || idxAttr->GetVbo() != posAttr->GetVbo())) {
				idxAttr = nullptr;
			}

			const SwBuffer* vbo = posAttr->GetVbo();
			const std::uint8_t* vboData = vbo->HostData();
			std::int32_t stride = posAttr->GetStride();
			if (stride <= 0) {
				stride = std::int32_t((2 + (texAttr != nullptr ? 2 : 0) + (idxAttr != nullptr ? 1 : 0)) * sizeof(float));
			}
			const std::size_t posOff = std::size_t(posAttr->GetBaseOffset()) + reinterpret_cast<std::uintptr_t>(posAttr->GetPointer());
			const std::size_t texOff = (texAttr != nullptr ? std::size_t(texAttr->GetBaseOffset()) + reinterpret_cast<std::uintptr_t>(texAttr->GetPointer()) : 0);
			const std::size_t idxOff = (idxAttr != nullptr ? std::size_t(idxAttr->GetBaseOffset()) + reinterpret_cast<std::uintptr_t>(idxAttr->GetPointer()) : 0);

			// The whole vertex range must be inside the buffer store (the offsets address into each vertex)
			std::size_t maxAttrEnd = posOff + 2 * sizeof(float);
			if (texAttr != nullptr) {
				maxAttrEnd = std::max(maxAttrEnd, texOff + 2 * sizeof(float));
			}
			if (idxAttr != nullptr) {
				maxAttrEnd = std::max(maxAttrEnd, idxOff + sizeof(std::int32_t));
			}
			if (vboData == nullptr || firstVertex < 0 ||
			    (std::size_t(firstVertex) + std::size_t(numVertices) - 1) * std::size_t(stride) + maxAttrEnd > vbo->GetSize()) {
				LOGW("Skipped draw: Vertex range exceeds the bound vertex buffer");
				return;
			}

			// The no-texture mesh variants drop texRect from the instance block, which moves spriteSize up
			const bool hasTexRect = (texAttr != nullptr);
			const std::uint32_t spriteSizeOffset = (hasTexRect ? kSpriteSizeOffset : kSpriteSizeNoTexOffset);

			const std::uint32_t uniformsSize = generatedShader.uniformsSize;
			std::uint8_t uniformScratch[MaxFragmentShaderUserDataSize];
			// Reused per run; safe because both the immediate rasterizer and the tile renderer's submit
			// (which snapshots the vertices into the deferred command) consume it before Draw() returns
			static std::vector<float> vertexScratch;

			auto vertexBytes = [&](std::int32_t index) {
				return vboData + (std::size_t(firstVertex) + std::size_t(index)) * std::size_t(stride);
			};
			auto meshIndexAt = [&](std::int32_t index) -> std::int32_t {
				std::int32_t value;
				std::memcpy(&value, vertexBytes(index) + idxOff, sizeof(value));
				return (value >= 0 ? value : 0);
			};

			std::int32_t runBegin = 0;
			while (runBegin < numVertices) {
				const std::int32_t meshIndex = (idxAttr != nullptr ? meshIndexAt(runBegin) : 0);
				std::int32_t runEnd = (idxAttr != nullptr ? runBegin + 1 : numVertices);
				while (idxAttr != nullptr && runEnd < numVertices && meshIndexAt(runEnd) == meshIndex) {
					runEnd++;
				}
				const std::int32_t runCount = runEnd - runBegin;

				const std::size_t instOffset = std::size_t(meshIndex) * instanceStride;
				if (blockDataSize != 0 && instOffset + spriteSizeOffset + 2 * sizeof(float) > blockDataSize) {
					runBegin = runEnd;
					continue;	// Malformed mesh index - skip the run rather than read past the bound block
				}
				const std::uint8_t* inst = blockData + instOffset;

				float mvp[16];
				Mat4Mul(pv, reinterpret_cast<const float*>(inst + kModelMatrixOffset), mvp);
				const float* spriteSize = reinterpret_cast<const float*>(inst + spriteSizeOffset);
				const float* texRect = (hasTexRect ? reinterpret_cast<const float*>(inst + kTexRectOffset) : nullptr);

				vertexScratch.resize(std::size_t(runCount) * 4);
				float* out = vertexScratch.data();
				for (std::int32_t i = runBegin; i < runEnd; i++, out += 4) {
					float pos[2];
					std::memcpy(pos, vertexBytes(i) + posOff, sizeof(pos));
					const float wx = pos[0] * spriteSize[0];
					const float wy = pos[1] * spriteSize[1];
					float cx = mvp[0] * wx + mvp[4] * wy + mvp[12];
					float cy = mvp[1] * wx + mvp[5] * wy + mvp[13];
					const float cw = mvp[3] * wx + mvp[7] * wy + mvp[15];
					if (cw != 0.0f && cw != 1.0f) {
						// The 2D pipeline's projections keep w == 1; divide only when one does not
						cx /= cw;
						cy /= cw;
					}
					out[0] = cx;
					out[1] = cy;
					if (texRect != nullptr) {
						float tex[2];
						std::memcpy(tex, vertexBytes(i) + texOff, sizeof(tex));
						out[2] = tex[0] * texRect[0] + texRect[1];
						out[3] = tex[1] * texRect[2] + texRect[3];
					} else {
						out[2] = 0.0f;
						out[3] = 0.0f;
					}
				}

				DrawContext ctx;
				for (std::uint32_t u = 0; u < MaxTextureUnits; u++) {
					ctx.textures[u] = boundTextures[u];
				}
				std::memcpy(ctx.ff.color, inst + kColorOffset, sizeof(ctx.ff.color));
				ctx.ff.hasTexture = hasTexRect;
				ctx.ff.textureUnit = uTextureUnit;

				// Populate the generated fragment's uniforms + this instance's constant varyings, exactly
				// like the procedural-quad generated path
				if (uniformsSize > 0) {
					std::memset(uniformScratch, 0, uniformsSize);
				}
				for (std::uint32_t fi = 0; fi < generatedShader.uniformFieldCount; fi++) {
					const SwGeneratedUniformField& field = generatedShader.uniformFields[fi];
					const std::uint8_t* v = program->ResolveUniform(field.name);
					if (v != nullptr && field.offset + field.componentCount * sizeof(float) <= uniformsSize) {
						std::memcpy(uniformScratch + field.offset, v, field.componentCount * sizeof(float));
					}
				}
				if (generatedShader.computeVaryings != nullptr) {
					generatedShader.computeVaryings(uniformScratch, inst);
				}
				ctx.fragmentShader = generatedShader.fragment;
				ctx.spanShader = FindSpanShader(generatedShader.fragment);
				ctx.spanShaderRowPairs = SpanShaderTakesRowPairs(generatedShader.fragment);
				ctx.gatheredSpanShader = FindGatheredSpanShader(generatedShader.fragment);
				ctx.fragmentShaderUserData = uniformScratch;
				ctx.fragmentShaderUserDataSize = uniformsSize;
				ctx.blendingEnabled = blendOn;
				ctx.blendSrc = bsrc;
				ctx.blendDst = bdst;
				ctx.scissorEnabled = scissorEnabled;
				ctx.scissorRect = scissorRect;
				ctx.vertexData = vertexScratch.data();
				ctx.vertexStride = 4 * sizeof(float);
				SwRaster::SetDrawContext(ctx);
				SwRaster::Draw(primitive, 0, runCount);

				runBegin = runEnd;
			}
		}
	}

	void SwDevice::Dispatch(PrimitiveType primitive, std::int32_t firstVertex, std::int32_t numVertices)
	{
		if (_currentProgram == nullptr || numVertices <= 0) {
			return;
		}

		const SwEffect effect = _currentProgram->GetEffect();

		// The viewport compositor. The software backend renders the scene straight to the screen buffer and has no
		// shader post-processing, so a Combine draw does not run a fragment: it triggers the CPU dynamic-lighting
		// combine the compositor queued for this viewport (SetPendingSoftwareLighting), applied in place over the
		// screen buffer. Combine is only ever the compositor, so every Combine draw is intercepted here.
		if (effect == SwEffect::Combine) {
			ApplyPendingSoftwareLighting();
			return;
		}
		// The water drawn in the middle of the scene, the same per-row water applied to what is drawn so far
		if (effect == SwEffect::Water) {
			ApplyPendingSoftwareWater();
			return;
		}

		// Resolve the offline-transpiled generated fragment for this program (looked up by object label = the
		// shader name; FindGeneratedShader also resolves the labels that bake a variant into the name, such as
		// the "...Dither" ones). An Unknown-effect program requires one, else the draw is skipped as before.
		// TexturedBackground(+Tunnel/Cylinder/Wave) and PaletteRemap(+Batched) are dispatched entirely through this generated
		// fragment. DefaultSprite / DefaultBatchedSprites keep their dedicated no-fragment fast path and never
		// look one up.
		const bool prefersGenerated = (effect == SwEffect::Unknown ||
			effect == SwEffect::TexturedBackground || effect == SwEffect::TexturedBackgroundTunnel ||
			effect == SwEffect::TexturedBackgroundCylinder || effect == SwEffect::TexturedBackgroundWave ||
			effect == SwEffect::PaletteRemap || effect == SwEffect::BatchedPaletteRemap);
		const SwGeneratedShaderInfo* generatedShader = nullptr;
		if (prefersGenerated) {
			generatedShader = FindGeneratedShader(_currentProgram->GetObjectLabel());
			if (generatedShader == nullptr) {
				// The engine registers the nCine default programs under labels without the shader file's
				// "Default" prefix (e.g. "MeshSprite" for DefaultMeshSprite.shader, "BatchedMeshSprites"
				// for DefaultBatchedMeshSprites.shader); retry prefixed so the mesh family resolves its
				// transpiled fragment. Sprite-family labels never get here (they classify to a fast path).
				const char* label = _currentProgram->GetObjectLabel();
				if (label != nullptr && label[0] != '\0') {
					std::string prefixed = "Default";
					prefixed += label;
					generatedShader = FindGeneratedShader(prefixed.c_str());
				}
			}
			if (generatedShader == nullptr && effect == SwEffect::Unknown) {
				// Expected for shaders the offline transpiler declined - their visuals are simply absent on
				// the software backend. Warn once per program, not per draw.
				static std::vector<std::string> warnedLabels;
				const char* label = _currentProgram->GetObjectLabel();
				const std::string labelStr = (label != nullptr ? label : "<unlabeled>");
				if (std::find(warnedLabels.begin(), warnedLabels.end(), labelStr) == warnedLabels.end()) {
					warnedLabels.push_back(labelStr);
					LOGW("Skipping draws of program \"{}\": No transpiled C++ fragment", StringView(labelStr));
				}
				return;
			}
		}

		Framebuffer fb;
		if (!ResolveFramebuffer(fb)) {
			LOGW("Skipped draw: No render target bound");
			return;
		}

		// Every store is top-down, a render texture's and the screen's alike (see RhiFwd.h); the flag only tells
		// the two apart for the screen's RGB565 mode
		const bool isRenderTarget = (_currentRenderTarget != nullptr);

		const Recti viewport = (_viewport.W > 0 && _viewport.H > 0) ? _viewport : Recti(0, 0, fb.width, fb.height);

		const std::uint8_t* projBytes = _currentProgram->GetResolvedProjection();
		const std::uint8_t* viewBytes = _currentProgram->GetResolvedView();
		const float* projMat = (projBytes != nullptr ? reinterpret_cast<const float*>(projBytes) : IdentityMatrix);
		const float* viewMat = (viewBytes != nullptr ? reinterpret_cast<const float*>(viewBytes) : IdentityMatrix);

		// Resolved once at introspection (see DispatchFacts) - this used to re-scan the
		// reflection's name strings on every RenderCommand
		const SwUniformBlock* block = _currentProgram->GetDispatchFacts().InstanceBlock;
		if (block == nullptr) {
			LOGW("Skipped draw: Program has no instance block");
			return;
		}
		std::int32_t binding = block->GetBindingIndex();
		if (binding < 0 || std::uint32_t(binding) >= MaxUniformBindings) {
			binding = 0;
		}
		const std::uint8_t* blockData = _boundUniformRanges[binding].Data;
		if (blockData == nullptr) {
			LOGW("Skipped draw: No uniform block data bound");
			return;
		}

		// Sampler texture units and the batched instance stride are constants of the linked program,
		// resolved once at introspection (see DispatchFacts)
		const SwShaderProgram::DispatchFacts& facts = _currentProgram->GetDispatchFacts();
		std::uint32_t instanceStride = facts.InstanceStride;

		// Reads a committed loose uniform (or fills a default when it was never set)
		auto readUniform = [](const char* name, float* dst, int count, float def) {
			const std::uint8_t* p = _currentProgram->ResolveUniform(name);
			if (p != nullptr) {
				const float* f = reinterpret_cast<const float*>(p);
				for (int i = 0; i < count; i++) { dst[i] = f[i]; }
			} else {
				for (int i = 0; i < count; i++) { dst[i] = def; }
			}
		};

		const float* pv = CachedProjView(projMat, viewMat);

		// Persistent rasterizer state for every quad this draw issues
		SwRaster::SetColorBuffer(fb.pixels, fb.width, fb.height, isRenderTarget);
		SwRaster::SetViewport(viewport.X, viewport.Y, viewport.W, viewport.H);
		// The engine hands viewport and scissor rectangles counted from the target's top-left corner, which is
		// how the raster rows run too
		SwRaster::SetScissor(_scissor.Enabled, _scissor.Rect.X, _scissor.Rect.Y, _scissor.Rect.W, _scissor.Rect.H);

		SwBlendFactor bsrc = SwBlendFactor::One, bdst = SwBlendFactor::Zero;
		bool blendOn = _blending.Enabled;
		if (blendOn) {
			bsrc = MapBlend(static_cast<BlendingFactor>(static_cast<std::uint32_t>(_blending.SrcRgb)));
			bdst = MapBlend(static_cast<BlendingFactor>(static_cast<std::uint32_t>(_blending.DstRgb)));
		}

		// Fills a draw context from one instance's fixed-function state and hands it to the engine as a
		// procedural sprite quad (vertexData stays null, so FetchVertex synthesizes the four corners from ff).
		// userDataSize is the byte size of the block userData points at, so the tile renderer can snapshot it
		// when the draw is deferred (its storage is caller-stack memory); pass 0 when there is no callback.
		auto makeQuadContext = [&](const FFState& ff, FragmentShaderFn fragmentShader, void* userData, std::uint32_t userDataSize) {
			DrawContext ctx;
			for (std::uint32_t u = 0; u < MaxTextureUnits; u++) {
				ctx.textures[u] = _boundTextures[u];
			}
			ctx.ff = ff;
			ctx.fragmentShader = fragmentShader;
			ctx.spanShader = (fragmentShader != nullptr ? FindSpanShader(fragmentShader) : nullptr);
			ctx.spanShaderRowPairs = (fragmentShader != nullptr && SpanShaderTakesRowPairs(fragmentShader));
			ctx.gatheredSpanShader = (fragmentShader != nullptr ? FindGatheredSpanShader(fragmentShader) : nullptr);
			ctx.fragmentShaderUserData = userData;
			ctx.fragmentShaderUserDataSize = userDataSize;
			// PaletteRemap(+Batched) draws qualify for the tile renderer's palette-LUT fast path (the
			// classified effect guarantees the fragment is the transpiled PaletteRemap one, whose parameter
			// block is a single vPaletteOffset float); the remaining constraints are validated at build time.
			// The tinted sprites through the palette have the same block, the table mixes the tint in instead.
			const bool tintedPalette = (fragmentShader == &Tinted_USE_PALETTE_Fragment || fragmentShader == &BatchedTinted_USE_PALETTE_Fragment);
			ctx.paletteRemapHint = ((effect == SwEffect::PaletteRemap || effect == SwEffect::BatchedPaletteRemap || tintedPalette) &&
				fragmentShader != nullptr && userData != nullptr);
			ctx.paletteTintMix = tintedPalette;
			// The no-texture sprite family's fragment is packColor(vColor) - a per-draw constant - so the
			// tile renderer may evaluate it once and run its constant-color fill/blend scanline path
			ctx.constantColorHint = ((effect == SwEffect::DefaultSpriteNoTexture || effect == SwEffect::DefaultBatchedSpritesNoTexture) &&
				fragmentShader != nullptr);
			ctx.blendingEnabled = blendOn;
			ctx.blendSrc = bsrc;
			ctx.blendDst = bdst;
			ctx.scissorEnabled = _scissor.Enabled;
			ctx.scissorRect = _scissor.Rect;
			return ctx;
		};
		auto drawQuad = [&](const FFState& ff, FragmentShaderFn fragmentShader, void* userData, std::uint32_t userDataSize) {
			SwRaster::SetDrawContext(makeQuadContext(ff, fragmentShader, userData, userDataSize));
			SwRaster::Draw(PrimitiveType::TriangleStrip, 0, 4);
		};

		// Instances that differ only in where they are and which texels they show (the tiles of a layer, most sprite
		// batches) are deferred as one run (see SwTileRenderer::BeginQuadBatch()), the context made once for it. A run
		// begins only where the next instance (`hasNext`) has the same color, an instance of its own is drawn as before.
		bool batchOpen = false;
		std::uint8_t batchColor[sizeof(FFState::color)];
		std::uint8_t batchUniforms[MaxFragmentShaderUserDataSize];
		auto drawInstanceQuad = [&](const FFState& ff, const std::uint8_t* inst, bool hasNext, FragmentShaderFn fragmentShader,
			void* userData, std::uint32_t userDataSize) {
			if (batchOpen) {
				if (std::memcmp(batchColor, ff.color, sizeof(batchColor)) == 0 &&
					(userDataSize == 0 || std::memcmp(batchUniforms, userData, userDataSize) == 0)) {
					SwTileRenderer::AddBatchQuad(ff);
					return;
				}
				SwTileRenderer::EndQuadBatch();
				batchOpen = false;
			}
			if (hasNext && std::memcmp(inst + kColorOffset, inst + instanceStride + kColorOffset, sizeof(batchColor)) == 0) {
				DrawContext ctx = makeQuadContext(ff, fragmentShader, userData, userDataSize);
				if (SwTileRenderer::BeginQuadBatch(ctx)) {
					batchOpen = true;
					std::memcpy(batchColor, ff.color, sizeof(batchColor));
					if (userDataSize > 0) {
						std::memcpy(batchUniforms, userData, userDataSize);
					}
					SwTileRenderer::AddBatchQuad(ff);
					return;
				}
				SwRaster::SetDrawContext(ctx);
				SwRaster::Draw(PrimitiveType::TriangleStrip, 0, 4);
				return;
			}
			drawQuad(ff, fragmentShader, userData, userDataSize);
		};
		auto endInstanceQuads = [&]() {
			if (batchOpen) {
				SwTileRenderer::EndQuadBatch();
				batchOpen = false;
			}
		};

		// A generated shader is batched when its instance block carries a BATCH_SIZE-sized array (instanceStride > 0)
		const bool batched = (effect == SwEffect::DefaultBatchedSprites || effect == SwEffect::DefaultBatchedSpritesNoTexture ||
			effect == SwEffect::BatchedPaletteRemap ||
			(generatedShader != nullptr && instanceStride > 0));
		std::int32_t numInstances = 1;
		if (batched) {
			numInstances = numVertices / 6;
			if (numInstances < 1) {
				numInstances = 1;
			}
		}

		// Offline-transpiled generated fragment path. Reached for Unknown-effect programs and for the
		// Combine / TexturedBackground(+Tunnel/Cylinder/Wave) / PaletteRemap(+Batched) effects, which are dispatched entirely
		// here (the switch below only keeps the DefaultSprite / DefaultBatchedSprites fast path). Handles
		// batched and non-batched draws and fills any per-instance-constant varyings via the generated
		// computeVaryings hook.
		if (generatedShader != nullptr) {
			const std::uint32_t uniformsSize = generatedShader->uniformsSize;
			if (uniformsSize > MaxFragmentShaderUserDataSize) {
				LOGW("Skipped draw: Generated shader uniform block exceeds the callback storage");
				SwRaster::ClearDrawContext();
				return;
			}

			// General vertex-fed path (the MeshSprite family). Programs with real vertex attributes read
			// their geometry from the bound vertex buffer instead of synthesizing a procedural quad: each
			// vertex is transformed on the CPU exactly like the DefaultMeshSprite vertex shader (aPosition
			// scaled by the instance's spriteSize through modelMatrix and the projection, aTexCoords mapped
			// through texRect) and handed to the rasterizer as interleaved clip-space [x, y, u, v]. A
			// batched draw (aMeshIndex attribute) is split at instance boundaries so every run keeps its
			// own instance color / texRect / constant varyings; the stitching vertices the batcher
			// duplicates between meshes only ever form degenerate (zero-area) triangles inside a run.
			// In-game consumers: the HUD weapon wheel (LineStrip) and the multiplayer minimap ribbons
			// (TriangleStrip); plain quad sprites never have attributes, so they never take this path.
			SwVertexFormat::Attribute* posAttr = _currentProgram->GetAttribute("aPosition");
			if (posAttr != nullptr && posAttr->IsEnabled() && posAttr->GetVbo() != nullptr) {
				DispatchMeshVerticesImpl(primitive, firstVertex, numVertices, *generatedShader,
					_currentProgram, pv, blockData, _boundUniformRanges[binding].Size, instanceStride,
					facts.TextureUnit, _boundTextures, blendOn, bsrc, bdst,
					_scissor.Enabled, _scissor.Rect);
				SwRaster::ClearDrawContext();
				return;
			}

			// The generated fragment reads the sprite's instance state (and any constant varying) at the fixed
			// sprite-family std140 offsets (through kPaletteOffsetOffset). Guard against a program whose instance
			// block does not follow that layout, so the reads below never run past the bound block.
			const std::uint32_t blockDataSize = _boundUniformRanges[binding].Size;
			const std::size_t maxByte = std::size_t(numInstances > 0 ? numInstances - 1 : 0) * instanceStride +
				(kPaletteOffsetOffset + sizeof(float));
			if (blockDataSize != 0 && maxByte > blockDataSize) {
				LOGW("Skipped draw: Generated shader instance block is not sprite-compatible");
				SwRaster::ClearDrawContext();
				return;
			}

			const std::int32_t uTextureUnit = facts.TextureUnit;


			// The shield fragments' SOFTWARE_RENDERER variant reconstructs the GL path's interpolated
			// quad-local position from the interpolated texcoord, so those draws are fed an IDENTITY
			// texRect (u = corner.x, v = corner.y in [0,1]) instead of the instance texRect - for the
			// shield effects that field carries the animated shift values, not texture coordinates, and
			// it reaches the fragment separately through the vShieldRect constant varying computed by
			// computeVaryings from the untouched instance block (see Include/ShieldVs.inc).
			const bool quadLocalUV = (std::strstr(generatedShader->name, "Shield") != nullptr);

			// Populate the shader's "<Program>_Uniforms" struct generically: zero it, then copy each committed
			// loose uniform to its offset (a uniform that was never set stays zero). The loose uniforms are the
			// same for every instance of the draw, so they're looked up once, not per instance.
			std::uint8_t uniformBase[MaxFragmentShaderUserDataSize];
			if (uniformsSize > 0) {
				std::memset(uniformBase, 0, uniformsSize);
			}
			for (std::uint32_t fi = 0; fi < generatedShader->uniformFieldCount; fi++) {
				const SwGeneratedUniformField& field = generatedShader->uniformFields[fi];
				const std::uint8_t* v = _currentProgram->ResolveUniform(field.name);
				if (v != nullptr && field.offset + field.componentCount * sizeof(float) <= uniformsSize) {
					std::memcpy(uniformBase + field.offset, v, field.componentCount * sizeof(float));
				}
			}

			std::uint8_t uniformScratch[MaxFragmentShaderUserDataSize];
			for (std::int32_t k = 0; k < numInstances; k++) {
				const std::uint8_t* inst = blockData + std::size_t(k) * instanceStride;
				FFState ff;
				Mat4MulQuadXY(pv, reinterpret_cast<const float*>(inst + kModelMatrixOffset), ff.mvpMatrix);
				std::memcpy(ff.color, inst + kColorOffset, sizeof(ff.color));
				std::memcpy(ff.texRect, inst + kTexRectOffset, sizeof(ff.texRect));
				std::memcpy(ff.spriteSize, inst + kSpriteSizeOffset, sizeof(ff.spriteSize));
				if (quadLocalUV) {
					ff.texRect[0] = 1.0f;
					ff.texRect[1] = 0.0f;
					ff.texRect[2] = 1.0f;
					ff.texRect[3] = 0.0f;
				}
				ff.hasTexture = true;
				ff.textureUnit = uTextureUnit;

				if (uniformsSize > 0) {
					std::memcpy(uniformScratch, uniformBase, uniformsSize);
				}
				// Fill any per-instance-constant varyings for THIS instance (after the loose uniforms, which a
				// varying expression may reference). Reads the same instance block at baked std140 offsets.
				if (generatedShader->computeVaryings != nullptr) {
					generatedShader->computeVaryings(uniformScratch, inst);
				}
				drawInstanceQuad(ff, inst, k + 1 < numInstances, generatedShader->fragment, uniformScratch, uniformsSize);
			}
			endInstanceQuads();
			SwRaster::ClearDrawContext();
			return;
		}

		switch (effect) {
			case SwEffect::DefaultSprite:
			case SwEffect::DefaultBatchedSprites: {
				// The rasterizer's gathers expand every stored texel (native R8/RG8 included) to the 4-byte
				// working form, so the primary sample is always 4 bytes
				const std::int32_t uTextureUnit = facts.TextureUnit;
				const SwTexture* texture = GetBoundTexture(std::uint32_t(uTextureUnit));
				if (texture == nullptr || texture->GetPixels() == nullptr) {
					LOGW("Skipped draw: No texture bound to the sampler unit");
					break;
				}
				for (std::int32_t k = 0; k < numInstances; k++) {
					const std::uint8_t* inst = blockData + std::size_t(k) * instanceStride;
					FFState ff;
					Mat4MulQuadXY(pv, reinterpret_cast<const float*>(inst + kModelMatrixOffset), ff.mvpMatrix);
					std::memcpy(ff.color, inst + kColorOffset, sizeof(ff.color));
					std::memcpy(ff.texRect, inst + kTexRectOffset, sizeof(ff.texRect));
					std::memcpy(ff.spriteSize, inst + kSpriteSizeOffset, sizeof(ff.spriteSize));
					ff.hasTexture = true;
					ff.textureUnit = uTextureUnit;
					drawInstanceQuad(ff, inst, k + 1 < numInstances, nullptr, nullptr, 0);
				}
				endInstanceQuads();
				break;
			}

			case SwEffect::DefaultSpriteNoTexture:
			case SwEffect::DefaultBatchedSpritesNoTexture: {
				// Solid-colour sprite: no texture is bound (so there is no fast-blit) and the instance block
				// omits texRect, which places spriteSize at offset 80 (not 96). Run the transpiled no-texture
				// fragment (COLOR = vColor); it overwrites the pixel unconditionally, so an unbound sampler unit
				// is handled safely. hasTexture stays false so the rasterizer never dereferences a null texture.
				const FragmentShaderFn noTexFragment = (effect == SwEffect::DefaultBatchedSpritesNoTexture)
					? &DefaultBatchedSpritesNoTexture_Fragment : &DefaultSpriteNoTexture_Fragment;
				for (std::int32_t k = 0; k < numInstances; k++) {
					const std::uint8_t* inst = blockData + std::size_t(k) * instanceStride;
					FFState ff;
					Mat4MulQuadXY(pv, reinterpret_cast<const float*>(inst + kModelMatrixOffset), ff.mvpMatrix);
					std::memcpy(ff.color, inst + kColorOffset, sizeof(ff.color));
					std::memcpy(ff.spriteSize, inst + kSpriteSizeNoTexOffset, sizeof(ff.spriteSize));
					ff.hasTexture = false;
					drawInstanceQuad(ff, inst, k + 1 < numInstances, noTexFragment, nullptr, 0);
				}
				endInstanceQuads();
				break;
			}

			default:
				// Every other effect is dispatched through the generated fragment path above (an Unknown
				// program that matched none already returned there). Nothing to do here.
				break;
		}

		SwRaster::ClearDrawContext();
	}
}
