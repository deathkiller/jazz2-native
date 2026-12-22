#include "Copter.h"
#include "../../ILevelHandler.h"
#include "../Player.h"

#include <algorithm>

namespace Jazz2::Actors::Environment
{
	Copter::Copter()
		: _age(0.0f), _rideTime(DefaultRideTime), _state(State::Free), _ridden(false)
	{
	}

	Copter::~Copter()
	{
#if defined(WITH_AUDIO)
		if (_noise != nullptr) {
			_noise->Stop();
			_noise = nullptr;
		}
#endif
	}

	Task<bool> Copter::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_state = (details.Params[0] != 0 ? State::Mounted : State::Free);
		// Only a copter placed in the level has its own time, one from a generator takes the default
		if (_state == State::Free && details.Params[1] != 0 && !GetState(ActorState::IsFromGenerator)) {
			_rideTime = std::min<float>(details.Params[1] * FrameTimer::FramesPerSecond, MaxRideTime);
		}
		SetState(ActorState::CanBeFrozen | ActorState::ApplyGravitation, false);

		async_await RequestMetadataAsync("Enemy/LizardFloat"_s);

		SetAnimation((AnimState)1);

		_originPos = _pos;

		async_return true;
	}

	void Copter::OnUpdate(float timeMult)
	{
		if (_state != State::Mounted || _ridden) {
			_age += timeMult;

			float endTime = (_ridden ? _rideTime : FreeTime);
			if (_age > endTime - BlinkTime) {
				_renderer.SetDrawEnabled(((std::int32_t)_age & 1) != 0);
			}
			// The rider ends a ride, the longer time only covers a rider that is gone
			if (_age > (_ridden ? MaxRideTime + BlinkTime : FreeTime)) {
				DecreaseHealth(INT32_MAX);
			}
		}

		switch (_state) {
			case State::Free: {
				MoveInstantly(_originPos + Vector2f(0.0f, sinApprox(_age * 0.05f) * 4.0f), MoveType::Absolute);
				OnUpdateHitbox();
				break;
			}
			case State::Mounted: {
				break;
			}
			case State::Unmounted: {
				MoveInstantly(Vector2f(0.0f, -RiseSpeed * timeMult), MoveType::Relative | MoveType::Force);
				OnUpdateHitbox();
				break;
			}
		}

#if defined(WITH_AUDIO)
		if (_noise != nullptr) {
			float newGain = _noise->GetGain() - (_noiseDec * timeMult);
			if (newGain <= 0.0f) {
				_noise->Stop();
				_noise = nullptr;
			} else {
				_noise->SetGain(newGain);
				_noise->SetPosition(Vector3f(_pos.X, _pos.Y, 0.8f));
			}
		}
#endif
	}

	EventType Copter::GetPersistentType() const
	{
		// The copter a floating lizard holds is made again by the lizard
		return (_state == State::Mounted && !_ridden ? EventType::Empty : EventType::SpawnedCopter);
	}

	void Copter::GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const
	{
		params[0] = (_state == State::Mounted ? 1 : 0);
	}

	void Copter::OnPersistState(ActorStateArchive& ar)
	{
		ActorBase::OnPersistState(ar);

		// The noise of an unmounted copter is only fading out, so it's not started again
		std::uint8_t state = (std::uint8_t)((std::uint8_t)_state | (_ridden ? 0x80 : 0x00));
		ar.Value(state);
		ar.ValueAsLE(_age);
		ar.ValueAsLE(_rideTime);

		if (ar.IsLoading()) {
			_state = (State)(state & 0x7f);
			// Hidden until its timer ends it, unless a resumed rider takes it again (see PrepareForRider())
			_ridden = ((state & 0x80) != 0);
			if (_ridden) {
				_renderer.SetAlphaF(0.0f);
				SetState(ActorState::CollideWithOtherActors, false);
			}
		}
	}

	void Copter::OnDetach(ActorBase* parent)
	{
		if (!_ridden) {
			// Measured in the original: it exists for the whole ride, so its generator waits for the ride to end
			_ridden = true;
			SetState(ActorState::CollideWithOtherActors, false);
			return;
		}

		// It goes on rising without the rider
		_ridden = false;
		_rideTime = 0.0f;
		_state = State::Unmounted;
	}

	void Copter::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Enemy/LizardFloat"_s);
	}

	bool Copter::OnHandleCollision(ActorBase* other)
	{
		if (_state != State::Mounted && _rideTime > 0.0f) {
			if (auto* player = runtime_cast<Player>(other)) {
				if (player->GetModifier() == Player::Modifier::None && player->SetModifier(Player::Modifier::LizardCopter, shared_from_this())) {
					_state = State::Mounted;
					_renderer.SetDrawEnabled(true);

					PlaySfx("CopterPre"_s);
					return true;
				}
			}
		}

		return ActorBase::OnHandleCollision(other);
	}

	float Copter::GetRideTimeLeft() const
	{
		return std::max<float>(_rideTime - _age, 0.0f);
	}

	bool Copter::IsRidden() const
	{
		return _ridden;
	}

	void Copter::PrepareForRider()
	{
		// As before it was taken, the rider takes it again (see OnDetach())
		_state = State::Mounted;
		_ridden = false;
		_renderer.SetDrawEnabled(true);
		_renderer.SetAlphaF(1.0f);
	}

	void Copter::Unmount(float rideTime)
	{
		if (_state == State::Mounted) {
			_state = State::Unmounted;
			_age = 0.0f;
			_rideTime = rideTime;

#if defined(WITH_AUDIO)
			_noise = PlaySfx("Copter"_s, 0.8f, 0.8f);
			if (_noise != nullptr) {
				_noise->SetLooping(true);
				_noiseDec = _noise->GetGain() * 0.005f;
			}
#endif
		}
	}
}