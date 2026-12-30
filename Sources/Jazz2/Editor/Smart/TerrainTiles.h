#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../Document/LevelDocument.h"

#include <memory>
#include <unordered_map>

namespace Jazz2::Formats
{
	struct TileSetData;
}

namespace Jazz2::Editor
{
	/**
		@brief Pixels and collision of a tile, as terrain is drawn from them and into them

		A pixel is an index of the palette of the level, or `R | G << 8 | B << 16 | A << 24` in a true color tile, 0 for
		a transparent one in either.
	*/
	struct TerrainImage
	{
		/** @brief Size of a tile */
		static constexpr std::int32_t Size = Formats::LevelFile::TileSize;
		/** @brief Number of pixels of a tile */
		static constexpr std::int32_t PixelCount = Size * Size;

		/** @brief The pixels, row by row */
		std::uint32_t Pixels[PixelCount];
		/** @brief 1 where it's solid, 0 otherwise */
		std::uint8_t Solid[PixelCount];
		/** @brief Whether the pixels are colors */
		bool TrueColor;

		/** @brief Clears it, to transparent pixels without collision */
		void Clear();
		/** @brief Returns `true` if it has neither any pixel to see nor collision */
		bool IsEmpty() const;
		/** @brief Turns the palette indices into colors, if it doesn't have them yet */
		void MakeTrueColor(const std::uint32_t* palette);
		/** @brief Returns a hash of all of it, equal images have equal hashes */
		std::uint64_t GetHash() const;
		/** @brief Returns `true` if both look and collide the same */
		bool operator==(const TerrainImage& other) const;
		/** @brief Writes it as a tile of a tile set */
		void CopyTo(Formats::TileSetData& tileSet, std::int32_t index) const;
	};

	/**
		@brief Tiles of a level as it shows them, read once

		As the level shows them means with the pixels and masks it overrides, matched to its palette, and flipped. It
		refers to the level and to its tile sets, so it has to be made again when either of them changes.
	*/
	class TerrainTiles
	{
	public:
		/** @brief Returns a whole tile set by its name, or `nullptr`, see @ref IDocumentEditor::GetTileSetData() */
		using TileSetGetter = Function<const Formats::TileSetData*(StringView)>;

		/** @brief Creates the tiles of a level */
		TerrainTiles(const LevelDocument& document, TileSetGetter&& getTileSet);
		~TerrainTiles();

		TerrainTiles(const TerrainTiles&) = delete;
		TerrainTiles& operator=(const TerrainTiles&) = delete;

		/** @brief Returns a tile, the first frame of an animated one, or `nullptr` if it's empty or can't be read */
		const TerrainImage* Get(const TileRef& tile);
		/** @brief Returns what @ref TerrainRaster prepared from the tiles for the next time */
		std::shared_ptr<void>& GetPrepared() {
			return _prepared;
		}
		/** @brief Returns the level */
		const LevelDocument& GetDocument() const {
			return _document;
		}
		/** @brief Returns the palette the level is shown in, the first entry transparent */
		const std::uint32_t* GetPalette();
		/**
		 * @brief Finds the same tile without a background, the empty tile if there's none
		 *
		 * Tile sets often have a tile twice, once with the background painted into it, as the wall of a cave, and once
		 * transparent there, so what is behind it is seen. @p openSides has a bit for each @ref TerrainMaterial::Side
		 * nothing goes on from the tile on, the other one can't end on any other side.
		 */
		TileRef FindClearTwin(const TileRef& tile, std::uint8_t openSides);
		/** @brief Returns a whole tile set by its name, or `nullptr` */
		const Formats::TileSetData* GetTileSet(StringView name) {
			return _getTileSet(name);
		}

	private:
		const LevelDocument& _document;
		TileSetGetter _getTileSet;
		// By the tile with its flips, `nullptr` for those that can't be read
		std::unordered_map<std::uint32_t, std::unique_ptr<TerrainImage>> _images;
		// Tiles that are transparent somewhere, of each source looked into
		std::unordered_map<std::uint8_t, SmallVector<std::uint16_t, 0>> _clearTiles;
		std::uint32_t _palette[Formats::LevelFile::ColorsPerPalette];
		bool _hasPalette;
		std::shared_ptr<void> _prepared;

		bool Read(const TileRef& tile, TerrainImage& image);
	};
}

#endif
