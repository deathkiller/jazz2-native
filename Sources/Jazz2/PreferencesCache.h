#pragma once

#include "../Main.h"
#include "WeaponType.h"
#include "../nCine/AppConfiguration.h"
#include "../nCine/Base/HashMap.h"
#include "../nCine/Primitives/Rect.h"

#include <Containers/StaticArray.h>

using namespace Death::Containers;
using namespace nCine;

namespace Jazz2
{
	/**
		@brief Universally unique identifier (16 bytes)
		
		Fixed 16-byte array used as a stable identity, such as the unique player and server IDs persisted in
		@ref PreferencesCache.
	*/
	using Uuid = StaticArray<16, std::uint8_t>;

	/**
		@brief Rescale mode
		
		Selects the post-processing filter applied when the internal viewport is scaled to the output
		resolution, ranging from pixel-perfect to upscalers (HQ2×, 3×BRZ, SABR, CleanEdge) and CRT
		emulation. @ref TypeMask isolates the filter while @ref UseAntialiasing is an independent flag.
	*/
	enum class RescaleMode {
		None,						/**< None/Pixel-perfect */
		HQ2x,						/**< HQ2× */
		_3xBrz,						/**< 3×BRZ */
		CrtScanlines,				/**< CRT Scanlines */
		CrtShadowMask,				/**< CRT Shadow Mask */
		CrtApertureGrille,			/**< CRT Aperture Grille */
		Monochrome,					/**< Monochrome */
		Sabr,						/**< SABR */
		CleanEdge,					/**< CleanEdge */

		Count,						/**< Count of rescale modes */

		TypeMask = 0x0f,			/**< Mask for the rescale mode */
		UseAntialiasing = 0x80		/**< Antialiasing should be applied */
	};

	DEATH_ENUM_FLAGS(RescaleMode);

	/**
		@brief Weapon wheel style
		
		Controls whether the radial weapon selection wheel is available and, when enabled, whether it
		also displays the remaining ammo count for each weapon.
	*/
	enum class WeaponWheelStyle : std::uint8_t {
		Disabled,					/**< Disabled */
		Enabled,					/**< Enabled */
		EnabledWithAmmoCount		/**< Enabled with Ammo count */
	};

	/**
		@brief How much the performance metrics overlay shows

		@ref Basic is the frame rate alone (with the round trip time in online multiplayer), which is all the option
		ever used to show. @ref Detailed adds where the time of a frame goes - the phases of the frame on the CPU, the
		GPU time or whatever the graphics hardware can tell instead, the draw calls and the memory - averaged over half
		a second, see @ref nCine::FrameStatistics.
	*/
	enum class PerformanceMetricsLevel : std::uint8_t {
		Off,						/**< Hidden */
		Basic,						/**< Frame rate only */
		Detailed					/**< Frame rate and a breakdown of the frame */
	};

	/**
		@brief Particle quality

		Scales the debris and weather particle effects (see @ref Tiles::TileMap::CreateDebris() and its
		siblings): @ref Off emits none of them, @ref Low emits about half of every burst, @ref High is the
		unrestricted effect. @ref Ultra is reserved for a future quality tier above it and is not offered by
		the menu yet - a configuration carrying it behaves as @ref High.
	*/
	enum class ParticleQuality : std::uint8_t {
		Off,						/**< No particles */
		Low,						/**< About half of the particles */
		High,						/**< All particles (default) */
		Ultra						/**< Reserved, behaves as @ref High for now */
	};

	/**
		@brief When players of a local game share one view while they are close to each other

		The screen is then split by lines that turn with the directions between the players, see
		@ref Rendering::DynamicSplitscreen. Otherwise it's always split into halves or quarters.
	*/
	enum class DynamicSplitscreenMode : std::uint8_t {
		Disabled,					/**< Never, the split is fixed */
		CooperationOnly,			/**< Only in cooperation (default) */
		AllGameModes				/**< In all game modes */
	};

	/** @brief What is drawn in the colors of the 16-bit renderer of JJ2+, see @ref PreferencesCache::Dithering */
	enum class DitheringScope : std::uint8_t {
		None,						/**< Nothing, everything is drawn in full colors */
		Layers,						/**< The textured backgrounds and the translucent layers behind the sprites themselves */
		BehindSprites,				/**< Everything behind the sprite layer as one image, the sprites and what is in front of them stay as they are */
		Screen						/**< The whole scene, as the 16-bit renderer of JJ2+ draws it, the HUD stays as it is */
	};

