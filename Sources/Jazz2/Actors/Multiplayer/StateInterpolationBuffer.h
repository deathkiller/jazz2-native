#pragma once

#if defined(WITH_MULTIPLAYER) || defined(DOXYGEN_GENERATING_OUTPUT)

#include "../../../nCine/Base/Clock.h"
#include "../../../nCine/Primitives/Vector2.h"

#include <algorithm>

using namespace nCine;

namespace Jazz2::Actors::Multiplayer
{
	/**
		@brief Converts times of a remote clock to the local one

		Packets are delayed differently, so what is placed in time by when it came moves unevenly. The packet that was
		delayed the least in the last seconds tells how far the clocks are from each other, so the others can be placed
		by when they were sent. All times are in microseconds, see @ref StateInterpolationBuffer::Now().
	*/
	class RemoteClock
	{
	public:
		/** @brief Creates a new instance */
		RemoteClock()
			: _difference(0), _minDifference(0), _previousMinDifference(0), _windowStart(0), _lastTime(0), _isKnown(false)
		{
		}

		/** @brief Returns the local time at which something was sent, @p now is when it came */
		std::int64_t ToLocal(std::int64_t remoteTime, std::int64_t now) {
			// Something is wrong with the clock then, or the connection was stuck
			constexpr std::int64_t MaxChange = 500 * 1000;
			constexpr std::int64_t WindowLength = 1000 * 1000;
			constexpr std::int64_t MaxRemoteTime = INT64_MAX / 4;

			if (remoteTime < 0 || remoteTime > MaxRemoteTime) {
				return now;
			}
			std::int64_t difference = now - remoteTime;
			if (!_isKnown || difference - _difference > MaxChange || _difference - difference > MaxChange) {
				_isKnown = true;
				_difference = _minDifference = _previousMinDifference = difference;
				_windowStart = now;
				_lastTime = now;
				return now;
			}

			if (now - _windowStart >= WindowLength) {
				_windowStart = now;
				_previousMinDifference = _minDifference;
				_minDifference = difference;
			} else {
				_minDifference = std::min<std::int64_t>(_minDifference, difference);
			}
			// Slowly, a sudden change would be seen as a jump
			_difference += (std::min<std::int64_t>(_minDifference, _previousMinDifference) - _difference) / 8;
			_lastTime = std::max<std::int64_t>(std::min<std::int64_t>(remoteTime + _difference, now), _lastTime);
			return _lastTime;
		}

	private:
		std::int64_t _difference;
		std::int64_t _minDifference;
		std::int64_t _previousMinDifference;
		std::int64_t _windowStart;
		std::int64_t _lastTime;
		bool _isKnown;
	};
	/**
		@brief Interpolation buffer for actor positions received from a remote authority

		Ring buffer of timestamped positions received over the network, sampled @ref ServerDelay microseconds in
		the past so movement stays smooth between (and across late) updates. Shared by the server-side shadow of
		a remote player (@ref RemotePlayerOnServer) and by client-side remote actors (@ref RemoteActor).
	*/
	class StateInterpolationBuffer
	{
	public:
		/** @brief How far in the past the received state is displayed, in microseconds */
		static constexpr std::int64_t ServerDelay = 64 * 1000;
		/**
		 * @brief Longest jump between two received positions that is still interpolated, in pixels
		 *
		 * Nothing covers this much ground between two updates - even the fastest legitimate movement needs several
		 * of them - so a longer jump is a teleport (a warp or a respawn somewhere the sender didn't flag as such),
		 * and interpolating across it would slide the actor through the level instead.
		 */
		static constexpr float MaxInterpolatedDistance = 512.0f;

		/** @brief Returns `true` if the jump from the most recently pushed position to @p pos is too long to interpolate */
		bool IsTeleport(Vector2f pos) const {
			return ((pos - GetLatest()).SqrLength() > MaxInterpolatedDistance * MaxInterpolatedDistance);
		}

		/** @brief Returns the current timestamp of the interpolation clock, in microseconds */
		static std::int64_t Now() {
			// Seconds apart from the rest, otherwise it would overflow after a few days
			Clock& c = nCine::clock();
			std::uint64_t now = c.Now(), frequency = c.GetFrequency();
			return std::int64_t((now / frequency) * 1000000 + (now % frequency) * 1000000 / frequency);
		}

		/** @brief Resets the whole buffer to a single position (spawn, warp, forced resync), disabling interpolation */
		void Reset(Vector2f pos, std::int64_t now) {
			for (std::int32_t i = 0; i < BufferSize; i++) {
				_frames[i].Time = now;
				_frames[i].Pos = pos;
			}
		}

