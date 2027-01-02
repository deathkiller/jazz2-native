#include "UserProfileOptionsSection.h"
#include "CharacterColorsSection.h"
#include "EditCharacterColorsSection.h"
#include "InGameMenu.h"
#include "MenuResources.h"
#include "../Font.h"
#include "../DiscordRpcClient.h"
#include "../../PreferencesCache.h"

#include "../../../nCine/Application.h"

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>

#if defined(DEATH_TARGET_ANDROID)
#	include "../../../nCine/Backends/Android/AndroidApplication.h"
#	include "../../../nCine/Backends/Android/AndroidJniHelper.h"
#endif

#include <algorithm>

using namespace Jazz2::UI::Menu::Resources;

namespace Jazz2::UI::Menu
{
	UserProfileOptionsSection::UserProfileOptionsSection()
		: _isDirty(false), _nameInput(nullptr)
#if defined(WITH_MULTIPLAYER)
			, _uniqueIdItem(nullptr)
#endif
#if defined(DEATH_TARGET_ANDROID)
			, _recalcVisibleBoundsTimeLeft(30.0f)
#endif
	{
		_localPlayerName = PreferencesCache::PlayerName;
		if (_localPlayerName.empty()) {
			_localPlayerName = theApplication().GetUserName();
			if (_localPlayerName.empty()) {
				_localPlayerName = "Unknown"_s;
			}
		}

#if defined(DEATH_TARGET_ANDROID)
		auto androidId = Backends::AndroidJniWrap_Secure::GetAndroidId();
		if (!androidId.empty()) {
			_deviceId = "A:"_s + androidId;
		}

		_currentVisibleBounds = Backends::AndroidJniWrap_Activity::GetVisibleBounds();
		_initialVisibleSize.X = _currentVisibleBounds.W;
		_initialVisibleSize.Y = _currentVisibleBounds.H;
#endif
	}

	UserProfileOptionsSection::~UserProfileOptionsSection()
	{
		if (_isDirty) {
			_isDirty = false;
			PreferencesCache::PlayerName = Death::move(_localPlayerName);
			PreferencesCache::Save();
		}
	}

	void UserProfileOptionsSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		if (_content != nullptr) {
			return;
		}

		bool isInGame = (runtime_cast<InGameMenu>(root) != nullptr);

		// TRANSLATORS: Header of Options > User Profile section
		SetTitle(_("User Profile"));

		auto list = std::make_unique<ScrollView>();

#if (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)) || defined(DEATH_TARGET_UNIX)
		// TRANSLATORS: Menu item in Options > User Profile section
		auto* discordItem = list->Add<ChoiceItem>(_("Discord Integration"),
			// TRANSLATORS: Option for on/off items in Options > User Profile section
			[]() -> StringView { return (PreferencesCache::EnableDiscordIntegration ? _("Enabled") : _("Disabled")); },
			[this](std::int32_t) {
				PreferencesCache::EnableDiscordIntegration = !PreferencesCache::EnableDiscordIntegration;
				if (PreferencesCache::EnableDiscordIntegration) {
					DiscordRpcClient::Get().Connect("591586859960762378"_s);
				} else {
					DiscordRpcClient::Get().Disconnect();
				}
				_isDirty = true;
			}, isInGame);
		discordItem->Height = 60.0f;
#endif

		// TRANSLATORS: Menu item in Options > User Profile section
		auto* nameInput = list->Add<TextInput>(_("Player Name"), MaxPlayerNameLength);
		nameInput->ReadOnly = isInGame;
		nameInput->Icon = ""_s;
		nameInput->Value = [this]() -> String {
#if (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)) || defined(DEATH_TARGET_UNIX)
			if (DiscordRpcClient::Get().IsSupported()) {
				String discordUserName = DiscordRpcClient::Get().GetUserDisplayName();
				if (!discordUserName.empty()) {
					return String(discordUserName);
				}
			}
#endif
			return _localPlayerName;
		};
		nameInput->CanEdit = []() -> bool {
#if (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)) || defined(DEATH_TARGET_UNIX)
			if (DiscordRpcClient::Get().IsSupported() && !DiscordRpcClient::Get().GetUserDisplayName().empty()) {
				return false;
			}
#endif
			return true;
		};
		nameInput->ShowIcon = []() -> bool {
#if (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)) || defined(DEATH_TARGET_UNIX)
			return (DiscordRpcClient::Get().IsSupported() && !DiscordRpcClient::Get().GetUserDisplayName().empty());
#else
			return false;
#endif
		};
		nameInput->OnCommit = [this](StringView text) {
			_localPlayerName = text;
			_isDirty = true;
		};
		nameInput->OnEditStateChanged = [this](bool active) {
			if (!active) {
				theApplication().HideScreenKeyboard();
			}
			RecalcLayoutForScreenKeyboard();
		};
		_nameInput = nameInput;

