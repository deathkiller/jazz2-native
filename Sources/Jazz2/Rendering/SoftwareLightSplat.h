#pragma once

#include "../../nCine/Base/Algorithms.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#if defined(DEATH_TARGET_XBOX)
#	include <xmmintrin.h>
#elif defined(DEATH_TARGET_XBOX360)
#	include <altivec.h>
#	undef vector
#	undef pixel
#	undef bool
#endif

namespace Jazz2::Rendering::SoftwareLighting
{
	/**
	 * @brief Reciprocal square root estimate of the platform, where it has one worth using
	 *
	 * The falloff needs one square root per texel of the lit annulus, and on the consoles without a
	 * pipelined one that is most of the splat: the Gekko/Broadway have no `fsqrt` at all, so `std::sqrt`
	 * is a software routine of a few hundred cycles, and the SH-4's `fsqrt` takes about 22 cycles and
	 * blocks the pipeline. Both do have a fast estimate of `1/sqrt(x)` - `frsqrte` (the PowerPC
	 * architecture guarantees only 1 part in 32, so it is refined with two Newton steps, which lands
	 * within about 3e-6 from any estimate at least that good) and `fsrra` (accurate to the last bits on
	 * its own). The lightmap is quantized to 8 bits per channel before anything sees it, so a relative
	 * error of that size cannot change a single output value except at a quantization boundary.
	 */
#if defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_GAMECUBE) || defined(JAZZ2_SPLAT_TEST_RSQRTE)
	inline float RsqrtEstimate(float x)
	{
#	if defined(JAZZ2_SPLAT_TEST_RSQRTE)
		// Host harness only: an estimate deliberately as poor as the architecture allows (±1/32)
		return (1.0f / std::sqrt(x)) * (1.0f + 0.03125f * std::sin(x * 1000.0f));
#	else
		double estimate;
		asm("frsqrte %0, %1" : "=f"(estimate) : "f"((double)x));
		return (float)estimate;
#	endif
	}
#endif

	/** @brief Returns @f$ \sqrt{d2} @f$ for a squared distance, as cheaply as the platform allows */
	inline float Distance(float d2)
	{
#if defined(DEATH_TARGET_N64)
		// `sqrt.s` is ~58 unpipelined cycles on the VR4300 and this runs once per lit texel; a table over
		// the [0, 1] range the callers stay in (they clamp the result) is a convert and a load. 1024 steps
		// put the error under 1/2048 of the radius, far below what the bilinear stretch of the map shows.
		static float table[1026];
		static bool tableReady = false;
		if (!tableReady) {
			for (std::int32_t i = 0; i < 1026; i++) {
				table[i] = std::sqrt(float(i) / 1024.0f);
			}
			tableReady = true;
		}
		const std::int32_t index = std::min<std::int32_t>(std::max<std::int32_t>(std::int32_t(d2 * 1024.0f), 0), 1025);
		return table[index];
#elif defined(DEATH_TARGET_DREAMCAST)
		// `fsrra` of zero is infinity and `0 * inf` is NaN; a squared distance this small is the light's own
		// texel, where `d2 * r` then comes out as ~1e-6 and the strength as 1, exactly as it should
		float r = std::max(d2, 1.0e-12f);
		asm("fsrra %0" : "+f"(r));
		return d2 * r;
#elif defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_GAMECUBE) || defined(JAZZ2_SPLAT_TEST_RSQRTE)
		const float x = std::max(d2, 1.0e-12f);
		float r = RsqrtEstimate(x);
		r = r * (1.5f - 0.5f * x * r * r);
		r = r * (1.5f - 0.5f * x * r * r);
		return d2 * r;
#else
		return std::sqrt(d2);
#endif
	}

	/**
	 * @brief Clamps a falloff parameter into [0, 1]
	 *
	 * On the PS2 through `fmax()`/`fmin()`, which GCC turns into the EE's own `MAX.S`/`MIN.S`: written as comparisons
	 * the clamp is two compares and two branches per texel there, each compare followed by a stall slot before its
	 * branch, and the branches keep the annulus loops below from being unrolled as intended. Elsewhere `fmin()` is the
	 * slower spelling (an extra NaN test without fast math), so the comparisons stay. The two agree on every input
	 * except NaN, which this argument never is.
	 */
	inline float ClampFalloff(float t)
	{
#if defined(DEATH_TARGET_PS2)
		return std::fmin(std::fmax(t, 0.0f), 1.0f);
#else
		return std::min(std::max(t, 0.0f), 1.0f);
#endif
	}

