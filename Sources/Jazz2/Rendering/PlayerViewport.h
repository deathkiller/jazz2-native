#pragma once

#include "../LevelHandler.h"
#include "LightingRenderer.h"
#include "CombineRenderer.h"
#include "BlurRenderPass.h"
#include "XRayMaskRenderer.h"
#include "SplitscreenLayout.h"
#include "ViewRescalePass.h"

namespace Jazz2::Rendering
{
	/**
		@brief Player viewport
		
		Owns the on-screen region rendered for a single player together with its full render pipeline: the
		scene viewport and camera that follows a target actor, the @ref LightingRenderer, the chain of
		@ref BlurRenderPass passes, and the @ref CombineRenderer. Also drives per-frame camera movement,
		shake, overrides and ambient light.
	*/
	class PlayerViewport
	{
	public:
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Hide these members from documentation before refactoring
		LevelHandler* _levelHandler;
		Actors::ActorBase* _targetActor;

		std::unique_ptr<CombineRenderer> _combineRenderer;

#if defined(RHI_CAP_POSTPROCESSING)
		// Lighting render target + bloom blur chain. Only the full post-processing tier (shaders AND
		// framebuffers, see RhiFwd.h) renders lighting into an off-screen buffer and blurs it; the direct
		// tier renders the scene straight to the screen buffer and composites the CPU lightmap instead
		std::unique_ptr<LightingRenderer> _lightingRenderer;
		std::unique_ptr<Viewport> _lightingView;
		std::unique_ptr<Texture> _lightingBuffer;
		BlurRenderPass _downsamplePass;
		BlurRenderPass _blurPass2;
		BlurRenderPass _blurPass1;
		BlurRenderPass _blurPass3;
		BlurRenderPass _blurPass4;
#endif
#if defined(TILEMAP_LAYER_EFFECTS)
		// What the special tile layers (see Tiles::LayerRendererType::XRay and ::BlurBehind) need from this viewport:
		// the coverage of the actors behind the x-ray layers, rendered before the scene, and the blurred scene behind
		// the blur layers, rendered in the middle of it (see Viewport::AddSplitPass()). Allocated only for a level
		// that has such a layer. Declared before the scene view, which is destroyed first and lets go of the passes.
		Tiles::LayerEffectsTarget _layerEffects;
		std::unique_ptr<XRayMaskRenderer> _xrayMaskRenderer;
		std::unique_ptr<Viewport> _xrayMaskView;
		std::unique_ptr<Texture> _xrayMaskBuffer;
		BlurRenderPass _behindCopyPass;
		BlurRenderPass _behindDownsamplePass;
		BlurRenderPass _behindBlurPass1;
		BlurRenderPass _behindBlurPass2;
#endif
		// The water in front of a layer behind the others, drawn in the middle of the scene (see DrawWater())
		RenderCommand _waterCommand;
#if defined(RHI_CAP_POSTPROCESSING)
		// The copy of the scene below the water the water is drawn over, taken in the middle of the scene, allocated only
		// for a level whose water may be there - a split pass of the scene view, and its bit
		BlurRenderPass _waterCopyPass;
		std::uint32_t _waterCopyPasses;
#endif

		std::unique_ptr<Viewport> _view;
		std::unique_ptr<Texture> _viewTexture;	// Scene render target for the full tier; unused (null) on the direct tier
		std::unique_ptr<Camera> _camera;

