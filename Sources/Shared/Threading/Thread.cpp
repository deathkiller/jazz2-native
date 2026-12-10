#include "Thread.h"
#include "Event.h"
#include "../Asserts.h"
#include "../Utf8.h"

#include <atomic>
#include <climits>
#include <cstring>

#if defined(DEATH_TARGET_WINDOWS)
#	include "../CommonWindows.h"
#	include <intrin.h>
#	include <process.h>
#	if defined(DEATH_TARGET_MSVC) && !defined(DEATH_SUPPRESS_THREADS)
#		include <xthreads.h>	// for _Cnd_do_broadcast_at_thread_exit()
#	endif
#else
#	include <errno.h>
#	include <limits.h>
#	include <signal.h>
#	include <time.h>		// for nanosleep()
#	include <unistd.h>		// for sysconf() and usleep()
#	include <utility>
#	if !defined(DEATH_SUPPRESS_THREADS)
#		include <pthread.h>
#		include <sched.h>	// for sched_yield()
#	endif
#endif

#if defined(__linux__)
#	include <sys/resource.h>	// for setpriority()
#	include <sys/syscall.h>
#endif

#if defined(DEATH_TARGET_APPLE)
#	include <mach/thread_act.h>
#	include <mach/thread_policy.h>
#endif

#if defined(DEATH_TARGET_EMSCRIPTEN)
#	include <emscripten/emscripten.h>
#	include <emscripten/stack.h>
#endif

#if defined(__FreeBSD__) || defined(__DragonFly__)
#	include <pthread_np.h>
#endif

#if defined(DEATH_TARGET_SWITCH)
#	include <switch.h>
#elif defined(DEATH_TARGET_N64)
#	include <n64sys.h>			// for wait_ms()
#elif defined(DEATH_TARGET_VITA)
#	include <vitasdk.h>
#elif defined(DEATH_TARGET_PSP)
#	include <pspthreadman.h>	// for sceKernelReferThreadStatus()
#elif defined(DEATH_TARGET_WIIU)
#	include <coreinit/core.h>	// for OSGetCoreCount()
#endif

// Only Windows and the desktop and mobile Unix systems can name a thread
#if !defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_EMSCRIPTEN) && !defined(DEATH_TARGET_SWITCH) && \
	!defined(DEATH_TARGET_VITA) && !defined(DEATH_TARGET_WII) && !defined(DEATH_TARGET_WIIU) && \
	!defined(DEATH_TARGET_GAMECUBE) && !defined(DEATH_TARGET_3DS) && !defined(DEATH_TARGET_DREAMCAST) && \
	!defined(DEATH_TARGET_PSP) && !defined(DEATH_TARGET_PS2) && !defined(DEATH_TARGET_AMIGAOS4) && \
	!defined(DEATH_TARGET_MORPHOS)
#	define __DEATH_THREAD_HAS_SETNAME_NP
#endif

namespace Death { namespace Threading {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	void Thread::Sleep(std::uint32_t milliseconds) noexcept
	{
#if defined(DEATH_TARGET_EMSCRIPTEN)
		emscripten_sleep(milliseconds);
#elif defined(DEATH_TARGET_SWITCH)
		const std::int64_t nanoseconds = static_cast<std::int64_t>(milliseconds) * 1000000;
		svcSleepThread(nanoseconds);
#elif defined(DEATH_TARGET_VITA)
		sceKernelDelayThread(milliseconds * 1000);
#elif defined(DEATH_TARGET_WINDOWS)
		::SleepEx(static_cast<DWORD>(milliseconds), FALSE);
#elif defined(DEATH_TARGET_N64)
		// libdragon's newlib has no usleep(), and there is no scheduler to give the time back to anyway
		wait_ms(milliseconds);
#elif defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_GAMECUBE) || \
		defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_PSP) || \
		defined(DEATH_TARGET_PS2) || defined(DEATH_TARGET_PS3) || defined(DEATH_TARGET_AMIGAOS) || \
		defined(DEATH_TARGET_AMIGAOS4) || defined(DEATH_TARGET_MORPHOS) || defined(DEATH_TARGET_DOS)
		// Not all of these C libraries have nanosleep()
		::usleep(milliseconds * 1000);
#else
		struct timespec requested, remaining;
		requested.tv_sec = static_cast<time_t>(milliseconds / 1000);
		requested.tv_nsec = static_cast<long>(milliseconds % 1000) * 1000000L;
		// nanosleep() returns early when a signal is delivered, so continue with the remaining time
		while (::nanosleep(&requested, &remaining) == -1 && errno == EINTR) {
			requested = remaining;
		}
#endif
	}

#if defined(DEATH_TARGET_PSP)
	void Thread::DisableFpuTraps(bool trace)
	{
		// FCSR (coprocessor 1, control register 31) has the enables in bits 7-11, the cause bits in 12-17
		// and the sticky flags in 2-6, all of them are cleared
		std::uint32_t fcsr = 0;
		__asm__ __volatile__("cfc1 %0, $31" : "=r"(fcsr));
		const std::uint32_t before = fcsr;
		fcsr &= ~std::uint32_t(0x0003FF7C);
		__asm__ __volatile__("ctc1 %0, $31" :: "r"(fcsr));
		if (trace) {
			std::uint32_t after = 0;
			__asm__ __volatile__("cfc1 %0, $31" : "=r"(after));
			LOGI("FPU traps disabled: FCSR 0x{:.8x} -> 0x{:.8x} (enables were 0x{:.2x})",
				before, after, (before >> 7) & 0x1F);
		}
	}
#endif

#if !defined(DEATH_SUPPRESS_THREADS)

