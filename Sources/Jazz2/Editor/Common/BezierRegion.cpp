#include "BezierRegion.h"

#if defined(WITH_EDITOR)

#include <algorithm>
#include <cmath>

namespace Jazz2::Editor
{
	using BezierRegion::Outline;

	namespace
	{
		// Points closer than this are the same one, in pixels, and outlines closer than this all along are the same line
		constexpr float SamePoint = 0.25f;
		constexpr float SameLine = 0.5f;
		// Something smaller isn't kept, in square pixels
		constexpr float MinArea = 4.0f;

		float Cross(Vector2f a, Vector2f b)
		{
			return a.X * b.Y - a.Y * b.X;
		}

		bool IsNear(Vector2f a, Vector2f b, float distance)
		{
			return ((a - b).SqrLength() <= distance * distance);
		}

		float GetArea(ArrayView<const BezierPath::Point> points)
		{
			float area = 0.0f;
			for (std::size_t i = 0; i + 1 < points.size(); i++) {
				// Relative to the first one, so it's exact far from the origin too
				area += Cross(points[i].Pos - points[0].Pos, points[i + 1].Pos - points[0].Pos);
			}
			return area * 0.5f;
		}

		float GetArea(const Outline& nodes)
		{
			SmallVector<BezierPath::Point, 0> points;
			BezierPath::Sample(nodes, true, points);
			return GetArea(points);
		}

		void Reverse(Outline& nodes)
		{
			std::reverse(nodes.begin(), nodes.end());
			TerrainEdgeStyle first = (nodes.empty() ? TerrainEdgeStyle::Auto : nodes[0].Style);
			for (std::size_t i = 0; i < nodes.size(); i++) {
				std::swap(nodes[i].In, nodes[i].Out);
				// A style is of the edge that starts at the node, that one ends there now
				nodes[i].Style = (i + 1 < nodes.size() ? nodes[i + 1].Style : first);
			}
		}

		Vector2f GetDerivative(const TerrainNode& from, const TerrainNode& to, float t)
		{
			if (BezierPath::IsStraight(from, to)) {
				return to.Pos - from.Pos;
			}
			float u = 1.0f - t;
			Vector2f p1 = from.Pos + from.Out, p2 = to.Pos + to.In;
			return (p1 - from.Pos) * (3.0f * u * u) + (p2 - p1) * (6.0f * u * t) + (to.Pos - p2) * (3.0f * t * t);
		}

		float GetDistance(ArrayView<const BezierPath::Point> points, Vector2f position)
		{
			float best = 1e30f;
			for (std::size_t i = 0; i + 1 < points.size(); i++) {
				Vector2f ab = points[i + 1].Pos - points[i].Pos;
				float length = ab.SqrLength();
				float along = (length > 0.0f ? std::clamp(Vector2f::Dot(position - points[i].Pos, ab) / length, 0.0f, 1.0f) : 0.0f);
				best = std::min(best, (points[i].Pos + ab * along - position).SqrLength());
			}
			return std::sqrt(best);
		}

		// Two outlines meet there, a position on both of them
		struct Meeting
		{
			std::int32_t Rings[2];
			std::int32_t Edges[2];
			float T[2];
			Vector2f Pos;
		};

		struct Ring
		{
			Outline Nodes;
			SmallVector<BezierPath::Point, 0> Points;
			// Which of the places where the outlines meet a node is, -1 for none
			SmallVector<std::int32_t, 0> Places;
		};

		// An area, the outline around it first, then those of its holes, which go the other way around
		struct Side
		{
			SmallVector<Ring, 0> Rings;

			bool Contains(Vector2f position) const {
				bool isInside = false;
				for (const Ring& ring : Rings) {
					isInside ^= BezierPath::Contains(ring.Points, position);
				}
				return isInside;
			}
			float GetDistance(Vector2f position) const {
				float best = 1e30f;
				for (const Ring& ring : Rings) {
					best = std::min(best, Editor::GetDistance(ring.Points, position));
				}
				return best;
			}
		};

		// An edge that leads to a hole or back
		bool IsBridge(const TerrainNode& from, const TerrainNode& to)
		{
			return (from.Style == TerrainEdgeStyle::None && BezierPath::IsStraight(from, to));
		}

		// The edge that leads back where another one leads to a hole, or the other way around, -1 if it isn't such an edge
		std::int32_t FindWayBack(ArrayView<const TerrainNode> nodes, std::int32_t edge)
		{
			auto next = [&nodes](std::int32_t i) { return (i + 1 < std::int32_t(nodes.size()) ? i + 1 : 0); };
			if (!IsBridge(nodes[std::size_t(edge)], nodes[std::size_t(next(edge))])) {
				return -1;
			}
			for (std::int32_t i = 0; i < std::int32_t(nodes.size()); i++) {
				if (i != edge && IsBridge(nodes[std::size_t(i)], nodes[std::size_t(next(i))]) &&
					IsNear(nodes[std::size_t(edge)].Pos, nodes[std::size_t(next(i))].Pos, SamePoint) && IsNear(nodes[std::size_t(next(edge))].Pos, nodes[std::size_t(i)].Pos, SamePoint)) {
					return i;
				}
			}
			return -1;
		}

		// Takes holes out of an outline, the edges there and back go away
		void SplitRings(Outline&& nodes, SmallVectorImpl<Outline>& rings)
		{
			std::size_t count = nodes.size();
			for (std::size_t i = 0; i + 1 < count; i++) {
				if (!IsBridge(nodes[i], nodes[i + 1])) {
					continue;
				}
				for (std::size_t j = i + 2; j < count; j++) {
					std::size_t end = (j + 1 < count ? j + 1 : 0);
					if (!IsBridge(nodes[j], nodes[end]) || !IsNear(nodes[i].Pos, nodes[end].Pos, SamePoint) || !IsNear(nodes[i + 1].Pos, nodes[j].Pos, SamePoint)) {
						continue;
					}
					Outline inner, outer;
					inner.append(nodes.begin() + i + 1, nodes.begin() + j);
					inner[0].In = nodes[j].In;
					if (end > 0) {
						outer.append(nodes.begin(), nodes.begin() + i);
						outer.append(nodes.begin() + end, nodes.end());
						outer[i].In = nodes[i].In;
					} else {
						// The one it ends at is the first one
						outer.append(nodes.begin(), nodes.begin() + i);
						if (outer.empty()) {
							outer.push_back(nodes[0]);
						}
						outer[0].In = nodes[i].In;
					}
					SplitRings(Death::move(inner), rings);
					SplitRings(Death::move(outer), rings);
					return;
				}
			}
			if (nodes.size() >= 2) {
				rings.push_back(Death::move(nodes));
			}
		}

		// Connects two outlines along the edges between which a hole was connected, `false` if they have none
		bool ConnectBridge(Outline& first, const Outline& second)
		{
			for (std::size_t i = 0; i < first.size(); i++) {
				std::size_t nextI = (i + 1 < first.size() ? i + 1 : 0);
				if (!IsBridge(first[i], first[nextI])) {
					continue;
				}
				for (std::size_t j = 0; j < second.size(); j++) {
					std::size_t nextJ = (j + 1 < second.size() ? j + 1 : 0);
					if (!IsBridge(second[j], second[nextJ]) || !IsNear(first[i].Pos, second[nextJ].Pos, SamePoint) || !IsNear(first[nextI].Pos, second[j].Pos, SamePoint)) {
						continue;
					}
					// All around the second one in place of the edge
					Outline added;
					for (std::size_t k = 0; k < second.size(); k++) {
						added.push_back(second[(nextJ + k) % second.size()]);
					}
					added.front().In = first[i].In;
					added.back().Out = first[nextI].Out;
					added.back().Style = first[nextI].Style;
					added.front().Kind = added.back().Kind = TerrainNodeKind::Corner;
					if (nextI > 0) {
						first.erase(first.begin() + nextI);
						first.erase(first.begin() + i);
						first.insert(first.begin() + i, added.begin(), added.end());
					} else {
						first.erase(first.begin() + i);
						first.erase(first.begin());
						first.append(added.begin(), added.end());
					}
					return true;
				}
			}
			return false;
		}

