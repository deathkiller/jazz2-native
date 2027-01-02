#include "BezierPath.h"

#if defined(WITH_EDITOR)

#include <algorithm>
#include <cmath>

namespace Jazz2::Editor
{
	namespace
	{
		// Longest piece of a curve taken as a straight line, in pixels, and the most pieces of a single edge
		constexpr float PieceLength = 4.0f;
		constexpr std::int32_t MaxPieces = 256;

		std::int32_t GetPieceCount(const TerrainNode& from, const TerrainNode& to)
		{
			if (BezierPath::IsStraight(from, to)) {
				return 1;
			}
			// The curve is never longer than the line through its handles
			Vector2f p1 = from.Pos + from.Out, p2 = to.Pos + to.In;
			float length = (p1 - from.Pos).Length() + (p2 - p1).Length() + (to.Pos - p2).Length();
			return std::clamp<std::int32_t>(std::int32_t(std::ceil(length / PieceLength)), 2, MaxPieces);
		}

		// Direction the edge between two nodes goes in at its start, or at its end
		Vector2f GetDirection(const TerrainNode& from, const TerrainNode& to, bool atEnd)
		{
			Vector2f direction = (atEnd ? to.Pos - BezierPath::GetPoint(from, to, 0.98f) : BezierPath::GetPoint(from, to, 0.02f) - from.Pos);
			float length = direction.Length();
			return (length > 0.0f ? direction * (1.0f / length) : Vector2f(0.0f, 0.0f));
		}

		// Length of the edge between two nodes, and where on it a distance from its start is
		float MeasureEdge(const TerrainNode& from, const TerrainNode& to, float distance, float& t)
		{
			std::int32_t pieces = GetPieceCount(from, to);
			float length = 0.0f;
			t = 1.0f;
			bool isFound = false;
			Vector2f last = from.Pos;
			for (std::int32_t i = 1; i <= pieces; i++) {
				Vector2f next = BezierPath::GetPoint(from, to, float(i) / float(pieces));
				float piece = (next - last).Length();
				if (!isFound && length + piece >= distance) {
					isFound = true;
					t = (float(i - 1) + (piece > 0.0f ? (distance - length) / piece : 0.0f)) / float(pieces);
				}
				length += piece;
				last = next;
			}
			return length;
		}

		TerrainNode& GetEdgeEndOf(SmallVectorImpl<TerrainNode>& nodes, std::int32_t edge)
		{
			return nodes[std::size_t(edge) + 1 < nodes.size() ? std::size_t(edge) + 1 : 0];
		}

		Vector2f Normalize(Vector2f value)
		{
			float length = value.Length();
			return (length > 0.0f ? value * (1.0f / length) : Vector2f(0.0f, 0.0f));
		}

		// Points of a closed outline from one of them to another one, the indices go on past its end
		struct PointRange
		{
			ArrayView<const Vector2f> Points;
			std::size_t First, Last;

			const Vector2f& Get(std::size_t index) const {
				return Points[(First + index) % Points.size()];
			}
			std::size_t GetCount() const {
				return Last - First + 1;
			}
		};

		// The handles with which a curve is the nearest to points, by least squares, `ts` are the places on it they belong to
		void FitHandles(const PointRange& range, ArrayView<const float> ts, Vector2f fromDirection, Vector2f toDirection, TerrainNode& from, TerrainNode& to)
		{
			float a = 0.0f, b = 0.0f, c = 0.0f, x = 0.0f, y = 0.0f;
			for (std::size_t i = 0; i < range.GetCount(); i++) {
				float t = ts[i], u = 1.0f - t;
				float b0 = u * u * u, b1 = 3.0f * u * u * t, b2 = 3.0f * u * t * t, b3 = t * t * t;
				Vector2f first = fromDirection * b1, second = toDirection * b2;
				Vector2f rest = range.Get(i) - from.Pos * (b0 + b1) - to.Pos * (b2 + b3);
				a += Vector2f::Dot(first, first);
				b += Vector2f::Dot(first, second);
				c += Vector2f::Dot(second, second);
				x += Vector2f::Dot(first, rest);
				y += Vector2f::Dot(second, rest);
			}
			float determinant = a * c - b * b, chord = (to.Pos - from.Pos).Length();
			float out = (std::abs(determinant) > 1e-6f ? (x * c - y * b) / determinant : 0.0f);
			float in = (std::abs(determinant) > 1e-6f ? (a * y - b * x) / determinant : 0.0f);
			// Handles that are far too long or turned around would make a loop
			float least = chord * 0.05f, most = chord * 2.0f;
			if (out < least || in < least || out > most || in > most) {
				out = in = chord / 3.0f;
			}
			from.Out = fromDirection * out;
			to.In = toDirection * in;
		}

