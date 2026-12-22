#include "FatChick.h"
#include "../../ILevelHandler.h"
#include "../../Tiles/TileMap.h"
#include "../Explosion.h"
#include "../Player.h"

namespace Jazz2::Actors::Enemies
{
	FatChick::FatChick()
		: _isAttacking(false), _attackCooldown(AttackWaitTicks / TicksPerFrame), _attackTicks(0.0f)
	{
	}

	void FatChick::Preload(const ActorActivationDetails& details)
	{
		PreloadMetadataAsync("Enemy/FatChick"_s);
	}

	Task<bool> FatChick::OnActivatedAsync(const ActorActivationDetails& details)
	{
		SetHealthByDifficulty(3);
		_scoreValue = 200;

		async_await RequestMetadataAsync("Enemy/FatChick"_s);
		// It always sets off to the right
		SetFacingLeft(false);
		SetAnimation(AnimState::Walk);

		_speed.X = DefaultSpeed;

		PlaceOnGround();

		async_return true;
	}

	void FatChick::OnUpdate(float timeMult)
	{
		EnemyBase::OnUpdate(timeMult);

		if (_frozenTimeLeft > 0.0f) {
			return;
		}

		Vector2f targetPos;
		// The original turns toward a close player only above Easy
		if (!_isAttacking && _levelHandler->GetDifficulty() != GameDifficulty::Easy && FindNearestPlayer(TurnDistance, targetPos) &&
			std::abs(_pos.X - targetPos.X) > TurnDeadZone && IsFacingLeft() != (_pos.X > targetPos.X)) {
			SetFacingLeft(_pos.X > targetPos.X);
			_speed.X = (IsFacingLeft() ? -1.0f : 1.0f) * DefaultSpeed;
		}

		if (!_isAttacking && GetState(ActorState::CanJump) && TurnAroundIfBlocked(timeMult)) {
			_speed.X = (IsFacingLeft() ? -1.0f : 1.0f) * DefaultSpeed;
		}

		if (_isAttacking) {
			// Measured in JJ2+: its belly hits the player it attacks also without a touch
			_attackTicks += timeMult * TicksPerFrame;
			if (_attackTicks >= BumpStartTicks && _attackTicks < BumpEndTicks) {
				auto* player = runtime_cast<Player>(_attackTarget.lock().get());
				if (player != nullptr && (player->GetPos().X < _pos.X) == IsFacingLeft() &&
					(player->TakeDamage(1) || player->IsBlinking()) && player->GetHealth() > 0) {
					player->ThrowAway(Vector2f(IsFacingLeft() ? -BumpSpeedX : BumpSpeedX, -BumpSpeedY), BumpControlLossTime);
				}
			}
		} else {
			if (_attackCooldown > 0.0f) {
				_attackCooldown -= timeMult;
			} else {
				Player* target = EnemyBase::FindNearestPlayer(AttackDistance * AttackDistance);
				if (target != nullptr && IsFacingLeft() == (target->GetPos().X < _pos.X)) {
					Attack(target);
				}
			}
		}
	}

	bool FatChick::FindNearestPlayer(float maxDistance, Vector2f& targetPos) const
	{
		Player* player = EnemyBase::FindNearestPlayer(maxDistance * maxDistance);
		if (player != nullptr) {
			targetPos = player->GetPos();
		}
		return (player != nullptr);
	}

	void FatChick::OnPersistState(ActorStateArchive& ar)
	{
		EnemyBase::OnPersistState(ar);

		ar.Bool(_isAttacking);

		if (ar.IsLoading() && _isAttacking) {
			// The attack transition was interrupted, finish it as its callback would
			_speed.X = (IsFacingLeft() ? -1.0f : 1.0f) * DefaultSpeed;
			_isAttacking = false;
		}
	}

	void FatChick::OnUpdateHitbox()
	{
		UpdateHitbox(20, 24);
	}

	bool FatChick::OnPerish(ActorBase* collider)
	{
		CreateParticleDebrisOnPerish(collider);
		_levelHandler->PlayCommonSfx("Splat"_s, Vector3f(_pos.X, _pos.Y, 0.0f));

		TryGenerateRandomDrop(collider);

		return EnemyBase::OnPerish(collider);
	}

	void FatChick::Attack(Player* target)
	{
		// TODO: Play sound in the middle of transition
		PlaySfx("Attack"_s, 0.8f, 0.6f);

		SetTransition(AnimState::TransitionAttack, false, [this]() {
			_speed.X = (IsFacingLeft() ? -1.0f : 1.0f) * DefaultSpeed;
			_isAttacking = false;
			_attackCooldown = AttackWaitTicks / TicksPerFrame;
		});
		SetAnimationTicks(AttackTicks);
		_speed.X = 0.0f;
		_isAttacking = true;
		_attackTicks = 0.0f;
		_attackTarget = target->shared_from_this();
	}
}