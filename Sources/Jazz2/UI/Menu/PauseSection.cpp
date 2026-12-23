#include "PauseSection.h"
#include "OptionsSection.h"
#include "InGameMenu.h"
#include "Tweening.h"
#if defined(WITH_MULTIPLAYER)
#	include "ScoreboardSection.h"
#endif

#include <Core/I18n.h>
#include <Utf8.h>

namespace Jazz2::UI::Menu
{
	PauseSection::PauseSection()
		: _selectedIndex(0), _animation(0.0f)
	{
	}

	namespace
	{
		// Minimum vertical travel (in view pixels) for a touch drag to count as a swipe rather than a tap
		constexpr float SwipeThreshold = 50.0f;
	}

	void PauseSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

#if defined(WITH_MULTIPLAYER)
		bool isLocalSession = true, isSpectating = false, isSpectateAvailable = false;
		if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
			isLocalSession = inGameMenu->IsLocalSession();
			isSpectating = inGameMenu->IsSpectating();
			isSpectateAvailable = inGameMenu->IsSpectateAvailable();
		}
#endif

		_items.clear();

		// TRANSLATORS: Menu item in pause menu
		_items.emplace_back(Item::Resume, _("Resume"));

#if defined(WITH_EDITOR)
		// A level played from the editor goes back there instead of being saved, right after resuming it
		auto editorMenu = runtime_cast<InGameMenu>(_root);
		bool isEditorPlayTest = (editorMenu != nullptr && editorMenu->IsEditorPlayTest());
		if (isEditorPlayTest) {
			// TRANSLATORS: Menu item in pause menu of a level played from the level editor
			_items.emplace_back(Item::BackToEditor, _("Back to Editor"));
		}
#endif

#if defined(WITH_MULTIPLAYER)
		if (!isLocalSession) {
			if (isSpectating) {
				// Leaving spectate returns to the lobby so the player can pick a (possibly different) character
				// TRANSLATORS: Menu item in pause menu
				_items.emplace_back(Item::ChangeCharacter, _("Join Game"));
			} else if (isSpectateAvailable) {
				// TRANSLATORS: Menu item in pause menu
				_items.emplace_back(Item::Spectate, _("Spectate"));
			} else {
				// Spectate is disabled by the server; offer returning to the lobby to change character instead
				// TRANSLATORS: Menu item in pause menu
				_items.emplace_back(Item::ChangeCharacter, _("Change Character"));
			}

#	if defined(WITH_ADMIN_PANEL)
			// Only for those who can use it, nobody else should know about it
			auto adminMenu = runtime_cast<InGameMenu>(_root);
			if (adminMenu != nullptr && adminMenu->CanOpenAdministration()) {
				// TRANSLATORS: Menu item in pause menu, only for admins of a multiplayer server
				_items.emplace_back(Item::Administration, _("Server Administration"));
			}
#	endif
		}
#endif

		// TRANSLATORS: Menu item in pause menu
		_items.emplace_back(Item::Options, _("Options"));

#if defined(WITH_EDITOR)
		if (isEditorPlayTest) {
			// TRANSLATORS: Menu item in pause menu of a level played from the level editor
			_items.emplace_back(Item::ExitEditor, _("Exit Editor"));
			_animation = 0.0f;
			_touchStart = Vector2f::Zero;
			_touchLast = Vector2f::Zero;
			return;
		}
#endif

#if defined(WITH_MULTIPLAYER)
		// TRANSLATORS: Menu item in pause menu
		_items.emplace_back(Item::Exit, isLocalSession ? _("Save & Exit") : _("Disconnect & Exit"));
#else
		// TRANSLATORS: Menu item in pause menu
		_items.emplace_back(Item::Exit, _("Save & Exit"));
#endif

		_animation = 0.0f;
		_touchStart = Vector2f::Zero;
		_touchLast = Vector2f::Zero;
	}

	void PauseSection::OnUpdate(float timeMult)
	{
		if (_animation < 1.0f) {
			_animation = std::min(_animation + timeMult * 0.02f, 1.0f);
		}

		bool navUp, navDown, navSound;
		UpdateNavigation(timeMult, navUp, navDown, navSound);

		if (_root->ActionHit(PlayerAction::Fire)) {
			ExecuteSelected();
		} else if (_root->ActionHit(PlayerAction::Menu)) {
			if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
				inGameMenu->ResumeGame();
			}
		} else if (navUp) {
#if defined(WITH_MULTIPLAYER)
			// In multiplayer, pressing Up while on the first (Resume) item opens the scoreboard
			if (_selectedIndex == 0) {
				if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
					if (!inGameMenu->IsLocalSession()) {
						_root->PlaySfx("MenuSelect"_s, 0.5f);
						_root->SwitchToSection<ScoreboardSection>();
						return;
					}
				}
			}
