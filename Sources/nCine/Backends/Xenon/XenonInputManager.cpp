#if defined(WITH_XENON)

#include "XenonInputManager.h"
#include "../../Input/JoyMapping.h"
#include "../../Input/IInputEventHandler.h"
#include "../../../Main.h"

#include <algorithm>
#include <cmath>
#include <cstring>

extern "C"
{
#include <input/input.h>
#include <usb/usbmain.h>
}

namespace nCine
{
	const std::int32_t IInputManager::MaxNumJoysticks = 4;
}

namespace nCine::Backends
{
	namespace
	{
		// Indices used by the "xinput" mapping (see JoyMappingDb.h)
		constexpr std::int32_t ButtonA = 0;
		constexpr std::int32_t ButtonB = 1;
		constexpr std::int32_t ButtonX = 2;
		constexpr std::int32_t ButtonY = 3;
		constexpr std::int32_t ButtonLShoulder = 4;
		constexpr std::int32_t ButtonRShoulder = 5;
		constexpr std::int32_t ButtonBack = 6;
		constexpr std::int32_t ButtonStart = 7;
		constexpr std::int32_t ButtonLStick = 8;
		constexpr std::int32_t ButtonRStick = 9;
		constexpr std::int32_t ButtonGuide = 10;

		JoyButtonEvent _joyButtonEvent;
		JoyHatEvent _joyHatEvent;
		JoyAxisEvent _joyAxisEvent;
		JoyConnectionEvent _joyConnectionEvent;

		inline float NormalizeStick(std::int32_t value)
		{
			return std::max(float(value) / 32767.0f, -1.0f);
		}

		inline float NormalizeTrigger(std::int32_t value)
		{
			return (float(value) / 255.0f) * 2.0f - 1.0f;
		}
	}

	XenonInputManager::PadInfo XenonInputManager::_pads[XenonInputManager::MaxJoysticks];

	XenonJoystickState::XenonJoystickState()
		: _joyId(-1), _hatState(HatState::Centered)
	{
		std::memset(_buttonsState, 0, sizeof(_buttonsState));
		std::memset(_axesValuesState, 0, sizeof(_axesValuesState));
	}

	bool XenonJoystickState::IsButtonPressed(int buttonId) const
	{
		return (buttonId >= 0 && buttonId < MaxNumButtons && _buttonsState[buttonId]);
	}

	unsigned char XenonJoystickState::GetHatState(int hatId) const
	{
		return (hatId == 0 ? _hatState : static_cast<unsigned char>(HatState::Centered));
	}

	float XenonJoystickState::GetAxisValue(int axisId) const
	{
		return (axisId >= 0 && axisId < MaxNumAxes ? _axesValuesState[axisId] : 0.0f);
	}

	void XenonJoystickState::ResetJoystickState(int joyId)
	{
		_joyId = joyId;
		_hatState = HatState::Centered;
		std::memset(_buttonsState, 0, sizeof(_buttonsState));
		std::memset(_axesValuesState, 0, sizeof(_axesValuesState));
	}

	void XenonJoystickState::SimulateButtonEvent(int buttonId, bool pressed)
	{
		if (buttonId < 0 || buttonId >= MaxNumButtons) {
			return;
		}
		if (IInputManager::GetHandler() != nullptr && _buttonsState[buttonId] != pressed) {
			_joyButtonEvent.JoyId = _joyId;
			_joyButtonEvent.ButtonId = buttonId;
			if (pressed) {
				XenonInputManager::_joyMapping.OnJoyButtonPressed(_joyButtonEvent);
				IInputManager::GetHandler()->OnJoyButtonPressed(_joyButtonEvent);
			} else {
				XenonInputManager::_joyMapping.OnJoyButtonReleased(_joyButtonEvent);
				IInputManager::GetHandler()->OnJoyButtonReleased(_joyButtonEvent);
			}
		}
		_buttonsState[buttonId] = pressed;
	}

	void XenonJoystickState::SimulateHatEvent(unsigned char state)
	{
		if (IInputManager::GetHandler() != nullptr && _hatState != state) {
			_joyHatEvent.JoyId = _joyId;
			_joyHatEvent.HatId = 0;
			_joyHatEvent.HatState = state;
			XenonInputManager::_joyMapping.OnJoyHatMoved(_joyHatEvent);
			IInputManager::GetHandler()->OnJoyHatMoved(_joyHatEvent);
		}
		_hatState = state;
	}

	void XenonJoystickState::SimulateAxisEvent(int axisId, float value)
	{
		if (axisId < 0 || axisId >= MaxNumAxes) {
			return;
		}
		if (IInputManager::GetHandler() != nullptr && std::abs(_axesValuesState[axisId] - value) > AxisEventTolerance) {
			_joyAxisEvent.JoyId = _joyId;
			_joyAxisEvent.AxisId = axisId;
			_joyAxisEvent.Value = value;
			XenonInputManager::_joyMapping.OnJoyAxisMoved(_joyAxisEvent);
			IInputManager::GetHandler()->OnJoyAxisMoved(_joyAxisEvent);
		}
		_axesValuesState[axisId] = value;
	}

	XenonInputManager::XenonInputManager()
	{
		_joyMapping.Init(this);

		for (std::int32_t i = 0; i < MaxJoysticks; i++) {
			_pads[i].State.ResetJoystickState(i);
		}
		UpdateJoystickStates();
	}

	XenonInputManager::~XenonInputManager()
	{
		for (std::int32_t i = 0; i < MaxJoysticks; i++) {
			SetRumble(i, 0, 0);
		}
	}

