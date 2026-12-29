#include "ServerSelectSection.h"

#if defined(WITH_MULTIPLAYER)

#include "StartGameOptionsSection.h"
#include "MainMenu.h"
#include "MenuResources.h"
#include "SimpleMessageSection.h"
#include "../../PreferencesCache.h"
#include "../../Multiplayer/NetworkManagerBase.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/Base/FrameTimer.h"

#if defined(DEATH_TARGET_ANDROID)
#	include "../../../nCine/Backends/Android/AndroidApplication.h"
#	include "../../../nCine/Backends/Android/AndroidJniHelper.h"
#endif

#include <Containers/StringConcatenable.h>
#include <Core/I18n.h>

using namespace Death::IO;
using namespace Jazz2::UI::Menu::Resources;

/** @brief @ref Death::Containers::StringView from @ref NCINE_PROTOCOL_VERSION */
#define NCINE_PROTOCOL_VERSION_s DEATH_PASTE(NCINE_PROTOCOL_VERSION, _s)

namespace Jazz2::UI::Menu
{
	static constexpr std::uint64_t CurrentVersion = parseVersion(NCINE_PROTOCOL_VERSION_s);

	ServerSelectSection::ServerSelectSection()
		: _selectedIndex(0), _animation(0.0f), _y(0.0f), _height(0.0f), _availableHeight(0.0f), _pressedCount(0),
		_touchTime(0.0f), _touchSpeed(0.0f), _noiseCooldown(0.0f), _discovery(std::make_unique<Jazz2::Multiplayer::ServerDiscovery>(this)),
		_touchDirection(0), _transitionTime(0.0f), _shouldStart(false), _isConnecting(false),
#if defined(DEATH_TARGET_PSP)
		_switchingMode(false),
#endif
		_waitForIpInput(false), _keyboardVisible(false), _ipInput(64)
#if defined(DEATH_TARGET_ANDROID)
		, _recalcVisibleBoundsTimeLeft(30.0f)
#endif
	{
#if defined(DEATH_TARGET_ANDROID)
		_currentVisibleBounds = Backends::AndroidJniWrap_Activity::GetVisibleBounds();
		_initialVisibleSize.X = _currentVisibleBounds.W;
		_initialVisibleSize.Y = _currentVisibleBounds.H;
#endif
	}

	ServerSelectSection::~ServerSelectSection()
	{
	}

	void ServerSelectSection::ShowScreenKeyboardForIpInput()
	{
		// A console has no keyboard of its own, so the field can only be filled through the platform's. Where
		// that is a modal editor the callback hands back the whole string and the buffer takes it verbatim;
		// where it feeds keystrokes there is no callback and they arrive through OnTextInput() as usual.
		if (!theApplication().CanShowScreenKeyboard()) {
			return;
		}

		theApplication().ShowScreenKeyboard(_ipInput.GetText(), [this](StringView text) {
			_ipInput.Activate(text);
		});
	}

	Recti ServerSelectSection::GetClipRectangle(const Recti& contentBounds)
	{
		return Recti(contentBounds.X, contentBounds.Y + TopLine - 1, contentBounds.W, contentBounds.H - TopLine - BottomLine + 2);
	}

	void ServerSelectSection::OnShow(IMenuContainer* root)
	{
		MenuSection::OnShow(root);

		_animation = 0.0f;
	}