#endif
			if (navSound) _root->PlaySfx("MenuSelect"_s, 0.5f);
			_animation = 0.0f;
			if (_selectedIndex > 0) {
				_selectedIndex--;
			} else {
				_selectedIndex = (std::int32_t)_items.size() - 1;
			}
		} else if (navDown) {
			if (navSound) _root->PlaySfx("MenuSelect"_s, 0.5f);
			_animation = 0.0f;
			if (_selectedIndex < (std::int32_t)_items.size() - 1) {
				_selectedIndex++;
			} else {
				_selectedIndex = 0;
			}
		}
	}

	void PauseSection::OnDraw(Canvas* canvas)
	{
		Recti contentBounds = _root->GetContentBounds();
		Vector2f center = Vector2f(contentBounds.X + contentBounds.W * 0.5f, contentBounds.Y + contentBounds.H * 0.36f * (1.0f - 0.1f * (std::int32_t)_items.size()));
		std::int32_t charOffset = 0;

		for (int32_t i = 0; i < (std::int32_t)_items.size(); i++) {
			_items[i].TouchY = center.Y;

			if (_selectedIndex == i) {
				float size = 0.5f + Easing::OutElastic(_animation) * 0.6f;

				_root->DrawStringGlow(_items[i].Name, charOffset, center.X, center.Y, IMenuContainer::FontLayer + 10,
					Alignment::Center, Font::RandomColor, size, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);
			} else {
				_root->DrawStringShadow(_items[i].Name, charOffset, center.X, center.Y, IMenuContainer::FontLayer,
					Alignment::Center, Font::DefaultColor, 0.9f);
			}

			center.Y += (contentBounds.H >= 250 ? 34.0f : 26.0f) + 36.0f * (1.0f - 0.18f * (std::int32_t)_items.size());
		}
	}

	void PauseSection::OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize)
	{
		switch (event.Type) {
			case TouchEventType::Down: {
				std::int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
				if (pointerIndex != -1) {
					// X is kept normalized (for the centered-column hit test), Y in view pixels (for swipe distance)
					_touchStart = Vector2f(event.Pointers[pointerIndex].X, event.Pointers[pointerIndex].Y * (float)viewSize.Y);
					_touchLast = _touchStart;
				}
				break;
			}
			case TouchEventType::Move: {
				if (_touchStart != Vector2f::Zero) {
					std::int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
					if (pointerIndex != -1) {
						_touchLast = Vector2f(event.Pointers[pointerIndex].X, event.Pointers[pointerIndex].Y * (float)viewSize.Y);
					}
				}
				break;
			}
			case TouchEventType::Up: {
				if (_touchStart == Vector2f::Zero) {
					break;
				}
				Vector2f start = _touchStart;
				Vector2f last = _touchLast;
				_touchStart = Vector2f::Zero;

				float deltaY = last.Y - start.Y;	// View pixels; positive = downward

#if defined(WITH_MULTIPLAYER)
				// A downward swipe opens the scoreboard (multiplayer, non-local) - the mirror of the swipe-up that
				// closes it, and of the Up-on-Resume keyboard shortcut
				if (deltaY > SwipeThreshold && std::abs(last.X - start.X) < 0.3f) {
					if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
						if (!inGameMenu->IsLocalSession()) {
							_root->PlaySfx("MenuSelect"_s, 0.5f);
							_root->SwitchToSection<ScoreboardSection>();
							return;
						}
					}
				}
#endif

				// A near-stationary touch is a tap: select the item under it, or execute it if already selected
				if (std::abs(deltaY) < 16.0f) {
					float x = start.X;
					float y = start.Y;
					for (std::int32_t i = 0; i < (std::int32_t)_items.size(); i++) {
						if (std::abs(x - 0.5f) < 0.22f && std::abs(y - _items[i].TouchY) < 22.0f) {
							if (_selectedIndex == i) {
								ExecuteSelected();
							} else {
								_root->PlaySfx("MenuSelect"_s, 0.5f);
								_animation = 0.0f;
								_selectedIndex = i;
							}
							break;
						}
					}
				}
				break;
			}
		}
	}

	void PauseSection::ExecuteSelected()
	{
		switch (_items[_selectedIndex].Type) {
			case Item::Resume: {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
				if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
					inGameMenu->ResumeGame();
				}
				break;
			}
#if defined(WITH_MULTIPLAYER)
			case Item::Spectate: {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
				if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
					inGameMenu->EnterSpectate();
				}
				break;
			}
			case Item::ChangeCharacter: {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
				if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
					inGameMenu->ShowCharacterSelect();
				}
				break;
			}
#endif
#if defined(WITH_ADMIN_PANEL)
			case Item::Administration: {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
				if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
					inGameMenu->OpenAdministration();
				}
				break;
			}
#endif
			case Item::Options: {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
				_root->SwitchToSection<OptionsSection>();
				break;
			}
#if defined(WITH_EDITOR)
			case Item::BackToEditor: {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
				if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
					inGameMenu->GoToMainMenu();
				}
				break;
			}
			case Item::ExitEditor: {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
				if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
					inGameMenu->ExitEditor();
				}
				break;
			}
#endif
			case Item::Exit: {
				_root->PlaySfx("MenuSelect"_s, 0.6f);
				if (auto inGameMenu = runtime_cast<InGameMenu>(_root)) {
					inGameMenu->GoToMainMenu();
				}
				break;
			}
		}
	}
}