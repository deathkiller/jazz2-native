#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "EditorTool.h"
#include "../Common/BezierPath.h"
#include "../Common/StrokeOutline.h"
#include "../Smart/TerrainBuilder.h"
#include "../Smart/TerrainWorker.h"
#include "../UI/EditorUi.h"
#include "../../../nCine/Base/TimeStamp.h"

#include <memory>

namespace Jazz2::Editor
{
	/**
		@brief Draws terrain as shapes of lines and Bézier curves, and changes them later

		A click adds a corner, a drag a smooth node with its handles, the first node closes the shape. The ground is shown
		as it will be while it's drawn. Its tiles are made for the outline (see @ref TerrainRaster), so what is seen and the
		collision follow it exactly, or it's laid only with tiles of the tile set (see @ref TerrainShape::ExistingTiles).

		The shapes are kept with the level (see @ref TerrainData). A node, a handle, an edge or a whole shape can be
		dragged, a click on an edge adds a node, a double click makes a corner smooth and back, <kbd>Shift</kbd>+click
		removes a node, and the right button shows what else can be done. With <kbd>Ctrl</kbd> nodes are at the corners of
		the tiles, with <kbd>Shift</kbd> edges and handles go straight or at 45 degrees. New and moved nodes can also be put
		where the tiles of the material fit along the edges, so nearly none have to be made. Shapes on a layer join where they
		overlap. What is cut out can begin anywhere, also inside of a shape, so none is selected by a click then. A round brush
		erases all shapes it goes over, as if its stroke was cut out of them.

		While something is drawn or dragged, the terrain is made on a thread of its own (see @ref TerrainWorker) and shown once
		it's done, the outline follows the pointer right away. Beside the pointer is how many more tiles the level would have.
	*/
	class TerrainTool : public EditorTool
	{
	public:
		/** @brief What the left button does where there's no shape */
		enum class Mode : std::uint8_t
		{
			Draw,			/**< Adds nodes one by one */
			Rectangle,		/**< Drags a rectangle */
			Ellipse,		/**< Drags an ellipse */
			Round,			/**< Rounds corners of the shapes */
			Slice,			/**< Slices shapes along a line */
			Erase			/**< Erases shapes with a round brush */
		};

		explicit TerrainTool(IToolHost& host);
		~TerrainTool() override;

		EditorToolType GetType() const override;
		void OnActivate() override;
		void OnDeactivate() override;
		void OnPointerDown(const ToolPointer& pointer) override;
		void OnPointerMove(const ToolPointer& pointer) override;
		void OnPointerUp(const ToolPointer& pointer) override;
		bool OnKeyPressed(const KeyboardEvent& event) override;
		void Cancel() override;
		bool IsBusy() const override;
		bool HasPointerCapture() const override;
		bool StepBack() override;
		void OnBeginFrame() override;
		void DrawOverlay(Painter& painter, const ToolPointer& hover, bool hoverValid) override;
		String GetHint() const override;
		String GetGamepadHint() const override;
		bool GetPadPosition(Vector2f world, Vector2i step, Vector2f& result) const override;
		void BuildOptions(ToolOptionsBuilder& builder) override;

		/** @brief Returns the index of the material new terrain is drawn with, of those of the tile set, or -1 */
		std::int32_t GetMaterialIndex();
		/** @brief Changes the material new terrain is drawn with, and of the selected shape */
		void SetMaterial(const TerrainMaterial& material);
		/** @brief Draws all shapes again that have a material of the same name but of other graphics, returns how many there were */
		std::int32_t ReplaceMaterial(const TerrainMaterial& material);
		/** @brief Draws all shapes again that have another detail, returns how many there were */
		std::int32_t SetDetailOfAll(TerrainDetail detail);
		/** @brief Returns the index of the selected shape, or -1 if none is, or it's not there anymore */
		std::int32_t GetSelectedShape();
		/**
		 * @brief Makes shapes of the selected ground, so ground that's there can be changed by its outline
		 *
		 * The outline goes all around it, along surfaces, walls, ceilings and holes, a shape for each piece that isn't joined
		 * with the others. The tiles of the ground belong to the shapes, with nothing before them, so it's taken away where the
		 * outline is moved inside. They stay as they are until something near them changes, and so does anything else that's
		 * selected, as a pillar. Returns `false` if there's no ground selected.
		 */
		bool TraceSelection();

