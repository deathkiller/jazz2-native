#pragma once

#include "../../nCine/Base/Algorithms.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include <Containers/SmallVector.h>

namespace Jazz2::Rendering::SoftwareLighting
{
	/**
	 * @brief Lightmap in fixed point, for devices with `RHI_LIGHTING_FIXED_POINT`
	 *
	 * Does the same as @ref SplatLight() and @ref SplatRing() with float texels. A texel is a single 64-bit integer with
	 * both channels, so adding a light to it is a table lookup, a multiplication and an addition. The VR4300 needs about
	 * a third of the time compared to floats, whose multiplications and additions wait for each other.
	 *
	 * The falloff table is in front of the texels in the same block of memory. The data cache of the N64 is 8 KB and
	 * direct-mapped, so they would evict each other in every row of a light otherwise.
	 */
	class FixedLightmap
	{
	public:
		/**
		 * @brief Sets the size of the map and the level of all texels
		 *
		 * @param width, height  Size of the map in texels
		 * @param lightCount     How many lights can be added at most, which keeps the sums in range
		 * @param intensity      Initial value of the first channel
		 * @param brightness     Initial value of the second channel
		 */
		void Reset(std::int32_t width, std::int32_t height, std::size_t lightCount, float intensity, float brightness);

		/** @brief Adds one light, see @ref SoftwareLighting::SplatLight() */
		void SplatLight(float cx, float cy, float rLm, float radiusNearNorm, float intensity, float brightness);

		/** @brief Adds one ring light, see @ref SoftwareLighting::SplatRing() */
		void SplatRing(float cx, float cy, float ringLm, float rLm, float radiusNearNorm, float intensity, float brightness);

		/** @brief Returns all texels, row by row */
		const std::uint64_t* GetTexels() const {
			return reinterpret_cast<const Header*>(_data.data())->Texels;
		}

	private:
		/** @brief Steps of the squared distance from the center of a light to its far radius */
		static constexpr std::int32_t FalloffSteps = 512;
		/** @brief Fractional bits of the falloff and of the weights it is multiplied by */
		static constexpr std::int32_t FalloffBits = 12;
		static constexpr std::int32_t WeightBits = 12;
		/** @brief Fractional bits of a texel channel */
		static constexpr std::int32_t ChannelBits = FalloffBits + WeightBits;
		static constexpr std::int32_t MaxWidth = 64;
		static constexpr std::int32_t CutoffSteps = 16;

		struct Header
		{
			// Strength of a light without a flat core, by the squared distance
			std::uint16_t Falloff[FalloffSteps + 4];
			// Horizontal half of the squared distance for all columns of the current light, as an offset into the table
			std::uint16_t Columns[MaxWidth];
			// Width of the part of the falloff that is too weak to be visible, by the weight of a light
			float Cutoffs[CutoffSteps];
			std::uint64_t Texels[1];
		};

		Death::Containers::SmallVector<std::uint64_t, 0> _data;
		std::int32_t _width = 0;
		std::int32_t _height = 0;
		float _maxWeight = 0.0f;

		/** @brief Returns a value of both channels with a given number of fractional bits */
		static std::uint64_t Pack(float intensity, float brightness, float scale) {
			return (std::uint64_t(std::uint32_t(std::int32_t(intensity * scale))) << 32) | std::uint32_t(std::int32_t(brightness * scale));
		}

		void Initialize(std::size_t texelCount);
	};

	inline void FixedLightmap::Initialize(std::size_t texelCount)
	{
		_data.resize_for_overwrite(sizeof(Header) / sizeof(std::uint64_t) - 1 + texelCount);
		Header& header = *reinterpret_cast<Header*>(_data.data());

		for (std::int32_t i = 0; i < FalloffSteps + 4; i++) {
			const float t = 1.0f - std::sqrt(std::min(float(i) / float(FalloffSteps), 1.0f));
			header.Falloff[i] = std::uint16_t(t * t * t * float(1 << FalloffBits) + 0.5f);
		}
		for (std::int32_t i = 0; i < CutoffSteps; i++) {
			// Less than a half of the last bit of the 8-bit output
			header.Cutoffs[i] = std::cbrt(float(CutoffSteps) / (512.0f * float(i + 1)));
		}
	}

