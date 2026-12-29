#include "RemotablePlayer.h"

#if defined(WITH_MULTIPLAYER)

#include "../../Multiplayer/MpLevelHandler.h"

#include "../../../nCine/Base/Clock.h"

namespace Jazz2::Actors::Multiplayer
{
	RemotablePlayer::RemotablePlayer(std::shared_ptr<PeerDescriptor> peerDesc)
		: ChangingWeaponFromServer(false), TakingDamageFromServer(false), RespawnPending(false), RespawnReloadsLevel(false), _warpPending(false)
	{
		_peerDesc = Death::move(peerDesc);
		_peerDesc->Player = this;
	}

	Task<bool> RemotablePlayer::OnActivatedAsync(const ActorActivationDetails& details)
	{
		// Go through MpPlayer so any carried-over progression (set on the local peer descriptor from the
		// CreateControllablePlayer packet) is applied after the base reset. Clear the flag afterwards so a
		// later in-level respawn doesn't re-apply the stale carryover.
		bool success = async_await MpPlayer::OnActivatedAsync(details);
		if (_peerDesc != nullptr) {
			_peerDesc->HasCarryOver = false;
		}
		async_return success;
	}

	bool RemotablePlayer::OnPerish(ActorBase* collider)
	{
		return Player::OnPerish(collider);
	}

	void RemotablePlayer::OnUpdate(float timeMult)
	{
		// Resolve standing on another player before the base update, so jump input sees CanJump() == true
		UpdatePlayerStacking(timeMult, /*snap:*/ true);

		Player::OnUpdate(timeMult);

		if (_levelExiting != LevelExitingState::None) {
			OnLevelChanging(nullptr, ExitType::None);
		}
	}

	void RemotablePlayer::OnWaterSplash(Vector2f pos, bool inwards)
	{
		// Already created and broadcasted by the server
	}

	bool RemotablePlayer::FireCurrentWeapon(WeaponType weaponType)
	{
		// The bullets of a script are fired here as in JJ2+, see MpLevelHandler::HandleScriptedFire()
		if (!IsFiringShield(weaponType) && static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->IsScriptedWeapon(weaponType)) {
			return Player::FireCurrentWeapon(weaponType);
		}

		if (_weaponCooldown > 0.0f) {
			return IsFiredInShootingPose(weaponType);
		}

		// The server fires the shots, only their pace is kept here, the shooting animation and the rumble go by it
		const WeaponDefinition& definition = _levelHandler->GetWeaponDefinition(weaponType);
		std::int32_t fastFire = (_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] >> 1);
		if (IsFiringShield(weaponType)) {
			_weaponCooldown = ShieldFireInterval;
		} else if (_inWater && definition.Options.ReplacedByBubbles) {
			_weaponCooldown = 30.0f;
		} else if (definition.Kind == WeaponKind::Custom) {
			if (definition.Options.Style == WeaponStyle::Missile && !TryUseMissilePress()) {
				return false;
			}
			_weaponCooldown = GetCustomFireIntervalFrames(definition);
		} else {
			switch (weaponType) {
				case WeaponType::Seeker:
				case WeaponType::RF:
				case WeaponType::TNT:
					// One shot per press
					if (!TryUseMissilePress()) {
						return false;
					}
					break;
				case WeaponType::Toaster: _weaponCooldown = ToasterBaseIntervalTicks / LegacyFrameRateScale; break;
				case WeaponType::Thunderbolt: _weaponCooldown = 12.0f - (_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] * 0.1f); break;
				default: _weaponCooldown = GetFireIntervalFrames(fastFire); break;
			}
		}
		OnWeaponFired(weaponType);
		return IsFiredInShootingPose(weaponType);
	}

	void RemotablePlayer::SetCurrentWeapon(WeaponType weaponType, SetCurrentWeaponReason reason)
	{
		if (_currentWeapon == weaponType) {
			return;
		}

		Player::SetCurrentWeapon(weaponType, reason);

		if (!ChangingWeaponFromServer) {
			static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerWeaponChanged(this, reason);
		}
	}

	void RemotablePlayer::WarpIn(ExitType exitType)
	{
		if (exitType != (ExitType)0xFF) {
			OnLevelChanging(this, exitType);
			return;
		}
		// The warp out would show a spectator, it's moved without it
		if (_playerType == PlayerType::Spectate) {
			return;
		}

		EndHold();
		EndDamagingMove();
		SetState(ActorState::IsInvulnerable, true);
		SetState(ActorState::ApplyGravitation, false);

		SetAnimation(_currentAnimation->State & ~(AnimState::Uppercut | AnimState::Buttstomp));

		_speed.X = 0.0f;
		_speed.Y = 0.0f;
		_externalForce.X = 0.0f;
		_externalForce.Y = 0.0f;
		_internalForceY = 0.0f;
		_fireFramesLeft = 0.0f;
		_copterFramesLeft = 0.0f;
		_pushFramesLeft = 0.0f;
		_warpPending = true;

		// For warping from the water
		_renderer.SetRotation(0.0f);

		PlayPlayerSfx("WarpIn"_s);

		SetPlayerTransition(_isFreefall ? AnimState::TransitionWarpInFreefall : AnimState::TransitionWarpIn, false, true, SpecialMoveType::None, [this]() {
			if (_warpPending) {
				_renderer.SetDrawEnabled(false);
			}
		});
	}

	void RemotablePlayer::MoveRemotely(Vector2f pos, Vector2f speed, Vector2f externalForce)
	{
		// Somebody who bumps into a held player doesn't free it, only a move elsewhere does
		constexpr float MaxBumpDistance = 32.0f;
		if ((pos - _holdPos).Length() > MaxBumpDistance) {
			EndHold();
		}

		Vector2f posPrev = _pos;
		MoveInstantly(pos, MoveType::Absolute | MoveType::Force);
		_speed = speed;
		_externalForce = externalForce;

		if (_warpPending) {
			_warpPending = false;
			_trailLastPos = _pos;
			PlayPlayerSfx("WarpOut"_s);

			_levelHandler->HandlePlayerWarped(this, posPrev, WarpFlags::Default);

			_renderer.SetDrawEnabled(true);
			_isFreefall |= CanFreefall();
			SetPlayerTransition(_isFreefall ? AnimState::TransitionWarpOutFreefall : AnimState::TransitionWarpOut, false, true, SpecialMoveType::None, [this]() {
				SetState(ActorState::IsInvulnerable, false);
				SetState(ActorState::ApplyGravitation, true);
				_controllable = true;
			});
		} else {
			_levelHandler->HandlePlayerWarped(this, posPrev, WarpFlags::Fast);
		}
	}

	bool RemotablePlayer::Respawn(Vector2f pos)
	{
		bool success = MpPlayer::Respawn(pos);
		if (!success && _health > 0 && (_currentTransition == nullptr || _currentTransition->State != AnimState::TransitionDeath)) {
			// The other players brought it back already, so it's only moved
			MoveInstantly(pos, MoveType::Absolute | MoveType::Force);
			return true;
		}
		if (!success) {
			// Player didn't have enough time to die completely, respawn it when HandlePlayerDied() will be called
			RespawnPos = pos;
			RespawnPending = true;
			return false;
		}

		return true;
	}

	bool RemotablePlayer::TakeDamage(std::int32_t amount, float pushForce, bool ignoreInvulnerable)
	{
		// The server sees the same spikes and pits, a player who died only here would never be respawned
		return (TakingDamageFromServer && MpPlayer::TakeDamage(amount, pushForce, ignoreInvulnerable));
	}
}

#endif