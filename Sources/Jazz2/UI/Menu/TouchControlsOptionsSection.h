#pragma once

#include "../../../Main.h"

#if defined(NCINE_HAS_TOUCH_CONTROLS)

#include "MenuSection.h"
#include "../../PreferencesCache.h"

namespace Jazz2::UI::Menu
{
	/**
		@brief Touch controls options menu section
		
		Lets the player configure the on-screen touch controls layout by dragging, resizing, and re-anchoring the
		individual buttons in a live preview.
	*/
	class TouchControlsOptionsSection : public MenuSection
	{
	public:
		/** @brief Creates a new instance */
		TouchControlsOptionsSection();
		~TouchControlsOptionsSection();

		void OnUpdate(float timeMult) override;
		void OnDraw(Canvas* canvas) override;
		void OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize) override;

	private:
		enum class EditMode {
			None,
			Dragging,
			Resizing
		};

		/** @brief Axis-aligned box for a button preview */
		struct ButtonRect {
			float CenterX, CenterY, HalfW, HalfH;
		};

		/**
			@brief Where the section's own bar and its controls sit

			This section is laid out against the screen rather than through the menu's content bounds, so it
			takes the safe area off itself (see @relativeref{Jazz2,PreferencesCache::SafeArea}). Drawing and
			hit-testing both go through @ref GetChromeLayout(), which is what keeps them agreeing - they used
			to carry two copies of these numbers. The touch buttons being edited are not part of this: they
			keep their own positions against the screen edges, which is what is being configured here.
		*/
		struct ChromeLayout {
			float OriginX, OriginY;		// Top-left corner of the safe area, which the rest is measured from
			float Width;				// Width of the safe area
			float CenterX;
			float SaveLeft, ResetLeft;
			float Row1Y, Row2Y, Row3Y;
			float SliderRowY;			// Opacity slider of the focused button, below the hint
			float SliderLeft;			// Left end of the slider track
		};

		static constexpr float MinScale = 0.5f;
		static constexpr float MaxScale = 3.0f;

		static constexpr float BarHeight = 96.0f;
		static constexpr float BtnW = 76.0f;
		static constexpr float BtnGap = 8.0f;
		static constexpr float BtnH = 20.0f;
		static constexpr float ToggleW = 30.0f;
		static constexpr float ToggleH = 16.0f;
		static constexpr float SliderW = 114.0f;		// Track width, the label and the value on its sides span as wide as the hint text above
		static constexpr float SliderH = 16.0f;

		// Focused slot state
		std::int32_t _focusedSlot;
		EditMode _editMode;
		float _pulseTime;

		// Primary touch (drag or resize-corner)
		std::int32_t _primaryPointerId;
		float _primaryStartX, _primaryStartY;      // normalized touch pos at gesture start
		Vector2f _slotEdgeOffsetAtStart;
		Jazz2::TouchButtonAnchor _slotAnchorAtStart;
		float _resizeCenterX, _resizeCenterY;       // button center saved at corner-resize start

		// Secondary touch for pinch-to-resize
		std::int32_t _secondaryPointerId;
		float _pinchStartDist;
		float _pinchStartScale;
		bool _resizingViaCorner;
		float _cornerHandleX, _cornerHandleY;       // screen-space corner handle center

		// Bounce animation per slot (0 = idle, decays to 0 when bouncing)
		float _bounceAnim[(std::int32_t)Jazz2::TouchButtonSlot::Count];
		float _tapDownTime;
		float _tapDownX, _tapDownY;

		// Pointer dragging the opacity slider
		std::int32_t _sliderPointerId;

		bool _isDirty;

		// Helper: place the section's own bar and controls inside the safe area
		static ChromeLayout GetChromeLayout(Vector2i viewSize);
		// Helper: compute button screen rect for a slot
		ButtonRect GetButtonRect(Jazz2::TouchButtonSlot slot, Vector2i viewSize) const;
		// Helper: default half-size (before scale) in reference pixels
		static float GetDefaultHalfSize(Jazz2::TouchButtonSlot slot);
		// Helper: clamp EdgeOffset to reasonable bounds
		static void ClampEdgeOffset(Jazz2::TouchButtonLayout& layout, Vector2i viewSize);
		// Helper: re-anchor button based on center screen position (docking)
		static void ReAnchor(Jazz2::TouchButtonLayout& layout, float centerX, float centerY, float halfW, float halfH, Vector2i viewSize);
		// Helper: get corner handle position (away from anchor)
		Vector2f GetCornerHandlePos(Jazz2::TouchButtonSlot slot, Vector2i viewSize);

		// Helper: is the point on the opacity slider (including a margin to make it easier to grab)
		static bool IsOnOpacitySlider(const ChromeLayout& chrome, float px, float py);
		// Helper: set opacity of the focused button from the touch position on the slider
		void SetOpacityFromTouch(const ChromeLayout& chrome, float px);
		void DrawOpacitySlider(const ChromeLayout& chrome, float opacity);

		void DrawButtonPreview(Canvas* canvas, Jazz2::TouchButtonSlot slot, Vector2i viewSize, bool isFocused) const;
		void DrawOutlineRect(float cx, float cy, float hw, float hh, std::uint16_t z, float thickness, Colorf color);		void DrawToggle(float left, float top, float w, float h, bool on);	};
}

#endif