	void ServerSelectSection::OnUpdate(float timeMult)
	{
		if (_animation < 1.0f) {
			_animation = std::min(_animation + timeMult * 0.016f, 1.0f);
		}

#if defined(DEATH_TARGET_PSP)
		if (_switchingMode) {
			// The second half of ToggleAdhocMode(): the old discovery thread was asked to end and has to be gone
			// before the WLAN changes mode (its sockets and its access point belong to the old one). Waiting
			// for it here would stall the menu for as long as an association or a download takes, so each
			// frame only looks whether it is done; the input is ignored until the new discovery runs.
			if (_discovery == nullptr || _discovery->HasFinished()) {
				if (_discovery != nullptr) {
					_discovery->Stop();
					_discovery = nullptr;
				}
				{
					// Whatever the old discovery found and the list didn't take yet belongs to the old mode
					std::unique_lock<Death::Threading::Spinlock> lock(_pendingServersLock);
					_pendingServers.clear();
				}
				bool adhoc = !Jazz2::Multiplayer::NetworkManagerBase::IsAdhocMode();
				if (!Jazz2::Multiplayer::NetworkManagerBase::SetAdhocMode(adhoc)) {
					LOGW("Cannot switch to {} mode", adhoc ? "ad hoc"_s : "Wi-Fi"_s);
				}
				_discovery = std::make_unique<Jazz2::Multiplayer::ServerDiscovery>(this);
				_switchingMode = false;
			} else if (_root->ActionHit(PlayerAction::Menu)) {
				// Leaving is the one thing that must not wait for the switch: the section's destructor
				// joins the thread, which is what the user asked for by leaving
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				_root->LeaveSection();
			}
			return;
		}
#endif

		ProcessPendingServers();

		if (_touchSpeed > 0.0f) {
			if (_touchStart == Vector2f::Zero && _availableHeight < _height) {
				float y = _y + (_touchSpeed * (std::int32_t)_touchDirection * TouchKineticDivider * timeMult);
				if (y < (_availableHeight - _height) && _touchDirection < 0) {
					y = (_availableHeight - _height);
					_touchDirection = 1;
					_touchSpeed *= TouchKineticDamping;
				} else if (y > 0.0f && _touchDirection > 0) {
					y = 0.0f;
					_touchDirection = -1;
					_touchSpeed *= TouchKineticDamping;
				}
				_y = y;
			}

			_touchSpeed = std::max(_touchSpeed - TouchKineticFriction * TouchKineticDivider * timeMult, 0.0f);
		}

		if (_noiseCooldown > 0.0f) {
			_noiseCooldown -= timeMult;
		}

		if (!_shouldStart) {
			if (_waitForIpInput) {
				_ipInput.Update(timeMult);

#if defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_WIIU)
				// The on-screen keyboard can also be dismissed by the user (or closes on OK on the Wii U), so follow
				// the reported state instead of assuming it stays shown until the game hides it
				_keyboardVisible = theApplication().IsScreenKeyboardVisible();
#endif
#if defined(DEATH_TARGET_ANDROID)
				_recalcVisibleBoundsTimeLeft -= timeMult;
				if (_recalcVisibleBoundsTimeLeft <= 0.0f) {
					_recalcVisibleBoundsTimeLeft = 60.0f;
					_currentVisibleBounds = Backends::AndroidJniWrap_Activity::GetVisibleBounds();
				}
#endif

				// On the Wii U, wiiu-sdl2 gives the GamePad and Wii Remote buttons only to the system keyboard while
				// it is shown (WIIU_JoystickUpdate() returns early when SDL_WiiUSetSWKBDVPAD/KPAD() take them), so
				// pressing A or B on the keyboard does not also trigger the actions below
				if (_root->ActionHit(PlayerAction::ChangeWeapon) && theApplication().CanShowScreenKeyboard()) {
					_root->PlaySfx("MenuSelect"_s, 0.5f);
					if (_keyboardVisible) {
						theApplication().HideScreenKeyboard();
						_keyboardVisible = false;
					} else {
						ShowScreenKeyboardForIpInput();
						_keyboardVisible = true;
					}
					RecalcLayoutForScreenKeyboard();
				} else if (_root->ActionHit(PlayerAction::Menu)) {
					_root->PlaySfx("MenuSelect"_s, 0.5f);
					if (_keyboardVisible) {
						theApplication().HideScreenKeyboard();
						_keyboardVisible = false;
						RecalcLayoutForScreenKeyboard();
					} else {
						_waitForIpInput = false;
						_ipInput.Deactivate();
					}
				} else if (_root->ActionHit(PlayerAction::Fire)) {
					if (!_ipInput.GetText().empty()) {
						_root->PlaySfx("MenuSelect"_s, 0.6f);
						_selectedServer = {};
						_selectedServer.EndpointString = _ipInput.GetText();
						theApplication().HideScreenKeyboard();
						_keyboardVisible = false;
						RecalcLayoutForScreenKeyboard();
						_waitForIpInput = false;
						_ipInput.Deactivate();
						_shouldStart = true;
						_transitionTime = 1.0f;
					}
				}
				return;
			}

#if defined(DEATH_TARGET_PSP)
			if (_root->ActionHit(PlayerAction::Left) || _root->ActionHit(PlayerAction::Right)) {
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				ToggleAdhocMode();
				return;
			}
#endif
			if (_root->ActionHit(PlayerAction::ChangeWeapon)) {
#if defined(DEATH_TARGET_PSP)
				if (Jazz2::Multiplayer::NetworkManagerBase::IsAdhocMode()) {
					// There are no addresses to type in ad hoc mode, the groups in reach are all there is
					return;
				}
#endif
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				_waitForIpInput = true;
				_ipInput.Activate({});
				ShowScreenKeyboardForIpInput();
				return;
			} else if (_root->ActionHit(PlayerAction::Menu)) {
				_root->PlaySfx("MenuSelect"_s, 0.5f);
				_root->LeaveSection();
				return;
			} else if (!_items.empty()) {
				if (_root->ActionHit(PlayerAction::Fire)) {
					ExecuteSelected();
				} else if (_items.size() > 1) {
					if (_root->ActionPressed(PlayerAction::Up)) {
						if (_animation >= 1.0f - (_pressedCount * 0.096f) || _root->ActionHit(PlayerAction::Up)) {
							if (_noiseCooldown <= 0.0f) {
								_noiseCooldown = 10.0f;
								_root->PlaySfx("MenuSelect"_s, 0.5f);
							}
							_animation = 0.0f;

							std::int32_t offset;
							if (_selectedIndex > 0) {
								_selectedIndex--;
								offset = -ItemHeight / 2;
							} else {
								_selectedIndex = (std::int32_t)(_items.size() - 1);
								offset = 0;
							}
							EnsureVisibleSelected(offset);
							_pressedCount = std::min<std::int32_t>(_pressedCount + 6, 10);
						}
					} else if (_root->ActionPressed(PlayerAction::Down)) {
						if (_animation >= 1.0f - (_pressedCount * 0.096f) || _root->ActionHit(PlayerAction::Down)) {
							if (_noiseCooldown <= 0.0f) {
								_noiseCooldown = 10.0f;
								_root->PlaySfx("MenuSelect"_s, 0.5f);
							}
							_animation = 0.0f;

							std::int32_t offset;
							if (_selectedIndex < _items.size() - 1) {
								_selectedIndex++;
								offset = ItemHeight / 2;
							} else {
								_selectedIndex = 0;
								offset = 0;
							}
							EnsureVisibleSelected(offset);
							_pressedCount = std::min<std::int32_t>(_pressedCount + 6, 10);
						}
					} else {
						_pressedCount = 0;
					}
				}

				_touchTime += timeMult;
			}
		} else {
			_transitionTime -= 0.025f * timeMult;
			if (_transitionTime <= 0.0f) {
				OnAfterTransition();
			}
		}
	}

	void ServerSelectSection::OnDraw(Canvas* canvas)
	{
		Recti contentBounds = _root->GetContentBounds();
		float centerX = contentBounds.X + contentBounds.W * 0.5f;
		float topLine = contentBounds.Y + TopLine;
		float bottomLine = contentBounds.Y + contentBounds.H - BottomLine;

		_root->DrawMenuFrame(centerX, topLine, bottomLine);

		std::int32_t charOffset = 0;
		// TRANSLATORS: Header of Play Multiplayer > Join Server section with the list of servers
		_root->DrawMenuTitle(charOffset, _("Connect To Server"), centerX, topLine);
	}