		// How far the farthest of the points is from where it belongs to on a curve, squared, and which one it is
		float FindFarthest(const PointRange& range, ArrayView<const float> ts, const TerrainNode& from, const TerrainNode& to, std::size_t& farthest)
		{
			float most = 0.0f;
			farthest = range.GetCount() / 2;
			for (std::size_t i = 1; i + 1 < range.GetCount(); i++) {
				float distance = (BezierPath::GetPoint(from, to, ts[i]) - range.Get(i)).SqrLength();
				if (distance > most) {
					most = distance;
					farthest = i;
				}
			}
			return most;
		}
	}

	Vector2f BezierPath::GetPoint(const TerrainNode& from, const TerrainNode& to, float t)
	{
		if (IsStraight(from, to)) {
			return from.Pos + (to.Pos - from.Pos) * t;
		}
		float u = 1.0f - t;
		Vector2f p1 = from.Pos + from.Out, p2 = to.Pos + to.In;
		return from.Pos * (u * u * u) + p1 * (3.0f * u * u * t) + p2 * (3.0f * u * t * t) + to.Pos * (t * t * t);
	}

	void BezierPath::Sample(ArrayView<const TerrainNode> nodes, bool closed, SmallVectorImpl<Point>& points)
	{
		points.clear();
		if (nodes.size() < 2) {
			return;
		}
		std::int32_t edges = std::int32_t(nodes.size()) - (closed ? 0 : 1);
		for (std::int32_t edge = 0; edge < edges; edge++) {
			const TerrainNode& from = nodes[std::size_t(edge)];
			const TerrainNode& to = GetEdgeEnd(nodes, edge);
			std::int32_t pieces = GetPieceCount(from, to);
			for (std::int32_t i = 0; i < pieces; i++) {
				float t = float(i) / float(pieces);
				points.push_back(Point{ i == 0 ? from.Pos : GetPoint(from, to, t), edge, t });
			}
		}
		points.push_back(Point{ closed ? nodes.front().Pos : nodes.back().Pos, edges - 1, 1.0f });
	}

	Rectf BezierPath::GetBounds(ArrayView<const Point> points)
	{
		if (points.empty()) {
			return Rectf();
		}
		Vector2f min = points[0].Pos, max = points[0].Pos;
		for (const Point& point : points) {
			min.X = std::min(min.X, point.Pos.X);
			min.Y = std::min(min.Y, point.Pos.Y);
			max.X = std::max(max.X, point.Pos.X);
			max.Y = std::max(max.Y, point.Pos.Y);
		}
		return Rectf(min.X, min.Y, max.X - min.X, max.Y - min.Y);
	}

	bool BezierPath::Contains(ArrayView<const Point> points, Vector2f position)
	{
		std::int32_t winding = 0;
		for (std::size_t i = 0; i + 1 < points.size(); i++) {
			const Vector2f& a = points[i].Pos;
			const Vector2f& b = points[i + 1].Pos;
			if ((a.Y > position.Y) != (b.Y > position.Y) && a.X + (b.X - a.X) * (position.Y - a.Y) / (b.Y - a.Y) > position.X) {
				winding += (b.Y > a.Y ? 1 : -1);
			}
		}
		return (winding != 0);
	}

