#include "TerrainTiles.h"

#if defined(WITH_EDITOR)

#include "../Common/TileSource.h"
#include "../Document/Commands.h"
#include "../Document/TerrainShapes.h"
#include "../Imaging/TileMasks.h"

#include <Cryptography/xxHash.h>

#include <algorithm>
#include <cstring>

using Death::Cryptography::xxHash3;

namespace Jazz2::Editor
{
	void TerrainImage::Clear()
	{
		std::memset(Pixels, 0, sizeof(Pixels));
		std::memset(Solid, 0, sizeof(Solid));
		TrueColor = false;
	}

	bool TerrainImage::IsEmpty() const
	{
		for (std::int32_t i = 0; i < PixelCount; i++) {
			if (Pixels[i] != 0 || Solid[i] != 0) {
				return false;
			}
		}
		return true;
	}

	void TerrainImage::MakeTrueColor(const std::uint32_t* palette)
	{
		if (TrueColor) {
			return;
		}
		TrueColor = true;
		for (std::uint32_t& pixel : Pixels) {
			pixel = (pixel != 0 ? (palette[pixel & 0xFF] | 0xFF000000u) : 0);
		}
	}

	std::uint64_t TerrainImage::GetHash() const
	{
		std::uint64_t hash = xxHash3(Pixels, sizeof(Pixels), TrueColor ? 1 : 0);
		return xxHash3(Solid, sizeof(Solid), hash);
	}

	bool TerrainImage::operator==(const TerrainImage& other) const
	{
		return (TrueColor == other.TrueColor && std::memcmp(Pixels, other.Pixels, sizeof(Pixels)) == 0 && std::memcmp(Solid, other.Solid, sizeof(Solid)) == 0);
	}

	void TerrainImage::CopyTo(Formats::TileSetData& tileSet, std::int32_t index) const
	{
		std::uint8_t* image = &tileSet.Images[std::size_t(index) * Formats::TileSetData::ImageBytesPerTile];
		std::memset(image, 0, Formats::TileSetData::ImageBytesPerTile);
		for (std::int32_t i = 0; i < PixelCount; i++) {
			if (TrueColor) {
				for (std::int32_t channel = 0; channel < 4; channel++) {
					image[i * 4 + channel] = std::uint8_t(Pixels[i] >> (channel * 8));
				}
			} else {
				image[i] = std::uint8_t(Pixels[i]);
			}
		}
		tileSet.TrueColor[std::size_t(index)] = (TrueColor ? 1 : 0);
		TileMasks::Pack(Solid, &tileSet.Masks[std::size_t(index) * Formats::TileSetData::MaskBytesPerTile]);
	}

	TerrainTiles::TerrainTiles(const LevelDocument& document, TileSetGetter&& getTileSet)
		: _document(document), _getTileSet(Death::move(getTileSet)), _hasPalette(false)
	{
	}

	TerrainTiles::~TerrainTiles()
	{
	}

	const std::uint32_t* TerrainTiles::GetPalette()
	{
		if (!_hasPalette) {
			_hasPalette = true;
			std::memset(_palette, 0, sizeof(_palette));
			if ((_document.Flags & LevelFlags::UseLevelPalette) == LevelFlags::UseLevelPalette) {
				std::memcpy(_palette, _document.LevelPalette, sizeof(_palette));
			} else if (const Formats::TileSetData* tileSet = _getTileSet(_document.Properties.DefaultTileSet)) {
				std::memcpy(_palette, tileSet->Palette, sizeof(_palette));
			}
			_palette[0] = 0;
		}
		return _palette;
	}

	const TerrainImage* TerrainTiles::Get(const TileRef& tile)
	{
		TileRef shown = tile;
		if (tile.Source == TileRef::Animated) {
			if (tile.Index >= _document.Animations.size() || _document.Animations[tile.Index].Frames.empty()) {
				return nullptr;
			}
			shown = _document.Animations[tile.Index].Frames[0];
			shown.Flags = tile.Flags;
		}
		if (shown.IsEmpty() || shown.Source == TileRef::Animated) {
			return nullptr;
		}
		shown.Flags &= (Formats::TileRecord::FlipX | Formats::TileRecord::FlipY);

		std::uint32_t key = (std::uint32_t(shown.Index) | (std::uint32_t(shown.Source) << 16) | (std::uint32_t(shown.Flags) << 24));
		auto it = _images.find(key);
		if (it == _images.end()) {
			auto image = std::make_unique<TerrainImage>();
			if (!Read(shown, *image)) {
				image = nullptr;
			}
			it = _images.emplace(key, Death::move(image)).first;
		}
		return it->second.get();
	}

