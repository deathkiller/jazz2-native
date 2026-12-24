#include "SurfaceInput.h"

#if defined(WITH_UI_WINDOWS)

#include "DetachedWindow.h"
#include "Surface.h"
#include "Widgets.h"

#include "../../../nCine/Application.h"
#include "../../../nCine/Graphics/IGfxDevice.h"
#include "../../../nCine/Input/IInputManager.h"

#include <algorithm>
#include <cmath>

namespace Jazz2::UI::Windows
{
	namespace
	{
		// Units a frame the cursor of a gamepad moves by with the stick pushed all the way, then faster the longer the stick
		// is held, up to the boost
		constexpr float GamepadCursorSpeed = 8.0f;
		constexpr float GamepadMaxBoost = 2.0f;
		constexpr float GamepadBoostFrames = 60.0f;
		// Units of the height of the screen below which the cursor moves slower, in proportion down to half
		constexpr float GamepadSpeedReferenceHeight = 540.0f;
		constexpr float GamepadMinSpeedFactor = 0.5f;
		// Steps of the wheel a frame a stick scrolls a list by, pushed all the way
		constexpr float GamepadScrollSpeed = 0.15f;
		// Units from the top or the bottom edge of a list that scrolls where the cursor scrolls it, and the units a frame
		// it scrolls by with the cursor at the very edge
		constexpr float GamepadEdgeScrollZone = 12.0f;
		constexpr float GamepadEdgeScrollSpeed = 6.0f;
		// Frames before a button of the pad held starts to repeat, and between the repeats
		constexpr float GamepadRepeatDelay = 18.0f;
		constexpr float GamepadRepeatInterval = 5.0f;

		ScrollView* FindScrollView(Surface& surface, bool onlyScrollable)
		{
			for (Element* element = surface.GetHover(); element != nullptr; element = element->GetParent()) {
				ScrollView* scrollView = runtime_cast<ScrollView>(element);
				if (scrollView != nullptr && (!onlyScrollable || scrollView->IsScrollable())) {
					return scrollView;
				}
			}
			return nullptr;
		}
	}

	HeldPointer::HeldPointer()
		: _windowId(0), _heldButtons(0), _missedReleaseFrames(0), _movedThisFrame(false)
	{
	}

	void HeldPointer::OnDown(MouseButton button, std::uint32_t windowId)
	{
		_windowId = windowId;
		_heldButtons |= GetButtonBit(button);
	}

	void HeldPointer::OnUp(MouseButton button, std::uint32_t windowId)
	{
		_windowId = windowId;
		_heldButtons &= ~GetButtonBit(button);
	}

	void HeldPointer::OnMove(Vector2f pos, std::uint32_t windowId)
	{
		_pos = pos;
		_windowId = windowId;
		_movedThisFrame = true;
	}

	void HeldPointer::Forget()
	{
		_heldButtons = 0;
	}

	void HeldPointer::Update(Function<void(Vector2f)>&& onMove, Function<void(MouseButton)>&& onUp)
	{
#if defined(NCINE_HAS_AUXILIARY_WINDOWS)
		bool movedThisFrame = _movedThisFrame;
		_movedThisFrame = false;
		if (_heldButtons != 0 && !movedThisFrame) {
			IGfxDevice& gfxDevice = theApplication().GetGfxDevice();
			Vector2i global;
			if (gfxDevice.GetGlobalMousePosition(global)) {
				Vector2i mainPos = gfxDevice.GetWindowPosition();
				Vector2i units = global - mainPos;
				if (AuxiliaryWindow* window = AuxiliaryWindow::FindById(_windowId)) {
					// As the backend makes positions over that window relative to the main window
					Recti bounds = window->GetBounds();
					float scale = window->GetInputScale();
					units = Vector2i(std::int32_t(std::round(float(global.X - bounds.X) * scale)) + bounds.X - mainPos.X,
						std::int32_t(std::round(float(global.Y - bounds.Y) * scale)) + bounds.Y - mainPos.Y);
				}
				Vector2f pos = ToDrawable(units.X, units.Y);
				if ((pos - _pos).SqrLength() >= 1.0f) {
					_pos = pos;
					onMove(pos);
				}
			}
		}

		// Told by the system, a button is released a frame later, in case the event is only late
		if (_heldButtons != 0) {
			std::uint32_t buttons;
			std::uint32_t missed = (theApplication().GetGfxDevice().GetGlobalMouseButtons(buttons) ? (_heldButtons & ~buttons) : 0);
			if (missed == 0) {
				_missedReleaseFrames = 0;
			} else if (++_missedReleaseFrames >= 2) {
				_missedReleaseFrames = 0;
				_heldButtons &= ~missed;
				for (MouseButton button : { MouseButton::Left, MouseButton::Right, MouseButton::Middle }) {
					if ((missed & GetButtonBit(button)) != 0) {
						onUp(button);
					}
				}
			}
		}
#else
		static_cast<void>(onMove);
		static_cast<void>(onUp);
#endif
	}

