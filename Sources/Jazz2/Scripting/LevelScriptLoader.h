#pragma once

#if defined(WITH_ANGELSCRIPT) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "ScriptLoader.h"
#include "PlayerScriptSandbox.h"
#include "ScriptStateSerializer.h"
#include "Legacy/Definitions.h"
#include "../ILevelHandler.h"
#include "../Formats/LevelFile.h"
#include "../Input/ControlScheme.h"
#include "../Formats/TileSetFile.h"
#include "../../nCine/Base/BitArray.h"

namespace Jazz2::UI
{
	class Canvas;
	class HUD;
}

namespace nCine
{
	class AppConfiguration;
	class AudioBuffer;
	class AudioStreamPlayer;
	class Texture;
}

namespace Jazz2::Compatibility
{
	class AnimSetMapping;
}

namespace Jazz2::Resources
{
	struct GenericGraphicResource;
}

namespace Jazz2::Tiles
{
	struct LayerDescription;
	struct TileMapLayer;
}

namespace Jazz2::Scripting
{
	namespace Legacy
	{
		struct jjCANVAS;
		class jjPLAYER;
		struct jjPLAYERDRAW;
		class ScriptLegacyObject;
		class ScriptObjectHost;
		class EventTranslator;
		class ScriptWorldCanvas;
		class ScriptLayerCanvas;
		struct WorldDrawCounts;
	}

	/**
		@brief Specifies a part to be drawn in @ref LevelScriptLoader::OnDraw()
		
		Identifies an individual HUD element a script may override or augment while drawing, such as the
		weapon ammo, health, lives, player timer, score or the game mode specific overlay. It is passed
		to the draw callback so the script can render or customize that particular part.
	*/
	enum class DrawType
	{
		WeaponAmmo,
		Health,
		Lives,
		PlayerTimer,
		Score,
		GameModeHUD
	};

	/**
		@brief Firing of a weapon whose bullets a script controls, as the machine of the player saw it

		In multiplayer, the machine of the player fires the bullets and the others fire the same ones from this, as JJ2+ does,
		so the behaviors of the bullets run on every machine (see @ref LevelScriptLoader::FireScriptedBullets()).
	*/
	struct ScriptedFire
	{
		/** @brief Flags of @ref ScriptedFire */
		enum class FlagsType : std::uint8_t {
			None = 0,
			FacingLeft = 0x01,		/**< The player faced left */
			Upward = 0x02,			/**< Fired up by the key while the player looked up */
			FromScript = 0x04,		/**< Fired by `jjPLAYER::fireBullet()`, not by the key */
			DepleteAmmo = 0x08,		/**< `fireBullet()` spent the ammo */
			RequireAmmo = 0x10,		/**< `fireBullet()` needed the ammo */
			Native = 0x20			/**< `fireBullet()` of a weapon of the game, only the server fires it */
		};

		DEATH_PRIVATE_ENUM_FLAGS(FlagsType);

		/** @brief Weapon */
		WeaponType Weapon;
		/** @brief Upgrades of the weapon */
		std::uint8_t Upgrades;
		/** @brief Number of the firing on the machine of the player, the hits its bullets report go to the same ones on the server */
		std::uint16_t Sequence;
		/** @brief Flags */
		FlagsType Flags;
		/** @brief `jjPLAYER::fastfire` of the player, the bullets of `SPREAD::TOASTER` are as fast as it says */
		std::uint8_t FastFire;
		/** @brief Angle `fireBullet()` fired at (0 up, clockwise), negative for none */
		float AimAngle;
		/** @brief Position of the player */
		Vector2f OwnerPos;
		/** @brief Speed of the player */
		Vector2f OwnerSpeed;
		/** @brief Where the shots start, see @ref Actors::Player::GetFirePointAndAngle() */
		Vector3i InitialPos;
		/** @brief Gunspot of the pose */
		Vector2f GunspotPos;
		/** @brief Angle of the shots */
		float Angle;
	};

	/**
		@brief Change a script of the server made to the player of a client, which its client makes too

		The client moves its player itself, so what the server's objects do to it (a ring of fire throwing it) has to be done
		there too (see @ref LevelScriptLoader::ApplyRemotePlayerChanges()).
	*/
	enum class ScriptPlayerChange : std::uint8_t
	{
		XPos,			/**< `xPos` */
		YPos,			/**< `yPos` */
		XSpeed,			/**< `xSpeed` */
		YSpeed,			/**< `ySpeed` */
		Direction,		/**< `direction` */
		DoubleJumped,	/**< `alreadyDoubleJumped` */
		Helicopter,		/**< `helicopter` */
		SuckerTube,		/**< `suckerTube()` */
		Invisibility,	/**< `invisibility` */
		NoclipMode,		/**< `noclipMode` */
		NoFire,			/**< `noFire` */
		FireDelay,		/**< `fastfire`, the delay itself (the count of fast fires is an upgrade of the blaster) */
		JumpStrength,	/**< `jumpStrength` */
		DoubleJumpCount,	/**< `doubleJumpCount` */
		OriginalCharacter,	/**< `charOrig` */
		Food,			/**< `food` */
		Coins,			/**< `coins` */
		RedGems,		/**< `gems[GEM::RED]` */
		GreenGems,		/**< `gems[GEM::GREEN]` */
		BlueGems,		/**< `gems[GEM::BLUE]` */
		PurpleGems		/**< `gems[GEM::PURPLE]` */
	};

	/**
		@brief Something a script drew for an object in a tick, which the clients of a multiplayer game draw too

		The behaviors of objects run only on the server, so a client draws what they drew there by the frames of its own copy
		of the script, relative to the object (see @ref LevelScriptLoader::WriteObjectDraws()).
	*/
	struct ObjectDraw
	{
		/** @brief Kind of a draw */
		enum class KindType : std::uint8_t {
			Frame,		/**< Frame of `jjAnimFrames` */
			Sprite,		/**< Frame of an animation of a set */
			Vine,		/**< Swinging vine of a frame */
			Solid,		/**< Rectangle of a color */
			Tile,		/**< Tile */
			Text,		/**< Text */
			Platform	/**< Not drawn, the box players stand on (`jjOBJ::bePlatform()`), a client carries its player by it */
		};

		/** @brief Makes a draw of the kind, unscaled, with the palette of the sprite mode */
		static ObjectDraw Make(KindType kind, float x, float y, std::uint32_t frame, std::uint32_t mode, std::uint8_t param, std::int8_t layerZ);

		/** @brief Kind */
		KindType Kind;
		/** @brief Direction, `SPRITE::Direction` */
		std::int8_t Direction;
		/** @brief Layer, as the script gave it */
		std::int8_t LayerZ;
		/** @brief Parameter of the sprite mode */
		std::uint8_t Param;
		/** @brief Whether the sprite mode has a palette of its own, see @ref LevelScriptLoader::GetSpritePaletteOffset() */
		bool ModePalette;
		/** @brief Sprite mode, the color of a text as RGBA8 */
		std::uint32_t Mode;
		/** @brief Frame of `jjAnimFrames`, set of a sprite, tile, color of a rectangle or size of a text */
		std::uint32_t Frame;
		/** @brief Animation of a sprite in its set, quadrant of a tile */
		std::uint16_t Animation;
		/** @brief Frame of a sprite in its animation */
		std::uint16_t FrameInAnimation;
		/** @brief Position, relative to the object once recorded */
		float X, Y;
		/** @brief Scale of a sprite, size of a rectangle */
		float ScaleX, ScaleY;
		/** @brief Angle of a sprite (1024 is a full turn), length of a vine */
		std::int32_t Angle;
		/** @brief Curvature of a vine */
		std::int32_t Curvature;
		/** @brief Only player that sees it, as scripts know it, -1 for everybody, set by @ref LevelScriptLoader::RecordObjectDraw() */
		std::int8_t PlayerID;
		/** @brief Text */
		String Text;
	};

	/**
		@brief Script that runs next to the script of a level, as mutators of JJ2+ do

		It's a script module of its own, so it has its own global variables and callbacks, but everything the scripts can
		change is shared with the other ones.
	*/
	struct ScriptMutator
	{
		/** @brief File name with the extension, e.g. `race.mut`, scripts know the module by it */
		String Name;
		/** @brief Full path of the file */
		String Path;
		/** @brief Name with the level pack it comes from, `+<id>/<name>`, other files of the pack are found by it, otherwise empty */
		String PackPath;
		/** @brief Number of the module, the same on every machine of an online game, at least 1 (the script of the level has 0) */
		std::uint32_t ID;
	};

	/**
		@brief Binds an **AngelScript** script file to @ref LevelHandler and executes the script

		Mutators run next to it as modules of their own, see @ref ScriptMutator.
		
		@experimental
	*/
	class LevelScriptLoader : public ScriptLoader
	{
		friend class Legacy::jjPLAYER;
		friend class Legacy::jjPAL;
		friend class Legacy::jjLAYER;
		friend class Legacy::jjTILE;
		friend class Legacy::jjANIMSET;
		friend class Legacy::jjPIXELMAP;
		friend class Legacy::jjCOLORMAP;
		friend class Legacy::ScriptLegacyObject;
		friend class Legacy::ScriptObjectHost;
		friend class PlayerScriptSandbox;

	public:
		/**
		 * @brief Creates a new instance and binds the specified script to the level handler
		 *
		 * @param levelHandler  Level handler the script is bound to
		 * @param scriptPath    Path to the script file to load
		 * @param scriptText    Text read in place of the script file, which then needn't exist, empty to read the file
		 * @param mutators      Scripts that run next to the one of the level, which can have none of its own (an empty path) then
		 */
		LevelScriptLoader(LevelHandler* levelHandler, StringView scriptPath, StringView scriptText = {}, ArrayView<const ScriptMutator> mutators = {});
		~LevelScriptLoader();

#if defined(WITH_ANGELSCRIPT_TOOLS) || defined(DOXYGEN_GENERATING_OUTPUT)
		/**
		 * @brief Handles the arguments of the tools for editors of scripts on the command line
		 *
		 * `/script-api` followed by the output file runs @ref WriteScriptApi(), `/script-check` followed by the script and
		 * the output file runs @ref CheckScript(), then it returns `true` and the game should quit. `/script-debug[:port]`
		 * starts @ref ScriptDebugger, with `/script-debug-wait` (which implies `/script-debug`) it waits for an editor first.
		 */
		static bool HandleCommandLine(const AppConfiguration& config);
		/**
		 * @brief Writes the API that scripts can use into a JSON file for editors
		 *
		 * Both contexts are written, each with what the game registers and what it declares in script code itself.
		 * The game doesn't need to be initialized, there's no level.
		 */
		static bool WriteScriptApi(StringView outputPath);
		/**
		 * @brief Compiles a script without running it and writes the messages of the compiler into a JSON file
		 *
		 * The script is compiled as a level would compile it, with its includes and in its context. Returns `true`
		 * if it compiled without errors.
		 */
		static bool CheckScript(StringView scriptPath, StringView outputPath);
#endif
		/**
		 * @brief Returns the original of a script a converted level runs a copy of, or an empty string
		 *
		 * A level of the original game is converted into `Cache/Episodes` with a copy of its script from `Source`.
		 * @p isIdentical tells whether the copy still has the same content as the original.
		 */
		static String FindOriginalScript(StringView cachedPath, bool& isIdentical);

		/**
		 * @brief Writes the state of the script, which is restored by @ref RestoreState() in another session of the level
		 *
		 * The state is kept with the level when it's left for a special level or saved. It's not restored when a player
		 * dies, the script keeps its state as in JJ2+. The objects the level keeps by their kind are referred to by their
		 * indices in @p context.
		 */
		void SerializeState(Stream& dest, const Actors::ActorStateContext& context);
		/**
		 * @brief Restores the state written by @ref SerializeState(), after `onLevelLoad()` and `onLevelBegin()` ran
		 *
		 * @p restoredActors are the objects the level restored, by the indices they had when the state was written.
		 * Returns `false` if the state is damaged or can't be restored whole, nothing of it is restored then and the
		 * script goes on as its `onLevelLoad()` and `onLevelBegin()` left it.
		 */
		bool RestoreState(ArrayView<const std::uint8_t> state, ArrayView<const std::weak_ptr<Actors::ActorBase>> restoredActors);
		/** @brief Marks an object as made by a script, it's kept in the state of the script then */
		void MarkCreatedByScript(std::int32_t objectId);
		/** @brief Returns `true` if the state of the script makes the object again, so the level doesn't keep it */
		bool IsKeptInScriptState(const Actors::ActorBase* actor) const;

		/** @brief Returns the level handler this script is bound to */
		LevelHandler* GetLevelHandler() const {
			return _levelHandler;
		}
		/** @brief Returns `true` while a hook of the HUD runs */
		bool IsDrawingHud() const;
		/** @brief Returns the size of a pixel the scripts draw on the HUD in the units of the HUD, which may be smaller than the view of the level */
		float GetHudScale() const;
		/** @brief Returns where the canvas of the hook of the HUD that runs starts, in the units of the HUD */
		Vector2f GetHudOffset() const {
			return _hudOffset;
		}

		/**
		 * @brief Plays a sound sample by its original sample index (see `SOUND::Sample`)
		 *
		 * Loads and caches the sample on first use. Returns the player, or `nullptr` if the sample couldn't be played.
		 */
		std::shared_ptr<AudioBufferPlayer> PlaySample(const Vector2f& pos, std::int32_t sampleId, std::int32_t volume, std::int32_t frequency, bool sourceRelative);
		/**
		 * @brief Plays a sample at full volume without a position, as `jjSamplePriority()`
		 *
		 * If only the server runs the script, the sample plays where it would in JJ2+: on the machine of the player the object
		 * works with, a behavior of an object is heard by everybody near it.
		 */
		void PlayPrioritySample(std::int32_t sampleId);
		/**
		 * @brief Keeps a looped sample playing on a channel for this tick, as `jjSampleLooped()`
		 *
		 * As JJ2+ has it, channel 0 starts it on a new channel, which is returned - the script passes it again in every tick
		 * it wants to hear it (where the object is now), a loop no script played in a tick stops.
		 */
		std::int32_t PlayLoopedSample(const Vector2f& pos, std::int32_t sampleId, std::int32_t channel, std::int32_t volume, std::int32_t frequency);
		/** @brief Returns `true` if the given built-in sample is available (loading it on first query) */
		bool IsSampleLoaded(std::int32_t sampleId);
		/** @brief Loads a custom sample from the given content path, overriding the sample at the given index */
		bool LoadSample(std::int32_t sampleId, StringView path);

