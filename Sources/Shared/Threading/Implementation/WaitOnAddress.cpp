#include "WaitOnAddress.h"

#if defined(__DEATH_WAITONADDRESS_EMULATED) && !defined(DEATH_TARGET_WINDOWS)
#	include <errno.h>
#	include <pthread.h>
#	include <time.h>
#endif

namespace Death { namespace Threading { namespace Implementation {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

#if defined(DEATH_TARGET_WINDOWS)
	std::atomic<std::uint32_t> _waitOnAddressState{0};
	std::atomic<WaitOnAddressDelegate> _waitOnAddress{nullptr};
	std::atomic<WakeByAddressDelegate> _wakeByAddressAll{nullptr};
	std::atomic<WakeByAddressDelegate> _wakeByAddressSingle{nullptr};

	bool ResolveWaitOnAddress() noexcept
	{
		WaitOnAddressDelegate waitOnAddress = nullptr;
		WakeByAddressDelegate wakeByAddressAll = nullptr;
		WakeByAddressDelegate wakeByAddressSingle = nullptr;

		HMODULE kernelBase = ::GetModuleHandleW(L"KernelBase.dll");
		if (kernelBase != nullptr) {
			waitOnAddress = reinterpret_cast<WaitOnAddressDelegate>(::GetProcAddress(kernelBase, "WaitOnAddress"));
			wakeByAddressAll = reinterpret_cast<WakeByAddressDelegate>(::GetProcAddress(kernelBase, "WakeByAddressAll"));
			wakeByAddressSingle = reinterpret_cast<WakeByAddressDelegate>(::GetProcAddress(kernelBase, "WakeByAddressSingle"));
		}

		// All three must exist, otherwise everything is emulated, waiters and wakers have to use the same mechanism
		bool isNative = (waitOnAddress != nullptr && wakeByAddressAll != nullptr && wakeByAddressSingle != nullptr);
		if (isNative) {
			_waitOnAddress.store(waitOnAddress, std::memory_order_relaxed);
			_wakeByAddressAll.store(wakeByAddressAll, std::memory_order_relaxed);
			_wakeByAddressSingle.store(wakeByAddressSingle, std::memory_order_relaxed);
		}
		// Concurrent first calls resolve the same values, so racing here is harmless
		_waitOnAddressState.store(isNative ? 1 : 2, std::memory_order_release);
		return isNative;
	}
#endif

#if defined(__DEATH_WAITONADDRESS_EMULATED)
	namespace
	{
		// Fixed table of wait queues, each address hashes to one of them. Waiters on different addresses can share
		// a queue, so wakes always broadcast and every waiter re-checks its own condition (spurious wakes are allowed).
		// All members are constant-initialized, so the table is usable even during static initialization, and it's
		// never destroyed, so it's also usable during static destruction. Each bucket has its own cache line.
#	if defined(DEATH_TARGET_MSVC)
#		pragma warning(push)
#		pragma warning(disable: 4324) // Structure was padded due to alignment specifier
#	endif
		struct alignas(64) WaitBucket
		{
#	if defined(DEATH_TARGET_WINDOWS)
			SRWLOCK Lock = SRWLOCK_INIT;
			CONDITION_VARIABLE Cond = CONDITION_VARIABLE_INIT;
#	else
			pthread_mutex_t Lock = PTHREAD_MUTEX_INITIALIZER;
			pthread_cond_t Cond = PTHREAD_COND_INITIALIZER;
#	endif
		};
#	if defined(DEATH_TARGET_MSVC)
#		pragma warning(pop)
#	endif

		constexpr std::uint32_t WaitBucketCountLog2 = 6;
		WaitBucket WaitBuckets[1 << WaitBucketCountLog2];

		WaitBucket& GetWaitBucket(const void* address) noexcept
		{
			// Fibonacci hashing, the top bits of the product are the best mixed ones
			std::uint64_t hash = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(address)) * 0x9E3779B97F4A7C15ull;
			return WaitBuckets[hash >> (64 - WaitBucketCountLog2)];
		}
	}

	bool WaitOnAddressEmulated(const void* address, std::uint32_t expectedValue, std::uint32_t timeoutMilliseconds) noexcept
	{
		const auto& value = *static_cast<const std::atomic<std::uint32_t>*>(address);
		WaitBucket& bucket = GetWaitBucket(address);
		bool woken = true;

		// The value is checked under the bucket lock and the waker takes the same lock after changing the value,
		// so a wake-up that comes between the check and going to sleep cannot be lost
#	if defined(DEATH_TARGET_WINDOWS)
		::AcquireSRWLockExclusive(&bucket.Lock);
		if (value.load(std::memory_order_relaxed) == expectedValue) {
			if (!::SleepConditionVariableSRW(&bucket.Cond, &bucket.Lock, timeoutMilliseconds, 0)) {
				woken = (::GetLastError() != ERROR_TIMEOUT);
			}
		}
		::ReleaseSRWLockExclusive(&bucket.Lock);
#	else
		pthread_mutex_lock(&bucket.Lock);
		if (value.load(std::memory_order_relaxed) == expectedValue) {
			if (timeoutMilliseconds == Infinite) {
				pthread_cond_wait(&bucket.Cond, &bucket.Lock);
			} else {
#		if defined(DEATH_TARGET_APPLE)
				// Relative timeout, so it's not affected by changes of the wall clock
				struct timespec ts;
				ts.tv_sec = timeoutMilliseconds / 1000;
				ts.tv_nsec = (timeoutMilliseconds % 1000) * 1000000;
				woken = (pthread_cond_timedwait_relative_np(&bucket.Cond, &bucket.Lock, &ts) != ETIMEDOUT);
#		else
				// The statically initialized condition variable uses CLOCK_REALTIME
				struct timespec ts = GetAbsoluteTimeout(CLOCK_REALTIME, timeoutMilliseconds);
				woken = (pthread_cond_timedwait(&bucket.Cond, &bucket.Lock, &ts) != ETIMEDOUT);
#		endif
			}
		}
		pthread_mutex_unlock(&bucket.Lock);
#	endif

		return woken;
	}

	void WakeByAddressEmulated(const void* address) noexcept
	{
		WaitBucket& bucket = GetWaitBucket(address);

		// Acquiring the lock orders this wake after the value check of any waiter that's about to sleep,
		// see WaitOnAddressEmulated(), the broadcast itself doesn't need to hold the lock
#	if defined(DEATH_TARGET_WINDOWS)
		::AcquireSRWLockExclusive(&bucket.Lock);
		::ReleaseSRWLockExclusive(&bucket.Lock);
		::WakeAllConditionVariable(&bucket.Cond);
#	else
		pthread_mutex_lock(&bucket.Lock);
		pthread_mutex_unlock(&bucket.Lock);
		pthread_cond_broadcast(&bucket.Cond);
#	endif
	}
#endif

}}}