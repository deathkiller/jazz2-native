#pragma once

#if defined(WITH_EDITOR) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "TerrainBuilder.h"

#include <memory>

namespace Jazz2::Editor
{
	/**
		@brief Finds out what changes of terrain change on a thread of its own, see @ref TerrainBuilder::Compute()

		It works with a copy of the level and of its tile sets, so the level can be changed meanwhile. One change is worked on
		at a time, whoever wants another one can wait until it's done, or go on with what was there before. Everything but
		the work itself happens on the thread of the editor.
	*/
	class TerrainWorker
	{
	public:
		TerrainWorker();
		~TerrainWorker();

		TerrainWorker(const TerrainWorker&) = delete;
		TerrainWorker& operator=(const TerrainWorker&) = delete;

		/** @brief Returns `true` if there are threads, nothing else can be called otherwise */
		static bool IsSupported();

		/**
		 * @brief Takes a copy of a level, what was started for the one before is thrown away
		 *
		 * Copies of tile sets that were taken before stay if @p areTileSetsSame, all but those the level stores in itself.
		 */
		void SetLevel(const LevelDocument& document, TerrainTiles::TileSetGetter&& getTileSet, bool areTileSetsSame);
		/** @brief Returns `true` if it has a level */
		bool HasLevel() const;
		/** @brief Starts finding out what changes in a layer with other terrain, it can't be busy */
		void Start(TerrainData&& terrain, std::int32_t layer);
		/** @brief Returns `true` from @ref Start() until it's done */
		bool IsBusy() const;
		/** @brief Gives what was found out, once, returns `false` if there's nothing new */
		bool Take(TerrainBuilder::Layout& layout);
		/** @brief Throws away what was started or found out, it can still be busy with it for a while */
		void Cancel();
		/** @brief The same as @ref Start() and @ref Take(), but it waits until it's done */
		void Compute(TerrainData&& terrain, std::int32_t layer, TerrainBuilder::Layout& layout);

	private:
		struct State;
		std::unique_ptr<State> _state;
	};
}

#endif
