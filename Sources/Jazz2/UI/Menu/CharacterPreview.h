#pragma once

#include "../../../Main.h"

#include <memory>

namespace nCine
{
	class Texture;
}

namespace Jazz2
{
	namespace Resources
	{
		struct Metadata;
	}
}

namespace Jazz2::UI
{
	class Canvas;
}

namespace Jazz2::UI::Menu
{
	/**
		@brief Draws available characters in custom fur colors

		Idle frames of Jazz, Spaz and Lori next to each other, recolored the same way as in the game.
	*/
	class CharacterPreview
	{
	public:
		/** @brief Creates a new instance */
		CharacterPreview();
		~CharacterPreview();

		CharacterPreview(const CharacterPreview&) = delete;
		CharacterPreview& operator=(const CharacterPreview&) = delete;

		/**
		 * @brief Draws the characters between two edges
		 *
		 * They are shrunk if there's not enough space, and not drawn at all if they would be too small.
		 *
		 * @param canvas       Canvas to draw on
		 * @param furColor     Fur color, see @ref PreferencesCache::PlayerFurColors
		 * @param left         Left edge of the free space
		 * @param right        Right edge of the free space
		 * @param maxCenterX   Center of the row if there's enough space, it's moved only to the left
		 * @param centerY      Vertical center
		 * @param maxScale     Scale of the characters if there's enough space
		 */
		void Draw(Canvas* canvas, std::uint32_t furColor, float left, float right, float maxCenterX, float centerY, float maxScale = 1.0f);

	private:
		static constexpr std::int32_t CharacterCount = 3;

		// Characters use different recolor schemes, so each needs its own palette
		std::unique_ptr<nCine::Texture> _palettes[CharacterCount];
		Jazz2::Resources::Metadata* _metadata;
		std::uint32_t _paletteColor;
		bool _loaded;
	};
}