	float BezierPath::FindNearest(ArrayView<const TerrainNode> nodes, bool closed, Vector2f position, std::int32_t& edge, float& t)
	{
		SmallVector<Point, 0> points;
		Sample(nodes, closed, points);
		float best = -1.0f;
		for (std::size_t i = 0; i + 1 < points.size(); i++) {
			Vector2f ab = points[i + 1].Pos - points[i].Pos;
			float length = ab.SqrLength();
			float along = (length > 0.0f ? std::clamp(Vector2f::Dot(position - points[i].Pos, ab) / length, 0.0f, 1.0f) : 0.0f);
			float distance = (points[i].Pos + ab * along - position).Length();
			if (best < 0.0f || distance < best) {
				best = distance;
				edge = points[i].Edge;
				float end = (points[i + 1].Edge == points[i].Edge && points[i + 1].T > points[i].T ? points[i + 1].T : 1.0f);
				t = points[i].T + (end - points[i].T) * along;
			}
		}
		return best;
	}

	void BezierPath::Fit(ArrayView<const Vector2f> points, float tolerance, SmallVectorImpl<TerrainNode>& nodes)
	{
		// Turn in radians from which on it's a corner, and how many times a curve is tried to be moved nearer to the points
		constexpr float LeastCorner = 1.0f;
		constexpr std::int32_t MaxTries = 4;
		nodes.clear();
		std::size_t count = points.size();
		if (count < 3) {
			return;
		}
		// Direction to the nearest point that's far enough to tell it
		float reach = tolerance * 3.0f;
		auto getDirection = [&points, count, reach](std::size_t index, bool isAhead) {
			Vector2f direction(0.0f, 0.0f);
			for (std::size_t i = 1; i < count && direction.SqrLength() < reach * reach; i++) {
				direction = points[(index + (isAhead ? i : count - i)) % count] - points[index % count];
			}
			return Normalize(direction);
		};
		// Corners first, only the sharpest one of those right beside each other
		SmallVector<std::size_t, 0> corners;
		SmallVector<float, 0> turns;
		for (std::size_t i = 0; i < count; i++) {
			turns.push_back(std::acos(std::clamp(Vector2f::Dot(-getDirection(i, false), getDirection(i, true)), -1.0f, 1.0f)));
		}
		for (std::size_t i = 0; i < count; i++) {
			bool isCorner = (turns[i] >= LeastCorner);
			for (bool isAhead : { false, true }) {
				for (std::size_t j = 1; j < count && isCorner; j++) {
					std::size_t other = (i + (isAhead ? j : count - j)) % count;
					if ((points[other] - points[i]).SqrLength() > reach * reach) {
						break;
					}
					isCorner = (turns[i] > turns[other] || (turns[i] == turns[other] && i < other));
				}
			}
			if (isCorner) {
				corners.push_back(i);
			}
		}
		bool isSmooth = corners.empty();
		if (isSmooth) {
			corners.push_back(0);
		}

		struct Piece
		{
			std::size_t First, Last;
			Vector2f FromDirection, ToDirection;
		};
		SmallVector<Piece, 0> pieces;
		SmallVector<float, 0> ts;
		nodes.emplace_back(points[corners[0]]);
		for (std::size_t i = 0; i < corners.size(); i++) {
			std::size_t first = corners[i], last = (i + 1 < corners.size() ? corners[i + 1] : corners[0] + count);
			Piece whole = { first, last, getDirection(first, true), getDirection(last, false) };
			if (isSmooth) {
				whole.FromDirection = Normalize(whole.FromDirection - whole.ToDirection);
				whole.ToDirection = -whole.FromDirection;
			}
			pieces.push_back(whole);
			while (!pieces.empty()) {
				Piece piece = pieces.back();
				pieces.pop_back();
				PointRange range = { points, piece.First, piece.Last };
				TerrainNode& from = nodes.back();
				TerrainNode to(range.Get(range.GetCount() - 1));
				float length = 0.0f, chord = (to.Pos - from.Pos).Length();
				ts.clear();
				ts.push_back(0.0f);
				for (std::size_t j = 1; j < range.GetCount(); j++) {
					length += (range.Get(j) - range.Get(j - 1)).Length();
					ts.push_back(length);
				}
				for (float& t : ts) {
					t /= std::max(length, 0.001f);
				}
				// Of more than a half of a circle a single curve can't be made
				std::size_t farthest = range.GetCount() / 2;
				bool isNear = (range.GetCount() <= 2);
				if (isNear) {
					from.Out = piece.FromDirection * (chord / 3.0f);
					to.In = piece.ToDirection * (chord / 3.0f);
				}
				for (std::int32_t tries = 0; tries < MaxTries && !isNear && length < chord * 1.6f; tries++) {
					FitHandles(range, ts, piece.FromDirection, piece.ToDirection, from, to);
					float distance = FindFarthest(range, ts, from, to, farthest);
					isNear = (distance <= tolerance * tolerance);
					if (isNear || distance > tolerance * tolerance * 16.0f) {
						break;
					}
					// The places nearer to the points, by a step of the Newton method
					for (std::size_t j = 1; j + 1 < range.GetCount(); j++) {
						float t = ts[j], u = 1.0f - t;
						Vector2f p1 = from.Pos + from.Out, p2 = to.Pos + to.In, offset = GetPoint(from, to, t) - range.Get(j);
						Vector2f speed = (p1 - from.Pos) * (3.0f * u * u) + (p2 - p1) * (6.0f * u * t) + (to.Pos - p2) * (3.0f * t * t);
						Vector2f change = (p2 - p1 * 2.0f + from.Pos) * (6.0f * u) + (to.Pos - p2 * 2.0f + p1) * (6.0f * t);
						float slope = Vector2f::Dot(speed, speed) + Vector2f::Dot(offset, change);
						ts[j] = std::clamp(slope != 0.0f ? t - Vector2f::Dot(offset, speed) / slope : t, 0.0f, 1.0f);
					}
				}
				if (isNear || range.GetCount() <= 2) {
					to.Kind = (piece.Last < last || isSmooth ? TerrainNodeKind::Smooth : TerrainNodeKind::Corner);
					nodes.push_back(to);
					continue;
				}
				// Two of them, going the same way where they meet, the first one is done first
				farthest = std::clamp<std::size_t>(farthest, 1, range.GetCount() - 2);
				std::size_t middle = piece.First + farthest;
				Vector2f direction = Normalize(getDirection(middle, true) - getDirection(middle, false));
				pieces.push_back(Piece{ middle, piece.Last, direction, piece.ToDirection });
				pieces.push_back(Piece{ piece.First, middle, piece.FromDirection, -direction });
			}
		}
		// The last one is the first one again
		nodes.front().In = nodes.back().In;
		nodes.front().Kind = nodes.back().Kind;
		nodes.pop_back();
	}

