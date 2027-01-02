#include "TerrainTool.h"

#if defined(WITH_EDITOR)

#include "../Common/BezierRegion.h"
#include "../Common/ToolMath.h"
#include "../Common/TileStamp.h"
#include "../Document/Commands.h"
#include "../Input/ActionIds.h"
#include "../Smart/SmartTileModel.h"
#include "../Smart/TerrainMaterials.h"
#include "../Smart/TileShapes.h"
#include "../../UI/Windows/Menu.h"
#include "../../UI/Windows/Surface.h"
#include "../../../nCine/Base/Random.h"

#include <Core/I18n.h>

#include <algorithm>
#include <cmath>

using namespace Death::Containers::Literals;

namespace Jazz2::Editor
{
	namespace
	{
		using ToolMath::IsSolidTile;

		constexpr float TileSize = 32.0f;
		// Pixels of the screen the pointer has to move until a click is a drag, and the longest time of a double click
		constexpr float DragThreshold = 4.0f;
		constexpr float DoubleClickSeconds = 0.4f;
		// The handles of a quarter of an ellipse, as a part of its radius
		constexpr float EllipseHandle = 0.5522847f;
		// The least side of a rectangle or an ellipse, in pixels
		constexpr float MinBoxSize = 8.0f;
		// Tangent of 22.5 degrees, a way that is steeper is closer to the diagonal than to straight
		constexpr float HalfDiagonal = 0.41421356f;

		StringView GetDetailLabel(TerrainDetail detail)
		{
			switch (detail) {
				// TRANSLATORS: Choices of how exactly terrain is drawn, from the most exact one to the one that needs the fewest tiles
				default: return _x("editor", "Full");
				case TerrainDetail::High: return _x("editor", "High");
				case TerrainDetail::Medium: return _x("editor", "Medium");
				case TerrainDetail::Low: return _x("editor", "Low");
				case TerrainDetail::Lowest: return _x("editor", "Lowest");
			}
		}

		Vector2f Round(Vector2f value)
		{
			return Vector2f(std::round(value.X), std::round(value.Y));
		}

		void SamplePositions(const TerrainShape& shape, SmallVectorImpl<BezierPath::Point>& points)
		{
			BezierPath::Sample(shape.Nodes, shape.IsClosed(), points);
		}

		// Whether a position is in the ground of a shape
		bool IsInShape(const TerrainShape& shape, ArrayView<const BezierPath::Point> points, Vector2f position)
		{
			if (shape.IsClosed()) {
				return BezierPath::Contains(points, position);
			}
			float depth = float(shape.Depth) * TileSize;
			for (std::size_t i = 0; i + 1 < points.size(); i++) {
				Vector2f a = points[i].Pos, b = points[i + 1].Pos;
				if (a.X > b.X) {
					std::swap(a, b);
				}
				if (position.X < a.X || position.X >= b.X) {
					continue;
				}
				float y = a.Y + (b.Y - a.Y) * (position.X - a.X) / (b.X - a.X);
				if (shape.Kind == TerrainKind::Ceiling ? (position.Y <= y && position.Y >= y - depth) : (position.Y >= y && position.Y <= y + depth)) {
					return true;
				}
			}
			return false;
		}

		String GetKindName(TerrainKind kind)
		{
			switch (kind) {
				// TRANSLATORS: What the terrain tool lays, ground below a line, a ceiling above it, a floating band, a closed shape
				case TerrainKind::Ground: return _x("editor", "Ground");
				case TerrainKind::Ceiling: return _x("editor", "Ceiling");
				case TerrainKind::Band: return _x("editor", "Band");
				default: return _x("editor", "Shape");
			}
		}

		String GetStyleName(TerrainEdgeStyle style)
		{
			switch (style) {
				// TRANSLATORS: Graphics of an edge of terrain, chosen by its direction, or always those of the surface, of a wall, of a ceiling, or none
				case TerrainEdgeStyle::Auto: return _x("editor", "Automatic");
				case TerrainEdgeStyle::Surface: return _x("editor", "Surface");
				case TerrainEdgeStyle::Wall: return _x("editor", "Wall");
				case TerrainEdgeStyle::Ceiling: return _x("editor", "Ceiling");
				default: return _x("editor", "No Edge");
			}
		}
	}

	TerrainTool::TerrainTool(IToolHost& host)
		: EditorTool(host), _drawingSeed(0), _selectedShape(-1), _selectedNode(-1), _drag(DragKind::None), _dragMoved(false), _dragRemoves(false), _hasErased(false), _isStrokeChanged(false), _hasLastClick(false),
			_builderRevision(0), _builderGeneration(0), _workerRevision(0), _workerGeneration(0), _isWorkerOutdated(false), _previewPending(false), _previewLayer(-1), _newTileCount(0), _isNewTileCountKnown(false),
			_hoverKnown(false), _options(std::make_shared<Options>())
	{
	}

	TerrainTool::~TerrainTool()
	{
	}

	EditorToolType TerrainTool::GetType() const
	{
		return EditorToolType::Ground;
	}

	void TerrainTool::OnActivate()
	{
		// Learning the tile set takes a while, it starts right away
		_host.GetSmartTiles();
		_previewPending = !_drawing.empty();
	}

	void TerrainTool::OnDeactivate()
	{
		// What is being drawn stays, the view can be moved by another tool for a while, but the release of a drag goes to
		// the other tool
		ClearPreview();
		_previewPending = false;
		_drag = DragKind::None;
	}

	bool TerrainTool::HasPointerCapture() const
	{
		return (_drag != DragKind::None);
	}

	bool TerrainTool::StepBack()
	{
		if (_drawing.empty()) {
			return false;
		}
		// The node added last goes away
		_drawing.pop_back();
		_drag = DragKind::None;
		ClearPreview();
		_previewPending = !_drawing.empty();
		return true;
	}

	bool TerrainTool::IsBusy() const
	{
		return (!_drawing.empty() || _drag != DragKind::None);
	}

	bool TerrainTool::HasEnoughPoints() const
	{
		return (_drawing.size() >= std::size_t(_options->Kind == TerrainKind::Closed ? 3 : 2));
	}

	void TerrainTool::Cancel()
	{
		ClearPreview();
		_previewPending = false;
		_drawing.clear();
		_drag = DragKind::None;
	}

	TerrainBuilder& TerrainTool::GetBuilder()
	{
		std::uint32_t revision = _host.GetRevision(), generation = _host.GetTileSetGeneration();
		if (_builder == nullptr || _builderRevision != revision || _builderGeneration != generation) {
			_builderRevision = revision;
			_builderGeneration = generation;
			IToolHost* host = &_host;
			_builder = std::make_unique<TerrainBuilder>(_host.GetDocument(), [host](StringView name) { return host->GetTileSetData(name); },
				&_host.GetSmartTiles(), &_host.GetTileShapes());
		}
		return *_builder;
	}

	Vector2f TerrainTool::GetPosition(const ToolPointer& pointer) const
	{
		// In pixels of the layer, so the shapes stay with it
		LayerView view = _host.GetLayerView(_host.GetCurrentLayer());
		Vector2f position = pointer.World - view.Origin;
		if ((pointer.Modifiers & KeyMod::Ctrl) != 0) {
			return Round(position * (1.0f / TileSize)) * TileSize;
		}
		return Round(position);
	}

	Vector2f TerrainTool::SnapDirection(Vector2f from, Vector2f position, bool toTiles)
	{
		Vector2f offset = position - from;
		float x = std::abs(offset.X), y = std::abs(offset.Y), step = (toTiles ? TileSize : 1.0f);
		if (y <= x * HalfDiagonal) {
			y = 0.0f;
		} else if (x <= y * HalfDiagonal) {
			x = 0.0f;
		} else {
			x = y = (x + y) * 0.5f;
		}
		x = std::round(x / step) * step;
		y = std::round(y / step) * step;
		return from + Vector2f(offset.X < 0.0f ? -x : x, offset.Y < 0.0f ? -y : y);
	}

	Vector2f TerrainTool::SnapPoint(ArrayView<const Vector2f> beside, const ToolPointer& pointer) const
	{
		LayerView view = _host.GetLayerView(_host.GetCurrentLayer());
		Vector2f position = pointer.World - view.Origin;
		bool toTiles = (_options->IsFitting || (pointer.Modifiers & KeyMod::Ctrl) != 0);
		Vector2f best = SnapDirection(beside[0], position, toTiles);
		if (beside.size() < 2) {
			return best;
		}
		Vector2f other = SnapDirection(beside[1], position, toTiles);
		if ((other - position).SqrLength() < (best - position).SqrLength()) {
			best = other;
		}
		// Where a way from one of them crosses a way from the other one, from a little farther
		const Vector2f directions[] = { Vector2f(1.0f, 0.0f), Vector2f(0.0f, 1.0f), Vector2f(1.0f, 1.0f), Vector2f(1.0f, -1.0f) };
		auto cross = [](Vector2f a, Vector2f b) { return a.X * b.Y - a.Y * b.X; };
		float reach = GetReach() * 2.0f / view.Scale, bestDistance = reach * reach;
		for (const Vector2f& a : directions) {
			for (const Vector2f& b : directions) {
				float between = cross(a, b);
				if (std::abs(between) < 0.5f) {
					continue;
				}
				Vector2f crossing = Round(beside[0] + a * (cross(beside[1] - beside[0], b) / between));
				float distance = (crossing - position).SqrLength();
				bool isApart = ((crossing - beside[0]).SqrLength() > 1.0f && (crossing - beside[1]).SqrLength() > 1.0f);
				if (isApart && distance < bestDistance && (!toTiles || Round(crossing * (1.0f / TileSize)) * TileSize == crossing)) {
					bestDistance = distance;
					best = crossing;
				}
			}
		}
		return best;
	}

	std::int32_t TerrainTool::GetPointsBeside(Vector2f (&beside)[2])
	{
		if (!_drawing.empty()) {
			beside[0] = _drawing.back().Pos;
			if (_options->Kind != TerrainKind::Closed || _drawing.size() < 2) {
				return 1;
			}
			// The first one too, it's the next one once the shape is finished
			beside[1] = _drawing[0].Pos;
			return 2;
		}
		const SmallVectorImpl<TerrainShape>& shapes = GetBuilder().GetTerrain().Shapes;
		if (_drag != DragKind::Node || _dragHit.Shape < 0 || _dragHit.Shape >= std::int32_t(shapes.size())) {
			return 0;
		}
		const TerrainShape& shape = shapes[_dragHit.Shape];
		std::int32_t size = std::int32_t(shape.Nodes.size()), count = 0;
		SmallVector<bool, 0> isBridge;
		BezierRegion::FindBridges(shape.Nodes, isBridge);
		for (std::int32_t offset : { -1, 1 }) {
			std::int32_t other = _dragHit.Node + offset, edge = (offset < 0 ? other : _dragHit.Node);
			if (!shape.IsClosed() && (other < 0 || other >= size)) {
				continue;
			}
			if (!shape.IsClosed() || !isBridge[std::size_t((edge + size) % size)]) {
				beside[count++] = shape.Nodes[std::size_t((other + size) % size)].Pos;
			}
		}
		return count;
	}

	void TerrainTool::GetTileEdges(ArrayView<const TerrainNode> outline, float (&edges)[TerrainMaterial::SideCount])
	{
		std::fill(std::begin(edges), std::end(edges), 0.0f);
		const TerrainData& terrain = GetBuilder().GetTerrain();
		TerrainMaterial found;
		const TerrainMaterial* material = nullptr;
		bool isDragged = ((_drag == DragKind::Node || _drag == DragKind::Shape) && _dragHit.Shape >= 0 && _dragHit.Shape < std::int32_t(terrain.Shapes.size()));
		bool isCut = (!isDragged && _options->IsCutting);
		if (isDragged && terrain.Shapes[_dragHit.Shape].Material >= 0) {
			material = &terrain.Materials[terrain.Shapes[_dragHit.Shape].Material];
		} else if (isCut && outline.size() >= 3) {
			// Of the front one of those it's cut out of
			SmallVector<TerrainNode, 0> nodes;
			for (std::size_t i = terrain.Shapes.size(); i > 0 && material == nullptr; i--) {
				const TerrainShape& shape = terrain.Shapes[i - 1];
				GetOutline(shape, nodes);
				if (shape.Layer == _host.GetCurrentLayer() && shape.Material >= 0 && BezierRegion::AreOverlapping(nodes, outline)) {
					material = &terrain.Materials[shape.Material];
				}
			}
		}
		if (material == nullptr) {
			if (!GetMaterial(found)) {
				return;
			}
			material = &found;
		}
		for (std::int32_t side = 0; side < TerrainMaterial::SideCount; side++) {
			const TerrainStrip& strip = material->Strips[side];
			float offset = (strip.IsEmpty() ? 0.0f : std::fmod(float(strip.Offset), TileSize));
			edges[side] = (side == TerrainMaterial::Top || side == TerrainMaterial::Left ? offset : -offset);
		}
		if (isCut) {
			// The ground is on the other side of them
			std::swap(edges[TerrainMaterial::Top], edges[TerrainMaterial::Bottom]);
			std::swap(edges[TerrainMaterial::Left], edges[TerrainMaterial::Right]);
		}
	}

	void TerrainTool::FitNodes(SmallVectorImpl<TerrainNode>& nodes, TerrainKind kind, std::int32_t index)
	{
		// How near the ground an end of a line goes on from is, in pixels, and how far below the surface it's looked for
		constexpr float MostBeside = 12.0f, Below = 8.0f;
		float edges[TerrainMaterial::SideCount];
		GetTileEdges(ArrayView<const TerrainNode>(nodes.data(), nodes.size()), edges);
		BezierRegion::FitToCells(nodes, kind, edges, index);
		if (kind == TerrainKind::Closed || nodes.size() < 2) {
			return;
		}
		// The ends of a line are walls, unless it goes on from something that's there
		bool isLeftFirst = (nodes.front().Pos.X <= nodes.back().Pos.X);
		for (bool isFirst : { true, false }) {
			TerrainNode& node = (isFirst ? nodes.front() : nodes.back());
			Vector2f ground;
			if ((index < 0 || index == (isFirst ? 0 : std::int32_t(nodes.size()) - 1)) &&
				!GetBuilder().FindEdge(_host.GetCurrentLayer(), node.Pos + Vector2f(0.0f, kind == TerrainKind::Ceiling ? -Below : Below), MostBeside, ground)) {
				node.Pos.X = std::round(node.Pos.X / TileSize) * TileSize + edges[isFirst == isLeftFirst ? TerrainMaterial::Left : TerrainMaterial::Right];
			}
		}
	}

