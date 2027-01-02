#include "SplitscreenLayout.h"

#if defined(WITH_DYNAMIC_SPLITSCREEN)

#include "../../nCine/Base/Algorithms.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace Jazz2::Rendering
{
	namespace
	{
		constexpr std::int32_t MaxViews = SplitscreenLayout::MaxViews;

		float SmoothStep(float t)
		{
			t = std::clamp(t, 0.0f, 1.0f);
			return t * t * (3.0f - 2.0f * t);
		}

		float WrapAngle(float angle)
		{
			while (angle > fPi) {
				angle -= fTwoPi;
			}
			while (angle < -fPi) {
				angle += fTwoPi;
			}
			return angle;
		}

		Vector2f FromAngle(float angle, float distance)
		{
			return Vector2f(cosf(angle) * distance, sinf(angle) * distance);
		}

		bool IsSame(Vector2f a, Vector2f b)
		{
			return (std::abs(a.X - b.X) < 0.01f && std::abs(a.Y - b.Y) < 0.01f);
		}

		// The whole screen, with the side after each corner, -1 for an edge of the screen, otherwise which cell is behind it
		std::int32_t StartCell(Vector2f(&points)[SplitscreenLayout::MaxCellPoints], std::int32_t(&sides)[SplitscreenLayout::MaxCellPoints])
		{
			points[0] = Vector2f(-1.0f, -1.0f);
			points[1] = Vector2f(1.0f, -1.0f);
			points[2] = Vector2f(1.0f, 1.0f);
			points[3] = Vector2f(-1.0f, 1.0f);
			sides[0] = sides[1] = sides[2] = sides[3] = -1;
			return 4;
		}

		// Keeps only what is up to the limit in the direction of the normal
		std::int32_t CutCell(Vector2f(&points)[SplitscreenLayout::MaxCellPoints], std::int32_t(&sides)[SplitscreenLayout::MaxCellPoints],
			std::int32_t count, Vector2f normal, float limit, std::int32_t side)
		{
			Vector2f oldPoints[SplitscreenLayout::MaxCellPoints];
			std::int32_t oldSides[SplitscreenLayout::MaxCellPoints];
			std::copy_n(points, count, oldPoints);
			std::copy_n(sides, count, oldSides);
			const std::int32_t oldCount = count;
			count = 0;
			for (std::int32_t p = 0; p < oldCount; p++) {
				const Vector2f from = oldPoints[p];
				const Vector2f to = oldPoints[(p + 1) % oldCount];
				const float fromDistance = normal.X * from.X + normal.Y * from.Y - limit;
				const float toDistance = normal.X * to.X + normal.Y * to.Y - limit;
				if (fromDistance <= 0.0f) {
					points[count] = from;
					sides[count++] = oldSides[p];
				}
				if ((fromDistance <= 0.0f) != (toDistance <= 0.0f)) {
					points[count] = from + (to - from) * (fromDistance / (fromDistance - toDistance));
					sides[count++] = (fromDistance <= 0.0f ? side : oldSides[p]);
				}
			}
			return (count >= 3 ? count : 0);
		}

		float GetPolygonArea(const Vector2f* points, std::int32_t count)
		{
			float area = 0.0f;
			for (std::int32_t p = 2; p < count; p++) {
				const Vector2f a = points[p - 1] - points[0];
				const Vector2f b = points[p] - points[0];
				area += a.X * b.Y - a.Y * b.X;
			}
			return area * 0.5f;
		}
	}

	SplitscreenLayout::SplitscreenLayout()
	{
		Reset();
	}

	void SplitscreenLayout::Reset()
	{
		for (std::int32_t i = 0; i < MaxViews; i++) {
			_states[i] = {};
			_states[i].Followed = -1;
			_hudGroups[i] = 0;
			_hudParts[i] = 0;
			_huds[i].Reset();
		}
		_groupCount = 0;
		_groupOrder = 0;
		_crossTurn = 0;
		_transition = 1.0f;
		_groupDuration = 0.0f;
		_zoom = 1.0f;
		_hudGroupCount = 0;
		_hudTurn = 0;
		_hudDelay = 0.0f;
		_isInitialized = false;
	}

	void SplitscreenLayout::Update(const Settings& settings, ArrayView<const ViewInput> views, float timeMult)
	{
		const std::int32_t count = std::min<std::int32_t>((std::int32_t)views.size(), MaxViews);
		const Vector2f halfView = (settings.ViewSize / 2).As<float>();

		bool isEased = false;
		std::int32_t activeCount = 0;
		for (std::int32_t i = 0; i < MaxViews; i++) {
			ViewState& state = _states[i];
			const bool isPresent = (i < count && views[i].IsPresent);

			// Who only waits is shown what the nearest player sees, the same one until it waits too
			std::int32_t followed = -1;
			if (isPresent && views[i].IsWaiting) {
				float nearest = FLT_MAX;
				for (std::int32_t j = 0; j < count; j++) {
					if (views[j].IsPresent && !views[j].IsWaiting) {
						float distance = (views[j].Focus - views[i].Focus).SqrLength();
						if (state.Followed == j) {
							distance = -1.0f;
						}
						if (nearest > distance) {
							nearest = distance;
							followed = j;
						}
					}
				}
			}

			const bool isActive = (isPresent && followed < 0);
			if (state.IsActive != isActive || state.Followed != followed) {
				isEased = true;
			}
			if (isPresent) {
				const Vector2f focus = views[followed >= 0 ? followed : i].Focus;
				if (std::abs(focus.X - state.Focus.X) > WarpDistance || std::abs(focus.Y - state.Focus.Y) > WarpDistance) {
					isEased = true;
				}
				state.Focus = focus;
			}
			state.IsActive = isActive;
			state.Followed = followed;
			if (isActive) {
				activeCount++;
			}
		}
		if (activeCount == 0) {
			_groupCount = 0;
			return;
		}

		// A level smaller than the zoomed view would have empty edges
		float maxSharedZoom = settings.MaxSharedZoom, maxSplitZoom = settings.MaxSplitZoom;
		for (std::int32_t i = 0; i < count; i++) {
			if (_states[i].IsActive) {
				const float limit = std::max(std::min(views[i].Bounds.W / (2.0f * halfView.X), views[i].Bounds.H / (2.0f * halfView.Y)), 1.0f);
				maxSharedZoom = std::min(maxSharedZoom, limit);
				maxSplitZoom = std::min(maxSplitZoom, limit);
			}
		}

		// The cameras of two players are continuous, so there's nothing to ease when only the groups change
		_groupDuration += timeMult;
		if (FindGroups(settings, views, maxSharedZoom, maxSplitZoom)) {
			_groupDuration = 0.0f;
			if (activeCount > 2) {
				isEased = true;
			}
		}

		Group groups[MaxViews] = {};
		for (std::int32_t i = 0; i < count; i++) {
			if (!_states[i].IsActive) {
				continue;
			}
			Group& group = groups[_states[i].Group];
			const Vector2f focus = _states[i].Focus;
			if (group.Count == 0) {
				group.First = i;
				group.Min = focus;
				group.Max = focus;
			} else {
				group.Min = Vector2f(std::min(group.Min.X, focus.X), std::min(group.Min.Y, focus.Y));
				group.Max = Vector2f(std::max(group.Max.X, focus.X), std::max(group.Max.Y, focus.Y));
			}
			group.Count++;
		}

		// Zoom of everything the players need to be seen together, one view shows at most that
		Vector2f min = groups[0].Min, max = groups[0].Max;
		for (std::int32_t g = 1; g < _groupCount; g++) {
			min = Vector2f(std::min(min.X, groups[g].Min.X), std::min(min.Y, groups[g].Min.Y));
			max = Vector2f(std::max(max.X, groups[g].Max.X), std::max(max.Y, groups[g].Max.Y));
		}
		const float neededZoom = GetNeededZoom(min, max, views[groups[0].First].Bounds, halfView);
		const float maxZoom = (_groupCount >= 3 ? maxSplitZoom : maxSharedZoom);
		const float targetZoom = (_groupCount == 1 ? std::clamp(neededZoom, 1.0f, maxZoom) : maxZoom);
		if (!_isInitialized || std::abs(_zoom - targetZoom) < 0.0005f) {
			_zoom = targetZoom;
		} else if (_zoom < targetZoom) {
			_zoom = std::min(_zoom + (isEased || _transition < 1.0f ? MaxEasedZoomOutStep : MaxZoomOutStep) * timeMult, targetZoom);
		} else {
			_zoom = lerpByTime(_zoom, targetZoom, ZoomInSpeed, timeMult);
		}
		const Vector2f halfWorld = halfView * _zoom;

		if (PlaceGroups(groups, halfView, neededZoom, maxSharedZoom, activeCount)) {
			isEased = true;
		}

		// Where each player is on the screen, eased if it isn't continuous
		Vector2f offsets[MaxViews];
		for (std::int32_t i = 0; i < count; i++) {
			if (_states[i].IsActive) {
				const Group& group = groups[_states[i].Group];
				offsets[i] = group.Place + (_states[i].Focus - group.GetCenter()) / halfWorld;
			}
		}
		const bool startsTransition = (isEased && _isInitialized);
		if (!_isInitialized) {
			_transition = 1.0f;
		} else if (startsTransition) {
			_transition = 0.0f;
			for (std::int32_t i = 0; i < count; i++) {
				if (_states[i].IsActive) {
					_states[i].OffsetResidual = GetResidual(_states[i].Offset, offsets[i]);
				}
			}
		} else {
			_transition = std::min(_transition + timeMult / TransitionDuration, 1.0f);
		}
		const float remaining = 1.0f - SmoothStep(_transition);

		for (std::int32_t i = 0; i < count; i++) {
			ViewState& state = _states[i];
			if (!state.IsActive) {
				continue;
			}
			const Group& group = groups[state.Group];
			state.GroupPlace = group.Seed;
			state.Offset = (remaining > 0.0f ? ApplyResidual(offsets[i], state.OffsetResidual, remaining, i) : offsets[i]);

			// Moved off the player by whole pixels, so the player doesn't shake, and exactly the same for the whole group
			Vector2f camera;
			if (remaining <= 0.0f && group.Count > 1) {
				camera = group.GetCenter() - group.Place * halfWorld;
				camera = Vector2f(std::round(camera.X), std::round(camera.Y));
				state.Camera = LimitCamera(camera, views[group.First].Bounds, halfWorld);
			} else {
				camera = state.Offset * halfWorld;
				camera = state.Focus - Vector2f(std::round(camera.X), std::round(camera.Y));
				state.Camera = LimitCamera(camera, views[i].Bounds, halfWorld);
			}
		}

		// Cells are divided by the real places, which are elsewhere at the edges of the level
		for (std::int32_t i = 0; i < count; i++) {
			ViewState& state = _states[i];
			if (!state.IsActive) {
				continue;
			}
			const Group& group = groups[state.Group];
			const Vector2f ownPlace = (state.Focus - state.Camera) / halfWorld;
			Vector2f place = ownPlace;
			if (_groupCount > 1) {
				// The cell of a group stays as planned, unless the edges of the level moved it, then it could be too close
				// to another one and only the real places are sure to be in their cells
				constexpr float MaxMove = 0.25f;
				// Rounding of the camera to whole pixels must not move the lines
				constexpr float IgnoredMove = 0.005f;
				Vector2f move = (group.GetCenter() - state.Camera) / halfWorld - group.Place;
				const float length = move.Length();
				move *= std::max(length - IgnoredMove, 0.0f) / std::max(length, IgnoredMove);
				place = group.Seed + move;
				place += (ownPlace - place) * SmoothStep(move.Length() / MaxMove);
			}
			if (startsTransition) {
				state.PlaceResidual = GetResidual(state.Place, place);
			}
			state.Place = place;
			if (remaining > 0.0f) {
				// Halfway through the change everybody is exactly at their own place, so nobody gets behind a line
				state.Place = ApplyResidual(place, state.PlaceResidual, remaining, i);
				state.Place += (ownPlace - state.Place) * (4.0f * remaining * (1.0f - remaining));
			}
		}

		for (std::int32_t i = 0; i < count; i++) {
			ViewState& state = _states[i];
			if (state.Followed >= 0) {
				const ViewState& followed = _states[state.Followed];
				state.Group = followed.Group;
				state.Camera = followed.Camera;
				state.Offset = followed.Offset;
				state.Place = followed.Place;
				state.GroupPlace = followed.GroupPlace;
			}
		}

		UpdateHud(settings, views, timeMult, !_isInitialized);
		_isInitialized = true;
	}

	bool SplitscreenLayout::FindGroups(const Settings& settings, ArrayView<const ViewInput> views, float maxSharedZoom, float maxSplitZoom)
	{
		const Vector2f halfView = (settings.ViewSize / 2).As<float>();

		std::int32_t active[MaxViews];
		std::int32_t activeCount = 0;
		for (std::int32_t i = 0; i < MaxViews; i++) {
			if (_states[i].IsActive) {
				active[activeCount++] = i;
			}
		}

		std::int32_t best[MaxViews] = {};
		std::int32_t bestCount = 0;
		float bestSize = 0.0f;
		bool bestIsCurrent = false;

		// Every division of the players into groups, the group of each player is at most one higher than all before it
		std::int32_t current[MaxViews] = {};
		while (true) {
			std::int32_t groupCount = 0;
			for (std::int32_t i = 0; i < activeCount; i++) {
				groupCount = std::max(groupCount, current[i] + 1);
			}

			bool isPossible = true;
			bool isCurrent = (_groupCount == groupCount);
			float size = 0.0f;
			for (std::int32_t i = 0; i < activeCount && isCurrent; i++) {
				for (std::int32_t j = 0; j < i; j++) {
					if ((current[i] == current[j]) != (_states[active[i]].Group == _states[active[j]].Group)) {
						isCurrent = false;
						break;
					}
				}
			}

			for (std::int32_t g = 0; g < groupCount && isPossible; g++) {
				Vector2f min, max;
				std::int32_t first = -1, members = 0, currentMembers = 0;
				for (std::int32_t i = 0; i < activeCount; i++) {
					if (current[i] != g) {
						continue;
					}
					const ViewInput& view = views[active[i]];
					if (first < 0) {
						first = active[i];
						min = max = view.Focus;
					} else {
						if (views[first].ShareKey != view.ShareKey) {
							isPossible = false;
							break;
						}
						min = Vector2f(std::min(min.X, view.Focus.X), std::min(min.Y, view.Focus.Y));
						max = Vector2f(std::max(max.X, view.Focus.X), std::max(max.Y, view.Focus.Y));
					}
					members++;
					if (_states[active[i]].Group == _states[first].Group) {
						currentMembers++;
					}
				}
				if (!isPossible || members < 2) {
					continue;
				}

				// Two players are split and merged at the same place, their cameras are the same there
				const float hysteresis = (activeCount <= 2 ? 1.0f : (isCurrent && currentMembers == members ? GroupHysteresis : NewGroupHysteresis));
				if (groupCount == 1) {
					const float neededZoom = GetNeededZoom(min, max, views[first].Bounds, halfView);
					// Exactly the same in a part of the level as large as the view, but for a rounding error
					constexpr float Tolerance = 0.001f;
					isPossible = (neededZoom <= maxSharedZoom * hysteresis + Tolerance);
					size += neededZoom;
				} else {
					const Vector2f extent = (max - min) * 0.5f / (halfView * (groupCount >= 3 ? maxSplitZoom : maxSharedZoom));
					const float groupSize = std::max(extent.X, extent.Y);
					isPossible = (groupSize <= (groupCount >= 3 ? MaxGroupSize3 : MaxGroupSize2) * hysteresis);
					size += groupSize;
				}
			}

			if (isPossible && isCurrent && activeCount > 2 && _groupDuration < MinGroupDuration) {
				return false;
			}
			if (isPossible && (bestCount == 0 || groupCount < bestCount || (groupCount == bestCount && !bestIsCurrent && (isCurrent || size < bestSize)))) {
				bestCount = groupCount;
				bestSize = size;
				bestIsCurrent = isCurrent;
				std::copy(std::begin(current), std::end(current), best);
			}

			// Next division
			std::int32_t last = activeCount - 1;
			for (; last > 0; last--) {
				std::int32_t highest = 0;
				for (std::int32_t j = 0; j < last; j++) {
					highest = std::max(highest, current[j]);
				}
				if (current[last] <= highest) {
					current[last]++;
					for (std::int32_t j = last + 1; j < activeCount; j++) {
						current[j] = 0;
					}
					break;
				}
			}
			if (last <= 0) {
				break;
			}
		}

		for (std::int32_t i = 0; i < activeCount; i++) {
			_states[active[i]].Group = best[i];
		}
		_groupCount = bestCount;
		return !bestIsCurrent;
	}

	bool SplitscreenLayout::PlaceGroups(Group(&groups)[MaxViews], Vector2f halfView, float neededZoom, float maxZoom, std::int32_t activeCount)
	{
		if (_groupCount <= 1) {
			groups[0].Seed = Vector2f::Zero;
			groups[0].Place = Vector2f::Zero;
			return false;
		}

		if (_groupCount == 2) {
			// Half of the way from one to the other, the center is always in the middle
			const Vector2f offset = (groups[0].GetCenter() - groups[1].GetCenter()) * 0.5f;
			Vector2f direction = offset / halfView;
			const float length = direction.Length();
			direction = (length > 0.0001f ? direction / length : Vector2f(-1.0f, 0.0f));
			groups[0].Seed = direction * PlaceDistance2;
			groups[1].Seed = -groups[0].Seed;
			Vector2f place = GetCellCenter(groups, _groupCount, 0);

			const float excess = neededZoom - maxZoom;
			if (activeCount == 2 && excess > 0.0f && excess < CenteringRange) {
				// The view was shared as long as they fit into it on each axis, so it goes on from there
				const Vector2f limit = halfView * (maxZoom - SharedMargin);
				const Vector2f limited = Vector2f(std::clamp(offset.X, -limit.X, limit.X), std::clamp(offset.Y, -limit.Y, limit.Y)) / (halfView * _zoom);
				// Always at the same speed, the cameras would be too fast in the middle otherwise
				const float t = excess / CenteringRange;
				place = limited + (place - limited) * t;
				groups[0].Seed = limited + (groups[0].Seed - limited) * t;
				groups[1].Seed = -groups[0].Seed;
			}
			groups[0].Place = place;
			groups[1].Place = -place;
			return false;
		}

		// Equal parts around the center, turned and assigned so they are in the directions the groups really are
		Vector2f middle = Vector2f::Zero;
		for (std::int32_t g = 0; g < _groupCount; g++) {
			middle += groups[g].GetCenter() / (float)_groupCount;
		}
		float angles[MaxViews], weights[MaxViews], totalWeight = 0.0f;
		for (std::int32_t g = 0; g < _groupCount; g++) {
			const Vector2f direction = (groups[g].GetCenter() - middle) / halfView;
			angles[g] = std::atan2(direction.Y, direction.X);
			weights[g] = direction.Length();
			totalWeight += weights[g];
		}

		// The first group has always the first place, the rest is about the order of the others
		static constexpr std::int8_t Orders[6][3] = { { 1, 2, 3 }, { 2, 1, 3 }, { 1, 3, 2 }, { 2, 3, 1 }, { 3, 1, 2 }, { 3, 2, 1 } };
		constexpr float OrderHysteresis = 0.15f;
		const std::int32_t orderCount = (_groupCount == 3 ? 2 : 6);
		const float part = fTwoPi / _groupCount;
		std::int32_t bestOrder = 0;
		float bestScore = -FLT_MAX, bestTurn = 0.0f;
		for (std::int32_t order = 0; order < orderCount; order++) {
			float x = 0.0f, y = 0.0f;
			for (std::int32_t g = 0; g < _groupCount; g++) {
				const float angle = angles[g] - part * (g == 0 ? 0 : Orders[order][g - 1]);
				x += cosf(angle) * weights[g];
				y += sinf(angle) * weights[g];
			}
			float score = std::sqrt(x * x + y * y);
			if (_groupOrder == order) {
				score += totalWeight * OrderHysteresis;
			}
			if (bestScore < score) {
				bestScore = score;
				bestOrder = order;
				bestTurn = std::atan2(y, x);
			}
		}

		bool isChanged = (_groupOrder != bestOrder);
		_groupOrder = bestOrder;

		if (_groupCount == 4) {
			// One in each corner, only slightly tilted
			constexpr float TurnHysteresis = 0.15f;
			const float turn = (bestTurn - fPiOver4) / fPiOver2;
			if (isChanged || std::abs(WrapAngle((turn - _crossTurn) * fPiOver2)) > fPiOver4 + TurnHysteresis) {
				const std::int32_t crossTurn = (std::int32_t)std::round(turn);
				if (_crossTurn != crossTurn) {
					_crossTurn = crossTurn;
					isChanged = true;
				}
			}
			const float base = fPiOver4 + _crossTurn * fPiOver2;
			bestTurn = base + std::clamp(WrapAngle(bestTurn - base), -MaxCrossTilt, MaxCrossTilt);
		}

		for (std::int32_t g = 0; g < _groupCount; g++) {
			groups[g].Seed = FromAngle(bestTurn + part * (g == 0 ? 0 : Orders[bestOrder][g - 1]), _groupCount == 3 ? PlaceDistance3 : PlaceDistance4);
		}
		for (std::int32_t g = 0; g < _groupCount; g++) {
			groups[g].Place = GetCellCenter(groups, _groupCount, g);
		}
		return isChanged;
	}

	void SplitscreenLayout::UpdateHud(const Settings& settings, ArrayView<const ViewInput> views, float timeMult, bool skipEasing)
	{
		std::int32_t present[MaxViews];
		std::int32_t presentCount = 0;
		for (std::int32_t i = 0; i < MaxViews; i++) {
			if (_states[i].IsActive || _states[i].Followed >= 0) {
				present[presentCount++] = i;
			}
		}

		if (settings.IsHudFixed) {
			// The first two players are at the top, only two of them have a half of the screen each
			const Vector2f half = settings.HudSize * 0.5f;
			const bool isHalf = (presentCount == 0 || present[presentCount - 1] < 2);
			for (std::int32_t i = 0; i < presentCount; i++) {
				const std::int32_t index = present[i];
				const bool isRight = (index % 2 == 1), isBottom = (index >= 2);
				_states[index].HudArea = Rectf(isRight ? half.X : 0.0f, isBottom ? half.Y : 0.0f, half.X, isHalf ? half.Y * 2.0f : half.Y);
				_huds[index].UpdateInCorner(settings.HudSafeArea, isRight, isBottom, arrayView(views[index].HudSizes), timeMult);
			}
			return;
		}

		// Views that only touch each other change back and forth, the HUD would jump with them
		std::int32_t hudGroups[MaxViews] = {};
		std::int32_t hudGroupCount = _groupCount;
		if (_groupCount == 2 && presentCount == 2 && IsSame(_states[present[0]].Camera, _states[present[1]].Camera)) {
			hudGroupCount = 1;
		} else {
			for (std::int32_t i = 0; i < presentCount; i++) {
				hudGroups[present[i]] = _states[present[i]].Group;
			}
		}
		bool isChanged = (_hudGroupCount != hudGroupCount);
		for (std::int32_t i = 0; i < presentCount; i++) {
			isChanged |= (_hudGroups[present[i]] != hudGroups[present[i]]);
		}
		bool isRearranged = skipEasing;
		if (!isChanged) {
			_hudDelay = 0.0f;
		} else {
			_hudDelay += timeMult;
			if (_hudDelay >= HudDelay || skipEasing) {
				_hudDelay = 0.0f;
				_hudGroupCount = hudGroupCount;
				std::copy(std::begin(hudGroups), std::end(hudGroups), _hudGroups);
				isRearranged = true;
			}
		}

		// Turned as a whole in steps, so the areas never overlap: two halves, a side and two corners, or four corners
		constexpr float TurnHysteresis = 0.15f;
		const float step = (_hudGroupCount == 3 ? fPiOver6 : fPiOver2);
		const float base = (_hudGroupCount == 4 ? fPiOver4 : 0.0f);
		const auto getAngle = [this](std::int32_t index) {
			return std::atan2(_states[index].GroupPlace.Y, _states[index].GroupPlace.X);
		};
		float groupAngles[MaxViews] = {};
		if (_hudGroupCount > 1) {
			std::int32_t first = 0;
			while (first < presentCount - 1 && _hudGroups[present[first]] != 0) {
				first++;
			}
			const float firstAngle = getAngle(present[first]);
			if (_hudGroupCount == _groupCount) {
				const float turn = (firstAngle - base) / step;
				if (isRearranged || std::abs(WrapAngle((turn - _hudTurn) * step)) > (0.5f + TurnHysteresis) * step) {
					const std::int32_t steps = (std::int32_t)std::round(fTwoPi / step);
					const std::int32_t newTurn = ((std::int32_t)std::round(turn) + steps) % steps;
					if (_hudTurn != newTurn) {
						_hudTurn = newTurn;
						isRearranged = true;
					}
				}
				for (std::int32_t i = 0; i < presentCount; i++) {
					const std::int32_t index = present[i];
					const float part = fTwoPi / _hudGroupCount;
					_hudParts[_hudGroups[index]] = (std::int32_t)std::round(WrapAngle(getAngle(index) - firstAngle) / part);
				}
			}
			for (std::int32_t g = 0; g < _hudGroupCount; g++) {
				groupAngles[g] = base + _hudTurn * step + _hudParts[g] * fTwoPi / _hudGroupCount;
			}
		}

		const Vector2f size = settings.HudSize;
		const Vector2f half = size * 0.5f;
		for (std::int32_t g = 0; g < std::max<std::int32_t>(_hudGroupCount, 1); g++) {
			std::int32_t members[MaxViews];
			std::int32_t memberCount = 0;
			for (std::int32_t i = 0; i < presentCount; i++) {
				if (_hudGroups[present[i]] == g) {
					members[memberCount++] = present[i];
				}
			}
			if (memberCount == 0) {
				continue;
			}

			const Recti part = GetHudPart(_hudGroupCount, groupAngles[g]);
			const Rectf area = Rectf(half.X * 0.5f * part.X, half.Y * 0.5f * part.Y, half.X * 0.5f * part.W, half.Y * 0.5f * part.H);
			const bool isCorners = (_hudGroupCount <= 1 && memberCount >= 3 && !settings.AllowNarrowHud);

			// Columns if they are wide enough, the order stays the same until the next change
			constexpr float MinColumnWidth = 240.0f;
			// The upper or lower one of three cells is as wide as the screen, although it's only a quarter for the HUD
			const bool isWide = (_hudGroupCount == 3 && part.X == 1);
			const bool isColumns = (_hudGroupCount <= 1 || isWide || area.W / memberCount >= MinColumnWidth);
			if (isRearranged) {
				for (std::int32_t m = 0; m < memberCount; m++) {
					std::int32_t order = 0;
					const Vector2f focus = _states[members[m]].Focus;
					for (std::int32_t n = 0; n < memberCount; n++) {
						const Vector2f other = _states[members[n]].Focus;
						const float difference = (isColumns ? other.X - focus.X : other.Y - focus.Y);
						if (difference < 0.0f || (difference == 0.0f && n < m)) {
							order++;
						}
					}
					_states[members[m]].HudOrder = order;
				}
			}

			for (std::int32_t m = 0; m < memberCount; m++) {
				ViewState& state = _states[members[m]];
				const std::int32_t order = std::min(state.HudOrder, memberCount - 1);
				Rectf target;
				if (isCorners) {
					target = Rectf(half.X * (order % 2), half.Y * (order / 2), half.X, half.Y);
				} else if (isColumns) {
					target = Rectf(area.X + area.W * order / memberCount, area.Y, area.W / memberCount, area.H);
				} else {
					target = Rectf(area.X, area.Y + area.H * order / memberCount, area.W, area.H / memberCount);
				}
				Rectf& shown = state.HudArea;
				if (isChanged && !isRearranged) {
					// The cell of the player is about to change
					_huds[members[m]].Ease(timeMult);
				} else {
					PlaceHud(settings, views[members[m]], members[m], present, presentCount, order, memberCount, target, isColumns, isChanged, timeMult);
				}
				if (skipEasing || shown.W <= 0.0f) {
					shown = target;
					continue;
				}
				const auto ease = [timeMult](float from, float to) {
					return (std::abs(from - to) < 0.5f ? to : lerpByTime(from, to, HudSpeed, timeMult));
				};
				shown = Rectf(ease(shown.X, target.X), ease(shown.Y, target.Y), ease(shown.W, target.W), ease(shown.H, target.H));
			}
		}
	}

	void SplitscreenLayout::PlaceHud(const Settings& settings, const ViewInput& view, std::int32_t index, const std::int32_t* present, std::int32_t presentCount,
		std::int32_t order, std::int32_t memberCount, const Rectf& area, bool isColumns, bool isNewCell, float timeMult)
	{
		const Vector2f size = settings.HudSize;
		SplitscreenHud::Side sides[(MaxViews - 1) + 4];
		std::int32_t sideCount = 0;

		// In pixels of the HUD from here
		Vector2f points[MaxCellPoints];
		std::int32_t unused[MaxCellPoints];
		std::int32_t count = StartCell(points, unused);
		for (std::int32_t p = 0; p < count; p++) {
			points[p] = (points[p] + Vector2f(1.0f, 1.0f)) * 0.5f * size;
		}
		const auto addSide = [&](Vector2f normal, float limit, bool isLine) {
			Vector2f newPoints[MaxCellPoints];
			std::copy_n(points, count, newPoints);
			const std::int32_t newCount = CutCell(newPoints, unused, count, normal, limit, -1);
			if (newCount > 0) {
				std::copy_n(newPoints, newCount, points);
				count = newCount;
				sides[sideCount++] = { normal, limit, isLine };
			}
		};

		if (_hudGroupCount <= 1) {
			// Only a part of a shared view, there are no lines
			if (area.X > 0.0f) {
				addSide(Vector2f(-1.0f, 0.0f), -area.X, false);
			}
			if (area.Y > 0.0f) {
				addSide(Vector2f(0.0f, -1.0f), -area.Y, false);
			}
			if (area.X + area.W < size.X) {
				addSide(Vector2f(1.0f, 0.0f), area.X + area.W, false);
			}
			if (area.Y + area.H < size.Y) {
				addSide(Vector2f(0.0f, 1.0f), area.Y + area.H, false);
			}
		} else {
			// Where the cells are going to be, if they are still moving there
			Vector2f places[MaxViews] = {};
			std::int32_t counts[MaxViews] = {};
			for (std::int32_t i = 0; i < presentCount; i++) {
				const ViewState& state = _states[present[i]];
				places[_hudGroups[present[i]]] += (IsEasing() ? state.GroupPlace : state.Place);
				counts[_hudGroups[present[i]]]++;
			}
			const std::int32_t group = _hudGroups[index];
			for (std::int32_t g = 0; g < _hudGroupCount; g++) {
				if (g == group || counts[g] == 0) {
					continue;
				}
				const Vector2f other = places[g] / (float)counts[g], own = places[group] / (float)counts[group];
				const Vector2f direction = other - own;
				if (direction.SqrLength() < 0.0001f) {
					continue;
				}
				// The middle of the screen is zero and its edges one there
				const Vector2f middle = (other + own) * 0.5f;
				Vector2f normal = direction * 2.0f / size;
				float limit = direction.X * middle.X + direction.Y * middle.Y + direction.X + direction.Y;
				const float length = normal.Length();
				addSide(normal / length, limit / length, true);
			}

			if (memberCount > 1) {
				// Equal parts for all players in the cell, whatever shape it has
				const float whole = GetPolygonArea(points, count);
				const Vector2f axis = (isColumns ? Vector2f(1.0f, 0.0f) : Vector2f(0.0f, 1.0f));
				const auto findCut = [&](float part) {
					float from = 0.0f, to = (isColumns ? size.X : size.Y);
					for (std::int32_t i = 0; i < 16; i++) {
						const float position = (from + to) * 0.5f;
						Vector2f cutPoints[MaxCellPoints];
						std::copy_n(points, count, cutPoints);
						const std::int32_t cutCount = CutCell(cutPoints, unused, count, axis, position, -1);
						(GetPolygonArea(cutPoints, cutCount) < whole * part ? from : to) = position;
					}
					return std::round((from + to) * 0.5f);
				};
				const float from = (order > 0 ? findCut((float)order / memberCount) : 0.0f);
				const float to = (order < memberCount - 1 ? findCut((float)(order + 1) / memberCount) : 0.0f);
				if (order > 0) {
					addSide(-axis, -from, false);
				}
				if (order < memberCount - 1) {
					addSide(axis, to, false);
				}
			}
		}

		Vector2f min = points[0], max = points[0];
		for (std::int32_t p = 1; p < count; p++) {
			min = Vector2f(std::min(min.X, points[p].X), std::min(min.Y, points[p].Y));
			max = Vector2f(std::max(max.X, points[p].X), std::max(max.Y, points[p].Y));
		}
		const Rectf& safeArea = settings.HudSafeArea;
		min = Vector2f(std::max(min.X, safeArea.X), std::max(min.Y, safeArea.Y));
		max = Vector2f(std::min(max.X, safeArea.X + safeArea.W), std::min(max.Y, safeArea.Y + safeArea.H));
		_huds[index].Update(safeArea, Rectf(min.X, min.Y, max.X - min.X, max.Y - min.Y), arrayView(sides, sideCount), arrayView(settings.HudSharedAreas),
			arrayView(view.HudSizes), isNewCell, timeMult);
	}

	std::int32_t SplitscreenLayout::ClipCell(std::int32_t index, Vector2f overlap, Vector2f(&points)[MaxCellPoints], std::int32_t(&sides)[MaxCellPoints]) const
	{
		const ViewState& state = _states[index];
		if (!state.IsActive) {
			return 0;
		}

		// Of more views at the same place only the first one is needed
		const auto isNeeded = [this](std::int32_t i) {
			for (std::int32_t j = 0; j < i; j++) {
				if (_states[j].IsActive && (_states[j].Place - _states[i].Place).SqrLength() < 0.0001f * 0.0001f) {
					return false;
				}
			}
			return true;
		};
		if (!isNeeded(index)) {
			return 0;
		}

		std::int32_t count = StartCell(points, sides);
		for (std::int32_t j = 0; j < MaxViews && count > 0; j++) {
			if (j == index || !_states[j].IsActive || !isNeeded(j)) {
				continue;
			}
			const Vector2f normal = (_states[j].Place - state.Place).Normalized();
			const Vector2f middle = (_states[j].Place + state.Place) * 0.5f;
			float limit = normal.X * middle.X + normal.Y * middle.Y;
			if (j > index) {
				// Only under the cells that are drawn later, nothing of it can be seen behind the line then
				limit += (normal * overlap).Length();
			}
			count = CutCell(points, sides, count, normal, limit, j);
		}
		return count;
	}

	std::int32_t SplitscreenLayout::GetCell(std::int32_t index, Vector2f(&points)[MaxCellPoints], Vector2f overlap) const
	{
		std::int32_t sides[MaxCellPoints];
		return ClipCell(index, overlap, points, sides);
	}

	std::int32_t SplitscreenLayout::GetDividers(Divider(&dividers)[MaxViews * (MaxViews - 1) / 2]) const
	{
		std::int32_t dividerCount = 0;
		for (std::int32_t i = 0; i < MaxViews; i++) {
			Vector2f points[MaxCellPoints];
			std::int32_t sides[MaxCellPoints];
			const std::int32_t count = ClipCell(i, Vector2f::Zero, points, sides);
			for (std::int32_t p = 0; p < count; p++) {
				const std::int32_t j = sides[p];
				if (j <= i || IsSame(_states[i].Camera, _states[j].Camera)) {
					continue;
				}
				const Vector2f from = points[p];
				const Vector2f to = points[(p + 1) % count];
				if ((to - from).SqrLength() < 0.000001f) {
					continue;
				}
				const float distance = (_states[i].Camera - _states[j].Camera).Length();
				dividers[dividerCount++] = { from, to, SmoothStep(distance / DividerDistance) };
			}
		}
		return dividerCount;
	}

	Vector2f SplitscreenLayout::GetCellCenter(const Group(&groups)[MaxViews], std::int32_t groupCount, std::int32_t index)
	{
		Vector2f points[MaxCellPoints];
		std::int32_t sides[MaxCellPoints];
		std::int32_t count = StartCell(points, sides);
		for (std::int32_t j = 0; j < groupCount; j++) {
			if (j != index) {
				const Vector2f normal = (groups[j].Seed - groups[index].Seed).Normalized();
				const Vector2f middle = (groups[j].Seed + groups[index].Seed) * 0.5f;
				count = CutCell(points, sides, count, normal, normal.X * middle.X + normal.Y * middle.Y, j);
			}
		}

		// Of the area, so it's in the middle also if the cell is a triangle
		Vector2f center = Vector2f::Zero;
		float area = 0.0f;
		for (std::int32_t p = 2; p < count; p++) {
			const Vector2f a = points[p - 1] - points[0];
			const Vector2f b = points[p] - points[0];
			const float cross = a.X * b.Y - a.Y * b.X;
			center += (a + b) * cross;
			area += cross;
		}
		return (area > 0.0001f ? points[0] + center / (area * 3.0f) : groups[index].Seed);
	}

	Rectf SplitscreenLayout::GetCellBounds(std::int32_t index) const
	{
		Vector2f points[MaxCellPoints];
		const std::int32_t count = GetCell(index, points);
		if (count == 0) {
			return Rectf();
		}
		Vector2f min = points[0], max = points[0];
		for (std::int32_t p = 1; p < count; p++) {
			min = Vector2f(std::min(min.X, points[p].X), std::min(min.Y, points[p].Y));
			max = Vector2f(std::max(max.X, points[p].X), std::max(max.Y, points[p].Y));
		}
		return Rectf(min.X, min.Y, max.X - min.X, max.Y - min.Y);
	}

	Recti SplitscreenLayout::GetHudPart(std::int32_t groupCount, float angle)
	{
		if (groupCount <= 1) {
			return Recti(0, 0, 4, 4);
		}
		const std::int32_t degrees = ((std::int32_t)std::round(angle * fRadToDeg) % 360 + 360) % 360;
		const std::int32_t quadrant = degrees / 90;
		if (degrees % 90 == 0) {
			// To a side, clockwise from the right one, with three groups in its middle and only as large as a quarter
			static constexpr std::int8_t Halves[4][4] = { { 2, 0, 2, 4 }, { 0, 2, 4, 2 }, { 0, 0, 2, 4 }, { 0, 0, 4, 2 } };
			static constexpr std::int8_t Middles[4][2] = { { 2, 1 }, { 1, 2 }, { 0, 1 }, { 1, 0 } };
			return (groupCount == 2 ? Recti(Halves[quadrant][0], Halves[quadrant][1], Halves[quadrant][2], Halves[quadrant][3])
				: Recti(Middles[quadrant][0], Middles[quadrant][1], 2, 2));
		}
		return Recti(quadrant == 0 || quadrant == 3 ? 2 : 0, quadrant < 2 ? 2 : 0, 2, 2);
	}

	Vector2f SplitscreenLayout::LimitCamera(Vector2f camera, const Rectf& bounds, Vector2f halfWorld)
	{
		// The same limits as of a single view, see PlayerViewport::UpdateCamera()
		if (bounds.W > halfWorld.X * 2.0f) {
			camera.X = std::clamp(camera.X, bounds.X + halfWorld.X, bounds.X + bounds.W - halfWorld.X);
		} else {
			camera.X = std::floor(bounds.X + bounds.W * 0.5f);
		}
		if (bounds.H > halfWorld.Y * 2.0f + 1.0f) {
			camera.Y = std::clamp(camera.Y, bounds.Y + halfWorld.Y - 1.0f, bounds.Y + bounds.H - halfWorld.Y - 2.0f);
		} else {
			camera.Y = std::floor(bounds.Y + bounds.H * 0.5f);
		}
		return camera;
	}

	float SplitscreenLayout::GetNeededZoom(Vector2f min, Vector2f max, const Rectf& bounds, Vector2f halfView)
	{
		// There's nothing to see behind the edges of the level, so the players can be closer to them
		const Vector2f margin = halfView * SharedMargin;
		const float left = std::max(min.X - margin.X, bounds.X);
		const float right = std::min(max.X + margin.X, bounds.X + bounds.W);
		const float top = std::max(min.Y - margin.Y, bounds.Y);
		const float bottom = std::min(max.Y + margin.Y, bounds.Y + bounds.H);
		return std::max((right - left) / (2.0f * halfView.X), (bottom - top) / (2.0f * halfView.Y));
	}

	SplitscreenLayout::Residual SplitscreenLayout::GetResidual(Vector2f shown, Vector2f target)
	{
		constexpr float MinDistance = 0.02f;
		constexpr float OppositeRange = 0.3f;

		const float shownDistance = shown.Length();
		const float targetDistance = target.Length();
		Residual residual;
		residual.Distance = shownDistance - targetDistance;
		residual.Angle = 0.0f;
		if (shownDistance >= MinDistance && targetDistance >= MinDistance) {
			residual.Angle = WrapAngle(std::atan2(shown.Y, shown.X) - std::atan2(target.Y, target.X));
			if (residual.Angle < -fPi + OppositeRange) {
				// To the opposite side everybody turns in the same direction
				residual.Angle += fTwoPi;
			}
		}
		return residual;
	}

	Vector2f SplitscreenLayout::ApplyResidual(Vector2f target, const Residual& residual, float amount, std::int32_t index)
	{
		// Two players that change places would meet halfway, so each goes around in another distance from the center
		static constexpr float Dips[MaxViews] = { 0.0f, 0.45f, 0.25f, 0.6f };
		constexpr float FullDipAngle = fPiOver3;
		const float dip = Dips[index] * std::min(std::abs(residual.Angle) / FullDipAngle, 1.0f) * 4.0f * amount * (1.0f - amount);

		const float distance = target.Length();
		const float angle = (distance > 0.0001f ? std::atan2(target.Y, target.X) : 0.0f);
		return FromAngle(angle + residual.Angle * amount, std::max(distance + residual.Distance * amount, 0.0f) * (1.0f - dip));
	}
}

#endif
