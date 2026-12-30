#include "HUD.h"
#include "InGameConsole.h"
#include "Menu/Tweening.h"
#include "../ContentResolver.h"
#include "../PreferencesCache.h"
#include "../Actors/Enemies/Bosses/BossBase.h"

#if defined(WITH_ANGELSCRIPT)
#	include "../Scripting/LevelScriptLoader.h"
#endif

#include "../../nCine/Application.h"
#include "../../nCine/Graphics/RenderQueue.h"

#include <Core/I18n.h>

#if defined(DEATH_TARGET_ANDROID)
#	include "../../nCine/Backends/Android/AndroidApplication.h"
#endif

// Position of key in 22x6 grid
static const std::uint8_t KeyLayout[] = {
	0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 15, 16, 17,
	22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 37, 38, 39, 40, 41, 42, 43,
	44, 46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63, 64, 65,
	66, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 84, 85, 86,
	88, 89, 90, 91, 92, 93, 94, 95, 96, 97, 98, 99, 101, 104, 106, 107, 108, 109,
	110, 111, 112, 116, 120, 121, 122, 123, 125, 126, 127, 128, 130
};

namespace Jazz2::UI
{
	namespace Resources
	{
		static constexpr AnimState WeaponBlasterJazz = (AnimState)0;
		static constexpr AnimState WeaponBlasterSpaz = (AnimState)1;
		static constexpr AnimState WeaponBlasterLori = (AnimState)2;
		static constexpr AnimState WeaponBouncer = (AnimState)3;
		static constexpr AnimState WeaponFreezer = (AnimState)4;
		static constexpr AnimState WeaponSeeker = (AnimState)5;
		static constexpr AnimState WeaponRF = (AnimState)6;
		static constexpr AnimState WeaponToaster = (AnimState)7;
		static constexpr AnimState WeaponTNT = (AnimState)8;
		static constexpr AnimState WeaponPepper = (AnimState)9;
		static constexpr AnimState WeaponElectro = (AnimState)10;
		static constexpr AnimState WeaponThunderbolt = (AnimState)11;
		static constexpr AnimState WeaponPowerUpBlasterJazz = (AnimState)20;
		static constexpr AnimState WeaponPowerUpBlasterSpaz = (AnimState)21;
		static constexpr AnimState WeaponPowerUpBlasterLori = (AnimState)22;
		static constexpr AnimState WeaponPowerUpBouncer = (AnimState)23;
		static constexpr AnimState WeaponPowerUpFreezer = (AnimState)24;
		static constexpr AnimState WeaponPowerUpSeeker = (AnimState)25;
		static constexpr AnimState WeaponPowerUpRF = (AnimState)26;
		static constexpr AnimState WeaponPowerUpToaster = (AnimState)27;
		static constexpr AnimState WeaponPowerUpTNT = (AnimState)28;
		static constexpr AnimState WeaponPowerUpPepper = (AnimState)29;
		static constexpr AnimState WeaponPowerUpElectro = (AnimState)30;
		static constexpr AnimState WeaponPowerUpThunderbolt = (AnimState)31;
		static constexpr AnimState WeaponToasterDisabled = (AnimState)47;
		static constexpr AnimState CharacterJazz = (AnimState)60;
		static constexpr AnimState CharacterSpaz = (AnimState)61;
		static constexpr AnimState CharacterLori = (AnimState)62;
		static constexpr AnimState CharacterFrog = (AnimState)63;
		static constexpr AnimState CharacterBird = (AnimState)64;
		static constexpr AnimState CharacterBird2 = (AnimState)65;
		static constexpr AnimState Heart = (AnimState)70;
		static constexpr AnimState PickupGemRed = (AnimState)71;
		static constexpr AnimState PickupGemGreen = (AnimState)72;
		static constexpr AnimState PickupGemBlue = (AnimState)73;
		static constexpr AnimState PickupGemPurple = (AnimState)74;
		static constexpr AnimState PickupCoin = (AnimState)75;
		static constexpr AnimState PickupFood = (AnimState)76;
		static constexpr AnimState PickupCarrot = (AnimState)77;
		static constexpr AnimState PickupStopwatch = (AnimState)78;
		static constexpr AnimState BossHealthBar = (AnimState)79;
		static constexpr AnimState WeaponWheel = (AnimState)80;
		static constexpr AnimState WeaponWheelInner = (AnimState)81;
		static constexpr AnimState WeaponWheelDim = (AnimState)82;
#if defined(NCINE_HAS_TOUCH_CONTROLS)
		static constexpr AnimState TouchDpad = (AnimState)100;
		static constexpr AnimState TouchFire = (AnimState)101;
		static constexpr AnimState TouchJump = (AnimState)102;
		static constexpr AnimState TouchRun = (AnimState)103;
		static constexpr AnimState TouchChange = (AnimState)104;
		static constexpr AnimState TouchPause = (AnimState)105;
		static constexpr AnimState TouchClose = (AnimState)106;
#endif
	}

	using namespace Jazz2::UI::Resources;

	HUD::HUD(LevelHandler* levelHandler)
		: _levelHandler(levelHandler), _metadata(nullptr), _metadataIndexed(nullptr), _levelTextTime(-1.0f), _coins(0), _gems(0), _coinsTime(-1.0f), _gemsTime(-1.0f),
			_activeBossTime(0.0f), _rgbAmbientLight(0.0f), _rgbHealthLast(0.0f), _rgbLightsAnim(0.0f),
			_rgbLightsTime(0.0f), _transitionState(TransitionState::WaitingForFadeIn), _transitionTime(1.0f)
#if defined(NCINE_HAS_TOUCH_CONTROLS)
			, _touchButtonsTimer(0.0f), _joystickActive(false), _joystickOrigin(0.0f, 0.0f), _joystickCurrent(0.0f, 0.0f),
			_joystickPointerId(-1), _joystickMaxRadius(60.0f)
#endif
	{
		auto& resolver = ContentResolver::Get();

		_metadata = resolver.RequestMetadata("UI/HUD"_s);
		_smallFont = resolver.GetFont(FontType::Small);

#if defined(NCINE_HAS_TOUCH_CONTROLS)
		RefreshTouchButtons();
#endif
	}

	HUD::~HUD()
	{
#if !defined(DEATH_TARGET_ANDROID) && !defined(DEATH_TARGET_IOS) && !defined(DEATH_TARGET_WINDOWS_RT)
		if (PreferencesCache::EnableRgbLights) {
			RgbLights::Get().Clear();
		}
#endif
	}

	void HUD::OnUpdate(float timeMult)
	{
		Canvas::OnUpdate(timeMult);

		if (_levelTextTime >= 0.0f) {
			_levelTextTime += timeMult;
		}
#if defined(NCINE_HAS_TOUCH_CONTROLS)
		if (_touchButtonsTimer > 0.0f) {
			_touchButtonsTimer -= timeMult;
		}
#endif

		switch (_transitionState) {
			case TransitionState::FadeIn:
				_transitionTime += 0.025f * timeMult;
				if (_transitionTime >= 1.0f) {
					_transitionState = TransitionState::None;
				}
				break;
			case TransitionState::FadeOut:
				if (_transitionTime > 0.0f) {
					_transitionTime -= 0.025f * timeMult;
					if (_transitionTime < 0.0f) {
						_transitionTime = 0.0f;
					}
				}
				break;
			case TransitionState::WaitingForFadeOut:
				_transitionTime -= timeMult;
				if (_transitionTime <= 0.0f) {
					_transitionState = TransitionState::FadeOut;
					_transitionTime = 1.0f;
				}
				break;
		}

		if (!_levelHandler->_assignedViewports.empty()) {
			if (_coinsTime >= 0.0f) {
				_coinsTime += timeMult;
			}
			if (_gemsTime >= 0.0f) {
				_gemsTime += timeMult;
			}
			std::int32_t bossHealth, bossMaxHealth;
			if (_levelHandler->GetActiveBossHealth(bossHealth, bossMaxHealth)) {
				_activeBossTime += timeMult;

				constexpr float TransitionTime = 60.0f;
				if (_activeBossTime > TransitionTime) {
					_activeBossTime = TransitionTime;
				}
			} else {
				_activeBossTime = 0.0f;
			}

			UpdateWeaponWheel(timeMult);
			UpdateRgbLights(timeMult, _levelHandler->_assignedViewports[0].get());
		}

		// Rebuilt only when there are new numbers, and here rather than while drawing: the table is rendered into
		// a texture of its own, in a pass that has to be scheduled before the scene is visited. Not while it is
		// hidden (see IsPerformanceOverlayHidden()) - the first update after that picks up the newest numbers.
		if DEATH_UNLIKELY(PreferencesCache::PerformanceMetrics == PerformanceMetricsLevel::Detailed) {
			if DEATH_LIKELY(!IsPerformanceOverlayHidden() && _performanceOverlay.Update()) {
				OnAddPerformanceMetrics(_performanceOverlay);
				Vector2i viewSize = _levelHandler->GetViewSize();
				Rectf safeView = PreferencesCache::ApplySafeArea(Rectf(0.0f, 0.0f, (float)viewSize.X, (float)viewSize.Y), viewSize);
				_performanceOverlay.Build(_smallFont, safeView.H * 0.6f);
			}
		} else {
			_performanceOverlay.Release();
		}
	}

	bool HUD::OnDraw(RenderQueue& renderQueue)
	{
		Canvas::OnDraw(renderQueue);

		if (_metadata == nullptr) {
			return false;
		}

		ViewSize = _levelHandler->GetViewSize();

		Rectf view = Rectf(0.0f, 0.0f, static_cast<float>(ViewSize.X), static_cast<float>(ViewSize.Y));
		Rectf adjustedView = view;
#if defined(DEATH_TARGET_ANDROID)
		if (static_cast<AndroidApplication&>(theApplication()).IsScreenRound()) {
			float newWidth = roundf(adjustedView.W * 0.5f);
			adjustedView.X += roundf((adjustedView.W - newWidth) * 0.5f);
			adjustedView.W = newWidth;
			adjustedView.H = roundf(adjustedView.H * 0.95f);
		} else
#endif
#if defined(NCINE_HAS_TOUCH_CONTROLS)
		if (_touchButtonsTimer > 0.0f) {
			const auto& dpadLayout = PreferencesCache::TouchButtons[(std::size_t)TouchButtonSlot::Dpad];
			float leftMargin = dpadLayout.EdgeOffset.X + DpadSize * DefaultRef * dpadLayout.Scale + 8.0f;
			float rightMargin = 0.0f;
			for (TouchButtonSlot slot : { TouchButtonSlot::Fire, TouchButtonSlot::Jump, TouchButtonSlot::Run }) {
				const auto& sl = PreferencesCache::TouchButtons[(std::size_t)slot];
				if (sl.Anchor == TouchButtonAnchor::BottomRight || sl.Anchor == TouchButtonAnchor::TopRight) {
					rightMargin = std::max(rightMargin, sl.EdgeOffset.X + ButtonSize * DefaultRef * sl.Scale + 8.0f);
				}
			}
			adjustedView.X = leftMargin;
			adjustedView.W = adjustedView.W - adjustedView.X - rightMargin;
		}
#endif

		// The safe area comes off last, so what it reserves is measured from whatever is already there rather
		// than from the physical screen edge: on a device showing touch controls the HUD keeps its margin from
		// the buttons, which stay where the user put them (they are positioned independently and are not moved
		// by this). `view` is narrowed too, so the elements that do not go through `adjustedView` - the score,
		// the coin and gem notifications - are inside it as well.
		view = PreferencesCache::ApplySafeArea(view, ViewSize);
		adjustedView = PreferencesCache::ApplySafeArea(adjustedView, ViewSize);
		// Nothing goes into the bars at the sides of the world
		Rectf gameArea = _levelHandler->GetHudGameArea();
		view.Intersect(gameArea);
		adjustedView.Intersect(gameArea);

		std::int32_t charOffset = 0;
		char stringBuffer[32];

		for (std::size_t i = 0; i < _levelHandler->_assignedViewports.size(); i++) {
			auto& viewport = _levelHandler->_assignedViewports[i];
			if (auto* player = runtime_cast<Actors::Player>(viewport->GetTargetActor())) {
				Rectf scopedView = viewport->GetHudArea();
				Rectf adjustedScopedView = scopedView;
				float left = std::max(adjustedScopedView.X, adjustedView.X);
				float right = std::min(adjustedScopedView.X + adjustedScopedView.W, adjustedView.X + adjustedView.W);
				adjustedScopedView.X = left;
				adjustedScopedView.W = right - left;

				// Intersecting with the two already narrowed rectangles is what carries the safe area into
				// split-screen, and it is also what keeps it correct there: only the edges a viewport shares
				// with the screen get anything taken off it, while the ones it shares with the neighbouring
				// viewport are well inside the safe rectangle already and stay where they are
				scopedView.Intersect(view);
				adjustedScopedView.Intersect(adjustedView);

#if defined(DEATH_TARGET_ANDROID)
				if (static_cast<AndroidApplication&>(theApplication()).IsScreenRound() && _levelHandler->_assignedViewports.size() == 1) {
					adjustedScopedView.H = roundf(adjustedScopedView.H * 0.95f);
				}
#endif

				Rectf scoreView = scopedView, healthView = scopedView;
				Rectf livesView = adjustedScopedView, weaponView = adjustedScopedView;
#if defined(WITH_DYNAMIC_SPLITSCREEN)
				if (HasPlacedElements(*viewport) && player->_playerType != PlayerType::Spectate) {
					const auto getArea = [&viewport, &adjustedView](Rendering::HudElement element) {
						// The touch controls can be there
						Rectf area = viewport->GetHudElementArea(element);
						area.X = std::clamp(area.X, adjustedView.X, std::max(adjustedView.X, adjustedView.X + adjustedView.W - area.W));
						return area;
					};
					scoreView = getArea(Rendering::HudElement::Score);
					healthView = getArea(Rendering::HudElement::Health);
					livesView = getArea(Rendering::HudElement::Lives);
					weaponView = getArea(Rendering::HudElement::Weapon);
					// The timers of power-ups are drawn from the middle, so they start at the left side of the area
					const float healthRight = healthView.X + healthView.W;
					healthView.W = 2.0f * (healthView.W - 30.0f);
					healthView.X = healthRight - healthView.W;
				}
#endif

				OnDrawOverview(scoreView, livesView, player);
				
				if DEATH_UNLIKELY(player->_playerType == PlayerType::Spectate) {
					OnDrawSpectate(scopedView, adjustedScopedView, player);
				} else {
					OnDrawHealth(healthView, livesView, player);
					OnDrawScore(scoreView, player);
					OnDrawPlayerTimer(scoreView, player);
					OnDrawWeaponAmmo(weaponView, player);

#if defined(WITH_DYNAMIC_SPLITSCREEN)
					if (viewport->IsInCell()) {
						// Around the player, who isn't in the area for the HUD
						DrawWeaponWheel(view, player, viewport->WorldToHud(player->GetPos()) - view.Center());
						continue;
					}
#endif
					// From the pixels of the level, the view may be zoomed and of another size than the HUD
					std::int32_t textureWidth = viewport->GetViewportSize().X;
					float hudScale = (textureWidth > 0 ? viewport->GetHudBounds().W / (float)textureWidth : 1.0f);
					DrawWeaponWheel(scopedView, player, viewport->_centerOnTargetOffset * (viewport->GetCameraScale() * hudScale));
				}
			}
		}

		DrawViewportSeparators(this, _levelHandler, 20, 0.4f, 0.1f);
		OnDrawCoins(view, charOffset);
		OnDrawGems(view, charOffset);
		OnDrawActiveBoss(adjustedView);
		OnDrawLevelText(charOffset);

#if defined(DEATH_DEBUG)
		/*if (PreferencesCache::PerformanceMetrics == PerformanceMetricsLevel::Detailed && !_levelHandler->_assignedViewports.empty()) {
			auto& viewport = _levelHandler->_assignedViewports[0];
			for (const auto& actor : _levelHandler->_actors) {
				DrawSolid(actor->GetPos() - actor->AABB.GetExtents() - viewport->_cameraPos + viewport->GetBounds().GetSize() * 0.5f, 10,
					actor->AABB.GetExtents() * 2.0f, Colorf(0.0f, 0.0f, 0.0f, 0.3f));
				DrawSolid(actor->GetPos() - actor->AABBInner.GetExtents() - viewport->_cameraPos + viewport->GetBounds().GetSize() * 0.5f, 12,
					actor->AABBInner.GetExtents() * 2.0f, Colorf(1.0f, 1.0f, 1.0f, 0.3f), BlendMode::Additive);
			}
		}*/
#endif

#if defined(NCINE_HAS_TOUCH_CONTROLS)
		// Touch Controls
		if (_touchButtonsTimer > 0.0f) {
			auto players = _levelHandler->GetPlayers();
			auto* controlledPlayer = (!players.empty() ? players[0] : nullptr);
			OnDrawTouchButtons(controlledPlayer);
		}
#endif

		// Performance Metrics
		if DEATH_UNLIKELY(PreferencesCache::PerformanceMetrics != PerformanceMetricsLevel::Off) {
			float metricsRight = view.X + view.W - 4.0f;
			float metricsTop = view.Y + 1.0f;
#if defined(DEATH_TARGET_ANDROID)
			if (static_cast<AndroidApplication&>(theApplication()).IsScreenRound()) {
				metricsRight = view.X + view.W / 2 + 40.0f;
				metricsTop = view.Y + 6.0f;
			}
#endif
			i32tos((std::int32_t)roundFast(theApplication().GetFrameTimer().GetAverageFps()), stringBuffer);
			_smallFont->DrawString(this, stringBuffer, charOffset, metricsRight, metricsTop, FontLayer,
				Alignment::TopRight, Font::DefaultColor, 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.96f);

			if (PreferencesCache::PerformanceMetrics == PerformanceMetricsLevel::Detailed && !IsPerformanceOverlayHidden()) {
				// Right under the frame rate counter and against the same edge, above everything but the transition
				_performanceOverlay.Draw(this, metricsRight, metricsTop + 16.0f, PerformanceMetricsLayer);
			}
		}

		if (_transitionState >= TransitionState::WaitingForFadeIn && _transitionState <= TransitionState::FadeOut) {
			auto command = RentRenderCommand();
			if (command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::Transition))) {
				command->GetMaterial().ReserveUniformsDataMemory();
				command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			}

