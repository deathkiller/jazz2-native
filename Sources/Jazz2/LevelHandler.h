#pragma once

#include "ILevelHandler.h"
#include "IResumable.h"
#include "IStateHandler.h"
#include "IRootController.h"
#include "LevelDescriptor.h"
#include "WeatherType.h"
#include "Events/EventMap.h"
#include "Events/EventSpawner.h"
#include "Tiles/ITileMapOwner.h"
#include "Tiles/TileMap.h"
#include "Collisions/DynamicTreeBroadPhase.h"
#include "Effects/EffectSystem.h"
#include "Input/RumbleProcessor.h"
#include "Input/ControlScheme.h"
#include "Rendering/SplitscreenLayout.h"
#include "Rendering/UpscaleRenderPass.h"


#include "../nCine/Graphics/Shader.h"
#include "../nCine/Audio/AudioBufferPlayer.h"
#include "../nCine/Audio/AudioStreamPlayer.h"

#if defined(WITH_IMGUI)
#	include <imgui.h>
#endif

using namespace Jazz2::Input;

namespace Jazz2
{
	namespace Actors
	{
		class Player;
	}

	namespace Actors::Bosses
	{
		class BossBase;
	}

	namespace Rendering
	{
		class LightingRenderer;
		class BlurRenderPass;
		class CombineRenderer;
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		class DynamicSplitscreen;
#endif
		class PlayerViewport;
		class WaterRenderer;
	}

	namespace Scripting
	{
		class LevelScriptLoader;
		struct ScriptMutator;
	}

	namespace UI
	{
		class HUD;
		class InGameConsole;
	}

	namespace UI::Menu
	{
		class InGameMenu;
	}

#if defined(WITH_PHYSICS_PROBE)
	namespace Tests
	{
		class PhysicsProbe;
	}
#endif

#if defined(WITH_EDITOR)
	namespace Editor
	{
		class PlayTestDebug;
	}
#endif

	/**
		@brief Level handler of a local game session
		
		Concrete state handler that runs a single-player or local-multiplayer level: it loads the level descriptor,
		owns the tile map, event map and collision broad-phase, spawns and updates actors and players, drives
		rendering, lighting and audio, and serializes resumable state.
	*/
	class LevelHandler : public ILevelHandler, public IStateHandler, public IResumable, public Tiles::ITileMapOwner
	{
		DEATH_RUNTIME_OBJECT(ILevelHandler, IStateHandler);

		friend class Rendering::LightingRenderer;
		friend class Rendering::BlurRenderPass;
		friend class Rendering::CombineRenderer;
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		friend class Rendering::DynamicSplitscreen;
#endif
		friend class Rendering::PlayerViewport;
		friend class Rendering::WaterRenderer;
#if defined(WITH_ANGELSCRIPT)
		friend class Scripting::LevelScriptLoader;
#endif
		friend class UI::HUD;
		friend class UI::Menu::InGameMenu;
#if defined(WITH_PHYSICS_PROBE)
		friend class Tests::PhysicsProbe;
#endif
#if defined(WITH_EDITOR)
		friend class Editor::PlayTestDebug;
#endif

	public:
		/** @{ @name Constants */

		/** @brief Default width of viewport (see @ref Rendering::UpscaleRenderPass::DefaultViewWidth) */
		static constexpr std::int32_t DefaultWidth = Rendering::UpscaleRenderPass::DefaultViewWidth;
		/** @brief Default height of viewport */
		static constexpr std::int32_t DefaultHeight = Rendering::UpscaleRenderPass::DefaultViewHeight;
		/**
		 * @brief Range of tile activation, in tiles either side of a player
		 *
		 * Everything inside this square around a player is spawned from the event map, and everything whose
		 * origin tile leaves it by a further 4 tiles is destroyed again. Nothing culls an actor's *update*,
		 * only its drawing, so every actor in here - enemies, platforms, and the gems, ammo and crates that
		 * are just as much actors - runs a full movement and tile-collision step every frame. The range is
		 * therefore a direct lever on how much the level costs to simulate, quadratically: 26 is a 52x52
		 * tile box, 18 is 36x36, or 48% of the area.
		 *
		 * The consoles below take the smaller value because their screens are small enough that it is still
		 * entirely off-screen. What has to stay off-screen is the margin between the box and the edge of the
		 * view, which at 32 pixels to the tile is 8 tiles (256 px) on the widest of them (the 640-wide
		 * Dreamcast, GameCube and PlayStation 2, whose visible half-width is 10 tiles) and 13 tiles on the
		 * Nintendo 64. Even the tightest of those is about half a second of travel at @ref Player::MaxDashingSpeed,
		 * and lowering @ref PreferencesCache::RenderingResolutionPercent only ever shows *less* of the world,
		 * so it cannot eat into the margin. The Wii is deliberately not in the list - it is the fastest
		 * machine here and renders the same 640 columns - but it would be safe if it ever needs the room.
		 */
#if defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_PS2) || \
	defined(DEATH_TARGET_GAMECUBE) || defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_3DS)
		static constexpr std::int32_t ActivateTileRange = 18;
#else
		static constexpr std::int32_t ActivateTileRange = 26;
#endif
		/** @brief Color of the water unless a script gives it its own, see @ref Rendering::CombineRenderer */
		static constexpr Vector3f DefaultWaterColor = Vector3f(0.4f, 0.6f, 0.8f);
		/** @brief Speed the water level moves to a new level at unless a level sets its own, in px per tick of the original */
		static constexpr float WaterLevelSpeed = 1.0f;

		/** @} */

		/**
		 * @brief Creates a new instance
		 *
		 * @param root	Root controller that owns the handler
		 */
		LevelHandler(IRootController* root);
		~LevelHandler() override;

