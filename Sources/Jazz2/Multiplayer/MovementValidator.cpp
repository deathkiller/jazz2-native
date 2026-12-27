#include "MovementValidator.h"

#if defined(WITH_MULTIPLAYER)

#include "../EventType.h"
#include "../Events/EventMap.h"
#include "../Tiles/TileMap.h"
#include "../Tiles/TileSet.h"
#include "../../nCine/Base/FrameTimer.h"

#include <algorithm>
#include <cmath>

#include <Containers/SmallVector.h>

namespace Jazz2::Multiplayer
{
	static constexpr float TileSize = (float)Tiles::TileSet::DefaultTileSize;

	static std::int32_t ToTile(float value)
	{
		return (std::int32_t)std::floor(value / TileSize);
	}

	void MovementValidator::Reset()
	{
		bool gravityFlipSeen = _gravityFlipSeen;
		std::uint64_t boostUntilMs = _boostUntilMs;
		std::uint64_t noclipUntilMs = _noclipUntilMs;
		float stallCreditMs = _stallCreditMs;
		*this = {};
		_gravityFlipSeen = gravityFlipSeen;
		_boostUntilMs = boostUntilMs;
		_noclipUntilMs = noclipUntilMs;
		_stallCreditMs = stallCreditMs;
	}

	void MovementValidator::Reset(Vector2f pos, std::uint64_t nowMs)
	{
		Reset();
		_lastMs = nowMs;
		_lastPos = pos;
		_hasLastPos = true;
	}

	void MovementValidator::ResumeAfterReject(Vector2f pos)
	{
		// It may have moved a little before it confirmed the position
		_budget -= Vector2f(std::abs(pos.X - _lastPos.X), std::abs(pos.Y - _lastPos.Y));
		_lastPos = pos;
		_rejected = false;
		_insideWallSinceMs = 0;
		_airborneSinceMs = 0;
		_fallWindowMs = 0;
	}

	void MovementValidator::ContinueAfterReject(Vector2f pos, bool isCounted)
	{
		if (isCounted) {
			// Everything over the limit is already in the verdict, the rest was used by the move
			_budget = Vector2f(std::max(_rejectedBudget.X, -MaxDebt), std::max(_rejectedBudget.Y, -MaxDebt));
			_clientBudget = Vector2f(std::max(_rejectedClientBudget.X, 0.0f), std::max(_rejectedClientBudget.Y, 0.0f));
		}
		_lastPos = pos;
		_hasSafePos = false;
		_rejected = false;
		_insideWallSinceMs = 0;
		_airborneSinceMs = 0;
		_fallWindowMs = 0;
	}

	void MovementValidator::GrantBoost(std::uint64_t nowMs, std::uint64_t durationMs)
	{
		_boostUntilMs = std::max(_boostUntilMs, nowMs + durationMs);
	}

	bool MovementValidator::IsWall(Tiles::TileMap* tileMap, std::int32_t tx, std::int32_t ty)
	{
		// The level is closed on the sides
		return (tx < 0 || tx >= tileMap->GetSize().X || tileMap->IsTilePermanentlySolid(tx, ty));
	}

	Vector2f MovementValidator::GetMaxBudget(Vector2f maxSpeed, std::uint32_t roundTripTimeMs)
	{
		float burstSecs = BurstSecs + std::min<std::uint32_t>(roundTripTimeMs, 500) * 0.0005f;
		return maxSpeed * (FrameTimer::FramesPerSecond * burstSecs) + Vector2f(BurstDistance, BurstDistance);
	}

	Vector2f MovementValidator::GetMaxClientBudget(Vector2f maxSpeed)
	{
		return maxSpeed * ClientBurstFrames + Vector2f(ClientBurstDistance, ClientBurstDistance);
	}

	bool MovementValidator::IsLineClear(Tiles::TileMap* tileMap, Vector2f from, Vector2f to)
	{
		Vector2f diff = to - from;
		std::int32_t steps = std::clamp<std::int32_t>((std::int32_t)(diff.Length() / 8.0f) + 1, 1, 1024);
		for (std::int32_t i = 1; i <= steps; i++) {
			Vector2f pos = from + diff * ((float)i / steps);
			if (IsWall(tileMap, ToTile(pos.X), ToTile(pos.Y))) {
				return false;
			}
		}
		return true;
	}

