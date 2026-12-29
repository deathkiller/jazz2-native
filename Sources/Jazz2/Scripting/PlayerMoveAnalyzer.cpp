#if defined(WITH_ANGELSCRIPT)

#include "PlayerMoveAnalyzer.h"
#include "Legacy/Enums.h"

#include <angelscript_death.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include <Containers/StringView.h>

using namespace Death::Containers::Literals;

namespace Jazz2::Scripting
{
	namespace
	{
		using TargetType = PlayerMoveTarget::TargetType;

		// More targets than this aren't worth it to compare every move with all of them
		constexpr std::size_t MaxTargets = 128;
		// Only `onFunction0()` to `onFunction255()` can be called by an event
		constexpr std::int32_t MaxCallbacks = 256;

		// What a function of the game does depends on its parameters
		enum class CallType : std::uint8_t
		{
			Always,			// Always the same flags
			Acceleration,	// Added to the speed after its limit was applied
			Spring,
			SuckerTube,
			PositionX,
			PositionY,
			Offset,
			WarpToTile,
			WarpToID,
			EventSet,
			AddObject,
			NamedFunction	// Calls a function of the script by its name
		};

		struct CalledFunction
		{
			StringView ObjectName;	// Empty for a global function
			StringView Name;
			CallType Type;
			PlayerMoveFlags Flags;
		};

