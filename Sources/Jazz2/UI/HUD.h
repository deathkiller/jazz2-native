#pragma once

#include "Canvas.h"
#include "Font.h"
#include "PerformanceOverlay.h"
#include "../LevelHandler.h"
#include "../PreferencesCache.h"
#include "../Actors/Player.h"
#include "../Input/ControlScheme.h"
#include "../Input/RgbLights.h"
#include "../Rendering/PlayerViewport.h"

#include "../../nCine/Input/InputEvents.h"

#if defined(WITH_ANGELSCRIPT)
namespace Jazz2::Scripting
{
	class LevelScriptLoader;
}

namespace Jazz2::Scripting::Legacy
{
	struct jjCANVAS;
}
#endif

namespace Jazz2::UI
{
	/**
		@brief Player HUD
		
		In-game heads-up display drawn on top of the level. It renders the player's health, score, collected coins and
		gems, active weapon and ammo, boss health, transient level text notifications, and the weapon wheel, as well as
		on-screen touch controls and fade transitions. Individual elements are drawn through overridable `OnDraw*`
		methods so subclasses (e.g., multiplayer) can customize them.
	*/
	class HUD : public Canvas
	{
#if defined(WITH_ANGELSCRIPT)
		friend class Scripting::LevelScriptLoader;
		friend struct Scripting::Legacy::jjCANVAS;
#endif

	public:
#if defined(NCINE_HAS_TOUCH_CONTROLS) && !defined(DOXYGEN_GENERATING_OUTPUT)
		static constexpr float DpadLeft = 0.02f;
		static constexpr float DpadBottom = 0.1f;
		static constexpr float DpadThreshold = 0.09f;
		static constexpr float DpadSize = 0.37f;
		static constexpr float ButtonSize = 0.172f;
		static constexpr float SmallButtonSize = 0.098f;
#endif

		/** @brief Creates a new instance */
		HUD(LevelHandler* levelHandler);
		~HUD();

		void OnUpdate(float timeMult) override;
		bool OnDraw(RenderQueue& renderQueue) override;
#if defined(NCINE_HAS_TOUCH_CONTROLS)
		/** @brief Called when a touch event occurs, allowing the HUD to override actions and movement */
		void OnTouchEvent(const TouchEvent& event, std::uint32_t& overrideActions, Vector2f& overrideMovement);
#endif

		/** @brief Shows a text notification */
		void ShowLevelText(StringView text);
		/** @brief Sets how big the text notification shown now is drawn, 1 by default (a new text resets it) */
		void SetLevelTextScale(float scale);
		/** @brief Shows a notification about coins */
		void ShowCoins(std::int32_t count);
		/** @brief Shows a notification about gems */
		void ShowGems(std::uint8_t gemType, std::int32_t count);

		/** @brief Begins a fullscreen fade-in transition */
		void BeginFadeIn(bool skip);
		/** @brief Shows the level at once, without fading it in from black, as the level editor reveals it in its own way */
		void CancelFadeIn();
		/** @brief Begins a fullscreen face-out transition */
		void BeginFadeOut(float delay = 0.0f);
		/** @brief Returns `true` until the level is fully faded in from black */
		bool IsFadingIn() const;

		/** @brief Returns `true` if weapon wheel is visible */
		bool IsWeaponWheelVisible(std::int32_t playerIndex) const;
		/**
		 * @brief Returns `true` if weapon wheel is held open to choose a weapon
		 *
		 * Unlike @ref IsWeaponWheelVisible(), a short press, which shows the wheel only briefly and switches to the next
		 * weapon, doesn't count, and neither does the wheel fading out once it's released.
		 */
		bool IsWeaponWheelOpen(std::int32_t playerIndex) const;

#if defined(WITH_DYNAMIC_SPLITSCREEN) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Returns sizes of all parts of the HUD of a player, zero if a part isn't shown
		 *
		 * @p sizes are indexed by @ref Rendering::HudElement. They include the distance from the edges the parts are drawn at.
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		virtual void GetElementSizes(Actors::Player* player, ArrayView<Vector2f> sizes);
		/**
		 * @brief Returns areas of parts of the HUD that are shown only once for all players, empty if not shown
		 *
		 * There are at most @ref Rendering::SplitscreenHud::MaxSharedAreas of them.
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		virtual void GetSharedElementAreas(ArrayView<Rectf> areas);
#endif

		/**
		 * @brief Draws the lines between the splitscreen viewports of a level onto a canvas
		 *
		 * The unused quarter of three viewports is blacked out. Shared by the HUD and the pause menu.
		 */
		static void DrawViewportSeparators(Canvas* canvas, LevelHandler* levelHandler, std::uint16_t z, float shadowAlpha, float lightAlpha);

#if defined(NCINE_HAS_TOUCH_CONTROLS)
		/** @brief Rebuilds internal touch button data from current @ref PreferencesCache::TouchButtons configuration */
		void RefreshTouchButtons();
#endif