	void ServerSelectSection::OnDrawClipped(Canvas* canvas)
	{
		Recti contentBounds = _root->GetContentBounds();
		float centerX = contentBounds.X + contentBounds.W * 0.5f;
		float topLine = contentBounds.Y + TopLine;
		float bottomLine = contentBounds.Y + contentBounds.H - BottomLine;
		std::int32_t charOffset = 0;

		if (_items.empty()) {
#if defined(DEATH_TARGET_PSP)
			if (_switchingMode) {
				// TRANSLATORS: Shown in Connect To Server section on PSP while the console switches between Wi-Fi and ad hoc mode
				_root->DrawStringShadow(_("Switching connection mode…"), charOffset, centerX, contentBounds.Y + contentBounds.H * 0.33f, IMenuContainer::FontLayer,
					Alignment::Center, Colorf(0.62f, 0.44f, 0.34f, 0.5f), 0.9f, 0.4f, 0.6f, 0.6f, 0.8f, 0.88f);
				return;
			}
#endif
			// TRANSLATORS: Shown in Connect To Server section while no server has been found yet, the search goes on, casual tone
			_root->DrawStringShadow(_("No servers found, but still searchin'!"), charOffset, centerX, contentBounds.Y + contentBounds.H * 0.33f, IMenuContainer::FontLayer,
				Alignment::Center, Colorf(0.62f, 0.44f, 0.34f, 0.5f), 0.9f, 0.4f, 0.6f, 0.6f, 0.8f, 0.88f);
			return;
		}

		_availableHeight = (bottomLine - topLine);
		constexpr float spacing = 20.0f;

		_y = (_availableHeight < _height ? std::clamp(_y, _availableHeight - _height, 0.0f) : 0.0f);

		Vector2f center = Vector2f(centerX, topLine + 12.0f + _y);
		float column1 = contentBounds.X + (contentBounds.W >= 690 ? (contentBounds.W * 0.2f) : (contentBounds.W >= 440 ? (contentBounds.W * 0.1f) : 20.0f));
		float column2 = contentBounds.X + (contentBounds.W >= 600 ? (contentBounds.W * 0.66f) : (contentBounds.W * 0.74f));

		Colorf defaultColor = (_waitForIpInput ? Font::TransparentDefaultColor : Font::DefaultColor);
		Colorf randomColor = (_waitForIpInput ? Font::TransparentRandomColor : Font::RandomColor);

		std::size_t itemsCount = _items.size();
		for (std::int32_t i = 0; i < itemsCount; i++) {
			_items[i].Y = center.Y;

			if (center.Y > topLine - ItemHeight && center.Y < bottomLine + ItemHeight) {
				if (_selectedIndex == i) {
					float easing = Easing::OutElastic(_animation);
					float size = 0.7f + easing * 0.12f;
					float xMultiplier = _root->MeasureString(_items[i].Desc.Name, size, 0.9f).X * 0.125f;
					float x = column1 + xMultiplier - easing * xMultiplier;

					_root->DrawElement(MenuGlow, 0, centerX, center.Y, IMenuContainer::MainLayer - 200, Alignment::Center,
						Colorf(1.0f, 1.0f, 1.0f, 0.2f), 28.0f, 3.0f, true, true);

					_root->DrawStringShadow(_items[i].Desc.Name, charOffset, x, center.Y, IMenuContainer::FontLayer + 10,
						Alignment::Left, randomColor, size, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);
				} else {
					_root->DrawStringShadow(_items[i].Desc.Name, charOffset, column1, center.Y, IMenuContainer::FontLayer,
						Alignment::Left, defaultColor, 0.7f);
				}

				if (_items[i].Desc.MaxPlayerCount > 0) {
					char playerCount[32];
					std::size_t length = formatInto(playerCount, "{}/{}", _items[i].Desc.CurrentPlayerCount, _items[i].Desc.MaxPlayerCount);
					_root->DrawStringShadow({ playerCount, length }, charOffset, column2 - 90.0f, center.Y, IMenuContainer::FontLayer + 10 - 2,
						Alignment::Right, defaultColor, 0.7f);
				}

				if (!_items[i].Desc.Version.empty()) {
					_root->DrawStringShadow(StringView("v"_s + _items[i].Desc.Version), charOffset, column2 - 78.0f, center.Y, IMenuContainer::FontLayer + 10 - 2,
						Alignment::Left, _items[i].Desc.IsCompatible ? defaultColor : Colorf(0.7f, 0.44f, 0.44f, _waitForIpInput ? 0.36f : 0.5f), 0.7f);
				}

				StringView firstEndpoint = _items[i].Desc.EndpointString;
				firstEndpoint = firstEndpoint.prefix(firstEndpoint.find('|').begin());

				String firstEndpointShort;
				if (firstEndpoint.size() > 23) {
					firstEndpointShort = "<"_s + firstEndpoint.slice(firstEndpoint.size() - 23, firstEndpoint.size());
					firstEndpoint = firstEndpointShort;
				}
#if defined(WITH_WEBSOCKET)
				if (_items[i].Desc.WsPort != 0) {
					firstEndpointShort = firstEndpoint + " ws"_s;
					firstEndpoint = firstEndpointShort;
				}
#endif
				if (_items[i].Desc.Flags & 0x04u /*Reforged*/) {
					firstEndpointShort = firstEndpoint + " R"_s;
					firstEndpoint = firstEndpointShort;
				}
				if (_items[i].Desc.Flags & 0x80000000u /*Local*/) {
					firstEndpointShort = firstEndpoint + " ^"_s;
					firstEndpoint = firstEndpointShort;
				}

				_root->DrawStringShadow(firstEndpoint, charOffset, column2, center.Y, IMenuContainer::FontLayer + 10 - 2,
					Alignment::Left, defaultColor, 0.7f);
			}

			center.Y += spacing;
		}

		_height = center.Y - (topLine + _y);

		if (_items[0].Y < TopLine + ItemHeight / 2) {
			_root->DrawElement(MenuGlow, 0, center.X, topLine, 900, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.3f), 30.0f, 5.0f);
		}
		if (_items[itemsCount - 1].Y > bottomLine - ItemHeight / 2) {
			_root->DrawElement(MenuGlow, 0, center.X, bottomLine, 900, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.3f), 30.0f, 5.0f);
		}
	}

	void ServerSelectSection::OnDrawOverlay(Canvas* canvas)
	{
		char stringBuffer[64];
		Vector2i viewSize = canvas->ViewSize;
		Recti contentBounds = _root->GetContentBounds();
		float centerX = contentBounds.X + contentBounds.W * 0.5f;
		float topLine = contentBounds.Y + TopLine;
		float bottomLine = contentBounds.Y + contentBounds.H - BottomLine;
		std::int32_t charOffset = 0;

		float hintY = contentBounds.Y + contentBounds.H - 18.0f;
		if (viewSize.Y < 300) {
			hintY -= 9.0f;
		}

		if (_waitForIpInput) {
			float midY = (topLine + bottomLine) * 0.5f;

			// Semi-transparent overlay to dim the server list
			_root->DrawSolid(contentBounds.X, topLine - 1.0f, IMenuContainer::MainLayer + 100, Alignment::TopLeft,
				Vector2f(contentBounds.W, bottomLine - topLine + 2.0f), Colorf(1.0f, 1.0f, 1.0f, 0.2f));

			// Input box background
			_root->DrawElement(MenuDim, centerX, midY, IMenuContainer::MainLayer + 110,
				Alignment::Center, Colorf(0.1f, 0.1f, 0.4f, 0.9f), Vector2f(440.0f, 70.0f), Vector4f(1.0f, 0.0f, 0.4f, 0.3f));

			// Label
			// TRANSLATORS: Label in Connect To Server > IP Address input field
			_root->DrawStringShadow(_("IP Address:"), charOffset, centerX, midY - 16.0f, IMenuContainer::FontLayer + 110,
				Alignment::Center, Colorf(0.46f, 0.46f, 0.46f, 0.5f), 0.8f, 0.4f, 0.0f, 0.0f, 0.0f, 0.9f);

			// Input text or placeholder
			StringView ipText = _ipInput.GetText();
			if (ipText.empty()) {
				// TRANSLATORS: Placeholder in Connect To Server > IP Address input field
				_root->DrawStringShadow(_("<ip> or <ip>:<port>"), charOffset, centerX, midY + 6.0f, IMenuContainer::FontLayer + 110,
					Alignment::Center, Colorf(0.5f, 0.5f, 0.5f, 0.3f), 0.9f);
			} else {
				Vector2f textSize = _root->MeasureString(ipText, 0.9f);
				_root->DrawStringShadow(ipText, charOffset, centerX, midY + 6.0f, IMenuContainer::FontLayer + 110,
					Alignment::Center, Colorf(0.62f, 0.44f, 0.34f, 0.5f), 0.9f);

				// Cursor
				Vector2f textToCursorSize = _root->MeasureString(ipText.prefix(_ipInput.GetCursor()), 0.9f);
				_root->DrawSolid(centerX - textSize.X * 0.5f + textToCursorSize.X + 1.0f, midY + 6.0f - 1.0f,
					IMenuContainer::FontLayer + 120, Alignment::Center, Vector2f(1.0f, 14.0f),
					Colorf(1.0f, 1.0f, 1.0f, std::clamp(sinApprox(_ipInput.GetCaretAnim() * 0.1f) * 1.4f, 0.0f, 0.8f)), BlendMode::Additive);
			}

			// Bottom hints
			/*if (theApplication().CanShowScreenKeyboard()) {
				_root->DrawElement(ShowKeyboard, -1, centerX - 100.0f, hintY + 2.0f, IMenuContainer::MainLayer + 110, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.2f));
				_root->DrawElement(ShowKeyboard, -1, centerX - 100.0f, hintY, IMenuContainer::MainLayer + 120, Alignment::Center, Colorf::White);
				// TRANSLATORS: Bottom hint in Connect To Server > IP Address input field
				_root->DrawStringShadow(_("Keyboard"), charOffset, centerX - 84.0f, hintY, IMenuContainer::FontLayer + 110,
					Alignment::Left, Font::DefaultColor, 0.7f, 0.4f, 0.0f, 0.0f, 0.0f, 0.9f);
			}*/

			// TRANSLATORS: Bottom hint in Connect To Server > IP Address input field, the action whose key/button is shown after it
			std::size_t length = formatInto(stringBuffer, "\f[c:#d0705d]{}\f[/c] │", _("Change Weapon"));
			_root->DrawStringShadow({ stringBuffer, length }, charOffset, centerX + 4.0f, hintY, IMenuContainer::FontLayer + 110,
				Alignment::Right, Font::DefaultColor, 0.7f, 0.4f, 0.0f, 0.0f, 0.0f, 0.9f);

			// A pad without the button has no label for it (AnimState::Default would draw the menu logo)
			AnimState buttonName = GetResourceForButtonName(ControlScheme::ChangeWeaponMenuButton);
			if (buttonName != AnimState::Default) {
				_root->DrawElement(buttonName, 0, centerX + 18.0f, hintY + 2.0f, IMenuContainer::MainLayer + 110, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.16f), 0.8f, 0.8f);
				_root->DrawElement(buttonName, 0, centerX + 18.0f, hintY, IMenuContainer::MainLayer + 120, Alignment::Center, Colorf::White, 0.8f, 0.8f);
			}

			// TRANSLATORS: Bottom hint in Connect To Server > IP Address input field, prefixed with key/button to press
			_root->DrawStringShadow(_("to show keyboard"), charOffset, centerX + 32.0f, hintY, IMenuContainer::FontLayer + 110,
				Alignment::Left, Font::DefaultColor, 0.7f, 0.4f, 0.0f, 0.0f, 0.0f, 0.9f);
		} else {
#if defined(DEATH_TARGET_PSP)
			// The console can also play over its ad hoc (local wireless) mode, switched with Left/Right here;
			// the current mode is shown in the same line, and the IP address hint gives way to it in ad hoc
			// mode, where there is nothing to type
			bool adhoc = Jazz2::Multiplayer::NetworkManagerBase::IsAdhocMode();
			// TRANSLATORS: Transport mode in Connect To Server section on PSP, local wireless connection between consoles
			StringView modeName = (adhoc ? _("Ad hoc") : _("Wi-Fi"));
			std::size_t modeLength = formatInto(stringBuffer, "< {} >", modeName);
			_root->DrawStringShadow({ stringBuffer, modeLength }, charOffset, centerX + (adhoc ? 0.0f : 120.0f), hintY, IMenuContainer::FontLayer,
				Alignment::Center, Font::DefaultColor, 0.7f, 0.4f, 0.0f, 0.0f, 0.0f, 0.9f);
			if (adhoc) {
				return;
			}
			centerX -= 60.0f;
#endif
			// TRANSLATORS: Bottom hint in Connect To Server section, the action whose key/button is shown after it
			std::size_t length = formatInto(stringBuffer, "\f[c:#d0705d]{}\f[/c] │", _("Change Weapon"));

			_root->DrawStringShadow({ stringBuffer, length }, charOffset, centerX - 15.0f, hintY, IMenuContainer::FontLayer,
				Alignment::Right, Font::DefaultColor, 0.7f, 0.4f, 0.0f, 0.0f, 0.0f, 0.9f);

			AnimState buttonName = GetResourceForButtonName(ControlScheme::ChangeWeaponMenuButton);
			if (buttonName != AnimState::Default) {
				_root->DrawElement(buttonName, 0, centerX - 2.0f, hintY + 2.0f,
					IMenuContainer::ShadowLayer, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.16f), 0.8f, 0.8f);
				_root->DrawElement(buttonName, 0, centerX - 2.0f, hintY,
					IMenuContainer::MainLayer, Alignment::Center, Colorf::White, 0.8f, 0.8f);
			}

			// TRANSLATORS: Bottom hint in Connect To Server section, prefixed with key/button to press
			_root->DrawStringShadow(_("to connect to IP address"), charOffset, centerX + 8.0f, hintY, IMenuContainer::FontLayer,
				Alignment::Left, Font::DefaultColor, 0.7f, 0.4f, 0.0f, 0.0f, 0.0f, 0.9f);
		}

