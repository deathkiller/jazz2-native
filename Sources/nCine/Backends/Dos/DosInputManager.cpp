#if defined(WITH_DOS)

#include "DosInputManager.h"
#include "DosPlatform.h"
#include "../../Application.h"
#include "../../Graphics/IGfxDevice.h"
#include "../../Input/JoyMapping.h"
#include "../../Input/IInputEventHandler.h"
#include "../../../Main.h"

#include <algorithm>
#include <cstring>

#include <dpmi.h>
#include <go32.h>
#include <pc.h>
#include <sys/farptr.h>

namespace nCine
{
	const std::int32_t IInputManager::MaxNumJoysticks = 2;
}

namespace nCine::Backends
{
	namespace
	{
		constexpr std::uint32_t ScancodeQueueSize = 256;
		constexpr std::int32_t KeyboardInterrupt = 9;

		// Written by the interrupt handler, so everything here is locked in memory
		volatile std::uint8_t _scancodeQueue[ScancodeQueueSize];
		volatile std::uint32_t _scancodeHead = 0;

		std::uint32_t _scancodeTail = 0;
		_go32_dpmi_seginfo _previousKeyboardHandler;
		_go32_dpmi_seginfo _keyboardHandler;
		bool _keyboardHooked = false;
		bool _extendedCode = false;
		std::int32_t _pauseCodesLeft = 0;
		bool _capsLock = false;
		bool _numLock = false;
		// Keys pressed and released within one frame, their release is reported a frame later
		Keys _tappedKeys[16];
		std::int32_t _tappedKeyCount = 0;
		bool _pressedThisFrame[std::int32_t(Keys::Count)];

		bool _mousePresent = false;
		bool _mouseHasWheel = false;

		KeyboardEvent _keyboardEvent;
		TextInputEvent _textInputEvent;
		MouseEvent _mouseEvent;
		ScrollEvent _scrollEvent;

		// Scancode set 1, the codes are positional and the same on every national layout
		const Keys ScancodeMap[] = {
			Keys::Unknown, Keys::Escape,
			Keys::D1, Keys::D2, Keys::D3, Keys::D4, Keys::D5, Keys::D6, Keys::D7, Keys::D8, Keys::D9, Keys::D0,
			Keys::Minus, Keys::Equals, Keys::Backspace, Keys::Tab,
			Keys::Q, Keys::W, Keys::E, Keys::R, Keys::T, Keys::Y, Keys::U, Keys::I, Keys::O, Keys::P,
			Keys::LeftBracket, Keys::RightBracket, Keys::Return, Keys::LCtrl,
			Keys::A, Keys::S, Keys::D, Keys::F, Keys::G, Keys::H, Keys::J, Keys::K, Keys::L,
			Keys::Semicolon, Keys::Quote, Keys::Backquote, Keys::LShift, Keys::Backslash,
			Keys::Z, Keys::X, Keys::C, Keys::V, Keys::B, Keys::N, Keys::M,
			Keys::Comma, Keys::Period, Keys::Slash, Keys::RShift, Keys::NumPadMultiply, Keys::LAlt, Keys::Space, Keys::CapsLock,
			Keys::F1, Keys::F2, Keys::F3, Keys::F4, Keys::F5, Keys::F6, Keys::F7, Keys::F8, Keys::F9, Keys::F10,
			Keys::NumLock, Keys::ScrollLock,
			Keys::NumPad7, Keys::NumPad8, Keys::NumPad9, Keys::NumPadMinus,
			Keys::NumPad4, Keys::NumPad5, Keys::NumPad6, Keys::NumPadPlus,
			Keys::NumPad1, Keys::NumPad2, Keys::NumPad3, Keys::NumPad0, Keys::NumPadPeriod,
			Keys::SysReq, Keys::Unknown, Keys::Unknown, Keys::F11, Keys::F12
		};