		// TRANSLATORS: Menu item in Options > User Profile section
#if defined(WITH_LOCAL_MULTIPLAYER)
		list->Add<ListItem>(_("Character Colors"), [root]() { root->SwitchToSection<CharacterColorsSection>(); });
#else
		list->Add<ListItem>(_("Character Colors"), [root]() { root->SwitchToSection<EditCharacterColorsSection>(0); });
#endif

#if defined(WITH_MULTIPLAYER)
		// TRANSLATORS: Menu item in Options > User Profile section
		auto* uniqueIdItem = list->Add<CustomValueItem>(_("Unique Player ID"), UniqueIdItemHeight);
		uniqueIdItem->MarginTop = 8.0f;
		uniqueIdItem->OnActivate = [this]() {
			auto& uuid = PreferencesCache::UniquePlayerID;
			char uniquePlayerId[128];
			std::size_t length = formatInto(uniquePlayerId, "{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}",
				uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7], uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);
			if (theApplication().GetInputManager().SetClipboardText({ uniquePlayerId, length })) {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
			}
		};
		uniqueIdItem->DrawValue = [this](IMenuContainer* r, float centerX, float y, std::int32_t& charOffset, bool selected, bool readOnly) {
			auto& uuid = PreferencesCache::UniquePlayerID;
			char uniquePlayerId[128];
			std::size_t length = formatInto(uniquePlayerId, "{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}:{:.2X}{:.2X}",
				uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7], uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);
			Colorf c = (selected ? Colorf(0.46f, 0.46f, 0.46f, 0.5f) : Font::DefaultColor);
			r->DrawStringShadow({ uniquePlayerId, length }, charOffset, centerX, y, IMenuContainer::FontLayer - 10, Alignment::Center, c, 0.8f);
			// The second line is only drawn where HasSecondaryPlayerId() says there is one, because that is
			// what the row reserved the extra line of height for
#	if defined(DEATH_TARGET_ANDROID)
			if (!_deviceId.empty()) {
				r->DrawStringShadow(_deviceId, charOffset, centerX, y + SecondaryIdLineHeight, IMenuContainer::FontLayer - 10, Alignment::Center, c, 0.8f);
			}
#	elif (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)) || defined(DEATH_TARGET_UNIX)
			if (DiscordRpcClient::Get().IsSupported()) {
				std::uint64_t userId = DiscordRpcClient::Get().GetUserId();
				if (userId != 0) {
					char discordId[32];
					std::size_t discordLength = formatInto(discordId, "DC:{:.16}", userId);
					r->DrawStringShadow({ discordId, discordLength }, charOffset, centerX, y + SecondaryIdLineHeight, IMenuContainer::FontLayer - 10, Alignment::Center, c, 0.8f);
				}
			}
#	endif
		};
		_uniqueIdItem = uniqueIdItem;
		RefreshUniqueIdItemHeight();
