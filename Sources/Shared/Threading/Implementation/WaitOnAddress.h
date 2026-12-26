#pragma once

#include "../../CommonWindows.h"
#include "../../Asserts.h"

#include <atomic>
#include <cstdint>

#if defined(DEATH_TARGET_WINDOWS)
	// WaitOnAddress() exists since Windows 8 only, so it's resolved at runtime and emulated on Windows 7
#	define __DEATH_WAITONADDRESS_EMULATED
#elif defined(DEATH_TARGET_APPLE)
#	include <errno.h>
#	define __DEATH_WAITONADDRESS_EMULATED
#	if defined(__has_include)
#		if __has_include(<os/os_sync_wait_on_address.h>)
#			include <os/os_sync_wait_on_address.h>
#			define __DEATH_HAS_OS_SYNC_WAIT_ON_ADDRESS
#		endif
#	endif
extern "C"
{
	// Source: https://github.com/apple-oss-distributions/xnu/blob/xnu-8792.81.2/bsd/sys/ulock.h
	// Modification: added __attribute((__weak__))
	// Copyright (c) 2015 Apple Inc. All rights reserved.

	__attribute((__weak__))
	extern int __ulock_wait2(uint32_t operation, void* addr, uint64_t value, uint64_t timeout, uint64_t value2);
	__attribute((__weak__))
	extern int __ulock_wake(uint32_t operation, void* addr, uint64_t wake_value);

	/* Operation bits [7, 0] contain the operation code. */
	#define UL_COMPARE_AND_WAIT             1
	#define UL_COMPARE_AND_WAIT_SHARED      3
	#define UL_COMPARE_AND_WAIT64           5
	#define UL_COMPARE_AND_WAIT64_SHARED    6

	/* Operation bits [15, 8] contain the flags for __ulock_wake */
	#define ULF_WAKE_ALL                    0x00000100
	#define ULF_WAKE_THREAD                 0x00000200
	#define ULF_WAKE_ALLOW_NON_OWNER        0x00000400

	/* Operation bits [31, 24] contain the generic flags */
	#define ULF_NO_ERRNO                    0x01000000
}
#elif defined(__FreeBSD__) || defined(__DragonFly__)
// https://man.freebsd.org/cgi/man.cgi?query=_umtx_op
#	include <sys/types.h>
#	include <sys/umtx.h>
#	include <errno.h>
#	include <time.h>
#	define __DEATH_WAITONADDRESS_TIMESPEC
#elif (defined(__linux__) || defined(__linux)) && !defined(__LSB_VERSION__) && !defined(DEATH_TARGET_EMSCRIPTEN)
#	include <linux/futex.h>
#	include <sys/syscall.h>
#	include <errno.h>
#	include <time.h>
#	include <unistd.h>
#	define __DEATH_WAITONADDRESS_TIMESPEC
#elif defined(DEATH_TARGET_EMSCRIPTEN) && defined(__EMSCRIPTEN_PTHREADS__)
#	include <emscripten/threading.h>
#	include <errno.h>
#	include <limits.h>
#	include <math.h>
#elif defined(DEATH_TARGET_EMSCRIPTEN) || defined(DEATH_TARGET_N64) || defined(DEATH_TARGET_PS2) || \
		defined(DEATH_TARGET_PS3) || defined(DEATH_TARGET_AMIGAOS) || defined(DEATH_TARGET_MORPHOS) || \
		defined(DEATH_TARGET_DOS) || defined(DEATH_TARGET_XBOX) || defined(DEATH_TARGET_XBOX360)
	// Single-threaded builds, some of these SDKs have no pthreads at all
#else
#	include <time.h>
#	define __DEATH_WAITONADDRESS_EMULATED
#	define __DEATH_WAITONADDRESS_TIMESPEC
#endif