	Vector2f TerrainTool::FitOffset(const TerrainShape& shape, Vector2f offset)
	{
		SmallVector<TerrainNode, 0> nodes;
		nodes.append(shape.Nodes.begin(), shape.Nodes.end());
		SmallVector<bool, 0> isBridge;
		BezierRegion::FindBridges(nodes, isBridge);
		float longest[2] = {};
		std::int32_t edges[2] = { -1, -1 };
		for (std::int32_t edge = 0; edge < shape.GetEdgeCount(); edge++) {
			const TerrainNode& from = nodes[std::size_t(edge)];
			const TerrainNode& to = BezierPath::GetEdgeEnd(nodes, edge);
			Vector2f direction = to.Pos - from.Pos;
			// One that is level tells how high it has to be, an upright one how far to the side
			std::int32_t axis = (std::abs(direction.X) < 0.5f ? 0 : (std::abs(direction.Y) < 0.5f ? 1 : -1));
			if (axis >= 0 && (!shape.IsClosed() || !isBridge[std::size_t(edge)]) && BezierPath::IsStraight(from, to) && direction.Length() > longest[axis]) {
				longest[axis] = direction.Length();
				edges[axis] = edge;
			}
		}
		for (TerrainNode& node : nodes) {
			node.Pos += offset;
		}
		SmallVector<TerrainNode, 0> moved = nodes;
		FitNodes(moved, shape.Kind);
		Vector2f fitted = Round(offset * (1.0f / TileSize)) * TileSize;
		if (edges[0] >= 0) {
			fitted.X = offset.X + moved[std::size_t(edges[0])].Pos.X - nodes[std::size_t(edges[0])].Pos.X;
		}
		if (edges[1] >= 0) {
			fitted.Y = offset.Y + moved[std::size_t(edges[1])].Pos.Y - nodes[std::size_t(edges[1])].Pos.Y;
		}
		return fitted;
	}

	void TerrainTool::GetDrawing(SmallVectorImpl<TerrainNode>& nodes, const Vector2f* next)
	{
		nodes.clear();
		nodes.append(_drawing.begin(), _drawing.end());
		if (next != nullptr) {
			nodes.emplace_back(*next);
		}
		if (_options->IsFitting && !nodes.empty()) {
			FitNodes(nodes, _options->Kind);
		}
	}

	Vector2f TerrainTool::GetPointPosition(const ToolPointer& pointer)
	{
		// Most pixels of the layer it can jump by, also if it's shown small
		constexpr float MaxReach = 12.0f;
		if ((pointer.Modifiers & KeyMod::Shift) != 0) {
			if (_drag == DragKind::Box) {
				// As wide as it's high
				Vector2f offset = GetPosition(pointer) - _dragStart;
				float side = std::max(std::abs(offset.X), std::abs(offset.Y));
				return _dragStart + Vector2f(offset.X < 0.0f ? -side : side, offset.Y < 0.0f ? -side : side);
			}
			Vector2f beside[2];
			std::int32_t count = GetPointsBeside(beside);
			if (count > 0) {
				return SnapPoint(ArrayView<const Vector2f>(beside, std::size_t(count)), pointer);
			}
		}
		Vector2f position = GetPosition(pointer), found;
		if ((pointer.Modifiers & KeyMod::Ctrl) != 0 || _options->IsCutting || _options->IsFitting) {
			return position;
		}
		std::int32_t layer = _host.GetCurrentLayer();
		float reach = std::min(GetReach() / _host.GetLayerView(layer).Scale, MaxReach);
		return (GetBuilder().FindEdge(layer, position, reach, found) ? found : position);
	}

	float TerrainTool::GetReach() const
	{
		LayerView view = _host.GetLayerView(_host.GetCurrentLayer());
		Surface* surface = _host.GetSurface();
		float reach = std::max(8.0f, 5.0f * view.Scale);
		if (surface == nullptr) {
			return reach;
		}
		// A finger covers more than the tip of a cursor, and a cursor is harder to place by a stick than by a mouse
		return (surface->TouchInput ? reach * 2.5f : (surface->ShowVirtualCursor ? reach * 1.5f : reach));
	}

	float TerrainTool::GetDragThreshold() const
	{
		// The stick can still be pushed a little while a button is pressed
		Surface* surface = _host.GetSurface();
		return (surface != nullptr && surface->ShowVirtualCursor ? DragThreshold * 2.0f * surface->GetScale() : DragThreshold);
	}

	std::int32_t TerrainTool::GetSelectedShape()
	{
		if (_selectedShape < 0) {
			return -1;
		}
		// Found by itself if it isn't where it was, as after an undo
		const SmallVectorImpl<TerrainShape>& shapes = GetBuilder().GetTerrain().Shapes;
		if (_selectedShape >= std::int32_t(shapes.size()) || shapes[_selectedShape] != _selected) {
			_selectedShape = -1;
			for (std::size_t i = 0; i < shapes.size(); i++) {
				if (shapes[i] == _selected) {
					_selectedShape = std::int32_t(i);
				}
			}
			if (_selectedShape < 0) {
				_selectedNode = -1;
			}
		}
		return _selectedShape;
	}

	void TerrainTool::Select(std::int32_t shape, std::int32_t node)
	{
		const TerrainData& terrain = GetBuilder().GetTerrain();
		_selectedShape = (shape < std::int32_t(terrain.Shapes.size()) ? shape : -1);
		_selectedNode = (_selectedShape >= 0 ? node : -1);
		if (_selectedShape >= 0) {
			_selected = terrain.Shapes[_selectedShape];
			// Its options are shown, and changed by the toolbar
			_options->Kind = _selected.Kind;
			_options->IsCutting = false;
			_options->ExistingTiles = _selected.ExistingTiles;
			_options->Depth = _selected.Depth;
			_options->Bumps = _selected.Bumps;
			_options->Decorations = _selected.Decorations;
			_options->Blend = _selected.Blend;
			_options->Detail = _selected.Detail;
			if (_selected.Material >= 0) {
				_options->Material = terrain.Materials[_selected.Material];
			}
		}
	}

	TerrainTool::Hit TerrainTool::FindHit(const LayerView& view, Vector2f screen)
	{
		Hit hit;
		const SmallVectorImpl<TerrainShape>& shapes = GetBuilder().GetTerrain().Shapes;
		std::int32_t layer = _host.GetCurrentLayer(), selected = GetSelectedShape();
		float reach = GetReach(), best = reach;
		auto toScreen = [&view](Vector2f position) { return view.WorldToScreen(position + view.Origin); };

		// Handles are seen only at the selected node and next to it, but they're over everything else
		if (selected >= 0 && _selectedNode >= 0 && shapes[selected].Layer == layer) {
			const TerrainShape& shape = shapes[selected];
			std::int32_t count = std::int32_t(shape.Nodes.size());
			for (std::int32_t offset = -1; offset <= 1; offset++) {
				std::int32_t i = _selectedNode + offset;
				if (shape.IsClosed()) {
					i = (i + count) % count;
				} else if (i < 0 || i >= count) {
					continue;
				}
				const TerrainNode& node = shape.Nodes[std::size_t(i)];
				for (bool isOut : { false, true }) {
					Vector2f handle = (isOut ? node.Out : node.In);
					if (handle == Vector2f(0.0f, 0.0f) || (offset == -1 && !isOut) || (offset == 1 && isOut)) {
						continue;
					}
					float distance = (toScreen(node.Pos + handle) - screen).Length();
					if (distance < best) {
						best = distance;
						hit.Shape = selected;
						hit.Node = i;
						hit.Handle = (isOut ? DragKind::HandleOut : DragKind::HandleIn);
					}
				}
			}
			if (hit.IsAny()) {
				return hit;
			}
		}

		// The selected shape first, then those in front
		SmallVector<std::int32_t, 0> order;
		if (selected >= 0) {
			order.push_back(selected);
		}
		for (std::int32_t i = std::int32_t(shapes.size()) - 1; i >= 0; i--) {
			if (i != selected) {
				order.push_back(i);
			}
		}
		for (std::int32_t i : order) {
			if (shapes[i].Layer != layer) {
				continue;
			}
			SmallVector<bool, 0> isBridge;
			BezierRegion::FindBridges(shapes[i].Nodes, isBridge);
			for (std::int32_t j = 0; j < std::int32_t(shapes[i].Nodes.size()); j++) {
				if (shapes[i].IsClosed() && isBridge[std::size_t(j)] && isBridge[std::size_t(j > 0 ? j : std::int32_t(shapes[i].Nodes.size())) - 1]) {
					// Only edges to holes meet there
					continue;
				}
				float distance = (toScreen(shapes[i].Nodes[j].Pos) - screen).Length();
				if (distance < best) {
					best = distance;
					hit.Shape = i;
					hit.Node = j;
				}
			}
		}
		if (hit.IsAny()) {
			return hit;
		}
		Vector2f position = view.ScreenToWorld(screen) - view.Origin;
		best = reach * 0.75f / view.Scale;
		for (std::int32_t i : order) {
			if (shapes[i].Layer != layer) {
				continue;
			}
			std::int32_t edge = -1;
			float t = 0.0f;
			float distance = BezierPath::FindNearest(shapes[i].Nodes, shapes[i].IsClosed(), position, edge, t);
			if (distance >= 0.0f && distance < best) {
				SmallVector<bool, 0> isBridge;
				BezierRegion::FindBridges(shapes[i].Nodes, isBridge);
				if (shapes[i].IsClosed() && isBridge[std::size_t(edge)]) {
					continue;
				}
				best = distance;
				hit.Shape = i;
				hit.Edge = edge;
				hit.T = t;
			}
		}
		if (hit.IsAny()) {
			return hit;
		}
		SmallVector<BezierPath::Point, 0> points;
		for (std::int32_t i : order) {
			if (shapes[i].Layer != layer) {
				continue;
			}
			SamplePositions(shapes[i], points);
			if (IsInShape(shapes[i], points, position)) {
				hit.Shape = i;
				break;
			}
		}
		return hit;
	}

	bool TerrainTool::FindMaterial(TerrainMaterial& material)
	{
		SmallVector<Vector2f, 0> positions;
		for (const TerrainNode& node : _drawing) {
			positions.push_back(node.Pos);
		}
		if (!_drawing.empty() && _drag == DragKind::None && _hoverKnown) {
			positions.push_back(_hoverPosition);
		} else if (_drag == DragKind::Box) {
			for (std::int32_t i = 0; i < 4; i++) {
				positions.push_back(Vector2f((i & 1) != 0 ? _dragPosition.X : _dragStart.X, (i & 2) != 0 ? _dragPosition.Y : _dragStart.Y));
			}
		}
		return (!positions.empty() && FindMaterial(positions, material));
	}

	bool TerrainTool::FindMaterial(ArrayView<const Vector2f> positions, TerrainMaterial& material)
	{
		std::int32_t bestCount = 0, bestSurface = 0;
		for (const TerrainMaterials::Entry& entry : _host.GetTerrainMaterials().GetEntries()) {
			// Ground is drawn over a wall behind the player all the time, so the wall has to be chosen
			std::int32_t surface = 0, count = (!entry.Material.IsEmpty() && !entry.Material.IsBackground ? GetBuilder().CountGround(_host.GetCurrentLayer(), positions, entry.Material, &surface) : 0);
			// The same ground can have more kinds of surfaces
			if (count > bestCount || (count == bestCount && count > 0 && surface > bestSurface)) {
				bestCount = count;
				bestSurface = surface;
				material = entry.Material;
			}
		}
		return (bestCount > 0);
	}

	bool TerrainTool::GetMaterial(TerrainMaterial& material)
	{
		const TerrainMaterials& materials = _host.GetTerrainMaterials();
		const TerrainMaterial& chosen = _options->Material;
		bool isAutomatic = (_options->IsAutomatic && GetSelectedShape() < 0);
		if (isAutomatic && FindMaterial(material)) {
			return true;
		}
		if (!isAutomatic && !chosen.IsEmpty()) {
			// The one chosen, as long as the tile set has it, or the level draws something with it
			const SmallVectorImpl<TerrainMaterial>& used = GetBuilder().GetTerrain().Materials;
			if (materials.Find(chosen) >= 0 || std::any_of(used.begin(), used.end(), [&chosen](const TerrainMaterial& other) { return other.HasSameGraphics(chosen); })) {
				material = chosen;
				return true;
			}
		}
		for (bool isBackground : { false, true }) {
			for (const TerrainMaterials::Entry& entry : materials.GetEntries()) {
				if (!entry.Material.IsEmpty() && entry.Material.IsBackground == isBackground) {
					material = entry.Material;
					return true;
				}
			}
		}
		return false;
	}

	std::int32_t TerrainTool::GetMaterialIndex()
	{
		TerrainMaterial material;
		return (GetMaterial(material) ? _host.GetTerrainMaterials().Find(material) : -1);
	}

	void TerrainTool::SetMaterial(const TerrainMaterial& material)
	{
		_options->Material = material;
		_options->IsAutomatic = false;
		_options->ExistingTiles = false;
		ApplyOptions(_x("editor", "Change terrain"));
	}

	std::int32_t TerrainTool::ReplaceMaterial(const TerrainMaterial& material)
	{
		return ChangeAll([&material](TerrainShape& shape, TerrainData& terrain) {
			if (shape.Material < 0 || shape.ExistingTiles || terrain.Materials[shape.Material].Name != material.Name ||
				terrain.Materials[shape.Material].HasSameGraphics(material)) {
				return false;
			}
			shape.Material = terrain.AddMaterial(material);
			return true;
		});
	}

	std::int32_t TerrainTool::SetDetailOfAll(TerrainDetail detail)
	{
		return ChangeAll([detail](TerrainShape& shape, TerrainData& terrain) {
			if (shape.ExistingTiles || shape.Detail == detail) {
				return false;
			}
			shape.Detail = detail;
			return true;
		});
	}