		// Where on its edge a position between a point of an outline and the next one is
		float GetT(const SmallVector<BezierPath::Point, 0>& points, std::size_t index, float along)
		{
			float end = (points[index + 1].Edge == points[index].Edge ? points[index + 1].T : 1.0f);
			return points[index].T + (end - points[index].T) * along;
		}

		void FindCrossings(const Ring& ringA, std::int32_t indexA, const Ring& ringB, std::int32_t indexB, std::size_t nodeCount, SmallVectorImpl<Meeting>& meetings)
		{
			const SmallVector<BezierPath::Point, 0>& a = ringA.Points;
			const SmallVector<BezierPath::Point, 0>& b = ringB.Points;
			for (std::size_t i = 0; i + 1 < a.size(); i++) {
				Vector2f a1 = a[i].Pos, a2 = a[i + 1].Pos;
				for (std::size_t j = 0; j + 1 < b.size(); j++) {
					Vector2f b1 = b[j].Pos, b2 = b[j + 1].Pos;
					if (std::max(a1.X, a2.X) < std::min(b1.X, b2.X) || std::max(b1.X, b2.X) < std::min(a1.X, a2.X) ||
						std::max(a1.Y, a2.Y) < std::min(b1.Y, b2.Y) || std::max(b1.Y, b2.Y) < std::min(a1.Y, a2.Y)) {
						continue;
					}
					float cross = Cross(a2 - a1, b2 - b1);
					if (std::abs(cross) < 1e-6f) {
						continue;
					}
					float u = Cross(b1 - a1, b2 - b1) / cross, v = Cross(b1 - a1, a2 - a1) / cross;
					if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
						continue;
					}
					// On the curves themselves, not on the straight pieces they're taken as
					Meeting meeting;
					meeting.Rings[0] = indexA;
					meeting.Rings[1] = indexB;
					meeting.Edges[0] = a[i].Edge;
					meeting.Edges[1] = b[j].Edge;
					float ta = GetT(a, i, u), tb = GetT(b, j, v);
					const TerrainNode& fromA = ringA.Nodes[std::size_t(meeting.Edges[0])];
					const TerrainNode& toA = BezierPath::GetEdgeEnd(ringA.Nodes, meeting.Edges[0]);
					const TerrainNode& fromB = ringB.Nodes[std::size_t(meeting.Edges[1])];
					const TerrainNode& toB = BezierPath::GetEdgeEnd(ringB.Nodes, meeting.Edges[1]);
					for (std::int32_t step = 0; step < 4; step++) {
						Vector2f difference = BezierPath::GetPoint(fromB, toB, tb) - BezierPath::GetPoint(fromA, toA, ta);
						Vector2f da = GetDerivative(fromA, toA, ta), db = GetDerivative(fromB, toB, tb);
						float determinant = Cross(da, db);
						if (std::abs(determinant) < 1e-3f) {
							break;
						}
						ta = std::clamp(ta + Cross(difference, db) / determinant, 0.0f, 1.0f);
						tb = std::clamp(tb + Cross(difference, da) / determinant, 0.0f, 1.0f);
					}
					Vector2f onA = BezierPath::GetPoint(fromA, toA, ta), onB = BezierPath::GetPoint(fromB, toB, tb);
					if (!IsNear(onA, onB, SamePoint)) {
						continue;
					}
					meeting.T[0] = ta;
					meeting.T[1] = tb;
					meeting.Pos = (onA + onB) * 0.5f;
					bool isKnown = false;
					for (std::size_t k = 0; k < meetings.size() && !isKnown; k++) {
						isKnown = (meetings[k].Rings[0] == indexA && meetings[k].Rings[1] == indexB && IsNear(meetings[k].Pos, meeting.Pos, k < nodeCount ? SameLine : SamePoint));
					}
					if (!isKnown) {
						meetings.push_back(meeting);
					}
				}
			}
		}

		void FindMeetings(const Side (&sides)[2], SmallVectorImpl<Meeting>& meetings)
		{
			// Nodes on the other outline first, along edges that are the same line nothing crosses
			for (std::int32_t i = 0; i < 2; i++) {
				for (std::int32_t ring = 0; ring < std::int32_t(sides[i].Rings.size()); ring++) {
					const Outline& nodes = sides[i].Rings[std::size_t(ring)].Nodes;
					for (std::int32_t other = 0; other < std::int32_t(sides[1 - i].Rings.size()); other++) {
						for (std::int32_t j = 0; j < std::int32_t(nodes.size()); j++) {
							Meeting meeting;
							meeting.Pos = nodes[std::size_t(j)].Pos;
							meeting.Rings[i] = ring;
							meeting.Edges[i] = j;
							meeting.T[i] = 0.0f;
							meeting.Rings[1 - i] = other;
							float distance = BezierPath::FindNearest(sides[1 - i].Rings[std::size_t(other)].Nodes, true, meeting.Pos, meeting.Edges[1 - i], meeting.T[1 - i]);
							if (distance >= 0.0f && distance <= SamePoint) {
								meetings.push_back(meeting);
							}
						}
					}
				}
			}
			std::size_t nodeCount = meetings.size();
			for (std::int32_t ringA = 0; ringA < std::int32_t(sides[0].Rings.size()); ringA++) {
				for (std::int32_t ringB = 0; ringB < std::int32_t(sides[1].Rings.size()); ringB++) {
					FindCrossings(sides[0].Rings[std::size_t(ringA)], ringA, sides[1].Rings[std::size_t(ringB)], ringB, nodeCount, meetings);
				}
			}
		}