	namespace
	{
		/** @brief Copies at most `destinationSize - 1` bytes and terminates the string, without cutting a UTF-8 sequence in half */
		void CopyTruncatedUtf8(char* destination, std::size_t destinationSize, const char* source) noexcept
		{
			std::size_t length = 0;
			if (source != nullptr) {
				length = Utf8::FitPrefix(source, destinationSize - 1);
				std::memcpy(destination, source, length);
			}
			destination[length] = '\0';
		}

#if defined(DEATH_TARGET_WINDOWS) && !defined(PTW32_VERSION) && !defined(__WINPTHREADS_VERSION)
		constexpr std::uint32_t MaxThreadNameLength = 256;

		void SetThreadName(HANDLE handle, const char* name)
		{
			using _SetThreadDescription = HRESULT(WINAPI*)(HANDLE hThread, PCWSTR lpThreadDescription);

			static auto setThreadDescription = (_SetThreadDescription)::GetProcAddress(::GetModuleHandle(L"kernel32.dll"), "SetThreadDescription");
			if (setThreadDescription != nullptr) {
				wchar_t buffer[MaxThreadNameLength];
				Death::Utf8::ToUtf16(buffer, name);
				setThreadDescription(handle, buffer);
				return;
			}

#	if !defined(DEATH_TARGET_MINGW)
			// The legacy way is understood only by an attached debugger, raising the exception without one is a waste
			if (!::IsDebuggerPresent()) {
				return;
			}

			constexpr DWORD MS_VC_EXCEPTION = 0x406D1388;

#		pragma pack(push, 8)
			struct THREADNAME_INFO {
				DWORD dwType;
				LPCSTR szName;
				DWORD dwThreadID;
				DWORD dwFlags;
			};
#		pragma pack(pop)

			THREADNAME_INFO info;
			info.dwType = 0x1000;
			info.szName = name;
			info.dwThreadID = ::GetThreadId(handle);
			info.dwFlags = 0;

			__try {
				::RaiseException(MS_VC_EXCEPTION, 0, sizeof(info) / sizeof(ULONG_PTR), reinterpret_cast<ULONG_PTR*>(&info));
			} __except (EXCEPTION_EXECUTE_HANDLER) {
			}
#	endif
		}
#else
		constexpr std::uint32_t MaxThreadNameLength = 16;
#endif

		// Join states of Thread::SharedBlock::_joinState
		constexpr std::uint32_t JoinStateNone = 0;
		constexpr std::uint32_t JoinStateJoining = 1;
		constexpr std::uint32_t JoinStateJoined = 2;

#if defined(__DEATH_THREAD_HAS_AFFINITY) && !defined(DEATH_TARGET_WINDOWS) && !defined(DEATH_TARGET_APPLE)
#	if defined(CPU_SETSIZE)
		DEATH_UNUSED constexpr std::int32_t CpuSetSize = CPU_SETSIZE;
#	else
		// Some C libraries have cpu_set_t without it (e.g., the one of Vita)
		DEATH_UNUSED constexpr std::int32_t CpuSetSize = static_cast<std::int32_t>(sizeof(cpu_set_t) * 8);
#	endif
#endif

#if defined(__DEATH_THREAD_HAS_PRIORITY)
		ThreadPriority ClampPriority(std::int32_t value) noexcept
		{
			return static_cast<ThreadPriority>(value < -2 ? -2 : (value > 2 ? 2 : value));
		}

#	if defined(__linux__)
		constexpr std::int32_t NoPriorityRequested = INT32_MIN;

		// Per-thread nice values, because the default SCHED_OTHER policy accepts only priority 0
		constexpr std::int32_t NiceValues[] = { 10, 5, 0, -5, -10 };

		bool ApplyNiceValue(pid_t tid, ThreadPriority priority) noexcept
		{
			return (::setpriority(PRIO_PROCESS, static_cast<id_t>(tid), NiceValues[static_cast<std::int32_t>(priority) + 2]) == 0);
		}

