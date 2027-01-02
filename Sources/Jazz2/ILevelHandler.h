#pragma once

#include "LevelInitialization.h"
#include "PlayerAction.h"
#include "WarpFlags.h"
#include "WeatherType.h"
#include "WeaponDefinition.h"
#include "Actors/ActorBase.h"
#include "Actors/Enemies/Bosses/BossBase.h"

#include "../nCine/Audio/AudioBufferPlayer.h"

#include <Base/TypeInfo.h>

namespace Death::IO
{
	class Stream;
}

using namespace Death::IO;

namespace Jazz2
{
	namespace Events
	{
		class EventSpawner;
		class EventMap;
	}

	namespace Tiles
	{
		class TileMap;
	}

	namespace Actors
	{
		class Player;

		namespace Weapons
		{
			class ShotBase;
		}
	}

	namespace Effects
	{
		class EffectSystem;
		struct EffectEvent;
	}

	/** @brief How @ref ILevelHandler::OverrideCameraView() changes the camera of a player on an axis */
	enum class CameraOverride : std::uint8_t
	{
		Keep,		/**< Stays as it is */
		Follow,		/**< Follows the player again */
		Fix			/**< Fixed at the given position */
	};

	/** @brief How players move under water, see @ref ILevelHandler::GetWaterInteraction() */
	enum class WaterInteraction : std::uint8_t
	{
		Swim,		/**< Players swim */
		LowGravity	/**< Players walk and jump as on land, but fall more slowly */
	};

	/**
		@brief Base interface of a level handler

		Abstracts the running level for the rest of the engine, exposing the tile map, event map, event spawner and
		difficulty, together with queries about the session (local, server, pausable, reforged). Implemented by
		@ref LevelHandler for local play and by the multiplayer variants.
	*/
	class ILevelHandler
	{
		DEATH_RUNTIME_OBJECT();

	public:
		/** @{ @name Constants */

		/** @brief Layer of the main plane */
		static constexpr std::int32_t MainPlaneZ = 500;
		/** @brief Layer of sprites */
		static constexpr std::int32_t SpritePlaneZ = MainPlaneZ + 10;
		/** @brief Layer of players */
		static constexpr std::int32_t PlayerZ = MainPlaneZ + 20;

		/** @} */

		/** @brief Initializes the level handler from @ref LevelInitialization */
		virtual bool Initialize(const LevelInitialization& levelInit) = 0;
		/** @brief Initializes the level handler from a saved game, it resumes at the moment it was saved */
		virtual bool Initialize(Stream& src) = 0;

		/** @brief Returns event spawner for the level */
		virtual Events::EventSpawner* EventSpawner() = 0;
		/** @brief Returns event map for the level */
		virtual Events::EventMap* EventMap() = 0;
		/** @brief Returns tile map for the level */
		virtual Tiles::TileMap* TileMap() = 0;
		/**
		 * @brief Returns procedural effects of the level
		 *
		 * Returns `nullptr` if they are switched off (see @ref PreferencesCache::VolumetricEffects), not supported or
		 * there is nothing to draw them (a server). Objects then draw their sprites instead.
		 */
		virtual Effects::EffectSystem* GetEffects() = 0;
		/** @brief Returns `true` if a position of the level is seen by any local player, or could be soon */
		virtual bool IsNearView(Vector2f pos) const = 0;