			command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);

			auto instanceBlock = command->GetInstanceBlock();
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatVector(Vector4f(1.0f, 0.0f, 1.0f, 0.0f).Data());
			instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatVector(Vector2f(static_cast<float>(ViewSize.X), static_cast<float>(ViewSize.Y)).Data());
			instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(Colorf(0.0f, 0.0f, 0.0f, _transitionTime).Data());

			command->SetTransformation(Matrix4x4f::Identity);
			command->SetLayer(600);

			renderQueue.AddCommand(command);
		}

		return true;
	}

#if defined(NCINE_HAS_TOUCH_CONTROLS)
	void HUD::OnTouchEvent(const TouchEvent& event, uint32_t& overrideActions, Vector2f& overrideMovement)
	{
		_touchButtonsTimer = 1200.0f;

		constexpr std::uint32_t DpadMask = (1 << (std::int32_t)PlayerAction::Left)
			| (1 << (std::int32_t)PlayerAction::Right)
			| (1 << (std::int32_t)PlayerAction::Up)
			| (1 << (std::int32_t)PlayerAction::Down)
			| (1 << (std::int32_t)PlayerAction::Buttstomp);

		if (event.Type == TouchEventType::Down || event.Type == TouchEventType::PointerDown) {
			int32_t pointerIndex = event.FindPointerIndex(event.ActionId);
			if (pointerIndex != -1) {
				float x = event.Pointers[pointerIndex].X * (float)ViewSize.X;
				float y = event.Pointers[pointerIndex].Y * (float)ViewSize.Y;

				if (PreferencesCache::EnableTouchJoystick && _joystickPointerId == -1) {
					// Floating joystick: activate anywhere in the left portion / D-pad zone
					if (x < ViewSize.X * 0.5f && y > ViewSize.Y * 0.2f) {
						_joystickActive = true;
						_joystickOrigin = Vector2f(x, y);
						_joystickCurrent = Vector2f(x, y);
						_joystickPointerId = event.ActionId;
					}
				}

				auto players = _levelHandler->GetPlayers();
				bool isSpectating = (!players.empty() && players[0]->_playerType == PlayerType::Spectate);
				for (std::uint32_t i = 0; i < TouchButtonsCount; i++) {
					auto& button = _touchButtons[i];
					if (PreferencesCache::EnableTouchJoystick && i <= 4) {
						continue;  // D-pad managed by joystick
					}
					if (isSpectating && button.Action == PlayerAction::ChangeWeapon) {
						continue;  // Hidden, see OnDrawTouchButtons()
					}
					if (button.Action != PlayerAction::None) {
						if (button.CurrentPointerId == -1 && IsOnButton(button, x, y)) {
							button.CurrentPointerId = event.ActionId;
							overrideActions |= (1 << (std::int32_t)button.Action);
							if (button.Action == PlayerAction::Down) {
								overrideActions |= (1 << (std::int32_t)PlayerAction::Buttstomp);
							}
#	if defined(NCINE_HAS_VIBRATIONS)
							if (PreferencesCache::EnableTouchVibration) {
								theApplication().Vibrate(12);
							}
#	endif
						}
					}
				}
			}
		} else if (event.Type == TouchEventType::Move) {
			if (PreferencesCache::EnableTouchJoystick && _joystickActive) {
				std::int32_t pointerIndex = event.FindPointerIndex(_joystickPointerId);
				if (pointerIndex != -1) {
					_joystickCurrent = Vector2f(
						event.Pointers[pointerIndex].X * (float)ViewSize.X,
						event.Pointers[pointerIndex].Y * (float)ViewSize.Y);

					Vector2f diff = _joystickCurrent - _joystickOrigin;
					float dist = diff.Length();
					Vector2f dir = (dist > 1.0f ? diff / dist : Vector2f(0.0f, 0.0f));
					float magnitude = std::min(dist / _joystickMaxRadius, 1.0f);
					Vector2f movement = dir * magnitude;

					overrideMovement = movement;
					overrideActions &= ~DpadMask;

					if (movement.X < -0.2f) overrideActions |= (1 << (std::int32_t)PlayerAction::Left);
					else if (movement.X > 0.2f) overrideActions |= (1 << (std::int32_t)PlayerAction::Right);
					
					if (movement.Y < -0.6f) overrideActions |= (1 << (std::int32_t)PlayerAction::Up);
					else if (movement.Y > 0.6f) {
						overrideActions |= (1 << (std::int32_t)PlayerAction::Down);
						if (movement.Y > 0.75f) {
							overrideActions |= (1 << (std::int32_t)PlayerAction::Buttstomp);
						}
					}
				}
			}

			for (std::uint32_t i = 0; i < TouchButtonsCount; i++) {
				auto& button = _touchButtons[i];
				if (PreferencesCache::EnableTouchJoystick && i <= 4) {
					continue;
				}
				if (button.Action != PlayerAction::None) {
					if (button.CurrentPointerId != -1) {
						bool isPressed = false;
						std::int32_t pointerIndex = event.FindPointerIndex(button.CurrentPointerId);
						if (pointerIndex != -1) {
							float x = event.Pointers[pointerIndex].X * (float)ViewSize.X;
							float y = event.Pointers[pointerIndex].Y * (float)ViewSize.Y;
							isPressed = IsOnButton(button, x, y);
						}

						if (!isPressed) {
							button.CurrentPointerId = -1;
							overrideActions &= ~(1 << (std::int32_t)button.Action);
							if (button.Action == PlayerAction::Down) {
								overrideActions &= ~(1 << (std::int32_t)PlayerAction::Buttstomp);
							}
						}
					} else {
						auto players = _levelHandler->GetPlayers();
						bool canPlayerMoveVertically = (!players.empty() && players[0]->CanMoveVertically());
						if ((button.Align & AllowRollover) != AllowRollover && !canPlayerMoveVertically) continue;

						for (std::uint32_t j = 0; j < event.Count; j++) {
							float x = event.Pointers[j].X * (float)ViewSize.X;
							float y = event.Pointers[j].Y * (float)ViewSize.Y;
							if (IsOnButton(button, x, y)) {
								button.CurrentPointerId = event.Pointers[j].Id;
								overrideActions |= (1 << (std::int32_t)button.Action);
								if (button.Action == PlayerAction::Down) {
									overrideActions |= (1 << (std::int32_t)PlayerAction::Buttstomp);
								}
								break;
							}
						}
					}
				}
			}
		} else if (event.Type == TouchEventType::Up) {
			if (PreferencesCache::EnableTouchJoystick && _joystickActive) {
				_joystickActive = false;
				_joystickPointerId = -1;
				overrideMovement = Vector2f(0.0f, 0.0f);
				overrideActions &= ~DpadMask;
			}

			for (std::uint32_t i = 0; i < TouchButtonsCount; i++) {
				auto& button = _touchButtons[i];
				if (PreferencesCache::EnableTouchJoystick && i <= 4) {
					continue;
				}
				if (button.CurrentPointerId != -1) {
					button.CurrentPointerId = -1;
					overrideActions &= ~(1 << (std::int32_t)button.Action);
					if (button.Action == PlayerAction::Down) {
						overrideActions &= ~(1 << (std::int32_t)PlayerAction::Buttstomp);
					}
				}
			}

		} else if (event.Type == TouchEventType::PointerUp) {
			if (PreferencesCache::EnableTouchJoystick && _joystickActive && event.ActionId == _joystickPointerId) {
				_joystickActive = false;
				_joystickPointerId = -1;
				overrideMovement = Vector2f(0.0f, 0.0f);
				overrideActions &= ~DpadMask;
			}

			for (std::uint32_t i = 0; i < TouchButtonsCount; i++) {
				auto& button = _touchButtons[i];
				if (PreferencesCache::EnableTouchJoystick && i <= 4) {
					continue;
				}
				if (button.CurrentPointerId == event.ActionId) {
					button.CurrentPointerId = -1;
					overrideActions &= ~(1 << (std::int32_t)button.Action);
					if (button.Action == PlayerAction::Down) {
						overrideActions &= ~(1 << (std::int32_t)PlayerAction::Buttstomp);
					}
				}
			}
		}
	}
#endif

	void HUD::ShowLevelText(StringView text)
	{
		if (_levelText == text || text.empty()) {
			return;
		}

		_levelText = text;
		_levelTextTime = 0.0f;
		_levelTextScale = 1.0f;
	}

	void HUD::SetLevelTextScale(float scale)
	{
		_levelTextScale = scale;
	}

	void HUD::ShowCoins(std::int32_t count)
	{
		constexpr float StillTime = 120.0f;
		constexpr float TransitionTime = 60.0f;

		_coins = count;

		if (_coinsTime < 0.0f) {
			_coinsTime = 0.0f;
		} else if (_coinsTime > TransitionTime) {
			_coinsTime = TransitionTime;
		}

		if (_gemsTime >= 0.0f) {
			if (_gemsTime <= TransitionTime + StillTime) {
				_gemsTime = TransitionTime + StillTime;
			} else {
				_gemsTime = -1.0f;
			}
		}
	}

	void HUD::ShowGems(std::uint8_t gemType, std::int32_t count)
	{
		constexpr float StillTime = 120.0f;
		constexpr float TransitionTime = 60.0f;

		_gems = count;
		_gemsLastType = gemType;

		if (_gemsTime < 0.0f) {
			_gemsTime = 0.0f;
		} else if (_gemsTime > TransitionTime) {
			_gemsTime = TransitionTime;
		}

		if (_coinsTime >= 0.0f) {
			if (_coinsTime <= TransitionTime + StillTime) {
				_coinsTime = TransitionTime + StillTime;
			} else {
				_coinsTime = -1.0f;
			}
		}
	}

	void HUD::BeginFadeIn(bool skip)
	{
		_transitionState = TransitionState::FadeIn;
		_transitionTime = 0.0f;
	}

	void HUD::CancelFadeIn()
	{
		if (_transitionState == TransitionState::FadeIn || _transitionState == TransitionState::WaitingForFadeIn) {
			_transitionState = TransitionState::None;
			_transitionTime = 1.0f;
		}
	}

	bool HUD::IsFadingIn() const
	{
		return (_transitionState == TransitionState::FadeIn || _transitionState == TransitionState::WaitingForFadeIn);
	}

	void HUD::BeginFadeOut(float delay)
	{
		if (delay <= 0.0f) {
			_transitionState = TransitionState::FadeOut;
			_transitionTime = 1.0f;
		} else {
			_transitionState = TransitionState::WaitingForFadeOut;
			_transitionTime = delay;
		}
	}

	bool HUD::IsWeaponWheelVisible(std::int32_t playerIndex) const
	{
		return (_weaponWheel[playerIndex].Anim > 0.0f);
	}

	bool HUD::IsWeaponWheelOpen(std::int32_t playerIndex) const
	{
		// A press released before the wheel is half-way in only switches to the next weapon, see PrepareWeaponWheel()
		const auto& state = _weaponWheel[playerIndex];
		return (state.Shown && state.Anim >= WeaponWheelAnimDuration * 0.5f);
	}

#if defined(WITH_DYNAMIC_SPLITSCREEN)
	void HUD::GetElementSizes(Actors::Player* player, ArrayView<Vector2f> sizes)
	{
		using Rendering::HudElement;

		for (Vector2f& size : sizes) {
			size = Vector2f::Zero;
		}
		if (player->_playerType == PlayerType::Spectate) {
			return;
		}

		const std::int32_t timerCount = (player->_activeShield != ShieldType::None ? 1 : 0) + (player->_sugarRushLeft > 0.0f ? 1 : 0);
		const std::int32_t health = player->GetHealth();
		const float livesWidth = (player->GetLives() >= 10 && player->GetLives() != PlayerCarryOver::InfiniteLives ? 74.0f : 64.0f);
		Vector2f& score = sizes[(std::int32_t)HudElement::Score];
		if (PreferencesCache::EnableReforgedHUD) {
			score = Vector2f(84.0f, 20.0f);
			sizes[(std::int32_t)HudElement::Lives] = Vector2f(livesWidth + timerCount * 40.0f, 46.0f);
		} else {
			score = Vector2f(76.0f, 18.0f);
			if (health < 32 || timerCount > 0) {
				// Space for all hearts, so nothing moves when one is lost
				const float healthWidth = (health < 32 ? std::max<std::int32_t>(health, 5) * 16.0f + 6.0f : 0.0f);
				sizes[(std::int32_t)HudElement::Health] = Vector2f(healthWidth + timerCount * 52.0f, timerCount > 0 ? 24.0f : 20.0f);
			}
			sizes[(std::int32_t)HudElement::Lives] = Vector2f(livesWidth, 44.0f);
		}
#if defined(WITH_ANGELSCRIPT)
		float secondsLeft;
		bool isPaused;
		if (_levelHandler->_scripts != nullptr && _levelHandler->_scripts->GetPlayerTimer(player, secondsLeft, isPaused)) {
			score.Y += 26.0f;
		}
#endif
		if (player->_weaponAllowed && player->_playerType != PlayerType::Frog && player->_playerType != PlayerType::Bird) {
			sizes[(std::int32_t)HudElement::Weapon] = Vector2f(72.0f, 28.0f);
		}
	}

	void HUD::GetSharedElementAreas(ArrayView<Rectf> areas)
	{
		for (Rectf& area : areas) {
			area = Rectf();
		}
	}

	bool HUD::HasPlacedElements(const Rendering::PlayerViewport& viewport) const
	{
#if defined(WITH_ANGELSCRIPT)
		if (_levelHandler->_scripts != nullptr && _levelHandler->_scripts->HasHudHooks()) {
			return false;
		}
#endif
		return viewport.IsInCell();
	}