		bool Initialize(const LevelInitialization& levelInit) override;
		bool Initialize(Stream& src) override;

		Events::EventSpawner* EventSpawner() override;
		Events::EventMap* EventMap() override;
		Tiles::TileMap* TileMap() override;
		Effects::EffectSystem* GetEffects() override;
		bool IsNearView(Vector2f pos) const override;

		GameDifficulty GetDifficulty() const override;
		bool IsLocalSession() const override;
		bool IsServer() const override;
		bool IsPausable() const override;
		bool IsReforged() const override;
		bool IsLedgeClimbEnabled(const Actors::Player* player) const override;
		bool CanActivateSugarRush() const override;
		bool CanEventDisappear(EventType eventType) const override;
		bool CanFreezeActor(Actors::ActorBase* actor, Actors::ActorBase* shooter) override;
		bool CanPlayersCollide() const override;
		Recti GetLevelBounds() const override;
		float GetElapsedFrames() const override;
		float GetGravity() const override;
		float GetWaterLevel() const override;
		float GetPlayerWaterLevel() const override;
		float GetHurtInvulnerableTime() const override;
		float GetShieldDurationScale() const override;
		bool GetActiveBossHealth(std::int32_t& health, std::int32_t& maxHealth) const override;
		bool IsBossActive() const override;

		ArrayView<const std::shared_ptr<Actors::ActorBase>> GetActors() const override;
		ArrayView<Actors::Player* const> GetPlayers() const override;
		Actors::ActorBase* FindPlayerToStandOn(Actors::Player* player, float timeMult) override;
		std::uint32_t GetPlayerFurColor(const Actors::Player* player, std::uint32_t furColor) const override;
		CharacterProfile GetCharacterProfile(PlayerType type) const override;
		bool WarpsTransmuteCoins() const override;
		bool AreCoinsTransmuted() const override;
		void TransmuteCoins() override;
		WaterInteraction GetWaterInteraction() const override;

		/** @brief Returns the internal name (path) of the current level */
		StringView GetLevelName() const {
			return _levelName;
		}
		/** @brief Returns the display (title) name of the current level */
		StringView GetLevelDisplayName() const {
			return _levelDisplayName;
		}
		/** @brief Overrides the display (title) name of the current level */
		void SetLevelDisplayName(StringView value) {
			_levelDisplayName = value;
		}

		float GetDefaultAmbientLight() const override;
		float GetAmbientLight(Actors::Player* player) const override;
		void SetAmbientLight(Actors::Player* player, float value) override;

		Vector2i GetViewSize() const override;
		Vector2i GetSceneViewSize() const override;
		Vector2i GetSceneViewBound() const override;
		/** @brief Returns the part of the scene the world is shown in, see @ref GetSceneViewSize() */
		Recti GetGameArea() const;
		/**
		 * @brief Returns the part of the view the world is shown in, in the coordinates of the HUD
		 *
		 * The whole view, unless there are bars at its sides.
		 */
		Rectf GetHudGameArea() const;
		/**
		 * @brief Returns the largest part of the level a player may be shown
		 *
		 * The events are activated far enough around the players for it, see @ref ActivateTileRange. Updated at the
		 * beginning of each frame, see @ref CalculateMaxWorldViewSize().
		 */
		Vector2i GetMaxWorldViewSize() const;
		/**
		 * @brief Limits how much of the level the view may show, as `/maxresolution` of JJ2+ asks
		 *
		 * Never below the default view, see @ref DefaultWidth and @ref DefaultHeight. Zero for no limit.
		 */
		void SetMaxViewSize(Vector2i size);

		void OnBeginFrame() override;
		void OnEndFrame() override;
		void OnReplacing() override;
		void OnInitializeViewport(std::int32_t width, std::int32_t height) override;
		/** @brief Called when a console command is entered */
		virtual bool OnConsoleCommand(StringView line);

		void OnKeyPressed(const KeyboardEvent& event) override;
		void OnKeyReleased(const KeyboardEvent& event) override;
		void OnTextInput(const TextInputEvent& event) override;
#if defined(NCINE_HAS_TOUCH_CONTROLS)
		void OnTouchEvent(const TouchEvent& event) override;
#endif

		void AddActor(std::shared_ptr<Actors::ActorBase> actor) override;

		std::shared_ptr<AudioBufferPlayer> PlaySfx(Actors::ActorBase* self, StringView identifier, AudioBuffer* buffer, const Vector3f& pos, bool sourceRelative, float gain, float pitch, SfxFlags flags) override;
		void StopSfx(Actors::ActorBase* self, StringView identifier, AudioBufferPlayer* player) override;
		std::shared_ptr<AudioBufferPlayer> PlayCommonSfx(StringView identifier, const Vector3f& pos, float gain = 1.0f, float pitch = 1.0f) override;
		/**
		 * @brief Sets how strongly the sounds the level plays echo, from 0 (no echo) to 1
		 *
		 * Each sound that isn't looping is repeated twice, a fifth of a second apart and quieter every time.
		 */
		void SetSfxEcho(float strength);
		/** @brief Returns how strongly the sounds the level plays echo, see @ref SetSfxEcho() */
		float GetSfxEcho() const;
		void WarpCameraToTarget(Actors::ActorBase* actor, bool fast = false) override;
		bool IsPositionEmpty(Actors::ActorBase* self, const AABBf& aabb, Tiles::TileCollisionParams& params, Actors::ActorBase** collider) override;
		void FindCollisionActorsByAABB(const Actors::ActorBase* self, const AABBf& aabb, Function<bool(Actors::ActorBase*)>&& callback) override;
		void FindCollisionActorsByRadius(float x, float y, float radius, Function<bool(Actors::ActorBase*)>&& callback) override;
		void GetCollidingPlayers(const AABBf& aabb, Function<bool(Actors::ActorBase*)>&& callback) override;