		// Adds nodes where the outlines meet, places closer than that are a single one
		void SplitSides(Side (&sides)[2], const SmallVectorImpl<Meeting>& meetings, SmallVectorImpl<Vector2f>& places)
		{
			struct Split
			{
				std::int32_t Edge;
				float T;
				std::int32_t Place;
			};
			SmallVector<std::int32_t, 0> placeOf;
			for (const Meeting& meeting : meetings) {
				std::int32_t place = 0;
				while (place < std::int32_t(places.size()) && !IsNear(places[std::size_t(place)], meeting.Pos, SamePoint * 2.0f)) {
					place++;
				}
				if (place == std::int32_t(places.size())) {
					places.push_back(meeting.Pos);
				}
				placeOf.push_back(place);
			}
			for (std::int32_t i = 0; i < 2; i++) {
				for (std::int32_t index = 0; index < std::int32_t(sides[i].Rings.size()); index++) {
					Ring& ring = sides[i].Rings[std::size_t(index)];
					ring.Places.clear();
					ring.Places.resize(ring.Nodes.size(), -1);
					SmallVector<Split, 0> splits;
					for (std::size_t j = 0; j < meetings.size(); j++) {
						const Meeting& meeting = meetings[j];
						if (meeting.Rings[i] != index) {
							continue;
						}
						std::int32_t edge = meeting.Edges[i], next = (edge + 1 < std::int32_t(ring.Nodes.size()) ? edge + 1 : 0);
						// At a node that's there already
						if (IsNear(ring.Nodes[std::size_t(edge)].Pos, meeting.Pos, SamePoint * 2.0f)) {
							ring.Places[std::size_t(edge)] = placeOf[j];
						} else if (IsNear(ring.Nodes[std::size_t(next)].Pos, meeting.Pos, SamePoint * 2.0f)) {
							ring.Places[std::size_t(next)] = placeOf[j];
						} else {
							splits.push_back(Split{ edge, meeting.T[i], placeOf[j] });
						}
					}
					// From the last one, so the indices of those before stay
					std::sort(splits.begin(), splits.end(), [](const Split& a, const Split& b) { return (a.Edge != b.Edge ? a.Edge > b.Edge : a.T > b.T); });
					float end = 1.0f;
					for (std::size_t j = 0; j < splits.size(); j++) {
						const Split& split = splits[j];
						if (j == 0 || splits[j - 1].Edge != split.Edge) {
							end = 1.0f;
						} else if (splits[j - 1].Place == split.Place) {
							continue;
						}
						std::int32_t added = BezierPath::InsertNode(ring.Nodes, split.Edge, end > 0.0f ? split.T / end : 0.0f);
						ring.Places.insert(ring.Places.begin() + added, split.Place);
						end = split.T;
					}
					for (std::size_t j = 0; j < ring.Nodes.size(); j++) {
						if (ring.Places[j] >= 0) {
							ring.Nodes[j].Pos = places[std::size_t(ring.Places[j])];
						}
					}
				}
			}
		}

		// A part of an outline from one place where they meet to the next one, or all of it
		struct Part
		{
			Outline Nodes;
			std::int32_t From, To;
			bool IsUsed;
		};

		enum class Position
		{
			Outside,
			Inside,
			Along,
			Against
		};

		// The farthest a part is from something, and where
		template<class T>
		float GetFarthest(const Outline& part, bool isWhole, T&& getDistance, Vector2f& position)
		{
			SmallVector<BezierPath::Point, 0> points;
			BezierPath::Sample(part, isWhole, points);
			float farthest = -1.0f;
			// Between the points too, a straight edge has none
			std::size_t pieces = std::max<std::size_t>(points.size() - 1, 1);
			std::size_t between = (pieces < 8 ? 8 / pieces + 1 : 1);
			std::size_t stride = std::max<std::size_t>(pieces / 32, 1);
			for (std::size_t i = 0; i + 1 < points.size(); i += stride) {
				for (std::size_t j = 0; j < between; j++) {
					Vector2f middle = points[i].Pos + (points[i + 1].Pos - points[i].Pos) * ((float(j) + 0.5f) / float(between));
					float distance = getDistance(middle);
					if (distance > farthest) {
						farthest = distance;
						position = middle;
					}
				}
			}
			return farthest;
		}

		// Whether two parts between the same places are the same line
		bool AreSameLine(const Part& a, const Part& b)
		{
			for (bool isFirst : { true, false }) {
				SmallVector<BezierPath::Point, 0> points;
				BezierPath::Sample((isFirst ? b : a).Nodes, false, points);
				Vector2f position;
				if (GetFarthest((isFirst ? a : b).Nodes, false, [&points](Vector2f position) { return GetDistance(points, position); }, position) >= SameLine) {
					return false;
				}
			}
			return true;
		}

		void AddParts(const Ring& ring, SmallVectorImpl<Part>& parts)
		{
			std::size_t count = ring.Nodes.size();
			std::size_t first = 0;
			while (first < count && ring.Places[first] < 0) {
				first++;
			}
			if (first == count) {
				parts.push_back(Part{ ring.Nodes, -1, -1, false });
				return;
			}
			for (std::size_t done = 0; done < count; ) {
				Part part = { {}, ring.Places[(first + done) % count], -1, false };
				part.Nodes.push_back(ring.Nodes[(first + done) % count]);
				do {
					done++;
					part.Nodes.push_back(ring.Nodes[(first + done) % count]);
					part.To = ring.Places[(first + done) % count];
				} while (part.To < 0);
				parts.push_back(Death::move(part));
			}
		}

		// The parts of both outlines the result is made of
		void TakeParts(const Side (&sides)[2], const Side (&split)[2], BezierRegion::Operation operation, SmallVectorImpl<Part>& parts)
		{
			SmallVector<Part, 0> all[2];
			SmallVector<Position, 0> positions[2];
			for (std::int32_t i = 0; i < 2; i++) {
				for (const Ring& ring : split[i].Rings) {
					AddParts(ring, all[i]);
				}
				for (const Part& part : all[i]) {
					const Side& other = sides[1 - i];
					Vector2f position;
					GetFarthest(part.Nodes, part.From < 0, [&other](Vector2f position) { return other.GetDistance(position); }, position);
					positions[i].push_back(other.Contains(position) ? Position::Inside : Position::Outside);
				}
			}
			// Parts that are the same line have to be seen as that from both sides
			for (std::size_t a = 0; a < all[0].size(); a++) {
				for (std::size_t b = 0; b < all[1].size(); b++) {
					const Part& first = all[0][a];
					const Part& second = all[1][b];
					bool isSame = (first.From == second.From && first.To == second.To), isBack = (first.From == second.To && first.To == second.From);
					if (first.From < 0 || (!isSame && !isBack) || positions[1][b] == Position::Along || positions[1][b] == Position::Against || !AreSameLine(first, second)) {
						continue;
					}
					if (first.From == first.To) {
						isSame = ((GetArea(first.Nodes) > 0.0f) == (GetArea(second.Nodes) > 0.0f));
					}
					positions[0][a] = positions[1][b] = (isSame ? Position::Along : Position::Against);
					break;
				}
			}
			for (std::int32_t i = 0; i < 2; i++) {
				for (std::size_t j = 0; j < all[i].size(); j++) {
					Position position = positions[i][j];
					bool isKept, isReversed = false;
					if (operation == BezierRegion::Operation::Join) {
						// A line of both of them only once, and not at all if they're on its both sides
						isKept = (position == Position::Outside || (i == 0 && position == Position::Along));
					} else if (i == 0) {
						isKept = (position == Position::Outside || position == Position::Against);
					} else {
						isKept = isReversed = (position == Position::Inside);
					}
					if (!isKept) {
						continue;
					}
					Part& part = all[i][j];
					if (isReversed) {
						Reverse(part.Nodes);
						std::swap(part.From, part.To);
					}
					parts.push_back(Death::move(part));
				}
			}
		}

		// Direction a part goes in a little after its start, or before its end
		Vector2f GetPartDirection(const Outline& nodes, bool atEnd)
		{
			std::size_t i = (atEnd ? nodes.size() - 2 : 0);
			Vector2f point = BezierPath::GetPoint(nodes[i], nodes[i + 1], atEnd ? 0.95f : 0.05f);
			return (atEnd ? nodes[i + 1].Pos - point : point - nodes[i].Pos);
		}