		Rectf _viewBounds;
		Vector2f _cameraPos;
		Vector2f _cameraLastPos;
		Vector2f _cameraDistanceFactor;
		// Vertical follow anchor for the deadzone (see UpdateCamera): the camera holds this Y while the player makes
		// only small vertical movements, so bumps on uneven ground don't jolt the view.
		float _cameraViewCenterY;
		// Direction (-1 or 1) the lead of a small view points in, and how long a standing player has been facing
		// the other way (see UpdateCamera)
		float _lookAheadDirectionX;
		float _lookAheadTurnTime;
		// The original's camera: the lead's own step per axis (px per tick), how far the player travelled in the last
		// tick (the camera trails it), and the keys and speed it read in the previous frame
		Vector2f _legacyLeadStep;
		Vector2f _legacyCameraTrail;
		float _legacyCameraSpeed;
		float _legacyCameraDrop;
		std::int32_t _legacyCameraDirection;
		// The pan of looking up or down, and the shake after a buttstomp landed: ticks left and the offset it adds
		float _legacyLookOffset;
		float _legacyQuakeTicks;
		Vector2f _legacyQuakeOffset;
		// The shake as drawn, eased towards the offset
		Vector2f _legacyQuakeShown;
		float _legacyQuakeAccum;
		// How far the reforged camera has moved off its look-ahead onto the target itself, from 0 to 1, while the weapon
		// wheel is held open (see UpdateCamera)
		float _centerOnTargetProgress;
		// Where the view settles once it's fully on the target, relative to where it is now (zero once it's there, and
		// with the original's camera, which never moves onto it). HUD::DrawWeaponWheel() draws the wheel there, so it
		// opens around the player and rides the view to the middle instead of the player sliding in under it.
		Vector2f _centerOnTargetOffset;
		float _shakeDuration;
		Vector2f _shakeOffset;
		// The center of the view a script fixed on an axis (cameraFreeze() of JJ2+, see _cameraFixedX), and where the camera
		// eases from towards where it should be since then, how far it got from 0 to 1 (see UpdateCamera()) - the camera is
		// in whole pixels, so where it started can't be told from where it is
		Vector2f _cameraFixedPos;
		Vector2f _cameraEaseFrom;
		float _cameraEaseProgress;
		float _ambientLightTarget;
		Vector4f _ambientLight;
		// How many view pixels a world pixel takes, 1 except the editor's free camera and a view transition
		float _cameraScale;
		// Scale a view transition eases from and its progress from 0 to 1, see StartViewTransition()
		float _zoomFrom;
		float _zoomProgress;
		bool _zoomHeld;
		// Bounds in the coordinates of the HUD, see LevelHandler::ViewportSetup
		Rectf _hudBounds;
		// Whether the camera stays where it's put (see SetFreeCamera()) instead of following the target actor
		bool _freeCamera;
		// Whether the free camera belongs to somebody who only watches, see GetGameViewSize()
		bool _isObserverCamera;
		// Whether a script fixed the camera on each axis, see _cameraFixedPos
		bool _cameraFixedX, _cameraFixedY;
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		// Whether only a cell of the view is shown, all of this is set by DynamicSplitscreen
		bool _isInCell;
		// Whether the view is shown, or somebody else's is shown instead, because they are the same
		bool _isCellShown;
		// How many times larger part of the level is shown than without zoom
		float _cellZoom;
		// Ambient light level as drawn, also depends on the other players nearby
		float _cellAmbientLight;
		// Part of the level visible in the cell
		Rectf _cellArea;
		// Area for the HUD of the player, and for each part of it
		Rectf _cellHudArea;
		Rectf _cellHudElements[SplitscreenHud::ElementCount];
		// What the camera should show in the center if there was only one view, without the limits of the level
		Vector2f _cameraFocusPos;
		Recti _cellBounds;
		// The combined image if it isn't drawn straight into the scene - the cell is drawn from it, or it's rescaled first
		std::unique_ptr<Texture> _outputBuffer;
		std::unique_ptr<Viewport> _outputView;
		std::unique_ptr<Camera> _outputCamera;
		// Only if every view is rescaled on its own, see LevelHandler::_rescalesViews
		std::unique_ptr<ViewRescalePass> _rescalePass;
#endif
#endif

		/**
		 * @brief Creates a new instance
		 *
		 * @param levelHandler  Level handler that owns the viewport
		 * @param targetActor   Actor the camera follows
		 */
		PlayerViewport(LevelHandler* levelHandler, Actors::ActorBase* targetActor);

		/**
		 * @brief Initializes the viewport
		 *
		 * @param sceneNode   Root node of the rendered scene
		 * @param outputNode  Node the resulting image is attached to
		 * @param bounds      Bounds of the viewport
		 * @param viewSize    Size of the rendered view, it's larger than the bounds if the view is zoomed out
		 * @param isInCell    Whether only a cell of the view will be drawn by @ref DynamicSplitscreen
		 */
		bool Initialize(SceneNode* sceneNode, SceneNode* outputNode, Recti bounds, Vector2i viewSize, bool isInCell = false);
		/** @brief Registers the viewport and its render passes into the viewport chain */
		void Register();

