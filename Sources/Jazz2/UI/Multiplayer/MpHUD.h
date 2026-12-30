#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../HUD.h"
#include "../../Multiplayer/MpLevelHandler.h"
#include "../../Rendering/PolylineRenderer.h"

namespace Jazz2::UI::Multiplayer
{
	/**
		@brief Player HUD for multiplayer
		
		Multiplayer-specific extension of @ref HUD. It overrides the overview and score drawing to show
		multiplayer information such as the player's position in the current round, and adds a centered countdown
		display.
	*/
	class MpHUD : public HUD, public Jazz2::Multiplayer::GameModes::IGameModeHUD
	{
	public:
		/** @brief Creates a new instance */
		MpHUD(Jazz2::Multiplayer::MpLevelHandler* levelHandler);

		void OnUpdate(float timeMult) override;
		bool OnDraw(RenderQueue& renderQueue) override;

#if defined(WITH_DYNAMIC_SPLITSCREEN) || defined(DOXYGEN_GENERATING_OUTPUT)
		void GetElementSizes(Actors::Player* player, ArrayView<Vector2f> sizes) override;
		void GetSharedElementAreas(ArrayView<Rectf> areas) override;
#endif

		/** @brief Shows countdown text in the middle of the screen */
		void ShowCountdown(std::int32_t secsLeft);

	protected:
		void OnDrawOverview(const Rectf& view, const Rectf& adjustedView, Actors::Player* player) override;
		void OnDrawScore(const Rectf& view, Actors::Player* player) override;
		void OnDrawSpectate(const Rectf& view, const Rectf& adjustedView, Actors::Player* player) override;
		void OnAddPerformanceMetrics(PerformanceOverlay& overlay) override;

		/** @brief Draws the position of the player in the current round (also serves as @ref IGameModeHUD::DrawPositionInRound) */
		void DrawPositionInRound(const Rectf& view, Actors::Player* player) override;
		void DrawTargetArrow(const Rectf& view, Actors::Player* player, Vector2f targetPos, const Colorf& color) override;
		float GetTeamScoreSpacing() const override {
			return TeamScoreSpacing * _hudScale;
		}
		Rectf GetTeamScoreArea(const Rectf& view) const override;

		/** @brief Draws the minimap in the top-right corner, in any game mode with a track, if the server allows it */
		void DrawMinimap(const Rectf& view, Actors::Player* player);
		/** @brief Returns `true` if the minimap is shown, except for whether the track was already traced */
		bool IsMinimapShown() const;
		/** @brief Returns the size of the minimap, @p sizeReference is the size of the view it belongs to */
		Vector2f GetMinimapSize(Vector2f sizeReference) const;

		/** @brief Draws the final standings of the round in the middle of the screen while the round is ending */
		void DrawRoundResults();

		// IGameModeHUD - drawing surface used by the hosted game mode to render its part of the HUD
		void DrawHudText(Jazz2::Multiplayer::GameModes::GameModeFontType font, StringView text, float x, float y, float shadowOffsetY,
			Alignment alignment, const Colorf& color, float scale, float charSpacing,
			float angleOffset, float variance, float speed) override;
		void DrawHudIcon(Jazz2::Multiplayer::GameModes::GameModeHudIcon icon, float x, float y, float shadowOffsetY,
			Alignment alignment, const Colorf& color, float scaleX, float scaleY) override;

	private:
		static constexpr float TeamScoreSpacing = 54.0f;

		// Animation state of the spectator HUD of one local player
		struct SpectateHudState {
			float Shown;					// 0 to 1, the controls slide in when spectating starts
			float SwitchAnim;				// 1 to 0 after the camera switched to another player or back to the free camera
			float JoinAnim;					// 0 to 1, the join panel fades in while Fire is held or the request is pending
			float JoinProgress;				// Smoothed progress of the hold
			float FocusAnim;				// 0 to 1, the frame closes in while an admin keeps the camera locked onto a player
			std::uint32_t FollowedActorId;
			std::int32_t SwitchDirection;

			SpectateHudState();
		};

		Font* _mediumFont;
		String _countdownText;
		float _countdownTimeLeft;
		float _hudScale;	// 1.0 normally, < 1.0 in splitscreen so the multiplayer HUD elements take less space
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		// Whether the HUD of a cell is being drawn, and whether it's the one that shows what is common for all players
		bool _isDrawingCell;
		bool _drawsSharedElements;
#endif
		SpectateHudState _spectateHud[ControlScheme::MaxSupportedPlayers];
		Metadata* _menuMetadata;	// The gamepad button glyphs, loaded the first time they're shown

