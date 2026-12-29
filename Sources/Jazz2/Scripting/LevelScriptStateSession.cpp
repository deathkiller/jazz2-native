#if defined(WITH_ANGELSCRIPT)

#include "LevelScriptStateSession.h"
#include "Legacy/AnimationTables.h"
#include "Legacy/Animations.h"
#include "Legacy/Layers.h"
#include "Legacy/ObjectHost.h"
#include "Legacy/Objects.h"
#include "Legacy/Palette.h"
#include "Legacy/PixelMaps.h"
#include "Legacy/Player.h"
#include "Legacy/Stream.h"

#include "../ContentResolver.h"
#include "../LevelHandler.h"
#include "../StateArchive.h"
#include "../Actors/Player.h"
#include "../Actors/Enemies/Bosses/BossBase.h"
#include "../Events/EventMap.h"

#include <algorithm>
#include <functional>
#include <type_traits>

using namespace Death::IO;

namespace Jazz2::Scripting
{
	namespace
	{
		// How an object of the level kept with the script is found or made again
		enum class RootKind : std::uint8_t {
			EventMap,
			Generator,
			Script,
			ScriptOnly,
			Preset,
			Persistent
		};

		// The object had a view of a script, its fields are kept too
		constexpr std::uint8_t RootHasView = 0x80;
		// Larger images of scripts aren't kept, a state with one isn't restored
		constexpr std::uint64_t MaxKeptPixels = 16 * 1024 * 1024;
		// A handle to a template, to an object by its object ID, or to one that won't come back (inactive with the fields it had)
		constexpr std::uint8_t ObjectHandleKept = 0;
		constexpr std::uint8_t ObjectHandlePreset = 1;
		constexpr std::uint8_t ObjectHandleGone = 2;

		const char* const VarNames[16] = {
			"var0", "var1", "var2", "var3", "var4", "var5", "var6", "var7",
			"var8", "var9", "var10", "var11", "var12", "var13", "var14", "var15"
		};
	}

	const LevelScriptLoader::StateSession::TypeHandler LevelScriptLoader::StateSession::TypeHandlers[] = {
		{ "jjPLAYER", &StateSession::SavePlayerHandle, &StateSession::RestorePlayerHandle, &StateSession::GetPlayerParts, nullptr,
			&StateSession::SavePlayerRoot, &StateSession::RestorePlayerRoot, false },
		{ "jjANIMSET", &StateSession::SaveAnimationHandle<Legacy::jjANIMSET>, &StateSession::RestoreAnimationHandle<Legacy::jjANIMSET>,
			nullptr, nullptr, nullptr, nullptr, false },
		{ "jjANIMATION", &StateSession::SaveAnimationHandle<Legacy::jjANIMATION>, &StateSession::RestoreAnimationHandle<Legacy::jjANIMATION>,
			nullptr, nullptr, nullptr, nullptr, false },
		{ "jjANIMFRAME", &StateSession::SaveAnimationHandle<Legacy::jjANIMFRAME>, &StateSession::RestoreAnimationHandle<Legacy::jjANIMFRAME>,
			nullptr, nullptr, nullptr, nullptr, false },
		{ "jjLAYER", &StateSession::SaveLayerHandle, &StateSession::RestoreLayerHandle, nullptr, nullptr, nullptr, nullptr, false },
		{ "jjPARTICLE", &StateSession::SaveParticleHandle, &StateSession::RestoreParticleHandle, nullptr, nullptr, nullptr, nullptr, false },
		{ "jjOBJ", &StateSession::SaveObjectHandle, &StateSession::RestoreObjectHandle, &StateSession::GetObjectParts,
			&StateSession::GetGoneObjectParts, &StateSession::SaveObjectRoot, &StateSession::RestoreObjectRoot, false },
		{ "jjPIXELMAP", &StateSession::SavePixelMap, &StateSession::RestorePixelMap, nullptr, nullptr, nullptr, nullptr, true },
		{ "jjSTREAM", &StateSession::SaveStream, &StateSession::RestoreStream, nullptr, nullptr, nullptr, nullptr, true },
		{ "jjBEHAVIOR", nullptr, nullptr, &StateSession::GetBehaviorParts, nullptr, nullptr, nullptr, false },
		{ "jjPAL", nullptr, nullptr, nullptr, nullptr, &StateSession::SavePaletteRoot, &StateSession::RestorePaletteRoot, false }
	};

	LevelScriptLoader::StateSession::StateSession(LevelScriptLoader& loader, bool saving)
		: _loader(loader), _saving(saving)
	{
		asIScriptEngine* engine = loader.GetEngine();
		_behaviorTypeId = engine->GetTypeIdByDecl("jjBEHAVIOR");
		_behaviorFunctionTypeId = engine->GetTypeIdByDecl("jjVOIDFUNCOBJ@");
		_behaviorInterfaceTypeId = engine->GetTypeIdByDecl("jjBEHAVIORINTERFACE@");
		_timerCallbackTypeId = engine->GetTypeIdByDecl("jjVOIDFUNC@");
		_stringTypeId = engine->GetTypeIdByDecl("string");
	}

	LevelScriptLoader::StateSession::~StateSession()
	{
		for (auto& [id, view] : _goneObjectViews) {
			view->Release();
		}
	}

	const LevelScriptLoader::StateSession::TypeHandler* LevelScriptLoader::StateSession::HandlerOf(asITypeInfo* type)
	{
		auto it = _handlers.find(type);
		if (it != _handlers.end()) {
			return it->second;
		}
		const TypeHandler* handler = nullptr;
		StringView name = type->GetName();
		for (const TypeHandler& candidate : TypeHandlers) {
			if (name == candidate.TypeName) {
				handler = &candidate;
				break;
			}
		}
		_handlers.emplace(type, handler);
		return handler;
	}