		/** @brief Returns bounds of the viewport in the scene, empty until it's initialized */
		Rectf GetBounds() const;
		/** @brief Returns bounds of the viewport in the coordinates of the HUD, empty until it's initialized */
		Rectf GetHudBounds() const;
		/** @brief Returns the area for the HUD of the player, the same as @ref GetHudBounds() unless only a cell of the view is shown */
		Rectf GetHudArea() const;
		/** @brief Returns `true` if only a cell of the view is shown, see @ref DynamicSplitscreen */
		bool IsInCell() const {
#if defined(WITH_DYNAMIC_SPLITSCREEN)
			return _isInCell;
#else
			return false;
#endif
		}
		/** @brief Returns `false` if the view of another player is shown instead, because both would be the same */
		bool IsShown() const {
#if defined(WITH_DYNAMIC_SPLITSCREEN)
			return (!_isInCell || _isCellShown);
#else
			return true;
#endif
		}
		/** @brief Returns size of the view without zoom of @ref DynamicSplitscreen, which the level is limited by */
		Vector2i GetUnzoomedViewSize() const;
		/** @brief Returns the part of the level that can be seen in the view, empty if it's not shown */
		Rectf GetVisibleArea() const;
		/** @brief Returns ambient light as drawn */
		Vector4f GetShownAmbientLight() const;
#if defined(WITH_DYNAMIC_SPLITSCREEN) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Places the camera of a view only a cell of which is shown
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		void PlaceCellCamera(Vector2f cameraPos, Vector2f shakeOffset);
		/**
		 * @brief Returns the image the cell is drawn from
		 *
		 * If @p isRescaled is set, it's exactly the part of the level shown on the screen in its resolution, otherwise more
		 * of it in the pixels of the level.
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		const Texture* GetCellImage(bool& isRescaled) const;
		/**
		 * @brief Rescales only the given part of the view, relative to its size, everything shown has to be in it
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		void UpdateRescaledCell(const Rectf& visiblePart);
		/**
		 * @brief Converts a position in the level to a position in the coordinates of the HUD
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		Vector2f WorldToHud(Vector2f worldPos) const;
		/**
		 * @brief Returns the area for a part of the HUD of the player, empty if it isn't shown
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		Rectf GetHudElementArea(HudElement element) const {
			return _cellHudElements[(std::int32_t)element];
		}
#endif
		/** @brief Returns size of the viewport */
		Vector2i GetViewportSize() const;
#if defined(RHI_CAP_POSTPROCESSING)
		/** @brief Returns the most blurred level of the blur chain, or `nullptr` if blur effects are disabled */
		Texture* GetBlurredTarget() const;
#endif
		/** @brief Returns the actor the camera follows */
		Actors::ActorBase* GetTargetActor() const;
#if defined(TILEMAP_LAYER_EFFECTS)
		/** @brief Returns what the special tile layers need from this viewport */
		Tiles::LayerEffectsTarget* GetLayerEffectsTarget() {
			return &_layerEffects;
		}
#endif
		/** @brief What the water needs, in the pixels of the view, shared by the combine pass and the water in the middle of the scene */
		struct WaterView
		{
			/** @brief Size of the view, see @ref GetWaterViewSize() */
			Vector2f ViewSize;
			/** @brief Waterline from the top edge of the view, negative when all of it is under the water */
			float Level;
			/** @brief Animation time of the wave, the ripple and the rays */
			float Time;
			/** @brief Position of the camera */
			Vector2f CameraPos;
			/** @brief Phases of the four sines of the wave at the left edge of the view, in cycles (`uWavePhase`) */
			Vector4f WavePhase;
			/** @brief Offset of the displacement lookup, the phase of the ripple at the top edge and the time axis of the low-power rays (`uWaterBase`) */
			Vector4f Base;
			/** @brief Noise coordinate of the low-power rays at the top left corner (`uRaysBase`) */
			float RaysBase;
		};

		/** @brief Returns what the water needs in the current frame */
		WaterView GetWaterView() const;
		/** @brief Returns size of the view the camera draws in, which the water is measured in, at least a pixel */
		Vector2f GetWaterViewSize() const;
		/** @brief Returns the waterline from the top edge of the view, see @ref WaterView::Level */
		float GetViewWaterLevel() const;
		/** @brief Returns `true` if the water is drawn in the middle of the scene in the current frame, see @ref DrawWater() */
		bool IsWaterInScene() const;
		/** @brief Returns `true` if the viewport has what the water in the middle of the scene needs, or there's nothing to have */
		bool HasWaterPasses() const;
		/**
		 * @brief Adds the water to the scene, while it's visited
		 *
		 * The water in front of a layer behind the others is drawn at its depth (see @ref LevelHandler::GetWaterDepth()), just
		 * before the nearest layer in front, so all of that layer and the layers in front of it are drawn over it as they are.
		 * On the shader tier it's drawn over a copy of the scene taken just before, the combine pass then adds the lighting to
		 * all of it and the darkness above deep water. Does nothing if the combine pass draws the water in front of everything.
		 */
		void DrawWater(RenderQueue& renderQueue);
		/** @brief Called at the end of each frame */
		void OnEndFrame();
		/** @brief Updates the camera position */
		void UpdateCamera(float timeMult);
		/** @brief Shakes the camera view for a given duration */
		void ShakeCameraView(float duration);
		/** @brief Fixes the camera at a position of the level, or lets it follow the target actor again, on each axis, see @ref ILevelHandler::OverrideCameraView() */
		void OverrideCamera(CameraOverride modeX, float x, CameraOverride modeY, float y, bool centered, bool instant);
		/** @brief Instantly moves the camera to the target actor */
		void WarpCameraToTarget(bool fast);
		/** @brief Places the look-ahead where it rests for the target actor as it stands now, instead of easing into it */
		void ResetLookAhead();