	/**
		@brief Screen resolution preset, see @ref PreferencesCache::ScreenResolutionOverride

		The fixed sizes offered where the game sets the screen mode itself (MS-DOS), the device lists those
		the video card has. Stored in the configuration file, so the values must never be reassigned.
	*/
	enum class ScreenResolutionPreset : std::uint8_t {
		Unknown = 0,				/**< Unknown, behaves as @ref Auto */
		Auto = 1,					/**< Picked by the device from the performance preset */
		Reserved1 = 2,				/**< Reserved, behaves as @ref Auto */
		Reserved2 = 3,				/**< Reserved, behaves as @ref Auto */
		Reserved3 = 4,				/**< Reserved, behaves as @ref Auto */

		_320x200 = 5,				/**< 320×200 */
		_320x240 = 6,				/**< 320×240 */
		_400x300 = 7,				/**< 400×300 */
		_512x384 = 8,				/**< 512×384 */
		_640x400 = 9,				/**< 640×400 */
		_640x480 = 10,				/**< 640×480 */

		Count						/**< Count of screen resolution presets */
	};

	/**
		@brief Gamepad button labels
		
		Selects which controller family's glyphs and button names are shown in the user interface, so
		that on-screen prompts match the physical gamepad being used.
	*/
	enum class GamepadType : std::uint8_t {
		Xbox,						/**< Xbox */
		PlayStation,				/**< PlayStation */
		PlayStationLegacy,			/**< PlayStation (Legacy) */
		Steam,						/**< Steam */
		Switch,						/**< Switch */
		Nintendo64					/**< Nintendo 64 */
	};

	/**
		@brief Episode completion overwrite mode
		
		Decides under which conditions a newly recorded episode-completion result replaces the
		previously stored one: always, only when no cheats were used, or only when the new score is
		higher.
	*/
	enum class EpisodeEndOverwriteMode : std::uint8_t {
		Always,						/**< Always */
		NoCheatsOnly,				/**< No cheats only */
		HigherScoreOnly				/**< Higher score only */
	};

	/**
		@brief Unlockable episodes, supports a bitwise combination of its member values
		
		Bit flags identifying which episodes have been unlocked, mainly used when the application is
		compiled with `SHAREWARE_DEMO_ONLY` to gate access to the full episode list. Stored in
		@ref PreferencesCache::UnlockedEpisodes.
	*/
	enum class UnlockableEpisodes : std::uint32_t {
		None = 0x00,						/**< None */

		FormerlyAPrince = 0x01,				/**< Formerly a Prince */
		JazzInTime = 0x02,					/**< Jazz in Time */
		Flashback = 0x04,					/**< Flashback */
		FunkyMonkeys = 0x08,				/**< Funky Monkeys */
		ChristmasChronicles = 0x10,			/**< Christmas Chronicles */
		TheSecretFiles = 0x20,				/**< The Secret Files */
	};

	DEATH_ENUM_FLAGS(UnlockableEpisodes);

	/**
		@brief Episode continuation flags, supports a bitwise combination of its member values
		
		Bit flags recorded alongside a stored @ref EpisodeContinuationState, marking whether the
		episode has been completed and whether cheats were used during the saved playthrough.
	*/
	enum class EpisodeContinuationFlags : std::uint8_t {
		None = 0x00,				/**< None */

		IsCompleted = 0x01,			/**< Episode is complete */
		CheatsUsed = 0x02			/**< Cheats have been used */
	};

	/**
		@brief Anchor edge for a configurable touch button
		
		Identifies which screen corner (or top-center, used for round screens) a touch button's
		position is measured from, so that its @ref TouchButtonLayout::EdgeOffset stays consistent
		across different screen sizes and aspect ratios.
	*/
	enum class TouchButtonAnchor : std::uint8_t {
		BottomLeft = 0,				/**< Bottom-left corner */
		BottomRight = 1,			/**< Bottom-right corner */
		TopLeft = 2,				/**< Top-left corner */
		TopRight = 3,				/**< Top-right corner */
		TopCenter = 4				/**< Top-center (used for round screens) */
	};