	bool LevelScriptLoader::StateSession::SaveAppHandle(void* object, asITypeInfo* type, Stream& dest)
	{
		const TypeHandler* handler = HandlerOf(type);
		return (handler != nullptr && handler->SaveHandle != nullptr && (this->*handler->SaveHandle)(object, dest));
	}

	void* LevelScriptLoader::StateSession::RestoreAppHandle(asITypeInfo* type, Stream& src, bool& owned)
	{
		owned = false;
		const TypeHandler* handler = HandlerOf(type);
		return (handler != nullptr && handler->RestoreHandle != nullptr ? (this->*handler->RestoreHandle)(src, owned) : nullptr);
	}

	bool LevelScriptLoader::StateSession::IsStoredByContent(asITypeInfo* type)
	{
		const TypeHandler* handler = HandlerOf(type);
		return (handler != nullptr && handler->IsByContent);
	}

	bool LevelScriptLoader::StateSession::GetAppParts(void* object, asITypeInfo* type, SmallVectorImpl<AppPart>& parts)
	{
		const TypeHandler* handler = HandlerOf(type);
		return (handler != nullptr && handler->GetParts != nullptr && (this->*handler->GetParts)(object, parts));
	}

	bool LevelScriptLoader::StateSession::GetHandleParts(void* object, asITypeInfo* type, SmallVectorImpl<AppPart>& parts)
	{
		const TypeHandler* handler = HandlerOf(type);
		return (handler != nullptr && handler->GetHandleParts != nullptr && (this->*handler->GetHandleParts)(object, parts));
	}

	bool LevelScriptLoader::StateSession::SaveAppRoot(const AppRoot& root, Stream& dest)
	{
		const TypeHandler* handler = HandlerOf(root.Type);
		return (handler != nullptr && handler->SaveRoot != nullptr && (this->*handler->SaveRoot)(root, dest));
	}

	void* LevelScriptLoader::StateSession::RestoreAppRoot(asITypeInfo* type, Stream& src)
	{
		const TypeHandler* handler = HandlerOf(type);
		return (handler != nullptr && handler->RestoreRoot != nullptr ? (this->*handler->RestoreRoot)(src) : nullptr);
	}

	void LevelScriptLoader::StateSession::EnumerateAppRoots(SmallVectorImpl<AppRoot>& roots)
	{
		asIScriptEngine* engine = _loader.GetEngine();
		// The palette in use, the layers are kept in a section of their own
		if (asITypeInfo* palType = engine->GetTypeInfoByName("jjPAL")) {
			roots.push_back({ &_loader.jjPalette, palType, 0 });
		}
		// What only scripts see of the players (the timer, boss, sprite mode)
		if (asITypeInfo* playerType = engine->GetTypeInfoByName("jjPLAYER")) {
			for (auto& [index, player] : _loader._playerBackingStore) {
				roots.push_back({ player.get(), playerType, std::int32_t(index) });
			}
		}

		asITypeInfo* objType = engine->GetTypeInfoByName("jjOBJ");
		if (objType == nullptr) {
			return;
		}
		// Templates of the objects first, the objects are made of them, a template is told by a negative key
		for (std::int32_t i = 0; i < std::int32_t(arraySize(_loader._objectPresets)); i++) {
			if (_loader._objectPresets[i] != nullptr) {
				roots.push_back({ _loader._objectPresets[i], objType, -1 - i });
			}
		}
		// An object without a view of its own is kept by its object ID only
		for (std::int32_t i = 1; i < std::int32_t(_loader._objectSlots.size()); i++) {
			if (IsObjectSlotKept(i)) {
				roots.push_back({ _loader._objectSlots[i].Object, objType, i });
			}
		}
	}

	bool LevelScriptLoader::StateSession::IsObjectSlotKept(std::int32_t objectId) const
	{
		const ObjectSlot& slot = _loader._objectSlots[objectId];
		std::shared_ptr<Actors::ActorBase> actor = slot.Actor.lock();
		if (actor == nullptr || actor->GetState(Actors::ActorState::IsDestroyed) || runtime_cast<Actors::Player>(actor.get()) != nullptr) {
			return false;
		}
		// Objects of the level, those a script made or goes on with alone (a broken crate), and those the level keeps by their kind (bullets)
		bool fromLevel = ((actor->GetState() & (Actors::ActorState::IsCreatedFromEventMap | Actors::ActorState::IsFromGenerator)) != Actors::ActorState::None);
		bool isScriptOnly = (slot.Object != nullptr && slot.Object->_wrapper != nullptr);
		if (actor->GetHealth() <= 0 && !isScriptOnly && actor->GetUpdateOverride() == nullptr && runtime_cast<Actors::Bosses::BossBase>(actor.get()) == nullptr) {
			// A crate that breaks gave its content already, the level leaves out what dies too. The level needs its boss to end.
			return false;
		}
		return (slot.CreatedByScript || isScriptOnly || fromLevel || (std::size_t(objectId) < _savedActorIndices.size() && _savedActorIndices[objectId] >= 0));
	}

	std::int32_t LevelScriptLoader::StateSession::PresetIndexOf(const Legacy::jjOBJ* obj) const
	{
		for (std::int32_t i = 0; i < std::int32_t(arraySize(_loader._objectPresets)); i++) {
			if (_loader._objectPresets[i] == obj) {
				return i;
			}
		}
		return -1;
	}

	bool LevelScriptLoader::StateSession::IsKeptObjectView(const Legacy::jjOBJ* obj) const
	{
		std::int32_t objectId = obj->objectID;
		return (objectId > 0 && objectId < std::int32_t(_loader._objectSlots.size()) && _loader._objectSlots[objectId].Object == obj &&
			IsObjectSlotKept(objectId));
	}

