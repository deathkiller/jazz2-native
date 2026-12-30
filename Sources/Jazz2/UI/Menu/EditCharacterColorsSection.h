#pragma once

#include "WidgetSection.h"
#include "CharacterPreview.h"

namespace Jazz2::UI::Menu
{
	/**
		@brief Menu section to edit character colors of a player

		Every fur section has its own row to pick a gradient, with a live preview of all characters next to them.
		The colors can't be changed while a game is running.
	*/
	class EditCharacterColorsSection : public WidgetSection
	{
		DEATH_RUNTIME_OBJECT(WidgetSection);

	public:
		/**
		 * @brief Creates a new instance
		 *
		 * @param playerIndex  Index of the local player, the colors of the first one are also used online
		 */
		EditCharacterColorsSection(std::int32_t playerIndex);
		~EditCharacterColorsSection() override;

		void OnShow(IMenuContainer* root) override;
		void OnDraw(Canvas* canvas) override;

	private:
		std::int32_t _playerIndex;
		std::uint32_t _furColor;
		CharacterPreview _preview;
		bool _isDirty;

		void CycleFurSection(std::int32_t section, std::int32_t direction);
	};
}