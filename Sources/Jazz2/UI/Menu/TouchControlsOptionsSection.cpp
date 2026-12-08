#include "TouchControlsOptionsSection.h"

#if defined(NCINE_HAS_TOUCH_CONTROLS)

#include "MenuResources.h"
#include "../HUD.h"
#include "../../PreferencesCache.h"
#include "../../LevelHandler.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/I18n.h"

using namespace Jazz2::UI::Menu::Resources;

namespace Jazz2::UI::Menu
{
	using Jazz2::TouchButtonSlot;
	using Jazz2::TouchButtonAnchor;
	using Jazz2::TouchButtonLayout;

	static constexpr float DefaultRef = 360.0f;			// Must match HUD::DefaultRef - the unit the layout is stored in
	static constexpr float DockThreshold = 0.5f;
	static constexpr float HandleRadius = 15.0f;

	TouchControlsOptionsSection::TouchControlsOptionsSection()
		: _focusedSlot(-1), _editMode(EditMode::None), _pulseTime(0.0f),
			_primaryPointerId(-1), _primaryStartX(0.0f), _primaryStartY(0.0f),
			_slotEdgeOffsetAtStart(0.0f, 0.0f), _slotAnchorAtStart(TouchButtonAnchor::BottomLeft),
			_resizeCenterX(0.0f), _resizeCenterY(0.0f),
			_secondaryPointerId(-1), _pinchStartDist(1.0f), _pinchStartScale(1.0f),
			_resizingViaCorner(false), _cornerHandleX(0.0f), _cornerHandleY(0.0f),
			_tapDownTime(-1.0f), _tapDownX(0.0f), _tapDownY(0.0f), _sliderPointerId(-1), _isDirty(false)
	{
		for (std::int32_t i = 0; i < (std::int32_t)TouchButtonSlot::Count; i++) {
			_bounceAnim[i] = 0.0f;
		}
	}

	TouchControlsOptionsSection::~TouchControlsOptionsSection()
	{
		if (_isDirty) {
			_isDirty = false;
			PreferencesCache::Save();
			if (_root != nullptr) {
				_root->ApplyPreferencesChanges(ChangedPreferencesType::TouchButtons);
			}
		}
	}

	void TouchControlsOptionsSection::OnUpdate(float timeMult)
	{
		if (_root->ActionHit(PlayerAction::Menu)) {
			_root->PlaySfx("MenuSelect"_s, 0.5f);
			_root->LeaveSection();
			return;
		}

		_pulseTime += timeMult * 0.07f;

		for (std::int32_t i = 0; i < (std::int32_t)TouchButtonSlot::Count; i++) {
			if (_bounceAnim[i] > 0.0f) {
				_bounceAnim[i] = std::max(0.0f, _bounceAnim[i] - timeMult * 0.06f);
			}
		}

		// Update tap detection timer
		if (_tapDownTime >= 0.0f) {
			_tapDownTime += timeMult;
		}
	}

	TouchControlsOptionsSection::ChromeLayout TouchControlsOptionsSection::GetChromeLayout(Vector2i viewSize)
	{
		Rectf safeView = PreferencesCache::ApplySafeArea(Rectf(0.0f, 0.0f, (float)viewSize.X, (float)viewSize.Y), viewSize);

		ChromeLayout result;
		result.OriginX = safeView.X;
		result.OriginY = safeView.Y;
		result.Width = safeView.W;
		result.CenterX = safeView.X + safeView.W * 0.5f;
		// Row 1: [Save 76px] [8px gap] [Reset 76px] - centered
		result.SaveLeft = result.CenterX - BtnW - BtnGap * 0.5f;
		result.ResetLeft = result.CenterX + BtnGap * 0.5f;
		result.Row1Y = safeView.Y + 28.0f;
		result.Row2Y = safeView.Y + 54.0f;
		result.Row3Y = safeView.Y + 74.0f;
		result.SliderRowY = safeView.Y + 120.0f;
		result.SliderLeft = result.CenterX - SliderW * 0.5f;
		return result;
	}

