#if defined(WITH_ANGELSCRIPT)

#include "PlayerScriptSandbox.h"
#include "LevelScriptLoader.h"
#include "RegisterArray.h"
#include "RegisterDictionary.h"
#include "RegisterRef.h"
#include "../LevelHandler.h"
#include "../PlayerAction.h"
#include "../Actors/Player.h"
#include "../Events/EventMap.h"
#include "../Tiles/TileMap.h"
#include "../Tiles/TileSet.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include <Containers/StringConcatenable.h>
#include <IO/MemoryStream.h>

using namespace Death::Containers::Literals;
using namespace Death::IO;

namespace Jazz2::Scripting
{
	// What happens to a call of a function of the game
	enum class PlayerScriptSandbox::CallAction : std::uint8_t
	{
		Run,			// It has no effect on anything outside of the script
		Skip,
		Player			// See PlayerFunction
	};

	// Functions the sandbox does in its own way
	enum class PlayerScriptSandbox::PlayerFunction : std::uint8_t
	{
		None,
		GetPlayer, GetPlayerCount, GetLocalPlayerID,
		GetXPos, SetXPos, GetYPos, SetYPos, GetXSpeed, SetXSpeed, GetYSpeed, SetYSpeed, GetTile,
		OffsetPosition, WarpToTile, WarpToID,
		GetNoclip, SetNoclip, Force, TestForCoins, TestForGems,
		TimerStart, TimerPause, TimerResume, TimerStop, GetTimerState, GetTimerTime, SetTimerTime, GetTimerPersists, SetTimerPersists,
		TimerFunction,
		GetTrigger, SetTrigger, SwitchTrigger,
		// One for each key, in the same order as in KeyActions
		GetKey, SetKey = GetKey + 8, KeyEnd = SetKey + 8
	};

	namespace
	{
		// Ticks of the script in a millisecond
		constexpr float TicksPerMs = 70.0f / 1000.0f;
		// Ticks that can wait for Update(), the client was gone for too long if there is more of them
		constexpr float MaxPendingTicks = 1400.0f;
		constexpr float MaxTicksOfMove = 700.0f;
		constexpr std::size_t MaxPendingCalls = 64;
		constexpr std::size_t MaxTriggerChanges = 64;
		// Lines a single function can execute, a script doing more would be too slow for the game too
		constexpr std::uint32_t MaxExecutedLines = 200000;
		// The client can be ahead of the server or behind it, and a warp starts with an animation
		constexpr std::uint64_t ExpectedBeforeMs = 5000;
		constexpr std::uint64_t ExpectedAfterMs = 1500;
		constexpr std::uint64_t ExpectedSameMs = 700;
		// Shorter moves are only added together, several of them can be in a single update
		constexpr float MinExpectedMove = 64.0f;
		constexpr float MaxExpectedStep = 256.0f;
		constexpr std::uint64_t ExpectedStepsBeforeMs = 2000;
		constexpr std::size_t MaxExpectedMoves = 256;
		constexpr std::uint64_t ExpectedDistanceStepMs = 100;
		constexpr float ForgivenDistancePerMs = 0.05f;
		// The player can be still in the wall for a while
		constexpr std::uint64_t NoclipEndMs = 3000;

		// The number of ticks the client reports doesn't have to match the time exactly, but it can't be ahead all the time,
		// otherwise the client could choose when the script does something
		constexpr float MaxTickReserve = 70.0f;
		// The client catches up with what it missed while the level was being loaded
		constexpr float FirstTickReserve = 700.0f;
		constexpr std::uint64_t FirstTicksMs = 10000;
		constexpr float MaxTickRate = 1.05f;
		constexpr std::int32_t MaxClientTick = 1 << 30;
		constexpr std::size_t MaxKeyChanges = 256;
		// See CatchUp()
		constexpr std::int32_t MaxMissedTicks = 42000;
		constexpr float MaxCatchUpFrameMs = 3.0f;
		constexpr float MaxCatchUpMs = 1000.0f;

		struct KeyAction
		{
			StringView Name;
			PlayerAction Action;
		};

		constexpr KeyAction KeyActions[] = {
			{ "keyLeft"_s, PlayerAction::Left }, { "keyRight"_s, PlayerAction::Right }, { "keyUp"_s, PlayerAction::Up },
			{ "keyDown"_s, PlayerAction::Down }, { "keyFire"_s, PlayerAction::Fire }, { "keySelect"_s, PlayerAction::ChangeWeapon },
			{ "keyJump"_s, PlayerAction::Jump }, { "keyRun"_s, PlayerAction::Run }
		};

		struct PlayerFunctionName
		{
			StringView Name;
			std::uint8_t Function;
		};

		// Objects of the game, everything else a script works with is its own
		constexpr StringView GameTypes[] = {
			"jjPLAYER"_s, "jjOBJ"_s, "jjWEAPON"_s, "jjCHARACTER"_s, "jjTILE"_s, "jjCONTROLPOINT"_s, "jjCANVAS"_s, "jjPLAYERDRAW"_s,
			"jjBEHAVIOR"_s, "jjANIMATION"_s, "jjANIMFRAME"_s, "jjANIMSET"_s
		};
		// Also jjLAYERWAVE or jjPARTICLEPIXEL
		constexpr StringView GameTypePrefixes[] = { "jjLAYER"_s, "jjPARTICLE"_s };

		// Global functions without an effect, besides `get_*()`
		constexpr StringView HarmlessFunctions[] = {
			"jjSin"_s, "jjCos"_s, "jjRandom"_s, "jjUnixTimeSec"_s, "jjUnixTimeMs"_s, "jjRegexIsValid"_s, "jjRegexMatch"_s, "jjRegexSearch"_s,
			"jjRegexReplace"_s, "jjGetStringWidth"_s, "jjGetFadeColors"_s, "jjLayerOrderGet"_s, "jjGetStaticTile"_s, "jjTileGet"_s,
			"jjMaskedPixel"_s, "jjMaskedHLine"_s, "jjMaskedVLine"_s, "jjMaskedTopVLine"_s, "GetLayer"_s, "jjEventGet"_s, "jjParameterGet"_s,
			"jjSpriteModeIsMappingUsed"_s, "jjSpriteModeFirstFreeMapping"_s, "jjSpriteModeGetIndexMapping"_s, "jjSpriteModeGetColorMapping"_s, "GetPaletteMappingID"_s, "GetPalette"_s,
			"jjLayersFromLevel"_s, "jjSampleIsLoaded"_s, "jjGetModOrder"_s, "jjGetModRow"_s, "jjGetModTempo"_s, "jjGetModSpeed"_s, "jjZlibCompress"_s,
			"jjZlibUncompress"_s, "jjCRC32"_s, "cos"_s, "sin"_s, "tan"_s, "acos"_s, "asin"_s, "atan"_s, "atan2"_s, "cosh"_s, "sinh"_s,
			"tanh"_s, "log"_s, "log10"_s, "pow"_s, "sqrt"_s, "ceil"_s, "abs"_s, "floor"_s, "fraction"_s, "closeTo"_s, "fpFromIEEE"_s,
			"fpToIEEE"_s, "Random"_s, "formatInt"_s, "formatUInt"_s, "formatFloat"_s, "parseInt"_s, "parseUInt"_s, "parseFloat"_s, "format"_s, "join"_s,
			"scriptTypeId"_s
		};
		// Methods of objects of the script with an effect outside of it, even if they are constant
		constexpr StringView EffectiveMethods[] = {
			"save"_s, "apply"_s, "makeTexture"_s, "load"_s, "fireBullet"_s, "particlePixelExplosion"_s, "grantPickup"_s, "draw"_s
		};

		template<std::size_t size>
		bool Contains(const StringView (&list)[size], StringView value)
		{
			for (StringView item : list) {
				if (item == value) {
					return true;
				}
			}
			return false;
		}

		bool IsGameType(StringView name)
		{
			for (StringView prefix : GameTypePrefixes) {
				if (name.hasPrefix(prefix)) {
					return true;
				}
			}
			return Contains(GameTypes, name);
		}

		float GetFloat(const asDWORD* args)
		{
			float value;
			std::memcpy(&value, args, sizeof(value));
			return value;
		}