/**
	@brief Cross-platform "wait on address" (futex-style) primitives used to build higher-level synchronization

	Provides a uniform wrapper around each platform's address-based blocking mechanism --- `WaitOnAddress` on
	Windows 8 and later, `os_sync_wait_on_address` or `__ulock` on Apple, `_umtx_op` on FreeBSD/DragonFly,
	`futex` on Linux and Emscripten's futex with pthreads. Where none of these is available (e.g., Windows 7), it is
	emulated with a process-wide hashed table of wait queues. Single-threaded builds return from a wait at once, as
	timed out, because nothing could wake it. Only 32-bit values are supported. Used internally by
	@ref Death::Threading::Event and @ref Death::Threading::ReadWriteLock and not intended to be used directly.

	Like the native primitives, a wait can return spuriously, so callers always have to re-check their condition.
*/
namespace Death { namespace Threading { namespace Implementation {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	/** @brief Trait that yields the underlying value type of a possibly-@cpp std::atomic @ce type */
	template <typename T>
	struct RemoveAtomic {
		using type = T;
	};

#ifndef DOXYGEN_GENERATING_OUTPUT
	template <typename T>
	struct RemoveAtomic<std::atomic<T>> {
		using type = T;
	};
#endif

	/** @brief Timeout value representing an infinite wait */
	constexpr std::uint32_t Infinite = 0xFFFFFFFFu;

#if defined(__DEATH_WAITONADDRESS_TIMESPEC)
	/** @brief Returns the time of @p clock that is @p milliseconds from now, as an absolute timeout */
	inline struct timespec GetAbsoluteTimeout(clockid_t clock, std::uint32_t milliseconds) noexcept
	{
		struct timespec ts;
		clock_gettime(clock, &ts);
		ts.tv_sec += milliseconds / 1000;
		ts.tv_nsec += (milliseconds % 1000) * 1000000;

		if (ts.tv_nsec >= 1000000000) {
			ts.tv_sec += ts.tv_nsec / 1000000000;
			ts.tv_nsec %= 1000000000;
		}
		return ts;
	}
#endif

#if defined(__DEATH_WAITONADDRESS_EMULATED)
	/**
		@brief Emulated wait on a 32-bit atomic value, used where the platform has no native primitive

		Blocks until @p address is woken by @ref WakeByAddressEmulated() or the timeout elapses, but only if it
		still contains @p expectedValue. Returns `false` on timeout.
	*/
	bool WaitOnAddressEmulated(const void* address, std::uint32_t expectedValue, std::uint32_t timeoutMilliseconds) noexcept;

	/** @brief Wakes all threads waiting on @p address in @ref WaitOnAddressEmulated() (and possibly others sharing its wait queue) */
	void WakeByAddressEmulated(const void* address) noexcept;
#endif

#if defined(DEATH_TARGET_WINDOWS)
	/** @brief Signature of `WaitOnAddress()` */
	using WaitOnAddressDelegate = BOOL (WINAPI*)(volatile VOID* address, PVOID compareAddress, SIZE_T addressSize, DWORD milliseconds);
	/** @brief Signature of `WakeByAddressAll()` and `WakeByAddressSingle()` */
	using WakeByAddressDelegate = VOID (WINAPI*)(PVOID address);

	/** @brief Native wait-on-address state, @cpp 0 @ce if not resolved yet, @cpp 1 @ce if native, @cpp 2 @ce if emulated */
	extern std::atomic<std::uint32_t> _waitOnAddressState;
	extern std::atomic<WaitOnAddressDelegate> _waitOnAddress;
	extern std::atomic<WakeByAddressDelegate> _wakeByAddressAll;
	extern std::atomic<WakeByAddressDelegate> _wakeByAddressSingle;

	/** @brief Resolves the native wait-on-address entry points (Windows 8 and later), returns `true` if they are available */
	bool ResolveWaitOnAddress() noexcept;

	/** @brief Returns `true` if the native wait-on-address functions are used, `false` if they are emulated */
	inline bool HasNativeWaitOnAddress() noexcept
	{
		// Resolved lazily on first use, so it doesn't depend on any static initialization order
		std::uint32_t state = _waitOnAddressState.load(std::memory_order_acquire);
		if DEATH_LIKELY(state != 0) {
			return (state == 1);
		}
		return ResolveWaitOnAddress();
	}

