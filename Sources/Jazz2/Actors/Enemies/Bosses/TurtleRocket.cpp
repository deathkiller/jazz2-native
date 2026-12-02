#include "TurtleRocket.h"
#include "../../../ILevelHandler.h"
#include "../../../Events/EventMap.h"
#include "../../../Tiles/TileSet.h"
#include "../../Explosion.h"

namespace Jazz2::Actors::Bosses
{
	namespace
	{
		// The original's rules, in its ticks and px per tick
		constexpr std::uint8_t OriginalAreaIdEvent = 0xF2;
		constexpr std::int32_t WaitTicks = 280;
		constexpr std::int32_t ScanPeriodTicks = 16;
		constexpr std::int32_t ScanLeft = -4, ScanRight = 5, ScanTop = -2, ScanBottom = 3;
		// Each tick its speed is the average of 16 parts: 15 of the old speed and the pull toward its target
		constexpr float SpeedKeptPerTick = 1.0f / 16.0f;

		constexpr AnimState AnimUpright = (AnimState)1073741824;
		constexpr AnimState AnimDownright = (AnimState)1073741825;
		constexpr AnimState AnimTurn = (AnimState)1073741826;
	}

	TurtleRocket::TurtleRocket()
		: _state(State::Dormant), _endText(0), _speed(0), _heading(0), _ticks(0.0f), _counter(0), _phase(0), _anim(AnimUpright), _vertical(0)
	{
	}

