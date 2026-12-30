#include "GameplayOptionsSection.h"
#include "InGameMenu.h"
#include "GameplayEnhancementsSection.h"
#include "LanguageSelectSection.h"
#include "RefreshCacheSection.h"
#include "MenuResources.h"
#include "../Font.h"
#include "../../Input/RgbLights.h"
#include "../../PreferencesCache.h"
#include "../../ContentResolver.h"

#include <Core/I18n.h>

#include <cmath>

using namespace Jazz2::UI::Menu::Resources;

namespace Jazz2::UI::Menu
{
	GameplayOptionsSection::~GameplayOptionsSection()
	{
		if (_isDirty) {
			_isDirty = false;
			PreferencesCache::Save();
		}
	}

	void GameplayOptionsSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		if (_content != nullptr) {
			return;
		}

		bool isInGame = (runtime_cast<InGameMenu>(root) != nullptr);

		// TRANSLATORS: Header of Options > Gameplay section
		SetTitle(_("Gameplay"));

		auto list = std::make_unique<ScrollView>();

		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ListItem>(_("Enhancements"), [root]() { root->SwitchToSection<GameplayEnhancementsSection>(); });
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ListItem>(_("Language"), [root]() { root->SwitchToSection<LanguageSelectSection>(); });

#if defined(WITH_ANGELSCRIPT)
		// Uses a custom value drawer to show the UAC icon next to "Enabled" (it allows running unsigned scripts)
		// TRANSLATORS: Menu item in Options > Gameplay section
		auto* scripting = list->Add<CustomValueItem>(_("Scripting"));
		scripting->ReadOnly = isInGame;
		scripting->OnChange = [this](std::int32_t) { PreferencesCache::AllowUnsignedScripts = !PreferencesCache::AllowUnsignedScripts; _isDirty = true; };
		scripting->DrawValue = [](IMenuContainer* r, float centerX, float y, std::int32_t& charOffset, bool selected, bool readOnly) {
			Colorf valueColor = (selected ? Colorf(0.46f, 0.46f, 0.46f, readOnly ? 0.36f : 0.5f) : (readOnly ? Font::TransparentDefaultColor : Font::DefaultColor));
			if (PreferencesCache::AllowUnsignedScripts) {
				// TRANSLATORS: Option for on/off items in Options > Gameplay section
				r->DrawStringShadow(_("Enabled"), charOffset, centerX + 12.0f, y, IMenuContainer::FontLayer - 10, Alignment::Center, valueColor, 0.8f);
				Vector2f textSize = r->MeasureString(_("Enabled"), 0.8f);
				r->DrawElement(Uac, 0, std::ceil(centerX - textSize.X * 0.5f - 6.0f), y - 1.0f, IMenuContainer::MainLayer + 10,
					Alignment::Center, (readOnly ? Colorf(1.0f, 1.0f, 1.0f, 0.5f) : Colorf::White));
			} else {
				// TRANSLATORS: Option for on/off items in Options > Gameplay section
				r->DrawStringShadow(_("Disabled"), charOffset, centerX, y, IMenuContainer::FontLayer - 10, Alignment::Center, valueColor, 0.8f);
			}
		};
#endif
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ChoiceItem>(_("Continuous Jump"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay section
			[]() -> StringView { return (PreferencesCache::EnableContinuousJump ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) { PreferencesCache::EnableContinuousJump = !PreferencesCache::EnableContinuousJump; _isDirty = true; });
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ChoiceItem>(_("Switch To New Weapon"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay section
			[]() -> StringView { return (PreferencesCache::SwitchToNewWeapon ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) { PreferencesCache::SwitchToNewWeapon = !PreferencesCache::SwitchToNewWeapon; _isDirty = true; });
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ChoiceItem>(_("Ammo Limit"),
			[]() -> StringView { return (PreferencesCache::ExtendedAmmoLimit ? "999"_s : "99"_s); },
			[this](std::int32_t) { PreferencesCache::ExtendedAmmoLimit = !PreferencesCache::ExtendedAmmoLimit; _isDirty = true; });
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ChoiceItem>(_("Show Minimap"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay section
			[]() -> StringView { return (PreferencesCache::ShowMinimap ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) { PreferencesCache::ShowMinimap = !PreferencesCache::ShowMinimap; _isDirty = true; });
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ChoiceItem>(_("Allow Cheats"),
			// TRANSLATORS: Option for Allow Cheats item in Options > Gameplay section
			[]() -> StringView { return (PreferencesCache::AllowCheats ? _("Yes") : _("No")); },
			[this](std::int32_t) { PreferencesCache::AllowCheats = !PreferencesCache::AllowCheats; _isDirty = true; },
			isInGame);
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ChoiceItem>(_("Overwrite Episode Completion"),
			[]() -> StringView {
				return (PreferencesCache::OverwriteEpisodeEnd == EpisodeEndOverwriteMode::NoCheatsOnly
					// TRANSLATORS: Option for Overwrite Episode Completion item in Options > Gameplay section, only if the episode was completed without cheats
					? _("No Cheats Only")
					: (PreferencesCache::OverwriteEpisodeEnd == EpisodeEndOverwriteMode::HigherScoreOnly
						// TRANSLATORS: Option for Overwrite Episode Completion item in Options > Gameplay section, only if the new score is higher
						? _("Higher Score Only")
						// TRANSLATORS: Option for Overwrite Episode Completion item in Options > Gameplay section
						: _("Always")));
			},
			[this](std::int32_t direction) {
				// 3 contiguous values; Left/Right step backward/forward with wraparound
				PreferencesCache::OverwriteEpisodeEnd = (EpisodeEndOverwriteMode)(((std::int32_t)PreferencesCache::OverwriteEpisodeEnd + direction + 3) % 3);
				_isDirty = true;
			},
			isInGame);

#if defined(NCINE_HAS_RGB_LIGHTS)
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ChoiceItem>(_("Razer Chroma™"),
			// TRANSLATORS: Option for on/off items in Options > Gameplay section
			[]() -> StringView { return (PreferencesCache::EnableRgbLights ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) {
				PreferencesCache::EnableRgbLights = !PreferencesCache::EnableRgbLights;
				if (!PreferencesCache::EnableRgbLights) {
					RgbLights::Get().Clear();
				}
				_isDirty = true;
			});
#endif
#if defined(NCINE_HAS_LOG_FILE) && !defined(DEATH_TRACE_LOG_PATH)
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ChoiceItem>(_("Logging to File"),
			[]() -> StringView {
				if (PreferencesCache::IsLogFileOverridden()) {
					// TRANSLATORS: Option for Logging to File item in Options > Gameplay section, when "/log" or "/log:file" is passed to the game
					return _("Overridden by command line");
				}
				if (PreferencesCache::IsLogFileRestartPending()) {
					return (PreferencesCache::EnableLogFile
						// TRANSLATORS: Option for Logging to File item in Options > Gameplay section, the change requires the game to be restarted
						? _("Enabled after restart")
						// TRANSLATORS: Option for Logging to File item in Options > Gameplay section, the change requires the game to be restarted
						: _("Disabled after restart"));
				}
				// TRANSLATORS: Option for on/off items in Options > Gameplay section
				return (PreferencesCache::EnableLogFile ? _("Enabled") : _("Disabled"));
			},
			[this](std::int32_t) { PreferencesCache::EnableLogFile = !PreferencesCache::EnableLogFile; _isDirty = true; },
			PreferencesCache::IsLogFileOverridden());
#endif
#if defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_WINDOWS) || defined(DEATH_TARGET_UNIX)
		// TRANSLATORS: Menu item in Options > Gameplay section
		list->Add<ListItem>(_("Browse \"Source\" Directory"), []() {
			auto& resolver = ContentResolver::Get();
			String sourcePath = fs::GetAbsolutePath(resolver.GetSourcePath());
			if (sourcePath.empty()) {
				sourcePath = resolver.GetSourcePath();
			}
			fs::CreateDirectories(sourcePath);
			fs::LaunchDirectoryAsync(sourcePath);
		});
#endif
#if defined(NCINE_HAS_WRITABLE_CACHE)
		// A prepared content tree is loaded as it is, so there is no cache of converted files to refresh
		if (!isInGame && !ContentResolver::Get().IsContentPrebaked()) {
			// TRANSLATORS: Menu item in Options > Gameplay section
			list->Add<ListItem>(_("Refresh Cache"), [root]() { root->SwitchToSection<RefreshCacheSection>(); });
		}
#endif

		SetContent(Death::move(list));
	}
}
