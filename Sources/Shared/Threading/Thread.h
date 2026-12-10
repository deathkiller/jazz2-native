#pragma once

/** @file
	@brief Class @ref Death::Threading::Thread, @ref Death::Threading::ThreadAffinityMask, struct @ref Death::Threading::ThreadOptions, enum @ref Death::Threading::ThreadPriority
*/

// Thread.h itself doesn't need <windows.h>, but many files rely on getting it from here
#include "../CommonWindows.h"
#include "../Base/Move.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <tuple>
#include <type_traits>

#if !defined(DEATH_SUPPRESS_THREADS)
#	if defined(DEATH_TARGET_APPLE)
#		include <mach/mach_init.h>
#	elif !defined(DEATH_TARGET_WINDOWS)
#		include <pthread.h>
#	endif

// The threads of these platforms can't be pinned to processors
#	if !defined(DEATH_TARGET_ANDROID) && !defined(DEATH_TARGET_EMSCRIPTEN) && !defined(DEATH_TARGET_SWITCH) && \
		!defined(DEATH_TARGET_WII) && !defined(DEATH_TARGET_WIIU) && !defined(DEATH_TARGET_GAMECUBE) && \
		!defined(DEATH_TARGET_3DS) && !defined(DEATH_TARGET_DREAMCAST) && !defined(DEATH_TARGET_PSP) && \
		!defined(DEATH_TARGET_PS2) && !defined(DEATH_TARGET_AMIGAOS4) && !defined(DEATH_TARGET_MORPHOS)
#		define __DEATH_THREAD_HAS_AFFINITY
#	endif
// The pthreads of these platforms have no scheduling parameters
#	if !defined(DEATH_TARGET_SWITCH) && !defined(DEATH_TARGET_WII) && !defined(DEATH_TARGET_WIIU) && \
		!defined(DEATH_TARGET_GAMECUBE) && !defined(DEATH_TARGET_3DS) && !defined(DEATH_TARGET_DREAMCAST) && \
		!defined(DEATH_TARGET_PS2)
#		define __DEATH_THREAD_HAS_PRIORITY
#	endif
#endif

namespace Death { namespace Threading {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

#if defined(__DEATH_THREAD_HAS_AFFINITY)

	/**
		@brief CPU affinity mask for a thread

		On Windows, the mask covers the processor group of the thread (up to 64 logical processors, 32 in 32-bit
		applications). On Apple platforms, the mask is used as an affinity tag instead --- threads with the same
		non-empty mask are scheduled to share an L2 cache where the system supports it (Apple Silicon doesn't),
		the CPU numbers themselves have no meaning there. Not available on Android, Emscripten and most consoles.
	*/
	class ThreadAffinityMask
	{
		friend class Thread;

	public:
		/** @brief Creates an empty affinity mask */
		ThreadAffinityMask()
		{
			Zero();
		}

		/** @brief Creates an affinity mask containing only the specified CPU number */
		ThreadAffinityMask(std::int32_t cpuNum)
			: ThreadAffinityMask()
		{
			Set(cpuNum);
		}

		/** @brief Clears the CPU set */
		void Zero();
		/** @brief Includes the specified CPU number into the set */
		void Set(std::int32_t cpuNum);
		/** @brief Excludes the specified CPU number from the set */
		void Clear(std::int32_t cpuNum);
		/** @brief Returns `true` if the specified CPU number belongs to the set */
		bool IsSet(std::int32_t cpuNum) const;

	private:
#	if defined(DEATH_TARGET_WINDOWS)
		std::uintptr_t affinityMask_;
#	elif defined(DEATH_TARGET_APPLE)
		integer_t affinityTag_;
#	else
		cpu_set_t cpuSet_;
#	endif
	};

#endif

	/**
		@brief Relative thread priority

		Mapped to the closest native priority of the platform --- thread priority levels on Windows, per-thread nice
		values on Linux and Android (raising the priority above normal usually requires privileges there) and
		scheduling priorities of the current policy elsewhere.
	*/
	enum class ThreadPriority : std::int8_t
	{
		Lowest = -2,		/**< Lowest priority */
		BelowNormal = -1,	/**< Below normal priority */
		Normal = 0,			/**< Normal priority */
		AboveNormal = 1,	/**< Above normal priority */
		Highest = 2			/**< Highest priority */
	};