	protected:
#ifndef DOXYGEN_GENERATING_OUTPUT
		// Doxygen 1.12.0 outputs also private structs/unions even if it shouldn't
#	if defined(NCINE_HAS_TOUCH_CONTROLS)
		struct TouchButtonInfo {
			PlayerAction Action;

			float Left;
			float Top;
			float Width;
			float Height;

			AnimState State;
			std::int32_t CurrentPointerId;
			Alignment Align;
		};
#	endif

		struct Vertex {
			float X, Y;
			float U, V;

			Vertex()
				: X(0.0f), Y(0.0f), U(0.0f), V(0.0f) {}
			Vertex(float x, float y, float u, float v)
				: X(x), Y(y), U(u), V(v) {}
		};

		struct WeaponWheelState {
			SmallVector<std::unique_ptr<RenderCommand>, 0> RenderCommands;
			std::unique_ptr<Vertex[]> Vertices;
			std::int32_t WeaponCount;
			std::int32_t  RenderCommandsCount;
			std::int32_t VerticesCount;
			std::int32_t LastIndex;
			float Anim;
			// The segment tessellation of the last two arc sizes (see DrawWeaponWheelSegment()) - all arcs of a frame
			// but the highlight share one size, and powf() is slow on the consoles
			float SegmentSize[2];
			float SegmentSizePow[2];
#	if defined(WITH_RHI_RDP)
			// The arcs that share a layer and a color, as one list of lines (see DrawWeaponWheelSegment())
			std::unique_ptr<Vertex[]> MergedVertices;
			std::int32_t MergedVerticesCount;
			std::uint16_t MergedLayer;
			Colorf MergedColor;
#	endif
			bool Shown;

			WeaponWheelState();
		};
#endif

		/** @{ @name Constants */

		/** @brief Main layer */
		static constexpr std::uint16_t MainLayer = 100;
		/** @brief Shadow for main layer */
		static constexpr std::uint16_t ShadowLayer = 80;
		/** @brief Font layer */
		static constexpr std::uint16_t FontLayer = 200;
		/** @brief Shadow for font layer */
		static constexpr std::uint16_t FontShadowLayer = 120;
#if defined(NCINE_HAS_TOUCH_CONTROLS)
		/** @brief Touch buttons layer */
		static constexpr std::uint16_t TouchButtonsLayer = 400;
#endif
		/** @brief Detailed performance metrics layer */
		static constexpr std::uint16_t PerformanceMetricsLayer = 450;

		/** @} */
		
#ifndef DOXYGEN_GENERATING_OUTPUT
		LevelHandler* _levelHandler;
		Metadata* _metadata;
		// Indexed copy of the HUD metadata (loaded on demand), used to draw the recolored player character icon
		Metadata* _metadataIndexed;
		Font* _smallFont;

		String _levelText;
		float _levelTextTime;
		float _levelTextScale = 1.0f;
		std::int32_t _coins;
		std::int32_t _gems;
		float _coinsTime;
		float _gemsTime;
		std::uint8_t _gemsLastType;
		float _activeBossTime;
#endif

#if defined(WITH_DYNAMIC_SPLITSCREEN) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Returns `true` if every part of the HUD is drawn into its own area, see @ref Rendering::SplitscreenHud
		 *
		 * A script that draws any of them expects all in a rectangle, as on a screen divided in halves or quarters.
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		bool HasPlacedElements(const Rendering::PlayerViewport& viewport) const;
#endif