	bool MovementValidator::HasWayAround(Tiles::TileMap* tileMap, Vector2f from, Vector2f to, float maxLength)
	{
		// Breadth-first search over the tiles, diagonal steps count as one, so the way is never longer than the real one
		constexpr std::int32_t MaxAreaSize = 64;

		std::int32_t maxSteps = (std::int32_t)(maxLength / TileSize) + 1;
		std::int32_t fx = ToTile(from.X), fy = ToTile(from.Y), tx = ToTile(to.X), ty = ToTile(to.Y);
		std::int32_t margin = std::max<std::int32_t>(maxSteps - std::max(std::abs(tx - fx), std::abs(ty - fy)), 1) / 2 + 1;
		std::int32_t left = std::min(fx, tx) - margin, top = std::min(fy, ty) - margin;
		std::int32_t width = std::abs(tx - fx) + 1 + margin * 2, height = std::abs(ty - fy) + 1 + margin * 2;
		if (width > MaxAreaSize || height > MaxAreaSize) {
			// Too far to tell, the speed is checked separately
			return true;
		}

		SmallVector<std::uint16_t, 256> distances;
		distances.resize(width * height, UINT16_MAX);
		SmallVector<std::int32_t, 256> queue;
		std::int32_t start = (fy - top) * width + (fx - left), target = (ty - top) * width + (tx - left);
		distances[start] = 0;
		queue.push_back(start);
		for (std::size_t head = 0; head < queue.size(); head++) {
			std::int32_t current = queue[head];
			if (current == target) {
				return true;
			}
			if (distances[current] >= maxSteps) {
				return false;
			}
			std::int32_t cx = current % width, cy = current / width;
			for (std::int32_t y = std::max<std::int32_t>(cy - 1, 0); y <= std::min(cy + 1, height - 1); y++) {
				for (std::int32_t x = std::max<std::int32_t>(cx - 1, 0); x <= std::min(cx + 1, width - 1); x++) {
					std::int32_t next = y * width + x;
					if (distances[next] == UINT16_MAX && (next == target || !IsWall(tileMap, left + x, top + y))) {
						distances[next] = std::uint16_t(distances[current] + 1);
						queue.push_back(next);
					}
				}
			}
		}
		return false;
	}

	bool MovementValidator::HasSupport(Tiles::TileMap* tileMap, Vector2f pos)
	{
		// Anything the player could stand on below, or hang on around. A tile that isn't completely empty is enough.
		std::int32_t tx1 = ToTile(pos.X - 28.0f), tx2 = ToTile(pos.X + 28.0f);
		std::int32_t ty1 = ToTile(pos.Y - 8.0f), ty2 = ToTile(pos.Y + 56.0f);
		for (std::int32_t ty = ty1; ty <= ty2; ty++) {
			for (std::int32_t tx = tx1; tx <= tx2; tx++) {
				if (!tileMap->IsTileEmpty(tx, ty)) {
					return true;
				}
			}
		}
		return false;
	}

	void MovementValidator::ScanEvents(MovementContext& context, Vector2f from, Vector2f to, std::uint64_t nowMs, bool& holds)
	{
		// The events are looked for on the way with some reserve, because an update can get lost
		constexpr std::int32_t Margin = 2;
		constexpr std::int32_t MaxAreaSize = 24;

		std::int32_t tx1 = std::min(ToTile(from.X), ToTile(to.X)) - Margin, tx2 = std::max(ToTile(from.X), ToTile(to.X)) + Margin;
		std::int32_t ty1 = std::min(ToTile(from.Y), ToTile(to.Y)) - Margin, ty2 = std::max(ToTile(from.Y), ToTile(to.Y)) + Margin;
		if (tx2 - tx1 > MaxAreaSize || ty2 - ty1 > MaxAreaSize) {
			// A long move, only its both ends are interesting
			ScanEvents(context, from, from, nowMs, holds);
			ScanEvents(context, to, to, nowMs, holds);
			return;
		}

		// Out of the level, the nearest tile would be returned instead
		Vector2i size = context.EventMap->GetSize();
		tx1 = std::max<std::int32_t>(tx1, 0); ty1 = std::max<std::int32_t>(ty1, 0);
		tx2 = std::min(tx2, size.X - 1); ty2 = std::min(ty2, size.Y - 1);

		for (std::int32_t ty = ty1; ty <= ty2; ty++) {
			for (std::int32_t tx = tx1; tx <= tx2; tx++) {
				std::uint8_t* params;
				switch (context.EventMap->GetEventByPosition(tx, ty, &params)) {
					case EventType::ModifierTube:
						// Some of them go through walls
						_noclipUntilMs = nowMs + BoostDurationMs;
						DEATH_FALLTHROUGH
					case EventType::Spring:
					case EventType::ModifierHPole:
					case EventType::ModifierVPole:
					case EventType::AreaHForce:
					case EventType::PinballBumper:
					case EventType::PinballPaddle:
					case EventType::SwingingVine:
					case EventType::AirboardGenerator:
					case EventType::Copter:
						GrantBoost(nowMs);
						holds = true;
						break;
					case EventType::AreaFloatUp:
					case EventType::AreaWaterBlock:
					case EventType::ModifierVine:
					case EventType::ModifierHook:
					case EventType::MovingPlatform:
					case EventType::Bridge:
						holds = true;
						break;
					case EventType::AreaNoFire:
						if (params[1] == 1) {
							_gravityFlipSeen = true;
						}
						break;
					default:
						break;
				}
			}
		}
	}

