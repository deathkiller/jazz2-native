#pragma once

#if defined(WITH_ANGELSCRIPT) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "PlayerMoveAnalyzer.h"

#include "../../nCine/Base/HashMap.h"
#include "../../nCine/Primitives/Vector2.h"

#include <angelscript_death.h>

#include <Containers/ArrayView.h>
#include <Containers/String.h>

using namespace Death::Containers;
using namespace nCine;

namespace Jazz2::Actors
{
	class Player;
}

namespace Jazz2::Scripting
{
	class LevelScriptLoader;

	namespace Legacy
	{
		class jjPLAYER;
	}

	/**
		@brief Repeats on the server what the level script does to a player on the machine of that player

		Functions like `onPlayer()` run only on the machine the player belongs to, so the server never sees that such a function
		moved it. This runs another copy of the script with its own global variables, as the client of the player does, and
		remembers where the script would move the player, so the anti-cheat can tell a warp of the script from a cheat.

		The copy can't change anything:
		-	Every call of a function of the game goes through @ref OnBeforeCall(), which lets through only the ones that are known
			to have no effect. Changes of the player are only remembered, everything else is skipped.
		-	Variables of objects of the game, which a script writes to directly, are put back at the end of @ref Update(). That
			includes objects it got before and still has a handle of.
		-	If a function of the script runs for too long or fails, the sandbox gives up.

		It runs along the way the client reported, tick by tick, so a place the script waits for isn't missed between two updates.
		It's still only an estimate, as the server doesn't know everything the client does, so a difference from it isn't
		a proof of anything by itself. See also @ref PlayerMoves::CanBeRepeated.
	*/
	class PlayerScriptSandbox
	{
	public:
		/** @brief Creates a sandbox from the compiled code of the main module of the script */
		PlayerScriptSandbox(LevelScriptLoader* loader, std::uint64_t ownerId, ArrayView<const std::uint8_t> bytecode, bool hasUnknownInputs);
		~PlayerScriptSandbox();

		PlayerScriptSandbox(const PlayerScriptSandbox&) = delete;
		PlayerScriptSandbox& operator=(const PlayerScriptSandbox&) = delete;

		/** @brief Returns ID of the client the sandbox belongs to */
		std::uint64_t GetOwnerId() const {
			return _ownerId;
		}
		/** @brief Returns `false` if nothing can be told about the player anymore */
		bool IsRunning() const {
			return !_isFailed;
		}
		/** @brief Returns `true` if the script also uses something the server doesn't know, see @ref PlayerMoves::HasUnknownInputs */
		bool HasUnknownInputs() const {
			return _hasUnknownInputs;
		}
		/** @brief Returns the time of the last move */
		std::uint64_t GetLastMoveMs() const {
			return _lastMoveMs;
		}
		/** @brief Returns `true` if something is waiting for @ref Update() */
		bool HasPendingWork() const {
			return (!_isFailed && (!_isLoaded || !_moves.empty() || !_calls.empty()));
		}

		/**
		 * @brief Adds a move of the player the script should be repeated for
		 *
		 * @param from			Position before the move
		 * @param to			Position after the move
		 * @param clientMs		Time of the client in milliseconds when the move ended
		 * @param lastTick		The last tick the script on the client ran before the move was sent, or -1 if it isn't known
		 * @param isJump		Whether the player didn't get there on its own, so it's not known where it was in the meantime
		 * @param isUnexplained	Whether the script has to explain it, see @ref ExplainsMove()
		 * @param nowMs			Current time in milliseconds
		 */
		void AddMove(Vector2f from, Vector2f to, std::uint64_t clientMs, std::int32_t lastTick, bool isJump, bool isUnexplained, std::uint64_t nowMs);
		/**
		 * @brief Adds a change of keys the player holds
		 *
		 * @param tick			The first tick of the client the script saw them in
		 * @param pressedKeys	Bit mask of @ref PlayerAction
		 *
		 * Has to be called before the move it belongs to is added. What was already added is ignored.
		 */
		void AddKeys(std::int32_t tick, std::uint32_t pressedKeys);
		/** @brief Adds a callback event the player touched */
		void AddCallback(std::uint8_t callbackId, std::uint8_t param);
		/** @brief Adds a packet the script on the server sent to the client */
		void AddPacket(ArrayView<const std::uint8_t> data);
		/** @brief Adds a change of a trigger the client was told about, the script sees every one of them for at least one tick */
		void AddTrigger(std::uint8_t triggerId, bool state);
		/** @brief Returns `false` until @ref SetTriggers() is called */
		bool HasTriggers() const {
			return _hasTriggers;
		}
		/** @brief Sets all triggers as the client has them when its script starts, a bit for each */
		void SetTriggers(std::uint32_t triggers);
		/** @brief Repeats the script for everything that was added, must not be called while any script runs */
		void Update(Actors::Player* player, std::uint64_t nowMs);
		/** @brief Gives up */
		void Fail(StringView reason);

