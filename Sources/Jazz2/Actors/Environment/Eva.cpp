#include "Eva.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Player.h"

#include "../../../nCine/Base/Random.h"

using namespace Jazz2::Tiles;

namespace Jazz2::Actors::Environment
{
	Eva::Eva()
		: _animationTime(0.0f), _kissSoundLeft(0.0f)
	{
	}

	Task<bool> Eva::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetState(ActorState::ApplyGravitation, false);

		async_await RequestMetadataAsync("Object/Eva"_s);

		SetAnimation(AnimState::Idle);
		PlaceOnGround();

		async_return true;
	}

	void Eva::OnUpdate(float timeMult)
	{
		ActorBase::OnUpdate(timeMult);

		if (_kissSoundLeft > 0.0f) {
			_kissSoundLeft -= timeMult;
			if (_kissSoundLeft <= 0.0f) {
				PlaySfx("Kiss"_s, 0.8f);
			}
		}

		// One at a time, she may blink meanwhile
		if (_currentTransition == nullptr || _currentTransition->State == AnimState::TransitionIdleBored) {
			if (Player* player = FindFrog()) {
				Kiss(player);
				return;
			}
		}

		if (_currentTransition == nullptr) {
			if (_animationTime <= 0.0f) {
				SetTransition(AnimState::TransitionIdleBored, true);
				_animationTime = Random().NextFloat(160.0f, 200.0f);
			} else {
				_animationTime -= timeMult;
			}
		}
	}

	void Eva::PlaceOnGround()
	{
		MoveInstantly(Vector2f(0.0f, -GroundSearchOffset), MoveType::Relative | MoveType::Force);
		OnUpdateHitbox();

		Recti levelBounds = _levelHandler->GetLevelBounds();
		TileCollisionParams params = { TileDestructType::None, true };
		while (_pos.Y < levelBounds.Y + levelBounds.H) {
			// The row of pixels right below her feet
			float x = (AABBInner.L + AABBInner.R) * 0.5f;
			float y = AABBInner.B + 1.0f;
			if (!_levelHandler->IsPositionEmpty(this, AABBf(x, y, x, y), params)) {
				break;
			}
			MoveInstantly(Vector2f(0.0f, 1.0f), MoveType::Relative | MoveType::Force);
		}
	}

	Player* Eva::FindFrog() const
	{
		Player* closest = nullptr;
		float closestDistance = KissReach * KissReach;
		for (Player* player : _levelHandler->GetPlayers()) {
			if (player->GetPlayerType() != PlayerType::Frog || player->GetHealth() <= 0) {
				continue;
			}
			float distance = (player->GetPos() - Vector2f(_pos.X + KissOffsetX, _pos.Y)).SqrLength();
			if (distance < closestDistance) {
				closest = player;
				closestDistance = distance;
			}
		}
		return closest;
	}

	void Eva::Kiss(Player* player)
	{
		if (!player->HoldAt(_pos + Vector2f(KissOffsetX, KissOffsetY), KissTicks / Player::LegacyFrameRateScale)) {
			return;
		}

		_kissSoundLeft = KissSoundTicks / Player::LegacyFrameRateScale;

		// The player can leave the server or start spectating before the kiss ends
		std::weak_ptr<ActorBase> weakPlayer = player->shared_from_this();
		SetTransition(AnimState::TransitionAttack, false, [this, weakPlayer]() {
			auto kissedActor = weakPlayer.lock();
			auto* kissedPlayer = runtime_cast<Player>(kissedActor.get());
			if (kissedPlayer != nullptr && kissedPlayer->GetPlayerType() == PlayerType::Frog) {
				kissedPlayer->MorphRevert();
			}

			SetTransition(AnimState::TransitionAttackEnd, false);
		});
	}

	void Eva::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Object/Eva"_s);
	}
}