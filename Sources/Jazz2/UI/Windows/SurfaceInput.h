#pragma once

#if defined(WITH_UI_WINDOWS) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../../Main.h"
#include "../../../nCine/Input/InputEvents.h"
#include "../../../nCine/Primitives/Vector2.h"

#include <Containers/Function.h>

using namespace nCine;

namespace Jazz2::UI::Windows
{
#ifndef DOXYGEN_GENERATING_OUTPUT
	using Death::Containers::Function;
#endif

	class Surface;
	class TextBox;

	/**
		@brief Follows a mouse with a button held also where the system tells nothing about it

		Over the title bar of a window or outside of all of them, no move may be told while a button is held, and a release that
		went to a window just shown or moved under the pointer may not come at all. What is dragged would stop there, or it would
		go on with no button held.
	*/
	class HeldPointer
	{
	public:
		/** @brief Creates a new instance */
		HeldPointer();

		/** @brief Called when a button is pressed */
		void OnDown(MouseButton button, std::uint32_t windowId);
		/** @brief Called when a button is released */
		void OnUp(MouseButton button, std::uint32_t windowId);
		/** @brief Called when the pointer is moved, with its position in pixels of the drawable */
		void OnMove(Vector2f pos, std::uint32_t windowId);
		/** @brief Forgets the buttons that are pressed */
		void Forget();

		/** @brief Called in every frame, tells the moves and releases the system didn't tell */
		void Update(Function<void(Vector2f)>&& onMove, Function<void(MouseButton)>&& onUp);

		/** @brief Returns the window the pointer is over, 0 for the main one, see @ref PointerEvent::WindowId */
		std::uint32_t GetWindowId() const {
			return _windowId;
		}
		/** @brief Sets the window the pointer is over */
		void SetWindowId(std::uint32_t windowId) {
			_windowId = windowId;
		}
		/** @brief Returns the last position of the mouse in pixels of the drawable */
		Vector2f GetPosition() const {
			return _pos;
		}

		/** @brief Converts a position of the mouse from the window to the drawable, they differ on a high-DPI display */
		static Vector2f ToDrawable(std::int32_t x, std::int32_t y);

	private:
		Vector2f _pos;
		std::uint32_t _windowId;
		// Bits as of IGfxDevice::GetGlobalMouseButtons()
		std::uint32_t _heldButtons;
		std::int32_t _missedReleaseFrames;
		bool _movedThisFrame;

		static std::uint32_t GetButtonBit(MouseButton button);
	};

	/** @brief Shows the keyboard of the system for a box being typed into, and hides it once nothing is */
	class ScreenKeyboard
	{
	public:
		/** @brief Creates a new instance */
		ScreenKeyboard();

		/** @brief Shows the keyboard for a box, returns `false` if there's none */
		bool Show(TextBox& field);
		/** @brief Called in every frame, @p surface can be `nullptr` */
		void Update(Surface* surface);

	private:
		bool _isShown;
	};

	/** @brief Scrolling of lists by a cursor that is moved by a gamepad */
	struct CursorScroll
	{
		CursorScroll() = delete;

		/**
		 * @brief Scrolls the list under the cursor if it's held near its top or bottom edge
		 *
		 * The cursor can't be pushed past the edge to the rows cut off there. It's faster the closer to the edge. Returns `true`
		 * if the list was scrolled.
		 */
		static bool AtEdge(Surface& surface, Vector2f cursor, float timeMult);
		/** @brief Scrolls the list under the cursor by a stick, returns `true` if there's a list to scroll */
		static bool ByStick(Surface& surface, Vector2f cursor, float stick, float timeMult);
	};

	/**
		@brief Takes the keyboard, the mouse, the touch screen and the gamepad for a surface with nothing under it

		With a gamepad, the left stick moves a cursor, the right one scrolls, the pad moves the focus to the nearest control, A
		presses what is under the cursor or focused, B goes back and the shoulder buttons switch pages. The arrow keys move the
		focus too, where the focused control doesn't use them itself.
	*/
	class SurfaceInput
	{
	public:
		/** @brief Creates the input of a surface */
		explicit SurfaceInput(Surface& surface);

		SurfaceInput(const SurfaceInput&) = delete;
		SurfaceInput& operator=(const SurfaceInput&) = delete;

		/** @brief Makes the interface larger or smaller by a step, or chooses its size by the system with 0 */
		Function<void(std::int32_t)> OnChangeScale;
		/** @brief Goes to the next page, or to the previous one with a negative number */
		Function<void(std::int32_t)> OnSwitchPage;
		/** @brief Whether a gamepad can be used, otherwise it's left to something else */
		bool AcceptsGamepad;

		/** @brief Called in every frame */
		void Update(float timeMult);
		/** @brief Called when a key is pressed */
		void OnKeyPressed(const KeyboardEvent& event);
		/** @brief Called when a key is released */
		void OnKeyReleased(const KeyboardEvent& event);
		/** @brief Called when text is typed */
		void OnTextInput(const TextInputEvent& event);
		/** @brief Called for a touch event */
		void OnTouchEvent(const TouchEvent& event);
		/** @brief Called when a button of the mouse is pressed */
		void OnMouseDown(const MouseEvent& event);
		/** @brief Called when a button of the mouse is released */
		void OnMouseUp(const MouseEvent& event);
		/** @brief Called when the mouse is moved */
		void OnMouseMove(const MouseState& state);
		/** @brief Called when the wheel of the mouse is turned */
		void OnMouseWheel(const ScrollEvent& event);

		/** @brief Returns `true` if the wheel would change the size of the interface now, because of the keys that are held */
		bool IsScaleChangedByWheel() const;
		/** @brief Returns `true` if anything was pressed or moved since the last call */
		bool TakeActivity();

	private:
		enum class Device : std::uint8_t
		{
			KeyboardMouse,
			Touch,
			Gamepad
		};

		Surface& _surface;
		HeldPointer _held;
		ScreenKeyboard _screenKeyboard;
		Device _device;
		Vector2f _pointerPos;
		std::int32_t _modifiers;
		std::int32_t _touchId;
		bool _hadActivity;

		Vector2f _gamepadCursor;
		std::uint32_t _gamepadButtons;
		float _gamepadRepeat;
		// The longer the stick is held, the faster the cursor moves
		float _gamepadCursorHold;
		// The pad was used last, so A presses what is focused, not what is under the cursor
		bool _gamepadUsesFocus;
		// The first frame only tells which buttons are held since before
		bool _gamepadIsKnown;

		void SetDevice(Device device);
		void PointerMove(Vector2f pos);
		void PointerDown(Vector2f pos, MouseButton button);
		void PointerUp(Vector2f pos, MouseButton button);
		// Presses a key as if it came from the keyboard, returns `true` if anything used it
		bool PressKey(Keys key);
		void MoveFocus(Vector2i direction);
		void UpdateGamepad(float timeMult);
	};
}

#endif