		/** @brief Called when some overview information of the player needs to be drawn */
		virtual void OnDrawOverview(const Rectf& view, const Rectf& adjustedView, Actors::Player* player);
		/** @brief Called when health of the player needs to be drawn */
		virtual void OnDrawHealth(const Rectf& view, const Rectf& adjustedView, Actors::Player* player);
		/** @brief Called when score of the player needs to be drawn */
		virtual void OnDrawScore(const Rectf& view, Actors::Player* player);
		/** @brief Called when the timer a level script started for the player needs to be drawn */
		virtual void OnDrawPlayerTimer(const Rectf& view, Actors::Player* player);
		/**
		 * @brief Called instead of health/score/ammo when the player is in @ref PlayerType::Spectate mode
		 *
		 * A spectator has no health, weapons or score of its own, but the parts of the HUD that describe the round
		 * itself still apply - multiplayer draws the leaderboard and the minimap here.
		 */
		virtual void OnDrawSpectate(const Rectf& view, const Rectf& adjustedView, Actors::Player* player);
		/** @brief Called when weapon ammo of the player needs to be drawn */
		virtual void OnDrawWeaponAmmo(const Rectf& adjustedView, Actors::Player* player);
		/** @brief Called when health of the active boss needs to be drawn */
		virtual void OnDrawActiveBoss(const Rectf& adjustedView);
		/** @brief Called when a text notification needs to be drawn */
		virtual void OnDrawLevelText(std::int32_t& charOffset);
		/** @brief Called when a notification about coins of the player needs to be drawn */
		virtual void OnDrawCoins(const Rectf& view, std::int32_t& charOffset);
		/** @brief Called when a notification about gems of the player needs to be drawn */
		virtual void OnDrawGems(const Rectf& view, std::int32_t& charOffset);
		/**
		 * @brief Called when the detailed performance metrics are rebuilt, to add the rows only the level knows
		 *
		 * Runs after the rows every screen has were added, and only when there are new numbers to show - twice
		 * a second - rather than every frame (see @ref PerformanceOverlay).
		 */
		virtual void OnAddPerformanceMetrics(PerformanceOverlay& overlay);
#if defined(NCINE_HAS_TOUCH_CONTROLS)
		/** @brief Called when touch buttons need to be drawn */
		void OnDrawTouchButtons(Actors::Player* player);
		/** @brief Returns `true` and the on-screen bounds of the touch pause button if it's currently visible */
		bool GetTouchPauseButtonRect(Rectf& bounds) const;
#endif
		/**
		 * @brief Returns the whole view narrowed by the configured safe area
		 *
		 * For the few elements that are placed against the view itself rather than against one of the
		 * rectangles @ref OnDraw() hands down - the level text, the frame rate counter. The touch buttons are
		 * deliberately not among them: the user places those where they can be reached and they keep their
		 * own edges (see @relativeref{Jazz2,PreferencesCache::SafeArea}).
		 */
		Rectf GetSafeView() const;
		/** @brief Returns the device the local player pressed an action on last, to show the bindings of */
		Input::InputDeviceType GetLastInputDevice(std::int32_t playerIndex) const;

		/** @brief Draws carrotized health bar (Reforged) */
		void DrawHealthCarrots(float x, float y, std::int32_t health);
		/** @brief Draws a textured element */
		void DrawElement(AnimState state, std::int32_t frame, float x, float y, std::uint16_t z, Alignment align, const Colorf& color,
			float scaleX = 1.0f, float scaleY = 1.0f, bool additiveBlending = false, float angle = 0.0f);
		/** @brief Draws an animation of any metadata, nothing for `nullptr`, with `singleColor` all its pixels in @p color */
		void DrawGraphics(const GraphicResource* res, std::int32_t frame, float x, float y, std::uint16_t z, Alignment align, const Colorf& color,
			float scaleX = 1.0f, float scaleY = 1.0f, bool additiveBlending = false, float angle = 0.0f, bool singleColor = false);
		/** @brief Returns the icon the level gives a weapon, `nullptr` for the icon of the game (see @ref CustomWeaponOptions::HudIcon) */
		const GraphicResource* FindCustomWeaponIcon(Actors::Player* player, WeaponType weapon);
		/** @brief Writes the ammo of a weapon as the screen shows it, returns a view of the buffer or of a literal */
		StringView FormatAmmoCount(Actors::Player* player, WeaponType weapon, char (&buffer)[32]);
		/**
		 * @brief Draws a textured element recolored through a player palette (PaletteRemap shader)
		 *
		 * Returns `false` if it can't (no indexed metadata or the element isn't an indexed sprite) so the caller can
		 * fall back.
		 */
		bool DrawElementWithPalette(AnimState state, std::int32_t frame, float x, float y, std::uint16_t z, Alignment align,
			const Colorf& color, float paletteOffset, float scaleX = 1.0f, float scaleY = 1.0f);
		/** @brief Draws a textured element with clipping */
		void DrawElementClipped(AnimState state, std::int32_t frame, float x, float y, std::uint16_t z, Alignment align,
			const Colorf& color, float clipX, float clipY);
	
	private:
		enum class TransitionState {
			None,
			WaitingForFadeIn,
			FadeIn,
			FadeOut,
			WaitingForFadeOut
		};

		static constexpr std::uint32_t VertexBytes = sizeof(Vertex);
		static constexpr std::uint32_t VertexFloats = VertexBytes / sizeof(float);