#endif

	void HUD::OnDrawOverview(const Rectf& view, const Rectf& adjustedView, Actors::Player* player)
	{
		std::int32_t charOffset = 0, charOffsetShadow = 0;

		if DEATH_UNLIKELY(player->_playerType == PlayerType::Spectate) {
			// TRANSLATORS: Shown in the HUD while spectating in multiplayer, may be followed by the name of the watched player
			auto spectateText = _("Spectating");
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, spectateText, charOffsetShadow, view.X + 10.0f, view.Y + 6.0f + 2.0f, FontShadowLayer,
								Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.7f, 0.7f, 0.7f, 0.3f, 0.9f);
			}
			_smallFont->DrawString(this, spectateText, charOffset, view.X + 10.0f, view.Y + 6.0f, FontLayer,
							Alignment::TopLeft, Colorf(0.45f, 0.45f, 0.45f), 0.8f, 0.7f, 0.7f, 0.7f, 0.3f, 0.9f);
		}
	}

	void HUD::OnDrawSpectate(const Rectf& view, const Rectf& adjustedView, Actors::Player* player)
	{
		// Nothing to show for a single-player spectator, see MpHUD for the multiplayer one
	}

	void HUD::OnDrawHealth(const Rectf& view, const Rectf& adjustedView, Actors::Player* player)
	{
		float bottom = adjustedView.Y + adjustedView.H;

		AnimState playerIcon;
		switch (player->_playerType) {
			default:
			case PlayerType::Jazz: playerIcon = CharacterJazz; break;
			case PlayerType::Spaz: playerIcon = CharacterSpaz; break;
			case PlayerType::Lori: playerIcon = CharacterLori; break;
			case PlayerType::Frog: playerIcon = CharacterFrog; break;
			case PlayerType::Bird: playerIcon = CharacterBird; break;
			case PlayerType::Bird2: playerIcon = CharacterBird2; break;
		}
		// Either bird shows its own icon, or the one of the character it was if the content has none
		if (player->IsBird() && _metadata->FindAnimation(playerIcon) == nullptr) {
			switch (player->GetPlayerTypeBeforeMorph()) {
				default:
				case PlayerType::Jazz: playerIcon = CharacterJazz; break;
				case PlayerType::Spaz: playerIcon = CharacterSpaz; break;
				case PlayerType::Lori: playerIcon = CharacterLori; break;
			}
		}

		std::int32_t health = player->GetHealth();
		std::int32_t lives = player->GetLives();

#if defined(WITH_ANGELSCRIPT)
		bool shouldDrawHealth = (health < 32 && (_levelHandler->_scripts == nullptr || !_levelHandler->_scripts->OnDraw(this, player, view, Scripting::DrawType::Health)));
		bool shouldDrawLives = (_levelHandler->_scripts == nullptr || !_levelHandler->_scripts->OnDraw(this, player, view, Scripting::DrawType::Lives));
#else
		bool shouldDrawHealth = (health < 32);
		constexpr bool shouldDrawLives = true;
#endif
		if (shouldDrawLives) {
			if constexpr (Font::ShadowsEnabled) {
				DrawElement(playerIcon, -1, adjustedView.X + 38.0f, bottom - 1.0f + 1.6f, ShadowLayer, Alignment::BottomRight, Colorf(0.0f, 0.0f, 0.0f, 0.4f));
			}

			// Recolor the character icon to match the player when it's being recolored; fall back to the plain icon
			std::int32_t paletteOffset = player->GetPaletteOffset();
			bool drawn = false;
			if (paletteOffset >= 0) {
				if (_metadataIndexed == nullptr) {
					_metadataIndexed = ContentResolver::Get().RequestMetadata("UI/HUD"_s, true);
				}
				drawn = DrawElementWithPalette(playerIcon, -1, adjustedView.X + 38.0f, bottom - 1.0f, MainLayer, Alignment::BottomRight, Colorf::White, (float)paletteOffset);
			}
			if (!drawn) {
				DrawElement(playerIcon, -1, adjustedView.X + 38.0f, bottom - 1.0f, MainLayer, Alignment::BottomRight, Colorf::White);
			}
		}

		char stringBuffer[32];
		std::int32_t charOffset = 0;
		std::int32_t charOffsetShadow = 0;

		// If drawing of lives if overriden, fallback to legacy HUD
		if (PreferencesCache::EnableReforgedHUD && shouldDrawLives) {
			if (lives > 0) {
				if (shouldDrawHealth) {
					DrawHealthCarrots(adjustedView.X + 24.0f, bottom - 30.0f, health);
				}

				if (shouldDrawLives) {
					if (lives != PlayerCarryOver::InfiniteLives) {
						stringBuffer[0] = 'x';
						i32tos(player->GetShownLives(), stringBuffer + 1);

						if constexpr (Font::ShadowsEnabled) {
							_smallFont->DrawString(this, stringBuffer, charOffsetShadow, adjustedView.X + 36.0f - 4.0f, bottom - 1.0f + 1.0f, FontShadowLayer,
								Alignment::BottomLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f));
						}
						_smallFont->DrawString(this, stringBuffer, charOffset, adjustedView.X + 36.0f - 4.0f, bottom - 1.0f, FontLayer,
							Alignment::BottomLeft, Font::DefaultColor);
					} else {
						if constexpr (Font::ShadowsEnabled) {
							_smallFont->DrawString(this, "x\u221E", charOffsetShadow, adjustedView.X + 36.0f - 4.0f, bottom - 1.0f + 1.0f, FontShadowLayer,
								Alignment::BottomLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f));
						}
						_smallFont->DrawString(this, "x\u221E", charOffset, adjustedView.X + 36.0f - 4.0f, bottom - 1.0f, FontLayer,
							Alignment::BottomLeft, Font::DefaultColor);
					}
				}
			} else {
				if (shouldDrawHealth) {
					DrawHealthCarrots(adjustedView.X + 24.0f, bottom - 20.0f, health);
				}
			}

			// Timed power-ups share the strip right of the lives counter, each one shifting the next to the right
			float timerX = adjustedView.X + 68.0f;
			if (player->_activeShield != ShieldType::None) {
				i32tos((std::int32_t)ceilf(player->_activeShieldTime * FrameTimer::SecondsPerFrame), stringBuffer);

				if constexpr (Font::ShadowsEnabled) {
					DrawElement(PickupStopwatch, -1, timerX, bottom - 8.0f + 1.6f, ShadowLayer, Alignment::BottomLeft, Colorf(0.0f, 0.0f, 0.0f, 0.3f), 0.6f, 0.6f);
				}
				DrawElement(PickupStopwatch, -1, timerX, bottom - 8.0f, MainLayer, Alignment::BottomLeft, Colorf::White, 0.6f, 0.6f);

				if constexpr (Font::ShadowsEnabled) {
					_smallFont->DrawString(this, stringBuffer, charOffsetShadow, timerX + 16.0f, bottom - 8.0f + 1.0f, FontShadowLayer,
						Alignment::BottomLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.92f);
				}
				_smallFont->DrawString(this, stringBuffer, charOffset, timerX + 16.0f, bottom - 8.0f, FontLayer,
					Alignment::BottomLeft, Font::DefaultColor, 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.92f);

				timerX += 40.0f;
			}

			if (player->_sugarRushLeft > 0.0f) {
				i32tos((std::int32_t)ceilf(player->_sugarRushLeft * FrameTimer::SecondsPerFrame), stringBuffer);

				if constexpr (Font::ShadowsEnabled) {
					DrawElement(PickupStopwatch, -1, timerX, bottom - 8.0f + 1.6f, ShadowLayer, Alignment::BottomLeft, Colorf(0.0f, 0.0f, 0.0f, 0.3f), 0.6f, 0.6f);
				}
				DrawElement(PickupStopwatch, -1, timerX, bottom - 8.0f, MainLayer, Alignment::BottomLeft, Colorf::White, 0.6f, 0.6f);

				if constexpr (Font::ShadowsEnabled) {
					_smallFont->DrawString(this, stringBuffer, charOffsetShadow, timerX + 16.0f, bottom - 8.0f + 1.0f, FontShadowLayer,
						Alignment::BottomLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.92f);
				}
				_smallFont->DrawString(this, stringBuffer, charOffset, timerX + 16.0f, bottom - 8.0f, FontLayer,
					Alignment::BottomLeft, Font::DefaultColor, 0.8f, 0.0f, 0.0f, 0.0f, 0.0f, 0.92f);
			}
		} else {
			if (shouldDrawHealth) {
				for (std::int32_t i = 0; i < health; i++) {
					if constexpr (Font::ShadowsEnabled) {
						DrawElement(Heart, -1, view.X + view.W - 4.0f - (i * 16.0f), view.Y + 4.0f + 1.6f, ShadowLayer, Alignment::TopRight, Colorf(0.0f, 0.0f, 0.0f, 0.3f));
					}
					DrawElement(Heart, -1, view.X + view.W - 4.0f - (i * 16.0f), view.Y + 4.0f, MainLayer, Alignment::TopRight, Colorf::White);
				}
			}

			if (shouldDrawLives) {
				if (lives > 0) {
					if (lives != PlayerCarryOver::InfiniteLives) {
						stringBuffer[0] = 'x';
						i32tos(player->GetShownLives(), stringBuffer + 1);
						if constexpr (Font::ShadowsEnabled) {
							_smallFont->DrawString(this, stringBuffer, charOffsetShadow, adjustedView.X + 36.0f - 4.0f, bottom - 1.0f + 1.0f, FontShadowLayer,
								Alignment::BottomLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f));
						}
						_smallFont->DrawString(this, stringBuffer, charOffset, adjustedView.X + 36.0f - 4.0f, bottom - 1.0f, FontLayer,
							Alignment::BottomLeft, Font::DefaultColor);
					} else {
						if constexpr (Font::ShadowsEnabled) {
							_smallFont->DrawString(this, "x\u221E", charOffsetShadow, adjustedView.X + 36.0f - 4.0f, bottom - 1.0f + 1.0f, FontShadowLayer,
								Alignment::BottomLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f));
						}
						_smallFont->DrawString(this, "x\u221E", charOffset, adjustedView.X + 36.0f - 4.0f, bottom - 1.0f, FontLayer,
							Alignment::BottomLeft, Font::DefaultColor);
					}
				}
			}

			// Timed power-ups share the strip right of the center of the screen, each one shifting the next to the right
			float timerX = view.X + view.W * 0.5f - 30.0f;
			if (player->_activeShield != ShieldType::None) {
				if constexpr (Font::ShadowsEnabled) {
					DrawElement(PickupStopwatch, -1, timerX, view.Y + 1.0f + 1.6f, ShadowLayer, Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.3f));
				}
				DrawElement(PickupStopwatch, -1, timerX, view.Y + 1.0f, MainLayer, Alignment::TopLeft, Colorf::White);

				i32tos((std::int32_t)ceilf(player->_activeShieldTime * FrameTimer::SecondsPerFrame), stringBuffer);
				if constexpr (Font::ShadowsEnabled) {
					_smallFont->DrawString(this, stringBuffer, charOffsetShadow, timerX + 24.0f, view.Y + 6.0f + 1.0f,
						FontShadowLayer, Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f));
				}
				_smallFont->DrawString(this, stringBuffer, charOffset, timerX + 24.0f, view.Y + 6.0f,
					FontLayer, Alignment::TopLeft, Font::DefaultColor);

				timerX += 52.0f;
			}

			if (player->_sugarRushLeft > 0.0f) {
				if constexpr (Font::ShadowsEnabled) {
					DrawElement(PickupStopwatch, -1, timerX, view.Y + 1.0f + 1.6f, ShadowLayer, Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.3f));
				}
				DrawElement(PickupStopwatch, -1, timerX, view.Y + 1.0f, MainLayer, Alignment::TopLeft, Colorf::White);

				i32tos((std::int32_t)ceilf(player->_sugarRushLeft * FrameTimer::SecondsPerFrame), stringBuffer);
				if constexpr (Font::ShadowsEnabled) {
					_smallFont->DrawString(this, stringBuffer, charOffsetShadow, timerX + 24.0f, view.Y + 6.0f + 1.0f,
						FontShadowLayer, Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f));
				}
				_smallFont->DrawString(this, stringBuffer, charOffset, timerX + 24.0f, view.Y + 6.0f,
					FontLayer, Alignment::TopLeft, Font::DefaultColor);
			}
		}
	}

	void HUD::OnDrawPlayerTimer(const Rectf& view, Actors::Player* player)
	{
#if defined(WITH_ANGELSCRIPT)
		float secondsLeft;
		bool isPaused;
		if (_levelHandler->_scripts == nullptr || !_levelHandler->_scripts->GetPlayerTimer(player, secondsLeft, isPaused) ||
			_levelHandler->_scripts->OnDraw(this, player, view, Scripting::DrawType::PlayerTimer)) {
			return;
		}

		// Minutes and seconds at the top of the view, below the timers of the power-ups the original HUD shows there
		std::int32_t totalSeconds = (std::int32_t)ceilf(secondsLeft);
		char stringBuffer[32];
		std::size_t length = formatInto(stringBuffer, "{}:{:.2}", totalSeconds / 60, totalSeconds % 60);
		float x = view.X + view.W * 0.5f;
		float y = view.Y + (PreferencesCache::EnableReforgedHUD ? 14.0f : 34.0f);
		// The last 10 seconds of a running timer are red
		Colorf color = (!isPaused && totalSeconds <= 10 ? Colorf(0.94f, 0.36f, 0.32f) : Font::DefaultColor);

		std::int32_t charOffset = 0;
		std::int32_t charOffsetShadow = 0;
		if constexpr (Font::ShadowsEnabled) {
			_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, x, y + 1.0f, FontShadowLayer,
				Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 1.2f, 0.0f, 0.0f, 0.0f, 0.0f, 0.88f);
		}
		_smallFont->DrawString(this, { stringBuffer, length }, charOffset, x, y, FontLayer,
			Alignment::Center, color, 1.2f, 0.0f, 0.0f, 0.0f, 0.0f, 0.88f);