#if !defined(DEATH_TARGET_ANDROID)
		if (_waitForIpInput && _keyboardVisible) {
			auto contentBounds2 = _root->GetContentBounds();
			float titleY = contentBounds2.Y - MenuLayout::GetTitleOffset(canvas->ViewSize) - 2.0f;

			// Dark overlay covering the whole screen
			_root->DrawSolid(0.0f, 0.0f, IMenuContainer::MainLayer - 10, Alignment::TopLeft,
				Vector2f(canvas->ViewSize.X, canvas->ViewSize.Y), Colorf(0.0f, 0.0f, 0.0f, 0.6f));

			// Show input text at the top of the screen, above the keyboard
			StringView ipText2 = _ipInput.GetText();
			_root->DrawStringShadow(ipText2.empty() ? StringView("<ip> or <ip>:<port>"_s) : ipText2, charOffset, 120.0f, titleY, IMenuContainer::MainLayer,
				Alignment::Left, ipText2.empty() ? Colorf(0.5f, 0.5f, 0.5f, 0.3f) : Colorf(0.62f, 0.44f, 0.34f, 0.5f), 1.0f);

			if (!ipText2.empty()) {
				Vector2f textToCursorSize = _root->MeasureString(ipText2.prefix(_ipInput.GetCursor()), 1.0f);
				_root->DrawSolid(120.0f + textToCursorSize.X + 1.0f, titleY - 1.0f, IMenuContainer::MainLayer + 10, Alignment::Left, Vector2f(1.0f, 14.0f),
					Colorf(1.0f, 1.0f, 1.0f, std::clamp(sinApprox(_ipInput.GetCaretAnim() * 0.1f) * 1.4f, 0.0f, 0.8f)), BlendMode::Additive);
			}
		}