	inline void FixedLightmap::Reset(std::int32_t width, std::int32_t height, std::size_t lightCount, float intensity, float brightness)
	{
		width = std::min(width, MaxWidth);
		const std::size_t texelCount = std::size_t(width) * height;
		if (_width != width || _height != height) {
			_width = width;
			_height = height;
			Initialize(texelCount);
		}
		// The channels have 8 integer bits, and the weights of the narrowest falloff (see SplatLight()) have to fit as well
		_maxWeight = std::min(8.0f, 200.0f / float(lightCount + 1));

		const std::uint64_t texel = Pack(std::min(intensity, 1.0f), std::min(brightness, 1.0f), float(1 << ChannelBits));
		std::uint64_t* texels = reinterpret_cast<Header*>(_data.data())->Texels;
		for (std::size_t i = 0; i < texelCount; i++) {
			texels[i] = texel;
		}
	}

	inline void FixedLightmap::SplatLight(float cx, float cy, float rLm, float radiusNearNorm, float intensity, float brightness)
	{
		Header& header = *reinterpret_cast<Header*>(_data.data());
		intensity = std::min(intensity, _maxWeight);
		brightness = std::min(brightness, _maxWeight);

		// A falloff this narrow is less than a texel wide, so the light has only the flat core
		const float falloffWidth = 1.0f - radiusNearNorm;
		const bool hasFalloff = (falloffWidth > 1.0f / 32.0f);
		const std::int32_t cutoffStep = std::min(std::int32_t(std::max(intensity, brightness) * float(CutoffSteps)), CutoffSteps - 1);
		const float reach = (hasFalloff ? 1.0f - falloffWidth * header.Cutoffs[cutoffStep] : 1.0f);

		const float reachLm = rLm * reach;
		const std::int32_t x0 = std::max<std::int32_t>(0, std::int32_t(nCine::ceilFast(cx - reachLm)));
		const std::int32_t x1 = std::min(_width - 1, std::int32_t(nCine::floorFast(cx + reachLm)));
		const std::int32_t y0 = std::max<std::int32_t>(0, std::int32_t(nCine::ceilFast(cy - reachLm)));
		const std::int32_t y1 = std::min(_height - 1, std::int32_t(nCine::floorFast(cy + reachLm)));
		if (x0 > x1 || y0 > y1) {
			return;
		}

		// The squared distance is a sum of a column and a row term. Both are offsets into the table, each rounded to
		// the nearest step, and they are computed by adding up differences, with 15 more fractional bits.
		constexpr std::int32_t TermShift = 14;
		constexpr std::int32_t TermRounding = 1 << TermShift;
		const float unit = float(FalloffSteps) * 32768.0f / (rLm * rLm);
		const auto toOffset = [](std::int32_t term) {
			return ((term + TermRounding) >> TermShift) & ~1;
		};
		const std::int32_t termStep2 = std::int32_t(2.0f * unit);

		std::uint16_t* DEATH_RESTRICT columns = header.Columns;
		const std::int32_t lastColumn = x1 - x0;
		{
			const float dx = float(x0) - cx;
			std::int32_t term = std::int32_t(dx * dx * unit);
			std::int32_t termStep = std::int32_t((2.0f * dx + 1.0f) * unit);
			for (std::int32_t i = 0; i <= lastColumn; i++) {
				columns[i] = std::uint16_t(toOffset(term));
				term += termStep;
				termStep += termStep2;
			}
		}
		const float dy = float(y0) - cy;
		std::int32_t rowTerm = std::int32_t(dy * dy * unit);
		std::int32_t rowTermStep = std::int32_t((2.0f * dy + 1.0f) * unit);

		// Offsets of the last step of the light and of its flat core
		const std::int32_t limit = std::int32_t(reach * reach * float(FalloffSteps)) * 2;
		std::int32_t coreLimit = -1;
		float falloffScale = float(1 << WeightBits);
		if (!hasFalloff) {
			coreLimit = limit;
		} else if (radiusNearNorm > 0.0f) {
			coreLimit = std::int32_t(radiusNearNorm * radiusNearNorm * float(FalloffSteps)) * 2;
			// The table is for a light without a core, but the falloff around a core differs only in scale
			falloffScale /= falloffWidth * falloffWidth * falloffWidth;
		}
		const std::uint64_t weight = Pack(intensity, brightness, falloffScale);
		const std::uint64_t coreWeight = Pack(intensity, brightness, float(1 << ChannelBits));

		// Columns covered by a row change only a little from row to row, always around the one nearest to the center
		const std::int32_t center = std::min(std::max<std::int32_t>(std::int32_t(cx + 0.5f) - x0, 0), lastColumn);
		std::int32_t first = center, last = center;
		std::int32_t coreFirst = center, coreLast = center;
		const auto fitColumns = [columns, lastColumn](std::int32_t rowLimit, std::int32_t& first, std::int32_t& last) {
			while (first > 0 && columns[first - 1] <= rowLimit) { first--; }
			while (columns[first] > rowLimit) { first++; }
			while (last < lastColumn && columns[last + 1] <= rowLimit) { last++; }
			while (columns[last] > rowLimit) { last--; }
		};

		std::uint64_t* DEATH_RESTRICT row = header.Texels + std::size_t(y0) * _width + x0;
		for (std::int32_t y = y0; y <= y1; y++, row += _width) {
			const std::int32_t rowOffset = toOffset(rowTerm);
			rowTerm += rowTermStep;
			rowTermStep += termStep2;
			if (rowOffset + columns[center] > limit) {
				continue;
			}
			fitColumns(limit - rowOffset, first, last);
			const bool hasCore = (rowOffset + columns[center] <= coreLimit);
			if (hasCore) {
				fitColumns(coreLimit - rowOffset, coreFirst, coreLast);
			}

			const std::uint8_t* const falloff = reinterpret_cast<const std::uint8_t*>(header.Falloff) + rowOffset;
			const auto strengthAt = [falloff, columns](std::int32_t x) {
				return std::uint64_t(*reinterpret_cast<const std::uint16_t*>(falloff + columns[x]));
			};
			// The falloff on the left, the core, and the falloff on the right
			std::int32_t x = first;
			for (std::int32_t end = (hasCore ? coreFirst : last + 1); ; end = last + 1) {
				if (x < end) {
					// The next strength is looked up during the multiplication of the current one, which takes 8 cycles
					std::uint64_t strength = strengthAt(x);
					for (; x < end - 1; x++) {
						const std::uint64_t added = strength * weight;
						strength = strengthAt(x + 1);
						row[x] += added;
					}
					row[x] += strength * weight;
					x++;
				}
				if (end > last) {
					break;
				}
				for (; x <= coreLast; x++) {
					row[x] += coreWeight;
				}
			}
		}
	}