	/** @brief The falloff of `LightingFs.inc` at distance @p dist (in units of the far radius), see @ref SplatLight() */
	inline float FalloffStrength(float dist, float invDenom)
	{
		const float t = ClampFalloff((1.0f - dist) * invDenom);
		return t * t * t;
	}

#if defined(DEATH_TARGET_N64)
	/** @brief Steps of the squared distance, from the centre of a light to its far radius, in @ref CorelessFalloffTable() */
	constexpr std::int32_t CorelessFalloffSteps = 256;

	/**
	 * @brief Returns the falloff of a light with no flat core over @ref CorelessFalloffSteps steps of the squared distance
	 *
	 * A light with no core (a near radius of zero, most lights of a level) falls off by the squared distance
	 * alone, the same for every light, so a table lookup replaces a square root, two compares and two
	 * multiplies per texel.
	 *
	 * The table is small because the lightmap already takes over half of the 8 KB data cache, at 4 KB the
	 * two kept evicting each other. The index is rounded to the nearest step, which keeps the error under
	 * 1/100 of a light's strength everywhere but in the texel of its centre.
	 */
	inline const float* CorelessFalloffTable()
	{
		static float table[CorelessFalloffSteps + 2];
		static bool tableReady = false;
		if (!tableReady) {
			for (std::int32_t i = 0; i < CorelessFalloffSteps + 2; i++) {
				table[i] = FalloffStrength(std::sqrt(std::min(float(i) / float(CorelessFalloffSteps), 1.0f)), 1.0f);
			}
			tableReady = true;
		}
		return table;
	}
#endif

#if defined(DEATH_TARGET_XBOX)
	/**
	 * @brief Adds the falloff of a light to a part of a row, four texels at once
	 *
	 * The first texel is @p dx from the centre in units of the far radius. `sqrtps` of the Pentium III takes 56
	 * cycles and blocks the unit, so the distance comes from the estimate of its reciprocal (12 bits) and one Newton step.
	 */
	inline void SplatFalloff(float* row, std::int32_t count, float dx, float invRLm, float dySq, float invDenom,
		float intensity, float brightness)
	{
		const __m128 one = _mm_set1_ps(1.0f);
		const __m128 rowTerm = _mm_set1_ps(dySq);
		const __m128 scale = _mm_set1_ps(invDenom);
		const __m128 amount = _mm_setr_ps(intensity, brightness, intensity, brightness);
		const __m128 step = _mm_set1_ps(invRLm * 4.0f);
		__m128 dxs = _mm_add_ps(_mm_set1_ps(dx), _mm_mul_ps(_mm_setr_ps(0.0f, 1.0f, 2.0f, 3.0f), _mm_set1_ps(invRLm)));
		for (; count > 0; count -= 4, row += 8) {
			const __m128 distSq = _mm_max_ps(_mm_add_ps(_mm_mul_ps(dxs, dxs), rowTerm), _mm_set1_ps(1.0e-12f));
			const __m128 estimate = _mm_rsqrt_ps(distSq);
			const __m128 rough = _mm_mul_ps(distSq, estimate);
			const __m128 dist = _mm_mul_ps(_mm_mul_ps(_mm_set1_ps(0.5f), rough),
				_mm_sub_ps(_mm_set1_ps(3.0f), _mm_mul_ps(rough, estimate)));
			const __m128 t = _mm_min_ps(_mm_max_ps(_mm_mul_ps(_mm_sub_ps(one, dist), scale), _mm_setzero_ps()), one);
			const __m128 strength = _mm_mul_ps(_mm_mul_ps(t, t), t);
			dxs = _mm_add_ps(dxs, step);

			// Texels are only 8-byte aligned, two halves are faster than `movups`
			__m64* const texels = reinterpret_cast<__m64*>(row);
			const __m128 low = _mm_mul_ps(_mm_unpacklo_ps(strength, strength), amount);
			const __m128 low2 = _mm_add_ps(_mm_loadh_pi(_mm_loadl_pi(low, texels), texels + 1), low);
			_mm_storel_pi(texels, low2);
			if (count == 1) {
				break;
			}
			_mm_storeh_pi(texels + 1, low2);
			if (count == 2) {
				break;
			}
			const __m128 high = _mm_mul_ps(_mm_unpackhi_ps(strength, strength), amount);
			const __m128 high2 = _mm_add_ps(_mm_loadh_pi(_mm_loadl_pi(high, texels + 2), texels + 3), high);
			_mm_storel_pi(texels + 2, high2);
			if (count == 3) {
				break;
			}
			_mm_storeh_pi(texels + 3, high2);
		}
	}
#elif defined(DEATH_TARGET_XBOX360)
	/**
	 * @brief Adds the falloff of a light to a part of a row, four texels at once
	 *
	 * The first texel is @p dx from the centre in units of the far radius. The square root of the scalar unit blocks
	 * the in-order core for dozens of cycles, so the distance comes from the estimate of its reciprocal (12 bits) and
	 * one Newton step.
	 */
	inline void SplatFalloff(float* row, std::int32_t count, float dx, float invRLm, float dySq, float invDenom,
		float intensity, float brightness)
	{
		if (count <= 0) {
			return;
		}
		// Passed through the memory at once, a load that follows a store to the same line has to wait for it
		alignas(16) const float params[8] = { dx, invRLm, dySq, invDenom, intensity, brightness, 0.0f, 0.0f };
		const __vector float params1 = vec_ld(0, params), params2 = vec_ld(16, params);
		const __vector float zero = (__vector float)vec_splat_u32(0);
		const __vector float one = vec_ctf(vec_splat_u32(1), 0);
		const __vector float half = vec_ctf(vec_splat_u32(1), 1);
		const __vector float three = vec_ctf(vec_splat_u32(3), 0);
		const __vector float four = vec_ctf(vec_splat_u32(4), 0);
		const __vector float tiny = { 1.0e-12f, 1.0e-12f, 1.0e-12f, 1.0e-12f };
		const __vector float invRadius = vec_splat(params1, 1);
		const __vector float rowTerm = vec_splat(params1, 2);
		const __vector float scale = vec_splat(params1, 3);
		const __vector float amount = vec_mergeh(vec_splat(params2, 0), vec_splat(params2, 1));

		// Vectors have to be aligned, but texels are only 8-byte aligned, so there can be one that is left out
		std::int32_t first = std::int32_t((reinterpret_cast<std::uintptr_t>(row) >> 3) & 1);
		row -= first * 2;
		count += first;
		const __vector float indices = { 0.0f, 1.0f, 2.0f, 3.0f };
		__vector float dxs = vec_madd(vec_sub(indices, vec_ctf(vec_splats(first), 0)), invRadius, vec_splat(params1, 0));
		const __vector float step = vec_madd(invRadius, four, zero);

		for (; count > 0; count -= 4, row += 8) {
			const __vector float distSq = vec_max(vec_madd(dxs, dxs, rowTerm), tiny);
			const __vector float estimate = vec_rsqrte(distSq);
			const __vector float rough = vec_madd(distSq, estimate, zero);
			const __vector float dist = vec_madd(vec_madd(half, rough, zero), vec_nmsub(rough, estimate, three), zero);
			const __vector float t = vec_min(vec_max(vec_madd(vec_sub(one, dist), scale, zero), zero), one);
			const __vector float strength = vec_madd(vec_madd(t, t, zero), t, zero);
			dxs = vec_add(dxs, step);

			const __vector float low = vec_madd(vec_mergeh(strength, strength), amount, vec_ld(0, row));
			if (first == 0 && count >= 2) {
				vec_st(low, 0, row);
			} else {
				// Only one of the two texels belongs to the light
				vec_ste(low, first * 8, row);
				vec_ste(low, first * 8 + 4, row);
				first = 0;
			}
			if (count > 2) {
				const __vector float high = vec_madd(vec_mergel(strength, strength), amount, vec_ld(16, row));
				if (count >= 4) {
					vec_st(high, 16, row);
				} else {
					vec_ste(high, 16, row);
					vec_ste(high, 20, row);
				}
			}
		}
	}
#endif

