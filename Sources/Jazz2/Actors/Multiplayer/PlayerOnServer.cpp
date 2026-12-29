#include "PlayerOnServer.h"

#if defined(WITH_MULTIPLAYER)

#include "../Weapons/ShieldLaserShot.h"
#include "../Weapons/ShotBase.h"
#include "../../Multiplayer/MpLevelHandler.h"
#include "../../../nCine/Base/FrameTimer.h"

namespace Jazz2::Actors::Multiplayer
{
	PlayerOnServer::PlayerOnServer()
		: _lastAttackerTimeout(0.0f), _canTakeDamage(true), _untouchableTime(0.0f), _justWarped(false), _bumpCooldown(0.0f), _bumpInitialized(false),
			_sugarRushLastSent(false), _spriteModeLastSent(-1), _gemsLostOnHit(3), _respawnHealth(0)
	{
	}

	void PlayerOnServer::OnUpdate(float timeMult)
	{
		MpPlayer::OnUpdate(timeMult);

		// Enable player-vs-player collision dispatch once. Activation sets actor state asynchronously and
		// never touches CollideWithOtherActors, so it is safe to enable it here; the base warp logic may
		// still toggle it during transitions, which is intentional.
		if (!_bumpInitialized) {
			_bumpInitialized = true;
			// One that was resumed dead gets it once it respawns
			if (_playerType != PlayerType::Spectate && _health > 0) {
				SetState(ActorState::CollideWithOtherActors, true);
			}
		}

		if (_bumpCooldown > 0.0f) {
			_bumpCooldown -= timeMult;
		}

		if (_lastAttackerTimeout > 0.0f) {
			_lastAttackerTimeout -= timeMult;
			if (_lastAttackerTimeout <= 0.0f) {
				_lastAttacker = nullptr;
			}
		}

		// The owning client acknowledges a respawn once it finishes it too, but it can't stay untouchable by not doing so
		constexpr float MaxUntouchableTime = 5.0f * FrameTimer::FramesPerSecond;
		if DEATH_LIKELY(_canTakeDamage) {
			_untouchableTime = 0.0f;
		} else if (_health > 0) {
			_untouchableTime += timeMult;
			if (_untouchableTime >= MaxUntouchableTime) {
				_canTakeDamage = true;
			}
		}

		if (_respawnHealth > 0 && _health > 0) {
			_health = _respawnHealth;
			_respawnHealth = 0;
		}

		// Food is collected server-side, so the owning client would never learn that its player entered sugar rush -
		// it wouldn't turn white, play the music, spawn the star trail or predict breaking objects - and the other
		// peers, which see only the white renderer in the actor updates, wouldn't spawn the star trail either. Push
		// the state on every transition, including the end (which can come early, e.g. when a boss is activated), so
		// the renderer also reliably switches back to normal. Here rather than in RemotePlayerOnServer, so a sugar
		// rush of the host's own player (LocalPlayerOnServer) is shown to the other peers too.
		bool sugarRush = (_sugarRushLeft > 0.0f);
		if (sugarRush != _sugarRushLastSent) {
			_sugarRushLastSent = sugarRush;
			static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetSugarRush(this, sugarRush ? _sugarRushLeft : 0.0f);
		}
	}

	bool PlayerOnServer::OnHandleCollision(ActorBase* other)
	{
		// Players physically bump each other, see MpLevelHandler::CanPlayersPush(). Attacking players deal damage instead
		// (handled below), so they don't bump. Separation runs every overlapping frame so players can't
		// pass through each other; only the network resync is throttled (see _bumpCooldown).
		auto* mpHandler = static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler);
		if (auto* anotherPlayer = runtime_cast<PlayerOnServer>(other)) {
			if (_health > 0 && anotherPlayer->_health > 0 && !IsAttacking() && !anotherPlayer->IsAttacking() &&
				!IsRammingFrozen(anotherPlayer) && !anotherPlayer->IsRammingFrozen(this) && mpHandler->CanPlayersPush(this, anotherPlayer)) {
				// Shared separation/impulse physics (see Player::ApplyPlayerBump). When stacking is enabled, vertical
				// overlap is left to the local stacking resolver, so the server must NOT bump them apart or resync it.
				if (ApplyPlayerBump(*anotherPlayer, mpHandler->IsPlayerStackingEnabled())) {
					// Server is authoritative: resync the post-bump position/velocity to the owning clients so they
					// don't overwrite it with their own (stale) state. Throttled so sustained contact doesn't spam.
					if (_bumpCooldown <= 0.0f) {
						_bumpCooldown = BumpSyncIntervalFrames;
						anotherPlayer->_bumpCooldown = BumpSyncIntervalFrames;
						mpHandler->HandlePlayerBumped(this);
						mpHandler->HandlePlayerBumped(anotherPlayer);
					}
				}
			}
		}