	/** @brief Options for creating a @ref Thread */
	struct ThreadOptions
	{
		/**
			@brief Thread name, `nullptr` to leave the thread unnamed

			The new thread names itself before the function runs, so it works on all platforms that support thread
			names (unlike @ref Thread::SetName()). The string is copied, it doesn't need to outlive the constructor.
		*/
		const char* Name = nullptr;
		/**
			@brief Stack size in bytes, `0` for the platform default

			The default is raised to 64 kB on PSP, 128 kB on 3DS and 256 kB on Vita, where the one
			of the system is too small for general use.
		*/
		std::size_t StackSize = 0;
	};

	/**
		@brief Thread

		Thread objects are reference-counted handles. Copies refer to the same thread, and any of them can join it
		(even concurrently). When the last handle is destroyed, the thread is detached and keeps running.

		If `DEATH_SUPPRESS_THREADS` is defined, only @ref Sleep() is available.
	*/
	class Thread
	{
	public:
		/** @brief Puts the current thread to sleep for the specified number of milliseconds */
		static void Sleep(std::uint32_t milliseconds) noexcept;

#if defined(DEATH_TARGET_PSP)
		/**
			@brief Stops the FPU of the calling thread from trapping on IEEE exceptions (PSP only)

			The Allegrex traps on floating-point exceptions by default and an unhandled trap ends
			the whole process without any diagnostics, so even a harmless division by zero is fatal.
			The setting is per-thread. Threads created by this class call it on their own, only the
			main thread has to call it at startup. With @p trace the change is written to the log.
		*/
		static void DisableFpuTraps(bool trace);
#endif

#if !defined(DEATH_SUPPRESS_THREADS)
		/** @brief Signature of a plain thread entry-point function receiving a single user argument */
		using ThreadFuncDelegate = void (*)(void*);

		/** @brief Default constructor, creates an object without any thread */
		Thread() noexcept;

		/** @brief Creates a thread around a function and runs it immediately */
		explicit Thread(ThreadFuncDelegate fn, void* arg);

		/** @overload */
		explicit Thread(const ThreadOptions& options, ThreadFuncDelegate fn, void* arg);

		/** @overload */
#ifdef DOXYGEN_GENERATING_OUTPUT
		template<class Fn, class ...Args>
#else
		template<class Fn, class ...Args, std::enable_if_t<!std::is_same<std::remove_cv_t<std::remove_reference_t<Fn>>, Thread>::value &&
			!std::is_same<std::remove_cv_t<std::remove_reference_t<Fn>>, ThreadOptions>::value &&
			!std::is_convertible<std::decay_t<Fn>, ThreadFuncDelegate>::value, int> = 0>
#endif
		explicit Thread(Fn&& fn, Args&&... args)
			: _sharedBlock(nullptr) {
			RunTemplate(ThreadOptions{}, Death::forward<Fn>(fn), Death::forward<Args>(args)...);
		}

		/** @overload */
#ifdef DOXYGEN_GENERATING_OUTPUT
		template<class Fn, class ...Args>
#else
		template<class Fn, class ...Args, std::enable_if_t<!std::is_convertible<std::decay_t<Fn>, ThreadFuncDelegate>::value, int> = 0>
#endif
		explicit Thread(const ThreadOptions& options, Fn&& fn, Args&&... args)
			: _sharedBlock(nullptr) {
			RunTemplate(options, Death::forward<Fn>(fn), Death::forward<Args>(args)...);
		}

		~Thread() noexcept;

		Thread(const Thread& other) noexcept;
		Thread& operator=(const Thread& other) noexcept;
		Thread(Thread&& other) noexcept;
		Thread& operator=(Thread&& other) noexcept;

		/** @brief Whether the object is associated with a thread, running or not */
		explicit operator bool() const noexcept;