		/** @brief Returns `true` if the game is converted from version 1.24 (The Secret Files), which has more animation sets than 1.23 */
		bool IsTSF() const {
			return versionTSF;
		}

		/**
		 * @brief Returns the animation tables of the script, `jjAnimSets`, `jjAnimations` and `jjAnimFrames`
		 *
		 * Made on first use. The sprites scripts draw come from there, see @ref Legacy::AnimationTables.
		 */
		Legacy::AnimationTables& GetAnimationTables();
		/** @brief Loads animations into a set as `jjANIMSET::load()`, one loaded after `onLevelLoad()` is kept with the state of the script */
		void LoadAnimSet(Legacy::jjANIMSET& set, std::uint32_t fileSetID, StringView filename, std::int32_t firstAnimToOverwrite, std::int32_t firstFrameToOverwrite);
		/** @brief Makes empty animations in a set as `jjANIMSET::allocate()`, one made after `onLevelLoad()` is kept with the state of the script */
		void AllocateAnimSet(Legacy::jjANIMSET& set, ArrayView<const std::uint32_t> frameCounts);

		/**
		 * @brief Returns the event of a tile as the original stores it, see @ref Legacy::EventTranslator
		 *
		 * The event ID in the low 8 bits, the parameters from bit 12. A word a script wrote by @ref SetOriginalEvent()
		 * stays as it was written, as long as the event of the tile isn't changed otherwise.
		 */
		std::uint32_t GetOriginalEvent(std::int32_t x, std::int32_t y);
		/** @brief Changes the event of a tile to one of the original, as `jjEventSet()` and `jjParameterSet()` do */
		void SetOriginalEvent(std::int32_t x, std::int32_t y, std::uint32_t eventWord);
		/** @brief Returns `true` if a script made the template of the objects of an event `BEHAVIOR::INACTIVE`, its tiles make none then */
		bool IsEventTemplateInactive(EventType type, const std::uint8_t* params);

		/**
		 * @brief Spawns an object from an original JJ2 event ID at the given pixel position
		 *
		 * Converts the event to a native type, registers it, and returns a script object ID (or 0 on failure). Used by
		 * `jjAddObject`.
		 */
		std::int32_t AddObjectFromEvent(std::uint8_t eventId, float xPixel, float yPixel);
		/**
		 * @brief Returns the live actor for a script object ID previously returned by @ref AddObjectFromEvent
		 *
		 * Returns `nullptr` if it no longer exists. Used by `jjObjects`.
		 */
		Actors::ActorBase* GetScriptObject(std::int32_t objectId);
		/** @brief Returns the ID all objects are below, `jjObjectCount` */
		std::int32_t GetScriptObjectCount() const {
			return jjObjectCount;
		}
		/** @brief Returns the tick of the scripts the object got its object ID in, 0 if the ID isn't given */
		std::int32_t GetObjectSpawnTick(std::int32_t objectId) const;
		/** @brief Returns the translator between the events of the game and those of the original, made on first use */
		Legacy::EventTranslator& GetEventTranslator();

		/**
		 * @brief Called when an object is added to the level
		 *
		 * An object of an event gets an object ID (`jjObjects`), the event of the original it comes from is worked out
		 * by @ref Legacy::EventTranslator. If a script gave the template of that event (`jjObjectPresets`) a behavior of
		 * its own, the behavior drives the object (see @ref Legacy::ScriptObjectHost).
		 */
		void OnActorAdded(const std::shared_ptr<Actors::ActorBase>& actor);
		/** @brief Returns the template of the objects of an event of the original (`jjObjectPresets`), AddRef'd */
		Legacy::jjOBJ* GetObjectPreset(std::uint8_t eventId);
		/**
		 * @brief Fires the bullets of a weapon whose bullets a script controls as JJ2+ does, `false` if a script doesn't control them
		 *
		 * The bullets go by `SPREAD::Spread` of the weapon, the behavior of the script moves them then (see
		 * @ref Legacy::ScriptObjectHost::RunBullet()).
		 */
		bool FirePlayerWeapon(Actors::Player* player, WeaponType weaponType);
		/** @brief Returns `true` if a script controls the bullets of the weapon, see @ref FirePlayerWeapon() */
		bool IsScriptedWeapon(WeaponType weaponType) const;
		/** @brief Returns `true` if a script gave the bullets of the weapon a behavior, also TNT laid down as the game's (unlike @ref IsScriptedWeapon()) */
		bool HasBulletBehavior(WeaponType weaponType) const;
		/**
		 * @brief Fires the bullets of a weapon whose bullets a script controls as the machine of the player fired them
		 *
		 * @p owner is the player, or on a client the actor of a player of another machine, @p ownerID the number scripts know it
		 * by. The bullets of a @p replica neither hurt nor break anything, the server's ones do. Returns the last bullet.
		 */
		Actors::ActorBase* FireScriptedBullets(const std::shared_ptr<Actors::ActorBase>& owner, std::int32_t ownerID, const ScriptedFire& fire, bool replica,
			bool clientHits = false);
		/**
		 * @brief On a client, reports what a bullet of its player only shows hits to the server, as the machine of the player decides it in JJ2+
		 *
		 * The client sees the objects a moment behind where they are on the server, which has the bullet hit what the client saw it
		 * hit (see @ref ApplyClientHit()).
		 */
		void ReportBulletHits(Actors::ActorBase* bullet);
		/** @brief On the server, has the bullet of the firing @p sequence of a client hit @p target, as the client saw it, `false` if there's no such bullet */
		bool ApplyClientHit(Actors::Player* player, std::uint16_t sequence, std::int8_t slot, Actors::ActorBase* target, float maxDistance);
		/** @brief On the server, tells the clients that the bullet hit a player, their copies of it end there too */
		void OnBulletHitPlayer(Actors::ActorBase* bullet);
		/** @brief On a client, ends the copy of a bullet that hit a player on the server where it hit, see @ref OnBulletHitPlayer() */
		void StopBulletReplica(std::int32_t ownerID, std::uint16_t sequence, std::int8_t slot, Vector2f pos);
		/** @brief Forgets a bullet that is gone, see @ref ReportBulletHits() */
		void ForgetBullet(const Actors::ActorBase* bullet);
		/** @brief Called right before an object is removed from the level, its view sees what became of it once more */
		void OnActorDestroyed(Actors::ActorBase* actor);
		/** @brief Has a shot hit an object only the scripts have, which finds the shots itself otherwise, `false` if @p target isn't one */
		bool HitScriptOnlyObject(Actors::ActorBase* target, Actors::ActorBase* shot);
		/**
		 * @brief Has a shot that is about to hit a wall hit the objects of the scripts in @p box first, `true` if it didn't get to the wall
		 *
		 * Objects are hit before the walls in JJ2+, so also an object drawn over a wall can be shot.
		 */
		bool HitObjectsBeforeWall(Actors::Weapons::ShotBase* shot, const AABBf& box);
		/** @brief Fires a weapon of the game for a player of a client as its `jjPLAYER::fireBullet()` did there, `true` if a shot left */
		bool FireNativeBulletOfClient(Actors::Player* player, const ScriptedFire& fire);
		/** @brief Returns `true` while @p actor is a bullet being fired by @ref FireScriptedBullets(), it isn't remoted then */
		bool IsFiringScriptedBullet(const Actors::ActorBase* actor) const {
			return (actor != nullptr && actor == _firingBullet.Shot);
		}

		/** @brief What the scripts drew for an object in its last tick, see @ref BeginObjectDraws() */
		struct ObjectDrawList {
			SmallVector<ObjectDraw, 0> Draws;
			Vector2f Origin;
		};
		/**
		 * @brief On the server of an online game, records what the scripts draw for the object from now on, until @ref EndObjectDraws()
		 *
		 * Returns the recording it interrupts, which @ref EndObjectDraws() goes back to. What was recorded for the object
		 * before is dropped.
		 */
		ObjectDrawList* BeginObjectDraws(Actors::ActorBase* actor);
		/** @brief Ends recording what the scripts draw for the object, the draws are relative to where it is now */
		void EndObjectDraws(Actors::ActorBase* actor, ObjectDrawList* previous);
		/**
		 * @brief Drops what was recorded since @ref BeginObjectDraws(), another tick of the object runs
		 *
		 * Also what it drew into the level since @ref GetWorldDrawCounts() returned @p counts, a frame shows only the last tick.
		 */
		void RestartObjectDraws(const Legacy::WorldDrawCounts& counts);
		/** @brief Returns how much the scripts drew into the level in this frame so far */
		Legacy::WorldDrawCounts GetWorldDrawCounts() const;
		/** @brief Returns `true` while the scripts draw for an object whose draws are recorded */
		bool IsRecordingObjectDraws() const {
			return (_recordingDraws != nullptr);
		}
		/** @brief Returns `true` on the server of an online game, whose objects the clients only see */
		bool IsServerOfOnlineGame() const {
			return _recordsObjectDraws;
		}
		/** @brief Records something the scripts drew, if an object is recorded, see @ref BeginObjectDraws() */
		void RecordObjectDraw(ObjectDraw draw);
		/** @brief Forgets what was recorded for the object, which is gone */
		void ForgetObjectDraws(const Actors::ActorBase* actor);
		/** @brief Returns `true` if something was ever recorded for the object, see @ref WriteObjectDraws() */
		bool HasObjectDraws(const Actors::ActorBase* actor) const {
			return _objectDraws.contains(actor);
		}
		/** @brief Writes what was recorded for the object, `false` if nothing was ever recorded for it */
		bool WriteObjectDraws(const Actors::ActorBase* actor, Stream& dest) const;
		/** @brief Returns `true` if the object is one only the scripts have, without an object of the game */
		bool IsScriptOnlyObject(const Actors::ActorBase* actor) const;
		/** @brief Returns `true` if the object has an object ID (`jjObjects`) */
		bool HasObjectId(const Actors::ActorBase* actor) const {
			return _objectIdsByActor.contains(const_cast<Actors::ActorBase*>(actor));
		}
		/** @brief Returns `true` while `jjAddObject()` adds an object of the game to the level, a client can't make it of the event map */
		bool IsAddingScriptObject() const {
			return _addingScriptObject;
		}
		/** @brief Returns `true` while the objects of the team bases are made, every machine makes its own */
		bool IsAddingTeamBase() const {
			return _addingTeamBase;
		}
		/**
		 * @brief Returns how the script object of a team base (`OBJECT::CTFBASE`) changes the one of the game, `false` if there's none
		 *
		 * @p isHidden is set if the behavior of a script draws the base and its flag instead.
		 */
		bool GetTeamBase(std::uint8_t team, bool isFlagTaken, Vector2f& offset, bool& isHidden);
		/** @brief Returns `true` if a script deleted the object of a team base or doesn't run what the game does with it */
		bool IsTeamBaseReplaced(std::uint8_t team) const;
		/**
		 * @brief Returns `true` if `jjAddObject()` makes an object now
		 *
		 * A client of an online game makes them only for its own player (`onPlayer()`) and its own objects, the objects of the
		 * level come from the server, which runs the same code of the script (an object `onLevelLoad()` makes would be there
		 * twice, going their own ways).
		 */
		bool CanAddObjects() const;
		/**
		 * @brief Marks an object every machine of an online game runs itself, the clients make it of the event map
		 *
		 * What its behavior makes is made on every machine too, the server doesn't send it to the clients (the other half
		 * of a double platform, which hangs from the one of the machine it's on).
		 */
		void MarkMirrored(Actors::ActorBase* actor);
		/** @brief Returns `true` while the behavior of an object every machine runs itself runs (see @ref MarkMirrored()), also of a bullet of a script */
		bool IsRunningMirroredObject() const;
		/**
		 * @brief On a client, draws what the scripts of the server drew for the object of @p actorId until it's changed again
		 *
		 * Returns `true` if the object had no draws before.
		 */
		bool SetRemoteObjectDraws(std::uint32_t actorId, const std::shared_ptr<Actors::ActorBase>& anchor, Stream& src);
		/** @brief On a client, stops drawing what the scripts of the server drew for the object, which is gone */
		void RemoveRemoteObjectDraws(std::uint32_t actorId);

		/** @brief Marks the object whose script runs while it exists, see @ref IsReplicatingEffects() */
		class EffectScope
		{
		public:
			EffectScope(LevelScriptLoader* owner, Legacy::jjOBJ* obj)
				: _owner(owner), _previous(owner->_effectObject)
			{
				owner->_effectObject = obj;
			}
			~EffectScope()
			{
				_owner->_effectObject = _previous;
			}

			EffectScope(const EffectScope&) = delete;
			EffectScope& operator=(const EffectScope&) = delete;

		private:
			LevelScriptLoader* _owner;
			Legacy::jjOBJ* _previous;
		};
		/**
		 * @brief Returns `true` if what the scripts play or burst into now goes to the clients of an online game too
		 *
		 * Only on the server, while a script of an object only the server runs is running - the bullets of the weapons of
		 * a script and the code of the level (`onMain()`) run on every machine.
		 */
		bool IsReplicatingEffects() const {
			return (_recordsObjectDraws && _effectObject != nullptr && !_effectObject->_scriptedBullet && !_effectObject->_replica &&
				!_effectObject->_mirrored);
		}
		/** @brief Returns `true` while a script runs that only the server runs, what it changes in the level goes to the clients then */
		bool IsRunningOnServerOnly() const {
			return (_inRemoteCallback || IsReplicatingEffects());
		}
		/**
		 * @brief Makes the server stand in for the machine of a player of a client while it exists
		 *
		 * JJ2+ runs the objects on the machine of every player, where the scripts tell their player by `isLocal` and
		 * `jjLocalPlayers[0]`, here only the server runs them. With @p everyone all players are local for them.
		 */
		class StandInScope
		{
		public:
			StandInScope(LevelScriptLoader* owner, const jjPLAYER* player, bool everyone = false);
			~StandInScope();

			StandInScope(const StandInScope&) = delete;
			StandInScope& operator=(const StandInScope&) = delete;

		private:
			LevelScriptLoader* _owner;
			Actors::Player* _previousPlayer;
			bool _previousEveryone;

			void Refresh();
		};
		/** @brief Makes the player the one whose callback is running while it exists, see @ref GetHookPlayer() */
		class HookPlayerScope
		{
		public:
			HookPlayerScope(LevelScriptLoader* owner, jjPLAYER* player)
				: _owner(owner), _previous(owner->_hookPlayer)
			{
				owner->_hookPlayer = player;
			}
			~HookPlayerScope()
			{
				_owner->_hookPlayer = _previous;
			}

