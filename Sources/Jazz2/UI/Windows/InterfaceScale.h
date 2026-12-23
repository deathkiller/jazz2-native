#pragma once

#if defined(WITH_UI_WINDOWS) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../../Main.h"
#include "../../../nCine/Primitives/Vector2.h"

using namespace nCine;

namespace Jazz2::UI::Windows
{
	/**
		@brief Sizes the interface can be shown at

		In steps of 25% as the system offers its own, sizes between whole ones make the text a bit soft. What is chosen by the
		user is kept by whoever shows the interface, 0 stands for the size chosen by @ref GetAutomatic().
	*/
	class InterfaceScale
	{
	public:
		InterfaceScale() = delete;

		/** @brief Difference between two sizes offered */
		static constexpr float Step = 0.25f;
		/** @brief Smallest size */
		static constexpr float Min = 1.0f;
		/** @brief Largest size */
		static constexpr float Max = 6.0f;

		/**
		 * @brief Returns the size the system shows its own interface at, as long as @p minSize in units fits the window
		 *
		 * It's given by the density of the display, not by the size of the window, so a large screen shows more of the game
		 * instead of a larger interface, while a small screen with many pixels still gets a larger interface.
		 */
		static float GetAutomatic(Vector2f minSize);
		/** @brief Returns the largest size at which @p minSize in units fits the window */
		static float GetLargestFitting(Vector2f minSize);
		/** @brief Returns the size offered nearest to a size */
		static float Round(float scale);
		/** @brief Returns the next larger or smaller size, from the nearest one offered */
		static float GetNext(float scale, std::int32_t direction);
	};
}

#endif