	/** @brief Blocks until @p futex changes away from @p expectedValue or the timeout elapses, returns `false` on timeout */
	template<typename T>
	inline bool WaitOnAddress(T& futex, typename RemoveAtomic<T>::type expectedValue, std::uint32_t timeoutMilliseconds) noexcept
	{
		static_assert(sizeof(T) == sizeof(std::uint32_t), "Only 32-bit values are supported");

		if DEATH_LIKELY(HasNativeWaitOnAddress()) {
			BOOL waitResult = _waitOnAddress.load(std::memory_order_relaxed)(&futex, &expectedValue, sizeof(T), timeoutMilliseconds);
			DEATH_DEBUG_ASSERT(waitResult || ::GetLastError() == ERROR_TIMEOUT);
			return !!waitResult;
		}
		return WaitOnAddressEmulated(&futex, static_cast<std::uint32_t>(expectedValue), timeoutMilliseconds);
	}

	/** @brief Wakes all threads waiting on the specified address */
	template<typename T>
	inline void WakeByAddressAll(T& futex) noexcept
	{
		if DEATH_LIKELY(HasNativeWaitOnAddress()) {
			_wakeByAddressAll.load(std::memory_order_relaxed)(&futex);
		} else {
			WakeByAddressEmulated(&futex);
		}
	}

	/** @brief Wakes a single thread waiting on the specified address */
	template<typename T>
	inline void WakeByAddressSingle(T& futex) noexcept
	{
		if DEATH_LIKELY(HasNativeWaitOnAddress()) {
			_wakeByAddressSingle.load(std::memory_order_relaxed)(&futex);
		} else {
			// Waiters on different addresses may share a wait queue, so the emulation always wakes all of them
			WakeByAddressEmulated(&futex);
		}
	}
#elif defined(DEATH_TARGET_APPLE)
	/** @brief Returns `true` if the private `__ulock` functions are available (macOS 11, iOS 14 and later) */
	inline bool HasUlock() noexcept
	{
		// Both must be checked, waiters and wakers have to use the same mechanism
		return (__ulock_wait2 != nullptr && __ulock_wake != nullptr);
	}

	/** @brief Blocks until @p futex changes away from @p expectedValue or the timeout elapses, returns `false` on timeout */
	template<typename T>
	inline bool WaitOnAddress(T& futex, typename RemoveAtomic<T>::type expectedValue, std::uint32_t timeoutMilliseconds) noexcept
	{
		static_assert(sizeof(T) == sizeof(std::uint32_t), "Only 32-bit values are supported");

		const std::uint64_t value = static_cast<std::uint32_t>(expectedValue);
#	if defined(__DEATH_HAS_OS_SYNC_WAIT_ON_ADDRESS)
		if (__builtin_available(macOS 14.4, iOS 17.4, tvOS 17.4, watchOS 10.4, *)) {
			int r;
			if (timeoutMilliseconds == Infinite) {
				r = os_sync_wait_on_address(&futex, value, sizeof(T), OS_SYNC_WAIT_ON_ADDRESS_NONE);
			} else {
				r = os_sync_wait_on_address_with_timeout(&futex, value, sizeof(T), OS_SYNC_WAIT_ON_ADDRESS_NONE,
					OS_CLOCK_MACH_ABSOLUTE_TIME, timeoutMilliseconds * 1000000ull);
			}
			return (r >= 0 || errno != ETIMEDOUT);
		}
#	endif
		if DEATH_LIKELY(HasUlock()) {
			// __ulock_wait2() takes the timeout in nanoseconds, where 0 means "wait forever"
			std::uint64_t timeoutNanoseconds;
			if (timeoutMilliseconds == Infinite) {
				timeoutNanoseconds = 0;
			} else if (timeoutMilliseconds == 0) {
				timeoutNanoseconds = 1;
			} else {
				timeoutNanoseconds = timeoutMilliseconds * 1000000ull;
			}
			int r = __ulock_wait2(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, &futex, value, timeoutNanoseconds, 0);
			return (r != -ETIMEDOUT);
		}
		return WaitOnAddressEmulated(&futex, static_cast<std::uint32_t>(expectedValue), timeoutMilliseconds);
	}

	/** @brief Wakes all threads waiting on the specified address */
	template<typename T>
	inline void WakeByAddressAll(T& futex) noexcept
	{
#	if defined(__DEATH_HAS_OS_SYNC_WAIT_ON_ADDRESS)
		if (__builtin_available(macOS 14.4, iOS 17.4, tvOS 17.4, watchOS 10.4, *)) {
			os_sync_wake_by_address_all(&futex, sizeof(T), OS_SYNC_WAKE_BY_ADDRESS_NONE);
			return;
		}
#	endif
		if DEATH_LIKELY(HasUlock()) {
			__ulock_wake(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO | ULF_WAKE_ALL, &futex, 0);
		} else {
			WakeByAddressEmulated(&futex);
		}
	}