		void BroadcastTriggeredEvent(Actors::ActorBase* initiator, EventType eventType, std::uint8_t* eventParams) override;
		void BeginLevelChange(Actors::ActorBase* initiator, ExitType exitType, StringView nextLevel = {}) override;
		/** @brief Called when the level script ends the level, the next one follows if @p nextLevel is empty */
		virtual void HandleScriptLevelChange(ExitType exitType, StringView nextLevel);
		bool CanTakeLevelExit(ExitType exitType, StringView nextLevel) const override;

		void SendPacket(const Actors::ActorBase* self, ArrayView<const std::uint8_t> data) override;

		void HandleBossActivated(Actors::Bosses::BossBase* boss, Actors::ActorBase* initiator = nullptr) override;
		void HandleLevelChange(LevelInitialization&& levelInit) override;
		void HandleGameOver(Actors::Player* player) override;
		bool HandlePlayerDied(Actors::Player* player) override;
		void HandlePlayerWarped(Actors::Player* player, Vector2f prevPos, WarpFlags flags) override;
		void HandlePlayerPushed(Actors::Player* player, float controlLossTime = 0.0f) override;
		void HandlePlayerCoins(Actors::Player* player, std::int32_t prevCount, std::int32_t newCount) override;
		void HandlePlayerGems(Actors::Player* player, std::uint8_t gemType, std::int32_t prevCount, std::int32_t newCount) override;
		bool HandlePlayerFire(Actors::Player* player, WeaponType weaponType) override;
		bool HandleShotHitWall(Actors::Weapons::ShotBase* shot, const AABBf& box) override;
		const WeaponDefinition& GetWeaponDefinition(WeaponType weaponType) const override;
		bool IsStockWeapon(WeaponType weaponType) const override;
		bool IsScriptedWeapon(WeaponType weaponType) const override;
		/** @brief Returns `true` if the administration of the server takes all of the input now */
		bool IsInputTaken() const {
#if defined(WITH_ADMIN_PANEL)
			return _wasInputTaken;
#else
			return false;
#endif
		}
		/** @brief Returns `true` if a local player controlled by the keyboard is writing in the chat or in a window of the administration */
		bool IsPlayerWriting(const Actors::Player* player) const;
		/** @brief Returns what the level makes of a weapon, which a script may change, `nullptr` for no weapon */
		WeaponDefinition* GetWritableWeaponDefinition(WeaponType weaponType);
		const WeaponsDescription& GetWeapons() const override {
			return _weapons;
		}
		void SetCheckpoint(Actors::Player* player, Vector2f pos) override;
		void RollbackToCheckpoint(Actors::Player* player) override;
		void HandleActivateSugarRush(Actors::Player* player) override;
		void HandleCreateParticleDebrisOnPerish(const Actors::ActorBase* self, Actors::ParticleDebrisEffect effect, Vector2f speed) override;
		bool IsEventSpawnSuppressed(EventType type, const std::uint8_t* params) override;
		void HandleCreateEffect(const Effects::EffectEvent& e) override;
		void HandleCreateSpriteDebris(const Actors::ActorBase* self, AnimState state, std::int32_t count, float elasticity, bool vanishAtRest) override;
		void ShowLevelText(StringView text, Actors::ActorBase* initiator = nullptr) override;
		StringView GetLevelText(std::uint32_t textId, std::int32_t index = -1, std::uint32_t delimiter = 0) override;
		void OverrideLevelText(std::uint32_t textId, StringView value) override;
		/** @brief Returns a level text as the original game had it, for scripts, the level text if the level has none (see @ref Formats::ScriptDataChunk) */
		StringView GetScriptText(std::uint32_t textId);
		/** @brief Sets a level text as the original game has it, which scripts read back, the text shown has to be set too */
		void OverrideScriptText(std::uint32_t textId, StringView value);
		Vector2f GetCameraPos(Actors::Player* player) const override;
		void LimitCameraView(Actors::Player* player, Vector2f playerPos, std::int32_t left, std::int32_t width) override;
		void OverrideCameraView(Actors::Player* player, CameraOverride modeX, float x, CameraOverride modeY, float y,
			bool centered = false, bool instant = true) override;
		void ShakeCameraView(Actors::Player* player, float duration) override;
		void ShakeCameraViewNear(Vector2f pos, float duration) override;
		bool GetTrigger(std::uint8_t triggerId) override;
		void SetTrigger(std::uint8_t triggerId, bool newState) override;
		void SetWeather(WeatherType type, std::uint8_t intensity) override;
		bool BeginPlayMusic(StringView path, bool setDefault = false, bool forceReload = false) override;

		bool PlayerActionPressed(Actors::Player* player, PlayerAction action, bool includeGamepads = true) override;
		bool PlayerActionPressed(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad) override;
		bool PlayerActionHit(Actors::Player* player, PlayerAction action, bool includeGamepads = true) override;
		bool PlayerActionHit(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad) override;
		float PlayerHorizontalMovement(Actors::Player* player) override;
		float PlayerVerticalMovement(Actors::Player* player) override;
		void PlayerExecuteRumble(Actors::Player* player, StringView rumbleEffect) override;

		bool SerializeResumableToStream(Stream& dest) override;

		/**
		 * @brief Returns how far the time of the level goes in this frame, in frames at 60 FPS
		 *
		 * The time of the application, unless a play-test of the level editor slows the level down or stops it, see
		 * @ref GetPlayTestDebug().
		 */
		float GetLevelTimeMult() const;
		/**
		 * @brief Takes which keys are held from the keyboard again, or lets all of them go
		 *
		 * For a level that didn't get the keyboard for a while, as one played from the level editor, the keys
		 * pressed and released meanwhile went elsewhere. With @p fromKeyboard the keys held now are held in the
		 * level too, otherwise none is.
		 */
		void ResetPressedKeys(bool fromKeyboard);

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)
		/** @brief Takes the level off the screen, until its viewports are initialized again */
		void SuspendRendering();