	/**
		@brief Slot index for each independently configurable touch button
		
		Enumerates the on-screen touch controls (D-pad, fire, jump, run, change weapon, menu and
		console) that can each be repositioned and resized independently. Used to index the
		@ref PreferencesCache::TouchButtons array, with @ref Count giving the number of slots.
	*/
	enum class TouchButtonSlot : std::uint8_t {
		Dpad = 0,					/**< D-pad / Joystick (moves and resizes as a unit with its sub-zones) */
		Fire = 1,					/**< Fire button */
		Jump = 2,					/**< Jump button */
		Run = 3,					/**< Run button */
		ChangeWeapon = 4,			/**< Change weapon button */
		Menu = 5,					/**< Pause / Menu button */
		Console = 6,				/**< Console button */
		Count = 7					/**< Number of configurable slots */
	};

	/**
		@brief Per-button layout stored in user preferences
		
		Holds the persisted on-screen placement of a single touch button: its anchor edge, the offset
		from that edge in reference pixels and a size scale factor. One entry is stored per
		@ref TouchButtonSlot in @ref PreferencesCache::TouchButtons.
	*/
	struct TouchButtonLayout {
		/** @brief Lowest opacity the user can set, so that a button never becomes impossible to find again */
		static constexpr float MinOpacity = 0.1f;

		/** @brief Creates an empty layout of a fully opaque button */
		TouchButtonLayout();
		/** @brief Creates a layout of a fully opaque button */
		TouchButtonLayout(Vector2f edgeOffset, float scale, TouchButtonAnchor anchor);

		/** @brief Offset from the anchor edge in reference pixels (`HUD::DefaultRef` = 360) */
		Vector2f EdgeOffset;
		/** @brief Size scale factor (0.5 = half size, 1.0 = default, 3.0 = triple size) */
		float Scale;
		/** @brief Which screen corner this button is anchored to */
		TouchButtonAnchor Anchor;
		/** @brief Opacity of the button (@ref MinOpacity to 1.0, where 1.0 is fully opaque) */
		float Opacity;
	};

	/**
		@brief Screen edge a safe area inset is measured from

		Indexes @ref PreferencesCache::SafeArea, the per-edge margin the user reserves for a display that
		does not show the whole picture - a television that overscans, a panel with a notch or rounded
		corners, a projector that is not quite aligned. The horizontal edges are a fraction of the view's
		width and the vertical ones of its height, so the same configuration holds on any resolution.
	*/
	enum class SafeAreaEdge : std::uint8_t {
		Left = 0,					/**< Left edge, as a fraction of the view width */
		Top = 1,					/**< Top edge, as a fraction of the view height */
		Right = 2,					/**< Right edge, as a fraction of the view width */
		Bottom = 3,					/**< Bottom edge, as a fraction of the view height */
		Count = 4					/**< Number of edges */
	};

	DEATH_ENUM_FLAGS(EpisodeContinuationFlags);

#	pragma pack(push, 1)

	/**
		@brief Continuation state between two episodes
		
		Persisted per-episode progress (flags, difficulty/player type, lives, score, elapsed time, gems, ammo and
		weapon upgrades) carried over when starting the next episode. Stored in @ref PreferencesCache.
	*/
	// These structures are aligned manually, because they are serialized and it should work cross-platform
	struct EpisodeContinuationState {
		/** @brief Flags */
		EpisodeContinuationFlags Flags;
		/** @brief Difficulty and player type */
		std::uint8_t DifficultyAndPlayerType;
		/** @brief Lives, see @ref PlayerCarryOver::Lives */
		std::uint16_t Lives;
		/** @brief Score */
		std::int32_t Score;
		/** @brief Delay of a held fire a script set, see @ref PlayerCarryOver::FireTicks */
		std::uint8_t FireTicks;
		/** @brief Reserved for alignment */
		std::uint8_t Unused2;
		/** @brief Elapsed game time in milliseconds */
		std::uint64_t ElapsedMilliseconds;
		/** @brief Gems collected */
		std::int32_t Gems[4];
		/** @brief Weapon ammo */
		StaticArray<(std::int32_t)WeaponType::Count, std::uint16_t> Ammo;
		/** @brief Weapon upgrades */
		StaticArray<(std::int32_t)WeaponType::Count, std::uint8_t> WeaponUpgrades;
	};

	/**
		@brief Continuation state between two levels in episode
		
		Wraps an @ref EpisodeContinuationState with the name of the last level played, so that an
		in-progress episode can be resumed at the correct level. Stored per-episode in
		@ref PreferencesCache.
	*/
	struct EpisodeContinuationStateWithLevel {
		/** @brief Base continuation state */
		EpisodeContinuationState State;
		/** @brief Last level name */
		String LevelName;
	};

#	pragma pack(pop)