		// Puts the parts together into closed outlines, `false` if some of them lead nowhere
		bool LinkParts(SmallVectorImpl<Part>& parts, SmallVectorImpl<Outline>& loops)
		{
			for (std::size_t i = 0; i < parts.size(); i++) {
				if (parts[i].IsUsed) {
					continue;
				}
				parts[i].IsUsed = true;
				if (parts[i].From < 0) {
					loops.push_back(parts[i].Nodes);
					continue;
				}
				Outline loop;
				std::size_t current = i;
				while (true) {
					const Part& part = parts[current];
					if (!loop.empty()) {
						// The end of the part before and the start of this one are the same node
						loop.back().Out = part.Nodes[0].Out;
						loop.back().Style = part.Nodes[0].Style;
						loop.back().Kind = TerrainNodeKind::Corner;
						loop.append(part.Nodes.begin() + 1, part.Nodes.end());
					} else {
						loop.append(part.Nodes.begin(), part.Nodes.end());
					}
					if (part.To == parts[i].From) {
						break;
					}
					// The one that turns to the inside the most, outlines that only touch stay apart
					Vector2f direction = GetPartDirection(part.Nodes, true);
					std::size_t next = parts.size();
					float best = -10.0f;
					for (std::size_t j = 0; j < parts.size(); j++) {
						if (parts[j].IsUsed || parts[j].From != part.To) {
							continue;
						}
						Vector2f other = GetPartDirection(parts[j].Nodes, false);
						float turn = std::atan2(Cross(direction, other), Vector2f::Dot(direction, other));
						if (turn > best) {
							best = turn;
							next = j;
						}
					}
					if (next == parts.size()) {
						return false;
					}
					parts[next].IsUsed = true;
					current = next;
				}
				// The first node is the last one too
				loop[0].In = loop.back().In;
				loop[0].Kind = TerrainNodeKind::Corner;
				loop.pop_back();
				loops.push_back(Death::move(loop));
			}
			return true;
		}

		// The edge is a straight line, even if it has handles
		bool IsLine(const TerrainNode& from, const TerrainNode& to)
		{
			Vector2f along = to.Pos - from.Pos;
			float length = along.Length();
			return (std::abs(Cross(along, from.Out)) <= 0.05f * length && std::abs(Cross(along, to.In)) <= 0.05f * length);
		}

		// An outline has three nodes at least, one between two edges is halved
		void AddThirdNode(Outline& nodes)
		{
			if (nodes.size() == 2) {
				BezierPath::InsertNode(nodes, BezierPath::IsStraight(nodes[0], nodes[1]) ? 1 : 0, 0.5f);
			}
		}

		// Nodes that aren't needed, where two are at the same place or a straight line goes on
		void Simplify(Outline& nodes)
		{
			for (std::size_t i = 0, kept = 0; kept < nodes.size() && nodes.size() > 3; ) {
				// Around until nothing changes, a node removed can make another one not needed
				i %= nodes.size();
				std::size_t next = (i + 1) % nodes.size(), previous = (i + nodes.size() - 1) % nodes.size();
				TerrainNode& node = nodes[i];
				if (IsNear(node.Pos, nodes[next].Pos, SamePoint) && BezierPath::IsStraight(node, nodes[next])) {
					nodes[next].In = node.In;
					nodes[next].Kind = TerrainNodeKind::Corner;
					nodes.erase(nodes.begin() + i);
					kept = 0;
					continue;
				}
				if (IsLine(nodes[previous], node) && IsLine(node, nodes[next])) {
					Vector2f before = node.Pos - nodes[previous].Pos, after = nodes[next].Pos - node.Pos;
					float longer = std::max(before.Length(), after.Length());
					// Either it goes straight on, or back where it came from, as what's left of an edge to a hole
					bool isStraight = (std::abs(Cross(before, after)) <= 0.05f * longer), isBack = (Vector2f::Dot(before, after) <= 0.0f);
					if (isStraight && (isBack || (node.Style == nodes[previous].Style && BezierPath::IsStraight(nodes[previous], node) && BezierPath::IsStraight(node, nodes[next])))) {
						if (isBack && after.SqrLength() > before.SqrLength()) {
							nodes[previous].Style = node.Style;
						}
						nodes[previous].Out = nodes[next].In = Vector2f(0.0f, 0.0f);
						nodes.erase(nodes.begin() + i);
						kept = 0;
						continue;
					}
				}
				i++;
				kept++;
			}
			for (std::size_t i = 0; i < nodes.size(); i++) {
				// A node on a curve that goes on smoothly can be moved as one again
				TerrainNode& node = nodes[i];
				float in = node.In.Length(), out = node.Out.Length();
				if (node.Kind == TerrainNodeKind::Corner && in > 0.0f && out > 0.0f && Vector2f::Dot(node.In, node.Out) < -0.9998f * in * out) {
					node.Kind = TerrainNodeKind::Smooth;
				}
			}
		}

		// Connects a hole with the outline around it, or with another hole that is already
		bool ConnectHole(Outline& outline, SmallVectorImpl<Outline>& holes)
		{
			SmallVector<BezierPath::Point, 0> outlinePoints, points;
			SmallVector<SmallVector<BezierPath::Point, 0>, 0> holePoints;
			BezierPath::Sample(outline, true, outlinePoints);
			for (const Outline& hole : holes) {
				BezierPath::Sample(hole, true, holePoints.emplace_back());
			}

			struct Bridge
			{
				float Length = 1e30f;
				std::size_t Hole = 0;
				std::int32_t Direction = 0;
				BezierPath::Point From = {};
				std::int32_t Edge = -1;
				float T = 0.0f;
			};
			Bridge best;
			const Vector2f directions[] = { Vector2f(0.0f, 1.0f), Vector2f(-1.0f, 0.0f), Vector2f(1.0f, 0.0f), Vector2f(0.0f, -1.0f) };
			for (std::size_t i = 0; i < holes.size(); i++) {
				for (std::int32_t direction = 0; direction < 4; direction++) {
					// From the farthest point of the hole straight to what is there first
					Vector2f ahead = directions[direction], aside(-ahead.Y, ahead.X);
					BezierPath::Point from = holePoints[i][0];
					for (const BezierPath::Point& point : holePoints[i]) {
						if (Vector2f::Dot(point.Pos, ahead) > Vector2f::Dot(from.Pos, ahead)) {
							from = point;
						}
					}
					auto findFirst = [&](const SmallVector<BezierPath::Point, 0>& line, bool isAround, std::int32_t& edge, float& t) {
						float nearest = 1e30f;
						for (std::size_t j = 0; j + 1 < line.size(); j++) {
							Vector2f a = line[j].Pos - from.Pos, b = line[j + 1].Pos - from.Pos;
							float sideA = Vector2f::Dot(a, aside), sideB = Vector2f::Dot(b, aside);
							// Of the edges to another hole and back only the one whose inside is on this side
							if ((sideA > 0.0f) == (sideB > 0.0f) || (isAround && sideA > sideB)) {
								continue;
							}
							float along = sideA / (sideA - sideB);
							float distance = Vector2f::Dot(a + (b - a) * along, ahead);
							if (distance >= 0.0f && distance < nearest) {
								nearest = distance;
								edge = line[j].Edge;
								t = line[j].T + ((line[j + 1].Edge == line[j].Edge ? line[j + 1].T : 1.0f) - line[j].T) * along;
							}
						}
						return nearest;
					};
					Bridge bridge;
					bridge.Hole = i;
					bridge.Direction = direction;
					bridge.From = from;
					bridge.Length = findFirst(outlinePoints, true, bridge.Edge, bridge.T);
					bool isFree = (bridge.Edge >= 0);
					for (std::size_t j = 0; j < holes.size() && isFree; j++) {
						std::int32_t edge;
						float t;
						isFree = (j == i || findFirst(holePoints[j], false, edge, t) > bridge.Length);
					}
					// Not up through the surface if there's another way
					float penalty = (direction == 3 ? 4.0f : 1.0f);
					bridge.Length *= penalty;
					if (isFree && bridge.Length < best.Length) {
						best = bridge;
					}
				}
			}
			if (best.Edge < 0) {
				return false;
			}

			Outline hole = Death::move(holes[best.Hole]);
			holes.erase(holes.begin() + best.Hole);
			auto addNode = [](Outline& nodes, std::int32_t edge, float t) {
				// One that's there already if it's at its place
				std::int32_t next = (edge + 1 < std::int32_t(nodes.size()) ? edge + 1 : 0);
				Vector2f position = BezierPath::GetPoint(nodes[std::size_t(edge)], nodes[std::size_t(next)], t);
				if (IsNear(nodes[std::size_t(edge)].Pos, position, SamePoint)) {
					return edge;
				}
				if (IsNear(nodes[std::size_t(next)].Pos, position, SamePoint)) {
					return next;
				}
				return BezierPath::InsertNode(nodes, edge, t);
			};
			std::int32_t start = addNode(hole, best.From.Edge, best.From.T);
			std::rotate(hole.begin(), hole.begin() + start, hole.end());
			std::int32_t wayBack = FindWayBack(outline, best.Edge);
			std::size_t count = outline.size();
			std::int32_t end = addNode(outline, best.Edge, best.T);
			if (wayBack >= 0 && outline.size() > count) {
				// In the middle of an edge to another hole, the one back has to have a node there too
				wayBack += (wayBack >= end ? 1 : 0);
				std::int32_t added = BezierPath::InsertNode(outline, wayBack, 1.0f - best.T);
				outline[std::size_t(added)].Pos = outline[std::size_t(end + (added <= end ? 1 : 0))].Pos;
				end += (added <= end ? 1 : 0);
			}

			TerrainNode outside = outline[std::size_t(end)], inside = hole[0];
			SmallVector<TerrainNode, 0> added;
			TerrainNode node = inside;
			node.In = Vector2f(0.0f, 0.0f);
			node.Kind = TerrainNodeKind::Corner;
			added.push_back(node);
			added.append(hole.begin() + 1, hole.end());
			node = inside;
			node.Out = Vector2f(0.0f, 0.0f);
			node.Kind = TerrainNodeKind::Corner;
			node.Style = TerrainEdgeStyle::None;
			added.push_back(node);
			node = outside;
			node.In = Vector2f(0.0f, 0.0f);
			node.Kind = TerrainNodeKind::Corner;
			added.push_back(node);
			outline[std::size_t(end)].Out = Vector2f(0.0f, 0.0f);
			outline[std::size_t(end)].Kind = TerrainNodeKind::Corner;
			outline[std::size_t(end)].Style = TerrainEdgeStyle::None;
			outline.insert(outline.begin() + end + 1, added.begin(), added.end());
			return true;
		}