			HookPlayerScope(const HookPlayerScope&) = delete;
			HookPlayerScope& operator=(const HookPlayerScope&) = delete;

		private:
			LevelScriptLoader* _owner;
			jjPLAYER* _previous;
		};
		/** @brief Returns whether the server stands in for the machine of the player now, see @ref StandInScope */
		bool StandsInFor(const Actors::Player* player) const {
			return (_standsInForEveryone || (_standInPlayer != nullptr && _standInPlayer == player));
		}
		/** @brief Returns the living player nearest to the position, `nullptr` if there's none */
		Actors::Player* FindNearestPlayer(Vector2f pos) const;
		/** @brief Tells the clients of a sample a script of an object played, see @ref IsReplicatingEffects() */
		void ReplicateSample(Vector2f pos, std::int32_t sampleId, std::int32_t volume, std::int32_t frequency);
		/** @brief Tells the clients of a frame a script of an object burst into particles, see @ref IsReplicatingEffects() */
		void ReplicatePixelExplosion(float x, float y, std::uint32_t frame, std::int32_t direction, std::int32_t style);
		/**
		 * @brief Makes the death of an object of a script out of the frame it shows, as the objects of the game die
		 *
		 * For the deaths the game makes (a bullet kills the object), not the particles a script asks for. @p pos is where
		 * the hotspot of the frame is, @p direction flips it when negative. The clients see it too, see @ref IsReplicatingEffects().
		 */
		void CreateFrameDeathEffect(Vector2f pos, std::uint32_t frame, std::int32_t direction, Actors::ParticleDebrisEffect effect, Vector2f speed,
			std::uint16_t depth);
		/** @brief On a client, plays a sample or bursts a frame the scripts of the server did */
		void PlayRemoteEffect(Stream& src);
		/**
		 * @brief On a client, makes the changes a script of the server made to the player of this client, see @ref ScriptPlayerChange
		 *
		 * Returns `true` if the player was moved, which the server waits for as for a warp.
		 */
		bool ApplyRemotePlayerChanges(Stream& src);
		/**
		 * @brief On a client, writes what the script changed of the state of the player of this client since the last call
		 *
		 * The callbacks of a player run only on its own machine, as in JJ2+, but the server fires its shots and counts its
		 * health. Returns `false` if there's nothing to tell.
		 */
		bool WriteLocalPlayerState(Stream& dest);
		/**
		 * @brief On the server, takes over what the script changed on the client of @p player, see @ref WriteLocalPlayerState()
		 *
		 * Only what the script of the level can really change there, see @ref PlayerMoves::LocalState.
		 */
		void ApplyClientPlayerState(Actors::Player* player, Stream& src);
		/** @brief Returns `true` if a script made the player invisible, the other machines don't draw it either then */
		bool IsPlayerInvisible(Actors::Player* player) const;
		/** @brief Returns the sprite mode a script gave the player and its parameter in the low byte, -1 if the player looks as usual */
		std::int32_t GetPlayerSpriteMode(Actors::Player* player) const;
		/** @brief On a client, draws a player of another machine as its script does, see @ref GetPlayerSpriteMode() */
		void SetRemotePlayerSpriteMode(std::uint32_t playerID, std::int32_t spriteMode);
		/**
		 * @brief Returns `true` if the scripts make the weather of the level, the level doesn't draw it then
		 *
		 * The weather of JJ2+ is of particles scripts see (`jjParticles`), they steer or remove them.
		 */
		bool OwnsWeather() const;
		/** @brief Returns the template of an event if a script asked for it, `nullptr` otherwise, not AddRef'd */
		Legacy::jjOBJ* FindObjectPreset(std::uint8_t eventId) const;
		/** @brief How a new object of an event looks, see @ref GetStartingLook() */
		struct StartingLook
		{
			std::int16_t CurAnim;
			std::uint32_t CurFrame;
			/** @brief Frame its behavior drew where the object is, 0 if none */
			std::uint32_t DrawnFrame;
			/** @brief Whether it keeps showing that frame, by a behavior that runs none of the game */
			bool Steady;
		};

		/**
		 * @brief Returns how a new object of an event at a tile starts, `false` if no script asked for its template
		 *
		 * The behavior of a script the template has runs once on a copy of it in `STATE::START`, which is in no level,
		 * and for a few ticks more to see whether it changes the frame. The copy is at the tile, its behavior reads the
		 * parameters of the event there.
		 */
		bool GetStartingLook(std::uint8_t eventId, std::int32_t tileX, std::int32_t tileY, StartingLook& look);
		/** @brief Called by what a script draws a frame by, see @ref GetStartingLook() */
		void OnFrameDrawn(float x, float y, std::uint32_t frame, std::uint32_t mode);
		/** @brief Called when an object that isn't in the level runs a behavior of the game, see @ref GetStartingLook() */
		void OnGameBehavior(const Legacy::jjOBJ& obj, std::uint32_t behavior);
		/** @brief Returns whether objects of a behavior of the game stand still until a player uses them (springs, crates) */
		static bool IsStillUntilUsed(std::uint32_t behavior);
		/** @brief Stops a context running for @ref GetStartingLook() after too many lines, returns `true` if it's watched */
		bool WatchLookContext(asIScriptContext* ctx);
		/** @brief Returns the animation the template of an event has before a script changes it, 0 if it has none */
		std::uint32_t GetDefaultPresetAnimation(std::uint8_t eventId);
		/** @brief Called when a weapon of the script gets the sprite its hook shows on the screen, frames as `jjAnimFrames` has them */
		void OnWeaponSprite(std::uint32_t slot, bool powered, std::uint32_t firstFrame, std::uint32_t frameCount);
		/** @brief Returns the frames of the sprite a weapon of the script shows on the screen, see @ref OnWeaponSprite(), `false` if it has none */
		bool GetWeaponSprite(std::uint32_t slot, bool powered, std::uint32_t& firstFrame, std::uint32_t& frameCount) const;
		/**
		 * @brief Called by the hook of the weapons of a script while it draws the ammo, returns `true` if the game draws its own HUD
		 *		of the weapon instead, with the sprite of the weapon as the icon (see @ref DrawWeaponIcon())
		 */
		bool OnGameDrawsWeaponHud(Legacy::jjPLAYER* player);
		/**
		 * @brief Draws the sprite a weapon of the script shows on the screen as its icon in the HUD, returns `false` if it has none
		 *
		 * The icon is scaled down to the size of the icons of the game. It's centered at @p pos, or it ends at @p pos to the right
		 * and at the bottom, as the icon next to the ammo is. A shadow is drawn below it only if @p shadowZ isn't negative.
		 */
		bool DrawWeaponIcon(UI::Canvas* canvas, Actors::Player* player, WeaponType weapon, Vector2f pos, bool centered, std::uint16_t z,
			std::int32_t shadowZ, float alpha, float scale);

		/** @brief Returns what the script draws in the level (`jjDrawSprite()` and the like), attached to the level on first use */
		Legacy::ScriptWorldCanvas& GetWorldCanvas();
		/** @brief Calls `onDrawLayer1()` to `onDrawLayer8()` of the script for the view being drawn, see @ref Legacy::ScriptLayerCanvas */
		void OnDrawLayers(UI::Canvas* canvas);
		/**
		 * @brief Returns the palette offset a palette-indexed sprite is drawn with in a sprite mode (`SPRITE::Mode`)
		 *
		 * `PALSHIFT` and `SINGLEHUE` draw the sprite in the sprite palette moved by @p param or in the gradient from
		 * @p param, a row of the shared palette texture each, which the scripts keep until they go. Otherwise it's the
		 * sprite palette, 0.
		 */
		std::int32_t GetSpritePaletteOffset(std::uint32_t mode, std::uint8_t param);
		/**
		 * @brief Returns the palette offset a swinging vine is drawn with, see @ref GetSpritePaletteOffset()
		 *
		 * In the sprite palette index 128 is transparent too, it's the background of vines in the original game. A sprite
		 * mode with a palette of its own keeps it.
		 */
		std::int32_t GetVinePaletteOffset(std::uint32_t mode, std::uint8_t param);
		/**
		 * @brief Returns how `SPRITE::BLEND_DISSOLVE` draws a color, as many random pixels as @p density says
		 *
		 * Returns a repeating texture of noise and sets @p paletteOffset to the palette it's drawn through, or `nullptr`
		 * where it can't be drawn so.
		 */
		Texture* GetDissolveNoise(std::uint8_t color, std::uint8_t density, std::int32_t& paletteOffset);
		/** @brief Returns the depth something drawn on a layer of the original, 1 to 8, is drawn at */
		std::uint16_t GetLayerDrawZ(std::int32_t layerNumber) const;
		/** @brief Forgets the depths @ref GetLayerDrawZ() resolved, once the order or the depths of the layers change */
		void InvalidateLayerDrawZ() {
			_layerDrawZFrame = UINT32_MAX;
		}
		/**
		 * @brief Returns the script view of the object of an object ID (`jjObjects`), AddRef'd
		 *
		 * An object ID nothing has, or had, gets an inactive object.
		 */
		Legacy::jjOBJ* GetObjectById(std::int32_t objectId);
		/** @brief Returns the script view of an object of the level, not AddRef'd, `nullptr` if it has no object ID (see @ref OnActorAdded()) */
		Legacy::jjOBJ* GetObjectView(Actors::ActorBase* actor);
		/** @brief Runs the behavior of the script of an object of the game a script just made once, as JJ2+ runs it for a new object */
		void RunNewObjectBehavior(std::int32_t objectId);
		/** @brief Returns the top left corner of the view of a player on the screen (`jjPLAYER::subscreenX/Y`) */
		Vector2i GetPlayerSubscreenPosition(Actors::Player* player) const;
		/** @brief Returns the place of the level in the top left corner of the view of a player (`jjPLAYER::cameraX/Y`) */
		Vector2f GetPlayerCameraPosition(Actors::Player* player) const;
		/** @brief Returns the object ID of the boss that's active (`jjPLAYER::boss`), 0 for none */
		std::int32_t GetActiveBossObjectID();
		/**
		 * @brief Called when a player activates the boss of a level without a boss of the game
		 *
		 * A script of JJ2+ drives a boss of its own, it learns the boss is activated by
		 * `jjPLAYER::bossActivated`. Returns `false` if the context isn't of JJ2+, the level has no boss then.
		 */
		bool OnBossAreaActivated();
		/** @brief Recolors the frames of the sprites the level recolors (see @ref Formats::ScriptDataChunk), as `MLLE::Setup()` does */
		void ApplySpriteRecolors();
		/** @brief Draws text in the level until the next tick, as `jjDrawString()` does */
		void AddWorldText(float xPixel, float yPixel, StringView text, std::uint32_t size, const Colorf& color, std::int8_t layerZ);
		/** @brief Returns a particle of `jjParticles`, `nullptr` out of range */
		Legacy::jjPARTICLE* GetScriptParticle(std::int32_t index);
		/** @brief Makes a particle of a type (`PARTICLE::Type`) as `jjAddParticle()` does, `nullptr` if all are in use */
		Legacy::jjPARTICLE* AddScriptParticle(std::uint32_t type);
		/**
		 * @brief Returns the health of the boss a script activated for a player (`jjPLAYER::boss`), `false` if there's none
		 *
		 * The energy of the object against the one of its template, as JJ2+ shows the health of a boss.
		 */
		bool GetScriptBossHealth(std::int32_t& health, std::int32_t& maxHealth);
		/** @brief Returns `true` if the script ended the boss fight with `jjPLAYER::activateBoss(false)` for every player, the meter of a boss of the game is hidden then */
		bool HidesNativeBossMeter() const;
		/** @brief Returns the abilities of a character as `jjCharacters` changed them */
		CharacterProfile GetCharacterProfile(PlayerType type) const;
		/** @brief Returns `jjCharacters[]` of a player type, a scratch copy for a type that isn't a character */
		Legacy::jjCHARACTER* GetCharacter(PlayerType type);
		/** @brief Returns the player of the music of the level, `nullptr` if there's none */
		nCine::AudioStreamPlayer* GetMusicPlayer() const;
		/** @brief Returns `jjWarpsTransmuteCoins` */
		bool WarpsTransmuteCoins() const {
			return warpsTransmuteCoins;
		}
		/** @brief Returns `true` once a boss of a script was activated, see @ref OnBossAreaActivated() */
		bool IsBossAreaActivated() const {
			return _bossAreaActivated;
		}

		/** @brief Methods of a class of a script that implements `jjBEHAVIORINTERFACE`, `nullptr` for the ones it doesn't have */
		struct BehaviorMethods {
			asIScriptFunction* OnBehave;
			asIScriptFunction* OnDraw;
			asIScriptFunction* OnObjectHit;
			asIScriptFunction* OnIsSolid;
		};
		/** @brief Returns the methods of a class of a script that implements `jjBEHAVIORINTERFACE`, looked up once per class */
		BehaviorMethods GetBehaviorMethods(asITypeInfo* type);
		/** @brief Returns the global `onObjectHit()` of a script module, `nullptr` if it has none, see @ref GetModuleCount() */
		asIScriptFunction* GetGlobalObjectHit(std::int32_t moduleIndex) const {
			return _modules[moduleIndex].OnObjectHit;
		}
		/**
		 * @brief Shows a text of the level in a size of `STRING::Size`
		 *
		 * MEDIUM is how the game shows the texts of the level, SMALL is smaller and LARGE bigger.
		 */
		void ShowLevelText(StringView text, std::uint32_t size, Actors::Player* player = nullptr);

		/**
		 * @brief Spawns a script-controlled object whose behavior function drives it each frame
		 *
		 * A host actor applies its velocity, calls the behavior over the jjOBJ, and syncs the position back. Returns a
		 * script object ID. Used by `jjAddObject` when a custom behavior function is supplied.
		 */
		std::int32_t AddScriptControlledObject(std::uint8_t eventId, float xPixel, float yPixel, asIScriptFunction* behaviorFunc);
		/** @brief Makes an explosion object playing an animation once, as the game does for the kill animation of an object */
		void AddExplosion(float xPixel, float yPixel, std::int16_t anim);
		/**
		 * @brief Lets the object of the script of a crate that broke in the game go on without it
		 *
		 * It's done in the next update of the scripts, see @ref Legacy::ScriptObjectHost::OnPerish().
		 */
		void BreakObject(std::int32_t objectId);
		/**
		 * @brief Makes the object of the game of an object ID the object of another event, which keeps its object ID and view
		 *
		 * As JJ2+ has an object behave as another one (food that behaves as a dog), the object of the game is that
		 * object then. It's done in the next update of the scripts, see @ref Legacy::ScriptObjectHost::RunGameBehavior().
		 */
		void SwapActor(std::int32_t objectId, std::uint8_t eventId);