	bool LevelScriptLoader::StateSession::SavePlayerHandle(void* object, Stream& dest)
	{
		for (auto& [index, player] : _loader._playerBackingStore) {
			if (player.get() == object) {
				dest.WriteValue<std::uint8_t>(index);
				return true;
			}
		}
		return false;
	}

	void* LevelScriptLoader::StateSession::RestorePlayerHandle(Stream& src, bool& owned)
	{
		StateArchive ar(src, true);
		std::uint8_t index = 0;
		ar.Value(index);
		for (Actors::Player* player : _loader._levelHandler->_players) {
			if (!ar.HasError() && player->GetPlayerIndex() == index) {
				return _loader.GetPlayerBackingStore(player);
			}
		}
		return nullptr;
	}

	bool LevelScriptLoader::StateSession::GetPlayerParts(void* object, SmallVectorImpl<AppPart>& parts)
	{
		// What only scripts see, the rest is the player's and kept with it
		auto* player = static_cast<Legacy::jjPLAYER*>(object);
		parts.push_back({ "jumpStrength", &player->jumpStrength, asTYPEID_FLOAT });
		parts.push_back({ "warpID", &player->warpID, asTYPEID_INT32 });
		parts.push_back({ "bossNumber", &player->bossNumber, asTYPEID_INT32 });
		parts.push_back({ "boss", &player->boss, asTYPEID_INT32 });
		// A fight the script ended itself stays ended, though the area of the boss is still activated
		parts.push_back({ "bossActivated", &player->bossActive, asTYPEID_BOOL });
		parts.push_back({ "syncedBossActive", &player->_syncedBossActive, asTYPEID_BOOL });
		parts.push_back({ "syncedOnce", &player->_syncedOnce, asTYPEID_BOOL });
		parts.push_back({ "bossLostByDeath", &player->_bossLostByDeath, asTYPEID_BOOL });
		// The count `ammo` gives for a weapon of `jjWEAPON::infinite`, the player has unlimited ammo then (63 is unlimited for some scripts)
		static const char* const InfiniteAmmoNames[] = { "infiniteAmmo0", "infiniteAmmo1", "infiniteAmmo2", "infiniteAmmo3", "infiniteAmmo4",
			"infiniteAmmo5", "infiniteAmmo6", "infiniteAmmo7", "infiniteAmmo8", "infiniteAmmo9" };
		static_assert(arraySize(InfiniteAmmoNames) == std::size_t(WeaponType::Count), "A name for each weapon");
		for (std::size_t i = 0; i < arraySize(InfiniteAmmoNames); i++) {
			parts.push_back({ InfiniteAmmoNames[i], &player->_infiniteAmmo[i], asTYPEID_UINT16 });
		}
		parts.push_back({ "platform", &player->platform, asTYPEID_INT32 });
		parts.push_back({ "flag", &player->flag, asTYPEID_INT32 });
		parts.push_back({ "timerState", &player->_timerState, asTYPEID_UINT32 });
		parts.push_back({ "timerLeft", &player->_timerLeft, asTYPEID_FLOAT });
		parts.push_back({ "timerPersists", &player->_timerPersists, asTYPEID_BOOL });
		parts.push_back({ "timerCallback", &player->_timerCallback, _timerCallbackTypeId });
		parts.push_back({ "name", &player->_nameOverride, _stringTypeId });
		parts.push_back({ "spriteMode", &player->_spriteMode, asTYPEID_INT32 });
		parts.push_back({ "spriteParam", &player->_spriteParam, asTYPEID_INT32 });
		parts.push_back({ "lightType", &player->_lightType, asTYPEID_UINT32 });
		parts.push_back({ "light", &player->_light, asTYPEID_INT8 });
		parts.push_back({ "invisible", &player->_invisible, asTYPEID_BOOL });
		return true;
	}

	bool LevelScriptLoader::StateSession::SavePlayerRoot(const AppRoot& root, Stream& dest)
	{
		return SavePlayerHandle(root.Object, dest);
	}

	void* LevelScriptLoader::StateSession::RestorePlayerRoot(Stream& src)
	{
		bool owned = false;
		auto* backingStore = static_cast<Legacy::jjPLAYER*>(RestorePlayerHandle(src, owned));
		if (backingStore != nullptr) {
			// The restored function comes with a reference of its own
			backingStore->SetTimerCallback(nullptr);
		}
		return backingStore;
	}

	template<class T>
	bool LevelScriptLoader::StateSession::SaveAnimationHandle(void* object, Stream& dest)
	{
		dest.WriteVariableUint32(Legacy::AnimationTables::IndexOf(*static_cast<const T*>(object)));
		return true;
	}

	template<class T>
	void* LevelScriptLoader::StateSession::RestoreAnimationHandle(Stream& src, bool& owned)
	{
		StateArchive ar(src, true);
		std::uint32_t index = 0;
		ar.VariableUint32(index);
		if (ar.HasError()) {
			return nullptr;
		}
		Legacy::AnimationTables& tables = _loader.GetAnimationTables();
		T* result;
		if constexpr (std::is_same_v<T, Legacy::jjANIMSET>) {
			result = tables.GetSet(index);
		} else if constexpr (std::is_same_v<T, Legacy::jjANIMATION>) {
			result = tables.GetAnimation(index);
		} else {
			result = tables.GetFrame(index);
		}
		owned = (result != nullptr);
		return result;
	}

	bool LevelScriptLoader::StateSession::SaveLayerHandle(void* object, Stream& dest)
	{
		// The layers of the level and of scripts, which are kept in a section of their own
		auto* layer = static_cast<Legacy::jjLAYER*>(object);
		auto it = _loader._layerProxies.find(layer->_layerIndex);
		if (it == _loader._layerProxies.end() || it->second != layer) {
			return false;
		}
		dest.WriteVariableInt32(layer->_layerIndex);
		return true;
	}