		// Characters of the scancodes 0x00-0x39 on the US layout
		const char PlainCharacters[] = "\0\0" "1234567890-=" "\0\0" "qwertyuiop[]" "\0\0" "asdfghjkl;'`" "\0\\" "zxcvbnm,./" "\0*\0 ";
		const char ShiftedCharacters[] = "\0\0" "!@#$%^&*()_+" "\0\0" "QWERTYUIOP{}" "\0\0" "ASDFGHJKL:\"~" "\0|" "ZXCVBNM<>?" "\0*\0 ";
		// Characters of the numeric keypad, scancodes 0x47-0x53
		const char NumPadCharacters[] = "789-456+1230.";

		void OnKeyboardInterrupt()
		{
			_scancodeQueue[_scancodeHead % ScancodeQueueSize] = inportb(0x60);
			_scancodeHead = _scancodeHead + 1;
			outportb(0x20, 0x20);
		}

		void UnhookKeyboard()
		{
			if (_keyboardHooked) {
				_keyboardHooked = false;
				_go32_dpmi_set_protected_mode_interrupt_vector(KeyboardInterrupt, &_previousKeyboardHandler);
				// The BIOS has not seen the releases of the modifier keys
				_farpokeb(_dos_ds, 0x417, _farpeekb(_dos_ds, 0x417) & 0xF0);
			}
		}
	}

	DosMouseState DosInputManager::_mouseState;
	DosKeyboardState DosInputManager::_keyboardState;

	DosMouseState::DosMouseState()
		: _buttons(0)
	{
		X = 0;
		Y = 0;
	}

	bool DosMouseState::IsButtonDown(MouseButton button) const
	{
		return (_buttons & (1u << std::uint32_t(button))) != 0;
	}

	DosKeyboardState::DosKeyboardState()
	{
		std::memset(_keys, 0, sizeof(_keys));
	}

	bool DosKeyboardState::IsKeyDown(Keys key) const
	{
		return (key != Keys::Unknown && _keys[std::int32_t(key)]);
	}

	bool DosJoystickState::IsButtonPressed(int buttonId) const
	{
		static_cast<void>(buttonId);
		return false;
	}

	unsigned char DosJoystickState::GetHatState(int hatId) const
	{
		static_cast<void>(hatId);
		return HatState::Centered;
	}

	float DosJoystickState::GetAxisValue(int axisId) const
	{
		static_cast<void>(axisId);
		return 0.0f;
	}

	DosInputManager::DosInputManager()
	{
		_joyMapping.Init(this);

		// The lock states the BIOS has tracked so far
		const std::uint8_t biosFlags = _farpeekb(_dos_ds, 0x417);
		_numLock = (biosFlags & 0x20) != 0;
		_capsLock = (biosFlags & 0x40) != 0;

		DosPlatform::LockMemory(const_cast<std::uint8_t*>(_scancodeQueue), sizeof(_scancodeQueue));
		DosPlatform::LockMemory(const_cast<std::uint32_t*>(&_scancodeHead), sizeof(_scancodeHead));
		// The length of the handler is not known, a page covers it
		_go32_dpmi_lock_code(reinterpret_cast<void*>(OnKeyboardInterrupt), 4096);

		_go32_dpmi_get_protected_mode_interrupt_vector(KeyboardInterrupt, &_previousKeyboardHandler);
		_keyboardHandler.pm_offset = reinterpret_cast<std::uintptr_t>(OnKeyboardInterrupt);
		_keyboardHandler.pm_selector = _go32_my_cs();
		if (_go32_dpmi_allocate_iret_wrapper(&_keyboardHandler) == 0 &&
			_go32_dpmi_set_protected_mode_interrupt_vector(KeyboardInterrupt, &_keyboardHandler) == 0) {
			_keyboardHooked = true;
			DosPlatform::AddRestoreHandler(UnhookKeyboard);
		} else {
			LOGE("Cannot install the keyboard interrupt handler");
		}

		__dpmi_regs regs = {};
		__dpmi_int(0x33, &regs);
		_mousePresent = (regs.x.ax == 0xFFFF);
		if (_mousePresent) {
			// Wheel API of CuteMouse
			regs = {};
			regs.x.ax = 0x0011;
			__dpmi_int(0x33, &regs);
			_mouseHasWheel = (regs.x.ax == 0x574D && (regs.x.cx & 0x01) != 0);

			const IGfxDevice& gfxDevice = theApplication().GetGfxDevice();
			_mouseState.X = gfxDevice.GetDrawableWidth() / 2;
			_mouseState.Y = gfxDevice.GetDrawableHeight() / 2;
		}
		LOGI("Mouse driver: {}", _mousePresent ? (_mouseHasWheel ? "present, with wheel" : "present") : "not found");
	}