		asQWORD FromFloat(float value)
		{
			asQWORD result = 0;
			std::memcpy(&result, &value, sizeof(value));
#if defined(DEATH_TARGET_BIG_ENDIAN)
			// The virtual machine expects a value of 32 bits in the higher part as a native function returns it
			result = asQWORD(std::uint32_t(result >> 32));
#endif
			return result;
		}

		class ReadStream : public asIBinaryStream
		{
		public:
			explicit ReadStream(ArrayView<const std::uint8_t> data)
				: _data(data), _position(0) {}

			int Read(void* ptr, asUINT size) override {
				if (size > _data.size() - _position) {
					return -1;
				}
				std::memcpy(ptr, _data.data() + _position, size);
				_position += size;
				return 0;
			}

			int Write(const void* ptr, asUINT size) override {
				return -1;
			}

		private:
			ArrayView<const std::uint8_t> _data;
			std::size_t _position;
		};
	}

	PlayerScriptSandbox::PlayerScriptSandbox(LevelScriptLoader* loader, std::uint64_t ownerId, ArrayView<const std::uint8_t> bytecode, bool hasUnknownInputs)
		: _loader(loader), _module(nullptr), _context(nullptr), _ownerId(ownerId), _lastMoveMs(0), _lastClientMs(0), _nowMs(0), _hasUnknownInputs(hasUnknownInputs),
			_isFailed(false), _isLoaded(false), _onMain(nullptr), _onPlayer(nullptr), _onPlayerInput(nullptr), _pendingTicks(0.0f),
			_lastClientTick(-1), _firstClientMs(0), _tickReserve(FirstTickReserve), _allowedTicks(FirstTickReserve), _missedTick(0), _missedTickEnd(0),
			_catchUpMs(0.0f), _pressedKeys(0), _triggers(0), _hasTriggers(false), _actor(nullptr), _player(nullptr), _hasSpeed{}, _awaitedMoveUntilMs(0),
			_hasMoved(false), _isNoclip(false), _wallsUntilMs(0), _anywhereUntilMs(0), _timerState(0), _timerTicks(0),
			_timerCallback(nullptr), _timerPersists(false), _unexplainedDistance(0.0f), _unexplainedMs(0), _playerType(nullptr), _executedLines(0)
	{
		asIScriptEngine* engine = loader->GetEngine();
		char name[48];
		std::size_t length = formatInto(name, "Sandbox{}", ownerId);
		name[length] = '\0';

		_module = engine->GetModule(name, asGM_ALWAYS_CREATE);
		ReadStream stream(bytecode);
		if (_module == nullptr || _module->LoadByteCode(&stream) < 0) {
			Fail("cannot be loaded"_s);
			return;
		}
		// Destructors run also outside of the sandbox, whenever the garbage is collected
		for (asUINT i = 0; i < _module->GetObjectTypeCount(); i++) {
			asITypeInfo* type = _module->GetObjectTypeByIndex(i);
			for (asUINT j = 0; j < type->GetBehaviourCount(); j++) {
				asEBehaviours behaviour;
				type->GetBehaviourByIndex(j, &behaviour);
				if (behaviour == asBEHAVE_DESTRUCT) {
					Fail("a class has a destructor"_s);
					return;
				}
			}
		}

		_playerType = engine->GetTypeInfoByName("jjPLAYER");
		_context = engine->CreateContext();
		_onMain = _module->GetFunctionByDecl("void onMain()");
		_onPlayer = _module->GetFunctionByDecl("void onPlayer()");
		if (_onPlayer == nullptr) {
			_onPlayer = _module->GetFunctionByDecl("void onPlayer(jjPLAYER@)");
		}
		_onPlayerInput = _module->GetFunctionByDecl("void onPlayerInput(jjPLAYER@)");
		CollectGlobalVariables();
		for (asUINT i = 0; i < _module->GetGlobalVarCount(); i++) {
			int typeId = 0;
			if (_module->GetGlobalVar(i, nullptr, nullptr, &typeId) >= 0 && CanKeepObjects(typeId)) {
				_keepingVariables.push_back(i);
			}
		}
	}

	PlayerScriptSandbox::~PlayerScriptSandbox()
	{
		SetTimerCallback(nullptr);
		if (_context != nullptr) {
			_context->Release();
		}
		if (_module != nullptr) {
			_module->Discard();
		}
	}

	void PlayerScriptSandbox::Fail(StringView reason)
	{
		if (!_isFailed) {
			_isFailed = true;
			_moves.clear();
			_calls.clear();
			LOGW("[AC] Level script cannot be repeated for a player, {}", reason);
		}
	}

	void PlayerScriptSandbox::AddMove(Vector2f from, Vector2f to, std::uint64_t clientMs, std::int32_t lastTick, bool isJump, bool isUnexplained, std::uint64_t nowMs)
	{
		// The client says how many ticks there were, but it can't be more than what fits in the time on the server
		if (_lastMoveMs != 0 && nowMs > _lastMoveMs) {
			float elapsedTicks = float(nowMs - _lastMoveMs) * TicksPerMs * MaxTickRate;
			// Longer only after a pause without any move, the time of the script would stay behind the client then
			_allowedTicks = std::min(_allowedTicks + elapsedTicks, std::max(elapsedTicks, MaxPendingTicks));
		}
		_lastMoveMs = nowMs;
		// Some moves aren't here at all, e.g., of a dead player, but the script on the client runs even then
		float ticks = (_lastClientMs != 0 && clientMs > _lastClientMs ? float(clientMs - _lastClientMs) * TicksPerMs : 0.0f);
		_lastClientMs = clientMs;
		if (lastTick < 0 || lastTick > MaxClientTick) {
			lastTick = -1;
		} else {
			if (_lastClientTick >= 0) {
				float maxTicks = ticks * MaxTickRate + _tickReserve;
				float reportedTicks = float(lastTick - _lastClientTick);
				// It can't go back, and what is too far ahead has to wait
				ticks = std::floor(std::clamp(reportedTicks, 0.0f, std::min(maxTicks, _allowedTicks)));
				_tickReserve = maxTicks - ticks;
				if (clientMs - _firstClientMs > FirstTicksMs) {
					_tickReserve = std::min(_tickReserve, MaxTickReserve);
				}
				lastTick = _lastClientTick + std::int32_t(std::min(ticks, float(MaxClientTick)));
			} else {
				ticks = 1.0f;
				_firstClientMs = clientMs;
				auto start = _loader->_sandboxStarts.find(_ownerId);
				if (start != _loader->_sandboxStarts.end() && nowMs >= start->second.TimeMs) {
					// Not more than what fits in the time either, the client could choose when its script does something
					float maxTicks = float(nowMs - start->second.TimeMs) * TicksPerMs * MaxTickRate + FirstTickReserve;
					_missedTick = std::max(start->second.Tick, lastTick - std::int32_t(std::min(maxTicks, float(MaxMissedTicks))));
					_missedTickEnd = lastTick;
				}
			}
			_lastClientTick = lastTick;
		}
		if (ticks > MaxTicksOfMove && lastTick >= 0 && _moves.empty() && _missedTick >= _missedTickEnd) {
			_missedTick = lastTick - std::int32_t(std::min(ticks, float(MaxMissedTicks))) + 1;
			_missedTickEnd = lastTick - std::int32_t(MaxTicksOfMove) + 1;
			_catchUpMs = 0.0f;
		}
		ticks = std::min(std::min(ticks, MaxTicksOfMove), _allowedTicks);
		if (_isFailed || ticks <= 0.0f || _pendingTicks + ticks > MaxPendingTicks) {
			return;
		}
		_allowedTicks -= ticks;
		_pendingTicks += ticks;
		_moves.push_back({ from, to, ticks, lastTick, isJump, isUnexplained });
	}

	void PlayerScriptSandbox::AddKeys(std::int32_t tick, std::uint32_t pressedKeys)
	{
		if (_isFailed || tick < 0 || tick > MaxClientTick || (!_keyChanges.empty() && _keyChanges.back().Tick > tick)) {
			return;
		}
		if (!_keyChanges.empty() && _keyChanges.back().Tick == tick) {
			// It changed again before the tick
			_keyChanges.back().PressedKeys = pressedKeys;
			return;
		}
		if (_keyChanges.size() >= MaxKeyChanges) {
			_keyChanges.erase(_keyChanges.begin());
		}
		_keyChanges.push_back({ tick, pressedKeys });
	}