#endif

#if defined(DEATH_TARGET_ANDROID)
		if (_waitForIpInput && (_currentVisibleBounds.W < _initialVisibleSize.X || _currentVisibleBounds.H < _initialVisibleSize.Y)) {
			Vector2i viewSizeLocal = _root->GetViewSize();
			if (_currentVisibleBounds.Y * viewSizeLocal.Y / _initialVisibleSize.Y < 32.0f) {
				float titleY = contentBounds.Y - MenuLayout::GetTitleOffset(canvas->ViewSize) - 2.0f;

				_root->DrawSolid(0.0f, 0.0f, IMenuContainer::MainLayer - 10, Alignment::TopLeft,
					Vector2f(canvas->ViewSize.X, canvas->ViewSize.Y), Colorf(0.0f, 0.0f, 0.0f, 0.6f));

				StringView ipText2 = _ipInput.GetText();
				_root->DrawStringShadow(ipText2.empty() ? StringView("<ip> or <ip>:<port>"_s) : ipText2, charOffset, 120.0f, titleY, IMenuContainer::MainLayer,
					Alignment::Left, ipText2.empty() ? Colorf(0.5f, 0.5f, 0.5f, 0.3f) : Colorf(0.62f, 0.44f, 0.34f, 0.5f), 1.0f);

				if (!ipText2.empty()) {
					Vector2f textToCursorSize = _root->MeasureString(ipText2.prefix(_ipInput.GetCursor()), 1.0f);
					_root->DrawSolid(120.0f + textToCursorSize.X + 1.0f, titleY - 1.0f, IMenuContainer::MainLayer + 10, Alignment::Left, Vector2f(1.0f, 14.0f),
						Colorf(1.0f, 1.0f, 1.0f, std::clamp(sinApprox(_ipInput.GetCaretAnim() * 0.1f) * 1.4f, 0.0f, 0.8f)), BlendMode::Additive);
				}
			}
		}
