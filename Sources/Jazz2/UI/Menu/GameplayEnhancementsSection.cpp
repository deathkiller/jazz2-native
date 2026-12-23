#include "GameplayEnhancementsSection.h"
#include "InGameMenu.h"
#include "../../PreferencesCache.h"

#include "../../../nCine/Graphics/RHI/RhiFwd.h"

#include <Core/I18n.h>
#include <Utf8.h>

#include <algorithm>

namespace Jazz2::UI::Menu
{
	// Standard divider line insets (matching WidgetSection)
	static constexpr std::int32_t TopLine = 31;
	static constexpr std::int32_t BottomLine = 42;
	// Intro panel slides the frame down by this much and reveals the header text
	static constexpr float IntroOffset = 28.0f;
	// Extra arrow spacing so the `<` `>` arrows clear the wider values (e.g., "Enabled With Ammo Count")
	static constexpr float WideArrowSpacing = 40.0f;

	GameplayEnhancementsSection::~GameplayEnhancementsSection()
	{
		if (_isDirty) {
			_isDirty = false;
			PreferencesCache::Save();
		}
	}

	Recti GameplayEnhancementsSection::GetClipRectangle(const Recti& contentBounds)
	{
		std::int32_t topLine = TopLine + (std::int32_t)IntroOffset;
		return Recti(contentBounds.X, contentBounds.Y + topLine - 1, contentBounds.W, contentBounds.H - topLine - BottomLine + 2);
	}

	void GameplayEnhancementsSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		if (_content != nullptr) {
			return;
		}

		bool reforgedGameplayReadOnly = false;
		bool ledgeClimbReadOnly = false;
		if (auto* inGameMenu = runtime_cast<InGameMenu>(root)) {
			reforgedGameplayReadOnly = true;
			ledgeClimbReadOnly = !inGameMenu->IsLocalSession();
		}

		auto list = std::make_unique<ScrollView>();