		/**
		 * @brief Returns `true` if the script could be the cause of a move
		 *
		 * @param from			Position before the move
		 * @param to			Position after the move
		 * @param distance		How far from the exact place it still counts
		 * @param excess		How much longer the move is than the player can make on its own, negative if only a part of it is known
		 * @param timeMs		Time when the move was reported
		 */
		bool ExplainsMove(Vector2f from, Vector2f to, float distance, float excess, std::uint64_t timeMs);
		/** @brief Returns `true` if the script let the player pass through walls or changed them around @p timeMs */
		bool ExplainsWalls(std::uint64_t timeMs) const;

		/** @brief Sets the context up, so everything it runs belongs to the sandbox */
		void Attach(asIScriptContext* ctx);
		/** @brief Reverts @ref Attach() */
		static void Detach(asIScriptContext* ctx);

	private:
		enum class CallAction : std::uint8_t;
		enum class PlayerFunction : std::uint8_t;

		// What to do with a function of the game, decided only once
		struct CallInfo
		{
			CallAction Action;
			PlayerFunction Function;
			PlayerMoveFlags Flags;
			// Type of the returned object if it's protected, see ProtectObject()
			asITypeInfo* ProtectedType;
			// The same for any other object of the game, which is protected only if it belongs to one in a global variable
			asITypeInfo* PartType;
			bool ReturnsHandle;
			bool ReturnsReference;
			bool ReturnsOwnType;
			bool ReturnsParameter;
			// Position of the last parameter among the arguments if it's a reference that can be returned, or -1
			std::int8_t ReturnedReference;
			bool ReturnsBool;
			// It only reads something
			bool IsGetter;
		};

		struct Move
		{
			Vector2f From, To;
			float Ticks;
			// Number of the last tick on the client, or -1
			std::int32_t LastTick;
			bool IsJump;
			bool IsUnexplained;
		};

		struct KeyChange
		{
			std::int32_t Tick;
			std::uint32_t PressedKeys;
		};

		// A call of the script that doesn't depend on ticks
		struct Call
		{
			std::int32_t CallbackId;
			std::uint8_t Param;
			SmallVector<std::uint8_t, 0> Packet;
		};

		// Where the script moved the player at once, the same places one after another are together
		struct ExpectedMove
		{
			Vector2f From, To;
			// All targets of the warp are meant, or -1
			std::int32_t WarpId;
			std::uint64_t FirstMs, LastMs;
			// How many times the script did it, and how many moves of the client it already explained
			std::uint32_t Count, Used;
		};

		struct ExpectedDistance
		{
			float Distance;
			std::uint64_t TimeMs;
		};

		// Primitive variables next to each other
		struct ProtectedField
		{
			std::int32_t Offset;
			std::int32_t Size;
		};

		// What values of a type can keep, see ProtectKeptObjects()
		enum class KeptKind : std::uint8_t {
			Nothing,
			GameObject,
			ScriptObject,
			Function,
			Array,
			Dictionary,
			DictionaryValue,
			Reference
		};

		struct KeptType
		{
			asITypeInfo* Type;
			KeptKind Kind;
		};

		struct ProtectedMemory
		{
			void* Object;
			asITypeInfo* Type;
			std::uint32_t FirstByte;
		};

		LevelScriptLoader* _loader;
		asIScriptModule* _module;
		asIScriptContext* _context;
		std::uint64_t _ownerId;
		std::uint64_t _lastMoveMs;
		std::uint64_t _lastClientMs;
		std::uint64_t _nowMs;
		bool _hasUnknownInputs;
		bool _isFailed;
		bool _isLoaded;

		asIScriptFunction* _onMain;
		asIScriptFunction* _onPlayer;
		asIScriptFunction* _onPlayerInput;

		SmallVector<Move, 0> _moves;
		float _pendingTicks;
		std::int32_t _lastClientTick;
		std::uint64_t _firstClientMs;
		float _tickReserve;
		// Ticks that fit in the time on the server and weren't run yet
		float _allowedTicks;
		// Ticks the client ran without any move, see CatchUp()
		std::int32_t _missedTick, _missedTickEnd;
		float _catchUpMs;
		SmallVector<KeyChange, 0> _keyChanges;
		// Keys in the current tick, the script can change them until the next one
		std::uint32_t _pressedKeys;
		SmallVector<Call, 0> _calls;
		// Triggers of the client, the script changes only its own ones
		std::uint32_t _triggers;
		bool _hasTriggers;
		SmallVector<std::pair<std::uint8_t, bool>, 0> _triggerChanges;