	std::int32_t TerrainTool::ChangeAll(Function<bool(TerrainShape&, TerrainData&)>&& change)
	{
		// Layer by layer, a step changes the tiles of one of them, all are undone at once
		std::int32_t count = 0;
		_host.BeginChanges(_x("editor", "Change terrain"));
		for (std::int32_t layer = 0; layer < std::int32_t(_host.GetDocument().Layers.size()); layer++) {
			const TerrainData& current = GetBuilder().GetTerrain();
			TerrainData terrain;
			terrain.Materials = current.Materials;
			terrain.Shapes = current.Shapes;
			std::int32_t changed = 0;
			for (TerrainShape& shape : terrain.Shapes) {
				if (shape.Layer == layer && change(shape, terrain)) {
					changed++;
				}
			}
			if (changed > 0 && Apply(terrain, layer, _x("editor", "Change terrain"))) {
				count += changed;
			}
		}
		_host.EndChanges();
		return count;
	}

	float TerrainTool::GetRounding(const TerrainShape& shape, std::int32_t node, Vector2f position)
	{
		float turn = BezierPath::GetTurn(shape.Nodes, shape.IsClosed(), node);
		float max = BezierPath::GetMaxRounding(shape.Nodes, shape.IsClosed(), node);
		if (max <= 0.0f) {
			return 0.0f;
		}
		// The nearest point of an arc of a circle is this many times closer to the corner than its ends are
		float ratio = std::tan(turn * 0.5f) / (1.0f / std::cos(turn * 0.5f) - 1.0f);
		return std::clamp((position - shape.Nodes[std::size_t(node)].Pos).Length() * ratio, 0.0f, max);
	}

	bool TerrainTool::RoundCorner(TerrainShape& shape, std::int32_t node, const Vector2f* position)
	{
		auto round = [position](TerrainShape& around, std::int32_t node) {
			if (position == nullptr) {
				return (BezierPath::GetMaxRounding(around.Nodes, around.IsClosed(), node) > 0.0f);
			}
			return BezierPath::RoundCorner(around.Nodes, around.IsClosed(), node, GetRounding(around, node, *position));
		};
		if (!shape.IsClosed()) {
			return round(shape, node);
		}
		return BezierRegion::ChangeAround(shape.Nodes, node, [&round](BezierRegion::Outline& outline, std::int32_t node) {
			TerrainShape around;
			around.Nodes = Death::move(outline);
			bool isDone = round(around, node);
			outline = Death::move(around.Nodes);
			return isDone;
		});
	}

	void TerrainTool::MakeBox(Vector2f from, Vector2f to, SmallVectorImpl<TerrainNode>& nodes)
	{
		nodes.clear();
		Vector2f min(std::min(from.X, to.X), std::min(from.Y, to.Y)), max(std::max(from.X, to.X), std::max(from.Y, to.Y));
		if (max.X - min.X < MinBoxSize || max.Y - min.Y < MinBoxSize) {
			return;
		}
		if (_options->IsFitting) {
			for (Vector2f corner : { min, Vector2f(max.X, min.Y), max, Vector2f(min.X, max.Y) }) {
				nodes.emplace_back(corner);
			}
			FitNodes(nodes, TerrainKind::Closed);
			min = nodes[0].Pos;
			max = nodes[2].Pos;
			nodes.clear();
			// A tile at least, in the direction it's dragged
			for (bool isX : { true, false }) {
				float& low = (isX ? min.X : min.Y);
				float& high = (isX ? max.X : max.Y);
				while (high - low < TileSize * 0.5f) {
					((isX ? to.X >= from.X : to.Y >= from.Y) ? high += TileSize : low -= TileSize);
				}
			}
		}
		if (_options->DrawMode == Mode::Rectangle) {
			nodes.emplace_back(min);
			nodes.emplace_back(Vector2f(max.X, min.Y));
			nodes.emplace_back(max);
			nodes.emplace_back(Vector2f(min.X, max.Y));
			return;
		}
		Vector2f center = (min + max) * 0.5f, radius = (max - min) * 0.5f;
		const Vector2f directions[] = { Vector2f(0.0f, -1.0f), Vector2f(1.0f, 0.0f), Vector2f(0.0f, 1.0f), Vector2f(-1.0f, 0.0f) };
		for (const Vector2f& direction : directions) {
			TerrainNode& node = nodes.emplace_back(center + direction * radius);
			node.Kind = TerrainNodeKind::Symmetric;
			node.Out = Vector2f(-direction.Y * radius.X, direction.X * radius.Y) * EllipseHandle;
			node.In = -node.Out;
		}
	}

	void TerrainTool::GetOutline(const TerrainShape& shape, SmallVectorImpl<TerrainNode>& nodes)
	{
		nodes.clear();
		nodes.append(shape.Nodes.begin(), shape.Nodes.end());
		if (!shape.IsClosed()) {
			BezierRegion::CloseLine(nodes, Vector2f(0.0f, float(shape.Depth) * TileSize * (shape.Kind == TerrainKind::Ceiling ? -1.0f : 1.0f)));
		}
	}

	std::int32_t TerrainTool::CutOut(TerrainData& terrain, std::int32_t layer, ArrayView<const TerrainNode> outline, std::int32_t except)
	{
		SmallVector<TerrainShape, 0> shapes;
		SmallVector<TerrainNode, 0> nodes;
		SmallVector<BezierRegion::Outline, 0> results;
		std::int32_t count = 0;
		for (std::int32_t i = 0; i < std::int32_t(terrain.Shapes.size()); i++) {
			TerrainShape& shape = terrain.Shapes[i];
			if (shape.Layer != layer || i == except) {
				shapes.push_back(shape);
				continue;
			}
			GetOutline(shape, nodes);
			if (!BezierRegion::AreOverlapping(nodes, outline)) {
				shapes.push_back(shape);
				continue;
			}
			if (!BezierRegion::Combine(nodes, outline, BezierRegion::Operation::Cut, results)) {
				return -1;
			}
			count++;
			for (const BezierRegion::Outline& result : results) {
				TerrainShape& added = shapes.emplace_back(shape);
				added.Kind = TerrainKind::Closed;
				added.Nodes = result;
			}
		}
		terrain.Shapes = Death::move(shapes);
		return count;
	}

	std::int32_t TerrainTool::Slice(TerrainData& terrain, std::int32_t layer, Vector2f from, Vector2f to)
	{
		SmallVector<TerrainShape, 0> shapes;
		SmallVector<BezierRegion::Outline, 0> results;
		std::int32_t count = 0;
		for (const TerrainShape& shape : terrain.Shapes) {
			if (shape.Layer != layer || !BezierRegion::Slice(shape.Nodes, shape.IsClosed(), from, to, results)) {
				shapes.push_back(shape);
				continue;
			}
			count++;
			for (const BezierRegion::Outline& result : results) {
				shapes.emplace_back(shape).Nodes = result;
			}
		}
		terrain.Shapes = Death::move(shapes);
		return count;
	}

	void TerrainTool::UpdateErased()
	{
		// Pieces smaller than that in square pixels are erased too, and how much wider the brush is if the outline is too tangled
		constexpr float LeastPiece = 64.0f, Wider = 0.4f;
		constexpr std::int32_t MaxTries = 3;
		if (_drag != DragKind::Erase || !_isStrokeChanged) {
			return;
		}
		_isStrokeChanged = false;
		const TerrainData& current = GetBuilder().GetTerrain();
		BezierRegion::Outline outline;
		if (!_stroke.GetOutline(outline)) {
			return;
		}
		for (std::int32_t tries = 0; tries < MaxTries; tries++) {
			BezierRegion::Outline wider = outline;
			for (std::size_t i = 0; i < wider.size() && tries > 0; i++) {
				// To the outside, which is on the left of it
				Vector2f direction = (wider[i].Out != Vector2f(0.0f, 0.0f) ? wider[i].Out : BezierPath::GetEdgeEnd(outline, std::int32_t(i)).Pos - outline[i].Pos);
				float length = direction.Length();
				wider[i].Pos += (length > 0.0f ? Vector2f(direction.Y, -direction.X) * (Wider * float(tries) / length) : Vector2f(0.0f, 0.0f));
			}
			TerrainData terrain;
			terrain.Materials = current.Materials;
			terrain.Shapes = current.Shapes;
			std::int32_t count = CutOut(terrain, _host.GetCurrentLayer(), wider, -1);
			if (count < 0) {
				continue;
			}
			_hasErased = (count > 0);
			for (std::int32_t i = std::int32_t(terrain.Shapes.size()) - 1; i >= 0; i--) {
				const TerrainShape& shape = terrain.Shapes[std::size_t(i)];
				bool isNew = (std::find(current.Shapes.begin(), current.Shapes.end(), shape) == current.Shapes.end());
				if (isNew && std::abs(BezierRegion::GetSignedArea(shape.Nodes)) < LeastPiece) {
					terrain.Shapes.erase(terrain.Shapes.begin() + i);
				}
			}
			_erased = Death::move(terrain);
			return;
		}
		// It's as it was until the brush goes on
	}

	bool TerrainTool::GetEdited(TerrainData& terrain, std::int32_t& layer, String& name)
	{
		const TerrainData& current = GetBuilder().GetTerrain();
		bool isBox = (_drag == DragKind::Box);
		if (_drag == DragKind::Slice) {
			layer = _host.GetCurrentLayer();
			terrain.Materials = current.Materials;
			terrain.Shapes = current.Shapes;
			// TRANSLATORS: Name of an undo step in the history, after shapes of terrain were sliced along a line
			name = _x("editor", "Slice terrain");
			return (_dragMoved && Slice(terrain, layer, _dragStart, _dragPosition) > 0);
		}
		if (_drag == DragKind::Erase) {
			layer = _host.GetCurrentLayer();
			terrain.Materials = _erased.Materials;
			terrain.Shapes = _erased.Shapes;
			// TRANSLATORS: Name of an undo step in the history, after terrain was erased with a brush
			name = _x("editor", "Erase terrain");
			return _hasErased;
		}
		if (!_drawing.empty() || isBox) {
			TerrainShape shape;
			shape.Layer = layer = _host.GetCurrentLayer();
			shape.Kind = (isBox ? TerrainKind::Closed : _options->Kind);
			shape.ExistingTiles = _options->ExistingTiles;
			shape.Depth = _options->Depth;
			shape.Bumps = _options->Bumps;
			shape.Decorations = _options->Decorations;
			shape.Blend = _options->Blend;
			shape.Detail = _options->Detail;
			shape.Seed = _drawingSeed;
			if (isBox) {
				MakeBox(_dragStart, _dragPosition, shape.Nodes);
			} else {
				// The next node would be where the pointer is
				bool hasNext = (_drag == DragKind::None && _hoverKnown && _previewPending && _drawing.back().Pos != _hoverPosition);
				GetDrawing(shape.Nodes, hasNext ? &_hoverPosition : nullptr);
				for (std::size_t i = shape.Nodes.size(); i > 0 && _options->IsFitting && shape.Nodes.size() > 1; i--) {
					// Two of them can be at the same place then
					std::size_t next = (i < shape.Nodes.size() ? i : 0);
					if ((next > 0 || shape.IsClosed()) && shape.Nodes[i - 1].Pos == shape.Nodes[next].Pos && BezierPath::IsStraight(shape.Nodes[i - 1], shape.Nodes[next])) {
						shape.Nodes[next].In = shape.Nodes[i - 1].In;
						shape.Nodes.erase(shape.Nodes.begin() + i - 1);
					}
				}
			}
			if (std::int32_t(shape.Nodes.size()) < shape.GetMinNodeCount()) {
				return false;
			}
			terrain.Materials = current.Materials;
			terrain.Shapes = current.Shapes;
			if (_options->IsCutting) {
				// TRANSLATORS: Name of an undo step in the history, after a shape was cut out of terrain
				name = _x("editor", "Cut out terrain");
				return (CutOut(terrain, layer, shape.Nodes, -1) > 0);
			}
			if (!shape.ExistingTiles) {
				TerrainMaterial material;
				if (!GetMaterial(material)) {
					return false;
				}
				shape.Material = terrain.AddMaterial(material);
			}
			terrain.Shapes.push_back(Death::move(shape));
			// TRANSLATORS: Name of an undo step in the history, after new terrain was drawn
			name = _x("editor", "Draw terrain");
			return true;
		}

		if (_drag == DragKind::None || !_dragMoved || _dragHit.Shape < 0 || _dragHit.Shape >= std::int32_t(current.Shapes.size())) {
			return false;
		}
		terrain.Materials = current.Materials;
		terrain.Shapes = current.Shapes;
		TerrainShape& shape = terrain.Shapes[_dragHit.Shape];
		layer = shape.Layer;
		// TRANSLATORS: Name of an undo step in the history, after terrain was changed by dragging a part of it
		name = _x("editor", "Change terrain");
		switch (_drag) {
			case DragKind::Node: {
				// With the other one at the same place, where an edge leads to a hole and back
				Vector2f before = shape.Nodes[_dragHit.Node].Pos, position = _dragPosition;
				if (_options->IsFitting) {
					SmallVector<TerrainNode, 0> nodes;
					nodes.append(shape.Nodes.begin(), shape.Nodes.end());
					nodes[std::size_t(_dragHit.Node)].Pos = position;
					FitNodes(nodes, shape.Kind, _dragHit.Node);
					position = nodes[std::size_t(_dragHit.Node)].Pos;
				}
				SmallVector<bool, 0> isBridge;
				BezierRegion::FindBridges(shape.Nodes, isBridge);
				for (std::size_t i = 0; i < shape.Nodes.size(); i++) {
					bool isEnd = (isBridge[i] || isBridge[i > 0 ? i - 1 : shape.Nodes.size() - 1]);
					if (std::int32_t(i) == _dragHit.Node || (isEnd && (shape.Nodes[i].Pos - before).SqrLength() < 0.1f)) {
						shape.Nodes[i].Pos = position;
					}
				}
				break;
			}
			case DragKind::HandleIn:
			case DragKind::HandleOut: {
				TerrainNode& node = shape.Nodes[_dragHit.Node];
				BezierPath::SetHandle(node, _drag == DragKind::HandleOut, _dragPosition - node.Pos);
				break;
			}
			case DragKind::Corner:
				if (!RoundCorner(shape, _dragHit.Node, &_dragPosition)) {
					return false;
				}
				// TRANSLATORS: Name of an undo step in the history, after a corner of terrain was rounded
				name = _x("editor", "Round corner");
				break;
			case DragKind::Edge:
				BezierPath::BendEdge(shape.Nodes, _dragHit.Edge, _dragHit.T, _dragPosition);
				break;
			case DragKind::Shape: {
				Vector2f offset = _dragPosition - _dragStart;
				for (TerrainNode& node : shape.Nodes) {
					node.Pos += offset;
				}
				// TRANSLATORS: Name of an undo step in the history, after a whole shape of terrain was moved
				name = _x("editor", "Move terrain");
				break;
			}
			default:
				return false;
		}
		return (shape != current.Shapes[_dragHit.Shape]);
	}