		// TRANSLATORS: Menu item in Options > Gameplay > Enhancements section
		list->Add<ChoiceItem>(_("Reforged Gameplay"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay > Enhancements section
			[]() -> StringView { return (PreferencesCache::EnableReforgedGameplay ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) { PreferencesCache::EnableReforgedGameplay = !PreferencesCache::EnableReforgedGameplay; _isDirty = true; },
			reforgedGameplayReadOnly)->ArrowSpacing = WideArrowSpacing;
		// TRANSLATORS: Menu item in Options > Gameplay > Enhancements section
		list->Add<ChoiceItem>(_("Reforged Camera"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay > Enhancements section
			[]() -> StringView { return (PreferencesCache::EnableReforgedCamera ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) { PreferencesCache::EnableReforgedCamera = !PreferencesCache::EnableReforgedCamera; _isDirty = true; })->ArrowSpacing = WideArrowSpacing;
		// TRANSLATORS: Menu item in Options > Gameplay > Enhancements section
		list->Add<ChoiceItem>(_("Reforged HUD"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay > Enhancements section
			[]() -> StringView { return (PreferencesCache::EnableReforgedHUD ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) { PreferencesCache::EnableReforgedHUD = !PreferencesCache::EnableReforgedHUD; _isDirty = true; })->ArrowSpacing = WideArrowSpacing;
		// TRANSLATORS: Menu item in Options > Gameplay > Enhancements section
		list->Add<ChoiceItem>(_("Reforged Main Menu"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay > Enhancements section
			[]() -> StringView { return (PreferencesCache::EnableReforgedMainMenu ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) {
				PreferencesCache::EnableReforgedMainMenu = !PreferencesCache::EnableReforgedMainMenu;
				_root->ApplyPreferencesChanges(ChangedPreferencesType::MainMenu);
				_isDirty = true;
			})->ArrowSpacing = WideArrowSpacing;
#if defined(RHI_CAP_SHADERS) && defined(RHI_CAP_FRAMEBUFFERS)
		// Procedural effects of weapons and explosions, drawn only by backends with programmable shaders (see Effects::EffectSystem)
		// TRANSLATORS: Menu item in Options > Gameplay > Enhancements section
		list->Add<ChoiceItem>(_("Volumetric Effects"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay > Enhancements section
			[]() -> StringView { return (PreferencesCache::VolumetricEffects ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) { PreferencesCache::VolumetricEffects = !PreferencesCache::VolumetricEffects; _isDirty = true; })->ArrowSpacing = WideArrowSpacing;
#endif
		// TRANSLATORS: Menu item in Options > Gameplay > Enhancements section
		list->Add<ChoiceItem>(_("Ledge Climbing"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay > Enhancements section
			[]() -> StringView { return (PreferencesCache::EnableLedgeClimb ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) { PreferencesCache::EnableLedgeClimb = !PreferencesCache::EnableLedgeClimb; _isDirty = true; },
			ledgeClimbReadOnly)->ArrowSpacing = WideArrowSpacing;
		// TRANSLATORS: Menu item in Options > Gameplay > Enhancements section
		list->Add<ChoiceItem>(_("Weapon Wheel"),
			[]() -> StringView {
				return (PreferencesCache::WeaponWheel == WeaponWheelStyle::EnabledWithAmmoCount
					// TRANSLATORS: Option for Weapon Wheel item in Options > Gameplay > Enhancements section
					? _("Enabled With Ammo Count")
					// TRANSLATORS: Option for on/off items in Options > Gameplay > Enhancements section
					: (PreferencesCache::WeaponWheel == WeaponWheelStyle::Enabled ? _("Enabled") : _("Disabled")));
			},
			[this](std::int32_t direction) {
				// 3 contiguous values (Disabled/Enabled/EnabledWithAmmoCount); Left/Right step backward/forward with wraparound
				PreferencesCache::WeaponWheel = (WeaponWheelStyle)(((std::int32_t)PreferencesCache::WeaponWheel + direction + 3) % 3);
				_isDirty = true;
			})->ArrowSpacing = WideArrowSpacing;
		// TRANSLATORS: Menu item in Options > Gameplay > Enhancements section (weapon wheel shows also weapons the player doesn't have)
		list->Add<ChoiceItem>(_("Show All Weapon Wheel Slots"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay > Enhancements section
			[]() -> StringView { return (PreferencesCache::ShowAllWeaponWheelSlots ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) { PreferencesCache::ShowAllWeaponWheelSlots = !PreferencesCache::ShowAllWeaponWheelSlots; _isDirty = true; })->ArrowSpacing = WideArrowSpacing;

		SetContent(Death::move(list));
	}

	void GameplayEnhancementsSection::OnUpdate(float timeMult)
	{
		// Advance the intro animation first; the base update may leave the section (back button), after which no
		// member must be touched
		if (_transition < 1.0f) {
			_transition = std::min(_transition + timeMult * 0.14f, 1.0f);
		}

		WidgetSection::OnUpdate(timeMult);
	}

	void GameplayEnhancementsSection::OnDraw(Canvas* canvas)
	{
		Recti contentBounds = _root->GetContentBounds();
		float centerX = contentBounds.X + contentBounds.W * 0.5f;
		float topLine = contentBounds.Y + TopLine + IntroOffset * Easing::OutCubic(_transition);
		float bottomLine = contentBounds.Y + contentBounds.H - BottomLine;

		_root->DrawMenuFrame(centerX, topLine, bottomLine);

		std::int32_t charOffset = 0;
		// TRANSLATORS: Header of Options > Gameplay > Enhancements section
		_root->DrawMenuTitle(charOffset, _("Enhancements"), centerX, contentBounds.Y + TopLine);

		// TRANSLATORS: Header in Options > Gameplay > Enhancements section
		_root->DrawStringShadow(_("You can enable enhancements that were added to this remake."), charOffset, centerX, topLine - 15.0f - 4.0f, IMenuContainer::FontLayer - 2,
			Alignment::Center, Colorf(0.46f, 0.46f, 0.46f, 0.2f + 0.3f * _transition), 0.76f, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);
	}
}