	/** @brief Wakes a single thread waiting on the specified address */
	template<typename T>
	inline void WakeByAddressSingle(T& futex) noexcept
	{
#	if defined(__DEATH_HAS_OS_SYNC_WAIT_ON_ADDRESS)
		if (__builtin_available(macOS 14.4, iOS 17.4, tvOS 17.4, watchOS 10.4, *)) {
			os_sync_wake_by_address_any(&futex, sizeof(T), OS_SYNC_WAKE_BY_ADDRESS_NONE);
			return;
		}
#	endif
		if DEATH_LIKELY(HasUlock()) {
			__ulock_wake(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, &futex, 0);
		} else {
			// Waiters on different addresses may share a wait queue, so the emulation always wakes all of them
			WakeByAddressEmulated(&futex);
		}
	}
#elif defined(__FreeBSD__) || defined(__DragonFly__)
	/** @brief Blocks until @p futex changes away from @p expectedValue or the timeout elapses, returns `false` on timeout */
	template<typename T>
	inline bool WaitOnAddress(T& futex, typename RemoveAtomic<T>::type expectedValue, std::uint32_t timeoutMilliseconds) noexcept
	{
		static_assert(sizeof(T) == sizeof(std::uint32_t), "Only 32-bit values are supported");

		// FreeBSD UMTX_OP_WAIT does not apply acquire or release memory barriers
		const u_long value = static_cast<std::uint32_t>(expectedValue);
		if (timeoutMilliseconds == Infinite) {
			int r = _umtx_op(&futex, UMTX_OP_WAIT_UINT_PRIVATE, value, nullptr, nullptr);
			return (r == 0 || errno == EINTR);
		}

		struct _umtx_time tm = {};
		tm._timeout = GetAbsoluteTimeout(CLOCK_MONOTONIC, timeoutMilliseconds);
		tm._flags = UMTX_ABSTIME;
		tm._clockid = CLOCK_MONOTONIC;
		// The timeout is passed in uaddr2, with its size in uaddr
		int r = _umtx_op(&futex, UMTX_OP_WAIT_UINT_PRIVATE, value, reinterpret_cast<void*>(sizeof(tm)), &tm);
		return (r == 0 || errno != ETIMEDOUT);
	}

	/** @brief Wakes all threads waiting on the specified address */
	template<typename T>
	inline void WakeByAddressAll(T& futex) noexcept
	{
		_umtx_op(&futex, UMTX_OP_WAKE_PRIVATE, INT32_MAX, nullptr, nullptr);
	}

	/** @brief Wakes a single thread waiting on the specified address */
	template<typename T>
	inline void WakeByAddressSingle(T& futex) noexcept
	{
		_umtx_op(&futex, UMTX_OP_WAKE_PRIVATE, 1, nullptr, nullptr);
	}
#elif (defined(__linux__) || defined(__linux)) && !defined(__LSB_VERSION__) && !defined(DEATH_TARGET_EMSCRIPTEN)
	/** @brief Thin wrapper around the private `futex` syscall */
	inline long FutexOp(int* addr, int op, int val, std::uintptr_t val2 = 0, int* addr2 = nullptr, int val3 = 0) noexcept
	{
		// We use __NR_futex because some libcs (like Android's bionic) don't provide SYS_futex
		return syscall(__NR_futex, addr, op | FUTEX_PRIVATE_FLAG, val, val2, addr2, val3);
	}

	/** @brief Returns the futex address for @p ptr */
	template<typename T>
	inline int* GetFutexAddress(T* ptr) noexcept
	{
		static_assert(sizeof(T) == sizeof(int), "Only 32-bit values are supported");
		return reinterpret_cast<int*>(ptr);
	}