	DosInputManager::~DosInputManager()
	{
		UnhookKeyboard();
	}

	const MouseState& DosInputManager::GetMouseState() const
	{
		return _mouseState;
	}

	const KeyboardState& DosInputManager::GetKeyboardState() const
	{
		return _keyboardState;
	}

	bool DosInputManager::IsJoyPresent(int joyId) const
	{
		static_cast<void>(joyId);
		return false;
	}

	const char* DosInputManager::GetJoyName(int joyId) const
	{
		static_cast<void>(joyId);
		return "Joystick";
	}

	const JoystickGuid DosInputManager::GetJoyGuid(int joyId) const
	{
		static_cast<void>(joyId);
		return JoystickGuidType::Default;
	}

	int DosInputManager::GetJoyButtonCount(int joyId) const
	{
		static_cast<void>(joyId);
		return 0;
	}

	int DosInputManager::GetJoyHatCount(int joyId) const
	{
		static_cast<void>(joyId);
		return 0;
	}

	int DosInputManager::GetJoyAxisCount(int joyId) const
	{
		static_cast<void>(joyId);
		return 0;
	}

	const JoystickState& DosInputManager::GetJoystickState(int joyId) const
	{
		static_cast<void>(joyId);
		static DosJoystickState nullJoystickState;
		return nullJoystickState;
	}

	bool DosInputManager::JoystickRumble(int joyId, float lowFrequency, float highFrequency, std::uint32_t durationMs)
	{
		static_cast<void>(joyId);
		static_cast<void>(lowFrequency);
		static_cast<void>(highFrequency);
		static_cast<void>(durationMs);
		return false;
	}

	bool DosInputManager::JoystickRumbleTriggers(int joyId, float left, float right, std::uint32_t durationMs)
	{
		static_cast<void>(joyId);
		static_cast<void>(left);
		static_cast<void>(right);
		static_cast<void>(durationMs);
		return false;
	}

	void DosInputManager::UpdateJoystickStates()
	{
		ProcessKeyboard();
		ProcessMouse();
	}