	Vector2f HeldPointer::ToDrawable(std::int32_t x, std::int32_t y)
	{
		IGfxDevice& gfxDevice = theApplication().GetGfxDevice();
		float scaleX = (gfxDevice.GetWidth() > 0 ? float(gfxDevice.GetDrawableWidth()) / float(gfxDevice.GetWidth()) : 1.0f);
		float scaleY = (gfxDevice.GetHeight() > 0 ? float(gfxDevice.GetDrawableHeight()) / float(gfxDevice.GetHeight()) : 1.0f);
		return Vector2f(x * scaleX, y * scaleY);
	}

	std::uint32_t HeldPointer::GetButtonBit(MouseButton button)
	{
		switch (button) {
			case MouseButton::Left: return 0x01;
			case MouseButton::Right: return 0x02;
			case MouseButton::Middle: return 0x04;
			default: return 0;
		}
	}

	ScreenKeyboard::ScreenKeyboard()
		: _isShown(false)
	{
	}

	bool ScreenKeyboard::Show(TextBox& field)
	{
		if (!field.ShowScreenKeyboard()) {
			return false;
		}
		// The keyboard of the interface closes by itself, only one of the system is hidden again, see Update()
		if (theApplication().CanShowScreenKeyboard()) {
			_isShown = true;
		}
		return true;
	}

	void ScreenKeyboard::Update(Surface* surface)
	{
		// It covers a part of the screen, so it goes away once nothing is typed into, the next box tapped asks for it again
		if (_isShown) {
			Element* focus = (surface != nullptr ? surface->GetFocus() : nullptr);
			if (focus == nullptr || runtime_cast<TextBox>(focus) == nullptr) {
				_isShown = false;
				theApplication().HideScreenKeyboard();
			}
		}
		if (surface != nullptr) {
			surface->KeyboardInset = (_isShown ? float(theApplication().GetScreenKeyboardInset()) : 0.0f);
		}
	}

	bool CursorScroll::AtEdge(Surface& surface, Vector2f cursor, float timeMult)
	{
		ScrollView* scrollView = FindScrollView(surface, true);
		if (scrollView == nullptr) {
			return false;
		}

		float scale = surface.GetScale();
		float zone = std::min(std::round(GamepadEdgeScrollZone * scale), scrollView->Bounds.H * 0.25f);
		float fromTop = cursor.Y - scrollView->Bounds.Y;
		float fromBottom = scrollView->Bounds.Y + scrollView->Bounds.H - 1.0f - cursor.Y;
		float depth = 0.0f;
		if (fromTop < zone) {
			depth = -(1.0f - std::max(fromTop, 0.0f) / zone);
		} else if (fromBottom < zone) {
			depth = 1.0f - std::max(fromBottom, 0.0f) / zone;
		}
		if (depth == 0.0f) {
			return false;
		}
		float scroll = scrollView->GetScroll();
		scrollView->ScrollTo(scroll + depth * GamepadEdgeScrollSpeed * scale * timeMult, true);
		return (scrollView->GetScroll() != scroll);
	}

