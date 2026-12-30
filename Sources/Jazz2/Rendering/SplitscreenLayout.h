#pragma once

#include "../../Main.h"

#include "../../nCine/Graphics/RHI/RhiFwd.h"
#include "../../nCine/Primitives/Rect.h"
#include "../../nCine/Primitives/Vector2.h"

#include <Containers/ArrayView.h>

using namespace Death::Containers;
using namespace nCine;

/*
	Whether players of a local game can share a view, see DynamicSplitscreen. Every separate view is as large as the whole
	screen, with all passes of the full post-processing tier, which is too much for a low-power GPU.
*/
#if defined(WITH_LOCAL_MULTIPLAYER) && defined(RHI_CAP_POSTPROCESSING) && !defined(RHI_LOW_POWER_GPU)
#	define WITH_DYNAMIC_SPLITSCREEN
#endif

#if defined(WITH_DYNAMIC_SPLITSCREEN) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "SplitscreenHud.h"

namespace Jazz2::Rendering
{
	/**
		@brief Decides which players share a view and how the screen is divided among the views

		Every view is as large as the whole screen, but only its cell is shown. The cells are Voronoi cells of the places
		the players have on the screen, so everybody is inside their own cell. Players who are close to each other have the
		same camera, their cells then show the same picture and there's no line between them.

		For two players the cameras depend only on the positions: the shared view first zooms out, and once the players
		don't fit into it, each camera goes on with its player. More players are divided into groups, which are placed
		around the center of the screen, and every change of the groups is eased.

		It has no connection to the rendering, see @ref DynamicSplitscreen for that. Places on the screen are relative to
		its center, 1 is the edge in both directions, so all cells are about equally large.

		@partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
	*/
	class SplitscreenLayout
	{
	public:
		/** @{ @name Constants */

		/** @brief Maximum number of views */
		static constexpr std::int32_t MaxViews = 4;
		/** @brief Maximum number of corners of a cell, each of the other views can cut off one corner of the screen, and two more if it's divided among players */
		static constexpr std::int32_t MaxCellPoints = 4 + (MaxViews - 1) + 2;

		/** @} */

		/** @brief State of the player of a view */
		struct ViewInput
		{
			/** @brief Whether the view exists */
			bool IsPresent;
			/** @brief Whether the player only waits, e.g., for a respawn, it's shown what the nearest player sees */
			bool IsWaiting;
			/** @brief Only views with the same value can be shared */
			std::uint32_t ShareKey;
			/** @brief Position in the level that should be in the center if there was only one view */
			Vector2f Focus;
			/** @brief Part of the level the view is limited to */
			Rectf Bounds;
			/** @brief Sizes of all parts of the HUD of the player in pixels of the HUD, zero if a part isn't shown */
			Vector2f HudSizes[SplitscreenHud::ElementCount];
		};

		/** @brief Settings that are the same for all views */
		struct Settings
		{
			/** @brief Size of the part of the level shown without zoom */
			Vector2i ViewSize;
			/** @brief How many times larger part of the level one or two views can show */
			float MaxSharedZoom;
			/** @brief How many times larger part of the level three or more views can show */
			float MaxSplitZoom;
			/** @brief Size of the screen in pixels of the HUD */
			Vector2f HudSize;
			/** @brief Part of the screen the HUD can be in, in pixels of the HUD */
			Rectf HudSafeArea;
			/** @brief Areas of what is shown only once for all players, in pixels of the HUD, empty if not used */
			Rectf HudSharedAreas[SplitscreenHud::MaxSharedAreas];
			/** @brief Whether the HUD of a player fits into a quarter of the width */
			bool AllowNarrowHud;
			/** @brief Whether the HUD of each player stays in a corner of the screen instead of following the cells */
			bool IsHudFixed;
		};

		/** @brief Line between two cells */
		struct Divider
		{
			/** @brief First end */
			Vector2f From;
			/** @brief Second end */
			Vector2f To;
			/** @brief From 0 if both cells show the same picture to 1 if they are far from each other */
			float Visibility;
		};

		/** @brief Creates a new instance */
		SplitscreenLayout();

		/** @brief Forgets the current state, the next update isn't eased */
		void Reset();
		/** @brief Updates the layout to the current positions, @p views are always on the same indices */
		void Update(const Settings& settings, ArrayView<const ViewInput> views, float timeMult);

		/** @brief Returns the position of the camera in the level, it's the same for views that show the same picture */
		Vector2f GetCamera(std::int32_t index) const {
			return _states[index].Camera;
		}
		/** @brief Returns the place of the cell, the player is there if it doesn't share the view with others */
		Vector2f GetPlace(std::int32_t index) const {
			return _states[index].Place;
		}
		/** @brief Returns how many times larger part of the level is shown than without zoom, it's the same for all views */
		float GetZoom() const {
			return _zoom;
		}
		/** @brief Returns the number of groups the players are divided into */
		std::int32_t GetGroupCount() const {
			return _groupCount;
		}
		/** @brief Returns `true` while a change of the groups is being eased */
		bool IsEasing() const {
			return (_transition < 1.0f);
		}
		/** @brief Returns the group of the player */
		std::int32_t GetGroup(std::int32_t index) const {
			return _states[index].Group;
		}
		/** @brief Returns the area for the HUD of the player, in pixels of the HUD */
		Rectf GetHudArea(std::int32_t index) const {
			return _states[index].HudArea;
		}
		/** @brief Returns the area for a part of the HUD of the player in its cell, in pixels of the HUD */
		Rectf GetHudElementArea(std::int32_t index, HudElement element) const {
			return _huds[index].GetArea(element);
		}