		ThreadPriority NiceValueToPriority(std::int32_t nice) noexcept
		{
			if (nice >= 8) return ThreadPriority::Lowest;
			if (nice >= 3) return ThreadPriority::BelowNormal;
			if (nice > -3) return ThreadPriority::Normal;
			if (nice > -8) return ThreadPriority::AboveNormal;
			return ThreadPriority::Highest;
		}
#	elif !defined(DEATH_TARGET_WINDOWS)
		// Spreads the relative priorities over the range of the current scheduling policy
		bool GetPriorityRange(int policy, std::int32_t& mid, std::int32_t& step) noexcept
		{
			std::int32_t minPriority = sched_get_priority_min(policy);
			std::int32_t maxPriority = sched_get_priority_max(policy);
			if (minPriority < 0 || maxPriority <= minPriority) {
				return false;
			}
			mid = (minPriority + maxPriority) / 2;
			step = (maxPriority - minPriority) / 4;
			return (step > 0);
		}
#	endif
#endif

#if !defined(DEATH_TARGET_WINDOWS)
		// Used when no stack size is requested, 0 leaves it to the system
#	if defined(DEATH_TARGET_PSP)
		// The system gives 32 kB. Stacks come from a small pool the firmware keeps back, on hardware 128 kB
		// already fails with EAGAIN for the second thread.
		constexpr std::size_t DefaultStackSize = 64 * 1024;
#	elif defined(DEATH_TARGET_3DS)
		constexpr std::size_t DefaultStackSize = 128 * 1024;
#	elif defined(DEATH_TARGET_VITA)
		constexpr std::size_t DefaultStackSize = 256 * 1024;
#	else
		constexpr std::size_t DefaultStackSize = 0;
#	endif

		std::size_t AdjustStackSize(std::size_t stackSize) noexcept
		{
#	if defined(PTHREAD_STACK_MIN)
			if (stackSize < static_cast<std::size_t>(PTHREAD_STACK_MIN)) {
				stackSize = static_cast<std::size_t>(PTHREAD_STACK_MIN);
			}
#	endif
#	if defined(DEATH_TARGET_APPLE)
			// macOS and iOS accept only multiples of the page size, elsewhere the system rounds it itself.
			// It can't be done everywhere, the C libraries of consoles declare sysconf() but don't have it.
			long pageSize = sysconf(_SC_PAGESIZE);
			if (pageSize > 0) {
				std::size_t page = static_cast<std::size_t>(pageSize);
				stackSize = (stackSize + page - 1) / page * page;
			}
#	endif
			return stackSize;
		}
#endif
	}

#if defined(__DEATH_THREAD_HAS_AFFINITY)

	void ThreadAffinityMask::Zero()
	{
#	if defined(DEATH_TARGET_WINDOWS)
		affinityMask_ = 0;
#	elif defined(DEATH_TARGET_APPLE)
		affinityTag_ = THREAD_AFFINITY_TAG_NULL;
#	else
		CPU_ZERO(&cpuSet_);
#	endif
	}

	void ThreadAffinityMask::Set(std::int32_t cpuNum)
	{
#	if defined(DEATH_TARGET_WINDOWS)
		DEATH_ASSERT(cpuNum >= 0 && cpuNum < std::int32_t(sizeof(affinityMask_) * 8), "CPU number is out of range", );
		affinityMask_ |= static_cast<std::uintptr_t>(1) << cpuNum;
#	elif defined(DEATH_TARGET_APPLE)
		DEATH_ASSERT(cpuNum >= 0 && cpuNum < std::int32_t(sizeof(affinityTag_) * 8), "CPU number is out of range", );
		affinityTag_ = static_cast<integer_t>(static_cast<std::uint32_t>(affinityTag_) | (1u << cpuNum));
#	else
		DEATH_ASSERT(cpuNum >= 0 && cpuNum < CpuSetSize, "CPU number is out of range", );
		CPU_SET(cpuNum, &cpuSet_);
#	endif
	}

	void ThreadAffinityMask::Clear(std::int32_t cpuNum)
	{
#	if defined(DEATH_TARGET_WINDOWS)
		DEATH_ASSERT(cpuNum >= 0 && cpuNum < std::int32_t(sizeof(affinityMask_) * 8), "CPU number is out of range", );
		affinityMask_ &= ~(static_cast<std::uintptr_t>(1) << cpuNum);
#	elif defined(DEATH_TARGET_APPLE)
		DEATH_ASSERT(cpuNum >= 0 && cpuNum < std::int32_t(sizeof(affinityTag_) * 8), "CPU number is out of range", );
		affinityTag_ = static_cast<integer_t>(static_cast<std::uint32_t>(affinityTag_) & ~(1u << cpuNum));
#	else
		DEATH_ASSERT(cpuNum >= 0 && cpuNum < CpuSetSize, "CPU number is out of range", );
		CPU_CLR(cpuNum, &cpuSet_);
#	endif
	}

	bool ThreadAffinityMask::IsSet(std::int32_t cpuNum) const
	{
#	if defined(DEATH_TARGET_WINDOWS)
		DEATH_ASSERT(cpuNum >= 0 && cpuNum < std::int32_t(sizeof(affinityMask_) * 8), "CPU number is out of range", false);
		return ((affinityMask_ >> cpuNum) & 1) != 0;
#	elif defined(DEATH_TARGET_APPLE)
		DEATH_ASSERT(cpuNum >= 0 && cpuNum < std::int32_t(sizeof(affinityTag_) * 8), "CPU number is out of range", false);
		return ((static_cast<std::uint32_t>(affinityTag_) >> cpuNum) & 1u) != 0;
#	else
		DEATH_ASSERT(cpuNum >= 0 && cpuNum < CpuSetSize, "CPU number is out of range", false);
		return CPU_ISSET(cpuNum, &cpuSet_) != 0;
#	endif
	}

#endif