	/** @brief The row loop of @ref SplatLight(), for a light with a flat core or (if @p Coreless) without one */
	template<bool Coreless>
	inline void SplatLightRows(float* lightmap, std::int32_t lmW, std::int32_t lmH, float cx, float cy, float rLm,
		float radiusNearNorm, float intensity, float brightness);

	/**
	 * @brief Returns @f$ \sqrt{v} @f$ for the half-width of a light's row, a positive value
	 *
	 * Twice a row, for the extents of the disc and of its flat core. Where the platform has a square root
	 * instruction that is what it uses; the Gekko/Broadway have none, and `std::sqrt` there is newlib's
	 * bit-by-bit software routine - two calls a row were a large part of a frame at a spot with a lot of
	 * lights. @ref Distance() is just as good for this: its few parts in a million can move a bound only for a
	 * texel that lies on it to within that much, where the strength is 0 (the disc's edge) or 1 (the core's
	 * edge, which the falloff meets at exactly 1) either way.
	 */
	inline float RowHalfWidth(float v)
	{
#if defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_GAMECUBE)
		return Distance(v);
#else
		return std::sqrt(v);
#endif
	}

	/**
	 * @brief Adds one light to a two-channel (intensity, brightness) float lightmap
	 *
	 * @param lightmap        `lmW * lmH` texels of two floats each, row-major
	 * @param lmW             Lightmap width in texels
	 * @param lmH             Lightmap height in texels
	 * @param cx, cy          Light centre in lightmap texels
	 * @param rLm             Far radius in lightmap texels (at least 0.5)
	 * @param radiusNearNorm  Near radius as a fraction of the far radius (may exceed 1: no falloff)
	 * @param intensity       Added to the first channel of every texel the light reaches, scaled by the falloff
	 * @param brightness      Added to the second channel the same way
	 *
	 * The falloff is the one in `LightingFs.inc`: strength is 1 out to the near radius and then
	 * `((1 - dist) / (1 - near))^3` to the far radius, in units of the far radius. Instead of visiting the
	 * whole bounding box and classifying every texel with two compares and a branch, each row is cut
	 * analytically into the texels inside the disc - `|x - cx| <= sqrt(1 - dy^2) * rLm` - and the flat core
	 * inside those - `|x - cx| <= sqrt(near^2 - dy^2) * rLm`. Texels outside the disc are never touched, core
	 * texels get two additions, and only the annulus pays for a square root. It is the same set of texels
	 * the per-texel tests select, up to floating-point rounding of a texel exactly on a boundary, where the
	 * strength is 0 or 1 to within ~1e-7 either way - except for a light with no falloff (near >= far), whose
	 * edge is a hard step and so lands one texel differently now and then; a host harness over 196 million
	 * texel values found no other difference above 1e-3. The annulus loops are branch-free so that the compiler
	 * can interleave several texels for the in-order cores this runs on; `dx` is recomputed from the texel's
	 * position rather than accumulated, so no iteration depends on the previous one beyond that position, which
	 * steps by one as a float - a whole number is exact in a float, so it is the very value converting `x` would
	 * give, and the conversion is a round trip through memory on PowerPC, which has no move between its
	 * integer and floating-point registers.
	 */
	inline void SplatLight(float* lightmap, std::int32_t lmW, std::int32_t lmH, float cx, float cy, float rLm,
		float radiusNearNorm, float intensity, float brightness)
	{
#if defined(DEATH_TARGET_N64)
		if (radiusNearNorm == 0.0f) {
			SplatLightRows<true>(lightmap, lmW, lmH, cx, cy, rLm, radiusNearNorm, intensity, brightness);
			return;
		}
#endif
		SplatLightRows<false>(lightmap, lmW, lmH, cx, cy, rLm, radiusNearNorm, intensity, brightness);
	}