	void TerrainTool::AddAnimations(ArrayView<const TerrainAnimation> animations, StringView name)
	{
		// Ticks of the game in a second
		constexpr std::int32_t TicksPerSecond = 60;
		LevelDocument& document = _host.GetDocument();
		auto command = SnapshotCommand::Begin(document, SnapshotParts::Animations, String(name));
		for (const TerrainAnimation& source : animations) {
			if (std::max<std::int32_t>(document.GetStaticTileCount(), 0) + std::int32_t(document.Animations.size()) >= UINT16_MAX + 1) {
				break;
			}
			DocumentAnimation& animation = document.Animations.emplace_back();
			animation.Timing.FrameDuration16 = std::uint16_t(TicksPerSecond * 16 / source.Speed);
			animation.Timing.Delay = 0;
			animation.Timing.DelayJitter = 0;
			animation.Timing.PingPongDelay = 0;
			animation.Timing.IsPingPong = 0;
			animation.Frames = source.Frames;
		}
		// The animated tiles take the top of the tile ID space, it grows if they'd reach the tile sets
		document.FitTileIdSpace();
		DocumentChanges changes;
		command->End(document, changes);
		_host.Execute(Death::move(command));
	}

	bool TerrainTool::Apply(const TerrainData& terrain, std::int32_t layer, StringView name)
	{
		if (!_host.IsLayerEditable(layer)) {
			_host.ShowMessage(_x("editor", "The layer is locked or hidden"));
			return false;
		}
		TerrainBuilder& builder = GetBuilder();
		TerrainBuilder::Layout layout;
		TerrainData computed = terrain;
		Compute(computed, layer, layout);
		// Animated tiles the terrain needs are added in the same step
		SmallVector<TerrainAnimation, 0> animations;
		builder.FindMissingAnimations(terrain, layout, animations);
		if (!animations.empty()) {
			_host.BeginChanges(String(name));
			AddAnimations(animations, name);
		}
		bool isAdded = !animations.empty();
		builder.UseAnimations(terrain, layout);
		TerrainBuilder::Error error;
		SmallVector<TileRef, 0> keptTiles;
		_host.GetKeptTiles(keptTiles);
		std::unique_ptr<SetTerrainCommand> command = builder.MakeCommand(terrain, layout, keptTiles, String(name), error);
		if (command == nullptr) {
			if (isAdded) {
				_host.EndChanges();
			}
			switch (error) {
				case TerrainBuilder::Error::TooManyTiles:
					_host.ShowMessage(_x("editor", "The level can't refer to so many tiles, it has 65536 tile IDs for all of its tile sets and animated tiles"));
					break;
				case TerrainBuilder::Error::TooManyTileSets:
					_host.ShowMessage(_x("editor", "A level can't have more extra tile sets"));
					break;
				case TerrainBuilder::Error::PartlyUsedTileSet:
					_host.ShowMessage(_x("editor", "The level takes only a part of this tile set, let it take the tiles up to its end in Tile Sets first"));
					break;
				default:
					_host.ShowMessage(_x("editor", "The tile set couldn't be saved"));
					break;
			}
			return false;
		}
		_host.Execute(Death::move(command));
		if (isAdded) {
			_host.EndChanges();
		}
		// The revision doesn't change among more changes that are a single step
		_builder = nullptr;
		_isWorkerOutdated = true;
		return true;
	}

	void TerrainTool::FinishDrawing()
	{
		TerrainData terrain;
		std::int32_t layer;
		String name;
		_drag = DragKind::None;
		_previewPending = false;
		if (!GetEdited(terrain, layer, name)) {
			TerrainMaterial material;
			if (!HasEnoughPoints()) {
				_host.ShowMessage(_options->Kind == TerrainKind::Closed ? _x("editor", "Click at least three points around the shape first") : _x("editor", "Click at least two points of the surface first"));
			} else if (_options->IsCutting) {
				_drawing.clear();
				ClearPreview();
				_host.ShowMessage(_x("editor", "There's no terrain to cut there, or its shape is too tangled"));
			} else if (!GetMaterial(material)) {
				_host.ShowMessage(_host.GetSmartTiles().IsReady()
					? _x("editor", "No ground was found in the tile set, lay only its tiles as they are instead")
					: _x("editor", "Still learning the tiles from the levels, try again in a moment"));
			}
			return;
		}
		ClearPreview();
		if (Apply(terrain, layer, name)) {
			_drawing.clear();
			Select(_options->IsCutting ? -1 : std::int32_t(GetBuilder().GetTerrain().Shapes.size()) - 1, -1);
		}
	}

	bool TerrainTool::ChangeSelected(StringView name, Function<bool(TerrainShape&, TerrainData&)>&& change)
	{
		std::int32_t selected = GetSelectedShape();
		if (selected < 0) {
			return false;
		}
		const TerrainData& current = GetBuilder().GetTerrain();
		TerrainData terrain;
		terrain.Materials = current.Materials;
		terrain.Shapes = current.Shapes;
		TerrainShape& shape = terrain.Shapes[selected];
		std::int32_t node = _selectedNode;
		if (!change(shape, terrain) || shape == current.Shapes[selected]) {
			return false;
		}
		if (!Apply(terrain, shape.Layer, name)) {
			return false;
		}
		Select(selected, node < std::int32_t(GetBuilder().GetTerrain().Shapes[selected].Nodes.size()) ? node : -1);
		return true;
	}

	void TerrainTool::RemoveSelected()
	{
		std::int32_t selected = GetSelectedShape();
		if (selected < 0) {
			return;
		}
		const TerrainData& current = GetBuilder().GetTerrain();
		TerrainData terrain;
		terrain.Materials = current.Materials;
		terrain.Shapes = current.Shapes;
		std::int32_t layer = terrain.Shapes[selected].Layer;
		terrain.RemoveShape(selected);
		// TRANSLATORS: Name of an undo step in the history, after a shape of terrain was removed
		if (Apply(terrain, layer, _x("editor", "Remove terrain"))) {
			Select(-1, -1);
		}
	}

	void TerrainTool::JoinSelected()
	{
		std::int32_t selected = GetSelectedShape();
		if (selected < 0) {
			return;
		}
		const TerrainData& current = GetBuilder().GetTerrain();
		TerrainData terrain;
		terrain.Materials = current.Materials;
		TerrainShape joined = current.Shapes[selected];
		SmallVector<TerrainNode, 0> outline, other;
		SmallVector<BezierRegion::Outline, 0> results;
		GetOutline(joined, outline);
		std::int32_t count = 0;
		for (std::int32_t i = 0; i < std::int32_t(current.Shapes.size()); i++) {
			const TerrainShape& shape = current.Shapes[i];
			if (i == selected) {
				// It stays at its place among the others
				selected = -1 - std::int32_t(terrain.Shapes.size());
				terrain.Shapes.push_back(joined);
				continue;
			}
			if (shape.Layer == joined.Layer) {
				GetOutline(shape, other);
				if (BezierRegion::AreOverlapping(outline, other)) {
					if (!BezierRegion::Combine(outline, other, BezierRegion::Operation::Join, results)) {
						_host.ShowMessage(_x("editor", "The shapes are too tangled to be joined"));
						return;
					}
					// They can touch only at a corner
					if (results.size() == 1) {
						outline = Death::move(results[0]);
						count++;
						continue;
					}
				}
			}
			terrain.Shapes.push_back(shape);
		}
		if (count == 0) {
			_host.ShowMessage(_x("editor", "The shape doesn't touch any other one"));
			return;
		}
		selected = -1 - selected;
		TerrainShape& result = terrain.Shapes[selected];
		result.Kind = TerrainKind::Closed;
		result.Nodes = Death::move(outline);
		// TRANSLATORS: Name of an undo step in the history, after shapes of terrain were joined into one
		if (Apply(terrain, joined.Layer, _x("editor", "Join terrain"))) {
			Select(selected, -1);
		}
	}

	void TerrainTool::CutOutSelected()
	{
		std::int32_t selected = GetSelectedShape();
		if (selected < 0) {
			return;
		}
		const TerrainData& current = GetBuilder().GetTerrain();
		TerrainData terrain;
		terrain.Materials = current.Materials;
		terrain.Shapes = current.Shapes;
		std::int32_t layer = _selected.Layer;
		SmallVector<TerrainNode, 0> outline;
		GetOutline(_selected, outline);
		std::int32_t count = CutOut(terrain, layer, outline, selected);
		if (count <= 0) {
			_host.ShowMessage(count < 0 ? _x("editor", "The shapes are too tangled to be cut") : _x("editor", "The shape doesn't touch any other one"));
			return;
		}
		// The shape itself was only what to cut with
		for (std::int32_t i = 0; i < std::int32_t(terrain.Shapes.size()); i++) {
			if (terrain.Shapes[i] == _selected) {
				terrain.RemoveShape(i);
				break;
			}
		}
		if (Apply(terrain, layer, _x("editor", "Cut out terrain"))) {
			Select(-1, -1);
		}
	}

	void TerrainTool::RemoveNode(std::int32_t node)
	{
		ChangeSelected(_x("editor", "Change terrain"), [this, node](TerrainShape& shape, TerrainData&) {
			if (std::int32_t(shape.Nodes.size()) <= shape.GetMinNodeCount()) {
				_host.ShowMessage(_x("editor", "A line has two points at least, a shape three"));
				return false;
			}
			_selectedNode = -1;
			if (!shape.IsClosed()) {
				shape.Nodes.erase(shape.Nodes.begin() + node);
				return true;
			}
			return BezierRegion::ChangeAround(shape.Nodes, node, [this](BezierRegion::Outline& outline, std::int32_t node) {
				if (outline.size() <= 3) {
					_host.ShowMessage(_x("editor", "A line has two points at least, a shape three"));
					return false;
				}
				outline.erase(outline.begin() + node);
				return true;
			});
		});
	}

	void TerrainTool::ToggleNode(std::int32_t node)
	{
		ChangeSelected(_x("editor", "Change terrain"), [node](TerrainShape& shape, TerrainData&) {
			bool hasHandles = (shape.Nodes[node].In != Vector2f(0.0f, 0.0f) || shape.Nodes[node].Out != Vector2f(0.0f, 0.0f));
			TerrainNodeKind kind = (hasHandles ? TerrainNodeKind::Corner : TerrainNodeKind::Symmetric);
			if (!shape.IsClosed()) {
				BezierPath::SetNodeKind(shape.Nodes, false, node, kind);
				return true;
			}
			return BezierRegion::ChangeAround(shape.Nodes, node, [kind](BezierRegion::Outline& outline, std::int32_t node) {
				BezierPath::SetNodeKind(outline, true, node, kind);
				return true;
			});
		});
	}

	void TerrainTool::OnPointerDown(const ToolPointer& pointer)
	{
		std::int32_t layer = _host.GetCurrentLayer();
		LayerView view = _host.GetLayerView(layer);
		Vector2f position = GetPosition(pointer);
		bool isDoubleClick = (_hasLastClick && _lastClick.GetSecondsSince() < DoubleClickSeconds && (_lastClickScreen - pointer.Screen).Length() < GetDragThreshold() * 2.0f);

		if (pointer.Button == MouseButton::Right) {
			if (HasEnoughPoints()) {
				FinishDrawing();
				return;
			}
			if (IsBusy()) {
				// There's nothing to lay yet, as after a point placed by mistake, or something is still dragged
				_hasLastClick = false;
				Cancel();
				return;
			}
			Hit hit = FindHit(view, pointer.Screen);
			if (hit.IsAny()) {
				Select(hit.Shape, hit.Node);
				ShowContextMenu(hit, pointer.Screen);
			} else {
				Surface* surface = _host.GetSurface();
				_host.ShowMessage(surface != nullptr && surface->ShowVirtualCursor
					// TRANSLATORS: Message of the terrain tool while a gamepad is used, {0} and {1} are names of its buttons
					? _fx("editor", "Place points of the terrain by {0} first, {1} then lays it", "A"_s, "B"_s)
					: String(_x("editor", "Click points of the terrain first, the right button then lays it")));
			}
			return;
		}
		if (pointer.Button != MouseButton::Left) {
			return;
		}
		_hasLastClick = !isDoubleClick;
		_lastClick = TimeStamp::Now();
		_lastClickScreen = pointer.Screen;
		_dragMoved = _dragRemoves = false;
		_dragStart = _dragPosition = position;
		_dragStartScreen = pointer.Screen;

		if (!_drawing.empty()) {
			// The first node closes the shape, a double click ends a line
			SmallVector<TerrainNode, 0> drawn;
			GetDrawing(drawn, nullptr);
			bool isClosing = (_options->Kind == TerrainKind::Closed && _drawing.size() >= 3 &&
				(view.WorldToScreen(drawn[0].Pos + view.Origin) - pointer.Screen).Length() < GetReach());
			if (isClosing || (isDoubleClick && _drawing.size() >= 2)) {
				FinishDrawing();
				return;
			}
			_drawing.emplace_back(GetPointPosition(pointer));
			_drag = DragKind::NewHandles;
			_previewPending = true;
			return;
		}

		if (!_host.IsLayerEditable(layer)) {
			_host.ShowMessage(_x("editor", "The layer is locked or hidden"));
			return;
		}
		if (_options->DrawMode == Mode::Slice) {
			Select(-1, -1);
			_drag = DragKind::Slice;
			return;
		}
		if (_options->DrawMode == Mode::Erase) {
			// A click erases too, as large a piece as the brush is
			Select(-1, -1);
			_stroke.Begin(float(_options->BrushSize) * 0.5f);
			_stroke.Add(position);
			_hasErased = false;
			_isStrokeChanged = true;
			_drag = DragKind::Erase;
			_dragMoved = true;
			_previewPending = true;
			return;
		}
		// What is cut out can begin inside of a shape or at its edge
		Hit hit = (_options->IsCutting && _options->DrawMode != Mode::Round ? Hit() : FindHit(view, pointer.Screen));
		if (_options->DrawMode == Mode::Round) {
			if (hit.Node < 0 || hit.Handle != DragKind::None) {
				Select(hit.Shape, -1);
				return;
			}
			Select(hit.Shape, hit.Node);
			TerrainShape tried = _selected;
			if (!RoundCorner(tried, hit.Node, nullptr)) {
				_host.ShowMessage(_x("editor", "There's no corner to round there"));
				return;
			}
			_dragHit = hit;
			_drag = DragKind::Corner;
			return;
		}
		bool isInside = (hit.IsAny() && hit.Node < 0 && hit.Edge < 0);
		if (hit.IsAny() && !(isInside && _options->DrawMode != Mode::Draw)) {
			bool wasSelected = (GetSelectedShape() == hit.Shape);
			Select(hit.Shape, hit.Handle != DragKind::None ? _selectedNode : hit.Node);
			_dragHit = hit;
			_dragShape = _selected;
			if (hit.Handle != DragKind::None) {
				_drag = hit.Handle;
			} else if (hit.Node >= 0) {
				bool hasShift = ((pointer.Modifiers & KeyMod::Shift) != 0);
				if (!hasShift && isDoubleClick && wasSelected) {
					ToggleNode(hit.Node);
				} else {
					_drag = DragKind::Node;
					_dragRemoves = hasShift;
				}
			} else {
				_drag = (hit.Edge >= 0 ? DragKind::Edge : DragKind::Shape);
			}
			return;
		}

		Select(-1, -1);
		_drawingSeed = std::uint32_t(Random().Next());
		position = GetPointPosition(pointer);
		if (_options->DrawMode != Mode::Draw) {
			_dragStart = _dragPosition = position;
			_drag = DragKind::Box;
			return;
		}
		_drawing.emplace_back(position);
		_drag = DragKind::NewHandles;
	}

