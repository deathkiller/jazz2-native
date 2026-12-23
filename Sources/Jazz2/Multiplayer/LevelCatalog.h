#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "AdminProtocol.h"
#include "../../nCine/Base/HashMap.h"

#include <atomic>

#if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
#	include <Threading/Thread.h>
#endif

namespace Jazz2::Multiplayer
{
	/**
		@brief List of all levels of a server

		The titles have to be read from the files, which can take a while, so it's done by a thread of its own where there are any.
	*/
	class LevelCatalog
	{
	public:
		LevelCatalog();
		~LevelCatalog();

		LevelCatalog(const LevelCatalog&) = delete;
		LevelCatalog& operator=(const LevelCatalog&) = delete;

		/** @brief Returns all levels as @ref AdminLevel::ToText(), or `false` if they aren't known yet and it has to be called again */
		bool TryGet(String& text);
		/** @brief Reads details of a level, returns `false` if there's no such level */
		static bool TryGetInfo(StringView levelName, AdminLevelInfo& info);

	private:
#if defined(WITH_THREADS) && !defined(DEATH_TARGET_EMSCRIPTEN)
		Death::Threading::Thread _thread;
#endif
		// Paths are taken from the main thread, which can change them
		SmallVector<String, 0> _paths;
		String _text;
		std::uint64_t _readMs;				// When it was read, zero if it wasn't
		bool _isRunning;					// Only the main thread uses it
		std::atomic<bool> _isDone;			// Set by the thread as the last thing, the text belongs to the main thread then
		std::atomic<bool> _isCancelled;

		struct FoundLevel {
			AdminLevel Level;
			String NextLevel;
			String SecretLevel;
			String BonusLevel;
			std::uint32_t Order;
		};

		void Read();
		// Sorts levels by episodes and those of an episode as they're played, @p firstLevels are by names of episodes
		static void SortLevels(SmallVectorImpl<FoundLevel>& levels, const nCine::HashMap<String, String>& firstLevels);
		// Removes everything from a title that can't be shown in the panel
		static String CleanTitle(StringView title);
	};
}

#endif