	struct Thread::SharedBlock
	{
		// One reference per Thread object and one held by the thread itself until it finishes
		std::atomic_int32_t _refCount;
		// See JoinState* constants, only one caller may reap the thread on POSIX
		std::atomic_uint32_t _joinState;
		// Signaled when the thread function returns
		ManualResetEvent _finished;
#if defined(DEATH_TARGET_WINDOWS)
		HANDLE _handle;
#else
		pthread_t _handle;
#endif
#if defined(__linux__)
		// Kernel thread ID, published by the thread itself, needed for per-thread nice values
		std::atomic<pid_t> _tid;
		// Priority requested before the thread published its ID, applied by the thread itself
		std::atomic_int32_t _requestedPriority;
#endif
		ThreadFuncDelegate _fn;
		void* _arg;
		char _name[64];
	};

	Thread::Thread() noexcept
		: _sharedBlock(nullptr)
	{
	}

	Thread::Thread(ThreadFuncDelegate fn, void* arg)
		: _sharedBlock(nullptr)
	{
		Run(ThreadOptions{}, fn, arg);
	}

	Thread::Thread(const ThreadOptions& options, ThreadFuncDelegate fn, void* arg)
		: _sharedBlock(nullptr)
	{
		Run(options, fn, arg);
	}

	Thread::~Thread()
	{
		Detach();
	}

	Thread::Thread(const Thread& other) noexcept
		: _sharedBlock(other._sharedBlock)
	{
		if (_sharedBlock != nullptr) {
			_sharedBlock->_refCount.fetch_add(1, std::memory_order_relaxed);
		}
	}

	Thread& Thread::operator=(const Thread& other) noexcept
	{
		if (this != &other) {
			// Take the new reference before dropping the old one, both may point to the same block
			SharedBlock* sharedBlock = other._sharedBlock;
			if (sharedBlock != nullptr) {
				sharedBlock->_refCount.fetch_add(1, std::memory_order_relaxed);
			}
			Detach();
			_sharedBlock = sharedBlock;
		}
		return *this;
	}

	Thread::Thread(Thread&& other) noexcept
		: _sharedBlock(other._sharedBlock)
	{
		other._sharedBlock = nullptr;
	}

	Thread& Thread::operator=(Thread&& other) noexcept
	{
		if (this != &other) {
			Detach();
			_sharedBlock = other._sharedBlock;
			other._sharedBlock = nullptr;
		}
		return *this;
	}

	Thread::operator bool() const noexcept
	{
		return (_sharedBlock != nullptr);
	}

	bool Thread::IsRunning() const noexcept
	{
		return (_sharedBlock != nullptr && !_sharedBlock->_finished.IsSignaled());
	}

	std::uint32_t Thread::GetProcessorCount() noexcept
	{
#if defined(DEATH_TARGET_WINDOWS_RT)
		SYSTEM_INFO si;
		::GetNativeSystemInfo(&si);
		return si.dwNumberOfProcessors;
#elif defined(DEATH_TARGET_WINDOWS)
		// GetSystemInfo() counts only the processor group of the calling thread (at most 64 processors)
		DWORD count = ::GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
		if (count == 0) {
			SYSTEM_INFO si;
			::GetSystemInfo(&si);
			count = si.dwNumberOfProcessors;
		}
		return count;
#elif defined(DEATH_TARGET_SWITCH)
		// Applications can run only on the cores in their core mask (usually 3 of 4)
		std::uint64_t coreMask = 0;
		if (R_SUCCEEDED(svcGetInfo(&coreMask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) && coreMask != 0) {
			return static_cast<std::uint32_t>(__builtin_popcountll(coreMask));
		}
		return 3;
#elif defined(DEATH_TARGET_WIIU)
		return static_cast<std::uint32_t>(OSGetCoreCount());
#elif defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_GAMECUBE) || defined(DEATH_TARGET_DREAMCAST) || \
		defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_3DS)
		// The second core of the 3DS belongs to the system, applications get only a slice of it
		return 1;
#else
		long int confRet = -1;
#	if defined(_SC_NPROCESSORS_ONLN)
		confRet = sysconf(_SC_NPROCESSORS_ONLN);
#	elif defined(_SC_NPROC_ONLN)
		confRet = sysconf(_SC_NPROC_ONLN);
#	endif
		return (confRet > 0 ? static_cast<std::uint32_t>(confRet) : 0);
#endif
	}

