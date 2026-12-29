#include "DevanRemote.h"
#include "../../../ILevelHandler.h"
#include "../../Player.h"
#include "../../Explosion.h"

#include "../../../../nCine/Base/Random.h"

#include <float.h>

namespace Jazz2::Actors::Bosses
{
	DevanRemote::DevanRemote()
		: _introText(0), _endText(0), _ending(false), _fighting(false), _endDelay(0.0f)
	{
	}

	DevanRemote::~DevanRemote()
	{
		if (_robot != nullptr) {
			_robot->Deactivate();
			_robot = nullptr;
		}
	}

	void DevanRemote::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Boss/DevanRemote"_s);
	}

	Task<bool> DevanRemote::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_introText = details.Params[1];
		_endText = details.Params[2];

		SetState(ActorState::CollideWithOtherActors | ActorState::CanBeFrozen, false);

		async_await RequestMetadataAsync("Boss/DevanRemote"_s);
		SetAnimation(AnimState::Idle);

		SetFacingLeft(true);

		async_return true;
	}

	bool DevanRemote::OnActivatedBoss()
	{
		StringView text = _levelHandler->GetLevelText(_introText);
		_levelHandler->ShowLevelText(text);

		_fighting = true;
		ActivateRobot();
		return true;
	}

	void DevanRemote::ActivateRobot()
	{
		auto actors = _levelHandler->GetActors();
		for (auto& actor : actors) {
			if (actor->GetState(ActorState::IsDestroyed)) {
				continue;
			}
			if (auto robot = runtime_cast<Robot>(actor)) {
				_robot = Death::move(robot);
				_robot->Activate();

				// Copy health to Devan to enable HealthBar
				_health = _robot->GetHealth();
				_maxHealth = _robot->GetMaxHealth();
				break;
			}
		}
	}

	bool DevanRemote::OnPlayerDied()
	{
		// The original keeps the fight going when a player dies
		return false;
	}

	void DevanRemote::OnPersistState(ActorStateArchive& ar)
	{
		BossBase::OnPersistState(ar);

		// An exploding robot isn't stored, its fight goes on from the end
		bool robotExploding = (!_ending && _robot != nullptr && _robot->GetHealth() <= 0);
		ar.Flags8(_ending, robotExploding, _fighting);
		ar.ValueAsLE(_endDelay);
		ar.Ref(_robot);
		std::uint32_t transition = (_currentTransition != nullptr ? (std::uint32_t)_currentTransition->State : UINT32_MAX);
		float animTime = _renderer.AnimTime;
		ar.VariableUint32(transition);
		ar.ValueAsLE(animTime);

		if (ar.IsSaving()) {
			return;
		}
		if (robotExploding) {
			_robot = nullptr;
			_ending = true;
			_endDelay = WarpOutDelay;

			StringView text = _levelHandler->GetLevelText(_endText, -1, '|');
			_levelHandler->ShowLevelText(text);
		}
		if ((AnimState)transition == AnimState::TransitionWarpOut) {
			WarpOut();
			_renderer.AnimTime = animTime;
		}
	}

	void DevanRemote::OnUpdate(float timeMult)
	{
		BossBase::OnUpdate(timeMult);

		if (!_ending) {
			if (_robot != nullptr && _robot->GetState(ActorState::IsDestroyed) && !_robot->IsDeathFinished()) {
				_robot = nullptr;
			}
			if (_robot == nullptr) {
				if (_fighting) {
					ActivateRobot();
				}
				return;
			}

			if (_robot->GetHealth() > 0) {
				_health = _robot->GetHealth();
			} else {
				// The health bar stays empty while the robot explodes
				_health = 1;
				if (_robot->IsDeathFinished()) {
					_ending = true;
					_endDelay = WarpOutDelay;

					StringView text = _levelHandler->GetLevelText(_endText, -1, '|');
					_levelHandler->ShowLevelText(text);
				}
			}
		} else if (_endDelay > 0.0f) {
			_endDelay -= timeMult;
			if (_endDelay <= 0.0f) {
				_robot = nullptr;

				PlaySfx("WarpOut"_s);
				WarpOut();
			}
		}
	}

	void DevanRemote::WarpOut()
	{
		SetTransition(AnimState::TransitionWarpOut, false, [this]() {
			_renderer.SetDrawEnabled(false);
			DecreaseHealth(INT32_MAX);
		});
	}
}