#	if defined(WITH_AUDIO)
		/**
		 * @brief Hands the music over to another level handler of the same level, so it goes on playing
		 *
		 * Returns `false` if the other handler plays something else. The music is muffled by @p lowPass, 1 for not
		 * at all.
		 */
		bool HandOverMusic(LevelHandler& target, float lowPass);
		/** @brief Takes the music out of the level handler, so another one can go on playing it, see @ref ContinueMusic() */
		std::unique_ptr<AudioStreamPlayer> TakeMusic(String& path);
		/**
		 * @brief Goes on playing music taken from another level handler instead of its own
		 *
		 * Returns `false` and leaves @p music as it is if it plays something else than @p path. The music is muffled
		 * by @p lowPass, 1 for not at all.
		 */
		bool ContinueMusic(std::unique_ptr<AudioStreamPlayer>& music, StringView path, float lowPass);
		/** @brief Muffles the music playing now by @p lowPass, 1 for not at all, as the editor fades it between its modes */
		void SetMusicMuffling(float lowPass);
#	endif
		/** @brief Returns `true` if the level is played from the level editor, it returns there when it's left */
		virtual bool IsEditorPlayTest() const;
		/** @brief Leaves the level editor the level is played from */
		virtual void ExitEditor();
		/** @brief Returns the debug tools of a level played from the level editor, or `nullptr` in a game */
		Editor::PlayTestDebug* GetPlayTestDebug() const {
			return _playTestDebug.get();
		}
#endif
		/**
		 * @brief Returns `true` if the level is loaded only to run its script, by the level editor
		 *
		 * Nothing of it is shown or heard, and its script writes no files.
		 */
		virtual bool IsSandbox() const {
			return false;
		}
		/** @brief Returns the part of the level the view of a given player shows, from its top left corner, the whole view without one */
		Rectf GetCameraView(Actors::Player* player) const;
		/** @brief Returns the player a given view is assigned to, or `nullptr` if there's none */
		Actors::Player* GetPlayerOfView(const Viewport* view) const;

		void OnAdvanceDestructibleTileAnimation(std::int32_t tx, std::int32_t ty, std::int32_t amount) override {}
		void OnTileFrozen(std::int32_t x, std::int32_t y) override;
#if defined(TILEMAP_LAYER_EFFECTS)
		Tiles::LayerEffectsTarget* GetLayerEffectsTarget(const Viewport* view) override;
		void OnLayerEffectsChanged() override;
#endif

	protected:
		/** @brief Describes current input state of a player */
		struct PlayerInput {
			/** @brief Bitmask of actions pressed in the current frame */
			std::uint64_t PressedActions;
			/** @brief Bitmask of actions pressed in the previous frame */
			std::uint64_t PressedActionsLast;
			/** @brief Desired movement vector */
			Vector2f RequiredMovement;
			/** @brief Movement vector applied while the input is frozen */
			Vector2f FrozenMovement;
			/** @brief Whether the input is frozen */
			bool Frozen;
			/** @brief Device the player pressed an action on last */
			InputDeviceType LastDevice;

			/** @brief Creates a new instance */
			PlayerInput();
		};

#ifndef DOXYGEN_GENERATING_OUTPUT
		// Hide these members from documentation before refactoring
		IRootController* _root;

#if defined(RHI_CAP_SHADERS) && defined(RHI_CAP_FRAMEBUFFERS)
		// Post-processing shaders (bloom + lighting compositing). Only backends with cheap programmable shaders
		// run the full-screen post-process chain, so these are absent on the software backend (see RhiFwd.h)
		Shader* _lightingMeshShader;
		Shader* _blurShader;
		Shader* _downsampleShader;
		Shader* _combineShader;
#else
		// Software renderer and the console fixed-function tiers: the bloom/lighting chain is gated out, but the
		// viewport compositor still needs the Combine programs so the device recognizes the draw (object label
		// "Combine" -> SwEffect::Combine, or the generated fixed-function entry's LightingCombine stage) and runs
		// the CPU dynamic-lighting combine in its place.
		Shader* _combineShader;
#endif
		// Acquired on EVERY tier: the water variant's own program is what carries the water description. On the
		// shader path that is its fragment stage, on the console tiers the fixed_function block that draws the
		// tint band over whatever the lighting stage produced (see CombineWithWater.shader)
		Shader* _combineWithWaterShader;
		// The water drawn mid-scene (see Water.shader)
		Shader* _waterShader;

		Rendering::UpscaleRenderPassWithClipping _upscalePass;
		// When the scene is supersampled (splitscreen zoom-out), the HUD and the in-game menu are rendered through this
		// separate pass at the native resolution and composited on top, so they stay crisp instead of being
		// supersampled with the scene
		Rendering::UpscaleRenderPassWithClipping _hudUpscalePass;
		bool _hudOverlayActive;
		// Whether the rescale shader is applied to the view of each player, not to all of them together at the end
		bool _rescalesViews;
#if defined(DEATH_DEBUG)
		// Console commands given on the command line by `/console <command>`, run on the first frame
		SmallVector<String, 0> _debugStartupCommands;
#endif

#if defined(WITH_EDITOR)
		// Created by the play-tests of the level editor before the level is initialized, see GetPlayTestDebug(); the root
		// node refers to it, so it's declared before it and outlives it
		std::unique_ptr<Editor::PlayTestDebug> _playTestDebug;