	bool Thread::Run(const ThreadOptions& options, ThreadFuncDelegate fn, void* arg)
	{
		DEATH_DEBUG_ASSERT(_sharedBlock == nullptr);

		SharedBlock* sharedBlock = new SharedBlock();
		sharedBlock->_refCount.store(2, std::memory_order_relaxed);	// This object and the thread itself
		sharedBlock->_joinState.store(JoinStateNone, std::memory_order_relaxed);
#if defined(__linux__)
		sharedBlock->_tid.store(0, std::memory_order_relaxed);
		sharedBlock->_requestedPriority.store(NoPriorityRequested, std::memory_order_relaxed);
#endif
		sharedBlock->_fn = fn;
		sharedBlock->_arg = arg;
		CopyTruncatedUtf8(sharedBlock->_name, sizeof(sharedBlock->_name), options.Name);

#if defined(DEATH_TARGET_WINDOWS)
		unsigned int stackSize = static_cast<unsigned int>(options.StackSize > UINT_MAX ? UINT_MAX : options.StackSize);
		sharedBlock->_handle = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, stackSize, Thread::Process, sharedBlock,
			stackSize != 0 ? STACK_SIZE_PARAM_IS_A_RESERVATION : 0, nullptr));
		if (sharedBlock->_handle == NULL) {
			DWORD error = ::GetLastError();
			delete sharedBlock;
			LOGF("_beginthreadex() failed with error 0x{:.8x}", error);
			return false;
		}
#else
		const std::size_t stackSize = (options.StackSize != 0 ? options.StackSize : DefaultStackSize);
		pthread_attr_t attr;
		pthread_attr_t* attrPtr = nullptr;
		if (stackSize != 0 && pthread_attr_init(&attr) == 0) {
			attrPtr = &attr;
			pthread_attr_setstacksize(&attr, AdjustStackSize(stackSize));
		}
		const int error = pthread_create(&sharedBlock->_handle, attrPtr, Thread::Process, sharedBlock);
		if (attrPtr != nullptr) {
			pthread_attr_destroy(attrPtr);
		}
		if (error != 0) {
			delete sharedBlock;
			LOGF("pthread_create() failed with error {}", error);
			return false;
		}
#endif

		_sharedBlock = sharedBlock;
		return true;
	}

	bool Thread::Join()
	{
		return Join(Implementation::Infinite);
	}

	bool Thread::Join(std::uint32_t timeoutMs)
	{
		SharedBlock* sharedBlock = _sharedBlock;
		if (sharedBlock == nullptr) {
			return false;
		}
		if (sharedBlock->_joinState.load(std::memory_order_acquire) == JoinStateJoined) {
			return true;
		}

#if defined(DEATH_TARGET_WINDOWS)
		DEATH_ASSERT(::GetThreadId(sharedBlock->_handle) != ::GetCurrentThreadId(), "A thread cannot join itself", false);
#else
		DEATH_ASSERT(!pthread_equal(sharedBlock->_handle, pthread_self()), "A thread cannot join itself", false);
#endif

		// Keeps the block alive if another thread detaches or reassigns this object during the wait
		sharedBlock->_refCount.fetch_add(1, std::memory_order_relaxed);

#if defined(DEATH_TARGET_WINDOWS)
		// The handle stays valid until the last reference is dropped, so any number of copies can wait on it
		bool joined = (::WaitForSingleObject(sharedBlock->_handle, timeoutMs) == WAIT_OBJECT_0);
		if (joined) {
			sharedBlock->_joinState.store(JoinStateJoined, std::memory_order_release);
		}
#else
		// The completion event allows a timed join on all platforms, pthread_join() then returns almost immediately
		bool joined = (timeoutMs == Implementation::Infinite || sharedBlock->_finished.Wait(timeoutMs));
		if (joined) {
			// Exactly one caller reaps the thread with pthread_join(), any others wait until it's done
			std::uint32_t state = JoinStateNone;
			if (sharedBlock->_joinState.compare_exchange_strong(state, JoinStateJoining,
					std::memory_order_acq_rel, std::memory_order_acquire)) {
				pthread_join(sharedBlock->_handle, nullptr);
				sharedBlock->_joinState.store(JoinStateJoined, std::memory_order_release);
				Implementation::WakeByAddressAll(sharedBlock->_joinState);
			} else {
				while (state != JoinStateJoined) {
					Implementation::WaitOnAddress(sharedBlock->_joinState, state, Implementation::Infinite);
					state = sharedBlock->_joinState.load(std::memory_order_acquire);
				}
			}
		}
#endif

		ReleaseSharedBlock(sharedBlock, false);
		return joined;
	}

	void Thread::Detach() noexcept
	{
		SharedBlock* sharedBlock = _sharedBlock;
		_sharedBlock = nullptr;
		if (sharedBlock != nullptr) {
			ReleaseSharedBlock(sharedBlock, false);
		}
	}

	void Thread::ReleaseSharedBlock(SharedBlock* sharedBlock, bool fromOwnThread) noexcept
	{
		// This returns the value before decrementing
		if (sharedBlock->_refCount.fetch_sub(1, std::memory_order_acq_rel) != 1) {
			return;
		}

#if defined(DEATH_TARGET_WINDOWS)
		static_cast<void>(fromOwnThread);
		::CloseHandle(sharedBlock->_handle);
#else
		// Not joined, so detach it and let the system reclaim it once it exits
		if (sharedBlock->_joinState.load(std::memory_order_acquire) != JoinStateJoined) {
			pthread_detach(fromOwnThread ? pthread_self() : sharedBlock->_handle);
		}
#endif
		delete sharedBlock;
	}

	void Thread::SetName(const char* name)
	{
		if (_sharedBlock == nullptr) {
			return;
		}

#if defined(DEATH_TARGET_WINDOWS)
		SetThreadName(_sharedBlock->_handle, name);
#elif defined(__DEATH_THREAD_HAS_SETNAME_NP) && !defined(DEATH_TARGET_APPLE)
		if (_sharedBlock->_joinState.load(std::memory_order_acquire) == JoinStateJoined) {
			return;
		}
		char buffer[MaxThreadNameLength];
		CopyTruncatedUtf8(buffer, sizeof(buffer), name);
		pthread_setname_np(_sharedBlock->_handle, buffer);
#else
		static_cast<void>(name);
#endif
	}

	void Thread::SetCurrentName(const char* name)
	{
#if defined(DEATH_TARGET_WINDOWS)
		SetThreadName(::GetCurrentThread(), name);
#elif defined(__DEATH_THREAD_HAS_SETNAME_NP)
		char buffer[MaxThreadNameLength];
		CopyTruncatedUtf8(buffer, sizeof(buffer), name);
#	if !defined(DEATH_TARGET_APPLE)
		pthread_setname_np(pthread_self(), buffer);
#	else
		pthread_setname_np(buffer);
#	endif
#else
		static_cast<void>(name);
#endif
	}