	void TurtleRocket::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Boss/TurtleRocket"_s);
	}

	Task<bool> TurtleRocket::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_endText = details.Params[1];
		// One made by a generator is the original one in JJ2+
		_speed = (details.Params[0] != 0 ? 0 : details.Params[2]);
		_heading = details.Params[3];

		SetState(ActorState::CollideWithTileset | ActorState::ApplyGravitation, false);
		SetState(ActorState::IsInvulnerable, true);
		CanCollideWithShots = false;
		// It's not an enemy to the player in the original, touching it does nothing
		_canHurtPlayer = false;
		_scoreValue = 2000;
		// The original starts with its target in the top left corner of the level, until it finds a waypoint
		_target = Vector2f(1.0f, 1.0f);

		async_await RequestMetadataAsync("Boss/TurtleRocket"_s);
		SetAnimation(_anim);
		SetAnimationFrame(0);
		// It's invisible until the boss is activated
		_renderer.SetDrawEnabled(false);

		async_return true;
	}

	bool TurtleRocket::OnActivatedBoss()
	{
		SetHealthByDifficulty(100);
		SetState(ActorState::IsInvulnerable, false);
		CanCollideWithShots = true;
		_renderer.SetDrawEnabled(true);
		_counter = 0;
		_ticks = 0.0f;
		if (_speed > 0) {
			// Measured in JJ2+: it flies at once, facing right only if it flies to the right
			std::int32_t tx = (std::int32_t)std::floor((_pos.X - 1.0f) / Tiles::TileSet::DefaultTileSize);
			std::int32_t ty = (std::int32_t)std::floor((_pos.Y - 1.0f) / Tiles::TileSet::DefaultTileSize);
			_flight.Start(_heading, _speed, Vector2i(tx, ty));
			SetFacingLeft(_flight.GetSpeed().X <= 0.0f);
			_vertical = (_flight.GetSpeed().Y > 0.0f ? 1 : 0);
			_state = State::FlyingByWaypoints;
		} else {
			SetFacingLeft(false);
			_state = State::Waiting;
		}
		return true;
	}

	void TurtleRocket::OnPersistState(ActorStateArchive& ar)
	{
		BossBase::OnPersistState(ar);

		ar.Value<std::uint8_t>(_state);
		ar.VariableInt32(_counter);
		ar.VariableInt32(_phase);
		ar.VariableInt32(_vertical);
		ar.VariableInt32(_anim);
		for (float* value : { &_ticks, &_speedPerTick.X, &_speedPerTick.Y, &_target.X, &_target.Y }) {
			ar.ValueAsLE(*value);
		}
		_flight.Persist(ar, _pos);

		if (ar.IsLoading()) {
			// Its frames are picked by hand, the restored animation may have reset their timing
			SetAnimationFrame(std::clamp<std::int32_t>(_phase, 0, std::max<std::int32_t>(_renderer.FrameCount, 1) - 1));
		}
	}

	void TurtleRocket::OnUpdate(float timeMult)
	{
		OnUpdateHitbox();
		HandleBlinking(timeMult);
		if (UpdateFrozenState(timeMult) || _frozenTimeLeft > 0.0f || _state == State::Dormant) {
			return;
		}

		float ticks = timeMult * TicksPerFrame;
		if (_state == State::FlyingByWaypoints) {
			MoveInstantly(_flight.Update(_levelHandler, _pos, timeMult), MoveType::Absolute | MoveType::Force);
			if (std::int32_t facing = _flight.TakeFacingChange()) {
				SetFacingLeft(facing < 0);
			}
			_ticks += ticks;
			while (_ticks >= 1.0f) {
				_ticks -= 1.0f;
				AdvanceTickByWaypoints();
			}
			return;
		}

		bool wantsUp = (_target.Y - _pos.Y <= 0.0f);
		if (_state == State::Flying) {
			UpdateFlight(ticks);
		}

		_ticks += ticks;
		while (_ticks >= 1.0f) {
			_ticks -= 1.0f;
			AdvanceTick(wantsUp);
		}
	}

	void TurtleRocket::AdvanceTickByWaypoints()
	{
		_counter++;
		// Measured in JJ2+: it turns upright while flying up and back while flying down, by a frame of the turn every 8
		// ticks, an upright or a downright one plays its frames every 8 ticks too, all in step
		std::int32_t tick = GetElapsedTicks();
		float speedY = _flight.GetSpeed().Y;
		if (speedY < 0.0f) {
			_vertical = -1;
		} else if (speedY > 0.0f) {
			_vertical = 1;
		}

		std::int32_t frameCount = std::max<std::int32_t>(_renderer.FrameCount, 1);
		if (_vertical < 0) {
			if (_anim == AnimDownright) {
				SetAnimationIfChanged(AnimTurn);
				_phase = std::max<std::int32_t>(_renderer.FrameCount, 1) - 1;
			} else if (_anim == AnimUpright) {
				_phase = (tick >> 3) % frameCount;
			} else if ((tick & 7) == 0) {
				if (_phase == 0) {
					SetAnimationIfChanged(AnimUpright);
				} else {
					_phase--;
				}
			}
		} else if (_vertical > 0) {
			if (_anim == AnimDownright) {
				_phase = (tick >> 3) % frameCount;
			} else if (_anim == AnimUpright) {
				SetAnimationIfChanged(AnimTurn);
				_phase = 0;
			} else if ((tick & 7) == 0 && ++_phase >= frameCount) {
				_phase = 0;
				SetAnimationIfChanged(AnimDownright);
			}
		}
		SetAnimationFrame(std::min(_phase, std::max<std::int32_t>(_renderer.FrameCount, 1) - 1));

		// A puff of smoke every 16 ticks
		if ((_counter & 15) == 0) {
			Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() - 2), Explosion::Type::SmokeGray);
		}
	}

	void TurtleRocket::SetAnimationIfChanged(AnimState anim)
	{
		if (_anim != anim) {
			_anim = anim;
			SetAnimation(anim);
		}
	}

	void TurtleRocket::UpdateFlight(float ticks)
	{
		Vector2f diff = _target - _pos;
		// The distance is taken in steps of 2 px, closer than about 90 px from it, farther it pulls as if 128 px away
		std::int32_t dx = (std::int32_t)(diff.X * 0.5f);
		std::int32_t dy = (std::int32_t)(diff.Y * 0.5f);
		std::int32_t distSqr = dx * dx + dy * dy;
		Vector2f pull = Vector2f::Zero;
		std::int32_t dist = (distSqr < 0x800 ? (std::int32_t)std::sqrt((float)distSqr) : 64);
		if (dist > 1) {
			// Difficulty 0, 1 or 2 in the original adds to its pull
			float strength = (float)(((GetDifficultyIndex() + 3) * 256) / dist) / 32.0f;
			pull = diff * strength;
		}

		// The speed it settles at for this pull, approached by 1/16 of the difference left each tick
		Vector2f settled = pull / 15.0f;
		_speedPerTick = settled + (_speedPerTick - settled) * std::pow(SpeedKeptPerTick, ticks);
		if (_speedPerTick.X != 0.0f) {
			SetFacingLeft(_speedPerTick.X < 0.0f);
		}
		MoveInstantly(_speedPerTick * ticks, MoveType::Relative | MoveType::Force);
	}

	void TurtleRocket::AdvanceTick(bool wantsUp)
	{
		if (_state == State::Flying && (_counter % ScanPeriodTicks) == 0) {
			ScanForWaypoints();
		}

		_counter++;

		AnimState anim = _anim;
		std::int32_t frameCount = std::max<std::int32_t>(_renderer.FrameCount, 1);
		if (_state == State::Waiting) {
			if (_counter > WaitTicks) {
				_state = State::Flying;
			}
			if ((_counter & 3) == 0) {
				_phase++;
			}
		} else if (wantsUp) {
			// It turns upright by playing the turn backwards, a frame every other tick
			if (anim == AnimDownright) {
				anim = AnimTurn;
				SetAnimation(anim);
				frameCount = std::max<std::int32_t>(_renderer.FrameCount, 1);
				_phase = frameCount - 1;
			}
			if (anim == AnimTurn) {
				if ((_counter & 1) != 0 && --_phase < 0) {
					_phase = 0;
					anim = AnimUpright;
				}
			} else if ((_counter & 3) == 0) {
				_phase++;
			}
		} else {
			if (anim == AnimUpright) {
				anim = AnimTurn;
				SetAnimation(anim);
				frameCount = std::max<std::int32_t>(_renderer.FrameCount, 1);
				_phase = 0;
			}
			if (anim == AnimTurn) {
				if ((_counter & 1) != 0 && ++_phase >= frameCount) {
					_phase = 0;
					anim = AnimDownright;
				}
			} else if ((_counter & 3) == 0) {
				_phase++;
			}
		}

		if (anim != _anim) {
			_anim = anim;
			SetAnimation(anim);
			frameCount = std::max<std::int32_t>(_renderer.FrameCount, 1);
		}
		if (_phase >= frameCount) {
			_phase = 0;
		}
		SetAnimationFrame(_phase);
	}

	void TurtleRocket::ScanForWaypoints()
	{
		// Every waypoint in the area around it is taken out of the level, it goes after the farthest of them
		auto* events = _levelHandler->EventMap();
		std::int32_t tx = (std::int32_t)std::floor((_pos.X - 1.0f) / Tiles::TileSet::DefaultTileSize);
		std::int32_t ty = (std::int32_t)std::floor((_pos.Y - 1.0f) / Tiles::TileSet::DefaultTileSize);
		std::int32_t farthest = 0;
		for (std::int32_t y = ScanTop; y <= ScanBottom; y++) {
			for (std::int32_t x = ScanLeft; x <= ScanRight; x++) {
				std::uint8_t* p;
				if (events->GetEventByPosition(tx + x, ty + y, &p) != EventType::PassthroughEvent || p[0] != OriginalAreaIdEvent) {
					continue;
				}
				events->StoreTileEvent(tx + x, ty + y, EventType::Empty);
				std::int32_t distSqr = x * x + y * y;
				if (distSqr > farthest) {
					farthest = distSqr;
					// Its top left corner, in JJ2+ coordinates, which are 1 px up and to the left of ours
					_target = Vector2f((tx + x) * Tiles::TileSet::DefaultTileSize + 1.0f, (ty + y) * Tiles::TileSet::DefaultTileSize + 1.0f);
				}
			}
		}
	}

	bool TurtleRocket::OnPerish(ActorBase* collider)
	{
		Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() + 2), Explosion::Type::Large);
		CreateParticleDebrisOnPerish(collider);

		StringView text = _levelHandler->GetLevelText(_endText);
		_levelHandler->ShowLevelText(text);

		return BossBase::OnPerish(collider);
	}
}