		/**
		 * @brief Returns the persistent `jjLAYER` proxy bound to the given level layer index
		 *
		 * Creates and populates it from the engine layer on first access (or returns `nullptr` if the index is out of
		 * range). The returned handle is AddRef'd for the caller. Used by `jjLayers`.
		 */
		Legacy::jjLAYER* GetLayerProxy(std::int32_t index);

		/**
		 * @brief Returns the index of the level layer a script means by a layer number of the original, 1 to 8
		 *
		 * The layers of a converted level know their numbers (see @ref Formats::LayerPropertiesChunk), wherever they are
		 * drawn. In a level without them the number is counted from the sprite layer, which is always layer 4. Returns -1
		 * if the level has no such layer.
		 */
		std::int32_t GetLayerIndex(std::int32_t layerNumber) const;
		/** @brief Returns the type of a tile of the original game (`jjTileType[]`), 1 translucent, 3 invisible, 5 heat, 0 ordinary */
		std::uint8_t GetOriginalTileType(std::int32_t tileId);
		/** @brief Changes the type of a tile of the original game, every placed tile of it is drawn so */
		void SetOriginalTileType(std::int32_t tileId, std::uint8_t type);
		/** @brief Returns whether layer 8 moves by its own speeds (`jjUseLayer8Speeds`) instead of staying fixed */
		bool GetUseLayer8Speeds() const {
			return _useLayer8Speeds;
		}
		/**
		 * @brief Sets whether layer 8 moves by its own speeds (`jjUseLayer8Speeds`) instead of staying fixed
		 *
		 * Only a layer 8 the level left fixed is changed. A value set while the layers are drawn takes effect after
		 * `onDrawLayer8()`, where JJ2+ reads it.
		 */
		void SetUseLayer8Speeds(bool value);
		/** @brief Returns the index of the first level layer of a given name (see @ref Formats::LayerPropertiesChunk), or -1 */
		std::int32_t FindLayerByName(StringView name) const;
		/**
		 * @brief Returns the indices of the level layers in the order they are drawn, from the front, as `jjLayerOrderGet()`
		 *
		 * A layer left out of the order by @ref SetLayerOrder() isn't there.
		 */
		void GetLayerOrder(SmallVectorImpl<std::int32_t>& order) const;
		/**
		 * @brief Changes the order the level layers are drawn in, from the front, as `jjLayerOrderSet()`
		 *
		 * The layers left out aren't drawn. Returns `false` and changes nothing if the order doesn't have the sprite
		 * layer, or has an index that isn't a level layer.
		 */
		bool SetLayerOrder(ArrayView<const std::int32_t> order);
		/**
		 * @brief Makes a layer of no tiles, as `jjLAYER(uint, uint)`, and returns its `jjLAYER` proxy, AddRef'd for the caller
		 *
		 * The layer is one of the level, which isn't drawn until it's in the order of the layers (see @ref SetLayerOrder()).
		 * The layer of one no script refers to any more, and which isn't drawn, is used again. Returns `nullptr` if the
		 * size is out of range or the memory isn't there.
		 */
		Legacy::jjLAYER* CreateLayer(std::int32_t width, std::int32_t height);
		/** @brief Makes a layer as a copy of a layer of the level, with its tiles and its properties, as `jjLAYER(const jjLAYER &in)`, see @ref CreateLayer() */
		Legacy::jjLAYER* CopyLayer(const Legacy::jjLAYER& source);
		/**
		 * @brief Makes layers of the layers of a level file, as `jjLayersFromLevel()`, see @ref CreateLayer()
		 *
		 * @p layerNumbers are 1 to 8. The layers of the level being played are copied as they are now, those of another
		 * level are read from its original file. @p tileIdAdjustment is added to every tile ID that isn't empty or animated,
		 * an animated tile is the animated tile of this level of the same index. Returns `false` and makes no layers if
		 * the level can't be read or doesn't have one of the layers.
		 */
		bool CreateLayersFromLevel(StringView fileName, ArrayView<const std::uint32_t> layerNumbers, std::int32_t tileIdAdjustment,
			SmallVectorImpl<Legacy::jjLAYER*>& layers);
		/**
		 * @brief Adds tiles of a tile set after the tiles of the level, as `jjTilesFromTileset()`
		 *
		 * @p paletteRemapping is 256 palette indices the pixels are remapped by, or `nullptr`. `jjTileCount` grows by
		 * @p tileCount. Returns `false` if the tile set can't be loaded or the tiles don't fit below the animated tiles.
		 */
		bool AddTilesFromTileSet(StringView fileName, std::uint32_t firstTileId, std::uint32_t tileCount, const std::uint8_t* paletteRemapping);
		/**
		 * @brief Adds tiles of a tile set as true color tiles, as `jjTilesFromTileset32()`
		 *
		 * The 8-bit tiles are in the colors of @p palette, or of the tile set's own palette without it, and don't follow
		 * the palette of the level. Otherwise the same as @ref AddTilesFromTileSet().
		 */
		bool AddTrueColorTilesFromTileSet(StringView fileName, std::uint32_t firstTileId, std::uint32_t tileCount, const Legacy::jjPAL* palette);
		/**
		 * @brief Fills the 256 × 256 palette indices of a texture of JJ2+ by its number (`TEXTURE::Texture`)
		 *
		 * `Plus.j2d` of JJ2+ in the directory of the original game has them, it's read on first use. Returns `false` if
		 * there's no such texture.
		 */
		bool GetPlusTexture(std::int32_t index, std::uint8_t* pixels);
		/**
		 * @brief Returns the description of the level layer a script means by a layer number of the original, or `nullptr`
		 *
		 * See @ref GetLayerIndex(). A change takes effect on the next frame, unless it's one the `jjLAYER` proxy of the
		 * layer pushes back every frame (its speeds, offsets and repeating).
		 */
		Tiles::LayerDescription* GetLayerDescription(std::int32_t layerNumber);

		/**
		 * @brief Reads the 32 × 32 palette indices of a tile that isn't animated, as scripts see them
		 *
		 * The pixels come from the file of the tile set, read on first use, and include what a script saved into the
		 * tile since (see @ref SetTilePixels()). A true color tile is mapped to the nearest colors of @p palette, or of
		 * `jjPalette` without it. Returns `false` and leaves @p pixels untouched if the tile has none, e.g. one of a
		 * tile set stored in the level.
		 */
		bool GetTilePixels(std::int32_t tileId, std::uint8_t* pixels, const Legacy::jjPAL* palette = nullptr);
		/** @brief Overwrites the pixels of a tile that isn't animated by 32 × 32 palette indices, everywhere it's drawn */
		bool SetTilePixels(std::int32_t tileId, const std::uint8_t* pixels);
		/**
		 * @brief Reads the 32 × 32 colors of a tile that isn't animated, as `jjCOLORMAP` of JJ2+ has them
		 *
		 * A true color tile has its own colors, an 8-bit one those of @p palette, index 0 transparent. Returns `false`
		 * as @ref GetTilePixels() does.
		 */
		bool GetTileColors(std::int32_t tileId, Legacy::jjPALCOLOR* colors, const Legacy::jjPAL& palette);
		/**
		 * @brief Overwrites the pixels of a tile that isn't animated by 32 × 32 colors with alpha, a true color tile
		 *
		 * A tile of a tile set drawn palette-indexed can't have colors of its own, it gets the nearest colors of
		 * `jjPalette` instead.
		 */
		bool SetTileColors(std::int32_t tileId, const Legacy::jjPALCOLOR* colors);
		/** @brief Returns whether a tile that isn't animated is a true color tile, `jjTileIs32Bit[]` of JJ2+ */
		bool IsTileTrueColor(std::int32_t tileId);
		/** @brief Overwrites the mask of a tile that isn't animated by 32 × 32 values, 1 where it's solid */
		bool SetTileMask(std::int32_t tileId, const std::uint8_t* mask);

		/**
		 * @brief Returns the properties of a weapon by its number of JJ2+ (`WEAPON::BLASTER` is 1), `jjWeapons[]`
		 *
		 * Scripts read and write them, the game itself doesn't take most of them. A number out of range gives a scratch
		 * entry.
		 */
		Legacy::jjWEAPON* GetWeapon(std::int32_t number);

		/** @brief Returns list of players */
		ArrayView<Actors::Player* const> GetPlayers() const;

		/**
		 * @brief Overrides what the specified player believes one of its controls is doing until the next tick of the scripts
		 *
		 * As a tick of JJ2+ is what the player does in it, the frames without a tick (the display is faster than the 70
		 * ticks of a second) keep it too.
		 */
		void OverridePlayerInput(Actors::Player* player, PlayerAction action, bool value);
		/** @brief Applies what the scripts set the controls of a local player to in the last tick to the input of this frame */
		void ApplyInputOverrides(std::int32_t playerIndex);

		/** @brief File the script needs, the clients of an online game get it too, see @ref GetRequiredFiles() */
		struct RequiredFile {
			/** @brief Name as the script gives it */
			String Name;
			/** @brief Full path, empty if it wasn't found */
			String FullPath;
			/** @brief Only offered (`#pragma offer`), the level is played without it too */
			bool Optional;
			/** @brief Index of the script module that needs it, see @ref GetModuleCount() */
			std::int32_t ModuleIndex;
		};

		/** @brief Returns the path of the script file of the level, empty if only mutators run */
		StringView GetScriptPath() const {
			return _scriptPath;
		}
		/** @brief Returns the number of script modules, the one of the level is always the first one, mutators follow it */
		std::int32_t GetModuleCount() const {
			return std::int32_t(_modules.size());
		}
		/** @brief Returns `true` if the script of the module was compiled */
		bool IsModuleLoaded(std::int32_t moduleIndex) const {
			return (_modules[moduleIndex].Module != nullptr);
		}
		/** @brief Returns what a mutator was loaded from, @p moduleIndex is at least 1 */
		const ScriptMutator& GetMutator(std::int32_t moduleIndex) const {
			return _modules[moduleIndex].Mutator;
		}
		/** @brief Returns the index of the script module whose code is running or being collected, the one of the level if none is */
		std::int32_t GetCurrentModuleIndex() const;
		/** @brief Returns `jjScriptModuleID` of the script module whose code is running, see @ref ScriptMutator::ID */
		std::uint32_t GetCurrentModuleID() const;
		/** @brief Returns `true` if the script fires shots of a player by itself */
		bool IsFiringBullets() const {
			return _scriptFiresBullets;
		}
		/** @brief Returns `true` if the script is read from a text given in place of its file (an unsaved script of the editor) */
		bool IsScriptTextOverridden() const {
			return !_scriptText.empty();
		}
		/** @brief Returns the files the script includes, requires and offers (`#include`, `#pragma require`, `#pragma offer`) */
		ArrayView<const RequiredFile> GetRequiredFiles() const {
			return arrayView(_requiredFiles.data(), _requiredFiles.size());
		}
		/** @brief Returns `true` if the script includes, requires or offers the file, see @ref GetRequiredFiles() */
		bool IsRequiredFile(StringView fileName) const;
		/**
		 * @brief Offers a file of the pack of the level the script loads without requiring it
		 *
		 * JJ2+ leaves the clients without such a file unless they have the whole pack, here those that downloaded only the
		 * level get it too. Has an effect only on a server and until the level is loaded, see @ref GetRequiredFiles().
		 */
		void OfferLoadedFile(StringView fileName, StringView fullPath);
		/**
		 * @brief On a client of an online game, returns full path of a file the script names as the server offered it, empty otherwise
		 *
		 * With @p downloadedOnly, only a file downloaded from the server, not the same one found on this machine.
		 */
		String FindServerFile(StringView fileName, bool downloadedOnly = false) const;
		/** @brief Returns full path of a file that came with the script whose code is running (next to a mutator, in its level pack or in the one of the level), empty if there's none */
		String FindModuleFile(StringView fileName) const;
		/** @brief Returns full path of a file the script requires, but its pack doesn't have, in any other installed level pack */
		String FindMissingFile(StringView fileName) const;
		/**
		 * @brief Returns full path of a file the script loads without requiring it, if only another level pack has it
		 *
		 * The clients get it too, see @ref OfferLoadedFile(). Files scripts save aren't shared between levels.
		 */
		String FindSharedFile(StringView fileName);
		/** @brief Returns the name a tile set of the level pack of the running script, or of the one of the level, was converted to, empty if there's none */
		String FindPackTileSet(StringView tileSetName) const;
		/** @brief Returns `true` on a client of an online game, whose script came from the server */
		bool IsScriptOfServer() const;
		/**
		 * @brief Returns full path of a file the scripts save (`jjSTREAM::save()`), in a directory of its own
		 *
		 * The scripts of a server save into one apart on a client. With @p forWrite, returns empty if a script of a server
		 * saved too many files in the level already, as JJ2+ limits it.
		 */
		String GetStagingPath(StringView fileName, bool forWrite = false);

		/** @brief Returns script backing store for specified player */
		jjPLAYER* GetPlayerBackingStore(Actors::Player* player);
		/** @brief Returns script backing store for specified player if it has one, without syncing it */
		jjPLAYER* FindPlayerBackingStore(Actors::Player* player) const;
		/** @brief Draws the players whose sprite mode only the scripts can draw */
		void DrawPlayersInSpriteMode();
		/**
		 * @brief Detaches the backing store of a player whose actor is gone, before it's destroyed
		 *
		 * With @p isLeaving the next player with its number is somebody else, who doesn't look as the scripts made this one.
		 */
		void OnPlayerRemoved(Actors::Player* player, bool isLeaving = false);
		/** @brief Returns script backing store for the player scripts know by the number (see @ref GetScriptPlayerID()) */
		jjPLAYER* GetPlayerBackingStore(std::int32_t playerID);
		/** @brief Returns script backing store for the local player of the index, the one for absent players if there is none */
		jjPLAYER* GetLocalPlayerBackingStore(std::int32_t localIndex);
		/** @brief Returns script backing store of the player whose callback is running, otherwise of the first local player */
		jjPLAYER* GetHookPlayer() {
			return (_hookPlayer != nullptr ? _hookPlayer : GetLocalPlayerBackingStore(0));
		}
		/** @brief Returns the number scripts know the player by, the same on every machine of a multiplayer game */
		std::int32_t GetScriptPlayerID(const Actors::Player* player) const;
		/** @brief Returns the player scripts know by the number, `nullptr` if it isn't in the level on this machine */
		Actors::Player* GetPlayerByScriptID(std::int32_t playerID) const;
		/** @brief On a client, returns the actor of a player of another machine scripts know by the number, `nullptr` otherwise */
		Actors::ActorBase* GetRemotePlayerActor(std::int32_t playerID) const;
		/** @brief Returns whether the player is played on this machine */
		bool IsLocalPlayer(const Actors::Player* player) const;
		/** @brief Returns `true` in online or local cooperation */
		bool IsCooperation() const;
		/** @brief Returns count of players played on this machine */
		std::int32_t GetLocalPlayerCount() const;