#endif
		// The images and sounds of the weapons of the level, declared before the actors that draw and play them, so it outlives them
		struct AcquiredWeaponAssets {
			SmallVector<String, 0> Images;
			SmallVector<String, 0> Sounds;
			~AcquiredWeaponAssets();
		};
		AcquiredWeaponAssets _weaponAssets;
		std::unique_ptr<SceneNode> _rootNode;
		std::unique_ptr<Texture> _noiseTexture;
		SmallVector<std::unique_ptr<Rendering::PlayerViewport>, 0> _assignedViewports;
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		// Only if the players can share a view, otherwise the screen is split into fixed parts
		std::unique_ptr<Rendering::DynamicSplitscreen> _dynamicSplitscreen;
#endif

#if defined(WITH_ANGELSCRIPT)
		std::unique_ptr<Scripting::LevelScriptLoader> _scripts;
#endif
		SmallVector<std::shared_ptr<Actors::ActorBase>, 0> _actors;
		SmallVector<Actors::Player*, LevelInitialization::MaxPlayerCount> _players;

		String _levelName;
		String _levelDisplayName;
		String _defaultNextLevel;
		String _defaultSecretLevel;
		GameDifficulty _difficulty;
		WeatherType _weatherType;
		std::uint8_t _weatherIntensity;
		ExitType _nextLevelType;
		float _nextLevelTime;
		String _nextLevelName;
		String _musicDefaultPath, _musicCurrentPath;
		Recti _levelBounds;
		bool _isReforged, _cheatsUsed;
		bool _checkpointCreated;
		// Zone of each player its events were last activated in, see ProcessEvents()
		SmallVector<AABBi, 4> _activatedZones;
		SmallVector<String, 0> _levelTexts;
		// Translations of the level texts the level carries, see Formats::LevelTextsChunk
		SmallVector<LocalizedLevelTexts, 0> _localizedLevelTexts;
		// The level texts as the original game had them, see Formats::ScriptDataChunk
		SmallVector<String, 0> _scriptTexts;
		WeaponsDescription _weapons;
#if defined(WITH_ANGELSCRIPT)
		// Tile images the level replaces, for the script to read (see LevelScriptLoader::ResolveTileSetPixels())
		SmallVector<Formats::TileDiffuseOverride, 0> _tileDiffuseOverrides;
		// Sprites the level recolors, for the script to apply, see Formats::ScriptDataChunk
		SmallVector<std::uint8_t, 0> _spriteRecolors;
#endif
		// Settings the level starts with, a script may change some of them later (see Formats::LevelSettingsChunk)
		Formats::LevelSettingsChunk::Settings _levelSettings;
		// Set once a bonus warp turned the coins of the level into gems
		bool _coinsTransmuted;
		// Level the water rests at, its surface moves to it and bobs around it, see UpdateWaterLevel()
		float _waterLevelTarget;
		// In pixels per tick of the original
		float _waterChangeSpeed;

		Events::EventSpawner _eventSpawner;
		std::unique_ptr<Events::EventMap> _eventMap;
		std::unique_ptr<Tiles::TileMap> _tileMap;
		// Child of the root node like the tile map, declared after it so it goes first
		std::unique_ptr<Rendering::WaterRenderer> _waterRenderer;
		// The same, `nullptr` where the effects can't be drawn
		std::unique_ptr<Effects::EffectSystem> _effects;
		Collisions::DynamicTreeBroadPhase _collisions;

		Vector2i _viewSize;
		// Size of the view the world is composited at and where the viewports are in it, see ViewportSetup
		Vector2i _sceneSize;
		Vector2i _sceneBound;
		Recti _gameArea;
		// The same in the coordinates of the HUD, see GetHudGameArea()
		Rectf _hudGameArea;
		// See GetMaxWorldViewSize()
		Vector2i _maxWorldViewSize;
		// Height of the world shown before this level, the viewports ease from it to their own (see UpdateViewTransition()), 0 if done
		std::int32_t _viewTransitionFromHeight;
		// Size a level script limited the view to, see SetMaxViewSize()
		Vector2i _maxViewSize;
		Rectf _viewBoundsTarget;
		std::int64_t _elapsedMillisecondsBegin;
		float _elapsedFrames;

#if defined(WITH_PHYSICS_PROBE)
		// Created on the first frame of a `/physics-probe` run and owns the whole harness
		std::unique_ptr<Tests::PhysicsProbe> _physicsProbe;
#endif

		float _checkpointFrames;
		float _waterLevel;
		// The water as the level script left it after onPlayer() in its last tick, see GetPlayerWaterLevel()
		float _playerWaterLevel;
		// Colors of the water at its surface and at the bottom of the view, see Rendering::CombineRenderer
		Vector3f _waterColorTop;
		Vector3f _waterColorBottom;
		bool _playerWaterLevelSet;
		// The water is still there for the actors, but not drawn
		bool _waterHidden;
		// Index of the layer the water is drawn in front of, or Formats::LevelSettingsChunk::WaterInFront, see GetWaterDepth()
		std::int32_t _waterLayer;
		// How players move under water, see GetWaterInteraction()
		WaterInteraction _waterInteraction;
		// How the ambient lighting goes with the water, see Rendering::PlayerViewport
		Formats::LevelSettingsChunk::WaterLighting _waterLighting;
		// Whether a level with water is shown in full light with WaterLighting::None, set only with a script made for JJ2+,
		// other levels keep their ambient lighting
		bool _waterFullLight;
		Vector4f _defaultAmbientLight;