		/** @brief Return current difficulty */
		virtual GameDifficulty GetDifficulty() const = 0;
		/** @brief Returns `true` if the level handler is on a local session */
		virtual bool IsLocalSession() const = 0;
		/** @brief Returns `true` if the level handler is on a server or a local session */
		virtual bool IsServer() const = 0;
		/** @brief Returns `true` if the level handler is pausable */
		virtual bool IsPausable() const = 0;
		/** @brief Returns `true` if Reforged Gameplay is enabled */
		virtual bool IsReforged() const = 0;
		/** @brief Returns `true` if a player may climb ledges, see @ref PreferencesCache::EnableLedgeClimb */
		virtual bool IsLedgeClimbEnabled(const Actors::Player* player) const = 0;
		/** @brief Returns `true` if sugar rush can be activated */
		virtual bool CanActivateSugarRush() const = 0;
		/** @brief Returns `true` if event can be safely despawned */
		virtual bool CanEventDisappear(EventType eventType) const = 0;
		/** @brief Returns `true` if a shot of @p shooter (may be `nullptr`) can freeze @p actor */
		virtual bool CanFreezeActor(Actors::ActorBase* actor, Actors::ActorBase* shooter) = 0;
		/** @brief Returns `true` if players can collide with each other */
		virtual bool CanPlayersCollide() const = 0;
		/** @brief Returns level bounds including camera limits */
		virtual Recti GetLevelBounds() const = 0;
		/** @brief Returns the bounds a player is kept in, @ref GetLevelBounds() unless the limited view is of somebody else */
		virtual Recti GetBoundsOfPlayer(Actors::Player* player) {
			return GetLevelBounds();
		}
		/** @brief Returns number of elapsed frames */
		virtual float GetElapsedFrames() const = 0;
		/** @brief Returns current gravity force */
		virtual float GetGravity() const = 0;
		/** @brief Returns current water level */
		virtual float GetWaterLevel() const = 0;
		/**
		 * @brief Returns the water level the players swim by
		 *
		 * The same as @ref GetWaterLevel(), unless a level script changes the water in its ticks - the water as the script
		 * left it for the players then, before its objects (see @ref LevelHandler::GetPlayerWaterLevel()).
		 */
		virtual float GetPlayerWaterLevel() const = 0;
		/** @brief Returns default invulnerable time when a player is hurt */
		virtual float GetHurtInvulnerableTime() const = 0;
		/** @brief Returns how long a shield from a monitor lasts, relative to single player */
		virtual float GetShieldDurationScale() const = 0;
		/**
		 * @brief Returns `true` if a boss health bar should be shown, together with the boss' health
		 *
		 * Online clients never own the boss actor (boss activation is server-side only), so multiplayer reports the
		 * health synchronized from the server instead of reading the local boss actor.
		 */
		virtual bool GetActiveBossHealth(std::int32_t& health, std::int32_t& maxHealth) const = 0;
		/** @brief Returns `true` from the moment a boss was activated until its fight is over, not known on a client of an online session */
		virtual bool IsBossActive() const = 0;

		/** @brief Returns list of actors (objects) */
		virtual ArrayView<const std::shared_ptr<Actors::ActorBase>> GetActors() const = 0;
		/** @brief Returns list of players */
		virtual ArrayView<Actors::Player* const> GetPlayers() const = 0;
		/**
		 * @brief Returns the player actor @p player is standing/landing on (one-way platform check), or `nullptr`
		 *
		 * Shared by local splitscreen co-op and online sessions to let players stand on top of each other. Local
		 * sessions search the player list; online sessions also search remote players on clients.
		 */
		virtual Actors::ActorBase* FindPlayerToStandOn(Actors::Player* player, float timeMult) = 0;
		/**
		 * @brief Returns the fur color a player should actually be recolored with
		 *
		 * Lets the level handler override a player's configured color; multiplayer team modes use this to force
		 * the team color.
		 */
		virtual std::uint32_t GetPlayerFurColor(const Actors::Player* player, std::uint32_t furColor) const = 0;

		/** @brief Returns the abilities of a character */
		virtual CharacterProfile GetCharacterProfile(PlayerType type) const = 0;

		/** @brief Returns `true` if a bonus warp turns the coins lying in the level into gems */
		virtual bool WarpsTransmuteCoins() const = 0;
		/** @brief Returns `true` if the coins lying in the level have turned into gems */
		virtual bool AreCoinsTransmuted() const = 0;
		/** @brief Turns the coins lying in the level into gems, as a bonus warp that costs coins does */
		virtual void TransmuteCoins() = 0;

		/** @brief Returns how players move under water */
		virtual WaterInteraction GetWaterInteraction() const = 0;

		/** @brief Returns default ambient light intensity */
		virtual float GetDefaultAmbientLight() const = 0;
		/** @brief Returns current ambient light intensity */
		virtual float GetAmbientLight(Actors::Player* player) const = 0;
		/** @brief Sets current ambient light intensity */
		virtual void SetAmbientLight(Actors::Player* player, float value) = 0;

		/** @brief Adds an actor (object) to the level */
		virtual void AddActor(std::shared_ptr<Actors::ActorBase> actor) = 0;

		/** @brief Plays a sound effect for a given actor (object) */
		virtual std::shared_ptr<AudioBufferPlayer> PlaySfx(Actors::ActorBase* self, StringView identifier, AudioBuffer* buffer, const Vector3f& pos, bool sourceRelative, float gain = 1.0f, float pitch = 1.0f, SfxFlags flags = SfxFlags::None) = 0;
		/**
		 * @brief Stops a sound effect of a given actor (object) started with @ref SfxFlags::Exclusive
		 *
		 * Stops @p player, the instance playing here (may be `nullptr`), and the instance the remote peers play
		 * for the same actor and identifier, which the actor has no handle to.
		 */
		virtual void StopSfx(Actors::ActorBase* self, StringView identifier, AudioBufferPlayer* player) = 0;
		/** @brief Plays a common sound effect */
		virtual std::shared_ptr<AudioBufferPlayer> PlayCommonSfx(StringView identifier, const Vector3f& pos, float gain = 1.0f, float pitch = 1.0f) = 0;
		/** @brief Warps a camera to its assigned target */
		virtual void WarpCameraToTarget(Actors::ActorBase* actor, bool fast = false) = 0;
		/** @brief Returns `true` if a specified AABB is empty */
		virtual bool IsPositionEmpty(Actors::ActorBase* self, const AABBf& aabb, Tiles::TileCollisionParams& params, Actors::ActorBase** collider) = 0;

