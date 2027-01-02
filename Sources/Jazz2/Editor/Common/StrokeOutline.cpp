#include "StrokeOutline.h"

#if defined(WITH_EDITOR)

#include "ToolMath.h"

#include <algorithm>
#include <cmath>

namespace Jazz2::Editor
{
	StrokeOutline::StrokeOutline()
		: _radius(0.0f), _step(1.0f), _isEmpty(true)
	{
	}

	StrokeOutline::~StrokeOutline()
	{
	}

	void StrokeOutline::Begin(float radius)
	{
		// The more of them the more exact, but a large brush doesn't have to be as exact as a small one
		constexpr float LeastStep = 2.0f, MostStep = 8.0f;
		_radius = std::max(radius, LeastStep);
		_step = std::clamp(_radius * 0.25f, LeastStep, MostStep);
		_isEmpty = true;
		_blocks.clear();
	}

	bool StrokeOutline::Add(Vector2f position)
	{
		// Pixels the pointer has to move for it to be seen on the outline
		constexpr float LeastMove = 1.0f;
		if (_isEmpty) {
			_isEmpty = false;
			_last = position;
			AddPiece(position, position);
			return true;
		}
		Vector2f offset = position - _last;
		float length = offset.Length();
		if (length < LeastMove) {
			return false;
		}
		// Only what is near a short piece of it has to be gone through
		std::int32_t count = std::max<std::int32_t>(std::int32_t(std::ceil(length / (_radius * 2.0f))), 1);
		Vector2f from = _last;
		for (std::int32_t i = 1; i <= count; i++) {
			Vector2f to = _last + offset * (float(i) / float(count));
			AddPiece(from, to);
			from = to;
		}
		_last = position;
		return true;
	}

	void StrokeOutline::AddPiece(Vector2f from, Vector2f to)
	{
		float reach = GetReach();
		Vector2f direction = to - from;
		float length = direction.SqrLength();
		std::int32_t x1 = std::int32_t(std::floor((std::min(from.X, to.X) - reach) / _step)), x2 = std::int32_t(std::ceil((std::max(from.X, to.X) + reach) / _step));
		std::int32_t y1 = std::int32_t(std::floor((std::min(from.Y, to.Y) - reach) / _step)), y2 = std::int32_t(std::ceil((std::max(from.Y, to.Y) + reach) / _step));
		for (std::int32_t by = ToolMath::FloorDivide(y1, BlockSize); by <= ToolMath::FloorDivide(y2, BlockSize); by++) {
			for (std::int32_t bx = ToolMath::FloorDivide(x1, BlockSize); bx <= ToolMath::FloorDivide(x2, BlockSize); bx++) {
				std::unique_ptr<Block>& block = _blocks[ToolMath::ToCellKey(Vector2i(bx, by))];
				if (block == nullptr) {
					block = std::make_unique<Block>();
					std::fill(std::begin(block->Distances), std::end(block->Distances), reach);
				}
				std::int32_t left = bx * BlockSize, top = by * BlockSize;
				for (std::int32_t y = std::max(y1, top); y <= std::min(y2, top + BlockSize - 1); y++) {
					for (std::int32_t x = std::max(x1, left); x <= std::min(x2, left + BlockSize - 1); x++) {
						Vector2f offset = Vector2f(float(x), float(y)) * _step - from;
						float along = (length > 0.0f ? std::clamp(Vector2f::Dot(offset, direction) / length, 0.0f, 1.0f) : 0.0f);
						float& distance = block->Distances[(y - top) * BlockSize + x - left];
						distance = std::min(distance, (offset - direction * along).Length());
					}
				}
			}
		}
	}