	void DosInputManager::ProcessKeyboard()
	{
		// The game polls the state once per frame, so a tap shorter than a frame has to last one
		for (std::int32_t i = 0; i < _tappedKeyCount; i++) {
			_keyboardState._keys[std::int32_t(_tappedKeys[i])] = false;
			if (_inputEventHandler != nullptr) {
				_keyboardEvent.Scancode = 0;
				_keyboardEvent.Sym = _tappedKeys[i];
				_keyboardEvent.Mod = 0;
				_inputEventHandler->OnKeyReleased(_keyboardEvent);
			}
		}
		_tappedKeyCount = 0;
		std::memset(_pressedThisFrame, 0, sizeof(_pressedThisFrame));

		while (_scancodeTail != _scancodeHead) {
			const std::uint8_t code = _scancodeQueue[_scancodeTail % ScancodeQueueSize];
			_scancodeTail++;

			if (code == 0xE0) {
				_extendedCode = true;
				continue;
			}
			if (code == 0xE1) {
				// Pause sends E1 1D 45 E1 9D C5 on press and nothing on release
				_pauseCodesLeft = 2;
				continue;
			}

			const bool extended = _extendedCode;
			_extendedCode = false;
			const bool released = (code & 0x80) != 0;
			const std::uint8_t scancode = (code & 0x7F);

			Keys sym = Keys::Unknown;
			if (_pauseCodesLeft > 0) {
				if (--_pauseCodesLeft > 0 || code != 0x45) {
					continue;
				}
				sym = Keys::Pause;
			} else if (extended) {
				switch (scancode) {
					case 0x1C: sym = Keys::NumPadEnter; break;
					case 0x1D: sym = Keys::RCtrl; break;
					case 0x35: sym = Keys::NumPadDivide; break;
					case 0x37: sym = Keys::PrintScreen; break;
					case 0x38: sym = Keys::RAlt; break;
					case 0x47: sym = Keys::Home; break;
					case 0x48: sym = Keys::Up; break;
					case 0x49: sym = Keys::PageUp; break;
					case 0x4B: sym = Keys::Left; break;
					case 0x4D: sym = Keys::Right; break;
					case 0x4F: sym = Keys::End; break;
					case 0x50: sym = Keys::Down; break;
					case 0x51: sym = Keys::PageDown; break;
					case 0x52: sym = Keys::Insert; break;
					case 0x53: sym = Keys::Delete; break;
					case 0x5B: sym = Keys::LSuper; break;
					case 0x5C: sym = Keys::RSuper; break;
					case 0x5D: sym = Keys::Menu; break;
				}
			} else if (scancode < arraySize(ScancodeMap)) {
				sym = ScancodeMap[scancode];
			}
			if (sym == Keys::Unknown) {
				continue;
			}

			const bool wasDown = _keyboardState._keys[std::int32_t(sym)];
			if (released && _pressedThisFrame[std::int32_t(sym)]) {
				if (_tappedKeyCount < std::int32_t(arraySize(_tappedKeys))) {
					_pressedThisFrame[std::int32_t(sym)] = false;
					_tappedKeys[_tappedKeyCount++] = sym;
					continue;
				}
			}
			if (!released && wasDown) {
				// Pressed again after a tap in the same frame, so its release is no longer due
				for (std::int32_t i = 0; i < _tappedKeyCount; i++) {
					if (_tappedKeys[i] == sym) {
						_tappedKeys[i] = _tappedKeys[--_tappedKeyCount];
						break;
					}
				}
			}
			_keyboardState._keys[std::int32_t(sym)] = !released;
			if (!released && !wasDown) {
				_pressedThisFrame[std::int32_t(sym)] = true;
				if (sym == Keys::CapsLock) {
					_capsLock = !_capsLock;
				} else if (sym == Keys::NumLock) {
					_numLock = !_numLock;
				}
			}

			if (_inputEventHandler == nullptr) {
				continue;
			}

			const bool* keys = _keyboardState._keys;
			std::int32_t mods = 0;
			if (keys[std::int32_t(Keys::LShift)]) mods |= KeyMod::LShift;
			if (keys[std::int32_t(Keys::RShift)]) mods |= KeyMod::RShift;
			if (keys[std::int32_t(Keys::LCtrl)]) mods |= KeyMod::LCtrl;
			if (keys[std::int32_t(Keys::RCtrl)]) mods |= KeyMod::RCtrl;
			if (keys[std::int32_t(Keys::LAlt)]) mods |= KeyMod::LAlt;
			if (keys[std::int32_t(Keys::RAlt)]) mods |= KeyMod::RAlt;
			if (keys[std::int32_t(Keys::LSuper)]) mods |= KeyMod::LSuper;
			if (keys[std::int32_t(Keys::RSuper)]) mods |= KeyMod::RSuper;
			if (_capsLock) mods |= KeyMod::CapsLock;
			if (_numLock) mods |= KeyMod::NumLock;

			_keyboardEvent.Scancode = (extended ? 0x100 : 0) | scancode;
			_keyboardEvent.Sym = sym;
			_keyboardEvent.Mod = mods;
			if (released) {
				_inputEventHandler->OnKeyReleased(_keyboardEvent);
				continue;
			}
			// The keyboard repeats a held key, only the first press is a state transition
			if (!wasDown) {
				_inputEventHandler->OnKeyPressed(_keyboardEvent);
			}
			if (sym == Keys::Pause) {
				_keyboardState._keys[std::int32_t(sym)] = false;
				_inputEventHandler->OnKeyReleased(_keyboardEvent);
				continue;
			}

			char character = '\0';
			if ((mods & (KeyMod::Ctrl | KeyMod::Alt)) != 0) {
				// Not text
			} else if (extended) {
				if (sym == Keys::NumPadDivide) {
					character = '/';
				}
			} else if (scancode < sizeof(PlainCharacters) - 1) {
				const bool shift = (mods & KeyMod::Shift) != 0;
				character = (shift ? ShiftedCharacters : PlainCharacters)[scancode];
				if (_capsLock && sym >= Keys::A && sym <= Keys::Z) {
					character = (shift ? PlainCharacters : ShiftedCharacters)[scancode];
				}
			} else if (scancode >= 0x47 && scancode <= 0x53 && (_numLock || scancode == 0x4A || scancode == 0x4E)) {
				character = NumPadCharacters[scancode - 0x47];
			}
			if (character != '\0') {
				_textInputEvent.Text[0] = character;
				_textInputEvent.Text[1] = '\0';
				_textInputEvent.Length = 1;
				_inputEventHandler->OnTextInput(_textInputEvent);
			}
		}
	}