#if defined(WITH_AUDIO)
		std::unique_ptr<AudioStreamPlayer> _music;
		// Frames left before the level music opened on load starts playing (see OnBeginFrame()), or 0
		// Frames between two attempts to restart music that was stopped from outside the game
		static constexpr std::int32_t MusicRestartDelay = 60;

		std::int32_t _musicStartDelay;
		// Strength of the echo of the sounds, 0 for none (see SetSfxEcho())
		float _sfxEcho;
		SmallVector<std::shared_ptr<AudioBufferPlayer>> _playingSounds;
		// Sounds of objects being restored, not started yet (see _activatingRestoredActors)
		SmallVector<std::shared_ptr<AudioBufferPlayer>, 0> _restoringSounds;
		std::shared_ptr<AudioBufferPlayer> _sugarRushMusic;

		// A quieter repeat of a sound, played later while the sounds echo (see SetSfxEcho())
		struct SfxEcho {
			AudioBuffer* Buffer;
			Vector2f Pos;
			float Gain;
			float Pitch;
			float FramesLeft;
			bool SourceRelative;
		};
		SmallVector<SfxEcho, 0> _sfxEchoes;

		// Queues the echoes of a sound that was just played
		void QueueSfxEchoes(AudioBuffer* buffer, const Vector3f& pos, bool sourceRelative, float gain, float pitch);
		// Plays a sound without echoes
		std::shared_ptr<AudioBufferPlayer> PlaySfxOnce(AudioBuffer* buffer, const Vector3f& pos, bool sourceRelative, float gain, float pitch, bool looping);
#endif
		Metadata* _commonResources;
		std::unique_ptr<UI::HUD> _hud;
		std::unique_ptr<UI::InGameConsole> _console;
		std::shared_ptr<UI::Menu::InGameMenu> _pauseMenu;
		std::shared_ptr<Actors::Bosses::BossBase> _activeBoss;
		std::int32_t _gamepadCount;
		// The boss is defeated and gone, so the level ends in the next frame
		bool _endsAfterBoss;
		// Restored objects are being activated, their sounds are started afterwards only if they loop
		bool _activatingRestoredActors;

		// Actors (and the water and weather that go with them) at the last checkpoint, restored when a player dies,
		// taken at the end of the frame the checkpoint was activated in, when all actors are updated
		LevelStateSnapshot _checkpointSnapshot;
		bool _checkpointSnapshotPending;
		// State of the previous level to return to once this (special) level is completed
		std::shared_ptr<const LevelStateSnapshot> _returnLevelState;
		// State of this level taken right before it was left to a special level
		std::shared_ptr<const LevelStateSnapshot> _leftLevelState;
		// Special levels that were completed from this level, they cannot be entered from it again (see CanTakeLevelExit())
		SmallVector<String, 0> _completedSpecialLevels;
		// State of the script of a restored level, applied once the script started (see ApplyPendingScriptState())
		struct PendingScriptRestore {
			LevelStateSnapshot State;
			// The restored objects by their indices in the snapshot
			SmallVector<std::weak_ptr<Actors::ActorBase>, 0> RestoredActors;
		};
		PendingScriptRestore _pendingScriptRestore;

		BitArray _pressedKeys;
		std::uint32_t _overrideActions;
		Vector2f _overrideMovement;
#if defined(WITH_ADMIN_PANEL)
		// The administration of the server took all of the input in the last frame, see IRootController::IsInputTakenByAdministration()
		bool _wasInputTaken;
#endif
		PlayerInput _playerInputs[ControlScheme::MaxSupportedPlayers];

#if defined(NCINE_HAS_GAMEPAD_RUMBLE)
		RumbleProcessor _rumble;
		HashMap<String, std::shared_ptr<RumbleDescription>> _rumbleEffects;