#endif
	}

	void HUD::OnDrawScore(const Rectf& view, Actors::Player* player)
	{
#if defined(WITH_ANGELSCRIPT)
		if (_levelHandler->_scripts != nullptr) {
			bool scoreDrawn = _levelHandler->_scripts->OnDraw(this, player, view, Scripting::DrawType::Score);
			_levelHandler->_scripts->OnDraw(this, player, view, Scripting::DrawType::GameModeHUD);
			if (scoreDrawn) {
				return;
			}
		}
#endif

		char stringBuffer[32];
		std::int32_t charOffset = 0;
		std::int32_t charOffsetShadow = 0;

		if (PreferencesCache::EnableReforgedHUD) {
			if constexpr (Font::ShadowsEnabled) {
				DrawElement(PickupFood, -1, view.X + 3.0f, view.Y + 3.0f + 1.6f, ShadowLayer, Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.4f));
			}
			DrawElement(PickupFood, -1, view.X + 3.0f, view.Y + 3.0f, MainLayer, Alignment::TopLeft, Colorf::White);

			std::size_t length = formatInto(stringBuffer, "{:.8}", player->GetScore());
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, view.X + 14.0f, view.Y + 5.0f + 1.0f, FontShadowLayer,
					Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.88f);
			}
			_smallFont->DrawString(this, { stringBuffer, length }, charOffset, view.X + 14.0f, view.Y + 5.0f, FontLayer,
				Alignment::TopLeft, Font::DefaultColor, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.88f);
		} else {
			std::size_t length = formatInto(stringBuffer, "{:.8}", player->GetScore());
			if constexpr (Font::ShadowsEnabled) {
				_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, view.X + 4.0f, view.Y + 1.0f + 1.0f, FontShadowLayer,
					Alignment::TopLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 1.2f, 0.0f, 0.0f, 0.0f, 0.0f, 0.88f);
			}
			_smallFont->DrawString(this, { stringBuffer, length }, charOffset, view.X + 4.0f, view.Y + 1.0f, FontLayer,
				Alignment::TopLeft, Font::DefaultColor, 1.2f, 0.0f, 0.0f, 0.0f, 0.0f, 0.88f);
		}
	}

	void HUD::OnDrawWeaponAmmo(const Rectf& adjustedView, Actors::Player* player)
	{
#if defined(WITH_ANGELSCRIPT)
		if (_levelHandler->_scripts != nullptr && _levelHandler->_scripts->OnDraw(this, player, adjustedView, Scripting::DrawType::WeaponAmmo)) {
			return;
		}
#endif

		// The frog and the first bird have no weapon, the second bird shoots the player's
		if (!player->_weaponAllowed || player->_playerType == PlayerType::Frog || player->_playerType == PlayerType::Bird) {
			return;
		}

		float right = adjustedView.X + adjustedView.W;
		float bottom = adjustedView.Y + adjustedView.H;

		WeaponType weapon = player->_currentWeapon;
		Vector2f pos = Vector2f(right - 40.0f, bottom - 2.0f);
		AnimState currentWeaponAnim = GetCurrentWeapon(player, weapon, pos);

		char stringBuffer[32];
		StringView ammoCount = FormatAmmoCount(player, weapon, stringBuffer);

		std::int32_t charOffset = 0;
		if constexpr (Font::ShadowsEnabled) {
			std::int32_t charOffsetShadow = 0;
			_smallFont->DrawString(this, ammoCount, charOffsetShadow, right - 40.0f, bottom - 2.0f + 1.0f, FontShadowLayer,
				Alignment::BottomLeft, Colorf(0.0f, 0.0f, 0.0f, 0.32f), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.96f);
		}
		_smallFont->DrawString(this, ammoCount, charOffset, right - 40.0f, bottom - 2.0f, FontLayer,
			Alignment::BottomLeft, Font::DefaultColor, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.96f);

		if (const GraphicResource* customIcon = FindCustomWeaponIcon(player, weapon)) {
			pos = Vector2f(right - 40.0f, bottom - 2.0f);
			if (customIcon->Base->FrameDimensions.Y < 20) {
				pos.Y -= roundFast((20 - customIcon->Base->FrameDimensions.Y) * 0.5f);
			}
			if constexpr (Font::ShadowsEnabled) {
				DrawGraphics(customIcon, -1, pos.X, pos.Y + 1.6f, ShadowLayer, Alignment::BottomRight, Colorf(0.0f, 0.0f, 0.0f, 0.4f));
			}
			DrawGraphics(customIcon, -1, pos.X, pos.Y, MainLayer, Alignment::BottomRight, Colorf::White);
			return;
		}
#if defined(WITH_ANGELSCRIPT)
		// A weapon of the script shows its own sprite, when the hook of the weapons leaves the HUD to the game
		if (_levelHandler->_scripts != nullptr && _levelHandler->_scripts->DrawWeaponIcon(this, player, weapon, Vector2f(right - 40.0f, bottom - 2.0f),
			false, MainLayer, Font::ShadowsEnabled ? std::int32_t(ShadowLayer) : -1, 1.0f, 1.0f)) {
			return;
		}
#endif

		auto* res = _metadata->FindAnimation(currentWeaponAnim);
		if (res != nullptr) {
			if (res->Base->FrameDimensions.Y < 20) {
				pos.Y -= roundFast((20 - res->Base->FrameDimensions.Y) * 0.5f);
			}

			if constexpr (Font::ShadowsEnabled) {
				DrawElement(currentWeaponAnim, -1, pos.X, pos.Y + 1.6f, ShadowLayer, Alignment::BottomRight, Colorf(0.0f, 0.0f, 0.0f, 0.4f));
			}

			// The Blaster icon is tinted with the player's colors (like the character icon), so recolor it to match
			// when the player is being recolored; every other weapon has fixed colors and uses the plain (baked) icon.
			bool drawn = false;
			if (weapon == WeaponType::Blaster) {
				std::int32_t paletteOffset = player->GetPaletteOffset();
				if (paletteOffset >= 0) {
					if (_metadataIndexed == nullptr) {
						_metadataIndexed = ContentResolver::Get().RequestMetadata("UI/HUD"_s, true);
					}
					drawn = DrawElementWithPalette(currentWeaponAnim, -1, pos.X, pos.Y, MainLayer, Alignment::BottomRight, Colorf::White, (float)paletteOffset);
				}
			}
			if (!drawn) {
				DrawElement(currentWeaponAnim, -1, pos.X, pos.Y, MainLayer, Alignment::BottomRight, Colorf::White);
			}
		}
	}

	void HUD::OnDrawActiveBoss(const Rectf& adjustedView)
	{
		// The boss is server-authoritative in online sessions, so the health comes from the level handler (which
		// reports either the local boss actor or the values synchronized from the server) instead of from _activeBoss
		std::int32_t bossHealth, bossMaxHealth;
		if (!_levelHandler->GetActiveBossHealth(bossHealth, bossMaxHealth)) {
			return;
		}

		// The bar hangs a tenth of the way down from the top of the view, so its resting place is measured from
		// the top edge rather than from the bottom (which is what it was derived from while the rectangle
		// always started at zero) - otherwise a top inset would push it down by the inset twice over
		float top = adjustedView.Y;
		float restY = top + adjustedView.H * 0.1f;
		float centerX = adjustedView.X + adjustedView.W * 0.5f;

		constexpr float TransitionTime = 60.0f;
		float y, alpha;
		if (_activeBossTime < TransitionTime) {
			y = (TransitionTime - _activeBossTime) / 8.0f;
			y = restY - (y * y);
			alpha = std::max(_activeBossTime / TransitionTime, 0.0f);
		} else {
			y = restY;
			alpha = 1.0f;
		}

		float perc = 0.08f + 0.84f * std::min(std::max((float)bossHealth / (float)bossMaxHealth, 0.0f), 1.0f);

		if constexpr (Font::ShadowsEnabled) {
			DrawElement(BossHealthBar, 0, centerX, y + 2.0f, ShadowLayer, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.1f * alpha));
			DrawElement(BossHealthBar, 0, centerX, y + 1.0f, ShadowLayer, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, 0.2f * alpha));
		}

		DrawElement(BossHealthBar, 0, centerX, y, MainLayer, Alignment::Center, Colorf(1.0f, 1.0f, 1.0f, alpha));
		DrawElementClipped(BossHealthBar, 1, centerX, y, MainLayer + 2, Alignment::Center, Colorf(1.0f, 1.0f, 1.0f, alpha), perc, 1.0f);
	}

	void HUD::OnDrawLevelText(int32_t& charOffset)
	{
		constexpr float StillTime = 350.0f;
		constexpr float TransitionTime = 100.0f;
		constexpr float TotalTime = StillTime + TransitionTime * 2.0f;

		if (_levelTextTime < 0.0f) {
			return;
		}

		float offset;
		if (_levelTextTime < TransitionTime) {
			offset = powf((TransitionTime - _levelTextTime) / 12.0f, 3);
		} else if (_levelTextTime > TransitionTime + StillTime) {
			offset = -powf((_levelTextTime - TransitionTime - StillTime) / 12.0f, 3);
		} else {
			offset = 0;
		}

		// The scale is a legibility threshold for a small display, so it stays keyed to the display and not to
		// the rectangle the text is laid out in
		float textScale = (ViewSize.X >= 360 ? 1.0f : 0.8f) * _levelTextScale;

		Rectf safeView = GetSafeView();
		float x = safeView.X + safeView.W * 0.5f + offset;
		float y = safeView.Y + safeView.H * 0.04f;

		if constexpr (Font::ShadowsEnabled) {
			std::int32_t charOffsetShadow = charOffset;
			_smallFont->DrawString(this, _levelText, charOffsetShadow, x, y + 2.5f, 50,
				Alignment::Top, Colorf(0.0f, 0.0f, 0.0f, 0.3f), textScale, 0.72f, 0.8f, 0.8f);
		}
		_smallFont->DrawString(this, _levelText, charOffset, x, y, 60,
			Alignment::Top, Font::DefaultColor, textScale, 0.72f, 0.8f, 0.8f);

		if (_levelTextTime > TotalTime) {
			_levelTextTime = -1.0f;
			_levelText = {};
		}
	}

	void HUD::OnDrawCoins(const Rectf& view, std::int32_t& charOffset)
	{
		constexpr float StillTime = 120.0f;
		constexpr float TransitionTime = 60.0f;
		constexpr float TotalTime = StillTime + TransitionTime * 2.0f;

		if (_coinsTime < 0.0f) {
			return;
		}

		float offset, alpha;
		if (_coinsTime < TransitionTime) {
			offset = (TransitionTime - _coinsTime) / 10.0f;
			offset = -(offset * offset);
			alpha = std::max(_coinsTime / TransitionTime, 0.1f);
		} else if (_coinsTime > TransitionTime + StillTime) {
			offset = (_coinsTime - TransitionTime - StillTime) / 10.0f;
			offset = (offset * offset);
			alpha = (TotalTime - _coinsTime) / TransitionTime;
		} else {
			offset = 0.0f;
			alpha = 1.0f;
		}

		float alpha2 = alpha * alpha;
		if constexpr (Font::ShadowsEnabled) {
			DrawElement(PickupCoin, -1, view.X + view.W * 0.5f, view.Y + view.H * 0.92f + 2.5f + offset, ShadowLayer,
				Alignment::Right, Colorf(0.0f, 0.0f, 0.0f, 0.2f * alpha), 0.8f, 0.8f);
		}
		DrawElement(PickupCoin, -1, view.X + view.W * 0.5f, view.Y + view.H * 0.92f + offset, MainLayer,
			Alignment::Right, Colorf(1.0f, 1.0f, 1.0f, alpha2), 0.8f, 0.8f);

		char stringBuffer[32];
		std::size_t length = formatInto(stringBuffer, "x{}", _coins);

		if constexpr (Font::ShadowsEnabled) {
			std::int32_t charOffsetShadow = charOffset;
			_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, view.X + view.W * 0.5f, view.Y + view.H * 0.92f + 2.5f + offset, FontShadowLayer,
				Alignment::Left, Colorf(0.0f, 0.0f, 0.0f, 0.3f * alpha), 1.0f, 0.0f, 0.0f, 0.0f);
		}

		Colorf fontColor = Font::DefaultColor;
		fontColor.SetAlpha(alpha2);
		_smallFont->DrawString(this, { stringBuffer, length }, charOffset, view.X + view.W * 0.5f, view.Y + view.H * 0.92f + offset, FontLayer,
			Alignment::Left, fontColor, 1.0f, 0.0f, 0.0f, 0.0f);

		if (_coinsTime > TotalTime) {
			_coinsTime = -1.0f;
		}
	}

	void HUD::OnDrawGems(const Rectf& view, std::int32_t& charOffset)
	{
		constexpr float StillTime = 120.0f;
		constexpr float TransitionTime = 60.0f;
		constexpr float TotalTime = StillTime + TransitionTime * 2.0f;

		if (_gemsTime < 0.0f) {
			return;
		}

		float offset, alpha;
		if (_gemsTime < TransitionTime) {
			offset = (TransitionTime - _gemsTime) / 10.0f;
			offset = -(offset * offset);
			alpha = std::max(_gemsTime / TransitionTime, 0.1f);
		} else if (_gemsTime > TransitionTime + StillTime) {
			offset = (_gemsTime - TransitionTime - StillTime) / 10.0f;
			offset = (offset * offset);
			alpha = (TotalTime - _gemsTime) / TransitionTime;
		} else {
			offset = 0.0f;
			alpha = 1.0f;
		}

		AnimState animState = (AnimState)((std::uint32_t)PickupGemRed + _gemsLastType);
		float alpha2 = alpha * alpha;
		if constexpr (Font::ShadowsEnabled) {
			DrawElement(animState, -1, view.X + view.W * 0.5f, view.Y + view.H * 0.92f + 2.5f + offset, ShadowLayer, Alignment::Right,
				Colorf(0.0f, 0.0f, 0.0f, 0.4f * alpha2), 0.8f, 0.8f);
		}
		DrawElement(animState, -1, view.X + view.W * 0.5f, view.Y + view.H * 0.92f + offset, MainLayer, Alignment::Right,
			Colorf(1.0f, 1.0f, 1.0f, 0.8f * alpha2), 0.8f, 0.8f);

		char stringBuffer[32];
		std::size_t length = formatInto(stringBuffer, "x{}", _gems);

		if constexpr (Font::ShadowsEnabled) {
			std::int32_t charOffsetShadow = charOffset;
			_smallFont->DrawString(this, { stringBuffer, length }, charOffsetShadow, view.X + view.W * 0.5f, view.Y + view.H * 0.92f + 2.5f + offset, FontShadowLayer,
				Alignment::Left, Colorf(0.0f, 0.0f, 0.0f, 0.3f * alpha), 1.0f, 0.0f, 0.0f, 0.0f);
		}

		Colorf fontColor = Font::DefaultColor;
		fontColor.SetAlpha(alpha2);
		_smallFont->DrawString(this, { stringBuffer, length }, charOffset, view.X + view.W * 0.5f, view.Y + view.H * 0.92f + offset, FontLayer,
			Alignment::Left, fontColor, 1.0f, 0.0f, 0.0f, 0.0f);

		if (_gemsTime > TotalTime) {
			_gemsTime = -1.0f;
		}
	}

	bool HUD::IsPerformanceOverlayHidden() const
	{
		// The table is drawn above everything but the transition, so it would cover the in-game menu and the console
		return (_levelHandler->_pauseMenu != nullptr || (_levelHandler->_console != nullptr && _levelHandler->_console->IsVisible()));
	}

	void HUD::OnAddPerformanceMetrics(PerformanceOverlay& overlay)
	{
		// Every actor updates, collides and draws every frame, so the count is what Logic and Visit mostly scale with
		char value[16];
		overlay.AddRow("Actors"_s, { value, formatInto(value, "{}", _levelHandler->_actors.size()) });

#if defined(WITH_ANGELSCRIPT)
		if (_levelHandler->_scripts != nullptr) {
			asUINT gcObjects = 0;
			_levelHandler->_scripts->GetEngine()->GetGCStatistics(&gcObjects);
			overlay.AddRow("GC objects"_s, { value, formatInto(value, "{}", gcObjects) });
		}
#endif
	}

#if defined(NCINE_HAS_TOUCH_CONTROLS)
	TouchButtonSlot HUD::GetTouchButtonSlot(std::uint32_t buttonIndex)
	{
		// Mirrors the order of RefreshTouchButtons(): D-pad (0-4), Fire, Jump, Run, ChangeWeapon, Menu, Console
		if (buttonIndex <= 4) {
			return TouchButtonSlot::Dpad;
		}
		switch (buttonIndex) {
			case 5: return TouchButtonSlot::Fire;
			case 6: return TouchButtonSlot::Jump;
			case 7: return TouchButtonSlot::Run;
			case 8: return TouchButtonSlot::ChangeWeapon;
			case 9: return TouchButtonSlot::Menu;
			default: return TouchButtonSlot::Console;
		}
	}

	void HUD::OnDrawTouchButtons(Actors::Player* player)
	{
		bool isConsoleVisible = _levelHandler->_console->IsVisible();
		for (std::uint32_t bi = 0; bi < TouchButtonsCount; bi++) {
			auto& button = _touchButtons[bi];

			// In joystick mode, skip the D-pad visual (indices 0-4); joystick is drawn separately
			if (PreferencesCache::EnableTouchJoystick && bi <= 4) {
				continue;
			}

			if (player == nullptr && button.Action != PlayerAction::Menu && button.Action != PlayerAction::Console) {
				continue;
			}
			// A spectator has no weapons
			if (button.Action == PlayerAction::ChangeWeapon && player != nullptr && player->_playerType == PlayerType::Spectate) {
				continue;
			}

			Texture* texture = nullptr;
			if (isConsoleVisible) {
				// Show only Close button if console is open
				if (button.Action != PlayerAction::Menu) {
					continue;
				}
				if (auto anim = _metadata->FindAnimation(TouchClose)) {
					texture = anim->Base->TextureDiffuse.get();
				}
			} else {
#	if defined(NCINE_HAS_NATIVE_BACK_BUTTON)
				if (button.Action == PlayerAction::Menu && PreferencesCache::UseNativeBackButton) {
					continue;
				}
#	endif
				if (button.State != AnimState::Default) {
					if (auto* anim = _metadata->FindAnimation(button.State)) {
						texture = anim->Base->TextureDiffuse.get();
					}
				}
			}

			if (texture == nullptr) {
				continue;
			}

			float x = button.Left;
			float y = button.Top;
			if ((button.Align & Alignment::Right) == Alignment::Right) {
				x = ViewSize.X - button.Width * 0.5f - x;
			} else if ((button.Align & Alignment::Left) == Alignment::Left) {
				x = x + button.Width * 0.5f;
			} else {
				x = ViewSize.X / 2;
			}
			if ((button.Align & Alignment::Bottom) == Alignment::Bottom) {
				y = ViewSize.Y - button.Height * 0.5f - y;
			} else {
				y = y + button.Height * 0.5f;
			}

			Colorf color = (button.Action == PlayerAction::Run && player != nullptr && player->_isRunPressed ? Colorf(0.6f, 0.6f, 0.6f) : Colorf::White);
			color.A = PreferencesCache::TouchButtons[(std::size_t)GetTouchButtonSlot(bi)].Opacity;

			DrawTexture(*texture, Vector2f(roundFast(x - button.Width * 0.5f), roundFast(y - button.Height * 0.5f)),
				TouchButtonsLayer, Vector2f(button.Width, button.Height), Vector4f(1.0f, 0.0f, 1.0f, 0.0f), color);
		}

		// Floating analog joystick overlay (replaces D-pad in joystick mode)
		if (PreferencesCache::EnableTouchJoystick && _joystickActive) {
			Vector2f diff = _joystickCurrent - _joystickOrigin;
			float dist = diff.Length();
			Vector2f thumbPos = _joystickOrigin + (dist > _joystickMaxRadius ? diff / dist * _joystickMaxRadius : diff);
			DrawJoystick(_joystickOrigin.X, _joystickOrigin.Y, _joystickMaxRadius, _joystickMaxRadius * 0.75f,
				thumbPos.X, thumbPos.Y, PreferencesCache::TouchButtons[(std::size_t)TouchButtonSlot::Dpad].Opacity);
		}
	}