	TileRef TerrainTiles::FindClearTwin(const TileRef& tile, std::uint8_t openSides)
	{
		// Least and most pixels that differ, so it isn't only a detail, nor something that has nothing to do with it
		constexpr std::int32_t MinClear = 5, MinSeen = 64;
		// Most pixels at a side it goes on from that can be transparent in the other one
		constexpr std::int32_t MaxCutOff = 6;
		// Share of the pixels of the background of its three most common colors
		constexpr float MinUniform = 0.7f;
		const TerrainImage* image = Get(tile);
		TileSource source;
		if (image == nullptr || tile.Source == TileRef::Animated || !ResolveTileSource(_document, tile.Source, source)) {
			return TileRef{};
		}
		auto it = _clearTiles.find(tile.Source);
		if (it == _clearTiles.end()) {
			it = _clearTiles.emplace(tile.Source, SmallVector<std::uint16_t, 0>{}).first;
			const Formats::TileSetData* data = _getTileSet(source.Name);
			std::int32_t count = (data != nullptr ? data->TileCount - source.Offset : 0);
			if (source.Extra != nullptr) {
				count = std::min<std::int32_t>(count, source.Extra->Count);
			}
			for (std::int32_t i = 1; i < count && i <= UINT16_MAX; i++) {
				const TerrainImage* other = Get(TileRef{ std::uint16_t(i), tile.Source, 0 });
				std::int32_t clear = (other != nullptr ? std::int32_t(std::count(std::begin(other->Pixels), std::end(other->Pixels), 0u)) : 0);
				if (clear >= MinClear && clear <= TerrainImage::PixelCount - MinSeen) {
					it->second.push_back(std::uint16_t(i));
				}
			}
		}

		TileRef best = {};
		std::int32_t bestCount = MinClear - 1;
		std::unordered_map<std::uint32_t, std::int32_t> colors;
		for (std::uint16_t candidate : it->second) {
			TileRef twin = { candidate, tile.Source, tile.Flags };
			const TerrainImage* clear = Get(twin);
			if (candidate == tile.Index || clear == nullptr || clear->TrueColor != image->TrueColor) {
				continue;
			}
			// What isn't seen doesn't have to be solid either
			bool isSame = true;
			for (std::int32_t i = 0; i < TerrainImage::PixelCount && isSame; i++) {
				isSame = (clear->Pixels[i] == 0 || (clear->Pixels[i] == image->Pixels[i] && clear->Solid[i] == image->Solid[i]));
			}
			if (!isSame) {
				continue;
			}
			std::int32_t count = 0;
			// Pixels at each side that are transparent only in the other one
			std::int32_t ends[TerrainMaterial::SideCount] = {};
			colors.clear();
			for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
				if (clear->Pixels[i] == 0 && image->Pixels[i] != 0) {
					count++;
					colors[image->Pixels[i]]++;
					std::int32_t x = i % TerrainImage::Size, y = i / TerrainImage::Size;
					ends[TerrainMaterial::Top] += (y == 0 ? 1 : 0);
					ends[TerrainMaterial::Bottom] += (y == TerrainImage::Size - 1 ? 1 : 0);
					ends[TerrainMaterial::Left] += (x == 0 ? 1 : 0);
					ends[TerrainMaterial::Right] += (x == TerrainImage::Size - 1 ? 1 : 0);
				}
			}
			// The other one can be cut off, as the end of a platform is, which is right only where this one ends too
			bool isEnding = false, isCutOff = false;
			for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
				bool isOpen = ((openSides & (1 << side)) != 0);
				// Something that grows on the top is a part of the tile, only the color can tell a background there
				isEnding |= (isOpen && side != TerrainMaterial::Top && ends[side] >= TerrainImage::Size / 4);
				isCutOff |= (!isOpen && ends[side] > MaxCutOff);
			}
			if (count <= bestCount || isCutOff) {
				continue;
			}
			SmallVector<std::int32_t, 0> counts;
			for (const auto& [color, uses] : colors) {
				counts.push_back(uses);
			}
			std::sort(counts.begin(), counts.end(), [](std::int32_t a, std::int32_t b) { return a > b; });
			std::int32_t uniform = 0;
			for (std::size_t i = 0; i < counts.size() && i < 3; i++) {
				uniform += counts[i];
			}
			if (isEnding || float(uniform) >= MinUniform * float(count)) {
				best = twin;
				bestCount = count;
			}
		}
		return best;
	}

	bool TerrainTiles::Read(const TileRef& tile, TerrainImage& image)
	{
		TileSource source;
		if (!ResolveTileSource(_document, tile.Source, source)) {
			return false;
		}
		const Formats::TileSetData* data = _getTileSet(source.Name);
		std::int32_t index = source.Offset + tile.Index;
		if (data == nullptr || index >= data->TileCount || (source.Extra != nullptr && tile.Index >= source.Extra->Count)) {
			return false;
		}
		const std::uint8_t* pixels = &data->Images[std::size_t(index) * Formats::TileSetData::ImageBytesPerTile];
		image.TrueColor = (data->TrueColor[std::size_t(index)] != 0);
		TileMasks::Unpack(&data->Masks[std::size_t(index) * Formats::TileSetData::MaskBytesPerTile], image.Solid);
		for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
			if (image.TrueColor) {
				const std::uint8_t* pixel = &pixels[i * 4];
				image.Pixels[i] = (pixel[3] != 0 ? (std::uint32_t(pixel[0]) | (std::uint32_t(pixel[1]) << 8) | (std::uint32_t(pixel[2]) << 16) | (std::uint32_t(pixel[3]) << 24)) : 0);
			} else {
				image.Pixels[i] = (source.Remapping != nullptr ? source.Remapping[pixels[i]] : pixels[i]);
			}
		}

		// The level can show it otherwise than its tile set has it
		std::int32_t tileId = _document.ToTileId(TileRef{ tile.Index, tile.Source, 0 });
		if (tileId >= 0 && tileId <= UINT16_MAX) {
			if (const Formats::TileDiffuseOverride* diffuse = SetTileOverrideCommand::FindDiffuse(_document, std::uint16_t(tileId))) {
				image.TrueColor = false;
				std::copy(std::begin(diffuse->Indices), std::end(diffuse->Indices), std::begin(image.Pixels));
			}
			if (const Formats::TileMaskOverride* mask = SetTileOverrideCommand::FindMask(_document, std::uint16_t(tileId))) {
				for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
					image.Solid[i] = (mask->Mask[i] != 0 ? 1 : 0);
				}
			}
		}

		if ((tile.Flags & Formats::TileRecord::FlipX) != 0) {
			for (std::int32_t y = 0; y < TerrainImage::Size; y++) {
				std::reverse(&image.Pixels[y * TerrainImage::Size], &image.Pixels[(y + 1) * TerrainImage::Size]);
				std::reverse(&image.Solid[y * TerrainImage::Size], &image.Solid[(y + 1) * TerrainImage::Size]);
			}
		}
		if ((tile.Flags & Formats::TileRecord::FlipY) != 0) {
			for (std::int32_t y = 0; y < TerrainImage::Size / 2; y++) {
				std::int32_t other = TerrainImage::Size - 1 - y;
				std::swap_ranges(&image.Pixels[y * TerrainImage::Size], &image.Pixels[(y + 1) * TerrainImage::Size], &image.Pixels[other * TerrainImage::Size]);
				std::swap_ranges(&image.Solid[y * TerrainImage::Size], &image.Solid[(y + 1) * TerrainImage::Size], &image.Solid[other * TerrainImage::Size]);
			}
		}
		return true;
	}
}

#endif