		/**
		 * @brief Returns the corners of the cell
		 *
		 * The cell is convex and can be empty. With @p overlap (size of a pixel) it's larger by about that on the sides it
		 * has common with cells of a higher index, so nothing is left uncovered between them if they are drawn in this order.
		 */
		std::int32_t GetCell(std::int32_t index, Vector2f(&points)[MaxCellPoints], Vector2f overlap = Vector2f(0.0f, 0.0f)) const;
		/** @brief Returns lines between the cells that don't show the same picture */
		std::int32_t GetDividers(Divider(&dividers)[MaxViews * (MaxViews - 1) / 2]) const;
		/** @brief Returns the smallest rectangle around the cell, empty if the cell is empty */
		Rectf GetCellBounds(std::int32_t index) const;

	private:
		// How far the players in a shared view must stay from its edges, relative to half of the view without zoom
		static constexpr float SharedMargin = 0.5f;
		// How far from the middle of the screen two, three and four cells are planned, the players are in the centers of them
		static constexpr float PlaceDistance2 = 0.5f;
		static constexpr float PlaceDistance3 = 0.58f;
		static constexpr float PlaceDistance4 = 0.70710678f;
		// How far apart two players have to go after the split until they are in the centers of their cells
		static constexpr float CenteringRange = 0.6f;
		// Largest group of players in one of two, and of three or more cells
		static constexpr float MaxGroupSize2 = 0.32f;
		static constexpr float MaxGroupSize3 = 0.2f;
		// Groups that already exist can be larger and new ones have to be smaller, so they don't change back and forth
		static constexpr float GroupHysteresis = 1.15f;
		static constexpr float NewGroupHysteresis = 0.9f;
		// Four cells are easier to read when the lines between them are almost straight
		static constexpr float MaxCrossTilt = 0.1f;
		// Longer move in a frame is a warp
		static constexpr float WarpDistance = 64.0f;
		// Frames at 60 FPS the change of groups takes, and the HUD waits after the views were split or merged
		static constexpr float TransitionDuration = 24.0f;
		static constexpr float HudDelay = 12.0f;
		// Three and more players stay divided at least this long, unless they get even farther from each other
		static constexpr float MinGroupDuration = 30.0f;
		// Zooming out has to keep up with the players, otherwise they would get out of the view, it's only limited after a jump
		static constexpr float ZoomInSpeed = 0.06f;
		static constexpr float MaxZoomOutStep = 0.1f;
		static constexpr float MaxEasedZoomOutStep = 0.03f;
		static constexpr float HudSpeed = 0.18f;
		// Distance of two cameras in pixels of the level the line between their cells is fully visible from
		static constexpr float DividerDistance = 48.0f;

		// The difference against the target that fades out during a transition
		struct Residual
		{
			float Angle;
			float Distance;
		};

		struct ViewState
		{
			bool IsActive;
			std::int32_t Group;
			// Index of the view shown instead while the player waits, or -1
			std::int32_t Followed;
			Vector2f Focus;
			Vector2f Camera;
			// Of the focus on the screen before the camera is limited by the level
			Vector2f Offset;
			Vector2f Place;
			// Seed of the whole group, without the limits of the level
			Vector2f GroupPlace;
			Residual OffsetResidual;
			Residual PlaceResidual;
			Rectf HudArea;
			std::int32_t HudOrder;
		};

		struct Group
		{
			std::int32_t Count;
			std::int32_t First;
			Vector2f Min;
			Vector2f Max;
			// The screen is divided by the distance from the seeds, the place of the group is in the center of its cell
			Vector2f Seed;
			Vector2f Place;

			Vector2f GetCenter() const {
				return (Min + Max) * 0.5f;
			}
		};

		ViewState _states[MaxViews];
		std::int32_t _groupCount;
		// Order of the groups around the center and to which quarter turn the four cells are aligned
		std::int32_t _groupOrder;
		std::int32_t _crossTurn;
		float _transition;
		float _groupDuration;
		float _zoom;
		bool _isInitialized;

		// What the HUD is arranged by, delayed after the views
		std::int32_t _hudGroups[MaxViews];
		std::int32_t _hudGroupCount;
		// Direction of the first group in steps, the others are turned with it
		std::int32_t _hudTurn;
		std::int32_t _hudParts[MaxViews];
		float _hudDelay;
		SplitscreenHud _huds[MaxViews];

		bool FindGroups(const Settings& settings, ArrayView<const ViewInput> views, float maxSharedZoom, float maxSplitZoom);
		bool PlaceGroups(Group(&groups)[MaxViews], Vector2f halfView, float neededZoom, float maxZoom, std::int32_t activeCount);
		void UpdateHud(const Settings& settings, ArrayView<const ViewInput> views, float timeMult, bool skipEasing);
		void PlaceHud(const Settings& settings, const ViewInput& view, std::int32_t index, const std::int32_t* present, std::int32_t presentCount,
			std::int32_t order, std::int32_t memberCount, const Rectf& area, bool isColumns, bool isNewCell, float timeMult);

		std::int32_t ClipCell(std::int32_t index, Vector2f overlap, Vector2f(&points)[MaxCellPoints], std::int32_t(&sides)[MaxCellPoints]) const;

		// Part of the screen for the HUD of a group in a direction, in quarters of the screen
		static Recti GetHudPart(std::int32_t groupCount, float angle);
		static Vector2f GetCellCenter(const Group(&groups)[MaxViews], std::int32_t groupCount, std::int32_t index);
		static Vector2f LimitCamera(Vector2f camera, const Rectf& bounds, Vector2f halfWorld);
		static float GetNeededZoom(Vector2f min, Vector2f max, const Rectf& bounds, Vector2f halfView);
		static Residual GetResidual(Vector2f shown, Vector2f target);
		static Vector2f ApplyResidual(Vector2f target, const Residual& residual, float amount, std::int32_t index);
	};
}

#endif