		static constexpr float WeaponWheelAnimDuration = 20.0f;
		static constexpr std::int32_t WeaponWheelMaxVertices = 768;
#if defined(WITH_RHI_RDP)
		static constexpr std::int32_t WeaponWheelMaxMergedVertices = 256;
#endif
		// Whether each icon of the weapon wheel gets a dark blot behind it. Nine large blended sprites for a
		// barely visible shade, left out on the Nintendo 64 and by the software renderer with reduced detail.
#if defined(DEATH_TARGET_N64) || defined(RHI_SOFTWARE_REDUCED_DETAIL)
		static constexpr bool WeaponWheelDimsEnabled = false;
#else
		static constexpr bool WeaponWheelDimsEnabled = true;
#endif

#if defined(NCINE_HAS_TOUCH_CONTROLS)
		static constexpr Alignment Fixed = (Alignment)0x40;
		static constexpr Alignment AllowRollover = (Alignment)0x80;

		static constexpr std::int32_t TouchButtonsCount = 11;
		/**
			@brief Reference width the touch layout is measured in, in pixels

			A fixed number, NOT derived from @relativeref{Jazz2,LevelHandler::DefaultWidth} - which it used
			to equal half of, back when that was 720 everywhere. It is the unit the persisted
			@relativeref{Jazz2,PreferencesCache::TouchButtons} offsets are stored in and the one
			`TouchControlsOptionsSection` drags them around in, so it belongs to the config format rather
			than to the view: letting it follow the view bound would have made a layout written on one
			platform land 12.5% out on the 640-wide consoles, and would have put the editor and the runtime
			at odds on the same machine.
		*/
		static constexpr float DefaultRef = 360.0f;
#endif

		float _rgbAmbientLight;
		float _rgbHealthLast;

		WeaponWheelState _weaponWheel[ControlScheme::MaxSupportedPlayers];
		float _rgbLightsAnim;
		float _rgbLightsTime;
		TransitionState _transitionState;
		float _transitionTime;

		PerformanceOverlay _performanceOverlay;

#if defined(NCINE_HAS_TOUCH_CONTROLS)
		TouchButtonInfo _touchButtons[TouchButtonsCount];
		float _touchButtonsTimer;

		// Floating analog joystick state
		bool _joystickActive;
		Vector2f _joystickOrigin;
		Vector2f _joystickCurrent;
		std::int32_t _joystickPointerId;
		float _joystickMaxRadius;
#endif

		AnimState GetCurrentWeapon(Actors::Player* player, WeaponType weapon, Vector2f& offset);
		void DrawWeaponWheel(const Rectf& view, Actors::Player* player, Vector2f centerOffset);
		void UpdateWeaponWheel(float timeMult);
		bool PrepareWeaponWheel(Actors::Player* player, std::int32_t& weaponCount);
		static std::int32_t GetWeaponCount(Actors::Player* player);
		void DrawWeaponWheelSegment(WeaponWheelState& state, float x, float y, float width, float height, std::uint16_t z, float minAngle, float maxAngle, const Texture& texture, const Colorf& color);
		void DrawWeaponWheelSegmentFill(WeaponWheelState& state, float x, float y, float width, float height, std::uint16_t z, float minAngle, float maxAngle, const Texture& texture, const Colorf& color);
		static std::int32_t GetWeaponWheelSegmentCount(WeaponWheelState& state, float size, float angleRange);
		static Vertex* AllocateWeaponWheelVertices(WeaponWheelState& state, std::int32_t vertexCount);
		void DrawWeaponWheelMesh(WeaponWheelState& state, const Vertex* vertices, std::int32_t vertexCount, PrimitiveType primitiveType, std::uint16_t z, const Texture& texture, const Colorf& color);

#if defined(NCINE_HAS_TOUCH_CONTROLS)
		TouchButtonInfo MakeTouchButton(PlayerAction action, AnimState state, Alignment align, float edgeX, float edgeY, float w, float h);
		TouchButtonInfo CreateTouchButton(PlayerAction action, AnimState state, Alignment align, float x, float y, float w, float h);
		bool IsOnButton(const TouchButtonInfo& button, float x, float y);
		void DrawJoystick(float centerX, float centerY, float outerRadius, float innerRadius, float thumbX, float thumbY, float opacity);
		static TouchButtonSlot GetTouchButtonSlot(std::uint32_t buttonIndex);
#endif

		void UpdateRgbLights(float timeMult, Rendering::PlayerViewport* viewport);
		static Color ApplyRgbGradientAlpha(Color color, std::int32_t x, std::int32_t y, float animProgress, float ambientLight);
		static AuraLight KeyToAuraLight(Keys key);

		/** @brief Returns `true` while the in-game menu or the console is open, which the detailed performance metrics give way to */
		bool IsPerformanceOverlayHidden() const;
	};
}