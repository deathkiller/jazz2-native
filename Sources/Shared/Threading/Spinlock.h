#pragma once

/** @file
	@brief Class @ref Death::Threading::Spinlock
*/

#include "../Common.h"

#include <atomic>

#if defined(DEATH_TARGET_3DS)
// libctru's individual headers carry no extern "C" of their own (only the umbrella <3ds.h> does)
extern "C" {
#	include <3ds/types.h>
#	include <3ds/svc.h>
}
#elif defined(DEATH_TARGET_PSP)
#	include <pspthreadman.h>
#elif defined(DEATH_TARGET_VITA)
#	include <psp2/kernel/threadmgr.h>
#elif defined(DEATH_TARGET_WINDOWS)
#	include "../CommonWindows.h"
#	define __DEATH_SPINLOCK_CAN_YIELD
#elif defined(DEATH_TARGET_ANDROID) || defined(DEATH_TARGET_APPLE) || (defined(DEATH_TARGET_UNIX) && !defined(DEATH_TARGET_CONSTRAINED_MEMORY))
#	include <sched.h>
#	define __DEATH_SPINLOCK_CAN_YIELD
#endif

namespace Death { namespace Threading {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

	/**
		@brief Lightweight spinlock implementation

		Satisfies the standard *Lockable* requirements, so it can be used with @cpp std::lock_guard @ce and
		@cpp std::unique_lock @ce. Use it only for very short critical sections.
	*/
	class Spinlock
	{
	public:
		Spinlock() = default;

		Spinlock(Spinlock const&) = delete;
		Spinlock& operator=(Spinlock const&) = delete;

		/** @brief Acquires the lock, busy-waiting until it becomes available */
		void lock() noexcept
		{
			// Exchange first, a load before it would cost the uncontended case an extra cache-coherence round-trip
			std::uint32_t spins = 0;
			while DEATH_UNLIKELY(_state.exchange(State::Locked, std::memory_order_acquire) == State::Locked) {
				// Spin on a plain load, so waiting threads don't keep taking the cache line from the holder
				while (_state.load(std::memory_order_relaxed) == State::Locked) {
					Backoff(spins);
				}
			}
		}

		/** @brief Tries to acquire the lock without waiting, returns `true` on success */
		bool try_lock() noexcept
		{
			return (_state.load(std::memory_order_relaxed) == State::Free &&
					_state.exchange(State::Locked, std::memory_order_acquire) == State::Free);
		}

		/** @brief Releases the lock */
		void unlock() noexcept
		{
			_state.store(State::Free, std::memory_order_release);
		}

	private:
		static void Backoff(std::uint32_t& spins) noexcept
		{
#if defined(DEATH_TARGET_3DS)
			// One core, no preemption between equal priorities
			(void)spins;
			svcSleepThread(50000);
#elif defined(DEATH_TARGET_PSP)
			// Single core without time-slicing, spinning would starve the holder
			(void)spins;
			sceKernelDelayThread(50);
#elif defined(DEATH_TARGET_VITA)
			// No time-slicing, a higher-priority spinner on the holder's core would starve it
			if (++spins >= 64) {
				spins = 0;
				sceKernelDelayThread(50);
			}
#else
#	if defined(__DEATH_SPINLOCK_CAN_YIELD)
			// The holder may have been preempted
			if (++spins >= 64) {
				spins = 0;
#		if defined(DEATH_TARGET_WINDOWS)
				::SwitchToThread();
#		else
				sched_yield();
#		endif
				return;
			}
#	else
			(void)spins;
#	endif
			// Spin-wait hint
#	if defined(DEATH_TARGET_WINDOWS)
			YieldProcessor();
#	elif (defined(DEATH_TARGET_GCC) || defined(DEATH_TARGET_CLANG)) && defined(DEATH_TARGET_X86)
			__builtin_ia32_pause();
#	elif (defined(DEATH_TARGET_GCC) || defined(DEATH_TARGET_CLANG)) && (defined(__aarch64__) || (defined(__ARM_ARCH) && __ARM_ARCH >= 7))
			__asm__ __volatile__("yield");
#	endif
#endif
		}

		enum class State : std::uint8_t {
			Free = 0,
			Locked = 1
		};

		std::atomic<State> _state{State::Free};
	};

}}