	std::int32_t BezierPath::InsertNode(SmallVectorImpl<TerrainNode>& nodes, std::int32_t edge, float t)
	{
		TerrainNode& from = nodes[std::size_t(edge)];
		TerrainNode& to = GetEdgeEndOf(nodes, edge);
		TerrainNode added(GetPoint(from, to, t));
		added.Style = from.Style;
		if (!IsStraight(from, to)) {
			// De Casteljau, both parts together are the same curve
			Vector2f p1 = from.Pos + from.Out, p2 = to.Pos + to.In;
			Vector2f a = from.Pos + (p1 - from.Pos) * t, b = p1 + (p2 - p1) * t, c = p2 + (to.Pos - p2) * t;
			Vector2f d = a + (b - a) * t, e = b + (c - b) * t;
			added.In = d - added.Pos;
			added.Out = e - added.Pos;
			added.Kind = TerrainNodeKind::Smooth;
			from.Out = a - from.Pos;
			to.In = c - to.Pos;
			// The handles aren't equally long anymore
			for (TerrainNode* node : { &from, &to }) {
				if (node->Kind == TerrainNodeKind::Symmetric) {
					node->Kind = TerrainNodeKind::Smooth;
				}
			}
		}
		nodes.insert(nodes.begin() + edge + 1, added);
		return edge + 1;
	}

