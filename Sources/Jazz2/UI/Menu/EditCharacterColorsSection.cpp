#include "EditCharacterColorsSection.h"
#include "InGameMenu.h"
#include "../Font.h"
#include "../../ContentResolver.h"
#include "../../PreferencesCache.h"

#include <Core/I18n.h>

#include <algorithm>

namespace Jazz2::UI::Menu
{
	namespace
	{
		// Standard fur gradient starting indices the player can choose for each of the 4 sections (0 = original
		// colors). 0x38 is intentionally omitted - it has no proper gradient in the original game.
		constexpr std::uint8_t FurGradientStarts[] = { 0x00, 0x10, 0x18, 0x20, 0x28, 0x30, 0x40, 0x48, 0x50, 0x58 };

		Colorf ColorFromPacked(std::uint32_t c, float alpha)
		{
			return Colorf((c & 0xFF) / 255.0f, ((c >> 8) & 0xFF) / 255.0f, ((c >> 16) & 0xFF) / 255.0f, alpha * ((c >> 24) & 0xFF) / 255.0f);
		}
	}

	EditCharacterColorsSection::EditCharacterColorsSection(std::int32_t playerIndex)
		: _playerIndex(std::clamp<std::int32_t>(playerIndex, 0, PreferencesCache::MaxPlayerFurColors - 1)), _isDirty(false)
	{
		_furColor = PreferencesCache::PlayerFurColors[_playerIndex];
	}

	EditCharacterColorsSection::~EditCharacterColorsSection()
	{
		if (_isDirty) {
			_isDirty = false;
			PreferencesCache::Save();
		}
	}

	void EditCharacterColorsSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		if (_content != nullptr) {
			return;
		}

		bool isInGame = (runtime_cast<InGameMenu>(root) != nullptr);

#if defined(WITH_LOCAL_MULTIPLAYER)
		// TRANSLATORS: Header of Options > User Profile > Character Colors > Player section, {} is number of the local player
		SetTitle(_f("Colors of Player {}", _playerIndex + 1));
#else
		// TRANSLATORS: Header of Options > User Profile > Character Colors section
		SetTitle(_("Character Colors"));
#endif

		auto list = std::make_unique<ScrollView>();

		StringView furLabels[] = {
			// TRANSLATORS: Menu item in Options > User Profile > Character Colors section (primary fur/body color)
			_("Primary Fur"),
			// TRANSLATORS: Menu item in Options > User Profile > Character Colors section (secondary fur/body color)
			_("Secondary Fur"),
			// TRANSLATORS: Menu item in Options > User Profile > Character Colors section (weapon color)
			_("Weapon"),
			// TRANSLATORS: Menu item in Options > User Profile > Character Colors section (miscellaneous accent color)
			_("Miscellaneous")
		};
		for (std::int32_t section = 0; section < (std::int32_t)arraySize(furLabels); section++) {
			auto* furItem = list->Add<CustomValueItem>(furLabels[section], 52.0f);
			furItem->ReadOnly = isInGame;
			furItem->OnChange = [this, section](std::int32_t direction) { CycleFurSection(section, direction); };
			furItem->DrawValue = [this, section](IMenuContainer* r, float centerX, float y, std::int32_t& charOffset, bool selected, bool readOnly) {
				std::uint32_t packed = (_furColor >> (section * 8)) & 0xFF;
				std::uint32_t base = packed & ~(std::uint32_t)ContentResolver::FurHueShiftFlag;
				bool hueShift = (packed & ContentResolver::FurHueShiftFlag) != 0;
				Colorf labelColor = (selected
					? Colorf(0.46f, 0.46f, 0.46f, readOnly ? 0.36f : 0.5f)
					: (readOnly ? Font::TransparentDefaultColor : Font::DefaultColor));

				if (base == 0) {
					// TRANSLATORS: Option for fur/weapon color items in Options > User Profile > Character Colors section, the original colors of the character
					r->DrawStringShadow(_("Default"), charOffset, centerX, y, IMenuContainer::FontLayer - 10, Alignment::Center, labelColor, 0.8f);
				} else {
					// Preview the chosen gradient: draw its sprite-palette colors (hue-shifted to match the variant) as a small strip
					auto palettes = ContentResolver::Get().GetPalettes();
					constexpr float SwatchWidth = 10.0f;
					float startX = centerX - (ContentResolver::FurSectionSize * SwatchWidth) * 0.5f;
					float alpha = (readOnly ? 0.6f : 1.0f);
					for (std::int32_t i = 0; i < ContentResolver::FurSectionSize; i++) {
						std::uint32_t color = palettes[(base + i) & 0xFF];
						if (hueShift) {
							color = ContentResolver::ShiftHue(color, ContentResolver::HueShiftDegreesForGradient((std::int32_t)base));
						}
						r->DrawSolid(startX + i * SwatchWidth, y, IMenuContainer::FontLayer - 10, Alignment::Left,
							Vector2f(SwatchWidth, 14.0f), ColorFromPacked(color | 0xFF000000u, alpha));
					}
				}
			};
		}

		SetContent(Death::move(list));
	}

	void EditCharacterColorsSection::OnDraw(Canvas* canvas)
	{
		WidgetSection::OnDraw(canvas);

		Recti contentBounds = _root->GetContentBounds();
		float centerX = contentBounds.X + contentBounds.W * 0.5f;
		float topLine = contentBounds.Y + 31.0f;
		float bottomLine = contentBounds.Y + contentBounds.H - 42.0f;

		// Between the option column (the arrows of a selected row reach to about +115) and the panel edge
		float right = std::min(centerX + 340.0f, (float)(contentBounds.X + contentBounds.W) - 8.0f);
		_preview.Draw(canvas, _furColor, centerX + 130.0f, right, centerX + 200.0f, (topLine + bottomLine) * 0.5f);
	}

	void EditCharacterColorsSection::CycleFurSection(std::int32_t section, std::int32_t direction)
	{
		// Build the ordered list of selectable values: Default (0) and all base gradients first, then their
		// hue-shifted twins (high bit set) grouped at the end. Default has no twin, and gradients that carry no hue
		// rotation (the near-neutral ones - see HueShiftDegreesForGradient) get no twin either, as it would look identical.
		std::uint8_t variants[arraySize(FurGradientStarts) * 2];
		std::int32_t count = 0;
		for (std::uint8_t start : FurGradientStarts) {
			variants[count++] = start;
		}
		for (std::uint8_t start : FurGradientStarts) {
			if (start != 0x00 && ContentResolver::HueShiftDegreesForGradient(start) != 0.0f) {
				variants[count++] = (std::uint8_t)(start | ContentResolver::FurHueShiftFlag);
			}
		}

		std::uint32_t shift = (std::uint32_t)(section * 8);
		std::uint8_t current = (std::uint8_t)((_furColor >> shift) & 0xFF);

		std::int32_t index = 0;
		for (std::int32_t i = 0; i < count; i++) {
			if (variants[i] == current) {
				index = i;
				break;
			}
		}

		index = (index + direction + count) % count;
		_furColor = (_furColor & ~(0xFFu << shift)) | ((std::uint32_t)variants[index] << shift);
		PreferencesCache::PlayerFurColors[_playerIndex] = _furColor;
		_isDirty = true;
	}
}