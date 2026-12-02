#include "AmbientSound.h"
#include "../../ILevelHandler.h"
#include "../Player.h"

namespace Jazz2::Actors::Environment
{
	AmbientSound::AmbientSound()
		: _sfx(0), _gain(0.0f), _restartDelay(0.0f)
	{
	}

	AmbientSound::~AmbientSound()
	{
		// TODO: Fade-out
		if (_sound != nullptr) {
			_sound->Stop();
			_sound = nullptr;
		}
	}

	void AmbientSound::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Common/AmbientSound"_s);
	}

	Task<bool> AmbientSound::OnActivatedAsync(const ActorActivationDetails& details)
	{
		// TODO: Implement Fade:1|Sine:1

		_sfx = details.Params[0];
		_gain = 0.4f * (details.Params[1] / 255.0f);

		SetState(ActorState::ForceDisableCollisions, true);
		SetState(ActorState::CanBeFrozen | ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects | ActorState::CollideWithOtherActors | ActorState::ApplyGravitation, false);

		async_await RequestMetadataAsync("Common/AmbientSound"_s);

		StartSound();

		async_return true;
	}

	std::uint8_t AmbientSound::GetVolume() const
	{
		return std::uint8_t(std::clamp(std::lround(_gain / 0.4f * 255.0f), 0L, 255L));
	}

	void AmbientSound::SetVolume(std::uint8_t volume)
	{
		_gain = 0.4f * (volume / 255.0f);
		if (_sound != nullptr) {
			_sound->SetGain(_gain);
		} else {
			StartSound();
		}
	}

	void AmbientSound::StartSound()
	{
		// Without volume there's nothing to hear, a silent loop would only take a voice (level scripts make many of these
		// as helper objects, and may give one a volume later)
		if (_sound != nullptr || _gain <= 0.0f) {
			return;
		}

		switch (_sfx) {
			case 0: _sound = PlaySfx("AmbientWind"_s, _gain); break;
			case 1: _sound = PlaySfx("AmbientFire"_s, _gain); break;
			case 2: _sound = PlaySfx("AmbientScienceNoise"_s, _gain); break;
		}

		// TODO: Fade-in
		if (_sound != nullptr) {
			_sound->SetLooping(true);
		}
	}

	void AmbientSound::OnUpdate(float timeMult)
	{
		ActorBase::OnUpdate(timeMult);

		// The near-field smoothing (see IAudioPlayer::GetAdjustedPosition()) is baked against the listener whenever
		// a position is set, so it has to be re-applied as the listener moves, otherwise it stays displaced
		if (_sound != nullptr) {
			_sound->SetPosition(Vector3f(_pos.X, _pos.Y, 100.0f));
		}

		// One it got no sound for or that something else stopped (a lost device) is started again about once a second
		bool silent = (_sound == nullptr ? _gain > 0.0f : (!_sound->IsPlaying() && !_sound->IsPaused()));
		if (silent) {
			if (_restartDelay > 0.0f) {
				_restartDelay -= timeMult;
			} else {
				_restartDelay = RestartDelay;
				if (_sound == nullptr) {
					StartSound();
				} else {
					_sound->Play();
				}
			}
		}
	}
}