#endif

		SetContent(Death::move(list));
	}

	void UserProfileOptionsSection::OnUpdate(float timeMult)
	{
		bool wasEditing = (_nameInput != nullptr && _nameInput->IsActive());

#if defined(WITH_MULTIPLAYER)
		RefreshUniqueIdItemHeight();
#endif

		WidgetSection::OnUpdate(timeMult);

		// While editing (and still editing after the base update handled Menu/Fire), handle the editing-only actions
		if (wasEditing && _nameInput != nullptr && _nameInput->IsActive()) {
#if defined(DEATH_TARGET_ANDROID)
			_recalcVisibleBoundsTimeLeft -= timeMult;
			if (_recalcVisibleBoundsTimeLeft <= 0.0f) {
				_recalcVisibleBoundsTimeLeft = 60.0f;
				_currentVisibleBounds = Backends::AndroidJniWrap_Activity::GetVisibleBounds();
			}
#endif
			if (_root->ActionHit(PlayerAction::ChangeWeapon) && theApplication().CanShowScreenKeyboard()) {
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				// Not Application::ToggleScreenKeyboard(): its show side takes no field to seed from and no
				// callback to hand the result to, so a reopen came up empty and then appended what was typed
				// to the name already there
				if (theApplication().IsScreenKeyboardVisible()) {
					theApplication().HideScreenKeyboard();
				} else {
					_nameInput->ShowScreenKeyboard();
				}
				RecalcLayoutForScreenKeyboard();
			} else if (_root->ActionHit(PlayerAction::Run)) {
				_nameInput->Cancel(_root);
			}
		}
	}

	void UserProfileOptionsSection::OnDrawOverlay(Canvas* canvas)
	{
		if (_nameInput != nullptr && _nameInput->IsActive() && theApplication().CanShowScreenKeyboard()) {
			auto contentBounds = _root->GetContentBounds();
			float titleY = contentBounds.Y - MenuLayout::GetTitleOffset(canvas->ViewSize) - 2.0f;

			_root->DrawElement(MenuGlow, 0, 72.0f, titleY - 2.0f, IMenuContainer::MainLayer - 20, Alignment::Center,
				Colorf(1.0f, 1.0f, 1.0f, 0.16f), 4.0f, 8.0f, true, true);

			_root->DrawElement(ShowKeyboard, -1, 72.0f, titleY - 2.0f + 2.0f, IMenuContainer::MainLayer - 10, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.2f));
			_root->DrawElement(ShowKeyboard, -1, 72.0f, titleY - 2.0f, IMenuContainer::MainLayer, Alignment::Center, Colorf::White);

#if defined(DEATH_TARGET_ANDROID)
			if (_currentVisibleBounds.W < _initialVisibleSize.X || _currentVisibleBounds.H < _initialVisibleSize.Y) {
				Vector2i viewSize = _root->GetViewSize();
				if (_currentVisibleBounds.Y * viewSize.Y / _initialVisibleSize.Y < 32.0f) {
					_root->DrawSolid(0.0f, 0.0f, IMenuContainer::MainLayer - 10, Alignment::TopLeft, Vector2f(viewSize.X, viewSize.Y), Colorf(0.0f, 0.0f, 0.0f, 0.6f));

					std::int32_t charOffset = 0;
					_root->DrawStringShadow(_nameInput->GetText(), charOffset, 120.0f, titleY, IMenuContainer::MainLayer,
						Alignment::Left, Colorf(0.62f, 0.44f, 0.34f, 0.5f), 1.0f);

					Vector2f textToCursorSize = _root->MeasureString(_nameInput->GetText().prefix(_nameInput->GetCursor()), 1.0f);
					_root->DrawSolid(120.0f + textToCursorSize.X + 1.0f, titleY - 1.0f, IMenuContainer::MainLayer + 10, Alignment::Left, Vector2f(1.0f, 14.0f),
						Colorf(1.0f, 1.0f, 1.0f, std::clamp(sinApprox(_nameInput->GetCaretAnim() * 0.1f) * 1.4f, 0.0f, 0.8f)), BlendMode::Additive);
				}
			}
#endif
		}
	}

	void UserProfileOptionsSection::OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize)
	{
		if (_nameInput != nullptr && _nameInput->IsActive()) {
			std::int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
			if (pointerIndex != -1) {
				float x = event.Pointers[pointerIndex].X;
				float y = event.Pointers[pointerIndex].Y * (float)viewSize.Y;
				// The top-left corner toggles the on-screen keyboard (matching the icon drawn in OnDrawOverlay)
				bool keyboardCorner = (x < 0.2f && y < 80.0f);

				if (event.Type == TouchEventType::Down) {
					if (keyboardCorner && theApplication().CanShowScreenKeyboard()) {
						_root->PlaySfx("MenuSelect"_s, 0.5f);
						_nameInput->ShowScreenKeyboard();
						RecalcLayoutForScreenKeyboard();
					}
				} else if (event.Type == TouchEventType::Up && !keyboardCorner) {
					// A tap finishes editing - the touch equivalent of Enter/Escape, since taps are otherwise swallowed
					// below. The top bar cancels (discards, like the back action); a tap on the field/list area commits
					// the typed name. An empty field can't be committed, so it cancels too.
					if (y < 80.0f || _nameInput->GetText().empty()) {
						_nameInput->Cancel(_root);
					} else {
						_nameInput->Commit(_root);
					}
				}
			}
			// Don't let taps change the selection while editing the name
			return;
		}

		WidgetSection::OnTouchEvent(event, viewSize);
	}

	void UserProfileOptionsSection::OnBackPressed()
	{
		if (_nameInput != nullptr && _nameInput->IsActive()) {
			_nameInput->Cancel(_root);
			return;
		}

		WidgetSection::OnBackPressed();
	}

	void UserProfileOptionsSection::RecalcLayoutForScreenKeyboard()
	{
#if defined(DEATH_TARGET_ANDROID)
		_currentVisibleBounds = Backends::AndroidJniWrap_Activity::GetVisibleBounds();

		if (_recalcVisibleBoundsTimeLeft > 30.0f) {
			_recalcVisibleBoundsTimeLeft = 30.0f;
		}
#endif
	}

#if defined(WITH_MULTIPLAYER)
	bool UserProfileOptionsSection::HasSecondaryPlayerId() const
	{
#	if defined(DEATH_TARGET_ANDROID)
		return !_deviceId.empty();
#	elif (defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_WINDOWS_RT)) || defined(DEATH_TARGET_UNIX)
		return (DiscordRpcClient::Get().IsSupported() && DiscordRpcClient::Get().GetUserId() != 0);
#	else
		return false;
#	endif
	}

	void UserProfileOptionsSection::RefreshUniqueIdItemHeight()
	{
		if (_uniqueIdItem == nullptr) {
			return;
		}

		// Whether the second identifier is there can change while the section is open - Discord connects
		// asynchronously, and the option above this row turns it on and off - so the height is refreshed
		// every frame instead of being decided once. The scroll view reads GetHeight() back on each draw,
		// which is also what its content height and scroll range are computed from, so the taller row is
		// scrollable to at once.
		_uniqueIdItem->Height = (HasSecondaryPlayerId() ? UniqueIdItemHeight + SecondaryIdLineHeight : UniqueIdItemHeight);
	}
#endif
}