		/** @brief Returns the number of logical processors in the machine */
		static std::uint32_t GetProcessorCount() noexcept;

		/**
			@brief Returns `true` if the thread function is still running

			A thread that has finished doesn't need to be joined, but @ref Join() can be called anyway.
		*/
		bool IsRunning() const noexcept;

		/**
			@brief Waits until the thread finishes

			Returns `true` once the thread has finished, also if it was already joined before. Returns `false` only if
			the object has no thread. It can be called any number of times, from any copy.
		*/
		bool Join();
		/** @brief Waits until the thread finishes or the timeout elapses, returns `false` on timeout or if the object has no thread */
		bool Join(std::uint32_t timeoutMs);
		/** @brief Detaches the running thread from the object */
		void Detach() noexcept;

		/** @brief Sets the thread name (not supported on Apple, Emscripten and consoles, use @ref ThreadOptions::Name instead) */
		void SetName(const char* name);

		/** @brief Sets the calling thread name (not supported on Emscripten and consoles) */
		static void SetCurrentName(const char* name);

#	if defined(__DEATH_THREAD_HAS_PRIORITY)
		/** @brief Gets the thread priority */
		ThreadPriority GetPriority() const;
		/** @brief Sets the thread priority, returns `false` if it couldn't be changed */
		bool SetPriority(ThreadPriority priority);
#	endif

		/** @brief Returns the calling thread ID */
		static std::uintptr_t GetCurrentId() noexcept;
		/**
			@brief Returns the stack size of the calling thread and how much of it is still free, in bytes

			Returns `false` if the platform doesn't provide the information.
		*/
		static bool GetCurrentStackInfo(std::size_t& stackSize, std::size_t& stackRemaining) noexcept;
		/** @brief Yields the calling thread in favour of another one with the same priority */
		static void YieldExecution() noexcept;

#	if defined(__DEATH_THREAD_HAS_AFFINITY)
		/** @brief Gets the thread affinity mask */
		ThreadAffinityMask GetAffinityMask() const;
		/** @brief Sets the thread affinity mask*/
		void SetAffinityMask(ThreadAffinityMask affinityMask);
#	endif

	private:
		struct SharedBlock;

		SharedBlock* _sharedBlock;

		/** @brief Spawns a new thread, called only from constructors */
		bool Run(const ThreadOptions& options, ThreadFuncDelegate fn, void* arg);

		/** @brief Drops one reference, the last one closes the handle or detaches the thread */
		static void ReleaseSharedBlock(SharedBlock* sharedBlock, bool fromOwnThread) noexcept;

		template<class Tuple, std::size_t... Indices>
		static void Invoke(void* rawVals) noexcept {
			const std::unique_ptr<Tuple> fnVals(static_cast<Tuple*>(rawVals));
			Tuple& tup = *fnVals;
			std::invoke(Death::move(std::get<Indices>(tup))...);
		}

		template<class Tuple, std::size_t... Indices>
		static constexpr auto GetInvoke(std::index_sequence<Indices...>) noexcept {
			return &Invoke<Tuple, Indices...>;
		}

		template<class Fn, class ...Args>
		void RunTemplate(const ThreadOptions& options, Fn&& fn, Args&&... args) {
			using Tuple = std::tuple<std::decay_t<Fn>, std::decay_t<Args>...>;
			auto decayCopied = std::make_unique<Tuple>(Death::forward<Fn>(fn), Death::forward<Args>(args)...);
			constexpr auto invokerProc = GetInvoke<Tuple>(std::make_index_sequence<1 + sizeof...(args)>{});

			if (Run(options, invokerProc, decayCopied.get())) {
				// Ownership transferred to the thread
				decayCopied.release();
			}
		}

#	if defined(DEATH_TARGET_WINDOWS)
#		if defined(DEATH_TARGET_MINGW)
		static unsigned int __attribute__((__stdcall__)) Process(void* arg);
#		else
		static unsigned int __stdcall Process(void* arg);
#		endif
#	else
		static void* Process(void* arg);
#	endif
#else
		Thread() = delete;
		~Thread() = delete;
#endif
	};

}}