	/**
	 * @brief Adds one ring light to a two-channel (intensity, brightness) float lightmap
	 *
	 * @param lightmap        `lmW * lmH` texels of two floats each, row-major
	 * @param lmW             Lightmap width in texels
	 * @param lmH             Lightmap height in texels
	 * @param cx, cy          Ring centre in lightmap texels
	 * @param ringLm          Ring radius in lightmap texels
	 * @param rLm             Far radius in lightmap texels (at least 0.5), measured from the ring's circle
	 * @param radiusNearNorm  Near radius as a fraction of the far radius (may exceed 1: no falloff)
	 * @param intensity       Added to the first channel of every texel the light reaches, scaled by the falloff
	 * @param brightness      Added to the second channel the same way
	 * @param litSpans        Per-row `[first, last]` texel pairs, widened to cover every texel this changes
	 *
	 * The falloff of @ref SplatLight() of the distance from the ring's circle instead of from its centre, as in
	 * `LightingFs.inc`. Each row is cut analytically into the texels of the band - those inside the outer circle,
	 * less the hole inside the inner one where the row crosses it - so the hole, most of the ring's bounding box,
	 * is never touched. A ring has no flat core of its own to cut out (its core is a band too), so every texel of
	 * the band takes the square root and the same branch-free falloff, which is 1 across the core anyway. Unlike
	 * a light's, a ring's lit texels are far from its bounding box, so it reports them per row itself.
	 */
	inline void SplatRing(float* lightmap, std::int32_t lmW, std::int32_t lmH, float cx, float cy, float ringLm, float rLm,
		float radiusNearNorm, float intensity, float brightness, std::int32_t* litSpans)
	{
		// Everything below is in units of the far radius, like the falloff
		const float invRLm = 1.0f / rLm;
		const float denom = (1.0f - radiusNearNorm);
		// Without a falloff (near >= far) the band is a hard step: this factor makes the clamp below 1 inside it
		// and 0 outside, the way it does on the PSP
		const float invDenom = (denom > 0.0f ? 1.0f / denom : 1.0e30f);
		const float ring = ringLm * invRLm;
		const float outer = ring + 1.0f;
		const float inner = ring - 1.0f;
		const float outerSq = outer * outer;
		// A ring narrower than its band has no hole
		const float innerSq = (inner > 0.0f ? inner * inner : 0.0f);
#if defined(DEATH_TARGET_N64)
		// Distance() is a table over [0, 1] there, so the squared distance is looked up in units of the outer
		// radius, which the band never leaves, and scaled back
		const float invOuterSq = 1.0f / outerSq;
#endif

		const float outerLm = ringLm + rLm;
		const std::int32_t y0 = std::max<std::int32_t>(0, (std::int32_t)(cy - outerLm));
		const std::int32_t y1 = std::min(lmH - 1, (std::int32_t)(cy + outerLm));
		const std::int32_t bx0 = std::max<std::int32_t>(0, (std::int32_t)(cx - outerLm));
		const std::int32_t bx1 = std::min(lmW - 1, (std::int32_t)(cx + outerLm));

		for (std::int32_t y = y0; y <= y1; y++) {
			const float dy = (y - cy) * invRLm;
			const float dySq = dy * dy;
			const float rowOuterSq = outerSq - dySq;
			if (rowOuterSq <= 0.0f) {
				continue;
			}
			const float halfW = RowHalfWidth(rowOuterSq) * rLm;
			const std::int32_t xs = std::max(bx0, (std::int32_t)nCine::ceilFast(cx - halfW));
			const std::int32_t xe = std::min(bx1, (std::int32_t)nCine::floorFast(cx + halfW));
			if (xs > xe) {
				continue;
			}
			litSpans[y * 2] = std::min(litSpans[y * 2], xs);
			litSpans[y * 2 + 1] = std::max(litSpans[y * 2 + 1], xe);

			// The texels strictly inside the hole, if this row crosses it; a texel exactly on its edge is in the
			// band, where it gets a strength of 0 and stays as it was
			std::int32_t hs = xe + 1;
			std::int32_t he = xe;
			if (innerSq > dySq) {
				const float halfHole = RowHalfWidth(innerSq - dySq) * rLm;
				hs = std::max(xs, (std::int32_t)nCine::floorFast(cx - halfHole) + 1);
				he = std::min(xe, (std::int32_t)nCine::ceilFast(cx + halfHole) - 1);
				if (hs > he) {
					hs = xe + 1;
					he = xe;
				}
			}

			// Left part of the band [xs, hs), the hole [hs, he] skipped, the right part (he, xe]
			float* row = &lightmap[((std::size_t)y * lmW + xs) * 2];
			float fx = (float)xs;
			std::int32_t x = xs;
			for (std::int32_t end = hs; ; end = xe + 1) {
#pragma GCC unroll 4
				for (; x < end; x++, row += 2, fx += 1.0f) {
					const float dx = (fx - cx) * invRLm;
#if defined(DEATH_TARGET_N64)
					const float dist = Distance((dx * dx + dySq) * invOuterSq) * outer;
#else
					const float dist = Distance(dx * dx + dySq);
#endif
					const float strength = FalloffStrength(std::fabs(dist - ring), invDenom);
					row[0] += strength * intensity;
					row[1] += strength * brightness;
				}
				if (end > xe) {
					break;
				}
				const std::int32_t skip = he + 1 - x;
				x += skip;
				row += skip * 2;
				fx = (float)x;
			}
		}
	}