	void PlayerScriptSandbox::AddCallback(std::uint8_t callbackId, std::uint8_t param)
	{
		if (!_isFailed && _calls.size() < MaxPendingCalls) {
			_calls.push_back({ callbackId, param, {} });
		}
	}

	void PlayerScriptSandbox::AddPacket(ArrayView<const std::uint8_t> data)
	{
		if (!_isFailed && _calls.size() < MaxPendingCalls) {
			Call& call = _calls.emplace_back();
			call.CallbackId = -1;
			call.Param = 0;
			call.Packet.append(data.begin(), data.end());
		}
	}

	void PlayerScriptSandbox::AddTrigger(std::uint8_t triggerId, bool state)
	{
		if (_isFailed || !_hasTriggers || triggerId >= Tiles::TileMap::TriggerCount) {
			return;
		}
		if (_triggerChanges.size() >= MaxTriggerChanges) {
			// No tick for a long time, e.g., of a dead player
			_triggerChanges.erase(_triggerChanges.begin());
		}
		_triggerChanges.push_back({ triggerId, state });
	}

	void PlayerScriptSandbox::SetTriggers(std::uint32_t triggers)
	{
		_triggers = triggers;
		_hasTriggers = true;
		_triggerChanges.clear();
	}

	void PlayerScriptSandbox::Update(Actors::Player* player, std::uint64_t nowMs)
	{
		if (_isFailed) {
			return;
		}

		// The script sees itself on the machine of the player
		_actor = player;
		_player = _loader->GetPlayerBackingStore(player);
		_pos = player->GetPos();
		_nowMs = nowMs;
		PlayerScriptSandbox* previousSandbox = _loader->_activeSandbox;
		_loader->_activeSandbox = this;
		std::int32_t currentTick = _loader->_onLevelUpdateLastFrame;
		std::int32_t scriptTick = _loader->_scriptTick;
		// Nothing else runs until the end, so it's enough to do it once for all ticks
		ProtectAll();

		if (!_isLoaded) {
			_isLoaded = true;
			_loader->_scriptTick = 0;
			Load();
		}
		if (CatchUp()) {
			RunPending(currentTick);
		}
		RestoreProtected();
		_loader->_scriptTick = scriptTick;
		_loader->_activeSandbox = previousSandbox;
		_player = nullptr;
		_actor = nullptr;
	}

	void PlayerScriptSandbox::RunPending(std::int32_t currentTick)
	{
		if (_lastClientTick >= 0) {
			// The callbacks have the time of the client too
			_loader->_scriptTick = _lastClientTick;
		}
		for (const Call& call : _calls) {
			if (_isFailed) {
				break;
			}
			RunCall(call);
		}
		_calls.clear();

		float ticksLeft = _pendingTicks;
		float carriedTicks = 0.0f;
		for (const Move& move : _moves) {
			if (_isFailed) {
				break;
			}
			Vector2f speed = (move.To - move.From) / move.Ticks;
			if (move.IsJump) {
				speed = _lastSpeed;
			} else {
				_lastSpeed = speed;
			}
			if (move.LastTick >= 0) {
				std::int32_t count = std::int32_t(move.Ticks);
				for (std::int32_t i = 1; i <= count && !_isFailed; i++) {
					_loader->_scriptTick = move.LastTick - count + i;
					RunTick(move.From + speed * float(i), GetPressedKeys(_loader->_scriptTick));
				}
			} else {
				// The rest of the previous move is a part of the first tick
				float position = 1.0f - carriedTicks;
				for (; position <= move.Ticks && !_isFailed; position += 1.0f) {
					_loader->_scriptTick = currentTick - std::int32_t(ticksLeft - position);
					RunTick(move.From + speed * position, GetPressedKeys(_loader->_scriptTick));
				}
				carriedTicks = move.Ticks - (position - 1.0f);
			}
			ticksLeft -= move.Ticks;
			if (move.IsUnexplained && !IsExpected(move.To)) {
				// What the script waits for can get here a few ticks later than to the client. It wouldn't move the player anywhere
				// then, because the player is already there.
				_awaitedMove = move.From - move.To;
				_awaitedMoveUntilMs = _nowMs + ExpectedAfterMs;
			}
		}
		_moves.clear();
		// Less than one tick is left
		_pendingTicks = 0.0f;
	}

	bool PlayerScriptSandbox::ExplainsMove(Vector2f from, Vector2f to, float distance, float excess, std::uint64_t timeMs)
	{
		auto isInTime = [timeMs](std::uint64_t firstMs, std::uint64_t lastMs, std::uint64_t beforeMs, std::uint64_t afterMs = ExpectedAfterMs) {
			return (firstMs <= timeMs + afterMs && lastMs + beforeMs >= timeMs);
		};

		if (timeMs <= _anywhereUntilMs) {
			return true;
		}
		Vector2f diff = to - from;
		float maxSqrDistance = distance * distance;
		for (ExpectedMove& move : _expectedMoves) {
			if (!isInTime(move.FirstMs, move.LastMs, ExpectedBeforeMs)) {
				continue;
			}
			// The place may depend on something that isn't known, but not when it happens
			if (_hasUnknownInputs || (to - move.To).SqrLength() <= maxSqrDistance) {
				return true;
			}
			// The same distance from another place or to the other side, but not again and again
			Vector2f moveDiff = move.To - move.From;
			bool isSame = ((diff - moveDiff).SqrLength() <= maxSqrDistance || (diff - Vector2f(-moveDiff.X, moveDiff.Y)).SqrLength() <= maxSqrDistance);
			// If it happened at the same time, only the state of the script can be different, for example the order of targets
			if ((isSame || isInTime(move.FirstMs - std::min(move.FirstMs, ExpectedSameMs), move.LastMs, ExpectedSameMs, 0)) && move.Used <= move.Count) {
				move.Used++;
				return true;
			}
			if (move.WarpId >= 0 && _loader->_levelHandler->EventMap()->IsNearWarpTarget(std::uint32_t(move.WarpId), to, distance)) {
				return true;
			}
		}

		// Every step explains only as much as the script really moved the player, otherwise a script that moves it a little
		// would be an excuse for any speed
		if (excess < 0.0f) {
			excess = std::max(diff.Length() - distance, 0.0f);
		}
		bool hasSteps = false;
		for (ExpectedDistance& step : _expectedDistances) {
			if (isInTime(step.TimeMs, step.TimeMs, ExpectedStepsBeforeMs)) {
				hasSteps = true;
				float used = std::min(step.Distance, excess);
				step.Distance -= used;
				excess -= used;
			}
		}
		if (!hasSteps) {
			return false;
		}
		if (timeMs > _unexplainedMs) {
			_unexplainedDistance = std::max(_unexplainedDistance - (timeMs - _unexplainedMs) * ForgivenDistancePerMs, 0.0f);
			_unexplainedMs = timeMs;
		}
		// It isn't remembered for longer than for a few violations
		_unexplainedDistance = std::min(_unexplainedDistance + excess, distance * 4.0f);
		return (_unexplainedDistance <= distance);
	}

	bool PlayerScriptSandbox::ExplainsWalls(std::uint64_t timeMs) const
	{
		return (_isNoclip || timeMs <= _wallsUntilMs || timeMs <= _anywhereUntilMs);
	}

	void PlayerScriptSandbox::Attach(asIScriptContext* ctx)
	{
		asSetSystemCallHook(ctx, BeforeCallback, AfterCallback, this);
		ctx->SetLineCallback(asFUNCTION(LineCallback), this, asCALL_CDECL);
	}

	void PlayerScriptSandbox::Detach(asIScriptContext* ctx)
	{
		asSetSystemCallHook(ctx, nullptr, nullptr, nullptr);
		ctx->ClearLineCallback();
	}