	MovementVerdict MovementValidator::CheckFall(MovementContext& context, Vector2f pos, std::uint64_t nowMs, bool isStallExcused, bool holds)
	{
		if (holds || context.IsHeld || context.HasScriptedFall || _gravityFlipSeen || nowMs < _boostUntilMs || pos.Y > context.WaterLevel - TileSize ||
			HasSupport(context.TileMap, pos)) {
			_airborneSinceMs = 0;
			_fallWindowMs = 0;
			return {};
		}
		if (_airborneSinceMs == 0 || isStallExcused) {
			_airborneSinceMs = nowMs;
			_fallWindowMs = 0;
			return {};
		}
		if (nowMs - _airborneSinceMs < MaxRiseMs) {
			return {};
		}
		if (_fallWindowMs == 0) {
			_fallWindowMs = nowMs;
			_fallWindowY = pos.Y;
			return {};
		}
		if (nowMs - _fallWindowMs < FallWindowMs) {
			return {};
		}

		bool isFalling = (pos.Y - _fallWindowY >= MinFallDistance);
		_fallWindowMs = nowMs;
		_fallWindowY = pos.Y;
		if (isFalling) {
			return {};
		}
		if (context.HasObjectNear && context.HasObjectNear(pos)) {
			_airborneSinceMs = 0;
			_fallWindowMs = 0;
			return {};
		}

		MovementVerdict verdict;
		verdict.Violation = MovementViolation::Flying;
		verdict.Amount = (float)(nowMs - _airborneSinceMs);
		return verdict;
	}

