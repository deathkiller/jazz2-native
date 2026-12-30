#include "TerrainPreview.h"

#if defined(WITH_EDITOR)

#include "../../ContentResolver.h"
#include "../../Tiles/TileMap.h"

namespace Jazz2::Editor
{
	void TerrainPreview::Invalidate()
	{
		_tileMap = nullptr;
	}

	void TerrainPreview::Begin(const LevelDocument& document, Tiles::TileMap& tileMap)
	{
		std::int32_t firstId = document.GetStaticTileCount();
		if (_tileMap != &tileMap || _firstId != firstId) {
			// The level was loaded again, or it has other tiles where the images were
			_tileMap = &tileMap;
			_firstId = firstId;
			_slots.clear();
			_slotsByHash.clear();
		}
		_round++;
		_nextFree = 0;
	}

	std::int32_t TerrainPreview::Put(Tiles::TileMap& tileMap, const TerrainImage& image)
	{
		if (_tileMap != &tileMap || _firstId < 0) {
			return -1;
		}
		std::uint64_t hash = image.GetHash();
		auto it = _slotsByHash.find(hash);
		if (it != _slotsByHash.end()) {
			_slots[it->second].Round = _round;
			return _firstId + std::int32_t(it->second);
		}

		// Any that isn't shown this time, or a new one, all before were gone through already
		while (_nextFree < _slots.size() && _slots[_nextFree].Round == _round) {
			_nextFree++;
		}
		if (_nextFree >= _slots.size()) {
			if (_slots.size() >= std::size_t(MaxImages)) {
				return -1;
			}
			std::int32_t needed = _firstId + std::int32_t(_slots.size()) + 1;
			if (needed > tileMap.GetStaticTileCount()) {
				// For all of them at once
				tileMap.MoveAnimatedTiles(_firstId + MaxImages);
			}
			if (!tileMap.EnsureTileCount(needed, !image.TrueColor)) {
				return -1;
			}
			_slots.push_back(Slot{ 0, 0 });
		} else {
			_slotsByHash.erase(_slots[_nextFree].Hash);
		}
		std::size_t index = _nextFree;
		std::int32_t tileId = _firstId + std::int32_t(index);
		_slots[index] = Slot{ hash, _round };
		_slotsByHash.emplace(hash, index);

		ContentResolver& resolver = ContentResolver::Get();
		if (image.TrueColor) {
			std::uint8_t pixels[TerrainImage::PixelCount * 4];
			for (std::int32_t i = 0; i < TerrainImage::PixelCount * 4; i++) {
				pixels[i] = std::uint8_t(image.Pixels[i / 4] >> ((i % 4) * 8));
			}
			if (!resolver.ApplyTileDiffuseOverrideRgba(tileMap, tileId, pixels)) {
				// The tiles there are of palette indices, a color can't be in them
				_slotsByHash.erase(hash);
				_slots[index].Hash = 0;
				return -1;
			}
		} else {
			std::uint8_t indices[TerrainImage::PixelCount];
			for (std::int32_t i = 0; i < TerrainImage::PixelCount; i++) {
				indices[i] = std::uint8_t(image.Pixels[i]);
			}
			resolver.ApplyTileDiffuseOverride(tileMap, tileId, indices);
		}
		return tileId;
	}
}

#endif