	void* LevelScriptLoader::StateSession::RestoreLayerHandle(Stream& src, bool& owned)
	{
		StateArchive ar(src, true);
		std::int32_t index = -1;
		ar.VariableInt32(index);
		if (ar.HasError()) {
			return nullptr;
		}
		// A layer of a script can have another index now
		for (auto& [oldIndex, newIndex] : _restoredLayerIndices) {
			if (oldIndex == index) {
				index = newIndex;
				break;
			}
		}
		Legacy::jjLAYER* layer = _loader.GetLayerProxy(index);
		owned = (layer != nullptr);
		return layer;
	}

	bool LevelScriptLoader::StateSession::SaveParticleHandle(void* object, Stream& dest)
	{
		const auto* particle = static_cast<const Legacy::jjPARTICLE*>(object);
		const Legacy::jjPARTICLE* first = _loader._particles.get();
		std::less<const Legacy::jjPARTICLE*> less;
		if (first == nullptr || less(particle, first) || !less(particle, first + MaxParticles)) {
			return false;
		}
		dest.WriteVariableUint32(std::uint32_t(particle - first));
		return true;
	}

	void* LevelScriptLoader::StateSession::RestoreParticleHandle(Stream& src, bool& owned)
	{
		// The slots aren't counted, a handle is the slot itself
		StateArchive ar(src, true);
		std::uint32_t index = 0;
		ar.VariableUint32(index);
		if (ar.HasError() || index >= std::uint32_t(MaxParticles)) {
			return nullptr;
		}
		_loader.EnsureParticles(_loader.GetGameTick());
		return &_loader._particles[index];
	}

	bool LevelScriptLoader::StateSession::SaveObjectHandle(void* object, Stream& dest)
	{
		auto* obj = static_cast<Legacy::jjOBJ*>(object);
		std::int32_t presetIndex = PresetIndexOf(obj);
		if (presetIndex >= 0) {
			dest.WriteValue<std::uint8_t>(ObjectHandlePreset);
			dest.WriteValue<std::uint8_t>(std::uint8_t(presetIndex));
			return true;
		}
		// The objects get their IDs back (see OnAppRootsRestored()), the fields of one that won't come back follow (see GetGoneObjectParts())
		dest.WriteValue<std::uint8_t>(IsKeptObjectView(obj) ? ObjectHandleKept : ObjectHandleGone);
		dest.WriteVariableInt32(obj->objectID);
		return true;
	}

	void* LevelScriptLoader::StateSession::RestoreObjectHandle(Stream& src, bool& owned)
	{
		StateArchive ar(src, true);
		std::uint8_t tag = 0;
		ar.Value(tag);
		if (tag == ObjectHandlePreset) {
			std::uint8_t eventId = 0;
			ar.Value(eventId);
			Legacy::jjOBJ* preset = (ar.HasError() ? nullptr : _loader.GetObjectPreset(eventId));
			owned = (preset != nullptr);
			return preset;
		}
		std::int32_t objectId = 0;
		ar.VariableInt32(objectId);
		if (ar.HasError() || objectId < 0 || objectId > INT16_MAX) {
			return nullptr;
		}
		// Only an object that was restored, another one can have the ID now (a bullet wasn't kept)
		bool restored = std::any_of(_restoredObjectIds.begin(), _restoredObjectIds.end(),
			[objectId](const std::pair<std::int32_t, std::int32_t>& ids) { return ids.first == objectId; });
		if (tag == ObjectHandleKept && restored && objectId > 0 && objectId < std::int32_t(_loader._objectSlots.size()) &&
			!_loader._objectSlots[objectId].Actor.expired()) {
			return _loader.EnsureObjectView(objectId);
		}
		// One that's gone is inactive for whoever holds it, as in JJ2+, where a handle to an object never gets null
		for (auto& [id, goneView] : _goneObjectViews) {
			if (id == objectId) {
				return goneView;
			}
		}
		void* mem = asAllocMem(sizeof(Legacy::jjOBJ));
		Legacy::jjOBJ* view = new(mem) Legacy::jjOBJ();
		view->behavior = Legacy::aUNKNOWN;
		view->objectID = std::int16_t(objectId);
		_goneObjectViews.push_back({ objectId, view });
		return view;
	}