		// The player as the script sees it in the current tick
		Actors::Player* _actor;
		Legacy::jjPLAYER* _player;
		Vector2f _pos;
		Vector2f _speed;
		bool _hasSpeed[2];
		// Pixels per tick in the last move the player made on its own
		Vector2f _lastSpeed;
		// A move of the client the script may still make here, until then the player is for it where it was before, see RunPending()
		Vector2f _awaitedMove;
		std::uint64_t _awaitedMoveUntilMs;
		bool _hasMoved;
		bool _isNoclip;
		std::uint64_t _wallsUntilMs;
		std::uint64_t _anywhereUntilMs;

		std::uint32_t _timerState;
		std::int32_t _timerTicks;
		asIScriptFunction* _timerCallback;
		bool _timerPersists;

		SmallVector<ExpectedMove, 0> _expectedMoves;
		SmallVector<ExpectedDistance, 0> _expectedDistances;
		// Distance no step of the script explained, it's forgiven over time
		float _unexplainedDistance;
		std::uint64_t _unexplainedMs;

		SmallVector<CallInfo, 0> _callInfos;
		// Index to `_callInfos` plus one by ID of the function, zero if it wasn't called yet
		SmallVector<std::uint16_t, 0> _callInfoById;
		asITypeInfo* _playerType;
		HashMap<asITypeInfo*, SmallVector<ProtectedField, 0>> _protectedFields;
		SmallVector<ProtectedMemory, 0> _protectedMemory;
		HashMap<void*, bool> _protectedObjects;
		SmallVector<std::uint8_t, 0> _protectedBytes;
		// Global variables of the game and objects among them
		SmallVector<std::pair<void*, std::int32_t>, 0> _globalVariables;
		SmallVector<const void*, 0> _globalObjects;
		// Global variables of the script that can keep a handle of an object of the game, and types that can
		SmallVector<asUINT, 0> _keepingVariables;
		HashMap<asITypeInfo*, bool> _keepingTypes;
		HashMap<std::int32_t, KeptType> _keptTypes;
		// Used only by ProtectKeptObjects(), values it still has to go through with their type IDs
		SmallVector<std::pair<const void*, std::int32_t>, 0> _keptValues;
		HashMap<const void*, bool> _visitedObjects;
		std::uint32_t _executedLines;

		void Load();
		/** @brief Remembers everything the script could change, has to be reverted by @ref RestoreProtected() */
		void ProtectAll();
		/** @brief Runs everything that was added */
		void RunPending(std::int32_t currentTick);
		void RunTick(Vector2f pos, std::uint32_t pressedKeys);
		void ApplyTriggerChanges();
		/** @brief Runs what the script of the client did without any move, a part of it in each frame, returns `true` once it's done */
		bool CatchUp();
		void RunCall(const Call& call);
		void RunTimer();
		/** @brief Runs a function with the player as its first parameter if it has any, and optionally with a `bool` or an integer */
		void RunWithPlayer(asIScriptFunction* func, std::uint8_t param = 0);
		template<typename F>
		void Run(asIScriptFunction* func, F&& setParameters);

		std::uint32_t GetPressedKeys(std::int32_t tick) const;
		/** @brief Returns `true` if the script already moved the player there a while ago */
		bool IsExpected(Vector2f to) const;
		void SetTimerCallback(asIScriptFunction* func);
		void SetPosition(Vector2f pos, std::int32_t warpId = -1);
		const CallInfo& GetCallInfo(asIScriptFunction* func);
		const SmallVectorImpl<ProtectedField>& GetProtectedFields(asITypeInfo* type);
		void AddProtectedFields(asITypeInfo* type, std::int32_t offset, SmallVectorImpl<ProtectedField>& fields) const;
		void CollectGlobalVariables();
		bool IsGlobalObject(const void* object) const;
		void ProtectObject(void* object, asITypeInfo* type);
		/** @brief Returns `true` if a value of the type can keep a handle of an object of the game */
		bool CanKeepObjects(std::int32_t typeId);
		KeptType GetKeptType(std::int32_t typeId);
		/** @brief Protects objects the script got in one of its previous runs, it can write to them without any call */
		void ProtectKeptObjects();
		void ProtectGlobalVariables();
		void RestoreProtected();

		asESystemCallAction OnBeforeCall(asSSystemCall* call);
		void OnAfterCall(const asSSystemCall* call);
		bool CallPlayerFunction(PlayerFunction function, asSSystemCall* call);

		static asESystemCallAction BeforeCallback(asIScriptContext* ctx, asSSystemCall* call, void* param);
		static void AfterCallback(asIScriptContext* ctx, const asSSystemCall* call, void* param);
		static void LineCallback(asIScriptContext* ctx, void* param);
	};
}

#endif
