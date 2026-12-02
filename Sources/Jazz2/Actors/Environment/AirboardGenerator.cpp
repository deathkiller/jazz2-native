#include "AirboardGenerator.h"
#include "../../ILevelHandler.h"
#include "../Player.h"
#include "../Explosion.h"

#include "../../../nCine/Base/FrameTimer.h"

namespace Jazz2::Actors::Environment
{
	AirboardGenerator::AirboardGenerator()
		: _timeLeft(0.0f), _active(false)
	{
	}

	Task<bool> AirboardGenerator::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_delay = details.Params[0];
		_active = true;

		async_await RequestMetadataAsync("Object/Airboard"_s);

		SetAnimation(AnimState::Default);

		async_return true;
	}

	void AirboardGenerator::OnUpdate(float timeMult)
	{
		if (!_active) {
			if (_timeLeft <= 0.0f) {
				_active = true;
				_renderer.SetDrawEnabled(true);
			}

			_timeLeft -= timeMult;
		}
	}

	void AirboardGenerator::OnPersistState(ActorStateArchive& ar)
	{
		ActorBase::OnPersistState(ar);

		ar.Bool(_active);
		ar.ValueAsLE(_timeLeft);

		if (ar.IsLoading()) {
			_renderer.SetDrawEnabled(_active);
		}
	}

	bool AirboardGenerator::OnHandleCollision(ActorBase* other)
	{
		if (auto* player = runtime_cast<Player>(other)) {
			if (_active && player->SetModifier(Player::Modifier::Airboard)) {
				_active = false;
				_renderer.SetDrawEnabled(false);

				_timeLeft = _delay * FrameTimer::FramesPerSecond;

				Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() - 2), Explosion::Type::Generator);
			}
			return true;
		}

		return ActorBase::OnHandleCollision(other);
	}

	void AirboardGenerator::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Object/Airboard"_s);
	}
}