	void LevelScriptLoader::StateSession::AddObjectParts(Legacy::jjOBJ* obj, bool varsOnly, SmallVectorImpl<AppPart>& parts)
	{
		static_assert(sizeof(obj->_vars) / sizeof(obj->_vars[0]) == arraySize(VarNames));
		if (varsOnly) {
			for (std::size_t i = 0; i < arraySize(VarNames); i++) {
				parts.push_back({ VarNames[i], &obj->_vars[i], asTYPEID_INT32 });
			}
			return;
		}
		parts.push_back({ "behavior", &obj->behavior, _behaviorTypeId });
		parts.push_back({ "xOrg", &obj->xOrg, asTYPEID_FLOAT });
		parts.push_back({ "yOrg", &obj->yOrg, asTYPEID_FLOAT });
		parts.push_back({ "xPos", &obj->xPos, asTYPEID_FLOAT });
		parts.push_back({ "yPos", &obj->yPos, asTYPEID_FLOAT });
		parts.push_back({ "xSpeed", &obj->xSpeed, asTYPEID_FLOAT });
		parts.push_back({ "ySpeed", &obj->ySpeed, asTYPEID_FLOAT });
		parts.push_back({ "xAcc", &obj->xAcc, asTYPEID_FLOAT });
		parts.push_back({ "yAcc", &obj->yAcc, asTYPEID_FLOAT });
		parts.push_back({ "counter", &obj->counter, asTYPEID_INT32 });
		parts.push_back({ "curFrame", &obj->curFrame, asTYPEID_UINT32 });
		parts.push_back({ "age", &obj->age, asTYPEID_INT32 });
		parts.push_back({ "creator", &obj->creator, asTYPEID_INT32 });
		parts.push_back({ "curAnim", &obj->curAnim, asTYPEID_INT16 });
		parts.push_back({ "killAnim", &obj->killAnim, asTYPEID_UINT16 });
		parts.push_back({ "freeze", &obj->freeze, asTYPEID_UINT8 });
		parts.push_back({ "lightType", &obj->lightType, asTYPEID_UINT8 });
		parts.push_back({ "frameID", &obj->frameID, asTYPEID_INT8 });
		parts.push_back({ "noHit", &obj->noHit, asTYPEID_INT8 });
		parts.push_back({ "energy", &obj->energy, asTYPEID_INT8 });
		parts.push_back({ "light", &obj->light, asTYPEID_INT8 });
		parts.push_back({ "objType", &obj->objType, asTYPEID_UINT8 });
		parts.push_back({ "state", &obj->state, asTYPEID_INT8 });
		parts.push_back({ "points", &obj->points, asTYPEID_UINT16 });
		parts.push_back({ "eventID", &obj->eventID, asTYPEID_UINT8 });
		parts.push_back({ "direction", &obj->direction, asTYPEID_INT8 });
		parts.push_back({ "justHit", &obj->justHit, asTYPEID_UINT8 });
		parts.push_back({ "oldState", &obj->oldState, asTYPEID_INT8 });
		parts.push_back({ "animSpeed", &obj->animSpeed, asTYPEID_INT32 });
		parts.push_back({ "special", &obj->special, asTYPEID_INT32 });
		parts.push_back({ "doesHurt", &obj->doesHurt, asTYPEID_UINT8 });
		parts.push_back({ "counterEnd", &obj->counterEnd, asTYPEID_UINT8 });
		for (std::size_t i = 0; i < arraySize(VarNames); i++) {
			parts.push_back({ VarNames[i], &obj->_vars[i], asTYPEID_INT32 });
		}
		parts.push_back({ "bulletHandling", &obj->_bulletHandling, asTYPEID_UINT32 });
		parts.push_back({ "playerHandling", &obj->_playerHandling, asTYPEID_UINT32 });
		parts.push_back({ "ricochet", &obj->_ricochetProp, asTYPEID_BOOL });
		parts.push_back({ "freezable", &obj->_freezable, asTYPEID_BOOL });
		parts.push_back({ "blastable", &obj->_blastable, asTYPEID_BOOL });
		parts.push_back({ "isTarget", &obj->_isTarget, asTYPEID_BOOL });
		parts.push_back({ "isTargetSet", &obj->_isTargetSet, asTYPEID_BOOL });
		parts.push_back({ "triggersTNT", &obj->_triggersTNT, asTYPEID_BOOL });
		parts.push_back({ "deactivates", &obj->_deactivates, asTYPEID_BOOL });
		parts.push_back({ "scriptedCollisions", &obj->_scriptedCollisions, asTYPEID_BOOL });
		parts.push_back({ "bulletHandlingSet", &obj->_bulletHandlingSet, asTYPEID_BOOL });
		parts.push_back({ "playerHandlingSet", &obj->_playerHandlingSet, asTYPEID_BOOL });
		parts.push_back({ "movedByBehavior", &obj->_movedByBehavior, asTYPEID_BOOL });
		parts.push_back({ "scriptedBullet", &obj->_scriptedBullet, asTYPEID_BOOL });
		parts.push_back({ "ownFrame", &obj->_ownFrame, asTYPEID_BOOL });
		parts.push_back({ "framePhase", &obj->_framePhase, asTYPEID_INT8 });
		parts.push_back({ "skinAnim", &obj->_skinAnim, asTYPEID_INT32 });
	}

	bool LevelScriptLoader::StateSession::GetObjectParts(void* object, SmallVectorImpl<AppPart>& parts)
	{
		// An object of the level a script only looks at is kept by the level itself, only what the script gave it is kept here
		auto* obj = static_cast<Legacy::jjOBJ*>(object);
		const auto& slots = _loader._objectSlots;
		bool varsOnly = (_saving && obj->_host == nullptr && obj->_wrapper == nullptr && obj->objectID > 0 &&
			obj->objectID < std::int32_t(slots.size()) && !slots[obj->objectID].CreatedByScript);
		AddObjectParts(obj, varsOnly, parts);
		return true;
	}

	bool LevelScriptLoader::StateSession::GetGoneObjectParts(void* object, SmallVectorImpl<AppPart>& parts)
	{
		auto* obj = static_cast<Legacy::jjOBJ*>(object);
		if (PresetIndexOf(obj) >= 0 || IsKeptObjectView(obj)) {
			return false;
		}
		// Only the numbers, a view that stays inactive needs no more
		AddObjectParts(obj, false, parts);
		parts.erase(std::remove_if(parts.begin(), parts.end(), [](const AppPart& part) {
			return (part.TypeId & asTYPEID_MASK_OBJECT) != 0;
		}), parts.end());
		return true;
	}