	inline void FixedLightmap::SplatRing(float cx, float cy, float ringLm, float rLm, float radiusNearNorm, float intensity, float brightness)
	{
		Header& header = *reinterpret_cast<Header*>(_data.data());
		intensity = std::min(intensity, _maxWeight);
		brightness = std::min(brightness, _maxWeight);

		// The same as with floats, only without the search for the hole, because there's never more than a few rings
		const float invRLm = 1.0f / rLm;
		const float falloffWidth = 1.0f - radiusNearNorm;
		const float invFalloffWidth = (falloffWidth > 0.0f ? 1.0f / falloffWidth : 1.0e30f);
		const float ring = ringLm * invRLm;
		const float outerSq = (ring + 1.0f) * (ring + 1.0f);
		const float innerSq = (ring > 1.0f ? (ring - 1.0f) * (ring - 1.0f) : 0.0f);

		const float reachLm = ringLm + rLm;
		const std::int32_t x0 = std::max<std::int32_t>(0, std::int32_t(cx - reachLm));
		const std::int32_t x1 = std::min(_width - 1, std::int32_t(cx + reachLm));
		const std::int32_t y0 = std::max<std::int32_t>(0, std::int32_t(cy - reachLm));
		const std::int32_t y1 = std::min(_height - 1, std::int32_t(cy + reachLm));
		for (std::int32_t y = y0; y <= y1; y++) {
			std::uint64_t* row = header.Texels + std::size_t(y) * _width;
			const float dy = (float(y) - cy) * invRLm;
			for (std::int32_t x = x0; x <= x1; x++) {
				const float dx = (float(x) - cx) * invRLm;
				const float distSq = dx * dx + dy * dy;
				if (distSq <= innerSq || distSq >= outerSq) {
					continue;
				}
				const float t = std::min((1.0f - std::fabs(std::sqrt(distSq) - ring)) * invFalloffWidth, 1.0f);
				if (t > 0.0f) {
					const float strength = t * t * t;
					row[x] += Pack(strength * intensity, strength * brightness, float(1 << ChannelBits));
				}
			}
		}
	}
}