#endif
#endif

		/** @brief Invokes the specified callback asynchronously, usually at the end of current frame */
		void InvokeAsync(Function<void()>&& callback);

		/** @brief How the viewports of the level are rendered, see @ref GetViewportSetup() */
		struct ViewportSetup {
			/** @brief Size of the view the HUD and the menus are laid out in, in pixels */
			Vector2i ViewSize;
			/**
			 * @brief Size of the view the world is composited at, in pixels
			 *
			 * The same as @ref ViewSize, unless the world is shown larger than the interface. The HUD is then drawn
			 * at its own size over it.
			 */
			Vector2i SceneSize;
			/** @brief Upper bound @ref SceneSize was fitted into, the view eases to its new size when it changes */
			Vector2i SceneBound;
			/** @brief Part of the scene the viewports are laid out in, the rest is left as bars at the sides */
			Recti GameArea;
			/** @brief Factor the scene is supersampled by, 1 for none */
			std::int32_t Supersample;
			/** @brief Whether the view is shown as it is, without the rescale shader --- for a view of the size of the window */
			bool NativeOutput;
		};

		/**
		 * @brief Returns how the viewports of the level are rendered for a given size of the window
		 *
		 * The game renders the scene at a smaller size, see @ref DefaultWidth and @ref DefaultHeight, and upscales it.
		 * The level editor renders it at the size of the window.
		 */
		virtual ViewportSetup GetViewportSetup(std::int32_t width, std::int32_t height);
		/** @brief Returns `true` if the view may start easing to its own size, see @ref Rendering::PlayerViewport::StartViewTransition() */
		virtual bool CanReleaseViewTransition() const;
		/** @brief Returns the size the view is limited to by @ref SetMaxViewSize(), zero if it isn't */
		Vector2i GetMaxViewSize() const;
		/** @brief Returns the widest aspect ratio the world may be shown at by @ref SetMaxViewSize(), at least 16:9 */
		float GetMaxViewAspect() const;
		/** @brief Returns the widest aspect ratio the world is shown at on a display of this device, see @ref PreferencesCache::ExtendUltrawideView */
		float GetLocalMaxViewAspect() const;
		/** @brief Returns the largest part of the level a player may be shown now, see @ref GetMaxWorldViewSize() */
		virtual Vector2i CalculateMaxWorldViewSize() const;
		/**
		 * @brief Loads the level of the handler into a level descriptor
		 *
		 * The level is looked up by its name, and in the `unknown` episode if it isn't found there.
		 */
		virtual bool LoadLevel(LevelDescriptor& descriptor);
		/** @brief Returns the options the level is loaded with, which decide what events are present */
		virtual LevelLoadOptions GetLevelLoadOptions() const;
		/** @brief Attaches all required level components to the handler */
		virtual void AttachComponents(LevelDescriptor&& descriptor);
		/**
		 * @brief Loads the scripts of the level, if there are any and they are allowed
		 *
		 * The script is a `.j2as` file next to the level file. The level editor doesn't run scripts while a level is
		 * being edited.
		 */
		virtual void LoadLevelScripts(StringView fullPath);
		/** @brief Adds scripts that run next to the one of the level, also if the level has none */
		virtual void CollectMutators(SmallVectorImpl<Scripting::ScriptMutator>& mutators);
		/**
		 * @brief Loads the scripts of the level, with @p scriptText read in place of the `.j2as` file if it's not empty
		 *
		 * With an empty path of the level file, only the mutators are loaded, see @ref CollectMutators().
		 */
		void LoadLevelScripts(StringView fullPath, StringView scriptText);
		/** @brief Applies the settings of the level that its properties have no room for, the water and the rules */
		void ApplyLevelSettings(const Formats::LevelSettingsChunk::Settings& settings);
		/**
		 * @brief Sets the layer the water is drawn in front of
		 *
		 * @param layerIndex  Index of the layer, @ref Formats::LevelSettingsChunk::WaterInFront or @ref Formats::LevelSettingsChunk::WaterHidden
		 */
		void SetWaterLayer(std::int32_t layerIndex);
		/**
		 * @brief Returns the depth the water is drawn at in the middle of the scene
		 *
		 * The depth of the nearest visible layer in front of the layer the water is in front of, everything below it is
		 * under the water and the rest is drawn over it. `0` if the water is drawn in front of everything by the combine
		 * pass, or not at all.
		 */
		std::uint16_t GetWaterDepth() const;
		/** @brief Returns `true` if the water may be drawn in the middle of the scene, which needs passes of its own */
		bool MayDrawWaterInScene() const;
		/** @brief Creates HUD */
		virtual std::unique_ptr<UI::HUD> CreateHUD();
		/** @brief Spawns all players */
		virtual void SpawnPlayers(const LevelInitialization& levelInit);
		/**
			@brief Returns where a co-op player can actually be placed, given the offset that would separate them

			The offset exists only so players do not start standing inside one another, and applying it blind
			puts the second one inside the tileset wherever the level starts in a tight space --- reported on
			`rescue/colon2`, where the start is barely taller than the player and the lift buried them from
			the first frame. Tried at full strength, then at half, then not at all.

			Shared with @ref Multiplayer::MpLevelHandler, which spawns local splitscreen players through its
			own override and had the same defect with its own copy of the arithmetic --- an unchecked 30 px
			lift. That is the reason this is a function rather than a few lines at each site: the two paths
			look alike, are reached by different routes @m_span{m-text m-dim} (the menu's co-op goes through
			the multiplayer handler, a `/level` start does not) @m_endspan, and a fix applied to one of them
			silently leaves the other broken.

			@param spawnPosition  Where the level says the player starts
			@param offset         What to add to separate this player from the others; zero returns the start
			@return               The first of the offset, half the offset and no offset that the player fits in
		*/
		Vector2f FindClearSpawnPosition(Vector2f spawnPosition, Vector2f offset);
		/** @brief Creates a player instance while restoring a resumable state from a stream (one per serialized player) */
		virtual std::shared_ptr<Actors::Player> CreateResumablePlayer(std::int32_t index);
		bool IsCheatingAllowed(Actors::Player* player) override;

		/** @brief Called after the level is loaded and all players were spawned */
		virtual void OnInitialized();
		/** @brief Called before an actor (object) is destroyed */
		virtual void BeforeActorDestroyed(Actors::ActorBase* actor);
		/** @brief Processes events */
		virtual void ProcessEvents(float timeMult);
		/** @brief Processes transition to the next level if queued */
		virtual void ProcessQueuedNextLevel();
		/** @brief Prepares @ref LevelInitialization for transition to the next level */
		virtual void PrepareNextLevelInitialization(LevelInitialization& levelInit);
		/**
		 * @brief Returns `true` if actors can be stored in level state snapshots
		 *
		 * Snapshots make it possible to roll back all actors to the last checkpoint, to resume them from a saved
		 * state and to return from a special level to the exact state the previous level was left in.
		 */
		virtual bool CanUseLevelStateSnapshots() const;
		/** @brief Returns full name of the level that follows after the level is exited with the specified exit type */
		String ResolveNextLevelName(ExitType exitType, StringView nextLevel) const;
		/**
		 * @brief Returns `true` if the specified level is a special level
		 *
		 * A special level specifies itself as its next level, it has no successor of its own and returns back to
		 * the level it was entered from once completed (e.g., "Gargoyle's Lair" from "Medieval Kineval").
		 */
		static bool IsReturnLevel(StringView levelName);
		/**
		 * @brief Returns `true` if the exit type is a secret exit
		 *
		 * The level a secret exit leads to always returns back to the level it was entered from, whatever its
		 * next level is, see @ref ReturnsFromSecretLevel().
		 */
		static bool IsSecretExit(ExitType exitType);
		/** @brief Returns `true` if the current level was entered through a secret exit and the exit type returns back from it */
		bool ReturnsFromSecretLevel(ExitType exitType) const;

		/** @brief Returns bounds of a player viewport inside the part of the scene the viewports are laid out in */
		Recti GetPlayerViewportBounds(const Recti& area, std::int32_t index);
