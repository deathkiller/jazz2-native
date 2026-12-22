#include "Bomb.h"
#include "../../ILevelHandler.h"
#include "../Player.h"
#include "../Explosion.h"

namespace Jazz2::Actors::Environment
{
	Bomb::Bomb()
		: _timeLeft(FuseTime), _theme(0)
	{
	}

	void Bomb::Preload(const ActorActivationDetails& details)
	{
		uint8_t theme = details.Params[0];
		switch (theme) {
			case 0: PreloadMetadataAsync("Object/Bomb"_s); break;
			case 1: PreloadMetadataAsync("Enemy/LizardFloat"_s); break;
			case 2: PreloadMetadataAsync("Enemy/LizardFloatXmas"_s); break;
		}
	}

	Task<bool> Bomb::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_theme = details.Params[0];
		SetFacingLeft(details.Params[1] != 0);

		_health = INT32_MAX;
		_elasticity = 0.3f;

		switch (_theme) {
			case 0: async_await RequestMetadataAsync("Object/Bomb"_s); break;
			case 1: async_await RequestMetadataAsync("Enemy/LizardFloat"_s); break;
			case 2: async_await RequestMetadataAsync("Enemy/LizardFloatXmas"_s); break;
		}

		SetAnimation((AnimState)2);

		async_return true;
	}

	void Bomb::OnUpdate(float timeMult)
	{
		ActorBase::OnUpdate(timeMult);

		if (_frozenTimeLeft > 0.0f) {
			return;
		}

		_timeLeft -= timeMult;
		if (_timeLeft <= 0.0f) {
			DecreaseHealth(INT32_MAX);
		}
	}

	bool Bomb::OnHandleCollision(ActorBase* other)
	{
		// A touch sets it off
		if (auto* player = runtime_cast<Player>(other)) {
			if (player->GetHealth() > 0 && _frozenTimeLeft <= 0.0f) {
				DecreaseHealth(INT32_MAX, player);
				return true;
			}
		}

		return ActorBase::OnHandleCollision(other);
	}

	EventType Bomb::GetPersistentType() const
	{
		return EventType::EnemyShotBomb;
	}

	void Bomb::GetPersistentParams(std::uint8_t (&params)[SpawnParamsSize]) const
	{
		params[0] = _theme;
		params[1] = (IsFacingLeft() ? 1 : 0);
	}

	void Bomb::OnPersistState(ActorStateArchive& ar)
	{
		ActorBase::OnPersistState(ar);

		ar.ValueAsLE(_timeLeft);
	}

	void Bomb::OnUpdateHitbox()
	{
		UpdateHitbox(6, 6);
	}

	bool Bomb::OnPerish(ActorBase* collider)
	{
		// It only throws players, it doesn't hurt them, as in the original
		_levelHandler->FindCollisionActorsByRadius(_pos.X, _pos.Y, BlastReach, [this](ActorBase* actor) {
			auto* player = runtime_cast<Player>(actor);
			if (player != nullptr && player->ApplyBlastPush(_pos, BlastReach)) {
				_levelHandler->HandlePlayerPushed(player);
			}
			return true;
		});

		// Explosion.Large is the same as Explosion.Bomb
		Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer()), Explosion::Type::Large);

		_levelHandler->PlayCommonSfx("Bomb"_s, Vector3f(_pos.X, _pos.Y, 0.0f));

		return ActorBase::OnPerish(collider);
	}
}