	void TouchControlsOptionsSection::OnDraw(Canvas* canvas)
	{
		Vector2i viewSize = canvas->ViewSize;
		ChromeLayout chrome = GetChromeLayout(viewSize);

		// Dark full-screen background. This one is the whole screen on purpose: it dims the level behind the
		// editor, and a display that crops its edges is no reason to leave a bright band around it.
		_root->DrawSolid(0.0f, 0.0f, IMenuContainer::FontLayer + 225, Alignment::TopLeft,
			Vector2f((float)viewSize.X, (float)viewSize.Y), Colorf(0.0f, 0.0f, 0.0f, 0.2f));

		// Top bar. The panel runs the whole width of the screen from the very top, so it reads as a bar rather
		// than as a rectangle floating away from the corners; only what is written on it is held inside the
		// safe area, and the panel grows downwards by the top margin to stay behind it.
		_root->DrawSolid(0.0f, 0.0f, IMenuContainer::FontLayer + 230, Alignment::TopLeft,
			Vector2f((float)viewSize.X, chrome.OriginY + BarHeight), Colorf(0.0f, 0.0f, 0.0f, 0.3f));

		_root->DrawElement(MenuLine, 0, chrome.CenterX, chrome.OriginY + 99.0f, IMenuContainer::FontLayer + 235, Alignment::Center, Colorf::White, 1.6f);

		std::int32_t charOffset = 0;

		// Title (centered, tap to go back)
		// TRANSLATORS: Header text of the touch controls layout editor in Options > Controls section
		_root->DrawStringShadow(_("Touch Controls"), charOffset, chrome.CenterX, chrome.OriginY + 12.0f,
			IMenuContainer::FontLayer + 235, Alignment::Center,
			Colorf(0.46f, 0.46f, 0.46f, 0.9f), 0.9f, 0.7f, 1.1f, 1.1f, 0.4f, 0.9f);

		// Toggles: text right-aligned at center, toggle starts just right of center
		constexpr float ToggleGap = 6.0f;

		float btnCenterX = chrome.CenterX;
		float saveLeft = chrome.SaveLeft;
		float resetLeft = chrome.ResetLeft;
		float Row1Y = chrome.Row1Y;
		float Row2Y = chrome.Row2Y;
		float Row3Y = chrome.Row3Y;

		// Save button (green)
		_root->DrawSolid(saveLeft, Row1Y, IMenuContainer::FontLayer + 240, Alignment::TopLeft,
			Vector2f(BtnW, BtnH), Colorf(0.2f, 0.58f, 0.16f, 0.85f));
		DrawOutlineRect(saveLeft + BtnW * 0.5f, Row1Y + BtnH * 0.5f, BtnW * 0.5f, BtnH * 0.5f,
			IMenuContainer::FontLayer + 242, 1.0f, Colorf(1.0f, 1.0f, 1.0f, 0.3f));
		// TRANSLATORS: Button in the touch controls layout editor (verb), keep it short
		_root->DrawStringShadow(_("Save"), charOffset, saveLeft + BtnW * 0.5f, Row1Y + BtnH * 0.5f + 1.0f,
			IMenuContainer::FontLayer + 245, Alignment::Center,
			Colorf(0.44f, 0.63f, 0.42f, 0.6f), 0.82f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);

		// Reset button (red)
		_root->DrawSolid(resetLeft, Row1Y, IMenuContainer::FontLayer + 240, Alignment::TopLeft,
			Vector2f(BtnW, BtnH), Colorf(0.7f, 0.2f, 0.2f, 0.85f));
		DrawOutlineRect(resetLeft + BtnW * 0.5f, Row1Y + BtnH * 0.5f, BtnW * 0.5f, BtnH * 0.5f,
			IMenuContainer::FontLayer + 242, 1.0f, Colorf(1.0f, 1.0f, 1.0f, 0.3f));
		// TRANSLATORS: Button in the touch controls layout editor to restore the default layout (verb), keep it short
		_root->DrawStringShadow(_("Reset"), charOffset, resetLeft + BtnW * 0.5f, Row1Y + BtnH * 0.5f + 1.0f,
			IMenuContainer::FontLayer + 245, Alignment::Center,
			Colorf(0.66f, 0.46f, 0.46f, 0.6f), 0.82f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);

		// Row 2: Joystick label + sliding toggle (label right-aligned to center, toggle just right of center)
		{
			bool on = PreferencesCache::EnableTouchJoystick;
			// TRANSLATORS: Toggle in the touch controls layout editor to use an on-screen joystick for movement, keep it short
			_root->DrawStringShadow(_("Joystick"), charOffset, btnCenterX - ToggleGap,
				Row2Y + ToggleH * 0.5f + 1.0f, IMenuContainer::FontLayer + 245, Alignment::Right,
				Colorf(0.46f, 0.46f, 0.46f, 0.5f), 0.80f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			DrawToggle(btnCenterX + ToggleGap, Row2Y, ToggleW, ToggleH, on);
		}

#if defined(NCINE_HAS_VIBRATIONS)
		// Row 3: Vibration label + sliding toggle
		{
			bool on = PreferencesCache::EnableTouchVibration;
			// TRANSLATORS: Toggle in the touch controls layout editor to vibrate when a touch button is pressed, keep it short
			_root->DrawStringShadow(_("Vibration"), charOffset, btnCenterX - ToggleGap,
				Row3Y + ToggleH * 0.5f + 1.0f, IMenuContainer::FontLayer + 245, Alignment::Right,
				Colorf(0.46f, 0.46f, 0.46f, 0.5f), 0.80f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
			DrawToggle(btnCenterX + ToggleGap, Row3Y, ToggleW, ToggleH, on);
		}
#endif

		// Hint (just below top bar)
		// TRANSLATORS: Hint in the touch controls layout editor how to move and resize the on-screen buttons
		_root->DrawStringShadow(_("Drag to move · Pinch or corner to resize"), charOffset,
			chrome.CenterX, chrome.OriginY + 100.0f, IMenuContainer::FontLayer + 235,
			Alignment::Top, Colorf(0.46f, 0.46f, 0.46f, 0.5f), 0.66f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);

		// Draw all button previews
		float pulseAlpha = 0.5f + 0.5f * sinApprox(_pulseTime * fPiOver2);
		for (std::int32_t i = 0; i < (std::int32_t)TouchButtonSlot::Count; i++) {
			DrawButtonPreview(canvas, (TouchButtonSlot)i, viewSize, (i == _focusedSlot));
		}

		// Focused button extras
		if (_focusedSlot >= 0) {
			ButtonRect r = GetButtonRect((TouchButtonSlot)_focusedSlot, viewSize);

			// Pulsing outline (2px thick)
			Colorf outlineColor(1.0f, 1.0f, 1.0f, 0.30f + 0.55f * pulseAlpha);
			DrawOutlineRect(r.CenterX, r.CenterY, r.HalfW, r.HalfH,
				IMenuContainer::FontLayer + 260, 2.0f, outlineColor);
			// Outer glow ring
			DrawOutlineRect(r.CenterX, r.CenterY, r.HalfW + 4.0f, r.HalfH + 4.0f,
				IMenuContainer::FontLayer + 258, 4.0f, Colorf(1.0f, 1.0f, 1.0f, 0.2f * pulseAlpha));

			DrawOpacitySlider(chrome, PreferencesCache::TouchButtons[_focusedSlot].Opacity);

			// Corner resize handle (smaller)
			_root->DrawSolid(_cornerHandleX - 6.0f, _cornerHandleY - 6.0f,
				IMenuContainer::FontLayer + 265, Alignment::TopLeft,
				Vector2f(12.0f, 12.0f), Colorf(0.0f, 0.0f, 0.0f, 0.2f));
			_root->DrawSolid(_cornerHandleX - 4.0f, _cornerHandleY - 4.0f,
				IMenuContainer::FontLayer + 265, Alignment::TopLeft,
				Vector2f(8.0f, 8.0f), Colorf::White);
			_root->DrawSolid(_cornerHandleX - 2.0f, _cornerHandleY - 2.0f,
				IMenuContainer::FontLayer + 267, Alignment::TopLeft,
				Vector2f(4.0f, 4.0f), Colorf(0.35f, 0.65f, 1.0f, 0.95f));
		}
	}

	void TouchControlsOptionsSection::DrawButtonPreview(Canvas* /*canvas*/, TouchButtonSlot slot,
		Vector2i viewSize, bool isFocused) const
	{
		ButtonRect r = GetButtonRect(slot, viewSize);
		if (r.HalfW < 4.0f) {
			return;
		}

		// Bounce scale
		float bAnim = _bounceAnim[(std::int32_t)slot];
		float bs = 1.0f + 0.25f * sinApprox(bAnim * fPi) * bAnim;
		float hw = r.HalfW * bs;

		// Map slot to the matching touch button animation in MenuResources
		AnimState anim;
		float nativeHalf;	// half of the sprite's native pixel size
		switch (slot) {
			case TouchButtonSlot::Fire:			anim = TouchFire;   nativeHalf = 35.0f; break;
			case TouchButtonSlot::Jump:			anim = TouchJump;   nativeHalf = 35.0f; break;
			case TouchButtonSlot::Run:			anim = TouchRun;    nativeHalf = 35.0f; break;
			case TouchButtonSlot::ChangeWeapon:	anim = TouchChange; nativeHalf = 20.0f; break;
			case TouchButtonSlot::Menu:			anim = TouchPause;  nativeHalf = 20.0f; break;
			case TouchButtonSlot::Console:		anim = TouchClose;  nativeHalf = 17.5f; break;
			default: /* D-pad */				anim = TouchDpad;   nativeHalf = 46.0f; break;
		}

		float spriteScale = hw / nativeHalf;
		// The preview shows the opacity the button will really have in the game
		float alpha = PreferencesCache::TouchButtons[(std::int32_t)slot].Opacity;
		_root->DrawElement(anim, -1, r.CenterX, r.CenterY, IMenuContainer::FontLayer + 250,
			Alignment::Center, Colorf(1.0f, 1.0f, 1.0f, alpha), spriteScale, spriteScale);
	}

	bool TouchControlsOptionsSection::IsOnOpacitySlider(const ChromeLayout& chrome, float px, float py)
	{
		constexpr float Margin = 10.0f;
		return (px >= chrome.SliderLeft - Margin && px <= chrome.SliderLeft + SliderW + Margin &&
				py >= chrome.SliderRowY - Margin * 0.5f && py <= chrome.SliderRowY + SliderH + Margin * 0.5f);
	}

	void TouchControlsOptionsSection::SetOpacityFromTouch(const ChromeLayout& chrome, float px)
	{
		if (_focusedSlot < 0) {
			return;
		}

		float t = std::clamp((px - chrome.SliderLeft) / SliderW, 0.0f, 1.0f);
		// Whole 5% steps, so the displayed percentage is what is stored
		float opacity = std::round((TouchButtonLayout::MinOpacity + t * (1.0f - TouchButtonLayout::MinOpacity)) * 20.0f) / 20.0f;
		opacity = std::clamp(opacity, TouchButtonLayout::MinOpacity, 1.0f);

		auto& layout = PreferencesCache::TouchButtons[_focusedSlot];
		if (layout.Opacity != opacity) {
			layout.Opacity = opacity;
			_isDirty = true;
		}
	}

	void TouchControlsOptionsSection::DrawOpacitySlider(const ChromeLayout& chrome, float opacity)
	{
		std::int32_t charOffset = 0;
		// The label and the value grow away from the track, so a longer translation never covers it
		constexpr float TextGap = 10.0f;
		float centerY = chrome.SliderRowY + SliderH * 0.5f;

		// TRANSLATORS: Slider in the touch controls layout editor to set transparency of the selected button, keep it short
		_root->DrawStringShadow(_("Opacity"), charOffset, chrome.SliderLeft - TextGap, centerY + 1.0f,
			IMenuContainer::FontLayer + 278, Alignment::Right,
			Colorf(0.46f, 0.46f, 0.46f, 0.5f), 0.80f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);

		// Track
		_root->DrawSolid(chrome.SliderLeft, centerY - 2.0f, IMenuContainer::FontLayer + 270, Alignment::TopLeft,
			Vector2f(SliderW, 4.0f), Colorf(1.0f, 1.0f, 1.0f, 0.4f));
		float t = (opacity - TouchButtonLayout::MinOpacity) / (1.0f - TouchButtonLayout::MinOpacity);
		float knobX = chrome.SliderLeft + std::clamp(t, 0.0f, 1.0f) * SliderW;
		_root->DrawSolid(chrome.SliderLeft, centerY - 2.0f, IMenuContainer::FontLayer + 272, Alignment::TopLeft,
			Vector2f(knobX - chrome.SliderLeft, 4.0f), Colorf(0.35f, 0.65f, 1.0f, 0.9f));
		// Knob
		_root->DrawSolid(knobX - 5.0f, centerY - 7.0f, IMenuContainer::FontLayer + 274, Alignment::TopLeft,
			Vector2f(10.0f, 14.0f), Colorf(0.0f, 0.0f, 0.0f, 0.3f));
		_root->DrawSolid(knobX - 4.0f, centerY - 6.0f, IMenuContainer::FontLayer + 276, Alignment::TopLeft,
			Vector2f(8.0f, 12.0f), Colorf(1.0f, 1.0f, 1.0f, 0.95f));

		auto text = format("{}%", std::int32_t(opacity * 100.0f + 0.5f));
		_root->DrawStringShadow(text, charOffset, chrome.SliderLeft + SliderW + TextGap, centerY + 1.0f,
			IMenuContainer::FontLayer + 278, Alignment::Left,
			Colorf(0.46f, 0.46f, 0.46f, 0.5f), 0.80f, 0.0f, 0.0f, 0.0f, 0.0f, 0.9f);
	}

	void TouchControlsOptionsSection::DrawOutlineRect(float cx, float cy, float hw, float hh,
		std::uint16_t z, float thickness, Colorf color)
	{
		_root->DrawSolid(cx - hw, cy - hh,				z, Alignment::TopLeft, Vector2f(hw * 2.0f, thickness), color);
		_root->DrawSolid(cx - hw, cy + hh - thickness,	z, Alignment::TopLeft, Vector2f(hw * 2.0f, thickness), color);
		_root->DrawSolid(cx - hw, cy - hh + thickness,	z, Alignment::TopLeft, Vector2f(thickness, (hh - thickness) * 2.0f), color);
		_root->DrawSolid(cx + hw - thickness, cy - hh + thickness, z, Alignment::TopLeft, Vector2f(thickness, (hh - thickness) * 2.0f), color);
	}

	void TouchControlsOptionsSection::DrawToggle(float left, float top, float w, float h, bool on)
	{
		// Background rect
		_root->DrawSolid(left, top, IMenuContainer::FontLayer + 238, Alignment::TopLeft,
			Vector2f(w, h), Colorf(1.0f, 1.0f, 1.0f, 0.4f));

		Colorf bgColor = (on ? Colorf(0.2f, 0.6f, 0.2f, 0.85f) : Colorf(0.25f, 0.25f, 0.25f, 0.85f));
		_root->DrawSolid(left + 1.0f, top + 1.0f, IMenuContainer::FontLayer + 240, Alignment::TopLeft,
			Vector2f(w - 2.0f, h - 2.0f), bgColor);

		// Sliding circle (white)
		float circleR = h * 0.3f;
		float circleX = (on ? (left + w - circleR - 3.0f) : (left + circleR + 3.0f));
		float circleY = top + h * 0.5f;
		_root->DrawSolid(circleX - circleR, circleY - circleR, IMenuContainer::FontLayer + 242,
			Alignment::TopLeft, Vector2f(circleR * 2.0f, circleR * 2.0f), Colorf(1.0f, 1.0f, 1.0f, 0.9f));
	}

	TouchControlsOptionsSection::ButtonRect TouchControlsOptionsSection::GetButtonRect(
		TouchButtonSlot slot, Vector2i viewSize) const
	{
		const auto& layout = PreferencesCache::TouchButtons[(std::int32_t)slot];
		float halfSize = GetDefaultHalfSize(slot) * layout.Scale;
		float cx, cy;

		switch (layout.Anchor) {
			case TouchButtonAnchor::BottomLeft:
				cx = layout.EdgeOffset.X + halfSize;
				cy = (float)viewSize.Y - layout.EdgeOffset.Y - halfSize;
				break;
			case TouchButtonAnchor::BottomRight:
				cx = (float)viewSize.X - layout.EdgeOffset.X - halfSize;
				cy = (float)viewSize.Y - layout.EdgeOffset.Y - halfSize;
				break;
			case TouchButtonAnchor::TopLeft:
				cx = layout.EdgeOffset.X + halfSize;
				cy = layout.EdgeOffset.Y + halfSize;
				break;
			case TouchButtonAnchor::TopRight:
			default:
				cx = (float)viewSize.X - layout.EdgeOffset.X - halfSize;
				cy = layout.EdgeOffset.Y + halfSize;
				break;
		}
		return { cx, cy, halfSize, halfSize };
	}

	float TouchControlsOptionsSection::GetDefaultHalfSize(TouchButtonSlot slot)
	{
		switch (slot) {
			case TouchButtonSlot::Dpad: return HUD::DpadSize * DefaultRef * 0.5f;
			case TouchButtonSlot::Fire:
			case TouchButtonSlot::Jump:
			case TouchButtonSlot::Run:  return HUD::ButtonSize * DefaultRef * 0.5f;
			default:                    return HUD::SmallButtonSize * DefaultRef * 0.5f;
		}
	}

	void TouchControlsOptionsSection::ClampEdgeOffset(TouchButtonLayout& layout, Vector2i viewSize)
	{
		layout.EdgeOffset.X = std::clamp(layout.EdgeOffset.X, -150.0f, (float)viewSize.X * 0.75f);
		layout.EdgeOffset.Y = std::clamp(layout.EdgeOffset.Y, -150.0f, (float)viewSize.Y * 0.75f);
	}

	void TouchControlsOptionsSection::ReAnchor(TouchButtonLayout& layout, float cx, float cy,
		float hw, float hh, Vector2i viewSize)
	{
		bool right  = (cx >= (float)viewSize.X * DockThreshold);
		bool bottom = (cy >= (float)viewSize.Y / 3.0f);	// top 1/3 snaps to top, rest to bottom

		TouchButtonAnchor newAnchor;
		float ex, ey;

		if (!right && !bottom) {
			newAnchor = TouchButtonAnchor::TopLeft;
			ex = cx - hw;
			ey = cy - hh;
		} else if (right && !bottom) {
			newAnchor = TouchButtonAnchor::TopRight;
			ex = (float)viewSize.X - (cx + hw);
			ey = cy - hh;
		} else if (!right && bottom) {
			newAnchor = TouchButtonAnchor::BottomLeft;
			ex = cx - hw;
			ey = (float)viewSize.Y - (cy + hh);
		} else {
			newAnchor = TouchButtonAnchor::BottomRight;
			ex = (float)viewSize.X - (cx + hw);
			ey = (float)viewSize.Y - (cy + hh);
		}

		layout.Anchor = newAnchor;
		layout.EdgeOffset.X = std::round(ex);
		layout.EdgeOffset.Y = std::round(ey);
	}

	Vector2f TouchControlsOptionsSection::GetCornerHandlePos(TouchButtonSlot slot, Vector2i viewSize)
	{
		ButtonRect r = GetButtonRect(slot, viewSize);
		switch (PreferencesCache::TouchButtons[(std::int32_t)slot].Anchor) {
			case TouchButtonAnchor::BottomLeft:  return Vector2f(r.CenterX + r.HalfW, r.CenterY - r.HalfH);
			case TouchButtonAnchor::BottomRight: return Vector2f(r.CenterX - r.HalfW, r.CenterY - r.HalfH);
			case TouchButtonAnchor::TopLeft:     return Vector2f(r.CenterX + r.HalfW, r.CenterY + r.HalfH);
			default:                             return Vector2f(r.CenterX - r.HalfW, r.CenterY + r.HalfH);
		}
	}

	void TouchControlsOptionsSection::OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize)
	{
		// The same placement OnDraw() uses, safe area included
		ChromeLayout chrome = GetChromeLayout(viewSize);
		float Row1Y = chrome.Row1Y;
		float Row2Y = chrome.Row2Y;
		float Row3Y = chrome.Row3Y;
		float saveLeft = chrome.SaveLeft;
		float resetLeft = chrome.ResetLeft;

		switch (event.Type) {
			case TouchEventType::Down:
			case TouchEventType::PointerDown: {
				std::int32_t pi = event.FindPointerIndex(event.ActionId);
				if (pi == -1) break;

				float px = event.Pointers[pi].X * (float)viewSize.X;
				float py = event.Pointers[pi].Y * (float)viewSize.Y;

				// While the slider is held, other fingers must not change which button it adjusts
				if (_sliderPointerId != -1) {
					break;
				}

				bool onSlider = (_focusedSlot >= 0 && IsOnOpacitySlider(chrome, px, py));

				// Second finger while dragging → the opacity slider, or start pinch (any position)
				if (_primaryPointerId != -1 && _secondaryPointerId == -1 && _focusedSlot >= 0) {
					if (onSlider) {
						_sliderPointerId = event.ActionId;
						SetOpacityFromTouch(chrome, px);
						break;
					}
					_secondaryPointerId = event.ActionId;
					std::int32_t pIdx = event.FindPointerIndex(_primaryPointerId);
					if (pIdx != -1) {
						float dx = (event.Pointers[pi].X - event.Pointers[pIdx].X) * (float)viewSize.X;
						float dy = (event.Pointers[pi].Y - event.Pointers[pIdx].Y) * (float)viewSize.Y;
						_pinchStartDist = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
						_pinchStartScale = PreferencesCache::TouchButtons[_focusedSlot].Scale;
						_editMode = EditMode::Resizing;
					}
					break;
				}

				if (_primaryPointerId != -1) {
					break;
				}

				// Corner handle hit on focused button (any position, including top bar)
				if (_focusedSlot >= 0) {
					float dx = px - _cornerHandleX;
					float dy = py - _cornerHandleY;
					if (dx * dx + dy * dy <= HandleRadius * HandleRadius) {
						ButtonRect r = GetButtonRect((TouchButtonSlot)_focusedSlot, viewSize);
					float fdx = px - r.CenterX;
					float fdy = py - r.CenterY;

					_primaryPointerId = event.ActionId;
					_primaryStartX = px;
					_primaryStartY = py;
					_pinchStartDist = std::max(1.0f, std::sqrt(fdx * fdx + fdy * fdy));
						_pinchStartScale = PreferencesCache::TouchButtons[_focusedSlot].Scale;
						_resizeCenterX = r.CenterX;
						_resizeCenterY = r.CenterY;
						_resizingViaCorner = true;
						_editMode = EditMode::Resizing;
						_tapDownTime = -1.0f;
						break;
					}
				}

				// Touch button hit test - highest priority, including top bar area
				for (std::int32_t i = (std::int32_t)TouchButtonSlot::Count - 1; i >= 0; i--) {
					ButtonRect r = GetButtonRect((TouchButtonSlot)i, viewSize);
					if (px >= r.CenterX - r.HalfW && px <= r.CenterX + r.HalfW &&
						py >= r.CenterY - r.HalfH && py <= r.CenterY + r.HalfH) {

						_focusedSlot = i;
						Vector2f ch = GetCornerHandlePos((TouchButtonSlot)i, viewSize);
						_cornerHandleX = ch.X;
						_cornerHandleY = ch.Y;

						_primaryPointerId = event.ActionId;
						_primaryStartX = px;
						_primaryStartY = py;
						_slotEdgeOffsetAtStart = PreferencesCache::TouchButtons[i].EdgeOffset;
						_slotAnchorAtStart = PreferencesCache::TouchButtons[i].Anchor;
						_resizingViaCorner = false;
						_editMode = EditMode::Dragging;
						_tapDownTime = 0.0f;
						_tapDownX = px;
						_tapDownY = py;

#if defined(NCINE_HAS_VIBRATIONS)
						if (PreferencesCache::EnableTouchVibration) {
							theApplication().Vibrate(12);
						}
#endif
						break;
					}
				}
				if (_primaryPointerId != -1) {
					break;	// Consumed by a button
				}

				// Opacity slider of the focused button, after the buttons so one moved over it can still be grabbed
				if (onSlider) {
					_sliderPointerId = event.ActionId;
					SetOpacityFromTouch(chrome, px);
					break;
				}

				// Fixed UI - only if no touch button was hit
				// Back: tap title row (top area, center portion)
				/*if (py < Row1Y && std::fabs(px - (float)viewSize.X * 0.5f) < (float)viewSize.X * 0.25f) {
					_root->PlaySfx("MenuSelect"_s, 0.5f);
					_root->LeaveSection();
					return;
				}*/

				// Save button (Row 1, left side)
				if (py >= Row1Y && py <= Row1Y + BtnH && px >= saveLeft && px <= saveLeft + BtnW) {
					_root->PlaySfx("MenuSelect"_s, 0.6f);
					_root->LeaveSection();
					return;
				}

				// Reset button (Row 1, right side)
				if (py >= Row1Y && py <= Row1Y + BtnH && px >= resetLeft && px <= resetLeft + BtnW) {
					PreferencesCache::ResetTouchButtons();
					_isDirty = true;
					_focusedSlot = -1;
					_root->PlaySfx("MenuSelect"_s, 0.6f);
					break;
				}

				// Joystick toggle (Row 2) — tapping anywhere across the row toggles it
				if (py >= Row2Y && py <= Row2Y + ToggleH + 4.0f &&
					px >= saveLeft && px <= resetLeft + BtnW) {
					PreferencesCache::EnableTouchJoystick = !PreferencesCache::EnableTouchJoystick;
					_isDirty = true;
					_root->PlaySfx("MenuSelect"_s, 0.6f);
					break;
				}

#if defined(NCINE_HAS_VIBRATIONS)
				// Vibration toggle (Row 3) — tapping anywhere across the row toggles it
				if (py >= Row3Y && py <= Row3Y + ToggleH + 4.0f &&
					px >= saveLeft && px <= resetLeft + BtnW) {
					PreferencesCache::EnableTouchVibration = !PreferencesCache::EnableTouchVibration;
					_isDirty = true;
					_root->PlaySfx("MenuSelect"_s, 0.6f);
					if (PreferencesCache::EnableTouchVibration) {
						theApplication().Vibrate(12);
					}
					break;
				}
#endif
				break;
			}

			case TouchEventType::Move: {
				if (_sliderPointerId != -1) {
					std::int32_t si = event.FindPointerIndex(_sliderPointerId);
					if (si != -1) {
						SetOpacityFromTouch(chrome, event.Pointers[si].X * (float)viewSize.X);
					}
				}
				if (_primaryPointerId == -1) break;
				std::int32_t pi = event.FindPointerIndex(_primaryPointerId);
				if (pi == -1) break;

				float px = event.Pointers[pi].X * (float)viewSize.X;
				float py = event.Pointers[pi].Y * (float)viewSize.Y;

				if (_editMode == EditMode::Resizing && _secondaryPointerId != -1) {
					// Pinch resize
					std::int32_t si = event.FindPointerIndex(_secondaryPointerId);
					if (si != -1) {
						float dx = (event.Pointers[pi].X - event.Pointers[si].X) * (float)viewSize.X;
						float dy = (event.Pointers[pi].Y - event.Pointers[si].Y) * (float)viewSize.Y;
						float newDist = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
						PreferencesCache::TouchButtons[_focusedSlot].Scale =
							std::clamp(_pinchStartScale * (newDist / _pinchStartDist), MinScale, MaxScale);
						_isDirty = true;

						Vector2f ch = GetCornerHandlePos((TouchButtonSlot)_focusedSlot, viewSize);
						_cornerHandleX = ch.X;
						_cornerHandleY = ch.Y;
					}
				} else if (_editMode == EditMode::Resizing && _resizingViaCorner) {
					// Corner drag resize — use the center saved at gesture start to avoid feedback loop
					float dx = px - _resizeCenterX;
					float dy = py - _resizeCenterY;
					float newDist = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
					PreferencesCache::TouchButtons[_focusedSlot].Scale =
						std::clamp(_pinchStartScale * (newDist / _pinchStartDist), MinScale, MaxScale);
					_isDirty = true;

					Vector2f ch = GetCornerHandlePos((TouchButtonSlot)_focusedSlot, viewSize);
					_cornerHandleX = ch.X;
					_cornerHandleY = ch.Y;
				} else if (_editMode == EditMode::Dragging && _focusedSlot >= 0) {
					auto& layout = PreferencesCache::TouchButtons[_focusedSlot];
					float halfSize = GetDefaultHalfSize((TouchButtonSlot)_focusedSlot) * layout.Scale;

					// Recompute start center from saved anchor + edge offset
					float startCx, startCy;
					switch (_slotAnchorAtStart) {
						case TouchButtonAnchor::BottomLeft:
							startCx = _slotEdgeOffsetAtStart.X + halfSize;
							startCy = (float)viewSize.Y - _slotEdgeOffsetAtStart.Y - halfSize;
							break;
						case TouchButtonAnchor::BottomRight:
							startCx = (float)viewSize.X - _slotEdgeOffsetAtStart.X - halfSize;
							startCy = (float)viewSize.Y - _slotEdgeOffsetAtStart.Y - halfSize;
							break;
						case TouchButtonAnchor::TopLeft:
							startCx = _slotEdgeOffsetAtStart.X + halfSize;
							startCy = _slotEdgeOffsetAtStart.Y + halfSize;
							break;
						default:
							startCx = (float)viewSize.X - _slotEdgeOffsetAtStart.X - halfSize;
							startCy = _slotEdgeOffsetAtStart.Y + halfSize;
							break;
					}

					float newCx = startCx + (px - _primaryStartX);
					float newCy = startCy + (py - _primaryStartY);

					ReAnchor(layout, newCx, newCy, halfSize, halfSize, viewSize);
					ClampEdgeOffset(layout, viewSize);
					_isDirty = true;

					Vector2f ch = GetCornerHandlePos((TouchButtonSlot)_focusedSlot, viewSize);
					_cornerHandleX = ch.X;
					_cornerHandleY = ch.Y;

					// Invalidate tap if moved too much
					if (_tapDownTime >= 0.0f) {
						float tdx = px - _tapDownX;
						float tdy = py - _tapDownY;
						if (tdx * tdx + tdy * tdy > 400.0f) {
							_tapDownTime = -1.0f;
						}
					}
				}
				break;
			}

			case TouchEventType::Up: {
				_sliderPointerId = -1;
				if (_tapDownTime >= 0.0f && _tapDownTime < 30.0f && _focusedSlot >= 0) {
					_bounceAnim[_focusedSlot] = 1.0f;
					_root->PlaySfx("MenuSelect"_s, 0.35f);
				}
				_primaryPointerId = -1;
				_secondaryPointerId = -1;
				_editMode = EditMode::None;
				_resizingViaCorner = false;
				_tapDownTime = -1.0f;

#if defined(NCINE_HAS_VIBRATIONS)
				if (PreferencesCache::EnableTouchVibration) {
					theApplication().Vibrate(6);
				}
#endif
				break;
			}

			case TouchEventType::PointerUp: {
				if (event.ActionId == _sliderPointerId) {
					_sliderPointerId = -1;
				} else if (event.ActionId == _secondaryPointerId) {
					_secondaryPointerId = -1;
					if (_editMode == EditMode::Resizing && _primaryPointerId != -1) {
						_editMode = EditMode::Dragging;
					}
				} else if (event.ActionId == _primaryPointerId) {
					if (_tapDownTime >= 0.0f && _tapDownTime < 30.0f && _focusedSlot >= 0) {
						_bounceAnim[_focusedSlot] = 1.0f;
						_root->PlaySfx("MenuSelect"_s, 0.35f);
					}
					_primaryPointerId = -1;
					_resizingViaCorner = false;
					_editMode = EditMode::None;
					_tapDownTime = -1.0f;

#if defined(NCINE_HAS_VIBRATIONS)
					if (PreferencesCache::EnableTouchVibration) {
						theApplication().Vibrate(6);
					}
#endif
				}
				break;
			}
		}
	}
}

#endif