		/**
		 * @brief Makes the camera a free one, centered at a given position of the level and zoomed by a given scale
		 *
		 * The camera then stays where it's put, not limited by the level bounds, and doesn't need a target actor.
		 * A scale above 1 zooms in, one view pixel is `1 / scale` world pixels. The level editor moves its camera
		 * this way. With @p isObserver, how much of the level is shown doesn't change what happens in it, see
		 * @ref GetGameViewSize().
		 */
		void SetFreeCamera(Vector2f center, float scale, bool isObserver = false);
		/** @brief Makes the camera follow the target actor again, at the scale of the game */
		void SetFollowCamera();
		/**
		 * @brief Zooms the follow camera from a given scale to the scale of the game
		 *
		 * The view is shown at the size it was before - a scale above 1 for a view that got larger - and eases to its
		 * own. With @p held the scale stays at @p fromScale until @ref ReleaseViewTransition() is called.
		 */
		void StartViewTransition(float fromScale, bool held);
		/** @brief Lets a view transition held by @ref StartViewTransition() go on */
		void ReleaseViewTransition();
		/** @brief Places the camera of the view where its position is, at its scale */
		void ApplyCameraView();
		/** @brief Returns half of the part of the level the follow camera shows, in whole pixels of the view at the scale of the game */
		Vector2f GetHalfWorldViewSize() const;
		/** @brief Returns `true` if the camera is a free one, see @ref SetFreeCamera() */
		bool IsFreeCamera() const {
			return _freeCamera;
		}
		/** @brief Returns the center of the view in the level */
		Vector2f GetCameraCenter() const {
			return _cameraPos;
		}
		/** @brief Returns how many view pixels a world pixel takes, 1 in the game */
		float GetCameraScale() const {
			return _cameraScale;
		}
		/** @brief Returns the size of the part of the level the view shows */
		Vector2f GetWorldViewSize() const;
		/** @brief Returns the size of the part of the level that has to be alive because of the view, it doesn't depend on the zoom of somebody who only watches */
		Vector2f GetGameViewSize() const;
		/** @brief Converts a position in the level to a position in the view, in pixels from its top left corner */
		Vector2f WorldToView(Vector2f worldPos) const;
		/** @brief Converts a position in the view, in pixels from its top left corner, to a position in the level */
		Vector2f ViewToWorld(Vector2f viewPos) const;

		/**
		 * @brief Returns the ambient light level split into the channels of the lighting buffer
		 *
		 * The intensity (up to 1) in X and the brightness in Y - light above full brightens the view and lifts dark
		 * colors as JJ2+ does with lighting above 100, by the brightness the lights add (see `Combine.shader`).
		 */
		static Vector2f GetAmbientLightChannels(float ambientLevel)
		{
			return Vector2f(std::min(ambientLevel, 1.0f), std::clamp((ambientLevel - 1.0f) / AmbientBrightnessScale, 0.0f, 1.0f));
		}