		/** @brief Called when a level is loaded */
		void OnLevelLoad();
		/** @brief Called when a level begins, only the first call has an effect */
		void OnLevelBegin();
		/** @brief Called when a saved level goes on after it began, the script begins again if its state wasn't restored */
		void OnLevelResumed();
		/** @brief Called when a level reloads */
		void OnLevelReload();
		/** @brief Called after the level as it is now became what it goes back to, including the events the script wrote */
		void OnCheckpointCreated();
		/**
		 * @brief On a server, called after the level was reset before a round starts
		 *
		 * JJ2+ resets nothing then, so the events and triggers the script wrote are written again. The objects it made or
		 * drives have to stay too, see @ref IsObjectOfScript().
		 */
		void OnRoundStarting();
		/** @brief Returns `true` if the object was made by a script or is driven by one */
		bool IsObjectOfScript(const Actors::ActorBase* actor) const;
		/**
		 * @brief On a client of an online game, called when its player respawns
		 *
		 * The level of the server goes on, only what this machine shows goes back as on a reload (`onLevelReload()`).
		 */
		void OnLocalLevelReload();
		/** @brief Returns `true` if the player is in a fight with a boss (`bossActivated`) */
		bool IsInBossFight(Actors::Player* player) const;
		/** @brief Called when a player enters a cheat code (`onCheat()`), returns `true` if the script handled it, the game doesn't apply it then */
		bool OnCheat(StringView cheat);
		/** @brief Called when the local player says something in the chat (`onLocalChat()`), returns `true` if the script took it, it isn't said then */
		bool OnLocalChat(StringView text);
		/** @brief Called when a player of any machine said something in the chat (`onChat()`), players of the server are of client 0 */
		void OnChat(std::int32_t clientID, StringView text);
		/** @brief Called when the script of another machine sent data (`onReceive()`), the server is client 0 */
		void OnReceivePacket(std::int32_t fromClientID, std::uint32_t moduleID, ArrayView<const std::uint8_t> data);
		/**
		 * @brief Called when another handler is about to be made in place of the level, see @ref IStateHandler::OnReplacing()
		 *
		 * The sprites of the game the script redrew are given back as they were, the next level would otherwise load them
		 * changed, and they may be freed before the level goes.
		 */
		void OnReplacing();
		/** @brief Called when a level updates (on the beginning of each frame) */
		void OnLevelUpdate(float timeMult);
		/** @brief Returns the number of the last tick of the scripts of JJ2+ in this frame, 70 of them in a second */
		std::int32_t GetGameTick() const;
		/** @brief Returns the tick whose callbacks and behaviors are running (`jjGameTicks`), otherwise the last one that ran */
		std::int32_t GetRunningTick() const {
			return _scriptTick;
		}
		/** @brief Returns `true` if what happened in the tick goes on in the running one, a frame can have a few of them */
		bool IsRecentTick(std::int32_t tick) const {
			return (tick >= std::min<std::int32_t>(_scriptTick - 1, _previousFrameTick));
		}
		/**
		 * @brief Returns how many frames ago the tick whose callbacks are running began, 0 outside of them
		 *
		 * The callbacks of the ticks run at the start of the first frame after the tick began, a speed of a player they set
		 * should move the player from the start of the tick.
		 */
		float GetTickLagFrames() const;
		/** @brief Returns the difficulty of the next level (`jjDifficultyNext`), or @p current if it's not a valid one */
		GameDifficulty GetNextLevelDifficulty(GameDifficulty current) const;
		/** @brief Changes the speed or the auto speed of a layer on one axis, keeping it in place in the view of the first player */
		void SetLayerSpeedSeamlessly(Legacy::jjLAYER& layer, bool vertical, float newSpeed, bool newSpeedIsAnAutoSpeed);
		/** @brief Called when a level callback is triggered */
		void OnLevelCallback(Actors::ActorBase* initiator, std::uint8_t* eventParams);
		/**
		 * @brief Returns the tick that will run next, see `jjGameTicks`
		 *
		 * It's counted by every machine on its own, see also @ref PlayerScriptSandbox::AddMove().
		 */
		std::int32_t GetNextTick() const {
			return _onLevelUpdateLastFrame;
		}
		/** @brief Returns the first tick that ran, or -1 if none did yet */
		std::int32_t GetFirstTick() const {
			return _firstTick;
		}
		/**
		 * @brief Returns the sandbox that repeats the script for a player of another machine, it's created if needed
		 *
		 * @param player	Player on the server
		 * @param ownerId	ID of the client the player belongs to, another one starts from the beginning
		 *
		 * Returns `nullptr` if the script can't be repeated, see @ref PlayerScriptSandbox.
		 */
		PlayerScriptSandbox* GetPlayerSandbox(Actors::Player* player, std::uint64_t ownerId);
		/**
		 * @brief Remembers when the script of a client started, only the first call for each client has an effect
		 *
		 * @param ownerId	ID of the client
		 * @param firstTick	The first tick that ran on the client
		 * @param nowMs		Current time in milliseconds
		 */
		void SetSandboxStart(std::uint64_t ownerId, std::int32_t firstTick, std::uint64_t nowMs);
		/** @brief Runs all sandboxes for what happened since the last time, must be called once per frame if any is used */
		void UpdatePlayerSandboxes(std::uint64_t nowMs);
		/** @brief Adds a packet the server sent to a client to the sandbox of its player, if there is any */
		void AddPacketToSandbox(std::uint64_t ownerId, ArrayView<const std::uint8_t> data);
		/** @brief Adds a change of a trigger the server told a client about to the sandbox of its player, if there is any */
		void AddTriggerToSandbox(std::uint64_t ownerId, std::uint8_t triggerId, bool state);
		/** @brief Returns `true` while a sandbox runs, nothing of the level may be changed then */
		bool IsInSandbox() const {
			return (_activeSandbox != nullptr);
		}
		/** @brief Called when a part of viewport or HUD is drawn */
		bool OnDraw(UI::HUD* hud, Actors::Player* player, const Rectf& view, DrawType type);
		/** @brief Returns `true` if the script draws any part of the HUD, see @ref OnDraw() */
		bool HasHudHooks() const {
			for (const ScriptModule& module : _modules) {
				if (module.OnDrawAmmo != nullptr || module.OnDrawHealth != nullptr || module.OnDrawLives != nullptr || module.OnDrawPlayerTimer != nullptr ||
					module.OnDrawScore != nullptr || module.OnDrawGameModeHUD != nullptr) {
					return true;
				}
			}
			return false;
		}
		/** @brief Draws the icon a script gave a player (`jjPLAYER::iconSet()`), if there's any, by the number of the player in an online game */
		void DrawPlayerIcon(UI::Canvas* canvas, std::uint32_t playerIndex, bool isLocal, float x, float y, std::uint16_t z);
		/** @brief Returns the seconds left on the timer a script started for a player (`jjPLAYER::timerStart()`), `false` if it's stopped */
		bool GetPlayerTimer(Actors::Player* player, float& secondsLeft, bool& isPaused) const;
		/** @brief Called when a player dies */
		void OnPlayerDied(Actors::Player* player, Actors::ActorBase* collider);
		/** @brief Called on a client when the server says who was roasted and by whom, by the numbers of the players scripts know (`killerID` is negative if it was nobody) */
		void OnRoast(std::int32_t victimID, std::int32_t killerID);

	protected:
		void OnContextRequested(asIScriptContext* ctx) override;
		void OnContextReturned(asIScriptContext* ctx) override;
		String OnProcessInclude(StringView includePath, StringView scriptPath) override;
		void OnProcessPragma(StringView content, ScriptContextType& contextType) override;
		bool OnReadScript(StringView absolutePath, String& content) override;
		void OnScriptSectionAdded(StringView content) override;
		void OnScriptStopped() override;
		void OnAddGameSections(ScriptBuildInput& input) override;
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
		String OnFindOriginalFile(StringView absolutePath) override;
#endif

		/** @brief Called before a script function is called */
		void OnBeforeScriptCall();
		/** @brief Called after a script function is called */
		void OnAfterScriptCall();
		/** @brief On a client, starts to follow what the script changes of the player, a part of @ref OnBeforeScriptCall() */
		void BeginPlayerStateReport();
		/** @brief On a client, takes what the script changed of the player into the next report, a part of @ref OnAfterScriptCall() */
		void EndPlayerStateReport();

	private:
		// A script module and its global callbacks looked up once, a declaration is parsed on every lookup
		struct ScriptModule {
			// `nullptr` if it can't be built, the module of the level is there also without a script
			asIScriptModule* Module = nullptr;
			ScriptMutator Mutator;
			asIScriptFunction* OnLevelUpdate = nullptr;
			asIScriptFunction* OnPlayer = nullptr;
			asIScriptFunction* OnPlayerInput = nullptr;
			asIScriptFunction* OnPlayerDraw = nullptr;
			asIScriptFunction* OnObjectHit = nullptr;
			asIScriptFunction* OnDrawAmmo = nullptr;
			asIScriptFunction* OnDrawHealth = nullptr;
			asIScriptFunction* OnDrawLives = nullptr;
			asIScriptFunction* OnDrawPlayerTimer = nullptr;
			asIScriptFunction* OnDrawScore = nullptr;
			asIScriptFunction* OnDrawGameModeHUD = nullptr;
			// `onDrawLayer1()` to `onDrawLayer8()`
			asIScriptFunction* OnDrawLayer[8] = {};
		};

		LevelHandler* _levelHandler;
		// The script of the level, then the mutators, never empty
		SmallVector<ScriptModule, 1> _modules;
		// The module whose files are being read, -1 if none is
		std::int32_t _collectedModule;
		std::int32_t _onLevelUpdateLastFrame;
		std::int32_t _firstTick;
		// `jjGameTicks`, the tick whose callbacks and behaviors are running, otherwise the last one that ran
		std::int32_t _scriptTick;
		// The elapsed frames of the level as they were last, and the frames the level went back by since (it goes back to
		// a checkpoint when a player dies), so the ticks of the scripts go on (see GetGameTick())
		mutable float _lastElapsedFrames = 0.0f;
		mutable float _rolledBackFrames = 0.0f;
		// The tick the water moved in last (see UpdateWaterLevel())
		std::int32_t _waterTick = -1;
		// The layer number `jjWaterLayer` puts the water in front of (see LevelHandler::SetWaterLayer())
		std::int32_t _waterLayer = 1;
		// Whether the layer above and `_maxResolution` still have to be given to the level, see ApplyViewChanges()
		bool _waterLayerPending = false;
		bool _maxResolutionPending = false;

		// `WATERLIGHT::wl` of JJ2+
		static constexpr std::int32_t LegacyWaterLightingNone = 0;
		static constexpr std::int32_t LegacyWaterLightingGlobal = 1;
		static constexpr std::int32_t LegacyWaterLightingLagunicus = 3;

		// Gives the script the settings of the level it starts with (see Formats::LevelSettingsChunk)
		void ApplyLevelSettings();
		// Sets the colors of the water at its surface and at the bottom of the view (`jjSetWaterGradient()`)
		void SetWaterColors(const Vector3f& top, const Vector3f& bottom);
		// A hook of the HUD is running
		bool _drawingHud;
		// Where its canvas starts, see GetHudOffset()
		Vector2f _hudOffset;
		// Where `onDrawLayer1()` to `onDrawLayer8()` draw, made in the first update if the script has any of them
		std::unique_ptr<Legacy::ScriptLayerCanvas> _layerCanvas;
		bool _drawingLayers = false;
		// `jjTileType[]` of every tile, read from the placed tiles on first use
		SmallVector<std::uint8_t, 0> _tileTypes;
		// `jjUseLayer8Speeds`, and whether the level left layer 8 fixed, -1 until it's looked at
		bool _useLayer8Speeds = false;
		std::int8_t _layer8Fixed = -1;