	void TerrainTool::OnPointerMove(const ToolPointer& pointer)
	{
		bool isPoint = (_drag == DragKind::Node || _drag == DragKind::Box || (_drag == DragKind::None && !_drawing.empty()));
		Vector2f position = (isPoint ? GetPointPosition(pointer) : GetPosition(pointer));
		if (_drag == DragKind::None) {
			if (!_drawing.empty() && (!_hoverKnown || _hoverPosition != position)) {
				_hoverPosition = position;
				_hoverKnown = true;
				// The ground is made at most once a frame, the pointer can move more times in one
				_previewPending = true;
			}
			return;
		}
		bool toTiles = ((pointer.Modifiers & KeyMod::Ctrl) != 0);
		if (_drag == DragKind::Shape && toTiles) {
			// By whole tiles from where it was, so its points stay on the corners they're on
			position = pointer.World - _host.GetLayerView(_host.GetCurrentLayer()).Origin;
			position = _dragStart + Round((position - _dragStart) * (1.0f / TileSize)) * TileSize;
		}
		Vector2f drawnPosition;
		if (_drag == DragKind::NewHandles) {
			SmallVector<TerrainNode, 0> drawn;
			GetDrawing(drawn, nullptr);
			drawnPosition = drawn.back().Pos;
		}
		if ((pointer.Modifiers & KeyMod::Shift) != 0) {
			// Straight or at 45 degrees from where it was, or from the node a handle is of
			const Vector2f* from = nullptr;
			if (_drag == DragKind::Shape || _drag == DragKind::Slice) {
				from = &_dragStart;
			} else if (_drag == DragKind::NewHandles) {
				from = &drawnPosition;
			} else if ((_drag == DragKind::HandleIn || _drag == DragKind::HandleOut) && _dragHit.Node >= 0 && _dragHit.Node < std::int32_t(_dragShape.Nodes.size())) {
				from = &_dragShape.Nodes[std::size_t(_dragHit.Node)].Pos;
			}
			if (from != nullptr) {
				position = SnapDirection(*from, pointer.World - _host.GetLayerView(_host.GetCurrentLayer()).Origin, toTiles);
			}
		}
		if (!_dragMoved && (pointer.Screen - _dragStartScreen).Length() < GetDragThreshold()) {
			return;
		}
		if (_dragMoved && _dragPosition == position) {
			return;
		}
		if (_drag == DragKind::Shape && _options->IsFitting && !toTiles) {
			position = _dragStart + FitOffset(_dragShape, position - _dragStart);
		}
		_dragMoved = true;
		_dragPosition = position;
		_previewPending = true;
		if (_drag == DragKind::NewHandles) {
			TerrainNode& node = _drawing.back();
			node.Kind = TerrainNodeKind::Symmetric;
			BezierPath::SetHandle(node, true, position - drawnPosition);
		} else if (_drag == DragKind::Erase) {
			_isStrokeChanged |= _stroke.Add(position);
		}
	}

	void TerrainTool::OnPointerUp(const ToolPointer& pointer)
	{
		if (pointer.Button != MouseButton::Left || _drag == DragKind::None) {
			return;
		}
		if (_drag == DragKind::NewHandles) {
			// The next node follows
			_drag = DragKind::None;
			_hoverPosition = GetPointPosition(pointer);
			_hoverKnown = true;
			_previewPending = true;
			return;
		}

		if (_dragRemoves && !_dragMoved) {
			_drag = DragKind::None;
			RemoveNode(_dragHit.Node);
			return;
		}

		TerrainData terrain;
		std::int32_t layer;
		String name;
		bool isBox = (_drag == DragKind::Box), isEdge = (_drag == DragKind::Edge), isRounded = (_drag == DragKind::Corner), isSlice = (_drag == DragKind::Slice), isErased = (_drag == DragKind::Erase);
		UpdateErased();
		bool isChanged = GetEdited(terrain, layer, name);
		_drag = DragKind::None;
		_previewPending = false;
		ClearPreview();
		if (isEdge && !_dragMoved) {
			// A click on an edge adds a node there
			std::int32_t edge = _dragHit.Edge;
			float t = _dragHit.T;
			std::int32_t added = -1;
			ChangeSelected(_x("editor", "Change terrain"), [edge, t, &added](TerrainShape& shape, TerrainData&) {
				added = BezierPath::InsertNode(shape.Nodes, edge, t);
				return true;
			});
			if (added >= 0) {
				_selectedNode = added;
			}
			return;
		}
		if (!isChanged) {
			TerrainMaterial material;
			if (isSlice) {
				_host.ShowMessage(_x("editor", "Drag all the way across terrain to slice it"));
			} else if (isErased || (isBox && _options->IsCutting)) {
				if (_dragMoved) {
					_host.ShowMessage(_x("editor", "There's no terrain to cut there, or its shape is too tangled"));
				}
			} else if (isBox && _dragMoved && !_options->ExistingTiles && !GetMaterial(material)) {
				_host.ShowMessage(_host.GetSmartTiles().IsReady()
					? _x("editor", "No ground was found in the tile set, lay only its tiles as they are instead")
					: _x("editor", "Still learning the tiles from the levels, try again in a moment"));
			}
			return;
		}
		std::int32_t selected = (isBox ? std::int32_t(terrain.Shapes.size()) - 1 : _dragHit.Shape), node = (isRounded ? -1 : _selectedNode);
		if (Apply(terrain, layer, name)) {
			Select(isSlice || isErased || (isBox && _options->IsCutting) ? -1 : selected, isBox ? -1 : node);
		}
	}

	bool TerrainTool::OnKeyPressed(const KeyboardEvent& event)
	{
		if ((event.Mod & (KeyMod::Ctrl | KeyMod::Alt)) != 0) {
			return false;
		}
		if (!_drawing.empty()) {
			switch (event.Sym) {
				case Keys::Return:
				case Keys::NumPadEnter:
					FinishDrawing();
					return true;
				case Keys::Backspace:
				case Keys::Delete:
					return StepBack();
				default:
					return false;
			}
		}
		if (event.Sym == Keys::Delete && _drag == DragKind::None && GetSelectedShape() >= 0) {
			RemoveSelected();
			return true;
		}
		return false;
	}

	void TerrainTool::ShowContextMenu(const Hit& hit, Vector2f screen)
	{
		Surface* surface = _host.GetSurface();
		std::int32_t selected = GetSelectedShape();
		if (surface == nullptr || selected < 0) {
			return;
		}
		SmallVector<MenuEntry, 0> entries;
		auto add = [&entries](String label, EditorIcon icon, Function<void()>&& execute) -> MenuEntry& {
			MenuEntry& entry = entries.emplace_back();
			entry.Label = Death::move(label);
			entry.Icon = icon;
			entry.Execute = Death::move(execute);
			return entry;
		};
		std::int32_t node = hit.Node, edge = hit.Edge;
		float t = hit.T;
		if (node >= 0) {
			const TerrainNode& current = _selected.Nodes[node];
			bool isSmooth = (current.In != Vector2f(0.0f, 0.0f) || current.Out != Vector2f(0.0f, 0.0f));
			// TRANSLATORS: Toggle in the menu of a node of terrain, the outline goes through it in a curve
			add(_x("editor", "Smooth"), EditorIcon::None, [this, node]() { ToggleNode(node); }).IsChecked = [isSmooth]() { return isSmooth; };
			// TRANSLATORS: Command in the menu of a node of terrain
			add(_x("editor", "Remove Node"), EditorIcon::Minus, [this, node]() { RemoveNode(node); });
			entries.push_back(MenuEntry::Separator());
		}
		if (edge >= 0) {
			// TRANSLATORS: Command in the menu of an edge of terrain
			add(_x("editor", "Add Node"), EditorIcon::Plus, [this, edge, t]() {
				ChangeSelected(_x("editor", "Change terrain"), [edge, t](TerrainShape& shape, TerrainData&) {
					BezierPath::InsertNode(shape.Nodes, edge, t);
					return true;
				});
			});
			TerrainEdgeStyle current = _selected.Nodes[edge].Style;
			// TRANSLATORS: Submenu with the graphics an edge of terrain has
			add(_x("editor", "Edge"), EditorIcon::None, {}).Submenu = [this, edge, current](SmallVectorImpl<MenuEntry>& styles) {
				for (TerrainEdgeStyle style : { TerrainEdgeStyle::Auto, TerrainEdgeStyle::Surface, TerrainEdgeStyle::Wall, TerrainEdgeStyle::Ceiling, TerrainEdgeStyle::None }) {
					MenuEntry& entry = styles.emplace_back();
					entry.Label = GetStyleName(style);
					entry.IsChecked = [style, current]() { return (style == current); };
					entry.Execute = [this, edge, style]() {
						ChangeSelected(_x("editor", "Change terrain"), [edge, style](TerrainShape& shape, TerrainData&) {
							shape.Nodes[edge].Style = style;
							return true;
						});
					};
				}
			};
			entries.push_back(MenuEntry::Separator());
		}
		// Only with others it could be done with
		bool isTouching = false;
		{
			const SmallVectorImpl<TerrainShape>& shapes = GetBuilder().GetTerrain().Shapes;
			SmallVector<TerrainNode, 0> outline, other;
			GetOutline(_selected, outline);
			for (std::int32_t i = 0; i < std::int32_t(shapes.size()) && !isTouching; i++) {
				if (i != selected && shapes[i].Layer == _selected.Layer) {
					GetOutline(shapes[i], other);
					isTouching = BezierRegion::AreOverlapping(outline, other);
				}
			}
		}
		// TRANSLATORS: Command in the menu of terrain, its shape and all others it touches become a single one
		add(_x("editor", "Join with Others"), EditorIcon::None, [this]() { JoinSelected(); }).IsEnabled = [isTouching]() { return isTouching; };
		// TRANSLATORS: Command in the menu of terrain, its shape is taken away from all others it overlaps, and is gone too
		add(_x("editor", "Cut Out of Others"), EditorIcon::None, [this]() { CutOutSelected(); }).IsEnabled = [isTouching]() { return isTouching; };
		// TRANSLATORS: Command in the menu of terrain, its shape is drawn over the others it overlaps
		add(_x("editor", "Bring to Front"), EditorIcon::ArrowUp, [this]() {
			std::int32_t shape = GetSelectedShape();
			const TerrainData& current = GetBuilder().GetTerrain();
			if (shape < 0 || shape == std::int32_t(current.Shapes.size()) - 1) {
				return;
			}
			TerrainData terrain;
			terrain.Materials = current.Materials;
			terrain.Shapes = current.Shapes;
			std::rotate(terrain.Shapes.begin() + shape, terrain.Shapes.begin() + shape + 1, terrain.Shapes.end());
			if (Apply(terrain, terrain.Shapes.back().Layer, _x("editor", "Change terrain"))) {
				Select(std::int32_t(terrain.Shapes.size()) - 1, -1);
			}
		});
		// TRANSLATORS: Command in the menu of terrain, a copy of its shape is added next to it
		add(_x("editor", "Duplicate"), EditorIcon::Copy, [this]() {
			std::int32_t shape = GetSelectedShape();
			if (shape < 0) {
				return;
			}
			const TerrainData& current = GetBuilder().GetTerrain();
			TerrainData terrain;
			terrain.Materials = current.Materials;
			terrain.Shapes = current.Shapes;
			TerrainShape copy = current.Shapes[shape];
			for (TerrainNode& copied : copy.Nodes) {
				copied.Pos += Vector2f(TileSize, -TileSize);
			}
			terrain.Shapes.push_back(Death::move(copy));
			if (Apply(terrain, terrain.Shapes.back().Layer, _x("editor", "Draw terrain"))) {
				Select(std::int32_t(terrain.Shapes.size()) - 1, -1);
			}
		});
		entries.push_back(MenuEntry::Separator());
		// TRANSLATORS: Command in the menu of terrain, what was there before it comes back
		add(_x("editor", "Remove Terrain"), EditorIcon::Delete, [this]() { RemoveSelected(); }).ShortcutText = "Del"_s;
		PopupMenu::Show(*surface, Death::move(entries), screen);
	}