	/**
		@brief Provides access to a user preferences
		
		Static, process-wide store of all persisted settings (graphics, gameplay, input, language) plus per-episode
		continuation states. Loaded on startup and written back to the configuration file, it is queried throughout
		the engine to read the current configuration.
	*/
	class PreferencesCache
	{
	public:
		/** @{ @name Constants */

		/** @brief Value of @ref MaxFps that specifies unlimited frame rate */
		static constexpr std::int32_t UnlimitedFps = 0;
		/** @brief Value of @ref MaxFps that specifies the frame rate of the monitor being used */
		static constexpr std::int32_t UseVsync = -1;
		/**
		 * @brief Largest value a single @ref SafeArea edge can hold, i.e. 30% of the view
		 *
		 * Well past what any display crops - the classic title-safe area is 5% an edge - but the range is
		 * wide enough to serve a badly misaligned projector, or simply someone who wants the interface
		 * gathered in. Past 25.5% it no longer fits a byte, which is why the value is stored as a word.
		 */
		static constexpr std::uint16_t MaxSafeArea = 300;

		/** @} */

		/** @brief Whether the application is running for the first time */
		static bool FirstRun;
#if defined(DEATH_TARGET_EMSCRIPTEN) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Whether the application is running as progressive web app (PWA)
		 *
		 * @partialsupport Available only on @ref DEATH_TARGET_EMSCRIPTEN "Emscripten" platform.
		 */
		static bool IsStandalone;
#endif
		/** @brief Currently unlocked episodes if compiled with `SHAREWARE_DEMO_ONLY` */
		static UnlockableEpisodes UnlockedEpisodes;

		// Graphics
		/** @brief Active rescale mode */
		static RescaleMode ActiveRescaleMode;
		/** @brief Whether the application is running in fullscreen */
		static bool EnableFullscreen;
		/** @brief Maximum frace rate */
		static std::int32_t MaxFps;
#if defined(WITH_PHYSICS_PROBE) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Whether the movement probe takes over the first player
		 *
		 * Set with `/physics-probe`. The player is driven through a fixed list of scenarios with scripted input
		 * and its position and speed are logged every tick, so the result can be compared against the same run
		 * in the original game (see `Tests::PhysicsProbe`). Combine with `/log:file:` to get the trace into
		 * a file and `/max-fps:` to pin the tick rate being measured.
		 */
		static bool PhysicsProbe;
		/**
		 * @brief Scenarios the physics probe runs instead of its compiled-in selection
		 *
		 * Set with `/physics-probe:<first>-<last>` (an index range, either end may be empty) or
		 * `/physics-probe:<prefixes>` (comma-separated name prefixes), so one build can run a sweep in parallel sections.
		 */
		static String PhysicsProbeSelection;
#endif
		/**
		 * @brief How much of the performance metrics is visible
		 *
		 * Apply a change with @ref ApplyPerformanceMetrics(), which is what starts or stops collecting the
		 * statistics the detailed level shows.
		 */
		static PerformanceMetricsLevel PerformanceMetrics;
		/** @brief Whether cinematics should keep original aspect ratio */
		static bool KeepAspectRatioInCinematics;
		/** @brief Whether player trails are visible */
		static bool ShowPlayerTrails;
		/** @brief Whether the minimap is shown in multiplayer (if provided by the server) */
		static bool ShowMinimap;
		/** @brief Whether low quality water effects are enabled */
		static bool LowWaterQuality;
		/** @brief Whether viewport should be unaligned */
		static bool UnalignedViewport;
		/** @brief When players of a local game share one view while they are close to each other */
		static DynamicSplitscreenMode DynamicSplitscreen;
		/** @brief Whether the HUD of each player follows their view in a dynamic splitscreen, otherwise it stays in a corner of the screen */
		static bool AdaptiveHud;
		/** @brief Whether vertical splitscreen is preferred */
		static bool PreferVerticalSplitscreen;
		/** @brief Whether viewport zoom out is preferred */
		static bool PreferZoomOut;
		/**
		 * @brief Whether a display wider than 2:1 is filled, shown more of the level to the sides
		 *
		 * Up to @ref Rendering::UpscaleRenderPass::MaxWideAspect, otherwise the world and the menus keep a 2:1 box
		 * (@ref Rendering::UpscaleRenderPass::MaxFillAspect) with bars at the sides. Never in an online game, which
		 * keeps the box whatever this is.
		 */
		static bool ExtendUltrawideView;
		/** @brief What is drawn in the colors of the 16-bit renderer of JJ2+ */
		static DitheringScope Dithering;
		/** @brief Whether blur effects are allowed */
		static bool BlurEffects;
		/** @brief Lighting resolution percent (of the rendering resolution) */
		static std::uint8_t LightingResolutionPercent;
		/**
		 * @brief Rendering resolution percent
		 *
		 * The most the scene is rendered at, as a fraction of the default view size (see
		 * @ref Rendering::UpscaleRenderPass::CalculateViewSize()); a display smaller than that keeps getting a
		 * view of its own size. On PS Vita it sizes the frame surface itself instead, see
		 * @ref ApplyRenderingResolution(). Renderers without post-processing don't offer it in the menu, so they
		 * always use the default and only keep the saved value for the others.
		 */
		static std::uint8_t RenderingResolutionPercent;
		/**
		 * @brief Screen resolution picked in the options, where the game sets the screen mode itself (MS-DOS)
		 *
		 * The rendering resolution there, as the game renders into the screen mode directly. See
		 * @ref GetScreenResolutionSize() for its size.
		 */
		static ScreenResolutionPreset ScreenResolutionOverride;
		/**
		 * @brief Particle quality
		 *
		 * @ref ParticleQuality::High everywhere but the targets that cannot spare the fill rate for it -
		 * the PlayStation 2, Dreamcast, GameCube, Nintendo 64 and MS-DOS start at @ref ParticleQuality::Low.
		 */
		static ParticleQuality Particles;
		/**
		 * @brief Whether weapons and explosions draw procedural effects instead of their sprites
		 *
		 * Tracers, smoke trails, sparks, muzzle flashes, explosions and smoke, see @ref Effects::EffectSystem. Only
		 * backends with programmable shaders draw them, elsewhere it has no effect.
		 */
		static bool VolumetricEffects;
		/**
		 * @brief Safe area inset per screen edge, in tenths of a percent of the view (see @ref SafeAreaEdge)
		 *
		 * Keeps the interface clear of the parts of the picture a particular display does not show. Zero on
		 * every edge by default, which is the whole view and the behaviour of every build before this option
		 * existed; each edge is capped at @ref MaxSafeArea. Applied through @ref ApplySafeArea(), which the
		 * HUD, the in-game console and the menu all narrow themselves with.
		 */
		static std::uint16_t SafeArea[(std::size_t)SafeAreaEdge::Count];