#endif

		if (_shouldStart) {
			auto command = canvas->RentRenderCommand();
			if (command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::Transition))) {
				command->GetMaterial().ReserveUniformsDataMemory();
				command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			}

			command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);

			auto instanceBlock = command->GetMaterial().UniformBlock(Material::InstanceBlockName);
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatVector(Vector4f(1.0f, 0.0f, 1.0f, 0.0f).Data());
			instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatVector(Vector2f(static_cast<float>(canvas->ViewSize.X), static_cast<float>(canvas->ViewSize.Y)).Data());
			instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf(0.0f, 0.0f, 0.0f, _transitionTime).Data());

			command->SetTransformation(Matrix4x4f::Identity);
			command->SetLayer(999);

			canvas->DrawRenderCommand(command);
		}
	}

	NavigationFlags ServerSelectSection::GetNavigationFlags() const
	{
		return (_waitForIpInput ? NavigationFlags::AllowGamepads : NavigationFlags::AllowAll);
	}

	void ServerSelectSection::OnKeyPressed(const KeyboardEvent& event)
	{
		if (_waitForIpInput) {
			switch (event.Sym) {
				case Keys::Escape: {
					_root->PlaySfx("MenuSelect"_s, 0.5f);
					if (_keyboardVisible) {
						theApplication().HideScreenKeyboard();
						_keyboardVisible = false;
						RecalcLayoutForScreenKeyboard();
					} else {
						_waitForIpInput = false;
						_ipInput.Deactivate();
					}
					break;
				}
				case Keys::Return: {
					if (!_ipInput.GetText().empty()) {
						_root->PlaySfx("MenuSelect"_s, 0.6f);
						_selectedServer = {};
						_selectedServer.EndpointString = _ipInput.GetText();
						theApplication().HideScreenKeyboard();
						_keyboardVisible = false;
						RecalcLayoutForScreenKeyboard();
						_waitForIpInput = false;
						_ipInput.Deactivate();
						_shouldStart = true;
						_transitionTime = 1.0f;
					}
					break;
				}
				default: {
					_ipInput.OnKeyPressed(event);
					break;
				}
			}
		}
	}

	void ServerSelectSection::OnTextInput(const TextInputEvent& event)
	{
		if (_waitForIpInput) {
			_ipInput.OnTextInput(event);
		}
	}

	void ServerSelectSection::OnTouchEvent(const TouchEvent& event, Vector2i viewSize)
	{
		if (_shouldStart) {
			return;
		}

		switch (event.Type) {
			case TouchEventType::Down: {
				std::int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
				if (pointerIndex != -1) {
					float y = event.Pointers[pointerIndex].Y * (float)viewSize.Y;
					if (y < 80.0f) {
						_root->PlaySfx("MenuSelect"_s, 0.5f);
						if (_waitForIpInput) {
							if (_keyboardVisible) {
								theApplication().HideScreenKeyboard();
								_keyboardVisible = false;
								RecalcLayoutForScreenKeyboard();
							} else {
								_waitForIpInput = false;
								_ipInput.Deactivate();
							}
						} else {
							_root->LeaveSection();
						}
						return;
					}

					_touchStart = Vector2f(event.Pointers[pointerIndex].X * viewSize.X, y);
					_touchLast = _touchStart;
					_touchTime = 0.0f;
				}
				break;
			}
			case TouchEventType::Move: {
				if (_touchStart != Vector2f::Zero) {
					std::int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
					if (pointerIndex != -1) {
						Vector2f touchMove = Vector2f(event.Pointers[pointerIndex].X * viewSize.X, event.Pointers[pointerIndex].Y * viewSize.Y);
						if (!_waitForIpInput && _availableHeight < _height) {
							float delta = touchMove.Y - _touchLast.Y;
							if (delta != 0.0f) {
								_y += delta;
								if (delta < -0.1f && _touchDirection >= 0) {
									_touchDirection = -1;
									_touchSpeed = 0.0f;
								} else if (delta > 0.1f && _touchDirection <= 0) {
									_touchDirection = 1;
									_touchSpeed = 0.0f;
								}
								_touchSpeed = (0.8f * _touchSpeed) + (0.2f * std::abs(delta) / TouchKineticDivider);
							}
						}
						_touchLast = touchMove;
					}
				}
				break;
			}
			case TouchEventType::Up: {
				bool alreadyMoved = (_touchStart == Vector2f::Zero || (_touchStart - _touchLast).Length() > 10.0f || _touchTime > FrameTimer::FramesPerSecond);
				_touchStart = Vector2f::Zero;
				if (alreadyMoved) {
					return;
				}

				Recti contentBounds = _root->GetContentBounds();
				float hintY = contentBounds.Y + contentBounds.H - 18.0f;

				if (_waitForIpInput) {
					// Keyboard toggle hint tap
					if (theApplication().CanShowScreenKeyboard() && std::abs(_touchLast.Y - hintY) < 20.0f) {
						_root->PlaySfx("MenuSelect"_s, 0.5f);
						if (_keyboardVisible) {
							theApplication().HideScreenKeyboard();
							_keyboardVisible = false;
						} else {
							ShowScreenKeyboardForIpInput();
							_keyboardVisible = true;
						}
						RecalcLayoutForScreenKeyboard();
					}
					return;
				}

				// Connect to IP hint tap
				if (std::abs(_touchLast.Y - hintY) < 20.0f) {
					_root->PlaySfx("MenuSelect"_s, 0.5f);
					_waitForIpInput = true;
					_ipInput.Activate({});
					ShowScreenKeyboardForIpInput();
					return;
				}

				float halfW = viewSize.X * 0.5f;
				std::size_t itemsCount = _items.size();
				for (std::int32_t i = 0; i < itemsCount; i++) {
					if (std::abs(_touchLast.X - halfW) < 200.0f && std::abs(_touchLast.Y - _items[i].Y) <= ItemHeight * 0.5f) {
						if (_selectedIndex == i) {
							ExecuteSelected();
						} else {
							_root->PlaySfx("MenuSelect"_s, 0.5f);
							_animation = 0.0f;
							_selectedIndex = i;
							EnsureVisibleSelected();
						}
						break;
					}
				}
				break;
			}
		}
	}

