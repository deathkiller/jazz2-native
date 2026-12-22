#include "Cheshire.h"
#include "../../ILevelHandler.h"
#include "../Player.h"

#include <algorithm>
#include <cmath>

namespace Jazz2::Actors::Environment
{
	Cheshire::Cheshire()
		: _age(0.0f), _rideTime(FreeTime), _phase(Phase::Visible), _isCarrier(false), _awaitsRider(false)
	{
	}

	Cheshire::~Cheshire()
	{
		for (auto* player : _levelHandler->GetPlayers()) {
			player->CancelCarryingObject(this);
		}
	}

	void Cheshire::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync(details.Params[0] != 0 ? "Object/CheshireCarrier"_s : "Object/Cheshire"_s);
	}

	Task<bool> Cheshire::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_isCarrier = (details.Params[0] != 0);
		// Only one placed in the level has its own time, one from a generator takes the default
		if (details.Params[1] != 0 && !GetState(ActorState::IsFromGenerator)) {
			_rideTime = details.Params[1] * FrameTimer::FramesPerSecond;
		}

		SetState(ActorState::CanBeFrozen | ActorState::ApplyGravitation | ActorState::CollideWithTileset, false);

		if (_isCarrier) {
			// Measured in the original: it hovers a tile above its place
			_pos.Y -= 32.0f;
		}

		async_await RequestMetadataAsync(_isCarrier ? "Object/CheshireCarrier"_s : "Object/Cheshire"_s);

		RefreshPhaseAnimation();

		async_return true;
	}

	void Cheshire::OnUpdate(float timeMult)
	{
		_age += timeMult;

		switch (_phase) {
			case Phase::Visible:
			case Phase::Invisible: {
				bool isVisible = (_phase == Phase::Visible);
				if (_isCarrier) {
					if (_age >= CarrierCheckInterval) {
						_age = std::fmod(_age, CarrierCheckInterval);
						if (IsPlayerNear() != isVisible) {
							SetPhase(isVisible ? Phase::Vanishing : Phase::Appearing);
						}
					}
				} else if ((!isVisible || _age > DecorationMinVisibleTime) && IsPlayerNear() == isVisible) {
					SetPhase(isVisible ? Phase::Vanishing : Phase::Appearing);
				}
				break;
			}
			case Phase::Carrying: {
				Rise(timeMult);

				Player* rider = nullptr;
				for (auto* player : _levelHandler->GetPlayers()) {
					if (_awaitsRider && player->GetHealth() > 0 && (_pos + Vector2f(0.0f, HangDistance) - player->GetPos()).Length() < 32.0f) {
						player->UpdateCarryingObject(this, SuspendType::SwingingVine);
					}
					if (player->GetCarryingObject() == this) {
						rider = player;
						break;
					}
				}
				_awaitsRider = false;

				if (rider == nullptr) {
					SetPhase(Phase::FlyingOff);
				} else if (_age > _rideTime) {
					Release(rider);
				} else {
					CarryPlayer(rider, timeMult);
				}
				break;
			}
			case Phase::FlyingOff: {
				Rise(timeMult);
				if (_age > FreeTime) {
					DecreaseHealth(INT32_MAX);
				}
				break;
			}
			default: {
				break;
			}
		}

		if (_phase >= Phase::Carrying) {
			float endTime = (_phase == Phase::Carrying ? _rideTime : FreeTime);
			_renderer.SetDrawEnabled(_age <= endTime - BlinkTime || ((std::int32_t)_age & 1) != 0);
		}
	}

	void Cheshire::OnAnimationFinished()
	{
		ActorBase::OnAnimationFinished();

		if (_phase == Phase::Vanishing) {
			SetPhase(Phase::Invisible);
		} else if (_phase == Phase::Appearing) {
			SetPhase(Phase::Visible);
		}
	}

	bool Cheshire::OnTileDeactivated()
	{
		// The rider leaves the place it was taken at
		return (_phase != Phase::Carrying);
	}

	void Cheshire::OnPersistState(ActorStateArchive& ar)
	{
		ActorBase::OnPersistState(ar);

		ar.Value<std::uint8_t>(_phase);
		ar.ValueAsLE(_age);

		if (ar.IsLoading()) {
			if (_phase > Phase::FlyingOff) {
				_phase = Phase::Visible;
			}
			_awaitsRider = (_phase == Phase::Carrying);
			RefreshPhaseAnimation();
		}
	}

	bool Cheshire::OnHandleCollision(ActorBase* other)
	{
		if (_isCarrier && _phase < Phase::Carrying) {
			if (auto* player = runtime_cast<Player>(other)) {
				PlayerType playerType = player->GetPlayerType();
				if (player->GetHealth() > 0 && player->GetModifier() == Player::Modifier::None &&
					(playerType == PlayerType::Jazz || playerType == PlayerType::Spaz || playerType == PlayerType::Lori)) {
					player->UpdateCarryingObject(this, SuspendType::SwingingVine);
					if (player->GetCarryingObject() == this) {
						player->EndDamagingMove();
						_speed = Vector2f::Zero;
						SetPhase(Phase::Carrying);
						return true;
					}
				}
			}
		}

		return ActorBase::OnHandleCollision(other);
	}

	void Cheshire::Release(Player* player)
	{
		player->CancelCarryingObject(this);
		player->SetState(ActorState::CanJump, false);
		// Letting go with Jump lifts the player a bit
		bool byJump = _levelHandler->PlayerActionHit(player, PlayerAction::Jump);
		player->_speed = Vector2f(0.0f, _speed.Y - (byJump ? JumpOffSpeed : 0.0f));
		// Measured in the original: held Jump makes the rest of the rise longer, like out of a float-up area
		player->_riseFromFloatUp = true;
		player->_riseOwnedByJump = false;

		SetPhase(Phase::FlyingOff);
	}

	void Cheshire::SetPhase(Phase phase)
	{
		if (phase != Phase::FlyingOff) {
			_age = 0.0f;
		}
		_phase = phase;
		RefreshPhaseAnimation();
	}

	void Cheshire::RefreshPhaseAnimation()
	{
		// Appearing, vanishing, visible and invisible
		std::uint32_t animation;
		switch (_phase) {
			case Phase::Appearing: animation = 0; break;
			case Phase::Vanishing: animation = 1; break;
			case Phase::Invisible: animation = 3; break;
			default: animation = 2; break;
		}
		// Always from the first image, also the one that is already set
		_currentAnimation = nullptr;
		SetAnimation(AnimState(animation));

		// Measured in the original, in ticks per image
		_renderer.AnimDuration = _renderer.FrameCount * (_isCarrier && animation < 2 ? 4.0f : 8.0f) / 70.0f;
		_renderer.AnimPaused = (_phase == Phase::Carrying);
	}

	void Cheshire::Rise(float timeMult)
	{
		_speed.Y -= RiseAcceleration * timeMult;
		MoveInstantly(Vector2f(0.0f, _speed.Y * timeMult), MoveType::Relative | MoveType::Force);
		OnUpdateHitbox();
	}

	void Cheshire::CarryPlayer(Player* player, float timeMult)
	{
		// Objects of the original are 1 px to the left of the ones here
		Vector2f diff = _pos + Vector2f(-1.0f, HangDistance) - player->GetPos();
		if (diff.Length() > 160.0f) {
			// Something else took the player away, e.g., a warp
			player->CancelCarryingObject(this);
			SetPhase(Phase::FlyingOff);
			return;
		}

		// Measured in the original: the player gets below it by at most 4 px per tick sideways, 8 px up and 12 px down
		float tickCount = timeMult * TicksPerFrame;
		diff.X = std::clamp(diff.X, -4.0f * tickCount, 4.0f * tickCount);
		diff.Y = std::clamp(diff.Y, -8.0f * tickCount, 12.0f * tickCount);

		player->_speed.X = 0.0f;
		player->MoveInstantly(Vector2f(diff.X, 0.0f), MoveType::Relative);
		if (!player->MoveInstantly(Vector2f(0.0f, diff.Y), MoveType::Relative) && diff.Y < 0.0f) {
			// A ceiling takes the player off
			Release(player);
		}
	}

	bool Cheshire::IsPlayerNear()
	{
		float range = (_isCarrier ? CarrierRange : DecorationRange);
		for (auto* player : _levelHandler->GetPlayers()) {
			if ((player->GetPos() - _pos).SqrLength() < range * range) {
				return true;
			}
		}
		return false;
	}
}