		/** @overload */
		bool IsPositionEmpty(Actors::ActorBase* self, const AABBf& aabb, Tiles::TileCollisionParams& params) {
			Actors::ActorBase* collider;
			return IsPositionEmpty(self, aabb, params, &collider);
		}

		/** @brief Calls the callback function for all colliding objects with specified AABB */
		virtual void FindCollisionActorsByAABB(const Actors::ActorBase* self, const AABBf& aabb, Function<bool(Actors::ActorBase*)>&& callback) = 0;
		/** @brief Calls the callback function for all colliding objects with specified circle */
		virtual void FindCollisionActorsByRadius(float x, float y, float radius, Function<bool(Actors::ActorBase*)>&& callback) = 0;
		/** @brief Calls the callback function for all colliding players with specified AABB */
		virtual void GetCollidingPlayers(const AABBf& aabb, Function<bool(Actors::ActorBase*)>&& callback) = 0;

		/** @brief Broadcasts specified event to all other actors */
		virtual void BroadcastTriggeredEvent(Actors::ActorBase* initiator, EventType eventType, std::uint8_t* eventParams) = 0;
		/** @brief Starts transition to change current level */
		virtual void BeginLevelChange(Actors::ActorBase* initiator, ExitType exitType, StringView nextLevel = {}) = 0;
		/**
		 * @brief Returns `true` if a level exit of the specified type leading to the specified level can be taken
		 *
		 * A special level returns back to the level it was entered from once it's completed, and it cannot be
		 * entered from there again (see @ref LevelInitialization::ReturnLevelState).
		 */
		virtual bool CanTakeLevelExit(ExitType exitType, StringView nextLevel) const = 0;

		/** @brief Sends a packet to the other side of a non-local session */
		virtual void SendPacket(const Actors::ActorBase* self, ArrayView<const std::uint8_t> data) = 0;