	bool StrokeOutline::GetOutline(BezierRegion::Outline& outline) const
	{
		// Square pixels of something between two parts of the stroke that isn't left there
		constexpr float LeastIsland = 64.0f;
		outline.clear();
		if (_isEmpty) {
			return false;
		}

		// Between the places inside and those outside, from one square of four of them to the next one, clockwise around the inside
		struct Crossing
		{
			Vector2f Pos;
			std::uint64_t Next;
			bool IsUsed;
		};
		std::unordered_map<std::uint64_t, Crossing> crossings;
		SmallVector<std::uint64_t, 0> order;
		for (const auto& [key, block] : _blocks) {
			order.push_back(key);
		}
		// Always in the same order, so the same stroke gives the same outline
		std::sort(order.begin(), order.end());
		SmallVector<std::uint64_t, 0> starts;
		for (std::uint64_t key : order) {
			Vector2i origin = ToolMath::FromCellKey(key);
			const Block* blocks[4];
			for (std::int32_t i = 0; i < 4; i++) {
				auto it = _blocks.find(ToolMath::ToCellKey(origin + Vector2i(i & 1, i >> 1)));
				blocks[i] = (it != _blocks.end() ? it->second.get() : nullptr);
			}
			// Also those right after the block, its squares end there
			auto getDistance = [&](std::int32_t x, std::int32_t y) {
				const Block* block = blocks[(x >= BlockSize ? 1 : 0) + (y >= BlockSize ? 2 : 0)];
				return (block != nullptr ? block->Distances[(y % BlockSize) * BlockSize + x % BlockSize] : GetReach());
			};
			origin = origin * BlockSize;
			for (std::int32_t y = 0; y < BlockSize; y++) {
				for (std::int32_t x = 0; x < BlockSize; x++) {
					// Clockwise from the left top, the side with the same index starts at each of them
					static constexpr std::int32_t Corners[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
					float distances[4];
					std::int32_t inside = 0;
					for (std::int32_t i = 0; i < 4; i++) {
						distances[i] = getDistance(x + Corners[i][0], y + Corners[i][1]);
						inside |= (distances[i] < _radius ? 1 << i : 0);
					}
					if (inside == 0 || inside == 15) {
						continue;
					}
					auto getSideKey = [&](std::int32_t side) {
						Vector2i from = origin + Vector2i(x + (side == 1 ? 1 : 0), y + (side == 2 ? 1 : 0));
						return ToolMath::ToCellKey(Vector2i(from.X * 2 + (side & 1), from.Y));
					};
					auto isInside = [inside](std::int32_t corner) { return ((inside >> (corner & 3)) & 1) != 0; };
					// Two corners across from each other are joined if the middle is inside too
					bool isJoined = ((distances[0] + distances[1] + distances[2] + distances[3]) * 0.25f < _radius);
					for (std::int32_t side = 0; side < 4; side++) {
						if (!isInside(side) || isInside(side + 1)) {
							continue;
						}
						std::int32_t end = side;
						do {
							end = (end + (isJoined ? 1 : 3)) & 3;
						} while (isInside(end) || !isInside(end + 1));
						const std::int32_t (&a)[2] = Corners[side];
						const std::int32_t (&b)[2] = Corners[(side + 1) & 3];
						float t = std::clamp((_radius - distances[side]) / (distances[(side + 1) & 3] - distances[side]), 0.0f, 1.0f);
						Vector2f from(float(origin.X + x + a[0]), float(origin.Y + y + a[1])), to(float(origin.X + x + b[0]), float(origin.Y + y + b[1]));
						std::uint64_t start = getSideKey(side);
						crossings.emplace(start, Crossing{ (from + (to - from) * t) * _step, getSideKey(end), false });
						starts.push_back(start);
					}
				}
			}
		}

		float tolerance = std::clamp(_radius * 0.04f, 1.0f, 4.0f);
		SmallVector<BezierRegion::Outline, 0> loops, results;
		SmallVector<Vector2f, 0> points;
		for (std::uint64_t start : starts) {
			points.clear();
			for (auto it = crossings.find(start); it != crossings.end() && !it->second.IsUsed; it = crossings.find(it->second.Next)) {
				it->second.IsUsed = true;
				if (points.empty() || (points.back() - it->second.Pos).SqrLength() > 0.01f) {
					points.push_back(it->second.Pos);
				}
			}
			if (points.size() < 3) {
				continue;
			}
			BezierRegion::Outline loop;
			BezierPath::Fit(points, tolerance, loop);
			float area = (loop.size() >= 2 ? BezierRegion::GetSignedArea(loop) : 0.0f);
			if (area > 0.0f || area <= -LeastIsland) {
				loops.push_back(Death::move(loop));
			}
		}
		if (!BezierRegion::FromLoops(loops, results) || results.empty()) {
			return false;
		}
		outline = Death::move(*std::max_element(results.begin(), results.end(), [](const BezierRegion::Outline& a, const BezierRegion::Outline& b) {
			return (BezierRegion::GetSignedArea(a) < BezierRegion::GetSignedArea(b));
		}));
		return true;
	}
}

#endif