	private:
		struct Options
		{
			Mode DrawMode = Mode::Draw;
			TerrainKind Kind = TerrainKind::Closed;
			// What is drawn is cut out of the terrain that's there, the kind is always a closed shape then
			bool IsCutting = false;
			bool ExistingTiles = false;
			std::int32_t Depth = 6;
			std::int32_t Bumps = 0;
			std::int32_t Decorations = 0;
			std::int32_t Blend = TerrainShape::DefaultBlend;
			TerrainDetail Detail = TerrainDetail::Full;
			// Nodes are where the tiles of the material fit along the edges, also those that are moved
			bool IsFitting = false;
			// How wide the brush that erases shapes is, in pixels
			std::int32_t BrushSize = 48;
			// New shapes have the material of the ground that's beside them
			bool IsAutomatic = true;
			// The material chosen, the first one of the tile set if it isn't any of them
			TerrainMaterial Material;
		};

		// What is dragged
		enum class DragKind : std::uint8_t
		{
			None,
			Node,
			HandleIn,
			HandleOut,
			Edge,
			Shape,
			// Corner that is rounded
			Corner,
			// Line that slices shapes
			Slice,
			// Brush that erases shapes
			Erase,
			// Handles of the node added last to the shape being drawn
			NewHandles,
			// A rectangle or an ellipse
			Box
		};

		// Part of a shape at a position
		struct Hit
		{
			std::int32_t Shape = -1;
			std::int32_t Node = -1;
			std::int32_t Edge = -1;
			float T = 0.0f;
			DragKind Handle = DragKind::None;

			bool IsAny() const {
				return (Shape >= 0);
			}
		};

		// The shape being drawn
		SmallVector<TerrainNode, 0> _drawing;
		std::uint32_t _drawingSeed;

		std::int32_t _selectedShape;
		std::int32_t _selectedNode;
		// The selected shape itself, so an undo that changes the shapes doesn't make another one selected
		TerrainShape _selected;

		DragKind _drag;
		bool _dragMoved;
		// Whether the node is removed if it's only clicked
		bool _dragRemoves;
		Hit _dragHit;
		Vector2f _dragStart;
		Vector2f _dragPosition;
		Vector2f _dragStartScreen;
		// The shape as it was when the drag started
		TerrainShape _dragShape;

		// What the brush went over, and the terrain without it once it was made, at most once a frame
		StrokeOutline _stroke;
		TerrainData _erased;
		bool _hasErased;
		bool _isStrokeChanged;

		// To tell a double click
		bool _hasLastClick;
		TimeStamp _lastClick;
		Vector2f _lastClickScreen;

		// Made again when the level changes
		std::unique_ptr<TerrainBuilder> _builder;
		std::uint32_t _builderRevision;
		std::uint32_t _builderGeneration;

		// Makes the terrain that is shown before the level has it, for the level as it was at a revision
		std::unique_ptr<TerrainWorker> _worker;
		std::uint32_t _workerRevision;
		std::uint32_t _workerGeneration;
		// The level changed since, also if its revision didn't, as among more changes that are a single step
		bool _isWorkerOutdated;

		// Terrain shown before the level has it, made at most once a frame, see OnBeginFrame()
		bool _previewPending;
		std::int32_t _previewLayer;
		Recti _previewArea;
		// How many more tiles the level would have, once it's known
		std::int32_t _newTileCount;
		bool _isNewTileCountKnown;
		Vector2f _hoverPosition;
		bool _hoverKnown;

		// Shared with the options in the toolbar
		std::shared_ptr<Options> _options;