	bool LevelScriptLoader::StateSession::SaveObjectRoot(const AppRoot& root, Stream& dest)
	{
		if (root.Key < 0) {
			dest.WriteValue<std::uint8_t>(std::uint8_t(RootKind::Preset) | RootHasView);
			dest.WriteVariableInt32(0);
			dest.WriteValue<std::uint8_t>(std::uint8_t(-1 - root.Key));
			return true;
		}

		auto* view = static_cast<Legacy::jjOBJ*>(root.Object);
		std::int32_t objectId = root.Key;
		if (objectId <= 0 || objectId >= std::int32_t(_loader._objectSlots.size())) {
			return false;
		}
		const ObjectSlot& slot = _loader._objectSlots[objectId];
		std::shared_ptr<Actors::ActorBase> actor = slot.Actor.lock();
		if (actor == nullptr) {
			return false;
		}

		RootKind kind;
		std::int32_t storedIndex = -1;
		if (view != nullptr && view->_wrapper != nullptr) {
			kind = RootKind::ScriptOnly;
		} else if (slot.CreatedByScript) {
			kind = RootKind::Script;
		} else if (actor->GetState(Actors::ActorState::IsFromGenerator)) {
			kind = RootKind::Generator;
		} else if (actor->GetState(Actors::ActorState::IsCreatedFromEventMap)) {
			kind = RootKind::EventMap;
		} else {
			storedIndex = (std::size_t(objectId) < _savedActorIndices.size() ? _savedActorIndices[objectId] : -1);
			if (storedIndex < 0) {
				return false;
			}
			kind = RootKind::Persistent;
		}

		dest.WriteValue<std::uint8_t>(std::uint8_t(kind) | (view != nullptr ? RootHasView : 0));
		dest.WriteVariableInt32(objectId);
		dest.WriteValue<std::uint8_t>(slot.EventID);
		if (kind == RootKind::Persistent) {
			dest.WriteVariableUint32(std::uint32_t(storedIndex));
		} else if (kind == RootKind::EventMap || kind == RootKind::Generator) {
			Vector2i originTile = Legacy::ScriptObjectHost::GetOriginTile(*actor);
			dest.WriteVariableInt32(originTile.X);
			dest.WriteVariableInt32(originTile.Y);
		} else {
			Vector2f pos = (view != nullptr ? Vector2f(view->xPos, view->yPos) : actor->GetPos());
			dest.WriteValueAsLE<float>(pos.X);
			dest.WriteValueAsLE<float>(pos.Y);
		}
		return true;
	}

	void* LevelScriptLoader::StateSession::RestoreObjectRoot(Stream& src)
	{
		StateArchive ar(src, true);
		std::uint8_t flags = 0;
		std::int32_t oldId = 0;
		std::uint8_t eventId = 0;
		ar.Value(flags);
		ar.VariableInt32(oldId);
		ar.Value(eventId);
		RootKind kind = RootKind(flags & ~RootHasView);
		if (ar.HasError()) {
			return nullptr;
		}
		if (kind == RootKind::Preset) {
			Legacy::jjOBJ* preset = _loader.GetObjectPreset(eventId);
			if (preset != nullptr) {
				// The loader keeps the template, the reference for a script isn't needed
				preset->Release();
			}
			return preset;
		}
		// Object IDs of JJ2+ are 16-bit, the object gets its ID back (see OnAppRootsRestored())
		if (oldId <= 0 || oldId > INT16_MAX) {
			return nullptr;
		}

		auto& slots = _loader._objectSlots;
		auto findByOrigin = [this, &slots, eventId](Vector2i originTile, Actors::ActorState stateFlag) -> std::int32_t {
			for (std::int32_t i = 1; i < std::int32_t(slots.size()); i++) {
				std::shared_ptr<Actors::ActorBase> actor = slots[i].Actor.lock();
				if (actor == nullptr || actor->GetState(Actors::ActorState::IsDestroyed) || !actor->GetState(stateFlag) || slots[i].EventID != eventId ||
					Legacy::ScriptObjectHost::GetOriginTile(*actor) != originTile) {
					continue;
				}
				bool taken = std::any_of(_restoredObjectIds.begin(), _restoredObjectIds.end(),
					[i](const std::pair<std::int32_t, std::int32_t>& ids) { return ids.second == i; });
				if (!taken) {
					return i;
				}
			}
			return 0;
		};

		std::int32_t newId = 0;
		switch (kind) {
			case RootKind::EventMap:
			case RootKind::Generator: {
				Vector2i originTile;
				ar.VariableInt32(originTile.X);
				ar.VariableInt32(originTile.Y);
				if (ar.HasError()) {
					return nullptr;
				}
				Actors::ActorState stateFlag = (kind == RootKind::Generator ? Actors::ActorState::IsFromGenerator : Actors::ActorState::IsCreatedFromEventMap);
				newId = findByOrigin(originTile, stateFlag);
				Vector2f pos;
				if (auto* events = _loader._levelHandler->EventMap()) {
					Vector2i eventPos = events->GetEventPosition(originTile.X, originTile.Y);
					pos = eventPos.As<float>();
					if (newId == 0 && kind == RootKind::EventMap) {
						// Not seen by the player yet, it's made as the player would see it. An off-grid event has a tile of its own below
						// the level, but it's activated with the tile it lies in.
						Vector2i eventTile = eventPos / Tiles::TileSet::DefaultTileSize;
						events->ActivateEvents(eventTile.X, eventTile.Y, eventTile.X, eventTile.Y, false);
						newId = findByOrigin(originTile, stateFlag);
					}
				}
				if (newId == 0 && kind == RootKind::EventMap) {
					// The script took its event away or wrote another one there, the object went on without it
					newId = _loader.AddObjectFromEvent(eventId, pos.X, pos.Y);
					if (newId <= 0) {
						newId = _loader.AddScriptControlledObject(eventId, pos.X, pos.Y, nullptr);
					}
					_loader.MarkCreatedByScript(newId);
				}
				break;
			}
			case RootKind::Script:
			case RootKind::ScriptOnly: {
				Vector2f pos;
				ar.ValueAsLE(pos.X);
				ar.ValueAsLE(pos.Y);
				if (ar.HasError()) {
					return nullptr;
				}
				newId = (kind == RootKind::Script ? _loader.AddObjectFromEvent(eventId, pos.X, pos.Y)
					: _loader.AddScriptControlledObject(eventId, pos.X, pos.Y, nullptr));
				_loader.MarkCreatedByScript(newId);
				break;
			}
			case RootKind::Persistent: {
				// The level made it again already, by its index among the stored objects
				std::uint32_t index = 0;
				ar.VariableUint32(index);
				std::shared_ptr<Actors::ActorBase> actor = (!ar.HasError() && index < _restoredActors.size() ? _restoredActors[index].lock() : nullptr);
				if (actor != nullptr && !actor->GetState(Actors::ActorState::IsDestroyed)) {
					auto it = _loader._objectIdsByActor.find(actor.get());
					if (it != _loader._objectIdsByActor.end()) {
						newId = it->second;
					}
				}
				break;
			}
			default:
				return nullptr;
		}
		if (newId <= 0) {
			return nullptr;
		}
		_restoredObjectIds.push_back({ oldId, newId });
		return ((flags & RootHasView) != 0 ? _loader.EnsureObjectView(newId) : nullptr);
	}

