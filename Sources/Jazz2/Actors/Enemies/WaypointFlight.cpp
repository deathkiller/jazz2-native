#include "WaypointFlight.h"
#include "../../ILevelHandler.h"
#include "../../Events/EventMap.h"
#include "../../Tiles/TileSet.h"

#include "../../../nCine/Base/Random.h"

#include <cmath>

namespace Jazz2::Actors::Enemies
{
	namespace
	{
		// Number of the Area ID event in the original game, which isn't converted
		constexpr std::uint8_t OriginalAreaIdEvent = 0xF2;
		// Number of the original 70 Hz game ticks in one 60 Hz frame
		constexpr float TicksPerFrame = 70.0f / 60.0f;
		constexpr float TileSize = float(Tiles::TileSet::DefaultTileSize);

		// Speed parameters are in quarters of a pixel per tick
		Vector2f GetSpeedOfHeading(std::int32_t angle, std::int32_t speed)
		{
			float s = speed * 0.25f;
			Vector2f result = Vector2f(s * std::cos(angle * fTwoPi / 1024.0f), s * std::sin(angle * fTwoPi / 1024.0f));
			// A straight heading stays straight
			if (std::abs(result.X) < 0.125f) {
				result.X = 0.0f;
			}
			if (std::abs(result.Y) < 0.125f) {
				result.Y = 0.0f;
			}
			return result;
		}

		std::uint32_t GetBits(std::uint32_t value, std::int32_t offset, std::int32_t count)
		{
			return (value >> offset) & ((1u << count) - 1);
		}
	}

	WaypointFlight::WaypointFlight()
		: _angle(0), _waitTicks(0.0f), _facingChange(0)
	{
	}

	void WaypointFlight::Start(std::int32_t heading, std::int32_t speed, Vector2i tile)
	{
		_angle = (heading & 7) * 128;
		_speedPerTick = GetSpeedOfHeading(_angle, speed);
		_pushPerTick = Vector2f::Zero;
		_lastTile = tile;
		_waitTicks = 0.0f;
		_facingChange = 0;
	}

	Vector2f WaypointFlight::Update(ILevelHandler* levelHandler, Vector2f pos, float timeMult)
	{
		// The event of a tile is taken once, when it gets there
		Vector2i tile = GetTile(pos);
		if (tile != _lastTile) {
			_lastTile = tile;
			OnEnteredTile(levelHandler, tile, pos);
		}

		float ticks = timeMult * TicksPerFrame;
		if (_waitTicks > 0.0f) {
			_waitTicks -= ticks;
			return pos;
		}
		return pos + (_speedPerTick + _pushPerTick) * ticks;
	}

	std::int32_t WaypointFlight::TakeFacingChange()
	{
		std::int32_t result = _facingChange;
		_facingChange = 0;
		return result;
	}

	void WaypointFlight::OnEnteredTile(ILevelHandler* levelHandler, Vector2i tile, Vector2f& pos)
	{
		_pushPerTick = Vector2f::Zero;

		std::uint8_t* p;
		switch (levelHandler->EventMap()->GetEventByPosition(tile.X, tile.Y, &p)) {
			case EventType::PassthroughEvent: {
				if (p[0] != OriginalAreaIdEvent) {
					break;
				}
				std::uint32_t params = std::uint32_t(p[1]) | (std::uint32_t(p[2]) << 8) | (std::uint32_t(p[3]) << 16);
				// The heading is relative to the current one if the 10th bit is set, it turns around by chance if the 11th one is
				std::int32_t heading = (std::int32_t)GetBits(params, 6, 3) * 128;
				_angle = (GetBits(params, 9, 1) != 0 ? (_angle + heading) & 1023 : heading);
				if (GetBits(params, 10, 1) != 0 && Random().NextBool()) {
					_angle = (_angle + 512) & 1023;
				}
				_speedPerTick = GetSpeedOfHeading(_angle, (std::int32_t)GetBits(params, 0, 6));
				// It's put back on the line through the tile it flies along, 10 px from the left and 12 px from the top of
				// the tile in JJ2+, whose objects are 1 px up and to the left of the ones here
				if (_speedPerTick.X != 0.0f) {
					pos.Y = tile.Y * TileSize + 13.0f;
					_facingChange = (_speedPerTick.X < 0.0f ? -1 : 1);
				}
				if (_speedPerTick.Y != 0.0f) {
					pos.X = tile.X * TileSize + 11.0f;
				}
				_waitTicks = (float)(GetBits(params, 11, 3) * 70);
				break;
			}
			case EventType::AreaHForce: {
				// The wind, in px per tick
				_pushPerTick.X = (float)((std::int32_t)p[5] - (std::int32_t)p[4]);
				break;
			}
			case EventType::AreaFloatUp: {
				_pushPerTick.Y = -2.0f;
				break;
			}
			default: {
				break;
			}
		}
	}

	Vector2i WaypointFlight::GetTile(Vector2f pos)
	{
		// The tile of the same point as in JJ2+
		return Vector2i((std::int32_t)std::floor((pos.X - 1.0f) / TileSize), (std::int32_t)std::floor((pos.Y - 1.0f) / TileSize));
	}

	void WaypointFlight::Serialize(Stream& dest) const
	{
		dest.WriteVariableInt32(_angle);
		dest.WriteValueAsLE<float>(_speedPerTick.X);
		dest.WriteValueAsLE<float>(_speedPerTick.Y);
		dest.WriteValueAsLE<float>(_pushPerTick.X);
		dest.WriteValueAsLE<float>(_pushPerTick.Y);
		dest.WriteValueAsLE<float>(_waitTicks);
	}

	void WaypointFlight::Deserialize(Stream& src, Vector2f pos)
	{
		_angle = src.ReadVariableInt32() & 1023;
		_speedPerTick.X = src.ReadValueAsLE<float>();
		_speedPerTick.Y = src.ReadValueAsLE<float>();
		_pushPerTick.X = src.ReadValueAsLE<float>();
		_pushPerTick.Y = src.ReadValueAsLE<float>();
		_waitTicks = src.ReadValueAsLE<float>();
		_lastTile = GetTile(pos);
		_facingChange = 0;
	}
}
