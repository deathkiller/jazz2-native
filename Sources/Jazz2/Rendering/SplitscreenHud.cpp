#include "SplitscreenLayout.h"	// Also SplitscreenHud.h

#if defined(WITH_DYNAMIC_SPLITSCREEN)

#include "../../nCine/Base/Algorithms.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace Jazz2::Rendering
{
	namespace
	{
		bool IsOnRight(std::int32_t element)
		{
			return (element == (std::int32_t)HudElement::Health || element == (std::int32_t)HudElement::Weapon);
		}

		bool IsOnBottom(std::int32_t element)
		{
			return (element == (std::int32_t)HudElement::Lives || element == (std::int32_t)HudElement::Weapon);
		}

		bool Overlaps(const Rectf& a, const Rectf& b)
		{
			constexpr float Tolerance = 0.05f;
			return (a.X + a.W > b.X + Tolerance && b.X + b.W > a.X + Tolerance && a.Y + a.H > b.Y + Tolerance && b.Y + b.H > a.Y + Tolerance);
		}

		// How much of the distance to the limit is taken by a rectangle placed by its top left corner
		float GetSupport(Vector2f normal, Vector2f size)
		{
			return std::max(normal.X, 0.0f) * size.X + std::max(normal.Y, 0.0f) * size.Y;
		}
	}

	SplitscreenHud::SplitscreenHud()
	{
		Reset();
	}

	void SplitscreenHud::Reset()
	{
		for (std::int32_t i = 0; i < ElementCount; i++) {
			_targets[i] = Rectf();
			_shown[i] = Rectf();
		}
		_betterTime = 0.0f;
	}

	void SplitscreenHud::Update(const Rectf& screen, const Rectf& bounds, ArrayView<const Side> sides, ArrayView<const Rectf> shared, ArrayView<const Vector2f> sizes, bool isNewCell, float timeMult)
	{
		const Cell cell = { screen, bounds, sides, shared };

		Rectf best[ElementCount], current[ElementCount];
		const float bestCost = PlaceAll(cell, sizes, best);
		bool stays = false;
		for (const Side& side : sides) {
			stays |= side.IsLine;
		}
		stays &= !isNewCell;
		if (stays) {
			// Only those that don't fit anymore are moved, unless all of them would be much better elsewhere
			GetStaying(cell, sizes, current);
			_betterTime = (PlaceAll(cell, sizes, current) > bestCost + MaxCostDifference ? _betterTime + timeMult : 0.0f);
			stays = (_betterTime < BetterDuration);
		}
		if (!stays) {
			_betterTime = 0.0f;
		}
		for (std::int32_t i = 0; i < ElementCount; i++) {
			_targets[i] = (stays ? current[i] : best[i]);
		}
		Ease(timeMult);
	}

	void SplitscreenHud::UpdateInCorner(const Rectf& screen, bool isRight, bool isBottom, ArrayView<const Vector2f> sizes, float timeMult)
	{
		const Vector2f size = GetCornerSize(sizes);
		const float left = (isRight ? screen.X + screen.W - size.X : screen.X);
		const float top = (isBottom ? screen.Y + screen.H - size.Y : screen.Y);
		for (std::int32_t i = 0; i < ElementCount; i++) {
			_targets[i] = (sizes[i].X > 0.0f && sizes[i].Y > 0.0f ? Rectf(IsOnRight(i) ? left + size.X - sizes[i].X : left,
				IsOnBottom(i) ? top + size.Y - sizes[i].Y : top, sizes[i].X, sizes[i].Y) : Rectf());
		}
		_betterTime = 0.0f;
		Ease(timeMult);
	}

	Vector2f SplitscreenHud::GetCornerSize(ArrayView<const Vector2f> sizes)
	{
		const Vector2f score = sizes[(std::int32_t)HudElement::Score], health = sizes[(std::int32_t)HudElement::Health];
		const Vector2f lives = sizes[(std::int32_t)HudElement::Lives], weapon = sizes[(std::int32_t)HudElement::Weapon];
		return Vector2f(std::max(score.X + health.X, lives.X + weapon.X), std::max({ score.Y, health.Y, MinRowHeight }) + std::max(lives.Y, weapon.Y));
	}

	void SplitscreenHud::Ease(float timeMult)
	{
		for (std::int32_t i = 0; i < ElementCount; i++) {
			const Rectf& target = _targets[i];
			Rectf& shown = _shown[i];
			if (shown.W <= 0.0f || target.W <= 0.0f) {
				// Just appeared
				shown = target;
				continue;
			}
			// Sides that are aligned to the edge of the screen have to stay there if only the size changes
			const auto ease = [timeMult](float from, float to) {
				return (std::abs(from - to) < 0.5f ? to : lerpByTime(from, to, Speed, timeMult));
			};
			const float x = (IsOnRight(i) ? ease(shown.X + shown.W, target.X + target.W) - target.W : ease(shown.X, target.X));
			const float y = (IsOnBottom(i) ? ease(shown.Y + shown.H, target.Y + target.H) - target.H : ease(shown.Y, target.Y));
			shown = Rectf(x, y, target.W, target.H);
		}
	}

	float SplitscreenHud::GetCost(const Cell& cell, std::int32_t element, const Rectf& area)
	{
		const float x = (IsOnRight(element) ? cell.Bounds.X + cell.Bounds.W - area.W : cell.Bounds.X);
		const float y = (IsOnBottom(element) ? cell.Bounds.Y + cell.Bounds.H - area.H : cell.Bounds.Y);
		return std::abs(area.X - x) + std::abs(area.Y - y) * VerticalWeight;
	}

	bool SplitscreenHud::FindPlace(const Cell& cell, std::int32_t element, Vector2f size, float margin, ArrayView<const Rectf> placed, Rectf& area)
	{
		const Rectf& screen = cell.Screen;
		const Rectf corner = Rectf(IsOnRight(element) ? cell.Bounds.X + cell.Bounds.W - size.X : cell.Bounds.X,
			IsOnBottom(element) ? cell.Bounds.Y + cell.Bounds.H - size.Y : cell.Bounds.Y, size.X, size.Y);

		// Along each edge of the screen, only the part of it that is in the cell
		float bestCost = FLT_MAX;
		for (std::int32_t edge = 0; edge < 4; edge++) {
			const bool isHorizontal = (edge < 2);
			const float fixed = (edge == 0 ? screen.Y : (edge == 1 ? screen.Y + screen.H - size.Y : (edge == 2 ? screen.X : screen.X + screen.W - size.X)));
			const float length = (isHorizontal ? size.X : size.Y);
			float from = (isHorizontal ? screen.X : screen.Y);
			float to = (isHorizontal ? screen.X + screen.W : screen.Y + screen.H) - length;
			for (const Side& side : cell.Sides) {
				const float along = (isHorizontal ? side.Normal.X : side.Normal.Y);
				const float across = (isHorizontal ? side.Normal.Y : side.Normal.X);
				const float limit = side.Limit - (side.IsLine ? margin : 0.0f) - GetSupport(side.Normal, size) - across * fixed;
				if (std::abs(along) < 0.0001f) {
					if (limit < -0.01f) {
						to = from - 1.0f;
					}
				} else if (along > 0.0f) {
					to = std::min(to, limit / along);
				} else {
					from = std::max(from, limit / along);
				}
			}
			if (from > to + 0.01f) {
				continue;
			}

			// As close to the corner as possible, or next to any of the other parts
			const auto tryPlace = [&](float position) {
				if (position < from - 0.01f || position > to + 0.01f) {
					return;
				}
				const Rectf place = (isHorizontal ? Rectf(position, fixed, size.X, size.Y) : Rectf(fixed, position, size.X, size.Y));
				for (const Rectf& other : placed) {
					if (Overlaps(place, other)) {
						return;
					}
				}
				const float cost = GetCost(cell, element, place);
				if (bestCost > cost) {
					bestCost = cost;
					area = place;
				}
			};
			tryPlace(std::clamp(isHorizontal ? corner.X : corner.Y, from, std::max(from, to)));
			for (const Rectf& other : placed) {
				tryPlace((isHorizontal ? other.X : other.Y) - length - Gap);
				tryPlace((isHorizontal ? other.X + other.W : other.Y + other.H) + Gap);
			}
		}
		return (bestCost < FLT_MAX);
	}

	float SplitscreenHud::PlaceAll(const Cell& cell, ArrayView<const Vector2f> sizes, Rectf(&areas)[ElementCount])
	{
		Rectf placed[MaxSharedAreas + ElementCount];
		bool isPlaced[ElementCount] = {};
		std::int32_t placedCount = 0;
		float totalCost = 0.0f;
		for (const Rectf& shared : cell.Shared) {
			if (shared.W > 0.0f) {
				placed[placedCount++] = shared;
			}
		}
		for (std::int32_t i = 0; i < ElementCount; i++) {
			if (sizes[i].X <= 0.0f || sizes[i].Y <= 0.0f) {
				isPlaced[i] = true;
			} else if (areas[i].W > 0.0f) {
				isPlaced[i] = true;
				placed[placedCount++] = areas[i];
				totalCost += GetCost(cell, i, areas[i]);
			}
		}

		// The one that gets the closest to its corner goes first, the others have to make do with what is left
		while (true) {
			std::int32_t bestElement = -1;
			float bestCost = FLT_MAX;
			Rectf bestArea;
			for (std::int32_t i = 0; i < ElementCount; i++) {
				if (isPlaced[i]) {
					continue;
				}
				const auto others = arrayView(placed).prefix(placedCount);
				Rectf area;
				if (!FindPlace(cell, i, sizes[i], LineMargin, others, area) && !FindPlace(cell, i, sizes[i], MinLineMargin, others, area) &&
					!FindPlace(cell, i, sizes[i], MinLineMargin, {}, area)) {
					// There's no place for it at all, so at least not off the screen
					area = Rectf(std::clamp(cell.Bounds.X + (cell.Bounds.W - sizes[i].X) * 0.5f, cell.Screen.X, std::max(cell.Screen.X, cell.Screen.X + cell.Screen.W - sizes[i].X)),
						std::clamp(cell.Bounds.Y + (cell.Bounds.H - sizes[i].Y) * 0.5f, cell.Screen.Y, std::max(cell.Screen.Y, cell.Screen.Y + cell.Screen.H - sizes[i].Y)), sizes[i].X, sizes[i].Y);
				}
				const float cost = GetCost(cell, i, area);
				if (bestCost > cost) {
					bestCost = cost;
					bestElement = i;
					bestArea = area;
				}
			}
			if (bestElement < 0) {
				break;
			}
			isPlaced[bestElement] = true;
			areas[bestElement] = bestArea;
			placed[placedCount++] = bestArea;
			totalCost += bestCost;
		}
		return totalCost;
	}

	void SplitscreenHud::GetStaying(const Cell& cell, ArrayView<const Vector2f> sizes, Rectf(&areas)[ElementCount]) const
	{
		for (std::int32_t i = 0; i < ElementCount; i++) {
			const Rectf& target = _targets[i];
			if (sizes[i].X <= 0.0f || sizes[i].Y <= 0.0f || target.W <= 0.0f) {
				continue;
			}

			// A part can get larger or smaller, but it's still aligned to the same side
			const Rectf area = Rectf(IsOnRight(i) ? target.X + target.W - sizes[i].X : target.X, IsOnBottom(i) ? target.Y + target.H - sizes[i].Y : target.Y, sizes[i].X, sizes[i].Y);
			constexpr float Tolerance = 0.05f;
			bool canStay = (area.X >= cell.Screen.X - Tolerance && area.Y >= cell.Screen.Y - Tolerance &&
				area.X + area.W <= cell.Screen.X + cell.Screen.W + Tolerance && area.Y + area.H <= cell.Screen.Y + cell.Screen.H + Tolerance);
			for (const Side& side : cell.Sides) {
				const float distance = side.Normal.X * area.X + side.Normal.Y * area.Y + GetSupport(side.Normal, area.GetSize());
				canStay &= (distance <= side.Limit - (side.IsLine ? MinLineMargin : 0.0f) + Tolerance);
			}
			for (std::int32_t j = 0; j < i; j++) {
				canStay &= (areas[j].W <= 0.0f || !Overlaps(area, areas[j]));
			}
			for (const Rectf& shared : cell.Shared) {
				canStay &= (shared.W <= 0.0f || !Overlaps(area, shared));
			}
			if (canStay) {
				areas[i] = area;
			}
		}
	}
}

#endif