	void LevelScriptLoader::StateSession::OnAppRootsRestored()
	{
		if (_restoredObjectIds.empty()) {
			return;
		}

		// Scripts keep object IDs in arrays and numbers, every restored object gets its own back - others move aside
		auto& objectSlots = _loader._objectSlots;
		std::int32_t size = std::int32_t(objectSlots.size());
		for (auto& [oldId, newId] : _restoredObjectIds) {
			size = std::max<std::int32_t>(size, oldId + 1);
		}
		SmallVector<ObjectSlot, 0> slots;
		slots.resize(size);
		SmallVector<bool, 0> taken;
		taken.resize(size);
		taken[0] = true;
		SmallVector<bool, 0> moved;
		moved.resize(objectSlots.size());

		for (auto& [oldId, newId] : _restoredObjectIds) {
			if (taken[oldId] || newId >= std::int32_t(objectSlots.size()) || moved[newId]) {
				continue;
			}
			slots[oldId] = Death::move(objectSlots[newId]);
			taken[oldId] = true;
			moved[newId] = true;
		}

		std::int32_t nextFree = 1;
		for (std::int32_t i = 1; i < std::int32_t(objectSlots.size()); i++) {
			if (moved[i]) {
				continue;
			}
			ObjectSlot& slot = objectSlots[i];
			std::shared_ptr<Actors::ActorBase> actor = slot.Actor.lock();
			if (actor == nullptr || actor->GetState(Actors::ActorState::IsDestroyed)) {
				// The view of an object that's gone stays inactive for whoever holds it, as RegisterObject() leaves it
				if (slot.Object != nullptr) {
					slot.Object->behavior = Legacy::aUNKNOWN;
					slot.Object->Release();
					slot.Object = nullptr;
				}
				continue;
			}
			std::int32_t target = i;
			if (target >= std::int32_t(slots.size()) || taken[target]) {
				while (nextFree < std::int32_t(slots.size()) && taken[nextFree]) {
					nextFree++;
				}
				if (nextFree >= std::int32_t(slots.size())) {
					slots.emplace_back();
					taken.push_back(false);
				}
				target = nextFree;
			}
			slots[target] = Death::move(slot);
			taken[target] = true;
		}

		objectSlots = Death::move(slots);
		_loader._objectIdsByActor.clear();
		std::int32_t count = 1;
		for (std::int32_t i = 1; i < std::int32_t(objectSlots.size()); i++) {
			ObjectSlot& slot = objectSlots[i];
			if (slot.Object != nullptr) {
				slot.Object->objectID = std::int16_t(i);
			}
			if (!slot.Actor.expired()) {
				_loader._objectIdsByActor[slot.ActorKey] = i;
				count = i + 1;
			}
		}
		_loader.jjObjectCount = std::max<std::int32_t>(_loader.jjObjectCount, count);
		for (auto& [oldId, newId] : _restoredObjectIds) {
			newId = oldId;
		}
	}

	void LevelScriptLoader::StateSession::OnStateRestoring()
	{
		_restoredObjectIds.clear();
		for (std::size_t i = 1; i < _loader._objectSlots.size(); i++) {
			ObjectSlot& slot = _loader._objectSlots[i];
			std::shared_ptr<Actors::ActorBase> actor = slot.Actor.lock();
			if (!slot.CreatedByScript || actor == nullptr || actor->GetState(Actors::ActorState::IsDestroyed)) {
				continue;
			}
			if (slot.Object != nullptr) {
				slot.Object->deleteObject();
			} else {
				Legacy::ScriptObjectHost::DeleteActor(*actor);
			}
		}
	}

	void LevelScriptLoader::StateSession::OnStateRestored()
	{
		// The fields go to the objects of the game, a behavior of the script gets its object driven again
		_loader.SyncObjectsToActors();
		// The sprite mode, invisibility and light the players got (a player hidden by the script, which draws it itself)
		for (auto& [index, player] : _loader._playerBackingStore) {
			player->UpdateDrawOverride();
		}
		for (ObjectSlot& slot : _loader._objectSlots) {
			if (slot.Object != nullptr && slot.Object->_host != nullptr) {
				slot.Object->_host->ResumeAtTick(_loader._onLevelUpdateLastFrame);
			}
		}
		_restoredObjectIds.clear();
		// The handles have their own references to the views of the objects that are gone
		for (auto& [id, view] : _goneObjectViews) {
			view->Release();
		}
		_goneObjectViews.clear();
	}

