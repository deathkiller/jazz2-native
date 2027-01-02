#include "CharacterColorsSection.h"

#if defined(WITH_LOCAL_MULTIPLAYER)

#include "EditCharacterColorsSection.h"
#include "../Font.h"
#include "../../Input/ControlScheme.h"

#include <Core/I18n.h>

using namespace Jazz2::Input;

namespace Jazz2::UI::Menu
{
	static_assert(PreferencesCache::MaxPlayerFurColors == ControlScheme::MaxSupportedPlayers, "Every local player needs its own color");

	CharacterColorsSection::CharacterColorsSection()
	{
	}

	void CharacterColorsSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		if (_content != nullptr) {
			return;
		}

		// TRANSLATORS: Header of Options > User Profile > Character Colors section
		SetTitle(_("Character Colors"));

		constexpr float RowHeight = 46.0f;

		auto list = std::make_unique<ScrollView>();

		for (std::int32_t i = 0; i < PreferencesCache::MaxPlayerFurColors; i++) {
			auto* row = list->Add<CanvasWidget>(RowHeight);
			row->OnActivate = [root, i]() { root->SwitchToSection<EditCharacterColorsSection>(i); };
			row->OnDrawContent = [this, i](IMenuContainer* root, Canvas* canvas, const Rectf& bounds, std::int32_t& charOffset, bool selected, float animation) {
				constexpr float PreviewScale = 0.8f;
				float centerX = bounds.X + bounds.W * 0.5f;
				float centerY = bounds.Y + bounds.H * 0.5f;
				float textX = centerX - 50.0f;

				// TRANSLATORS: Menu item in Options > User Profile > Character Colors section, {} is number of the local player
				root->DrawMenuListItem(charOffset, _f("Player {}", i + 1), textX, centerY, selected, animation);
#	if defined(WITH_ONLINE_MULTIPLAYER)
				if (i == 0) {
					// TRANSLATORS: Shown below the first player in Options > User Profile > Character Colors section, its colors are also used in online games
					root->DrawStringShadow(_("also online"), charOffset, textX, centerY + 17.0f, IMenuContainer::FontLayer - 10,
						Alignment::Center, Font::TransparentDefaultColor, 0.7f);
				}
#	endif

				_previews[i].Draw(canvas, PreferencesCache::PlayerFurColors[i], centerX + 20.0f, bounds.X + bounds.W - 8.0f, centerX + 80.0f, centerY, PreviewScale);
			};
		}

		SetContent(Death::move(list));
	}
}

#endif