	void PlayerScriptSandbox::Load()
	{
		_executedLines = 0;
		Attach(_context);
		// A variable whose initializer fails is left at its default, as in LevelScriptLoader::OnLevelLoad()
		if (_module->ResetGlobalVars(_context) < 0) {
			Fail("its variables cannot be initialized"_s);
		}
		_context->Unprepare();

		for (const char* name : { "onLevelLoad", "onLevelBegin" }) {
			char decl[32];
			std::size_t length = formatInto(decl, "void {}()", name);
			decl[length] = '\0';
			RunWithPlayer(_module->GetFunctionByDecl(decl));
		}
	}

	void PlayerScriptSandbox::ProtectAll()
	{
		ProtectGlobalVariables();
		ProtectObject(_player, _playerType);
		ProtectKeptObjects();
		_player->isLocal = true;
		_loader->isServer = false;
	}

	bool PlayerScriptSandbox::CatchUp()
	{
		if (_missedTick >= _missedTickEnd) {
			return true;
		}

		// The script of a client runs also while the player is dead or spectates, but it's not known where the player is and what it does
		TimeStamp start = TimeStamp::Now();
		bool isDone = true;
		if (!_moves.empty()) {
			_pos = _moves[0].From;
		}
		for (; _missedTick < _missedTickEnd && !_isFailed; _missedTick++) {
			if ((_missedTick & 0x0F) == 0) {
				float elapsedMs = start.GetMillisecondsSince();
				if (_catchUpMs + elapsedMs > MaxCatchUpMs) {
					// It would take too long, so it goes on without the rest
					_missedTick = _missedTickEnd;
					break;
				}
				if (_loader->_sandboxCatchUpMs + elapsedMs > MaxCatchUpFrameMs) {
					isDone = false;
					break;
				}
			}
			_loader->_scriptTick = _missedTick;
			bool areKeysKnown = (!_keyChanges.empty() && _keyChanges[0].Tick <= _missedTick);
			RunTick(_pos, areKeysKnown ? GetPressedKeys(_missedTick) : 0);
		}
		float elapsedMs = start.GetMillisecondsSince();
		_catchUpMs += elapsedMs;
		_loader->_sandboxCatchUpMs += elapsedMs;
		return isDone;
	}

	std::uint32_t PlayerScriptSandbox::GetPressedKeys(std::int32_t tick) const
	{
		for (std::size_t i = _keyChanges.size(); i > 0; i--) {
			if (_keyChanges[i - 1].Tick <= tick) {
				return _keyChanges[i - 1].PressedKeys;
			}
		}

		std::uint32_t pressedKeys = 0;
		for (const KeyAction& key : KeyActions) {
			if (_loader->_levelHandler->PlayerActionPressed(_actor, key.Action)) {
				pressedKeys |= (1u << std::int32_t(key.Action));
			}
		}
		return pressedKeys;
	}

	void PlayerScriptSandbox::ApplyTriggerChanges()
	{
		std::uint32_t changed = 0;
		std::size_t count = 0;
		for (std::pair<std::uint8_t, bool> change : _triggerChanges) {
			std::uint32_t mask = (1u << change.first);
			if ((changed & mask) != 0) {
				// The next one has to wait until the script sees this one
				_triggerChanges[count++] = change;
				continue;
			}
			changed |= mask;
			_triggers = (change.second ? (_triggers | mask) : (_triggers & ~mask));
		}
		_triggerChanges.resize(count);
	}

	void PlayerScriptSandbox::RunTick(Vector2f pos, std::uint32_t pressedKeys)
	{
		if (!_triggerChanges.empty()) {
			ApplyTriggerChanges();
		}
		if (_nowMs > _awaitedMoveUntilMs) {
			_awaitedMove = {};
		}
		_pos = pos + _awaitedMove;
		_hasMoved = false;
		_pressedKeys = pressedKeys;
		_hasSpeed[0] = _hasSpeed[1] = false;
		RunWithPlayer(_onPlayerInput);
		RunWithPlayer(_onPlayer);
		RunWithPlayer(_onMain);
		RunTimer();
		if (_hasMoved) {
			_awaitedMove = {};
		}
	}

	void PlayerScriptSandbox::RunTimer()
	{
		if (_timerState != 1 || --_timerTicks > 0) {
			return;
		}
		_timerState = 0;
		RunWithPlayer(_timerCallback != nullptr ? _timerCallback : _module->GetFunctionByName("onPlayerTimerEnd"));
	}

	void PlayerScriptSandbox::RunCall(const Call& call)
	{
		if (call.CallbackId >= 0) {
			char name[32];
			std::size_t length = formatInto(name, "onFunction{}", call.CallbackId);
			name[length] = '\0';
			RunWithPlayer(_module->GetFunctionByName(name), call.Param);
			return;
		}

		asIScriptFunction* func = _module->GetFunctionByDecl("void onReceive(jjSTREAM &in, int)");
		if (func != nullptr) {
			Legacy::jjSTREAM* stream = Legacy::jjSTREAM::Create();
			stream->AppendData(arrayView(call.Packet.data(), call.Packet.size()));
			Run(func, [stream](asIScriptContext* ctx) {
				ctx->SetArgAddress(0, stream);
				ctx->SetArgDWord(1, 0);
			});
			stream->Release();
		}
	}

	void PlayerScriptSandbox::RunWithPlayer(asIScriptFunction* func, std::uint8_t param)
	{
		if (func == nullptr) {
			return;
		}
		Run(func, [this, func, param](asIScriptContext* ctx) {
			for (asUINT i = 0; i < func->GetParamCount(); i++) {
				int typeId = 0;
				if (func->GetParam(i, &typeId) < 0) {
					continue;
				}
				if ((typeId & asTYPEID_OBJHANDLE) != 0) {
					asITypeInfo* type = _loader->GetEngine()->GetTypeInfoById(typeId);
					if (type != nullptr && type->GetName() == "jjPLAYER"_s) {
						ctx->SetArgObject(i, _player);
					}
				} else if (typeId == asTYPEID_BOOL || typeId == asTYPEID_INT8 || typeId == asTYPEID_UINT8) {
					ctx->SetArgByte(i, param);
				}
			}
		});
	}

	template<typename F>
	void PlayerScriptSandbox::Run(asIScriptFunction* func, F&& setParameters)
	{
		if (_isFailed || _context->Prepare(func) < 0) {
			return;
		}

		_executedLines = 0;
		setParameters(_context);
		Attach(_context);

		std::int32_t r = _context->Execute();
		if (r == asEXECUTION_ABORTED) {
			Fail("it runs for too long"_s);
		} else if (r != asEXECUTION_FINISHED) {
			asIScriptFunction* where = _context->GetExceptionFunction();
			char reason[256];
			std::size_t length = formatInto(reason, "{} in {}() at line {}", r == asEXECUTION_EXCEPTION ? _context->GetExceptionString() : "it stopped",
				where != nullptr ? where->GetName() : "", _context->GetExceptionLineNumber());
			Fail(StringView(reason, length));
		}
		// Everything the script still holds has to be released with the hooks
		_context->Unprepare();
	}

	bool PlayerScriptSandbox::IsExpected(Vector2f to) const
	{
		for (const ExpectedMove& move : _expectedMoves) {
			// It could move on from there since then
			if (_nowMs <= move.LastMs + ExpectedBeforeMs && ((to - move.To).SqrLength() <= MaxExpectedStep * MaxExpectedStep ||
				(move.WarpId >= 0 && _loader->_levelHandler->EventMap()->IsNearWarpTarget(std::uint32_t(move.WarpId), to, MaxExpectedStep)))) {
				return true;
			}
		}
		return false;
	}

	void PlayerScriptSandbox::SetTimerCallback(asIScriptFunction* func)
	{
		asIScriptFunction* previous = std::exchange(_timerCallback, func);
		if (previous != nullptr) {
			previous->Release();
		}
	}