	bool TerrainTool::PrepareWorker(const TerrainData& terrain, std::int32_t layer)
	{
		// Tiles of the tile set are laid by what is learned of it, which goes on meanwhile
		auto isLaid = [layer](const TerrainShape& shape) { return (shape.Layer == layer && shape.ExistingTiles); };
		const SmallVectorImpl<TerrainShape>& current = GetBuilder().GetTerrain().Shapes;
		if (!TerrainWorker::IsSupported() || std::any_of(terrain.Shapes.begin(), terrain.Shapes.end(), isLaid) || std::any_of(current.begin(), current.end(), isLaid)) {
			return false;
		}
		std::uint32_t revision = _host.GetRevision(), generation = _host.GetTileSetGeneration();
		if (_worker == nullptr) {
			_worker = std::make_unique<TerrainWorker>();
		} else if (_worker->HasLevel() && !_isWorkerOutdated && _workerRevision == revision && _workerGeneration == generation) {
			return true;
		}
		IToolHost* host = &_host;
		_worker->SetLevel(_host.GetDocument(), [host](StringView name) { return host->GetTileSetData(name); }, _workerGeneration == generation);
		_workerRevision = revision;
		_workerGeneration = generation;
		_isWorkerOutdated = false;
		return true;
	}

	void TerrainTool::Compute(TerrainData& terrain, std::int32_t layer, TerrainBuilder::Layout& layout)
	{
		// Most of what is needed is known there already after something was dragged
		bool isKnown = (_worker != nullptr && _worker->HasLevel() && !_isWorkerOutdated && _workerRevision == _host.GetRevision() && _workerGeneration == _host.GetTileSetGeneration());
		if (isKnown && PrepareWorker(terrain, layer)) {
			_worker->Compute(Death::move(terrain), layer, layout);
		} else {
			GetBuilder().Compute(terrain, layer, layout);
		}
	}

	void TerrainTool::UpdatePreview()
	{
		// The terrain as it would be now, shown in the view only
		TerrainBuilder::Layout layout;
		if (_worker != nullptr && _worker->Take(layout)) {
			ShowPreview(layout);
		}
		if (!_previewPending || (_worker != nullptr && _worker->IsBusy())) {
			// Where the pointer is by then is made once the one before is done
			return;
		}
		TerrainData terrain;
		std::int32_t layer;
		String name;
		if (!GetEdited(terrain, layer, name) || !_host.IsLayerEditable(layer)) {
			ClearPreview();
		} else if (PrepareWorker(terrain, layer)) {
			_worker->Start(Death::move(terrain), layer);
		} else {
			GetBuilder().Compute(terrain, layer, layout);
			ShowPreview(layout);
		}
		_previewPending = false;
	}

	void TerrainTool::ShowPreview(const TerrainBuilder::Layout& layout)
	{
		HidePreview();
		_newTileCount = GetBuilder().GetMadeTileCount(&layout) - GetBuilder().GetMadeTileCount();
		_isNewTileCountKnown = true;
		if (layout.Changes.empty()) {
			return;
		}
		std::int32_t layer = layout.Layer;
		_host.BeginImagePreview();
		_previewLayer = layer;
		Vector2i min = layout.Changes[0].Cell, max = min;
		for (const TerrainBuilder::Change& change : layout.Changes) {
			if (change.Image < 0) {
				_host.PreviewTile(layer, change.Cell.X, change.Cell.Y, change.Tile);
			} else if (!_host.PreviewImage(layer, change.Cell.X, change.Cell.Y, *layout.Images[std::size_t(change.Image)])) {
				// No room for more of them, the outline still shows where it is
				_host.PreviewTile(layer, change.Cell.X, change.Cell.Y, change.Previous);
			}
			min = Vector2i(std::min(min.X, change.Cell.X), std::min(min.Y, change.Cell.Y));
			max = Vector2i(std::max(max.X, change.Cell.X), std::max(max.Y, change.Cell.Y));
		}
		_previewArea = Recti(min.X, min.Y, max.X - min.X + 1, max.Y - min.Y + 1);
	}

	void TerrainTool::HidePreview()
	{
		if (_previewLayer >= 0) {
			_host.RevertPreview(_previewLayer, _previewArea);
			_previewLayer = -1;
		}
	}

	void TerrainTool::ClearPreview()
	{
		_isNewTileCountKnown = false;
		HidePreview();
		if (_worker != nullptr) {
			_worker->Cancel();
		}
	}

	void TerrainTool::DrawShape(Painter& painter, const LayerView& view, const TerrainShape& shape, bool isSelected, bool isHovered, std::int32_t hoveredNode)
	{
		SmallVector<BezierPath::Point, 0> points;
		SamplePositions(shape, points);
		if (points.empty()) {
			return;
		}
		float thickness = std::max(1.0f, std::round(painter.GetScale() * 1.5f));
		bool isActive = (isSelected || isHovered);
		Colorf color = (isSelected ? Colorf(1.0f, 0.95f, 0.5f, 0.95f) : (isHovered ? Colorf(0.75f, 1.0f, 0.6f, 0.95f) : Colorf(0.6f, 1.0f, 0.4f, 0.6f)));
		auto toScreen = [&view](Vector2f position) { return view.WorldToScreen(position + view.Origin); };

		// Which way the outline goes around tells which edges face up, those too steep for the player to walk up are marked
		float area = 0.0f;
		for (std::size_t i = 0; i + 1 < points.size(); i++) {
			area += points[i].Pos.X * points[i + 1].Pos.Y - points[i + 1].Pos.X * points[i].Pos.Y;
		}
		SmallVector<Vector2f, 0> line;
		SmallVector<bool, 0> isBridge;
		BezierRegion::FindBridges(shape.Nodes, isBridge);
		bool lineIsSteep = false;
		auto flush = [&]() {
			if (line.size() >= 2) {
				painter.Polyline(line, thickness, lineIsSteep ? Theme::OverlayCaution : color, PaintLayer::Overlay);
			}
			line.clear();
		};
		for (std::size_t i = 0; i + 1 < points.size(); i++) {
			if (shape.IsClosed() && isBridge[std::size_t(points[i].Edge)]) {
				// An edge to a hole isn't there
				flush();
				continue;
			}
			Vector2f direction = points[i + 1].Pos - points[i].Pos;
			bool facesUp = (shape.IsClosed() ? (direction.X * area > 0.0f) : shape.Kind != TerrainKind::Ceiling);
			// A wall isn't meant to be walked on
			bool isSteep = (isActive && facesUp && std::abs(direction.Y) > std::abs(direction.X) * 1.01f && std::abs(direction.Y) < std::abs(direction.X) * 6.0f);
			if (isSteep != lineIsSteep) {
				flush();
				lineIsSteep = isSteep;
			}
			if (line.empty()) {
				line.push_back(toScreen(points[i].Pos));
			}
			line.push_back(toScreen(points[i + 1].Pos));
		}
		flush();

		float size = std::max(2.0f, painter.Px(isActive ? 3.0f : 2.0f));
		for (std::int32_t i = 0; i < std::int32_t(shape.Nodes.size()); i++) {
			const TerrainNode& node = shape.Nodes[std::size_t(i)];
			if (shape.IsClosed() && isBridge[std::size_t(i)] && isBridge[std::size_t(i > 0 ? i : std::int32_t(shape.Nodes.size())) - 1]) {
				continue;
			}
			Vector2f center = toScreen(node.Pos);
			bool isNodeSelected = (isSelected && i == _selectedNode), isNodeHovered = (isHovered && i == hoveredNode);
			float radius = (isNodeHovered || isNodeSelected ? size * 1.5f : size);
			Colorf fill = (isNodeSelected || isNodeHovered ? Theme::Cursor : (isActive ? Theme::Accent : Theme::AccentDim));
			if (node.In == Vector2f(0.0f, 0.0f) && node.Out == Vector2f(0.0f, 0.0f)) {
				painter.FillRect(Rectf(center.X - radius, center.Y - radius, radius * 2.0f, radius * 2.0f), fill, PaintLayer::OverlayText);
			} else {
				painter.Circle(center, radius * 1.15f, fill, PaintLayer::OverlayText);
			}
		}

		// The handles of the selected node and those of its neighbors on its side
		if (isSelected && _selectedNode >= 0 && _selectedNode < std::int32_t(shape.Nodes.size())) {
			std::int32_t count = std::int32_t(shape.Nodes.size());
			for (std::int32_t offset = -1; offset <= 1; offset++) {
				std::int32_t i = _selectedNode + offset;
				if (shape.IsClosed()) {
					i = (i + count) % count;
				} else if (i < 0 || i >= count) {
					continue;
				}
				const TerrainNode& node = shape.Nodes[std::size_t(i)];
				for (bool isOut : { false, true }) {
					Vector2f handle = (isOut ? node.Out : node.In);
					if (handle == Vector2f(0.0f, 0.0f) || (offset == -1 && !isOut) || (offset == 1 && isOut)) {
						continue;
					}
					Vector2f end = toScreen(node.Pos + handle);
					painter.Line(toScreen(node.Pos), end, std::max(1.0f, thickness * 0.6f), Theme::OverlayInfo, PaintLayer::Overlay);
					painter.Circle(end, size, Theme::OverlayInfo, PaintLayer::OverlayText);
				}
			}
		}
	}

	void TerrainTool::DrawNewTileCount(Painter& painter, Vector2f pointer, float distance) const
	{
		if (!_isNewTileCountKnown) {
			return;
		}
		String text;
		if (_newTileCount > 0) {
			// TRANSLATORS: Shown beside the pointer while terrain is drawn or changed, how many more tiles the level would have
			text = _fnx("editor", "+{} new tile", "+{} new tiles", _newTileCount, _newTileCount);
		} else if (_newTileCount < 0) {
			// TRANSLATORS: Shown beside the pointer while terrain is drawn or changed, how many fewer tiles the level would have
			text = _fnx("editor", "{} tile fewer", "{} tiles fewer", -_newTileCount, -_newTileCount);
		} else {
			// TRANSLATORS: Shown beside the pointer while terrain is drawn or changed, the level would have as many tiles as now
			text = _x("editor", "No new tiles");
		}
		// Below the pointer on its right, or on the other side of it where there's no room, the panels are drawn over it
		float padding = painter.Px(Theme::Padding);
		Vector2f size(painter.MeasureText(text) + padding * 2.0f, painter.Px(Theme::RowHeight));
		Rectf view = _host.GetViewRect();
		Rectf label(std::round(pointer.X + distance), std::round(pointer.Y + distance), size.X, size.Y);
		label.X = (label.X + label.W > view.X + view.W ? std::round(pointer.X - distance - size.X) : label.X);
		label.Y = (label.Y + label.H > view.Y + view.H ? std::round(pointer.Y - distance - size.Y) : label.Y);
		painter.FillRect(label, Theme::PanelFill, PaintLayer::Overlay);
		painter.Frame(label, Theme::PanelBorderDim, std::max(1.0f, std::round(painter.GetScale())), PaintLayer::Overlay);
		painter.TextInRect(text, Rectf(label.X + padding, label.Y, label.W - padding * 2.0f, label.H), _newTileCount > 0 ? Theme::Text : Theme::TextAccent, Alignment::Left, PaintLayer::OverlayText);
	}

	void TerrainTool::OnBeginFrame()
	{
		UpdateErased();
		// Images of the preview take the tiles of those shown before, so the level can't be half-drawn with them already
		UpdatePreview();
	}