		// Makes outlines of the parts, holes are connected with those around them, `false` if they don't fit together
		bool MakeOutlines(SmallVectorImpl<Part>& parts, SmallVectorImpl<Outline>& results)
		{
			SmallVector<Outline, 0> loops, found, holes;
			if (!LinkParts(parts, loops)) {
				return false;
			}
			for (Outline& loop : loops) {
				Simplify(loop);
				float area = GetArea(loop);
				if (std::abs(area) >= MinArea && loop.size() >= 2) {
					AddThirdNode(loop);
					(area > 0.0f ? found : holes).push_back(Death::move(loop));
				}
			}
			for (Outline& outline : found) {
				SmallVector<BezierPath::Point, 0> points;
				BezierPath::Sample(outline, true, points);
				SmallVector<Outline, 0> inside;
				for (std::size_t i = 0; i < holes.size(); ) {
					// By its point the farthest from the outline, they can touch
					Vector2f position;
					GetFarthest(holes[i], true, [&points](Vector2f position) { return GetDistance(points, position); }, position);
					if (BezierPath::Contains(points, position)) {
						inside.push_back(Death::move(holes[i]));
						holes.erase(holes.begin() + i);
					} else {
						i++;
					}
				}
				while (!inside.empty()) {
					if (!ConnectHole(outline, inside)) {
						return false;
					}
				}
				results.push_back(Death::move(outline));
			}
			return holes.empty();
		}