		/** @brief Returns the most recently pushed position */
		Vector2f GetLatest() const {
			std::int32_t idx = _cursor - 1;
			if (idx < 0) {
				idx += BufferSize;
			}
			return _frames[idx].Pos;
		}

		/**
		 * @brief Pushes a newly received position
		 *
		 * When @p wasVisible is `false`, the actor was hidden before this update, so the previous and current
		 * frames are collapsed to the new position to disable interpolation across the gap.
		 */
		void Push(Vector2f pos, std::int64_t now, bool wasVisible) {
			// Sample() needs them in order
			std::int32_t latestIdx = (_cursor > 0 ? _cursor : BufferSize) - 1;
			now = std::max<std::int64_t>(now, _frames[latestIdx].Time);

			if (wasVisible) {
				// Actor is still visible, enable interpolation
				_frames[_cursor].Time = now;
				_frames[_cursor].Pos = pos;
			} else {
				// Actor was hidden before, reset state buffer to disable interpolation
				std::int32_t prevIdx = _cursor - 1;
				if (prevIdx < 0) {
					prevIdx += BufferSize;
				}

				std::int64_t renderTime = now - ServerDelay;

				_frames[prevIdx].Time = renderTime;
				_frames[prevIdx].Pos = pos;
				_frames[_cursor].Time = renderTime;
				_frames[_cursor].Pos = pos;
			}

			_cursor++;
			if (_cursor >= BufferSize) {
				_cursor = 0;
			}
		}

		/** @brief Pushes a position the actor jumped to at the time, it's shown where it was before until then */
		void PushTeleport(Vector2f pos, std::int64_t time) {
			Push(GetLatest(), time - 1, true);
			Push(pos, time, true);
		}

		/**
		 * @brief Samples the interpolated position at the given time
		 *
		 * Past the newest received state, it's the newest position - where the interpolation ends anyway, and the only
		 * one a hidden actor has (see @ref Push()), whose last update before it stood still was never shown otherwise.
		 * @return Always `true`, @p result is written
		 */
		bool Sample(std::int64_t renderTime, Vector2f& result) const {
			std::int32_t nextIdx = _cursor - 1;
			if (nextIdx < 0) {
				nextIdx += BufferSize;
			}

			if (renderTime > _frames[nextIdx].Time) {
				result = _frames[nextIdx].Pos;
				return true;
			}

			std::int32_t prevIdx;
			while (true) {
				prevIdx = nextIdx - 1;
				if (prevIdx < 0) {
					prevIdx += BufferSize;
				}

				if (prevIdx == _cursor || _frames[prevIdx].Time <= renderTime) {
					break;
				}

				nextIdx = prevIdx;
			}

			std::int64_t timeRange = (_frames[nextIdx].Time - _frames[prevIdx].Time);
			if (renderTime <= _frames[prevIdx].Time) {
				// All states are newer (many came at once), the path before the oldest one isn't known
				result = _frames[prevIdx].Pos;
			} else if (timeRange > 0) {
				float lerp = (float)(renderTime - _frames[prevIdx].Time) / timeRange;
				result = _frames[prevIdx].Pos + (_frames[nextIdx].Pos - _frames[prevIdx].Pos) * lerp;
			} else {
				result = _frames[nextIdx].Pos;
			}
			return true;
		}

		/**
		 * @brief Returns where something that keeps its direction is at the given time, by its last two positions
		 *
		 * Only for a while, more updates could get lost or it has already stopped.
		 */
		Vector2f Extrapolate(std::int64_t time) const {
			constexpr std::int64_t MaxTime = 100 * 1000;
			// Updates come in longer intervals, only their times could be wrong
			constexpr std::int64_t MinTimeRange = 20 * 1000;

			const StateFrame& latest = _frames[(_cursor + BufferSize - 1) % BufferSize];
			const StateFrame& previous = _frames[(_cursor + BufferSize - 2) % BufferSize];
			std::int64_t elapsed = std::clamp<std::int64_t>(time - latest.Time, 0, MaxTime);
			std::int64_t timeRange = std::max<std::int64_t>(latest.Time - previous.Time, MinTimeRange);
			return latest.Pos + (latest.Pos - previous.Pos) * ((float)elapsed / timeRange);
		}

	private:
		struct StateFrame {
			std::int64_t Time;
			Vector2f Pos;
		};

		static constexpr std::int32_t BufferSize = 8;

		StateFrame _frames[BufferSize];
		std::int32_t _cursor = 0;
	};
}

#endif