		// Gameplay
		/** @brief Whether reforged gameplay is enabled */
		static bool EnableReforgedGameplay;
		/**
		 * @brief Whether the reforged camera is enabled
		 *
		 * Separated from @ref EnableReforgedGameplay because the camera is a local, purely visual concern --
		 * a client may well want the original's camera in a session whose physics the server decides. A
		 * configuration written before this option existed derives it from @ref EnableReforgedGameplay.
		 */
		static bool EnableReforgedCamera;
		/** @brief Whether reforged HUD is enabled */
		static bool EnableReforgedHUD;
		/** @brief Whether reforged main menu is enabled */
		static bool EnableReforgedMainMenu;
#if defined(DEATH_TARGET_ANDROID)
		// Used to swap Android activity icons on exit/suspend
		static bool EnableReforgedMainMenuInitial;
#endif
		/** @brief Whether continuous jump is enabled */
		static bool EnableContinuousJump;
		/** @brief Whether ledge climbing is enabled */
		static bool EnableLedgeClimb;
		/** @brief Current weapon wheel style */
		static WeaponWheelStyle WeaponWheel;
		/**
		 * @brief Whether the weapon wheel shows a slot for every weapon, not only for the ones the player has
		 *
		 * Every weapon then keeps the same place in the wheel all the time. A slot of a weapon the player doesn't
		 * have is drawn empty and dimmed, and can't be picked.
		 */
		static bool ShowAllWeaponWheelSlots;
		/** @brief Whether a newly acquired weapon is automatically selected */
		static bool SwitchToNewWeapon;
		/** @brief Whether RGB light effects are enabled */
		static bool EnableRgbLights;
		/** @brief Whether unsigned scripts can be loaded */
		static bool AllowUnsignedScripts;
		/** @brief Whether tutorial is completed */
		static bool TutorialCompleted;
		/** @brief Whether the last state should be resumed on start */
		static bool ResumeOnStart;
		/** @brief Whether cheats are enabled by user */
		static bool AllowCheats;
		/** @brief Whether unlimited lives are enabled */
		static bool AllowCheatsLives;
		/** @brief Whether all episodes are unlocked */
		static bool AllowCheatsUnlock;
		/** @brief Whether the last progress is overwritten on the end of episode */
		static EpisodeEndOverwriteMode OverwriteEpisodeEnd;
		/** @brief Current language */
		static char Language[6];
		/** @brief Whether the cache should be bypassed */
		static bool BypassCache;
#if defined(NCINE_HAS_LOG_FILE) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Whether the trace log is written to a file in the config directory
		 *
		 * Read only on startup, a change takes effect after a restart. `/log`, `/log:file` and `/log:file:<name>`
		 * on the command line take precedence, see @ref IsLogFileOverridden(): with `/log` the log goes only to the
		 * console and with `/log:file:<name>` only to that file. A build configured with `DEATH_TRACE_LOG_PATH`
		 * always writes the file. On by default, but off in a config from versions before this option existed.
		 *
		 * @partialsupport Available only if @ref NCINE_HAS_LOG_FILE is defined.
		 */
		static bool EnableLogFile;
#endif