	MovementVerdict MovementValidator::Check(MovementContext& context, Vector2f pos, std::uint64_t nowMs, std::uint64_t clientMs)
	{
		if (!_hasLastPos) {
			_lastPos = pos;
			_hasLastPos = true;
		}

		bool hasTiles = (context.TileMap != nullptr && context.EventMap != nullptr);
		bool holds = false;
		if (hasTiles && context.UseSurroundings) {
			ScanEvents(context, _lastPos, pos, nowMs, holds);
		}
		if (context.IsBoosted) {
			GrantBoost(nowMs, ShortBoostDurationMs);
		}
		if (context.IsNoclip) {
			_noclipUntilMs = std::max(_noclipUntilMs, nowMs + ShortBoostDurationMs);
		}

		std::uint64_t elapsedMs = GetElapsedMs(nowMs);
		bool isAfterStall = (elapsedMs >= StallMs);
		bool isStallExcused = false;
		_stallCreditMs = std::min(_stallCreditMs + elapsedMs * StallCreditRate, MaxStallCreditMs);
		if (isAfterStall) {
			// Nothing is known about the way, it could lead over anything. A connection stalls from time to time, but a client
			// that sends its position rarely all the time is checked as any other.
			float costMs = std::clamp((float)elapsedMs, MinStallCostMs, MaxStallCostMs);
			if (_stallCreditMs >= costMs) {
				_stallCreditMs -= costMs;
				isStallExcused = true;
				GrantBoost(nowMs, 1);
			}
		}

		bool isBoosted = (!context.UseSurroundings || context.HasScriptedSpeed || nowMs < _boostUntilMs);
		float reserve = (context.IsStrict ? 1.0f : SpeedReserve);
		Vector2f maxSpeed = (isBoosted ? Vector2f(context.MaxSpeed, context.MaxSpeed)
			: Vector2f(std::min(MaxRunSpeed * reserve, context.MaxSpeed), std::min(MaxFallSpeed * reserve, context.MaxSpeed)));
		Vector2f perSec = maxSpeed * FrameTimer::FramesPerSecond;
		Vector2f maxBudget = GetMaxBudget(maxSpeed, context.RoundTripTimeMs);

		if (!_hasBudget) {
			_hasBudget = true;
			_budget = maxBudget;
		}
		if (_lastMs != 0) {
			float elapsedSecs = std::min(elapsedMs / 1000.0f, MaxStallSecs);
			auto refill = [elapsedSecs](float budget, float max, float perSec) {
				// More than the maximum is left only after a stall, and it's taken away over time, not at once - all updates
				// that were held up arrive together and each of them needs its part
				float limit = max + perSec * std::max(elapsedSecs - 0.1f, 0.0f);
				return (budget > max ? std::max(budget - perSec * elapsedSecs, limit) : std::min(budget + perSec * elapsedSecs, limit));
			};
			_budget.X = refill(_budget.X, maxBudget.X, perSec.X);
			_budget.Y = refill(_budget.Y, maxBudget.Y, perSec.Y);
		}
		_lastMs = std::max(_lastMs, nowMs);

		Vector2f maxClientBudget = GetMaxClientBudget(maxSpeed);
		std::uint64_t elapsedClientMs = (_lastClientMs != 0 && clientMs > _lastClientMs ? clientMs - _lastClientMs : 0);
		if (_lastClientMs != 0) {
			// The move was made in the elapsed time, so the limit applies only to what is left after it
			float elapsedSecs = std::min(elapsedClientMs / 1000.0f, MaxStallSecs);
			_clientBudget += perSec * elapsedSecs;
		} else {
			_clientBudget = _budget;
		}
		_lastClientMs = clientMs;

		Vector2f step = Vector2f(std::abs(pos.X - _lastPos.X), std::abs(pos.Y - _lastPos.Y));
		Vector2f budget = _budget;
		Vector2f clientBudget = _clientBudget;
		_budget -= step;
		_clientBudget -= step;

		float elapsedClientFrames = std::min(elapsedClientMs / 1000.0f, MaxStallSecs) * FrameTimer::FramesPerSecond;

		MovementVerdict verdict;
		verdict.ElapsedMs = (std::uint32_t)std::min(elapsedMs, (std::uint64_t)(MaxStallSecs * 1000.0f));
		verdict.ElapsedClientMs = (std::uint32_t)std::min(elapsedClientMs, (std::uint64_t)(MaxStallSecs * 1000.0f));
		verdict.MayBeWarp = (elapsedClientMs != 0 && std::max(step.X, step.Y) > context.MaxSpeed * elapsedClientFrames + MinWarpDistance);
		auto reject = [&](MovementViolation violation, float amount) {
			_rejectedBudget = _budget;
			_rejectedClientBudget = _clientBudget;
			// The move is undone, so it isn't paid for either, but only a short one is allowed after it
			_budget = Vector2f(std::min(budget.X, BurstDistance), std::min(budget.Y, BurstDistance));
			_clientBudget = Vector2f(std::min(clientBudget.X, BurstDistance), std::min(clientBudget.Y, BurstDistance));
			_rejected = true;
			verdict.Violation = violation;
			verdict.Amount = amount;
			verdict.IsAfterStall = isAfterStall;
			return verdict;
		};

		// The one by the time of the client has no such tolerance, the limit already includes everything it needs
		auto getDebt = [this]() {
			return std::max(-std::min(_budget.X, _budget.Y) - MaxDebt, -std::min(_clientBudget.X, _clientBudget.Y));
		};
		float debt = getDebt();
		if (debt > 0.0f && !isBoosted && context.HasObjectNear && (context.HasObjectNear(_lastPos) || context.HasObjectNear(pos))) {
			// Something the server knows about may have thrown the player
			GrantBoost(nowMs);
			Vector2f maxBoostedSpeed = Vector2f(context.MaxSpeed, context.MaxSpeed);
			_budget = GetMaxBudget(maxBoostedSpeed, context.RoundTripTimeMs) - step;
			_clientBudget = GetMaxClientBudget(maxBoostedSpeed) - step;
			debt = getDebt();
		}
		_clientBudget = Vector2f(std::min(_clientBudget.X, maxClientBudget.X), std::min(_clientBudget.Y, maxClientBudget.Y));
		if (debt > 0.0f) {
			return reject(MovementViolation::TooFast, debt);
		}

		if (hasTiles && context.UseSurroundings && nowMs >= _noclipUntilMs && !context.HasScriptedWalls && (context.IsStrict || !isStallExcused)) {
			if (IsWall(context.TileMap, ToTile(pos.X), ToTile(pos.Y))) {
				if (_insideWallSinceMs == 0) {
					_insideWallSinceMs = nowMs;
				} else if (_hasSafePos && nowMs - _insideWallSinceMs > MaxInsideWallMs &&
					(context.IsStrict || !context.HasObjectNear || !context.HasObjectNear(pos))) {
					return reject(MovementViolation::InsideWall, (float)(nowMs - _insideWallSinceMs));
				}
			} else {
				// From the last position outside of walls, otherwise a wall could be passed in short steps
				Vector2f from = (_hasSafePos ? _safePos : _lastPos);
				if (_hasSafePos && !IsLineClear(context.TileMap, from, pos)) {
					std::uint64_t insideWallMs = (_insideWallSinceMs != 0 ? nowMs - _insideWallSinceMs : 0);
					float elapsedFrames = (insideWallMs + elapsedMs) * FrameTimer::FramesPerSecond / 1000.0f;
					float straightLength = (pos - from).Length();
					float maxLength = straightLength * 1.5f + 3.0f * TileSize + std::max(maxSpeed.X, maxSpeed.Y) * elapsedFrames;
					if (!HasWayAround(context.TileMap, from, pos, maxLength)) {
						return reject(MovementViolation::ThroughWall, straightLength);
					}
				}
				_safePos = pos;
				_hasSafePos = true;
				_insideWallSinceMs = 0;
			}

			if (context.IsStrict) {
				MovementVerdict fallVerdict = CheckFall(context, pos, nowMs, isStallExcused, holds);
				verdict.Violation = fallVerdict.Violation;
				verdict.Amount = fallVerdict.Amount;
			}
		} else {
			// Whatever the player passes through now, it isn't checked where it comes out
			_hasSafePos = false;
			_insideWallSinceMs = 0;
			_airborneSinceMs = 0;
			_fallWindowMs = 0;
		}

		// Nothing around has any influence on the player, it moves only by itself or by a script
		bool isAlone = (hasTiles && context.UseSurroundings && nowMs >= _boostUntilMs && !isAfterStall && !holds && !context.IsHeld && nowMs >= _noclipUntilMs);
		bool isUnaffected = (isAlone && !isBoosted);
		if (isAlone && elapsedClientMs != 0 && elapsedClientMs <= MaxJumpElapsedMs && verdict.Violation == MovementViolation::None) {
			float excess = std::max(step.X - maxSpeed.X * elapsedClientFrames, step.Y - maxSpeed.Y * elapsedClientFrames);
			if (excess > MinJumpDistance && context.HasObjectNear && !context.HasObjectNear(_lastPos) && !context.HasObjectNear(pos)) {
				verdict.Violation = MovementViolation::Jump;
				verdict.Amount = std::max(step.X, step.Y);
			}
		}

		if (!context.IsStrict || !context.IsFrozen || !isUnaffected) {
			_frozenDistance = 0.0f;
		} else {
			_frozenDistance += step.X;
			if (_frozenDistance > MaxFrozenDistance) {
				if (verdict.Violation == MovementViolation::None && context.HasObjectNear && !context.HasObjectNear(pos)) {
					verdict.Violation = MovementViolation::MovedFrozen;
					verdict.Amount = _frozenDistance;
				}
				_frozenDistance = 0.0f;
			}
		}

		if (context.IsStrict && isUnaffected && !context.HasDirectionKey && step.X > MinKeylessRunSpeed * elapsedClientFrames && HasSupport(context.TileMap, pos)) {
			_keylessRunMs += (std::uint32_t)std::min(elapsedClientMs, MaxJumpElapsedMs);
		} else {
			_keylessRunMs = 0;
		}

		_lastPos = pos;
		return verdict;
	}
}

#endif