	void PlayerScriptSandbox::SetPosition(Vector2f pos, std::int32_t warpId)
	{
		Vector2f from = _pos;
		_pos = pos;
		float distance = (pos - from).Length();
		if (!(distance < 1.0e6f)) {
			// Also not a number
			return;
		}
		if (distance <= MaxExpectedStep) {
			if (!_expectedDistances.empty() && _nowMs - _expectedDistances.back().TimeMs < ExpectedDistanceStepMs) {
				_expectedDistances.back().Distance += distance;
			} else {
				if (_expectedDistances.size() >= MaxExpectedMoves) {
					_expectedDistances.erase(_expectedDistances.begin());
				}
				_expectedDistances.push_back({ distance, _nowMs });
			}
		}
		if (distance < MinExpectedMove && warpId < 0) {
			return;
		}
		_hasMoved = true;
		if (!_expectedMoves.empty()) {
			ExpectedMove& last = _expectedMoves.back();
			if (last.WarpId == warpId && (last.To - pos).SqrLength() < 64.0f && _nowMs - last.LastMs <= ExpectedAfterMs) {
				last.From = from;
				last.LastMs = _nowMs;
				last.Count++;
				return;
			}
		}
		if (_expectedMoves.size() >= MaxExpectedMoves) {
			_expectedMoves.erase(_expectedMoves.begin());
		}
		_expectedMoves.push_back({ from, pos, warpId, _nowMs, _nowMs, 1, 0 });
	}

	const PlayerScriptSandbox::CallInfo& PlayerScriptSandbox::GetCallInfo(asIScriptFunction* func)
	{
		std::size_t id = std::size_t(func->GetId());
		if (id < _callInfoById.size() && _callInfoById[id] != 0) {
			return _callInfos[_callInfoById[id] - 1];
		}

		CallInfo info = {};
		info.ReturnedReference = -1;
		StringView name = func->GetName();
		asITypeInfo* objectType = func->GetObjectType();
		StringView objectName = (objectType != nullptr ? StringView(objectType->GetName()) : StringView());
		info.Flags = PlayerMoveAnalyzer::GetFlagsOfFunction(func);
		info.IsGetter = (func->IsReadOnly() || name.hasPrefix("get_"_s));

		asDWORD flags = 0;
		// The type of a delegate isn't public, AngelScript asserts when its ID is asked for
		int returnTypeId = (name == "$dlgte"_s ? asTYPEID_VOID : func->GetReturnTypeId(&flags));
		info.ReturnsHandle = ((returnTypeId & asTYPEID_OBJHANDLE) != 0);
		info.ReturnsReference = ((flags & asTM_INOUTREF) != 0);
		info.ReturnsBool = (returnTypeId == asTYPEID_BOOL && !info.ReturnsReference);
		asITypeInfo* returnType = ((returnTypeId & asTYPEID_MASK_OBJECT) != 0 ? _loader->GetEngine()->GetTypeInfoById(returnTypeId) : nullptr);
		if (returnType != nullptr) {
			info.ReturnsOwnType = (returnType == objectType && (info.ReturnsHandle != info.ReturnsReference));
			if (info.ReturnsHandle || info.ReturnsReference) {
				if (IsGameType(returnType->GetName())) {
					info.ProtectedType = returnType;
				} else if (!info.ReturnsHandle && (returnTypeId & asTYPEID_APPOBJECT) != 0) {
					info.PartType = returnType;
				}
			}
		}
		// Setters return the value they set
		int lastTypeId = 0;
		if (!info.ReturnsReference && func->GetParamCount() > 0 && name.hasPrefix("set_"_s) &&
			func->GetParam(func->GetParamCount() - 1, &lastTypeId) >= 0 && lastTypeId == returnTypeId &&
			_loader->GetEngine()->GetSizeOfPrimitiveType(lastTypeId) > 0 && _loader->GetEngine()->GetSizeOfPrimitiveType(lastTypeId) <= 4) {
			info.ReturnsParameter = true;
		}

		if (info.ReturnsReference && !info.ReturnsHandle && lastTypeId == 0 && func->GetParamCount() > 0) {
			std::int32_t position = 0;
			asDWORD paramFlags = 0;
			for (asUINT i = 0; i < func->GetParamCount(); i++) {
				func->GetParam(i, &lastTypeId, &paramFlags);
				if (i + 1 < func->GetParamCount()) {
					std::int32_t size = _loader->GetEngine()->GetSizeOfPrimitiveType(lastTypeId);
					position += (size > 0 && (paramFlags & asTM_INOUTREF) == 0 ? (size + 3) / 4 : AS_PTR_SIZE);
				}
			}
			if (lastTypeId == returnTypeId && (paramFlags & asTM_INOUTREF) != 0) {
				info.ReturnedReference = std::int8_t(position);
			}
		}

		if (objectType == nullptr) {
			// Constructors have no object type of their own
			info.Action = (name.hasPrefix('$') || name.hasPrefix("get_"_s) || Contains(HarmlessFunctions, name) ? CallAction::Run : CallAction::Skip);
		} else if (name.hasPrefix('$')) {
			info.Action = CallAction::Run;
		} else if (Contains(EffectiveMethods, name)) {
			info.Action = CallAction::Skip;
		} else if (IsGameType(objectName)) {
			info.Action = (name.hasPrefix("get_"_s) || func->IsReadOnly() ? CallAction::Run : CallAction::Skip);
		} else {
			info.Action = CallAction::Run;
		}

		constexpr PlayerFunctionName PlayerFunctionNames[] = {
			{ "get_localPlayerID"_s, std::uint8_t(PlayerFunction::GetLocalPlayerID) },
			{ "get_xPos"_s, std::uint8_t(PlayerFunction::GetXPos) }, { "set_xPos"_s, std::uint8_t(PlayerFunction::SetXPos) },
			{ "get_yPos"_s, std::uint8_t(PlayerFunction::GetYPos) }, { "set_yPos"_s, std::uint8_t(PlayerFunction::SetYPos) },
			{ "get_xSpeed"_s, std::uint8_t(PlayerFunction::GetXSpeed) }, { "set_xSpeed"_s, std::uint8_t(PlayerFunction::SetXSpeed) },
			{ "get_ySpeed"_s, std::uint8_t(PlayerFunction::GetYSpeed) }, { "set_ySpeed"_s, std::uint8_t(PlayerFunction::SetYSpeed) },
			{ "get_currTile"_s, std::uint8_t(PlayerFunction::GetTile) }, { "offsetPosition"_s, std::uint8_t(PlayerFunction::OffsetPosition) },
			{ "warpToTile"_s, std::uint8_t(PlayerFunction::WarpToTile) }, { "warpToID"_s, std::uint8_t(PlayerFunction::WarpToID) },
			{ "get_noclipMode"_s, std::uint8_t(PlayerFunction::GetNoclip) }, { "set_noclipMode"_s, std::uint8_t(PlayerFunction::SetNoclip) },
			{ "set_xAcc"_s, std::uint8_t(PlayerFunction::Force) }, { "set_yAcc"_s, std::uint8_t(PlayerFunction::Force) },
			{ "spring"_s, std::uint8_t(PlayerFunction::Force) }, { "suckerTube"_s, std::uint8_t(PlayerFunction::Force) },
			{ "testForCoins"_s, std::uint8_t(PlayerFunction::TestForCoins) }, { "testForGems"_s, std::uint8_t(PlayerFunction::TestForGems) },
			{ "timerStart"_s, std::uint8_t(PlayerFunction::TimerStart) }, { "timerPause"_s, std::uint8_t(PlayerFunction::TimerPause) },
			{ "timerResume"_s, std::uint8_t(PlayerFunction::TimerResume) }, { "timerStop"_s, std::uint8_t(PlayerFunction::TimerStop) },
			{ "get_timerState"_s, std::uint8_t(PlayerFunction::GetTimerState) }, { "get_timerTime"_s, std::uint8_t(PlayerFunction::GetTimerTime) },
			{ "set_timerTime"_s, std::uint8_t(PlayerFunction::SetTimerTime) }, { "get_timerPersists"_s, std::uint8_t(PlayerFunction::GetTimerPersists) },
			{ "set_timerPersists"_s, std::uint8_t(PlayerFunction::SetTimerPersists) }, { "timerFunction"_s, std::uint8_t(PlayerFunction::TimerFunction) }
		};
		if (objectName == "jjPLAYER"_s) {
			for (const auto& item : PlayerFunctionNames) {
				if (item.Name == name) {
					info.Function = PlayerFunction(item.Function);
				}
			}
			for (std::size_t i = 0; i < arraySize(KeyActions); i++) {
				if (name.hasSuffix(KeyActions[i].Name) && name.size() == KeyActions[i].Name.size() + 4) {
					info.Function = PlayerFunction(std::size_t(name.hasPrefix("get_"_s) ? PlayerFunction::GetKey : PlayerFunction::SetKey) + i);
				}
			}
		} else if (objectType == nullptr) {
			if (name == "get_jjP"_s || name == "get_p"_s || name == "get_jjLocalPlayers"_s) {
				info.Function = PlayerFunction::GetPlayer;
			} else if (name == "get_jjLocalPlayerCount"_s) {
				info.Function = PlayerFunction::GetPlayerCount;
			} else if (name == "get_jjTriggers"_s) {
				info.Function = PlayerFunction::GetTrigger;
			} else if (name == "set_jjTriggers"_s) {
				info.Function = PlayerFunction::SetTrigger;
			} else if (name == "jjSwitchTrigger"_s) {
				info.Function = PlayerFunction::SwitchTrigger;
			}
		}
		if (info.Function != PlayerFunction::None) {
			info.Action = CallAction::Player;
		}
		if (id >= _callInfoById.size()) {
			_callInfoById.resize(id + 1, 0);
		}
		_callInfos.push_back(info);
		_callInfoById[id] = std::uint16_t(_callInfos.size());
		return _callInfos.back();
	}