	bool LevelScriptLoader::StateSession::SavePixelMap(void* object, Stream& dest)
	{
		auto* pixelMap = static_cast<Legacy::jjPIXELMAP*>(object);
		std::uint64_t pixelCount = std::uint64_t(pixelMap->width) * pixelMap->height;
		if (pixelCount > MaxKeptPixels || (pixelCount > 0 && pixelMap->_pixels == nullptr)) {
			return false;
		}
		dest.WriteVariableUint32(pixelMap->width);
		dest.WriteVariableUint32(pixelMap->height);
		dest.WriteValue<std::uint8_t>(pixelMap->_outOfRange);
		if (pixelCount > 0) {
			dest.Write(pixelMap->_pixels.get(), std::int64_t(pixelCount));
		}
		return true;
	}

	void* LevelScriptLoader::StateSession::RestorePixelMap(Stream& src, bool& owned)
	{
		StateArchive ar(src, true);
		std::uint32_t width = 0, height = 0;
		std::uint8_t outOfRange = 0;
		ar.VariableUint32(width);
		ar.VariableUint32(height);
		ar.Value(outOfRange);
		std::uint64_t pixelCount = std::uint64_t(width) * height;
		if (ar.HasError() || pixelCount > MaxKeptPixels || pixelCount > std::uint64_t(ar.GetRemainingBytes())) {
			return nullptr;
		}
		Legacy::jjPIXELMAP* pixelMap = Legacy::jjPIXELMAP::Create(width, height);
		if (pixelMap == nullptr) {
			return nullptr;
		}
		ar.Bytes(pixelMap->_pixels.get(), std::int64_t(pixelCount));
		pixelMap->_outOfRange = outOfRange;
		owned = true;
		return pixelMap;
	}

	bool LevelScriptLoader::StateSession::SaveStream(void* object, Stream& dest)
	{
		ArrayView<const std::uint8_t> data = static_cast<Legacy::jjSTREAM*>(object)->GetUnreadData();
		dest.WriteVariableUint32(std::uint32_t(data.size()));
		if (!data.empty()) {
			dest.Write(data.data(), std::int64_t(data.size()));
		}
		return true;
	}

	void* LevelScriptLoader::StateSession::RestoreStream(Stream& src, bool& owned)
	{
		StateArchive ar(src, true);
		std::uint32_t size = 0;
		ar.Count(size);
		SmallVector<std::uint8_t, 0> data;
		data.resize_for_overwrite(size);
		ar.Bytes(data.data(), size);
		if (ar.HasError()) {
			return nullptr;
		}
		Legacy::jjSTREAM* stream = Legacy::jjSTREAM::Create();
		if (size > 0) {
			stream->AppendData(arrayView(data.data(), data.size()));
		}
		owned = true;
		return stream;
	}

	bool LevelScriptLoader::StateSession::GetBehaviorParts(void* object, SmallVectorImpl<AppPart>& parts)
	{
		auto* behavior = static_cast<Legacy::jjBEHAVIOR*>(object);
		parts.push_back({ "behaviorId", &behavior->behaviorId, asTYPEID_UINT32 });
		parts.push_back({ "defaultId", &behavior->defaultId, asTYPEID_UINT32 });
		parts.push_back({ "function", &behavior->function, _behaviorFunctionTypeId });
		parts.push_back({ "object", &behavior->object, _behaviorInterfaceTypeId });
		return true;
	}

	bool LevelScriptLoader::StateSession::SavePaletteRoot(const AppRoot& root, Stream& dest)
	{
		const auto* palette = static_cast<const Legacy::jjPAL*>(root.Object);
		for (const Legacy::jjPALCOLOR& color : palette->_palette) {
			dest.WriteValue<std::uint8_t>(color.red);
			dest.WriteValue<std::uint8_t>(color.green);
			dest.WriteValue<std::uint8_t>(color.blue);
		}
		return true;
	}

	void* LevelScriptLoader::StateSession::RestorePaletteRoot(Stream& src)
	{
		constexpr std::size_t ColorCount = sizeof(Legacy::jjPAL::_palette) / sizeof(Legacy::jjPALCOLOR);
		Legacy::jjPAL& palette = _loader.jjPalette;
		std::uint8_t rgb[ColorCount * 3];
		StateArchive ar(src, true);
		ar.Bytes(rgb, sizeof(rgb));
		if (ar.HasError()) {
			return nullptr;
		}
		// Put into use as jjPAL::apply() does, there's no script running now
		std::uint32_t packed[ContentResolver::ColorsPerPalette];
		for (std::int32_t i = 0; i < std::int32_t(arraySize(palette._palette)); i++) {
			Legacy::jjPALCOLOR& color = palette._palette[i];
			color.red = rgb[i * 3];
			color.green = rgb[i * 3 + 1];
			color.blue = rgb[i * 3 + 2];
			if (i < ContentResolver::ColorsPerPalette) {
				packed[i] = std::uint32_t(color.red) | (std::uint32_t(color.green) << 8) | (std::uint32_t(color.blue) << 16) | (i == 0 ? 0u : 0xFF000000u);
			}
		}
		ContentResolver::Get().SetSpritePalette(arrayView(packed, ContentResolver::ColorsPerPalette));
		_loader.GetAnimationTables().OnPaletteChanged();
		return nullptr;
	}

	void LevelScriptLoader::MarkCreatedByScript(std::int32_t objectId)
	{
		if (objectId > 0 && objectId < std::int32_t(_objectSlots.size())) {
			_objectSlots[objectId].CreatedByScript = true;
		}
	}

	bool LevelScriptLoader::IsKeptInScriptState(const Actors::ActorBase* actor) const
	{
		auto it = _objectIdsByActor.find(const_cast<Actors::ActorBase*>(actor));
		if (it == _objectIdsByActor.end()) {
			return false;
		}
		const ObjectSlot& slot = _objectSlots[it->second];
		return (slot.CreatedByScript && slot.ActorKey == actor);
	}
}

#endif