		/** @brief Called when a boss is activated */
		virtual void HandleBossActivated(Actors::Bosses::BossBase* boss, Actors::ActorBase* initiator = nullptr) = 0;
		/** @brief Called when the level is changed */
		virtual void HandleLevelChange(LevelInitialization&& levelInit) = 0;
		/** @brief Called when the game is over */
		virtual void HandleGameOver(Actors::Player* player) = 0;
		/** @brief Returns `true` if cheats are enabled for the specified player, `nullptr` refers to the local console */
		virtual bool IsCheatingAllowed(Actors::Player* player) = 0;
		/** @brief Called when a player dies */
		virtual bool HandlePlayerDied(Actors::Player* player) = 0;
		/** @brief Called when a player warps */
		virtual void HandlePlayerWarped(Actors::Player* player, Vector2f prevPos, WarpFlags flags) = 0;
		/**
		 * @brief Called after a server-side force/knockback is applied to a player
		 *
		 * Allows the change to be synchronized to the owning client in a non-local session.
		 *
		 * @param player            Player that was pushed
		 * @param controlLossTime   Frames the player can't steer for, see @ref Actors::Player::ThrowAway()
		 */
		virtual void HandlePlayerPushed(Actors::Player* player, float controlLossTime = 0.0f) = 0;
		/** @brief Called when a player fires a weapon, returns `true` if its shots were fired by something else (a level script) */
		virtual bool HandlePlayerFire(Actors::Player* player, WeaponType weaponType) = 0;
		/**
		 * @brief Called when a shot is about to hit a wall, returns `true` if it hit something in front of the wall instead
		 *
		 * @param shot	Shot that is about to hit the wall
		 * @param box	Everything the shot touches in the step that ends in the wall
		 */
		virtual bool HandleShotHitWall(Actors::Weapons::ShotBase* shot, const AABBf& box) = 0;
		/** @brief Returns what the level makes of a weapon (see @ref Formats::WeaponsChunk) */
		virtual const WeaponDefinition& GetWeaponDefinition(WeaponType weaponType) const = 0;
		/** @brief Returns `true` if the weapon fires the shots of the game, `false` if it's a weapon of the level or a level script gave its bullets a behavior */
		virtual bool IsStockWeapon(WeaponType weaponType) const = 0;
		/** @brief Returns `true` if a level script controls the bullets of the weapon, see @ref HandlePlayerFire() */
		virtual bool IsScriptedWeapon(WeaponType weaponType) const = 0;
		/** @brief Returns the weapons of the level with the images they use */
		virtual const WeaponsDescription& GetWeapons() const = 0;
		/** @brief Called when a player collects or losts coins */
		virtual void HandlePlayerCoins(Actors::Player* player, std::int32_t prevCount, std::int32_t newCount) = 0;
		/** @brief Called when a player collects or losts gems */
		virtual void HandlePlayerGems(Actors::Player* player, std::uint8_t gemType, std::int32_t prevCount, std::int32_t newCount) = 0;
		/** @brief Sets checkpoint for a given player */
		virtual void SetCheckpoint(Actors::Player* player, Vector2f pos) = 0;
		/** @brief Rolls back to the last checkpoint for a given player */
		virtual void RollbackToCheckpoint(Actors::Player* player) = 0;
		/** @brief Called when a player activates sugar rush */
		virtual void HandleActivateSugarRush(Actors::Player* player) = 0;
		/** @brief Called when an object creates a particle debris on perish */
		virtual void HandleCreateParticleDebrisOnPerish(const Actors::ActorBase* self, Actors::ParticleDebrisEffect effect, Vector2f speed) = 0;
		/** @brief Returns `true` if the event of a tile makes no object (a level script made the objects of the event inactive) */
		virtual bool IsEventSpawnSuppressed(EventType type, const std::uint8_t* params) {
			return false;
		}
		/** @brief Called when an object creates a sprite debris */
		virtual void HandleCreateSpriteDebris(const Actors::ActorBase* self, AnimState state, std::int32_t count, float elasticity, bool vanishAtRest) = 0;
		/**
		 * @brief Called when an object creates a one-shot procedural effect
		 *
		 * Spawns it if the effects are drawn here (see @ref GetEffects()) and sends it to remote peers of a non-local
		 * session, which is why it's called even where nothing draws it.
		 */
		virtual void HandleCreateEffect(const Effects::EffectEvent& e) = 0;
		/** @brief Shows a text notification */
		virtual void ShowLevelText(StringView text, Actors::ActorBase* initiator = nullptr) = 0;
		/** @brief Returns a level text */
		virtual StringView GetLevelText(std::uint32_t textId, std::int32_t index = -1, std::uint32_t delimiter = 0) = 0;
		/** @brief Override specified level text */
		virtual void OverrideLevelText(std::uint32_t textId, StringView value) = 0;
		/** @brief Returns camera position of a given player */
		virtual Vector2f GetCameraPos(Actors::Player* player) const = 0;
		/** @brief Limits camera viewport for a given player */
		virtual void LimitCameraView(Actors::Player* player, Vector2f playerPos, std::int32_t left, std::int32_t width) = 0;
		/**
		 * @brief Fixes the camera of a given player at a position of the level, or lets it follow the player again, on each axis
		 *
		 * The position is where the top left corner of the view is, or its center if @p centered is `true`. Unless
		 * @p instant is `true`, the camera takes half a second to get there, as `jjPLAYER::cameraFreeze()` of JJ2+.
		 */
		virtual void OverrideCameraView(Actors::Player* player, CameraOverride modeX, float x, CameraOverride modeY, float y,
			bool centered = false, bool instant = true) = 0;
		/** @brief Shake camera for a given player */
		virtual void ShakeCameraView(Actors::Player* player, float duration) = 0;
		/** @brief Shake camera for all players near a given position */
		virtual void ShakeCameraViewNear(Vector2f pos, float duration) = 0;
		/** @brief Returns state of a given trigger in the tile map */
		virtual bool GetTrigger(std::uint8_t triggerId) = 0;
		/** @brief Sets state of a given trigger in the tile map */
		virtual void SetTrigger(std::uint8_t triggerId, bool newState) = 0;
		/** @brief Sets current level weather */
		virtual void SetWeather(WeatherType type, std::uint8_t intensity) = 0;
		/** @brief Plays specified music */
		virtual bool BeginPlayMusic(StringView path, bool setDefault = false, bool forceReload = false) = 0;

		/** @brief Returns `true` if player action is pressed */
		virtual bool PlayerActionPressed(Actors::Player* player, PlayerAction action, bool includeGamepads = true) = 0;
		/** @overload */
		virtual bool PlayerActionPressed(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad) = 0;
		/** @brief Returns `true` if player action is hit (newly pressed) */
		virtual bool PlayerActionHit(Actors::Player* player, PlayerAction action, bool includeGamepads = true) = 0;
		/** @overload */
		virtual bool PlayerActionHit(Actors::Player* player, PlayerAction action, bool includeGamepads, bool& isGamepad) = 0;
		/** @brief Returns value of desired horizontal player movement */
		virtual float PlayerHorizontalMovement(Actors::Player* player) = 0;
		/** @brief Returns value of desired vertical player movement */
		virtual float PlayerVerticalMovement(Actors::Player* player) = 0;
		/** @brief Executes a rumble effect */
		virtual void PlayerExecuteRumble(Actors::Player* player, StringView rumbleEffect) = 0;
	};
}