#if defined(__DEATH_THREAD_HAS_PRIORITY)
	ThreadPriority Thread::GetPriority() const
	{
		if (_sharedBlock == nullptr) {
			return ThreadPriority::Normal;
		}

#	if defined(DEATH_TARGET_WINDOWS)
		int priority = ::GetThreadPriority(_sharedBlock->_handle);
		return (priority != THREAD_PRIORITY_ERROR_RETURN ? ClampPriority(priority) : ThreadPriority::Normal);
#	elif defined(__linux__)
		pid_t tid = _sharedBlock->_tid.load(std::memory_order_seq_cst);
		if (tid == 0 || _sharedBlock->_finished.IsSignaled()) {
			std::int32_t requested = _sharedBlock->_requestedPriority.load(std::memory_order_relaxed);
			return (requested != NoPriorityRequested ? ClampPriority(requested) : ThreadPriority::Normal);
		}
		errno = 0;
		int nice = ::getpriority(PRIO_PROCESS, static_cast<id_t>(tid));
		return (nice != -1 || errno == 0 ? NiceValueToPriority(nice) : ThreadPriority::Normal);
#	else
		if (_sharedBlock->_joinState.load(std::memory_order_acquire) == JoinStateJoined) {
			return ThreadPriority::Normal;
		}
		int policy;
		struct sched_param param;
		std::int32_t mid, step;
		if (pthread_getschedparam(_sharedBlock->_handle, &policy, &param) != 0 || !GetPriorityRange(policy, mid, step)) {
			return ThreadPriority::Normal;
		}
		std::int32_t offset = param.sched_priority - mid;
		// Round to the nearest level
		return ClampPriority((offset >= 0 ? offset + step / 2 : offset - step / 2) / step);
#	endif
	}

	bool Thread::SetPriority(ThreadPriority priority)
	{
		if (_sharedBlock == nullptr) {
			return false;
		}

#	if defined(DEATH_TARGET_WINDOWS)
		// THREAD_PRIORITY_LOWEST to THREAD_PRIORITY_HIGHEST have the same values
		return ::SetThreadPriority(_sharedBlock->_handle, static_cast<int>(priority)) != FALSE;
#	elif defined(__linux__)
		if (_sharedBlock->_finished.IsSignaled()) {
			// The kernel thread ID may already belong to another thread
			return false;
		}
		// Either this call sees the published ID, or the thread sees the requested priority (or both)
		_sharedBlock->_requestedPriority.store(static_cast<std::int32_t>(priority), std::memory_order_seq_cst);
		pid_t tid = _sharedBlock->_tid.load(std::memory_order_seq_cst);
		if (tid == 0) {
			// The thread hasn't started yet, it applies the priority itself
			return true;
		}
		return ApplyNiceValue(tid, priority);
#	else
		if (_sharedBlock->_joinState.load(std::memory_order_acquire) == JoinStateJoined) {
			return false;
		}
		int policy;
		struct sched_param param;
		std::int32_t mid, step;
		if (pthread_getschedparam(_sharedBlock->_handle, &policy, &param) != 0 || !GetPriorityRange(policy, mid, step)) {
			return false;
		}
		param.sched_priority = mid + static_cast<std::int32_t>(priority) * step;
		return (pthread_setschedparam(_sharedBlock->_handle, policy, &param) == 0);
#	endif
	}
#endif

	std::uintptr_t Thread::GetCurrentId() noexcept
	{
#if defined(DEATH_TARGET_WINDOWS)
		return static_cast<std::uintptr_t>(::GetCurrentThreadId());
#elif defined(DEATH_TARGET_APPLE) || defined(DEATH_TARGET_SWITCH) || defined(DEATH_TARGET_WII) || \
		defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_GAMECUBE) || defined(DEATH_TARGET_3DS) || \
		defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_PS2) || defined(__FreeBSD__) || defined(__DragonFly__)
		return reinterpret_cast<std::uintptr_t>(pthread_self());