		void ApplyUseLayer8Speeds();
		// Methods of the classes of behaviors, see GetBehaviorMethods()
		HashMap<asITypeInfo*, BehaviorMethods> _behaviorMethods;
		// What the drawing hooks get, always the same ones, because a script can keep their handles
		std::unique_ptr<Legacy::jjCANVAS> _hookCanvas;
		std::unique_ptr<Legacy::jjPLAYERDRAW> _hookPlayerDraw;
		// The draws of the canvases of the HUD drawn last and the frame of it, see jjCANVAS::NextLayer()
		std::uint32_t _canvasFrame = UINT32_MAX;
		UI::HUD* _canvasHud = nullptr;
		std::uint16_t _canvasDrawCount = 0;
		HashMap<std::int32_t, asITypeInfo*> _eventTypeToTypeInfo;
		BitArray _enabledCallbacks;
		HashMap<std::uint8_t, std::unique_ptr<jjPLAYER>> _playerBackingStore;
		// On a client, the server is told what the script changes of its player, how many calls of the script are running and
		// whether the server runs the current one too (see WriteLocalPlayerState())
		bool _reportsPlayerState;
		bool _discardsPlayerState;
		std::int32_t _scriptCallDepth;
		// See StandInScope
		Actors::Player* _standInPlayer;
		bool _standsInForEveryone;
		// On the server, a callback of a player of a client is running, what it does to the level goes to all clients
		bool _inRemoteCallback;
		// See GetPlayerSandbox(), by the index of the player
		HashMap<std::uint8_t, std::unique_ptr<PlayerScriptSandbox>> _playerSandboxes;
		// When the script of each client started, it begins with its player
		struct SandboxStart {
			std::int32_t Tick;
			std::uint64_t TimeMs;
		};
		HashMap<std::uint64_t, SandboxStart> _sandboxStarts;
		PlayerScriptSandbox* _activeSandbox = nullptr;
		Array<std::uint8_t> _sandboxBytecode;
		std::uint32_t _sandboxRevision = 0;
		// Time the sandboxes take in a frame on average, and what those that catch up took in this one, they share it and it isn't counted
		float _sandboxFrameMs = 0.0f;
		float _sandboxCatchUpMs = 0.0f;
		// The script can't be repeated at all, or it takes too long
		bool _areSandboxesDisabled = false;
		// On a client, `jjPlayers` of the players of other machines, read from their actors (see jjPLAYER::GetRemoteActor())
		HashMap<std::uint8_t, std::unique_ptr<jjPLAYER>> _remotePlayerBackingStore;
		// How many behaviors of objects are running, a player's speed they set moves the player from the next tick
		std::int32_t _objectBehaviorDepth = 0;
		// How many callbacks of a local player are running (`onPlayer()`, `onPlayerInput()`), see CanAddObjects()
		std::int32_t _localPlayerHookDepth;
		// The player of such a callback, see GetHookPlayer()
		jjPLAYER* _hookPlayer;
		// The callbacks of a tick are running in OnLevelUpdate(), see GetTickLagFrames()
		bool _inLevelTick;
		// A frame that took longer is a hitch, the ticks of it aren't caught up further
		static constexpr float MaxTickLagFrames = 2.0f;
		// See IsAddingScriptObject()
		bool _addingScriptObject;
		// See IsAddingTeamBase()
		bool _addingTeamBase = false;
		// The object of the base of each team in Capture the Flag, where it was made and the tick its behavior ran the one of the game
		struct TeamBase {
			std::weak_ptr<Actors::ActorBase> Actor;
			Vector2f Pos;
			std::int32_t ObjectId = 0;
			std::int32_t LastBehaviorTick = INT32_MIN / 2;
		};
		TeamBase _teamBases[4];
		void CreateTeamBases();
		void CallOnRoast(Legacy::jjPLAYER* victim, Legacy::jjPLAYER* killer);
		// The controls of each local player the scripts set in the last tick and what to, see OverridePlayerInput()
		std::uint64_t _inputOverrideMask[Input::ControlScheme::MaxSupportedPlayers] = {};
		std::uint64_t _inputOverrideValue[Input::ControlScheme::MaxSupportedPlayers] = {};
		// What `jjPlayers` gives for the players that aren't in the game, it's inactive and its methods do nothing
		std::unique_ptr<jjPLAYER> _absentPlayer;
		// The same for each number of a player JJ2+ has, scripts keep things in them (furs of rabbits they draw)
		std::unique_ptr<jjPLAYER> _absentPlayers[32];
		// `jjWeapons[0]`, no weapon in JJ2+ (see GetWeapon())
		Legacy::jjWEAPON _scratchWeapon = {};
		// `jjCharacters` by `PlayerType` from Jazz, made on first use
		std::unique_ptr<Legacy::jjCHARACTER[]> _characters;
		// `jjCharacters` of a set that isn't a character
		Legacy::jjCHARACTER _scratchCharacter = {};
		// Text of the script in place of its file, see OnReadScript()
		String _scriptText;
		String _scriptTextPath;
		// The script file of the level and the files it includes, requires and offers, see GetRequiredFiles()
		String _scriptPath;
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
		TimeStamp _lastHotReloadCheck;
#endif
		SmallVector<RequiredFile, 0> _requiredFiles;
		// The files a script of a server saved in the level on a client, see GetStagingPath()
		SmallVector<String, 0> _stagedFiles;

		// Lazily-built mapping of original JJ2 sample indices to converted asset paths (only allocated once a script
		// actually plays a sample, so non-scripting and silent sessions pay nothing)
		std::unique_ptr<Compatibility::AnimSetMapping> _sampleMapping;
		// Cache of loaded sample buffers keyed by sample index (a null entry marks a sample that failed to load, to
		// avoid repeatedly trying to open a missing file)
		HashMap<std::int32_t, std::unique_ptr<nCine::AudioBuffer>> _scriptSamples;
		// Looped samples playing by their channels, and the tick a script played each in last (see PlayLoopedSample())
		struct LoopedSample {
			std::shared_ptr<AudioBufferPlayer> Player;
			std::int32_t Tick;
		};
		HashMap<std::int32_t, LoopedSample> _loopedSamples;
		std::int32_t _lastLoopChannel = 0;
		// Tick of the last level update, a looped sample no script played since then is stopped, and of the one before
		std::int32_t _loopCheckTick = INT32_MIN;
		std::int32_t _previousFrameTick = INT32_MIN;
		// Stops the looped samples no script played since the update of the tick
		void StopUnusedLoopedSamples(std::int32_t sinceTick);

		// The animation tables, made once a script uses an animation (see GetAnimationTables()), they're destroyed first as
		// they give the graphics of the game back as they were
		std::unique_ptr<Legacy::AnimationTables> _animTables;

		// Translates between the events of the game and those of the original, made on first use (see GetEventTranslator())
		std::unique_ptr<Legacy::EventTranslator> _eventTranslator;
		// Event words scripts wrote by the index of the tile, with what the tile was made into, a word is kept only while
		// the tile stays so - translating the event back could lose what the script wrote
		struct WrittenEvent {
			std::uint32_t Word;
			EventType Type;
			std::uint8_t Params[16];
		};
		HashMap<std::int32_t, WrittenEvent> _writtenEvents;
		// Every event a script wrote to a tile, by its position, which stays when the level goes back to a checkpoint as
		// in JJ2+ - a script clears the event of a pickup so it isn't there again after a death (see ReapplyEventWrites())
		struct EventWrite {
			EventType Type;
			Actors::ActorState Flags;
			std::uint8_t Params[16];
			// Marked as active, so the level makes no object there as long as the one of the script is there
			bool IsActive;
			// The last checkpoint has it, with what was collected since the script wrote it
			bool IsInCheckpoint;
		};
		HashMap<std::int32_t, EventWrite> _eventWrites;
		// Tiles onLevelLoad() writes events to while a saved level is restored, as they were, see OnLevelLoad()
		HashMap<std::int32_t, EventWrite> _restoredEvents;
		bool _isLevelRestored;
		// Triggers scripts wrote, with the last state, see OnRoundStarting()
		HashMap<std::uint8_t, bool> _triggerWrites;
		// Writes the events a script wrote again after the level went back to a checkpoint, the objects that came back on
		// those tiles go
		void ReapplyEventWrites();

		// What scripts changed of the animated tiles, the tile types, the images and the masks of tiles, kept with the state of the script
		HashMap<std::int32_t, bool> _animatedTileWrites;
		HashMap<std::int32_t, bool> _tileTypeWrites;
		struct TileImageWrite {
			bool TrueColor;
			std::unique_ptr<std::uint8_t[]> Pixels;
		};
		HashMap<std::int32_t, TileImageWrite> _tileImageWrites;
		HashMap<std::int32_t, std::unique_ptr<std::uint8_t[]>> _tileMaskWrites;
		// What a script loaded after onLevelLoad(), loaded again in the same order with a restored state
		enum class ScriptLoadKind : std::uint8_t {
			AnimSet,
			AllocatedAnimSet,
			Sample,
			Tiles,
			TrueColorTiles
		};
		struct ScriptLoad {
			ScriptLoadKind Kind;
			std::int32_t Params[4];
			String Name;
			SmallVector<std::uint8_t, 0> Data;
			// Where the tables of the animations ended before animations were loaded, they're loaded there again
			std::uint32_t AnimsBefore;
			std::uint32_t FramesBefore;
		};
		SmallVector<ScriptLoad, 0> _scriptLoads;
		// onLevelLoad() ran, what a script loads from then on is recorded
		bool _levelLoadDone;
		// onLevelBegin() ran, no tick runs before it
		bool _levelBeginDone;
		// Writes and restores the state of the script, see SerializeState()
		class StateSession;

		// The objects of the level scripts reach by their object ID (jjObjects), the first entry is never used. The level
		// owns the objects, an entry only follows its object.
		struct ObjectSlot {
			std::weak_ptr<Actors::ActorBase> Actor;
			// The same object as a key of _objectIdsByActor, never dereferenced (it may be gone)
			Actors::ActorBase* ActorKey;
			// The script view of the object, made on first use, holds a reference
			Legacy::jjOBJ* Object;
			std::uint8_t EventID;
			// Who made the object (`CREATOR::Type`), a player shooting a bullet, for its view
			std::uint32_t CreatorType;
			std::uint16_t CreatorID;
			// Tick of the scripts the object got its object ID in
			std::int32_t SpawnTick;
			// Where a bullet a player fired is in the spread of a weapon whose bullets a script controls, -1 angled up, 0
			// straight, 1 angled down, FacingSlot, NotSpread for any other object - and how far below the player the gunspot was
			std::int8_t SpreadSlot;
			// How fast it's fired whatever the template says, 0 by the template
			float FireSpeed;
			// The bullet was fired up
			bool Upward;
			float GunspotOffsetY;
			// The angle `jjPLAYER::fireBullet()` fired it at (0 up, clockwise), negative for none
			float AimAngle;
			// The player as it fired, see ScriptedFire
			Vector2f OwnerPos;
			float OwnerSpeedX;
			bool OwnerFacingLeft;
			// Fired by a player of another machine or on a client, it neither hurts nor breaks anything
			bool Replica;
			// On the server, fired by a player of a client, it hits only what the client reports (see ApplyClientHit())
			bool ClientHits;
			// Made by jjAddObject() of a script, kept in the state of the script (see SerializeState())
			bool CreatedByScript;
		};
		static constexpr std::int8_t NotSpread = INT8_MIN;
		// The second bullet of `SPREAD::ICEPU`, which flies where the player faces even if it aims up
		static constexpr std::int8_t FacingSlot = 2;
		SmallVector<ObjectSlot, 0> _objectSlots;
		// The bullet being fired by FireScriptedBullets(), RegisterObject() gives its object ID the place in the spread
		struct FiringBullet {
			const Actors::ActorBase* Shot;
			std::int8_t SpreadSlot;
			float FireSpeed;
			float GunspotOffsetY;
			bool Upward;
			float AimAngle;
			Vector2f OwnerPos;
			float OwnerSpeedX;
			bool OwnerFacingLeft;
			bool Replica;
			std::int32_t OwnerID;
			bool ClientHits;
		};
		// The next number of a firing of a weapon of a script, see ScriptedFire::Sequence
		std::uint16_t _nextFireSequence;
		// Client: the bullets its player fired, by the firing and the place in the spread, and what each reported it hit
		struct ReportingBullet {
			std::uint16_t Sequence;
			std::int8_t Slot;
			SmallVector<std::uint32_t, 2> Reported;
		};
		HashMap<const Actors::ActorBase*, ReportingBullet> _reportingBullets;
		// By the player, the firing and the place in the spread: on the server the bullets of the players of clients (see ApplyClientHit()),
		// on a client the copies it shows (see StopBulletReplica())
		HashMap<std::uint64_t, std::weak_ptr<Actors::ActorBase>> _clientBullets;
		// Server of an online game: the player, the firing and the place in the spread of each bullet, as the clients know their copies (see OnBulletHitPlayer())
		struct BulletKey {
			std::int32_t OwnerID;
			std::uint16_t Sequence;
			std::int8_t Slot;
		};
		HashMap<const Actors::ActorBase*, BulletKey> _bulletKeys;
		// Server of an online game: what the scripts drew for each object in its last tick (see BeginObjectDraws())
		HashMap<const Actors::ActorBase*, std::unique_ptr<ObjectDrawList>> _objectDraws;
		ObjectDrawList* _recordingDraws;
		bool _recordsObjectDraws;
		// The only player that sees what the script is drawing in the level, -1 for everybody, see DrawPlayerScope
		std::int8_t _drawPlayerID;
		struct DrawPlayerScope;
		// The object whose script runs, see EffectScope
		Legacy::jjOBJ* _effectObject;
		// Client: what the scripts of the server drew for the objects, drawn by them in every tick (see SetRemoteObjectDraws())
		struct RemoteObjectDraws {
			std::weak_ptr<Actors::ActorBase> Anchor;
			SmallVector<ObjectDraw, 0> Draws;
			// Where the object was in the last frame and whether it was a platform, see AddRemoteObjectDraws()
			Vector2f LastOrigin;
			bool WasPlatform;
		};
		HashMap<std::uint32_t, RemoteObjectDraws> _remoteObjectDraws;
		// Where they're drawn, made again in every frame where the objects are then (no object is held between frames)
		std::unique_ptr<Legacy::ScriptWorldCanvas> _remoteCanvas;
		// Effects the server sends to the clients, see PlayRemoteEffect()
		enum class RemoteEffect : std::uint8_t {
			Sample,
			PixelExplosion,
			DeathEffect,
			PrioritySample
		};
		FiringBullet _firingBullet = {};
		// The object ID of each object of the level that has one, an entry of an object that's gone stays until its ID is
		// given to another one (see GetObjectView())
		HashMap<Actors::ActorBase*, std::int32_t> _objectIdsByActor;
		// Object IDs of the crates that broke, see BreakObject()
		SmallVector<std::int32_t, 0> _brokenObjects;
		// The object ID OnActorAdded() gave the last object, for the code that spawns one and returns its ID
		std::int32_t _lastObjectId = 0;
		// Templates of the objects of each event of the original (jjObjectPresets), made on first use, each holds a reference
		Legacy::jjOBJ* _objectPresets[256] = {};
		// The first frame and the frame count of the sprite of each weapon of the script, usual and powered up, see OnWeaponSprite()
		std::uint32_t _weaponSprites[9][2][2] = {};
		// The hook of the weapons left the HUD of the weapon to the game in the call of `onDrawAmmo()`, see OnGameDrawsWeaponHud()
		bool _gameDrawsWeaponHud;
		// The copy GetStartingLook() runs the behavior of, and the frame drawn where it is
		Legacy::jjOBJ* _lookObject = nullptr;
		std::uint32_t _lookDrawnFrame = 0;
		bool _lookGameBehavior = false;
		std::uint32_t _lookLines = 0;
		static constexpr std::uint32_t MaxLookLines = 200000;

