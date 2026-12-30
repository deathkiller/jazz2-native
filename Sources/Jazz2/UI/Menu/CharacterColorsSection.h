#pragma once

#if defined(WITH_LOCAL_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "WidgetSection.h"
#include "CharacterPreview.h"
#include "../../PreferencesCache.h"

namespace Jazz2::UI::Menu
{
	/**
		@brief Menu section to choose the player whose character colors should be edited

		Lists all local players with a preview in their colors, @ref EditCharacterColorsSection then edits them.

		@partialsupport Available only if `WITH_LOCAL_MULTIPLAYER` is defined.
	*/
	class CharacterColorsSection : public WidgetSection
	{
		DEATH_RUNTIME_OBJECT(WidgetSection);

	public:
		/** @brief Creates a new instance */
		CharacterColorsSection();

		void OnShow(IMenuContainer* root) override;

	private:
		CharacterPreview _previews[PreferencesCache::MaxPlayerFurColors];
	};
}

#endif