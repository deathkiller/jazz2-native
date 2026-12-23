#include "InterfaceScale.h"

#if defined(WITH_UI_WINDOWS)

#include "../../../nCine/Application.h"
#include "../../../nCine/Graphics/IGfxDevice.h"

#include <algorithm>
#include <cmath>

namespace Jazz2::UI::Windows
{
	float InterfaceScale::GetAutomatic(Vector2f minSize)
	{
		// One pixel a unit at 100%
		float systemScale = theApplication().GetGfxDevice().GetWindowScalingFactor();
		if (!(systemScale > 0.0f && systemScale < 16.0f)) {
			systemScale = 1.0f;
		}
		// The size of the system to the nearest step, as a density of 420 dpi would be 263%
		return std::max(std::min(Round(systemScale), GetLargestFitting(minSize)), Min);
	}

	float InterfaceScale::GetLargestFitting(Vector2f minSize)
	{
		IGfxDevice& gfxDevice = theApplication().GetGfxDevice();
		float fit = std::min(float(gfxDevice.GetDrawableWidth()) / minSize.X, float(gfxDevice.GetDrawableHeight()) / minSize.Y);
		// The room is a limit, so it's rounded down
		return std::clamp(std::floor(fit / Step) * Step, Min, Max);
	}

	float InterfaceScale::Round(float scale)
	{
		return std::clamp(std::round(scale / Step) * Step, Min, Max);
	}

	float InterfaceScale::GetNext(float scale, std::int32_t direction)
	{
		return Round(Round(scale) + (direction > 0 ? Step : -Step));
	}
}

#endif