		// Sounds
		/** @brief Master sound volume */
		static float MasterVolume;
		/** @brief SFX volume */
		static float SfxVolume;
		/** @brief Music volume */
		static float MusicVolume;
		/**
		 * @brief Sample rate the audio device mixes at in Hz, or `0` to keep the platform's default
		 *
		 * Honoured only by the software-mixing backends whose cost is linear in this rate (the PSP, the PS2,
		 * the 3DS and the Amiga, see @ref IAudioDevice::SetMixingFrequency()); every other backend ignores it.
		 */
		static std::int32_t AudioSampleRate;

		// Controls
		/** @brief Whether toggle Run action is enabled */
		static bool ToggleRunAction;
		/** @brief Whether bindings of Jump and Change Weapon actions are swapped in menus */
		static bool SwapJumpAndChangeWeaponInMenu;
		/** @brief Active gamepad button labels */
		static GamepadType GamepadButtonLabels;
		/** @brief Gamepad rumble intensity */
		static std::uint8_t GamepadRumble;
		/** @brief Whether PlayStation controller extended support is enabled */
		static bool PlayStationExtendedSupport;
		/**
		 * @brief Whether native Back button should be used
		 * 
		 * @partialsupport Available only on @ref DEATH_TARGET_ANDROID "Android" platform.
		 */
		static bool UseNativeBackButton;
		/** @brief Whether D-pad is replaced by a floating analog joystick */
		static bool EnableTouchJoystick;
		/** @brief Whether device vibration is used for touch button press feedback */
		static bool EnableTouchVibration;
		/** @brief Per-button layout configuration for all configurable touch buttons */
		static TouchButtonLayout TouchButtons[(std::size_t)TouchButtonSlot::Count];

		// User Profile
		/** @brief Unique player ID, derived from @ref PlayerIdentitySeed */
		static Uuid UniquePlayerID;
		/** @brief Unique server ID, derived from @ref ServerIdentitySeed */
		static Uuid UniqueServerID;
		/** @brief Secret the player proves its ID with, see @ref Multiplayer::IdentityKey, it must never be sent anywhere */
		static StaticArray<32, std::uint8_t> PlayerIdentitySeed;
		/** @brief Secret a server hosted on this machine proves its ID with, it must never be sent anywhere */
		static StaticArray<32, std::uint8_t> ServerIdentitySeed;
		/** @brief Player display name */
		static String PlayerName;
		/** @brief Number of local players that have a color of their own, the same as @ref Input::ControlScheme::MaxSupportedPlayers */
		static constexpr std::int32_t MaxPlayerFurColors = 4;
		/**
		 * @brief Recolor of the character of each local player as 4 packed bytes (one per fur section)
		 *
		 * Each byte is a sprite-palette gradient start; `0x00000000` means "use the original colors" (see @ref
		 * ContentResolver::BuildPlayerColorPalette). The color of the first player is also the one used online.
		 */
		static std::uint32_t PlayerFurColors[MaxPlayerFurColors];
		/** @brief Whether Discord integration is enabled */
		static bool EnableDiscordIntegration;