	bool CursorScroll::ByStick(Surface& surface, Vector2f cursor, float stick, float timeMult)
	{
		if (stick == 0.0f) {
			return false;
		}
		ScrollView* scrollView = FindScrollView(surface, false);
		if (scrollView == nullptr) {
			return false;
		}
		PointerEvent wheel;
		wheel.Pos = cursor;
		wheel.Wheel = Vector2f(0.0f, -stick * std::abs(stick) * GamepadScrollSpeed * timeMult);
		return scrollView->OnWheel(wheel);
	}

	SurfaceInput::SurfaceInput(Surface& surface)
		: AcceptsGamepad(true), _surface(surface), _device(Device::KeyboardMouse), _modifiers(0), _touchId(-1), _hadActivity(false), _gamepadButtons(0),
			_gamepadRepeat(0.0f), _gamepadCursorHold(0.0f), _gamepadUsesFocus(false), _gamepadIsKnown(false)
	{
		Vector2f screenSize = surface.GetScreenSize();
		_gamepadCursor = screenSize * 0.5f;
	}

	bool SurfaceInput::TakeActivity()
	{
		bool hadActivity = _hadActivity;
		_hadActivity = false;
		return hadActivity;
	}

	bool SurfaceInput::IsScaleChangedByWheel() const
	{
		return ((_modifiers & KeyMod::Ctrl) != 0 && (_modifiers & KeyMod::Shift) != 0);
	}

	void SurfaceInput::SetDevice(Device device)
	{
		_hadActivity = true;
		if (_device == device) {
			return;
		}
		_device = device;
		// Tooltips by holding a finger still and lists scrolled by dragging them
		_surface.TouchInput = (device == Device::Touch);
		if (device == Device::Gamepad) {
			_gamepadCursor = _pointerPos;
		}
	}

	void SurfaceInput::Update(float timeMult)
	{
		_held.Update([this](Vector2f pos) { PointerMove(pos); }, [this](MouseButton button) { PointerUp(_pointerPos, button); });
		if (AcceptsGamepad) {
			UpdateGamepad(timeMult);
		} else {
			// What is held once it can be used again must not press anything
			_gamepadIsKnown = false;
		}
		_screenKeyboard.Update(&_surface);
		_surface.ShowVirtualCursor = (_device == Device::Gamepad && !_gamepadUsesFocus && AcceptsGamepad);
		_surface.VirtualCursor = _gamepadCursor;
	}

	bool SurfaceInput::PressKey(Keys key)
	{
		KeyboardEvent event;
		event.Sym = key;
		return _surface.OnKeyPressed(event);
	}

	void SurfaceInput::MoveFocus(Vector2i direction)
	{
		_surface.MoveFocusTo(direction);
	}

	void SurfaceInput::OnKeyPressed(const KeyboardEvent& event)
	{
		_modifiers = event.Mod;
		SetDevice(Device::KeyboardMouse);

		bool ctrl = (event.Mod & KeyMod::Ctrl) != 0;
		bool shift = (event.Mod & KeyMod::Shift) != 0;
		bool alt = (event.Mod & KeyMod::Alt) != 0;
		if (ctrl && shift && !alt && OnChangeScale) {
			switch (event.Sym) {
				case Keys::Plus:
				case Keys::Equals:
				case Keys::NumPadPlus: OnChangeScale(1); return;
				case Keys::Minus:
				case Keys::NumPadMinus: OnChangeScale(-1); return;
				case Keys::D0:
				case Keys::NumPad0: OnChangeScale(0); return;
				default: break;
			}
		}
		if (ctrl && !shift && !alt && OnSwitchPage && (event.Sym == Keys::PageUp || event.Sym == Keys::PageDown)) {
			if (!_surface.HasModal()) {
				OnSwitchPage(event.Sym == Keys::PageDown ? 1 : -1);
			}
			return;
		}

		if (_surface.OnKeyPressed(event) || ctrl || shift || alt) {
			return;
		}
		switch (event.Sym) {
			case Keys::Left: MoveFocus(Vector2i(-1, 0)); break;
			case Keys::Right: MoveFocus(Vector2i(1, 0)); break;
			case Keys::Up: MoveFocus(Vector2i(0, -1)); break;
			case Keys::Down: MoveFocus(Vector2i(0, 1)); break;
			default: break;
		}
	}

