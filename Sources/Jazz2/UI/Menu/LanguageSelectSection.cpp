#include "LanguageSelectSection.h"
#include "../../PreferencesCache.h"

#include <Containers/StringConcatenable.h>
#include <Containers/StringUtils.h>
#include <Core/I18n.h>

namespace Jazz2::UI::Menu
{
	// Applies the chosen language and recreates the menu (or leaves the section on failure)
	static void ApplyLanguage(IMenuContainer* root, const String& fileName, bool isCustom)
	{
		bool success = false;
		if (!fileName.empty()) {
			// Custom translations are read, not mapped, so translators can overwrite them while the game runs
			if (I18n::Get().LoadFromFile(fileName, isCustom ? I18n::LoadMode::ReadIntoMemory : I18n::LoadMode::MapIfPossible)) {
				auto language = fs::GetFileNameWithoutExtension(fileName);
				std::memcpy(PreferencesCache::Language, language.data(), language.size());
				std::memset(PreferencesCache::Language + language.size(), 0, sizeof(PreferencesCache::Language) - language.size());
				success = true;
			}
		} else {
			I18n::Get().Unload();
			std::memset(PreferencesCache::Language, 0, sizeof(PreferencesCache::Language));
			success = true;
		}

		if (success) {
			PreferencesCache::Save();
			// This recreates the whole menu (destroying this section), so it must be the last thing done
			root->ApplyPreferencesChanges(ChangedPreferencesType::Language);
		} else {
			root->LeaveSection();
		}
	}

	void LanguageSelectSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		if (_content != nullptr) {
			return;
		}

		// TRANSLATORS: Header of Options > Gameplay > Language section
		SetTitle(_("Language"));

		auto& resolver = ContentResolver::Get();
		auto list = std::make_unique<ScrollView>();

		// Default (built-in English)
		list->Add<ListItem>("English \f[c:#707070]· en"_s, [root]() { ApplyLanguage(root, {}, false); });

		std::int32_t selectedIndex = 0;
		std::int32_t nextIndex = 1;
		HashMap<String, bool> foundLanguages;

		auto addLanguage = [&](StringView languageFile, bool isCustom) {
			if (fs::GetExtension(languageFile) != "mo"_s) {
				return;
			}
			String language = fs::GetFileNameWithoutExtension(languageFile);
			StringUtils::lowercaseInPlace(language);
			if (language.empty() || language.size() >= sizeof(PreferencesCache::Language)) {
				return;
			}
			// Add each language only once (user content and cache directories take precedence over content)
			if (!foundLanguages.try_emplace(language, true).second) {
				return;
			}

			String displayName = isCustom
				? String{I18n::GetLanguageName(language) + " \f[c:#707070]· "_s + language + "⁺"_s}
				: String{I18n::GetLanguageName(language) + " \f[c:#707070]· "_s + language};
			// The saved name keeps the case of its file ("pt_BR"), the one here is lowercase
			if (StringUtils::equalsIgnoreCase(language, StringView(PreferencesCache::Language))) {
				selectedIndex = nextIndex;
			}

			String fileName = languageFile;
			list->Add<ListItem>(displayName, [root, fileName, isCustom]() { ApplyLanguage(root, fileName, isCustom); });
			nextIndex++;
		};

		// Search first user "Content/Translations/", then "Cache/Translations/" and "Content/Translations/"
		StringView userContentPath = resolver.GetUserContentPath();
		if (!userContentPath.empty()) {
			for (auto item : fs::Directory(fs::CombinePath(userContentPath, "Translations"_s), fs::EnumerationOptions::SkipDirectories)) {
				addLanguage(item, true);
			}
		}
		for (auto item : fs::Directory(fs::CombinePath(resolver.GetCachePath(), "Translations"_s), fs::EnumerationOptions::SkipDirectories)) {
			addLanguage(item, true);
		}
		for (auto item : fs::Directory(fs::CombinePath(resolver.GetContentPath(), "Translations"_s), fs::EnumerationOptions::SkipDirectories)) {
			addLanguage(item, false);
		}

		list->SetSelectedIndex(selectedIndex);
		SetContent(Death::move(list));
	}
}
