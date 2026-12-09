#pragma once

#if defined(WITH_DOS)

#include "../../Input/IInputManager.h"

namespace nCine::Backends
{
	/** @brief Mouse state fed from the INT 33h mouse driver */
	class DosMouseState : public MouseState
	{
	public:
		DosMouseState();

		bool IsButtonDown(MouseButton button) const override;

	private:
		std::uint32_t _buttons;

		friend class DosInputManager;
	};

	/** @brief Keyboard state fed from the keyboard interrupt */
	class DosKeyboardState : public KeyboardState
	{
	public:
		DosKeyboardState();

		bool IsKeyDown(Keys key) const override;

	private:
		bool _keys[std::int32_t(Keys::Count)];

		friend class DosInputManager;
	};

	/** @brief Joystick state, no joystick is supported on MS-DOS yet */
	class DosJoystickState : public JoystickState
	{
	public:
		bool IsButtonPressed(int buttonId) const override;
		unsigned char GetHatState(int hatId) const override;
		float GetAxisValue(int axisId) const override;
	};

	/**
		@brief The `IInputManager` implementation for MS-DOS

		Takes over the keyboard interrupt to see every key press and release (the BIOS reports neither
		releases nor modifier keys alone) and polls the INT 33h mouse driver, if one is loaded. Both are
		drained once per frame from `MainApplication::ProcessStep()`. Text input follows the US layout.
	*/
	class DosInputManager : public IInputManager
	{
	public:
		DosInputManager();
		~DosInputManager() override;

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

		/** @brief Drains the keyboard queue and polls the mouse driver (once per frame) */
		static void UpdateJoystickStates();

	private:
		static DosMouseState _mouseState;
		static DosKeyboardState _keyboardState;

		static void ProcessKeyboard();
		static void ProcessMouse();
	};
}

#endif