		TerrainBuilder& GetBuilder();
		Vector2f GetPosition(const ToolPointer& pointer) const;
		// The same for a point of a shape, on the edge of the ground that's there if it's near
		Vector2f GetPointPosition(const ToolPointer& pointer);
		// Moves a position so the way to it goes straight or at 45 degrees from another one, by whole tiles with `toTiles`
		static Vector2f SnapDirection(Vector2f from, Vector2f position, bool toTiles);
		// The same for a point between one or two others, where the ways from both of them go so if that's near
		Vector2f SnapPoint(ArrayView<const Vector2f> beside, const ToolPointer& pointer) const;
		// Returns the points beside the one that is drawn or dragged
		std::int32_t GetPointsBeside(Vector2f (&beside)[2]);
		// Where edges on each side have to be from the borders of the cells for the tiles of the material to fit, of what is dragged,
		// or of a new outline
		void GetTileEdges(ArrayView<const TerrainNode> outline, float (&edges)[TerrainMaterial::SideCount]);
		// Moves nodes of an outline there, or a single one of them
		void FitNodes(SmallVectorImpl<TerrainNode>& nodes, TerrainKind kind, std::int32_t index = -1);
		// Changes how far a shape is moved so the longest of its straight edges are there
		Vector2f FitOffset(const TerrainShape& shape, Vector2f offset);
		// The nodes of the shape being drawn as it would have them, with another one at its end if it's given
		void GetDrawing(SmallVectorImpl<TerrainNode>& nodes, const Vector2f* next);
		float GetReach() const;
		// Pixels of the screen the pointer has to move until a click is a drag
		float GetDragThreshold() const;
		Hit FindHit(const LayerView& view, Vector2f screen);
		void Select(std::int32_t shape, std::int32_t node);
		bool GetMaterial(TerrainMaterial& material);
		// The material of the ground beside the shape being drawn
		bool FindMaterial(TerrainMaterial& material);
		// The material of most of the ground at positions
		bool FindMaterial(ArrayView<const Vector2f> positions, TerrainMaterial& material);
		// How far along its edges a corner is rounded with the pointer at a position, so the arc goes through it
		static float GetRounding(const TerrainShape& shape, std::int32_t node, Vector2f position);
		// Rounds a corner of a shape, also one where an edge to a hole ends, only finds out whether it can be without `position`
		static bool RoundCorner(TerrainShape& shape, std::int32_t node, const Vector2f* position);
		void MakeBox(Vector2f from, Vector2f to, SmallVectorImpl<TerrainNode>& nodes);
		// The outline of a shape, a line is closed as deep as it goes
		static void GetOutline(const TerrainShape& shape, SmallVectorImpl<TerrainNode>& nodes);
		// Cuts an outline out of the shapes of a layer apart from one, returns how many of them it was, or -1 if it can't be done
		static std::int32_t CutOut(TerrainData& terrain, std::int32_t layer, ArrayView<const TerrainNode> outline, std::int32_t except);
		// Slices the shapes of a layer along a line, returns how many of them it was
		static std::int32_t Slice(TerrainData& terrain, std::int32_t layer, Vector2f from, Vector2f to);
		// Makes the terrain without what the brush went over if it went on
		void UpdateErased();
		// The terrain as it would be with what is drawn or dragged now, returns `false` if it stays as it is
		bool GetEdited(TerrainData& terrain, std::int32_t& layer, String& name);
		// Whether what is drawn can be finished already
		bool HasEnoughPoints() const;
		void FinishDrawing();
		bool Apply(const TerrainData& terrain, std::int32_t layer, StringView name);
		// Adds animated tiles after those the level has
		void AddAnimations(ArrayView<const TerrainAnimation> animations, StringView name);
		// Changes shapes of all layers as one step, `change` returns `false` if a shape stays as it is, returns how many changed
		std::int32_t ChangeAll(Function<bool(TerrainShape&, TerrainData&)>&& change);
		// Changes the selected shape, `change` returns `false` if there's nothing to change
		bool ChangeSelected(StringView name, Function<bool(TerrainShape&, TerrainData&)>&& change);
		void RemoveSelected();
		void JoinSelected();
		void CutOutSelected();
		void RemoveNode(std::int32_t node);
		void ToggleNode(std::int32_t node);
		void ShowContextMenu(const Hit& hit, Vector2f screen);
		void ApplyOptions(StringView name);
		// Finds out what changed terrain changes, by the worker if it knows the level already
		void Compute(TerrainData& terrain, std::int32_t layer, TerrainBuilder::Layout& layout);
		// Gives the worker the level as it is now, returns `false` if there are no threads, or shapes only the level itself can tell about
		bool PrepareWorker(const TerrainData& terrain, std::int32_t layer);
		void UpdatePreview();
		void ShowPreview(const TerrainBuilder::Layout& layout);
		void HidePreview();
		void ClearPreview();
		void DrawShape(Painter& painter, const LayerView& view, const TerrainShape& shape, bool isSelected, bool isHovered, std::int32_t hoveredNode);
		void DrawNewTileCount(Painter& painter, Vector2f pointer, float distance) const;
	};
}

#endif