#else
		return static_cast<std::uintptr_t>(pthread_self());
#endif
	}

	bool Thread::GetCurrentStackInfo(std::size_t& stackSize, std::size_t& stackRemaining) noexcept
	{
		stackSize = 0;
		stackRemaining = 0;

#if defined(DEATH_TARGET_GCC) || defined(DEATH_TARGET_CLANG)
		const std::uintptr_t sp = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
#elif defined(DEATH_TARGET_MSVC)
		const std::uintptr_t sp = reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
#else
		volatile char probe = 0;
		const std::uintptr_t sp = reinterpret_cast<std::uintptr_t>(&probe);
#endif

#if defined(DEATH_TARGET_WINDOWS)
		MEMORY_BASIC_INFORMATION mbi = {};
		if (!::VirtualQuery(reinterpret_cast<LPCVOID>(sp), &mbi, sizeof(mbi))) {
			return false;
		}

		// Walks the whole reservation up from its base to find the top and the size of the guard pages
		const std::uintptr_t base = reinterpret_cast<std::uintptr_t>(mbi.AllocationBase);
		std::uintptr_t cursor = base, guardBytes = 0, top = 0;
		while (::VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &mbi, sizeof(mbi))) {
			if (reinterpret_cast<std::uintptr_t>(mbi.AllocationBase) != base || mbi.RegionSize == 0) {
				break;
			}
			if (mbi.Protect & PAGE_GUARD) {
				guardBytes += mbi.RegionSize;
			}
			top = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
			cursor = top;
		}
		if (top <= base) {
			return false;
		}

		stackSize = static_cast<std::size_t>(top - base);
		const std::size_t used = static_cast<std::size_t>(top - sp);
		if (stackSize > used + guardBytes) {
			stackRemaining = stackSize - used - guardBytes;
		}
		return true;
#elif defined(DEATH_TARGET_EMSCRIPTEN)
		// The stack grows down from the base to the end
		const std::uintptr_t high = emscripten_stack_get_base();
		const std::uintptr_t low = emscripten_stack_get_end();
		if (high <= low) {
			return false;
		}
		stackSize = static_cast<std::size_t>(high - low);
		if (sp >= low && sp <= high) {
			stackRemaining = static_cast<std::size_t>(sp - low);
		}
		return true;
#elif defined(DEATH_TARGET_SWITCH)
		const auto* self = threadGetSelf();
		if (self == nullptr || self->stack_mem == nullptr || self->stack_sz == 0) {
			return false;
		}
		stackSize = self->stack_sz;
		const std::uintptr_t low = reinterpret_cast<std::uintptr_t>(self->stack_mem);
		if (sp >= low && sp <= low + stackSize) {
			stackRemaining = static_cast<std::size_t>(sp - low);
		}
		return true;
#elif defined(DEATH_TARGET_PSP) || defined(DEATH_TARGET_VITA)
		SceKernelThreadInfo info = {};
		info.size = sizeof(SceKernelThreadInfo);
		const SceUID id = sceKernelGetThreadId();
		// The structures have the same two members on both handhelds, only the function differs
#	if defined(DEATH_TARGET_PSP)
		if (id < 0 || sceKernelReferThreadStatus(id, &info) != 0 || info.stackSize <= 0) {
#	else
		if (id < 0 || sceKernelGetThreadInfo(id, &info) != 0 || info.stackSize <= 0) {
#	endif
			return false;
		}
		stackSize = static_cast<std::size_t>(info.stackSize);
		const std::uintptr_t low = reinterpret_cast<std::uintptr_t>(info.stack);
		if (sp > low && sp <= low + stackSize) {
			stackRemaining = static_cast<std::size_t>(sp - low);
		}
		return true;
#elif defined(DEATH_TARGET_WII) || defined(DEATH_TARGET_WIIU) || defined(DEATH_TARGET_GAMECUBE) || \
		defined(DEATH_TARGET_3DS) || defined(DEATH_TARGET_DREAMCAST) || defined(DEATH_TARGET_PS2) || \
		defined(DEATH_TARGET_AMIGAOS4) || defined(DEATH_TARGET_MORPHOS)
		static_cast<void>(sp);
		return false;
#elif defined(DEATH_TARGET_APPLE)
		// The returned address is the high end of the stack
		const pthread_t self = pthread_self();
		const std::uintptr_t high = reinterpret_cast<std::uintptr_t>(pthread_get_stackaddr_np(self));
		stackSize = pthread_get_stacksize_np(self);
		if (sp < high && sp >= high - stackSize) {
			stackRemaining = static_cast<std::size_t>(sp - (high - stackSize));
		}
		return true;
#else
		pthread_attr_t attr;
		if (pthread_getattr_np(pthread_self(), &attr) != 0) {
			return false;
		}

		void* stackAddress = nullptr;
		std::size_t size = 0;
		if (pthread_attr_getstack(&attr, &stackAddress, &size) == 0 && size != 0) {
			std::size_t guardSize = 0;
			pthread_attr_getguardsize(&attr, &guardSize);

			stackSize = size;
			const std::uintptr_t low = reinterpret_cast<std::uintptr_t>(stackAddress);
			if (sp >= low && sp <= low + size && sp - low > guardSize) {
				stackRemaining = static_cast<std::size_t>(sp - low) - guardSize;
			}
		}
		pthread_attr_destroy(&attr);
		return (stackSize != 0);
#endif
	}

	void Thread::YieldExecution() noexcept
	{
#if defined(DEATH_TARGET_WINDOWS)
		::Sleep(0);
#elif defined(DEATH_TARGET_DREAMCAST)
		pthread_yield();
#else
		sched_yield();
#endif
	}