		/** @brief Initializes preferences cache from a given application configuration */
		static void Initialize(AppConfiguration& config);
		/** @brief Serializes current preferences to file */
		static void Save();
#if defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_GAMECUBE) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Describes the next file written to a memory card to the console's file manager
		 *
		 * A file on a VMU is more than its contents: in front of them sits a header that names the save, describes it and
		 * carries the 32×32 icon the file manager lists it with. A file without one is shown as unusable data that can
		 * only be deleted, so both files this game saves - the settings and the resumable state - get one.
		 *
		 * KallistiOS attaches the header itself when the file handle closes, taking the one set here for any file that
		 * doesn't already carry its own (which a file opened for writing never does), so this has to be called before the
		 * file is opened and what it sets stays in force until the next call. @p shortDescription is what the file manager
		 * lists the save as and is limited to 16 characters, @p longDescription is shown beside it and is limited to 32.
		 *
		 * A GameCube memory card lists a file with an icon and two lines of up to 32 characters, the name of the game
		 * and what the file is, which are @p shortDescription and @p longDescription there; they apply to the next file
		 * written only (see @relativeref{nCine::Backends,OgcMemoryCard}). Nothing happens if the settings are not on
		 * a memory card at all.
		 *
		 * @partialsupport Available only on @ref DEATH_TARGET_DREAMCAST "Dreamcast" and @ref DEATH_TARGET_GAMECUBE "GameCube"
		 *		platforms.
		 */
		static void DescribeNextMemoryCardFile(StringView shortDescription, StringView longDescription);
#endif
		/** @brief Returns directory path of the preferences file */
		static StringView GetDirectory();
		/**
		 * @brief Applies @ref RenderingResolutionPercent to the graphics device
		 *
		 * A no-op everywhere but on the PS Vita's native backend, where the whole frame is rendered into a surface smaller than
		 * the panel and stretched at present time (see @ref IGfxDevice::SetDrawableSize()): the preference
		 * sizes that surface, and the logical view then follows the drawable size as on any other display.
		 */
		static void ApplyRenderingResolution();
		/** @brief Returns size of the specified screen resolution preset, zero for those that have none (e.g. @ref ScreenResolutionPreset::Auto) */
		static Vector2i GetScreenResolutionSize(ScreenResolutionPreset preset);
		/** @brief Collects the frame statistics exactly while @ref PerformanceMetrics is at the level that shows them */
		static void ApplyPerformanceMetrics();
#if defined(NCINE_HAS_LOG_FILE) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Returns `true` if the command line decided where the log goes, so @ref EnableLogFile is ignored
		 *
		 * @partialsupport Available only if @ref NCINE_HAS_LOG_FILE is defined.
		 */
		static bool IsLogFileOverridden();
		/**
		 * @brief Returns `true` if @ref EnableLogFile was changed since startup and needs a restart to take effect
		 *
		 * @partialsupport Available only if @ref NCINE_HAS_LOG_FILE is defined.
		 */
		static bool IsLogFileRestartPending();
#endif

		/** @brief Returns device ID of the device currently running this application */
		static String GetDeviceID();
		/** @brief Returns effective player name */
		static String GetEffectivePlayerName();

		/** @brief Returns information about episode completion */
		static EpisodeContinuationState* GetEpisodeEnd(StringView episodeName, bool createIfNotFound = false);
		/** @brief Returns information about episode continuation */
		static EpisodeContinuationStateWithLevel* GetEpisodeContinue(StringView episodeName, bool createIfNotFound = false);
		/** @brief Removes information about episode continuation (resets progress) */
		static void RemoveEpisodeContinue(StringView episodeName);
		/** @brief Removes information about episode completion, as of an episode that was deleted */
		static void RemoveEpisodeEnd(StringView episodeName);
#if defined(SHAREWARE_DEMO_ONLY) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Returns `true` if the episode isn't one of @ref UnlockableEpisodes or it's already in @ref UnlockedEpisodes */
		static bool IsEpisodeUnlocked(StringView episodeName);
#endif
		/** @brief Resets all touch button layouts to their default positions and sizes */
		static void ResetTouchButtons();
		/** @brief Resets all @ref SafeArea insets back to zero, i.e. to the whole view */
		static void ResetSafeArea();
		/** @brief Returns `true` if any @ref SafeArea edge is set, so the callers can skip the whole thing */
		static bool IsSafeAreaEnabled();
		/** @brief Returns the @ref SafeArea inset of a single edge in view pixels */
		static float GetSafeAreaInset(SafeAreaEdge edge, Vector2i viewSize);
		/**
		 * @brief Returns the given rectangle narrowed by the @ref SafeArea insets
		 *
		 * The insets are a fraction of @p viewSize rather than of @p bounds, so the same margin comes off
		 * whatever is passed in: the whole view, a split-screen viewport, or a rectangle that has already
		 * been narrowed for something else (the HUD hands in what the touch controls left it, so the margin
		 * ends up measured from the buttons rather than from the screen edge). The result is clamped to stay
		 * a valid rectangle even when the insets are wider than what was passed in.
		 */
		static Rectf ApplySafeArea(const Rectf& bounds, Vector2i viewSize);

