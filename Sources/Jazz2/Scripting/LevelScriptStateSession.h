#pragma once

#if defined(WITH_ANGELSCRIPT) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "LevelScriptLoader.h"
#include "ScriptStateSerializer.h"

namespace Jazz2
{
	class StateArchive;
}

namespace Jazz2::Scripting
{
	/**
		@brief One pass that writes or restores the state of a level script, see @ref LevelScriptLoader::SerializeState()

		Lives only while the state is written or restored. The state is made of sections, one for each part of the level
		that scripts change, and one for the global variables of the script (see @ref ScriptStateSerializer). The objects
		of the level that scripts hold handles to are identified by the handler of their type, looked up once for each type.
	*/
	class LevelScriptLoader::StateSession : public IScriptStateMapper
	{
	public:
		/** @brief Creates a session that writes the state of @p loader, or one that restores it */
		StateSession(LevelScriptLoader& loader, bool saving);
		~StateSession() override;

		StateSession(const StateSession&) = delete;
		StateSession& operator=(const StateSession&) = delete;

		/** @brief Writes the state, the objects the level stores itself are referred to by their indices in @p context */
		void Save(Stream& dest, const Actors::ActorStateContext& context);
		/**
		 * @brief Restores the state written by @ref Save()
		 *
		 * Every section is read first, nothing is restored if any of them is damaged or if the global variables can't
		 * be restored whole, `false` is returned then.
		 */
		bool Restore(ArrayView<const std::uint8_t> state, ArrayView<const std::weak_ptr<Actors::ActorBase>> restoredActors);

		bool SaveAppHandle(void* object, asITypeInfo* type, Stream& dest) override;
		void* RestoreAppHandle(asITypeInfo* type, Stream& src, bool& owned) override;
		bool IsStoredByContent(asITypeInfo* type) override;
		bool GetAppParts(void* object, asITypeInfo* type, SmallVectorImpl<AppPart>& parts) override;
		bool GetHandleParts(void* object, asITypeInfo* type, SmallVectorImpl<AppPart>& parts) override;
		void EnumerateAppRoots(SmallVectorImpl<AppRoot>& roots) override;
		bool SaveAppRoot(const AppRoot& root, Stream& dest) override;
		void* RestoreAppRoot(asITypeInfo* type, Stream& src) override;
		void OnAppRootsRestored() override;

	private:
		// A reader skips the sections it doesn't know, a section that needs another layout gets another ID
		enum class Section : std::uint8_t {
			End,
			Globals,
			Ticks,
			ScriptLoads,
			EventWrites,
			WrittenEvents,
			Darkness,
			EnabledCallbacks,
			WeaponOptions,
			Characters,
			Flags,
			Particles,
			Layers,
			LayerTiles,
			AnimatedTiles,
			TileTypes,
			TileImages,
			AnimationLayout,
			AnimationEntries,
			TileMasks,
			Cameras,
			Settings,
			SpriteMappings
		};

		// How the objects of a type of the application are stored, see HandlerOf()
		struct TypeHandler {
			const char* TypeName;
			bool (StateSession::*SaveHandle)(void* object, Stream& dest);
			void* (StateSession::*RestoreHandle)(Stream& src, bool& owned);
			bool (StateSession::*GetParts)(void* object, SmallVectorImpl<AppPart>& parts);
			bool (StateSession::*GetHandleParts)(void* object, SmallVectorImpl<AppPart>& parts);
			bool (StateSession::*SaveRoot)(const AppRoot& root, Stream& dest);
			void* (StateSession::*RestoreRoot)(Stream& src);
			bool IsByContent;
		};

		// What Restore() read of each section, applied once all of them were read
		struct Sections;

		static const TypeHandler TypeHandlers[];