#if defined(DEATH_TARGET_PSP)
	void ServerSelectSection::ToggleAdhocMode()
	{
		// The discovery is bound to the mode it was started in (broadcast and the public list, or the ad hoc
		// scan), so it is stopped before the WLAN changes mode and started over afterwards - in OnUpdate(),
		// once its thread has ended on its own (see _switchingMode). The list starts empty, as the servers of
		// one mode are not reachable in the other; nothing is added to it from here on, RequestStop() sees to that.
		if (_switchingMode) {
			return;
		}
		if (_discovery != nullptr) {
			_discovery->RequestStop();
		}
		_items.clear();
		_selectedIndex = 0;
		_y = 0.0f;
		_switchingMode = true;
	}
#endif

	void ServerSelectSection::OnServerFound(Jazz2::Multiplayer::ServerDescription&& desc)
	{
		// Called on the discovery thread, while the main thread may be drawing or navigating the list, so the
		// server only waits here to be merged into it by ProcessPendingServers()
		constexpr std::size_t MaxPendingServers = 1024;
		std::unique_lock<Death::Threading::Spinlock> lock(_pendingServersLock);
		if (_pendingServers.size() < MaxPendingServers) {
			_pendingServers.push_back(Death::move(desc));
		}
	}

	bool ServerSelectSection::IsServerCompatible(const Jazz2::Multiplayer::ServerDescription& desc)
	{
#if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		// On Emscripten (WS-only client), mark servers without WebSocket support as unavailable
		if (desc.WsPort == 0) {
			return false;
		}
#endif

		if (desc.MinSupportedVersion != 0 || desc.MaxSupportedVersion != 0) {
			// The same check the server does in GameEventHandler::OnPacketReceived()
			return (CurrentVersion >= desc.MinSupportedVersion && CurrentVersion <= desc.MaxSupportedVersion);
		}
		if (!desc.Version.empty()) {
			// A server older than the announced range (or a public list that doesn't relay it) - the only version
			// it's known to talk to is its own. Compared in full, as the released 3.8.0 accepted any 3.8.x client
			// but spoke only its own wire.
			return (parseVersion(desc.Version) == CurrentVersion);
		}
		// Nothing is known (an ad hoc group), so the discovery's verdict stands and the server decides on connect
		return desc.IsCompatible;
	}

	void ServerSelectSection::ProcessPendingServers()
	{
		SmallVector<Jazz2::Multiplayer::ServerDescription, 0> servers;
		{
			std::unique_lock<Death::Threading::Spinlock> lock(_pendingServersLock);
			if (_pendingServers.empty()) {
				return;
			}
			servers = Death::move(_pendingServers);
			_pendingServers.clear();
		}

		for (auto& desc : servers) {
			AddOrUpdateServer(Death::move(desc));
		}
	}

	void ServerSelectSection::AddOrUpdateServer(Jazz2::Multiplayer::ServerDescription&& desc)
	{
		// Anything on the local network can claim to be any number of servers
		constexpr std::size_t MaxServers = 1024;
		constexpr std::size_t MaxEndpointsLength = 1024;

		desc.IsCompatible = IsServerCompatible(desc);

		for (std::int32_t i = 0; i < (std::int32_t)_items.size(); i++) {
			auto& item = _items[i];
			bool sameEndpoint = (item.Desc.EndpointString == desc.EndpointString);
			if (!sameEndpoint && !HasSameUniqueServerID(item.Desc, desc)) {
				continue;
			}

			std::uint32_t prevFlags = (item.Desc.Flags & 0x80000000u /*Local*/);
			bool wasCompatible = item.Desc.IsCompatible;
			// One server answers local discovery once per address family it can be reached on, and each answer
			// carries the endpoint of that family alone - so they are collected into the endpoint list the
			// client already knows how to walk through in order, instead of becoming two entries
			String endpoints = (sameEndpoint
				? Death::move(desc.EndpointString)
				: (item.Desc.EndpointString.size() < MaxEndpointsLength
					? AppendEndpoint(item.Desc.EndpointString, desc.EndpointString)
					: Death::move(item.Desc.EndpointString)));

			item.Desc = Death::move(desc);
			item.Desc.EndpointString = Death::move(endpoints);
			item.Desc.Flags |= prevFlags;

			if (item.Desc.IsCompatible != wasCompatible) {
				MoveItemToGroup(i);
			}
			return;
		}

		if (_items.size() >= MaxServers) {
			return;
		}

		std::int32_t index = InsertItem(ItemData(Death::move(desc)));
		// The selected server stays selected while the list grows around it, except at the very top - there the
		// cursor stays at the top, so a compatible server that comes later still gets it before the player moves
		if (_selectedIndex > 0 && index <= _selectedIndex) {
			_selectedIndex++;
		}
	}

	std::int32_t ServerSelectSection::InsertItem(ItemData&& item)
	{
		// Compatible servers first, each group in the order the servers were found in
		std::int32_t count = (std::int32_t)_items.size();
		std::int32_t index = count;
		if (item.Desc.IsCompatible) {
			index = 0;
			while (index < count && _items[index].Desc.IsCompatible) {
				index++;
			}
		}
		_items.insert(_items.begin() + index, Death::move(item));
		return index;
	}

	void ServerSelectSection::MoveItemToGroup(std::int32_t index)
	{
		bool wasSelected = (index == _selectedIndex);
		ItemData item = Death::move(_items[index]);
		_items.erase(_items.begin() + index);
		if (index < _selectedIndex) {
			_selectedIndex--;
		}

		std::int32_t newIndex = InsertItem(Death::move(item));
		if (wasSelected) {
			_selectedIndex = newIndex;
		} else if (newIndex <= _selectedIndex) {
			_selectedIndex++;
		}
	}

	bool ServerSelectSection::HasSameUniqueServerID(const Jazz2::Multiplayer::ServerDescription& a, const Jazz2::Multiplayer::ServerDescription& b)
	{
		// Only a server found locally announces an identifier - the public list describes its servers by
		// endpoint instead - so an all-zero one is "unknown" and never matches another unknown
		bool isSet = false, isEqual = true;
		for (std::size_t i = 0; i < a.UniqueServerID.size(); i++) {
			if (a.UniqueServerID[i] != b.UniqueServerID[i]) {
				isEqual = false;
				break;
			}
			if (a.UniqueServerID[i] != 0) {
				isSet = true;
			}
		}
		return isSet && isEqual;
	}

	String ServerSelectSection::AppendEndpoint(StringView existing, StringView added)
	{
		if (existing.empty()) {
			return added;
		}
		if (added.empty()) {
			return existing;
		}

		// A refresh brings the same endpoint back around, and the order of the rest is the order they were
		// found in - which is the order the client tries them in
		StringView remaining = existing;
		while (remaining) {
			auto p = remaining.partition('|');
			if (p[0] == added) {
				return existing;
			}
			remaining = p[2];
		}
		return existing + "|"_s + added;
	}

	void ServerSelectSection::ExecuteSelected()
	{
		if (_items.empty()) {
			return;
		}

#if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		// On Emscripten, only WebSocket-capable servers can be joined
		if (_items[_selectedIndex].Desc.WsPort == 0) {
			return;
		}
#endif

		_root->PlaySfx("MenuSelect"_s, 0.6f);

		auto& selectedItem = _items[_selectedIndex];
		_selectedServer = selectedItem.Desc;
		_shouldStart = true;
		_transitionTime = 1.0f;
	}

	void ServerSelectSection::OnAfterTransition()
	{
		if (_isConnecting) {
			return;
		}

		_isConnecting = true;

#if defined(DEATH_TARGET_EMSCRIPTEN) && defined(WITH_WEBSOCKET)
		// On Emscripten, always connect via WebSocket
		StringView firstEndpoint = _selectedServer.EndpointString;
		firstEndpoint = firstEndpoint.prefix(firstEndpoint.find('|').begin());

		String wsUrl;
		if (_selectedServer.WsPort != 0) {
			// Server from list: construct ws[s]://host:WsPort from the ENet endpoint
			StringView host; std::uint16_t enetPort;
			if (Jazz2::Multiplayer::NetworkManagerBase::TrySplitAddressAndPort(firstEndpoint, host, enetPort)) {
				StringView protocol = (_selectedServer.WsSecure ? "wss://"_s : "ws://"_s);
				char portBuf[8];
				std::size_t portLen = formatInto(portBuf, "{}", (std::int32_t)_selectedServer.WsPort);
				bool isIpv6 = host.contains(':');
				if (isIpv6) {
					wsUrl = protocol + "["_s + host + "]:"_s + StringView(portBuf, portLen);
				} else {
					wsUrl = protocol + host + ":"_s + StringView(portBuf, portLen);
				}
			}
		}
		if (wsUrl.empty()) {
			// Manual IP entry or fallback: wrap in ws:// if not already a WebSocket URL
			if (!firstEndpoint.hasPrefix("ws://"_s) && !firstEndpoint.hasPrefix("wss://"_s)) {
				// Bare IPv6 (more than one colon, no brackets yet) needs to be enclosed in [...]
				StringView host; std::uint16_t port = 0;
				bool isIpv6 = (Jazz2::Multiplayer::NetworkManagerBase::TrySplitAddressAndPort(firstEndpoint, host, port) && host.contains(':'));
				if (isIpv6) {
					char portBuf[12] {};
					std::size_t portLen = (port != 0 ? formatInto(portBuf, ":{}", (std::int32_t)port) : 0);
					wsUrl = "wss://["_s + host + "]"_s + StringView(portBuf, portLen);
				} else {
					wsUrl = "wss://"_s + firstEndpoint;
				}
			} else {
				wsUrl = firstEndpoint;
			}
		}
		// Discovery is finished with before the connection starts: its thread has to be gone by then on the
		// PSP, whose thread-stack pool cannot hold it and the multiplayer client thread at the same time (the
		// client thread then failed to start and the connection hung on a black screen, see ServerDiscovery::Stop())
		_discovery->Stop();
		_root->ConnectToServer(wsUrl, 0, GetSelectedServerId());
#else
		// See above - the discovery thread has to be gone before the client thread starts
		_discovery->Stop();
		// Endpoints of manually entered addresses often don't contain any port, so the default one is used instead
		_root->ConnectToServer(_selectedServer.EndpointString, Jazz2::Multiplayer::NetworkManagerBase::DefaultPort, GetSelectedServerId());
#endif
	}

	const Uuid* ServerSelectSection::GetSelectedServerId() const
	{
		for (std::uint8_t b : _selectedServer.UniqueServerID) {
			if (b != 0) {
				return &_selectedServer.UniqueServerID;
			}
		}
		return nullptr;
	}

	void ServerSelectSection::EnsureVisibleSelected(std::int32_t offset)
	{
		Recti contentBounds = _root->GetContentBounds();
		float topLine = contentBounds.Y + TopLine;
		float bottomLine = contentBounds.Y + contentBounds.H - BottomLine;

		std::int32_t y = _items[_selectedIndex].Y + offset;
		if (y < topLine + ItemHeight * 0.5f) {
			_y += (topLine + ItemHeight * 0.5f - y);
		} else if (y > bottomLine - ItemHeight * 0.5f) {
			_y += (bottomLine - ItemHeight * 0.5f - y);
		}
	}

	ServerSelectSection::ItemData::ItemData(Jazz2::Multiplayer::ServerDescription&& desc)
		: Desc(Death::move(desc)), Y(0.0f)
	{
	}

	void ServerSelectSection::RecalcLayoutForScreenKeyboard()
	{
#if defined(DEATH_TARGET_ANDROID)
		_currentVisibleBounds = Backends::AndroidJniWrap_Activity::GetVisibleBounds();

		if (_recalcVisibleBoundsTimeLeft > 30.0f) {
			_recalcVisibleBoundsTimeLeft = 30.0f;
		}
#endif
	}
}

#endif