	asESystemCallAction PlayerScriptSandbox::OnBeforeCall(asSSystemCall* call)
	{
		const CallInfo& info = GetCallInfo(call->function);
		if (info.Action == CallAction::Run) {
			// Objects in global variables of the game can be of any type (`jjPalette`), see also OnAfterCall()
			if (call->object == nullptr || info.IsGetter || !IsGlobalObject(call->object)) {
				return asSYSTEMCALL_RUN;
			}
		} else if (info.Action == CallAction::Player && (call->object == nullptr || call->object == _player)) {
			if (CallPlayerFunction(info.Function, call)) {
				return asSYSTEMCALL_SKIP;
			}
		} else if (info.Action == CallAction::Player && info.IsGetter) {
			// Another player
			return asSYSTEMCALL_RUN;
		}

		if ((info.Flags & PlayerMoveFlags::Walls) == PlayerMoveFlags::Walls && info.Action == CallAction::Skip) {
			// Changed tiles stay changed
			_wallsUntilMs = UINT64_MAX;
		}
		if ((info.Flags & (PlayerMoveFlags::Events | PlayerMoveFlags::AnyPosition)) != PlayerMoveFlags::None) {
			// Warps and everything else can be somewhere else for the client
			_anywhereUntilMs = UINT64_MAX;
		}

		call->result = 0;
		if (info.ReturnsOwnType) {
			if (info.ReturnsHandle) {
				call->function->GetEngine()->AddRefScriptObject(call->object, call->function->GetObjectType());
			}
			call->result = asQWORD(asPWORD(call->object));
		} else if (info.ReturnedReference >= 0) {
			void* reference;
			std::memcpy(&reference, &call->args[info.ReturnedReference], sizeof(reference));
			call->result = asQWORD(asPWORD(reference));
		} else if (info.ReturnsReference) {
			return asSYSTEMCALL_FAIL;
		} else if (info.ReturnsParameter) {
			// Parameters before the last one, if any, are only indices
			call->result = call->args[call->function->GetParamCount() - 1];
		} else if (info.ReturnsBool) {
			// Most likely it succeeded
			call->result = 1;
		}
		return asSYSTEMCALL_SKIP;
	}

	void PlayerScriptSandbox::OnAfterCall(const asSSystemCall* call)
	{
		const CallInfo& info = GetCallInfo(call->function);
		asITypeInfo* type = info.ProtectedType;
		if (type == nullptr) {
			if (info.PartType == nullptr || !IsGlobalObject(call->object)) {
				return;
			}
			type = info.PartType;
		}
		void* object = reinterpret_cast<void*>(asPWORD(call->result));
		if (object == nullptr) {
			return;
		}
		if (info.ReturnsHandle && info.ReturnsReference) {
			object = *static_cast<void**>(object);
		}
		if (object != nullptr) {
			ProtectObject(object, type);
		}
	}

