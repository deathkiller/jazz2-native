#pragma once

#include "MenuSection.h"

#include <Containers/Function.h>
#include <Containers/String.h>
#include <Containers/StringView.h>

namespace Jazz2::UI::Menu
{
	/**
		@brief Section showing a simple message
		
		Displays a single centered message and waits for the player to confirm or go back, dismissing the screen. It can also
		ask whether to go on, something is done then only if it's confirmed.
	*/
	class SimpleMessageSection : public MenuSection
	{
		DEATH_RUNTIME_OBJECT(MenuSection);

	public:
		/**
		 * @brief Creates a new instance
		 *
		 * @param message         Message to be shown
		 * @param withTransition  Whether a fade-in transition should be played
		 */
		SimpleMessageSection(StringView message, bool withTransition = false);
		/** @overload */
		SimpleMessageSection(String&& message, bool withTransition = false);
		/**
		 * @brief Creates a new instance that asks the player
		 *
		 * @param message         Message to be shown
		 * @param hint            Tells how to confirm it or go back
		 * @param onConfirmed     Called after the section is left, only if the player confirmed it
		 */
		SimpleMessageSection(StringView message, StringView hint, Function<void()>&& onConfirmed);

		void OnUpdate(float timeMult) override;
		void OnDraw(Canvas* canvas) override;
		void OnDrawOverlay(Canvas* canvas) override;
		void OnTouchEvent(const nCine::TouchEvent& event, Vector2i viewSize) override;

	private:
		String _message;
		String _hint;
		Function<void()> _onConfirmed;
		float _transitionTime;

		void Leave(bool isConfirmed);
	};
}