	void SurfaceInput::OnKeyReleased(const KeyboardEvent& event)
	{
		_modifiers = event.Mod;
	}

	void SurfaceInput::OnTextInput(const TextInputEvent& event)
	{
		_hadActivity = true;
		_surface.OnTextInput(event);
	}

	void SurfaceInput::PointerMove(Vector2f pos)
	{
		_pointerPos = pos;
		_surface.TrackPointer(pos);

		PointerEvent event;
		event.Pos = pos;
		event.Modifiers = _modifiers;
		event.WindowId = _held.GetWindowId();
		_surface.OnPointerMove(event);
	}

	void SurfaceInput::PointerDown(Vector2f pos, MouseButton button)
	{
		_pointerPos = pos;
		PointerEvent event;
		event.Pos = pos;
		event.Button = button;
		event.Modifiers = _modifiers;
		event.WindowId = _held.GetWindowId();
		_surface.OnPointerDown(event);
	}

	void SurfaceInput::PointerUp(Vector2f pos, MouseButton button)
	{
		_pointerPos = pos;
		PointerEvent event;
		event.Pos = pos;
		event.Button = button;
		event.Modifiers = _modifiers;
		event.WindowId = _held.GetWindowId();
		_surface.OnPointerUp(event);
	}

	void SurfaceInput::OnMouseDown(const MouseEvent& event)
	{
		SetDevice(Device::KeyboardMouse);
		_held.OnDown(event.Button, event.WindowId);
		PointerDown(HeldPointer::ToDrawable(event.X, event.Y), event.Button);
	}

	void SurfaceInput::OnMouseUp(const MouseEvent& event)
	{
		_held.OnUp(event.Button, event.WindowId);
		PointerUp(HeldPointer::ToDrawable(event.X, event.Y), event.Button);
	}

	void SurfaceInput::OnMouseMove(const MouseState& state)
	{
		Vector2f pos = HeldPointer::ToDrawable(state.X, state.Y);
		bool moved = ((pos - _held.GetPosition()).Length() >= 4.0f);
		_held.OnMove(pos, state.WindowId);
		if (_device == Device::Gamepad && !moved) {
			// The mouse barely moved, the gamepad is still used
			return;
		}
		SetDevice(Device::KeyboardMouse);
		PointerMove(pos);
	}

	void SurfaceInput::OnMouseWheel(const ScrollEvent& event)
	{
		SetDevice(Device::KeyboardMouse);
		if (event.Y != 0.0f && IsScaleChangedByWheel()) {
			if (OnChangeScale) {
				OnChangeScale(event.Y > 0.0f ? 1 : -1);
			}
			return;
		}
		PointerEvent wheel;
		wheel.Pos = _pointerPos;
		wheel.Wheel = Vector2f(event.X, event.Y);
		wheel.Modifiers = _modifiers;
		wheel.WindowId = event.WindowId;
		_surface.OnWheel(wheel);
	}