		// Whether the results are what they should be, at many points of the area
		bool IsRight(const Side (&sides)[2], BezierRegion::Operation operation, const SmallVectorImpl<Outline>& results)
		{
			SmallVector<SmallVector<BezierPath::Point, 0>, 0> points;
			for (const Outline& result : results) {
				BezierPath::Sample(result, true, points.emplace_back());
			}
			Rectf bounds = BezierPath::GetBounds(sides[0].Rings[0].Points);
			bounds.Union(BezierPath::GetBounds(sides[1].Rings[0].Points));
			constexpr std::int32_t Count = 28;
			for (std::int32_t y = 0; y < Count; y++) {
				for (std::int32_t x = 0; x < Count; x++) {
					Vector2f position(bounds.X + bounds.W * (float(x) + 0.37f) / float(Count), bounds.Y + bounds.H * (float(y) + 0.41f) / float(Count));
					bool isInside[2];
					bool isClose = false;
					for (std::int32_t i = 0; i < 2 && !isClose; i++) {
						isClose = (sides[i].GetDistance(position) < 2.0f);
						isInside[i] = sides[i].Contains(position);
					}
					if (isClose) {
						continue;
					}
					bool isExpected = (operation == BezierRegion::Operation::Join ? isInside[0] || isInside[1] : isInside[0] && !isInside[1]);
					std::int32_t count = 0;
					for (const SmallVector<BezierPath::Point, 0>& result : points) {
						count += (BezierPath::Contains(result, position) ? 1 : 0);
					}
					if (count != (isExpected ? 1 : 0)) {
						return false;
					}
				}
			}
			return true;
		}
	}

	float BezierRegion::GetSignedArea(ArrayView<const TerrainNode> nodes)
	{
		SmallVector<BezierPath::Point, 0> points;
		BezierPath::Sample(nodes, true, points);
		return GetArea(points);
	}

	bool BezierRegion::AreOverlapping(ArrayView<const TerrainNode> a, ArrayView<const TerrainNode> b)
	{
		SmallVector<BezierPath::Point, 0> points[2];
		BezierPath::Sample(a, true, points[0]);
		BezierPath::Sample(b, true, points[1]);
		if (points[0].size() < 3 || points[1].size() < 3) {
			return false;
		}
		Rectf boundsA = BezierPath::GetBounds(points[0]), boundsB = BezierPath::GetBounds(points[1]);
		if (boundsA.X > boundsB.X + boundsB.W || boundsB.X > boundsA.X + boundsA.W || boundsA.Y > boundsB.Y + boundsB.H || boundsB.Y > boundsA.Y + boundsA.H) {
			return false;
		}
		if (BezierPath::Contains(points[0], points[1][0].Pos) || BezierPath::Contains(points[1], points[0][0].Pos)) {
			return true;
		}
		for (std::size_t i = 0; i + 1 < points[0].size(); i++) {
			Vector2f a1 = points[0][i].Pos, a2 = points[0][i + 1].Pos;
			for (std::size_t j = 0; j + 1 < points[1].size(); j++) {
				Vector2f b1 = points[1][j].Pos, b2 = points[1][j + 1].Pos;
				if (std::max(a1.X, a2.X) + SamePoint < std::min(b1.X, b2.X) || std::max(b1.X, b2.X) + SamePoint < std::min(a1.X, a2.X) ||
					std::max(a1.Y, a2.Y) + SamePoint < std::min(b1.Y, b2.Y) || std::max(b1.Y, b2.Y) + SamePoint < std::min(a1.Y, a2.Y)) {
					continue;
				}
				// They cross, or go along each other
				float lengthA = (a2 - a1).Length(), lengthB = (b2 - b1).Length();
				float sideB1 = Cross(a2 - a1, b1 - a1), sideB2 = Cross(a2 - a1, b2 - a1), sideA1 = Cross(b2 - b1, a1 - b1), sideA2 = Cross(b2 - b1, a2 - b1);
				float nearA = SamePoint * lengthA, nearB = SamePoint * lengthB;
				if (std::min(sideB1, sideB2) <= nearA && std::max(sideB1, sideB2) >= -nearA && std::min(sideA1, sideA2) <= nearB && std::max(sideA1, sideA2) >= -nearB) {
					return true;
				}
			}
		}
		return false;
	}

	bool BezierRegion::Combine(ArrayView<const TerrainNode> a, ArrayView<const TerrainNode> b, Operation operation, SmallVectorImpl<Outline>& results)
	{
		results.clear();
		Side sides[2];
		for (std::int32_t i = 0; i < 2; i++) {
			ArrayView<const TerrainNode> nodes = (i == 0 ? a : b);
			if (nodes.size() < 3) {
				return false;
			}
			Outline outline;
			outline.append(nodes.begin(), nodes.end());
			SmallVector<Outline, 0> rings;
			SplitRings(Death::move(outline), rings);
			// Both have the inside on the same side of the outline, the one around the holes is the largest one
			SmallVector<float, 0> areas;
			std::size_t largest = 0;
			for (std::size_t j = 0; j < rings.size(); j++) {
				areas.push_back(GetArea(rings[j]));
				largest = (std::abs(areas[j]) > std::abs(areas[largest]) ? j : largest);
			}
			if (rings.empty()) {
				return false;
			}
			std::swap(rings[0], rings[largest]);
			std::swap(areas[0], areas[largest]);
			for (std::size_t j = 0; j < rings.size(); j++) {
				if ((areas[j] > 0.0f) != (j == 0)) {
					Reverse(rings[j]);
				}
				Ring& ring = sides[i].Rings.emplace_back();
				ring.Nodes = Death::move(rings[j]);
				BezierPath::Sample(ring.Nodes, true, ring.Points);
			}
		}

		SmallVector<Meeting, 0> meetings;
		SmallVector<Vector2f, 0> places;
		FindMeetings(sides, meetings);
		Side split[2] = { sides[0], sides[1] };
		SplitSides(split, meetings, places);
		SmallVector<Part, 0> parts;
		TakeParts(sides, split, operation, parts);
		if (!MakeOutlines(parts, results) || !IsRight(sides, operation, results)) {
			results.clear();
			return false;
		}
		return true;
	}

	bool BezierRegion::Slice(ArrayView<const TerrainNode> nodes, bool closed, Vector2f from, Vector2f to, SmallVectorImpl<Outline>& results)
	{
		results.clear();
		Vector2f direction = to - from;
		float length = direction.Length();
		if (nodes.size() < (closed ? 3 : 2) || length < 1.0f) {
			return false;
		}
		direction *= 1.0f / length;
		Outline outline;
		outline.append(nodes.begin(), nodes.end());
		if (closed && GetArea(outline) < 0.0f) {
			Reverse(outline);
		}
		SmallVector<BezierPath::Point, 0> points;
		BezierPath::Sample(outline, closed, points);

		// Every point is on one side of the line or on the other, so the line goes in and out by turns
		struct Crossing
		{
			std::int32_t Edge;
			float T;
			float Along;
			bool IsIn;
		};
		SmallVector<Crossing, 0> crossings;
		for (std::size_t i = 0; i + 1 < points.size(); i++) {
			float a = Cross(direction, points[i].Pos - from), b = Cross(direction, points[i + 1].Pos - from);
			if ((a > 0.0f) == (b > 0.0f)) {
				continue;
			}
			float along = a / (a - b);
			Crossing& crossing = crossings.emplace_back();
			crossing.Edge = points[i].Edge;
			crossing.T = points[i].T + ((points[i + 1].Edge == points[i].Edge ? points[i + 1].T : 1.0f) - points[i].T) * along;
			crossing.Along = Vector2f::Dot(points[i].Pos + (points[i + 1].Pos - points[i].Pos) * along - from, direction);
			crossing.IsIn = (b < a);
		}

		struct Cut
		{
			// Places among the nodes with those of the cuts added
			std::int32_t From, To;
		};
		auto addNodes = [&outline](SmallVectorImpl<Crossing>& added, SmallVectorImpl<std::int32_t>& indices) {
			// In the order of the outline, each edge from its end
			SmallVector<std::size_t, 0> order;
			for (std::size_t i = 0; i < added.size(); i++) {
				order.push_back(i);
			}
			std::sort(order.begin(), order.end(), [&added](std::size_t a, std::size_t b) {
				return (added[a].Edge != added[b].Edge ? added[a].Edge > added[b].Edge : (added[a].T != added[b].T ? added[a].T > added[b].T : a > b));
			});
			indices.resize(added.size(), -1);
			float end = 1.0f;
			for (std::size_t i = 0; i < order.size(); i++) {
				const Crossing& crossing = added[order[i]];
				if (i == 0 || added[order[i - 1]].Edge != crossing.Edge) {
					end = 1.0f;
				}
				std::int32_t index = BezierPath::InsertNode(outline, crossing.Edge, end > 0.0f ? crossing.T / end : 0.0f);
				for (std::size_t j = 0; j < i; j++) {
					indices[order[j]]++;
				}
				indices[order[i]] = index;
				end = crossing.T;
			}
		};

		if (!closed) {
			// A line falls apart where it's crossed
			SmallVector<Crossing, 0> added;
			for (const Crossing& crossing : crossings) {
				if (crossing.Along >= 0.0f && crossing.Along <= length) {
					added.push_back(crossing);
				}
			}
			SmallVector<std::int32_t, 0> indices;
			addNodes(added, indices);
			std::sort(indices.begin(), indices.end());
			std::int32_t start = 0;
			indices.push_back(std::int32_t(outline.size()) - 1);
			for (std::int32_t index : indices) {
				Outline part;
				part.append(outline.begin() + start, outline.begin() + index + 1);
				part.front().In = part.back().Out = Vector2f(0.0f, 0.0f);
				SmallVector<BezierPath::Point, 0> partPoints;
				BezierPath::Sample(part, false, partPoints);
				if (part.size() >= 2 && BezierPath::GetBounds(partPoints).W >= 2.0f) {
					results.push_back(Death::move(part));
				}
				start = index;
			}
			return (results.size() > 1);
		}

		// Out before in where two edges are at the same place, as those that lead to a hole and back
		std::sort(crossings.begin(), crossings.end(), [](const Crossing& a, const Crossing& b) {
			return (std::abs(a.Along - b.Along) > 0.01f ? a.Along < b.Along : (a.IsIn != b.IsIn ? !a.IsIn : a.Along < b.Along));
		});
		SmallVector<Crossing, 0> added;
		for (std::size_t i = 0; i + 1 < crossings.size(); i++) {
			if (crossings[i].IsIn && !crossings[i + 1].IsIn && crossings[i].Along >= -SamePoint && crossings[i + 1].Along <= length + SamePoint &&
				crossings[i + 1].Along - crossings[i].Along > 1.0f) {
				added.push_back(crossings[i]);
				added.push_back(crossings[i + 1]);
			}
		}
		if (added.empty()) {
			return false;
		}
		SmallVector<std::int32_t, 0> indices;
		addNodes(added, indices);
		// Every cut makes two outlines of the one both of its ends are on, the outlines are kept as indices of the nodes
		struct Piece
		{
			SmallVector<std::int32_t, 0> Nodes;
			// The edge that starts at a node is a cut
			SmallVector<bool, 0> IsCut;
		};
		SmallVector<Piece, 0> pieces;
		Piece& whole = pieces.emplace_back();
		for (std::int32_t i = 0; i < std::int32_t(outline.size()); i++) {
			whole.Nodes.push_back(i);
			whole.IsCut.push_back(false);
		}
		for (std::size_t i = 0; i + 1 < indices.size(); i += 2) {
			for (std::size_t j = 0; j < pieces.size(); j++) {
				Piece& piece = pieces[j];
				auto a = std::find(piece.Nodes.begin(), piece.Nodes.end(), indices[i]), b = std::find(piece.Nodes.begin(), piece.Nodes.end(), indices[i + 1]);
				if (a == piece.Nodes.end() || b == piece.Nodes.end()) {
					continue;
				}
				std::size_t first = std::size_t(std::min(a, b) - piece.Nodes.begin()), last = std::size_t(std::max(a, b) - piece.Nodes.begin());
				Piece inner, outer;
				for (std::size_t k = first; k <= last; k++) {
					inner.Nodes.push_back(piece.Nodes[k]);
					inner.IsCut.push_back(k == last || piece.IsCut[k]);
				}
				for (std::size_t k = 0; k < piece.Nodes.size(); k++) {
					if (k <= first || k >= last) {
						outer.Nodes.push_back(piece.Nodes[k]);
						outer.IsCut.push_back(k == first || piece.IsCut[k]);
					}
				}
				pieces[j] = Death::move(inner);
				pieces.push_back(Death::move(outer));
				break;
			}
		}
		for (const Piece& piece : pieces) {
			Ring ring;
			SmallVector<bool, 0> isCut;
			for (std::size_t i = 0; i < piece.Nodes.size(); i++) {
				TerrainNode node = outline[std::size_t(piece.Nodes[i])];
				if (piece.IsCut[i]) {
					node.Out = Vector2f(0.0f, 0.0f);
					node.Style = TerrainEdgeStyle::Auto;
					node.Kind = TerrainNodeKind::Corner;
				}
				if (piece.IsCut[i > 0 ? i - 1 : piece.Nodes.size() - 1]) {
					node.In = Vector2f(0.0f, 0.0f);
					node.Kind = TerrainNodeKind::Corner;
				}
				ring.Nodes.push_back(node);
				isCut.push_back(piece.IsCut[i]);
			}
			// Nothing is between a cut and an edge it goes along, as a wall of a cave
			for (std::size_t i = 0; i < ring.Nodes.size(); i++) {
				if (!isCut[i]) {
					continue;
				}
				SmallVector<std::pair<float, Vector2f>, 0> touching;
				Vector2f start = ring.Nodes[i].Pos, along = ring.Nodes[i + 1 < ring.Nodes.size() ? i + 1 : 0].Pos - start;
				for (const TerrainNode& node : ring.Nodes) {
					float t = Vector2f::Dot(node.Pos - start, along) / std::max(along.SqrLength(), 1.0f);
					if (t > 0.0f && t < 1.0f && IsNear(start + along * t, node.Pos, SamePoint) && !IsNear(start, node.Pos, SamePoint) && !IsNear(start + along, node.Pos, SamePoint)) {
						touching.push_back({ t, node.Pos });
					}
				}
				std::sort(touching.begin(), touching.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
				for (const auto& [t, position] : touching) {
					if (!IsNear(ring.Nodes[i].Pos, position, SamePoint)) {
						i++;
						ring.Nodes.insert(ring.Nodes.begin() + i, TerrainNode(position));
						isCut.insert(isCut.begin() + i, true);
					}
				}
			}
			SmallVector<Vector2f, 0> places;
			auto addPlace = [&places](Vector2f position) {
				std::size_t i = 0;
				while (i < places.size() && !IsNear(places[i], position, SamePoint * 2.0f)) {
					i++;
				}
				if (i == places.size()) {
					places.push_back(position);
				}
			};
			for (std::size_t i = 0; i < ring.Nodes.size(); i++) {
				if (isCut[i]) {
					addPlace(ring.Nodes[i].Pos);
					addPlace(ring.Nodes[i + 1 < ring.Nodes.size() ? i + 1 : 0].Pos);
				}
			}
			for (const TerrainNode& node : ring.Nodes) {
				std::int32_t place = -1;
				for (std::size_t i = 0; i < places.size() && place < 0; i++) {
					place = (IsNear(places[i], node.Pos, SamePoint * 2.0f) ? std::int32_t(i) : -1);
				}
				ring.Places.push_back(place);
			}
			SmallVector<Part, 0> parts;
			AddParts(ring, parts);
			for (std::size_t i = 0; i < parts.size(); i++) {
				for (std::size_t j = i + 1; j < parts.size() && !parts[i].IsUsed; j++) {
					if (!parts[j].IsUsed && parts[i].From >= 0 && parts[i].From == parts[j].To && parts[i].To == parts[j].From && parts[i].From != parts[i].To && AreSameLine(parts[i], parts[j])) {
						parts[i].IsUsed = parts[j].IsUsed = true;
					}
				}
			}
			if (!MakeOutlines(parts, results)) {
				results.clear();
				return false;
			}
		}
		// Pieces an edge to a hole was between are still a single one
		for (std::size_t i = 0; i < results.size(); i++) {
			for (std::size_t j = i + 1; j < results.size(); ) {
				if (ConnectBridge(results[i], results[j])) {
					results.erase(results.begin() + j);
					j = i + 1;
				} else {
					j++;
				}
			}
			Simplify(results[i]);
		}
		return (results.size() > 1);
	}

	bool BezierRegion::FromLoops(ArrayView<const Outline> loops, SmallVectorImpl<Outline>& results)
	{
		results.clear();
		SmallVector<Part, 0> parts;
		for (const Outline& loop : loops) {
			parts.push_back(Part{ loop, -1, -1, false });
		}
		if (!MakeOutlines(parts, results)) {
			results.clear();
			return false;
		}
		return true;
	}

	void BezierRegion::FitToCells(SmallVectorImpl<TerrainNode>& nodes, TerrainKind kind, const float (&edges)[TerrainMaterial::SideCount], std::int32_t index)
	{
		constexpr float CellSize = 32.0f;
		std::int32_t count = std::int32_t(nodes.size());
		if (count == 0) {
			return;
		}
		// Which way it goes around the ground, a line as if it was the top of it, or its bottom, and so the first edge of a
		// shape that isn't finished yet
		bool isClosed = (kind == TerrainKind::Closed);
		float turn = (isClosed ? (count >= 3 ? GetSignedArea(ArrayView<const TerrainNode>(nodes.data(), nodes.size())) : 0.0f) : ((nodes.back().Pos.X >= nodes.front().Pos.X) == (kind != TerrainKind::Ceiling) ? 1.0f : -1.0f));
		turn = (std::abs(turn) < 0.5f ? 1.0f : turn);
		SmallVector<bool, 0> isBridge;
		FindBridges(ArrayView<const TerrainNode>(nodes.data(), nodes.size()), isBridge);

		SmallVector<Vector2f, 0> positions;
		for (std::int32_t i = 0; i < count; i++) {
			const TerrainNode& node = nodes[std::size_t(i)];
			Vector2f& position = positions.emplace_back(node.Pos);
			if (index >= 0 && i != index) {
				continue;
			}
			float flattest = 1e30f, steepest = 1e30f, x = 0.0f, y = 0.0f;
			for (bool isOut : { false, true }) {
				std::int32_t other = i + (isOut ? 1 : -1), edge = (isOut ? i : other);
				if (!isClosed && (other < 0 || other >= count)) {
					continue;
				}
				other = (other + count) % count;
				edge = (edge + count) % count;
				if (other == i || (isClosed && isBridge[std::size_t(edge)])) {
					continue;
				}
				const TerrainNode& beside = nodes[std::size_t(other)];
				Vector2f handle = (isOut ? node.Out : node.In), direction = (handle != Vector2f(0.0f, 0.0f) ? handle : beside.Pos + (isOut ? beside.In : beside.Out) - node.Pos);
				direction = (isOut ? direction : -direction);
				float across = std::abs(direction.X), along = std::abs(direction.Y);
				if (across >= along && across > 0.0f && along < flattest * across) {
					flattest = along / across;
					bool isUp = (isClosed ? direction.X * turn > 0.0f : kind != TerrainKind::Ceiling);
					y = edges[isUp ? TerrainMaterial::Top : TerrainMaterial::Bottom];
				} else if (along > across && across < steepest * along) {
					steepest = across / along;
					x = edges[direction.Y * turn > 0.0f ? TerrainMaterial::Right : TerrainMaterial::Left];
				}
			}
			position = Vector2f(std::round((node.Pos.X - x) / CellSize) * CellSize + x, std::round((node.Pos.Y - y) / CellSize) * CellSize + y);
		}
		for (std::int32_t i = 0; i < count; i++) {
			nodes[std::size_t(i)].Pos = positions[std::size_t(i)];
		}
	}

	void BezierRegion::FindBridges(ArrayView<const TerrainNode> nodes, SmallVectorImpl<bool>& isBridge)
	{
		std::size_t count = nodes.size();
		isBridge.clear();
		isBridge.resize(count, false);
		for (std::size_t i = 0; i < count; i++) {
			std::size_t nextI = (i + 1 < count ? i + 1 : 0);
			if (isBridge[i] || !IsBridge(nodes[i], nodes[nextI])) {
				continue;
			}
			for (std::size_t j = i + 1; j < count; j++) {
				std::size_t nextJ = (j + 1 < count ? j + 1 : 0);
				if (!isBridge[j] && IsBridge(nodes[j], nodes[nextJ]) && IsNear(nodes[i].Pos, nodes[nextJ].Pos, SamePoint) && IsNear(nodes[nextI].Pos, nodes[j].Pos, SamePoint)) {
					isBridge[i] = isBridge[j] = true;
					break;
				}
			}
		}
	}

	bool BezierRegion::ChangeAround(SmallVectorImpl<TerrainNode>& nodes, std::int32_t index, Function<bool(Outline&, std::int32_t)>&& change)
	{
		Outline outline;
		outline.append(nodes.begin(), nodes.end());
		SmallVector<bool, 0> isBridge;
		FindBridges(outline, isBridge);
		if (!isBridge[std::size_t(index)] && !isBridge[std::size_t(index > 0 ? index : std::int32_t(nodes.size())) - 1]) {
			if (!change(outline, index)) {
				return false;
			}
			nodes = Death::move(outline);
			return true;
		}

		Vector2f position = nodes[std::size_t(index)].Pos;
		SmallVector<Outline, 0> rings;
		SplitRings(Death::move(outline), rings);
		bool isChanged = false;
		for (std::size_t i = 0; i < rings.size() && !isChanged; i++) {
			for (std::size_t j = 0; j < rings[i].size() && !isChanged; j++) {
				if (IsNear(rings[i][j].Pos, position, SamePoint)) {
					isChanged = change(rings[i], std::int32_t(j));
				}
			}
		}
		if (!isChanged) {
			return false;
		}
		std::size_t largest = 0;
		for (std::size_t i = 1; i < rings.size(); i++) {
			largest = (std::abs(GetArea(rings[i])) > std::abs(GetArea(rings[largest])) ? i : largest);
		}
		Outline around = Death::move(rings[largest]);
		rings.erase(rings.begin() + largest);
		// The inside on the right side, the holes the other way around
		if (GetArea(around) < 0.0f) {
			Reverse(around);
		}
		for (Outline& ring : rings) {
			if (GetArea(ring) > 0.0f) {
				Reverse(ring);
			}
		}
		while (!rings.empty()) {
			if (!ConnectHole(around, rings)) {
				return false;
			}
		}
		nodes = Death::move(around);
		return true;
	}

	void BezierRegion::CloseLine(SmallVectorImpl<TerrainNode>& nodes, Vector2f offset)
	{
		Outline back;
		back.append(nodes.begin(), nodes.end());
		Reverse(back);
		for (TerrainNode& node : back) {
			node.Pos += offset;
			node.Style = TerrainEdgeStyle::Auto;
		}
		if (!nodes.empty()) {
			nodes.front().In = nodes.back().Out = Vector2f(0.0f, 0.0f);
			nodes.back().Style = TerrainEdgeStyle::Auto;
			back.front().In = back.back().Out = Vector2f(0.0f, 0.0f);
		}
		nodes.append(back.begin(), back.end());
	}

	bool BezierRegion::OpenLine(SmallVectorImpl<TerrainNode>& nodes, bool isBottom)
	{
		Outline outline;
		outline.append(nodes.begin(), nodes.end());
		SmallVector<Outline, 0> rings;
		SplitRings(Death::move(outline), rings);
		if (rings.empty()) {
			return false;
		}
		Outline& around = *std::max_element(rings.begin(), rings.end(), [](const Outline& a, const Outline& b) { return std::abs(GetArea(a)) < std::abs(GetArea(b)); });
		// The inside is on the right side of it, so its top goes from left to right, or its bottom if it's turned around
		if ((GetArea(around) < 0.0f) != isBottom) {
			Reverse(around);
		}
		std::size_t left = 0, right = 0;
		for (std::size_t i = 1; i < around.size(); i++) {
			auto isFarther = [&around, isBottom](std::size_t a, std::size_t b, float direction) {
				float distance = (around[a].Pos.X - around[b].Pos.X) * direction;
				if (std::abs(distance) > SamePoint) {
					return (distance > 0.0f);
				}
				return (isBottom ? around[a].Pos.Y > around[b].Pos.Y : around[a].Pos.Y < around[b].Pos.Y);
			};
			left = (isFarther(i, left, -1.0f) ? i : left);
			right = (isFarther(i, right, 1.0f) ? i : right);
		}
		if (left == right) {
			return false;
		}
		nodes.clear();
		for (std::size_t i = left; ; i = (i + 1 < around.size() ? i + 1 : 0)) {
			nodes.push_back(around[i]);
			if (i == right) {
				break;
			}
		}
		nodes.front().In = nodes.back().Out = Vector2f(0.0f, 0.0f);
		nodes.back().Style = TerrainEdgeStyle::Auto;
		return true;
	}
}

#endif
