#include "Helmut.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"

#include "../../../nCine/Base/Random.h"

namespace Jazz2::Actors::Enemies
{
	Helmut::Helmut()
		: _stateTime(0.0f), _idling(false)
	{
	}

	void Helmut::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Enemy/Helmut"_s);
	}

	Task<bool> Helmut::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetHealthByDifficulty(1);
		_scoreValue = 100;

		async_await RequestMetadataAsync("Enemy/Helmut"_s);
		// It always sets off to the right
		SetFacingLeft(false);
		SetAnimation(AnimState::Walk);

		_speed.X = DefaultSpeed;

		PlaceOnGround();

		async_return true;
	}

	void Helmut::OnUpdate(float timeMult)
	{
		EnemyBase::OnUpdate(timeMult);

		if (_frozenTimeLeft > 0.0f) {
			return;
		}

		if (_idling) {
			if (_stateTime <= 0.0f) {
				_idling = false;
				SetFacingLeft(!IsFacingLeft());
				SetAnimation(AnimState::Walk);
				_speed.X = (IsFacingLeft() ? -1.0f : 1.0f) * DefaultSpeed;

				_stateTime = Random().NextFloat(280.0f, 360.0f);
			}
		} else {
			if (GetState(ActorState::CanJump) && TurnAroundIfBlocked(timeMult)) {
				if (Random().NextFloat() < 0.25f) {
					// Measured in JJ2+: it sometimes stands at an edge for a while before turning
					SetFacingLeft(!IsFacingLeft());
					_speed.X = 0.0f;
					_idling = true;
					SetAnimation(AnimState::Idle);

					_stateTime = 50.0f / TicksPerFrame;
				} else {
					_speed.X = (IsFacingLeft() ? -1.0f : 1.0f) * DefaultSpeed;
				}
			}
		}

		_stateTime -= timeMult;
	}

	void Helmut::OnPersistState(ActorStateArchive& ar)
	{
		EnemyBase::OnPersistState(ar);

		ar.ValueAsLE(_stateTime);
		ar.Bool(_idling);
	}

	void Helmut::OnUpdateHitbox()
	{
		UpdateHitbox(28, 26);
	}

	bool Helmut::OnPerish(ActorBase* collider)
	{
		CreateParticleDebrisOnPerish(collider);
		_levelHandler->PlayCommonSfx("Splat"_s, Vector3f(_pos.X, _pos.Y, 0.0f));

		TryGenerateRandomDrop(collider);

		return EnemyBase::OnPerish(collider);
	}
}