		constexpr CalledFunction CalledFunctions[] = {
			// Position
			{ "jjPLAYER"_s, "set_xPos"_s, CallType::PositionX, PlayerMoveFlags::None },
			{ "jjPLAYER"_s, "set_yPos"_s, CallType::PositionY, PlayerMoveFlags::None },
			{ "jjPLAYER"_s, "offsetPosition"_s, CallType::Offset, PlayerMoveFlags::None },
			{ "jjPLAYER"_s, "warpToTile"_s, CallType::WarpToTile, PlayerMoveFlags::None },
			{ "jjPLAYER"_s, "warpToID"_s, CallType::WarpToID, PlayerMoveFlags::None },
			{ "Player"_s, "MoveTo"_s, CallType::Always, PlayerMoveFlags::AnyPosition },
			{ "Player"_s, "WarpTo"_s, CallType::Always, PlayerMoveFlags::AnyPosition },
			{ "Player"_s, "MoveBy"_s, CallType::Always, PlayerMoveFlags::AnyPosition },
			// Speed
			{ "jjPLAYER"_s, "set_xSpeed"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_ySpeed"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_xAcc"_s, CallType::Acceleration, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_yAcc"_s, CallType::Acceleration, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "spring"_s, CallType::Spring, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "poleSpin"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "suckerTube"_s, CallType::SuckerTube, PlayerMoveFlags::Speed },
			// Ways of moving
			{ "jjPLAYER"_s, "set_ballTime"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_noclipMode"_s, CallType::Always, PlayerMoveFlags::Speed | PlayerMoveFlags::Walls },
			{ "jjPLAYER"_s, "set_fly"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_antiGrav"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_helicopter"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_specialMove"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_doubleJumpCount"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_alreadyDoubleJumped"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_buttstomp"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "set_charOrig"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "morph"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "morphTo"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "jjPLAYER"_s, "revertMorph"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "Player"_s, "MorphTo"_s, CallType::Always, PlayerMoveFlags::Speed },
			{ "Player"_s, "MorphRevert"_s, CallType::Always, PlayerMoveFlags::Speed },
			// Abilities of the characters, the returned object is then changed directly
			{ {}, "get_jjCharacters"_s, CallType::Always, PlayerMoveFlags::Speed },
			// Objects that carry players
			{ "jjOBJ"_s, "beSolid"_s, CallType::Always, PlayerMoveFlags::Speed | PlayerMoveFlags::Carries },
			{ "jjOBJ"_s, "bePlatform"_s, CallType::Always, PlayerMoveFlags::Speed | PlayerMoveFlags::Carries },
			{ {}, "jjAddObject"_s, CallType::AddObject, PlayerMoveFlags::None },
			// Changes of the level, which a client may see at a different moment
			{ {}, "jjTileSet"_s, CallType::Always, PlayerMoveFlags::Walls },
			{ {}, "set_jjTileType"_s, CallType::Always, PlayerMoveFlags::Walls },
			{ {}, "jjGenerateSettableTileArea"_s, CallType::Always, PlayerMoveFlags::Walls },
			{ "jjLAYER"_s, "tileSet"_s, CallType::Always, PlayerMoveFlags::Walls },
			{ "jjLAYER"_s, "generateSettableTileArea"_s, CallType::Always, PlayerMoveFlags::Walls },
			{ "jjMASKMAP"_s, "save"_s, CallType::Always, PlayerMoveFlags::Walls },
			{ {}, "jjTilesFromTileset"_s, CallType::Always, PlayerMoveFlags::Walls },
			{ {}, "jjTilesFromTileset32"_s, CallType::Always, PlayerMoveFlags::Walls },
			{ {}, "jjLayerOrderSet"_s, CallType::Always, PlayerMoveFlags::Walls },
			{ {}, "jjEventSet"_s, CallType::EventSet, PlayerMoveFlags::Speed | PlayerMoveFlags::Walls | PlayerMoveFlags::Events },
			{ {}, "jjParameterSet"_s, CallType::Always, PlayerMoveFlags::AnyPosition | PlayerMoveFlags::Speed | PlayerMoveFlags::Walls | PlayerMoveFlags::Events },
			{ {}, "set_WaterLevel"_s, CallType::Always, PlayerMoveFlags::Water },
			{ {}, "jjSetWaterLevel"_s, CallType::Always, PlayerMoveFlags::Water },
			{ {}, "set_jjWaterChangeSpeed"_s, CallType::Always, PlayerMoveFlags::Water },
			// Not a movement by itself
			{ "jjPLAYER"_s, "timerFunction"_s, CallType::NamedFunction, PlayerMoveFlags::None }
		};

		struct StateFunction
		{
			StringView ObjectName;
			StringView Name;
			PlayerStateFlags Flags;
		};

		constexpr StateFunction StateFunctions[] = {
			{ "jjPLAYER"_s, "set_ammo"_s, PlayerStateFlags::Ammo },
			{ "jjPLAYER"_s, "set_powerup"_s, PlayerStateFlags::Upgrades },
			{ "jjPLAYER"_s, "set_fastfire"_s, PlayerStateFlags::Upgrades },
			// A health of 0 kills the player
			{ "jjPLAYER"_s, "set_health"_s, PlayerStateFlags::Health | PlayerStateFlags::Damage },
			{ "jjPLAYER"_s, "set_lives"_s, PlayerStateFlags::Lives },
			{ "jjPLAYER"_s, "set_score"_s, PlayerStateFlags::Treasure },
			{ "jjPLAYER"_s, "set_scoreDisplayed"_s, PlayerStateFlags::Treasure },
			{ "jjPLAYER"_s, "setScore"_s, PlayerStateFlags::Treasure },
			{ "jjPLAYER"_s, "set_coins"_s, PlayerStateFlags::Treasure },
			{ "jjPLAYER"_s, "testForCoins"_s, PlayerStateFlags::Treasure },
			{ "jjPLAYER"_s, "set_gems"_s, PlayerStateFlags::Treasure },
			{ "jjPLAYER"_s, "testForGems"_s, PlayerStateFlags::Treasure },
			{ "jjPLAYER"_s, "set_food"_s, PlayerStateFlags::Treasure },
			{ "jjPLAYER"_s, "set_shieldType"_s, PlayerStateFlags::Shield },
			{ "jjPLAYER"_s, "set_shieldTime"_s, PlayerStateFlags::Shield },
			{ "jjPLAYER"_s, "set_invincibility"_s, PlayerStateFlags::Invulnerability },
			{ "jjPLAYER"_s, "set_blink"_s, PlayerStateFlags::Invulnerability },
			{ "jjPLAYER"_s, "extendInvincibility"_s, PlayerStateFlags::Invulnerability },
			{ "jjPLAYER"_s, "startSugarRush"_s, PlayerStateFlags::Invulnerability },
			{ "jjPLAYER"_s, "set_frozen"_s, PlayerStateFlags::Frozen },
			{ "jjPLAYER"_s, "freeze"_s, PlayerStateFlags::Frozen },
			{ "jjPLAYER"_s, "morph"_s, PlayerStateFlags::Character },
			{ "jjPLAYER"_s, "morphTo"_s, PlayerStateFlags::Character },
			{ "jjPLAYER"_s, "revertMorph"_s, PlayerStateFlags::Character },
			{ "jjPLAYER"_s, "set_charOrig"_s, PlayerStateFlags::Character },
			{ "jjPLAYER"_s, "set_fly"_s, PlayerStateFlags::Character },
			{ "jjPLAYER"_s, "set_invisibility"_s, PlayerStateFlags::Visibility },
			{ "jjPLAYER"_s, "set_spriteMode"_s, PlayerStateFlags::Visibility },
			{ "jjPLAYER"_s, "set_spriteParam"_s, PlayerStateFlags::Visibility },
			{ "jjPLAYER"_s, "hurt"_s, PlayerStateFlags::Damage },
			{ "jjPLAYER"_s, "kill"_s, PlayerStateFlags::Damage },
			{ {}, "get_jjPlayers"_s, PlayerStateFlags::Others },
			{ {}, "jjPlayersWithClientID"_s, PlayerStateFlags::Others },
			{ "Player"_s, "set_Score"_s, PlayerStateFlags::Treasure },
			{ "Player"_s, "set_WeaponAmmo"_s, PlayerStateFlags::Ammo },
			{ "Player"_s, "DecreaseHealth"_s, PlayerStateFlags::Health },
			{ "Player"_s, "MorphTo"_s, PlayerStateFlags::Character },
			{ "Player"_s, "MorphRevert"_s, PlayerStateFlags::Character }
		};

		// Not functions, so these are recognized by an access to the memory of the object
		constexpr StringView MovingProperties[] = { "jumpStrength"_s, "helicopterElapsed"_s };

		// Something only the client knows, by the name of a function, a type or a global variable
		constexpr StringView UnknownFunctions[] = {
			"jjRandom"_s, "Random"_s, "get_jjKey"_s, "get_jjMouseX"_s, "get_jjMouseY"_s, "jjUnixTimeSec"_s, "jjUnixTimeMs"_s,
			"get_jjFPS"_s, "get_jjActiveGameTicks"_s, "get_cameraX"_s, "get_cameraY"_s, "get_jjIsAdmin"_s, "get_jjSoundEnabled"_s,
			"get_jjSoundFXActive"_s, "get_jjMusicActive"_s, "get_jjSoundFXVolume"_s, "get_jjMusicVolume"_s, "jjGetModOrder"_s,
			"jjGetModRow"_s, "jjGetModTempo"_s, "jjGetModSpeed"_s, "get_jjVerticalSplitscreen"_s, "get_jjBorderWidth"_s,
			"get_jjBorderHeight"_s
		};
		constexpr StringView UnknownVariables[] = {
			"jjRenderFrame"_s, "jjColorDepth"_s, "jjLowDetail"_s, "jjResolutionMaxWidth"_s, "jjResolutionMaxHeight"_s, "jjResolutionWidth"_s,
			"jjResolutionHeight"_s, "jjSubscreenWidth"_s, "jjSubscreenHeight"_s, "jjMouseAim"_s, "jjAlwaysRunning"_s, "jjAutoWeaponChange"_s
		};
		// Hooks the server knows when to call too, see PlayerScriptSandbox
		constexpr StringView RepeatedHooks[] = {
			"onLevelLoad"_s, "onLevelBegin"_s, "onMain"_s, "onPlayer"_s, "onPlayerInput"_s, "onPlayerTimerEnd"_s, "onReceive"_s
		};

		constexpr PlayerMoveFlags PositionFlags = PlayerMoveFlags::AnyPosition | PlayerMoveFlags::AnyPositionX | PlayerMoveFlags::AnyPositionY;

		struct FunctionInfo
		{
			asIScriptFunction* Function = nullptr;
			PlayerMoveFlags Flags = PlayerMoveFlags::None;
			PlayerStateFlags StateFlags = PlayerStateFlags::None;
			SmallVector<PlayerMoveTarget, 0> Targets;
			// Indices of all functions this one can call
			SmallVector<std::int32_t, 0> Calls;
			std::int32_t CallbackId = PlayerMoveSource::AnyTime;
			bool IsCalled = false;
			// It can be called from somewhere that can't be followed
			bool IsRoot = false;
			bool HasUnknownInputs = false;
			bool AddsObjects = false;
		};

		// Value of one 32-bit slot, unknown unless it's constant
		struct Slot
		{
			bool IsKnown = false;
			std::uint32_t Value = 0;
		};

		class Analyzer
		{
		public:
			Analyzer(asIScriptEngine* engine, asIScriptModule* module)
				: _engine(engine), _module(module) {}

			PlayerMoves Run()
			{
				CollectFunctions();
				CollectMovingProperties();
				CollectUnknownVariables();
				for (std::size_t i = 0; i < _functions.size(); i++) {
					AnalyzeFunction(_functions[i]);
				}
				PlayerMoves result = CollectSources();
				UpdateRepeatability(result);
				UpdateLocalState(result);
				return result;
			}

			static const CalledFunction* FindCalledFunction(asIScriptFunction* func)
			{
				StringView objectName = func->GetObjectName();
				StringView name = func->GetName();
				for (const auto& item : CalledFunctions) {
					if (item.Name == name && item.ObjectName == objectName) {
						return &item;
					}
				}
				return nullptr;
			}

		private:
			asIScriptEngine* _engine;
			asIScriptModule* _module;
			SmallVector<FunctionInfo, 0> _functions;
			// Index to `_functions` by ID of the function, -1 if it's not a function of the script
			SmallVector<std::int32_t, 0> _functionById;
			SmallVector<std::int32_t, 2> _movingOffsets;
			SmallVector<const void*, 16> _unknownVariables;
			std::int32_t _playerTypeId = -1;
			bool _callsByName = false;

			void CollectFunctions()
			{
				// Anonymous functions aren't in any list of the module, so all functions of the engine are gone through, their IDs
				// are assigned in order. The reserve is for the ones that were compiled last.
				constexpr std::int32_t IdReserve = 1024;
				std::int32_t lastId = 0;
				for (asUINT i = 0; i < _module->GetFunctionCount(); i++) {
					lastId = std::max<std::int32_t>(lastId, _module->GetFunctionByIndex(i)->GetId());
				}
				for (asUINT i = 0; i < _module->GetObjectTypeCount(); i++) {
					asITypeInfo* type = _module->GetObjectTypeByIndex(i);
					for (asUINT j = 0; j < type->GetMethodCount(); j++) {
						lastId = std::max<std::int32_t>(lastId, type->GetMethodByIndex(j, false)->GetId());
					}
				}

				_functionById.resize(lastId + IdReserve + 1, -1);
				for (std::int32_t id = 1; id <= lastId + IdReserve; id++) {
					asIScriptFunction* func = _engine->GetFunctionById(id);
					if (func == nullptr || func->GetFuncType() != asFUNC_SCRIPT || func->GetModule() != _module) {
						continue;
					}
					_functionById[id] = std::int32_t(_functions.size());
					FunctionInfo& info = _functions.emplace_back();
					info.Function = func;
					info.CallbackId = GetCallbackId(func);

					// The game calls hooks and implemented interfaces by itself, whoever else calls them too
					StringView name = func->GetName();
					asITypeInfo* type = func->GetObjectType();
					info.IsRoot = (type != nullptr ? type->GetInterfaceCount() > 0
						: info.CallbackId == PlayerMoveSource::AnyTime && (name.hasPrefix("on"_s) || name.hasPrefix("On"_s)));
				}
			}

			static std::int32_t GetCallbackId(asIScriptFunction* func)
			{
				constexpr StringView Prefix = "onFunction"_s;
				StringView name = func->GetName();
				const char* ns = func->GetNamespace();
				if (func->GetObjectName() != nullptr || (ns != nullptr && ns[0] != '\0') || !name.hasPrefix(Prefix)) {
					return PlayerMoveSource::AnyTime;
				}
				StringView number = name.exceptPrefix(Prefix);
				if (number.empty() || number.size() > 3 || (number[0] == '0' && number.size() > 1)) {
					return PlayerMoveSource::AnyTime;
				}
				std::int32_t id = 0;
				for (char c : number) {
					if (c < '0' || c > '9') {
						return PlayerMoveSource::AnyTime;
					}
					id = id * 10 + (c - '0');
				}
				return (id < MaxCallbacks ? id : PlayerMoveSource::AnyTime);
			}

			void CollectMovingProperties()
			{
				asITypeInfo* playerType = _engine->GetTypeInfoByName("jjPLAYER");
				if (playerType == nullptr) {
					return;
				}
				_playerTypeId = playerType->GetTypeId();
				for (asUINT i = 0; i < playerType->GetPropertyCount(); i++) {
					const char* name = nullptr;
					int offset = 0;
					if (playerType->GetProperty(i, &name, nullptr, nullptr, nullptr, &offset) >= 0 && name != nullptr) {
						for (StringView item : MovingProperties) {
							if (item == name) {
								_movingOffsets.push_back(offset);
							}
						}
					}
				}
			}

			bool IsMovingProperty(std::int32_t typeId, std::int32_t offset) const
			{
				constexpr std::int32_t TypeMask = asTYPEID_MASK_OBJECT | asTYPEID_MASK_SEQNBR;
				if (_playerTypeId < 0 || (typeId & TypeMask) != (_playerTypeId & TypeMask)) {
					return false;
				}
				return std::find(_movingOffsets.begin(), _movingOffsets.end(), offset) != _movingOffsets.end();
			}

			void CollectUnknownVariables()
			{
				for (asUINT i = 0; i < _engine->GetGlobalPropertyCount(); i++) {
					const char* name = nullptr;
					void* pointer = nullptr;
					if (_engine->GetGlobalPropertyByIndex(i, &name, nullptr, nullptr, nullptr, nullptr, &pointer) >= 0 && name != nullptr) {
						for (StringView item : UnknownVariables) {
							if (item == name) {
								_unknownVariables.push_back(pointer);
							}
						}
					}
				}
			}

			static bool IsUnknownFunction(asIScriptFunction* func)
			{
				StringView objectName = func->GetObjectName();
				if (objectName == "jjRNG"_s) {
					return true;
				}
				if (objectName == "jjSTREAM"_s && func->GetFuncType() == asFUNC_SYSTEM && func->GetParamCount() == 1 && StringView(func->GetName()).hasPrefix('$')) {
					// From a file
					return true;
				}
				StringView name = func->GetName();
				for (StringView item : UnknownFunctions) {
					if (item == name) {
						return true;
					}
				}
				return false;
			}

			static PlayerStateFlags GetStateFlags(asIScriptFunction* func)
			{
				StringView objectName = func->GetObjectName();
				StringView name = func->GetName();
				for (const auto& item : StateFunctions) {
					if (item.Name == name && item.ObjectName == objectName) {
						return item.Flags;
					}
				}
				return PlayerStateFlags::None;
			}

			static void AddTarget(FunctionInfo& info, TargetType type, float x, float y)
			{
				PlayerMoveTarget target = { type, x, y };
				if (std::find(info.Targets.begin(), info.Targets.end(), target) == info.Targets.end()) {
					info.Targets.push_back(target);
				}
			}

			void AddCall(FunctionInfo& info, asIScriptFunction* called)
			{
				if (called == nullptr) {
					return;
				}
				std::int32_t id = called->GetId();
				std::int32_t index = (called->GetFuncType() == asFUNC_SCRIPT && id >= 0 && id < std::int32_t(_functionById.size()) ? _functionById[id] : -1);
				if (index >= 0) {
					info.Calls.push_back(index);
					_functions[index].IsCalled = true;
					return;
				}
				// A virtual method, any one of the same name can be meant
				StringView name = called->GetName();
				for (std::size_t i = 0; i < _functions.size(); i++) {
					if (_functions[i].Function->GetObjectName() != nullptr && name == _functions[i].Function->GetName()) {
						info.Calls.push_back(std::int32_t(i));
						_functions[i].IsCalled = true;
					}
				}
			}

			// A handle of the function is taken, so it can be called at any time later
			void AddHandle(FunctionInfo& info, asIScriptFunction* func)
			{
				if (func == nullptr) {
					return;
				}
				if (func->GetFuncType() == asFUNC_SYSTEM) {
					info.HasUnknownInputs |= IsUnknownFunction(func);
					info.StateFlags |= GetStateFlags(func);
					if (const CalledFunction* called = FindCalledFunction(func)) {
						// Its parameters aren't known then, and neither is when it's called
						info.Flags |= called->Flags;
						if (called->Type != CallType::Always && called->Type != CallType::NamedFunction) {
							info.Flags |= PlayerMoveFlags::AnyPosition;
						}
						info.IsRoot = true;
					}
					return;
				}
				std::size_t firstCall = info.Calls.size();
				AddCall(info, func);
				for (std::size_t i = firstCall; i < info.Calls.size(); i++) {
					_functions[info.Calls[i]].IsRoot = true;
				}
			}

			// Returns the number of slots each parameter takes on the stack, `false` if it can't be told
			bool GetParamSlots(asIScriptFunction* func, SmallVectorImpl<std::int32_t>& slots) const
			{
				for (asUINT i = 0; i < func->GetParamCount(); i++) {
					int typeId = 0;
					asDWORD flags = 0;
					if (func->GetParam(i, &typeId, &flags) < 0 || typeId <= 0) {
						return false;
					}
					if ((flags & asTM_INOUTREF) != 0) {
						slots.push_back(AS_PTR_SIZE);
					} else {
						std::int32_t size = _engine->GetSizeOfPrimitiveType(typeId);
						slots.push_back(size <= 0 ? AS_PTR_SIZE : (size + 3) / 4);
					}
				}
				return true;
			}

			void AddSystemCall(FunctionInfo& info, asIScriptFunction* func, ArrayView<const Slot> params)
			{
				const CalledFunction* called = FindCalledFunction(func);
				info.HasUnknownInputs |= IsUnknownFunction(func);
				info.StateFlags |= GetStateFlags(func);
				info.AddsObjects |= (called != nullptr && called->Type == CallType::AddObject);
				if (called == nullptr) {
					return;
				}

				auto isKnown = [&params](std::size_t index) {
					return (index < params.size() && params[index].IsKnown);
				};
				auto getInt = [&params](std::size_t index) {
					return std::int32_t(params[index].Value);
				};
				auto getFloat = [&params](std::size_t index) {
					float value;
					std::memcpy(&value, &params[index].Value, sizeof(value));
					return value;
				};

				info.Flags |= called->Flags;
				switch (called->Type) {
					case CallType::Always:
						break;
					case CallType::Acceleration: {
						// It fades out quickly, a small one still fits under the highest speed together with the limited one
						constexpr float MaxAcceleration = 16.0f;
						if (!isKnown(0) || !(std::abs(getFloat(0)) <= MaxAcceleration)) {
							info.Flags |= PlayerMoveFlags::AnyPosition;
						}
						break;
					}
					case CallType::Spring: {
						// The strongest spring of the game has 32
						constexpr float MaxSpringSpeed = 40.0f;
						if (!isKnown(0) || !isKnown(1) || !(std::abs(getFloat(0)) <= MaxSpringSpeed) || !(std::abs(getFloat(1)) <= MaxSpringSpeed)) {
							info.Flags |= PlayerMoveFlags::AnyPosition;
						}
						break;
					}
					case CallType::SuckerTube:
						// The fourth one is whether it leads through walls
						if (!isKnown(3) || (params[3].Value & 0xFF) != 0) {
							info.Flags |= PlayerMoveFlags::Walls;
						}
						break;
					case CallType::PositionX:
						if (isKnown(0)) {
							AddTarget(info, TargetType::PositionX, getFloat(0), 0.0f);
						} else {
							info.Flags |= PlayerMoveFlags::AnyPositionX;
						}
						break;
					case CallType::PositionY:
						if (isKnown(0)) {
							AddTarget(info, TargetType::PositionY, 0.0f, getFloat(0));
						} else {
							info.Flags |= PlayerMoveFlags::AnyPositionY;
						}
						break;
					case CallType::Offset:
						if (isKnown(0) && isKnown(1)) {
							AddTarget(info, TargetType::Offset, float(getInt(0)), float(getInt(1)));
						} else {
							info.Flags |= PlayerMoveFlags::AnyPosition;
						}
						break;
					case CallType::WarpToTile:
						if (isKnown(0) && isKnown(1)) {
							AddTarget(info, TargetType::Tile, float(getInt(0)), float(getInt(1)));
						} else {
							info.Flags |= PlayerMoveFlags::AnyPosition;
						}
						break;
					case CallType::WarpToID:
						if (isKnown(0)) {
							AddTarget(info, TargetType::Warp, float(getInt(0) & 0xFF), 0.0f);
						} else {
							AddTarget(info, TargetType::AnyWarp, 0.0f, 0.0f);
						}
						break;
					case CallType::EventSet:
						// A new warp leads to any of the targets, but a new target can be anywhere
						if (!isKnown(2) || (getInt(2) & 0xFF) == Legacy::areaWARPTARGET) {
							info.Flags |= PlayerMoveFlags::AnyPosition;
						} else if ((getInt(2) & 0xFF) == Legacy::areaWARP) {
							AddTarget(info, TargetType::AnyWarp, 0.0f, 0.0f);
						}
						break;
					case CallType::AddObject:
						// The server knows about its own objects, but a client can create one only for itself
						if (!isKnown(0) || CanObjectMovePlayers(getInt(0) & 0xFF)) {
							info.Flags |= PlayerMoveFlags::Speed;
						}
						break;
					case CallType::NamedFunction: {
						int typeId = 0;
						if (func->GetParam(0, &typeId) < 0 || (typeId & asTYPEID_OBJHANDLE) == 0) {
							_callsByName = true;
						}
						break;
					}
				}
			}

			static bool CanObjectMovePlayers(std::int32_t eventId)
			{
				switch (eventId) {
					case Legacy::aREDSPRING:
					case Legacy::aGREENSPRING:
					case Legacy::aBLUESPRING:
					case Legacy::aHREDSPRING:
					case Legacy::aHGREENSPRING:
					case Legacy::aHBLUESPRING:
					case Legacy::aFRUITPLATFORM:
					case Legacy::aBOLLPLATFORM:
					case Legacy::aGRASSPLATFORM:
					case Legacy::aPINKPLATFORM:
					case Legacy::aSONICPLATFORM:
					case Legacy::aSPIKEPLATFORM:
					case Legacy::aSWINGVINE:
					case Legacy::aBRIDGE:
					case Legacy::aCARROTUSPOLE:
					case Legacy::aROCK:
					case Legacy::aCOPTER:
					case Legacy::aAIRBOARD:
					case Legacy::aAIRBOARDGENERATOR:
						return true;
					default:
						return false;
				}
			}

			void AnalyzeFunction(FunctionInfo& info)
			{
				asUINT length = 0;
				asDWORD* code = info.Function->GetByteCode(&length);
				if (code == nullptr) {
					return;
				}

				// Values known in one branch don't have to apply where the branches meet
				SmallVector<bool, 0> isJumpTarget;
				isJumpTarget.resize(length + 1, false);
				for (asUINT pos = 0; pos < length; ) {
					asEBCInstr instr = asEBCInstr(*(asBYTE*)&code[pos]);
					std::int32_t size = asBCTypeSize[asBCInfo[instr].type];
					if (size <= 0) {
						break;
					}
					if (IsJump(instr)) {
						std::int64_t target = std::int64_t(pos) + size + asBC_INTARG(&code[pos]);
						if (target >= 0 && target <= std::int64_t(length)) {
							isJumpTarget[std::size_t(target)] = true;
						}
					}
					pos += size;
				}

				// Constant values of local variables, and the stack with its top at the end. A parameter is constant only if
				// it was set in the same uninterrupted part of the code.
				SmallVector<std::pair<std::int32_t, std::uint32_t>, 16> variables;
				SmallVector<Slot, 32> stack;

				auto forget = [&variables](std::int32_t variable) {
					for (std::size_t i = 0; i < variables.size(); i++) {
						if (variables[i].first == variable) {
							variables.erase(variables.begin() + i);
							break;
						}
					}
				};
				auto push = [&stack](std::int32_t count) {
					for (std::int32_t i = 0; i < count; i++) {
						stack.push_back({});
					}
				};
				auto pop = [&stack](std::int32_t count) {
					stack.resize(std::size_t(std::max<std::int32_t>(std::int32_t(stack.size()) - count, 0)));
				};

				for (asUINT pos = 0; pos < length; ) {
					asDWORD* current = &code[pos];
					asEBCInstr instr = asEBCInstr(*(asBYTE*)current);
					const asSBCInfo& instrInfo = asBCInfo[instr];
					std::int32_t size = asBCTypeSize[instrInfo.type];
					if (size <= 0) {
						// Unknown instruction, whatever follows can't be read
						info.Flags |= PlayerMoveFlags::AnyPosition;
						info.IsRoot = true;
						break;
					}
					if (isJumpTarget[pos]) {
						variables.clear();
						stack.clear();
					}

					switch (instr) {
						case asBC_PshC4:
							stack.push_back({ true, asBC_DWORDARG(current) });
							break;
						case asBC_PshV4: {
							Slot slot;
							for (const auto& [variable, value] : variables) {
								if (variable == asBC_SWORDARG0(current)) {
									slot = { true, value };
								}
							}
							stack.push_back(slot);
							break;
						}
						case asBC_SetV1:
						case asBC_SetV2:
						case asBC_SetV4:
							forget(asBC_SWORDARG0(current));
							variables.push_back({ asBC_SWORDARG0(current), asBC_DWORDARG(current) });
							break;

						case asBC_CALLSYS:
						case asBC_Thiscall1: {
							asIScriptFunction* called = _engine->GetFunctionById(asBC_INTARG(current));
							SmallVector<std::int32_t, 16> paramSlots;
							bool isReadable = (called != nullptr && GetParamSlots(called, paramSlots));
							if (called != nullptr) {
								// The object is on the top, followed by the parameters from the first one
								SmallVector<Slot, 16> params;
								std::int32_t used = (called->GetObjectName() != nullptr ? AS_PTR_SIZE : 0);
								if (isReadable) {
									for (std::int32_t slots : paramSlots) {
										std::int32_t index = std::int32_t(stack.size()) - 1 - used;
										params.push_back(slots == 1 && index >= 0 ? stack[index] : Slot{});
										used += slots;
									}
								}
								AddSystemCall(info, called, params);
								// The type of a delegate isn't public, AngelScript asserts when its ID is asked for
								int returnTypeId = (called->GetName() == "$dlgte"_s ? asTYPEID_APPOBJECT : called->GetReturnTypeId());
								if (isReadable && (returnTypeId & asTYPEID_MASK_OBJECT) == 0) {
									pop(used);
								} else if (isReadable && (returnTypeId & asTYPEID_OBJHANDLE) != 0) {
									pop(used);
								} else {
									stack.clear();
								}
							} else {
								stack.clear();
							}
							// It could get a reference to any of them
							variables.clear();
							break;
						}
						case asBC_CALL:
						case asBC_CALLINTF:
							AddCall(info, _engine->GetFunctionById(asBC_INTARG(current)));
							variables.clear();
							stack.clear();
							break;
						case asBC_ALLOC: {
							std::int32_t constructorId = asBC_INTARG(current + AS_PTR_SIZE);
							asIScriptFunction* constructor = (constructorId != 0 ? _engine->GetFunctionById(constructorId) : nullptr);
							if (constructor != nullptr && constructor->GetFuncType() == asFUNC_SYSTEM) {
								info.HasUnknownInputs |= IsUnknownFunction(constructor);
							} else {
								AddCall(info, constructor);
							}
							variables.clear();
							stack.clear();
							break;
						}
						case asBC_FuncPtr:
							AddHandle(info, reinterpret_cast<asIScriptFunction*>(asBC_PTRARG(current)));
							push(AS_PTR_SIZE);
							break;
						case asBC_CALLBND:
							// A function of another module
							info.Flags |= PlayerMoveFlags::AnyPosition;
							info.IsRoot = true;
							variables.clear();
							stack.clear();
							break;

						default:
							if ((instrInfo.type == asBCTYPE_PTR_ARG || instrInfo.type == asBCTYPE_PTR_DW_ARG || instrInfo.type == asBCTYPE_wW_PTR_ARG ||
								 instrInfo.type == asBCTYPE_rW_PTR_ARG) && std::find(_unknownVariables.begin(), _unknownVariables.end(),
									reinterpret_cast<const void*>(asBC_PTRARG(current))) != _unknownVariables.end()) {
								info.HasUnknownInputs = true;
							}
							// The first parameter of a function is accessed in the same way as an object by its own method
							if (((instr == asBC_ADDSi || instr == asBC_LoadThisR) && IsMovingProperty(asBC_INTARG(current), asBC_SWORDARG0(current))) ||
								(instr == asBC_LoadRObjR && IsMovingProperty(asBC_INTARG(current + 1), asBC_SWORDARG1(current)))) {
								info.Flags |= PlayerMoveFlags::Speed;
							}
							if (IsJump(instr) || instr == asBC_JMPP || instr == asBC_RET || instr == asBC_CallPtr || instrInfo.stackInc == 0xFFFF) {
								variables.clear();
								stack.clear();
								break;
							}
							if (HasVariableFirst(instrInfo.type)) {
								// It may be changed by it, a longer value takes also the neighboring ones
								std::int32_t variable = asBC_SWORDARG0(current);
								forget(variable);
								forget(variable - 1);
								forget(variable + 1);
							}
							if (instr == asBC_SwapPtr) {
								pop(2 * AS_PTR_SIZE);
								push(2 * AS_PTR_SIZE);
							} else if (instrInfo.stackInc > 0) {
								push(instrInfo.stackInc);
							} else if (instrInfo.stackInc < 0) {
								pop(-instrInfo.stackInc);
							}
							break;
					}
					pos += size;
				}
			}

			static bool IsJump(asEBCInstr instr)
			{
				switch (instr) {
					case asBC_JMP:
					case asBC_JZ:
					case asBC_JNZ:
					case asBC_JS:
					case asBC_JNS:
					case asBC_JP:
					case asBC_JNP:
					case asBC_JLowZ:
					case asBC_JLowNZ:
						return true;
					default:
						return false;
				}
			}

			static bool HasVariableFirst(asEBCType type)
			{
				switch (type) {
					case asBCTYPE_wW_ARG:
					case asBCTYPE_rW_ARG:
					case asBCTYPE_rW_DW_ARG:
					case asBCTYPE_wW_rW_rW_ARG:
					case asBCTYPE_wW_QW_ARG:
					case asBCTYPE_wW_rW_ARG:
					case asBCTYPE_wW_DW_ARG:
					case asBCTYPE_wW_rW_DW_ARG:
					case asBCTYPE_rW_rW_ARG:
					case asBCTYPE_wW_W_ARG:
					case asBCTYPE_rW_QW_ARG:
					case asBCTYPE_rW_W_DW_ARG:
					case asBCTYPE_rW_DW_DW_ARG:
						return true;
					default:
						return false;
				}
			}

			// Adds everything that can happen when the function is called
			void CollectReachable(std::int32_t first, PlayerMoveSource& source, SmallVectorImpl<bool>& isVisited) const
			{
				SmallVector<std::int32_t, 32> queue;
				if (!isVisited[first]) {
					isVisited[first] = true;
					queue.push_back(first);
				}
				while (!queue.empty()) {
					const FunctionInfo& info = _functions[queue.back()];
					queue.pop_back();
					source.Flags |= info.Flags;
					for (const auto& target : info.Targets) {
						if (std::find(source.Targets.begin(), source.Targets.end(), target) == source.Targets.end()) {
							source.Targets.push_back(target);
						}
					}
					for (std::int32_t index : info.Calls) {
						if (!isVisited[index]) {
							isVisited[index] = true;
							queue.push_back(index);
						}
					}
				}
			}

			static bool CanBeCalledByName(asIScriptFunction* func)
			{
				if (func->GetObjectName() != nullptr || func->GetParamCount() > 1) {
					return false;
				}
				int typeId = 0;
				return (func->GetParamCount() == 0 || (func->GetParam(0, &typeId) >= 0 && (typeId & asTYPEID_OBJHANDLE) != 0));
			}

			// Behaviors of objects run only on the server, so it knows what they do to the player
			static bool IsBehavior(const FunctionInfo& info)
			{
				if (!info.IsRoot) {
					return false;
				}
				if (info.Function->GetObjectType() != nullptr) {
					return true;
				}
				int typeId = 0;
				if (info.Function->GetParam(0, &typeId) < 0 || (typeId & asTYPEID_OBJHANDLE) == 0) {
					return false;
				}
				asITypeInfo* type = info.Function->GetEngine()->GetTypeInfoById(typeId);
				return (type != nullptr && type->GetName() == "jjOBJ"_s && !StringView(info.Function->GetName()).hasPrefix("on"_s));
			}

			static bool ChangesPosition(const FunctionInfo& info)
			{
				return ((info.Flags & PositionFlags) != PlayerMoveFlags::None || !info.Targets.empty());
			}

			void CollectReachable(std::int32_t first, SmallVectorImpl<bool>& isVisited) const
			{
				SmallVector<std::int32_t, 32> queue;
				if (!isVisited[first]) {
					isVisited[first] = true;
					queue.push_back(first);
				}
				while (!queue.empty()) {
					const FunctionInfo& info = _functions[queue.back()];
					queue.pop_back();
					for (std::int32_t index : info.Calls) {
						if (!isVisited[index] && !IsBehavior(_functions[index])) {
							isVisited[index] = true;
							queue.push_back(index);
						}
					}
				}
			}

			void UpdateRepeatability(PlayerMoves& result) const
			{
				SmallVector<bool, 0> isRepeated, isOther;
				isRepeated.resize(_functions.size(), false);
				isOther.resize(_functions.size(), false);
				bool behaviorsChangePosition = false;
				for (std::size_t i = 0; i < _functions.size(); i++) {
					const FunctionInfo& info = _functions[i];
					if (IsBehavior(info)) {
						SmallVector<bool, 0> isVisited;
						isVisited.resize(_functions.size(), false);
						CollectReachable(std::int32_t(i), isVisited);
						for (std::size_t j = 0; j < _functions.size(); j++) {
							behaviorsChangePosition |= (isVisited[j] && ChangesPosition(_functions[j]));
						}
						continue;
					}
					StringView name = info.Function->GetName();
					bool isMethod = (info.Function->GetObjectType() != nullptr);
					bool isHook = (!isMethod && (name.hasPrefix("on"_s) || name.hasPrefix("On"_s)) && info.CallbackId == PlayerMoveSource::AnyTime);
					bool isRepeatedHook = (!isMethod && info.CallbackId != PlayerMoveSource::AnyTime);
					for (StringView item : RepeatedHooks) {
						isRepeatedHook |= (!isMethod && item == name);
					}
					if (isRepeatedHook || (!isHook && (!info.IsCalled || (_callsByName && CanBeCalledByName(info.Function))))) {
						CollectReachable(std::int32_t(i), isRepeated);
					} else if (isHook) {
						CollectReachable(std::int32_t(i), isOther);
					}
				}

				result.CanBeRepeated = true;
				for (std::size_t i = 0; i < _functions.size(); i++) {
					const FunctionInfo& info = _functions[i];
					if (isOther[i] && ChangesPosition(info)) {
						result.CanBeRepeated = false;
					}
					if (isRepeated[i]) {
						result.HasUnknownInputs |= info.HasUnknownInputs;
						if (info.AddsObjects && behaviorsChangePosition) {
							// The object can be only on the client, so the server doesn't run it
							result.CanBeRepeated = false;
						}
					}
				}
			}

			// Everything that runs on the machine of the player, only the server runs the behaviors of objects and `onObjectHit()`
			void UpdateLocalState(PlayerMoves& result) const
			{
				SmallVector<bool, 0> isVisited;
				isVisited.resize(_functions.size(), false);
				SmallVector<std::int32_t, 32> queue;
				auto add = [&](std::int32_t index) {
					if (!isVisited[index]) {
						isVisited[index] = true;
						queue.push_back(index);
					}
				};
				for (std::size_t i = 0; i < _functions.size(); i++) {
					const FunctionInfo& info = _functions[i];
					if (info.Function->GetObjectType() != nullptr || IsBehavior(info) || info.Function->GetName() == "onObjectHit"_s) {
						continue;
					}
					if (info.IsRoot || info.CallbackId != PlayerMoveSource::AnyTime || (_callsByName && CanBeCalledByName(info.Function))) {
						add(std::int32_t(i));
					}
				}
				while (!queue.empty()) {
					const FunctionInfo& info = _functions[queue.back()];
					queue.pop_back();
					result.LocalState |= info.StateFlags;
					for (std::int32_t index : info.Calls) {
						// Methods of a class with a behavior can be called by the rest of the script too
						if (_functions[index].Function->GetObjectType() != nullptr || !IsBehavior(_functions[index])) {
							add(index);
						}
					}
				}
			}

			PlayerMoves CollectSources()
			{
				SmallVector<bool, 0> isVisited, isVisitedByCallback;
				isVisited.resize(_functions.size(), false);
				isVisitedByCallback.resize(_functions.size(), false);

				PlayerMoveSource anyTime;
				for (std::size_t i = 0; i < _functions.size(); i++) {
					const FunctionInfo& info = _functions[i];
					bool isCallback = (info.CallbackId != PlayerMoveSource::AnyTime);
					if (info.IsRoot || (!info.IsCalled && !isCallback) || (_callsByName && !isCallback && CanBeCalledByName(info.Function))) {
						CollectReachable(std::int32_t(i), anyTime, isVisited);
					}
				}

				SmallVector<PlayerMoveSource, 0> callbacks;
				for (std::size_t i = 0; i < _functions.size(); i++) {
					if (_functions[i].CallbackId != PlayerMoveSource::AnyTime) {
						PlayerMoveSource& source = callbacks.emplace_back();
						source.CallbackId = _functions[i].CallbackId;
						SmallVector<bool, 0> isVisitedNow;
						isVisitedNow.resize(_functions.size(), false);
						CollectReachable(std::int32_t(i), source, isVisitedNow);
						for (std::size_t j = 0; j < _functions.size(); j++) {
							isVisitedByCallback[j] |= isVisitedNow[j];
						}
					}
				}

				// Functions that only call each other
				for (std::size_t i = 0; i < _functions.size(); i++) {
					if (!isVisited[i] && !isVisitedByCallback[i]) {
						CollectReachable(std::int32_t(i), anyTime, isVisited);
					}
				}

				PlayerMoves result;
				auto add = [&result](PlayerMoveSource&& source) {
					if (source.Targets.size() > MaxTargets) {
						source.Flags |= PlayerMoveFlags::AnyPosition;
					}
					if ((source.Flags & PlayerMoveFlags::AnyPosition) == PlayerMoveFlags::AnyPosition) {
						source.Targets.clear();
					}
					if (source.Flags != PlayerMoveFlags::None || !source.Targets.empty()) {
						result.AllFlags |= source.Flags;
						result.Sources.push_back(Death::move(source));
					}
				};
				bool canChangeEvents = ((anyTime.Flags & PlayerMoveFlags::Events) == PlayerMoveFlags::Events);
				for (const auto& source : callbacks) {
					canChangeEvents |= ((source.Flags & PlayerMoveFlags::Events) == PlayerMoveFlags::Events);
				}
				if (canChangeEvents) {
					// It isn't known where the callbacks are then
					for (const auto& source : callbacks) {
						anyTime.Flags |= source.Flags;
						for (const auto& target : source.Targets) {
							anyTime.Targets.push_back(target);
						}
					}
					callbacks.clear();
				}
				add(Death::move(anyTime));
				for (auto& source : callbacks) {
					add(Death::move(source));
				}
				return result;
			}
		};
	}

	PlayerMoves PlayerMoveAnalyzer::Analyze(asIScriptEngine* engine, asIScriptModule* module)
	{
		return (engine != nullptr && module != nullptr ? Analyzer(engine, module).Run() : PlayerMoves{});
	}

	PlayerMoveFlags PlayerMoveAnalyzer::GetFlagsOfFunction(asIScriptFunction* func)
	{
		const CalledFunction* called = Analyzer::FindCalledFunction(func);
		return (called != nullptr ? called->Flags : PlayerMoveFlags::None);
	}

	bool PlayerMoves::CanChangePosition() const
	{
		constexpr PlayerMoveFlags PositionFlags = PlayerMoveFlags::AnyPosition | PlayerMoveFlags::AnyPositionX |
			PlayerMoveFlags::AnyPositionY | PlayerMoveFlags::Carries;
		for (const auto& source : Sources) {
			if ((source.Flags & PositionFlags) != PlayerMoveFlags::None || !source.Targets.empty()) {
				return true;
			}
		}
		return false;
	}
}

#endif