	const MouseState& XenonInputManager::GetMouseState() const
	{
		static NullInputManager::NullMouseState nullMouseState;
		return nullMouseState;
	}

	const KeyboardState& XenonInputManager::GetKeyboardState() const
	{
		static NullInputManager::NullKeyboardState nullKeyboardState;
		return nullKeyboardState;
	}

	bool XenonInputManager::IsJoyPresent(int joyId) const
	{
		return (joyId >= 0 && joyId < MaxJoysticks && _pads[joyId].Connected);
	}

	const char* XenonInputManager::GetJoyName(int joyId) const
	{
		static_cast<void>(joyId);
		return "Xbox 360 Controller";
	}

	const JoystickGuid XenonInputManager::GetJoyGuid(int joyId) const
	{
		static_cast<void>(joyId);
		return JoystickGuidType::Xinput;
	}

	int XenonInputManager::GetJoyButtonCount(int joyId) const
	{
		static_cast<void>(joyId);
		return XenonJoystickState::MaxNumButtons;
	}

	int XenonInputManager::GetJoyHatCount(int joyId) const
	{
		static_cast<void>(joyId);
		return XenonJoystickState::MaxNumHats;
	}

	int XenonInputManager::GetJoyAxisCount(int joyId) const
	{
		static_cast<void>(joyId);
		return XenonJoystickState::MaxNumAxes;
	}

	const JoystickState& XenonInputManager::GetJoystickState(int joyId) const
	{
		static XenonJoystickState nullJoystickState;
		return (IsJoyPresent(joyId) ? _pads[joyId].State : nullJoystickState);
	}

	bool XenonInputManager::JoystickRumble(int joyId, float lowFrequency, float highFrequency, std::uint32_t durationMs)
	{
		if (!IsJoyPresent(joyId)) {
			return false;
		}
		_pads[joyId].RumbleStart = TimeStamp::Now();
		_pads[joyId].RumbleDurationMs = durationMs;
		SetRumble(joyId, std::uint8_t(std::clamp(lowFrequency, 0.0f, 1.0f) * 255.0f), std::uint8_t(std::clamp(highFrequency, 0.0f, 1.0f) * 255.0f));
		return true;
	}

	bool XenonInputManager::JoystickRumbleTriggers(int joyId, float left, float right, std::uint32_t durationMs)
	{
		// These motors came with the next generation
		static_cast<void>(joyId);
		static_cast<void>(left);
		static_cast<void>(right);
		static_cast<void>(durationMs);
		return false;
	}

	void XenonInputManager::SetRumble(std::int32_t joyId, std::uint8_t low, std::uint8_t high)
	{
		PadInfo& pad = _pads[joyId];
		// Every change is a USB transfer
		if (pad.RumbleLow != low || pad.RumbleHigh != high) {
			pad.RumbleLow = low;
			pad.RumbleHigh = high;
			set_controller_rumble(joyId, low, high);
		}
	}

	void XenonInputManager::UpdateJoystickStates()
	{
		usb_do_poll();

		for (std::int32_t i = 0; i < MaxJoysticks; i++) {
			PadInfo& pad = _pads[i];
			if ((pad.RumbleLow != 0 || pad.RumbleHigh != 0) && pad.RumbleStart.GetMillisecondsSince() >= float(pad.RumbleDurationMs)) {
				SetRumble(i, 0, 0);
			}

			// Succeeds only if the controller has sent something since the last call. There's no other way to know that
			// it's connected, and none to know that it was disconnected.
			struct controller_data_s data;
			if (get_controller_data(&data, i) == 0) {
				continue;
			}
			if (!pad.Connected) {
				pad.Connected = true;
				_joyConnectionEvent.JoyId = i;
				_joyMapping.OnJoyConnected(_joyConnectionEvent);
				if (_inputEventHandler != nullptr) {
					_inputEventHandler->OnJoyConnected(_joyConnectionEvent);
				}
			}

			XenonJoystickState& state = pad.State;
			state.SimulateButtonEvent(ButtonA, data.a != 0);
			state.SimulateButtonEvent(ButtonB, data.b != 0);
			state.SimulateButtonEvent(ButtonX, data.x != 0);
			state.SimulateButtonEvent(ButtonY, data.y != 0);
			state.SimulateButtonEvent(ButtonLShoulder, data.lb != 0);
			state.SimulateButtonEvent(ButtonRShoulder, data.rb != 0);
			state.SimulateButtonEvent(ButtonBack, data.back != 0);
			state.SimulateButtonEvent(ButtonStart, data.start != 0);
			state.SimulateButtonEvent(ButtonLStick, data.s1_z != 0);
			state.SimulateButtonEvent(ButtonRStick, data.s2_z != 0);
			state.SimulateButtonEvent(ButtonGuide, data.logo != 0);

			unsigned char hat = HatState::Centered;
			if (data.up) hat |= HatState::Up;
			if (data.right) hat |= HatState::Right;
			if (data.down) hat |= HatState::Down;
			if (data.left) hat |= HatState::Left;
			state.SimulateHatEvent(hat);

			state.SimulateAxisEvent(0, NormalizeStick(data.s1_x));
			state.SimulateAxisEvent(1, -NormalizeStick(data.s1_y));
			state.SimulateAxisEvent(2, NormalizeStick(data.s2_x));
			state.SimulateAxisEvent(3, -NormalizeStick(data.s2_y));
			state.SimulateAxisEvent(4, NormalizeTrigger(data.lt));
			state.SimulateAxisEvent(5, NormalizeTrigger(data.rt));
		}
	}
}

#endif
