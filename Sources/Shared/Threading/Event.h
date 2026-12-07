#pragma once

/** @file
	@brief Class @ref Death::Threading::Event, typedef @ref Death::Threading::AutoResetEvent, @ref Death::Threading::ManualResetEvent
*/

#include "../Common.h"
#include "../Environment.h"
#include "Implementation/WaitOnAddress.h"

#include <atomic>

#if defined(DEATH_TARGET_MORPHOS)
// MorphOS's <pthread.h> turns exec's Wait(), WaitIO() and WaitPort() into macros that add a
// cancellation point - and a macro named Wait rewrites every Wait() member declared below
#	undef Wait
#	undef WaitIO
#	undef WaitPort
#endif

namespace Death { namespace Threading {
//###==##====#=====--==~--~=~- --- -- -  -  -   -

#ifndef DOXYGEN_GENERATING_OUTPUT
	enum class EventType
	{
		AutoReset,
		ManualReset,
	};
#endif

	/**
		@brief Lightweight event implementation

		The event is a single 32-bit value that is waited on with the platform's wait-on-address primitive, which is
		emulated on platforms that don't have one (e.g., Windows 7). It needs no kernel object and no cleanup.

		Unlike a Win32 auto-reset event, @ref AutoResetEvent doesn't count signals that arrive while a woken waiter
		hasn't consumed the previous one yet. If several threads are waiting, several quick @ref SetEvent() calls
		can therefore release fewer threads than there were calls. It's meant for waking a worker that then
		processes everything that's pending, don't use it as a semaphore.
	*/
	template<EventType Type>
	class Event
	{
	public:
		/** @brief Creates the event, optionally starting in the signaled state */
		explicit constexpr Event(bool isSignaled = false) noexcept
			: _isSignaled(isSignaled ? 1 : 0)
		{
		}

		// Cannot change memory location
		Event(const Event&) = delete;
		Event(Event&&) = delete;
		Event& operator=(const Event&) = delete;
		Event& operator=(Event&&) = delete;

		/** @brief Sets the state of the event to nonsignaled, causing threads to block, returns the previous state of the event */
		bool ResetEvent() noexcept
		{
			// Checking first avoids taking the cache line exclusively when there's nothing to reset
			return (_isSignaled.load(std::memory_order_relaxed) != 0 &&
					_isSignaled.exchange(0, std::memory_order_acq_rel) != 0);
		}

		/** @brief Sets the state of the event to signaled, allowing one or more waiting threads to proceed */
		void SetEvent() noexcept
		{
			// The wake (a syscall on most platforms) is skipped if the event was already signaled. Nobody can be
			// waiting on a signaled manual-reset event then. An auto-reset event may have a woken waiter that hasn't
			// consumed the previous signal yet, so signals arriving in that window coalesce (see the class docs).
			// This must stay an RMW, a plain load could be reordered before the caller's preceding stores and lose
			// the wake-up.
			if (_isSignaled.exchange(1, std::memory_order_acq_rel) == 0) {
				if constexpr (Type == EventType::AutoReset) {
					Implementation::WakeByAddressSingle(_isSignaled);
				} else {
					Implementation::WakeByAddressAll(_isSignaled);
				}
			}
		}

		/** @brief Checks if the event is currently signaled, this will not reset the event (unlike Win32 auto-reset event objects) */
		bool IsSignaled() const noexcept
		{
			return !!_isSignaled.load(std::memory_order_acquire);
		}

		/** @brief Blocks the current thread until the event receives a signal or the timeout elapses, returns `false` on timeout */
		bool Wait(std::uint32_t timeoutMilliseconds) noexcept
		{
			// Fast path, no need to read the clock if the event is already signaled
			if (TryAcquireEvent()) {
				return true;
			}
			if (timeoutMilliseconds == 0) {
				return false;
			}
			if (timeoutMilliseconds == Implementation::Infinite) {
				return Wait();
			}

			const std::uint64_t startTime = Environment::QueryUnbiasedInterruptTime();
			std::uint32_t remainingMilliseconds = timeoutMilliseconds;

			while (true) {
				if (!Implementation::WaitOnAddress(_isSignaled, 0, remainingMilliseconds)) {
					// Timed out, but the event may have been signaled right at the deadline, or the wake-up meant for
					// this waiter may have raced with the timeout. Not consuming it here could leave the event signaled
					// while another waiter keeps sleeping (later SetEvent() calls would skip the wake-up then).
					return TryAcquireEvent();
				}
				if (TryAcquireEvent()) {
					return true;
				}

				// Woken spuriously or another thread consumed the signal first
				std::uint64_t elapsedMilliseconds = (Environment::QueryUnbiasedInterruptTime() - startTime) / (10 * 1000);
				if (elapsedMilliseconds >= timeoutMilliseconds) {
					return false;
				}
				remainingMilliseconds = static_cast<std::uint32_t>(timeoutMilliseconds - elapsedMilliseconds);
			}
		}

		/** @overload */
		bool Wait() noexcept
		{
			while (!TryAcquireEvent()) {
				if (!Implementation::WaitOnAddress(_isSignaled, 0, Implementation::Infinite)) {
					return false;
				}
			}

			return true;
		}

	private:
		bool TryAcquireEvent() noexcept
		{
			if constexpr (Type == EventType::AutoReset) {
				return ResetEvent();
			} else {
				return IsSignaled();
			}
		}

		std::atomic_int32_t _isSignaled;
	};

	/** @brief Event object that will atomically revert to an unsignaled state anytime a @relativeref{Event<Type>,Wait()} call succeeds */
	using AutoResetEvent = Event<EventType::AutoReset>;

	/** @brief Event object that once signaled remains that way forever, unless @relativeref{Event<Type>,ResetEvent()} is called */
	using ManualResetEvent = Event<EventType::ManualReset>;

}}