	bool PlayerScriptSandbox::CallPlayerFunction(PlayerFunction function, asSSystemCall* call)
	{
		constexpr float TileSize = float(Tiles::TileSet::DefaultTileSize);
		constexpr float OffsetY = Legacy::jjPLAYER::PlayerOffsetY;
		// The highest force and speed that don't get the player further than the game allows, see PlayerMoveAnalyzer
		constexpr float MaxForce = 16.0f, MaxSpringSpeed = 40.0f;
		constexpr std::uint64_t ForceMs = 2000;
		constexpr std::uint64_t TubeMs = 5000;

		const asDWORD* args = call->args;
		if (function >= PlayerFunction::GetKey && function < PlayerFunction::KeyEnd) {
			bool isSetter = (function >= PlayerFunction::SetKey);
			std::size_t index = std::size_t(function) - std::size_t(isSetter ? PlayerFunction::SetKey : PlayerFunction::GetKey);
			std::uint32_t mask = (1u << std::int32_t(KeyActions[index].Action));
			if (isSetter) {
				_pressedKeys = ((args[0] & 0xFF) != 0 ? (_pressedKeys | mask) : (_pressedKeys & ~mask));
			}
			call->result = ((_pressedKeys & mask) != 0 ? 1 : 0);
			return true;
		}
		switch (function) {
			case PlayerFunction::GetPlayer:
				call->result = asQWORD(asPWORD(_player));
				return true;
			case PlayerFunction::GetPlayerCount:
				call->result = 1;
				return true;
			case PlayerFunction::GetLocalPlayerID:
				call->result = 0;
				return true;

			case PlayerFunction::GetXPos:
				call->result = FromFloat(_pos.X);
				return true;
			case PlayerFunction::GetYPos:
				call->result = FromFloat(_pos.Y + OffsetY);
				return true;
			case PlayerFunction::SetXPos:
				SetPosition(Vector2f(GetFloat(args), _pos.Y));
				call->result = args[0];
				return true;
			case PlayerFunction::SetYPos:
				SetPosition(Vector2f(_pos.X, GetFloat(args) - OffsetY));
				call->result = args[0];
				return true;
			case PlayerFunction::GetTile:
				call->result = asDWORD((std::int32_t(_pos.X) / 32) + (std::int32_t(_pos.Y + OffsetY) / 32 * 65536));
				return true;

			case PlayerFunction::GetXSpeed:
				call->result = FromFloat(_hasSpeed[0] ? _speed.X : _player->get_xSpeed());
				return true;
			case PlayerFunction::GetYSpeed:
				call->result = FromFloat(_hasSpeed[1] ? _speed.Y : _player->get_ySpeed());
				return true;
			case PlayerFunction::SetXSpeed:
				_speed.X = GetFloat(args);
				_hasSpeed[0] = true;
				call->result = args[0];
				return true;
			case PlayerFunction::SetYSpeed:
				_speed.Y = GetFloat(args);
				_hasSpeed[1] = true;
				call->result = args[0];
				return true;

			case PlayerFunction::OffsetPosition:
				SetPosition(_pos + Vector2f(float(std::int32_t(args[0])), float(std::int32_t(args[1]))));
				call->result = 1;
				return true;
			case PlayerFunction::WarpToTile:
				SetPosition(Vector2f(float(std::int32_t(args[0])) * TileSize, float(std::int32_t(args[1])) * TileSize - 0.5f - OffsetY));
				call->result = 1;
				return true;
			case PlayerFunction::WarpToID: {
				std::uint8_t warpId = std::uint8_t(args[0]);
				Vector2f target = _loader->_levelHandler->EventMap()->GetWarpTarget(warpId);
				bool found = (target.X >= 0.0f && target.Y >= 0.0f);
				if (found) {
					SetPosition(target, warpId);
				}
				call->result = (found ? 1 : 0);
				return true;
			}

			case PlayerFunction::GetNoclip:
				call->result = (_isNoclip ? 1 : 0);
				return true;
			case PlayerFunction::SetNoclip: {
				bool value = ((args[0] & 0xFF) != 0);
				if (_isNoclip && !value) {
					_wallsUntilMs = std::max(_wallsUntilMs, _nowMs + NoclipEndMs);
				}
				_isNoclip = value;
				call->result = (value ? 1 : 0);
				return true;
			}
			case PlayerFunction::Force: {
				StringView name = call->function->GetName();
				call->result = args[0];
				if (name == "suckerTube"_s) {
					if ((args[3] & 0xFF) != 0) {
						_wallsUntilMs = std::max(_wallsUntilMs, _nowMs + TubeMs);
					}
				} else if (name == "spring"_s) {
					if (!(std::abs(GetFloat(&args[0])) <= MaxSpringSpeed) || !(std::abs(GetFloat(&args[1])) <= MaxSpringSpeed)) {
						_anywhereUntilMs = std::max(_anywhereUntilMs, _nowMs + ForceMs);
					}
				} else if (!(std::abs(GetFloat(args)) <= MaxForce)) {
					_anywhereUntilMs = std::max(_anywhereUntilMs, _nowMs + ForceMs);
				}
				return true;
			}
			// Nothing is taken from the player here
			case PlayerFunction::TestForCoins:
				call->result = (_player->get_coins() >= std::int32_t(args[0]) ? 1 : 0);
				return true;
			case PlayerFunction::TestForGems:
				call->result = (_player->get_gems(args[1]) >= std::int32_t(args[0]) ? 1 : 0);
				return true;

			case PlayerFunction::TimerStart:
				_timerTicks = std::int32_t(args[0]);
				_timerState = ((args[1] & 0xFF) != 0 ? 2 : 1);
				call->result = _timerState;
				return true;
			case PlayerFunction::TimerPause:
				_timerState = (_timerState == 1 ? 2 : _timerState);
				call->result = _timerState;
				return true;
			case PlayerFunction::TimerResume:
				_timerState = (_timerState == 2 ? 1 : _timerState);
				call->result = _timerState;
				return true;
			case PlayerFunction::TimerStop:
				_timerState = 0;
				_timerTicks = 0;
				call->result = 0;
				return true;
			case PlayerFunction::GetTimerState:
				call->result = _timerState;
				return true;
			case PlayerFunction::GetTimerTime:
				call->result = asDWORD(_timerTicks);
				return true;
			case PlayerFunction::SetTimerTime:
				_timerTicks = std::int32_t(args[0]);
				call->result = args[0];
				return true;
			case PlayerFunction::GetTimerPersists:
				call->result = (_timerPersists ? 1 : 0);
				return true;
			case PlayerFunction::SetTimerPersists:
				_timerPersists = ((args[0] & 0xFF) != 0);
				call->result = (_timerPersists ? 1 : 0);
				return true;
			case PlayerFunction::TimerFunction: {
				int typeId = 0;
				call->function->GetParam(0, &typeId);
				void* param = *reinterpret_cast<void* const*>(args);
				asIScriptFunction* func;
				if ((typeId & asTYPEID_OBJHANDLE) != 0) {
					func = static_cast<asIScriptFunction*>(param);
				} else {
					func = (param != nullptr ? _module->GetFunctionByName(String::nullTerminatedView(*static_cast<const String*>(param)).data()) : nullptr);
				}
				if (func != nullptr) {
					func->AddRef();
				}
				SetTimerCallback(func);
				return true;
			}

			case PlayerFunction::GetTrigger:
			case PlayerFunction::SetTrigger:
			case PlayerFunction::SwitchTrigger: {
				std::uint32_t triggerId = (args[0] & 0xFF);
				std::uint32_t mask = (triggerId < std::uint32_t(Tiles::TileMap::TriggerCount) ? (1u << triggerId) : 0u);
				if (function == PlayerFunction::SetTrigger) {
					bool value = ((args[1] & 0xFF) != 0);
					_triggers = (value ? (_triggers | mask) : (_triggers & ~mask));
					call->result = (value ? 1 : 0);
					return true;
				}
				if (function == PlayerFunction::SwitchTrigger) {
					_triggers ^= mask;
				}
				call->result = ((_triggers & mask) != 0 ? 1 : 0);
				return true;
			}
			default:
				return false;
		}
	}

	void PlayerScriptSandbox::AddProtectedFields(asITypeInfo* type, std::int32_t offset, SmallVectorImpl<ProtectedField>& fields) const
	{
		for (asUINT i = 0; i < type->GetPropertyCount(); i++) {
			int typeId = 0, propertyOffset = 0;
			bool isReference = false;
			if (type->GetProperty(i, nullptr, &typeId, nullptr, nullptr, &propertyOffset, &isReference) < 0 || isReference) {
				continue;
			}
			std::int32_t size = type->GetEngine()->GetSizeOfPrimitiveType(typeId);
			if (size > 0) {
				fields.push_back({ offset + propertyOffset, size });
			} else if ((typeId & asTYPEID_OBJHANDLE) == 0) {
				asITypeInfo* propertyType = type->GetEngine()->GetTypeInfoById(typeId);
				if (propertyType != nullptr && propertyType != type) {
					AddProtectedFields(propertyType, offset + propertyOffset, fields);
				}
			}
		}
	}

	const SmallVectorImpl<PlayerScriptSandbox::ProtectedField>& PlayerScriptSandbox::GetProtectedFields(asITypeInfo* type)
	{
		auto it = _protectedFields.find(type);
		if (it == _protectedFields.end()) {
			SmallVector<ProtectedField, 0> fields;
			AddProtectedFields(type, 0, fields);
			// Most of them follow one after another, so they can be copied together
			std::sort(fields.begin(), fields.end(), [](const ProtectedField& a, const ProtectedField& b) {
				return (a.Offset < b.Offset);
			});
			std::size_t count = 0;
			for (const ProtectedField& field : fields) {
				if (count > 0 && fields[count - 1].Offset + fields[count - 1].Size >= field.Offset) {
					fields[count - 1].Size = std::max(fields[count - 1].Size, field.Offset + field.Size - fields[count - 1].Offset);
				} else {
					fields[count++] = field;
				}
			}
			fields.resize(count);
			it = _protectedFields.emplace(type, Death::move(fields)).first;
		}
		return it->second;
	}

	void PlayerScriptSandbox::CollectGlobalVariables()
	{
		asIScriptEngine* engine = _loader->GetEngine();
		for (asUINT i = 0; i < engine->GetGlobalPropertyCount(); i++) {
			int typeId = 0;
			void* pointer = nullptr;
			if (engine->GetGlobalPropertyByIndex(i, nullptr, nullptr, &typeId, nullptr, nullptr, &pointer) < 0 || pointer == nullptr) {
				continue;
			}
			std::int32_t size = engine->GetSizeOfPrimitiveType(typeId);
			if (size > 0) {
				_globalVariables.push_back({ pointer, size });
			} else {
				_globalObjects.push_back(pointer);
			}
		}
	}

	bool PlayerScriptSandbox::IsGlobalObject(const void* object) const
	{
		return (std::find(_globalObjects.begin(), _globalObjects.end(), object) != _globalObjects.end());
	}

	void PlayerScriptSandbox::ProtectObject(void* object, asITypeInfo* type)
	{
		if (!_protectedObjects.emplace(object, true).second) {
			return;
		}
		const auto& fields = GetProtectedFields(type);
		if (fields.empty()) {
			return;
		}
		// It has to exist until its fields are put back, a value is always a part of something that isn't going away
		if ((type->GetFlags() & asOBJ_REF) != 0) {
			_loader->GetEngine()->AddRefScriptObject(object, type);
		}
		_protectedMemory.push_back({ object, type, std::uint32_t(_protectedBytes.size()) });
		for (const ProtectedField& field : fields) {
			const std::uint8_t* source = static_cast<const std::uint8_t*>(object) + field.Offset;
			_protectedBytes.append(source, source + field.Size);
		}
	}