		// TODO: Check player special move here
		if (auto* weaponOwner = MpLevelHandler::GetWeaponOwner(other)) {
			auto* otherPlayerOnServer = static_cast<PlayerOnServer*>(weaponOwner);
			if (_health > 0 && mpHandler->CanPlayerDamagePlayer(this, otherPlayerOnServer)) {
				bool otherIsPlayer = false;
				// Running fast into a frozen player hurts it like an attack does (see Player::FrozenRamSpeed)
				bool rammedFrozen = false;
				if (auto* anotherPlayer = runtime_cast<PlayerOnServer>(other)) {
					bool isAttacking = (IsAttacking() || IsRammingFrozen(anotherPlayer));
					rammedFrozen = (!anotherPlayer->IsAttacking() && anotherPlayer->IsRammingFrozen(this));
					if (!isAttacking && !anotherPlayer->IsAttacking() && !rammedFrozen) {
						return true;
					}
					if (isAttacking) {
						return false;
					}
					otherIsPlayer = true;
				}
				// A blinking player (protected or just hurt) neither hurts others nor is hit, shots fly through
				if (IsBlinking() || otherPlayerOnServer->IsBlinking()) {
					return true;
				}

				_lastAttacker = otherPlayerOnServer->shared_from_this();
				_lastAttackerTimeout = 300.0f;

				if (rammedFrozen) {
					// As off a frozen enemy: the ice breaks, and the rammer bounces back at half its speed. Thawed first,
					// so the hurt below still takes the controls away.
					Freeze(0.0f);
					auto* rammer = static_cast<PlayerOnServer*>(other);
					rammer->_speed.X *= -0.5f;
					rammer->_speed.Y = FrozenRamBounceSpeedY;
					rammer->SetState(ActorState::CanJump, false);
					mpHandler->HandlePlayerBumped(rammer);
				}

				auto* shot = runtime_cast<Weapons::ShotBase>(other);
				bool breaksOther = !otherIsPlayer;
				// As measured in JJ2+, a shield doesn't stop the ice, any other hit is taken by it (see Player::TakeDamage())
				if (shot != nullptr && shot->GetFrozenDuration() > 0.0f) {
					Freeze(3.0f * FrameTimer::FramesPerSecond);
				} else {
					if (shot != nullptr) {
						const WeaponOptions& options = _levelHandler->GetWeaponDefinition(shot->GetSourceWeapon()).Options;
						_gemsLostOnHit = (shot->IsUpgraded() ? options.GemsLostPowerup : options.GemsLost);
						// The blast of a rocket throws the player before the hit protects it, unless a shield takes the hit, as in the original
						if (_activeShieldTime <= 0.0f || _spawnedBird != nullptr) {
							shot->DecreaseHealth(INT32_MAX);
							breaksOther = false;
						}
					}
					// As measured in JJ2+, a powered-up shot and a direct attack hurt by 2, ramming a frozen player doesn't
					bool isStrong = (shot != nullptr ? shot->IsUpgraded() : (otherIsPlayer && !rammedFrozen));
					std::int32_t damage = ((isStrong && mpHandler->GetGameMode() != MpGameMode::Cooperation) || runtime_cast<Weapons::ShieldLaserShot>(shot) != nullptr ? 2 : 1);
					damage = mpHandler->GetPlayerDamage(this, otherPlayerOnServer, damage);
					if (TakeDamage(damage, 4.0f * (_pos.X > other->GetPos().X ? 1.0f : -1.0f))) {
						mpHandler->HandlePlayerHitByPlayer(this, otherPlayerOnServer);
					}
					_gemsLostOnHit = 3;
				}
				if (breaksOther) {
					other->DecreaseHealth(INT32_MAX);
				}
				return true;
			}
		}