		void OnLookLine(asIScriptContext* ctx);
		// What the script draws in the level, made on first use, and the tick it was cleared in last
		std::unique_ptr<Legacy::ScriptWorldCanvas> _worldCanvas;
		std::int32_t _canvasClearTick = -1;
		// The particles of the script (`jjParticles`), made on first use, the tick they moved in last and where the search for
		// a free one starts (see UpdateParticles())
		std::unique_ptr<Legacy::jjPARTICLE[]> _particles;
		std::int32_t _particlesTick = -1;
		std::int32_t _nextParticle = 0;
		// The particles moved in a tick are drawn after the scripts ran in it, which may remove them (see DrawParticles())
		bool _particlesDrawPending;

		// As many particles as JJ2+ has
		static constexpr std::int32_t MaxParticles = 1024;

		// Moves the particles by the ticks since the last update and draws them in the level
		void UpdateParticles(std::int32_t currentTick);
		void DrawParticles();
		// Makes the particles of the weather of a tick, see OwnsWeather()
		void SpawnWeatherParticles();
		// Takes the weather the level has now, changed by an area of weather, into the variables of the scripts
		void PullWeather(bool force = false);
		// Gives the level the weather the scripts set, the clients are told only of what they don't run themselves
		void PushWeather(bool forClients);
		// Everything about the clients is from the previous script once it's reloaded
		void ResetReloadedSandboxes();
		// Palette offsets of the sprite modes by the mode (0 for PALSHIFT, 1 for SINGLEHUE) and the parameter, -1 if no row
		// was free, each holds a reference (see GetSpritePaletteOffset())
		HashMap<std::uint32_t, std::int32_t> _spritePaletteOffsets;
		// Random indices that SPRITE::BLEND_DISSOLVE is drawn through, made on first use
		std::unique_ptr<Texture> _noiseTexture;
		// The scenery events whose templates need an object, a bit each (see RefreshSceneryObjects())
		std::uint8_t _sceneryObjectsMask = 0;
		// The script deals with scenery objects (looks them up, kills them), all scenery gets one then (see OnScriptSectionAdded())
		bool _scriptUsesScenery = false;
		// The script calls jjPLAYER::fireBullet(), only then the shots of a client can come from it (see OnScriptSectionAdded())
		bool _scriptFiresBullets = false;
		// A boss came into the level while the script had the boss active, it's activated in the next update
		bool _pendingBossActivation = false;
		// Objects of the game to be made the objects of other events, by their object IDs (see SwapActor()), and the one being
		// added in place of another, which keeps its object ID
		struct ActorSwap {
			std::int32_t ObjectID;
			std::uint8_t EventID;
		};
		SmallVector<ActorSwap, 0> _actorSwaps;
		Actors::ActorBase* _swappingActor = nullptr;
		// A player activated the boss of the level, which is one of the script, see OnBossAreaActivated()
		bool _bossAreaActivated = false;
		// jjChat() says something as the local player, the script isn't told of it (see OnLocalChat())
		bool _sendingScriptChat = false;
	public:
		// `jjVerticalSplitscreen`, as a script set it
		bool _verticalSplitscreen = false;
	private:

		// Gives an object of the level an object ID, `object` is its script view if it has one already (taken over)
		std::int32_t RegisterObject(const std::shared_ptr<Actors::ActorBase>& actor, Legacy::jjOBJ* object, std::uint8_t eventId);
		// Makes an object the one of an object ID, see _objectIdsByActor
		void SetSlotActor(std::int32_t objectId, const std::shared_ptr<Actors::ActorBase>& actor);
		// Returns the script view of a registered object, made from its template on first use, or nullptr if it's gone
		Legacy::jjOBJ* EnsureObjectView(std::int32_t objectId);
		// Hands the update of an object of the game over to the behavior of the script its view has
		void HostObject(Legacy::jjOBJ* obj, Actors::ActorBase* actor);
		// Gives the script views of the objects of the game what their objects are now, and the objects what scripts changed
		void SyncObjectsFromActors();
		void SyncObjectsToActors();
		// Gives the view of a projectile of an enemy what JJ2+ has for it, also what never changes if it's just `created`
		void UpdateEnemyProjectileView(const ObjectSlot& slot, Legacy::jjOBJ& obj, Actors::ActorBase& actor, bool created);
		// Makes the objects of the script of the crates that broke since objects a script controls entirely (see BreakObject())
		void BreakObjects();
		// Moves the water towards the level a script asked for, for the ticks since the last update
		void UpdateWaterLevel(std::int32_t currentTick);
		// Releases the script views of the objects and the templates, the objects of the game stop running behaviors of the script
		void ReleaseObjects();
		// Calls `onLevelReload()` of the script
		void CallLevelReload();
		// Records what a script loaded (see _scriptLoads), returns the record or nullptr before onLevelLoad() ran
		ScriptLoad* RecordScriptLoad(ScriptLoadKind kind, std::initializer_list<std::int32_t> params, StringView name, ArrayView<const std::uint8_t> data);
		// Makes the particles on first use, as if they last moved in the tick
		void EnsureParticles(std::int32_t movedTick);
		// Sets the color the ambient light darkens to, its intensity stays (`jjSetDarknessColor()`)
		void SetDarknessColor(const Vector3f& color);

		// Looks the hooks of the script up in the module
		void ResolveHooks();
		// Registers the API of the context and sets the engine up for it
		void PrepareEngine(ScriptContextType contextType);
		// The symbols `#if` of a script can test
		static HashMap<String, bool> GetDefinedSymbols();
#if defined(WITH_ANGELSCRIPT_HOT_RELOAD)
		// Returns `true` where the files of the script can be reloaded, a local session that read them from the disk
		bool CanHotReload() const;
		// Reloads the script once its files changed, see ScriptLoader::HotReload()
		void CheckHotReload();
#endif
		// Deletes the objects scripts made (`jjAddObject()`), those of the event map a behavior of a script drives start again
		// (see OnLevelReload())
		void DeleteObjectsOfScripts();
		// Fires one bullet of the spread, see FireScriptedBullets()
		template<typename T>
		Actors::ActorBase* FireScriptedBullet(const std::shared_ptr<Actors::ActorBase>& owner, std::int32_t ownerID, const ScriptedFire& fire,
			std::int8_t slot, bool replica, bool clientHits);
		// Returns the template of the bullet of the weapon if a script gave it a behavior, `nullptr` otherwise
		const Legacy::jjOBJ* FindBulletPreset(WeaponType weaponType) const;
		static std::uint64_t GetClientBulletKey(std::int32_t playerIndex, std::uint16_t sequence, std::int8_t slot) {
			return (std::uint64_t(std::uint32_t(playerIndex)) << 24) | (std::uint64_t(sequence) << 8) | std::uint8_t(slot);
		}
		// Draws what the scripts of the server drew for the objects in this frame
		void AddRemoteObjectDraws();
		// Returns the bounds of the frames drawn where the object itself is, `false` if none is
		bool GetRemoteObjectBounds(const RemoteObjectDraws& entry, Vector2f origin, AABBf& bounds);
		// Sends an effect to the clients near it, or only to the one of the player, see ReplicateSample()
		void SendEffectToClients(Vector2f pos, ArrayView<const std::uint8_t> data, Actors::Player* player = nullptr);
		// Adds a file the script needs, see GetRequiredFiles()
		void AddRequiredFile(StringView fileName, StringView fullPath, bool optional);
		// Returns full path of a file the script names, as the script finds it, empty if it isn't found
		String FindScriptFilePath(StringView fileName) const;
		// Returns a class of the script module whose code is running
		asITypeInfo* FindTypeOfModule(const String& typeName) const;
		// Calls a function of every module by its declaration, `setup(ctx)` sets its parameters, `finished(ctx)` is called if it ended well
		template<class TSetup, class TFinished>
		void CallModules(const char* decl, TSetup&& setup, TFinished&& finished);

		// Persistent jjLAYER proxies keyed by engine layer index, created lazily when a script first accesses jjLayers[i].
		// Each holds one AddRef'd reference (released in the destructor); SyncLayerProperties pushes their writable fields
		// into the engine layer descriptions every frame so direct property writes (e.g., layer.xSpeed = N) take effect.
		HashMap<std::int32_t, Legacy::jjLAYER*> _layerProxies;

		// Pushes every cached jjLAYER proxy's writable properties (speeds, offsets, repeat, speed models) into the engine
		// tile-map layer descriptions; called once per frame from OnLevelUpdate. No proxies = no cost.
		void SyncLayerProperties();
		// Sets jjResolutionWidth/Height and jjSubscreenWidth/Height to the size of the view, every frame
		void UpdateViewSize();
		// Gives the level the layer of the water and the largest view a script asked for. The views can be set up again by that, so
		// unless it's between frames, it waits for the next one if a hook or a behavior asked for it
		void ApplyViewChanges(bool isBetweenFrames);
		// Sets jjGameMode and jjGameCustom to the multiplayer game mode, every frame
		void UpdateGameMode();
		// Control points of Domination as jjControlPoints shows them
		Legacy::jjCONTROLPOINT _controlPoints[16];
		bool _controlPointsFound = false;
		static Legacy::jjCONTROLPOINT* GetControlPoint(std::int32_t index);

		// Returns the engine layer a script means by a layer number of the original (see GetLayerIndex()), or nullptr, and
		// in `proxy` its jjLAYER proxy if a script asked for one (not AddRef'd) - the global layer properties are the
		// same as those of jjLayers[n], so they have to be written to it too, as the proxy pushes its values every frame
		Tiles::TileMapLayer* ResolveLayerNumber(std::int32_t layerNumber, Legacy::jjLAYER** proxy);

		// Pixels of the tile sets of the level as scripts read and write them (see jjPIXELMAP), one per part of the tile
		// map, read from the file on first use (Data stays null if it can't be)
		struct ScriptTileSetPixels {
			std::unique_ptr<Formats::TileSetData> Data;
			bool Loaded = false;
		};
		SmallVector<ScriptTileSetPixels, 0> _tileSetPixels;
		// Whether a true color image was saved into a tile drawn palette-indexed already, see SetTileColors()
		bool _warnedIndexedTileColors = false;

		// Returns the cached pixels of the tile set part a tile is in, and the index of the tile in its file, or nullptr
		Formats::TileSetData* ResolveTileSetPixels(std::int32_t tileId, std::int32_t& fileTileId);

		// The index of the level layer of each number of the original, 1 to 8, worked out on first use (the layers of a level
		// don't change while it's played, only their order and their properties do)
		mutable std::int32_t _layerIndexByNumber[Formats::LayerPropertiesChunk::OriginalLayerCount + 1] = {};
		mutable bool _layerIndicesResolved = false;
		// Layers left out of the order by jjLayerOrderSet(), one per level layer, aren't drawn whatever their hasTiles says
		SmallVector<bool, 0> _layersOutOfOrder;
		// GetLayerDrawZ() of each layer number in the frame it's of, 0 if not resolved yet (see InvalidateLayerDrawZ())
		mutable std::uint16_t _layerDrawZCache[256] = {};
		mutable std::uint32_t _layerDrawZFrame = UINT32_MAX;

		std::uint16_t ResolveLayerDrawZ(std::int32_t layerNumber) const;
		// The index of the first layer a script made (see CreateLayer()), the layers from it on are made by scripts, or -1
		std::int32_t _firstScriptLayer = -1;
		// The textures of JJ2+ read from Plus.j2d (see GetPlusTexture()), by their numbers
		struct PlusTexture {
			std::int32_t Index;
			std::unique_ptr<std::uint8_t[]> Pixels;
		};
		SmallVector<PlusTexture, 0> _plusTextures;
		bool _plusTexturesLoaded = false;
		// The mappings of SPRITE::MAPPING of JJ2+ (see jjSpriteModeSetMapping()), only kept for the scripts, 256 of them made
		// on first use; one without a palette of its own maps to the colors of the palette in effect
		struct SpriteModeMapping {
			bool Used = false;
			bool HasPalette = false;
			std::uint8_t Indices[256];
			jjPALCOLOR Colors[256];
		};
		std::unique_ptr<SpriteModeMapping[]> _spriteModeMappings;
		// Texts of the level a script changed (`jjHelpStrings`)
		HashMap<std::uint32_t, String> _helpStringWrites;
		void SetHelpString(std::uint32_t index, const String& text);
		SpriteModeMapping& GetSpriteModeMapping(std::uint8_t index);
		// Returns the palette offset sprites of SPRITE::MAPPING are drawn with, see GetSpritePaletteOffset()
		std::int32_t GetMappingPaletteOffset(std::uint8_t index);
		// Gives the tile map colors of a mapping of the script, which layers and sprites are drawn through
		void ApplySpriteModeMapping(std::uint8_t index);
		// Applies mappings that only point to colors of the palette again, after the palette changed
		void OnPaletteApplied();
		// Returns whether it's one of the additional palettes of the level, the script can't make another one of that index
		bool IsMappingOfLevel(std::uint8_t index);

		// Makes a layer for a script, or uses one again, and returns its index, or -1 (see CreateLayer())
		std::int32_t AddScriptLayer(Vector2i size, const Tiles::LayerDescription& description);
		// Returns the proxy of a layer a script made, which is drawn as soon as it's in the order of the layers
		Legacy::jjLAYER* MakeScriptLayerProxy(std::int32_t index, bool hasTiles);
		// Copies the tiles of a layer of the level into a layer of a script of the same size, as they're drawn, with the
		// adjustment of jjLayersFromLevel()
		void CopyLayerTiles(std::int32_t sourceIndex, std::int32_t targetIndex, std::int32_t tileIdAdjustment);
		// Returns whether a file name a script gives is the file of the level being played
		bool IsCurrentLevelFile(StringView fileName) const;

		// MLLE::Palette - the level palette as the level was made, which MLLE applies, a script may change it
		jjPAL _mllePalette;

		// One jjTILE for each tile ID scripts asked for (with TILE::ANIMATED for an animated tile), each holds a reference
		// released in the destructor, as JJ2+ there's only one instance for a tile
		HashMap<std::uint16_t, Legacy::jjTILE*> _tileProxies;

		// Returns the index of an animated tile in the tile map for a tile ID of a script, or -1 if it isn't one
		std::int32_t ResolveAnimatedTile(std::uint16_t tileID) const;
		// Returns the jjTILE of a tile ID of a script (flips are ignored), AddRef'd, or nullptr if the level has no such tile
		Legacy::jjTILE* GetTileProxy(std::uint16_t tileID);
		// What jjTILE reads and changes of the animated tiles of the tile map, see there
		void GetTileFrames(std::uint16_t tileID, SmallVectorImpl<std::uint16_t>& frames) const;
		bool SetTileFrames(std::uint16_t tileID, ArrayView<const std::uint16_t> frames, bool pingPong, std::uint16_t wait, std::uint16_t randomWait, std::uint16_t pingPongWait);
		std::uint8_t GetTileFps(std::uint16_t tileID) const;
		void SetTileFps(std::uint16_t tileID, std::uint8_t fps);