	void TerrainTool::DrawOverlay(Painter& painter, const ToolPointer& hover, bool hoverValid)
	{
		std::int32_t layer = _host.GetCurrentLayer();
		LayerView view = _host.GetLayerView(layer);
		if (hoverValid && !_drawing.empty() && _drag == DragKind::None) {
			// A key pressed since the pointer moved can move the point too
			Vector2f position = GetPointPosition(hover);
			if (!_hoverKnown || _hoverPosition != position) {
				_hoverPosition = position;
				_hoverKnown = true;
				_previewPending = true;
			}
		}

		const TerrainData& terrain = GetBuilder().GetTerrain();
		std::int32_t selected = GetSelectedShape();
		Hit hit;
		if (hoverValid && _drawing.empty() && _drag == DragKind::None) {
			hit = FindHit(view, hover.Screen);
			bool isCutting = (_options->IsCutting && _options->DrawMode != Mode::Round);
			if (_options->DrawMode == Mode::Slice || _options->DrawMode == Mode::Erase || isCutting || (_options->DrawMode != Mode::Draw && hit.Node < 0 && hit.Edge < 0)) {
				hit = Hit();
			}
		}
		TerrainData edited;
		std::int32_t editedLayer = -1;
		String name;
		bool isNew = (_drag == DragKind::NewHandles || _drag == DragKind::Box || _drag == DragKind::Slice || _drag == DragKind::Erase);
		bool isEdited = (_drag != DragKind::None && !isNew && GetEdited(edited, editedLayer, name));
		std::int32_t editedShape = (isEdited ? _dragHit.Shape : -1);
		bool isErasing = (_drag == DragKind::Erase && _hasErased);
		for (std::int32_t i = 0; i < std::int32_t(terrain.Shapes.size()) && !isErasing; i++) {
			if (terrain.Shapes[i].Layer == layer) {
				DrawShape(painter, view, i == editedShape ? edited.Shapes[i] : terrain.Shapes[i], i == selected, i == hit.Shape, hit.Node);
			}
		}
		if (isErasing) {
			for (const TerrainShape& shape : _erased.Shapes) {
				if (shape.Layer == layer) {
					DrawShape(painter, view, shape, false, false, -1);
				}
			}
		}
		float labelDistance = painter.Px(16.0f);
		if (_options->DrawMode == Mode::Erase && hoverValid) {
			// As large as the brush is on the layer
			constexpr std::int32_t Sides = 48;
			float radius = (_drag == DragKind::Erase ? _stroke.GetRadius() : float(_options->BrushSize) * 0.5f) * view.Scale;
			Vector2f circle[Sides + 1];
			for (std::int32_t i = 0; i <= Sides; i++) {
				float angle = float(i % Sides) * fTwoPi / float(Sides);
				circle[i] = hover.Screen + Vector2f(std::cos(angle), std::sin(angle)) * radius;
			}
			painter.Polyline(circle, std::max(1.0f, std::round(painter.GetScale() * 1.5f)), Theme::Cursor, PaintLayer::Overlay);
			// Outside of it in the direction of the corner
			labelDistance = std::max(labelDistance, radius * 0.75f + painter.Px(2.0f));
		}
		if (hoverValid && IsBusy()) {
			DrawNewTileCount(painter, hover.Screen, labelDistance);
		}
		if (_drag == DragKind::Box && _dragMoved) {
			TerrainShape box;
			MakeBox(_dragStart, _dragPosition, box.Nodes);
			DrawShape(painter, view, box, true, false, -1);
		}
		if (_drag == DragKind::Slice && _dragMoved) {
			Vector2f from = view.WorldToScreen(_dragStart + view.Origin), to = view.WorldToScreen(_dragPosition + view.Origin);
			float size = std::max(2.0f, painter.Px(2.5f));
			painter.Line(from, to, std::max(1.0f, std::round(painter.GetScale() * 1.5f)), Theme::Cursor, PaintLayer::Overlay);
			painter.Circle(from, size, Theme::Cursor, PaintLayer::OverlayText);
			painter.Circle(to, size, Theme::Cursor, PaintLayer::OverlayText);
		}
		if (hit.IsAny() && hit.Edge >= 0) {
			// Where a click adds a node
			const TerrainShape& shape = terrain.Shapes[hit.Shape];
			Vector2f position = BezierPath::GetPoint(shape.Nodes[hit.Edge], BezierPath::GetEdgeEnd(shape.Nodes, hit.Edge), hit.T);
			painter.Circle(view.WorldToScreen(position + view.Origin), std::max(2.0f, painter.Px(2.5f)), Theme::Cursor, PaintLayer::OverlayText);
		}

		// The new shape, with where the pointer is
		if (_drawing.empty()) {
			return;
		}
		TerrainShape drawing;
		drawing.Kind = TerrainKind::Ground;
		bool hasNext = (hoverValid && _drag == DragKind::None);
		Vector2f next = (hasNext ? GetPointPosition(hover) : Vector2f(0.0f, 0.0f));
		GetDrawing(drawing.Nodes, hasNext ? &next : nullptr);
		SmallVector<BezierPath::Point, 0> points;
		SmallVector<Vector2f, 0> line;
		SamplePositions(drawing, points);
		for (const BezierPath::Point& point : points) {
			line.push_back(view.WorldToScreen(point.Pos + view.Origin));
		}
		float thickness = std::max(1.0f, std::round(painter.GetScale() * 1.5f)), size = std::max(2.0f, painter.Px(3.0f));
		if (line.size() >= 2) {
			painter.Polyline(line, thickness, Colorf(1.0f, 0.95f, 0.5f, 0.95f), PaintLayer::Overlay);
			if (_options->Kind == TerrainKind::Closed && drawing.Nodes.size() >= 3) {
				painter.Line(line.back(), line.front(), std::max(1.0f, thickness * 0.6f), Colorf(1.0f, 0.95f, 0.5f, 0.35f), PaintLayer::Overlay);
			}
		}
		for (std::size_t i = 0; i < _drawing.size(); i++) {
			Vector2f center = view.WorldToScreen(drawing.Nodes[i].Pos + view.Origin);
			bool isClosing = (i == 0 && hoverValid && _options->Kind == TerrainKind::Closed && _drawing.size() >= 3 && (center - hover.Screen).Length() < GetReach());
			painter.Circle(center, isClosing ? size * 1.8f : size, isClosing ? Theme::Cursor : Theme::Accent, PaintLayer::OverlayText);
		}
		if (_drag == DragKind::NewHandles && _dragMoved) {
			const TerrainNode& node = drawing.Nodes[_drawing.size() - 1];
			painter.Line(view.WorldToScreen(node.Pos + node.In + view.Origin), view.WorldToScreen(node.Pos + node.Out + view.Origin), std::max(1.0f, thickness * 0.6f), Theme::OverlayInfo, PaintLayer::Overlay);
			painter.Circle(view.WorldToScreen(node.Pos + node.Out + view.Origin), size, Theme::OverlayInfo, PaintLayer::OverlayText);
			painter.Circle(view.WorldToScreen(node.Pos + node.In + view.Origin), size, Theme::OverlayInfo, PaintLayer::OverlayText);
		}
	}

	String TerrainTool::GetHint() const
	{
		if (!_drawing.empty()) {
			if (!HasEnoughPoints()) {
				// TRANSLATORS: Hint of the terrain tool while there are too few points to finish, "Right" is the right mouse button, {0} to {2} are names of keys
				return _fx("editor", "Click: corner - drag: curve - {0}: corner of a tile - {1}: 45 degrees - Right or {2}: cancel", "Ctrl"_s, "Shift"_s, "Esc"_s);
			}
			if (_options->Kind == TerrainKind::Closed) {
				// TRANSLATORS: Hint of the terrain tool, "Right" is the right mouse button, {0} to {2} are names of keys
				return _fx("editor", "Click: corner - drag: curve - first point or Right: finish - {0}: corner of a tile - {1}: 45 degrees - {2}: cancel", "Ctrl"_s, "Shift"_s, "Esc"_s);
			}
			// TRANSLATORS: Hint of the terrain tool, "Right" is the right mouse button, {0} to {2} are names of keys
			return _fx("editor", "Click: corner - drag: curve - Right or double click: finish - {0}: corner of a tile - {1}: 45 degrees - {2}: cancel", "Ctrl"_s, "Shift"_s, "Esc"_s);
		}
		if (_options->DrawMode == Mode::Slice) {
			// TRANSLATORS: Hint of the terrain tool, {0} and {1} are names of keys
			return _fx("editor", "Drag across terrain to slice it - {0}: corner of a tile - {1}: straight or 45 degrees", "Ctrl"_s, "Shift"_s);
		}
		if (_options->DrawMode == Mode::Erase) {
			return _x("editor", "Drag over terrain to erase it");
		}
		if (_selectedShape >= 0 && _options->DrawMode != Mode::Round) {
			// TRANSLATORS: Hint of the terrain tool while a shape is selected, "Right" is the right mouse button, {0} and {1} are names of keys
			return _fx("editor", "Drag points, handles, edges or the shape - click on an edge: add a point - {0}+click: remove one - double click: corner or curve - {1}: remove - Right: more", "Shift"_s, "Del"_s);
		}
		if (_options->DrawMode == Mode::Round) {
			return _x("editor", "Drag a corner of terrain to round it");
		}
		if (_options->IsCutting) {
			return (_options->DrawMode != Mode::Draw ? _x("editor", "Drag to cut a shape out of terrain") : _x("editor", "Click to start a shape that is cut out of terrain"));
		}
		if (_options->DrawMode != Mode::Draw) {
			return _x("editor", "Drag to draw a shape, or drag a point or an edge of one");
		}
		return _x("editor", "Click to start terrain, or click on one to change it");
	}

	String TerrainTool::GetGamepadHint() const
	{
		if (!_drawing.empty()) {
			if (!HasEnoughPoints()) {
				// TRANSLATORS: Hint of the terrain tool while a gamepad is used and there are too few points to finish, {0} to {2} are names of its buttons
				return _fx("editor", "{0}: corner - hold {0} and move: curve - {1}: cancel - {2}: remove last point - D-pad: corners of tiles", "A"_s, "B"_s, "Back"_s);
			}
			// TRANSLATORS: Hint of the terrain tool while a gamepad is used, {0} to {2} are names of its buttons
			return _fx("editor", "{0}: corner - hold {0} and move: curve - {1}: finish - {2}: remove last point - D-pad: corners of tiles", "A"_s, "B"_s, "Back"_s);
		}
		if (_options->DrawMode == Mode::Slice) {
			// TRANSLATORS: Hint of the terrain tool while a gamepad is used, {0} and {1} are names of its buttons
			return _fx("editor", "Hold {0} and move across terrain to slice it - {1}: cancel - D-pad: corners of tiles", "A"_s, "B"_s);
		}
		if (_options->DrawMode == Mode::Erase) {
			// TRANSLATORS: Hint of the terrain tool while a gamepad is used, {0} and {1} are names of its buttons
			return _fx("editor", "Hold {0} and move over terrain to erase it - {1}: cancel", "A"_s, "B"_s);
		}
		if (_options->DrawMode == Mode::Round) {
			// TRANSLATORS: Hint of the terrain tool while a gamepad is used, {0} is the name of a button
			return _fx("editor", "Hold {0} on a corner of terrain and move to round it", "A"_s);
		}
		if (_selectedShape >= 0) {
			// TRANSLATORS: Hint of the terrain tool while a gamepad is used and a shape is selected, {0} to {2} are names of its buttons
			return _fx("editor", "Hold {0} and move points, handles, edges or the shape - {0} on an edge: add a point - {1}: more - {2}: undo - D-pad: corners of tiles", "A"_s, "B"_s, "Back"_s);
		}
		if (_options->DrawMode != Mode::Draw) {
			// TRANSLATORS: Hint of the terrain tool while a gamepad is used, {0} and {1} are names of its buttons
			return _fx("editor", "Hold {0} and move to draw a shape - {1}: undo - D-pad: corners of tiles", "A"_s, "Back"_s);
		}
		// TRANSLATORS: Hint of the terrain tool while a gamepad is used, {0} and {1} are names of its buttons
		return _fx("editor", "{0}: start terrain, or select one to change it - {1}: undo - D-pad: corners of tiles", "A"_s, "Back"_s);
	}

	bool TerrainTool::GetPadPosition(Vector2f world, Vector2i step, Vector2f& result) const
	{
		Vector2f origin = _host.GetLayerView(_host.GetCurrentLayer()).Origin;
		if (_drag == DragKind::Shape) {
			// By whole tiles from where it is
			result = world + Vector2f(float(step.X), float(step.Y)) * TileSize;
			return true;
		}
		// The next corner in that direction, also from between them
		static constexpr float Nearly = 0.05f;
		auto next = [](float value, std::int32_t direction) {
			value /= TileSize;
			return (direction > 0 ? std::floor(value + Nearly) + 1.0f : (direction < 0 ? std::ceil(value - Nearly) - 1.0f : std::round(value))) * TileSize;
		};
		result = origin + Vector2f(next(world.X - origin.X, step.X), next(world.Y - origin.Y, step.Y));
		return true;
	}

	void TerrainTool::ApplyOptions(StringView name)
	{
		if (!_drawing.empty()) {
			_previewPending = true;
			return;
		}
		std::shared_ptr<Options> options = _options;
		std::int32_t selected = GetSelectedShape();
		if (selected < 0 || _selected.Layer != _host.GetCurrentLayer()) {
			return;
		}
		ChangeSelected(name, [this, options](TerrainShape& shape, TerrainData& terrain) {
			if (options->Kind == TerrainKind::Closed && !shape.IsClosed()) {
				// As deep as it was
				SmallVector<TerrainNode, 0> outline;
				GetOutline(shape, outline);
				shape.Nodes = Death::move(outline);
			} else if (options->Kind != TerrainKind::Closed && shape.IsClosed()) {
				// Only its top, or its bottom, also as deep as it was
				SmallVector<BezierPath::Point, 0> points;
				SamplePositions(shape, points);
				float height = BezierPath::GetBounds(points).H;
				if (!BezierRegion::OpenLine(shape.Nodes, options->Kind == TerrainKind::Ceiling)) {
					return false;
				}
				options->Depth = std::clamp<std::int32_t>(std::int32_t(std::ceil(height / TileSize)), 1, TerrainShape::MaxDepth);
			}
			shape.Kind = options->Kind;
			shape.Depth = options->Depth;
			shape.Bumps = options->Bumps;
			shape.Decorations = options->Decorations;
			shape.Blend = options->Blend;
			shape.Detail = options->Detail;
			shape.ExistingTiles = options->ExistingTiles;
			if (!shape.ExistingTiles) {
				TerrainMaterial material;
				if (!GetMaterial(material)) {
					_host.ShowMessage(_x("editor", "No ground was found in the tile set, lay only its tiles as they are instead"));
					options->ExistingTiles = true;
					return false;
				}
				shape.Material = terrain.AddMaterial(material);
			}
			return true;
		});
	}