	private:
		// Brightness of the lighting buffer per ambient light level above full, `Combine.shader` scales the colors by
		// 1 + 0.607 * brightness
		static constexpr float AmbientBrightnessScale = 0.607f;
		// The ambient light moves towards its target by 1/64 per tick of 70 a second, as in JJ2+, up to 127/64
		static constexpr float AmbientLightStep = (70.0f / 60.0f) / 64.0f;
		static constexpr float MaxAmbientLight = 127.0f / 64.0f;
		// Below this focus speed there is no look-ahead - the camera stays exactly on the player, so slow nudging or
		// pushing keeps the player perfectly centered and pixel-crisp. Above it the lead eases in, scaled by the excess.
		static constexpr float CameraStickSpeed = 1.0f;
		// Look-ahead distance per unit of (excess) player speed - how far ahead, in pixels, the camera leads at speed.
		// ~2x the old camera's lead (a full-speed walk now leads ~65px); raise for an even bigger lead.
		static constexpr float LookAheadFactorX = 22.0f;
		static constexpr float LookAheadFactorY = 14.0f;
		// The look-ahead is capped at this fraction of the half-view, so very high speeds (dashing/falling) can't shove
		// the player too far toward the screen edge.
		static constexpr float MaxLookAheadFraction = 0.4f;
		// Per-frame rate at which the look-ahead eases toward its target (cumulative + smooth - it never snaps in/out).
		static constexpr float LookAheadSmoothing = 0.04f;
		// A view at most half the default width (LevelHandler::DefaultWidth - the Nintendo 64's 320x240, a player's
		// quarter of a splitscreen) shows so little of what is ahead that a lead proportional to the speed leaves the
		// player standing centred with nothing to see and running into what the view has not shown yet. So a small
		// view always leads, in the direction the player faces, and further while moving (see IsSmallView()).
		//
		// The lead held while standing, as a fraction of the half-view - 40 px of a 320 px view.
		static constexpr float SmallViewIdleLeadFraction = 0.25f;
		// Cap of the whole lead in a small view, the resting lead plus the usual speed lead, in place of
		// MaxLookAheadFraction - 96 px of a 320 px view, which still leaves the player 64 px from the edge behind it.
		static constexpr float SmallViewMaxLookAheadFraction = 0.6f;
		// How long (in frames at 60 FPS) a standing player has to face the other way before the lead follows, so
		// turning round to shoot does not swing the view back and forth. Moving turns it at once.
		static constexpr float SmallViewTurnDelay = 30.0f;
		// How long (in frames at 60 FPS) the view takes to move off the look-ahead onto the player while the weapon
		// wheel is held open, so the wheel ends up in the middle of the view, and how long it takes to go back once
		// the wheel is released. Both are eased in and out; the wheel moves along (see _centerOnTargetOffset).
		static constexpr float CenterOnTargetDuration = 16.0f;
		static constexpr float CenterOnTargetReturnDuration = 30.0f;
		// Vertical deadzone: the camera holds its Y while the player stays within +-this many pixels of it, so small
		// bumps (steps, slopes, landing jitter) don't move the view; it snaps to follow once the player leaves the band.
		static constexpr float VerticalDeadzone = 24.0f;
		// Within the deadzone the camera recenters toward the player at this per-frame rate - slow, so brief bumps are
		// ignored, but it doesn't stay offset after a jump. Freezes once within VerticalRecenterThreshold px to avoid a
		// pixel-by-pixel crawl.
		static constexpr float VerticalRecenter = 0.05f;
		static constexpr float VerticalRecenterThreshold = 4.0f;
		// How long (in frames at 60 FPS) the camera takes to get where a script fixed it, or back onto the target, unless
		// it's instant - "roughly half a second" in JJ2+
		static constexpr float CameraFixEaseDuration = 30.0f;
		// Frames at 60 FPS a view transition takes, see StartViewTransition()
		static constexpr float ViewTransitionDuration = 54.0f;

		// --- The original's camera, used when PreferencesCache::EnableReforgedCamera is off ---
		// Measured off the original tick by tick; see the camera section of Docs/MovementAccuracyReference.dox. All
		// per one of the original's 70 Hz ticks.
		//
		// Horizontal lead aimed at per px/tick of speed in the direction held: 32 walking, 128 dashing
		static constexpr float LegacyCameraLeadPerSpeed = 8.0f;
		// Limits the lead's step eases towards: with the direction held, nothing held or the lead on the wrong side,
		// and the direction held against the travel
		static constexpr float LegacyCameraStepHeld = 1.0f;
		static constexpr float LegacyCameraStepReleased = 2.0f;
		static constexpr float LegacyCameraStepReversed = 4.0f;
		// The buttstomp drop runs at the fast limit for its first 16 px, and returns at it
		static constexpr float LegacyCameraDropFastRange = 16.0f;
		// Travel in a tick beyond this is a teleport, not something to trail
		static constexpr float LegacyCameraMaxTrail = 64.0f;

		/** @brief Returns `true` if the view is at most half the default width, which makes the camera lead further */
		bool IsSmallView() const;
#if defined(TILEMAP_LAYER_EFFECTS)
		/** @brief Allocates or releases the passes the special tile layers of the level need */
		void InitializeLayerEffects(std::int32_t width, std::int32_t height);
#endif
	};
}