		// The base class would bump them apart in a local session whatever the mode says
		if (auto* anotherPlayer = runtime_cast<PlayerOnServer>(other)) {
			if (!mpHandler->CanPlayersPush(this, anotherPlayer)) {
				return false;
			}
		}

		return Player::OnHandleCollision(other);
	}

	bool PlayerOnServer::CanCauseDamage(ActorBase* collider)
	{
		if (_canTakeDamage && _health > 0) {
			if (auto* weaponOwner = MpLevelHandler::GetWeaponOwner(collider)) {
				return static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->CanPlayerDamagePlayer(this, static_cast<PlayerOnServer*>(weaponOwner));
			}
		}

		return false;
	}

	bool PlayerOnServer::TakeDamage(std::int32_t amount, float pushForce, bool ignoreInvulnerable)
	{
		// A pit nobody caused, the game mode may keep the player alive
		if (_inDeathEvent && _canTakeDamage && _health > 0 && _lastAttacker == nullptr &&
			static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerHazardDeath(this)) {
			return false;
		}

		if (!_canTakeDamage || !MpPlayer::TakeDamage(amount, pushForce, ignoreInvulnerable)) {
			return false;
		}

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerTakeDamage(this, amount, pushForce);

		return true;
	}

	bool PlayerOnServer::AddLives(std::int32_t count)
	{
		// Lives are limited only in local cooperation, the other local modes start with infinite ones
		return (_levelHandler->IsLocalSession() && MpPlayer::AddLives(count));
	}

	bool PlayerOnServer::MorphTo(PlayerType type)
	{
		if (!MpPlayer::MorphTo(type)) {
			return false;
		}

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerMorphTo(this, type);

		return true;
	}

	bool PlayerOnServer::MorphToInstantly(PlayerType type)
	{
		if (!MpPlayer::MorphToInstantly(type)) {
			return false;
		}

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerMorphTo(this, type);

		return true;
	}

	bool PlayerOnServer::Respawn(Vector2f pos)
	{
		if (!MpPlayer::Respawn(pos)) {
			return false;
		}

		// A respawn is a teleport, so the peers must not interpolate the player's position across it
		_justWarped = true;
		return true;
	}

	bool PlayerOnServer::SetModifier(Modifier modifier, const std::shared_ptr<ActorBase>& decor)
	{
		if (!MpPlayer::SetModifier(modifier, decor)) {
			return false;
		}

		// The owning client simulates the modifier itself, and every other peer has to attach the decoration (the
		// lizard copter) to its view of this player. Handled here rather than in RemotePlayerOnServer, so a ride of
		// the host's own player (LocalPlayerOnServer) is shown to the other peers too.
		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetModifier(this, modifier, decor);

		return true;
	}

	bool PlayerOnServer::SetShield(ShieldType shieldType, float timeLeft)
	{
		if (!MpPlayer::SetShield(shieldType, timeLeft)) {
			return false;
		}

		// Notify clients so every peer renders the shield decoration, not just the owning player (the server is
		// authoritative for shields). Handled here rather than in RemotePlayerOnServer so the host's own player
		// (LocalPlayerOnServer) is synchronized too.
		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetShield(this, shieldType, timeLeft);

		return true;
	}

	bool PlayerOnServer::IncreaseShieldTime(float timeLeft)
	{
		if (!MpPlayer::IncreaseShieldTime(timeLeft)) {
			return false;
		}

		static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetShield(this, _activeShield, _activeShieldTime);

		return true;
	}

	void PlayerOnServer::DecreaseShieldTime(float time)
	{
		float prevTime = _activeShieldTime;
		MpPlayer::DecreaseShieldTime(time);

		// Resync only when a hit actually chipped the shield, so clients/other peers stay in step with the
		// authoritative remaining time (natural per-frame decay is not sent - both sides decay locally)
		if (_activeShieldTime != prevTime) {
			static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->HandlePlayerSetShield(this, _activeShield, _activeShieldTime);
		}
	}

	std::int32_t PlayerOnServer::GetHealthLimit() const
	{
		return std::max<std::int32_t>(_maxHealth, static_cast<Jazz2::Multiplayer::MpLevelHandler*>(_levelHandler)->GetDefaultPlayerHealth());
	}

	bool PlayerOnServer::IsAttacking() const
	{
		// The same moves break objects, none of them in its wind-up
		return CanBreakSolidObjects();
	}
}

#endif