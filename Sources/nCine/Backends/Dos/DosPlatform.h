#pragma once

#if defined(WITH_DOS)

#include <cstdint>

namespace nCine::Backends
{
	/**
		@brief Shared MS-DOS plumbing for the DOS backend classes

		Checks the machine, measures it to pick a performance preset (as @ref AmigaPlatform does) and
		keeps the list of hardware state that has to be put back before returning to DOS, which runs
		on a normal exit as well as on a crash.
	*/
	class DosPlatform
	{
	public:
		/** @brief How much machine the probe found, picks the preset (resolution, mixing rate) */
		enum class PerformanceClass
		{
			Low,		/**< Smallest screen mode */
			Medium,		/**< Low resolution */
			High,		/**< Mid resolution */
			Ultra		/**< Full resolution */
		};

		/** @brief Function that puts a piece of hardware back into the state DOS expects */
		using RestoreHandler = void (*)();

		DosPlatform() = delete;

		/** @brief Checks the machine and runs the performance probe, `false` is fatal for the caller */
		static bool Initialize();
		/** @brief Runs the restore handlers */
		static void Shutdown();

		/** @brief Returns the rate of @ref TimerTicks() in ticks per second */
		static std::uint32_t TimerFrequency();
		/** @brief Returns the current monotonic tick count */
		static std::uint64_t TimerTicks();

		/** @brief Returns the performance class */
		static PerformanceClass GetPerformanceClass();
		/** @brief Overrides the measured performance class */
		static void SetPerformanceClass(PerformanceClass performanceClass);

		/**
		 * @brief Registers a function to run before the program ends, in any way it can end
		 *
		 * Handlers run in reverse order of registration and can run from a signal handler, so they must
		 * not allocate or log, and must be safe to call when what they undo was never done.
		 */
		static void AddRestoreHandler(RestoreHandler handler);
		/** @brief Runs and forgets all registered restore handlers */
		static void RestoreHardware();

		/** @brief Locks a range of memory, so an interrupt handler can touch it without a page fault */
		static void LockMemory(const void* address, std::uint32_t size);

		/** @brief Name of the file in the game directory that lists the long names of the files under it, see @ref LoadLongNameMap() */
		static constexpr const char* LongNameMapFile = "LONGNAME.MAP";

		/**
		 * @brief Takes the long names of the files under a directory that MS-DOS can't cut to their 8.3 names
		 *
		 * MS-DOS cuts a long name it's asked for to 8.3, so two names that differ only further on are the same file
		 * there. The tool that prepares the content for it gives such a file a name of its own (`HH24_L~1.J2L`) and
		 * lists its long name and its path in @ref LongNameMapFile of the game directory, a line each with the two
		 * paths relative to it separated by a colon, the long one in lowercase. Once the list is read, opening a file
		 * or asking about it by its long name goes to that path, any other name is cut by MS-DOS as before. A list
		 * read again replaces the one before. Does nothing if the directory has no list.
		 */
		static void LoadLongNameMap(const char* directory);
	};
}

#endif
