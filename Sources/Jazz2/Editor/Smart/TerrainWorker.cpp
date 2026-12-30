#include "TerrainWorker.h"

#if defined(WITH_EDITOR)

#include "../../Formats/TileSetFile.h"

#if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
#	include <Threading/Thread.h>
#	include "../../../nCine/Threading/ThreadSync.h"
#	define TERRAIN_THREAD
#endif

#if defined(TERRAIN_THREAD)
using namespace Death::Threading;
#endif

namespace Jazz2::Editor
{
	namespace
	{
		// Tile sets with their names, those of a level can't change while the thread reads them
		struct CopiedTileSet
		{
			String Name;
			std::shared_ptr<const Formats::TileSetData> Data;
			bool IsEmbedded;
		};

		struct Level
		{
			LevelDocument Document;
			SmallVector<CopiedTileSet, 0> TileSets;
			// Made on the thread once it's needed
			std::unique_ptr<TerrainBuilder> Builder;

			const Formats::TileSetData* FindTileSet(StringView name) const {
				for (const CopiedTileSet& tileSet : TileSets) {
					if (tileSet.Name == name) {
						return tileSet.Data.get();
					}
				}
				return nullptr;
			}
		};
	}

	struct TerrainWorker::State
	{
		// Of the editor
		std::shared_ptr<Level> Current;

#if defined(TERRAIN_THREAD)
		Thread Worker;
		// All below is under the lock
		mutable Mutex Lock;
		CondVariable Changed;
#endif
		bool IsStarted = false;
		bool IsQuitting = false;
		// Something waits for the thread, then it works on it
		bool IsWaiting = false;
		bool IsWorking = false;
		bool IsCancelled = false;
		std::shared_ptr<Level> NextLevel;
		TerrainData NextTerrain;
		std::int32_t NextLayer = -1;
		bool IsDone = false;
		TerrainBuilder::Layout Result;

#if defined(TERRAIN_THREAD)
		void Run()
		{
			Lock.Lock();
			while (!IsQuitting) {
				if (!IsWaiting) {
					Changed.Wait(Lock);
					continue;
				}
				std::shared_ptr<Level> level = Death::move(NextLevel);
				TerrainData terrain = Death::move(NextTerrain);
				std::int32_t layer = NextLayer;
				IsWaiting = false;
				IsWorking = true;
				Lock.Unlock();

				TerrainBuilder::Layout layout;
				if (level->Builder == nullptr) {
					Level* source = level.get();
					level->Builder = std::make_unique<TerrainBuilder>(level->Document, [source](StringView name) { return source->FindTileSet(name); }, nullptr, nullptr);
				}
				level->Builder->Compute(terrain, layer, layout);
				level = nullptr;

				Lock.Lock();
				IsWorking = false;
				IsDone = !IsCancelled;
				if (IsDone) {
					Result = Death::move(layout);
				}
				Changed.Broadcast();
			}
			Lock.Unlock();
		}
#endif
	};

	TerrainWorker::TerrainWorker()
		: _state(std::make_unique<State>())
	{
	}

	TerrainWorker::~TerrainWorker()
	{
#if defined(TERRAIN_THREAD)
		if (_state->IsStarted) {
			// It ends after what it works on, which takes a moment only for a lot of terrain
			_state->Lock.Lock();
			_state->IsQuitting = true;
			_state->IsWaiting = false;
			_state->Changed.Broadcast();
			_state->Lock.Unlock();
			_state->Worker.Join();
		}
#endif
	}

	bool TerrainWorker::IsSupported()
	{
#if defined(TERRAIN_THREAD)
		return true;
#else
		return false;
#endif
	}

	void TerrainWorker::SetLevel(const LevelDocument& document, TerrainTiles::TileSetGetter&& getTileSet, bool areTileSetsSame)
	{
		Cancel();
		auto level = std::make_shared<Level>();
		level->Document = document;
		auto add = [&](StringView name, bool isEmbedded) {
			if (level->FindTileSet(name) != nullptr) {
				return;
			}
			if (areTileSetsSame && !isEmbedded && _state->Current != nullptr) {
				for (const CopiedTileSet& known : _state->Current->TileSets) {
					if (known.Name == name && !known.IsEmbedded) {
						level->TileSets.push_back(known);
						return;
					}
				}
			}
			if (const Formats::TileSetData* data = getTileSet(name)) {
				level->TileSets.push_back(CopiedTileSet{ name, std::make_shared<const Formats::TileSetData>(*data), isEmbedded });
			}
		};
		add(document.Properties.DefaultTileSet, false);
		for (const Formats::ExtraTileSetRecord& tileSet : document.ExtraTileSets) {
			add(tileSet.Name, (tileSet.Flags & Formats::ExtraTileSetRecord::Embedded) != 0);
		}
		_state->Current = Death::move(level);
	}

	bool TerrainWorker::HasLevel() const
	{
		return (_state->Current != nullptr);
	}

	void TerrainWorker::Start(TerrainData&& terrain, std::int32_t layer)
	{
#if defined(TERRAIN_THREAD)
		if (_state->Current == nullptr) {
			return;
		}
		_state->Lock.Lock();
		_state->NextLevel = _state->Current;
		_state->NextTerrain = Death::move(terrain);
		_state->NextLayer = layer;
		_state->IsWaiting = true;
		_state->IsCancelled = false;
		_state->IsDone = false;
		_state->Changed.Broadcast();
		_state->Lock.Unlock();
		if (!_state->IsStarted) {
			_state->IsStarted = true;
			_state->Worker = Thread([](void* arg) {
				Thread::SetCurrentName("Terrain");
				static_cast<State*>(arg)->Run();
			}, _state.get());
		}
#endif
	}

	bool TerrainWorker::IsBusy() const
	{
#if defined(TERRAIN_THREAD)
		_state->Lock.Lock();
		bool isBusy = (_state->IsWaiting || _state->IsWorking);
		_state->Lock.Unlock();
		return isBusy;
#else
		return false;
#endif
	}

	bool TerrainWorker::Take(TerrainBuilder::Layout& layout)
	{
		bool isDone = false;
#if defined(TERRAIN_THREAD)
		_state->Lock.Lock();
		isDone = _state->IsDone;
		if (isDone) {
			_state->IsDone = false;
			layout = Death::move(_state->Result);
		}
		_state->Lock.Unlock();
#endif
		return isDone;
	}

	void TerrainWorker::Cancel()
	{
#if defined(TERRAIN_THREAD)
		_state->Lock.Lock();
		_state->IsCancelled = _state->IsWorking;
		_state->IsWaiting = false;
		_state->IsDone = false;
		_state->NextLevel = nullptr;
		_state->Lock.Unlock();
#endif
	}

	void TerrainWorker::Compute(TerrainData&& terrain, std::int32_t layer, TerrainBuilder::Layout& layout)
	{
#if defined(TERRAIN_THREAD)
		auto waitUntilDone = [this]() {
			_state->Lock.Lock();
			while (_state->IsWaiting || _state->IsWorking) {
				_state->Changed.Wait(_state->Lock);
			}
			_state->Lock.Unlock();
		};
		Cancel();
		waitUntilDone();
		Start(Death::move(terrain), layer);
		waitUntilDone();
		Take(layout);
#endif
	}
}

#endif
