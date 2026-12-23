#pragma once

#include "../Graphics/AuxiliaryWindow.h"

#if (defined(DEATH_TARGET_WINDOWS) && defined(NCINE_HAS_AUXILIARY_WINDOWS)) || defined(DOXYGEN_GENERATING_OUTPUT)

namespace nCine::Backends
{
	/**
	 * @brief Gives a window besides the main one its place among the windows of the system, see @ref AuxiliaryWindow
	 *
	 * Called while it's still hidden. It's owned by the main window, or by @p ownerHwnd if it's set, so it stays in front
	 * of it and is minimized with it. A popup has small rounded corners. Neither a popup nor a window with an owner of its
	 * own is on the taskbar, other windows are there with the icon of windows besides the main one (`WINDOW_AUXILIARY_ICON`
	 * in the resources of the executable, the icon of the main window if there's none). All get the shadow of the system
	 * where it has one. With @p passThrough, the pointer goes through it to the windows of the application below. Returns
	 * `true` if the system rounds its corners.
	 */
	bool SetupAuxiliaryWindowWin32(void* hwnd, void* mainHwnd, bool popup, bool passThrough = false, void* ownerHwnd = nullptr);
}

#endif