	void SurfaceInput::OnTouchEvent(const TouchEvent& event)
	{
		SetDevice(Device::Touch);
		Vector2f screenSize = _surface.GetScreenSize();
		auto positionOf = [screenSize](const TouchEvent::Pointer& pointer) {
			return Vector2f(pointer.X * screenSize.X, pointer.Y * screenSize.Y);
		};

		// The first finger is the pointer, the others do nothing
		std::int32_t actionIndex = event.FindPointerIndex(event.ActionId);
		bool pressed = (event.Type == TouchEventType::Down || event.Type == TouchEventType::PointerDown);
		bool released = (event.Type == TouchEventType::Up || event.Type == TouchEventType::PointerUp);
		if (pressed && _touchId < 0 && actionIndex >= 0) {
			_touchId = event.ActionId;
			Vector2f pos = positionOf(event.Pointers[actionIndex]);
			PointerMove(pos);
			PointerDown(pos, MouseButton::Left);
			return;
		}
		if (_touchId < 0) {
			return;
		}
		if (released && event.ActionId == _touchId && actionIndex >= 0) {
			_touchId = -1;
			PointerUp(positionOf(event.Pointers[actionIndex]), MouseButton::Left);
			if (TextBox* field = (_surface.GetFocus() != nullptr ? runtime_cast<TextBox>(_surface.GetFocus()) : nullptr)) {
				_screenKeyboard.Show(*field);
			}
			return;
		}
		std::int32_t index = event.FindPointerIndex(_touchId);
		if (index < 0 || (event.Type == TouchEventType::Up && event.ActionId < 0)) {
			// Gone without being lifted or taken away by the system, what it held isn't clicked
			_touchId = -1;
			_surface.CancelPointerCapture();
		} else if (event.Type == TouchEventType::Move) {
			PointerMove(positionOf(event.Pointers[index]));
		}
	}

