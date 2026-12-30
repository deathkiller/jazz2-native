#pragma once

#include "SplitscreenLayout.h"

#if defined(WITH_DYNAMIC_SPLITSCREEN) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "PolylineRenderer.h"

#include "../../nCine/Graphics/RenderCommand.h"
#include "../../nCine/Graphics/SceneNode.h"

namespace Jazz2
{
	class LevelHandler;
}

namespace Jazz2::UI
{
	class Canvas;
}

namespace Jazz2::Rendering
{
	class PlayerViewport;

	/**
		@brief Splitscreen of a local game in which players who are close to each other share a view

		Every @ref PlayerViewport renders a view as large as the whole screen into its own texture. This class places their
		cameras by @ref SplitscreenLayout, draws the cells of them next to each other and the lines between them. Views that
		show the same picture are rendered only once.

		@partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
	*/
	class DynamicSplitscreen : public SceneNode
	{
	public:
		/** @brief Creates a new instance */
		DynamicSplitscreen(LevelHandler* levelHandler);

		/**
		 * @brief Returns how many times larger part of the level a view can show
		 *
		 * @param sceneBound    Usual size of a view
		 * @param maxViewSize   Size the level limits the view to, or zero, see @ref LevelHandler::SetMaxViewSize()
		 * @param viewCount     Number of separate views, there can be more zoom if there are at least three of them
		 */
		static float GetMaxZoom(Vector2i sceneBound, Vector2i maxViewSize, std::int32_t viewCount);
		/** @brief Returns size of the view that has to be rendered to be zoomed out up to @p maxZoom */
		static Vector2i GetRenderedViewSize(Vector2i viewSize, float maxZoom);

		/** @brief Called after all viewports were initialized, places them for the first time */
		void Initialize(SceneNode* outputNode);
		/**
		 * @brief Places all cameras, called after they were updated
		 *
		 * Returns `true` if different views have to be rendered from now on, see @ref IsRendered().
		 */
		bool Update(float timeMult);
		/** @brief Returns `true` if the viewport has to be registered in the viewport chain */
		bool IsRendered(const PlayerViewport* viewport) const;

		/** @brief Draws blurred views behind a menu, @p visibility is from 0 to 1 */
		void DrawMenuBackground(UI::Canvas* canvas, std::uint16_t z, float visibility);

		bool OnDraw(RenderQueue& renderQueue) override;

	private:
		static constexpr std::int32_t MaxViews = SplitscreenLayout::MaxViews;
		// Largest width of a view, events are activated far enough for the first one everywhere
		static constexpr float MaxSharedViewWidth = 960.0f;
		static constexpr float MaxSplitViewWidth = 1440.0f;
		// Objects are culled by where the view was in the previous frame, so a new view isn't complete at first
		static constexpr std::int32_t PreparedFrames = 2;
		// Views that touch each other would be otherwise added and removed all the time
		static constexpr float UnusedDuration = 30.0f;
		// Distance of cameras within which the ambient lights blend together
		static constexpr float AmbientBlendDistance = 96.0f;

		struct View
		{
			PlayerViewport* Viewport;
			bool IsRendered;
			std::int32_t RenderedFrames;
			float UnusedTime;
			// View that is drawn in the cell, it's another one if both are the same
			std::int32_t Source;
		};

		struct CellMesh
		{
			// 4 floats per vertex: x, y, u, v
			float Vertices[SplitscreenLayout::MaxCellPoints * 4];
			RenderCommand Command;

			CellMesh();
		};

		LevelHandler* _levelHandler;
		SplitscreenLayout _layout;
		View _views[MaxViews];
		CellMesh _cells[MaxViews];
		CellMesh _menuCells[MaxViews * 2];
		PolylineRenderer _dividers;
		PolylineRenderer _menuDividers;
		float _maxSharedZoom;
		float _maxSplitZoom;
		bool _isPrepared;

		RenderCommand* PrepareCell(CellMesh& mesh, const Vector2f* points, std::int32_t count, const Rectf& area, const Texture& texture, Vector2f textureScale, std::uint16_t z, const Colorf& color, bool blending);
		// How much of the texture of a view one half of the screen is
		Vector2f GetViewTextureScale() const;
		std::int32_t GetShownCell(std::int32_t index, Vector2f(&points)[SplitscreenLayout::MaxCellPoints], bool overlap) const;
		template<typename Callback>
		void DrawDividers(PolylineRenderer& renderer, const Rectf& area, std::uint16_t z, float visibility, Callback&& callback);
	};
}

#endif