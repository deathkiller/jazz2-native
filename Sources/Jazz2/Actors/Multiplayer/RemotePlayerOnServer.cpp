#include "RemotePlayerOnServer.h"

#if defined(WITH_MULTIPLAYER)

#include "../Weapons/ShotBase.h"
#include "../../PreferencesCache.h"
#include "../../Tiles/TileMap.h"
#include "../../Multiplayer/MpLevelHandler.h"

namespace Jazz2::Actors::Multiplayer
{
	RemotePlayerOnServer::RemotePlayerOnServer(std::shared_ptr<PeerDescriptor> peerDesc)
		: Flags(PlayerFlags::None), PressedKeys(0),
			PressedKeysLast(0), ReceivedKeys(0), LimitedViewLeft(0), LimitedViewWidth(0), _gravityFlipRequested(false)
	{
		_peerDesc = Death::move(peerDesc);
		_peerDesc->Player = this;
		// Use the peer's chosen fur color (the base Player ctor defaulted it to the local/host PreferencesCache value)
		_furColor = _peerDesc->FurColor;
	}

	Task<bool> RemotePlayerOnServer::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_stateBuffer.Reset(Vector2f(details.Pos.X, details.Pos.Y), StateInterpolationBuffer::Now());
		// Seed the interpolated display position too, so a hitch before the first OnUpdate interpolation doesn't
		// render the player at the level origin (0, 0)
		_displayPos = Vector2f(details.Pos.X, details.Pos.Y);