	void SurfaceInput::UpdateGamepad(float timeMult)
	{
		IInputManager& input = theApplication().GetInputManager();
		const JoyMappedState* state = nullptr;
		std::int32_t joyId = -1;
		for (std::int32_t i = 0; i < IInputManager::MaxNumJoysticks; i++) {
			if (input.IsJoyMapped(i)) {
				state = &input.GetJoyMappedState(i);
				joyId = i;
				break;
			}
		}
		if (state == nullptr) {
			_gamepadButtons = 0;
			return;
		}

		std::uint32_t buttons = 0;
		for (std::int32_t i = 0; i < std::int32_t(ButtonName::Count); i++) {
			if (state->IsButtonPressed(ButtonName(i))) {
				buttons |= (1u << i);
			}
		}
		if (!_gamepadIsKnown) {
			// The button that opened the surface is still held, it must not press anything in it
			_gamepadIsKnown = true;
			_gamepadButtons = buttons;
			return;
		}
		std::uint32_t pressed = (buttons & ~_gamepadButtons);
		std::uint32_t released = (_gamepadButtons & ~buttons);
		_gamepadButtons = buttons;
		auto wasPressed = [pressed](ButtonName name) { return (pressed & (1u << std::int32_t(name))) != 0; };
		auto wasReleased = [released](ButtonName name) { return (released & (1u << std::int32_t(name))) != 0; };
		auto isHeld = [buttons](ButtonName name) { return (buttons & (1u << std::int32_t(name))) != 0; };

		Vector2f leftStick(state->GetAxisValue(AxisName::LeftX), state->GetAxisValue(AxisName::LeftY));
		Vector2f rightStick(state->GetAxisValue(AxisName::RightX), state->GetAxisValue(AxisName::RightY));
		input.DeadZoneNormalize(leftStick, IInputManager::LeftStickDeadZone);
		input.DeadZoneNormalize(rightStick, IInputManager::RightStickDeadZone);
		if (pressed != 0 || leftStick.Length() > 0.0f || rightStick.Length() > 0.0f) {
			SetDevice(Device::Gamepad);
		}
		if (_device != Device::Gamepad) {
			return;
		}
		// Without a right stick, the left one scrolls while B is held
		if (!input.JoyHasMappedAxis(joyId, AxisName::RightX) && isHeld(ButtonName::B)) {
			rightStick = leftStick;
			leftStick = Vector2f::Zero;
		}

		float scale = _surface.GetScale();
		Vector2f screenSize = _surface.GetScreenSize();
		bool cursorMoved = false;
		float push = leftStick.Length();
		if (push > 0.0f) {
			_gamepadUsesFocus = false;
			_gamepadCursorHold = std::min(_gamepadCursorHold + timeMult, GamepadBoostFrames);
			float speedFactor = std::clamp(screenSize.Y / (scale * GamepadSpeedReferenceHeight), GamepadMinSpeedFactor, 1.0f);
			float boost = 1.0f + (GamepadMaxBoost - 1.0f) * (_gamepadCursorHold / GamepadBoostFrames);
			_gamepadCursor += leftStick * (GamepadCursorSpeed * scale * speedFactor * push * boost * timeMult);
			_gamepadCursor.X = std::clamp(_gamepadCursor.X, 0.0f, screenSize.X - 1.0f);
			_gamepadCursor.Y = std::clamp(_gamepadCursor.Y, 0.0f, screenSize.Y - 1.0f);
			cursorMoved = true;
		} else {
			_gamepadCursorHold = 0.0f;
		}

		// The pad goes to the focused control first, a list moves through its rows by it
		Vector2i direction(std::int32_t(isHeld(ButtonName::Right)) - std::int32_t(isHeld(ButtonName::Left)),
			std::int32_t(isHeld(ButtonName::Down)) - std::int32_t(isHeld(ButtonName::Up)));
		if (direction.X != 0 || direction.Y != 0) {
			bool move = false;
			if (wasPressed(ButtonName::Up) || wasPressed(ButtonName::Down) || wasPressed(ButtonName::Left) || wasPressed(ButtonName::Right)) {
				_gamepadRepeat = GamepadRepeatDelay;
				move = true;
			} else {
				_gamepadRepeat -= timeMult;
				if (_gamepadRepeat <= 0.0f) {
					_gamepadRepeat = GamepadRepeatInterval;
					move = true;
				}
			}
			if (move) {
				_gamepadUsesFocus = true;
				Keys key = (direction.Y != 0 ? (direction.Y < 0 ? Keys::Up : Keys::Down) : (direction.X < 0 ? Keys::Left : Keys::Right));
				if (_surface.GetFocus() == nullptr || !PressKey(key)) {
					MoveFocus(direction.Y != 0 ? Vector2i(0, direction.Y) : Vector2i(direction.X, 0));
				}
				if (Element* focus = _surface.GetFocus()) {
					// The cursor goes with it, so the stick continues from there
					_gamepadCursor = Vector2f(focus->Bounds.X + focus->Bounds.W * 0.5f, focus->Bounds.Y + focus->Bounds.H * 0.5f);
				}
			}
		}

		if (!_gamepadUsesFocus && CursorScroll::AtEdge(_surface, _gamepadCursor, timeMult)) {
			cursorMoved = true;
		}
		if (CursorScroll::ByStick(_surface, _gamepadCursor, rightStick.Y, timeMult)) {
			cursorMoved = true;
		}
		if (cursorMoved) {
			PointerMove(_gamepadCursor);
		}

		if (wasPressed(ButtonName::A)) {
			if (_gamepadUsesFocus && _surface.GetFocus() != nullptr) {
				TextBox* field = runtime_cast<TextBox>(_surface.GetFocus());
				if (field == nullptr || !_screenKeyboard.Show(*field)) {
					PressKey(Keys::Return);
				}
			} else {
				PointerDown(_gamepadCursor, MouseButton::Left);
			}
		}
		if (wasReleased(ButtonName::A) && !_gamepadUsesFocus) {
			PointerUp(_gamepadCursor, MouseButton::Left);
			if (TextBox* field = (_surface.GetFocus() != nullptr ? runtime_cast<TextBox>(_surface.GetFocus()) : nullptr)) {
				_screenKeyboard.Show(*field);
			}
		}
		if (wasPressed(ButtonName::X)) {
			// Opens the menu of what is under the cursor, as the right button of a mouse
			PointerDown(_gamepadCursor, MouseButton::Right);
			PointerUp(_gamepadCursor, MouseButton::Right);
		}
		if (wasPressed(ButtonName::B) || wasPressed(ButtonName::Back)) {
			// A window is closed by the key only if it's used, so the pointer has to be over it
			PressKey(Keys::Escape);
		}
		if (OnSwitchPage && !_surface.HasModal()) {
			if (wasPressed(ButtonName::LeftBumper)) {
				OnSwitchPage(-1);
			}
			if (wasPressed(ButtonName::RightBumper)) {
				OnSwitchPage(1);
			}
		}
	}
}

#endif