	void BezierPath::SetHandle(TerrainNode& node, bool isOut, Vector2f handle)
	{
		Vector2f& moved = (isOut ? node.Out : node.In);
		Vector2f& other = (isOut ? node.In : node.Out);
		moved = handle;
		if (node.Kind == TerrainNodeKind::Symmetric) {
			other = -handle;
		} else if (node.Kind == TerrainNodeKind::Smooth) {
			float length = handle.Length();
			if (length > 0.0f) {
				other = handle * (-other.Length() / length);
			}
		}
	}

	void BezierPath::SetNodeKind(SmallVectorImpl<TerrainNode>& nodes, bool closed, std::int32_t index, TerrainNodeKind kind)
	{
		std::int32_t count = std::int32_t(nodes.size());
		if (index < 0 || index >= count) {
			return;
		}
		TerrainNode& node = nodes[std::size_t(index)];
		node.Kind = kind;
		if (kind == TerrainNodeKind::Corner) {
			node.In = node.Out = Vector2f(0.0f, 0.0f);
			return;
		}
		// An end of an open line has only one neighbor, and a handle only to that side
		bool hasPrevious = (closed || index > 0), hasNext = (closed || index < count - 1);
		Vector2f previous = (hasPrevious ? nodes[std::size_t((index + count - 1) % count)].Pos : node.Pos);
		Vector2f next = (hasNext ? nodes[std::size_t((index + 1) % count)].Pos : node.Pos);
		Vector2f direction = next - previous;
		float length = direction.Length();
		if (length <= 0.0f) {
			return;
		}
		if (node.In != Vector2f(0.0f, 0.0f) && node.Out != Vector2f(0.0f, 0.0f)) {
			// It keeps the direction it had, as far as both handles agree about it
			Vector2f along = node.Out * (1.0f / node.Out.Length()) - node.In * (1.0f / node.In.Length());
			if (along.Length() > 0.01f) {
				direction = along;
				length = along.Length();
			}
		}
		direction = direction * (1.0f / length);
		float before = (previous - node.Pos).Length() / 3.0f, after = (next - node.Pos).Length() / 3.0f;
		if (kind == TerrainNodeKind::Symmetric && hasPrevious && hasNext) {
			before = after = std::min(before, after);
		}
		node.In = (hasPrevious ? direction * -before : Vector2f(0.0f, 0.0f));
		node.Out = (hasNext ? direction * after : Vector2f(0.0f, 0.0f));
	}

	void BezierPath::BendEdge(SmallVectorImpl<TerrainNode>& nodes, std::int32_t edge, float t, Vector2f position)
	{
		TerrainNode& from = nodes[std::size_t(edge)];
		TerrainNode& to = GetEdgeEndOf(nodes, edge);
		if (IsStraight(from, to)) {
			// The same line with handles, so the curve starts as it is
			Vector2f third = (to.Pos - from.Pos) * (1.0f / 3.0f);
			from.Out = third;
			to.In = -third;
			from.Kind = to.Kind = TerrainNodeKind::Corner;
		}
		// Near the ends mostly the handle there moves, the farther from both the more both do
		t = std::clamp(t, 0.05f, 0.95f);
		float u = 1.0f - t, weight;
		if (t <= 1.0f / 6.0f) {
			weight = 0.0f;
		} else if (t <= 0.5f) {
			weight = std::pow((6.0f * t - 1.0f) * 0.5f, 3.0f) * 0.5f;
		} else if (t <= 5.0f / 6.0f) {
			weight = (1.0f - std::pow((6.0f * u - 1.0f) * 0.5f, 3.0f)) * 0.5f + 0.5f;
		} else {
			weight = 1.0f;
		}
		Vector2f delta = position - GetPoint(from, to, t);
		SetHandle(from, true, from.Out + delta * ((1.0f - weight) / (3.0f * t * u * u)));
		SetHandle(to, false, to.In + delta * (weight / (3.0f * t * t * u)));
	}