		async_return async_await PlayerOnServer::OnActivatedAsync(details);
	}

	void RemotePlayerOnServer::OnUpdate(float timeMult)
	{
		if DEATH_UNLIKELY(GetState(ActorState::IsDestroyed)) {
			// It left in this frame and is out of the level, the bounds would put it in a corner of it, on the events there
			return;
		}

		_displayPos = GetDisplayPosAt(StateInterpolationBuffer::Now());

		// Ground this server-side shadow on the player it stands on (if any) so it doesn't apply gravity and play a
		// falling animation - its position comes from the owning client, so don't reposition it (snap = false).
		UpdatePlayerStacking(timeMult, /*snap:*/ false);

		PlayerOnServer::OnUpdate(timeMult);

		// The base glued the decoration (the lizard copter) to the simulated position, but this player is drawn at the
		// interpolated one, which trails it by the interpolation delay
		if (_activeModifierDecor != nullptr) {
			_activeModifierDecor->MoveInstantly(_displayPos, MoveType::Absolute | MoveType::Force);
			_activeModifierDecor->UpdateRendererPosition();
		}

		// The owning client predicts this player locally and can't tell when another player stands on it, so push the
		// server-authoritative "being stood on" state to it (only on change) to drive its cosmetic lift animation.
		if (_beingStoodOn != _beingStoodOnLastSent) {
			_beingStoodOnLastSent = _beingStoodOn;
			static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetBeingStoodOn(this, _beingStoodOn);
		}
	}

	void RemotePlayerOnServer::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		std::size_t first = lights.size();
		PlayerOnServer::OnEmitLights(lights);
		// Around where the player is drawn
		Vector2f offset = GetDrawnPosOffset();
		for (std::size_t i = first; i < lights.size(); i++) {
			lights[i].Pos += offset;
		}
	}

	void RemotePlayerOnServer::SetGravityFlipped(bool value)
	{
		if (IsGravityFlipped() == value) {
			return;
		}

		PlayerOnServer::SetGravityFlipped(value);

		// The owning client simulates its own movement, so it has to flip as well
		_gravityFlipRequested = true;
		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetGravityFlipped(this, value);
	}

	bool RemotePlayerOnServer::IsContinuousJumpAllowed() const
	{
		return (Flags & PlayerFlags::EnableContinuousJump) == PlayerFlags::EnableContinuousJump;
	}

	bool RemotePlayerOnServer::OnHandleCollision(ActorBase* other)
	{
		// TODO: Remove this override
		return PlayerOnServer::OnHandleCollision(other);
	}

	bool RemotePlayerOnServer::OnLevelChanging(Actors::ActorBase* initiator, ExitType exitType)
	{
		LevelExitingState lastState = _levelExiting;
		bool success = PlayerOnServer::OnLevelChanging(initiator, exitType);

		if (lastState == LevelExitingState::None && _health > 0) {
			// Level changing just started, send the request to the player as WarpIn packet
			static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerLevelChanging(this, exitType);
		}

		return success;
	}

	PlayerCarryOver RemotePlayerOnServer::PrepareLevelCarryOver()
	{
		// Skip all remote players
		return PlayerCarryOver{};
	}

	void RemotePlayerOnServer::UpdateRendererPosition()
	{
		// This player is simulated at the position its client reports, but drawn at the interpolated one, so
		// the generic implementation (which uses the simulated position) must not run for it - it would undo
		// the smoothing, both here and when the level re-applies every actor's position at the end of a frame
		Vector2f pos = _displayPos;
		if (!PreferencesCache::UnalignedViewport) {
			// As the view that can follow it, it would shake by a pixel otherwise
			pos = Vector2f(floorFast(pos.X), floorFast(pos.Y));
		}
		_renderer.SetPosition(pos);
	}

	Vector2f RemotePlayerOnServer::GetDisplayPosAt(std::int64_t now) const
	{
		Vector2f pos;
		_stateBuffer.Sample(now - StateInterpolationBuffer::ServerDelay, pos);
		return pos;
	}

	void RemotePlayerOnServer::ResetDisplayPos()
	{
		_stateBuffer.Reset(_pos, StateInterpolationBuffer::Now());
		_displayPos = _pos;
	}

	void RemotePlayerOnServer::SyncWithServer(Vector2f pos, Vector2f speed, PlayerFlags flags, std::int64_t clientTime)
	{
		std::int64_t sentTime = _clientClock.ToLocal(clientTime, StateInterpolationBuffer::Now());
		Flags = flags;

		if (_playerType == PlayerType::Spectate) {
			// It has no health either, but what it's sent goes by where it is
			_pos = pos;
			ResetPathTracking();
			return;
		}
		if (_health <= 0) {
			// Don't sync dead players to avoid cheating
			return;
		}
		if (_holdTimeLeft > 0.0f) {
			// The client may not know that it's held yet
			pos = _holdPos;
			speed = Vector2f::Zero;
		}

		// Not the virtual one, the client's own change isn't sent back to it
		bool gravityFlipped = (flags & PlayerFlags::GravityFlipped) == PlayerFlags::GravityFlipped;
		if (_gravityFlipRequested) {
			_gravityFlipRequested = (gravityFlipped != IsGravityFlipped());
		} else {
			PlayerOnServer::SetGravityFlipped(gravityFlipped);
		}

		// Visibility is not synced from the client, because it should be already almost in sync on the server
		//_renderer.setDrawEnabled((flags & PlayerFlags::IsVisible) == PlayerFlags::IsVisible);
		SetFacingLeft((flags & PlayerFlags::IsFacingLeft) == PlayerFlags::IsFacingLeft);
		_isActivelyPushing = (flags & PlayerFlags::IsActivelyPushing) == PlayerFlags::IsActivelyPushing;

		// Also while it's hidden, it blinks when it can't be hurt, and warps are handled by ForceResyncWithServer()
		_stateBuffer.Push(pos, sentTime, !_stateBuffer.IsTeleport(pos));

		// TODO: Set actual pos and speed to the newest value
		_pos = pos;
		_speed = speed;
		RestoreRoundedFooting();
		// The position comes from the owning client, it's not a path this player walked here on the server
		ResetPathTracking();
	}

	void RemotePlayerOnServer::RestoreRoundedFooting()
	{
		// Positions are sent rounded to 1/512 px, a player who stands at the edge of a row of pixels would lose the ground by that
		constexpr float MaxRounding = 1.0f / 256.0f;

		if (_speed.Y != 0.0f || !GetState(ActorState::ApplyGravitation)) {
			return;
		}
		OnUpdateHitbox();
		auto isStanding = [this](float reach) {
			AABBf feet = AABBInner;
			if (IsGravityFlipped()) {
				feet.B = feet.T;
				feet.T -= CollisionCheckStep + reach;
			} else {
				feet.T = feet.B;
				feet.B += CollisionCheckStep + reach;
			}
			Tiles::TileCollisionParams params = { Tiles::TileDestructType::None, true };
			return !_levelHandler->IsPositionEmpty(this, feet, params);
		};
		if (!isStanding(0.0f) && isStanding(MaxRounding)) {
			_pos.Y += (IsGravityFlipped() ? -MaxRounding : MaxRounding);
			OnUpdateHitbox();
		}
	}

	void RemotePlayerOnServer::ForceResyncWithServer(Vector2f pos, Vector2f speed)
	{
		_pos = pos;
		_speed = speed;
		RestoreRoundedFooting();
		ResetPathTracking();

		_stateBuffer.Reset(pos, StateInterpolationBuffer::Now());
	}

	void RemotePlayerOnServer::OnPushSolidObject(float timeMult, float pushSpeedX)
	{
		if (!static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerPush(this, pushSpeedX)) {
			return;
		}

		PlayerOnServer::OnPushSolidObject(timeMult, pushSpeedX);
	}

	void RemotePlayerOnServer::OnHitSpring(Vector2f pos, Vector2f force, bool keepSpeedX, bool keepSpeedY, bool& removeSpecialMove)
	{
		if (!static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSpring(this, pos, force, keepSpeedX, keepSpeedY)) {
			return;
		}

		PlayerOnServer::OnHitSpring(pos, force, keepSpeedX, keepSpeedY, removeSpecialMove);
	}

	void RemotePlayerOnServer::WarpToPosition(Vector2f pos, WarpFlags flags)
	{
		PlayerOnServer::WarpToPosition(pos, flags);

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerBeforeWarp(this, pos, flags);
	}

	void RemotePlayerOnServer::EnableFlyCheat(bool active)
	{
		PlayerOnServer::EnableFlyCheat(active);

		// The owning client simulates its own movement, so it needs to know about the flight cheat as well -
		// otherwise the copter would run out after a few seconds there
		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetFlyCheat(this, active);
	}

	bool RemotePlayerOnServer::Freeze(float timeLeft)
	{
		if (!PlayerOnServer::Freeze(timeLeft)) {
			return false;
		}

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerFreeze(this, timeLeft);

		return true;
	}

	bool RemotePlayerOnServer::HoldAt(Vector2f pos, float time)
	{
		if (!PlayerOnServer::HoldAt(pos, time)) {
			return false;
		}

		// The owning client simulates its own movement, so it would go on moving
		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerHold(this, pos, time);

		return true;
	}

	void RemotePlayerOnServer::SetInvulnerability(float timeLeft, InvulnerableType type)
	{
		PlayerOnServer::SetInvulnerability(timeLeft, type);

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetInvulnerability(this, timeLeft, type);
	}

	void RemotePlayerOnServer::AddScore(std::int32_t amount)
	{
		PlayerOnServer::AddScore(amount);

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetScore(this, _score);
	}

	bool RemotePlayerOnServer::AddHealth(std::int32_t amount)
	{
		if (!PlayerOnServer::AddHealth(amount)) {
			return false;
		}

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetHealth(this, _health);

		return true;
	}

	bool RemotePlayerOnServer::AddLives(std::int32_t count)
	{
		if (!PlayerOnServer::AddLives(count)) {
			return false;
		}

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetLives(this, _lives);

		return true;
	}

	bool RemotePlayerOnServer::AddAmmo(WeaponType weaponType, std::int16_t count)
	{
		if (!PlayerOnServer::AddAmmo(weaponType, count)) {
			return false;
		}

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerRefreshAmmo(this, weaponType);

		return true;
	}

	void RemotePlayerOnServer::AddWeaponUpgrade(WeaponType weaponType, std::uint8_t upgrade)
	{
		PlayerOnServer::AddWeaponUpgrade(weaponType, upgrade);

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerRefreshWeaponUpgrades(this, weaponType);
	}

	bool RemotePlayerOnServer::SetDizzy(float timeLeft)
	{
		bool success = PlayerOnServer::SetDizzy(timeLeft);

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetDizzy(this, timeLeft);

		return success;
	}

	bool RemotePlayerOnServer::FireCurrentWeapon(WeaponType weaponType)
	{
		// The client fires the bullets of a script and tells the server, which spends the ammo then (see MpLevelHandler::HandleScriptedFire())
		if (!IsFiringShield(weaponType) && static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->IsScriptedWeapon(weaponType)) {
			return true;
		}

		std::uint16_t prevAmmo = _inventory.WeaponAmmo[(std::int32_t)weaponType];
		bool success = PlayerOnServer::FireCurrentWeapon(weaponType);

		if (prevAmmo != _inventory.WeaponAmmo[(std::int32_t)weaponType]) {
			static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerRefreshAmmo(this, weaponType);
		}

		return success;
	}

	void RemotePlayerOnServer::EmitWeaponFlare()
	{
		PlayerOnServer::EmitWeaponFlare();

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerEmitWeaponFlare(this);
	}

	void RemotePlayerOnServer::SetCurrentWeapon(WeaponType weaponType, SetCurrentWeaponReason reason)
	{
		PlayerOnServer::SetCurrentWeapon(weaponType, reason);

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerWeaponChanged(this, reason);
	}
}

#endif