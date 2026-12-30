#pragma once

#include "WidgetSection.h"

namespace Jazz2::UI::Menu
{
	/**
		@brief User profile options menu section

		Lets the player edit the player profile, such as the displayed name, character colors are edited in
		@ref EditCharacterColorsSection. Built declaratively on top of @ref WidgetSection using a @ref TextInput
		for the name and a @ref CustomValueItem row for the identifier.
	*/
	class UserProfileOptionsSection : public WidgetSection
	{
	public:
		/** @brief Creates a new instance */
		UserProfileOptionsSection();
		~UserProfileOptionsSection() override;

		void OnShow(IMenuContainer* root) override;
		void OnUpdate(float timeMult) override;
		void OnDrawOverlay(Canvas* canvas) override;
		void OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize) override;

	protected:
		void OnBackPressed() override;

	private:
		constexpr static std::uint32_t MaxPlayerNameLength = 24;
#if defined(WITH_MULTIPLAYER)
		// The identifier row is a standard row, plus one more line where a secondary identifier is shown
		// under the unique player ID
		constexpr static float UniqueIdItemHeight = 52.0f;
		constexpr static float SecondaryIdLineHeight = 16.0f;
#endif

		bool _isDirty;
		String _localPlayerName;
		TextInput* _nameInput;
#if defined(WITH_MULTIPLAYER)
		CustomValueItem* _uniqueIdItem;
#endif
#if defined(DEATH_TARGET_ANDROID)
		String _deviceId;
		Vector2i _initialVisibleSize;
		Recti _currentVisibleBounds;
		float _recalcVisibleBoundsTimeLeft;
#endif

		void RecalcLayoutForScreenKeyboard();
#if defined(WITH_MULTIPLAYER)
		bool HasSecondaryPlayerId() const;
		void RefreshUniqueIdItemHeight();
#endif
	};
}