	float BezierPath::GetTurn(ArrayView<const TerrainNode> nodes, bool closed, std::int32_t index)
	{
		std::int32_t count = std::int32_t(nodes.size());
		if (index < 0 || index >= count || count < 3 || (!closed && (index == 0 || index == count - 1))) {
			return 0.0f;
		}
		const TerrainNode& node = nodes[std::size_t(index)];
		Vector2f before = GetDirection(nodes[std::size_t((index + count - 1) % count)], node, true);
		Vector2f after = GetDirection(node, nodes[std::size_t((index + 1) % count)], false);
		return std::acos(std::clamp(Vector2f::Dot(before, after), -1.0f, 1.0f));
	}

	float BezierPath::GetMaxRounding(ArrayView<const TerrainNode> nodes, bool closed, std::int32_t index)
	{
		// Neither where it goes on nearly straight, nor where it turns right back
		constexpr float MinTurn = 0.05f, MaxTurn = 3.05f;
		float turn = GetTurn(nodes, closed, index);
		if (turn < MinTurn || turn > MaxTurn) {
			return 0.0f;
		}
		std::int32_t count = std::int32_t(nodes.size());
		const TerrainNode& node = nodes[std::size_t(index)];
		float t;
		float before = MeasureEdge(nodes[std::size_t((index + count - 1) % count)], node, 0.0f, t);
		float after = MeasureEdge(node, nodes[std::size_t((index + 1) % count)], 0.0f, t);
		// The nodes at the other ends of the edges stay
		return std::max(std::min(before, after) - 1.0f, 0.0f);
	}

	bool BezierPath::RoundCorner(SmallVectorImpl<TerrainNode>& nodes, bool closed, std::int32_t index, float distance)
	{
		ArrayView<const TerrainNode> view(nodes.data(), nodes.size());
		distance = std::min(distance, GetMaxRounding(view, closed, index));
		if (distance < 1.0f) {
			return false;
		}
		std::int32_t count = std::int32_t(nodes.size());
		std::int32_t previous = (index + count - 1) % count;
		float startT, endT, length;
		{
			const TerrainNode& from = nodes[std::size_t(previous)];
			const TerrainNode& corner = nodes[std::size_t(index)];
			length = MeasureEdge(from, corner, 0.0f, startT);
			MeasureEdge(from, corner, length - distance, startT);
			MeasureEdge(corner, nodes[std::size_t((index + 1) % count)], distance, endT);
		}
		// Both edges are cut where the arc starts and ends, the edge before the first corner is the last one, so it moves
		std::int32_t end = InsertNode(nodes, index, endT);
		std::int32_t start = InsertNode(nodes, previous + (previous > index ? 1 : 0), startT);
		std::int32_t corner = (start <= index ? index + 1 : index);
		end += (start <= end ? 1 : 0);
		TerrainNode& from = nodes[std::size_t(start)];
		TerrainNode& to = nodes[std::size_t(end)];
		Vector2f direction = GetDirection(from, nodes[std::size_t(corner)], false), endDirection = GetDirection(nodes[std::size_t(corner)], to, true);
		// It's not exactly the turn of the corner if the edges are curved
		float turn = std::acos(std::clamp(Vector2f::Dot(direction, endDirection), -1.0f, 1.0f));
		float chord = (to.Pos - from.Pos).Length();
		// Of an arc of a circle over the chord, a third of it if there's hardly any turn
		float handle = (turn > 0.01f ? chord * (4.0f / 3.0f) * std::tan(turn * 0.25f) / (2.0f * std::sin(turn * 0.5f)) : chord / 3.0f);
		from.Out = direction * handle;
		to.In = endDirection * -handle;
		from.Kind = to.Kind = TerrainNodeKind::Smooth;
		nodes.erase(nodes.begin() + corner);
		return true;
	}
}

#endif