#if defined(__DEATH_THREAD_HAS_AFFINITY)
	ThreadAffinityMask Thread::GetAffinityMask() const
	{
		ThreadAffinityMask affinityMask;

		if (_sharedBlock == nullptr || _sharedBlock->_joinState.load(std::memory_order_acquire) == JoinStateJoined) {
			LOGW("Can't get the affinity for a thread that is not running");
			return affinityMask;
		}

#	if defined(DEATH_TARGET_WINDOWS)
		// Reads the mask without changing it, unlike SetThreadAffinityMask()
		GROUP_AFFINITY groupAffinity = {};
		if (::GetThreadGroupAffinity(_sharedBlock->_handle, &groupAffinity)) {
			affinityMask.affinityMask_ = static_cast<std::uintptr_t>(groupAffinity.Mask);
		}
#	elif defined(DEATH_TARGET_APPLE)
		thread_affinity_policy_data_t threadAffinityPolicy;
		thread_port_t threadPort = pthread_mach_thread_np(_sharedBlock->_handle);
		mach_msg_type_number_t policyCount = THREAD_AFFINITY_POLICY_COUNT;
		boolean_t getDefault = FALSE;
		thread_policy_get(threadPort, THREAD_AFFINITY_POLICY, reinterpret_cast<thread_policy_t>(&threadAffinityPolicy), &policyCount, &getDefault);
		affinityMask.affinityTag_ = threadAffinityPolicy.affinity_tag;
#	else
		pthread_getaffinity_np(_sharedBlock->_handle, sizeof(cpu_set_t), &affinityMask.cpuSet_);
#	endif

		return affinityMask;
	}

	void Thread::SetAffinityMask(ThreadAffinityMask affinityMask)
	{
		if (_sharedBlock == nullptr || _sharedBlock->_joinState.load(std::memory_order_acquire) == JoinStateJoined) {
			LOGW("Can't set the affinity mask for a thread that is not running");
			return;
		}

#	if defined(DEATH_TARGET_WINDOWS)
		::SetThreadAffinityMask(_sharedBlock->_handle, static_cast<DWORD_PTR>(affinityMask.affinityMask_));
#	elif defined(DEATH_TARGET_APPLE)
		thread_affinity_policy_data_t threadAffinityPolicy = { affinityMask.affinityTag_ };
		thread_port_t threadPort = pthread_mach_thread_np(_sharedBlock->_handle);
		thread_policy_set(threadPort, THREAD_AFFINITY_POLICY, reinterpret_cast<thread_policy_t>(&threadAffinityPolicy), THREAD_AFFINITY_POLICY_COUNT);
#	else
		pthread_setaffinity_np(_sharedBlock->_handle, sizeof(cpu_set_t), &affinityMask.cpuSet_);
#	endif
	}
#endif

#if defined(DEATH_TARGET_WINDOWS)
#	if defined(DEATH_TARGET_MINGW)
	unsigned int __attribute__((__stdcall__)) Thread::Process(void* arg)
#	else
	unsigned int __stdcall Thread::Process(void* arg)
#	endif
#else
	void* Thread::Process(void* arg)
#endif
	{
		SharedBlock* sharedBlock = static_cast<SharedBlock*>(arg);

#if defined(DEATH_TARGET_PSP)
		DisableFpuTraps(false);
#endif

#if defined(__linux__)
		// Either this thread sees a priority requested before, or SetPriority() sees the published ID (or both)
		pid_t tid = static_cast<pid_t>(::syscall(SYS_gettid));
		sharedBlock->_tid.store(tid, std::memory_order_seq_cst);
		std::int32_t requestedPriority = sharedBlock->_requestedPriority.load(std::memory_order_seq_cst);
		if (requestedPriority != NoPriorityRequested) {
			ApplyNiceValue(tid, ClampPriority(requestedPriority));
		}
#endif

		if (sharedBlock->_name[0] != '\0') {
			SetCurrentName(sharedBlock->_name);
		}

		sharedBlock->_fn(sharedBlock->_arg);

#if defined(DEATH_TARGET_WINDOWS) && defined(DEATH_TARGET_MSVC)
		// Needed by std::notify_all_at_thread_exit() and the "at thread exit" functions of std::promise
		_Cnd_do_broadcast_at_thread_exit();
#endif

		// The thread keeps its reference until here, so the block is still alive even if the thread was detached
		sharedBlock->_finished.SetEvent();
		ReleaseSharedBlock(sharedBlock, true);

#if defined(DEATH_TARGET_WINDOWS)
		return 0;
#else
		return nullptr;
#endif
	}

#endif

}}