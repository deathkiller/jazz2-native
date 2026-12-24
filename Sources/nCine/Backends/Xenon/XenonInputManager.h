#pragma once

#if defined(WITH_XENON)

#include "../../Base/TimeStamp.h"
#include "../../Input/IInputManager.h"

namespace nCine::Backends
{
	/**
		@brief State of one Xbox 360 controller

		Buttons and axes are in the order of XInput, so the default gamepad mapping applies.
	*/
	class XenonJoystickState : public JoystickState
	{
	public:
		static constexpr std::int32_t MaxNumButtons = 11;
		static constexpr std::int32_t MaxNumHats = 1;
		static constexpr std::int32_t MaxNumAxes = 6;
		static constexpr float AxisEventTolerance = 0.001f;

		XenonJoystickState();

		bool IsButtonPressed(int buttonId) const override;
		unsigned char GetHatState(int hatId) const override;
		float GetAxisValue(int axisId) const override;

		void ResetJoystickState(int joyId);
		void SimulateButtonEvent(int buttonId, bool pressed);
		void SimulateHatEvent(unsigned char state);
		void SimulateAxisEvent(int axisId, float value);

	private:
		int _joyId;
		bool _buttonsState[MaxNumButtons];
		unsigned char _hatState;
		float _axesValuesState[MaxNumAxes];

		friend class XenonInputManager;
	};

	/**
		@brief The `IInputManager` implementation for the Xbox 360 (libxenon)

		Supports wired controllers, and wireless ones once they are paired. @ref UpdateJoystickStates() is called once
		per frame and also services the USB, because there are no interrupts for it.
	*/
	class XenonInputManager : public IInputManager
	{
	public:
		XenonInputManager();
		~XenonInputManager() override;

		const MouseState& GetMouseState() const override;
		const KeyboardState& GetKeyboardState() const override;

		bool IsJoyPresent(int joyId) const override;
		const char* GetJoyName(int joyId) const override;
		const JoystickGuid GetJoyGuid(int joyId) const override;
		int GetJoyButtonCount(int joyId) const override;
		int GetJoyHatCount(int joyId) const override;
		int GetJoyAxisCount(int joyId) const override;
		const JoystickState& GetJoystickState(int joyId) const override;
		bool JoystickRumble(int joyId, float lowFrequency, float highFrequency, std::uint32_t durationMs) override;
		bool JoystickRumbleTriggers(int joyId, float left, float right, std::uint32_t durationMs) override;

		/** @brief Reads all controllers and dispatches the resulting events */
		static void UpdateJoystickStates();

	private:
		static constexpr std::int32_t MaxJoysticks = 4;

		struct PadInfo
		{
			bool Connected = false;
			XenonJoystickState State;
			// The controller keeps the motors running until it's told otherwise
			std::uint8_t RumbleLow = 0;
			std::uint8_t RumbleHigh = 0;
			TimeStamp RumbleStart;
			std::uint32_t RumbleDurationMs = 0;
		};

		static PadInfo _pads[MaxJoysticks];

		static void SetRumble(std::int32_t joyId, std::uint8_t low, std::uint8_t high);

		friend class XenonJoystickState;
	};
}

#endif