		LevelScriptLoader& _loader;
		bool _saving;
		HashMap<asITypeInfo*, const TypeHandler*> _handlers;
		// Type IDs of the parts that aren't primitives
		std::int32_t _behaviorTypeId;
		std::int32_t _behaviorFunctionTypeId;
		std::int32_t _behaviorInterfaceTypeId;
		std::int32_t _timerCallbackTypeId;
		std::int32_t _stringTypeId;
		// While saving, the index of the object of each object ID among the stored objects of the level, -1 for none
		SmallVector<std::int32_t, 0> _savedActorIndices;
		// While restoring, the objects the level restored, by their indices
		ArrayView<const std::weak_ptr<Actors::ActorBase>> _restoredActors;
		// The object ID each restored object had and the one it got, see OnAppRootsRestored()
		SmallVector<std::pair<std::int32_t, std::int32_t>, 0> _restoredObjectIds;
		// The inactive views handles to objects that weren't kept get, one for each object ID
		SmallVector<std::pair<std::int32_t, Legacy::jjOBJ*>, 0> _goneObjectViews;
		// The index each layer of a script had and the index it has now
		SmallVector<std::pair<std::int32_t, std::int32_t>, 0> _restoredLayerIndices;

		static std::int64_t BeginSection(Stream& dest, Section section);
		static void EndSection(Stream& dest, std::int64_t sizePosition);
		static void PersistLayerProxy(StateArchive& ar, Legacy::jjLAYER& layer);

		const TypeHandler* HandlerOf(asITypeInfo* type);
		// Returns whether the object of the slot comes back with the restored state, see EnumerateAppRoots()
		bool IsObjectSlotKept(std::int32_t objectId) const;
		// Returns the index of a template of the objects, -1 if it isn't one
		std::int32_t PresetIndexOf(const Legacy::jjOBJ* obj) const;
		// Returns whether a handle to the object is stored by its object ID, the object comes back with the state then
		bool IsKeptObjectView(const Legacy::jjOBJ* obj) const;
		void AddObjectParts(Legacy::jjOBJ* obj, bool varsOnly, SmallVectorImpl<AppPart>& parts);
		// Deletes what the script made before the state came, it's replaced by what it had made
		void OnStateRestoring();
		// Gives the objects of the game the restored fields and releases what the restore held
		void OnStateRestored();
		void WriteSections(Stream& dest);
		bool ReadSection(Section section, ArrayView<const std::uint8_t> data, Sections& sections);
		void ApplySections(Sections& sections);
		void ApplyLayers(Sections& sections);
		// Loads again what the script loaded after onLevelLoad() where it was in the tables, the loads record themselves again;
		// returns whether the tables got the layout they had
		bool ReplayScriptLoads(Sections& sections);

		bool SavePlayerHandle(void* object, Stream& dest);
		void* RestorePlayerHandle(Stream& src, bool& owned);
		bool GetPlayerParts(void* object, SmallVectorImpl<AppPart>& parts);
		bool SavePlayerRoot(const AppRoot& root, Stream& dest);
		void* RestorePlayerRoot(Stream& src);
		template<class T> bool SaveAnimationHandle(void* object, Stream& dest);
		template<class T> void* RestoreAnimationHandle(Stream& src, bool& owned);
		bool SaveLayerHandle(void* object, Stream& dest);
		void* RestoreLayerHandle(Stream& src, bool& owned);
		bool SaveParticleHandle(void* object, Stream& dest);
		void* RestoreParticleHandle(Stream& src, bool& owned);
		bool SaveObjectHandle(void* object, Stream& dest);
		void* RestoreObjectHandle(Stream& src, bool& owned);
		bool GetObjectParts(void* object, SmallVectorImpl<AppPart>& parts);
		bool GetGoneObjectParts(void* object, SmallVectorImpl<AppPart>& parts);
		bool SaveObjectRoot(const AppRoot& root, Stream& dest);
		void* RestoreObjectRoot(Stream& src);
		bool SavePixelMap(void* object, Stream& dest);
		void* RestorePixelMap(Stream& src, bool& owned);
		bool SaveStream(void* object, Stream& dest);
		void* RestoreStream(Stream& src, bool& owned);
		bool GetBehaviorParts(void* object, SmallVectorImpl<AppPart>& parts);
		bool SavePaletteRoot(const AppRoot& root, Stream& dest);
		void* RestorePaletteRoot(Stream& src);
	};
}

#endif