		// Cached smoothed minimap track centerline (in tile coordinates), rebuilt only when the checkpoints change.
		// The actual thick-line mesh is rebuilt each frame from this (cheap) because it depends on the view.
		SmallVector<Vector2f, 0> _minimapPoints;
		SmallVector<std::int32_t, 0> _minimapRunOffsets;	// Start index of each run; the last entry is the total count
		std::uint32_t _minimapCacheKey;
		Rendering::PolylineRenderer _minimapLine;			// Draws the line mesh, its vertices and commands are rebuilt every frame
		// Direct rendering tier only: the whole track rasterized once into textures the size of the minimap box
		// (the line, and its thicker shadow), drawn as two sprites a frame - see RefreshMinimapTrackTextures()
		std::unique_ptr<Texture> _minimapTrackTexture;
		std::unique_ptr<Texture> _minimapTrackShadowTexture;
		std::uint32_t _minimapTrackTextureKey = 0;
		Vector2i _minimapTrackTextureSize;

		// Client: smoothed minimap positions of remote players, far ones are updated only a few times per second
		struct MinimapDot {
			Vector2f Pos;
			Vector2f Velocity;
			Vector2f Target;
			bool IsSeen;
		};
		HashMap<std::uint32_t, MinimapDot> _minimapDots;

		/** @brief Moves the smoothed minimap positions of remote players towards their actors */
		void UpdateMinimapDots(float timeMult);
		/** @brief Advances the animations of the spectator HUD of every local player */
		void UpdateSpectateHud(float timeMult);
		/** @brief Returns the scale of the multiplayer HUD in the given view, smaller in splitscreen */
		float GetHudScale(const Rectf& view) const;

		/**
		 * @brief Draws the spectator controls along the bottom edge, the watched player and the join progress
		 *
		 * The bindings are those of the device the player used last (see @ref GetLastInputDevice()), so a player on
		 * a gamepad sees its buttons, on a keyboard its keys and on a touchscreen the touch buttons.
		 */
		void DrawSpectateControls(const Rectf& view, const Rectf& adjustedView, Actors::Player* player);
		// Names of players, their health and ping for an admin who zoomed the view, and a frame around the one under the pointer
		void DrawPlayerTags(const Rectf& view);
		/**
		 * @brief Draws the bindings of the actions on the given device in a row, returns their width
		 *
		 * Nothing is drawn with @p alpha at zero, only measured. A stick bound to several of the actions is shown
		 * once for all of them, and on touch controls the directions share the D-pad.
		 */
		float DrawActionBinding(ArrayView<const PlayerAction> actions, std::int32_t playerIndex, Input::InputDeviceType device,
			float x, float centerY, float scale, float alpha);
		/** @brief Draws a key as a keycap, returns its width */
		float DrawKeycap(Keys key, float x, float centerY, float scale, float alpha);

		/** @brief Rebuilds the cached smoothed track centerline if the checkpoints changed */
		void RefreshMinimapTrack(Jazz2::Multiplayer::MpLevelHandler* mpLevelHandler);
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		/** @brief Returns the viewport of a local player, or `nullptr` */
		const Rendering::PlayerViewport* GetPlayerViewport(const Actors::Player* player) const;
		/** @brief Returns `true` for the viewport that draws what is shown only once for all players of a dynamic splitscreen */
		bool HasSharedElements(const Rendering::PlayerViewport& viewport) const;
#endif
		/** @brief Draws a smoothed thick polyline as a triangle-strip mesh */
		void DrawMinimapTrackLine(const Vector2f* points, std::int32_t count, Vector2f offset, float halfThickness, std::uint16_t z, const Colorf& color);
		/**
		 * @brief Rebuilds the rasterized track textures for the given box size and projection, if anything changed
		 *
		 * The fixed-function consoles have no mesh-sprite program for the strip @ref DrawMinimapTrackLine() draws,
		 * and drawing the up to a thousand segments as individual quads cost the PSP two thirds of its frame rate.
		 * The track is static in minimap space, so it is rasterized on the CPU once (an antialiased thick polyline
		 * into an alpha mask the size of the box, at the line's thickness and again at the shadow's) and only redone
		 * when the track or the box changes.
		 */
		void RefreshMinimapTrackTextures(std::int32_t boxWidth, std::int32_t boxHeight, Vector2f localOrigin, Vector2f worldMin, float scale, float lineHalfThickness, float shadowHalfThickness);
	};
}

#endif