	void DosInputManager::ProcessMouse()
	{
		if (!_mousePresent) {
			return;
		}

		// The driver doesn't know the size of a VESA mode, so the position is built from the motion counters
		__dpmi_regs regs = {};
		regs.x.ax = 0x000B;
		__dpmi_int(0x33, &regs);
		const std::int32_t deltaX = std::int16_t(regs.x.cx);
		const std::int32_t deltaY = std::int16_t(regs.x.dx);

		regs = {};
		regs.x.ax = 0x0003;
		__dpmi_int(0x33, &regs);
		const std::uint32_t buttons = (regs.x.bx & 0x07);
		const std::int32_t wheel = (_mouseHasWheel ? std::int8_t(regs.h.bh) : 0);

		if (deltaX != 0 || deltaY != 0) {
			const IGfxDevice& gfxDevice = theApplication().GetGfxDevice();
			_mouseState.X = std::clamp<std::int32_t>(_mouseState.X + deltaX, 0, gfxDevice.GetDrawableWidth() - 1);
			_mouseState.Y = std::clamp<std::int32_t>(_mouseState.Y + deltaY, 0, gfxDevice.GetDrawableHeight() - 1);
			if (_inputEventHandler != nullptr) {
				_inputEventHandler->OnMouseMove(_mouseState);
			}
		}

		// The driver reports left, right and middle button in this order, like MouseButton
		const std::uint32_t changed = (buttons ^ _mouseState._buttons);
		_mouseState._buttons = buttons;
		if (_inputEventHandler != nullptr) {
			for (std::uint32_t i = 0; i < 3; i++) {
				if ((changed & (1u << i)) != 0) {
					_mouseEvent.X = _mouseState.X;
					_mouseEvent.Y = _mouseState.Y;
					_mouseEvent.Button = MouseButton(i);
					if ((buttons & (1u << i)) != 0) {
						_inputEventHandler->OnMouseDown(_mouseEvent);
					} else {
						_inputEventHandler->OnMouseUp(_mouseEvent);
					}
				}
			}
			if (wheel != 0) {
				// The driver counts movement towards the user as positive
				_scrollEvent.X = 0.0f;
				_scrollEvent.Y = float(-wheel);
				_inputEventHandler->OnMouseWheel(_scrollEvent);
			}
		}
	}
}

#endif