#endif

	Rectf HUD::GetSafeView() const
	{
		Rectf safeView = PreferencesCache::ApplySafeArea(Rectf(0.0f, 0.0f, (float)ViewSize.X, (float)ViewSize.Y), ViewSize);
		// Nothing goes into the bars at the sides of the world
		safeView.Intersect(_levelHandler->GetHudGameArea());
		return safeView;
	}

	Input::InputDeviceType HUD::GetLastInputDevice(std::int32_t playerIndex) const
	{
		if (playerIndex < 0 || playerIndex >= ControlScheme::MaxSupportedPlayers) {
			playerIndex = 0;
		}
		return _levelHandler->_playerInputs[playerIndex].LastDevice;
	}

#if defined(NCINE_HAS_TOUCH_CONTROLS)
	bool HUD::GetTouchPauseButtonRect(Rectf& bounds) const
	{
		if (_touchButtonsTimer <= 0.0f) {
			return false;
		}

		// The pause/menu button is touch button 9 (see RefreshTouchButtons())
		const auto& button = _touchButtons[9];
		if (button.Action != PlayerAction::Menu || button.State == AnimState::Default) {
			return false;
		}
#	if defined(NCINE_HAS_NATIVE_BACK_BUTTON)
		if (PreferencesCache::UseNativeBackButton) {
			// Handled by the platform's native back button, so nothing is drawn here
			return false;
		}
#	endif

		// Resolve the on-screen center from the alignment, exactly as OnDrawTouchButtons() does
		float x;
		if ((button.Align & Alignment::Right) == Alignment::Right) {
			x = ViewSize.X - button.Width * 0.5f - button.Left;
		} else if ((button.Align & Alignment::Left) == Alignment::Left) {
			x = button.Left + button.Width * 0.5f;
		} else {
			x = ViewSize.X / 2;
		}
		float y;
		if ((button.Align & Alignment::Bottom) == Alignment::Bottom) {
			y = ViewSize.Y - button.Height * 0.5f - button.Top;
		} else {
			y = button.Top + button.Height * 0.5f;
		}

		bounds = Rectf(x - button.Width * 0.5f, y - button.Height * 0.5f, button.Width, button.Height);
		return true;
	}