	template<bool Coreless>
	inline void SplatLightRows(float* lightmap, std::int32_t lmW, std::int32_t lmH, float cx, float cy, float rLm,
		float radiusNearNorm, float intensity, float brightness)
	{
		const float invRLm = 1.0f / rLm;
#if defined(DEATH_TARGET_N64)
		const float* corelessFalloff = (Coreless ? CorelessFalloffTable() : nullptr);
		// The square of this is the table's steps to a unit of the squared distance (see below)
		const float invRLmScaled = invRLm * 16.0f;
		static_assert(CorelessFalloffSteps == 16 * 16, "The column terms are scaled to the table's steps");
#endif
		const float denom = (1.0f - radiusNearNorm);
		// A light without falloff (near >= far) has no annulus at all: the core test below covers the whole disc
		const float invDenom = (denom > 0.0f ? 1.0f / denom : 0.0f);
		const float nearSq = radiusNearNorm * radiusNearNorm;

		const std::int32_t y0 = std::max<std::int32_t>(0, (std::int32_t)(cy - rLm));
		const std::int32_t y1 = std::min(lmH - 1, (std::int32_t)(cy + rLm));
		const std::int32_t bx0 = std::max<std::int32_t>(0, (std::int32_t)(cx - rLm));
		const std::int32_t bx1 = std::min(lmW - 1, (std::int32_t)(cx + rLm));

#if defined(DEATH_TARGET_N64)
		// The horizontal half of a texel's squared distance depends on its column alone, so it is computed once per
		// column of the light rather than in every row of it: three float operations a texel fewer, in loops that
		// are chains of dependent ones. It is the same product of the same two floats - the column's coordinate,
		// a whole number the texel loops count up to exactly, and the same scale - and the VR4300 has no fused
		// multiply-add that could round the sum differently, so every texel comes out bit-identical.
		constexpr std::int32_t MaxColumnTerms = 64;
		float columnTerms[MaxColumnTerms];
		const bool hasColumnTerms = (bx1 - bx0 < MaxColumnTerms);
		if (hasColumnTerms) {
			const float columnScale = (Coreless ? invRLmScaled : invRLm);
			for (std::int32_t x = bx0; x <= bx1; x++) {
				const float dx = (float(x) - cx) * columnScale;
				columnTerms[x - bx0] = dx * dx;
			}
		}
#endif

		for (std::int32_t y = y0; y <= y1; y++) {
			const float dy = (y - cy) * invRLm;
			const float dySq = dy * dy;
			const float outerSq = 1.0f - dySq;
			if (outerSq <= 0.0f) {
				continue;
			}

#if defined(DEATH_TARGET_N64)
			if (Coreless && hasColumnTerms) {
				// No core, so the squared distance only indexes the falloff table, with the scale of the table folded
				// into both terms: (16 dx)^2 + 256 dy^2. The texels of the row inside the disc are found by scanning
				// from both ends of the light's columns, cheaper than a square root for every row. Two texels an
				// iteration, the second one fills the waits of the first one's dependent float operations.
				const float dySqScaled = dySq * float(CorelessFalloffSteps);
				const float limit = float(CorelessFalloffSteps) - dySqScaled;
				std::int32_t first = 0, last = bx1 - bx0;
				while (first <= last && columnTerms[first] > limit) {
					first++;
				}
				while (last >= first && columnTerms[last] > limit) {
					last--;
				}
				float* row = &lightmap[((std::size_t)y * lmW + bx0 + first) * 2];
				// Rounded to the nearest step
				const float bias = dySqScaled + 0.5f;
#pragma GCC unroll 2
				for (std::int32_t i = first; i <= last; i++, row += 2) {
					const float strength = corelessFalloff[std::int32_t(columnTerms[i] + bias)];
					row[0] += strength * intensity;
					row[1] += strength * brightness;
				}
				continue;
			}
#endif

			// Texels inside the disc on this row (the ceil/floor of the two real bounds). The fast forms, because
			// `std::ceil` and `std::floor` are library calls on most of the consoles this runs on, four a row.
			const float halfW = RowHalfWidth(outerSq) * rLm;
			const std::int32_t xs = std::max(bx0, (std::int32_t)nCine::ceilFast(cx - halfW));
			const std::int32_t xe = std::min(bx1, (std::int32_t)nCine::floorFast(cx + halfW));
			if (xs > xe) {
				continue;
			}
			float* row = &lightmap[((std::size_t)y * lmW + xs) * 2];

			// The flat core, if this row crosses it
			std::int32_t cs = xe + 1;
			std::int32_t ce = xe;
			if (nearSq > dySq) {
				const float halfCore = RowHalfWidth(nearSq - dySq) * rLm;
				cs = std::max(xs, (std::int32_t)nCine::ceilFast(cx - halfCore));
				ce = std::min(xe, (std::int32_t)nCine::floorFast(cx + halfCore));
				if (cs > ce) {
					cs = xe + 1;
					ce = xe;
				}
			}

			// Left annulus segment [xs, cs), the core [cs, ce], the right segment (ce, xe]
			std::int32_t x = xs;
#if defined(DEATH_TARGET_N64)
			if (hasColumnTerms) {
#pragma GCC unroll 4
				for (; x < cs; x++, row += 2) {
					const float strength = FalloffStrength(Distance(columnTerms[x - bx0] + dySq), invDenom);
					row[0] += strength * intensity;
					row[1] += strength * brightness;
				}
				for (; x <= ce; x++, row += 2) {
					row[0] += intensity;
					row[1] += brightness;
				}
#pragma GCC unroll 4
				for (; x <= xe; x++, row += 2) {
					const float strength = FalloffStrength(Distance(columnTerms[x - bx0] + dySq), invDenom);
					row[0] += strength * intensity;
					row[1] += strength * brightness;
				}
				continue;
			}
#endif
#if defined(DEATH_TARGET_XBOX) || defined(DEATH_TARGET_XBOX360)
			SplatFalloff(row, cs - x, ((float)x - cx) * invRLm, invRLm, dySq, invDenom, intensity, brightness);
			row += (cs - x) * 2;
			for (x = cs; x <= ce; x++, row += 2) {
				row[0] += intensity;
				row[1] += brightness;
			}
			SplatFalloff(row, xe + 1 - x, ((float)x - cx) * invRLm, invRLm, dySq, invDenom, intensity, brightness);
			continue;
#endif
			float fx = (float)x;
#pragma GCC unroll 4
			for (; x < cs; x++, row += 2, fx += 1.0f) {
				const float dx = (fx - cx) * invRLm;
				const float strength = FalloffStrength(Distance(dx * dx + dySq), invDenom);
				row[0] += strength * intensity;
				row[1] += strength * brightness;
			}
			for (; x <= ce; x++, row += 2) {
				row[0] += intensity;
				row[1] += brightness;
			}
			fx = (float)x;
#pragma GCC unroll 4
			for (; x <= xe; x++, row += 2, fx += 1.0f) {
				const float dx = (fx - cx) * invRLm;
				const float strength = FalloffStrength(Distance(dx * dx + dySq), invDenom);
				row[0] += strength * intensity;
				row[1] += strength * brightness;
			}
		}
	}
}