	void TerrainTool::BuildOptions(ToolOptionsBuilder& builder)
	{
		std::shared_ptr<Options> options = _options;
		const ToolOptionItem modes[] = {
			{ _x("editor", "Draw"), EditorIcon::Pencil, nullptr, _x("editor", "Draws a shape point by point") },
			{ _x("editor", "Rectangle"), EditorIcon::Rectangle, nullptr, _x("editor", "Drags a rectangle, its points can be moved later") },
			{ _x("editor", "Ellipse"), EditorIcon::Ellipse, nullptr, _x("editor", "Drags an ellipse, its points can be moved later") },
			// TRANSLATORS: Way the terrain tool works, a corner of terrain is dragged to make it round
			{ _x("editor", "Round"), EditorIcon::Round, nullptr, _x("editor", "Rounds the corner that is dragged") },
			// TRANSLATORS: Way the terrain tool works, a line dragged across terrain makes two shapes of it
			{ _x("editor", "Slice"), EditorIcon::Slice, nullptr, _x("editor", "Slices shapes along the line that is dragged across them") },
			// TRANSLATORS: Way the terrain tool works, a round brush takes terrain away where it's dragged
			{ _x("editor", "Erase"), EditorIcon::Eraser, nullptr, _x("editor", "Erases terrain where a round brush is dragged over it") }
		};
		// TRANSLATORS: Label of the choice of how the terrain tool draws a new shape
		builder.AddChoice(_x("editor", "Draws"), modes, [options]() { return std::int32_t(options->DrawMode); }, [this, options](std::int32_t index) {
			Cancel();
			options->DrawMode = Mode(index);
		});
		// TRANSLATORS: Label of how wide the brush that erases terrain is, in pixels
		builder.AddNumber(_x("editor", "Brush"), _x("editor", "How many pixels wide the brush that erases terrain is"), 8.0f, 256.0f, 8.0f,
			[options]() { return float(options->BrushSize); }, [options](float value, bool final) {
				options->BrushSize = std::clamp<std::int32_t>(std::int32_t(value), 8, 256);
			});
		// TRANSLATORS: Toggle of the terrain tool, points are put where the tiles of the tile set fit along the edges of the terrain
		builder.AddToggle({ _x("editor", "Fit to Tiles"), EditorIcon::None, nullptr, _x("editor", "Puts points where the tiles of the tile set fit along the edges, so straight edges need nearly no new tiles - for new shapes, cutouts and everything that is moved") },
			[options]() { return options->IsFitting; }, [this, options](bool value) {
				options->IsFitting = value;
				_previewPending |= !_drawing.empty();
			});
		builder.AddSeparator();

		// The options change the selected shape too
		static constexpr std::int32_t CutoutIndex = 1;
		static const TerrainKind Kinds[] = { TerrainKind::Closed, TerrainKind::Closed, TerrainKind::Ground, TerrainKind::Ceiling, TerrainKind::Band };
		const ToolOptionItem kinds[] = {
			{ GetKindName(TerrainKind::Closed), EditorIcon::None, nullptr, _x("editor", "Ground inside of the outline - changes the selected one too") },
			// TRANSLATORS: What the terrain tool lays, a shape that is taken away from the terrain that's there, as a cave
			{ _x("editor", "Cutout"), EditorIcon::None, nullptr, _x("editor", "Takes the inside of the outline away from the terrain that's there, to make caves and holes") },
			{ GetKindName(TerrainKind::Ground), EditorIcon::None, nullptr, _x("editor", "Ground below the line, down to the ground that's there - changes the selected one too") },
			{ GetKindName(TerrainKind::Ceiling), EditorIcon::None, nullptr, _x("editor", "Ground above the line, its surface faces down - changes the selected one too") },
			{ GetKindName(TerrainKind::Band), EditorIcon::None, nullptr, _x("editor", "A floating strip of ground below the line, as thick as the depth - changes the selected one too") }
		};
		// TRANSLATORS: Label of the choice of what a line of terrain lays
		builder.AddChoice(_x("editor", "Lays"), kinds, [options]() {
			return (options->IsCutting ? CutoutIndex : std::int32_t(std::find(std::begin(Kinds), std::end(Kinds), options->Kind) - std::begin(Kinds)));
		}, [this, options](std::int32_t index) {
			options->IsCutting = (index == CutoutIndex);
			options->Kind = Kinds[index];
			if (options->IsCutting) {
				// A new shape follows, the selected one stays as it is
				Select(-1, -1);
			}
			ApplyOptions(_x("editor", "Change terrain"));
		});
		// TRANSLATORS: Label of the choice of the graphics terrain is drawn with
		builder.AddMenu(_x("editor", "Material"), _x("editor", "What the terrain is drawn with, found by how the levels use the tile set - changes the selected one too"), [this, options]() {
			TerrainMaterial material;
			if (options->IsAutomatic && GetSelectedShape() < 0 && GetMaterial(material)) {
				// TRANSLATORS: Material of terrain, the one of the ground that is beside the new shape
				return String(_x("editor", "Automatic"));
			}
			if (!GetMaterial(material)) {
				// TRANSLATORS: Shown instead of a material of terrain while there's none yet
				return String(_host.GetSmartTiles().IsReady() ? _x("editor", "None") : _x("editor", "Learning..."));
			}
			const TerrainMaterials& materials = _host.GetTerrainMaterials();
			std::int32_t index = materials.Find(material);
			return (index >= 0 ? materials.GetLabel(index) : String(_x("editor", "Of this level")));
		}, [this, options](SmallVectorImpl<MenuEntry>& entries) {
			const TerrainMaterials& materials = _host.GetTerrainMaterials();
			TerrainMaterial current;
			bool isAutomatic = (options->IsAutomatic && GetSelectedShape() < 0);
			std::int32_t currentIndex = (!isAutomatic && GetMaterial(current) ? materials.Find(current) : -1);
			MenuEntry& automatic = entries.emplace_back();
			automatic.Label = _x("editor", "Automatic");
			automatic.IsChecked = [isAutomatic]() { return isAutomatic; };
			automatic.Execute = [options]() { options->IsAutomatic = true; };
			entries.push_back(MenuEntry::Separator());
			for (std::int32_t i = 0; i < std::int32_t(materials.GetEntries().size()); i++) {
				if (materials.GetEntries()[i].Material.IsEmpty()) {
					continue;
				}
				MenuEntry& entry = entries.emplace_back();
				entry.Label = materials.GetLabel(i);
				entry.IsChecked = [i, currentIndex]() { return (i == currentIndex); };
				entry.Execute = [this, options, i]() {
					const TerrainMaterials& materials = _host.GetTerrainMaterials();
					if (i < std::int32_t(materials.GetEntries().size())) {
						options->Material = materials.GetEntries()[i].Material;
						options->IsAutomatic = false;
						ApplyOptions(_x("editor", "Change terrain"));
					}
				};
			}
		});
		builder.AddAction(ActionIds::EditTerrainMaterials);
		// TRANSLATORS: Label of the choice of how exactly terrain is drawn, less detail needs fewer tiles
		builder.AddMenu(_x("editor", "Detail"), _x("editor", "How exactly the terrain follows its outline - with less of it, tiles that are nearly the same are shared, so the level needs fewer of them - changes the selected one too"), [options]() {
			return String(GetDetailLabel(options->Detail));
		}, [this, options](SmallVectorImpl<MenuEntry>& entries) {
			for (std::int32_t i = 0; i <= std::int32_t(TerrainDetail::Lowest); i++) {
				TerrainDetail detail = TerrainDetail(i);
				MenuEntry& entry = entries.emplace_back();
				entry.Label = GetDetailLabel(detail);
				entry.IsChecked = [options, detail]() { return (options->Detail == detail); };
				entry.Execute = [this, options, detail]() {
					options->Detail = detail;
					ApplyOptions(_x("editor", "Change terrain"));
				};
			}
			const TerrainData& terrain = GetBuilder().GetTerrain();
			if (terrain.Shapes.empty()) {
				return;
			}
			entries.push_back(MenuEntry::Separator());
			MenuEntry& all = entries.emplace_back();
			// TRANSLATORS: Item of the Detail menu of the terrain tool, all terrain of the level is drawn again with the detail chosen above
			all.Label = _x("editor", "Use for All Terrain");
			all.IsEnabled = [this, options]() {
				const TerrainData& terrain = GetBuilder().GetTerrain();
				return std::any_of(terrain.Shapes.begin(), terrain.Shapes.end(), [&options](const TerrainShape& shape) {
					return (!shape.ExistingTiles && shape.Detail != options->Detail);
				});
			};
			all.Execute = [this, options]() {
				std::int32_t selected = GetSelectedShape(), node = _selectedNode;
				std::int32_t count = SetDetailOfAll(options->Detail);
				if (count > 0) {
					Select(selected, node);
					_host.ShowMessage(_fnx("editor", "{} shape was drawn again", "{} shapes were drawn again", count, count));
				}
			};
			// How much the terrain costs, a level can't have tiles without end
			std::int32_t made = GetBuilder().GetMadeTileCount();
			entries.push_back(MenuEntry::Separator());
			MenuEntry& entry = entries.emplace_back();
			// TRANSLATORS: Shown in the Detail menu of the terrain tool, how many tiles the level has because of its terrain
			entry.Label = _fnx("editor", "{} tile made for terrain", "{} tiles made for terrain", made, made);
			entry.IsEnabled = []() { return false; };
		});
		builder.AddSeparator();

		// TRANSLATORS: Label of how deep the ground below a line of terrain goes, in tiles
		builder.AddNumber(_x("editor", "Depth"), _x("editor", "How deep the ground below a line goes at most in tiles, how thick a band is"), 1.0f, float(TerrainShape::MaxDepth), 1.0f,
			[options]() { return float(options->Depth); }, [this, options](float value, bool final) {
				options->Depth = std::clamp<std::int32_t>(std::int32_t(value), 1, TerrainShape::MaxDepth);
				if (final) {
					ApplyOptions(_x("editor", "Change terrain"));
				}
			});
		// TRANSLATORS: Label of how high the bumps along the top of the ground and along ceilings are, in pixels
		builder.AddNumber(_x("editor", "Bumps"), _x("editor", "How many pixels the ground and the ceilings go up and down at random, so they aren't so flat - changes the selected one too"), 0.0f, float(TerrainShape::MaxBumps), 1.0f,
			[options]() { return float(options->Bumps); }, [this, options](float value, bool final) {
				options->Bumps = std::clamp<std::int32_t>(std::int32_t(value), 0, TerrainShape::MaxBumps);
				if (final) {
					ApplyOptions(_x("editor", "Change terrain"));
				}
			});
		// TRANSLATORS: Label of how many plants and other things there are on the top of the ground, in percent
		builder.AddNumber(_x("editor", "Decorations"), _x("editor", "How many plants and other things of the material stand on the ground and hang from ceilings in percent, at random - changes the selected one too"), 0.0f, 100.0f, 10.0f,
			[options]() { return float(options->Decorations); }, [this, options](float value, bool final) {
				options->Decorations = std::clamp<std::int32_t>(std::int32_t(value), 0, 100);
				if (final) {
					ApplyOptions(_x("editor", "Change terrain"));
				}
			});
		// TRANSLATORS: Label of how softly the graphics along the edges of terrain go over into its inside
		builder.AddNumber(_x("editor", "Blending"), _x("editor", "How softly the parts of the ground go over into each other, and grass runs out where an edge turns, 0 for sharp edges - changes the selected one too"), 0.0f, float(TerrainShape::MaxBlend), 4.0f,
			[options]() { return float(options->Blend); }, [this, options](float value, bool final) {
				options->Blend = std::clamp<std::int32_t>(std::int32_t(value), 0, TerrainShape::MaxBlend);
				if (final) {
					ApplyOptions(_x("editor", "Change terrain"));
				}
			});
		builder.AddSeparator();
		// TRANSLATORS: Toggle of the terrain tool, no tiles are made for the terrain, only tiles of the tile set are laid
		builder.AddToggle({ _x("editor", "Existing Tiles"), EditorIcon::None, nullptr, _x("editor", "Lays only tiles of the tile set that follow the outline the closest, instead of making tiles for it - changes the selected one too") },
			[options]() { return options->ExistingTiles; }, [this, options](bool value) {
				options->ExistingTiles = value;
				ApplyOptions(_x("editor", "Change terrain"));
			});
	}

	bool TerrainTool::TraceSelection()
	{
		const TileSelection& selection = _host.GetSelection();
		const LevelDocument& document = _host.GetDocument();
		std::int32_t layerIndex = selection.GetLayer();
		if (selection.IsEmpty() || layerIndex < 0 || layerIndex >= std::int32_t(document.Layers.size())) {
			_host.ShowMessage(_x("editor", "Select the ground to make terrain of first"));
			return false;
		}
		// Most places the material is found by
		constexpr std::size_t MaxPositions = 256;
		const DocumentLayer& layer = document.Layers[layerIndex];
		TerrainData terrain = GetBuilder().GetTerrain();
		SmallVector<Vector2i, 0> cells;
		const Recti& bounds = selection.GetBounds();
		for (std::int32_t y = bounds.Y; y < bounds.Y + bounds.H; y++) {
			for (std::int32_t x = bounds.X; x < bounds.X + bounds.W; x++) {
				// Those other terrain wrote stay its own
				if (selection.Contains(x, y) && IsSolidTile(layer.GetTile(x, y)) && terrain.FindCell(layerIndex, x, y) == nullptr) {
					cells.push_back(Vector2i(x, y));
				}
			}
		}

		TerrainShape shape;
		shape.Layer = layerIndex;
		shape.Kind = TerrainKind::Closed;
		shape.ExistingTiles = _options->ExistingTiles;
		shape.Blend = _options->Blend;
		shape.Detail = _options->Detail;
		TerrainMaterial material;
		if (!shape.ExistingTiles) {
			SmallVector<Vector2f, 0> positions;
			for (std::size_t i = 0; i < cells.size(); i += cells.size() / MaxPositions + 1) {
				positions.push_back((Vector2f(float(cells[i].X), float(cells[i].Y)) + Vector2f(0.5f, 0.5f)) * TileSize);
			}
			if ((_options->IsAutomatic && FindMaterial(positions, material)) || GetMaterial(material)) {
				shape.Material = terrain.AddMaterial(material);
			} else {
				shape.ExistingTiles = true;
			}
		}
		SmallVector<BezierRegion::Outline, 0> outlines;
		if (!GetBuilder().TraceGround(layerIndex, cells, shape.Material >= 0 ? &material : nullptr, outlines)) {
			_host.ShowMessage(_x("editor", "Select the ground to make terrain of first"));
			return false;
		}

		std::int32_t firstShape = std::int32_t(terrain.Shapes.size()), largest = firstShape;
		float largestArea = 0.0f;
		SmallVector<SmallVector<BezierPath::Point, 0>, 0> points;
		for (BezierRegion::Outline& outline : outlines) {
			float area = BezierRegion::GetSignedArea(outline);
			if (area > largestArea) {
				largestArea = area;
				largest = std::int32_t(terrain.Shapes.size());
			}
			BezierPath::Sample(outline, true, points.emplace_back());
			shape.Seed = std::uint32_t(Random().Next());
			shape.Nodes = Death::move(outline);
			terrain.Shapes.push_back(shape);
		}
		// Its own tiles, with nothing before them, those laid by a shape are laid again with it
		SmallVector<TerrainCell, 0> written;
		for (const Vector2i& cell : cells) {
			std::int32_t owner = -1;
			for (std::size_t i = 0; i < points.size() && shape.ExistingTiles && owner < 0; i++) {
				bool isInside = (i + 1 == points.size() || BezierPath::Contains(points[i], (Vector2f(float(cell.X), float(cell.Y)) + Vector2f(0.5f, 0.5f)) * TileSize));
				owner = (isInside ? firstShape + std::int32_t(i) : -1);
			}
			written.push_back(TerrainCell{ cell.X, cell.Y, layer.GetTile(cell.X, cell.Y), TileRef{}, owner });
		}
		GetBuilder().AddCells(terrain, layerIndex, ArrayView<const TerrainCell>(written.data(), written.size()));
		// TRANSLATORS: Name of an undo step in the history, after terrain was made of the selected ground to change it by its outline
		_host.Execute(std::make_unique<SetTerrainCommand>(document, terrain, nullptr, nullptr, _x("editor", "Make terrain")));
		Select(largest, -1);
		_host.ShowMessage(_x("editor", "The ground can be changed by its outline now, with the Terrain tool"));
		return true;
	}
}

#endif