	bool PlayerScriptSandbox::CanKeepObjects(std::int32_t typeId)
	{
		if ((typeId & asTYPEID_MASK_OBJECT) == 0) {
			return false;
		}
		asITypeInfo* type = _loader->GetEngine()->GetTypeInfoById(typeId);
		if (type == nullptr) {
			return false;
		}
		bool isScriptClass = ((type->GetFlags() & asOBJ_SCRIPT_OBJECT) != 0);
		if (type->GetFuncdefSignature() != nullptr || (isScriptClass && (typeId & asTYPEID_OBJHANDLE) != 0)) {
			// A delegate keeps its object, and a handle can refer to any derived class
			return true;
		}

		auto it = _keepingTypes.find(type);
		if (it != _keepingTypes.end()) {
			return it->second;
		}
		// Also the answer for a type that contains itself
		_keepingTypes.emplace(type, true);

		bool result = false;
		StringView name = type->GetName();
		if (isScriptClass) {
			for (asUINT i = 0; i < type->GetPropertyCount() && !result; i++) {
				int propertyTypeId = 0;
				result = (type->GetProperty(i, nullptr, &propertyTypeId) >= 0 && CanKeepObjects(propertyTypeId));
			}
		} else if (name == "array"_s) {
			result = CanKeepObjects(type->GetSubTypeId());
		} else if (IsGameType(name)) {
			// The other ones that aren't counted exist only for a while, so a script can't use them later either
			result = ((type->GetFlags() & asOBJ_NOCOUNT) == 0 || name == "jjPLAYER"_s || name == "jjWEAPON"_s || name == "jjCHARACTER"_s);
		} else {
			result = (name == "dictionary"_s || name == "dictionaryValue"_s || name == "ref"_s);
		}
		_keepingTypes[type] = result;
		return result;
	}

	PlayerScriptSandbox::KeptType PlayerScriptSandbox::GetKeptType(std::int32_t typeId)
	{
		auto it = _keptTypes.find(typeId);
		if (it != _keptTypes.end()) {
			return it->second;
		}

		KeptType result = { nullptr, KeptKind::Nothing };
		if (CanKeepObjects(typeId)) {
			result.Type = _loader->GetEngine()->GetTypeInfoById(typeId);
			StringView name = result.Type->GetName();
			if (result.Type->GetFuncdefSignature() != nullptr) {
				result.Kind = KeptKind::Function;
			} else if (IsGameType(name)) {
				result.Kind = KeptKind::GameObject;
			} else if ((result.Type->GetFlags() & asOBJ_SCRIPT_OBJECT) != 0) {
				result.Kind = KeptKind::ScriptObject;
			} else if (name == "array"_s) {
				result.Kind = KeptKind::Array;
			} else if (name == "dictionary"_s) {
				result.Kind = KeptKind::Dictionary;
			} else if (name == "dictionaryValue"_s) {
				result.Kind = KeptKind::DictionaryValue;
			} else if (name == "ref"_s) {
				result.Kind = KeptKind::Reference;
			}
		}
		_keptTypes.emplace(typeId, result);
		return result;
	}

	void PlayerScriptSandbox::ProtectKeptObjects()
	{
		if (_keepingVariables.empty() && _timerCallback == nullptr) {
			return;
		}

		_visitedObjects.clear();
		for (asUINT index : _keepingVariables) {
			int typeId = 0;
			_module->GetGlobalVar(index, nullptr, nullptr, &typeId);
			_keptValues.push_back({ _module->GetAddressOfGlobalVar(index), typeId });
		}
		auto addDelegate = [this](asIScriptFunction* func) {
			if (func->GetDelegateObject() != nullptr) {
				_keptValues.push_back({ func->GetDelegateObject(), func->GetDelegateObjectType()->GetTypeId() });
			}
		};
		if (_timerCallback != nullptr) {
			addDelegate(_timerCallback);
		}

		while (!_keptValues.empty()) {
			auto [value, typeId] = _keptValues.pop_back_val();
			if (value == nullptr) {
				continue;
			}
			KeptType type = GetKeptType(typeId);
			if (type.Kind == KeptKind::Nothing) {
				continue;
			}
			// A handle is given by its address, an object by itself
			void* object = ((typeId & asTYPEID_OBJHANDLE) != 0 ? *static_cast<void* const*>(value) : const_cast<void*>(value));
			if (object == nullptr) {
				continue;
			}
			if (type.Kind == KeptKind::Function) {
				addDelegate(static_cast<asIScriptFunction*>(object));
				continue;
			}
			if (type.Kind == KeptKind::GameObject) {
				ProtectObject(object, type.Type);
				continue;
			}
			if (!_visitedObjects.emplace(object, true).second) {
				continue;
			}

			switch (type.Kind) {
				case KeptKind::ScriptObject: {
					auto* scriptObject = static_cast<asIScriptObject*>(object);
					if (GetKeptType(scriptObject->GetTypeId()).Kind != KeptKind::Nothing) {
						for (asUINT i = 0; i < scriptObject->GetPropertyCount(); i++) {
							_keptValues.push_back({ scriptObject->GetAddressOfProperty(i), scriptObject->GetPropertyTypeId(i) });
						}
					}
					break;
				}
				case KeptKind::Array: {
					auto* array = static_cast<CScriptArray*>(object);
					std::int32_t elementTypeId = array->GetElementTypeId();
					for (std::uint32_t i = 0; i < array->GetSize(); i++) {
						_keptValues.push_back({ array->At(i), elementTypeId });
					}
					break;
				}
				case KeptKind::Dictionary: {
					auto* dictionary = static_cast<CScriptDictionary*>(object);
					for (auto it = dictionary->begin(); it != dictionary->end(); ++it) {
						_keptValues.push_back({ it.GetAddressOfValue(), it.GetTypeId() });
					}
					break;
				}
				case KeptKind::DictionaryValue: {
					auto* dictionaryValue = static_cast<CScriptDictValue*>(object);
					_keptValues.push_back({ dictionaryValue->GetAddressOfValue(), dictionaryValue->GetTypeId() });
					break;
				}
				case KeptKind::Reference: {
					auto* handle = static_cast<CScriptHandle*>(object);
					if (handle->GetType() != nullptr) {
						_keptValues.push_back({ handle->GetRef(), handle->GetType()->GetTypeId() });
					}
					break;
				}
				default:
					break;
			}
		}
	}

	void PlayerScriptSandbox::ProtectGlobalVariables()
	{
		_protectedMemory.clear();
		_protectedObjects.clear();
		_protectedBytes.clear();
		for (const auto& [pointer, size] : _globalVariables) {
			const std::uint8_t* source = static_cast<const std::uint8_t*>(pointer);
			_protectedBytes.append(source, source + size);
		}
	}

	void PlayerScriptSandbox::RestoreProtected()
	{
		// In the reverse order, a part of an object could be protected on its own later
		while (!_protectedMemory.empty()) {
			ProtectedMemory memory = _protectedMemory.pop_back_val();
			const std::uint8_t* source = &_protectedBytes[memory.FirstByte];
			for (const ProtectedField& field : GetProtectedFields(memory.Type)) {
				std::memcpy(static_cast<std::uint8_t*>(memory.Object) + field.Offset, source, field.Size);
				source += field.Size;
			}
			if ((memory.Type->GetFlags() & asOBJ_REF) != 0) {
				_loader->GetEngine()->ReleaseScriptObject(memory.Object, memory.Type);
			}
		}
		const std::uint8_t* source = _protectedBytes.data();
		for (const auto& [pointer, size] : _globalVariables) {
			std::memcpy(pointer, source, size);
			source += size;
		}
	}

	asESystemCallAction PlayerScriptSandbox::BeforeCallback(asIScriptContext* ctx, asSSystemCall* call, void* param)
	{
		return static_cast<PlayerScriptSandbox*>(param)->OnBeforeCall(call);
	}

	void PlayerScriptSandbox::AfterCallback(asIScriptContext* ctx, const asSSystemCall* call, void* param)
	{
		static_cast<PlayerScriptSandbox*>(param)->OnAfterCall(call);
	}

	void PlayerScriptSandbox::LineCallback(asIScriptContext* ctx, void* param)
	{
		if (++static_cast<PlayerScriptSandbox*>(param)->_executedLines > MaxExecutedLines) {
			ctx->Abort();
		}
	}
}

#endif
