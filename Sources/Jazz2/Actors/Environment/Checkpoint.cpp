#include "Checkpoint.h"
#include "../../ILevelHandler.h"
#include "../../Events/EventMap.h"
#include "../Player.h"
#include "../Weapons/ShotBase.h"

namespace Jazz2::Actors::Environment
{
	Checkpoint::Checkpoint()
		: _activated(false)
	{
	}

	void Checkpoint::Preload(const ActorActivationDetails& details)
	{
		std::uint8_t theme = details.Params[0];
		switch (theme) {
			case 0:
			default:
				PreloadMetadataAsync("Object/Checkpoint"_s);
				break;
			case 1: // Xmas
				PreloadMetadataAsync("Object/CheckpointXmas"_s);
				break;
		}
	}

	Task<bool> Checkpoint::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetState(ActorState::CanBeFrozen, false);

		_theme = details.Params[0];
		_activated = (details.Params[1] != 0);

		switch (_theme) {
			case 0:
			default:
				async_await RequestMetadataAsync("Object/Checkpoint"_s);
				break;
			case 1: // Xmas
				async_await RequestMetadataAsync("Object/CheckpointXmas"_s);
				break;
		}

		_renderer.SetLayer(_renderer.GetLayer() - 40);
		SetAnimation((AnimState)(_activated ? 1 : 0));

		if (GetState(ActorState::ApplyGravitation)) {
			OnUpdateHitbox();

			// Apply instant gravitation
			std::int32_t i = 10;
			while (i-- > 0 && MoveInstantly(Vector2f(0.0f, 4.0f), MoveType::Relative)) {
				// Nothing to do...
			}
			while (i-- > 0 && MoveInstantly(Vector2f(0.0f, 1.0f), MoveType::Relative)) {
				// Nothing to do...
			}
		}

		async_return true;
	}

	void Checkpoint::OnUpdateHitbox()
	{
		UpdateHitbox(20, 20);
	}

	void Checkpoint::OnPersistState(ActorStateArchive& ar)
	{
		ActorBase::OnPersistState(ar);

		// The event tile remembers the activation, but the actor is resurrected with its original parameters
		bool activated = _activated;
		ar.Bool(activated);
		if (ar.IsLoading() && activated && !_activated) {
			_activated = true;
			SetAnimation((AnimState)1);
		}
	}

	bool Checkpoint::OnHandleCollision(ActorBase* other)
	{
		if (_activated) {
			return true;
		}

		// A shot of a player wakes it up as well
		Player* player = runtime_cast<Player>(other);
		if (player == nullptr) {
			auto* shotBase = runtime_cast<Weapons::ShotBase>(other);
			if (shotBase != nullptr && shotBase->GetStrength() > 0 && (_levelHandler->IsLocalSession() || _levelHandler->IsServer())) {
				player = shotBase->GetOwner();
			}
		}
		if (player != nullptr) {
			Activate(player);
			return true;
		}

		return false;
	}

	bool Checkpoint::IsActivating() const
	{
		return (_activated && _currentTransition != nullptr);
	}

	void Checkpoint::Activate(Player* player)
	{
		if (_activated) {
			return;
		}

		_activated = true;

		SetAnimation((AnimState)1);
		SetTransition(AnimState::TransitionActivate, false);

		PlaySfx("TransitionActivate"_s);

		// Only a checkpoint of the event map is remembered there as taken, one a script spawned would leave a second one behind
		if (GetState(ActorState::IsCreatedFromEventMap)) {
			if (auto* eventMap = _levelHandler->EventMap()) {
				std::uint8_t playerParams[16] = { _theme, 1 };
				eventMap->StoreTileEvent(_originTile.X, _originTile.Y, EventType::Checkpoint, ActorState::None, playerParams);
			}
		}

		if (player != nullptr) {
			_levelHandler->SetCheckpoint(player, Vector2f(_pos.X, _pos.Y));
		}
	}

	void Checkpoint::Reset()
	{
		if (!_activated) {
			return;
		}

		_activated = false;
		SetAnimation((AnimState)0);

		if (GetState(ActorState::IsCreatedFromEventMap)) {
			if (auto* eventMap = _levelHandler->EventMap()) {
				std::uint8_t playerParams[16] = { _theme, 0 };
				eventMap->StoreTileEvent(_originTile.X, _originTile.Y, EventType::Checkpoint, ActorState::None, playerParams);
			}
		}
	}
}