		// Resolves (loading and caching on first use) the sample buffer for the given index, or `nullptr` if unavailable
		nCine::AudioBuffer* ResolveSampleBuffer(std::int32_t sampleId);

		// Captures the level's loaded palette into jjPalette/jjBackupPalette (called once at construction, before any
		// script runs, so scripts see the level palette and can restore it via jjPAL::reset())
		void CaptureLevelPalette();

		// Global scripting variables
		static constexpr std::int32_t FLAG_HFLIPPED_TILE = 0x1000;
		static constexpr std::int32_t FLAG_VFLIPPED_TILE = 0x2000;
		static constexpr std::int32_t FLAG_ANIMATED_TILE = 0x4000;

		jjPAL jjPalette;
		jjPAL jjBackupPalette;

		// Object 0 is never used in JJ2+, the count is at least 1 (scripts count down to it by `--i != 0`)
		std::int32_t jjObjectCount = 1;
		// As in a local game of JJ2+
		std::int32_t jjObjectMax = 2048;

		std::int32_t gameMode = 0;
		std::int32_t customMode = 0;
		std::int32_t partyMode = 0;

		bool jjAutoWeaponChange = true;
		// The option of the Plus menu of JJ2+ to show the hearts of the health that's missing, which this game doesn't have
		bool jjShowMaxHealth = false;
		std::int32_t renderFrame = 0;

		bool versionTSF = true;
		bool isServer = false;
		bool jjDeactivatingBecauseOfDeath = false;

		std::int32_t DifficultyForNextLevel = 0;
		std::int32_t DifficultyAtLevelStart = 0;

		std::uint32_t numberOfTiles = 0;

		bool parLowDetail = false;
		// JJ2+ runs in 8 or 16 bits, scripts show their effects in 16 (fog)
		std::int32_t colorDepth = 16;
		std::int32_t checkedMaxSubVideoWidth = 0;
		std::int32_t checkedMaxSubVideoHeight = 0;
		// `/maxresolution` a script asked for, `jjResolutionMaxWidth/Height` report it then
		Vector2i _maxResolution;
		std::int32_t realVideoW = 0;
		std::int32_t realVideoH = 0;
		std::int32_t subVideoW = 0;
		std::int32_t subVideoH = 0;

		bool snowing = false;
		bool snowingOutdoors = false;
		std::uint8_t snowingIntensity = 0;
		std::int32_t snowingType = 0;
		// The weather the level handler has, what the variables above were set to last
		WeatherType _appliedWeather = WeatherType::None;
		std::uint8_t _appliedWeatherIntensity = 0;

		std::int32_t maxScore = 0;

		std::int32_t waterLightMode = 0;
		std::int32_t waterInteraction = 0;

		std::uint8_t ChatKey = 0;

		std::int32_t levelEcho = 0;

		bool warpsTransmuteCoins = true;
		bool delayGeneratedCrateOrigins = false;
		bool playersStickToSlopes = true;

		bool g_levelHasFood = false;
		std::int32_t enforceAmbientLighting = 0;

		// Initializes the members, without a level (`nullptr`) it only registers the API, see WriteScriptApi() and CheckScript()
		explicit LevelScriptLoader(LevelHandler* levelHandler);
		LevelScriptLoader(const LevelScriptLoader&) = delete;
		LevelScriptLoader& operator=(const LevelScriptLoader&) = delete;

		// Makes an actor of a class derived from ActorBase, returns nullptr for other classes and if its constructor failed
		std::shared_ptr<Actors::ActorBase> CreateActorInstance(asITypeInfo* typeInfo);

		static void RegisterBuiltInFunctions(asIScriptEngine* engine, ScriptContextType contextType);
		void RegisterLegacyFunctions(asIScriptEngine* engine);
		void RegisterStandardFunctions(asIScriptEngine* engine, asIScriptModule* module);

		// The parts of the API of JJ2+, each next to what it registers in Legacy/ - see RegisterLegacyFunctions() for the order
		void RegisterLegacyGame(asIScriptEngine* engine);
		void RegisterLegacyPlayer(asIScriptEngine* engine);
		void RegisterLegacyScreen(asIScriptEngine* engine);
		void RegisterLegacyLayerGlobals(asIScriptEngine* engine);
		void RegisterLegacyPalette(asIScriptEngine* engine);
		void RegisterLegacyCanvas(asIScriptEngine* engine);
		void RegisterLegacyTexturedBackground(asIScriptEngine* engine);
		void RegisterLegacyLevel(asIScriptEngine* engine);
		void RegisterLegacySound(asIScriptEngine* engine);
		void RegisterLegacyCharacters(asIScriptEngine* engine);
		void RegisterLegacyObjects(asIScriptEngine* engine);
		void RegisterLegacyParticles(asIScriptEngine* engine);
		void RegisterLegacyStream(asIScriptEngine* engine);
		void RegisterLegacyAnimations(asIScriptEngine* engine);
		void RegisterLegacyPixelMaps(asIScriptEngine* engine);
		void RegisterLegacyLayers(asIScriptEngine* engine);
		void RegisterLegacyPlayerDraw(asIScriptEngine* engine);
		void RegisterLegacyEnumValues(asIScriptEngine* engine);
		void RegisterLegacyMlle(asIScriptEngine* engine);

		static std::uint8_t asGetDifficulty();
		static bool asIsReforged();
		static std::int32_t asGetLevelWidth();
		static std::int32_t asGetLevelHeight();
		static float asGetElapsedFrames();
		static float asGetAmbientLight();
		static void asSetAmbientLight(float value);
		static float asGetWaterLevel();
		static void asSetWaterLevel(float value);

		static void asPreloadMetadata(const String& path);
		static void asRegisterSpawnable(std::int32_t eventType, const String& typeName);
		static std::shared_ptr<Actors::ActorBase> asRegisterSpawnableCallback(const Actors::ActorActivationDetails& details);
		// Spawns the object of scenery where the template of its event needs one, see Legacy::ScriptSceneryObject
		static std::shared_ptr<Actors::ActorBase> SpawnSceneryObject(const Actors::ActorActivationDetails& details);
		// Spawns the object of an event the game has nothing of where its template needs one, see Legacy::ScriptEventObject
		static std::shared_ptr<Actors::ActorBase> SpawnPassthroughObject(const Actors::ActorActivationDetails& details);
		// Makes the objects of the game the objects of the events SwapActor() asked for
		void ProcessActorSwaps();
		// Returns the scenery events whose templates need an object, a bit each, see Legacy::ScriptSceneryObject
		std::uint8_t GetSceneryObjectsMask() const;
		// Activates the scenery again whose template came to need an object since, so it gets one
		void RefreshSceneryObjects();
		static void asSpawnEvent(std::int32_t eventType, std::int32_t x, std::int32_t y);
		static void asSpawnEventParams(std::int32_t eventType, std::int32_t x, std::int32_t y, const CScriptArray& eventParams);
		static void asSpawnType(const String& typeName, std::int32_t x, std::int32_t y);
		static void asSpawnTypeParams(const String& typeName, std::int32_t x, std::int32_t y, const CScriptArray& eventParams);

		static void asChangeLevel(std::int32_t exitType, const String& path);
		static void asShowLevelText(const String& text);
		static void asSetWeather(std::uint8_t weatherType, std::uint8_t intensity);

		static std::int32_t GetDifficulty();
		static std::int32_t SetDifficulty(std::int32_t value);
		static std::uint32_t GetActiveGameTicks();

		static String get_jjMusicFileName();

		static String get_jjHelpStrings(std::uint32_t index);
		static void set_jjHelpStrings(std::uint32_t index, const String& text);

		static void jjAlert(const String& text, bool sendToAll, std::uint32_t size);
		static void jjPrint(const String& text, bool timestamp);
		static void jjDebug(const String& text, bool timestamp);
		static void jjChat(const String& text, bool teamchat);
		static bool jjIsValidCheat(const String& text);
		static bool get_jjFriendlyFire();
		static CScriptArray* jjPlayersWithClientID(std::int32_t clientID);
		static asIScriptObject* jjGetPublicInterface(const String& moduleName);
		// Runs a chat command of JJ2+ a script sent (`jjChat("/...")`) without the slash
		void ProcessChatCommand(StringView line);
		static void jjConsole(const String& text, bool sendToAll);
		static void jjSpy(const String& text);

		static float get_layerXOffset(std::uint8_t id);
		static float set_layerXOffset(std::uint8_t id, float value);
		static float get_layerYOffset(std::uint8_t id);
		static float set_layerYOffset(std::uint8_t id, float value);
		static std::int32_t get_layerWidth(std::uint8_t id);
		static std::int32_t get_layerRealWidth(std::uint8_t id);
		static std::int32_t get_layerRoundedWidth(std::uint8_t id);
		static std::int32_t get_layerHeight(std::uint8_t id);
		static float get_layerXSpeed(std::uint8_t id);
		static float set_layerXSpeed(std::uint8_t id, float value);
		static float get_layerYSpeed(std::uint8_t id);
		static float set_layerYSpeed(std::uint8_t id, float value);
		static float get_layerXAutoSpeed(std::uint8_t id);
		static float set_layerXAutoSpeed(std::uint8_t id, float value);
		static float get_layerYAutoSpeed(std::uint8_t id);
		static float set_layerYAutoSpeed(std::uint8_t id, float value);
		static bool get_layerHasTiles(std::uint8_t id);
		static bool set_layerHasTiles(std::uint8_t id, bool value);
		static bool get_layerTileHeight(std::uint8_t id);
		static bool set_layerTileHeight(std::uint8_t id, bool value);
		static bool get_layerTileWidth(std::uint8_t id);
		static bool set_layerTileWidth(std::uint8_t id, bool value);
		static bool get_layerLimitVisibleRegion(std::uint8_t id);
		static bool set_layerLimitVisibleRegion(std::uint8_t id, bool value);

		static void setLayerXSpeedSeamlessly(std::uint8_t id, float newspeed, bool newSpeedIsAnAutoSpeed);
		static void setLayerYSpeedSeamlessly(std::uint8_t id, float newspeed, bool newSpeedIsAnAutoSpeed);

		static void jjSpriteModeSetMapping(std::uint8_t index, const CScriptArray& indexMapping, const jjPAL& rgbMapping);
		static void jjSpriteModeSetIndexMapping(std::uint8_t index, const CScriptArray& indexMapping);
		static bool jjSpriteModeIsMappingUsed(std::uint8_t index);
		static std::int32_t jjSpriteModeFirstFreeMapping();
		static CScriptArray* jjSpriteModeGetIndexMapping(std::uint8_t index);
		static jjPAL* jjSpriteModeGetColorMapping(std::uint8_t index);
		static std::uint8_t mlleGetPaletteMappingID(const String& name);
		static jjPAL* mlleGetPalette(const String& name);

		static void jjDrawPixel(float xPixel, float yPixel, std::uint8_t color, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawRectangle(float xPixel, float yPixel, std::int32_t width, std::int32_t height, std::uint8_t color, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawSprite(float xPixel, float yPixel, std::int32_t setID, std::uint8_t animation, std::uint8_t frame, std::int8_t direction, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawSpriteFromCurFrame(float xPixel, float yPixel, std::uint32_t sprite, std::int8_t direction, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawResizedSprite(float xPixel, float yPixel, std::int32_t setID, std::uint8_t animation, std::uint8_t frame, float xScale, float yScale, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawResizedSpriteFromCurFrame(float xPixel, float yPixel, std::uint32_t sprite, float xScale, float yScale, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawRotatedSprite(float xPixel, float yPixel, std::int32_t setID, std::uint8_t animation, std::uint8_t frame, std::int32_t angle, float xScale, float yScale, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawRotatedSpriteFromCurFrame(float xPixel, float yPixel, std::uint32_t sprite, std::int32_t angle, float xScale, float yScale, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawSwingingVineSpriteFromCurFrame(float xPixel, float yPixel, std::uint32_t sprite, std::int32_t length, std::int32_t curvature, spriteType mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawTile(float xPixel, float yPixel, std::uint16_t tile, std::uint32_t tileQuadrant, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawString(float xPixel, float yPixel, const String& text, std::uint32_t size, std::uint32_t mode, std::uint8_t param, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static void jjDrawStringEx(float xPixel, float yPixel, const String& text, std::uint32_t size, const jjTEXTAPPEARANCE& appearance, std::uint8_t param1, spriteType spriteMode, std::uint8_t param2, std::int8_t layerZ, std::uint8_t layerXY, std::int8_t playerID);
		static std::int32_t jjGetStringWidth(const String& text, std::uint32_t size, const jjTEXTAPPEARANCE& style);

		static bool get_jjTriggers(std::uint8_t id);
		static bool set_jjTriggers(std::uint8_t id, bool value);
		static bool jjSwitchTrigger(std::uint8_t id);

		static bool isNumberedASFunctionEnabled(std::uint8_t id);
		static bool setNumberedASFunctionEnabled(std::uint8_t id, bool value);
		static void reenableAllNumberedASFunctions();

		static float getWaterLevel();
		static float getWaterLevel2();
		static float setWaterLevel(float value, bool instant);
		static float get_waterChangeSpeed();
		static float set_waterChangeSpeed(float value);
		static std::int32_t get_waterLayer();
		static std::int32_t set_waterLayer(std::int32_t value);
		static void setWaterGradient(std::uint8_t red1, std::uint8_t green1, std::uint8_t blue1, std::uint8_t red2, std::uint8_t green2, std::uint8_t blue2);
		static void setWaterGradientFromColors(jjPALCOLOR color1, jjPALCOLOR color2);
		static void jjSetDarknessColor(jjPALCOLOR color);
		static void setWaterGradientToTBG();
		static void resetWaterGradient();
		static void triggerRock(std::uint8_t id);
		static void cycleTo(const String& filename, bool warp, bool fast);
		static void jjNxt(bool warp, bool fast);
		static bool jjMusicLoad(const String& filename, bool forceReload, bool temporary);
		static void jjMusicStop();
		static void jjMusicPlay();
		static void jjMusicPause();
		static void jjMusicResume();

		static bool jjSendPacket(const jjSTREAM& packet, std::int32_t toClientID, std::uint32_t toScriptModuleID);

	};
}

#endif