	private:
		enum class BoolOptions : std::uint64_t {
			None = 0x00,

			EnableFullscreen = 0x01,
			ShowPerformanceMetrics = 0x02,
			KeepAspectRatioInCinematics = 0x04,
			ShowPlayerTrails = 0x08,
			LowWaterQuality = 0x10,
			UnalignedViewport = 0x20,
			PreferVerticalSplitscreen = 0x40,
			PreferZoomOut = 0x80,

			EnableReforgedGameplay = 0x100,
			EnableLedgeClimb = 0x200,
			EnableWeaponWheel = 0x400,
			EnableRgbLights = 0x800,
			AllowUnsignedScripts = 0x1000,
			UseNativeBackButton = 0x2000,
			EnableDiscordIntegration = 0x4000,
			ShowWeaponWheelAmmoCount = 0x8000,

			TutorialCompleted = 0x10000,
			SetLanguage = 0x20000,
			ResumeOnStart = 0x40000,

			EnableReforgedHUD = 0x100000,
			EnableReforgedMainMenu = 0x200000,
			ToggleRunAction = 0x400000,
			AllowCheats = 0x1000000,
			// Dithering of the background layers on in older versions, only read (see Dithering0)
			Reserved = 0x2000000,

			PlayStationExtendedSupport = 0x4000000,
			SwitchToNewWeapon = 0x8000000,
			EnableContinuousJump = 0x10000000,

			BlurEffects = 0x20000000,
			EnableTouchJoystick = 0x40000000,
			EnableTouchVibration = 0x80000000,

			ShowMinimap = 0x100000000,
			EnableReforgedCamera = 0x200000000,
			// Together with ShowPerformanceMetrics, which on its own is the frame rate counter older versions know
			ShowDetailedPerformanceMetrics = 0x400000000,
			ShowAllWeaponWheelSlots = 0x800000000,
			// The two bits of DitheringScope, see DitheringShift
			Dithering0 = 0x1000000000,
			Dithering1 = 0x2000000000,
			SwapJumpAndChangeWeaponInMenu = 0x4000000000,
			EnableLogFile = 0x8000000000,
			ExtendUltrawideView = 0x10000000000,
			VolumetricEffects = 0x20000000000,
			// The two bits of DynamicSplitscreenMode, see DynamicSplitscreenShift
			DynamicSplitscreen0 = 0x40000000000,
			DynamicSplitscreen1 = 0x80000000000,
			AdaptiveHud = 0x100000000000
		};

		DEATH_PRIVATE_ENUM_FLAGS(BoolOptions);

		// Where DitheringScope is in BoolOptions, Dithering0 is its lower bit
		static constexpr std::uint32_t DitheringShift = 36;
		// Where DynamicSplitscreenMode is, one lower than its value, so it's the default one in older files
		static constexpr std::uint32_t DynamicSplitscreenShift = 42;

		static constexpr std::uint8_t FileVersion = 21;

		PreferencesCache(const PreferencesCache&) = delete;
		PreferencesCache& operator=(const PreferencesCache&) = delete;

		static String _configPath;
		static HashMap<String, EpisodeContinuationState> _episodeEnd;
		static HashMap<String, EpisodeContinuationStateWithLevel> _episodeContinue;
#if defined(NCINE_HAS_LOG_FILE)
		static bool _enableLogFileInitial;
		static bool _logFileOverridden;
#endif

		static BoolOptions GetBoolOptions();
		static void TryLoadPreferredLanguage();
#if defined(WITH_MULTIPLAYER)
		// Creates missing identities and derives the unique IDs from them, returns `true` if any was created
		static bool UpdateIdentities();
#endif
	};
}