#if defined(WITH_DYNAMIC_SPLITSCREEN) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Returns `true` if there are more local players and they may share a view, see @ref PreferencesCache::DynamicSplitscreen
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		bool ShouldUseDynamicSplitscreen() const;
		/**
		 * @brief Returns how many times larger part of the level a view can show, see @ref Rendering::DynamicSplitscreen::GetMaxZoom()
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		float GetMaxDynamicZoom(Vector2i sceneBound) const;
		/**
		 * @brief Returns `true` if the player is dead and hidden, and waits for a respawn
		 *
		 * @partialsupport Available only if `WITH_DYNAMIC_SPLITSCREEN` is defined.
		 */
		bool IsPlayerWaiting(Actors::ActorBase* player) const;
#endif
		/** @brief Returns `true` if all players play together */
		virtual bool IsCooperativeGame() const;
		/** @brief Registers all render passes into the viewport chain, which has to be empty */
		void RegisterViewports();
		/** @brief Lets the view transitions of all viewports go on once the level is shown */
		void UpdateViewTransition();
		/** @brief Moves the water surface to its level and bobs it, @p ticks are ticks of the original */
		void UpdateWaterLevel(float ticks);
		/** @brief Processes weather */
		void ProcessWeather(float timeMult);
		/** @brief Resolves collisions, also applies the positions of all actors to their renderers if @p updateRenderers */
		void ResolveCollisions(float timeMult, bool updateRenderers);
		/** @brief Assigns viewport */
		void AssignViewport(Actors::Player* player);
		/** @brief Unassigns viewport */
		void UnassignViewport(Actors::Player* player);
		/** @brief Commits changes in assigned viewports */
		void CommitViewports();
		/** @brief Returns the upscale pass that hosts the HUD and in-game menu (the native-resolution overlay pass when the scene is supersampled, otherwise the scene pass) */
		Rendering::UpscaleRenderPassWithClipping& GetActiveOverlayPass();
		/** @brief Returns the scene node that the HUD and other overlay UI should attach to */
		SceneNode* GetHudParentNode();
		/** @brief Initializes camera for specified viewport */
		void InitializeCamera(Rendering::PlayerViewport& viewport);
		/** @brief Updates pressed actions */
		void UpdatePressedActions();
		/** @brief Updates rich presence */
		void UpdateRichPresence();
		/** @brief Initializes common rumble effects */
		void InitializeRumbleEffects();
		/** @brief Registers a rumple effect */
		RumbleDescription* RegisterRumbleEffect(StringView name);

		/** @brief Pauses the game */
		virtual void PauseGame();
		/** @brief Resumes the paused game */
		virtual void ResumeGame();
		/** @brief Pauses all sound effects that are playing, see @ref ResumeAllSfx() */
		void PauseAllSfx();
		/** @brief Plays all paused sound effects again */
		void ResumeAllSfx();
		/** @brief Shows the in-game console */
		virtual void ShowConsole();
		/** @brief Hides the in-game console */
		virtual void HideConsole();
		/**
		 * @brief Releases the level script and the actors while the rest of the level is still there
		 *
		 * Destructors of script objects may call back into the level (JJ2+ behaviors write to the console). Called by the
		 * destructor, and earlier by a derived handler whose overrides they should still see.
		 */
		void ReleaseScripts();

		/**
		 * @brief Applies the cheat matching the specified command to the specified players
		 *
		 * @param line      Command to look up
		 * @param targets   Players the cheat is applied to, pass an empty view to only check whether @p line is a cheat
		 * @return `true` if @p line is a known cheat command
		 *
		 * The command is not validated against @ref IsCheatingAllowed, the caller is responsible for it.
		 */
		bool ApplyCheat(StringView line, ArrayView<Actors::Player* const> targets);

#if defined(WITH_IMGUI)
		ImVec2 WorldPosToScreenSpace(const Vector2f pos, const Rendering::PlayerViewport& viewport);
#endif

	private:
		bool TryInvokeCheat(StringView line);

		// Level state snapshots, see CanUseLevelStateSnapshots()
		void CreateCheckpointSnapshot();
		void RestoreCheckpointSnapshot();
		void ApplyPendingScriptState();
		// The objects of the level, a checkpoint without the shots and without what survives a death anyway
		void SerializeActorsToStream(Stream& dest, bool forCheckpoint, Actors::ActorStateContext& context);
		bool InitializeActorsFromStream(MemoryStream& src, Actors::ActorStateContext& context);
		void SerializeLevelState(Stream& dest, StringView specialLevel, bool secretExit);
		bool InitializeFromLevelState(const LevelStateSnapshot& state, const LevelInitialization& levelInit);

		void CheatKill(ArrayView<Actors::Player* const> targets);
		void CheatGod(ArrayView<Actors::Player* const> targets);
		void CheatNext(ArrayView<Actors::Player* const> targets);
		void CheatGuns(ArrayView<Actors::Player* const> targets);
		void CheatRush(ArrayView<Actors::Player* const> targets);
		void CheatGems(ArrayView<Actors::Player* const> targets);
		void CheatBird(ArrayView<Actors::Player* const> targets);
		void CheatLife(ArrayView<Actors::Player* const> targets);
		void CheatPower(ArrayView<Actors::Player* const> targets);
		void CheatCoins(ArrayView<Actors::Player* const> targets);
		void CheatMorph(ArrayView<Actors::Player* const> targets);
		void CheatShield(ArrayView<Actors::Player* const> targets);
		void CheatFly(ArrayView<Actors::Player* const> targets);

		// Creates the node every object of the level is under, it runs on the time of the play-test with the level editor
		std::unique_ptr<SceneNode> CreateRootNode();
	};
}