	/** @brief Blocks until @p futex changes away from @p expectedValue or the timeout elapses, returns `false` on timeout */
	template<typename T>
	inline bool WaitOnAddress(T& futex, typename RemoveAtomic<T>::type expectedValue, std::uint32_t timeoutMilliseconds) noexcept
	{
		const int value = static_cast<int>(expectedValue);
		if (timeoutMilliseconds == Infinite) {
			long r = FutexOp(GetFutexAddress(&futex), FUTEX_WAIT, value);
			return (r == 0 || errno == EAGAIN || errno == EINTR);
		}

		struct timespec ts = GetAbsoluteTimeout(CLOCK_MONOTONIC, timeoutMilliseconds);
		long r = FutexOp(GetFutexAddress(&futex), FUTEX_WAIT_BITSET, value, (std::uintptr_t)&ts, nullptr, FUTEX_BITSET_MATCH_ANY);
		return (r == 0 || errno != ETIMEDOUT);
	}

	/** @brief Wakes all threads waiting on the specified address */
	template<typename T>
	inline void WakeByAddressAll(T& futex) noexcept
	{
		FutexOp(GetFutexAddress(&futex), FUTEX_WAKE, INT32_MAX);
	}

	/** @brief Wakes a single thread waiting on the specified address */
	template<typename T>
	inline void WakeByAddressSingle(T& futex) noexcept
	{
		FutexOp(GetFutexAddress(&futex), FUTEX_WAKE, 1);
	}
#elif defined(DEATH_TARGET_EMSCRIPTEN) && defined(__EMSCRIPTEN_PTHREADS__)
	/** @brief Blocks until @p futex changes away from @p expectedValue or the timeout elapses, returns `false` on timeout */
	template<typename T>
	inline bool WaitOnAddress(T& futex, typename RemoveAtomic<T>::type expectedValue, std::uint32_t timeoutMilliseconds) noexcept
	{
		static_assert(sizeof(T) == sizeof(std::uint32_t), "Only 32-bit values are supported");

		double timeout = (timeoutMilliseconds == Infinite ? INFINITY : double(timeoutMilliseconds));
		int r = emscripten_futex_wait(&futex, static_cast<std::uint32_t>(expectedValue), timeout);
		return (r != -ETIMEDOUT);
	}

	/** @brief Wakes all threads waiting on the specified address */
	template<typename T>
	inline void WakeByAddressAll(T& futex) noexcept
	{
		emscripten_futex_wake(&futex, INT_MAX);
	}

	/** @brief Wakes a single thread waiting on the specified address */
	template<typename T>
	inline void WakeByAddressSingle(T& futex) noexcept
	{
		emscripten_futex_wake(&futex, 1);
	}
#elif defined(__DEATH_WAITONADDRESS_EMULATED)
	/** @brief Blocks until @p futex changes away from @p expectedValue or the timeout elapses, returns `false` on timeout */
	template<typename T>
	inline bool WaitOnAddress(T& futex, typename RemoveAtomic<T>::type expectedValue, std::uint32_t timeoutMilliseconds) noexcept
	{
		static_assert(sizeof(T) == sizeof(std::uint32_t), "Only 32-bit values are supported");
		return WaitOnAddressEmulated(&futex, static_cast<std::uint32_t>(expectedValue), timeoutMilliseconds);
	}

	/** @brief Wakes all threads waiting on the specified address */
	template<typename T>
	inline void WakeByAddressAll(T& futex) noexcept
	{
		WakeByAddressEmulated(&futex);
	}

	/** @brief Wakes a single thread waiting on the specified address */
	template<typename T>
	inline void WakeByAddressSingle(T& futex) noexcept
	{
		// Waiters on different addresses may share a wait queue, so the emulation always wakes all of them
		WakeByAddressEmulated(&futex);
	}
#else
	/** @brief Returns `false` at once, as timed out, a single-threaded build has nothing that could wake the wait */
	template<typename T>
	inline bool WaitOnAddress(T&, typename RemoveAtomic<T>::type, std::uint32_t) noexcept
	{
		static_assert(sizeof(T) == sizeof(std::uint32_t), "Only 32-bit values are supported");
		return false;
	}

	/** @brief Does nothing in a single-threaded build */
	template<typename T>
	inline void WakeByAddressAll(T&) noexcept
	{
	}

	/** @brief Does nothing in a single-threaded build */
	template<typename T>
	inline void WakeByAddressSingle(T&) noexcept
	{
	}
#endif

}}}