#endif

	void HUD::DrawHealthCarrots(float x, float y, std::int32_t health)
	{
		constexpr Colorf CarrotShadowColor = Colorf(0.0f, 0.0f, 0.0f, 0.5f);

		std::int32_t lastCarrotIdx = 0;
		float lastCarrotOffset = 0.0f;
		float scale = 0.5f;
		float angleBase1 = sinApprox(AnimTime * 10.0f) * fDegToRad;
		float angleBase2 = sinApprox(AnimTime * 12.0f + 3.0f) * fDegToRad;
		float angleBase3 = sinApprox(AnimTime * 11.0f + 7.0f) * fDegToRad;

		// Limit frame rate of carrot movement
		angleBase1 = roundFast(angleBase1 * 3.0f * fRadToDeg) / (3.0f * fRadToDeg);
		angleBase2 = roundFast(angleBase2 * 3.0f * fRadToDeg) / (3.0f * fRadToDeg);
		angleBase3 = roundFast(angleBase3 * 3.0f * fRadToDeg) / (3.0f * fRadToDeg);

		if (health >= 1) {
			float angle = angleBase1 * (health > 1 ? -6.0f : -14.0f) + 0.2f;
			if constexpr (Font::ShadowsEnabled) {
				DrawElement(PickupCarrot, 1, x + 1.0f - 1.0f, y + 2.0f + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
				DrawElement(PickupCarrot, 1, x + 1.0f + 1.0f, y + 2.0f + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
			}
			DrawElement(PickupCarrot, 1, x + 1.0f, y + 2.0f, FontLayer + lastCarrotIdx * 2 + 1, Alignment::Left, Colorf::White, scale, scale, false, angle);
			lastCarrotIdx++;
			lastCarrotOffset = 7.0f;
		}
		if (health >= 3) {
			float angle = angleBase3 * 10.0f;
			lastCarrotOffset -= 1.0f;
			if constexpr (Font::ShadowsEnabled) {
				DrawElement(PickupCarrot, 2, x + lastCarrotOffset - 1.0f, y + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
				DrawElement(PickupCarrot, 2, x + lastCarrotOffset + 1.0f, y + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
			}
			DrawElement(PickupCarrot, 2, x + lastCarrotOffset, y, FontLayer + lastCarrotIdx * 2 + 1, Alignment::Left, Colorf::White, scale, scale, false, angle);
			lastCarrotIdx++;
			lastCarrotOffset += 6.0f;
		}
		if (health >= 2) {
			float angle = angleBase2 * -6.0f + 0.2f;
			if constexpr (Font::ShadowsEnabled) {
				DrawElement(PickupCarrot, 2, x + lastCarrotOffset - 1.0f, y + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
				DrawElement(PickupCarrot, 2, x + lastCarrotOffset + 1.0f, y + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
			}
			DrawElement(PickupCarrot, 2, x + lastCarrotOffset, y, FontLayer + lastCarrotIdx * 2 + 1, Alignment::Left, Colorf::White, scale, scale, false, angle);
			lastCarrotIdx++;
			lastCarrotOffset = 17.0f;
		}
		if (health >= 6) {
			for (std::int32_t i = 0; i < health - 5; i++) {
				float angle = ((i % 3) == 1 ? angleBase2 : angleBase3) * (4.0f + ((i * 7) % 6));
				if ((i % 2) == 1) {
					angle = -angle;
				}

				if constexpr (Font::ShadowsEnabled) {
					DrawElement(PickupCarrot, 2, x + lastCarrotOffset - 1.0f, y + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
					DrawElement(PickupCarrot, 2, x + lastCarrotOffset + 1.0f, y + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
				}
				DrawElement(PickupCarrot, 2, x + lastCarrotOffset, y, FontLayer + lastCarrotIdx * 2 + 1, Alignment::Left, Colorf::White, scale, scale, false, angle);
				lastCarrotIdx++;
				lastCarrotOffset += 5.0f;
			}
		}
		if (health >= 5) {
			float angle = angleBase1 * 10.0f;
			lastCarrotOffset -= 1.0f;
			if constexpr (Font::ShadowsEnabled) {
				DrawElement(PickupCarrot, 3, x + lastCarrotOffset - 1.0f, y + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
				DrawElement(PickupCarrot, 3, x + lastCarrotOffset + 1.0f, y + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
			}
			DrawElement(PickupCarrot, 3, x + lastCarrotOffset, y, FontLayer + lastCarrotIdx * 2 + 1, Alignment::Left, Colorf::White, scale, scale, false, angle);
			lastCarrotIdx++;
			lastCarrotOffset += 5.0f;
		}
		if (health >= 4) {
			float angle = angleBase2 * -6.0f - 0.4f;
			lastCarrotOffset -= 2.0f;
			if constexpr (Font::ShadowsEnabled) {
				DrawElement(PickupCarrot, 5, x + lastCarrotOffset - 1.0f, y + 2.0f + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
				DrawElement(PickupCarrot, 5, x + lastCarrotOffset + 1.0f, y + 2.0f + 1.0f, FontLayer + lastCarrotIdx * 2, Alignment::Left, CarrotShadowColor, scale, scale, false, angle);
			}
			DrawElement(PickupCarrot, 5, x + lastCarrotOffset, y + 2.0f, FontLayer + lastCarrotIdx * 2 + 1, Alignment::Left, Colorf::White, scale, scale, false, angle);
			lastCarrotIdx++;
		}
	}

	void HUD::DrawViewportSeparators(Canvas* canvas, LevelHandler* levelHandler, std::uint16_t z, float shadowAlpha, float lightAlpha)
	{
		auto& viewports = levelHandler->_assignedViewports;
		std::size_t count = viewports.size();
		if (count < 2 || viewports[0]->IsInCell()) {
			return;
		}

		// Where the first viewport ends, inside the part of the view the world is shown in
		Rectf area = levelHandler->GetHudGameArea();
		Rectf first = viewports[0]->GetHudBounds();
		float splitX = first.X + first.W;
		float splitY = first.Y + first.H;
		bool vertical = (count >= 3 || PreferencesCache::PreferVerticalSplitscreen);
		bool horizontal = (count >= 3 || !PreferencesCache::PreferVerticalSplitscreen);

		if (count == 3) {
			canvas->DrawSolid(Vector2f(splitX, splitY), z, Vector2f(area.X + area.W - splitX, area.Y + area.H - splitY), Colorf::Black);
		}
		if (vertical) {
			canvas->DrawSolid(Vector2f(splitX - 1.0f, area.Y), z, Vector2f(1.0f, area.H), Colorf(0.0f, 0.0f, 0.0f, shadowAlpha));
			canvas->DrawSolid(Vector2f(splitX, area.Y), z, Vector2f(1.0f, area.H), Colorf(1.0f, 1.0f, 1.0f, lightAlpha), BlendMode::Additive);
		}
		if (horizontal) {
			canvas->DrawSolid(Vector2f(area.X, splitY - 1.0f), z, Vector2f(area.W, 1.0f), Colorf(1.0f, 1.0f, 1.0f, lightAlpha), BlendMode::Additive);
			canvas->DrawSolid(Vector2f(area.X, splitY), z, Vector2f(area.W, 1.0f), Colorf(0.0f, 0.0f, 0.0f, shadowAlpha));
		}
	}

	void HUD::DrawElement(AnimState state, std::int32_t frame, float x, float y, std::uint16_t z, Alignment align, const Colorf& color, float scaleX, float scaleY, bool additiveBlending, float angle)
	{
		DrawGraphics(_metadata->FindAnimation(state), frame, x, y, z, align, color, scaleX, scaleY, additiveBlending, angle);
	}

	StringView HUD::FormatAmmoCount(Actors::Player* player, WeaponType weapon, char (&buffer)[32])
	{
		std::uint16_t ammo = player->_inventory.WeaponAmmo[(std::int32_t)weapon];
		if (ammo == UINT16_MAX) {
			return "x∞"_s;
		}
		// The ammo a pickup gives is multiplied, so is the count shown divided (see WeaponOptions::Multiplier)
		std::int32_t multiplier = std::max<std::int32_t>(_levelHandler->GetWeaponDefinition(weapon).Options.Multiplier, 1);
		buffer[0] = 'x';
		i32tos(ammo / (256 * multiplier), buffer + 1);
		return buffer;
	}

	const GraphicResource* HUD::FindCustomWeaponIcon(Actors::Player* player, WeaponType weapon)
	{
		if (weapon >= WeaponType::Count) {
			return nullptr;
		}
		const CustomWeaponOptions& custom = _levelHandler->GetWeaponDefinition(weapon).GetCustom();
		bool powered = ((player->_inventory.WeaponUpgrades[(std::int32_t)weapon] & 0x01) != 0);
		const WeaponSprite& sprite = (powered && !custom.HudIconPowered.IsEmpty() ? custom.HudIconPowered : custom.HudIcon);
		if (sprite.IsEmpty()) {
			return nullptr;
		}
		Metadata* metadata = ContentResolver::Get().RequestMetadata(_levelHandler->GetWeapons().GetSpriteMetadataPath(sprite));
		if (metadata == nullptr) {
			return nullptr;
		}
		const GraphicResource* res = metadata->FindAnimation(AnimState(sprite.AnimState));
		return (res != nullptr && res->Base != nullptr && res->Base->TextureDiffuse != nullptr ? res : nullptr);
	}

	void HUD::DrawGraphics(const GraphicResource* res, std::int32_t frame, float x, float y, std::uint16_t z, Alignment align, const Colorf& color, float scaleX, float scaleY, bool additiveBlending, float angle, bool singleColor)
	{
		if (res == nullptr || res->Base == nullptr || res->Base->TextureDiffuse == nullptr) {
			return;
		}

		if (frame < 0) {
			frame = res->GetFrameForTime(AnimTime);
		}

		GenericGraphicResource* base = res->Base;
		Vector2f cellSize = Vector2f(base->FrameDimensions.X * scaleX, base->FrameDimensions.Y * scaleY);
		Vector2f adjustedPos = ApplyAlignment(align, Vector2f(x, y), cellSize);

		Vector2i texSize = base->TextureDiffuse->GetSize();
		Recti frameRect = base->GetFrameRect(frame);
		// A trimmed frame covers less than its cell, so it keeps the cell's alignment and shifts
		// into place instead of being stretched over the whole cell
		Vector2i frameOffset = base->GetFrameOffset(frame);
		Vector2f size = Vector2f(frameRect.W * scaleX, frameRect.H * scaleY);
		adjustedPos += Vector2f(frameOffset.X * scaleX, frameOffset.Y * scaleY);
		Vector4f texCoords = Vector4f(
			float(frameRect.W) / float(texSize.X),
			float(frameRect.X) / float(texSize.X),
			float(frameRect.H) / float(texSize.Y),
			float(frameRect.Y) / float(texSize.Y)
		);

		std::int32_t paletteOffset = ((base->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed ? res->PaletteOffset : -1);
		Shader* shader = (singleColor ? ContentResolver::Get().GetShader(paletteOffset >= 0 ? PrecompiledShader::WhiteMaskPalette : PrecompiledShader::WhiteMask) : nullptr);
		DrawTexture(*base->TextureDiffuse.get(), adjustedPos, z, size, texCoords, color, additiveBlending ? BlendMode::Additive : BlendMode::Normal, angle, paletteOffset, shader);
	}

	bool HUD::DrawElementWithPalette(AnimState state, std::int32_t frame, float x, float y, std::uint16_t z, Alignment align, const Colorf& color, float paletteOffset, float scaleX, float scaleY)
	{
		if (_metadataIndexed == nullptr) {
			return false;
		}
		auto* res = _metadataIndexed->FindAnimation(state);
		if (res == nullptr || res->Base == nullptr || res->Base->TextureDiffuse == nullptr) {
			return false;
		}

		GenericGraphicResource* base = res->Base;
		// Only the PaletteRemap shader makes sense here - the diffuse must hold palette indices, not baked colors
		if ((base->Flags & GenericGraphicResourceFlags::Indexed) != GenericGraphicResourceFlags::Indexed) {
			return false;
		}

		auto* shader = ContentResolver::Get().GetShader(PrecompiledShader::PaletteRemap);
		if (shader == nullptr) {
			return false;
		}
		Texture* palette = ContentResolver::Get().GetPaletteTexture();
		if (palette == nullptr) {
			return false;
		}

		if (frame < 0) {
			frame = res->GetFrameForTime(AnimTime);
		}

		Vector2f cellSize = Vector2f(base->FrameDimensions.X * scaleX, base->FrameDimensions.Y * scaleY);
		Vector2f adjustedPos = ApplyAlignment(align, Vector2f(x, y), cellSize);

		Vector2i texSize = base->TextureDiffuse->GetSize();
		Recti frameRect = base->GetFrameRect(frame);
		// A trimmed frame covers less than its cell, so it keeps the cell's alignment and shifts
		// into place instead of being stretched over the whole cell
		Vector2i frameOffset = base->GetFrameOffset(frame);
		Vector2f size = Vector2f(frameRect.W * scaleX, frameRect.H * scaleY);
		adjustedPos += Vector2f(frameOffset.X * scaleX, frameOffset.Y * scaleY);
		Vector4f texCoords = Vector4f(
			float(frameRect.W) / float(texSize.X),
			float(frameRect.X) / float(texSize.X),
			float(frameRect.H) / float(texSize.Y),
			float(frameRect.Y) / float(texSize.Y)
		);

		auto command = RentRenderCommand();
		if (command->GetMaterial().SetShader(shader)) {
			command->GetMaterial().ReserveUniformsDataMemory();
			command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
		}
		command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);

		auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
		if (textureUniform != nullptr && textureUniform->GetIntValue(0) != 0) {
			textureUniform->SetIntValue(0); // GL_TEXTURE0
		}
		auto* paletteUniform = command->GetMaterial().Uniform("uTexturePalette");
		if (paletteUniform != nullptr) {
			paletteUniform->SetIntValue(1); // GL_TEXTURE1
		}

		auto instanceBlock = command->GetInstanceBlock();
		instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatVector(texCoords.Data());
		instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatVector(size.Data());
		instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(color.Data());
		auto* palOffsetUniform = instanceBlock->GetUniform(Material::PaletteOffsetUniformName);
		if (palOffsetUniform != nullptr) {
			palOffsetUniform->SetFloatValue(paletteOffset);
		}

		command->SetTransformation(Matrix4x4f::Translation(adjustedPos.X, adjustedPos.Y, 0.0f));
		command->SetLayer(z);
		command->GetMaterial().SetTexture(0, *base->TextureDiffuse.get());
		command->GetMaterial().SetTexture(1, *palette);

		DrawRenderCommand(command);
		return true;
	}

	void HUD::DrawElementClipped(AnimState state, std::int32_t frame, float x, float y, std::uint16_t z, Alignment align, const Colorf& color, float clipX, float clipY)
	{
		auto* res = _metadata->FindAnimation(state);
		if (res == nullptr) {
			return;
		}

		if (frame < 0) {
			frame = res->GetFrameForTime(AnimTime);
		}

		GenericGraphicResource* base = res->Base;
		// Aligned by the full cell, then shifted to where this frame's area begins in it (see GetFrameOffset)
		Vector2f adjustedPos = ApplyAlignment(align, Vector2f(x, y), base->FrameDimensions.As<float>());
		Recti frameRect = base->GetFrameRect(frame);
		Vector2i frameOffset = base->GetFrameOffset(frame);
		adjustedPos += Vector2f((float)frameOffset.X, (float)frameOffset.Y);

		// The clip is a fraction of the logical cell, not of the frame's own area --- on a tightly packed sheet
		// the frame is trimmed to its opaque pixels and offset inside the cell, so clipping its own width would
		// cut somewhere else entirely (the boss health bar, calibrated in cell fractions, lost 8% at both ends)
		float visibleW = floorFast(base->FrameDimensions.X * clipX) - frameOffset.X;
		float visibleH = floorFast(base->FrameDimensions.Y * clipY) - frameOffset.Y;
		if (visibleW <= 0.0f || visibleH <= 0.0f) {
			// Nothing of this frame falls inside the clipped area
			return;
		}
		visibleW = std::min(visibleW, (float)frameRect.W);
		visibleH = std::min(visibleH, (float)frameRect.H);

		Vector2i texSize = base->TextureDiffuse->GetSize();
		Vector4f texCoords = Vector4f(
			visibleW / float(texSize.X),
			float(frameRect.X) / float(texSize.X),
			visibleH / float(texSize.Y),
			float(frameRect.Y) / float(texSize.Y)
		);

		std::int32_t paletteOffset = ((base->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed ? res->PaletteOffset : -1);
		DrawTexture(*base->TextureDiffuse.get(), adjustedPos, z, Vector2f(visibleW, visibleH), texCoords, color, BlendMode::Normal, 0.0f, paletteOffset);
	}

	AnimState HUD::GetCurrentWeapon(Actors::Player* player, WeaponType weapon, Vector2f& offset)
	{
		if (weapon == WeaponType::Toaster && player->_inWater) {
			offset.Y += 2;
			return WeaponToasterDisabled;
		} else if (weapon == WeaponType::Seeker) {
			offset.X += 2;
		} else if (weapon == WeaponType::TNT) {
			offset.X += 2;
		} else if (weapon == WeaponType::Electro) {
			offset.X += 6;
		}

		// A bird has no blaster of its own to show, it fires the one of the character it was
		PlayerType blasterType = player->GetPersistentPlayerType();
		if ((player->_inventory.WeaponUpgrades[(std::int32_t)weapon] & 0x01) != 0) {
			switch (weapon) {
				default:
				case WeaponType::Blaster:
					if (blasterType == PlayerType::Spaz) {
						return WeaponPowerUpBlasterSpaz;
					} else if (blasterType == PlayerType::Lori) {
						return WeaponPowerUpBlasterLori;
					} else {
						return WeaponPowerUpBlasterJazz;
					}

				case WeaponType::Bouncer: return WeaponPowerUpBouncer;
				case WeaponType::Freezer: return WeaponPowerUpFreezer;
				case WeaponType::Seeker: return WeaponPowerUpSeeker;
				case WeaponType::RF: return WeaponPowerUpRF;
				case WeaponType::Toaster: return WeaponPowerUpToaster;
				case WeaponType::TNT: return WeaponPowerUpTNT;
				case WeaponType::Pepper: return WeaponPowerUpPepper;
				case WeaponType::Electro: return WeaponPowerUpElectro;
				case WeaponType::Thunderbolt: return WeaponPowerUpThunderbolt;
			}
		} else {
			switch (weapon) {
				default:
				case WeaponType::Blaster:
					if (blasterType == PlayerType::Spaz) {
						return WeaponBlasterSpaz;
					} else if (blasterType == PlayerType::Lori) {
						return WeaponBlasterLori;
					} else {
						return WeaponBlasterJazz;
					}

				case WeaponType::Bouncer: return WeaponBouncer;
				case WeaponType::Freezer: return WeaponFreezer;
				case WeaponType::Seeker: return WeaponSeeker;
				case WeaponType::RF: return WeaponRF;
				case WeaponType::Toaster: return WeaponToaster;
				case WeaponType::TNT: return WeaponTNT;
				case WeaponType::Pepper: return WeaponPepper;
				case WeaponType::Electro: return WeaponElectro;
				case WeaponType::Thunderbolt: return WeaponThunderbolt;
			}
		}
	}

	void HUD::DrawWeaponWheel(const Rectf& view, Actors::Player* player, Vector2f centerOffset)
	{
		auto& state = _weaponWheel[player->_playerIndex];
		if (state.Anim <= 0.0f) {
			return;
		}

		auto* res = _metadata->FindAnimation(WeaponWheel);
		if (res == nullptr) {
			return;
		}

		Texture& lineTexture = *res->Base->TextureDiffuse.get();

		auto& input = _levelHandler->_playerInputs[player->_playerIndex];
		if (!input.Frozen) {
			input.Frozen = true;
			input.FrozenMovement = input.RequiredMovement;
		}

		if (player->_weaponWheelState == Actors::Player::WeaponWheelState::Hidden && player->_sugarRushLeft <= 0.0f && state.Anim >= WeaponWheelAnimDuration * 0.1f) {
			player->_weaponWheelState = Actors::Player::WeaponWheelState::Opening;
		}

		if (state.WeaponCount <= 0) {
			// The player lost the weapons while it was closing
			return;
		}

		float scale = std::min(std::min(view.W, view.H) * 0.0034f, 1.0f);

		// Drawn where the view settles once it's on the player (see PlayerViewport::_centerOnTargetOffset), so the wheel
		// opens around the player and rides the view to the middle - but never so far off that the whole wheel at its
		// full size (the ammo counts are the outermost part) wouldn't fit into the view
		const float reach = scale * (20.0f + 70.0f) * 1.4f + 8.0f;
		const float maxOffsetX = std::max(view.W * 0.5f - reach, 0.0f);
		const float maxOffsetY = std::max(view.H * 0.5f - reach, 0.0f);
		Vector2f center = view.Center() + Vector2f(roundf(std::clamp(centerOffset.X, -maxOffsetX, maxOffsetX)),
			roundf(std::clamp(centerOffset.Y, -maxOffsetY, maxOffsetY)));
		float angleStep = fTwoPi / state.WeaponCount;

		float h = input.RequiredMovement.X;
		float v = input.RequiredMovement.Y;
		if (std::abs(h) + std::abs(v) < 0.5f) {
			h = 0.0f;
			v = 0.0f;
		}

		if (state.Vertices == nullptr) {
			state.Vertices = std::make_unique<Vertex[]>(WeaponWheelMaxVertices);
		}
		state.VerticesCount = 0;
		state.RenderCommandsCount = 0;
#if defined(WITH_RHI_RDP)
		state.MergedVerticesCount = 0;
#endif

		float requestedAngle;
		std::int32_t requestedIndex;
		if (h == 0.0f && v == 0.0f) {
			requestedAngle = NAN;
			requestedIndex = -1;
		} else {
			requestedAngle = atan2Approx(v, h);
			if (requestedAngle < 0) {
				requestedAngle += fTwoPi;
			}

			float adjustedAngle = requestedAngle + fPiOver2 + angleStep * 0.5f;
			if (adjustedAngle >= fTwoPi) {
				adjustedAngle -= fTwoPi;
			}

			requestedIndex = (std::int32_t)(state.WeaponCount * adjustedAngle / fTwoPi);
		}

		float alpha = state.Anim / WeaponWheelAnimDuration;
		float easing = Menu::Easing::OutCubic(alpha);
		float distance = scale * (20.0f  + (70.0f * easing));
		float distance2 = scale * (10.0f  + (50.0f * easing));
		float distance3 = distance2 * 2.0f;

		float alphaInner = std::min(Vector2f(h, v).Length() * easing * 1.5f - 0.6f, 1.0f);
		if (alphaInner > 0.0f) {
			DrawElement(WeaponWheelInner, -1, center.X, center.Y, MainLayer + 5, Alignment::Center, Colorf(1.0f, 1.0f, 1.0f, alphaInner), scale * easing, scale * easing, true, requestedAngle);
		}

		const bool showAllSlots = PreferencesCache::ShowAllWeaponWheelSlots;
		// A slot of a weapon the player doesn't have can't be picked and isn't highlighted, pointing at one keeps the previous
		// choice highlighted instead, so releasing the button there picks that one. With all slots shown, slot index is the weapon index.
		const bool hoveringEmptySlot = (showAllSlots && requestedIndex >= 0 && requestedIndex < std::int32_t(arraySize(player->_inventory.WeaponAmmo)) &&
			player->_inventory.WeaponAmmo[requestedIndex] == 0);
		float angle = -fPiOver2;
		for (std::int32_t i = 0, j = 0; i < std::int32_t(arraySize(player->_inventory.WeaponAmmo)); i++) {
			bool hasWeapon = (player->_inventory.WeaponAmmo[i] != 0);
			if (hasWeapon || showAllSlots) {
				float x, y;
				sincosApprox(angle, y, x);
				x *= distance;
				y *= distance;

				bool isSelected = (hasWeapon && (hoveringEmptySlot ? i == state.LastIndex : j == requestedIndex));
				if (isSelected) {
					state.LastIndex = i;
				}

				float angleFrom = angle - angleStep * 0.4f;
				float angleTo = angle + angleStep * 0.4f;

				if (!hasWeapon) {
					// An empty slot has no icon (and no ammo count), only a dimmed outline over a gray fill fading outwards
					DrawWeaponWheelSegmentFill(state, center.X - distance2, center.Y - distance2, distance3, distance3, ShadowLayer + 10,
						angleFrom, angleTo, lineTexture, Colorf(0.62f, 0.62f, 0.62f, alpha * 0.21f));

					Colorf shadowColor = Colorf(0.0f, 0.0f, 0.0f, alpha * 0.08f);
					if constexpr (Font::ShadowsEnabled) {
						DrawWeaponWheelSegment(state, center.X - distance2 - 1.0f, center.Y - distance2 - 1.0f, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, shadowColor);
						DrawWeaponWheelSegment(state, center.X - distance2 + 1.0f, center.Y - distance2 + 1.0f, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, shadowColor);
					}
					DrawWeaponWheelSegment(state, center.X - distance2, center.Y - distance2, distance3, distance3, MainLayer, angleFrom, angleTo, lineTexture,
						Colorf(1.0f, 1.0f, 1.0f, alpha * 0.34f));

					angle += angleStep;
					j++;
					continue;
				}

				Vector2f pos = Vector2f(center.X + x, center.Y + y);
				AnimState weapon = GetCurrentWeapon(player, (WeaponType)i, pos);
				Colorf color2;
				float scale;
				if (isSelected) {
					color2 = Colorf(1.0f, 0.8f, 0.5f, alpha);
					scale = 1.0f;
				} else {
					color2 = Colorf(1.0f, 1.0f, 1.0f, alpha * 0.9f);
					scale = 0.9f;
				}

				if constexpr (WeaponWheelDimsEnabled) {
					DrawElement(WeaponWheelDim, -1, pos.X, pos.Y, ShadowLayer - 10, Alignment::Center, Colorf(0.0f, 0.0f, 0.0f, alpha * 0.6f), 5.0f, 5.0f);
				}

				// The Blaster icon is tinted with the player's colors (like the character icon), so recolor it to match
				// when the player is being recolored; every other weapon has fixed colors and uses the plain (baked) icon.
				Colorf weaponColor = Colorf(1.0f, 1.0f, 1.0f, isSelected ? alpha : alpha * 0.7f);

				// Placed by the top-left corner of the cell rather than by its center. A cell of an odd width centered on
				// a whole pixel starts on a half one, where each frame of a trimmed sheet (with its own offset and width)
				// rounds on its own, so the icon jumped back and forth by a pixel while animating at full size.
				Vector2f topLeft = Vector2f(roundf(pos.X), roundf(pos.Y));
				Alignment align = Alignment::Center;
				const GraphicResource* customIcon = FindCustomWeaponIcon(player, (WeaponType)i);
				if (customIcon != nullptr) {
					topLeft.X = roundf(center.X + x - customIcon->Base->FrameDimensions.X * scale * 0.5f);
					topLeft.Y = roundf(center.Y + y - customIcon->Base->FrameDimensions.Y * scale * 0.5f);
					align = Alignment::TopLeft;
				} else if (auto* weaponRes = _metadata->FindAnimation(weapon)) {
					topLeft.X = roundf(pos.X - weaponRes->Base->FrameDimensions.X * scale * 0.5f);
					topLeft.Y = roundf(pos.Y - weaponRes->Base->FrameDimensions.Y * scale * 0.5f);
					align = Alignment::TopLeft;
				}

				bool drawn = false;
				if (customIcon != nullptr) {
					DrawGraphics(customIcon, -1, topLeft.X, topLeft.Y, MainLayer + 10, align, weaponColor, scale, scale);
					drawn = true;
				}
#if defined(WITH_ANGELSCRIPT)
				// A weapon of the script shows its own sprite
				if (!drawn && _levelHandler->_scripts != nullptr) {
					drawn = _levelHandler->_scripts->DrawWeaponIcon(this, player, (WeaponType)i, Vector2f(center.X + x, center.Y + y),
						true, MainLayer + 10, -1, weaponColor.A, scale);
				}
#endif
				if (!drawn && (WeaponType)i == WeaponType::Blaster) {
					std::int32_t paletteOffset = player->GetPaletteOffset();
					if (paletteOffset >= 0) {
						if (_metadataIndexed == nullptr) {
							_metadataIndexed = ContentResolver::Get().RequestMetadata("UI/HUD"_s, true);
						}
						drawn = DrawElementWithPalette(weapon, -1, topLeft.X, topLeft.Y, MainLayer + 10, align, weaponColor, (float)paletteOffset, scale, scale);
					}
				}
				if (!drawn) {
					DrawElement(weapon, -1, topLeft.X, topLeft.Y, MainLayer + 10, align, weaponColor, scale, scale);
				}

				if (PreferencesCache::WeaponWheel == WeaponWheelStyle::EnabledWithAmmoCount) {
					char stringBuffer[32];
					StringView ammoCount = FormatAmmoCount(player, (WeaponType)i, stringBuffer);

					std::int32_t charOffset = 0;
					_smallFont->DrawString(this, ammoCount, charOffset, center.X + x * 1.4f, center.Y + y * 1.4f, FontLayer,
						Alignment::Center, isSelected ? Colorf(0.62f, 0.44f, 0.34f, 0.5f * alpha) : Colorf(0.45f, 0.45f, 0.45f, 0.48f * alpha), 0.9f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
				}

				Colorf color1 = Colorf(0.0f, 0.0f, 0.0f, alpha * 0.2f);

				// The Nintendo 64 draws the wheel without a shadow (see Font::ShadowsEnabled). The whole wheel is line
				// strips, and the RDP draws each segment of one as two textured triangles - about 20 us of CPU each -
				// so even a single offset copy cost as much as the wheel itself: over 3 ms of a frame, the most expensive
				// thing on screen while it is open, on the console with the least to spare.
				if constexpr (Font::ShadowsEnabled) {
					DrawWeaponWheelSegment(state, center.X - distance2 - 1.0f, center.Y - distance2 - 1.0f, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, color1);
					DrawWeaponWheelSegment(state, center.X - distance2 - 1.0f, center.Y - distance2 + 1.0f, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, color1);
					DrawWeaponWheelSegment(state, center.X - distance2 + 1.0f, center.Y - distance2 - 1.0f, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, color1);
					DrawWeaponWheelSegment(state, center.X - distance2 + 1.0f, center.Y - distance2 + 1.0f, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, color1);
				}

#if !defined(DEATH_TARGET_DREAMCAST) && !defined(DEATH_TARGET_N64) && !defined(DEATH_TARGET_3DS) && !defined(DEATH_TARGET_PSP)
				// The half-pixel copies thicken the shadow between the whole-pixel ones under GL's line
				// rasterization, which snaps them to neighbouring pixel columns. The Dreamcast draws
				// lines as exact-coverage quads instead, where these four land almost entirely on the
				// same pixels as the main segment - stacking four more layers of darkness under it -
				// while the whole-pixel ring above already forms the complete halo. The Nintendo 64's
				// RDP draws them as screen-space fills the same way, so it skips them for the same reason,
				// and so does the PSP, whose GU backend expands a strip into the same coverage quads.
				DrawWeaponWheelSegment(state, center.X - distance2 - 0.5f, center.Y - distance2, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, color1);
				DrawWeaponWheelSegment(state, center.X - distance2 + 0.5f, center.Y - distance2, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, color1);
				DrawWeaponWheelSegment(state, center.X - distance2, center.Y - distance2 - 0.5f, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, color1);
				DrawWeaponWheelSegment(state, center.X - distance2, center.Y - distance2 + 0.5f, distance3, distance3, ShadowLayer, angleFrom, angleTo, lineTexture, color1);
#endif

				DrawWeaponWheelSegment(state, center.X - distance2, center.Y - distance2, distance3, distance3, MainLayer, angleFrom, angleTo, lineTexture, color2);
				if (isSelected) {
					DrawWeaponWheelSegment(state, center.X - distance2 - 1.0f, center.Y - distance2 - 1.0f, distance3 + 2.0f, distance3 + 2.0f, MainLayer + 1, angleFrom + fRadAngle1, angleTo - fRadAngle1, lineTexture, Colorf(1.0f, 0.8f, 0.5f, alpha * 0.3f));
				}

				angle += angleStep;
				j++;
			}
		}

#if defined(WITH_RHI_RDP)
		// The arcs collected into one mesh (see DrawWeaponWheelSegment())
		if (state.MergedVerticesCount > 0) {
			DrawWeaponWheelMesh(state, state.MergedVertices.get(), state.MergedVerticesCount, PrimitiveType::Lines,
				state.MergedLayer, lineTexture, state.MergedColor);
		}
#endif
	}

	void HUD::UpdateWeaponWheel(float timeMult)
	{
		for (auto& viewport : _levelHandler->_assignedViewports) {
			if (Actors::Player* player = runtime_cast<Actors::Player>(viewport->GetTargetActor())) {
				auto& state = _weaponWheel[player->_playerIndex];

				if (PrepareWeaponWheel(player, state.WeaponCount)) {
					if (state.Anim < WeaponWheelAnimDuration) {
						state.Anim += timeMult;
						if (state.Anim > WeaponWheelAnimDuration) {
							state.Anim = WeaponWheelAnimDuration;
						}
					}
				} else {
					if (state.Anim > 0.0f) {
						state.Anim -= timeMult * 2.0f;
						if (state.Anim <= 0.0f) {
							state.Anim = 0.0f;
							_levelHandler->_playerInputs[player->_playerIndex].Frozen = false;

							if (player->_weaponWheelState == Actors::Player::WeaponWheelState::Visible) {
								player->_weaponWheelState = Actors::Player::WeaponWheelState::Closing;
							}
						}
					}
				}
			}
		}
	}

	bool HUD::PrepareWeaponWheel(Actors::Player* player, std::int32_t& weaponCount)
	{
		weaponCount = 0;

		auto& state = _weaponWheel[player->_playerIndex];

		if (PreferencesCache::WeaponWheel == WeaponWheelStyle::Disabled || player == nullptr ||
			player->_playerType == PlayerType::Frog || player->_playerType == PlayerType::Bird) {
			if (state.Anim > 0.0f) {
				state.Shown = false;
				state.LastIndex = -1;
			}
			return false;
		}

		bool isGamepad;
		if (!_levelHandler->PlayerActionPressed(player, PlayerAction::ChangeWeapon, true, isGamepad) || !isGamepad) {
			if (state.Anim > 0.0f) {
				if (state.Anim < WeaponWheelAnimDuration * 0.5f) {
					// Switch to the next weapon on short press
					if (state.Shown) {
						player->SwitchToNextWeapon();
					}
				} else if (state.LastIndex != -1) {
					player->SwitchToWeaponByIndex((std::uint32_t)state.LastIndex);
				}
				state.Shown = false;
				state.LastIndex = -1;
				weaponCount = GetWeaponCount(player);
			}
			return false;
		}

		state.Shown = true;
		weaponCount = GetWeaponCount(player);
		return (weaponCount > 0);
	}

	std::int32_t HUD::GetWeaponCount(Actors::Player* player)
	{
		std::int32_t weaponCount = 0;

		for (std::int32_t i = 0; i < std::int32_t(arraySize(player->_inventory.WeaponAmmo)); i++) {
			if (player->_inventory.WeaponAmmo[i] != 0) {
				weaponCount++;
			}
		}

		// Player must have at least 2 weapons
		if (weaponCount < 2) {
			return 0;
		}

		// All slots are drawn then, including the ones of the weapons the player doesn't have (see DrawWeaponWheel())
		if (PreferencesCache::ShowAllWeaponWheelSlots) {
			return std::int32_t(arraySize(player->_inventory.WeaponAmmo));
		}

		return weaponCount;
	}

	void HUD::DrawWeaponWheelSegment(WeaponWheelState& state, float x, float y, float width, float height, std::uint16_t z, float minAngle, float maxAngle, const Texture& texture, const Colorf& color)
	{
		width *= 0.5f; x += width;
		height *= 0.5f; y += height;

		float angleRange = std::min(maxAngle - minAngle, fRadAngle360);
		std::int32_t segmentNum = GetWeaponWheelSegmentCount(state, std::max(width, height), angleRange);
		float angleStep = angleRange / (segmentNum - 1);
		std::int32_t vertexCount = segmentNum + 2;
		float angle = minAngle;

		Vertex* vertices = AllocateWeaponWheelVertices(state, vertexCount);
		if (vertices == nullptr) {
			return;
		}

		constexpr float Mult = 2.2f;

		{
			std::int32_t j = 0;
			float sinAngle, cosAngle;
			sincosApprox(angle, sinAngle, cosAngle);
			vertices[j].X = x + cosAngle * (width * Mult - 0.5f);
			vertices[j].Y = y + sinAngle * (height * Mult - 0.5f);
			vertices[j].U = 0.0f;
			vertices[j].V = 0.0f;
		}

		for (std::int32_t i = 1; i < vertexCount - 1; i++) {
			float sinAngle, cosAngle;
			sincosApprox(angle, sinAngle, cosAngle);
			vertices[i].X = x + cosAngle * (width - 0.5f);
			vertices[i].Y = y + sinAngle * (height - 0.5f);
			vertices[i].U = 0.15f + (0.7f * (float)(i - 1) / (vertexCount - 3));
			vertices[i].V = 0.0f;

			angle += angleStep;
		}

		{
			angle -= angleStep;

			std::int32_t j = vertexCount - 1;
			float sinAngle, cosAngle;
			sincosApprox(angle, sinAngle, cosAngle);
			vertices[j].X = x + cosAngle * (width * Mult - 0.5f);
			vertices[j].Y = y + sinAngle * (height * Mult - 0.5f);
			vertices[j].U = 1.0f;
			vertices[j].V = 0.0f;
		}

#if defined(WITH_RHI_RDP)
		// Arcs with the same color and layer are collected into one list of lines, drawn once the wheel is
		// complete (see DrawWeaponWheel()), instead of a strip and a render command each. An arc that differs
		// from the first one collected is still a strip.
		if (state.MergedVerticesCount == 0 || (state.MergedLayer == z && state.MergedColor == color)) {
			const std::int32_t lineVertexCount = (vertexCount - 1) * 2;
			if (state.MergedVerticesCount + lineVertexCount <= WeaponWheelMaxMergedVertices) {
				if (state.MergedVertices == nullptr) {
					state.MergedVertices = std::make_unique<Vertex[]>(WeaponWheelMaxMergedVertices);
				}
				Vertex* lines = &state.MergedVertices[state.MergedVerticesCount];
				for (std::int32_t i = 1; i < vertexCount; i++) {
					*lines++ = vertices[i - 1];
					*lines++ = vertices[i];
				}
				state.MergedVerticesCount += lineVertexCount;
				state.MergedLayer = z;
				state.MergedColor = color;
				return;
			}
		}
#endif
		DrawWeaponWheelMesh(state, vertices, vertexCount, PrimitiveType::LineStrip, z, texture, color);
	}

	void HUD::DrawWeaponWheelSegmentFill(WeaponWheelState& state, float x, float y, float width, float height, std::uint16_t z, float minAngle, float maxAngle, const Texture& texture, const Colorf& color)
	{
		width *= 0.5f; x += width;
		height *= 0.5f; y += height;

		// Covers the area enclosed by the outline of DrawWeaponWheelSegment() with the same arguments - from its arc out to
		// the ends of its sides - as a triangle strip. Its inner edge goes through the very points of the arc, so the arc has
		// to have the same number of them. The line texture is opaque in the middle and fades out to both ends, so the inner
		// edge samples it where it's opaque and the outer edge near its end, which fades the fill out towards the outside.
		float angleRange = std::min(maxAngle - minAngle, fRadAngle360);
		std::int32_t segmentNum = GetWeaponWheelSegmentCount(state, std::max(width, height), angleRange);
		float angleStep = angleRange / (segmentNum - 1);
		std::int32_t vertexCount = segmentNum * 2;
		float angle = minAngle;

		Vertex* vertices = AllocateWeaponWheelVertices(state, vertexCount);
		if (vertices == nullptr) {
			return;
		}

		constexpr float Mult = 2.2f;
		constexpr float InnerU = 0.16f;
		constexpr float OuterU = 0.02f;

		for (std::int32_t i = 0; i < segmentNum; i++) {
			float sinAngle, cosAngle;
			sincosApprox(angle, sinAngle, cosAngle);
			vertices[i * 2].X = x + cosAngle * (width - 0.5f);
			vertices[i * 2].Y = y + sinAngle * (height - 0.5f);
			vertices[i * 2].U = InnerU;
			vertices[i * 2].V = 0.0f;
			vertices[i * 2 + 1].X = x + cosAngle * (width * Mult - 0.5f);
			vertices[i * 2 + 1].Y = y + sinAngle * (height * Mult - 0.5f);
			vertices[i * 2 + 1].U = OuterU;
			vertices[i * 2 + 1].V = 0.0f;

			angle += angleStep;
		}

		DrawWeaponWheelMesh(state, vertices, vertexCount, PrimitiveType::TriangleStrip, z, texture, color);
	}

	std::int32_t HUD::GetWeaponWheelSegmentCount(WeaponWheelState& state, float size, float angleRange)
	{
		if (size != state.SegmentSize[0]) {
			if (size == state.SegmentSize[1]) {
				std::swap(state.SegmentSize[0], state.SegmentSize[1]);
				std::swap(state.SegmentSizePow[0], state.SegmentSizePow[1]);
			} else {
				state.SegmentSize[1] = state.SegmentSize[0];
				state.SegmentSizePow[1] = state.SegmentSizePow[0];
				state.SegmentSize[0] = size;
				state.SegmentSizePow[0] = powf(size, 0.65f);
			}
		}
		std::int32_t segmentNum = std::clamp<std::int32_t>((std::int32_t)roundFast(state.SegmentSizePow[0] * 3.5f * angleRange / fRadAngle360), 4, 128);
#if defined(DEATH_TARGET_N64)
		// Every segment costs the RDP backend two textured triangles, so the arcs are drawn with four fifths of the
		// points - still about ten degrees a segment, where a one-pixel line reads as round. The count is rounded up
		// to an even number, which puts a whole segment rather than a corner on the middle of the arc: at this
		// density a corner there shows as a one-pixel bump at the top of an arc. Never more than the full count.
		const std::int32_t reducedSegmentNum = 2 * (std::int32_t)ceilFast(state.SegmentSizePow[0] * (3.5f * 0.8f) * angleRange / fRadAngle360 * 0.5f);
		segmentNum = std::max<std::int32_t>(std::min<std::int32_t>(segmentNum, reducedSegmentNum), 4);
#endif
		return segmentNum;
	}

	HUD::Vertex* HUD::AllocateWeaponWheelVertices(WeaponWheelState& state, std::int32_t vertexCount)
	{
		Vertex* vertices = &state.Vertices[state.VerticesCount];
		state.VerticesCount += vertexCount;

		if (state.VerticesCount > WeaponWheelMaxVertices) {
			// This shouldn't happen, 768 vertices should be enough
			DEATH_DEBUG_ASSERT(state.VerticesCount <= WeaponWheelMaxVertices);
			return nullptr;
		}

		return vertices;
	}

	void HUD::DrawWeaponWheelMesh(WeaponWheelState& state, const Vertex* vertices, std::int32_t vertexCount, PrimitiveType primitiveType, std::uint16_t z, const Texture& texture, const Colorf& color)
	{
		// Create render command
		RenderCommand* command;
		if (state.RenderCommandsCount < state.RenderCommands.size()) {
			command = state.RenderCommands[state.RenderCommandsCount].get();
			state.RenderCommandsCount++;
		} else {
			// The counter has to advance here as well. Without it the pool grew one entry every other call
			// and the call in between took the entry just created back out of it, so each pair of segments
			// shared a single command: the second overwrote the first's vertex pointer before anything was
			// drawn, and half of every wheel was silently lost.
			command = state.RenderCommands.emplace_back(std::make_unique<RenderCommand>(RenderCommand::Type::MeshSprite)).get();
			command->GetMaterial().SetBlendingEnabled(true);
			state.RenderCommandsCount++;
		}

		if (command->GetMaterial().SetShaderProgramType(Material::ShaderProgramType::MeshSprite)) {
			command->GetMaterial().ReserveUniformsDataMemory();

			auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
			if (textureUniform && textureUniform->GetIntValue(0) != 0) {
				textureUniform->SetIntValue(0); // GL_TEXTURE0
			}
		}

		command->GetGeometry().SetDrawParameters(primitiveType, 0, vertexCount);
		command->GetGeometry().SetElementsPerVertex(VertexFloats);
		command->GetGeometry().SetHostVertexPointer((const float*)vertices);

		command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);

		// Resolved once per shader change instead of looked up in the block by name for every segment
		auto* instanceUniforms = command->GetInstanceUniforms();
		instanceUniforms->TexRect->SetFloatValue(1.0f, 0.0f, 1.0f, 0.0f);
		instanceUniforms->SpriteSize->SetFloatValue(1.0f, 1.0f);
		instanceUniforms->Color->SetFloatVector(color.Data());

		command->SetTransformation(Matrix4x4f::Identity);
		command->SetLayer(z);
		command->GetMaterial().SetTexture(texture);

		DrawRenderCommand(command);
	}

#if defined(NCINE_HAS_TOUCH_CONTROLS)
	void HUD::RefreshTouchButtons()
	{
		using PC = PreferencesCache;
		using Slot = Jazz2::TouchButtonSlot;

		auto toAlign = [](Jazz2::TouchButtonAnchor anchor) -> Alignment {
			switch (anchor) {
				case Jazz2::TouchButtonAnchor::BottomLeft:  return Alignment::BottomLeft;
				case Jazz2::TouchButtonAnchor::BottomRight: return Alignment::BottomRight;
				case Jazz2::TouchButtonAnchor::TopLeft:     return Alignment::TopLeft;
				case Jazz2::TouchButtonAnchor::TopRight:    return Alignment::TopRight;
				case Jazz2::TouchButtonAnchor::TopCenter:   return Alignment::Top;
				default:                                    return Alignment::BottomLeft;
			}
		};

		// D-pad / Joystick (buttons 0-4)
		{
			const auto& layout = PC::TouchButtons[(std::size_t)Slot::Dpad];
			float scale = layout.Scale;
			float ex = layout.EdgeOffset.X;
			float ey = layout.EdgeOffset.Y;
			Alignment align = toAlign(layout.Anchor);
			float s = roundFast(DpadSize * DefaultRef * scale);
			float t = roundFast(DpadThreshold * DefaultRef * scale);

			_touchButtons[0] = MakeTouchButton(PlayerAction::None, TouchDpad, align, ex, ey, s, s);
			_touchButtons[1] = MakeTouchButton(PlayerAction::Up, AnimState::Default, align, ex, ey + s * 2.0f / 3.0f, s, s / 3.0f + t);
			_touchButtons[2] = MakeTouchButton(PlayerAction::Down, AnimState::Default, align, ex, ey - t, s, s / 3.0f + t);
			_touchButtons[3] = MakeTouchButton(PlayerAction::Left, AnimState::Default, align | AllowRollover, ex - t, ey, s / 3.0f + t, s);
			_touchButtons[4] = MakeTouchButton(PlayerAction::Right, AnimState::Default, align | AllowRollover, ex + s * 2.0f / 3.0f, ey, s / 3.0f + t, s);

			_joystickMaxRadius = s * 0.5f;
		}

		// Fire, Jump, Run, ChangeWeapon (buttons 5-8)
		const AnimState actionStates[] = { TouchFire, TouchJump, TouchRun, TouchChange };
		const float actionDefaultSizes[] = { ButtonSize, ButtonSize, ButtonSize, SmallButtonSize };
		const Slot actionSlots[] = { Slot::Fire, Slot::Jump, Slot::Run, Slot::ChangeWeapon };
		for (std::int32_t i = 0; i < 4; i++) {
			const auto& layout = PC::TouchButtons[(std::size_t)actionSlots[i]];
			float sz = roundFast(actionDefaultSizes[i] * DefaultRef * layout.Scale);
			_touchButtons[5 + i] = MakeTouchButton(
				static_cast<PlayerAction>((std::int32_t)PlayerAction::Fire + i),
				actionStates[i], toAlign(layout.Anchor),
				layout.EdgeOffset.X, layout.EdgeOffset.Y, sz, sz);
		}

		// Menu and Console (buttons 9-10)
#	if defined(DEATH_TARGET_ANDROID)
		if (static_cast<AndroidApplication&>(theApplication()).IsScreenRound()) {
			const auto& layout = PC::TouchButtons[(std::size_t)Slot::Menu];
			float sz = roundFast(SmallButtonSize * DefaultRef * layout.Scale);
			_touchButtons[9] = MakeTouchButton(PlayerAction::Menu, TouchPause, Alignment::Top | Fixed,
				layout.EdgeOffset.X, layout.EdgeOffset.Y, sz, sz);
			_touchButtons[10] = {};
		} else
#	endif
		{
			{
				const auto& layout = PC::TouchButtons[(std::size_t)Slot::Menu];
				float sz = roundFast(SmallButtonSize * DefaultRef * layout.Scale);
				_touchButtons[9] = MakeTouchButton(PlayerAction::Menu, TouchPause, toAlign(layout.Anchor),
					layout.EdgeOffset.X, layout.EdgeOffset.Y, sz, sz);
			}
			{
				const auto& layout = PC::TouchButtons[(std::size_t)Slot::Console];
				float sz = roundFast(SmallButtonSize * DefaultRef * layout.Scale);
				_touchButtons[10] = MakeTouchButton(PlayerAction::Console, AnimState::Default, toAlign(layout.Anchor),
					layout.EdgeOffset.X, layout.EdgeOffset.Y, sz, sz);
			}
		}
	}

	HUD::TouchButtonInfo HUD::MakeTouchButton(PlayerAction action, AnimState state, Alignment align, float edgeX, float edgeY, float w, float h)
	{
		TouchButtonInfo info;
		info.Action = action;
		info.Left = roundFast(edgeX);
		info.Top = roundFast(edgeY);
		info.Width = roundFast(w);
		info.Height = roundFast(h);
		info.State = state;
		info.CurrentPointerId = -1;
		info.Align = align;
		return info;
	}

	HUD::TouchButtonInfo HUD::CreateTouchButton(PlayerAction action, AnimState state, Alignment align, float x, float y, float w, float h)
	{
		TouchButtonInfo info;
		info.Action = action;
		info.Left = roundFast(x * DefaultRef);
		info.Top = roundFast(y * DefaultRef);
		info.Width = roundFast(w * DefaultRef);
		info.Height = roundFast(h * DefaultRef);
		info.State = state;
		info.CurrentPointerId = -1;
		info.Align = align;
		return info;
	}

	bool HUD::IsOnButton(const HUD::TouchButtonInfo& button, float x, float y)
	{
		float left = button.Left;
		if ((button.Align & Alignment::Right) == Alignment::Right) { left = ViewSize.X - button.Width - left; }
		else if ((button.Align & Alignment::Left) != Alignment::Left) { left = ViewSize.X / 2 - button.Width * 0.5f; }
		if (x < left) return false;

		float top = button.Top;
		if ((button.Align & Alignment::Bottom) == Alignment::Bottom) { top = ViewSize.Y - button.Height - top; }
		if (y < top) return false;

		float right = left + button.Width;
		if (x > right) return false;

		float bottom = top + button.Height;
		if (y > bottom) return false;

		return true;
	}

	void HUD::DrawJoystick(float centerX, float centerY, float outerRadius, float innerRadius, float thumbX, float thumbY, float opacity)
	{
		auto* shader = ContentResolver::Get().GetShader(PrecompiledShader::TouchCircle);
		if (shader == nullptr) {
			return;
		}

		auto drawCircle = [&](float cx, float cy, float radius, float ringInnerFraction, Colorf color) {
			auto command = RentRenderCommand();
			if (command->GetMaterial().SetShader(shader)) {
				command->GetMaterial().ReserveUniformsDataMemory();
				command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);
			}
			command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);

			// texRect: x=inner radius fraction (0=filled, e.g., 0.75=ring), y=softness, zw=unused
			auto instanceBlock = command->GetInstanceBlock();
			instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatVector(Vector4f(ringInnerFraction, 0.018f, 0.0f, 0.0f).Data());
			instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatVector(Vector2f(radius * 2.0f, radius * 2.0f).Data());
			instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatVector(color.Data());

			command->SetTransformation(Matrix4x4f::Translation(roundFast(cx - radius), roundFast(cy - radius), 0.0f));
			command->SetLayer(TouchButtonsLayer + 1);

			DrawRenderCommand(command);
		};

		// Outer ring (translucent white ring)
		drawCircle(centerX, centerY, outerRadius, 0.78f, Colorf(1.0f, 1.0f, 1.0f, 0.24f * opacity));
		// Outer ring border highlight
		drawCircle(centerX, centerY, outerRadius, 0.90f, Colorf(1.0f, 1.0f, 1.0f, 0.44f * opacity));
		// Thumb (filled circle)
		float thumbRadius = outerRadius * 0.28f;
		drawCircle(thumbX, thumbY, thumbRadius, 0.0f, Colorf(1.0f, 1.0f, 1.0f, 0.32f * opacity));
	}
#endif

	void HUD::UpdateRgbLights(float timeMult, Rendering::PlayerViewport* viewport)
	{
#if !defined(DEATH_TARGET_ANDROID) && !defined(DEATH_TARGET_IOS) && !defined(DEATH_TARGET_WINDOWS_RT)
		if (!PreferencesCache::EnableRgbLights) {
			_rgbHealthLast = 0.0f;
			return;
		}

		RgbLights& rgbLights = RgbLights::Get();
		if (!rgbLights.IsSupported()) {
			return;
		}

		_rgbLightsTime -= timeMult;
		if (_rgbLightsTime > 0.0f) {
			return;
		}

		_rgbLightsAnim += 0.06f;
		_rgbLightsTime += RgbLights::RefreshRate;

		Actors::ActorBase* actor = viewport->GetTargetActor();
		if (Actors::Player* player = runtime_cast<Actors::Player>(actor)) {
			float health = std::clamp((float)player->_health / player->_maxHealth, 0.0f, 1.0f);
			_rgbHealthLast = lerp(_rgbHealthLast, health, 0.2f);
		} else {
			_rgbHealthLast = 0.0f;
		}
		_rgbAmbientLight = viewport->GetShownAmbientLight().W;

		constexpr std::int32_t KeyMax2 = 14;
		Color colors[RgbLights::ColorsSize] {};

		if (auto captionTile = _levelHandler->_tileMap->GetCaptionTile()) {
			for (std::int32_t i = 0; i < std::int32_t(arraySize(KeyLayout)); i++) {
				std::int32_t x = KeyLayout[i] % AURA_KEYBOARD_WIDTH;
				std::int32_t y = KeyLayout[i] / AURA_KEYBOARD_WIDTH;
				Color tileColor = captionTile[y * 32 + x];
				colors[AURA_COLORS_LIMITED_SIZE + i] = ApplyRgbGradientAlpha(tileColor, x, y, _rgbLightsAnim, _rgbAmbientLight);
			}
		}

		std::int32_t percent, percentR, percentG;
		percent = (std::int32_t)(_rgbHealthLast * 255);
		percentG = percent * percent / 255;
		percentR = (255 - (percent - 120) * 2);
		percentR = std::clamp<std::int32_t>(percentR, 0, 255);

		for (std::int32_t i = 0; i < KeyMax2; i++) {
			std::int32_t intensity = (std::int32_t)((_rgbHealthLast - ((float)i / KeyMax2)) * 255 * KeyMax2);
			intensity = std::clamp<std::int32_t>(intensity, 0, 200);

			if (intensity > 0) {
				colors[(std::int32_t)AuraLight::Tilde + i] = Color(percentR * intensity / 255, percentG * intensity / 255, 0);
				colors[(std::int32_t)AuraLight::Tab + i] = Color(percentR * intensity / (255 * 12), percentG * intensity / (255 * 12), 0);
			}
		}

		rgbLights.Update(colors);
#endif
	}

	Color HUD::ApplyRgbGradientAlpha(Color color, std::int32_t x, std::int32_t y, float animProgress, float ambientLight)
	{
		constexpr std::int32_t Width = AURA_KEYBOARD_WIDTH;
		constexpr std::int32_t Height = AURA_KEYBOARD_HEIGHT;
		constexpr float AnimationMult = 0.11f;
		constexpr std::int32_t Spacing = 1;

		float ambientLightLower = std::clamp(ambientLight, 0.0f, 0.5f) * 2.0f;
		float ambientLightUpper = (std::clamp(ambientLight, 0.5f, 0.8f) - 0.5f) * 2.0f;

		const float ddx = (float)(Width - x), ddy = (float)(Height - y);
		float distance = sqrtApprox(ddx * ddx + ddy * ddy);
		float value = cosApprox(AnimationMult * distance / (0.1f * Spacing) + animProgress);
		float alpha = lerp(powf((value + 1) * 0.5f, 12.0f) * ambientLightLower, 0.8f, ambientLightUpper);
		return Color(std::clamp<std::uint32_t>((std::uint32_t)(color.R * alpha), 0u, 255u), std::clamp<std::uint32_t>((std::uint32_t)(color.G * alpha), 0u, 255u), std::clamp<std::uint32_t>((std::uint32_t)(color.B * alpha), 0u, 255u));
	}

	AuraLight HUD::KeyToAuraLight(Keys key)
	{
		switch (key) {
			case Keys::Backspace: return AuraLight::Backspace;
			case Keys::Tab: return AuraLight::Tab;
			case Keys::Return: return AuraLight::Enter;
			case Keys::Escape: return AuraLight::Esc;
			case Keys::Space: return AuraLight::Space;
			//case Keys::Quote: return AuraLight::Quote;
			//case Keys::Plus: return AuraLight::Plus;
			case Keys::Comma: return AuraLight::Comma;
			case Keys::Minus: return AuraLight::Minus;
			case Keys::Period: return AuraLight::Period;
			case Keys::Slash: return AuraLight::Slash;
			case Keys::D0: return AuraLight::Zero;
			case Keys::D1: return AuraLight::One;
			case Keys::D2: return AuraLight::Two;
			case Keys::D3: return AuraLight::Three;
			case Keys::D4: return AuraLight::Four;
			case Keys::D5: return AuraLight::Five;
			case Keys::D6: return AuraLight::Six;
			case Keys::D7: return AuraLight::Seven;
			case Keys::D8: return AuraLight::Eight;
			case Keys::D9: return AuraLight::Nine;
			case Keys::Semicolon: return AuraLight::Semicolon;
			case Keys::LeftBracket: return AuraLight::OpenBracket;
			case Keys::Backslash: return AuraLight::Backslash;
			case Keys::RightBracket: return AuraLight::CloseBracket;
			case Keys::Backquote: return AuraLight::Tilde;

			case Keys::A: return AuraLight::A;
			case Keys::B: return AuraLight::B;
			case Keys::C: return AuraLight::C;
			case Keys::D: return AuraLight::D;
			case Keys::E: return AuraLight::E;
			case Keys::F: return AuraLight::F;
			case Keys::G: return AuraLight::G;
			case Keys::H: return AuraLight::H;
			case Keys::I: return AuraLight::I;
			case Keys::J: return AuraLight::J;
			case Keys::K: return AuraLight::K;
			case Keys::L: return AuraLight::L;
			case Keys::M: return AuraLight::M;
			case Keys::N: return AuraLight::N;
			case Keys::O: return AuraLight::O;
			case Keys::P: return AuraLight::P;
			case Keys::Q: return AuraLight::Q;
			case Keys::R: return AuraLight::R;
			case Keys::S: return AuraLight::S;
			case Keys::T: return AuraLight::T;
			case Keys::U: return AuraLight::U;
			case Keys::V: return AuraLight::V;
			case Keys::W: return AuraLight::W;
			case Keys::X: return AuraLight::X;
			case Keys::Y: return AuraLight::Y;
			case Keys::Z: return AuraLight::Z;
			case Keys::Delete: return AuraLight::Delete;

			case Keys::NumPad0: return AuraLight::NumZero;
			case Keys::NumPad1: return AuraLight::NumOne;
			case Keys::NumPad2: return AuraLight::NumTwo;
			case Keys::NumPad3: return AuraLight::NumThree;
			case Keys::NumPad4: return AuraLight::NumFour;
			case Keys::NumPad5: return AuraLight::NumFive;
			case Keys::NumPad6: return AuraLight::NumSix;
			case Keys::NumPad7: return AuraLight::NumSeven;
			case Keys::NumPad8: return AuraLight::NumEight;
			case Keys::NumPad9: return AuraLight::NumNine;
			case Keys::NumPadPeriod: return AuraLight::NumPeriod;
			case Keys::NumPadDivide: return AuraLight::NumSlash;
			case Keys::NumPadMultiply: return AuraLight::NumAsterisk;
			case Keys::NumPadMinus: return AuraLight::NumMinus;
			case Keys::NumPadPlus: return AuraLight::NumPlus;
			case Keys::NumPadEnter: return AuraLight::NumEnter;
			case Keys::NumPadEquals: return AuraLight::NumEnter;

			case Keys::Up: return AuraLight::ArrowUp;
			case Keys::Down: return AuraLight::ArrowDown;
			case Keys::Right: return AuraLight::ArrowRight;
			case Keys::Left: return AuraLight::ArrowLeft;
			case Keys::Insert: return AuraLight::Insert;
			case Keys::Home: return AuraLight::Home;
			case Keys::End: return AuraLight::End;
			case Keys::PageUp: return AuraLight::PageUp;
			case Keys::PageDown: return AuraLight::PageDown;

			case Keys::F1: return AuraLight::F1;
			case Keys::F2: return AuraLight::F2;
			case Keys::F3: return AuraLight::F3;
			case Keys::F4: return AuraLight::F4;
			case Keys::F5: return AuraLight::F5;
			case Keys::F6: return AuraLight::F6;
			case Keys::F7: return AuraLight::F7;
			case Keys::F8: return AuraLight::F8;
			case Keys::F9: return AuraLight::F9;
			case Keys::F10: return AuraLight::F10;
			case Keys::F11: return AuraLight::F11;
			case Keys::F12: return AuraLight::F12;

			case Keys::NumLock: return AuraLight::NumLock;
			case Keys::CapsLock: return AuraLight::CapsLock;
			case Keys::ScrollLock: return AuraLight::ScrollLock;
			case Keys::RShift: return AuraLight::RightShift;
			case Keys::LShift: return AuraLight::LeftShift;
			case Keys::RCtrl: return AuraLight::RightCtrl;
			case Keys::LCtrl: return AuraLight::LeftCtrl;
			case Keys::RAlt: return AuraLight::RightAlt;
			case Keys::LAlt: return AuraLight::LeftAlt;
			case Keys::Pause: return AuraLight::PauseBreak;
			case Keys::Menu: return AuraLight::Menu;

			default: return AuraLight::Unknown;
		}
	}

	HUD::WeaponWheelState::WeaponWheelState()
		: Anim(0.0f), LastIndex(-1), SegmentSize{-1.0f, -1.0f}, SegmentSizePow{0.0f, 0.0f},
#if defined(WITH_RHI_RDP)
			MergedVerticesCount(0), MergedLayer(0),
#endif
			Shown(false)
	{
	}
}