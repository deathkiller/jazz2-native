#include "Player.h"
#include "../ContentResolver.h"
#include "../ILevelHandler.h"
#include "../Events/EventMap.h"
#include "../Tiles/TileMap.h"
#include "../PreferencesCache.h"
#include "../Effects/EffectSystem.h"
#include "SolidObjectBase.h"
#include "Explosion.h"
#include "PlayerCorpse.h"
#include "Environment/Bird.h"
#include "Environment/BonusWarp.h"
#include "Environment/Cheshire.h"
#include "Environment/Copter.h"
#include "Environment/Spring.h"
#include "Environment/SwingingVine.h"
#include "Enemies/EnemyBase.h"
#include "Enemies/TurtleShell.h"

#include "Weapons/BlasterShot.h"
#include "Weapons/BouncerShot.h"
#include "Weapons/CustomShot.h"
#include "Weapons/ElectroShot.h"
#include "Weapons/FreezerShot.h"
#include "Weapons/PepperShot.h"
#include "Weapons/RFShot.h"
#include "Weapons/SeekerShot.h"
#include "Weapons/ShieldFireShot.h"
#include "Weapons/ShieldLaserShot.h"
#include "Weapons/ShieldLightningShot.h"
#include "Weapons/ShieldWaterShot.h"
#include "Weapons/ToasterShot.h"
#include "Weapons/TNT.h"
#include "Weapons/Thunderbolt.h"

#include "../../nCine/tracy.h"
#include "../../nCine/Base/Random.h"
#include "../../nCine/Base/FrameTimer.h"
#include "../../nCine/Graphics/RenderQueue.h"

#include <Containers/GrowableArray.h>
#include <Containers/StringConcatenable.h>

using namespace Jazz2::Tiles;

namespace Jazz2::Actors
{
	// Player-specific animations
	static constexpr AnimState Shield = (AnimState)536870928;
	static constexpr AnimState ShieldFire = (AnimState)536870929;
	static constexpr AnimState ShieldLightning = (AnimState)536870931;
	static constexpr AnimState ShieldWater = (AnimState)536870930;
	static constexpr AnimState SugarRush = (AnimState)536870913;
	static constexpr AnimState WeaponFlare = (AnimState)536870950;
	// The feathers a hurt bird loses
	static constexpr AnimState BirdFeathers = (AnimState)536870960;
	// Perched bird poses and the beak attack; no pose bits may be set in them, or the bird would aim up
	static constexpr AnimState BirdPerch = (AnimState)0x20100000;
	static constexpr AnimState BirdPerchTurnLeft = (AnimState)0x20200000;
	static constexpr AnimState BirdPerchLookLeft = (AnimState)0x20300000;
	static constexpr AnimState BirdPerchTurnLeftBack = (AnimState)0x20400000;
	static constexpr AnimState BirdPerchTurnRight = (AnimState)0x20500000;
	static constexpr AnimState BirdPerchLookRight = (AnimState)0x20600000;
	static constexpr AnimState BirdPerchTurnRightBack = (AnimState)0x20700000;
	static constexpr AnimState BirdPerchWorm = (AnimState)0x20800000;
	static constexpr AnimState BirdCharge = (AnimState)0x20900000;
	// Diagonal beak charge with Up or Down held
	static constexpr AnimState BirdChargeUp = (AnimState)0x20A00000;
	static constexpr AnimState BirdChargeDown = (AnimState)0x20B00000;
	// Bits kept into the next frame; bits 16-19 (Freefall, Lift, Spring, RevUp) are decided fresh every frame
	static constexpr AnimState CompositeAnimMask = (AnimState)0xFFF03F60;
	static constexpr AnimState TransformFrogFromJazz = (AnimState)0x60000000;
	static constexpr AnimState TransformFrogFromSpaz = (AnimState)0x60000001;
	static constexpr AnimState TransformFrogFromLori = (AnimState)0x60000002;

	static inline void CountDown(float& timeLeft, float timeMult)
	{
		if (timeLeft > 0.0f) {
			timeLeft -= timeMult;
		}
	}

	static inline Vector2i GetTileCoords(float x, float y)
	{
		return Vector2i((std::int32_t)x / TileSet::DefaultTileSize, (std::int32_t)y / TileSet::DefaultTileSize);
	}

	// Returns `true` and remembers the tile only when the position is in another tile than `lastTile`
	static inline bool TryEnterTile(Vector2i& lastTile, float x, float y)
	{
		Vector2i tile = GetTileCoords(x, y);
		if (tile == lastTile) {
			return false;
		}
		lastTile = tile;
		return true;
	}

	Player::Player()
		:
		// 0 = original colors, remote players get theirs from the network
		_furColor(PreferencesCache::PlayerFurColors[0]), _exactFireTicks(0), _exactFireCount(-1), _scriptShield(ShieldType::None), _jumpStrength(LegacyJumpSpeed),
		_warpingTo(0), _warpTargetPos(Vector2f::Zero), _warpTargetFlags(WarpFlags::Default), _lastTriggerZoneTile(INT32_MIN, INT32_MIN), _lastSpring(nullptr), _pushObjectHoldTime(0.0f), _pushGapTicks(0.0f), _crouchTime(0.0f), _specialMoveInputLeft(0.0f), _copterJumpTicks(1000.0f), _flyClimbSpeed(-LegacyFlyClimbDelay), _liftJumpLeft(0.0f), _carriedBird(0), _warpTurn(0), _springLaunchSpeed(Vector2f::Zero), _springLaunchCount(0), _tubeWaitLeft(0.0f), _tubeWaitTile(INT32_MIN, INT32_MIN), _timeSinceFire(1000.0f), _cooldownWeapon(WeaponType::Blaster), _toasterStrength(1), _birdPose(0), _birdChargeDirY(0), _blastTick(-1),
		_isActivelyPushing(false), _wasActivelyPushing(false), _wasOnAccBelt(false), _pushContactThisFrame(false),
		_kickPushedThisFrame(false), _kickWasPushing(false), _controllable(true), _controllableExternal(true),
		_wasUpPressed(false), _wasDownPressed(false), _wasJumpPressed(false), _wasFirePressed(false), _isRunPressed(false),
		_runActionSeeded(false), _fireReleasedWhileFrozen(false), _inDeathEvent(false), _revUpSfxActive(false), _isAttachedToPole(false),
		_canPushFurther(false), _isFreefall(false), _inWater(false), _isLifting(false), _isSpring(false), _flyCheatActive(false),
		_inIdleTransition(false), _inLedgeTransition(false), _stopPhaseChanging(false), _inHookIdleFlavor(false),
		_copterCarried(false), _riseOwnedByJump(false), _loriKickShotUsed(false),
		_stackCarrying(false), _beingStoodOn(false), _hPoleCarry(false), _thrownCarry(false), _springCarry(false), _revUpCarry(false),
		_jumpReleased(false), _poleEnteredOnSpring(false), _riseFromFloatUp(false), _inFloatUpArea(false),
		_inGravityFlipArea(false), _inGravityFlipAreaPrev(false), _weaponAllowed(true), _missileFired(false), _birdPerched(false), _birdStanding(false), _birdCharging(false),
		_levelExitSuppressed(false), _lightHiddenByScript(false), _scriptHidesFlare(false), _scriptHidesShield(false),
		_scriptHidesTrail(false), _scriptHidesSugarRush(false), _scriptHidesName(false), _keepsLifeOnDeath(false),
		_canJumpBeforeMove(false), _tubeCurled(false), _stompLandedPending(false), _isStartProtected(false)
	{
	}

	Player::~Player()
	{
		if (_spawnedBird != nullptr) {
			_spawnedBird->FlyAway();
			_spawnedBird = nullptr;
		}
		StopAllActiveSounds();
		ReleasePaletteOffset();
	}

	void Player::StopAllActiveSounds()
	{
#if defined(WITH_AUDIO)
		for (auto* sound : { &_copterSound, &_airboardSound, &_airboardTurnSound, &_revUpSound, &_weaponSound }) {
			if (*sound != nullptr) {
				(*sound)->Stop();
				*sound = nullptr;
			}
		}
#endif
	}

	const Player::CharacterTraits& Player::GetCharacterTraits(PlayerType type)
	{
		static const CharacterTraits Traits[] = {
			{ "Interactive/PlayerJazz"_s, 1.1f, 5 },
			{ "Interactive/PlayerSpaz"_s, 1.6f, 4 },
			{ "Interactive/PlayerLori"_s, 1.3f, 3 },
			{ "Interactive/PlayerFrog"_s, 1.0f, 0 },
			{ "Interactive/PlayerBird"_s, 1.0f, 0 },
			{ "Interactive/PlayerBird2"_s, 1.0f, 0 },
			// Spectate mode and unknown types fall back to Jazz metadata, the player is invisible anyway
			{ "Interactive/PlayerJazz"_s, 1.0f, 0 }
		};

		switch (type) {
			case PlayerType::Jazz: return Traits[0];
			case PlayerType::Spaz: return Traits[1];
			case PlayerType::Lori: return Traits[2];
			case PlayerType::Frog: return Traits[3];
			case PlayerType::Bird: return Traits[4];
			case PlayerType::Bird2: return Traits[5];
			default: return Traits[6];
		}
	}

	std::uint32_t Player::GetEffectiveFurColor() const
	{
		// The bird has no fur ranges to recolor, so it keeps its own colors
		if (IsBird()) {
			return 0;
		}

		// Team modes may force a color even when the player picked none
		return _levelHandler->GetPlayerFurColor(this, _furColor);
	}

	std::int32_t Player::GetPaletteOffset() const
	{
		return _paletteOffset;
	}

	void Player::RefreshColorPalette()
	{
		auto& resolver = ContentResolver::Get();
		if (resolver.IsHeadless()) {
			return;
		}

		std::uint32_t furColor = GetEffectiveFurColor();

		// Recoloring needs indexed sprites; read the flag off the first loaded animation, since some may be deferred
		bool isIndexed = false;
		if (furColor != 0 && _metadata != nullptr) {
			for (const GraphicResource& animation : _metadata->Animations) {
				if (animation.Base != nullptr) {
					isIndexed = ((animation.Base->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed);
					break;
				}
			}
		}
		if (furColor != 0 && !isIndexed) {
			LOGW("Player sprites are not indexed - recoloring disabled");
		}

		// Acquire before releasing, so an unchanged color keeps its slot
		std::int32_t newOffset = (isIndexed ? resolver.AcquirePaletteOffset(furColor, _playerType) : -1);
		if (_paletteOffset >= 0) {
			resolver.ReleasePaletteOffset(_paletteOffset);
		}
		_paletteOffset = newOffset;
		_renderer.SetPalette(_paletteOffset);
	}

	void Player::ReleasePaletteOffset()
	{
		if (_paletteOffset >= 0) {
			ContentResolver::Get().ReleasePaletteOffset(_paletteOffset);
			_paletteOffset = -1;
		}
	}

	Task<bool> Player::OnActivatedAsync(const ActorActivationDetails& details)
	{
		_playerTypeOriginal = (PlayerType)details.Params[0];
		_playerType = _playerTypeOriginal;
		_checkpointPlayerType = _playerTypeOriginal;
		_playerTypeBeforeMorph = _playerTypeOriginal;
		_playerIndex = details.Params[1];
		if (_levelHandler->IsLocalSession() && _playerIndex < PreferencesCache::MaxPlayerFurColors) {
			// Every local player has its own color
			_furColor = PreferencesCache::PlayerFurColors[_playerIndex];
		}
		RefreshCharacterProfile();

		// Load indexed only when recolored, otherwise raw palette indices would be drawn
		bool useIndexed = (GetEffectiveFurColor() != 0);
		// TODO: Spectate mode loads Jazz metadata, but the player is invisible
		async_await RequestMetadataAsync(GetCharacterTraits(_playerType).Metadata, useIndexed);

		if (!SetAnimation(AnimState::Fall) && !SetAnimation(AnimState::Idle)) {
			// Older versions of the game have no Lori, but somebody else can pick her
			LOGW("Cannot play as player type {}, its sprites are not available", (std::int32_t)_playerType);
			_playerType = _playerTypeOriginal = _checkpointPlayerType = _playerTypeBeforeMorph = PlayerType::Jazz;
			RefreshCharacterProfile();
			async_await RequestMetadataAsync(GetCharacterTraits(_playerType).Metadata, GetEffectiveFurColor() != 0);
			SetAnimation(AnimState::Fall);
		}

		RefreshColorPalette();

		std::memset(_inventory.WeaponAmmo, 0, sizeof(_inventory.WeaponAmmo));
		std::memset(_inventoryCheckpoint.WeaponAmmo, 0, sizeof(_inventoryCheckpoint.WeaponAmmo));
		std::memset(_inventory.WeaponUpgrades, 0, sizeof(_inventory.WeaponUpgrades));
		std::memset(_inventoryCheckpoint.WeaponUpgrades, 0, sizeof(_inventoryCheckpoint.WeaponUpgrades));

		ApplyLevelWeaponRules();

		if (_playerType == PlayerType::Spectate) {
			// Spectate mode - no collision, no gravity, invisible
			SetState(ActorState::PreserveOnRollback | ActorState::ExcludeSimilar | ActorState::CollideWithTilesetLegacy, true);
			SetState(ActorState::CollideWithTilesetReduced | ActorState::CollideWithSolidObjects | ActorState::IsSolidObject |
				ActorState::CollideWithOtherActors, false);
			_health = 0;
			_maxHealth = 0;
			_renderer.SetDrawEnabled(false);
			
			// Empty hitbox for spectate mode
			AABB = {};
			AABBInner = {};
		} else {
			SetState(ActorState::PreserveOnRollback | ActorState::CollideWithTilesetReduced | ActorState::CollideWithSolidObjects |
				ActorState::IsSolidObject | ActorState::ExcludeSimilar | ActorState::KeepsMomentumWhenFrozen | ActorState::CollideWithTilesetLegacy, true);

			_health = 5;
			_maxHealth = _health;
		}

		_currentWeapon = WeaponType::Blaster;

		_checkpointPos = Vector2f((float)details.Pos.X, (float)details.Pos.Y);
		_checkpointLight = _levelHandler->GetDefaultAmbientLight();
		_currentAmbientLight = _checkpointLight;
		_trailLastPos = _checkpointPos;

		async_return true;
	}

	bool Player::CanJump() const
	{
		return (GetState(ActorState::CanJump) || _carryingObject != nullptr);
	}

	bool Player::IsOnLegacyOneWayFloor()
	{
		// Measured in the original: crossing a one-way platform with jump held launches a fresh jump.
		// Asked separately because setting CanJump while rising would snap the player onto the platform.
		if (_levelHandler->IsReforged() || _speed.Y >= 0.0f || _suspendType != SuspendType::None ||
			(_state & ActorState::ApplyGravitation) != ActorState::ApplyGravitation) {
			return false;
		}

		// Solid only with Downwards means a one-way; asking once would also catch the floor just left
		if (!HasLegacyFloorBelow()) {
			return false;
		}
		AABBf aabb = ToGravitySpace(AABBInner);
		aabb.T = aabb.B;
		aabb.B += CollisionCheckStep;
		TileCollisionParams passableParams = { TileDestructType::None, false };
		return _levelHandler->IsPositionEmpty(this, ToGravitySpace(aabb), passableParams);
	}

	bool Player::HasLegacyFloorBelow()
	{
		AABBf aabb = ToGravitySpace(AABBInner);
		aabb.T = aabb.B;
		aabb.B += CollisionCheckStep;
		TileCollisionParams params = { TileDestructType::None, true };
		return !_levelHandler->IsPositionEmpty(this, ToGravitySpace(aabb), params);
	}

	bool Player::IsRammingFrozen(const ActorBase* target) const
	{
		return (target->IsFrozen() && std::abs(_speed.X) > FrozenRamSpeed);
	}

	bool Player::CanBreakSolidObjects() const
	{
		if (_sugarRushLeft > 0.0f) {
			return true;
		}

		if (IsButtstompStarting()) {
			return false;
		}

		// A move in its wind-up breaks nothing, so the player doesn't drop through a monitor (matches the original)
		if (_levelHandler->IsReforged()) {
			if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionUppercutA) {
				return false;
			}
		} else {
			if (_currentSpecialMove == SpecialMoveType::Uppercut && _uppercutTimeLeft <= 0.0f) {
				return false;
			}
			if (_currentSpecialMove == SpecialMoveType::Sidekick && _sidekickDistanceLeft <= 0.0f) {
				return false;
			}
		}

		return (_currentSpecialMove != SpecialMoveType::None);
	}

	void Player::BounceOffBrokenObject(bool isContainer)
	{
		// The original protects the player for a while after any attack, also in a special move
		if (CanBreakSolidObjects()) {
			GrantInvulnerability(LegacyAttackBounceProtectTime, InvulnerableType::Transient);
		}

		if (_levelHandler->IsReforged()) {
			return;
		}

		// In the original only a fast buttstomp or a sugar rush counts as an attack from above,
		// a special move breaks the object and leaves the speed to the move
		bool attacking = (_sugarRushLeft > 0.0f || (_currentSpecialMove == SpecialMoveType::Buttstomp && !IsButtstompStarting() &&
			_speed.Y > LegacyAttackFallSpeed));
		if (!attacking) {
			return;
		}

		float speedY = _speed.Y;
		if (isContainer) {
			speedY = -LegacyContainerBounce - speedY * 0.5f;
		}
		speedY = -LegacyAttackBounce - speedY * 0.5f;
		_speed.Y = speedY;
		_internalForceY = 0.0f;
		_externalForce.Y = 0.0f;
		_riseFromFloatUp = true;
		_riseOwnedByJump = false;
		SetState(ActorState::CanJump, false);
		if (_currentSpecialMove == SpecialMoveType::Buttstomp) {
			_controllable = true;
			EndDamagingMove();
		}
	}

	bool Player::IsWarping() const
	{
		return (_currentTransition != nullptr &&
			(_currentTransition->State == AnimState::TransitionWarpIn || _currentTransition->State == AnimState::TransitionWarpOut ||
			 _currentTransition->State == AnimState::TransitionWarpInFreefall || _currentTransition->State == AnimState::TransitionWarpOutFreefall));
	}

	bool Player::TryUseWarp(std::uint32_t warpId, bool fast, std::int32_t cost, Vector2f& target)
	{
		auto* events = _levelHandler->EventMap();
		if (events == nullptr) {
			return false;
		}
		// Advanced only once the warp is paid for
		std::uint32_t turn = _warpTurn;
		target = events->GetWarpTarget(warpId, turn);
		if (target.X < 0.0f || target.Y < 0.0f) {
			return false;
		}

		if (cost > _inventory.Coins) {
			if (_bonusWarpTimer <= 0.0f) {
				_levelHandler->HandlePlayerCoins(this, _inventory.Coins, _inventory.Coins);
				PlaySfx("BonusWarpNotEnoughCoins"_s);
				_bonusWarpTimer = 400.0f;
			}
			return false;
		}
		if (cost > 0) {
			std::int32_t prevCoins = _inventory.Coins;
			_inventory.Coins -= cost;
			_levelHandler->HandlePlayerCoins(this, prevCoins, _inventory.Coins);
			// The coins still lying in the level turn into gems, the held ones stay
			if (_levelHandler->WarpsTransmuteCoins()) {
				_levelHandler->TransmuteCoins();
			}
		}
		_warpTurn = turn;

		if (fast) {
			constexpr float TileSize = Tiles::TileSet::DefaultTileSize;
			target.X = std::floor(target.X / TileSize) * TileSize + std::fmod(std::max(_pos.X, 0.0f), TileSize);
			target.Y = std::floor(target.Y / TileSize) * TileSize + std::fmod(std::max(_pos.Y, 0.0f), TileSize);
		}
		return true;
	}

	bool Player::CanMoveVertically() const
	{
		return (_inWater || _activeModifier != Modifier::None || IsBird() || _playerType == PlayerType::Spectate);
	}

	bool Player::IsInWater() const
	{
		return _inWater;
	}

	bool Player::IsContinuousJumpAllowed() const
	{
		return PreferencesCache::EnableContinuousJump;
	}

	bool Player::IsFiringShield(WeaponType weaponType) const
	{
		// The blaster by default, a level may have other weapons replaced too, as JJ2+
		return (_activeShield != ShieldType::None && _levelHandler->GetWeaponDefinition(weaponType).Options.ReplacedByShield);
	}

	bool Player::IsLedgeClimbAllowed() const
	{
		return _levelHandler->IsLedgeClimbEnabled(this);
	}

	bool Player::OnTileDeactivated()
	{
		return false;
	}

	void Player::OnUpdate(float timeMult)
	{
		ZoneScoped;

#if defined(DEATH_DEBUG)
		if (_levelHandler->IsCheatingAllowed(this) && _levelHandler->PlayerActionPressed(this, PlayerAction::ChangeWeapon)) {
			float moveDistance = (_levelHandler->PlayerActionPressed(this, PlayerAction::Run) ? 400.0f : 100.0f);
			if (_levelHandler->PlayerActionHit(this, PlayerAction::Left)) {
				MoveInstantly(Vector2f(-moveDistance, 0.0f), MoveType::Relative | MoveType::Force);
			}
			if (_levelHandler->PlayerActionHit(this, PlayerAction::Right)) {
				MoveInstantly(Vector2f(moveDistance, 0.0f), MoveType::Relative | MoveType::Force);
			}
			if (_levelHandler->PlayerActionHit(this, PlayerAction::Up)) {
				MoveInstantly(Vector2f(0.0f, -moveDistance), MoveType::Relative | MoveType::Force);
			}
			if (_levelHandler->PlayerActionHit(this, PlayerAction::Down)) {
				MoveInstantly(Vector2f(0.0f, moveDistance), MoveType::Relative | MoveType::Force);
			}
		}
#endif

		if DEATH_UNLIKELY(_playerType == PlayerType::Spectate) {
			OnHandleSpectate(timeMult);
			return;
		}

		RefreshCharacterProfile();

		// Delayed spawning
		if (_lastExitType != ExitType::None) {
			_controllableTimeout -= timeMult;
			if (_controllableTimeout > 0.0f) {
				return;
			}

			bool isFrozen = ((_lastExitType & ExitType::Frozen) == ExitType::Frozen);
			_isFreefall = (isFrozen || CanFreefall());
			SetPlayerTransition(_isFreefall ? AnimState::TransitionWarpOutFreefall : AnimState::TransitionWarpOut, false, true, SpecialMoveType::None, [this, isFrozen]() {
				SetState(ActorState::ApplyGravitation, true);
				if (isFrozen) {
					SetAnimation(AnimState::Freefall);
					Freeze(100.0f);
				} else {
					_controllable = true;
					// UpdateAnimation() was skipped while not controllable
					UpdateAnimation(0.0f);
				}
			});

			_renderer.SetDrawEnabled(true);
			PlayPlayerSfx("WarpOut"_s, 1.0f / _levelHandler->GetPlayers().size());
			_levelHandler->PlayerExecuteRumble(this, "Warp"_s);

			_lastExitType = ExitType::None;
		}

		if (_carriedBird != 0) {
			// Only now, the bird looks for its owner among the players of the level
			SpawnBird((std::uint8_t)(_carriedBird - 1), _pos);
			_carriedBird = 0;
		}

		// Local splitscreen resolves stacking before physics, so jump input sees CanJump()
		if (_levelHandler->CanPlayersCollide()) {
			UpdatePlayerStacking(timeMult, /*snap:*/ true);
		}

		UpdateHold(timeMult);

		// Measured in the original: the keys act on this tick's move, not the next one
		bool steerBeforeMove = (!_levelHandler->IsReforged() && !IsBird() && _health > 0);
		// Counted like UpdateFrozenState(), which decrements before it brakes
		bool frozenFrictionApplied = (steerBeforeMove && _frozenTimeLeft > timeMult);
		if (steerBeforeMove) {
			float speedXBeforeSteering = _speed.X;
			UpdateRunAction();
			if (frozenFrictionApplied) {
				ApplyFrozenFriction(timeMult);
			}
			HandleHorizontalMovement(timeMult);
			_frameSpeedChangeX = _speed.X - speedXBeforeSteering;
			// The jump rules read the state from before the previous move, as when the input came after it
			if (IsControllableForMovement()) {
				HandleVerticalInput(timeMult, _canJumpBeforeMove);
			} else if (_currentTransition != nullptr && _currentTransition->State == AnimState::Hurt && !_inFloatUpArea) {
				// Measured in the original: the hop of a hit under water or in flight fades without the keys
				if (_activeModifier != Modifier::None) {
					_speed.Y = std::min<float>(_speed.Y + (_speed.Y < 0.0f ? LegacyRiseGravity - LegacyFlyFallAccel : LegacyFlyFallAccel) * timeMult, LegacyFlyTerminalSpeed);
				} else if (_inWater) {
					_speed.Y += LegacyWaterGravity * timeMult;
				}
			}
		}

		bool canJumpPrev = CanJump();
		_canJumpBeforeMove = canJumpPrev;
		_frameStartSpeedY = _speed.Y;

		OnUpdatePhysics(timeMult, frozenFrictionApplied);

		if (!_levelHandler->IsReforged()) {
			// The original shows the push pose only after pressing on for a moment
			if (_isActivelyPushing && _pushContactThisFrame) {
				_pushPressTicks += timeMult * LegacyFrameRateScale;
				_pushGapTicks = 0.0f;
			} else if (!_isActivelyPushing) {
				_pushPressTicks = 0.0f;
			} else {
				// More than 2 ticks without contact start it over, e.g. following a rock that rolls away
				_pushGapTicks += timeMult * LegacyFrameRateScale;
				if (_pushGapTicks > 2.0f) {
					_pushPressTicks = 0.0f;
				}
			}
		}

		UpdateAnimation(timeMult);
		CheckSuspendState(timeMult);
		CheckEndOfSpecialMoves(timeMult);

		OnHandleWater(timeMult);

		bool areaWeaponAllowed = true;
		std::int32_t areaWaterBlock = -1;
		OnHandleAreaEvents(timeMult, areaWeaponAllowed, areaWaterBlock);
		if (!_levelHandler->IsReforged()) {
			CheckLegacyHurtTiles();
		}

		// Shallow Water
		if (areaWaterBlock != -1) {
			if (_inShallowWater == -1) {
				OnWaterSplash(Vector2f(_pos.X, (float)areaWaterBlock), true);
			}

			_inShallowWater = areaWaterBlock;
		} else if (_inShallowWater != -1) {
			OnWaterSplash(Vector2f(_pos.X, (float)_inShallowWater), false);

			_inShallowWater = -1;
		}

		OnUpdateTimers(timeMult);
		OnHandleMovement(timeMult, areaWeaponAllowed, canJumpPrev, steerBeforeMove);

#if defined(WITH_AUDIO)
		if (_airboardTurnSound != nullptr && !_airboardTurnSound->IsPlaying()) {
			if (_activeModifier == Modifier::Airboard) {
				PlayPlayerSfx("AirboardTurnEnd"_s, 2.0f, 0.8f);
			}
			_airboardTurnSound = nullptr;
		}
#endif

		// Weapon switching; the frog and the first bird have no weapons, and a frozen player can't switch, as in the original
		if (_playerType != PlayerType::Frog && _playerType != PlayerType::Bird && _frozenTimeLeft <= 0.0f) {
			bool isGamepad;
			if (_levelHandler->PlayerActionHit(this, PlayerAction::ChangeWeapon, true, isGamepad)) {
				if (!isGamepad || PreferencesCache::WeaponWheel == WeaponWheelStyle::Disabled) {
					SwitchToNextWeapon();
				}
			} else {
				for (std::uint32_t i = 0; i <= (std::uint32_t)PlayerAction::SwitchToThunderbolt - (std::uint32_t)PlayerAction::SwitchToBlaster; i++) {
					if (_levelHandler->PlayerActionHit(this, (PlayerAction)(i + (std::uint32_t)PlayerAction::SwitchToBlaster))) {
						SwitchToWeaponByIndex(i);
					}
				}
			}
		}
	}

	float Player::GetGravityModifier(float baseGravity, bool isRising) const
	{
		// Reforged keeps the symmetric gravity
		if (_levelHandler->IsReforged()) {
			return baseGravity;
		}
		return GetLegacyGravity(isRising) * _gravityFrameScale;
	}

	float Player::GetLegacyFallCap() const
	{
		// A buttstomp is held at its own speed
		return (_currentSpecialMove == SpecialMoveType::Buttstomp ? LegacyButtstompSpeed : LegacyFallSpeedCap);
	}

	float Player::GetLegacyGravity(bool isRising) const
	{
		// No gravity inside a float-up column (matches the original), except during a buttstomp, which is only capped
		if (_inFloatUpArea && _currentSpecialMove != SpecialMoveType::Buttstomp) {
			return 0.0f;
		}

		// Measured in the original: the rise decelerates ~3x faster than the fall accelerates
		if (_pos.Y >= _levelHandler->GetPlayerWaterLevel() && _playerType != PlayerType::Frog) {
			return LegacyWaterGravity;
		}
		// An uppercut is nearly weightless for its whole length
		if (_uppercutTimeLeft > 0.0f) {
			return LegacyUppercutGravity;
		}
		if (!isRising) {
			return LegacyFallGravity;
		}
		// Releasing jump makes the rest of the ascent heavier, easing off near the apex. A float-up rise reads
		// the live key (there was no jump to release), a jump reads the latch set in HandleJump(). Nothing cuts
		// a spring's rise short, also a speed a script set on the way (measured in the original)
		if (_riseFromFloatUp) {
			if (_isSpring || _levelHandler->PlayerActionPressed(const_cast<Player*>(this), PlayerAction::Jump)) {
				return LegacyRiseGravity;
			}
		} else if (!_jumpReleased) {
			return LegacyRiseGravity;
		}
		return (std::abs(_speed.Y) > LegacyRiseBrakeEaseSpeed
			? LegacyRiseGravityReleased
			: LegacyRiseGravityReleasedNearApex);
	}

	void Player::OnUpdatePhysics(float timeMult, bool frozenFrictionApplied)
	{
		// Force collisions every frame even if player doesn't move
		SetState(ActorState::IsDirty, true);

		if (_holdTimeLeft > 0.0f) {
			OnUpdateHitbox();
			return;
		}

		// The applied rise cap reproduces the original constant-speed rise; special moves launch via forces and skip it
		if (!_levelHandler->IsReforged()) {
			// The float-up marker lapses once the ascent ends
			if (_speed.Y >= 0.0f) {
				_riseFromFloatUp = false;
			}
			_maxRiseSpeed = (_currentSpecialMove == SpecialMoveType::None ? LegacyRiseSpeedCap : 0.0f);
			// Internal speed limit only governs how long a launch keeps rising at the cap (measured off a pole launch)
			_verticalSpeedLimit = ((_inTubeTime > 0.0f || _speed.Y < -16.0f) ? LegacyVerticalSpeedLimit : 16.0f);
			// Same limit on both axes as in the original, so horizontal springs aren't clamped; a sidekick needs more
			_horizontalSpeedLimit = (_currentSpecialMove == SpecialMoveType::Sidekick
				? std::max(LegacyLoriSidekickSpeed, LegacySpazSidekickSpeed)
				: LegacyVerticalSpeedLimit);
			// Applied movement is capped like the rise. Lori's kick is exempt (measured in the original);
			// both sidekicks also use the cap to not overshoot their fixed distance.
			if (_currentSpecialMove == SpecialMoveType::Sidekick && _sidekickDistanceLeft > 0.0f) {
				float remainingPerTick = _sidekickDistanceLeft / std::max(timeMult, 0.01f);
				_maxAppliedSpeedX = (_playerType == PlayerType::Lori
					? remainingPerTick
					: std::min(LegacyAppliedSpeedCap, remainingPerTick));

				// Her kick ramps up; direction from facing, since a stop mid-kick zeroes the speed
				if (_playerType == PlayerType::Lori) {
					_sidekickTime += timeMult;
					float ramp = LegacyLoriKickRamp * _sidekickTime * _sidekickTime;
					_speed.X = (IsFacingLeft() ? -ramp : ramp);
				} else {
					// Measured in the original: his kick lifts him by about 7 px first, then it goes on along the ground
					float ticks = _sidekickTime * LegacyFrameRateScale;
					_sidekickTime += timeMult;
					if (ticks < LegacySpazKickLiftTicks) {
						float ticksAfter = std::min<float>(_sidekickTime * LegacyFrameRateScale, LegacySpazKickLiftTicks);
						_speed.Y = -(ticksAfter - ticks) * (LegacySpazKickLiftSpeed - LegacySpazKickLiftDecay * (ticks + ticksAfter)) / std::max(timeMult, 0.01f);
					} else {
						if (_speed.Y < 0.0f) {
							// Back onto the ground at once, unless there is none that close
							Vector2f liftedPos = _pos;
							std::int32_t lowered = 0;
							while (lowered < LegacySpazKickLiftHeight && MoveInstantly(Vector2f(0.0f, 1.0f), MoveType::Relative)) {
								lowered++;
							}
							if (lowered == LegacySpazKickLiftHeight) {
								MoveInstantly(liftedPos, MoveType::Absolute | MoveType::Force);
							}
						}
						_speed.Y = 0.0f;
					}
				}
			} else if (_inTubeTime > 0.0f) {
				// A sucker tube asks for speeds above the cap, so it is exempt
				_maxAppliedSpeedX = std::max(LegacyAppliedSpeedCap, std::abs(_speed.X));
			} else if (std::int32_t accBelt = GetAccBeltStrength()) {
				// Measured in the original: the strength of an accelerating belt is added after the cap (0 would mean no cap)
				float beltSpeed = accBelt * LegacyAccBeltFactor;
				_maxAppliedSpeedX = std::max(LegacyAppliedSpeedCap + (_speed.X < 0.0f ? -beltSpeed : beltSpeed), LegacyAccBeltFactor);
			} else if (_hPoleCarry && _keepRunningTime > 0.0f) {
				// A horizontal pole launch is exempt for its whole carry (measured in the original)
				_maxAppliedSpeedX = std::max(LegacyAppliedSpeedCap, std::abs(_speed.X));
			} else {
				_hPoleCarry = false;
				// So is a script's ball roll and the roll after a script's noclip mode, as measured in JJ2+
				_maxAppliedSpeedX = (_ballCarryLeft > 0.0f || _noclipCarryLeft > 0.0f
					? std::max(LegacyAppliedSpeedCap, std::abs(_speed.X))
					: LegacyAppliedSpeedCap);
			}
			if (!GetState(ActorState::CollideWithTileset) && _inTubeTime <= 0.0f) {
				// Noclip travels the whole speed on both axes, as measured in JJ2+
				_maxAppliedSpeedX = 0.0f;
				_maxRiseSpeed = 0.0f;
			} else if (_maxAppliedSpeedX == LegacyAppliedSpeedCap && _currentSpecialMove == SpecialMoveType::None && !_revUpCarry &&
				_springHoldLeft <= 0.0f && _keepRunningTime <= 0.0f) {
				// Carried by nothing, the speed is held to the run cap, a faster one a script set included (measured in JJ2+)
				_speed.X = std::clamp(_speed.X, -LegacyCarryExitRunSpeed, LegacyCarryExitRunSpeed);
			}
		}
		bool legacyFooting = (!_levelHandler->IsReforged() && !IsBird());
		_footingGrace = legacyFooting;
		_gravityBeforeMove = legacyFooting;
		_landingStall = legacyFooting;
		// The original reaches further the faster the player moves sideways, in whole pixels per tick, dashing or not;
		// a held spring launch counts at the run cap, the original has clamped it to that by then (measured in JJ2+)
		float snapSpeedX = (_springHoldLeft > 0.0f ? std::min(std::abs(_speed.X), LegacyCarryExitRunSpeed) : std::abs(_speed.X));
		_airFloorSnapReach = (!legacyFooting ? 0.0f
			: std::max(LegacyAirFloorSnap, std::floor(snapSpeedX / LegacyFrameRateScale) + LegacyAirFloorSnapDashExtra));
		// The original steps onto ground within 4 px plus the speed in whole px/tick, and keeps to a floor below as far
		// as it lands on one, only from 1 px/tick across; frame-rate independent, so Reforged uses the same reaches
		float speedPerTick = std::floor(std::abs(_speed.X) / LegacyFrameRateScale);
		_stepUpReach = (IsBird() ? 0.0f : LandingStepHeight + speedPerTick);
		_stickDownReach = (IsBird() ? 0.0f
			: _levelHandler->IsReforged() ? std::max(LegacyAirFloorSnap, speedPerTick + LegacyAirFloorSnapDashExtra)
			: (std::abs(_speed.X) >= LegacyFrameRateScale ? _airFloorSnapReach : LegacySlowFootingReach));

		// Tubes are exempt from speed clamps in both modes; only existing limits are raised (0 means no cap)
		if (_inTubeTime > 0.0f) {
			_verticalSpeedLimit = std::max(_verticalSpeedLimit, LegacyVerticalSpeedLimit);
			_horizontalSpeedLimit = std::max(_horizontalSpeedLimit, LegacyVerticalSpeedLimit);
			if (_maxAppliedSpeedX > 0.0f) {
				_maxAppliedSpeedX = std::max(_maxAppliedSpeedX, std::abs(_speed.X));
			}
		}

		// A bird's gravity is removed every frame since many things restore it; speeds clamp to the flight cap
		// every tick like in the original, except in a tube
		if (IsBird()) {
			SetState(ActorState::ApplyGravitation, false);
			if (_inTubeTime <= 0.0f) {
				float maxSpeed = GetBirdMaxSpeed();
				_speed.X = std::clamp(_speed.X, -maxSpeed, maxSpeed);
				_speed.Y = std::clamp(_speed.Y, _inFloatUpArea ? -LegacyFloatUpSpeed : -maxSpeed, maxSpeed);
			}
		}

		// Process level bounds (if not warping)
		bool boundsApply = (_currentTransition == nullptr ||
			(_currentTransition->State != AnimState::TransitionWarpIn && _currentTransition->State != AnimState::TransitionWarpInFreefall &&
				_currentTransition->State != AnimState::TransitionWarpOut && _currentTransition->State != AnimState::TransitionWarpOutFreefall));
		if (boundsApply) {
			Vector2f lastPos = _pos;
			Recti levelBounds = _levelHandler->GetBoundsOfPlayer(this);
			if (lastPos.X < levelBounds.X) {
				lastPos.X = float(levelBounds.X);
				_pos = lastPos;
			} else if (lastPos.X > levelBounds.X + levelBounds.W) {
				lastPos.X = float(levelBounds.X + levelBounds.W);
				_pos = lastPos;
			}
		}

		// Reset vertical speed if the position is managed by carrying object
		if (_carryingObject != nullptr) {
			_speed.Y = 0.0f;
			_externalForce.Y = 0.0f;
			_internalForceY = 0.0f;
		}

		bool stoppedBeside = false;
		if (!_levelHandler->IsReforged() && _speed.X != 0.0f && !CanJump() && _suspendType == SuspendType::None && !IsBird() &&
			_inTubeTime <= 0.0f && _currentSpecialMove != SpecialMoveType::Sidekick && GetState(ActorState::CollideWithTileset)) {
			// Measured in the original: a vine, a hook or a one-way platform beside the body stops the run of a player in the air
			float x = std::floor(_pos.X) + (_speed.X < 0.0f ? -13.0f : 13.0f);
			float y = std::floor(_pos.Y);
			TileCollisionParams sideParams = { TileDestructType::SuspendTiles, _speed.Y < 0.0f };
			if (auto* tiles = _levelHandler->TileMap(); tiles != nullptr && !tiles->IsTileEmpty(AABBf(x, y - 4.0f, x, y + 15.0f), sideParams)) {
				_speed.X = 0.0f;
				stoppedBeside = true;
			}
		}

		PushSolidObjects(timeMult);

		// Custom implementation of `ActorBase::OnUpdate(timeMult)`
		TileCollisionParams params = { TileDestructType::Collapse, _speed.Y >= 0.0f };
		// Only from above, as in the original
		params.CollapseAboveY = std::max(_pos.Y, 1.0f);
		if (_currentSpecialMove == SpecialMoveType::Sidekick || _sugarRushLeft > 0.0f) {
			params.DestructType |= TileDestructType::Special;
		} else if (_currentSpecialMove == SpecialMoveType::Buttstomp || _currentSpecialMove == SpecialMoveType::Uppercut) {
			params.DestructType |= TileDestructType::Special | TileDestructType::VerticalMove;
		}
		if (std::abs(_speed.X) > std::numeric_limits<float>::epsilon() || std::abs(_speed.Y) > std::numeric_limits<float>::epsilon() || _sugarRushLeft > 0.0f) {
			// Fast enough, or hitting with a special move or in a sugar rush, breaks a speed tile whatever its own value is
			bool attacking = (_sugarRushLeft > 0.0f || _currentSpecialMove == SpecialMoveType::Sidekick ||
				_currentSpecialMove == SpecialMoveType::Buttstomp || _currentSpecialMove == SpecialMoveType::Uppercut);
			float fastest = std::max(std::abs(_speed.X), std::abs(_speed.Y));
			if (attacking || fastest > SpeedTileThreshold) {
				params.DestructType |= TileDestructType::Speed;
				if (attacking || std::abs(_speed.X) > SpeedTileThreshold) {
					params.Speed = (attacking ? 64.0f : fastest);
				} else {
					// Only the vertical speed is enough, so it counts just for the tiles in the player's column
					params.SpeedColumnX = _pos.X;
				}
			}
		}

		// The original caps the fall before the move, so the frame's gravity can't carry the move past it
		_maxFallSpeed = (!_levelHandler->IsReforged() && GetState(ActorState::ApplyGravitation) ? GetLegacyFallCap() : 0.0f);
		// In a float-up field only the move is slowed, the speed stays
		if (_inFloatUpArea && !_levelHandler->IsReforged()) {
			_maxFallSpeed = LegacyFloatUpFallCap;
		}
		_gravityFrameScale = 1.0f;
		if (_springRiseHoldLeft > 0.0f && timeMult > 0.0f) {
			float held = std::min(_springRiseHoldLeft, timeMult);
			_springRiseHoldLeft -= held;
			_gravityFrameScale = 1.0f - held / timeMult;
		}
		TryStandardMovement(timeMult, params);
		_gravityFrameScale = 1.0f;
		if (stoppedBeside) {
			// Stopped before the move, so it can't hit the wall, but a climb can start there
			TryLedgeClimb();
		}

		// The original bounds where the move ends too, otherwise the player stands past a scroll limit by one move
		if (boundsApply) {
			Recti levelBounds = _levelHandler->GetBoundsOfPlayer(this);
			float boundedX = std::clamp(_pos.X, float(levelBounds.X), float(levelBounds.X + levelBounds.W));
			if (boundedX != _pos.X) {
				MoveInstantly(Vector2f(boundedX - _pos.X, 0.0f), MoveType::Relative | MoveType::Force);
			}
		}

		if (_tubeHeldSpeedY < 0.0f) {
			// A script launch keeps its speed while held under or overlapping a floor, as measured in JJ2+
			TileCollisionParams probe = { TileDestructType::None, true };
			AABBf box = AABBInner;
			box.B += 3.0f;
			_tubeHeldTimeLeft -= timeMult;
			if (_tubeHeldTimeLeft > 0.0f && (_speed.Y == _tubeHeldSpeedY || !_levelHandler->IsPositionEmpty(this, box, probe))) {
				_speed.Y = _tubeHeldSpeedY;
				_unstuckCooldown = std::max(_unstuckCooldown, 2.0f);
			} else {
				_tubeHeldSpeedY = 0.0f;
			}
		}

		// Measured in the original: the rise never overshoots the apex by more than one tick of fall gravity
		if (!_levelHandler->IsReforged() && _frameStartSpeedY < 0.0f &&
			(GetState() & ActorState::ApplyGravitation) == ActorState::ApplyGravitation) {
			float oneStep = LegacyFallGravity * timeMult;
			if (_speed.Y > oneStep && _speed.Y <= LegacyRiseGravityReleased * timeMult) {
				_speed.Y = oneStep;
			}
		}

		// Relaunches the jump when a one-way platform is crossed with jump held
		TryLegacyOneWayRejump(timeMult);

		// The original bounds the top of the level; clamped after the move so the frame's step can't overshoot it
		if (!_levelHandler->IsReforged()) {
			float topBound = float(_levelHandler->GetLevelBounds().Y);
			if (_pos.Y < topBound) {
				// Stop the momentum too, like a tile ceiling, so the player doesn't hang against the top
				bool rising = (_speed.Y < 0.0f || _internalForceY < 0.0f || _externalForce.Y < 0.0f);
				MoveInstantly(Vector2f(_pos.X, topBound), MoveType::Absolute | MoveType::Force);
				if (rising) {
					if (_speed.Y < 0.0f) {
						_speed.Y = 0.0f;
					}
					if (_internalForceY < 0.0f) {
						_internalForceY = 0.0f;
					}
					OnHitCeiling(timeMult);
				}
			}
		}

		if ((GetState() & ActorState::ApplyGravitation) != ActorState::ApplyGravitation) {
			_externalForce.Y = std::min(_externalForce.Y + 0.002f * timeMult, 0.0f);
		}

		// Original terminal velocity, downward only; a buttstomp is held at its own speed.
		// Without gravity (noclip or a tube) the speed is kept.
		if (!_levelHandler->IsReforged() && GetState(ActorState::ApplyGravitation)) {
			float fallCap = GetLegacyFallCap();
			if (_speed.Y > fallCap) {
				_speed.Y = fallCap;
			}
		}

		if (params.TilesDestroyed > 0) {
			AddScore(params.TilesDestroyed * 50);
			_levelHandler->PlayerExecuteRumble(this, "BreakTile"_s);
		}

		OnUpdateHitbox();

		if (_frozenTimeLeft > 0.0f) {
			// Holding Fire thaws faster, as measured in JJ2+, unless held since before the freeze
			constexpr float FireThawTicksPerTick = 8.0f;
			if (!_levelHandler->PlayerActionPressed(this, PlayerAction::Fire)) {
				_fireReleasedWhileFrozen = true;
			} else if (_fireReleasedWhileFrozen) {
				float chip = FireThawTicksPerTick * timeMult;
				if (_frozenTimeLeft > chip) {
					_frozenTimeLeft -= chip;
				} else {
					ThawOnNextUpdate();
				}
			}
		} else {
			_fireReleasedWhileFrozen = false;
		}

		if (UpdateFrozenState(timeMult, frozenFrictionApplied)) {
			if (_controllableTimeout > 0.0f) {
				_controllableTimeout = 0.01f;
			}
			_levelHandler->PlayerExecuteRumble(this, "Hurt"_s);
		}
	}

	void Player::OnUpdateTimers(float timeMult)
	{
		// The original stops the player's other timers while it's frozen
		float statusTimeMult = (_frozenTimeLeft > 0.0f ? 0.0f : timeMult);

		// Counted whatever the player is doing, a press handled in HandleJump() starts it again
		if (!_levelHandler->PlayerActionPressed(this, PlayerAction::Jump)) {
			_copterJumpTicks = std::min(_copterJumpTicks + timeMult * LegacyFrameRateScale, 1000.0f);
		}

		// Invulnerability
		if (_invulnerableTime > 0.0f) {
			_invulnerableTime -= statusTimeMult;

			if (_invulnerableTime <= 0.0f) {
				SetState(ActorState::IsInvulnerable, false);
				_renderer.SetDrawEnabled(true);
				_shieldSpawnTime = ShieldDisabled;
			} else if (_shieldSpawnTime > ShieldDisabled) {
				_shieldSpawnTime -= timeMult;
				if (_shieldSpawnTime <= 0.0f) {
					_shieldSpawnTime += 1.0f;

					auto* tilemap = _levelHandler->TileMap();
					if (tilemap != nullptr) {
						auto* res = _metadata->FindAnimation(Shield);
						if (res != nullptr && res->Base->TextureDiffuse != nullptr) {
							Vector2i texSize = res->Base->TextureDiffuse->GetSize();
							Recti frameRect = res->Base->GetFrameRect(res->FrameOffset);
							Vector2i frameOffset = res->Base->GetFrameOffset(res->FrameOffset);

							Tiles::TileMap::DestructibleDebris debris = { };
							debris.Pos = _pos;
							debris.Depth = _renderer.GetLayer() - 2;
							debris.Size = Vector2f((float)frameRect.W, (float)frameRect.H);
							debris.FrameOffset = Vector2f(frameOffset.X + (frameRect.W - res->Base->FrameDimensions.X) * 0.5f,
								frameOffset.Y + (frameRect.H - res->Base->FrameDimensions.Y) * 0.5f);
							debris.Speed = Vector2f::Zero;
							debris.Acceleration = Vector2f::Zero;

							debris.Scale = 0.9f;
							debris.ScaleSpeed = -0.014f;
							debris.Alpha = 0.7f;
							debris.AlphaSpeed = -0.016f;

							debris.Time = 160.0f;

							debris.TexScaleX = (float(frameRect.W) / float(texSize.X));
							debris.TexBiasX = (float(frameRect.X) / float(texSize.X));
							debris.TexScaleY = (float(frameRect.H) / float(texSize.Y));
							debris.TexBiasY = (float(frameRect.Y) / float(texSize.Y));

							debris.DiffuseTexture = res->Base->TextureDiffuse.get();
							// -1 = not indexed
							debris.PaletteOffset = (((res->Base->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed) ? (std::int32_t)res->PaletteOffset : -1);
							debris.Flags = Tiles::TileMap::DebrisFlags::AdditiveBlending;

							tilemap->CreateDebris(debris);
						}
					}
				}
			} else if (_invulnerableBlinkTime >= 0.0f && (_currentTransition == nullptr || _currentTransition->State != AnimState::Hurt)) {
				_invulnerableBlinkTime -= timeMult;
				if (_invulnerableBlinkTime <= 0.0f) {
					_renderer.SetDrawEnabled(!_renderer.IsDrawEnabled());
					_invulnerableBlinkTime = 3.0f;
				}
			} else {
				_renderer.SetDrawEnabled(true);
			}
		}

		if (_controllableTimeout > 0.0f) {
			_controllableTimeout -= timeMult;

			if (_controllableTimeout <= 0.0f) {
				_controllable = true;

				if (_isAttachedToPole) {
					// Something went wrong, detach so the player doesn't get stuck
					for (std::int32_t i = -1; i > -6; i--) {
						if (MoveInstantly(Vector2f(_speed.X, (float)i), MoveType::Relative)) {
							break;
						}
					}

					SetState(ActorState::ApplyGravitation, true);
					_isAttachedToPole = false;
					_wasActivelyPushing = false;

					_controllableTimeout = 4.0f;
					_lastPoleTime = 10.0f;
				}
			} else {
				_controllable = false;
			}
		}

		CountDown(_jumpTime, timeMult);
		UpdateLoriKickRepeat(timeMult);
		CountDown(_externalForceCooldown, timeMult);
		CountDown(_springCooldown, timeMult);
		if (_uppercutTimeLeft > 0.0f) {
			_uppercutTimeLeft -= timeMult;
			if (_uppercutTimeLeft < 0.0f) {
				_uppercutTimeLeft = 0.0f;
			}
		}
		// Before HandleSpecialJump(), so it counts like the original
		CountDown(_doubleJumpWindowLeft, timeMult);
		CountDown(_onPinballPaddleTime, timeMult);
		// Re-armed in HandleJump() while the key is down in the air
		if (_copterLandGraceLeft > 0.0f) {
			_copterLandGraceLeft -= timeMult;
			if (_copterLandGraceLeft <= 0.0f && !_copterCarried) {
				SetCopterFlight(0.0f);
			}
		}
		if (_springHoldLeft > 0.0f) {
			_springHoldLeft -= timeMult;
			if (_springHoldLeft <= 0.0f) {
				_springHoldLeft = 0.0f;
				// A horizontal spring carry ends at the same speed as every other carry
				_speed.X = std::clamp(_speed.X, -LegacyCarryExitRunSpeed, LegacyCarryExitRunSpeed);
				_hPoleCarry = false;
				_ballCarryLeft = 0.0f;
			}
		}
		if (_noclipCarryLeft > 0.0f) {
			_noclipCarryLeft -= timeMult;
			if (_noclipCarryLeft <= 0.0f) {
				// The part of this frame after the end already moved by the carried speed
				float afterEnd = std::min(-_noclipCarryLeft, timeMult);
				_noclipCarryLeft = 0.0f;
				// It ends with the same clamp as every other carry (measured in JJ2+)
				if (!_levelHandler->IsReforged()) {
					float carriedX = _speed.X;
					float exitCap = (_isRunPressed ? LegacyCarryExitRunSpeed : LegacyWalkSpeed);
					_speed.X = std::clamp(_speed.X, -exitCap, exitCap);
					float clampedX = std::clamp(_speed.X, -LegacyAppliedSpeedCap, LegacyAppliedSpeedCap);
					if (afterEnd > 0.0f && carriedX != clampedX) {
						MoveInstantly(Vector2f((clampedX - carriedX) * afterEnd, 0.0f), MoveType::Relative);
					}
				}
			}
		}
		if (_ballCarryLeft > 0.0f) {
			_ballCarryLeft = std::max(_ballCarryLeft - timeMult, 0.0f);
		}
		if (_rfBlastLeft > 0.0f) {
			_rfBlastLeft -= timeMult;
			if (_rfBlastLeft <= 0.0f) {
				_rfBlastLeft = 0.0f;
				// Measured in the original: Jump held to the end starts a jump, before the clamp, so its boost uses the speed of the blast
				if (!_levelHandler->IsReforged() && IsControllableForMovement() && CanJump() && !IsBird() && !_inWater && _suspendType == SuspendType::None &&
					IsContinuousJumpAllowed() && _levelHandler->PlayerActionPressed(this, PlayerAction::Jump)) {
					BeginStandardJump(timeMult);
				}
				// The original snaps to the walk cap when the hold ends, then decelerates normally
				_speed.X = std::clamp(_speed.X, -LegacyWalkSpeed, LegacyWalkSpeed);
			}
		}
		CountDown(_weaponCooldown, timeMult);
		_timeSinceFire += timeMult;
		if (_missileFired && !_levelHandler->PlayerActionPressed(this, PlayerAction::Fire)) {
			_missileFired = false;
		}
		CountDown(_frogTongueLockLeft, timeMult);
		CountDown(_frogTongueCooldown, timeMult);

		if (!_levelHandler->IsReforged()) {
			// The original pans the camera after Up or a crouch is held a moment, and eases it back once released
			float ticks = timeMult * LegacyFrameRateScale;
			bool lookUp = (_wasUpPressed && (_currentAnimation->State & AnimState::Lookup) == AnimState::Lookup);
			bool lookDown = (_wasDownPressed && CanJump() && (_currentAnimation->State & AnimState::Crouch) == AnimState::Crouch);
			if (lookUp || lookDown) {
				_lookTicks += ticks;
				_lookGraceTicks = LegacyLookGraceTicks;
				// The pan waits for a shooting pose to end, as measured in the original
				bool shooting = ((_currentAnimation->State & AnimState::Shoot) == AnimState::Shoot || _currentTransition != nullptr);
				if (_lookTicks > LegacyLookDelayTicks && !shooting) {
					if (lookUp) {
						_lookOffset = (_lookOffset > 0.0f ? _lookOffset - 4.0f * ticks : std::max(_lookOffset - ticks, -LegacyLookMax));
					} else {
						_lookOffset = (_lookOffset < 0.0f ? _lookOffset + 3.0f * ticks : std::min(_lookOffset + ticks, LegacyLookMax));
					}
				}
			} else {
				_lookGraceTicks -= ticks;
				if (_lookGraceTicks <= 0.0f) {
					_lookTicks = 0.0f;
					_lookOffset = (_lookOffset < 0.0f ? std::min(_lookOffset + 4.0f * ticks, 0.0f) : std::max(_lookOffset - 4.0f * ticks, 0.0f));
				}
			}
		} else {
			_lookOffset = 0.0f;
		}
		CountDown(_bonusWarpTimer, timeMult);
		CountDown(_lastPoleTime, timeMult);
		if (_gemsTimer > 0.0f) {
			_gemsTimer -= timeMult;

			if (_gemsTimer <= 0.0f) {
				_gemsPitch = 0;
			}
		}

		CountDown(_waterCooldownLeft, timeMult);

		// Weapons
		if (_fireFramesLeft > 0.0f) {
			_fireFramesLeft -= timeMult;

			if (_fireFramesLeft <= 0.0f) {
				// Play post-fire animation, but not over a special move
				if ((_currentAnimation->State & (AnimState::Walk | AnimState::Run | AnimState::Dash | AnimState::Buttstomp | AnimState::Uppercut | AnimState::Swim | AnimState::Airboard | AnimState::Lift | AnimState::Spring)) == AnimState::Idle &&
					!_inIdleTransition && !_isAttachedToPole) {

					if ((_currentAnimation->State & AnimState::Hook) == AnimState::Hook) {
						SetTransition(AnimState::TransitionHookShootToHook, false);
					} else if ((_currentAnimation->State & AnimState::Copter) == AnimState::Copter) {
						SetAnimation(AnimState::Copter);
						SetTransition(AnimState::TransitionCopterShootToCopter, false);
					} else if ((_currentAnimation->State & (AnimState::Jump | AnimState::Fall)) != AnimState::Idle) {
						// Rising counts as airborne too, so the ground transition isn't played in mid-air
						SetTransition(AnimState::TransitionFallShootToFall, false);
					} else if ((_currentAnimation->State & AnimState::Crouch) == AnimState::Crouch) {
						SetAnimation(AnimState::Crouch, true);
					} else {
						SetTransition(AnimState::TransitionShootToIdle, false);
					}
				}
			}
		}
		CountDown(_weaponFlareTime, timeMult);
		// Dizziness
		CountDown(_dizzyTime, statusTimeMult);

		// Shield
		if (_activeShieldTime > 0.0f) {
			_activeShieldTime -= statusTimeMult;
			if (_activeShieldTime <= 0.0f) {
				_activeShield = ShieldType::None;
			}
		}

		// Sugar Rush
		if (_sugarRushLeft > 0.0f) {
			_sugarRushLeft -= statusTimeMult;

			if (_sugarRushLeft > 0.0f) {
				_sugarRushStarsTime -= timeMult;
				if (_sugarRushStarsTime <= 0.0f) {
					_sugarRushStarsTime = Random().FastFloat(2.0f, 8.0f);
					if (!_scriptHidesSugarRush) {
						SpawnSugarRushStar(_levelHandler, _metadata, _pos, _renderer.GetLayer());
					}
				}
			} else {
				_renderer.Initialize(ActorRendererType::Default);
			}
		}

		// Weapon Wheel Transitions
		switch (_weaponWheelState) {
			case WeaponWheelState::Opening:
				if (_renderer.GetRendererType() == ActorRendererType::Default) {
					_renderer.Initialize(ActorRendererType::Outline);
				}
				_weaponWheelState = WeaponWheelState::Visible;
				break;
			case WeaponWheelState::Closing:
				if (_renderer.GetRendererType() == ActorRendererType::Outline) {
					_renderer.Initialize(ActorRendererType::Default);
				}
				_weaponWheelState = WeaponWheelState::Hidden;
				break;
		}

		// Copter
		if (_activeModifier == Modifier::Copter || _activeModifier == Modifier::LizardCopter) {
			SetCopterFlight(_copterFramesLeft - timeMult, IsFlyCheatActive() ? FlightType::Cheat : FlightType::Normal);
			if (_copterFramesLeft <= 0.0f) {
				SetModifier(Modifier::None);
			} else if (_activeModifierDecor != nullptr) {
				_activeModifierDecor->MoveInstantly(_pos, MoveType::Absolute | MoveType::Force);
			}
		}

#if defined(WITH_AUDIO)
		if (_copterSound != nullptr) {
			if ((_currentAnimation->State & AnimState::Copter) == AnimState::Copter) {
				_copterSound->SetPosition(Vector3f(_pos.X, _pos.Y, 0.8f));
			} else {
				_copterSound->Stop();
				_copterSound = nullptr;
			}
		}
		// Follows the player until it finishes, since near-field smoothing is fixed where it was last placed
		if (_revUpSound != nullptr) {
			if (_revUpSound->IsPlaying()) {
				_revUpSound->SetPosition(Vector3f(_pos.X, _pos.Y, 0.8f));
			} else {
				_revUpSound = nullptr;
			}
		}
		if (_airboardSound != nullptr) {
			if ((_currentAnimation->State & AnimState::Airboard) == AnimState::Airboard) {
				_airboardSound->SetPosition(Vector3f(_pos.X, _pos.Y, 0.8f));
			} else {
				_airboardSound->Stop();
				_airboardSound = nullptr;
			}
		}
#endif

		// Trail
		if (PreferencesCache::ShowPlayerTrails) {
			for (std::int32_t i = 0; i < _trail.size(); i++) {
				auto& part = _trail[i];
				part.Intensity -= timeMult * 0.04f;
				part.Brightness -= timeMult * 0.04f;
				part.RadiusFar -= timeMult * 0.4f;
				if (part.RadiusFar <= 0.0f) {
					_trail.eraseUnordered(i);
					i--;
				}
			}

			// The uppercut leaves a trail for the whole move, whatever its speed
			bool isUppercut = (_currentSpecialMove == SpecialMoveType::Uppercut);
			if ((_keepRunningTime > 0.0f || isUppercut || _speed.SqrLength() > (_isRunPressed ? 36.0f : 100.0f)) && _inTubeTime <= 0.0f) {
				constexpr float TrailDivision = 10.0f;
				Vector2f trailDelta = (_pos - _trailLastPos);
				std::int32_t trailDistance = (std::int32_t)(trailDelta.Length() / TrailDivision);
				if (trailDistance > 0) {
					trailDelta.Normalize();
					while (trailDistance-- > 0) {
						_trailLastPos += trailDelta * TrailDivision;

						auto& light = _trail.emplace_back();
						light.Pos = _trailLastPos;
						light.Intensity = 0.5f;
						light.Brightness = 0.8f;
						light.RadiusNear = 0.0f;
						light.RadiusFar = 28.0f;
					}
				}
			} else {
				_trailLastPos = _pos;
			}
		}

		// Tube
		if (_inTubeTime > 0.0f) {
			_inTubeTime -= timeMult;

			if (_inTubeTime <= 0.0f) {
				_controllable = true;
				SetState(ActorState::ApplyGravitation | ActorState::CollideWithTileset, true);

				// Measured in the original: leaving a tube clamps to the walk cap (or the run cap with Run held)
				float exitCap = (_isRunPressed ? LegacyCarryExitRunSpeed : LegacyWalkSpeed);
				_speed.X = std::clamp(_speed.X, -exitCap, exitCap);
			} else {
				// Not controllable in a tube, so weapons are disabled
				StopWeaponSfx();
			}
		}
	}

	void Player::OnHandleMovement(float timeMult, bool areaWeaponAllowed, bool canJumpPrev, bool steeredBeforeMove)
	{
		if (!steeredBeforeMove) {
			UpdateRunAction();
		}

		if (_health <= 0) {
			return;
		}

		// The original gives no boost on running off a ledge, gaps are cleared by the speed cap and fall gravity alone

		if (IsBird()) {
			HandleBirdMovement(timeMult);
		} else if (!steeredBeforeMove) {
			HandleHorizontalMovement(timeMult);
		}

		if (_hitFloorTime > 0.0f) {
			_hitFloorTime -= timeMult;
		}

		if (!IsControllableForMovement()) {
			// Weapons are automatically disabled if player is not controllable
			if (_currentWeapon != WeaponType::Thunderbolt || _fireFramesLeft <= 0.0f) {
				StopWeaponSfx();
			}
			// Measured in the original: Lori can still shoot during her sidekick, Spaz can't
			if (_controllableExternal &&
				_currentSpecialMove == SpecialMoveType::Sidekick && _playerType == PlayerType::Lori) {
				HandleWeaponFire(areaWeaponAllowed);
			} else if (_controllableExternal && _specialMoveInputLeft > 0.0f &&
				(_currentSpecialMove == SpecialMoveType::Uppercut || _currentSpecialMove == SpecialMoveType::Sidekick)) {
				// The original reads the keys for the first ticks of the move, so it can still be turned and fire
				_specialMoveInputLeft -= timeMult;
				float playerMovement = _levelHandler->PlayerHorizontalMovement(this);
				if (std::abs(playerMovement) > 0.4f) {
					SetFacingLeft(playerMovement < 0.0f);
				}
				HandleWeaponFire(areaWeaponAllowed);
			}
			return;
		}

		if (!steeredBeforeMove) {
			HandleVerticalInput(timeMult, canJumpPrev);
		}

		// A buttstomp started this frame blocks the shot like the check above, or the shoot pose cancels its start
		if (_currentSpecialMove != SpecialMoveType::Buttstomp) {
			HandleWeaponFire(areaWeaponAllowed);
		}
	}

	bool Player::IsControllableForMovement() const
	{
		return (_controllable && _controllableExternal && _currentSpecialMove != SpecialMoveType::Buttstomp);
	}

	void Player::HandleVerticalInput(float timeMult, bool canJumpPrev)
	{
		if (IsBird()) {
			// HandleBirdMovement() already did everything
		} else if (_inWater || _activeModifier != Modifier::None) {
			HandleWaterAndModifierMovement(timeMult);
		} else {
			// Counted before this frame's crouch, so Down and Jump on the same tick give an ordinary jump
			if ((_currentAnimation->State & AnimState::Crouch) == AnimState::Crouch && CanJump()) {
				_crouchTime += timeMult;
			} else {
				_crouchTime = 0.0f;
			}
			HandleLookupAndCrouch(timeMult, canJumpPrev);
			HandleJump(timeMult);
			// After the jump, so a jump out of a wind-up isn't a launch
			UpdateRevUp(timeMult);
		}
	}

	void Player::UpdateRunAction()
	{
		if (PreferencesCache::ToggleRunAction) {
			if (!_runActionSeeded) {
				// Run held at level start gives no rising edge, so follow the live key until it's first seen down
				_isRunPressed = _levelHandler->PlayerActionPressed(this, PlayerAction::Run);
				_runActionSeeded = _isRunPressed;
			} else if (_levelHandler->PlayerActionHit(this, PlayerAction::Run)) {
				_isRunPressed = !_isRunPressed;
			}
		} else {
			_isRunPressed = _levelHandler->PlayerActionPressed(this, PlayerAction::Run);
		}
		if (_isRunPressed && (!_characterProfile.CanRun || _dizzyTime > 0.0f)) {
			_isRunPressed = false;
		}
	}

	bool Player::IsRevvingUp() const
	{
		// Grounded only; a wind-up is suspended in the air, but the pose isn't shown there
		return (_revUp.Wound && _revUp.WindowLeft > 0.0f && CanJump());
	}

	void Player::CancelRevUp()
	{
		// A pending light launch must be cancelled too, even with the charge spent
		if (_revUp.Charge <= 0.0f && !_revUp.Wound && _revUp.LaunchLeft <= 0.0f) {
			return;
		}

		_revUp = {};
		// Restore the duration the charge-dependent wind-up changed
		_renderer.AnimDuration = _currentAnimation->AnimDuration;
		// Only a launch lets the last press's sound play out
		StopRevUpSfx();
	}

	void Player::PlayRevUpSfx()
	{
		// Exclusive, so remote peers replace the previous instance too
#if defined(WITH_AUDIO)
		if (_revUpSound != nullptr) {
			_revUpSound->Stop();
		}
		_revUpSound = PlaySfx("RevUp"_s, RevUpSfxGain, _revUp.SfxPitch, SfxFlags::Exclusive);
#else
		// A dedicated server has no audio but still tells the peers
		PlaySfx("RevUp"_s, RevUpSfxGain, _revUp.SfxPitch, SfxFlags::Exclusive);
#endif
		_revUpSfxActive = true;
	}

	void Player::StopRevUpSfx()
	{
		// Tracked apart from the instance, which a dedicated server never has
		if (!_revUpSfxActive) {
			return;
		}
		_revUpSfxActive = false;

#if defined(WITH_AUDIO)
		_levelHandler->StopSfx(this, "RevUp"_s, _revUpSound.get());
		_revUpSound = nullptr;
#else
		_levelHandler->StopSfx(this, "RevUp"_s, nullptr);
#endif
	}

	void Player::StartWeaponSfx(WeaponType weaponType, StringView identifier, float gain, float pitch)
	{
		if (_weaponSoundType != WeaponType::Unknown) {
			return;
		}
		_weaponSoundType = weaponType;

		// Also without audio, a dedicated server still tells the peers
		SfxFlags flags = (SfxFlags::Exclusive | SfxFlags::Looping);
#if defined(WITH_AUDIO)
		_weaponSound = PlaySfx(identifier, gain, pitch, flags);
#else
		PlaySfx(identifier, gain, pitch, flags);
#endif
	}

	void Player::StopWeaponSfx()
	{
		if (_weaponSoundType == WeaponType::Unknown) {
			return;
		}

		const WeaponDefinition& definition = _levelHandler->GetWeaponDefinition(_weaponSoundType);
		String customSound = (definition.Kind == WeaponKind::Custom ? _levelHandler->GetWeapons().GetFireSoundIdentifier(definition.GetCustom().Fire) : String());
		StringView identifier = (!customSound.empty() ? StringView(customSound)
			: (_weaponSoundType == WeaponType::Thunderbolt ? "WeaponThunderbolt"_s : "WeaponToaster"_s));
		_weaponSoundType = WeaponType::Unknown;

#if defined(WITH_AUDIO)
		_levelHandler->StopSfx(this, identifier, _weaponSound.get());
		_weaponSound = nullptr;
#else
		_levelHandler->StopSfx(this, identifier, nullptr);
#endif
	}

	void Player::ApplyRevUpLaunch()
	{
		PlaySfx("RevUpLaunch"_s);
		// The last press's sound plays out
		_revUpSfxActive = false;
		_speed.X = _revUp.PendingSpeed;
		_externalForce.X = 0.0f;
		_keepRunningTime = RevUpKeepRunningTime;
		// Its own kind of carry, see @ref _revUpCarry
		_springCarry = false;
		_hPoleCarry = false;
		_revUpCarry = true;
		// The dash grace makes the hold end with a snap to the walk cap (Reforged decays instead)
		_dashGraceLeft = RevUpKeepRunningTime + 2.0f;
		_revUp.LaunchLeft = 0.0f;
		_revUp.PendingSpeed = 0.0f;
	}

	void Player::UpdateRevUp(float timeMult)
	{
		// A light launch waits through its animation phases first; counted before anything else so taps can't restart it
		if (_revUp.LaunchLeft > 0.0f) {
			float before = _revUp.LaunchLeft;
			_revUp.LaunchLeft -= timeMult;
			// Wait for the RevUp base pose, or the transition gets cancelled the next frame
			if (!_revUp.Started && (_currentAnimation->State & AnimState::RevUp) == AnimState::RevUp) {
				_revUp.Started = true;
				SetPlayerTransition(AnimState::TransitionRevUpStart, true, false, SpecialMoveType::None);
			}
			// The end animation goes in after the start animation and the loop have had their time
			if (before > RevUpEndTime && _revUp.LaunchLeft <= RevUpEndTime) {
				SetPlayerTransition(AnimState::TransitionRevUpEnd, true, false, SpecialMoveType::None);
			}
			if (_revUp.LaunchLeft <= 0.0f) {
				ApplyRevUpLaunch();
			}
			return;
		}

		// Standing still with nothing else going on; holding a direction abandons the wind-up
		bool eligible = (_controllable && _controllableExternal && !_isLifting &&
			_suspendType == SuspendType::None &&
			_activeModifier == Modifier::None && !_inWater && _dizzyTime <= 0.0f &&
			std::abs(_levelHandler->PlayerHorizontalMovement(this)) <= 0.4f &&
			std::abs(_speed.X) < 1.0f && _characterProfile.CanRun);

		// Leaving the ground suspends a wind-up (some levels rely on it), a buttstomp may carry it down too
		bool airborne = !CanJump();
		bool specialMoveOk = (_currentSpecialMove == SpecialMoveType::None ||
			(airborne && _currentSpecialMove == SpecialMoveType::Buttstomp));
		if (!eligible || !specialMoveOk) {
			CancelRevUp();
			return;
		}
		if (airborne) {
			// Frozen until landing
			return;
		}

		// The button's edge, not `_isRunPressed`, which flips with `ToggleRunAction`
		bool runHit = _levelHandler->PlayerActionHit(this, PlayerAction::Run);
		if (runHit) {
			_revUp.Charge += RevUpChargeGainTap;
			_revUp.HeldCharge = 0.0f;
			_revUp.Presses++;
			_revUp.WindowLeft = RevUpTapWindow;
		} else if (_levelHandler->PlayerActionPressed(this, PlayerAction::Run)) {
			// Holding adds too, up to a cap per press
			float gain = std::min(RevUpChargeGainHeld * timeMult, RevUpChargeHeldCap - _revUp.HeldCharge);
			if (gain > 0.0f) {
				_revUp.Charge += gain;
				_revUp.HeldCharge += gain;
			}
			_revUp.WindowLeft = RevUpTapWindow;
		} else if (_revUp.Charge > 0.0f) {
			_revUp.Charge = std::max(_revUp.Charge - RevUpChargeDecay * timeMult, 0.0f);
			if (_revUp.Armed) {
				_revUp.WindowLeft -= timeMult;
			}
		}

		// Armed gives a light launch on release; past the second threshold the wind-up pose appears
		if (_revUp.Charge >= RevUpChargeLightThreshold && _revUp.Presses >= RevUpPressesRequired) {
			_revUp.Armed = true;
		}
		if (!_revUp.Wound) {
			if (_revUp.Armed && _revUp.Charge >= RevUpChargeThreshold) {
				_revUp.Wound = true;
			} else if (!_revUp.Armed || _revUp.WindowLeft > 0.0f) {
				// Not yet, or still being fed; the charge bleeds away
				if (_revUp.Charge <= 0.0f) {
					CancelRevUp();
				}
				return;
			}
			// Armed but never wound up and tapping stopped - fall through to the light launch
		}

		// Charge follows the time spent revving, not the tap count
		if (_revUp.Wound) {
			_revUp.ChargeTime += timeMult;
		}
		float charge = std::min(_revUp.ChargeTime / RevUpFullChargeTime, 1.0f);

		if (_revUp.Wound && _revUp.WindowLeft > 0.0f) {
			// The looping pose is chosen in UpdateAnimation(); the start transition waits for it to be the base state
			if (!_revUp.Started && (_currentAnimation->State & AnimState::RevUp) == AnimState::RevUp) {
				_revUp.Started = true;
				SetPlayerTransition(AnimState::TransitionRevUpStart, true, false, SpecialMoveType::None);
			}
			// Measured in the original: the wind-up speeds up 3.5x by full charge; not during a transition
			if (_currentTransition == nullptr && (_currentAnimation->State & AnimState::RevUp) == AnimState::RevUp) {
				_renderer.AnimDuration = _currentAnimation->AnimDuration / (1.0f + charge * RevUpAnimSpeedUp);
			}

			// A sound per Run press, but at most once per pose cycle
			_revUp.SfxCooldown -= timeMult;
			if (runHit) {
				if (_revUp.SfxCooldown <= 0.0f) {
					PlayRevUpSfx();
					auto* revUpAnim = _metadata->FindAnimation(AnimState::RevUp);
					float cycleTicks = (revUpAnim != nullptr ? revUpAnim->AnimDuration / FrameTimer::SecondsPerFrame : 0.0f);
					_revUp.SfxCooldown = cycleTicks / (1.0f + charge * RevUpAnimSpeedUp);
				}
				// Every press raises the pitch, even ones swallowed by the cooldown
				_revUp.SfxPitch = std::min(_revUp.SfxPitch + RevUpSfxPitchStep, RevUpSfxMaxPitch);
			}

			// Sparks quicken with the pose
			_revUpSparkCooldown -= timeMult;
			if (_revUpSparkCooldown <= 0.0f) {
				_revUpSparkCooldown = RevUpSparkInterval / (1.0f + charge * RevUpAnimSpeedUp);
				EmitRevUpSparks(_levelHandler, _metadata, _pos, _renderer.GetLayer(), IsFacingLeft(), charge);
			}
			return;
		}

		// Tapping stopped - launch like a horizontal spring in the facing direction; held keys don't steer it
		float launchSpeed = lerp(RevUpMinLaunchSpeed, RevUpMaxLaunchSpeed, charge);
		// Cleared before the transition, so UpdateAnimation() releases the rev-up pose
		bool wasWound = _revUp.Wound;
		_revUp = {};
		_revUp.PendingSpeed = (IsFacingLeft() ? -launchSpeed : launchSpeed);
		if (wasWound) {
			// Measured: the full wind-up moves when its end animation begins
			ApplyRevUpLaunch();
		} else {
			// The light case moves off when all three phases end
			_revUp.LaunchLeft = RevUpStartTime + RevUpLightMidTime + RevUpEndTime;
		}
		_wasActivelyPushing = false;
		_renderer.AnimDuration = _currentAnimation->AnimDuration;

		// The base state is held at RevUp during the animations, so the transitions can stay cancellable
		if (wasWound) {
			_revUp.EndLeft = RevUpEndTime;
			SetPlayerTransition(AnimState::TransitionRevUpEnd, true, false, SpecialMoveType::None);
		} else {
			// Never wound up: play start, loop and end now; the end is fired from the countdown above
			_revUp.EndLeft = RevUpStartTime + RevUpLightMidTime + RevUpEndTime;
		}
	}

	float Player::UpdateRemoteRevUp(ILevelHandler* levelHandler, Metadata* metadata, Vector2f pos,
		std::uint16_t baseLayer, bool facingLeft, float timeMult, float& revUpTime, float& sparkCooldown)
	{
		// Without the spark animation it's not a player
		if (metadata == nullptr || metadata->FindAnimation((AnimState)0x4F000010) == nullptr) {
			return 1.0f;
		}

		// Same as UpdateRevUp(), off the receiver's own clock, which gives the identical charge
		revUpTime += timeMult;
		float charge = std::min(revUpTime / RevUpFullChargeTime, 1.0f);

		sparkCooldown -= timeMult;
		if (sparkCooldown <= 0.0f) {
			sparkCooldown = RevUpSparkInterval / (1.0f + charge * RevUpAnimSpeedUp);
			EmitRevUpSparks(levelHandler, metadata, pos, baseLayer, facingLeft, charge);
		}

		return (1.0f + charge * RevUpAnimSpeedUp);
	}

	void Player::EmitRevUpSparks(ILevelHandler* levelHandler, Metadata* metadata, Vector2f pos,
		std::uint16_t baseLayer, bool facingLeft, float charge)
	{
		// Debris rather than an explosion, since sparks need velocity and gravity
		auto tilemap = levelHandler->TileMap();
		if (tilemap == nullptr || metadata == nullptr) {
			return;
		}

		auto* res = metadata->FindAnimation((AnimState)0x4F000010); // RevUpSpark
		if (res == nullptr || res->Base->TextureDiffuse == nullptr) {
			return;
		}

		auto& resBase = res->Base;
		Vector2i texSize = resBase->TextureDiffuse->GetSize();
		// Away from the direction the player is trying to go
		float back = (facingLeft ? 1.0f : -1.0f);
		std::int32_t count = 1 + Random().Fast(0, 2 + (std::int32_t)(charge * 2.0f));

		for (std::int32_t i = 0; i < count; i++) {
			// A shallow backwards spray, faster the harder the wind-up
			float speed = Random().FastFloat(1.44f, 2.88f) * (1.0f + charge);
			float spread = Random().FastFloat(-0.6f, 0.2f);
			float sinSpread, cosSpread;
			sincosApprox(spread, sinSpread, cosSpread);
			Vector2f dir = Vector2f(back * cosSpread, -std::abs(sinSpread) * 0.5f - Random().FastFloat(0.05f, 0.25f));
			float size = Random().FastFloat(1.5f, 3.0f);

			Tiles::TileMap::DestructibleDebris spark = {};
			// Just behind the heel, with little scatter
			spark.Pos = Vector2f(pos.X + back * (RevUpSparkOffsetBack + Random().FastFloat(0.0f, 2.0f)),
				pos.Y + 22.0f + RevUpSparkOffsetY);
			spark.Depth = baseLayer - 2;
			spark.Size = Vector2f(size, size);
			spark.Speed = dir * speed;
			// Gravity only, so a bounce keeps its horizontal speed
			spark.Acceleration = Vector2f(0.0f, 0.22f);

			spark.Scale = 1.0f;
			spark.ScaleSpeed = -0.004f;
			spark.Alpha = 1.0f;
			// Fades slowly to survive a bounce, paced to the lifetime below
			spark.AlphaSpeed = Random().FastFloat(-0.016f, -0.011f);
			spark.Angle = Random().FastFloat(0.0f, fRadAngle360);
			spark.AngleSpeed = Random().FastFloat(-0.4f, 0.4f);

			spark.Time = 48.0f;
			// Settles after two or three hops
			spark.Elasticity = 0.45f;

			std::int32_t frame = Random().Fast(0, std::max<std::int32_t>(1, resBase->FrameCount));
			Recti frameRect = resBase->GetFrameRect(frame);
			Vector2i frameOffset = resBase->GetFrameOffset(frame);
			// Otherwise a trimmed frame is stretched across its whole cell
			spark.FrameOffset = Vector2f((float)frameOffset.X, (float)frameOffset.Y);
			spark.TexScaleX = (float(frameRect.W) / float(texSize.X));
			spark.TexBiasX = (float(frameRect.X) / float(texSize.X));
			spark.TexScaleY = (float(frameRect.H) / float(texSize.Y));
			spark.TexBiasY = (float(frameRect.Y) / float(texSize.Y));

			spark.DiffuseTexture = resBase->TextureDiffuse.get();
			spark.PaletteOffset = (((resBase->Flags & Resources::GenericGraphicResourceFlags::Indexed) == Resources::GenericGraphicResourceFlags::Indexed) ? (std::int32_t)res->PaletteOffset : -1);
			spark.Flags = Tiles::TileMap::DebrisFlags::AdditiveBlending | Tiles::TileMap::DebrisFlags::Bounce;

			tilemap->CreateDebris(spark);
		}
	}

	std::int32_t Player::GetCameraLeadDirection() const
	{
		// Measured in the original: aimed by the direction held; a special move counts as nothing held
		if (_currentSpecialMove != SpecialMoveType::None) {
			return 0;
		}
		float movement = _levelHandler->PlayerHorizontalMovement(const_cast<Player*>(this));
		if (std::abs(movement) <= 0.4f) {
			return 0;
		}
		// A run-in-place carry leads only the way it is going
		if (_revUpCarry && _keepRunningTime > 0.0f && movement * _speed.X < 0.0f) {
			return 0;
		}
		return (movement < 0.0f ? -1 : 1);
	}

	float Player::GetCameraVerticalOffset() const
	{
		// The original's only vertical lead, keyed on the move rather than the Down key
		return (_currentSpecialMove == SpecialMoveType::Buttstomp ? LegacyCameraButtstompDrop : 0.0f);
	}

	float Player::GetCameraLookOffset() const
	{
		return _lookOffset;
	}

	bool Player::ConsumeStompLanding()
	{
		bool landed = _stompLandedPending;
		_stompLandedPending = false;
		return landed;
	}

	bool Player::IsDashActive() const
	{
		// Non-Reforged reads the state the previous tick left, see UpdateDashState()
		return (_levelHandler->IsReforged() ? _isRunPressed : _dashGraceLeft > 0.0f);
	}

	bool Player::IsButtstompStarting() const
	{
		// Only its own start transition, a stomp forced by a spring can run under an unrelated one (e.g. warp-out pose)
		return (_currentSpecialMove == SpecialMoveType::Buttstomp && _currentTransition != nullptr &&
			_currentTransition->State == AnimState::TransitionButtstompStart);
	}

	Vector2f Player::GetFloorEventProbe() const
	{
		// The original reads floor events at one point ahead of the centre, not under it
		return Vector2f(_pos.X + 15.0f, _pos.Y + 24.0f);
	}

	std::int32_t Player::GetLegacyAreaTileSum(Vector2f pos, EventType eventType, std::int32_t paramIndex) const
	{
		// The original reads the tile of the given point, the one right of it and the two below them
		auto* events = _levelHandler->EventMap();
		std::int32_t sum = 0;
		for (std::int32_t y = 0; y < 2; y++) {
			for (std::int32_t x = 0; x < 2; x++) {
				std::uint8_t* p;
				if (events->GetEventByPosition(pos.X + x * Tiles::TileSet::DefaultTileSize, pos.Y + y * Tiles::TileSet::DefaultTileSize, &p) == eventType) {
					sum += (paramIndex < 0 ? 1 : (std::int32_t)p[paramIndex + 1] - (std::int32_t)p[paramIndex]);
				}
			}
		}
		return sum;
	}

	void Player::MoveUpToWall(float x)
	{
		// The original adds a push to the move, which then stops at a wall instead of not happening at all
		for (float d = std::abs(x); d > 0.0f; d -= CollisionCheckStep) {
			if (MoveInstantly(Vector2f(std::copysign(d, x), 0.0f), MoveType::Relative)) {
				break;
			}
		}
	}

	std::int32_t Player::GetSlideStrength() const
	{
		// A floor event, applies only when standing on it
		if (!GetState(ActorState::CanJump)) {
			return -1;
		}

		std::uint8_t* p;
		Vector2f floorProbe = GetFloorEventProbe();
		if (_levelHandler->EventMap()->GetEventByPosition(floorProbe.X, floorProbe.Y, &p) != EventType::ModifierSlide) {
			return -1;
		}

		// The parameter is 2 bits wide; a larger value would give a negative brake
		return std::min<std::int32_t>(p[0], 3);
	}

	std::int32_t Player::GetAccBeltStrength() const
	{
		if (!GetState(ActorState::CanJump)) {
			return 0;
		}

		std::uint8_t* p;
		Vector2f floorProbe = GetFloorEventProbe();
		if (_levelHandler->EventMap()->GetEventByPosition(floorProbe.X, floorProbe.Y, &p) != EventType::AreaHForce) {
			return 0;
		}

		// Slots 2 and 3 of `AreaHForce` are the accelerating belt, left and right
		return (std::int32_t)p[3] - (std::int32_t)p[2];
	}

	void Player::ApplyAccBelt(float timeMult)
	{
		if (_levelHandler->IsReforged()) {
			return;
		}

		float speedCap = (IsDashActive() && _playerType != PlayerType::Frog ? LegacyDashSpeed : LegacyWalkSpeed);
		std::int32_t accBelt = GetAccBeltStrength();
		if (accBelt != 0) {
			// Measured in the original: each tick adds the strength to a speed held to the walk or dash cap
			float beltSpeed = accBelt * LegacyAccBeltFactor;
			_speed.X += beltSpeed * LegacyFrameRateScale * timeMult;
			_speed.X = (accBelt < 0 ? std::max(_speed.X, beltSpeed - speedCap) : std::min(_speed.X, beltSpeed + speedCap));
		} else if (_wasOnAccBelt) {
			// Leaving one clamps like leaving a sucker tube (measured in the original)
			_speed.X = std::clamp(_speed.X, -speedCap, speedCap);
		}
		_wasOnAccBelt = (accBelt != 0);
	}

	void Player::UpdateDashState(float timeMult)
	{
		if (_levelHandler->IsReforged()) {
			return;
		}

		if (_isRunPressed) {
			// The original's run counter rises half as fast as it falls, so a short press dashes on only briefly
			_dashGraceLeft = std::min(_dashGraceLeft + timeMult * 0.5f, LegacyDashGraceTicks);
			return;
		}
		if (_dashGraceLeft <= 0.0f) {
			return;
		}

		// The original's dash keeps full speed for its grace after Run is released, then drops to the walk cap
		_dashGraceLeft -= timeMult;
		if (_dashGraceLeft <= 0.0f) {
			_dashGraceLeft = 0.0f;
			// Only the dash's own speed; launches, sidekicks, RF blasts, rolls and tubes own theirs, as does a script in noclip mode
			// (measured in JJ2+, a roll ends with its own clamp)
			if (_keepRunningTime <= 0.0f && _rfBlastLeft <= 0.0f && _currentSpecialMove != SpecialMoveType::Sidekick &&
				_noclipCarryLeft <= 0.0f && _ballCarryLeft <= 0.0f && _inTubeTime <= 0.0f && GetState(ActorState::CollideWithTileset)) {
				_speed.X = std::clamp(_speed.X, -LegacyWalkSpeed, LegacyWalkSpeed);
			}
		}
	}

	void Player::ResetRevUpState()
	{
		_revUp = {};
		_revUpSparkCooldown = 0.0f;
		StopRevUpSfx();
	}

	bool Player::IsSpecialMoveCrouchReady() const
	{
		if ((_currentAnimation->State & AnimState::Crouch) != AnimState::Crouch) {
			return false;
		}
		// Reforged fires the move on the live crouch bit
		if (_levelHandler->IsReforged()) {
			return true;
		}
		// Must be grounded, so no uppercut in mid-air; the original also wants the crouch held for 5 ticks
		return (_crouchTime * LegacyFrameRateScale >= LegacySpecialMoveCrouchTicks && CanJump());
	}

	void Player::ResetLegacyMovementState()
	{
		// Nothing of a dash, blast, kick, rise or carry survives a death or a warp
		_dashGraceLeft = 0.0f;
		_rfBlastLeft = 0.0f;
		_sidekickDistanceLeft = 0.0f;
		_sidekickTime = 0.0f;
		_jumpReleased = false;
		_riseOwnedByJump = false;
		_isSpring = false;
		_springRiseHoldLeft = 0.0f;
		_brakeHoldLeft = 0.0f;
		_poleEnteredOnSpring = false;
		_riseFromFloatUp = false;
		_inFloatUpArea = false;
		_hPoleCarry = false;
		_springCarry = false;
		_revUpCarry = false;
		_springLaunchSpeedX = 0.0f;
		_springRebuildAccel = 0.0f;
		_springHoldLeft = 0.0f;
	}

	void Player::HandleHorizontalMovement(float timeMult)
	{
		// Frozen, it slides by what it had or what pushed it; keys aren't read at all
		if (_frozenTimeLeft > 0.0f) {
			return;
		}

		UpdateHorizontalSpeed(timeMult);
		// Measured in the original: the dash state follows the speed change, so Run speeds up from the next tick
		// and the end of the grace snaps after the brake
		UpdateDashState(timeMult);
	}

	void Player::UpdateHorizontalSpeed(float timeMult)
	{
		// A pinball paddle's launch keeps its sideways speed for a few ticks, like the original
		if (_brakeHoldLeft > 0.0f) {
			float held = std::min(_brakeHoldLeft, timeMult);
			_brakeHoldLeft -= held;
			timeMult -= held;
			if (timeMult <= 0.0f) {
				return;
			}
		}

		// Measured in the original: nothing is carried under water, any speed is clamped at once and only coasts
		if (_inWater && !_levelHandler->IsReforged() && !_hPoleCarry && _inTubeTime <= 0.0f && GetState(ActorState::CollideWithTileset)) {
			_keepRunningTime = 0.0f;
			_springHoldLeft = 0.0f;
			float exitCap = (_isRunPressed ? LegacyCarryExitRunSpeed : LegacyWalkSpeed);
			if (std::abs(_speed.X) > exitCap) {
				_speed.X = std::copysign(exitCap, _speed.X);
				return;
			}
		}

		if (_keepRunningTime <= 0.0f) {
			// An RF blast owns the horizontal speed while it carries the player
			if (_rfBlastLeft > 0.0f) {
				if (!_levelHandler->IsReforged()) {
					TurnByKeys();
				}
				return;
			}
			if (!GetState(ActorState::CollideWithTileset) && _inTubeTime <= 0.0f) {
				// Noclip keeps its speed, as measured in JJ2+
				return;
			}

			bool canWalk = (_controllable && _controllableExternal && !_isLifting && _suspendType != SuspendType::SwingingVine &&
				(_playerType != PlayerType::Frog || (_levelHandler->IsReforged()
					? !_levelHandler->PlayerActionPressed(this, PlayerAction::Fire) : _frogTongueLockLeft <= 0.0f)));

			float playerMovement = _levelHandler->PlayerHorizontalMovement(this);
			float playerMovementVelocity = std::abs(playerMovement);
			// Measured in the original: Lori's kick follows the direction key, so it can be turned mid-kick
			if (!_levelHandler->IsReforged() && _playerType == PlayerType::Lori &&
				_currentSpecialMove == SpecialMoveType::Sidekick && playerMovementVelocity > 0.4f) {
				SetFacingLeft(playerMovement < 0.0f);
			}
			if (!_levelHandler->IsReforged() && _activeModifier == Modifier::Airboard) {
				// The original board: a flat push in the direction held, a coast when released, and a slow turn round
				float key = (canWalk && playerMovementVelocity > 0.4f ? (playerMovement < 0.0f ? -1.0f : 1.0f) : 0.0f);
				float facing = (IsFacingLeft() ? -1.0f : 1.0f);
				if (key != 0.0f) {
					_speed.X += LegacyAirboardAccel * timeMult * key;
					if (key != facing && _airboardTurnLeft >= LegacyAirboardTurnTime) {
						_airboardTurnLeft = LegacyAirboardTurnTime - 1.0f / LegacyFrameRateScale;
					}
				} else {
					_speed.X *= std::pow(31.0f / 32.0f, timeMult * LegacyFrameRateScale);
				}
				if (_airboardTurnLeft < LegacyAirboardTurnTime) {
					_airboardTurnLeft -= timeMult;
					if (_airboardTurnLeft <= 0.0f) {
						_airboardTurnLeft = LegacyAirboardTurnTime;
						SetFacingLeft(key != 0.0f ? key < 0.0f : !IsFacingLeft());
#if defined(WITH_AUDIO)
						_airboardTurnSound = PlayPlayerSfx("AirboardTurnStart"_s, 2.0f, 0.8f);
#endif
					}
				}
				float maxSpeed = (IsDashActive() ? LegacyDashSpeed : LegacyWalkSpeed);
				_speed.X = std::clamp(_speed.X, -maxSpeed, maxSpeed);
			} else if (IsCopterPushActive()) {
				// The keys only turn the player, the push drives the speed
				if (canWalk && playerMovementVelocity > 0.4f) {
					SetFacingLeft(_dizzyTime > 0.0f ? (playerMovement > 0.0f) : (playerMovement < 0.0f));
				}
				ApplyCopterPush(timeMult);
			} else if (_currentSpecialMove == SpecialMoveType::Buttstomp) {
				if (_levelHandler->IsReforged()) {
					_speed.X = 0.2f * playerMovement;
					if (_isRunPressed) {
						_speed.X *= 2.6f;
					}
				} else if (playerMovementVelocity > 0.4f) {
					// Measured in the original: a stomp drifts sideways at a flat rate, doubled while Run is held
					_speed.X = LegacyButtstompDriftSpeed * (playerMovement < 0.0f ? -1.0f : 1.0f);
					if (_isRunPressed) {
						_speed.X *= 2.0f;
					}
				} else {
					_speed.X = 0.0f;
				}
			} else if (canWalk && playerMovementVelocity > 0.4f) {
				SetAnimation(_currentAnimation->State & ~(AnimState::Lookup | AnimState::Crouch));
				// Up still held looks up again once the player stops, see HandleLookupAndCrouch()
				_wasUpPressed = false;

				bool wasFacingLeft = IsFacingLeft();
				bool isFacingLeft;
				if (_dizzyTime > 0.0f) {
					isFacingLeft = (playerMovement > 0.0f);
				} else {
					isFacingLeft = (playerMovement < 0.0f);
				}

				if (isFacingLeft != wasFacingLeft) {
					SetFacingLeft(isFacingLeft);
					// Reset push frames on turning, to prevent the pushing animation
					_pushFramesLeft = 0.0f;
#if defined(WITH_AUDIO)
					if (_activeModifier == Modifier::Airboard) {
						_airboardTurnSound = PlayPlayerSfx("AirboardTurnStart"_s, 2.0f, 0.8f);
					}
#endif
				}

				_isActivelyPushing = _wasActivelyPushing = true;

				// The original has one acceleration for ground and air, depending only on the dash, which a frog doesn't have
				bool canDash = (_playerType != PlayerType::Frog);
				float acceleration = (_levelHandler->IsReforged() ? Acceleration
					: (canDash && IsDashActive() ? LegacyDashAccel : LegacyWalkAccel));
				// Run speeds up from the next tick, so a frame longer than a tick spends the rest of it dashing
				bool dashStarting = (!_levelHandler->IsReforged() && canDash && !IsDashActive() && _isRunPressed);
				float frameTicks = timeMult * LegacyFrameRateScale;
				if (dashStarting && frameTicks > 1.0f) {
					acceleration = LegacyWalkAccel + (LegacyDashAccel - LegacyWalkAccel) * (frameTicks - 1.0f) / frameTicks;
				}
				// Measured in the original: a slide tile keeps pushing along the travel while the opposite key is held
				if (!_levelHandler->IsReforged() && _speed.X * (isFacingLeft ? -1.0f : 1.0f) < 0.0f) {
					std::int32_t slideStrength = GetSlideStrength();
					if (slideStrength >= 0) {
						acceleration -= (canDash && IsDashActive()
							? LegacyDashDecel - LegacySlideDashDecel + slideStrength * LegacySlideDashDecelStep
							: LegacyWalkDecel - LegacySlideWalkDecel + slideStrength * LegacySlideWalkDecelStep);
					}
				}
				// ApplyAccBelt() holds the speed on an accelerating belt, this only keeps what the belt has added
				float beltSpeed = (_levelHandler->IsReforged() ? 0.0f : std::abs(GetAccBeltStrength()) * LegacyAccBeltFactor);

				if (_dizzyTime > 0.0f || _playerType == PlayerType::Frog) {
					float dizzyCap = (_levelHandler->IsReforged() ? MaxDizzySpeed : (_dizzyTime > 0.0f ? LegacyDizzySpeed : LegacyWalkSpeed));
					_speed.X = std::clamp(_speed.X + acceleration * timeMult * (isFacingLeft ? -1 : 1), -dizzyCap * playerMovementVelocity, dizzyCap * playerMovementVelocity);
				} else if (_inShallowWater != -1 && _levelHandler->IsReforged() && _playerType != PlayerType::Lori) {
					// Slower in shallow water in Reforged, except Lori, who can't double jump
					_speed.X = std::clamp(_speed.X + acceleration * timeMult * (isFacingLeft ? -1 : 1), -MaxShallowWaterSpeed * playerMovementVelocity, MaxShallowWaterSpeed * playerMovementVelocity);
				} else {
					if (_suspendType == SuspendType::None && !_inWater && (_levelHandler->IsReforged() ? _isRunPressed
						: (IsDashActive() || (dashStarting && frameTicks > 1.0f)))) {
						float maxDashSpeed = (_levelHandler->IsReforged() ? MaxDashingSpeed : LegacyDashSpeed) + beltSpeed;
						if ((_ballCarryLeft > 0.0f || _noclipCarryLeft > 0.0f) && !_levelHandler->IsReforged()) {
							// A rolling ball keeps speeding up past the dash speed (measured in JJ2+)
							maxDashSpeed = std::max(maxDashSpeed, std::abs(_speed.X) + acceleration * timeMult);
						}
						_speed.X = std::clamp(_speed.X + acceleration * timeMult * (isFacingLeft ? -1 : 1), -maxDashSpeed * playerMovementVelocity, maxDashSpeed * playerMovementVelocity);
					} else if (_suspendType == SuspendType::Vine) {
						// The original holds still on a vine for as long as the shooting pose lasts
						if (_levelHandler->IsReforged() ? _wasFirePressed : _fireFramesLeft > 0.0f) {
							_speed.X = 0.0f;
						} else {
							// Run doubles the vine speed (measured in the original)
							float maxVineSpeed = (_levelHandler->IsReforged() ? MaxVineSpeed : LegacyVineSpeed);
							if (_isRunPressed) {
								maxVineSpeed *= (_levelHandler->IsReforged() ? 1.6f : 2.0f);
							}
							_speed.X = std::clamp(_speed.X + acceleration * timeMult * (isFacingLeft ? -1 : 1), -maxVineSpeed * playerMovementVelocity, maxVineSpeed * playerMovementVelocity);
							// Measured in the original: from 1 px/tick the speed follows the climbing pose, 1 + sin of its
							// frame (doubled with Run), and the tick's push comes on top
							if (!_levelHandler->IsReforged() && std::abs(_speed.X) >= LegacyFrameRateScale &&
								(_currentAnimation->State & AnimState::Walk) == AnimState::Walk) {
								std::int32_t frame = (_renderer.CurrentFrame - _renderer.FirstFrame) & 0x0F;
								float swing = (1.0f + std::sin(float(frame) * fPi / 8.0f)) * (_isRunPressed ? 2.0f : 1.0f);
								_speed.X = (swing * LegacyFrameRateScale + acceleration / LegacyFrameRateScale) * (isFacingLeft ? -1.0f : 1.0f);
							}
						}
					} else if (_inWater && !_levelHandler->IsReforged()) {
						// Water has its own cap and acceleration, keyed on Run; the original settles one step above the cap
						float maxWaterSpeed = LegacyWaterSpeed * (_isRunPressed ? 2.0f : 1.0f) + LegacyWaterAccelX / LegacyFrameRateScale;
						_speed.X = std::clamp(_speed.X + LegacyWaterAccelX * timeMult * (isFacingLeft ? -1 : 1), -maxWaterSpeed * playerMovementVelocity, maxWaterSpeed * playerMovementVelocity);
					} else if (_suspendType != SuspendType::Hook) {
						float maxRunSpeed = (_levelHandler->IsReforged() ? MaxRunningSpeed : LegacyWalkSpeed) + beltSpeed;
						float accelHere = acceleration;
						// A double jump out of a spring launch rebuilds speed up to the dash cap, like the original
						if (_springRebuildAccel > 0.0f && !CanJump()) {
							accelHere = _springRebuildAccel;
							maxRunSpeed = LegacyDashSpeed;
						}
						_speed.X = std::clamp(_speed.X + accelHere * timeMult * (isFacingLeft ? -1 : 1), -maxRunSpeed * playerMovementVelocity, maxRunSpeed * playerMovementVelocity);
					}
				}
				ApplyAccBelt(timeMult);

				if (CanJump()) {
					_wasUpPressed = _wasDownPressed = false;
				}
			} else if (!_levelHandler->IsReforged() && (_suspendType == SuspendType::Vine || _suspendType == SuspendType::Hook)) {
				// The original stops dead on a vine once no direction is held
				_speed.X = 0.0f;
			} else if (_inTubeTime <= 0.0f && _noclipCarryLeft <= 0.0f && _currentSpecialMove != SpecialMoveType::Sidekick) {
				// A sidekick owns its speed for its fixed distance, so it isn't braked, nor is the roll after a script's noclip mode
				float absSpeedX = std::abs(_speed.X);
				// Coast to a stop, braking harder while dashing and less on a slide tile
				float deceleration;
				if (_levelHandler->IsReforged()) {
					deceleration = Deceleration;
				} else {
					std::int32_t slideStrength = GetSlideStrength();
					if (slideStrength >= 0) {
						deceleration = (IsDashActive()
							? LegacySlideDashDecel - slideStrength * LegacySlideDashDecelStep
							: LegacySlideWalkDecel - slideStrength * LegacySlideWalkDecelStep);
					} else {
						deceleration = (IsDashActive() ? LegacyDashDecel : LegacyWalkDecel);
					}
					if (_playerType == PlayerType::Frog) {
						deceleration = LegacyFrogDecel;
					}
				}
				if (_inWater && !_levelHandler->IsReforged()) {
					// Coasting, not braking, see LegacyWaterCoast
					_speed.X = (absSpeedX < LegacyWaterCoastStop ? 0.0f : _speed.X * std::pow(LegacyWaterCoast, timeMult * LegacyFrameRateScale));
				} else {
					_speed.X = std::max((absSpeedX - deceleration * timeMult), 0.0f) * (_speed.X < 0.0f ? -1.0f : 1.0f);
				}

				ApplyAccBelt(timeMult);

				_isActivelyPushing = false;

				absSpeedX = std::abs(_speed.X);
				// Reforged only; the original never turns the player to face the way they're travelling
				if (absSpeedX > 4.0f) {
					if (_levelHandler->IsReforged()) {
						SetFacingLeft(_speed.X < 0.0f);
					}
				} else if (absSpeedX < 0.001f) {
					_wasActivelyPushing = false;
				}
			}
		} else {
			_keepRunningTime -= timeMult;

			_isActivelyPushing = _wasActivelyPushing = true;

			float absSpeedX = std::abs(_speed.X);
			if (absSpeedX > 1.0f) {
				// Out of a run-in-place or thrown by an enemy, the player can turn and shoot backwards while carried
				if (_levelHandler->IsReforged() || (!_revUpCarry && !(_hPoleCarry && _thrownCarry))) {
					SetFacingLeft(_speed.X < 0.0f);
				} else {
					TurnByKeys();
				}
			} else if (absSpeedX < 1.0f && (_levelHandler->IsReforged() || !_hPoleCarry)) {
				// Stopped, except a horizontal pole's, which holds the controls for its whole time whatever stops the player
				// (measured in JJ2+)
				_keepRunningTime = 0.0f;
			}

			// The carry ends with the same clamp as every other carry (measured in the original), not in noclip mode, where a
			// script moves the player as it wants (measured in JJ2+, a loop of tubes is left at its speed)
			if (!_levelHandler->IsReforged() && _keepRunningTime <= 0.0f && GetState(ActorState::CollideWithTileset)) {
				float exitCap = (_isRunPressed ? LegacyCarryExitRunSpeed : LegacyWalkSpeed);
				_speed.X = std::clamp(_speed.X, -exitCap, exitCap);
			}
		}
	}

	void Player::TurnByKeys()
	{
		float movement = _levelHandler->PlayerHorizontalMovement(this);
		if (std::abs(movement) > 0.4f) {
			SetFacingLeft(movement < 0.0f);
		}
	}

	bool Player::IsThrown() const
	{
		return ((_hPoleCarry && _keepRunningTime > 0.0f) || _rfBlastLeft > 0.0f);
	}

	void Player::HandleBirdMovement(float timeMult)
	{
		if (_birdChargeHitCooldown > 0.0f) {
			_birdChargeHitCooldown -= timeMult;
		}

		// A sucker tube drives the player directly, the bird included
		if (_inTubeTime > 0.0f) {
			_birdAccelX = 0.0f;
			_birdCharging = false;
			_birdChargeDirY = 0;
			return;
		}

		// Without control the bird brakes and sinks
		bool canFly = (_controllable && _controllableExternal);
		float horizontalMovement = (canFly ? _levelHandler->PlayerHorizontalMovement(this) : 0.0f);
		float verticalMovement = (canFly ? _levelHandler->PlayerVerticalMovement(this) : 0.0f);
		// Jump is a second Up key
		bool climbing = (canFly && (verticalMovement < -0.3f || _levelHandler->PlayerActionPressed(this, PlayerAction::Jump)));
		bool diving = (canFly && !climbing && verticalMovement > 0.3f);
		bool steering = (std::abs(horizontalMovement) > 0.4f);
		bool fireHeld = (canFly && _weaponAllowed && _levelHandler->PlayerActionPressed(this, PlayerAction::Fire));
		float maxSpeed = GetBirdMaxSpeed();
		float chargeMinSpeed = maxSpeed * BirdChargeMinSpeedRatio;

		// Against a wall the speed and acceleration drop to zero, as measured in JJ2+; checked here because
		// OnHitWall() is skipped while pressing into the floor
		float wallDirection = (_speed.X != 0.0f ? _speed.X : (steering ? horizontalMovement : 0.0f));
		if (wallDirection != 0.0f) {
			if (auto* tiles = _levelHandler->TileMap()) {
				AABBf ahead = AABBInner;
				float step = (wallDirection < 0.0f ? -1.0f : 1.0f);
				ahead.L += step;
				ahead.R += step;
				ahead.T += 2.0f;
				ahead.B -= 2.0f;
				TileCollisionParams wallParams = { TileDestructType::None, false };
				if (!tiles->IsTileEmpty(ahead, wallParams)) {
					_speed.X = 0.0f;
					_birdAccelX = 0.0f;
				}
			}
		}

		// The beak charge: Fire held above half the cap flies at the cap, diagonally with Up or Down. The original
		// assigns it after the move, so the last frame's decision is carried out here; a wall or lost control ends it.
		float chargeDirection = 0.0f;
		if (_birdCharging) {
			if (canFly && _currentTransition == nullptr && std::abs(_speed.X) > chargeMinSpeed) {
				chargeDirection = (_speed.X < 0.0f ? -1.0f : 1.0f);
				_speed.X = maxSpeed * chargeDirection;
				_speed.Y = (float)_birdChargeDirY * maxSpeed;
			} else {
				_birdCharging = false;
			}
		}
		// Releasing Fire ends it at once, there's no cooldown
		bool charging = (_birdCharging && fireHeld);

		// Measured in JJ2+: acceleration ramps up over four ticks (also through a turn), releasing zeroes it
		if (steering) {
			float direction = (horizontalMovement < 0.0f ? -1.0f : 1.0f);
			float target = BirdAcceleration * direction;
			float rampStep = (BirdAcceleration / BirdAccelRampTime) * timeMult;
			_birdAccelX = (_birdAccelX < target ? std::min(_birdAccelX + rampStep, target) : std::max(_birdAccelX - rampStep, target));
			_speed.X = std::clamp(_speed.X + _birdAccelX * timeMult, -maxSpeed, maxSpeed);

			// Facing turns at once, except during a charge
			bool isFacingLeft = (direction < 0.0f);
			if (!charging && isFacingLeft != IsFacingLeft()) {
				SetFacingLeft(isFacingLeft);
			}
		} else {
			_birdAccelX = 0.0f;
			_speed.X = std::max(std::abs(_speed.X) - BirdBrake * timeMult, 0.0f) * (_speed.X < 0.0f ? -1.0f : 1.0f);
		}

		// During a charge steering takes off a fixed shortfall from the cap, not a rate
		if (charging && timeMult > 0.0f) {
			float shortfall = std::max(maxSpeed - _speed.X * chargeDirection, 0.0f) / (timeMult * LegacyFrameRateScale);
			_speed.X = (maxSpeed - std::min(shortfall, maxSpeed)) * chargeDirection;
		}

		// Vertically, Up assigns a flat climb, otherwise the bird is pulled down (more with Down); no brake
		if (charging) {
			// Only the charge's own vertical speed, assigned above
		} else if (climbing) {
			_speed.Y = -BirdClimbSpeed;
		} else {
			float pull = (diving ? BirdDiveGravity : BirdSinkGravity);
			// A hurt's knock decays faster while it still carries the bird upwards
			if (_speed.Y < 0.0f && _currentTransition != nullptr && _currentTransition->State == AnimState::Hurt) {
				pull += BirdHurtRiseGravity;
			}
			_speed.Y += pull * timeMult;
		}
		if (_inFloatUpArea) {
			_speed.Y = -LegacyFloatUpSpeed;
		} else {
			_speed.Y = std::clamp(_speed.Y, -maxSpeed, maxSpeed);
		}

		// Decided on the speed after steering, like the original; the charge flies the way the bird is going
		_birdCharging = (_playerType == PlayerType::Bird && fireHeld && _currentTransition == nullptr && std::abs(_speed.X) > chargeMinSpeed);
		if (_birdCharging) {
			_birdChargeDirY = (climbing ? -1 : (diving ? 1 : 0));
			bool isFacingLeft = (_speed.X < 0.0f);
			if (isFacingLeft != IsFacingLeft()) {
				SetFacingLeft(isFacingLeft);
			}
		} else {
			_birdChargeDirY = 0;
		}

		// Sitting still on the floor perches after BirdPerchTime, any movement ends it; Fire keeps the first bird awake
		AABBf below = AABBInner;
		below.T = below.B;
		below.B += CollisionCheckStep;
		TileCollisionParams params = { TileDestructType::None, true };
		bool onFloor = !_levelHandler->IsPositionEmpty(this, below, params);
		bool still = (onFloor && !climbing && _speed.X == 0.0f && _speed.Y >= 0.0f &&
			!(_playerType == PlayerType::Bird && fireHeld));
		if (still) {
			_birdIdleTime += timeMult;
			if (!_birdPerched && _birdIdleTime >= BirdPerchTime) {
				EnterBirdPerch();
			}
		} else {
			_birdIdleTime = 0.0f;
			if (_birdPerched || _birdStanding) {
				LeaveBirdPerch();
			}
		}

		// An external push wears off like the bird's own speed
		_externalForce.Y = std::max(std::abs(_externalForce.Y) - BirdBrake * timeMult, 0.0f) * (_externalForce.Y < 0.0f ? -1.0f : 1.0f);
		_internalForceY = 0.0f;
	}

	float Player::GetBirdMaxSpeed() const
	{
		// Flies at the walk cap in both modes
		return (_levelHandler->IsReforged() ? MaxRunningSpeed : LegacyBirdSpeed);
	}

	void Player::EnterBirdPerch()
	{
		_birdPerched = true;
		_birdPose = 0;
		_birdPoseTime = 0.0f;

		// Lift onto the taller standing box as the pose changes, unless the ceiling is too low
		if (!_birdStanding) {
			TileCollisionParams params = { TileDestructType::None, true };
			_birdStanding = MoveInstantly(Vector2f(0.0f, -BirdStandingDrop), MoveType::Relative, params);
			OnUpdateHitbox();
		}
	}

	void Player::LeaveBirdPerch()
	{
		// Back to the flying box, which only shrinks from below, so nothing can end up inside a wall
		_birdPerched = false;
		_birdStanding = false;
		_birdPose = 0;
		OnUpdateHitbox();
	}

	void Player::UpdateBirdPerchPose(float timeMult)
	{
		// Perched poses play one whole animation at a time like the original; the odds are fitted, not measured
		static constexpr AnimState Poses[] = {
			AnimState::Idle, BirdPerch, BirdPerchTurnLeft, BirdPerchLookLeft, BirdPerchTurnLeftBack,
			BirdPerchTurnRight, BirdPerchLookRight, BirdPerchTurnRightBack, BirdPerchWorm
		};

		_birdPoseTime -= timeMult;
		if (_birdPose != 0 && _birdPoseTime > 0.0f) {
			return;
		}

		std::uint8_t next;
		switch (_birdPose) {
			case 2: next = 3; break;
			case 3: next = (Random().NextFloat() < 0.67f ? 3 : 4); break;
			case 5: next = 6; break;
			case 6: next = (Random().NextFloat() < 0.67f ? 6 : 7); break;
			case 4: case 7: case 8: next = 1; break;
			default: {
				// From the idle, and also as the first pose
				float r = Random().NextFloat();
				next = (r < 0.5f ? 1 : (r < 0.67f ? 2 : (r < 0.83f ? 5 : 8)));
				break;
			}
		}

		_birdPose = next;
		if (!SetAnimation(Poses[next])) {
			SetAnimation(AnimState::Idle);
		}
		// One whole cycle of the pose
		_birdPoseTime = (_currentAnimation != nullptr && _currentAnimation->AnimDuration > 0.0f
			? _currentAnimation->AnimDuration / FrameTimer::SecondsPerFrame
			: FrameTimer::FramesPerSecond);
	}

	void Player::TriggerLoriKick()
	{
		_controllable = false;
		_controllableTimeout = 40.0f;
		SetAnimation(AnimState::Uppercut);
		// Measured in the original: unlike Spaz's, her kick has no wind-up
		if (_levelHandler->IsReforged()) {
			SetPlayerTransition(AnimState::TransitionUppercutA, true, false, SpecialMoveType::Sidekick, [this]() {
				BeginLoriKick();
			});
		} else {
			// One animation for the whole kick, as the original plays it
			SetPlayerTransition(AnimState::TransitionSidekick, true, false, SpecialMoveType::Sidekick);
			BeginLoriKick();
			// Start to start, so the pause after the kick takes care of itself
			_loriKickRepeatLeft = LegacyLoriKickPeriod;
		}
	}

	void Player::UpdateLoriKickRepeat(float timeMult)
	{
		if (_loriKickRepeatLeft <= 0.0f) {
			return;
		}
		_loriKickRepeatLeft -= timeMult;
		if (_loriKickRepeatLeft > 0.0f) {
			return;
		}
		// The original repeats while Down and Jump are held, grounded only; releasing either key ends the run
		if (_playerType != PlayerType::Lori || _levelHandler->IsReforged() ||
			!_levelHandler->PlayerActionPressed(this, PlayerAction::Down) ||
			!_levelHandler->PlayerActionPressed(this, PlayerAction::Jump)) {
			_loriKickRepeatLeft = 0.0f;
			return;
		}
		// Anything else is a wait, not a cancel; a kick still finishing doesn't block the next one
		if (!_controllableExternal ||
			(_currentSpecialMove != SpecialMoveType::None && _currentSpecialMove != SpecialMoveType::Sidekick) ||
			_suspendType != SuspendType::None || _activeModifier != Modifier::None || _inWater ||
			_dizzyTime > 0.0f || !CanJump()) {
			_loriKickRepeatLeft = std::numeric_limits<float>::epsilon();
			return;
		}
		TriggerLoriKick();
	}

	void Player::BeginLoriKick()
	{
		// One shot per kick, see HandleWeaponFire()
		_loriKickShotUsed = false;

		_externalForce.X = 4.0f * (IsFacingLeft() ? -1.0f : 1.0f);
		_speed.X = (_levelHandler->IsReforged() ? 9.3f : LegacyLoriSidekickSpeed) * (IsFacingLeft() ? -1.0f : 1.0f);
		// Armed where the kick actually begins
		if (!_levelHandler->IsReforged()) {
			_sidekickDistanceLeft = LegacyLoriSidekickDistance;
			_sidekickTime = 0.0f;
		}
		// Outside Reforged her kick stays grounded so it follows slopes, like the original
		if (_levelHandler->IsReforged()) {
			// Otherwise the player would count as grounded when the dash ends in mid-air
			SetState(ActorState::CanJump, false);
			SetState(ActorState::ApplyGravitation, false);
		}
	}

	void Player::HandleWaterAndModifierMovement(float timeMult)
	{
		// Measured in the original: Up climbs, Down descends at a fixed speed, otherwise brake then fall; no hovering.
		// The lizard copter measures the same.
		bool legacyFlight = (!_inWater && !_levelHandler->IsReforged() &&
			(_activeModifier == Modifier::Copter || _activeModifier == Modifier::LizardCopter));
		if (legacyFlight) {
			float verticalMovement = _levelHandler->PlayerVerticalMovement(this);
			float keySpeed = LegacyFlyKeySpeed * (IsDashActive() ? 2.0f : 1.0f);
			if (verticalMovement >= -0.3f) {
				_flyClimbSpeed = -LegacyFlyClimbDelay;
			}
			if (_inFloatUpArea && verticalMovement <= 0.3f) {
				// The field drives the climb, see OnHandleAreaEvents()
			} else if (verticalMovement < -0.3f) {
				// Assigned like the descent, so it turns a fall at once, only what builds up on top of it accelerates
				_flyClimbSpeed += LegacyFlyRiseAccel * timeMult;
				_speed.Y = std::max<float>(-(keySpeed + _flyClimbSpeed), -LegacyVerticalSpeedLimit);
			} else if (verticalMovement > 0.3f) {
				// Assigned, not accelerated towards
				_speed.Y = keySpeed + LegacyFlyFallAccel / LegacyFrameRateScale;
			} else if (_speed.Y < 0.0f) {
				// Held/released brake like a jump, clamped at zero
				float brake = (_levelHandler->PlayerActionPressed(this, PlayerAction::Jump)
					? LegacyFlyRiseBrakeHeld : LegacyFlyRiseBrake);
				_speed.Y = std::min(_speed.Y + brake * timeMult, 0.0f);
			} else {
				_speed.Y = std::min(_speed.Y + LegacyFlyFallAccel * timeMult, LegacyFlyTerminalSpeed);
			}
			// No early return, the jump-off below must run too
		} else if (_inWater && !_levelHandler->IsReforged()) {
			// Water always pulls down and the stroke is added to it, so holding nothing sinks slowly.
			// A float-up field is left alone, since OnHandleAreaEvents() already assigned the rise.
			if (!_inFloatUpArea) {
				float playerMovement = _levelHandler->PlayerVerticalMovement(this);
				float playerMovementVelocity = std::abs(playerMovement);
				float accel = LegacyWaterGravity;
				float max = LegacyWaterSpeed;
				if (playerMovementVelocity > 0.3f) {
					float runMult = (_isRunPressed ? 2.0f : 1.0f);
					accel += LegacyWaterAccelY * runMult * (playerMovement > 0.0f ? 1.0f : -1.0f);
					max *= runMult * playerMovementVelocity;
				}
				// The cap is one net acceleration step above nominal, which gives the original's asymmetry; one tick's
				// step as a speed, so the acceleration scale comes off once
				max += std::abs(accel) / LegacyFrameRateScale;
				_speed.Y = std::min<float>(_speed.Y + accel * timeMult, max);
				// Measured in the original: without a key nothing cuts a rise, e.g., one of a spring
				if (playerMovementVelocity > 0.3f) {
					_speed.Y = std::max<float>(_speed.Y, -max);
				}
				// Standing on the bottom means no vertical speed
				if (_speed.Y > 0.0f && GetState(ActorState::CanJump)) {
					_speed.Y = 0.0f;
				}
			}
			// The original lets a swimmer near the surface jump out of the water, launched harder than off the ground
			if (_levelHandler->PlayerActionPressed(this, PlayerAction::Jump) &&
				_pos.Y < _levelHandler->GetPlayerWaterLevel() + LegacyWaterJumpDepth) {
				_inWater = false;
				_speed.Y = -(_jumpStrength + LegacyWaterJumpBoost);
				// The original gives the double jump and the copter back with it
				ResetAirJumps();
				_jumpReleased = false;
				_riseFromFloatUp = false;
				_riseOwnedByJump = true;
				_wasJumpPressed = true;
				SetState(ActorState::ApplyGravitation, true);
				_renderer.SetRotation(0.0f);
				SetAnimation(AnimState::Jump);
			}
		} else if (!_inWater && !_levelHandler->IsReforged() && _activeModifier == Modifier::Airboard) {
			// The original board: Up and Down push at a flat rate with gravity already folded in, otherwise it sinks slowly
			float vertical = _levelHandler->PlayerVerticalMovement(this);
			bool boost = IsDashActive();
			bool climbing = (vertical < -0.3f);
			bool diving = (vertical > 0.3f);
			float accel;
			if (climbing) {
				accel = -LegacyAirboardClimb - (boost ? LegacyAirboardRunBonus : 0.0f);
			} else if (diving) {
				accel = LegacyAirboardDive + (boost ? LegacyAirboardRunBonus : 0.0f);
			} else {
				accel = (_speed.Y < 0.0f ? LegacyAirboardSinkRising : LegacyAirboardSink);
			}
			// As in water, the speed ends one step past the cap
			float cap = (climbing || diving ? (boost ? 4.0f : 2.0f) : 1.0f) * LegacyFrameRateScale + std::abs(accel) / LegacyFrameRateScale;

			// Measured in the original: a rise is braked like a jump's unless Jump is held
			bool braked = (_speed.Y < -0.25f * LegacyFrameRateScale && !_isSpring && !_levelHandler->PlayerActionPressed(this, PlayerAction::Jump));
			bool fast = (_speed.Y < -LegacyRiseBrakeEaseSpeed);
			if (braked) {
				accel += (fast ? LegacyRiseGravityReleased : LegacyRiseGravityReleasedNearApex) - LegacyRiseGravity;
			}
			float speedY = _speed.Y + accel * timeMult;
			if (braked && climbing && !boost && fast != (speedY < -LegacyRiseBrakeEaseSpeed)) {
				// The brake and the climb balance here
				speedY = -LegacyAirboardClimbSpeed;
			}
			_speed.Y = std::min<float>(speedY, cap);
			if (climbing || diving) {
				_speed.Y = std::max<float>(_speed.Y, -cap);
			}
		} else {
			float playerMovement = _levelHandler->PlayerVerticalMovement(this);
			float playerMovementVelocity = std::abs(playerMovement);
			if (playerMovementVelocity > 0.3f) {
				float mult, max;
				switch (_activeModifier) {
					case Modifier::Airboard: mult = (playerMovement > 0 ? 1.0f : -0.2f); max = MaxRunningSpeed; break;
					case Modifier::LizardCopter: mult = (playerMovement > 0 ? 2.0f : -4.0f); max = (playerMovement > 0 ? MaxRunningSpeed : 2.0f * MaxRunningSpeed); break;
					default: mult = (playerMovement > 0 ? 1.0f : -1.0f); max = MaxRunningSpeed; break;
				}

				_speed.Y = std::clamp(_speed.Y + Acceleration * timeMult * mult, -max * playerMovementVelocity, max * playerMovementVelocity);
			} else {
				_speed.Y = std::max((std::abs(_speed.Y) - Deceleration * timeMult), 0.0f) * (_speed.Y < 0.0f ? -1.0f : 1.0f);
			}
		}

		if (_activeModifier == Modifier::LizardCopter && _levelHandler->PlayerActionHit(this, PlayerAction::Jump)) {
			// Jump off the copter
			SetModifier(Modifier::None);
			// Don't trigger buttstomp or copter ears
			_wasDownPressed = true;
			_wasJumpPressed = true;
		}
	}

	void Player::HandleLookupAndCrouch(float timeMult, bool canJumpPrev)
	{
		// The original swaps Up and Down while dizzy instead of disabling them
		bool legacyDizzy = (_dizzyTime > 0.0f && !_levelHandler->IsReforged());
		PlayerAction upAction = (legacyDizzy ? PlayerAction::Down : PlayerAction::Up);
		PlayerAction downAction = (legacyDizzy ? PlayerAction::Up : PlayerAction::Down);
		PlayerAction stompAction = (legacyDizzy ? PlayerAction::Up : PlayerAction::Buttstomp);

		// Look-up
		if (_levelHandler->PlayerActionPressed(this, upAction)) {
			if (!_wasUpPressed && (_dizzyTime <= 0.0f || legacyDizzy)) {
				// Check also previous CanJump to avoid animation glitches on Springs
				// No direction held, or walking into a wall would drop and retake the pose every frame
				if (((canJumpPrev && CanJump()) || (_suspendType != SuspendType::None && _suspendType != SuspendType::SwingingVine)) && !_isLifting &&
					std::abs(_speed.X) < std::numeric_limits<float>::epsilon() && std::abs(_levelHandler->PlayerHorizontalMovement(this)) <= 0.4f) {
					_wasUpPressed = true;

					SetAnimation(AnimState::Lookup | (_currentAnimation->State & AnimState::Hook));
				}
			}
		} else if (_wasUpPressed) {
			_wasUpPressed = false;

			SetAnimation(_currentAnimation->State & ~AnimState::Lookup);
		}

		// The original drops the crouch on leaving the ground, so no uppercut can start in mid-air
		if (!_levelHandler->IsReforged() && !CanJump() && _currentSpecialMove == SpecialMoveType::None &&
			(_currentAnimation->State & AnimState::Crouch) == AnimState::Crouch) {
			SetAnimation(_currentAnimation->State & ~AnimState::Crouch);
			// Measured in the original: a crouch carried off a ledge turns into a buttstomp on that tick
			_wasDownPressed = false;
		}

		// Crouch / Buttstomp - different bindings on the ground and in the air
		if (_levelHandler->PlayerActionPressed(this, CanJump() ? downAction : stompAction)) {
			if (_suspendType == SuspendType::SwingingVine) {
				// TODO: Swinging vine
			} else if (_suspendType != SuspendType::None) {
				// Jump off vine/hook
				if (IsContinuousJumpAllowed() || _levelHandler->PlayerActionHit(this, CanJump() ? downAction : stompAction)) {
					_wasDownPressed = true;

					MoveInstantly(Vector2f(0.0f, 4.0f), MoveType::Relative | MoveType::Force);
					_suspendType = SuspendType::None;
					// Short enough to still catch a vine two tiles below, like the original
					_suspendTime = VineDropCooldown;

					SetState(ActorState::ApplyGravitation, true);
					// The original assigns a drop speed rather than releasing into free fall
					if (!_levelHandler->IsReforged()) {
						_speed.Y = LegacyVineDropSpeed;
					}
				}
			} else if (_dizzyTime <= 0.0f || legacyDizzy) {
				// Check also previous CanJump to avoid animation glitches on Springs
				if (canJumpPrev && CanJump()) {
					// Down abandons a wind-up
					CancelRevUp();
					// The original crouches once no direction is held, even while sliding; spring and run-in-place
					// carries refuse it for their whole length, a pole only for a while
					bool canCrouch = (_levelHandler->IsReforged()
						? std::abs(_speed.X) < std::numeric_limits<float>::epsilon()
						: (std::abs(_levelHandler->PlayerHorizontalMovement(this)) <= 0.4f &&
							!((_springCarry || _revUpCarry) && _keepRunningTime > 0.0f) &&
							// The carry counts down only once control is back
							!(_hPoleCarry && _keepRunningTime > HPoleKeepRunningTime - (LegacyHPoleCrouchBlockTime - PoleLaunchControlTimeout))));
					if (!_isLifting && canCrouch) {
						_wasDownPressed = true;
						if (_fireFramesLeft > 0.0f) {
							SetAnimation(AnimState::Crouch | AnimState::Shoot);
						} else {
							SetAnimation(AnimState::Crouch);
						}
					}
				} else if (!CanJump() && !_wasDownPressed && _playerType != PlayerType::Frog) {
					_wasDownPressed = true;

					// A stomp out of a run-in-place costs a quarter of the launch speed (from play reports, not measured)
					if (!_levelHandler->IsReforged() && _revUpCarry && _keepRunningTime > 0.0f) {
						float cost = RevUpMaxLaunchSpeed * LegacyRevUpButtstompCostFraction;
						_speed.X = (_speed.X > 0.0f
							? std::max(_speed.X - cost, 0.0f)
							: std::min(_speed.X + cost, 0.0f));
					} else {
						_speed.X = 0.0f;
					}
					_speed.Y = (_levelHandler->IsReforged() ? 0.0f : LegacyButtstompHoverSpeed);
					_internalForceY = 0.0f;
					_externalForce.Y = 0.0f;
					SetState(ActorState::ApplyGravitation, false);
					SetAnimation(AnimState::Buttstomp);
					SetPlayerTransition(AnimState::TransitionButtstompStart, true, false, SpecialMoveType::Buttstomp, [this]() {
						// Measured in the original, the same for all characters
						_speed.Y = (_levelHandler->IsReforged() ? 9.0f : LegacyButtstompSpeed);
						_stompDiveStartY = _pos.Y;
						SetState(ActorState::ApplyGravitation, true);
						SetAnimation(AnimState::Buttstomp);
						PlaySfx("Buttstomp"_s, 1.0f, 0.8f);
						PlaySfx("Buttstomp2"_s);
					});
					// The metadata's start transition is shorter than the original's hover
					if (!_levelHandler->IsReforged() && _currentTransition != nullptr &&
						_currentTransition->State == AnimState::TransitionButtstompStart && _renderer.AnimDuration > 0.0f) {
						_renderer.AnimTime *= LegacyButtstompHoldTime / _renderer.AnimDuration;
						_renderer.AnimDuration = LegacyButtstompHoldTime;
					}
				}
			}
		} else if (_wasDownPressed) {
			_wasDownPressed = false;

			SetAnimation(_currentAnimation->State & ~AnimState::Crouch);
		}
	}

	void Player::HandleJump(float timeMult)
	{
		// The original reads no jump while a horizontal pole or a blast carries the player (measured in JJ2+, a press on the way is lost)
		bool jumpBlockedByCarry = (!_levelHandler->IsReforged() && IsThrown());
		if (_liftJumpLeft > 0.0f) {
			// The original's player who threw another one up follows with a small hop, at the latest after the dip
			bool jumpHeld = _levelHandler->PlayerActionPressed(this, PlayerAction::Jump);
			bool wasDipping = (_liftJumpLeft > LegacyLiftJumpTicks - LegacyLiftDipTicks);
			_liftJumpLeft = (jumpHeld ? std::max<float>(_liftJumpLeft - timeMult * LegacyFrameRateScale, 0.0f) : 0.0f);
			if (!jumpHeld || (wasDipping && _liftJumpLeft <= LegacyLiftJumpTicks - LegacyLiftDipTicks)) {
				MoveInstantly(Vector2f(0.0f, -1.0f), MoveType::Relative);
				_speed.Y = -LegacyLiftHopSpeed;
				_jumpReleased = false;
				_isSpring = true;
				SetState(ActorState::CanJump, false);
			}
			jumpBlockedByCarry = true;
		}

		// Jump
		if (_levelHandler->PlayerActionPressed(this, PlayerAction::Jump)) {
			// Outside Reforged a jump only suspends a wind-up (some levels rely on it)
			if (_levelHandler->IsReforged()) {
				CancelRevUp();
			}

			// A press during a jump's rise restores the held rise gravity, see GetGravityModifier()
			if (!_levelHandler->IsReforged() && !CanJump() && _riseOwnedByJump) {
				_jumpReleased = false;
			}

			if (!_wasJumpPressed) {
				_wasJumpPressed = true;

				// Only Reforged waits between jumps, the original launches again as soon as it lands
				if (_suspendType == SuspendType::None && (_jumpTime <= 0.0f || !_levelHandler->IsReforged()) && !jumpBlockedByCarry) {
					if (_isLifting && CanJump() && _currentSpecialMove == SpecialMoveType::None) {
						SetState(ActorState::CanJump, false);
						SetAnimation(_currentAnimation->State & ~(AnimState::Lookup | AnimState::Crouch));
						_wasUpPressed = false;
						PlayPlayerSfx("Jump"_s);
						_carryingObject = nullptr;

						SetState(ActorState::IsSolidObject | ActorState::CollideWithSolidObjects, false);

						_isLifting = false;
						_controllable = false;
						_jumpTime = 12.0f;

						_speed.Y = -3.0f;
						_internalForceY = -0.88f;

						// Jumping from under another player: Reforged bumps sideways, the original throws the one on top up
						// like a spring and this one hops only after a dip, see `_liftJumpLeft`
						for (auto* other : _levelHandler->GetPlayers()) {
							if (other != this && other->_stackCarrying && other->_carryingObject == this) {
								if (_levelHandler->IsReforged()) {
									_speed.X = (_pos.X <= other->GetPos().X ? -1.0f : 1.0f) * PlayerBumpMinSeparationSpeed;
								} else {
									other->CancelCarryingObject();
									other->SetState(ActorState::CanJump, false);
									other->MoveInstantly(Vector2f(0.0f, -LegacyPlayerBoostLift), MoveType::Relative);
									other->_speed.Y = -LegacyPlayerBoostSpeed;
									other->_internalForceY = 0.0f;
									other->_externalForce.Y = 0.0f;
									other->_jumpReleased = false;
									other->_isSpring = true;

									_speed.Y = 0.0f;
									_internalForceY = 0.0f;
									_controllable = true;
									_liftJumpLeft = LegacyLiftJumpTicks;
									jumpBlockedByCarry = true;
									SetState(ActorState::CanJump, true);
								}
								break;
							}
						}

						SetTransition(AnimState::TransitionLiftEnd, false, [this]() {
							_controllable = true;
							SetState(ActorState::CollideWithSolidObjects, true);
						});
					} else {
						HandleSpecialJump(timeMult);
					}
				}
				// Reset only now, the double jump in HandleSpecialJump() reads how long the key was up
				_jumpUpTime = 0.0f;
			}
			// The original's count of ticks since the last press starts again from 15 while the copter is up
			_copterJumpTicks = ((_currentAnimation->State & AnimState::Copter) == AnimState::Copter ? LegacyCopterHeldJumpTicks : 0.0f);

			if (auto* cheshire = (_suspendType == SuspendType::SwingingVine ? runtime_cast<Environment::Cheshire>(_carryingObject) : nullptr)) {
				// Measured in the original: it only lets go, the player doesn't jump off it
				if (_levelHandler->PlayerActionHit(this, PlayerAction::Jump)) {
					cheshire->Release(this);
				}
				return;
			}

			bool isOffVine = false;
			if (_suspendType != SuspendType::None) {
				// Drop off hook/vine
				if (IsContinuousJumpAllowed() || _levelHandler->PlayerActionHit(this, PlayerAction::Jump)) {
					if (_suspendType == SuspendType::SwingingVine) {
						if (auto* vine = runtime_cast<Environment::SwingingVine>(_carryingObject)) {
							_speed.X = vine->GetReleaseSpeedX();
						}
						CancelCarryingObject();
						_springCooldown = 30.0f;
					} else {
						// Detach, or continuous jump would nudge the player up every frame while still attached
						_suspendType = SuspendType::None;
						isOffVine = true;
						// Short enough to still catch another vine above, like the original
						_suspendTime = VineDropCooldown;
						SetState(ActorState::ApplyGravitation, true);
						// The release lifts the player first; not forced, so it can't go through a ceiling
						if (!_levelHandler->IsReforged()) {
							MoveInstantly(Vector2f(0.0f, -LegacyVineJumpLift), MoveType::Relative);
						}
						// Let the jump below fire despite the cooldown of the jump that led onto the vine
						_jumpTime = 0.0f;
					}
					SetState(ActorState::CanJump, true);
					ResetAirJumps();
				}
			}

			if (!CanJump()) {
				// Extend copter time, except a counter carried over a landing
				if (_copterFramesLeft > 0.0f && !_copterCarried) {
					SetCopterFlight(GetCopterFlightTime(), IsFlyCheatActive() ? FlightType::Cheat : FlightType::Normal);
				}
			// The original jumps with Down held too (the buttstomp follows in the air), Reforged doesn't
			} else if (_currentSpecialMove == SpecialMoveType::None && (_jumpTime <= 0.0f || !_levelHandler->IsReforged()) && !jumpBlockedByCarry &&
				(!_levelHandler->IsReforged() || !_levelHandler->PlayerActionPressed(this, PlayerAction::Down))) {
				// Standard jump
				if (IsContinuousJumpAllowed() || _levelHandler->PlayerActionHit(this, PlayerAction::Jump)) {
					BeginStandardJump(timeMult, isOffVine);
				}
			}
		} else {
			_jumpUpTime += timeMult;
			if (_wasJumpPressed) {
				_wasJumpPressed = false;

				// Cleared in both modes, so Spaz's double jump can be shortened too
				if (_internalForceY < 0.0f) {
					_internalForceY = 0.0f;
				}

				// Releasing makes the rest of the ascent heavier, but a spring launch can't be shortened
				if (!_isSpring) {
					_jumpReleased = true;
				}

				// Releasing opens the double jump window
				_doubleJumpWindowLeft = LegacyDoubleJumpWindowTime;
			}
		}
	}

	void Player::BeginStandardJump(float timeMult, bool isOffVine)
	{
		// The sidekick's ending pose is non-cancellable, so the jump drops it by hand
		if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionUppercutEnd) {
			ForceCancelTransition();
		}

		SetState(ActorState::CanJump, false);
		_isFreefall = false;
		SetAnimation(_currentAnimation->State & (~AnimState::Lookup & ~AnimState::Crouch));
		_wasUpPressed = false;
		PlayPlayerSfx("Jump"_s);
		_jumpTime = 10.0f;
		_carryingObject = nullptr;

		// Gravity may be off because of an active copter
		SetState(ActorState::ApplyGravitation, true);
		SetState(ActorState::IsSolidObject, false);

		// A jump right after landing takes the copter's counter along, see LegacyCopterLandGrace
		if (_copterLandGraceLeft > 0.0f && _copterFramesLeft > 0.0f) {
			_copterCarried = true;
			_copterLandGraceLeft = 0.0f;
		}

		if (_levelHandler->IsReforged()) {
			_speed.Y = -3.6f - std::max(0.0f, (std::abs(_speed.X) - 4.0f) * 0.3f);
			_internalForceY = -1.02f - 0.07f * (1.0f - timeMult);
			if (_playerType == PlayerType::Lori) {
				_speed.Y *= 1.3f;
			}
			if (_jumpStrength != LegacyJumpSpeed) {
				// A jump strength a script set scales this model's launch alike
				float scale = _jumpStrength / LegacyJumpSpeed;
				_speed.Y *= scale;
				_internalForceY *= scale;
			}
		} else {
			// Measured in the original: a flat launch plus a quarter of the horizontal speed, no threshold, but not off a vine
			_speed.Y = -(_jumpStrength + (isOffVine ? 0.0f : std::abs(_speed.X) * LegacySpeedJumpScale));
			// A jump out of a run-in-place clears a tile more than an ordinary running jump
			if (_revUpCarry && _keepRunningTime > 0.0f) {
				_speed.Y -= LegacyRevUpJumpBoost;
			}
			_jumpReleased = false;
			_riseFromFloatUp = false;
			_riseOwnedByJump = true;
			// The launch tick has no gravity in the original, the move of this frame applies one
			if (!IsBird()) {
				_speed.Y -= GetGravityModifier(_levelHandler->GetGravity(), /*isRising:*/true) / LegacyFrameRateScale;
			}
		}
	}

	void Player::TryLegacyOneWayRejump(float timeMult)
	{
		// Runs after the move, because the original launches from the position the move ended on
		// No jump while a horizontal pole or a blast carries the player either, see HandleJump()
		if (!IsOnLegacyOneWayFloor() || _currentSpecialMove != SpecialMoveType::None || !_controllable ||
			IsThrown() || _levelHandler->PlayerActionPressed(this, PlayerAction::Down) ||
			!_levelHandler->PlayerActionPressed(this, PlayerAction::Jump)) {
			return;
		}
		// The platform counts as ground, so it restores the double jump too (OnHitFloor() never runs here)
		ResetAirJumps();
		// No `_jumpTime` gate, the original's chained launches come faster than the cooldown
		BeginStandardJump(timeMult);
	}

	void Player::HandleSpecialJump(float timeMult)
	{
		// Measured in the original: a special move needs the player stopped and the crouch established before
		// Jump, otherwise it's an ordinary jump (and the buttstomp follows if Down is still held).
		// StopSettleSpeed instead of 0, because our speed decays on a different curve.
		if (!_levelHandler->IsReforged() && CanJump() &&
			(_currentAnimation->State & AnimState::Crouch) == AnimState::Crouch &&
			(std::abs(_speed.X) >= StopSettleSpeed || !IsSpecialMoveCrouchReady())) {
			_wasDownPressed = false;
			BeginStandardJump(timeMult);
			return;
		}

		const CharacterProfile& profile = _characterProfile;
		if (IsSpecialMoveCrouchReady()) {
			switch (profile.GroundJump) {
				case CharacterGroundJump::Jazz: {
					_controllable = false;
					SetAnimation(AnimState::Uppercut);
					SetPlayerTransition(AnimState::TransitionUppercutA, true, true, SpecialMoveType::Uppercut, [this]() {
						if (_levelHandler->IsReforged()) {
							_externalForce.Y = -1.4f;
							_speed.Y = -2.0f;
						} else {
							// Measured in the original: a plain speed, height from gravity nearly off for a fixed time
							_speed.Y = -LegacyUppercutSpeed;
							_externalForce.Y = 0.0f;
							_uppercutTimeLeft = LegacyUppercutTicks;
						}
						// Leave the moving platform, or it zeroes the vertical speed every frame
						_carryingObject = nullptr;
						SetState(ActorState::CanJump, false);
						SetPlayerTransition(AnimState::TransitionUppercutB, true, true, SpecialMoveType::Uppercut);
					});
					SetLegacyGroundMoveWindUp();
					break;
				}
				case CharacterGroundJump::Spaz: {
					_controllable = false;
					_controllableTimeout = (_levelHandler->IsReforged() ? 60.0f : 120.0f);
					SetAnimation(AnimState::Uppercut);
					SetPlayerTransition(AnimState::TransitionUppercutA, true, false, SpecialMoveType::Sidekick, [this]() {
						_externalForce.X = 8.0f * (IsFacingLeft() ? -1.0f : 1.0f);
						_speed.X = (_levelHandler->IsReforged() ? 14.4f : LegacySpazSidekickSpeed) * (IsFacingLeft() ? -1.0f : 1.0f);
						// The dash length is counted by distance, `_controllableTimeout` overshot at low frame rates
						if (!_levelHandler->IsReforged()) {
							_sidekickDistanceLeft = LegacySpazSidekickDistance;
							_sidekickTime = 0.0f;
						}
						// Gravity is off, so nothing else would clear CanJump and the dash could end in a full jump
						SetState(ActorState::CanJump, false);
						SetState(ActorState::ApplyGravitation, false);
						SetPlayerTransition(AnimState::TransitionUppercutB, true, false, SpecialMoveType::Sidekick);
					});
					SetLegacyGroundMoveWindUp();

					PlayPlayerSfx("Sidekick"_s);
					break;
				}
				case CharacterGroundJump::Lori: {
					// She kicks repeatedly while Down and Jump are held, the repeat is timed
					TriggerLoriKick();
					break;
				}
				case CharacterGroundJump::Jump: {
					// Down stays as it was, so the jump doesn't turn into a buttstomp
					BeginStandardJump(timeMult);
					break;
				}
				default: break;
			}
		} else if (_onPinballPaddleTime <= 0.0f) {
			// On a pinball paddle the press is the paddle's, it doesn't start a copter or a double jump
			switch (profile.AirJump) {
				case CharacterAirJump::Copter: TryStartCopter(profile); break;
				case CharacterAirJump::DoubleJump: TryDoubleJump(profile, timeMult); break;
				default: break;
			}
		}
	}

	void Player::TryStartCopter(const CharacterProfile& profile)
	{
		// Outside Reforged the input runs before the move, so this is the speed at the press, as in the original
		float copterSpeedY = _speed.Y;
		bool alreadyFlying = ((_currentAnimation->State & AnimState::Copter) == AnimState::Copter);
		// The original starts the copter while falling, on a press 5 to 29 ticks after the last one, counting from 15
		// while the copter was up; the same window as the double jump, which a fall speed only seemed to set
		bool copterSpeedAllowed = (_levelHandler->IsReforged() ? copterSpeedY > 0.01f
			: (copterSpeedY > LegacyCopterEngageMinSpeed && _copterJumpTicks >= LegacyAirJumpMinUpTicks && _copterJumpTicks < LegacyAirJumpMaxUpTicks));
		bool copterTimeLeft = (_copterAirTime < profile.CopterDurationMax / LegacyFrameRateScale);
		if (copterSpeedAllowed && copterTimeLeft && !CanJump() && (_currentAnimation->State & (AnimState::Fall | AnimState::Copter)) != AnimState::Idle) {
			SetState(ActorState::ApplyGravitation, false);
			// Outside Reforged engaging only caps the descent, a slower fall winds up from there
			float descentSpeed = GetCopterDescentSpeed(profile);
			if (_levelHandler->IsReforged()) {
				_speed.Y = descentSpeed;
			} else if (alreadyFlying) {
				// A tap that keeps the ears going leaves the wind-up alone, measured at a speed of 3
			} else if (profile.CopterSpeedY >= 0.0f) {
				_speed.Y = std::min(copterSpeedY, descentSpeed);
			} else {
				// Rising ears keep the fall and brake it, see LegacyCopterAscentBrake
				_speed.Y = copterSpeedY;
			}
			_externalForce.Y = 0.0f;
			if ((_currentAnimation->State & AnimState::Copter) != AnimState::Copter) {
				SetAnimation(AnimState::Copter);
			}
			if (_copterFramesLeft <= 0.0f) {
				_copterCarried = false;
			}
			if (!_copterCarried) {
				SetCopterFlight(GetCopterFlightTime(), FlightType::Normal);
			}
#if defined(WITH_AUDIO)
			if (_copterSound == nullptr) {
				_copterSound = PlaySfx("Copter"_s, 0.6f, 1.5f);
				if (_copterSound != nullptr) {
					_copterSound->SetLooping(true);
				}
			}
#endif
		}
	}

	void Player::TryDoubleJump(const CharacterProfile& profile, float timeMult)
	{
		// Outside Reforged: not during a spring rise, only while falling (read at the start of the frame)
		// and within a window after the first press was released. Matches the original.
		bool inDoubleJumpWindow = (_levelHandler->IsReforged() ||
			(!_isSpring && _frameStartSpeedY > 0.0f && _doubleJumpWindowLeft > 0.0f && _jumpUpTime >= LegacyDoubleJumpKeyUpTime));
		if (!CanJump() && _doubleJumpCount < profile.DoubleJumpCountMax && inDoubleJumpWindow) {
			_doubleJumpCount++;
			_isFreefall = false;

			float speedX = (profile.DoubleJumpSpeedX != 0.0f
				? profile.DoubleJumpSpeedX * LegacyFrameRateScale * (IsFacingLeft() ? -1.0f : 1.0f)
				: 0.0f);
			if (_levelHandler->IsReforged()) {
				// Scaled by the vertical speed against its default of 8
				float jumpScale = profile.DoubleJumpSpeedY / CharacterProfile::GetDefault(PlayerType::Spaz).DoubleJumpSpeedY;
				_internalForceY = (-1.15f - 0.1f * (1.0f - timeMult)) * jumpScale;
				_speed.Y = (-0.6f - std::max(0.0f, (std::abs(_speed.X) - 4.0f) * 0.3f)) * jumpScale;
				_speed.X = std::clamp(_speed.X * 0.4f, -1.0f, 1.0f) + speedX;
			} else {
				// Measured in the original: a plain speed like the first jump, and the horizontal speed is dropped
				_speed.Y = profile.DoubleJumpSpeedY * LegacyFrameRateScale;
				// Measured with 5: no faster than the walk speed, or the dash speed while the dash is up
				float capX = (IsDashActive() ? LegacyDashSpeed : LegacyWalkSpeed);
				_speed.X = std::clamp(speedX, -capX, capX);
				_internalForceY = 0.0f;
				_jumpReleased = false;
				_riseFromFloatUp = false;
				_riseOwnedByJump = true;
				// No gravity on the launch tick, as in BeginStandardJump()
				_speed.Y -= GetGravityModifier(_levelHandler->GetGravity(), /*isRising:*/true) / LegacyFrameRateScale;
				// A horizontal spring's speed rebuilds instead, at a rate set by the launch speed (measured)
				if (_springLaunchSpeedX > 0.0f) {
					_springRebuildAccel = _springLaunchSpeedX * LegacyFrameRateScale / LegacySpringRebuildTicks;
					// One rebuild per launch
					_springLaunchSpeedX = 0.0f;
				}
			}

			PlayPlayerSfx("DoubleJump"_s);

			SetTransition(AnimState::Spring, false);
		}
	}

	void Player::ResetAirJumps()
	{
		_doubleJumpCount = 0;
		_copterAirTime = 0.0f;
	}

	void Player::RefreshCharacterProfile()
	{
		_characterProfile = _levelHandler->GetCharacterProfile(_playerType);
		if (_playerType == PlayerType::Frog || IsBird()) {
			// The frog and the birds have no jump moves, a script can't give them any
			CharacterProfile defaultProfile = CharacterProfile::GetDefault(_playerType);
			_characterProfile.AirJump = defaultProfile.AirJump;
			_characterProfile.GroundJump = defaultProfile.GroundJump;
		}
	}

	float Player::GetCopterDescentSpeed(const CharacterProfile& profile) const
	{
		return (_levelHandler->IsReforged() ? 1.5f : LegacyCopterDescentSpeed) * profile.CopterSpeedY;
	}

	void Player::SetLegacyGroundMoveWindUp()
	{
		// The metadata's transition is longer than the original's wind-up
		if (!_levelHandler->IsReforged() && _currentTransition != nullptr && _currentTransition->State == AnimState::TransitionUppercutA) {
			if (_renderer.AnimDuration > 0.0f) {
				_renderer.AnimTime *= LegacyGroundMoveWindUp / _renderer.AnimDuration;
			}
			_renderer.AnimDuration = LegacyGroundMoveWindUp;
		}
		_specialMoveInputLeft = (_levelHandler->IsReforged() ? 0.0f : LegacySpecialMoveInputTicks / LegacyFrameRateScale);
	}

	float Player::GetCopterFlightTime() const
	{
		return (_levelHandler->IsReforged() ? 70.0f : LegacyCopterFlightTime);
	}

	bool Player::IsCopterPushActive() const
	{
		return (_characterProfile.CopterSpeedX != 0.0f && _activeModifier == Modifier::None &&
			_suspendType == SuspendType::None && (_currentAnimation->State & AnimState::Copter) == AnimState::Copter);
	}

	void Player::ApplyCopterPush(float timeMult)
	{
		// Measured in JJ2+: the speed is brought down to the push, then a 32nd of it is added, capped by walk/dash speed
		float push = std::abs(_characterProfile.CopterSpeedX);
		float sign = (IsFacingLeft() ? -1.0f : 1.0f) * (_characterProfile.CopterSpeedX < 0.0f ? -1.0f : 1.0f);
		float along = std::min(_speed.X * sign, push * LegacyFrameRateScale) + (push / 32.0f) * LegacyFrameRateScaleSqr * timeMult;
		float cap = (_levelHandler->IsReforged()
			? (_isRunPressed ? MaxDashingSpeed : MaxRunningSpeed)
			: (IsDashActive() ? LegacyDashSpeed : LegacyWalkSpeed));
		_speed.X = std::clamp(along * sign, -cap, cap);
	}

	void Player::HandleWeaponFire(bool areaWeaponAllowed)
	{
		CarryWeaponCooldown();

		// Fire
		bool weaponInUse = false;
		// Measured in the original: no shooting while riding a pinball paddle or rolled into a ball
		bool onPinballPaddle = (!_levelHandler->IsReforged() && (_onPinballPaddleTime > 0.0f || _tubeBallPoseLeft > 0.0f));
		// Measured in the original: one shot per Lori's kick, the weapon cooldown still applies on top
		bool loriKickShotSpent = (!_levelHandler->IsReforged() && _playerType == PlayerType::Lori &&
			_currentSpecialMove == SpecialMoveType::Sidekick && _loriKickShotUsed);
		if (_weaponAllowed && areaWeaponAllowed && !onPinballPaddle && !loriKickShotSpent &&
			_levelHandler->PlayerActionPressed(this, PlayerAction::Fire)) {
			if (!_isLifting && _suspendType != SuspendType::SwingingVine && !_canPushFurther) {
				if (_playerType == PlayerType::Bird) {
					// The first bird has no shot, Fire is its beak attack in HandleBirdMovement()
				} else if (_playerType == PlayerType::Bird2) {
					if (_inventory.WeaponAmmo[(std::int32_t)_currentWeapon] != 0) {
						_wasFirePressed = true;

						bool isMissile = ((_currentWeapon == WeaponType::Seeker || _currentWeapon == WeaponType::RF || _currentWeapon == WeaponType::TNT) &&
							!IsFiringShield(_currentWeapon) && _levelHandler->GetWeaponDefinition(_currentWeapon).Kind != WeaponKind::Custom);
						bool weaponCooledDown = (_weaponCooldown <= 0.0f && (!isMissile || CanFireMissile(_currentWeapon == WeaponType::TNT ? TNTHoldInterval : RocketHoldInterval)));
						if (weaponCooledDown) {
							// Only a shot wakes a perched bird, not the held key, it shoots from its flying pose
							_birdIdleTime = 0.0f;
							if (_birdPerched || _birdStanding) {
								LeaveBirdPerch();
								SetAnimation(AnimState::Idle);
							}
						}
						// Virtual FireCurrentWeapon(), so in multiplayer the server handles it
						weaponInUse = FireCurrentWeapon(_currentWeapon);
						if (weaponInUse && weaponCooledDown) {
							_levelHandler->PlayerExecuteRumble(this, "Fire"_s);
						}
					}
				} else if (_playerType == PlayerType::Frog && !_levelHandler->IsReforged()) {
					// The original: a fresh press on the ground at any speed, spaced apart, and only walking is held back
					if (CanJump() && _frogTongueCooldown <= 0.0f && _levelHandler->PlayerActionHit(this, PlayerAction::Fire)) {
						PlayPlayerSfx("Tongue"_s, 0.8f);

						_frogTongueCooldown = LegacyFrogTongueInterval;
						_frogTongueLockLeft = LegacyFrogTongueLockTime;

						SetTransition(_currentAnimation->State | AnimState::Shoot, false);
					}
				} else if (_playerType == PlayerType::Frog) {
					if (_currentTransition == nullptr && std::abs(_speed.X) < 0.1f && std::abs(_speed.Y) < 0.1f && std::abs(_externalForce.X) < 0.1f && std::abs(_externalForce.Y) < 0.1f) {
						PlayPlayerSfx("Tongue"_s, 0.8f);

						_controllable = false;
						_controllableTimeout = 120.0f;

						SetTransition(_currentAnimation->State | AnimState::Shoot, false, [this]() {
							_controllable = true;
							_controllableTimeout = 0.0f;
						});
					}
				} else if (_inventory.WeaponAmmo[(std::int32_t)_currentWeapon] != 0) {
					_wasFirePressed = true;

					// Shooting has higher priority than pushing if object can't be moved further anymore
					_pushFramesLeft = 0.0f;

					bool weaponCooledDown = (_weaponCooldown <= 0.0f);
					weaponInUse = FireCurrentWeapon(_currentWeapon);
					if (weaponInUse) {
						// The kick's one shot is spent only when a shot really leaves, cleared in BeginLoriKick()
						if (_currentSpecialMove == SpecialMoveType::Sidekick && _playerType == PlayerType::Lori) {
							_loriKickShotUsed = true;
						}

						if (ShouldCancelTransitionOnFire()) {
							ForceCancelTransition();
						}

						SetShootingAnimation();
						// Rewind the animation, if it should be played only once
						if (weaponCooledDown) {
							if (_currentAnimation->LoopMode == AnimationLoopMode::Once) {
								_renderer.AnimTime = 0.0f;
							}
							auto rumbleEffect = (_currentWeapon == WeaponType::Toaster || _currentWeapon == WeaponType::Thunderbolt ? "FireWeak"_s : "Fire"_s);
							_levelHandler->PlayerExecuteRumble(this, rumbleEffect);
						}

						// The original holds the shooting pose until 10 ticks past the fire interval
						if (_levelHandler->IsReforged()) {
							_fireFramesLeft = 20.0f;
						} else {
							_fireFramesLeft = GetFastFireIntervalFrames() + LegacyShootPoseExtraTicks / LegacyFrameRateScale;
						}
					}
				}
			}
		} else if (_wasFirePressed) {
			_wasFirePressed = false;

			const WeaponDefinition& releasedDefinition = _levelHandler->GetWeaponDefinition(_currentWeapon);
			if (releasedDefinition.Options.Style != WeaponStyle::Capped) {
				if (releasedDefinition.Kind == WeaponKind::Custom || releasedDefinition.Options.Style == WeaponStyle::Missile) {
					_weaponCooldown = 0.0f;
				} else if (releasedDefinition.Options.Style == WeaponStyle::Normal) {
					// The original waits at most a few ticks after a release, however long a shot was due
					_weaponCooldown = std::min<float>(_weaponCooldown, FireReleaseWaitFrames);
				}
				// The same for a weapon the player switches to
				_timeSinceFire = std::max<float>(_timeSinceFire, GetFastFireIntervalFrames() - FireReleaseWaitFrames);
			}
		}

		if (_weaponSoundType != WeaponType::Unknown) {
			if (weaponInUse && _currentWeapon == _weaponSoundType) {
#if defined(WITH_AUDIO)
				if (_weaponSound != nullptr) {
					_weaponSound->SetPosition(Vector3f(_pos.X, _pos.Y, 0.8f));
				}
#endif
			} else {
				// A weapon switched while firing ends it too (needed for remote players)
				bool wasThunderbolt = (_weaponSoundType == WeaponType::Thunderbolt);
				StopWeaponSfx();

				if (wasThunderbolt) {
					PlayPlayerSfx("WeaponThunderboltEnd"_s, 0.8f);
					_levelHandler->PlayerExecuteRumble(this, "Fire"_s);
				}
			}
		}
	}

	bool Player::OnDraw(RenderQueue& renderQueue)
	{
		// A pose without a gunspot has no muzzle to put the flare on, see GetGunspotOffset()
		Vector2i gunspotOffset;
		// The blaster has a procedural flash instead where the effects are drawn, see EmitWeaponFlare()
		if (_weaponFlareTime > 0.0f && !_inWater && _currentTransition == nullptr && !_scriptHidesFlare && GetGunspotOffset(gunspotOffset) &&
			(_currentWeapon != WeaponType::Blaster || _levelHandler->GetEffects() == nullptr)) {
			auto* res = _metadata->FindAnimation(WeaponFlare);
			if (res != nullptr && res->Base->TextureDiffuse != nullptr) {
				// A recolored player has indexed anims, so the flare needs the PaletteRemap shader too
				bool flareIndexed = ((res->Base->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed);

				auto& command = _weaponFlareCommand;
				if (command == nullptr) {
					command = std::make_unique<RenderCommand>(RenderCommand::Type::Sprite);
					command->GetMaterial().SetBlendingEnabled(true);
				}

				bool shaderChanged = (flareIndexed
					? command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::PaletteRemap))
					: command->GetMaterial().SetShaderProgramType(Material::ShaderProgramType::Sprite));
				if (shaderChanged) {
					command->GetMaterial().ReserveUniformsDataMemory();
					command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::One);
					//command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);
					command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

					auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
					if (textureUniform && textureUniform->GetIntValue(0) != 0) {
						textureUniform->SetIntValue(0); // GL_TEXTURE0
					}
					if (flareIndexed) {
						auto* paletteUniform = command->GetMaterial().Uniform("uTexturePalette");
						if (paletteUniform != nullptr) {
							paletteUniform->SetIntValue(1); // GL_TEXTURE1
						}
					}
				}

				Vector2i texSize = res->Base->TextureDiffuse->GetSize();
				std::int32_t curAnimFrame = res->FrameOffset + (_weaponFlareFrame % res->FrameCount);
				Recti frameRect = res->Base->GetFrameRect(curAnimFrame);
				float texScaleX = (float(frameRect.W) / float(texSize.X));
				float texBiasX = (float(frameRect.X) / float(texSize.X));
				float texScaleY = (float(frameRect.H) / float(texSize.Y));
				float texBiasY = (float(frameRect.Y) / float(texSize.Y));

				float scaleY = std::max(_weaponFlareTime / 8.0f, 0.4f) * GetCharacterTraits(_playerType).WeaponFlareScaleY;

				bool facingLeft = IsFacingLeft();
				bool lookUp = (_currentAnimation->State & AnimState::Lookup) == AnimState::Lookup;

				float gunspotPosX, gunspotPosY;
				if (lookUp) {
					gunspotPosX = _pos.X + gunspotOffset.X * (facingLeft ? 1 : -1);
					gunspotPosY = _pos.Y - (gunspotOffset.Y - 3) - res->Base->FrameDimensions.Y;
				} else {
					gunspotPosX = _pos.X + (gunspotOffset.X - 7) * (facingLeft ? 1 : -1);
					gunspotPosY = _pos.Y - gunspotOffset.Y;
					if (facingLeft) {
						texBiasX += texScaleX;
						texScaleX *= -1.0f;
					}
				}

				if (!PreferencesCache::UnalignedViewport) {
					gunspotPosX = floorFast(gunspotPosX);
					gunspotPosY = floorFast(gunspotPosY);
				}

				auto instanceBlock = command->GetInstanceBlock();
				instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(texScaleX, texBiasX, texScaleY, texBiasY);
				// The quad is sized by the frame's own area, not the whole cell
				instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(frameRect.W, frameRect.H * scaleY);
				instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatValue(1.0f, 1.0f, 1.0f, 1.8f);

				Matrix4x4f worldMatrix = Matrix4x4f::Translation(gunspotPosX, gunspotPosY, 0.0f);
				if (lookUp) {
					worldMatrix.RotateZ(-fRadAngle90);
				}
				worldMatrix.Translate(frameRect.W * -0.5f, frameRect.H * scaleY * -0.5f, 0.0f);
				command->SetTransformation(worldMatrix);
				command->SetLayer(_renderer.GetLayer() + 2);
				command->GetMaterial().SetTexture(*res->Base->TextureDiffuse.get());
				if (flareIndexed) {
					// The default palette keeps the flare's original colors whatever the fur recolor is
					Texture* defaultPalette = ContentResolver::Get().GetPaletteTexture();
					if (defaultPalette != nullptr) {
						command->GetMaterial().SetTexture(1, *defaultPalette);
					}
					RHI::UniformCache* palOffsetUniform = instanceBlock->GetUniform(Material::PaletteOffsetUniformName);
					if (palOffsetUniform != nullptr) {
						palOffsetUniform->SetFloatValue(0.0f);
					}
				}

				renderQueue.AddCommand(command.get());
			}
		}

		if (!_scriptHidesShield) {
			DrawShield(renderQueue, _activeShield, _activeShieldTime, _metadata, _levelHandler->GetElapsedFrames(), _pos, _renderer.GetLayer(), _shieldRenderCommands);
		} else if (_scriptShield != ShieldType::None) {
			// Another shield a script draws with the player, as one far from running out
			DrawShield(renderQueue, _scriptShield, _scriptShield == _activeShield ? _activeShieldTime : 1000.0f, _metadata,
				_levelHandler->GetElapsedFrames(), _pos, _renderer.GetLayer(), _shieldRenderCommands);
		}

		return ActorBase::OnDraw(renderQueue);
	}

	void Player::SpawnSugarRushStar(ILevelHandler* levelHandler, Metadata* metadata, Vector2f pos, std::uint16_t baseLayer)
	{
		auto* tilemap = levelHandler->TileMap();
		if (tilemap == nullptr || metadata == nullptr) {
			return;
		}

		auto* res = metadata->FindAnimation(SugarRush);
		if (res == nullptr || res->Base->TextureDiffuse == nullptr) {
			return;
		}

		Vector2i texSize = res->Base->TextureDiffuse->GetSize();
		std::int32_t frame = res->FrameOffset + Random().Next(0, res->FrameCount);
		Recti frameRect = res->Base->GetFrameRect(frame);
		Vector2i frameOffset = res->Base->GetFrameOffset(frame);
		float speedX = Random().FastFloat(-4.0f, 4.0f);

		Tiles::TileMap::DestructibleDebris debris = { };
		debris.Pos = pos;
		debris.Depth = baseLayer - 2;
		debris.Size = Vector2f((float)frameRect.W, (float)frameRect.H);
		debris.FrameOffset = Vector2f(frameOffset.X + (frameRect.W - res->Base->FrameDimensions.X) * 0.5f,
			frameOffset.Y + (frameRect.H - res->Base->FrameDimensions.Y) * 0.5f);
		debris.Speed = Vector2f(speedX, Random().FastFloat(-4.0f, -2.2f));
		debris.Acceleration = Vector2f(0.0f, 0.2f);

		debris.Scale = Random().FastFloat(0.1f, 0.5f);
		debris.ScaleSpeed = -0.002f;
		debris.Angle = Random().FastFloat(0.0f, fTwoPi);
		debris.AngleSpeed = speedX * 0.04f;
		debris.Alpha = 1.0f;
		debris.AlphaSpeed = -0.018f;

		debris.Time = 160.0f;

		debris.TexScaleX = (float(frameRect.W) / float(texSize.X));
		debris.TexBiasX = (float(frameRect.X) / float(texSize.X));
		debris.TexScaleY = (float(frameRect.H) / float(texSize.Y));
		debris.TexBiasY = (float(frameRect.Y) / float(texSize.Y));

		debris.DiffuseTexture = res->Base->TextureDiffuse.get();
		// Recolor through the palette when the sprite is indexed (-1 = baked/RGBA, behavior unchanged)
		debris.PaletteOffset = (((res->Base->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed) ? (std::int32_t)res->PaletteOffset : -1);

		tilemap->CreateDebris(debris);
	}

	void Player::DrawShield(RenderQueue& renderQueue, ShieldType shieldType, float shieldTime, Metadata* metadata,
		float elapsedFrames, Vector2f pos, std::uint16_t baseLayer, std::unique_ptr<RenderCommand> (&shieldRenderCommands)[2])
	{
		// Local aliases, so the code is shared by Player::OnDraw() and RemoteActor
		auto& _shieldRenderCommands = shieldRenderCommands;
		Metadata* const _metadata = metadata;
		const Vector2f _pos = pos;
		const float _activeShieldTime = shieldTime;

		switch (shieldType) {
			case ShieldType::Fire: {
				auto* res = _metadata->FindAnimation(ShieldFire);
				if (res != nullptr && res->Base->TextureDiffuse != nullptr) {
					// The fixed-function tier draws the noise itself, over coordinates that run across several tiles
					if (res->Base->TextureDiffuse->GetWrap() != SamplerWrapping::Repeat) {
						res->Base->TextureDiffuse->SetWrap(SamplerWrapping::Repeat);
					}

					constexpr float PosMultiplier = 0.003f;
					float frames = elapsedFrames;
					float shieldAlpha = std::min(_activeShieldTime * 0.01f, 1.0f);
					float shieldScale = std::min(_activeShieldTime * 0.016f + 0.6f, 1.0f);
					float shieldSize = 70.0f * shieldScale;

					float shieldPosX = _pos.X - shieldSize * 0.5f;
					float shieldPosY = _pos.Y - shieldSize * 0.5f;

					if (!PreferencesCache::UnalignedViewport) {
						shieldPosX = floorFast(shieldPosX);
						shieldPosY = floorFast(shieldPosY);
					}

					{
						auto& command = _shieldRenderCommands[0];
						if (command == nullptr) {
							command = std::make_unique<RenderCommand>(RenderCommand::Type::Sprite);
							command->GetMaterial().SetBlendingEnabled(true);
						}

						if (command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::ShieldFire))) {
							command->GetMaterial().ReserveUniformsDataMemory();
							command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);
							command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

							auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
							if (textureUniform && textureUniform->GetIntValue(0) != 0) {
								textureUniform->SetIntValue(0); // GL_TEXTURE0
							}
						}

						auto instanceBlock = command->GetInstanceBlock();
						instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(
							frames * -0.008f + _pos.X * PosMultiplier, frames * 0.006f - sinApprox(frames * 0.006f),
							-sinApprox(frames * 0.015f), frames * 0.006f + _pos.Y * PosMultiplier);
						instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(shieldSize, shieldSize);
						instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatValue(2.0f, 2.0f, 0.8f, 0.9f * shieldAlpha);

						command->SetTransformation(Matrix4x4f::Translation(shieldPosX, shieldPosY, 0.0f));
						command->SetLayer(baseLayer - 4);
						command->GetMaterial().SetTexture(*res->Base->TextureDiffuse.get());

						renderQueue.AddCommand(command.get());
					}
					{
						auto& command = _shieldRenderCommands[1];
						if (command == nullptr) {
							command = std::make_unique<RenderCommand>(RenderCommand::Type::Sprite);
							command->GetMaterial().SetBlendingEnabled(true);
						}

						if (command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::ShieldFire))) {
							command->GetMaterial().ReserveUniformsDataMemory();
							command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);
							command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

							auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
							if (textureUniform && textureUniform->GetIntValue(0) != 0) {
								textureUniform->SetIntValue(0); // GL_TEXTURE0
							}
						}

						auto instanceBlock = command->GetInstanceBlock();
						instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(
							frames * 0.006f, sinApprox(frames * 0.006f) + _pos.Y * PosMultiplier,
							sinApprox(frames * 0.015f) + _pos.X * PosMultiplier, frames * -0.006f);
						instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(shieldSize, shieldSize);
						instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatValue(2.0f, 2.0f, 1.0f, 1.0f * shieldAlpha);

						command->SetTransformation(Matrix4x4f::Translation(shieldPosX, shieldPosY, 0.0f));
						command->SetLayer(baseLayer + 4);
						command->GetMaterial().SetTexture(*res->Base->TextureDiffuse.get());

						renderQueue.AddCommand(command.get());
					}
				}
				break;
			}
			case ShieldType::Water: {
				auto* res = _metadata->FindAnimation(ShieldWater);
				if (res != nullptr && res->Base->TextureDiffuse != nullptr) {
					float frames = elapsedFrames;
					float shieldAlpha = std::min(_activeShieldTime * 0.01f, 1.0f);
					float shieldScale = std::min(_activeShieldTime * 0.016f + 0.6f, 1.0f);

					auto& command = _shieldRenderCommands[1];
					if (command == nullptr) {
						command = std::make_unique<RenderCommand>(RenderCommand::Type::Sprite);
						command->GetMaterial().SetBlendingEnabled(true);
					}

					bool shieldIndexed = ((res->Base->Flags & GenericGraphicResourceFlags::Indexed) == GenericGraphicResourceFlags::Indexed);
					if (ContentResolver::Get().ConfigureSpriteShader(*command, shieldIndexed)) {
						// Water shield blends additively
						command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::One);
					}

					Vector2i texSize = res->Base->TextureDiffuse->GetSize();
					std::int32_t curAnimFrame = res->FrameOffset + ((std::int32_t)(frames * 0.24f) % res->FrameCount);
					Recti frameRect = res->Base->GetFrameRect(curAnimFrame);
					Vector2i frameOffset = res->Base->GetFrameOffset(curAnimFrame);
					float texScaleX = (float(frameRect.W) / float(texSize.X));
					float texBiasX = (float(frameRect.X) / float(texSize.X));
					float texScaleY = (float(frameRect.H) / float(texSize.Y));
					float texBiasY = (float(frameRect.Y) / float(texSize.Y));

					// The quad is sized by the frame, but the cell is centered on the player, or the shield would wobble
					float shieldPosX = _pos.X + (frameOffset.X - res->Base->FrameDimensions.X * 0.5f) * shieldScale;
					float shieldPosY = _pos.Y + (frameOffset.Y - res->Base->FrameDimensions.Y * 0.5f) * shieldScale;

					if (!PreferencesCache::UnalignedViewport) {
						shieldPosX = floorFast(shieldPosX);
						shieldPosY = floorFast(shieldPosY);
					}

					auto instanceBlock = command->GetInstanceBlock();
					instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(texScaleX, texBiasX, texScaleY, texBiasY);
					instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(frameRect.W * shieldScale, frameRect.H * shieldScale);
					instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatValue(1.0f, 1.0f, 1.0f, shieldAlpha);

					command->SetTransformation(Matrix4x4f::Translation(shieldPosX, shieldPosY, 0.0f));
					command->SetLayer(baseLayer + 4);
					// Use the default palette (offset 0) so the shield keeps its own colors, not the player's fur recolor
					ContentResolver::Get().BindSpritePalette(*command, *res->Base->TextureDiffuse.get(), shieldIndexed, res->PaletteOffset);

					renderQueue.AddCommand(command.get());
				}
				break;
			}
			case ShieldType::Lightning: {
				auto* res = _metadata->FindAnimation(ShieldLightning);
				if (res != nullptr && res->Base->TextureDiffuse != nullptr) {
					// The fixed-function tier draws the noise itself, over coordinates that run across several tiles
					if (res->Base->TextureDiffuse->GetWrap() != SamplerWrapping::Repeat) {
						res->Base->TextureDiffuse->SetWrap(SamplerWrapping::Repeat);
					}

					constexpr float PosMultiplier = 0.001f;
					float frames = elapsedFrames;
					float shieldAlpha = std::min(_activeShieldTime * 0.01f, 1.0f);
					float shieldScale = std::min(_activeShieldTime * 0.016f + 0.6f, 1.0f);
					float shieldSize = 70.0f * shieldScale + sinApprox(frames * 0.06f) * 4.0f;

					float shieldPosX = _pos.X - shieldSize * 0.5f;
					float shieldPosY = _pos.Y - shieldSize * 0.5f;

					if (!PreferencesCache::UnalignedViewport) {
						shieldPosX = floorFast(shieldPosX);
						shieldPosY = floorFast(shieldPosY);
					}

					{
						auto& command = _shieldRenderCommands[0];
						if (command == nullptr) {
							command = std::make_unique<RenderCommand>(RenderCommand::Type::Sprite);
							command->GetMaterial().SetBlendingEnabled(true);
						}

						if (command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::ShieldLightning))) {
							command->GetMaterial().ReserveUniformsDataMemory();
							command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);
							command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

							auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
							if (textureUniform && textureUniform->GetIntValue(0) != 0) {
								textureUniform->SetIntValue(0); // GL_TEXTURE0
							}
						}

						auto instanceBlock = command->GetInstanceBlock();
						instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(
							frames * -0.008f + _pos.X * PosMultiplier, frames * 0.006f - sinApprox(frames * 0.006f) + _pos.Y * PosMultiplier,
							-sinApprox(frames * 0.015f), frames * 0.006f);
						instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(shieldSize, shieldSize);
						instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatValue(2.0f, 2.0f, 0.8f, 0.9f * shieldAlpha);

						command->SetTransformation(Matrix4x4f::Translation(shieldPosX, shieldPosY, 0.0f));
						command->SetLayer(baseLayer - 4);
						command->GetMaterial().SetTexture(*res->Base->TextureDiffuse.get());

						renderQueue.AddCommand(command.get());
					}
					{
						auto& command = _shieldRenderCommands[1];
						if (command == nullptr) {
							command = std::make_unique<RenderCommand>(RenderCommand::Type::Sprite);
							command->GetMaterial().SetBlendingEnabled(true);
						}

						if (command->GetMaterial().SetShader(ContentResolver::Get().GetShader(PrecompiledShader::ShieldLightning))) {
							command->GetMaterial().ReserveUniformsDataMemory();
							command->GetMaterial().SetBlendingFactors(BlendingFactor::SrcAlpha, BlendingFactor::OneMinusSrcAlpha);
							command->GetGeometry().SetDrawParameters(PrimitiveType::TriangleStrip, 0, 4);

							auto* textureUniform = command->GetMaterial().Uniform(Material::TextureUniformName);
							if (textureUniform && textureUniform->GetIntValue(0) != 0) {
								textureUniform->SetIntValue(0); // GL_TEXTURE0
							}
						}

						auto* instanceBlock = command->GetInstanceBlock();
						instanceBlock->GetUniform(Material::TexRectUniformName)->SetFloatValue(
							frames * 0.006f + _pos.X * PosMultiplier, sinApprox(frames * 0.006f) + _pos.Y * PosMultiplier,
							sinApprox(frames * 0.015f), frames * -0.006f);
						instanceBlock->GetUniform(Material::SpriteSizeUniformName)->SetFloatValue(shieldSize, shieldSize);
						instanceBlock->GetUniform(Material::ColorUniformName)->SetFloatValue(2.0f, 2.0f, 1.0f, shieldAlpha);

						command->SetTransformation(Matrix4x4f::Translation(shieldPosX, shieldPosY, 0.0f));
						command->SetLayer(baseLayer + 4);
						command->GetMaterial().SetTexture(*res->Base->TextureDiffuse.get());

						renderQueue.AddCommand(command.get());
					}
				}
				break;
			}
		}
	}

	void Player::EmitShieldLights(SmallVectorImpl<LightEmitter>& lights, ShieldType shieldType, float shieldTime, float elapsedFrames, Vector2f pos)
	{
		if (shieldType != ShieldType::Laser) {
			return;
		}

		// As JJ2+ draws it: 16 wobbling spots swirl around, they collapse from afar when the shield is picked up and fly away when it runs out
		constexpr std::int32_t SpotCount = 16;
		constexpr float BaseRadius = 8.0f;
		constexpr float IntroTicks = 2768.0f;
		constexpr float IntroMaxRadius = 264.0f;
		constexpr float OutroTicks = 32.0f;

		float ticksLeft = shieldTime * LegacyFrameRateScale;
		float base = BaseRadius;
		if (ticksLeft > IntroTicks) {
			base = std::min<float>(BaseRadius + (ticksLeft - IntroTicks) * 8.0f, IntroMaxRadius);
		} else if (ticksLeft < OutroTicks) {
			base = std::max<float>((OutroTicks - ticksLeft) * 8.0f, BaseRadius);
		}

		// The phases repeat every 1024 ticks, wrapped first so they stay precise in a long level
		float ticks = std::fmod(elapsedFrames * LegacyFrameRateScale, 1024.0f);
		for (std::int32_t i = 0; i < SpotCount; i++) {
			float wobble = 32.0f * sinApprox(std::fmod(4.0f * (32.0f * i + ticks), 1024.0f) * (fTwoPi / 1024.0f));
			float radius = (wobble < 0.0f ? -base : base) + wobble;
			float sinAngle, cosAngle;
			sincosApprox(std::fmod(128.0f * i + (i + 1) * ticks, 1024.0f) * (fTwoPi / 1024.0f), sinAngle, cosAngle);
			// The later spots are brighter, together they light up more than a single light does
			float weight = (16.0f + 4.0f * i) / 64.0f;

			auto& light = lights.emplace_back();
			light.Pos = Vector2f(pos.X + sinAngle * radius, pos.Y + cosAngle * radius);
			light.Intensity = weight * 0.6f;
			light.Brightness = weight * 0.35f;
			light.RadiusNear = 4.0f;
			light.RadiusFar = 24.0f;
		}
	}

	void Player::OnEmitLights(SmallVectorImpl<LightEmitter>& lights)
	{
		OnEmitRemotedLights(lights);

		// Local to every peer, a remote player emits them too, see Multiplayer::RemoteActor
		if (!_scriptHidesShield) {
			EmitShieldLights(lights, _activeShield, _activeShieldTime, _levelHandler->GetElapsedFrames(), _pos);
		} else if (_scriptShield != ShieldType::None) {
			EmitShieldLights(lights, _scriptShield, _scriptShield == _activeShield ? _activeShieldTime : 1000.0f, _levelHandler->GetElapsedFrames(), _pos);
		}

		if (!_scriptHidesTrail) {
			for (std::int32_t i = 0; i < (std::int32_t)_trail.size(); i++) {
				lights.emplace_back(_trail[i]);
			}
		}
	}

	void Player::OnEmitRemotedLights(SmallVectorImpl<LightEmitter>& lights)
	{
		if (_lightHiddenByScript) {
			return;
		}
		// The trail is a local decoration, it's not synced
		auto& light = lights.emplace_back();
		light.Pos = _pos;
		light.Intensity = 1.0f;
		if (_sugarRushLeft > 0.0f) {
			light.Brightness = 0.4f;
			light.RadiusNear = 60.0f;
			light.RadiusFar = 180.0f;
		} else {
			light.RadiusNear = 40.0f;
			light.RadiusFar = 110.0f;
		}
	}

	bool Player::OnPerish(ActorBase* collider)
	{
		if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionDeath) {
			return false;
		}

		SetState(ActorState::IsInvulnerable, true);
		// Nothing can be picked up or used by the body, which would also replace the animation that respawns the player
		SetState(ActorState::CollideWithOtherActors, false);

		ForceCancelTransition();

		Metadata* metadataBeforeMorph = (_playerType == PlayerType::Frog ? RequestMorphMetadata(_playerTypeBeforeMorph) : nullptr);
		if (metadataBeforeMorph != nullptr) {
			// Back to the character the frog was taken from
			ApplyMorphType(_playerTypeBeforeMorph, metadataBeforeMorph);
			// The recolor scheme is per character, see MorphTo()
			RefreshColorPalette();

			// Refresh animation state
			AnimState prevState = (_currentAnimation != nullptr ? _currentAnimation->State : AnimState::Idle);
			_currentSpecialMove = SpecialMoveType::None;
			_currentAnimation = nullptr;
			if (!SetAnimation(prevState)) {
				SetAnimation(AnimState::Idle);
			}

			// Morph to original type with animation and then trigger death
			SetPlayerTransition(AnimState::TransitionFromFrog, false, true, SpecialMoveType::None, [this]() {
				OnPerishInner();
			});
		} else {
			OnPerishInner();
		}

		return false;
	}

	void Player::OnUpdateHitbox()
	{
		if (_playerType == PlayerType::Spectate) {
			AABBInner = {};
			return;
		}

		// The hitbox must stay constant relative to the hotspot, otherwise the player gets stuck at walls
		if (IsBird()) {
			// Only the bird's body, centered on the hotspot, a perched bird stands lower
			float bottom = (_birdStanding ? 12.0f + BirdStandingDrop : 12.0f);
			AABBInner = AABBf(_pos.X - BirdHalfWidth, _pos.Y - 8.0f, _pos.X + BirdHalfWidth, _pos.Y + bottom);
		} else if (_inTubeTime > 0.0f && _tubeCurled) {
			// Curled up in a tube it is only as tall as the tube is inside, or it drags along the tube's floor
			AABBInner = AABBf(_pos.X - HitboxLeft, _pos.Y - 8.0f, _pos.X + HitboxRight, _pos.Y + 12.0f);
		} else {
			AABBInner = AABBf(_pos.X - HitboxLeft, _pos.Y + 8.0f - 16.0f, _pos.X + HitboxRight, _pos.Y + 8.0f + 12.0f);
		}
		if (_gravityFlipped) {
			// Upside down around the hotspot, as it's drawn
			AABBInner = AABBf(AABBInner.L, 2.0f * _pos.Y - AABBInner.B, AABBInner.R, 2.0f * _pos.Y - AABBInner.T);
		}
	}

	bool Player::OnHandleCollision(ActorBase* other)
	{
		ZoneScoped;

		bool handled = false;
		bool removeSpecialMove = false;
		if (auto* turtleShell = runtime_cast<Enemies::TurtleShell>(other)) {
			// A move in its wind-up does nothing yet
			if (CanBreakSolidObjects()) {
				other->DecreaseHealth(INT32_MAX, this);
				handled = true;

				// The original bounces off a shell like off an enemy, a special move just goes through
				BounceOffBrokenObject(false);
				if (_levelHandler->IsReforged() && _currentSpecialMove == SpecialMoveType::Buttstomp) {
					removeSpecialMove = true;
					_speed.Y *= -0.6f;
					SetState(ActorState::CanJump, false);
				}
			}
		} else if (auto* enemy = runtime_cast<Enemies::EnemyBase>(other)) {
			// The beak attack hurts only in Reforged or with JJ2+'s `canHurt`
			bool birdCharge = (_birdCharging && (_levelHandler->IsReforged() || _characterProfile.CanHurt));
			bool rammingFrozen = IsRammingFrozen(enemy);
			// As in the original, a move hits only once its wind-up is over
			bool otherAttack = (CanBreakSolidObjects() || rammingFrozen);
			if (IsButtstompStarting() && _sugarRushLeft <= 0.0f) {
				// Buttstomp is in starting transition, do nothing yet unless sugar rush or shield is active
			} else if ((otherAttack || birdCharge) && (!enemy->HurtsAttackingPlayer() || _sugarRushLeft > 0.0f)) {
				// The charge hurts the same enemy only once per BirdChargeHitInterval
				bool canHit = (otherAttack || _birdChargeHitCooldown <= 0.0f || _birdChargeLastHit.lock().get() != enemy);
				if (!enemy->IsInvulnerable() && canHit) {
					enemy->DecreaseHealth(4, this);
					handled = true;

					if (birdCharge) {
						_birdChargeLastHit = enemy->shared_from_this();
						_birdChargeHitCooldown = BirdChargeHitInterval;
					}

					Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() + 2), Explosion::Type::Small);

					if (_sugarRushLeft > 0.0f) {
						if (!_levelHandler->IsReforged()) {
							// As in the original, a sugar rush bounces off an enemy like a buttstomp, from any speed
							BounceOffBrokenObject(false);
						} else {
							if (!_inWater && CanJump()) {
								_speed.Y = 3;
								SetState(ActorState::CanJump, false);
								_externalForce.Y = -0.6f;
							}
							_speed.Y *= -0.5f;
						}
					}
					if (_currentSpecialMove == SpecialMoveType::Buttstomp) {
						removeSpecialMove = true;
						if (_levelHandler->IsReforged()) {
							_speed.Y *= -0.6f;
						} else {
							// Measured in the original: a flat bounce, not a fraction of the impact, holding Jump makes it higher
							_speed.Y = -LegacyEnemyStompBounce;
							_riseFromFloatUp = true;
							_riseOwnedByJump = false;
						}
						SetState(ActorState::CanJump, false);
						GrantInvulnerability(enemy->GetAttackProtectionTime(false), InvulnerableType::Transient);
					} else if (_currentSpecialMove != SpecialMoveType::None) {
						GrantInvulnerability(enemy->GetAttackProtectionTime(true), InvulnerableType::Transient);
					}
					if (_currentSpecialMove != SpecialMoveType::None && _currentSpecialMove != SpecialMoveType::Buttstomp && enemy->GetHealth() > 0) {
						removeSpecialMove = true;
						_externalForce.X = 0.0f;
						_externalForce.Y = 0.0f;

						if (_currentSpecialMove == SpecialMoveType::Sidekick) {
							_speed.X *= 0.5f;
						}
					}

					if (_currentSpecialMove == SpecialMoveType::None && _sugarRushLeft <= 0.0f && rammingFrozen) {
						// As measured in JJ2+: back at half the speed, up at a flat 6, and an enemy that survives it thaws
						_speed.X *= -0.5f;
						_speed.Y = FrozenRamBounceSpeedY;
						SetState(ActorState::CanJump, false);
						if (enemy->GetHealth() > 0) {
							enemy->ThawOnNextUpdate();
						}
					}

					_levelHandler->PlayerExecuteRumble(this, "Land"_s);
				}
			} else if (enemy->CanHurtPlayer()) {
				if (!IsInvulnerable()) {
					Vector2f throwSpeed = enemy->GetContactThrowSpeed();
					bool isHurt = TakeDamage(enemy->GetContactDamage(), 4 * (_pos.X > enemy->GetPos().X ? 1.0f : -1.0f));
					if (isHurt && throwSpeed.SqrLength() > 0.0f && _health > 0) {
						// The original throws the player along with whatever hit it, with no control for 35 ticks
						ThrowAway(throwSpeed, 35.0f / LegacyFrameRateScale);
					}
				}
			}
		} else if (auto* spring = runtime_cast<Environment::Spring>(other)) {
			// Hitbox in Reforged, outside it more than 7 shared sprite pixels like the original, plus the path taken,
			// a spring can be skipped over at a low frame rate
			bool touching = (_levelHandler->IsReforged()
				? spring->AABBInner.Overlaps(AABBInner)
				: GetOverlappingPixelCount(spring, LegacySpringMinOverlapPixels) >= LegacySpringMinOverlapPixels);
			bool inReach = true;
			if (!_levelHandler->IsReforged() && spring->IsOnCeiling()) {
				// The original tests how low the player is against a vertical spring, one on a ceiling fires only once the
				// player is close below it (measured in JJ2+), whatever the sprites share
				float tileTop = std::floor(spring->GetPos().Y / Tiles::TileSet::DefaultTileSize) * Tiles::TileSet::DefaultTileSize;
				inReach = (_pos.Y <= tileTop + LegacyCeilingSpringReach);
			}
			// The wait is for the spring that just fired, another one fires at once like in the original (bouncing between two)
			bool cooledDown = (_springCooldown <= 0.0f || (!_levelHandler->IsReforged() && spring != _lastSpring));
			if (_controllableExternal && (_currentTransition == nullptr || _currentTransition->State != AnimState::TransitionLedgeClimb) && cooledDown &&
				inReach && (touching || HasCrossedOver(spring))) {
				Vector2f force = spring->Activate();
				if (force != Vector2f::Zero) {
					_lastSpring = spring;
				}
				OnHitSpring(spring->GetPos(), force, spring->KeepSpeedX, spring->KeepSpeedY, removeSpecialMove);
			} else if (!_levelHandler->IsReforged() && !cooledDown && touching && _inWater && spring->GetLegacyLaunchSpeed().X != 0.0f) {
				// Measured in the original: it pushes as long as the player touches it, which shows only under water
				_speed.X = spring->GetLegacyLaunchSpeed().X * LegacyFrameRateScale;
			}

			handled = true;
		} else if (auto* bonusWarp = runtime_cast<Environment::BonusWarp>(other)) {
			if (_currentTransition == nullptr || _currentTransitionCancellable) {
				bonusWarp->Activate(this);
			}

			handled = true;
		} else if (auto* otherPlayer = runtime_cast<Player>(other)) {
			// Players bump each other apart (both alive and not warping), vertical contact is left to stacking
			if (_levelHandler->CanPlayersCollide() && _health > 0 && otherPlayer->_health > 0 &&
				(_currentTransition == nullptr ||
				 (_currentTransition->State != AnimState::TransitionWarpIn && _currentTransition->State != AnimState::TransitionWarpInFreefall &&
				  _currentTransition->State != AnimState::TransitionWarpOut && _currentTransition->State != AnimState::TransitionWarpOutFreefall))) {
				ApplyPlayerBump(*otherPlayer, /*stackingEnabled:*/ true);
				// Handled, so the reverse collision doesn't bump both players again
				handled = true;
			}
		}

		if (removeSpecialMove) {
			_controllable = true;
			EndDamagingMove();
		}

		return handled;
	}

	void Player::OnHitFloor(float timeMult)
	{
		// The heavier rise gravity lasts only for one ascent
		_jumpReleased = false;
		_riseOwnedByJump = false;
		// A horizontal spring launch runs along the ground, so it's spent only once slowed to walking pace
		if (std::abs(_speed.X) < LegacyWalkSpeed) {
			_springLaunchSpeedX = 0.0f;
		}
		_springRebuildAccel = 0.0f;
		// `_springHoldLeft` is not cleared here, a horizontal spring launch runs along the ground

		if (_activeModifier == Modifier::None && (_currentAnimation->State & AnimState::Copter) == AnimState::Copter) {
			// The counter outlives only a landing the copter snapped onto, see LegacyCopterLandGrace
			if (_levelHandler->IsReforged() || _copterCarried || _copterLandGraceLeft <= 0.0f) {
				SetCopterFlight(0.0f);
			}
			SetAnimation(_currentAnimation->State & ~AnimState::Copter);
			if (!_isAttachedToPole) {
				SetState(ActorState::ApplyGravitation, true);
			}
		}

		if (_levelHandler->EventMap()->IsHurting(_pos.X, _pos.Y + 24.0f, Direction::Up)) {
			TakeDamage(1, _speed.X * 0.25f);
		} else if (!_inWater && _activeModifier == Modifier::None && !IsBird()) {
			// The original lands only when the floor stops a fall faster than 3 px per tick, so sliding along a floor (or a tube) is silent
			float fallSpeed = std::max(_frameStartSpeedY, _speed.Y);
			if (_hitFloorTime <= 0.0f && !CanJump() && fallSpeed > LandSoundMinFallSpeed) {
				_hitFloorTime = 30.0f;
				PlaySfx("Land"_s, 0.8f);
				if (PreferencesCache::GamepadRumble >= 2) {
					// "Land" effect is enabled only for Strong preset
					_levelHandler->PlayerExecuteRumble(this, "Land"_s);
				}

				if (Random().NextFloat() < 0.6f) {
					Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y + 20, _renderer.GetLayer() - 2), Explosion::Type::TinyDark);
				}
			}
		} else {
			// Prevent stucking with water/airboard, a bird doesn't land either
			SetState(ActorState::CanJump, false);
			if (_speed.Y > 0.0f) {
				_speed.Y = 0.0f;
			}
		}

		ResetAirJumps();
		_isFreefall = false;

		SetState(ActorState::IsSolidObject, true);
	}

	void Player::OnHitCeiling(float timeMult)
	{
		// Stop the upward push, otherwise a strong launch sticks the player to the ceiling
		if (_externalForce.Y < 0.0f) {
			_externalForce.Y = 0.0f;
		}

		if (_tubeHeldSpeedY < 0.0f) {
			// Measured in JJ2+: held under a floor, a script launch keeps its speed until it gets out
			_speed.Y = _tubeHeldSpeedY;
			// Neither pushed out sideways in the meantime
			_unstuckCooldown = std::max(_unstuckCooldown, 2.0f);
		}

		// In the original an uppercut that reaches a ceiling ends there
		if (_currentSpecialMove == SpecialMoveType::Uppercut) {
			EndDamagingMove();
		}

		if (_levelHandler->EventMap()->IsHurting(_pos.X, _pos.Y - 4.0f, Direction::Down)) {
			TakeDamage(1, _speed.X * 0.25f);
		}
	}

	void Player::OnHitWall(float timeMult)
	{
		float speedX = _speed.X;
		bool hitLeft = (speedX != 0.0f ? speedX < 0.0f : IsFacingLeft());

		// Reset speed and show Push animation, but never inside a sucker tube or the player gets stuck in it
		if (_inTubeTime <= 0.0f) {
			_speed.X = 0.0f;
			_pushFramesLeft = 12.0f;
			_pushContactThisFrame = true;
			_keepRunningTime = 0.0f;
			// A wall ends the extended dash grace of a rev-up launch, or the player keeps dashing against it
			if (_dashGraceLeft > LegacyDashGraceTicks) {
				_dashGraceLeft = 0.0f;
			}
			// And a wind-up or a pending light launch too
			CancelRevUp();
		}

		if (_levelHandler->EventMap()->IsHurting(_pos.X + (hitLeft ? -16.0f : 16.0f), _pos.Y, (hitLeft ? Direction::Right : Direction::Left))) {
			TakeDamage(1, speedX * 0.25f);
		} else {
			TryLedgeClimb();
		}
	}

	void Player::TryLedgeClimb()
	{
		// The direction key must be held into the wall now, a carry (spring, pole) or a stale push doesn't count
		float pushInput = (_controllable && _controllableExternal ? _levelHandler->PlayerHorizontalMovement(this) : 0.0f);
		bool pushingIntoWall = (IsFacingLeft() ? pushInput < -0.4f : pushInput > 0.4f);
		if (IsLedgeClimbAllowed() && !IsGravityFlipped() && _isActivelyPushing && pushingIntoWall && _suspendType == SuspendType::None && _activeModifier == Modifier::None && !CanJump() &&
			!_inWater && _currentSpecialMove == SpecialMoveType::None && (_currentTransition == nullptr || _currentTransition->State != AnimState::TransitionUppercutEnd) &&
			_speed.Y >= -1.0f && _externalForce.Y >= 0.0f && _copterFramesLeft <= 0.0f && _keepRunningTime <= 0.0f && _fireFramesLeft <= 0.0f && _dizzyTime <= 0.0f) {

			// Check if the character supports ledge climbing
			if (_metadata->FindAnimation(AnimState::TransitionLedgeClimb)) {
				constexpr std::int32_t MaxTolerancePixels = 6;

				SetState(ActorState::CollideWithTilesetReduced, false);

				float x = (IsFacingLeft() ? -8.0f : 8.0f);
				AABBf hitbox1 = AABBInner + Vector2f(x, -42.0f - MaxTolerancePixels);				// Empty space to climb to
				AABBf hitbox2 = AABBInner + Vector2f(x, -42.0f + 2.0f);								// Wall below the empty space
				AABBf hitbox3 = AABBInner + Vector2f(x, -42.0f + 2.0f + 24.0f);						// Wall between the player and the wall above (vertically)
				AABBf hitbox4 = AABBInner + Vector2f(x, 20.0f);										// Wall below the player
				AABBf hitbox5 = AABBf(AABBInner.L + 2, hitbox1.T, AABBInner.R - 2, AABBInner.B);	// Player can't climb through walls
				TileCollisionParams params = { TileDestructType::None, false };
				if (_levelHandler->IsPositionEmpty(this, hitbox1, params) &&
					!_levelHandler->IsPositionEmpty(this, hitbox2, params) &&
					!_levelHandler->IsPositionEmpty(this, hitbox3, params) &&
					!_levelHandler->IsPositionEmpty(this, hitbox4, params) &&
					 _levelHandler->IsPositionEmpty(this, hitbox5, params)) {

					uint8_t* wallParams;
					if (_levelHandler->EventMap()->GetEventByPosition(IsFacingLeft() ? hitbox2.L : hitbox2.R, hitbox2.B, &wallParams) != EventType::ModifierNoClimb &&
						// Don't allow to climp through tube modifier
						_levelHandler->EventMap()->GetEventByPosition((hitbox1.L + hitbox1.R) * 0.5f, hitbox1.T, &wallParams) != EventType::ModifierTube) {
						// Move the player upwards, if it is in tolerance, so the animation will look better
						AABBf aabb = AABBInner + Vector2f(x, -42.0f);
						for (std::int32_t y = 0; y >= -MaxTolerancePixels; y -= 1) {
							if (_levelHandler->IsPositionEmpty(this, aabb, params)) {
								MoveInstantly(Vector2f(0.0f, (float)y), MoveType::Relative | MoveType::Force, params);
								break;
							}
							aabb.T -= 1.0f;
							aabb.B -= 1.0f;
						}

						// Prepare the player for animation
						_controllable = false;
						SetState(ActorState::ApplyGravitation | ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects, false);

						_speed.X = 0.0f;
						// Gravity is off for the whole climb, so this one speed is the entire rise. Plain level
						// gravity, not GetGravityModifier() (an invented move), clamped so it always lifts.
						_speed.Y = std::min(-1.4f + _levelHandler->GetGravity(), -0.5f);

#if defined(WITH_PHYSICS_PROBE)
						if (PreferencesCache::PhysicsProbe) {
							LOGI("[climb] start y={:.1f} speed={:.4f} jumpReleased={}", _pos.Y, _speed.Y, _jumpReleased ? 1 : 0);
						}
#endif

						_externalForce.X = 0.0f;
						_externalForce.Y = 0.0f;
						_internalForceY = 0.0f;
						_pushFramesLeft = 0.0f;
						_fireFramesLeft = 0.0f;
						_copterFramesLeft = 0.0f;

						// Stick the player to wall
						MoveInstantly(Vector2f(IsFacingLeft() ? -6.0f : 6.0f, 0.0f), MoveType::Relative | MoveType::Force, params);

						SetAnimation(AnimState::Idle);
						SetTransition(AnimState::TransitionLedgeClimb, false, [this]() {
							// Reset the player to normal state
							_controllable = true;
							SetState(ActorState::CanJump | ActorState::ApplyGravitation | ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects, true);
							_pushFramesLeft = 0.0f;
							_fireFramesLeft = 0.0f;
							_copterFramesLeft = 0.0f;
							_hitFloorTime = 60.0f;

							_speed.Y = 0.0f;

							// Move it far from the ledge
							TileCollisionParams params = { TileDestructType::None, false };
							MoveInstantly(Vector2f(IsFacingLeft() ? -4.0f : 4.0f, 0.0f), MoveType::Relative, params);

							// Put the player right on the ledge, the climb ends slightly in it or above it, which would be a fall
							constexpr float MaxLift = 24.0f;
							constexpr float MaxDrop = 8.0f;
							if (!_levelHandler->IsPositionEmpty(this, AABBInner, params)) {
								for (float y = CollisionCheckStep; y < MaxLift; y += CollisionCheckStep) {
									if (MoveInstantly(Vector2f(0.0f, -y), MoveType::Relative, params)) {
										break;
									}
								}
							} else {
								for (float y = CollisionCheckStep; y <= MaxDrop; y += CollisionCheckStep) {
									if (!_levelHandler->IsPositionEmpty(this, AABBInner + Vector2f(0.0f, y), params)) {
										MoveInstantly(Vector2f(0.0f, y - CollisionCheckStep), MoveType::Relative, params);
										break;
									}
								}
							}

#if defined(WITH_PHYSICS_PROBE)
							if (PreferencesCache::PhysicsProbe) {
								LOGI("[climb] end y={:.1f} onFloor={}", _pos.Y, GetState(ActorState::CanJump) ? 1 : 0);
							}
#endif
						});
					}
				}

				SetState(ActorState::CollideWithTilesetReduced, true);
			}
		}
	}

	void Player::OnPushSolidObject(float timeMult, float pushSpeedX)
	{
		if (std::abs(pushSpeedX) > 0.0f) {
			if (_levelHandler->IsReforged()) {
				_speed.X = pushSpeedX * 1.2f * timeMult;
			} else {
				// Measured in the original: a flat push speed, Run makes no difference (not scaled by timeMult)
				_speed.X = std::copysign(LegacyPushSpeed, pushSpeedX);
			}
			_pushFramesLeft = 12.0f;
			_pushContactThisFrame = true;
			_fireFramesLeft = 0.0f;
			_canPushFurther = true;
		} else {
			_canPushFurther = false;
		}
	}

	void Player::OnHitSpring(Vector2f pos, Vector2f force, bool keepSpeedX, bool keepSpeedY, bool& removeSpecialMove)
	{
		if (IsBird()) {
			// A spring only nudges a bird, the original clamps it to the flight cap on the next tick
			float maxSpeed = GetBirdMaxSpeed();
			if (std::abs(force.X) > 0.0f) {
				_speed.X = std::copysign(maxSpeed, force.X);
			} else if (std::abs(force.Y) > 0.0f) {
				_speed.Y = std::copysign(maxSpeed, force.Y);
			} else {
				return;
			}
			_springCooldown = 10.0f;
			_levelHandler->PlayerExecuteRumble(this, "Spring"_s);
			return;
		}

		if (force.X != 0.0f || force.Y != 0.0f) {
			// A launch takes the player off a bridge or platform, its carry would zero the speed before it lets go
			CancelCarryingObject();
		}

		std::int32_t sign = ((force.X + force.Y) > std::numeric_limits<float>::epsilon() ? 1 : -1);
		if (std::abs(force.X) > 0.0f) {
			// The spring itself doesn't move the player up or down, the air floor snap puts it on a floor close below
			if (_activeModifier == Modifier::None) {
				_copterFramesLeft = 0.0f;
			}
			if (!_levelHandler->IsReforged()) {
				// The original simply assigns the spring's speed
				_speed.X = force.X;
				_externalForce.X = 0.0f;
				// A double jump out of this launch rebuilds the speed at a rate this launch sets
				_springLaunchSpeedX = std::abs(force.X);
				// The launch is carried for a few ticks, then clamps like every other carry
				_springHoldLeft = (std::abs(force.X) > LegacyCarryExitRunSpeed
					? LegacySpringHoldTicks / LegacyFrameRateScale
					: 0.0f);
			} else {
				_speed.X = (1.0f + std::abs(force.X)) * sign;
				_externalForce.X = force.X * 0.6f;
			}
			_springCooldown = (_levelHandler->IsReforged() ? 10.0f : LegacySpringRetriggerTicks / LegacyFrameRateScale);
			SetState(ActorState::CanJump, false);
			// A spring restores the double jump like landing does
			ResetAirJumps();

			// The launch takes over from a tube, so the tube's exit clamp doesn't cut it short
			if (_inTubeTime > 0.0f && GetState(ActorState::CollideWithTileset)) {
				_inTubeTime = 0.0f;
				SetState(ActorState::ApplyGravitation, true);
			}

			_wasActivelyPushing = false;
			_keepRunningTime = (_levelHandler->IsReforged() ? 100.0f : 80.0f);
			// This carry refuses the crouch for its whole length, a pole's doesn't
			_springCarry = true;
			_hPoleCarry = false;
			_revUpCarry = false;

			if (!keepSpeedY) {
				_speed.Y = 0.0f;
				_externalForce.Y = 0.0f;
			}

			if (_currentSpecialMove != SpecialMoveType::Sidekick) {
				if (_inIdleTransition) {
					_inIdleTransition = false;
					CancelTransition();
				}

				removeSpecialMove = true;
				_controllableTimeout = 2.0f;
				if (_activeModifier == Modifier::None) {
					SetAnimation(_currentAnimation->State & ~(AnimState::Crouch | AnimState::Lookup | AnimState::Buttstomp));
					SetPlayerTransition(AnimState::Dash | AnimState::Jump, true, false, SpecialMoveType::None);
				}
				_wasUpPressed = false;
			}

			_levelHandler->PlayerExecuteRumble(this, "Spring"_s);
		} else if (std::abs(force.Y) > 0.0f) {
			if (_activeModifier == Modifier::None && _copterFramesLeft > 0.0f) {
				_copterFramesLeft = 0.0f;
				SetAnimation(_currentAnimation->State & ~AnimState::Copter);
				SetState(ActorState::ApplyGravitation, true);
			}

			if (!_levelHandler->IsReforged()) {
				// The spring's speed verbatim, the rise cap makes a stronger spring last longer, not rise faster
				_speed.Y = force.Y;
				_externalForce.Y = 0.0f;
				_springRiseHoldLeft = (force.Y < 0.0f ? LegacySpringRiseHoldTicks / LegacyFrameRateScale : 0.0f);
				// Measured in the original: a spring ascent decays at the held rate whatever the jump key does
				_jumpReleased = false;
				_riseFromFloatUp = false;
				_riseOwnedByJump = false;
			} else {
				_speed.Y = (4.0f + std::abs(force.Y)) * sign;
				if (!GetState(ActorState::ApplyGravitation)) {
					_externalForce.Y = force.Y * 0.14f;
				} else {
					_externalForce.Y = force.Y;
				}
			}
			_springCooldown = 10.0f;
			SetState(ActorState::CanJump, false);

			// A vertical spring drops the horizontal speed, except during a rev-up launch (extended dash grace)
			bool revUpLaunch = (_dashGraceLeft > LegacyDashGraceTicks);
			if (!keepSpeedX && !revUpLaunch) {
				_speed.X = 0.0f;
				_externalForce.X = 0.0f;
				// A horizontal pole still holds the controls for its whole time (measured in JJ2+, the player rises straight up)
				if (_levelHandler->IsReforged() || !_hPoleCarry) {
					_keepRunningTime = 0.0f;
				}
			} else if (!_levelHandler->IsReforged() && ((_hPoleCarry && _keepRunningTime > 0.0f) || _ballCarryLeft > 0.0f)) {
				// The pole's carry ends a few ticks after it, as measured in JJ2+
				_springHoldLeft = LegacyVerticalSpringCarryTicks / LegacyFrameRateScale;
			}

			if (_inIdleTransition) {
				_inIdleTransition = false;
				CancelTransition();
			}
			// A landing that started the same moment doesn't show, the launch takes over
			if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionFallToIdle) {
				_currentTransitionCancellable = true;
				CancelTransition();
			}

			if (sign > 0) {
				removeSpecialMove = false;
				if (_activeModifier == Modifier::None) {
					_currentSpecialMove = SpecialMoveType::Buttstomp;
					if (_tubeBallPoseLeft <= 0.0f) {
						SetAnimation(AnimState::Buttstomp);
					}
				}
			} else {
				removeSpecialMove = true;
				_isSpring = true;
				// A spring restores the double jump like landing does
				ResetAirJumps();
				if (_activeModifier == Modifier::None) {
					// The launch pose shows at once, a landing pose of the same moment doesn't flash
					SetAnimation((_currentAnimation->State & ~(AnimState::Crouch | AnimState::Lookup | VerticalAnimMask)) | AnimState::Spring);
				}
				_wasUpPressed = false;
			}

			_levelHandler->PlayerExecuteRumble(this, "Spring"_s);
			PlayPlayerSfx("Spring"_s);
		}

		// The original caps the speed in the next tick after the scripts saw it, the frames until then cap it sooner
		if (force.X != 0.0f || force.Y != 0.0f) {
			_springLaunchSpeed = _speed;
			_springLaunchCount++;
		}
	}

	void Player::OnWaterSplash(Vector2f pos, bool inwards)
	{
		Explosion::Create(_levelHandler, Vector3i((std::int32_t)pos.X, (std::int32_t)pos.Y, _renderer.GetLayer() + 2), Explosion::Type::WaterSplash);
		_levelHandler->PlayCommonSfx("WaterSplash"_s, Vector3f(pos.X, pos.Y, 0.0f), inwards ? 0.7f : 1.0f, 0.5f);
	}

	void Player::UpdateAnimation(float timeMult)
	{
		// Counted down here, UpdateRevUp() is skipped in water and under a modifier
		if (_revUp.EndLeft > 0.0f) {
			_revUp.EndLeft -= timeMult;
		}

		// Measured in the original: the double-jump pose lasts only as long as the rise
		if (!_levelHandler->IsReforged() && _speed.Y >= 0.0f && _currentTransition != nullptr &&
			_currentTransition->State == AnimState::Spring) {
			// The transition is deliberately non-cancellable, so nothing else can end it
			ForceCancelTransition();
		}

		if (_tubeBallPoseLeft > 0.0f) {
			_tubeBallPoseLeft -= timeMult;
			if (!_inWater && _activeModifier == Modifier::None && !IsBird()) {
				// A transition still plays over it, replacing it would cancel e.g. the buttstomp's start
				ApplyStopAnimation(false);
				if (_currentTransition == nullptr) {
					SetAnimation(AnimState::Dash | AnimState::Jump);
				}
				return;
			}
		}

		if (!_controllable) {
			// Cancel a showing stop pose too, or it plays for as long as control is gone (e.g. in a tube)
			ApplyStopAnimation(false);
			return;
		}

		if (IsBird()) {
			// A perched bird plays its own poses, see UpdateBirdPerchPose()
			if (_birdPerched) {
				UpdateBirdPerchPose(timeMult);
				return;
			}
			// In flight it has one pose (no shooting pose), plus the beak attack poses
			AnimState flightPose = AnimState::Idle;
			// A charge that a wall has just stopped is already over, HandleBirdMovement() only gets to say so after this
			if (_birdCharging && std::abs(_speed.X) > GetBirdMaxSpeed() * BirdChargeMinSpeedRatio) {
				flightPose = (_birdChargeDirY < 0 ? BirdChargeUp : (_birdChargeDirY > 0 ? BirdChargeDown : BirdCharge));
			}
			AnimState currentState = _currentAnimation->State;
			if (currentState != flightPose) {
				// The original shares one frame counter for the flight and charge poses, so a switch keeps the frame
				bool carryFrame = (_currentTransition == nullptr && _renderer.AnimDuration > 0.0f &&
					(currentState == AnimState::Idle || currentState == BirdCharge || currentState == BirdChargeUp || currentState == BirdChargeDown));
				float phase = (carryFrame ? _renderer.AnimTime / _renderer.AnimDuration : 0.0f);
				// Metadata without the two diagonal poses falls back to the level one
				if (!SetAnimation(flightPose) && flightPose != BirdCharge && flightPose != AnimState::Idle) {
					SetAnimation(BirdCharge);
				}
				if (carryFrame && _currentTransition == nullptr && _renderer.AnimDuration > 0.0f) {
					_renderer.AnimTime = (phase < 1.0f ? phase : 0.0f) * _renderer.AnimDuration;
				}
			}
			// The original beats its wings at a flat rate, Reforged slows the beat while it hovers
			if (_levelHandler->IsReforged() && _currentTransition == nullptr) {
				float speedRatio = std::min(_speed.Length() / GetBirdMaxSpeed(), 1.0f);
				_renderer.AnimDuration = _currentAnimation->AnimDuration * (1.8f - 0.8f * speedRatio);
			}
			return;
		}

		bool sliding = IsSlidingToHalt();
		// The last stage of the stop pose outlives the player reaching zero speed
		bool stopPoseShowing = (sliding && (_stopPhase != StopPhase::None || std::abs(_speed.X) > 0.0f));

		AnimState oldState = _currentAnimation->State;
		AnimState newState;
		if (_inWater) {
			newState = AnimState::Swim;
		} else if (_activeModifier == Modifier::Airboard) {
			newState = AnimState::Airboard;
		} else if (_activeModifier == Modifier::Copter) {
			newState = AnimState::Copter;
			// The shoot bit has to be carried here too, these branches don't build a composite
			if (_fireFramesLeft > 0.0f) {
				newState |= AnimState::Shoot;
			}
		} else if (_activeModifier == Modifier::LizardCopter ||
			(_suspendType == SuspendType::SwingingVine && runtime_cast<Environment::Cheshire>(_carryingObject) != nullptr)) {
			newState = AnimState::Hook;
			if (_fireFramesLeft > 0.0f) {
				newState |= AnimState::Shoot;
			}
		} else if (_suspendType == SuspendType::SwingingVine) {
			newState = AnimState::Swing;
		} else if (IsRevvingUp() || _revUp.EndLeft > 0.0f) {
			// Decided here, not in UpdateRevUp(), and held through the end animation so Dash doesn't cancel it
			newState = AnimState::RevUp;
		} else if (_onPinballPaddleTime > 0.0f) {
			// The original shows the curled-up ball on a pinball paddle
			newState = AnimState::Dash | AnimState::Jump;
		} else if (_isLifting || (_beingStoodOn && CanJump() && std::abs(_speed.X) < 1.0f && std::abs(_speed.Y) < 1.0f)) {
			// `_beingStoodOn` is the cosmetic online case, shown only while grounded and still
			newState = AnimState::Lift;
		} else if (CanJump() && _isActivelyPushing && _pushFramesLeft > 0.0f && _keepRunningTime <= 0.0f && _fireFramesLeft <= 0.0f &&
			(_levelHandler->IsReforged() || _canPushFurther || _pushPressTicks > LegacyPushPoseTicks) &&
			(_pushContactThisFrame || std::abs(_speed.X) <= MaxPushingSpeed)) {
			// The grace timer stops flicker, but only while still in contact or held to the push speed
			newState = AnimState::Push;

			if (_inIdleTransition) {
				_inIdleTransition = false;
				CancelTransition();
			}
		} else {
			// Only certain ones don't need to be preserved from earlier state, others should be set as expected
			AnimState composite = (_currentAnimation->State & CompositeAnimMask);
			if (_suspendType == SuspendType::None && !CanJump() && (composite & AnimState::Lookup) == AnimState::Lookup) {
				// Looking up ends in the air (a script's launch), shots go sideways there, as in the original
				composite &= ~AnimState::Lookup;
				_wasUpPressed = false;
			}
			// A buttstomp that ran under the tube's ball (see TubeBallPoseTime) gets its own pose back
			if (_currentSpecialMove == SpecialMoveType::Buttstomp && !IsButtstompStarting()) {
				composite |= AnimState::Buttstomp;
			}

			if (stopPoseShowing) {
				// Sliding to a halt, the base state stays idle so the stop pose transition isn't cancelled
			} else if (_isActivelyPushing == _wasActivelyPushing || !_levelHandler->IsReforged()) {
				float absSpeedX = std::abs(_speed.X);
				// The threshold must track the actual walk cap
				float dashAnimThreshold = (_levelHandler->IsReforged() ? MaxRunningSpeed : LegacyDashAnimSpeed);
				// The original climbs a vine in one pose at any speed, its speed follows that pose's frames
				if (!_levelHandler->IsReforged() && _suspendType != SuspendType::None) {
					if (absSpeedX > 0.0f) {
						composite |= AnimState::Walk;
					}
				} else if (!_levelHandler->IsReforged() && _revUpCarry && _keepRunningTime > 0.0f) {
					// Measured in the original: a run-in-place carry picks the pose by the Run key, not by the speed
					composite |= (_isRunPressed ? AnimState::Dash : AnimState::Run);
				} else if (absSpeedX > dashAnimThreshold) {
					composite |= AnimState::Dash;
				} else if (!_levelHandler->IsReforged() && absSpeedX > LegacyWalkSpeed) {
					// Speeding up is picked by speed too, in the same three bands the stop uses
					composite |= AnimState::Run;
				} else if (_keepRunningTime > 0.0f) {
					composite |= AnimState::Run;
				} else if (absSpeedX > (_fireFramesLeft > 0.0f ? 1.0f : 0.0f)) {	// Shooting needs higher threshold to fix pushing into a wall
					composite |= AnimState::Walk;
				}
			}

			if (_fireFramesLeft > 0.0f) {
				composite |= AnimState::Shoot;
			}

			if (_suspendType != SuspendType::None) {
				composite |= AnimState::Hook;
			} else {
				if (CanJump()) {
					// Grounded, no vertical speed
					if (_dizzyTime > 0.0f) {
						composite |= AnimState::Dizzy;
					}
				} else if (_speed.Y < 0.0f) {
					// Jumping, ver. speed is negative
					if (_isSpring) {
						composite |= AnimState::Spring;
					} else {
						composite |= AnimState::Jump;
					}

				} else if (_isFreefall) {
					// Free falling, ver. speed is positive
					composite |= AnimState::Freefall;
					_isSpring = false;
				} else {
					// Falling, ver. speed is positive
					composite |= AnimState::Fall;
					_isSpring = false;
				}
			}

			newState = composite;
		}

		if (newState == AnimState::Idle) {
			// Measured in the original: the idle gap counts from the previous flourish finishing
			bool holdIdleTimer = (!_levelHandler->IsReforged() && _currentTransition != nullptr);
			if (holdIdleTimer) {
				// Not idle while a transition is playing
			} else if (_idleTime > (_levelHandler->IsReforged() ? 600.0f : (_playerType == PlayerType::Jazz ? LegacyJazzIdleBoredTime : LegacyIdleBoredTime))) {
				// The original's Jazz waits longer for the first one, then counts on from 70 ticks
				_idleTime = (!_levelHandler->IsReforged() && _playerType == PlayerType::Jazz ? LegacyJazzIdleBoredTime - LegacyIdleBoredTime : 0.0f);

				if (_currentTransition == nullptr) {
					constexpr StringView IdleBored[] = {
						"IdleBored1"_s, "IdleBored2"_s, "IdleBored3"_s, "IdleBored4"_s, "IdleBored5"_s
					};
					std::int32_t maxIdx = GetCharacterTraits(_playerType).IdleBoredAnimCount;
					if (maxIdx > 0) {
						std::int32_t selectedIdx = Random().Fast(0, maxIdx);
						if (SetTransition((AnimState)(536870944 + selectedIdx), true)) {
							PlayPlayerSfx(IdleBored[selectedIdx]);
						}
					}
				}
			} else {
				_idleTime += timeMult;
			}
		} else {
			_idleTime = 0.0f;
		}

		SetAnimation(newState);

		if (!_isAttachedToPole) {
			switch (oldState) {
				case AnimState::Walk:
					// Reforged only, outside it this is a speed band, not a transition
					if (newState == AnimState::Dash && _levelHandler->IsReforged()) {
						SetTransition(AnimState::TransitionRunToDash, true);
					}
					break;
				// The stop pose is picked by speed after this switch
				case AnimState::Dash:
					break;
				case AnimState::Fall:
				case AnimState::Freefall:
					if (newState == AnimState::Idle) {
						// The metadata's landing pose runs much slower than the original's
						if (SetTransition(AnimState::TransitionFallToIdle, true) && !_levelHandler->IsReforged() &&
							_currentTransition != nullptr && _currentTransition->FrameCount > 0) {
							_renderer.AnimDuration = _currentTransition->FrameCount * LandAnimFrameTicks / LegacyTickRate;
						}
					}
					break;
				case AnimState::Idle:
					if (newState == AnimState::Jump) {
						SetTransition(AnimState::TransitionIdleToJump, true);
					} else if (newState != AnimState::Idle) {
						_inLedgeTransition = false;
						if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionLedge) {
							CancelTransition();
						}
					} else if (!_inLedgeTransition && !stopPoseShowing && _carryingObject == nullptr && std::abs(_speed.X) < 1.0f && std::abs(_speed.Y) < 1.0f) {
						AABBf aabbL = AABBf(AABBInner.L + 2, AABBInner.B - 10, AABBInner.L + 4, AABBInner.B + 28);
						AABBf aabbR = AABBf(AABBInner.R - 4, AABBInner.B - 10, AABBInner.R - 2, AABBInner.B + 28);
						TileCollisionParams params = { TileDestructType::None, true };
						if (IsFacingLeft()
							? (_levelHandler->IsPositionEmpty(this, aabbL, params) && !_levelHandler->IsPositionEmpty(this, aabbR, params))
							: (!_levelHandler->IsPositionEmpty(this, aabbL, params) && _levelHandler->IsPositionEmpty(this, aabbR, params))) {

							_inLedgeTransition = true;
							if (_playerType == PlayerType::Spaz) {
								// Spaz's and Lori's animation should be continual, so reset it in callback
								SetTransition(AnimState::TransitionLedge, true, [this]() {
									_inLedgeTransition = false;
								});
							} else {
								SetTransition(AnimState::TransitionLedge, true);
							}

							PlayPlayerSfx("Ledge"_s);
						}
					}
					break;
			}
		}

		ApplyStopAnimation(sliding);
		UpdateHookIdleAnimation(timeMult, newState);
		UpdateLegacyRunAnimSpeed();
	}

	void Player::UpdateLegacyRunAnimSpeed()
	{
		// A playing transition owns its duration, so this runs after ApplyStopAnimation()
		if (_levelHandler->IsReforged() || _currentTransition != nullptr || _renderer.FrameCount <= 0) {
			return;
		}

		AnimState state = _currentAnimation->State;
		if ((state & AnimState::Dizzy) == AnimState::Dizzy) {
			// The dizzy walk keeps the rate from its metadata, the slow dizzy speed would make it crawl
			return;
		}

		float frameTicks;
		if ((state & AnimState::Spring) == AnimState::Spring) {
			// The spring launch pose follows the vertical speed, the shooting pose keeps its own rate
			if ((state & AnimState::Shoot) == AnimState::Shoot) {
				return;
			}
			float speedTicks = std::abs(_speed.Y) / LegacyFrameRateScale;
			frameTicks = std::clamp(LegacyRunAnimFrameTicks - speedTicks,
				LegacySpringAnimMinFrameTicks, LegacySpringAnimMaxFrameTicks);
		} else if ((state & HorizontalAnimMask) != AnimState::Idle && (state & VerticalAnimMask) == AnimState::Idle &&
			(state & AnimState::Freefall) != AnimState::Freefall) {
			// Grounded running only, airborne poses keep their own rate
			float speedTicks = std::abs(_speed.X) / LegacyFrameRateScale;
			frameTicks = std::max(LegacyRunAnimMinFrameTicks, LegacyRunAnimFrameTicks - speedTicks);
		} else {
			return;
		}

		float duration = _renderer.FrameCount * frameTicks / LegacyTickRate;
		if (duration == _renderer.AnimDuration) {
			return;
		}

		// Rescaled to keep the animation phase
		if (_renderer.AnimDuration > 0.0f) {
			_renderer.AnimTime *= duration / _renderer.AnimDuration;
		}
		_renderer.AnimDuration = duration;
	}

	void Player::UpdateHookIdleAnimation(float timeMult, AnimState newState)
	{
		// Hanging still on a vine alternates idle and flavor poses, the lizard copter (also Hook) loops the flavor.
		// Moving or shooting ends it, because `newState` is then not exactly Hook.
		bool hangingOnVine = (_suspendType != SuspendType::None);
		bool hangingOnCopter = (_activeModifier == Modifier::LizardCopter);
		if (newState != AnimState::Hook || (!hangingOnVine && !hangingOnCopter)) {
			_hookIdleTime = 0.0f;
			if (_inHookIdleFlavor) {
				_inHookIdleFlavor = false;
				CancelTransition();
			}
			return;
		}

		// A copter loops it instead of alternating, as in the original
		if (hangingOnCopter) {
			// But not over the tail of a shot
			if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionHookShootToHook) {
				_inHookIdleFlavor = false;
				return;
			}
			// Keyed on what is playing, a shot replaces the transition without clearing the flag
			if (_currentTransition == nullptr || _currentTransition->State != AnimState::TransitionHookIdleFlavor) {
				_inHookIdleFlavor = true;
				IssueHookIdleFlavor();
			}
			return;
		}

		_hookIdleTime += timeMult;
		if (_hookIdleTime >= LegacyHookIdleCycle * 2.0f) {
			_hookIdleTime -= LegacyHookIdleCycle * 2.0f;
		}

		bool wantFlavor = (_hookIdleTime >= LegacyHookIdleCycle);
		if (wantFlavor == _inHookIdleFlavor) {
			return;
		}

		if (wantFlavor) {
			_inHookIdleFlavor = true;
			IssueHookIdleFlavor();
		} else {
			_inHookIdleFlavor = false;
			CancelTransition();
		}
	}

	bool Player::ShouldCancelTransitionOnFire() const
	{
		if (_currentTransition == nullptr) {
			return false;
		}
		// Non-cancellable endings (of a shot or a special move) that a new shot must still replace
		AnimState state = _currentTransition->State;
		return (state == AnimState::Spring ||
			state == AnimState::TransitionShootToIdle ||
			state == AnimState::TransitionHookShootToHook ||
			state == AnimState::TransitionCopterShootToCopter ||
			state == AnimState::TransitionFallShootToFall ||
			state == AnimState::TransitionUppercutEnd);
	}

	void Player::IssueHookIdleFlavor()
	{
		// Restarted from the finish callback, cancelling clears the flag first. A missing animation would
		// run the callback at once and recurse endlessly, so it stays off.
		if (_metadata == nullptr || _metadata->FindAnimation(AnimState::TransitionHookIdleFlavor) == nullptr) {
			_inHookIdleFlavor = false;
			return;
		}
		SetTransition(AnimState::TransitionHookIdleFlavor, true, [this]() {
			if (_inHookIdleFlavor) {
				IssueHookIdleFlavor();
			}
		});
	}

	bool Player::IsSlidingToHalt()
	{
		// Coasting to a stop rather than steering, regardless of speed. Carries and rev-ups are excluded.
		// A crouch is a deliberate input, not coasting
		if ((_currentAnimation->State & AnimState::Crouch) == AnimState::Crouch) {
			return false;
		}
		// A shot replaces the skid, in both modes
		if (_fireFramesLeft > 0.0f) {
			return false;
		}
		// The special move's ending pose, the move itself is already cleared by then
		if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionUppercutEnd) {
			return false;
		}
		return (CanJump() && _controllable && _currentSpecialMove == SpecialMoveType::None &&
			_suspendType == SuspendType::None && _activeModifier == Modifier::None && !_inWater &&
			_revUp.LaunchLeft <= 0.0f && !IsRevvingUp() && _revUp.EndLeft <= 0.0f && _keepRunningTime <= 0.0f &&
			std::abs(_levelHandler->PlayerHorizontalMovement(this)) <= 0.4f);
	}

	void Player::EnterStopPhase(StopPhase phase)
	{
		// Measured in the original: skids on `walk_stop`, slides on `dash_stop` and settles on `run_stop`
		AnimState pose;
		switch (phase) {
			case StopPhase::Slide: pose = AnimState::TransitionDashToIdle; break;
			case StopPhase::Settle: pose = AnimState::TransitionRunToIdle; break;
			default: pose = AnimState::TransitionWalkToIdle; break;
		}

		// The next pose is issued from the finish callback, the flag ignores the outgoing transition's callback
		_stopPhaseChanging = true;
		_inIdleTransition = true;
		SetTransition(pose, true, [this]() { OnStopPoseFinished(); });
		_stopPhaseChanging = false;
		_stopPhase = phase;

		if (phase == StopPhase::Hold) {
			ParkStopPose();
		}
	}

	void Player::ParkStopPose()
	{
		// Holds the skid on its last frame until the player stops, as the original does for a slow slide
		if (_renderer.FrameCount > 0 && _renderer.AnimDuration > 0.0f) {
			_renderer.AnimTime = _renderer.AnimDuration * (_renderer.FrameCount - 0.5f) / _renderer.FrameCount;
		}
	}

	void Player::OnStopPoseFinished()
	{
		// Also reached when the pose is replaced or cancelled
		if (_stopPhaseChanging || !_inIdleTransition || !IsSlidingToHalt()) {
			return;
		}

		switch (_stopPhase) {
			case StopPhase::Skid:
				// A slow slide just holds the skid until the player stops
				EnterStopPhase(std::abs(_speed.X) >= StopSettleSpeed ? StopPhase::Slide : StopPhase::Hold);
				break;
			case StopPhase::Slide:
			case StopPhase::Hold:
				// `dash_stop` loops while the speed keeps it, a transition can't loop by itself
				EnterStopPhase(_stopPhase);
				break;
			case StopPhase::Settle:
				// Standing follows it, and only it
				_stopPhase = StopPhase::None;
				_inIdleTransition = false;
				break;
			default:
				break;
		}
	}

	void Player::ApplyStopAnimation(bool sliding)
	{
		if (!sliding) {
			if (_stopPhase != StopPhase::None) {
				// Moving again, or no longer in a state that can slide at all
				_stopPhase = StopPhase::None;
				_inIdleTransition = false;
				CancelTransition();
			}
			return;
		}

		float absSpeedX = std::abs(_speed.X);
		switch (_stopPhase) {
			case StopPhase::None:
				if (absSpeedX > 0.0f) {
					EnterStopPhase(StopPhase::Skid);
				}
				break;
			case StopPhase::Slide:
				if (absSpeedX < StopSettleSpeed) {
					EnterStopPhase(StopPhase::Settle);
				}
				break;
			case StopPhase::Hold:
				if (absSpeedX <= 0.0f) {
					_stopPhase = StopPhase::None;
					_inIdleTransition = false;
					CancelTransition();
				} else {
					ParkStopPose();
				}
				break;
			default:
				break;
		}
	}

	void Player::PushSolidObjects(float timeMult)
	{
		// Re-established below and in OnHitWall(), or held by a pushed object that isn't solid
		_pushContactThisFrame = (_pushObjectHoldTime > 0.0f);
		if (_pushObjectHoldTime > 0.0f) {
			_pushObjectHoldTime -= timeMult;
			_pushFramesLeft = 12.0f;
		}
		// A kick met a pushable, set only by the push path below (not by a plain wall)
		_kickPushedThisFrame = false;

		if (_pushFramesLeft > 0.0f) {
			_pushFramesLeft -= timeMult;
		} else {
			_canPushFurther = false;
		}

		// Measured in the original: a sidekick pushes at the ordinary push speed, only while it has distance left
		bool kickActive = (!_levelHandler->IsReforged() && _currentSpecialMove == SpecialMoveType::Sidekick);
		bool kickPushing = (kickActive && _sidekickDistanceLeft > 0.0f);
		// And when the drive ends, the object stops with it
		bool kickStopping = (kickActive && !kickPushing && _kickWasPushing);
		_kickWasPushing = kickPushing;
		if (kickPushing || kickStopping || (CanJump() && _controllable && _controllableExternal && _isActivelyPushing /*&& std::abs(_speed.X) > 0.0f*/)) {
			float offset = (IsFacingLeft() ? -4.0f : 4.0f);
			AABBf hitbox = { AABBInner.L + offset, AABBInner.T + 8.0f, AABBInner.R + offset, AABBInner.B - 14.0f };
			TileCollisionParams params = { TileDestructType::None, false };
			ActorBase* collider;
			if (!_levelHandler->IsPositionEmpty(this, hitbox, params, &collider)) {
				if (auto* solidObject = runtime_cast<SolidObjectBase>(collider)) {
					SetState(ActorState::IsSolidObject, false);
					if (kickStopping) {
						solidObject->StopPushing();
					} else {
						// A kick pushes by facing, its speed may already be zero
						float pushSpeedX = solidObject->Push(kickPushing ? IsFacingLeft() : (_speed.X < 0), timeMult);
						OnPushSolidObject(timeMult, pushSpeedX);
						_kickPushedThisFrame = kickPushing;
					}
					SetState(ActorState::IsSolidObject, true);
				}
			}
		} else {
			// A solid object or a player on our head, only local co-op restricts movement (online it's cosmetic)
			bool liftedBySolid = false;
			if (GetState(ActorState::IsSolidObject)) {
				AABBf aabb = AABBf(AABBInner.L, AABBInner.T - 20.0f, AABBInner.R, AABBInner.T + 6.0f);
				TileCollisionParams params = { TileDestructType::None, false };
				ActorBase* collider;
				ActorState prevState = GetState();
				SetState(ActorState::CollideWithTileset, false);
				if (!_levelHandler->IsPositionEmpty(this, aabb, params, &collider)) {
					if (auto* solidObject = runtime_cast<SolidObjectBase>(collider)) {
						liftedBySolid = (AABBInner.T >= solidObject->AABBInner.T);
					}
				}
				SetState(prevState);
			}

			// Only locally or on the server, an online client gets `_beingStoodOn` from the server
			bool authoritative = (_levelHandler->IsServer() || _levelHandler->CanPlayersCollide());
			bool stoodOnByPlayer = (authoritative && IsBeingStoodOnByPlayer());
			// Only local splitscreen co-op turns being stood on into a real (movement-restricting) lift
			bool stoodOnRestricts = (stoodOnByPlayer && _levelHandler->CanPlayersCollide());
			if (liftedBySolid || stoodOnRestricts) {
				if (!_isLifting && std::abs(_speed.Y) < 1.0f) {
					_isLifting = true;
					SetTransition(AnimState::TransitionLiftStart, true);
				}
			} else {
				_isLifting = false;
			}
			// Cosmetic-only "being stood on" (online): drives the lift pose without restricting movement
			if (authoritative) {
				_beingStoodOn = (stoodOnByPlayer && !stoodOnRestricts);
			}
		}
	}

	void Player::CheckEndOfSpecialMoves(float timeMult)
	{
		// Buttstomp
		if (_currentSpecialMove == SpecialMoveType::Buttstomp && (CanJump() || _suspendType != SuspendType::None)) {
			EndDamagingMove();
			if (_suspendType == SuspendType::None && !_isSpring) {
				_stompLandedPending = true;
				std::int32_t tx = (std::int32_t)_pos.X / 32;
				std::int32_t ty = ((std::int32_t)_pos.Y + 24) / 32;

				std::uint8_t* eventParams;
				if (_levelHandler->EventMap()->GetEventByPosition(tx, ty, &eventParams) == EventType::GemStomp) {
					_levelHandler->EventMap()->StoreTileEvent(tx, ty, EventType::Empty);

					for (std::int32_t i = 0; i < 8; i++) {
						float fx = Random().NextFloat(-12.0f, 12.0f);
						float fy = Random().NextFloat(-2.0f, 0.2f);

						std::uint8_t spawnParams[Events::EventSpawner::SpawnParamsSize] = { 0, 0x01 | 0x04 };
						std::shared_ptr<ActorBase> actor = _levelHandler->EventSpawner()->SpawnEvent(EventType::Gem, spawnParams, ActorState::None, Vector3i((std::int32_t)(_pos.X + fx * 2.0f), (std::int32_t)(_pos.Y + fy * 4.0f), _renderer.GetLayer() - 10));
						if (actor != nullptr) {
							actor->AddExternalForce(fx, fy);
							_levelHandler->AddActor(actor);
						}
					}
				}

				if (_levelHandler->IsReforged()) {
					_controllable = false;
					SetTransition(AnimState::TransitionButtstompEnd, false, [this]() {
						_controllable = true;
					});
				} else {
					// The original descends in whole steps and hops when the last one ends deep in the floor
					float fallen = _pos.Y - 1.0f - _stompDiveStartY;
					float overshoot = std::ceil(fallen / LegacyButtstompStep) * LegacyButtstompStep - fallen;
					// A held jump still launches from the floor the next tick, the hop doesn't take the footing away
					bool jumpHeld = (IsContinuousJumpAllowed() && _levelHandler->PlayerActionPressed(this, PlayerAction::Jump));
					if (fallen > 0.0f && overshoot >= LegacyButtstompHopDepth && !jumpHeld) {
						_speed.Y = -LegacyButtstompHopSpeed;
						_riseFromFloatUp = true;
						_riseOwnedByJump = false;
						SetState(ActorState::CanJump, false);
					} else {
						SetTransition(AnimState::TransitionButtstompEnd, true);
					}
				}
			} else {
				_controllable = true;
			}
		}

		// Uppercut - Reforged ends it once the rise has decayed, the original after a fixed time
		if (_currentSpecialMove == SpecialMoveType::Uppercut && _currentTransition == nullptr && ((_currentAnimation->State & AnimState::Uppercut) == AnimState::Uppercut) &&
			(_levelHandler->IsReforged() ? _speed.Y > -2.0f : _uppercutTimeLeft <= 0.0f)) {
			EndDamagingMove();
		}

		// Sidekick - the dash covers a fixed distance, so the distance itself is counted
		bool sidekickSpent = false;
		// Only while the move is in progress, other endings leave a remainder behind
		if (_currentSpecialMove == SpecialMoveType::Sidekick && _sidekickDistanceLeft > 0.0f) {
			// A kick held up by a pushable spends what it meant to travel, or it would never end (measured)
			float travelled;
			if (_kickPushedThisFrame) {
				travelled = (_playerType == PlayerType::Lori
					? LegacyLoriKickPushDrain
					: LegacyAppliedSpeedCap) * timeMult;
			} else {
				travelled = std::abs(_pos.X - _frameStartPos.X);
			}
			_sidekickDistanceLeft -= travelled;
			// A remainder below the float resolution of the position would never be worked off (mid-air freeze)
			if (_sidekickDistanceLeft < SidekickDistanceEpsilon) {
				_sidekickDistanceLeft = 0.0f;
			}
			if (_sidekickDistanceLeft <= 0.0f) {
				_sidekickDistanceLeft = 0.0f;
				_externalForce.X = 0.0f;
				sidekickSpent = true;
				// Measured in the original: Spaz's kick ending with Jump held starts a jump (before the clamp, so the
				// boost uses the kick's speed). Grounded is asked of the tileset, the kick cleared CanJump. Lori's
				// kick repeats instead.
				if (!_levelHandler->IsReforged() && _playerType != PlayerType::Lori &&
					_levelHandler->PlayerActionPressed(this, PlayerAction::Jump) &&
					(_carryingObject != nullptr || HasLegacyFloorBelow())) {
					BeginStandardJump(timeMult);
				}

				if (_playerType == PlayerType::Lori) {
					_speed.X = 0.0f;
				} else if (_levelHandler->IsReforged()) {
					_speed.X = std::clamp(_speed.X, -LegacyWalkSpeed, LegacyWalkSpeed);
				} else {
					// Measured in the original: Lori stops dead, Spaz snaps to the walk cap only with Run up,
					// the same clamp every carry ends with
					float exitCap = (_isRunPressed ? LegacyCarryExitRunSpeed : LegacyWalkSpeed);
					_speed.X = std::clamp(_speed.X, -exitCap, exitCap);
				}
			}
		}

		if (_currentSpecialMove == SpecialMoveType::Sidekick && _currentTransition == nullptr && (sidekickSpent || _controllable || std::abs(_speed.X) < 0.01f)) {
			EndDamagingMove();
			_controllable = true;
			_controllableTimeout = 0.0f;
			// Lori's kick has its own ending outside Reforged
			bool loriOwnEnding = (_playerType == PlayerType::Lori && !_levelHandler->IsReforged());
			if (_suspendType == SuspendType::None && !loriOwnEnding) {
				// Non-cancellable, or the next base state change would drop it at once, a jump force-cancels it
				if (SetTransition(AnimState::TransitionUppercutEnd, false) && _renderer.AnimDuration > 0.0f) {
					_renderer.AnimDuration /= SidekickEndSpeedUp;
				}
			}
		}

		// Copter Ears
		if (_activeModifier != Modifier::Copter && _activeModifier != Modifier::LizardCopter) {
			if (_copterFramesLeft <= 0.0f) {
				_copterCarried = false;
			}
			// TODO: Is this still needed?
			bool cancelCopter;
			if ((_currentAnimation->State & AnimState::Copter) == AnimState::Copter) {
				const CharacterProfile& profile = _characterProfile;
				_copterAirTime += timeMult;
				cancelCopter = (CanJump() || _suspendType != SuspendType::None || _copterFramesLeft <= 0.0f ||
					_copterAirTime >= profile.CopterDurationMax / LegacyFrameRateScale);

				SetCopterFlight(_copterFramesLeft - timeMult, FlightType::Normal);
				// Gravity is kept off every frame, a warp turns it back on and the copter survives a warp
				if (!_levelHandler->IsReforged()) {
					SetState(ActorState::ApplyGravitation, false);
				}
				// The descent is the copter's own acceleration, not level gravity (measured in the original)
				float descentSpeed = GetCopterDescentSpeed(profile);
				if (_levelHandler->IsReforged()) {
					_speed.Y = std::min(_speed.Y + _levelHandler->GetGravity() * timeMult, descentSpeed);
				} else if (_inFloatUpArea) {
					// The field holds the speed
				} else if (profile.CopterSpeedY >= 0.0f && _speed.Y < 0.0f) {
					// Lifted by a float-up field, the rise fades like a jump's
					_speed.Y = std::min<float>(_speed.Y + (_wasJumpPressed ? LegacyRiseGravity : LegacyRiseGravityReleased) * timeMult, 0.0f);
				} else if (profile.CopterSpeedY >= 0.0f) {
					// The wind-up scales with the speed, measured at 0.5, 1 and 3
					_speed.Y = std::min(_speed.Y + LegacyCopterWindUp * profile.CopterSpeedY * timeMult, descentSpeed);
				} else if (_speed.Y > 0.0f) {
					// Rising ears brake a fall first, see LegacyCopterAscentBrake
					_speed.Y = std::max(_speed.Y - LegacyCopterAscentBrake * timeMult, 0.0f);
				} else {
					// ...and then rise only while Jump is held, a released key starts the wind-up again from zero
					if (!_wasJumpPressed) {
						_speed.Y = 0.0f;
					}
					_speed.Y = std::max(_speed.Y + LegacyCopterWindUp * profile.CopterSpeedY * timeMult, descentSpeed);
				}

				// Descending sideways, the ears drop the player straight onto a floor that is close, see LegacyCopterFloorSnap
				if (!_levelHandler->IsReforged() && !cancelCopter && _speed.Y > 0.0f && _speed.X != 0.0f) {
					TileCollisionParams params = { TileDestructType::None, true };
					AABBf below = ToGravitySpace(AABBInner) + Vector2f(0.0f, LegacyCopterFloorSnap);
					if (!_levelHandler->IsPositionEmpty(this, ToGravitySpace(below), params)) {
						for (float drop = LegacyCopterFloorSnap - 0.25f; drop > 0.0f; drop -= 0.25f) {
							if (MoveInstantly(ToGravitySpace(Vector2f(0.0f, drop)), MoveType::Relative)) {
								break;
							}
						}
						_copterLandGraceLeft = LegacyCopterLandGrace;
					}
				}
			} else if (_copterCarried && _copterFramesLeft > 0.0f) {
				// Carried over a landing: the counter runs during the rise, and the ears take over once the player falls
				cancelCopter = false;
				SetCopterFlight(_copterFramesLeft - timeMult, FlightType::Normal);
				if (_copterFramesLeft > 0.0f && !CanJump() && _speed.Y >= 0.0f && _suspendType == SuspendType::None) {
					SetAnimation(AnimState::Copter);
					SetState(ActorState::ApplyGravitation, false);
#if defined(WITH_AUDIO)
					if (_copterSound == nullptr) {
						_copterSound = PlaySfx("Copter"_s, 0.6f, 1.5f);
						if (_copterSound != nullptr) {
							_copterSound->SetLooping(true);
						}
					}
#endif
				}
			} else {
				cancelCopter = ((_currentAnimation->State & AnimState::Fall) == AnimState::Fall && _copterFramesLeft > 0.0f);
			}

			if (cancelCopter) {
				// A landing the ears dropped onto keeps the counter for a moment, see LegacyCopterLandGrace
				if (_copterLandGraceLeft <= 0.0f || _copterCarried || _copterFramesLeft <= 0.0f || _suspendType != SuspendType::None) {
					_copterFramesLeft = 0.0f;
					_copterCarried = false;
				}
				SetAnimation(_currentAnimation->State & ~AnimState::Copter);
				if (!_isAttachedToPole) {
					SetState(ActorState::ApplyGravitation, true);
				}
				// A flight ending doesn't hand the airtime's attempt back
			}
		}
	}

	void Player::CheckSuspendState(float timeMult)
	{
		if (_suspendTime > 0.0f) {
			_suspendTime -= timeMult;
			return;
		}

		// A bird flies past vines and hooks rather than grabbing them
		if (_suspendType == SuspendType::SwingingVine || _activeModifier != Modifier::None || IsBird()) {
			return;
		}

		auto tiles = _levelHandler->TileMap();
		if (tiles == nullptr) {
			return;
		}

		AnimState currentState = _currentAnimation->State;

		SuspendType newSuspendState = tiles->GetTileSuspendState(_pos.X, _pos.Y - 1.0f);
		Vector2f snapOffset = Vector2f::Zero;

		if (_suspendType != SuspendType::None) {
			// Already attached, the plain point check decides when the player slides off the end of a vine
			if (newSuspendState == _suspendType) {
				return;
			}
		} else {
			// The grab box is anchored to where the settle loop below parks the player
			constexpr float ContactOffset = 4.0f;
			// A falling player catches the vine a bit past the contact line, it looks better
			constexpr float ContactDelay = 4.0f;
			// Vines and hooks spanning only a single tile would be nearly impossible to grab without this
			constexpr float ToleranceX = 14.0f;
			// How much higher than the grab line the vine may be and still be caught
			constexpr float ToleranceUp = 2.0f;
			// The player reaches higher while rising
			constexpr float ToleranceUpRising = 8.0f;

			// The box covers the whole distance travelled this frame, so a fast player can't tunnel through a vine
			float sweep = std::abs(_speed.Y) * timeMult;
			float grabLine = ContactOffset + (_speed.Y > 0.0f ? ContactDelay : 0.0f);
			float reachUp = (!CanJump() && _speed.Y < 0.0f ? ToleranceUpRising : ToleranceUp);

			float toleranceUp = grabLine + reachUp + (_speed.Y > 0.0f ? sweep : 0.0f);
			float toleranceDown = -grabLine + (_speed.Y < 0.0f ? sweep : 0.0f);

			newSuspendState = tiles->GetTileSuspendState(_pos.X, _pos.Y - 1.0f, ToleranceX, toleranceUp, toleranceDown, snapOffset);
			if (newSuspendState == SuspendType::None) {
				return;
			}
		}

		if (newSuspendState != SuspendType::None && _playerType != PlayerType::Frog && _frozenTimeLeft <= 0.0f) {
			// Grabbing a vine or a hook cancels an ongoing buttstomp
			if (_currentSpecialMove == SpecialMoveType::Buttstomp) {
				EndDamagingMove();
			}

			if (_currentSpecialMove == SpecialMoveType::None) {
				// Align with the found attachment point, but never through a solid wall or a ceiling
				if (snapOffset != Vector2f::Zero && !MoveInstantly(snapOffset, MoveType::Relative)) {
					return;
				}

				_suspendType = newSuspendState;
				SetState(ActorState::ApplyGravitation, false);

				if (_speed.Y > 0.0f && newSuspendState == SuspendType::Vine) {
					PlayPlayerSfx("HookAttach"_s, 0.8f, 1.2f);
				}

				_speed.Y = 0.0f;
				_externalForce.Y = 0.0f;
				_isFreefall = false;
				_isSpring = false;
				_copterFramesLeft = 0.0f;

				if (newSuspendState == SuspendType::Hook || _wasFirePressed) {
					_speed.X = 0.0f;
					_externalForce.X = 0.0f;
				}

				// A fast approach can grab from above the vine, so search down for it first
				constexpr float MaxSettleSearch = 32.0f;
				float settleSearched = 0.0f;
				while (settleSearched < MaxSettleSearch && tiles->GetTileSuspendState(_pos.X, _pos.Y - 1) == SuspendType::None) {
					MoveInstantly(Vector2f(0.0f, 1.0f), MoveType::Relative | MoveType::Force);
					settleSearched += 1.0f;
				}
				if (tiles->GetTileSuspendState(_pos.X, _pos.Y - 1) == SuspendType::None) {
					// Nothing within reach, put the player back and let the jump carry on
					MoveInstantly(Vector2f(0.0f, -settleSearched), MoveType::Relative | MoveType::Force);
					_suspendType = SuspendType::None;
					SetState(ActorState::ApplyGravitation, true);
					return;
				}

				// Move downwards until we're on the standard height
				while (tiles->GetTileSuspendState(_pos.X, _pos.Y - 1) != SuspendType::None) {
					MoveInstantly(Vector2f(0.0f, 1.0f), MoveType::Relative | MoveType::Force);
				}
				MoveInstantly(Vector2f(0.0f, -1.0f), MoveType::Relative | MoveType::Force);

				SetAnimation(AnimState::Hook);
			}
		} else {
			_suspendType = SuspendType::None;
			_suspendTime = 8.0f;
			if ((currentState & (AnimState::Buttstomp | AnimState::Copter)) == AnimState::Idle && !_isAttachedToPole) {
				SetState(ActorState::ApplyGravitation, true);
			}
		}
	}

	void Player::OnHandleWater(float timeMult)
	{
		// A bird goes on flying under water, it doesn't swim, nor does a frog in the original, which hops there as on land
		if (IsBird() || (_playerType == PlayerType::Frog && !_levelHandler->IsReforged())) {
			if (_inWater) {
				_inWater = false;
				_renderer.SetRotation(0.0f);
				if (!IsBird()) {
					SetState(ActorState::ApplyGravitation, true);
				}
			}
			return;
		}

		// Nobody swims with low-gravity water, only gravity is lower there
		if (_levelHandler->GetWaterInteraction() == WaterInteraction::LowGravity) {
			if (_inWater) {
				_inWater = false;
				SetState(ActorState::ApplyGravitation | ActorState::CanJump, true);
				_renderer.SetRotation(0.0f);
			}
			return;
		}

		// Far from the surface the water moved (by a script), so no cooldown, splash or push
		const float waterLevel = _levelHandler->GetPlayerWaterLevel();
		const bool farFromSurface = (std::abs(_pos.Y - waterLevel) > 40.0f);
		// The original starts swimming deeper than it stops, with no cooldown and no push out
		const bool legacy = !_levelHandler->IsReforged();
		const float enterLevel = waterLevel + (legacy ? LegacyWaterEnterDepth : 0.0f);
		const float exitLevel = waterLevel + (legacy ? LegacyWaterExitDepth : 0.0f);

		if (_inWater) {
			if (_pos.Y >= exitLevel) {
				SetState(ActorState::ApplyGravitation, false);

				if (std::abs(_speed.X) > 1.0f || std::abs(_speed.Y) > 1.0f) {
					float angle;
					if (_speed.X == 0.0f) {
						if (IsFacingLeft()) {
							angle = atan2Approx(-_speed.Y, -std::numeric_limits<float>::epsilon());
						} else {
							angle = atan2Approx(_speed.Y, std::numeric_limits<float>::epsilon());
						}
					} else if (_speed.X < 0.0f) {
						angle = atan2Approx(-_speed.Y, -_speed.X);
					} else {
						angle = atan2Approx(_speed.Y, _speed.X);
					}

					if (angle > fPi) {
						angle = angle - fTwoPi;
					}

					_renderer.SetRotation(std::clamp(angle, -fPiOver3, fPiOver3));
				} else {
					// It levels out once the player stops, shots go along it (see GetFirePointAndAngle())
					float angle = _renderer.GetRotation();
					if (angle != 0.0f) {
						float step = SwimLevelOutSpeed * timeMult;
						_renderer.SetRotation(std::abs(angle) > step ? angle - std::copysign(step, angle) : 0.0f);
					}
				}

				// Adjust swimming animation speed
				if (_currentTransition == nullptr) {
					_renderer.AnimDuration = std::max(_currentAnimation->AnimDuration + 1.0f - Vector2f(_speed.X, _speed.Y).Length() * 0.26f, 0.4f);
				}

			} else if (legacy || _waterCooldownLeft <= 0.0f || farFromSurface) {
				_inWater = false;
				_waterCooldownLeft = 20.0f;

				SetState(ActorState::ApplyGravitation | ActorState::CanJump, true);
				_renderer.SetRotation(0.0f);

				SetAnimation(AnimState::Jump);

				if (legacy) {
					// The rise out of the water decays like a jump, by the live key
					_jumpReleased = !_levelHandler->PlayerActionPressed(this, PlayerAction::Jump);
					_riseOwnedByJump = false;
				}
				if (!farFromSurface) {
					if (!legacy) {
						_externalForce.Y = -0.6f;
					}
					OnWaterSplash(Vector2f(_pos.X, waterLevel), false);
				}
			}
		} else {
			if (_pos.Y >= enterLevel && (legacy || _waterCooldownLeft <= 0.0f || farFromSurface)) {
				_inWater = true;
				_waterCooldownLeft = 20.0f;
				_flyCheatActive = false;

				if (_activeModifier == Modifier::Copter || _activeModifier == Modifier::Airboard) {
					SetModifier(Modifier::None);
				}

				_controllable = true;
				EndDamagingMove();

				if (!farFromSurface) {
					OnWaterSplash(Vector2f(_pos.X, waterLevel), true);
				}
			}

			// Adjust walking animation speed, outside Reforged UpdateLegacyRunAnimSpeed() does it
			if (_levelHandler->IsReforged() && _currentAnimation->State == AnimState::Walk && _currentTransition == nullptr) {
				_renderer.AnimDuration = _currentAnimation->AnimDuration * (1.4f - 0.4f * std::min(std::abs(_speed.X), MaxRunningSpeed) / MaxRunningSpeed);
			}
		}
	}

	void Player::OnHandleAreaEvents(float timeMult, bool& areaWeaponAllowed, std::int32_t& areaWaterBlock)
	{
		areaWeaponAllowed = true;
		areaWaterBlock = -1;
		// Re-sampled below
		_inFloatUpArea = false;
		_inGravityFlipArea = false;

		auto events = _levelHandler->EventMap();
		if (events == nullptr) {
			return;
		}

		// Tile events are sampled along the whole path, so a fast player doesn't skip any tile
		constexpr float SweepStep = Tiles::TileSet::DefaultTileSize / 2;
		// Only an upper bound, a teleport resets the path anyway
		constexpr std::int32_t MaxSweepSamples = 16;

		Vector2f delta = _pos - _frameStartPos;
		float distance = std::max(std::abs(delta.X), std::abs(delta.Y));
		std::int32_t sampleCount = (distance > SweepStep
			? std::min<std::int32_t>((std::int32_t)(distance / SweepStep) + 1, MaxSweepSamples)
			: 1);

		// Only the sample that first enters a tile may act on its event
		Vector2i lastTile = Vector2i(INT32_MIN, INT32_MIN);
		bool statesHandled = false;

		for (std::int32_t i = 1; i <= sampleCount; i++) {
			// From just past the frame's start position to exactly the current position
			bool isLastSample = (i == sampleCount);
			Vector2f samplePos = (isLastSample ? _pos : _frameStartPos + delta * ((float)i / sampleCount));

			// Rounded the same way as EventMap::GetEventByPosition()
			Vector2i tile = Vector2i((std::int32_t)samplePos.X / Tiles::TileSet::DefaultTileSize,
				(std::int32_t)samplePos.Y / Tiles::TileSet::DefaultTileSize);

			AreaEventPass pass = (isLastSample ? AreaEventPass::States : AreaEventPass::None);
			if (tile != lastTile) {
				pass |= AreaEventPass::Effects;
				lastTile = tile;
			}
			if (pass == AreaEventPass::None) {
				continue;
			}

			statesHandled |= isLastSample;

			if (HandleAreaEventAt(samplePos.X, samplePos.Y, timeMult, pass, areaWeaponAllowed, areaWaterBlock)) {
				break;
			}
		}

		// An event stopped the walk early, the state pass still has to run at the final position
		if (!statesHandled) {
			HandleAreaEventAt(_pos.X, _pos.Y, timeMult, AreaEventPass::States, areaWeaponAllowed, areaWaterBlock);
		}

		// Entering or leaving an area that flips the gravity while inside
		if (_inGravityFlipArea != _inGravityFlipAreaPrev) {
			_inGravityFlipAreaPrev = _inGravityFlipArea;
			SetGravityFlipped(!IsGravityFlipped());
		}

		// Leaving the tile of the last script callback lets it be called again
		Vector2i currentTile = GetTileCoords(_pos.X, _pos.Y);
		if (_lastCallbackTile != currentTile) {
			_lastCallbackTile = Vector2i(INT32_MIN, INT32_MIN);
		}
		if (_lastTriggerZoneTile != currentTile) {
			_lastTriggerZoneTile = Vector2i(INT32_MIN, INT32_MIN);
		}

		// Cleared only after this frame's samples, so a path leaving the exit cannot take it on the way out
		if (_levelExitSuppressed) {
			std::uint8_t* exitParams;
			if (events->GetEventByPosition(_pos.X, _pos.Y, &exitParams) != EventType::AreaEndOfLevel) {
				_levelExitSuppressed = false;
			}
		}

		// TODO: Implement Slide modifier with JJ2+ parameter

		// Check floating from each corner of an extended hitbox, so the player can't pass a single tile wide gap
		constexpr float ExtendedHitbox = 2.0f;

		std::uint8_t* p;
		// A buttstomp runs in a float-up field with a capped descent
		bool buttstomping = (_currentSpecialMove == SpecialMoveType::Buttstomp);
		if (!_isAttachedToPole && (_currentTransition == nullptr || _currentTransition->State != AnimState::TransitionLedgeClimb)) {
			// Swept along the whole path too, or low frame rates miss float-up tiles. One hit is enough.
			bool floatUpFound = false;
			std::int32_t floatUpTiles = 0;
			for (std::int32_t i = 1; i <= sampleCount && !floatUpFound; i++) {
				Vector2f samplePos = (i == sampleCount ? _pos : _frameStartPos + delta * ((float)i / sampleCount));
				if (!_levelHandler->IsReforged()) {
					// The original reads the tile of the centre, the one right of it, and the two below them
					floatUpTiles = GetLegacyAreaTileSum(samplePos, EventType::AreaFloatUp, -1);
					floatUpFound = (floatUpTiles != 0);
					continue;
				}
				Vector2f off = samplePos - _pos;
				floatUpFound =
					(events->GetEventByPosition(samplePos.X, samplePos.Y, &p) == EventType::AreaFloatUp) ||
					(events->GetEventByPosition(AABBInner.L + off.X - ExtendedHitbox, AABBInner.T + off.Y - ExtendedHitbox, &p) == EventType::AreaFloatUp) ||
					(events->GetEventByPosition(AABBInner.R + off.X + ExtendedHitbox, AABBInner.T + off.Y - ExtendedHitbox, &p) == EventType::AreaFloatUp) ||
					(events->GetEventByPosition(AABBInner.R + off.X + ExtendedHitbox, AABBInner.B + off.Y + ExtendedHitbox, &p) == EventType::AreaFloatUp) ||
					(events->GetEventByPosition(AABBInner.L + off.X - ExtendedHitbox, AABBInner.B + off.Y + ExtendedHitbox, &p) == EventType::AreaFloatUp);
			}
			if (floatUpFound) {
				// External force of pinball bumber has higher priority
				if (_externalForceCooldown <= 0.0f || _speed.Y < 0.0f) {
					if (buttstomping) {
						// Only marked, the descent cap in OnUpdatePhysics() does the rest
						_inFloatUpArea = true;
					} else if (!_levelHandler->IsReforged()) {
						// Measured in the original: a fixed rise speed, the same swimming, flying or as a bird, but a fall has
						// to be turned round first, the difference from the rise speed doubles every tick for each tile touched
						if (_speed.Y > 0.0f) {
							float growth = (float)(1 << floatUpTiles);
							float balance = LegacyFloatUpSpeed - LegacyFallGravity / LegacyFrameRateScale * growth / (growth - 1.0f);
							_speed.Y = std::clamp(balance + (_speed.Y - balance) * std::pow(growth, timeMult * LegacyFrameRateScale),
								-LegacyFloatUpSpeed, LegacyFallSpeedCap);
						} else {
							_speed.Y = -LegacyFloatUpSpeed;
						}
						_externalForce.Y = 0.0f;
						// Selects the decay rate after leaving, see GetGravityModifier()
						_riseFromFloatUp = true;
						// No gravity while still inside
						_inFloatUpArea = true;
					} else if ((_currentAnimation->State & AnimState::Copter) == AnimState::Copter) {
						_speed.Y = std::max(_speed.Y - _levelHandler->GetGravity() * timeMult * 8.0f, -6.0f);
					} else if (GetState(ActorState::ApplyGravitation)) {
						float gravity = _levelHandler->GetGravity();
						_externalForce.Y = -2.0f * gravity;
						_speed.Y = std::min(gravity * timeMult, _speed.Y);
					} else {
						_speed.Y = std::max(_speed.Y - _levelHandler->GetGravity() * timeMult, -6.0f);
					}
				}
			}

			if (!_levelHandler->IsReforged()) {
				// The original adds up the wind of the same four tiles, measured in the original as 0.5 px/tick per unit
				// over a field one tile tall
				std::int32_t wind = GetLegacyAreaTileSum(_pos, EventType::AreaHForce, 4);
				if (wind != 0) {
					MoveUpToWall(wind * LegacyWindTileFactor * timeMult);
				}
			} else if ((events->GetEventByPosition(_pos.X, _pos.Y, &p) == EventType::AreaHForce) ||
				(events->GetEventByPosition(AABBInner.L - ExtendedHitbox, AABBInner.T - ExtendedHitbox, &p) == EventType::AreaHForce) ||
				(events->GetEventByPosition(AABBInner.R + ExtendedHitbox, AABBInner.T - ExtendedHitbox, &p) == EventType::AreaHForce) ||
				(events->GetEventByPosition(AABBInner.R + ExtendedHitbox, AABBInner.B + ExtendedHitbox, &p) == EventType::AreaHForce) ||
				(events->GetEventByPosition(AABBInner.L - ExtendedHitbox, AABBInner.B + ExtendedHitbox, &p) == EventType::AreaHForce)
			   ) {
				std::uint8_t p1 = p[4];
				std::uint8_t p2 = p[5];
				if ((p2 != 0 || p1 != 0)) {
					MoveInstantly(Vector2f((p2 - p1) * 0.7f * timeMult, 0), MoveType::Relative);
				}
			}

			if (GetState(ActorState::CanJump)) {
				// Floor events
				Vector2f floorProbe = GetFloorEventProbe();
				switch (events->GetEventByPosition(floorProbe.X, floorProbe.Y, &p)) {
					case EventType::AreaHForce: {
						std::uint8_t p1 = p[0];
						std::uint8_t p2 = p[1];
						std::uint8_t p3 = p[2];
						std::uint8_t p4 = p[3];
						if (p2 != 0 || p1 != 0) {
							// Position move like the wind, measured in the original at twice its strength
							if (_levelHandler->IsReforged()) {
								MoveInstantly(Vector2f((p2 - p1) * 0.7f * timeMult, 0), MoveType::Relative);
							} else {
								MoveUpToWall((p2 - p1) * LegacyBeltFactor * timeMult);
							}
						}
						// Accelerating belt (Reforged only), the non-Reforged one must come after the brake in HandleHorizontalMovement()
						if (p4 != p3 && _levelHandler->IsReforged()) {
							// In proportion to the speed it gives a walking player in the original, 4 more than its strength
							_speed.X += ((p4 - p3) + (p4 > p3 ? 4 : -4)) / 15.0f * timeMult;
						}
						break;
					}
				}
			}
		}
	}

	bool Player::HandleAreaEventAt(float x, float y, float timeMult, AreaEventPass pass, bool& areaWeaponAllowed, std::int32_t& areaWaterBlock)
	{
		auto events = _levelHandler->EventMap();

		std::uint8_t* p;
		EventType tileEvent = events->GetEventByPosition(x, y, &p);

		// States are read only from the tile the player ended the frame in, not from samples in between
		if ((pass & AreaEventPass::States) == AreaEventPass::States) {
			switch (tileEvent) {
				case EventType::LightAmbient: { // Intensity, Red, Green, Blue, Flicker
					// TODO: Change only player view, handle splitscreen multiplayer
					_levelHandler->SetAmbientLight(this, p[0] / 255.0f);
					break;
				}
				case EventType::AreaNoFire: {
					if (p[0] == 0) {
						if (p[1] == 1) {
							_inGravityFlipArea = true;
						} else {
							areaWeaponAllowed = false;
						}
					}
					break;
				}
				case EventType::AreaWaterBlock: {
					// The adjustment is signed, a negative one raises the water above the tile
					areaWaterBlock = ((std::int32_t)y / 32) * 32 + (std::int8_t)p[0];
					break;
				}
				default: {
					break;
				}
			}
		}

		if ((pass & AreaEventPass::Effects) != AreaEventPass::Effects || _health <= 0) {
			return false;
		}

		switch (tileEvent) {
			case EventType::WarpOrigin: { // Warp ID, Fast, Set Lap
				// Allow warping only if not in non-cancellable transition, except for some cosmetic but non-cancellable ones
				if (_currentTransition == nullptr || _currentTransitionCancellable ||
					   (_currentTransition->State == (AnimState::Dash | AnimState::Jump) ||
						_currentTransition->State == AnimState::Spring ||
						_currentTransition->State == AnimState::TransitionCopterShootToCopter ||
						_currentTransition->State == AnimState::TransitionFallShootToFall ||
						_currentTransition->State == AnimState::TransitionHookShootToHook ||
						_currentTransition->State == AnimState::TransitionShootToIdle ||
						_currentTransition->State == AnimState::TransitionUppercutEnd)) {
					// A coin warp that doesn't show itself charges whoever enters its tile
					Vector2f c;
					if (TryUseWarp(p[0], p[1] != 0, p[3], c)) {
						WarpFlags flags = WarpFlags::Default;
						if (p[1] != 0) {
							flags |= WarpFlags::Fast;
						}
						if (p[2] != 0) {
							flags |= WarpFlags::IncrementLaps;
						}

						_warpingTo = std::int32_t(p[0]) + 1;
						WarpToPosition(c, flags);
						return true;
					}
				}
				break;
			}
			case EventType::ModifierDeath: {
				_inDeathEvent = true;
				TakeDamage(INT32_MAX, 0.0f, true);
				_inDeathEvent = false;
				return true;
			}
			case EventType::ModifierSetWater: {
				if (p[0] == 0 && p[1] == 0) {
					// No height puts the water 15 px into the tile of the event
					std::uint8_t waterParams[16];
					std::memcpy(waterParams, p, sizeof(waterParams));
					std::int32_t level = ((std::int32_t)y / Tiles::TileSet::DefaultTileSize) * Tiles::TileSet::DefaultTileSize + 15;
					waterParams[0] = (std::uint8_t)(level & 0xff);
					waterParams[1] = (std::uint8_t)((level >> 8) & 0xff);
					_levelHandler->BroadcastTriggeredEvent(this, EventType::ModifierSetWater, waterParams);
				} else {
					_levelHandler->BroadcastTriggeredEvent(this, EventType::ModifierSetWater, p);
				}
				break;
			}
			case EventType::ModifierLimitCameraView: { // Left, Width
				if (IsWarping()) {
					// It leaves the place, the limit would hold it there after the warp
					break;
				}
				// Parameters start at an odd offset, a direct uint16 load crashes on MIPS and SH-4
				EventParamsReader eventParams(p);
				std::uint16_t left = eventParams.GetUint16(0);
				std::uint16_t width = eventParams.GetUint16(2);
				_levelHandler->LimitCameraView(this, _pos,
					(left == 0 ? (std::int32_t)(x / Tiles::TileSet::DefaultTileSize) : left) * Tiles::TileSet::DefaultTileSize,
					width * Tiles::TileSet::DefaultTileSize);
				break;
			}
			case EventType::ModifierHPole: {
				// A declined pole returns false, so the rest of the path is still examined
				return InitialPoleStage(true, Vector2f(x, y));
			}
			case EventType::ModifierVPole: {
				return InitialPoleStage(false, Vector2f(x, y));
			}
			case EventType::ModifierTube: { // XSpeed, YSpeed, Wait Time, Trig Sample, Become No-clip, No-clip Only
				bool becomeNoclip = (p[4] != 0);
				bool noclipOnly = (p[5] != 0);
				if (noclipOnly == GetState(ActorState::CollideWithTileset)) {
					// Noclip Only tubes are for noclip players only, and the other way around
					break;
				}

				// As in the original, a tube with a wait holds the player at its middle first (35 ticks a unit), then
				// launches it, and the tile it launched from doesn't hold it again until another one does
				Vector2i tubeTile = GetTileCoords(x, y);
				if (p[2] != 0 && (_tubeWaitLeft > 0.0f || tubeTile != _tubeWaitTile)) {
					if (tubeTile != _tubeWaitTile) {
						_tubeWaitTile = tubeTile;
						_tubeWaitLeft = p[2] * LegacyTubeWaitTicks / LegacyFrameRateScale;
						EndDamagingMove();
						SetAnimation(AnimState::Dash | AnimState::Jump);
					}
					_tubeWaitLeft -= timeMult;
					if (_tubeWaitLeft > 0.0f) {
						// Halfway to pixel 15 of the tile every tick
						Vector2f centre = Vector2f(float(tubeTile.X * Tiles::TileSet::DefaultTileSize) + TubeSnapY,
							float(tubeTile.Y * Tiles::TileSet::DefaultTileSize) + TubeSnapY);
						float pull = 1.0f - std::pow(0.5f, timeMult * LegacyFrameRateScale);
						MoveInstantly((centre - _pos) * pull, MoveType::Relative | MoveType::Force);
						_speed = Vector2f::Zero;
						_externalForce = Vector2f::Zero;
						_internalForceY = 0.0f;
						_tubeBallPoseLeft = TubeBallPoseTime;
						_controllable = false;
						_inTubeTime = TubeControlTime;
						SetState(ActorState::CanJump | ActorState::ApplyGravitation, false);
						return true;
					}
				}

				// The warp-out pose a player can still be in from a warp just before isn't drawn over the ball
				if (_currentTransition != nullptr && (_currentTransition->State == AnimState::TransitionWarpOut ||
					_currentTransition->State == AnimState::TransitionWarpOutFreefall)) {
					_currentTransitionCancellable = true;
					CancelTransition();
				}

				EndDamagingMove();

				SetAnimation(AnimState::Dash | AnimState::Jump);
				_tubeBallPoseLeft = TubeBallPoseTime;
				_tubeHeldSpeedY = 0.0f;

				_controllable = false;
				SetState(ActorState::CanJump, false);
				// The original keeps gravity on through a tube, only Reforged switches it off
				if (_levelHandler->IsReforged()) {
					SetState(ActorState::ApplyGravitation, false);
				}

				// Parameters are in px per 70 Hz tick of the original, the same in both modes
				_speed.X = (float)(std::int8_t)p[0] * LegacyFrameRateScale;
				_speed.Y = (float)(std::int8_t)p[1] * LegacyFrameRateScale;

				// Snap onto the tile the event was found in, not the one the frame ended in
				float tubeSnapY = TubeSnapY;
				Vector2f pos = Vector2f(x, y);
				// A tube too low for a standing player holds it curled up, also through a turn (see OnUpdateHitbox())
				TileCollisionParams fitProbe = { TileDestructType::None, true };
				if (_speed.X == 0.0f) {
					// The original holds the player at pixel 15 of the tile on either axis
					pos.X = (floorFast(pos.X / 32) * 32) + TubeSnapY;
					_tubeCurled = !_levelHandler->IsPositionEmpty(this, AABBf(pos.X - 10.0f, pos.Y - 8.0f, pos.X + 10.0f, pos.Y + 20.0f), fitProbe);
					MoveInstantly(pos, MoveType::Absolute | MoveType::Force);
					OnUpdateHitbox();
				} else if (_speed.Y == 0.0f) {
					pos.Y = (floorFast(pos.Y / 32) * 32) + tubeSnapY;
					_tubeCurled = !_levelHandler->IsPositionEmpty(this, AABBf(pos.X - 10.0f, pos.Y - 8.0f, pos.X + 10.0f, pos.Y + 20.0f), fitProbe);
					MoveInstantly(pos, MoveType::Absolute | MoveType::Force);
					OnUpdateHitbox();
				} else if (_inTubeTime <= 0.0f) {
					pos.X = (floorFast(pos.X / 32) * 32) + 16;
					pos.Y = (floorFast(pos.Y / 32) * 32) + tubeSnapY;
					MoveInstantly(pos, MoveType::Absolute | MoveType::Force);
					OnUpdateHitbox();
				}

				SetState(ActorState::CollideWithTileset, !becomeNoclip);
				// Noclip has no gravity, the tube speed is kept until a noclip-only tube ends it
				if (becomeNoclip) {
					SetState(ActorState::ApplyGravitation, false);
				} else if (!_levelHandler->IsReforged()) {
					SetState(ActorState::ApplyGravitation, true);
				}
				_inTubeTime = (becomeNoclip ? 600.0f : TubeControlTime);
				return true;
			}
			case EventType::AreaEndOfLevel: { // ExitType, Fast (No score count, only black screen), TextID, TextOffset, Coins
				if (_levelExiting == LevelExitingState::None && !_levelExitSuppressed) {
					// TODO: Implement Fast parameter
					ExitType exitType = (ExitType)p[0];
					if (p[1] != 0) {
						exitType |= ExitType::FastTransition;
					}
					StringView nextLevel;
					if (p[2] != 0) {
						nextLevel = _levelHandler->GetLevelText(p[2], p[3], '|');
					}
					// An exit to an already-visited special level does nothing, checked before the coins
					if (!_levelHandler->CanTakeLevelExit(exitType, nextLevel)) {
						break;
					}

					// Unaligned parameter, a direct cast crashed real PSP hardware
					std::uint16_t coinsRequired = EventParamsReader(p).GetUint16(4);
					if (coinsRequired <= _inventory.Coins) {
						_inventory.Coins -= coinsRequired;
						_levelHandler->BeginLevelChange(this, exitType, nextLevel);
						return true;
					} else if (_bonusWarpTimer <= 0.0f) {
						_levelHandler->HandlePlayerCoins(this, _inventory.Coins, _inventory.Coins);
						PlaySfx("BonusWarpNotEnoughCoins"_s);

						_bonusWarpTimer = 400.0f;
					}
				}
				break;
			}
			case EventType::AreaText: { // Text, TextOffset, Vanish
				std::uint8_t index = p[1];
				StringView text = _levelHandler->GetLevelText(p[0], index != 0 ? index : -1, '|');
				_levelHandler->ShowLevelText(text, this);

				if (p[2] != 0) {
					events->StoreTileEvent((std::int32_t)(x / 32), (std::int32_t)(y / 32), EventType::Empty);
				}
				break;
			}
			case EventType::AreaCallback: { // Function, Param, Vanish
				// Skip AreaCallbacks if player is currently warping
				if (!IsWarping()) {
					// Called once on entering the tile, not on every frame the player stays in it
					if (TryEnterTile(_lastCallbackTile, x, y)) {
						_levelHandler->BroadcastTriggeredEvent(this, EventType::AreaCallback, p);
					}
				}
				break;
			}
			case EventType::AreaActivateBoss: { // Music
				_levelHandler->BroadcastTriggeredEvent(this, EventType::AreaActivateBoss, p);

				// Deactivate sugar rush if it's active
				if (_sugarRushLeft > 1.0f) {
					_sugarRushLeft = 1.0f;
				}
				break;
			}
			case EventType::AreaFlyOff: {
				// Ends any flight, the flying carrot (no duration of its own outside Reforged) and a ridden copter too
				if (_activeModifier != Modifier::None && !IsFlyCheatActive()) {
					SetModifier(Modifier::None);
				}
				// A bird reverts, as at a Revert Morph area
				if (IsBird()) {
					MorphRevert();
					return true;
				}
				break;
			}
			case EventType::AreaRevertMorph: {
				// Straight back to the level's starting character, even from a nested temporary form
				if (_playerType != _playerTypeOriginal) {
					MorphTo(_playerTypeOriginal);
					return true;
				}
				break;
			}
			case EventType::AreaMorphToFrog: {
				if (_playerType != PlayerType::Frog) {
					// The original's frog doesn't fly
					if (_activeModifier != Modifier::None && !IsFlyCheatActive()) {
						SetModifier(Modifier::None);
					}
					MorphTo(PlayerType::Frog);
					return true;
				}
				break;
			}
			case EventType::AreaNoFire: {
				// Only the permanent switches, the temporary one (0) is handled in the state pass. JJ2+ also turns the
				// gravity (1) instead of firing, and toggles (3) once on entering a tile.
				bool gravity = (p[1] == 1);
				bool toggle = (p[0] == 3 && TryEnterTile(_lastTriggerZoneTile, x, y));
				if (gravity) {
					// Relative to a flip the player is standing in, as the original flips one bit against the other
					bool flipped = (IsGravityFlipped() != _inGravityFlipAreaPrev);
					switch (p[0]) {
						case 1: flipped = false; break;
						case 2: flipped = true; break;
						case 3: if (toggle) { flipped = !flipped; } break;
					}
					SetGravityFlipped(flipped != _inGravityFlipAreaPrev);
				} else {
					switch (p[0]) {
						case 1: _weaponAllowed = true; break;
						case 2: _weaponAllowed = false; break;
						case 3: if (toggle) { _weaponAllowed = !_weaponAllowed; } break;
					}
				}
				break;
			}
			case EventType::TriggerZone: { // Trigger ID, Turn On, Switch
				// Once on entering the tile, as in the original, or a switch would flip on every frame
				if (TryEnterTile(_lastTriggerZoneTile, x, y)) {
					_levelHandler->SetTrigger(p[0], p[2] != 0 ? !_levelHandler->GetTrigger(p[0]) : p[1] != 0);
				}
				break;
			}

			case EventType::RollingRockTrigger: { // Rock ID
				_levelHandler->BroadcastTriggeredEvent(this, EventType::RollingRockTrigger, p);
				break;
			}
		}

		return false;
	}

	void Player::CheckLegacyHurtTiles()
	{
		auto events = _levelHandler->EventMap();
		if (events == nullptr || _health <= 0 || IsInvulnerable() || _sugarRushLeft > 0.0f || !GetState(ActorState::CollideWithTileset)) {
			return;
		}

		// The area of the body each side is judged on, as left, top, right, bottom around the position
		struct HurtScan { Direction Dir; float L, T, R, B; };
		static const HurtScan Scans[] = {
			{ Direction::Up, -12.0f, -3.0f, 12.0f, 28.0f },
			{ Direction::Down, -12.0f, -28.0f, 12.0f, 4.0f },
			{ Direction::Left, -12.0f, -4.0f, 13.0f, 16.0f },
			{ Direction::Right, -12.0f, -4.0f, 13.0f, 16.0f }
		};

		constexpr std::int32_t TileSize = Tiles::TileSet::DefaultTileSize;

		// Early exit if no tile hurts in the union of all scan areas
		{
			float unionL = Scans[0].L, unionT = Scans[0].T, unionR = Scans[0].R, unionB = Scans[0].B;
			for (const HurtScan& scan : Scans) {
				unionL = std::min(unionL, scan.L);
				unionT = std::min(unionT, scan.T);
				unionR = std::max(unionR, scan.R);
				unionB = std::max(unionB, scan.B);
			}
			std::int32_t ux1 = (std::int32_t)floorFast((_pos.X + unionL) / TileSize), ux2 = (std::int32_t)floorFast((_pos.X + unionR - 0.01f) / TileSize);
			std::int32_t uy1 = (std::int32_t)floorFast((_pos.Y + unionT) / TileSize), uy2 = (std::int32_t)floorFast((_pos.Y + unionB - 0.01f) / TileSize);
			bool anyHurting = false;
			for (std::int32_t ty = uy1; ty <= uy2 && !anyHurting; ty++) {
				for (std::int32_t tx = ux1; tx <= ux2; tx++) {
					if (events->IsHurting(tx, ty, Direction::Any)) {
						anyHurting = true;
						break;
					}
				}
			}
			if (!anyHurting) {
				return;
			}
		}

		for (const HurtScan& scan : Scans) {
			AABBf region(_pos.X + scan.L, _pos.Y + scan.T, _pos.X + scan.R, _pos.Y + scan.B);
			std::int32_t x1 = (std::int32_t)floorFast(region.L / TileSize), x2 = (std::int32_t)floorFast((region.R - 0.01f) / TileSize);
			std::int32_t y1 = (std::int32_t)floorFast(region.T / TileSize), y2 = (std::int32_t)floorFast((region.B - 0.01f) / TileSize);
			for (std::int32_t ty = y1; ty <= y2; ty++) {
				for (std::int32_t tx = x1; tx <= x2; tx++) {
					if (!events->IsHurting(tx, ty, scan.Dir)) {
						continue;
					}

					AABBf cell(std::max(region.L, float(tx * TileSize)), std::max(region.T, float(ty * TileSize)),
						std::min(region.R, float((tx + 1) * TileSize)), std::min(region.B, float((ty + 1) * TileSize)));
					TileCollisionParams params = { TileDestructType::None, false };
					if (_levelHandler->IsPositionEmpty(this, cell, params)) {
						continue;
					}

					TakeDamage(1, 0.0f);
					return;
				}
			}
		}
	}

	void Player::OnHandleSpectate(float timeMult)
	{
		constexpr float SpectateSpeed = 8.0f;

		Vector2f speed;

		float playerMovement = _levelHandler->PlayerHorizontalMovement(this);
		if (std::abs(playerMovement) > 0.3f) {
			speed.X = playerMovement * SpectateSpeed;
		} else {
			speed.X = 0.0f;
		}

		float playerMovementVert = _levelHandler->PlayerVerticalMovement(this);
		if (std::abs(playerMovementVert) > 0.3f) {
			speed.Y = playerMovementVert * SpectateSpeed;
		} else {
			speed.Y = 0.0f;
		}

		if (_levelHandler->PlayerActionPressed(this, PlayerAction::Run)) {
			speed *= 2.0f;
		}

		auto levelBounds = _levelHandler->GetBoundsOfPlayer(this);
		_pos.X = std::clamp(_pos.X + speed.X * timeMult, float(levelBounds.X), float(levelBounds.X + levelBounds.W));
		_pos.Y = std::clamp(_pos.Y + speed.Y * timeMult, float(levelBounds.Y), float(levelBounds.Y + levelBounds.H));
	}

	std::shared_ptr<AudioBufferPlayer> Player::PlayPlayerSfx(StringView identifier, float gain, float pitch)
	{
		auto it = _metadata->Sounds.find(String::nullTerminatedView(identifier));
		if (it != _metadata->Sounds.end()) {
			AudioBuffer* buffer;
			// The samples may not be loaded yet (see ContentResolver::ResolveSound)
			if (ContentResolver::Get().ResolveSound(it->second)) {
				std::int32_t idx = (it->second.Buffers.size() > 1 ? Random().Next(0, (std::int32_t)it->second.Buffers.size()) : 0);
				buffer = &it->second.Buffers[idx]->Buffer;
			} else {
				buffer = nullptr;
			}
			
			return _levelHandler->PlaySfx(this, identifier, buffer, Vector3f::Zero, true, gain, pitch);
		}

		// A sound of the weapons of the level, see ActorBase::PlaySfx()
		if (auto* sound = ContentResolver::Get().FindWeaponSound(identifier)) {
			AudioBuffer* buffer = (!sound->Buffers.empty() ? &sound->Buffers[0]->Buffer : nullptr);
			return _levelHandler->PlaySfx(this, identifier, buffer, Vector3f::Zero, true, gain, pitch);
		}

		return nullptr;
	}

	bool Player::SetPlayerTransition(AnimState state, bool cancellable, bool removeControl, SpecialMoveType specialMove, Function<void()>&& callback)
	{
		if (removeControl) {
			_controllable = false;
			_controllableTimeout = 0.0f;
		}

		_currentSpecialMove = specialMove;
		return SetTransition(state, cancellable, Death::move(callback));
	}

	bool Player::CanFreefall()
	{
		AABBf aabb = AABBf(_pos.X - 14, _pos.Y + 8 - 12, _pos.X + 14, _pos.Y + 8 + 12 + 100);
		TileCollisionParams params = { TileDestructType::None, true };
		return _levelHandler->IsPositionEmpty(this, aabb, params);
	}

	void Player::OnPerishInner()
	{
		_trailLastPos = _pos;
		// Before the rest, which only reaches the instances playing here
		StopRevUpSfx();
		StopWeaponSfx();
		StopAllActiveSounds();

		SetState(ActorState::CanJump, false);
		_speed.X = 0.0f;
		_speed.Y = 0.0f;
		_externalForce.X = 0.0f;
		_externalForce.Y = 0.0f;
		_internalForceY = 0.0f;
		_fireFramesLeft = 0.0f;
		_copterFramesLeft = 0.0f;
		_pushFramesLeft = 0.0f;
		_weaponCooldown = 0.0f;
		_controllableTimeout = 0.0f;
		_inShallowWater = -1;
		_keepRunningTime = 0.0f;
		_invulnerableTime = 0.0f;
		// It could be blinking
		_renderer.SetDrawEnabled(true);
		_lastPoleTime = 0.0f;
		_isAttachedToPole = false;
		_inTubeTime = 0.0f;
		_tubeWaitLeft = 0.0f;
		SetDizzy(0.0f);
		SetModifier(Modifier::None);
		SetShield(ShieldType::None, 0.0f);

		SetPlayerTransition(AnimState::TransitionDeath, false, true, SpecialMoveType::None, [this]() {
			_speed.X = 0.0f;
			_speed.Y = 0.0f;
			_externalForce.X = 0.0f;
			_externalForce.Y = 0.0f;
			_internalForceY = 0.0f;
			_inShallowWater = -1;
			_keepRunningTime = 0.0f;
			CancelCarryingObject();

			bool keepsLife = _keepsLifeOnDeath;
			_keepsLifeOnDeath = false;
			if (_lives > 1 || keepsLife || !_levelHandler->IsLocalSession()) {
				if (_lives > 1 && _lives != PlayerCarryOver::InfiniteLives && !keepsLife) {
					_lives--;
				}

				// Revert coins, gems, ammo and weapon upgrades; food eaten is reverted only if Reforged
				std::int32_t foodEaten = _inventory.FoodEaten;
				_inventory = _inventoryCheckpoint;
				if (!_levelHandler->IsReforged()) {
					_inventory.FoodEaten = foodEaten;
				}

				// As in the original, the fast fire is gone but the Blaster keeps the power-up it had at the checkpoint
				_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] &= 0x01;

				// And the highest weapon with ammo is taken
				WeaponType respawnWeapon = WeaponType::Blaster;
				for (std::int32_t i = (std::int32_t)WeaponType::Count - 1; i > 0; i--) {
					if (_inventory.WeaponAmmo[i] != 0) {
						respawnWeapon = (WeaponType)i;
						break;
					}
				}
				SetCurrentWeapon(respawnWeapon, SetCurrentWeaponReason::Rollback);

				if (_sugarRushLeft > 0.0f) {
					_sugarRushLeft = 0.0f;
					_renderer.Initialize(ActorRendererType::Default);
				}

				// Spawn corpse with the effective fur color
				std::uint32_t furColor = GetEffectiveFurColor();
				std::uint8_t playerParams[6] = { (std::uint8_t)_playerType, (std::uint8_t)(IsFacingLeft() ? 1 : 0),
					(std::uint8_t)(furColor & 0xFF), (std::uint8_t)((furColor >> 8) & 0xFF),
					(std::uint8_t)((furColor >> 16) & 0xFF), (std::uint8_t)((furColor >> 24) & 0xFF) };
				std::shared_ptr<PlayerCorpse> corpse = std::make_shared<PlayerCorpse>();
				corpse->OnActivated(ActorActivationDetails(
					_levelHandler,
					Vector3i(_pos.X, _pos.Y, _renderer.GetLayer() - 40),
					playerParams
				));
				_levelHandler->AddActor(corpse);

				// Revert the player type too, a morph monitor could have changed it since the checkpoint
				if (_playerType != _checkpointPlayerType && _playerType != PlayerType::Spectate && _checkpointPlayerType != PlayerType::Spectate) {
					MorphToInstantly(_checkpointPlayerType);
				}

				SetAnimation(AnimState::Idle);

				if (_levelHandler->HandlePlayerDied(this)) {
					// Reset health
					_health = _maxHealth;

					// Player can be respawned immediately
					if (_invulnerableTime <= 0.0f) {
						SetState(ActorState::IsInvulnerable, false);
					}
					SetState(ActorState::ApplyGravitation | ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects | ActorState::CollideWithOtherActors, true);
					_controllable = true;

					// Return to the last save point
					MoveInstantly(_checkpointPos, MoveType::Absolute | MoveType::Force);
					_levelHandler->SetAmbientLight(this, _checkpointLight);
					// The original protects a respawned player for a while
					if (_levelHandler->IsLocalSession()) {
						GrantInvulnerability(LegacyRespawnProtectTime, InvulnerableType::Blinking);
						_isStartProtected = true;
					}
				} else {
					// Respawn is delayed
					_controllable = false;
					_renderer.SetDrawEnabled(false);

					_invulnerableTime = 0.0f;
					SetState(ActorState::IsInvulnerable, true);
					SetState(ActorState::ApplyGravitation | ActorState::CollideWithTileset | ActorState::CollideWithOtherActors, false);
				}
			} else {
				_lives = 0;
				_renderer.SetDrawEnabled(false);

				_levelHandler->HandleGameOver(this);
			}
		});

		PlayPlayerSfx("Die"_s, 1.3f);
		_levelHandler->PlayerExecuteRumble(this, "Die"_s);
	}

	void Player::SwitchToNextWeapon()
	{
		StopWeaponSfx();

		// Find next available weapon
		WeaponType weaponType = (WeaponType)(((std::int32_t)_currentWeapon + 1) % (std::int32_t)WeaponType::Count);
		for (std::int32_t i = 0; i < (std::int32_t)WeaponType::Count && _inventory.WeaponAmmo[(std::int32_t)weaponType] == 0; i++) {
			weaponType = (WeaponType)(((std::int32_t)weaponType + 1) % (std::int32_t)WeaponType::Count);
		}
		SetCurrentWeapon(weaponType, SetCurrentWeaponReason::User);
	}

	void Player::SwitchToWeaponByIndex(std::uint32_t weaponIndex)
	{
		if (weaponIndex >= (std::uint32_t)WeaponType::Count || _inventory.WeaponAmmo[weaponIndex] == 0) {
			PlayPlayerSfx("ChangeWeapon"_s);
			return;
		}
		StopWeaponSfx();
		SetCurrentWeapon((WeaponType)weaponIndex, SetCurrentWeaponReason::User);
	}

	void Player::SwitchToLowerWeapon()
	{
		StopWeaponSfx();

		// The blaster always has ammo and ends the search
		WeaponType weaponType = WeaponType::Blaster;
		for (std::int32_t i = (std::int32_t)_currentWeapon - 1; i > 0; i--) {
			if (_inventory.WeaponAmmo[i] != 0) {
				weaponType = (WeaponType)i;
				break;
			}
		}
		SetCurrentWeapon(weaponType, SetCurrentWeaponReason::User);
	}

	float Player::GetFireIntervalFrames(std::int32_t fastFire)
	{
		return (std::max(FireMinHoldTicks, FireBaseHoldTicks - float(fastFire) * FireFastFireStepTicks) + 1.0f) / LegacyFrameRateScale;
	}

	float Player::GetFastFireIntervalFrames() const
	{
		std::int32_t fastFire = (_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] >> 1);
		if (_exactFireTicks > 0 && fastFire == _exactFireCount) {
			// The delay a script set, until a fast fire of the game changes it
			return ((float)_exactFireTicks + 1.0f) / LegacyFrameRateScale;
		}
		return GetFireIntervalFrames(fastFire);
	}

	float Player::GetCustomFireIntervalFrames(const WeaponDefinition& definition) const
	{
		const WeaponFireOptions& fire = definition.GetCustom().Fire;
		std::int32_t fastFire = (_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] >> 1);
		float interval = std::max<float>(fire.Cooldown - fastFire * fire.FastFireStep, 1.0f);
		if (definition.Options.Style == WeaponStyle::Popcorn) {
			interval = std::max<float>(interval, fire.Cooldown * 0.5f);
		}
		return interval;
	}

	bool Player::CanFireMissile(float holdInterval)
	{
		return (!_missileFired || _levelHandler->PlayerActionHit(this, PlayerAction::Fire) ||
			(holdInterval > 0.0f && _levelHandler->IsReforged() && _timeSinceFire >= holdInterval));
	}

	bool Player::TryUseMissilePress(float holdInterval)
	{
		if (!CanFireMissile(holdInterval)) {
			return false;
		}
		_missileFired = true;
		return true;
	}

	void Player::OnWeaponFired(WeaponType weaponType)
	{
		_cooldownWeapon = weaponType;
		// The Toaster fires several times within the interval of the other weapons, that one goes on
		if (!IsPopcornWeapon(weaponType) || _timeSinceFire >= GetFastFireIntervalFrames()) {
			_timeSinceFire = 0.0f;
		}
	}

	bool Player::IsPopcornWeapon(WeaponType weaponType) const
	{
		// A weapon of the game keeps how it fires
		return (_levelHandler->IsScriptedWeapon(weaponType)
			? _levelHandler->GetWeaponDefinition(weaponType).Options.Style == WeaponStyle::Popcorn
			: weaponType == WeaponType::Toaster);
	}

	float Player::GetToasterIntervalTicks(float speedY)
	{
		// The faster the player moves vertically, the faster it fires
		float intervalTicks = ToasterBaseIntervalTicks - std::floor(std::abs(speedY) / LegacyFrameRateScale / ToasterIntervalSpeedStep);
		return (intervalTicks < 2.0f ? 1.0f : intervalTicks);
	}

	float Player::GetScriptedFireIntervalFrames(const WeaponDefinition& definition) const
	{
		float interval = GetFastFireIntervalFrames();
		switch (definition.Options.Style) {
			case WeaponStyle::Missile: return 0.0f;
			case WeaponStyle::Popcorn: {
				// As measured in JJ2+, it also fires whenever the interval of the other weapons is over, see OnWeaponFired()
				float left = (_timeSinceFire < interval ? interval - _timeSinceFire : interval);
				return std::min<float>(GetToasterIntervalTicks(_speed.Y) / LegacyFrameRateScale, left);
			}
			default: return interval;
		}
	}

	std::uint16_t Player::GetPopcornAmmoCost(WeaponType weaponType, float ticks) const
	{
		// It burns ammo every tick it fires, not per shot, the multiplier says how many ticks a round lasts
		std::int32_t multiplier = _levelHandler->GetWeaponDefinition(weaponType).Options.Multiplier;
		if (multiplier <= 1 && weaponType == WeaponType::Toaster) {
			multiplier = ToasterTicksPerAmmo;
		}
		return std::uint16_t(std::max<std::int32_t>(std::int32_t(256.0f * ticks) / std::max<std::int32_t>(multiplier, 1), 1));
	}

	std::uint16_t Player::GetScriptedAmmoCost(WeaponType weaponType, float speedY) const
	{
		return (IsPopcornWeapon(weaponType) ? GetPopcornAmmoCost(weaponType, GetToasterIntervalTicks(speedY))
			: _levelHandler->GetWeaponDefinition(weaponType).Options.GetAmmoCost());
	}

	void Player::CarryWeaponCooldown()
	{
		if (_cooldownWeapon == _currentWeapon) {
			return;
		}
		_cooldownWeapon = _currentWeapon;

		const WeaponDefinition& definition = _levelHandler->GetWeaponDefinition(_currentWeapon);
		float interval = GetFastFireIntervalFrames();
		if (IsFiringShield(_currentWeapon)) {
			interval = ShieldFireInterval;
		} else if (definition.Kind == WeaponKind::Custom) {
			interval = (definition.Options.Style == WeaponStyle::Missile ? 0.0f : GetCustomFireIntervalFrames(definition));
		} else if (_levelHandler->IsScriptedWeapon(_currentWeapon) ? definition.Options.Style == WeaponStyle::Missile :
			_currentWeapon == WeaponType::Seeker || _currentWeapon == WeaponType::RF || _currentWeapon == WeaponType::TNT) {
			interval = 0.0f;
		} else if (IsPopcornWeapon(_currentWeapon)) {
			// It joins in with its own shorter interval
			constexpr float toasterInterval = ToasterBaseIntervalTicks / LegacyFrameRateScale;
			_weaponCooldown = (_timeSinceFire < interval ? toasterInterval - std::fmod(_timeSinceFire, toasterInterval) : 0.0f);
			return;
		} else if (_currentWeapon == WeaponType::Thunderbolt) {
			interval = 12.0f - (_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] * 0.1f);
		}
		_weaponCooldown = std::max<float>(interval - _timeSinceFire, 0.0f);
	}

	float Player::GetBirdShotTilt() const
	{
		return (IsFacingLeft() ? -BirdShotSpread : BirdShotSpread);
	}

	void Player::ApplyShotSpawnPoint(Vector3i& initialPos, Vector2f& gunspotPos) const
	{
		gunspotPos += Vector2f(LegacyOriginOffsetX, LegacyOriginOffsetY);

		bool lookingUp = (!_inWater && (_currentAnimation->State & AnimState::Lookup) == AnimState::Lookup);
		initialPos.X = (std::int32_t)(_inWater || lookingUp ? gunspotPos.X : _pos.X + LegacyOriginOffsetX);
		initialPos.Y = (std::int32_t)(lookingUp ? _pos.Y + LegacyOriginOffsetY - UpShotSpawnOffsetY : gunspotPos.Y);
	}

	template<typename T, WeaponType weaponType>
	void Player::FireWeapon(float cooldownBase, float cooldownUpgrade, bool emitFlare)
	{
		// NOTE: cooldownBase and cooldownUpgrade cannot be template parameters in Emscripten
		Vector3i initialPos;
		Vector2f gunspotPos;
		float angle;
		GetFirePointAndAngle(initialPos, gunspotPos, angle);
		ApplyShotSpawnPoint(initialPos, gunspotPos);
		if (weaponType == WeaponType::Toaster && (_currentAnimation->State & AnimState::Lookup) == AnimState::Lookup) {
			initialPos.Y -= (std::int32_t)UpFlameSpawnOffsetY;
		}

		std::uint8_t shotParams[1] = { _inventory.WeaponUpgrades[(std::int32_t)weaponType] };
		// The second bird fires another shot a bit lower for the same ammo, as in the original
		for (std::int32_t i = (_playerType == PlayerType::Bird2 ? 1 : 0); i >= 0; i--) {
			std::shared_ptr<T> shot = std::make_shared<T>();
			shot->OnActivated(ActorActivationDetails(
				_levelHandler,
				initialPos,
				shotParams
			));
			shot->OnFire(shared_from_this(), gunspotPos, _speed, angle + GetBirdShotTilt() * i, IsFacingLeft());
			_levelHandler->AddActor(shot);
		}

		_weaponCooldown = (cooldownUpgrade > 0.0f ? GetFastFireIntervalFrames() : cooldownBase);

		if (emitFlare) {
			EmitWeaponFlare();
		}
	}

	void Player::FireWeaponRF()
	{
		Vector3i initialPos;
		Vector2f gunspotPos;
		float angle;
		GetFirePointAndAngle(initialPos, gunspotPos, angle);
		ApplyShotSpawnPoint(initialPos, gunspotPos);

		uint8_t shotParams[1] = { _inventory.WeaponUpgrades[(std::int32_t)WeaponType::RF] };
		bool poweredUp = ((shotParams[0] & 0x1) != 0);

		auto fireRocket = [&](float spread, float tilt, bool fromStandstill) {
			std::shared_ptr<Weapons::RFShot> shot = std::make_shared<Weapons::RFShot>();
			shot->OnActivated(ActorActivationDetails(
				_levelHandler,
				initialPos,
				shotParams
			));
			shot->SetSpread(spread, fromStandstill);
			shot->OnFire(shared_from_this(), gunspotPos, _speed, angle + tilt, IsFacingLeft());
			_levelHandler->AddActor(shot);
		};

		if (_playerType == PlayerType::Bird2) {
			// The second bird fires as many more, one of them speeds up from nothing
			fireRocket(0.0f, 0.0f, true);
			if (poweredUp) {
				fireRocket(0.0f, GetBirdShotTilt(), false);
			}
			fireRocket(0.0f, 2.0f * GetBirdShotTilt(), false);
		}
		fireRocket(-1.0f, 0.0f, false);
		if (poweredUp) {
			fireRocket(0.0f, 0.0f, false);
		}
		fireRocket(1.0f, 0.0f, false);

		// Rockets have no cooldown, FireCurrentWeapon() lets one go per press
		_weaponCooldown = 0.0f;
		EmitWeaponFlare();
	}

	void Player::FireWeaponFreezer()
	{
		Vector3i initialPos;
		Vector2f gunspotPos;
		float angle;
		GetFirePointAndAngle(initialPos, gunspotPos, angle);
		ApplyShotSpawnPoint(initialPos, gunspotPos);

		uint8_t shotParams[1] = { _inventory.WeaponUpgrades[(std::int32_t)WeaponType::Freezer] };
		bool poweredUp = ((shotParams[0] & 0x1) != 0);
		bool lookingUp = (!_inWater && (_currentAnimation->State & AnimState::Lookup) == AnimState::Lookup);

		// The second bird fires twice, the first time a bit lower
		for (std::int32_t j = (_playerType == PlayerType::Bird2 ? 1 : 0); j >= 0; j--) {
			// The powered-up weapon fires a pair that waves in opposite phases, the first of them never aims
			for (std::int32_t i = 0; i < (poweredUp ? 2 : 1); i++) {
				std::shared_ptr<Weapons::FreezerShot> shot = std::make_shared<Weapons::FreezerShot>();
				shot->OnActivated(ActorActivationDetails(
					_levelHandler,
					initialPos,
					shotParams
				));
				float shotAngle = angle + GetBirdShotTilt() * j;
				if (poweredUp) {
					shot->SetWavePhase(i == 0 ? 0.0f : 512.0f);
					if (i == 0) {
						shotAngle = (lookingUp ? 0.0f : angle);
					}
				}
				shot->OnFire(shared_from_this(), gunspotPos, _speed, shotAngle, IsFacingLeft());
				_levelHandler->AddActor(shot);
			}
		}

		_weaponCooldown = GetFastFireIntervalFrames();
	}

	void Player::FireWeaponPepper()
	{
		Vector3i initialPos;
		Vector2f gunspotPos;
		float angle;
		GetFirePointAndAngle(initialPos, gunspotPos, angle);
		ApplyShotSpawnPoint(initialPos, gunspotPos);

		// The spray swings a part of a turn per shot towards where the player aims (0 left, 256 up, 512 right in 1/1024 of a turn)
		constexpr std::int32_t AimStep = 64;
		constexpr float RandomSpread = 0.1f;
		bool facingLeft = IsFacingLeft();
		bool lookingUp = (!_inWater && (_currentAnimation->State & AnimState::Lookup) == AnimState::Lookup);
		if (!_inWater) {
			std::int32_t target = (lookingUp ? 256 : (facingLeft ? 0 : 512));
			if (!lookingUp) {
				if (!facingLeft && _pepperAim <= 128) {
					_pepperAim = 512;
				} else if (facingLeft && _pepperAim > 384) {
					_pepperAim = 0;
				}
			}
			if (_pepperAim > target) {
				_pepperAim -= AimStep;
			} else if (_pepperAim < target) {
				_pepperAim += AimStep;
			}
		}

		// A level that gives the weapon a normal spread has it fire single fireballs, as in JJ2+ (and the original before it)
		bool fireball = (_levelHandler->GetWeaponDefinition(WeaponType::Pepper).Options.Spread == WeaponSpread::Normal);
		uint8_t shotParams[2] = { _inventory.WeaponUpgrades[(std::int32_t)WeaponType::Pepper], std::uint8_t(fireball ? 1 : 0) };
		if (!fireball) {
			// The drops start in the middle of the player, not at the height of the gun
			initialPos.X = (std::int32_t)(_pos.X + LegacyOriginOffsetX);
			initialPos.Y = (std::int32_t)(_pos.Y + LegacyOriginOffsetY);
		}

		// The second bird fires twice, the first time a bit lower
		for (std::int32_t j = (_playerType == PlayerType::Bird2 ? 1 : 0); j >= 0; j--) {
			for (std::int32_t i = 0; i < (fireball ? 1 : 2); i++) {
				float shotAngle = angle;
				if (fireball) {
					shotAngle += GetBirdShotTilt() * j;
				} else if (_inWater) {
					shotAngle += Random().NextFloat(-RandomSpread, RandomSpread);
				} else {
					float turn = float(_pepperAim + (facingLeft ? -AimStep : AimStep) * j) * (fRadAngle360 / 1024.0f);
					float directionX = -std::cos(turn), directionY = -std::sin(turn);
					float world = std::atan2(directionY, directionX) + Random().NextFloat(-RandomSpread, RandomSpread);
					// The shot takes its angle relative to the way the player faces
					shotAngle = (facingLeft ? -std::atan2(std::sin(world), -std::cos(world)) : world);
				}

				std::shared_ptr<Weapons::PepperShot> shot = std::make_shared<Weapons::PepperShot>();
				shot->OnActivated(ActorActivationDetails(
					_levelHandler,
					initialPos,
					shotParams
				));
				// Drops fired up don't take the speed of the player along
				shot->OnFire(shared_from_this(), gunspotPos, (lookingUp && !fireball ? Vector2f::Zero : _speed), shotAngle, facingLeft);
				_levelHandler->AddActor(shot);
			}
		}

		_weaponCooldown = GetFastFireIntervalFrames();
		EmitWeaponFlare();
	}

	void Player::FireWeaponTNT()
	{
		// The second bird places two at the same place
		for (std::int32_t i = 0; i < (_playerType == PlayerType::Bird2 ? 2 : 1); i++) {
			std::shared_ptr<Weapons::TNT> tnt = std::make_shared<Weapons::TNT>();
			tnt->OnActivated(ActorActivationDetails(
				_levelHandler,
				Vector3i((std::int32_t)(_pos.X + LegacyOriginOffsetX), (std::int32_t)(_pos.Y + LegacyOriginOffsetY), _renderer.GetLayer() - 2)
			));
			tnt->OnFire(shared_from_this());
			_levelHandler->AddActor(tnt);
		}

		_levelHandler->PlayerExecuteRumble(this, "FireWeak"_s);

		// Placed once per press, see FireCurrentWeapon()
		_weaponCooldown = 0.0f;
	}

	bool Player::FireWeaponThunderbolt()
	{
		if (_isActivelyPushing || _inWater || _isAttachedToPole) {
			return false;
		}

		Vector3i initialPos;
		Vector2f gunspotPos;
		float angle;
		GetFirePointAndAngle(initialPos, gunspotPos, angle);

		std::shared_ptr<Weapons::Thunderbolt> shot = std::make_shared<Weapons::Thunderbolt>();
		uint8_t shotParams[1] = { _inventory.WeaponUpgrades[(std::int32_t)WeaponType::Thunderbolt] };
		shot->OnActivated(ActorActivationDetails(
			_levelHandler,
			initialPos,
			shotParams
		));
		shot->OnFire(shared_from_this(), gunspotPos, _speed, angle, IsFacingLeft());
		_levelHandler->AddActor(shot);

		_weaponCooldown = 12.0f - (_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] * 0.1f);

		if (!_inWater && (_currentAnimation->State & AnimState::Lookup) != AnimState::Lookup) {
			AddExternalForce(IsFacingLeft() ? 2.0f : -2.0f, 0.0f);
		}

		if (_weaponSoundType == WeaponType::Unknown) {
			PlaySfx("WeaponThunderboltStart"_s, 0.5f);
			// Pitch passed here so the peers get it too
			StartWeaponSfx(WeaponType::Thunderbolt, "WeaponThunderbolt"_s, 1.0f, Random().FastFloat(1.05f, 1.2f));
#if defined(WITH_AUDIO)
			if (_weaponSound != nullptr) {
				_weaponSound->SetLowPass(0.9f);
			}
#endif
		}

		return true;
	}

	bool Player::FireCurrentWeapon(WeaponType weaponType)
	{
		if (_weaponCooldown > 0.0f) {
			return IsFiredInShootingPose(weaponType);
		}

		const WeaponDefinition& definition = _levelHandler->GetWeaponDefinition(weaponType);
		if (!definition.Options.Allowed) {
			return false;
		}
		std::uint16_t ammoDecrease = definition.Options.GetAmmoCost();

		bool isBird = (_playerType == PlayerType::Bird2);
		if (isBird && !IsFiringShield(weaponType) && (definition.Kind == WeaponKind::Custom || weaponType == WeaponType::Thunderbolt)) {
			// A weapon without a bullet to double fires a blaster pair instead, like the companion bird
			FireWeapon<Weapons::BlasterShot, WeaponType::Blaster>(30.0f, 2.76f, true);
			if (_levelHandler->GetWeaponDefinition(WeaponType::Blaster).Options.DefaultSample) {
				PlayPlayerSfx("WeaponBlaster"_s);
			}
			ammoDecrease = 0;
		} else if (!isBird && !IsFiringShield(weaponType) && _levelHandler->IsScriptedWeapon(weaponType)) {
			// The level fires the shots itself (a script controls the bullets), the blaster only without a shield
			if (definition.Options.Style == WeaponStyle::Missile && !TryUseMissilePress()) {
				return false;
			}
			if (!_levelHandler->HandlePlayerFire(this, weaponType)) {
				return false;
			}
			ammoDecrease = (weaponType != WeaponType::Blaster ? GetScriptedAmmoCost(weaponType, _speed.Y) : 0);
			_weaponCooldown = GetScriptedFireIntervalFrames(definition);
			EmitWeaponFlare();
		} else if (!isBird && _inWater && definition.Options.ReplacedByBubbles) {
			Vector3i initialPos;
			Vector2f gunspotPos;
			float angle;
			GetFirePointAndAngle(initialPos, gunspotPos, angle);
			std::uint8_t shotParams[3] = { 0, std::uint8_t(weaponType), Weapons::CustomShot::IsBubble };
			std::shared_ptr<Weapons::CustomShot> shot = std::make_shared<Weapons::CustomShot>();
			shot->OnActivated(ActorActivationDetails(_levelHandler, initialPos, shotParams));
			shot->OnFire(shared_from_this(), gunspotPos, _speed, angle, IsFacingLeft());
			_levelHandler->AddActor(shot);
			_weaponCooldown = 30.0f;
			if (weaponType == WeaponType::Blaster) {
				ammoDecrease = 0;
			} else if (definition.Kind == WeaponKind::Custom) {
				ammoDecrease = definition.Options.GetAmmoCost(definition.GetCustom().Fire.AmmoPerShot);
			}
		} else if (weaponType != WeaponType::Blaster && IsFiringShield(weaponType)) {
			// Another weapon a level has replaced by the shield fires its shots, spending its ammo
			switch (_activeShield) {
				case ShieldType::Fire: {
					if (_inWater) {
						return false;
					}
					FireWeapon<Weapons::ShieldFireShot, WeaponType::Blaster>(ShieldFireInterval, 0.0f, true);
					break;
				}
				case ShieldType::Water: FireWeapon<Weapons::ShieldWaterShot, WeaponType::Blaster>(ShieldFireInterval, 0.0f); break;
				case ShieldType::Laser: FireWeapon<Weapons::ShieldLaserShot, WeaponType::Blaster>(ShieldFireInterval, 0.0f); break;
				default: FireWeapon<Weapons::ShieldLightningShot, WeaponType::Blaster>(ShieldFireInterval, 0.0f); break;
			}
		} else if (definition.Kind == WeaponKind::Custom && !IsFiringShield(weaponType)) {
			if (!FireCustomWeapon(weaponType, definition, ammoDecrease)) {
				return false;
			}
		} else switch (weaponType) {
			case WeaponType::Blaster:
				switch (definition.Options.ReplacedByShield ? _activeShield : ShieldType::None) {
					case ShieldType::Fire: {
						if (_inWater) {
							return false;
						}
						FireWeapon<Weapons::ShieldFireShot, WeaponType::Blaster>(ShieldFireInterval, 0.0f, true);
						break;
					}
					case ShieldType::Water: {
						FireWeapon<Weapons::ShieldWaterShot, WeaponType::Blaster>(ShieldFireInterval, 0.0f);
						break;
					}
					case ShieldType::Lightning: {
						FireWeapon<Weapons::ShieldLightningShot, WeaponType::Blaster>(ShieldFireInterval, 0.0f);
						break;
					}
					case ShieldType::Laser: {
						FireWeapon<Weapons::ShieldLaserShot, WeaponType::Blaster>(ShieldFireInterval, 0.0f);
						break;
					}
					default: {
						FireWeapon<Weapons::BlasterShot, WeaponType::Blaster>(30.0f, 2.76f, true);
						if (_levelHandler->GetWeaponDefinition(WeaponType::Blaster).Options.DefaultSample) {
							PlayPlayerSfx("WeaponBlaster"_s);
						}
						break;
					}
				}
				ammoDecrease = 0;
				break;

			case WeaponType::Bouncer: FireWeapon<Weapons::BouncerShot, WeaponType::Bouncer>(30.0f, 2.76f, true); break;
				case WeaponType::Freezer:
					FireWeaponFreezer();
					break;
				case WeaponType::Seeker:
					// Rockets have no cooldown, but one is fired per press, only Reforged repeats it while Fire is held
					if (!TryUseMissilePress(RocketHoldInterval)) {
						return false;
					}
					FireWeapon<Weapons::SeekerShot, WeaponType::Seeker>(0.0f, 0.0f, true);
					break;
				case WeaponType::RF:
					if (!TryUseMissilePress(RocketHoldInterval)) {
						return false;
					}
					FireWeaponRF();
					break;

				case WeaponType::Toaster: {
					if (_inWater) {
						return false;
					}
					float intervalTicks = GetToasterIntervalTicks(_speed.Y);
					FireWeapon<Weapons::ToasterShot, WeaponType::Toaster>(intervalTicks / LegacyFrameRateScale, 0.0f);
					if (_levelHandler->GetWeaponDefinition(WeaponType::Toaster).Options.DefaultSample) {
						StartWeaponSfx(WeaponType::Toaster, "WeaponToaster"_s, 0.6f, 1.0f);
					}
					ammoDecrease = GetPopcornAmmoCost(weaponType, intervalTicks);
					break;
				}

				case WeaponType::TNT:
					if (!TryUseMissilePress(TNTHoldInterval)) {
						return false;
					}
					FireWeaponTNT();
					break;
				case WeaponType::Pepper: FireWeaponPepper(); break;
				case WeaponType::Electro: FireWeapon<Weapons::ElectroShot, WeaponType::Electro>(30.0f, 2.76f, true); break;

				case WeaponType::Thunderbolt: {
					if (!FireWeaponThunderbolt()) {
						return false;
					}
					ammoDecrease = definition.Options.GetAmmoCost((_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Thunderbolt] & 0x1) != 0 ? 40 : 80); // Lower ammo consumption with upgrade
					break;
				}

			default:
				return false;
		}

		OnWeaponFired(weaponType);

		auto& currentAmmo = _inventory.WeaponAmmo[(std::int32_t)weaponType];
		if (currentAmmo == UINT16_MAX) {
			ammoDecrease = 0;
		} else if (ammoDecrease > currentAmmo) {
			ammoDecrease = currentAmmo;
		}
		currentAmmo -= ammoDecrease;

		// No ammo, switch weapons
		if (currentAmmo == 0) {
			// Remove upgrade if no ammo left
			_inventory.WeaponUpgrades[(std::int32_t)weaponType] &= ~0x01;

			SwitchToLowerWeapon();
			PlayPlayerSfx("ChangeWeapon"_s);
		}

		return IsFiredInShootingPose(weaponType);
	}

	bool Player::IsFiredInShootingPose(WeaponType weaponType) const
	{
		// JJ2+ shows the pose for every weapon, stock TNT is laid down without it here - TNT a level changes (a bubble gun) is shot in it
		return (weaponType != WeaponType::TNT || !_levelHandler->IsStockWeapon(weaponType));
	}

	bool Player::FireCustomWeapon(WeaponType weaponType, const WeaponDefinition& definition, std::uint16_t& ammoDecrease)
	{
		const WeaponFireOptions& fire = definition.GetCustom().Fire;
		if (!fire.AllowedInWater && _inWater) {
			return false;
		}
		// As the thunderbolt, see FireWeaponThunderbolt()
		if (fire.StandStill && (_isActivelyPushing || _isAttachedToPole)) {
			return false;
		}
		if (definition.Options.Style == WeaponStyle::Missile && !TryUseMissilePress()) {
			return false;
		}

		Vector3i initialPos;
		Vector2f gunspotPos;
		float angle;
		GetFirePointAndAngle(initialPos, gunspotPos, angle);

		// The player plays the sound if it has it, the shot otherwise
		String sound = _levelHandler->GetWeapons().GetFireSoundIdentifier(fire);
		bool playSound = (definition.Options.DefaultSample && !sound.empty());
		bool playerHasSound = (playSound && (fire.SoundIndex >= 0 || _metadata->Sounds.find(String::nullTerminatedView(sound)) != _metadata->Sounds.end()));

		std::int32_t count = std::max<std::int32_t>(fire.ShotsPerFire, 1);
		for (std::int32_t i = 0; i < count; i++) {
			float offset = (count > 1 ? fire.SpreadAngle * (float(i) / float(count - 1) - 0.5f) : 0.0f);
			if (fire.RandomSpread > 0.0f) {
				offset += Random().NextFloat(-fire.RandomSpread, fire.RandomSpread);
			}
			// Without the player's own sound, the first shot plays it from its metadata
			std::uint8_t shotParams[3] = { _inventory.WeaponUpgrades[(std::int32_t)weaponType], std::uint8_t(weaponType),
				std::uint8_t(i == 0 && playSound && !playerHasSound && !fire.LoopSound ? 1 : 0) };
			std::shared_ptr<Weapons::CustomShot> shot = std::make_shared<Weapons::CustomShot>();
			shot->OnActivated(ActorActivationDetails(_levelHandler, initialPos, shotParams));
			shot->OnFire(shared_from_this(), gunspotPos, _speed, angle + offset, IsFacingLeft());
			_levelHandler->AddActor(shot);
		}

		if (playerHasSound) {
			if (fire.LoopSound) {
				StartWeaponSfx(weaponType, sound, 0.6f, 1.0f);
			} else {
				PlayPlayerSfx(sound);
			}
		}

		_weaponCooldown = GetCustomFireIntervalFrames(definition);

		if (fire.Recoil != 0.0f) {
			AddExternalForce(IsFacingLeft() ? fire.Recoil : -fire.Recoil, 0.0f);
		}
		if (fire.Flare) {
			EmitWeaponFlare();
		}

		ammoDecrease = definition.Options.GetAmmoCost(fire.AmmoPerShot);
		return true;
	}

	void Player::EmitWeaponFlare()
	{
		_weaponFlareFrame = (Random().Next() & 0xFFFF);
		_weaponFlareTime = 6.0f;

		// Smoke where the effects are drawn, with a procedural flash instead of the flare for the blaster; missiles
		// leave a trail of their own, so they get none; sent to the remote peers too
		Vector2i gunspotOffset;
		if (_inWater || _scriptHidesFlare || _currentWeapon == WeaponType::Seeker || _currentWeapon == WeaponType::RF ||
			!GetGunspotOffset(gunspotOffset)) {
			return;
		}

		bool facingLeft = IsFacingLeft();
		bool lookUp = ((_currentAnimation->State & AnimState::Lookup) == AnimState::Lookup);

		// From where the sprite is drawn, so the effects sit on its pixels whichever way the player faces
		Vector2f drawnPos = _pos;
		if (!PreferencesCache::UnalignedViewport) {
			drawnPos.X = std::floor(drawnPos.X);
			drawnPos.Y = std::floor(drawnPos.Y);
		}

		Effects::EffectEvent e;
		e.Kind = (_currentWeapon == WeaponType::Blaster ? Effects::EffectKind::MuzzleFlash : Effects::EffectKind::MuzzleSmoke);
		e.Depth = (std::uint16_t)(_renderer.GetLayer() + 2);
		e.Pos = Vector2f(drawnPos.X + gunspotOffset.X * (facingLeft ? 1.0f : -1.0f), drawnPos.Y - gunspotOffset.Y);
		// The gunspot is the last pixel of the barrel, the muzzle is past it
		if (lookUp) {
			e.Pos.Y -= 1.0f;
		} else {
			e.Pos.X += (facingLeft ? -1.0f : 1.0f);
		}
		e.AngleIn = (lookUp ? -fPiOver2 : (facingLeft ? fPi : 0.0f));
		e.AngleOut = e.AngleIn;
		e.Anchor = this;

		bool upgraded = ((std::int32_t)_currentWeapon < (std::int32_t)WeaponType::Count &&
			(_inventory.WeaponUpgrades[(std::int32_t)_currentWeapon] & 0x01) != 0);
		switch (_currentWeapon) {
			case WeaponType::Freezer: e.Look = Effects::EffectLook::Frost; e.Scale = 0.9f; break;
			case WeaponType::Electro:
			case WeaponType::Thunderbolt: e.Look = Effects::EffectLook::Volt; e.Scale = 0.9f; break;
			default: e.Look = (upgraded ? Effects::EffectLook::FireUpgraded : Effects::EffectLook::Fire); e.Scale = (upgraded ? 1.15f : 1.0f); break;
		}

		_levelHandler->HandleCreateEffect(e);
	}

	void Player::SetCurrentWeapon(WeaponType weaponType, SetCurrentWeaponReason reason)
	{
		// Handle only local sessions here, online sessions are handled in derived classes
		if (reason == SetCurrentWeaponReason::AddAmmo && !PreferencesCache::SwitchToNewWeapon && _levelHandler->IsLocalSession()) {
			return;
		}

		// It's an index to the ammo everywhere
		if DEATH_UNLIKELY(weaponType >= WeaponType::Count) {
			return;
		}

		_currentWeapon = weaponType;
	}

	bool Player::SetShootingAnimation()
	{
		// The muzzle is read off the current pose, so a pose without a shooting variant would fire from nowhere
		// Drop the action bits, most specific first, until a shooting variant with a gunspot is found
		static const AnimState Droppable[] = {
			AnimState::Uppercut, AnimState::Buttstomp, AnimState::Spring, AnimState::Lift, AnimState::Dash,
			AnimState::Run, AnimState::Walk, AnimState::Jump, AnimState::Fall, AnimState::Crouch
		};

		auto hasMuzzle = [this](AnimState state) -> bool {
			auto* anim = _metadata->FindAnimation(state);
			return (anim != nullptr && anim->Base != nullptr &&
				anim->Base->Gunspot != Vector2i(ContentResolver::InvalidValue, ContentResolver::InvalidValue));
		};

		AnimState state = _currentAnimation->State;
		// The original shows the shooting pose instead of the uppercut
		if (_currentSpecialMove == SpecialMoveType::Uppercut) {
			state &= ~AnimState::Uppercut;
		}
		if (SetAnimation(state | AnimState::Shoot)) {
			return true;
		}

		// A pose that already has a muzzle is kept (e.g. Lori's kick re-applies its pose every frame)
		Vector2i muzzle;
		if (GetGunspotOffset(muzzle)) {
			return false;
		}

		AnimState withoutMuzzle = AnimState::Idle;
		bool hasWithoutMuzzle = false;
		for (std::int32_t i = 0; ; i++) {
			AnimState candidate = state | AnimState::Shoot;
			if (hasMuzzle(candidate)) {
				return SetAnimation(candidate);
			}
			if (!hasWithoutMuzzle && _metadata->FindAnimation(candidate) != nullptr) {
				withoutMuzzle = candidate;
				hasWithoutMuzzle = true;
			}
			if (i >= (std::int32_t)arraySize(Droppable)) {
				break;
			}
			state &= ~Droppable[i];
		}
		if (hasWithoutMuzzle) {
			return SetAnimation(withoutMuzzle);
		}
		return SetAnimation(AnimState::Shoot);
	}

	bool Player::GetGunspotOffset(Vector2i& offset) const
	{
		// Some poses have no gunspot, fire from the hotspot instead of an InvalidValue offset
		const auto* base = _currentAnimation->Base;
		if (base->Gunspot == Vector2i(ContentResolver::InvalidValue, ContentResolver::InvalidValue)) {
			offset = Vector2i();
			return false;
		}
		offset = base->Hotspot - base->Gunspot;
		return true;
	}

	void Player::GetFirePointAndAngle(Vector3i& initialPos, Vector2f& gunspotPos, float& angle)
	{
		if (ShouldCancelTransitionOnFire()) {
			ForceCancelTransition();
		}

		SetShootingAnimation();

		initialPos = Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() - 2);
		gunspotPos = _pos;

		Vector2i gunspotOffset;
		GetGunspotOffset(gunspotOffset);

		if (_inWater) {
			angle = _renderer.GetRotation();

			std::int32_t size = (_currentAnimation->Base->FrameDimensions.X / 2);
			float sinAngle, cosAngle;
			sincosApprox(angle, sinAngle, cosAngle);
			gunspotPos.X += (cosAngle * size) * (IsFacingLeft() ? -1.0f : 1.0f);
			gunspotPos.Y += (sinAngle * size) * (IsFacingLeft() ? -1.0f : 1.0f) - gunspotOffset.Y;
		} else {
			gunspotPos.X += gunspotOffset.X * (IsFacingLeft() ? 1 : -1);
			gunspotPos.Y -= gunspotOffset.Y;

			if ((_currentAnimation->State & AnimState::Lookup) == AnimState::Lookup) {
				initialPos.X = (std::int32_t)gunspotPos.X;
				angle = (IsFacingLeft() ? fRadAngle90 : fRadAngle270);
			} else {
				initialPos.Y = (std::int32_t)gunspotPos.Y;
				angle = 0.0f;
			}
		}
	}

	bool Player::OnLevelChanging(Actors::ActorBase* initiator, ExitType exitType)
	{
		// A spectator isn't simulated, so it could never finish the transitions below
		if DEATH_UNLIKELY(_playerType == PlayerType::Spectate) {
			_levelExiting = LevelExitingState::Ready;
			return true;
		}

		switch (_levelExiting) {
			case LevelExitingState::Waiting: {
				// A bird never lands, so it ends the level once it hovers
				if ((CanJump() || IsBird()) && std::abs(_speed.X) < 1.0f && std::abs(_speed.Y) < 1.0f) {
					_levelExiting = LevelExitingState::Transition;

					ForceCancelTransition();

					if (!SetPlayerTransition(AnimState::TransitionEndOfLevel, false, true, SpecialMoveType::None, [this]() {
						_renderer.SetDrawEnabled(false);
						_levelExiting = LevelExitingState::Ready;
					})) {
						// The sheet couldn't be loaded and the callback already ran, keep the player visible
						_renderer.SetDrawEnabled(true);
					}
					PlayPlayerSfx("EndOfLevel1"_s, 1.0f / _levelHandler->GetPlayers().size());

					SetState(ActorState::ApplyGravitation, false);
					_speed.X = 0.0f;
					_speed.Y = 0.0f;
					_externalForce.X = 0.0f;
					_externalForce.Y = 0.0f;
					_internalForceY = 0.0f;
				} else if (_lastPoleTime <= 0.0f) {
					// Waiting timeout - use warp transition instead
					_levelExiting = LevelExitingState::Transition;

					ForceCancelTransition();

					SetPlayerTransition(_isFreefall ? AnimState::TransitionWarpInFreefall : AnimState::TransitionWarpIn, false, true, SpecialMoveType::None, [this]() {
						_renderer.SetDrawEnabled(false);
						_levelExiting = LevelExitingState::Ready;
					});
					PlayPlayerSfx("WarpIn"_s, 1.0f / _levelHandler->GetPlayers().size());
					_levelHandler->PlayerExecuteRumble(this, "Warp"_s);

					SetState(ActorState::ApplyGravitation, false);
					_speed.X = 0.0f;
					_speed.Y = 0.0f;
					_externalForce.X = 0.0f;
					_externalForce.Y = 0.0f;
					_internalForceY = 0.0f;
				} else {
					// Refresh animation state, because UpdateAnimation() is not called when _controllable is false
					AnimState oldState = _currentAnimation->State;
					AnimState newState = (oldState & CompositeAnimMask);
					if (std::abs(_speed.X) > std::numeric_limits<float>::epsilon()) {
						newState |= AnimState::Walk;
					}
					if (!CanJump()) {
						if (_speed.Y < 0.0f) {
							newState |= AnimState::Jump;
						} else {
							newState |= AnimState::Fall;
						}
					}
					SetAnimation(newState);
					if ((oldState == AnimState::Fall || oldState == AnimState::Freefall) && newState == AnimState::Idle) {
						SetTransition(AnimState::TransitionFallToIdle, true);
					}
				}
				return false;
			}

			case LevelExitingState::WaitingForWarp: {
				if (_lastPoleTime <= 0.0f) {
					_levelExiting = LevelExitingState::Transition;

					ForceCancelTransition();

					SetPlayerTransition(_isFreefall || _inWater ? AnimState::TransitionWarpInFreefall : AnimState::TransitionWarpIn, false, true, SpecialMoveType::None, [this]() {
						_renderer.SetDrawEnabled(false);
						_levelExiting = LevelExitingState::Ready;
					});
					PlayPlayerSfx("WarpIn"_s, 1.0f / _levelHandler->GetPlayers().size());
					_levelHandler->PlayerExecuteRumble(this, "Warp"_s);

					SetState(ActorState::ApplyGravitation, false);
					_speed.X = 0.0f;
					_speed.Y = 0.0f;
					_externalForce.X = 0.0f;
					_externalForce.Y = 0.0f;
					_internalForceY = 0.0f;
				} else {
					// Refresh animation state, because UpdateAnimation() is not called when _controllable is false
					AnimState oldState = _currentAnimation->State;
					AnimState newState = (oldState & CompositeAnimMask);
					if (std::abs(_speed.X) > std::numeric_limits<float>::epsilon()) {
						newState |= AnimState::Walk;
					}
					if (!CanJump()) {
						if (_speed.Y < 0.0f) {
							newState |= AnimState::Jump;
						} else {
							newState |= AnimState::Fall;
						}
					}
					SetAnimation(newState);
					if ((oldState == AnimState::Fall || oldState == AnimState::Freefall) && newState == AnimState::Idle) {
						SetTransition(AnimState::TransitionFallToIdle, true);
					}
				}
				return false;
			}

			case LevelExitingState::Transition:
				return false;

			case LevelExitingState::Ready:
				return true;
		}

		if (_health <= 0) {
			// Player is dead, just skip the transition
			_levelExiting = LevelExitingState::Ready;
			return true;
		}

		if (_suspendType != SuspendType::None) {
			MoveInstantly(Vector2f(0.0f, 4.0f), MoveType::Relative | MoveType::Force);
			_suspendType = SuspendType::None;
			_suspendTime = 60.0f;
		}

		_controllable = false;
		SetState(ActorState::IsInvulnerable | ActorState::ApplyGravitation, true);
		_fireFramesLeft = 0.0f;
		_copterFramesLeft = 0.0f;
		_pushFramesLeft = 0.0f;
		_invulnerableTime = 0.0f;

		if (_sugarRushLeft > 1.0f) {
			_sugarRushLeft = 1.0f;
		}

		_renderer.SetDrawEnabled(true);

		ExitType exitTypeMasked = (exitType & ExitType::TypeMask);
		if ((exitType & ExitType::FastTransition) == ExitType::FastTransition) {
			if (exitTypeMasked == ExitType::Warp || exitTypeMasked == ExitType::Bonus || exitTypeMasked == ExitType::Boss) {
				_levelExiting = LevelExitingState::WaitingForWarp;

				// Re-used for waiting timeout
				_lastPoleTime = 0.0f;
				return false;
			} else {
				_levelExiting = LevelExitingState::Ready;
				return true;
			}
		} else {
			if (initiator == this || (initiator == nullptr && _playerIndex == 0)) {
				PlayPlayerSfx("EndOfLevel"_s);
			}

			if (exitTypeMasked == ExitType::Warp || exitTypeMasked == ExitType::Bonus || exitTypeMasked == ExitType::Boss || _inWater) {
				_levelExiting = LevelExitingState::WaitingForWarp;

				// Re-used for waiting timeout
				_lastPoleTime = 100.0f;
			} else {
				_levelExiting = LevelExitingState::Waiting;
				SetFacingLeft(false);

				// Re-used for waiting timeout
				_lastPoleTime = 300.0f;
			}
			return false;
		}
	}

	void Player::ReceiveLevelCarryOver(ExitType exitType, const PlayerCarryOver& carryOver)
	{
		_lives = (std::int32_t)carryOver.Lives;
		_score = carryOver.Score;
		_inventory.FoodEaten = (std::int32_t)carryOver.FoodEaten;
		_inventoryCheckpoint.FoodEaten = _inventory.FoodEaten;
		_currentWeapon = (carryOver.CurrentWeapon < WeaponType::Count ? carryOver.CurrentWeapon : WeaponType::Blaster);

		std::memcpy(_gemsTotal, carryOver.Gems, sizeof(_gemsTotal));
		std::memcpy(_inventory.WeaponAmmo, carryOver.Ammo, sizeof(_inventory.WeaponAmmo));
		std::memcpy(_inventoryCheckpoint.WeaponAmmo, carryOver.Ammo, sizeof(_inventoryCheckpoint.WeaponAmmo));
		std::memcpy(_inventory.WeaponUpgrades, carryOver.WeaponUpgrades, sizeof(_inventory.WeaponUpgrades));
		std::memcpy(_inventoryCheckpoint.WeaponUpgrades, carryOver.WeaponUpgrades, sizeof(_inventoryCheckpoint.WeaponUpgrades));
		// The delay a script set stays as it was set, as long as the fast fires don't change
		_exactFireTicks = carryOver.FireTicks;
		_exactFireCount = (carryOver.FireTicks != 0 ? (_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] >> 1) : -1);

		ApplyLevelWeaponRules();

		// As in the original, the shield and the birdy go on to the next level
		if (carryOver.Shield != ShieldType::None && carryOver.ShieldTime > 0.0f) {
			_activeShield = carryOver.Shield;
			_activeShieldTime = carryOver.ShieldTime;
		}
		_carriedBird = (_levelHandler->IsServer() ? carryOver.Bird : 0);
		if (_levelHandler->IsLocalSession()) {
			// Reforged protects the player too, it just doesn't show it
			GrantInvulnerability(LegacyLevelStartProtectTime, _levelHandler->IsReforged() ? InvulnerableType::Transient : InvulnerableType::Blinking);
			_isStartProtected = true;
		}

		ExitType exitTypeMasked = (exitType & ExitType::TypeMask);
		if (exitTypeMasked == ExitType::Warp || exitTypeMasked == ExitType::Bonus || exitTypeMasked == ExitType::Boss) {
			// Use delayed spawning
			SetState(ActorState::ApplyGravitation, false);
			_renderer.SetDrawEnabled(false);
			_lastExitType = exitType;
			_controllable = false;
			_controllableTimeout = ((exitType & ExitType::FastTransition) == ExitType::FastTransition ? 5.0f : 55.0f);
		} else if ((exitType & ExitType::Frozen) == ExitType::Frozen) {
			// Use instant spawning
			Freeze(100.0f);
		}

		// Preload all weapons
		for (std::int32_t i = 0; i < std::int32_t(arraySize(_inventory.WeaponAmmo)); i++) {
			if (_inventory.WeaponAmmo[i] != 0) {
				const WeaponDefinition& definition = _levelHandler->GetWeaponDefinition(WeaponType(i));
				String path = (definition.Kind == WeaponKind::Custom ? _levelHandler->GetWeapons().GetSpriteMetadataPath(definition.GetCustom().Shot.Sprite) : String());
				PreloadMetadataAsync(path.empty() ? String("Weapon/"_s + WeaponNames[i]) : path);
			}
		}
	}

	std::uint16_t Player::GetAmmoLimit(const WeaponOptions& options)
	{
		std::int32_t limit = options.GetMaximumAmmo() * 256;
		return std::uint16_t(std::min<std::int32_t>(limit, UINT16_MAX - 1));
	}

	void Player::ApplyLevelWeaponRules()
	{
		for (std::int32_t i = 0; i < std::int32_t(WeaponType::Count); i++) {
			const WeaponDefinition& definition = _levelHandler->GetWeaponDefinition(WeaponType(i));
			std::uint16_t limit = GetAmmoLimit(definition.Options);
			std::int32_t startAmmo = definition.StartAmmo * 256;
			for (InventoryState* inventory : { &_inventory, &_inventoryCheckpoint }) {
				std::uint16_t& ammo = inventory->WeaponAmmo[i];
				if (!definition.Options.AllowedPowerup || !definition.Options.Allowed) {
					inventory->WeaponUpgrades[i] &= ~0x01;
				}
				if (!definition.Options.Allowed) {
					ammo = 0;
				} else if (definition.Options.Infinite) {
					ammo = UINT16_MAX;
				} else if (ammo == UINT16_MAX || definition.Options.Replenishes) {
					ammo = limit;
				} else {
					ammo = std::uint16_t(std::clamp<std::int32_t>(std::max<std::int32_t>(ammo, startAmmo), 0, limit));
				}
			}
		}

		if (_inventory.WeaponAmmo[(std::int32_t)_currentWeapon] == 0) {
			for (std::int32_t i = 0; i < std::int32_t(WeaponType::Count); i++) {
				if (_inventory.WeaponAmmo[i] != 0) {
					_currentWeapon = WeaponType(i);
					break;
				}
			}
		}
	}

	PlayerCarryOver Player::PrepareLevelCarryOver()
	{
		PlayerCarryOver carryOver;
		carryOver.Type = GetPersistentPlayerType();
		carryOver.Lives = (std::uint16_t)std::clamp<std::int32_t>(_lives, 0, PlayerCarryOver::InfiniteLives);
		carryOver.Score = _score;
		carryOver.FoodEaten = (std::uint8_t)(_inventory.FoodEaten % 100);
		carryOver.FireTicks = (_exactFireTicks > 0 && (_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] >> 1) == _exactFireCount
			? (std::uint8_t)std::min<std::int32_t>(_exactFireTicks, UINT8_MAX) : 0);
		carryOver.CurrentWeapon = _currentWeapon;
		carryOver.Shield = (_activeShieldTime > 0.0f ? _activeShield : ShieldType::None);
		carryOver.ShieldTime = _activeShieldTime;
		carryOver.Bird = (_spawnedBird != nullptr ? (std::uint8_t)(_spawnedBird->GetKind() + 1) : _carriedBird);

		for (std::size_t i = 0; i < arraySize(carryOver.Gems); i++) {
			carryOver.Gems[i] = _gemsTotal[i] + _inventory.Gems[i];
		}

		std::memcpy(carryOver.Ammo, _inventory.WeaponAmmo, sizeof(_inventory.WeaponAmmo));
		std::memcpy(carryOver.WeaponUpgrades, _inventory.WeaponUpgrades, sizeof(_inventory.WeaponUpgrades));

		return carryOver;
	}

	void Player::ReceiveReturnCarryOver(ExitType exitType, const PlayerCarryOver& carryOver)
	{
		ReceiveLevelCarryOver(exitType, carryOver);

		// Gems of this level are already in the carried-over total, don't count them twice
		for (std::size_t i = 0; i < arraySize(_gemsTotal); i++) {
			_gemsTotal[i] = std::max<std::int32_t>(carryOver.Gems[i] - _inventory.Gems[i], 0);
		}

		if (carryOver.Type != PlayerType::None && carryOver.Type != _playerType) {
			MorphToInstantly(carryOver.Type);
		}

		// Stop the speed the player ran into the exit with, as a warp does
		_speed = Vector2f::Zero;
		_externalForce = Vector2f::Zero;
		_internalForceY = 0.0f;

		_levelExitSuppressed = true;
	}

	namespace
	{
		void PersistInventoryState(StateArchive& ar, Player::InventoryState& inventory)
		{
			ar.VariableInt32(inventory.Coins);
			ar.VariableInt32(inventory.FoodEaten);
			for (std::int32_t& gems : inventory.Gems) {
				ar.VariableInt32(gems);
			}
			std::int32_t weaponCount = (std::int32_t)WeaponType::Count;
			ar.VariableInt32(weaponCount);
			// Ammo and upgrades take 3 bytes per weapon
			if (ar.IsLoading() && (weaponCount < 0 || std::int64_t(weaponCount) * 3 > ar.GetRemainingBytes())) {
				ar.SetError();
				weaponCount = 0;
			}
			for (std::int32_t i = 0; i < weaponCount; i++) {
				std::uint16_t ammo = (i < (std::int32_t)WeaponType::Count ? inventory.WeaponAmmo[i] : 0);
				std::uint8_t upgrades = (i < (std::int32_t)WeaponType::Count ? inventory.WeaponUpgrades[i] : 0);
				ar.ValueAsLE(ammo);
				ar.Value(upgrades);
				if (ar.IsLoading() && i < (std::int32_t)WeaponType::Count) {
					inventory.WeaponAmmo[i] = ammo;
					inventory.WeaponUpgrades[i] = upgrades;
				}
			}
		}
	}

	void Player::OnPersistState(ActorStateArchive& ar)
	{
		// Only the persistent state, temporary effects end with the level anyway
		ActorState liveState = _state;
		if (ar.IsSaving() && (_currentTransition != nullptr || _currentSpecialMove != SpecialMoveType::None || _inTubeTime > 0.0f)) {
			// What the move turned off, nothing would turn it on again without the end of the move
			SetState(ActorState::ApplyGravitation | ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects | ActorState::CollideWithTilesetReduced, true);
		}
		ActorBase::OnPersistState(ar);
		if (ar.IsSaving()) {
			_state = liveState;
		}

		PlayerType playerType = GetPersistentPlayerType();
		ar.Value<std::uint8_t>(playerType);
		ar.Value<std::uint8_t>(_playerTypeOriginal);
		ar.Value<std::uint8_t>(_checkpointPlayerType);
		if (ar.IsLoading()) {
			// Invulnerability is not restored, the flag would stay set forever without the time that clears it
			SetState(ActorState::IsInvulnerable, false);
			auto isPlayable = [](PlayerType type) {
				return (type >= PlayerType::Jazz && type <= PlayerType::Bird2);
			};
			if (!isPlayable(playerType) || !isPlayable(_playerTypeOriginal) || !isPlayable(_checkpointPlayerType)) {
				ar.SetError();
				return;
			}
			MorphToInstantly(playerType);
		}

		ar.VariableInt32(_lives);
		ar.VariableInt32(_score);
		PersistInventoryState(ar, _inventory);
		PersistInventoryState(ar, _inventoryCheckpoint);
		for (std::int32_t& gems : _gemsTotal) {
			ar.VariableInt32(gems);
		}
		ar.ValueAsLE(_checkpointPos.X);
		ar.ValueAsLE(_checkpointPos.Y);
		ar.ValueAsLE(_checkpointLight);
		float ambientLight = _currentAmbientLight;
		ar.ValueAsLE(ambientLight);
		WeaponType currentWeapon = _currentWeapon;
		ar.Value<std::uint8_t>(currentWeapon);
		// Goes last, older states end without it
		PlayerType beforeMorph = GetPlayerTypeBeforeMorph();
		if (ar.IsSaving() || ar.GetRemainingBytes() > 0) {
			ar.Value<std::uint8_t>(beforeMorph);
		} else {
			beforeMorph = PlayerType::None;
		}

		if (ar.IsSaving()) {
			return;
		}

		_levelHandler->SetAmbientLight(this, ambientLight);

		// A weapon without ammo too, only a script selects one (`currWeapon`, to leave the player without a weapon)
		if ((std::int32_t)currentWeapon >= (std::int32_t)WeaponType::Count) {
			currentWeapon = WeaponType::Blaster;
		}
		_currentWeapon = currentWeapon;
		for (std::int32_t i = 0; i < std::int32_t(arraySize(_inventory.WeaponAmmo)); i++) {
			if (_inventory.WeaponAmmo[i] != 0) {
				PreloadMetadataAsync(String("Weapon/"_s + WeaponNames[i]));
			}
		}

		if (IsTemporaryForm(_playerType)) {
			// Restore the character before the morph, or fall back to the checkpoint or starting one
			auto isCharacter = [](PlayerType type) {
				return (type == PlayerType::Jazz || type == PlayerType::Spaz || type == PlayerType::Lori);
			};
			if (!isCharacter(beforeMorph)) {
				beforeMorph = (isCharacter(_checkpointPlayerType) ? _checkpointPlayerType : _playerTypeOriginal);
			}
			if (isCharacter(beforeMorph)) {
				_playerTypeBeforeMorph = beforeMorph;
			}
		}

		if (_health <= 0 && !_renderer.IsDrawEnabled()) {
			// It died already and waits until the others end the fight with a boss, see OnPerishInner()
			_controllable = false;
			SetState(ActorState::IsInvulnerable, true);
			SetState(ActorState::ApplyGravitation | ActorState::CollideWithTileset | ActorState::CollideWithOtherActors, false);
		}
	}

	void Player::PersistTransientState(StateArchive& ar)
	{
		ShieldType shield = _activeShield;
		float shieldTime = (_activeShield != ShieldType::None ? _activeShieldTime : 0.0f);
		float sugarRushLeft = _sugarRushLeft;
		InvulnerableType invulnerableType = GetInvulnerableType();
		float invulnerableTime = (invulnerableType != InvulnerableType::Shielded ? _invulnerableTime : 0.0f);
		float dizzyTime = _dizzyTime;
		Modifier modifier = _activeModifier;
		float copterFramesLeft = _copterFramesLeft;
		ar.Value<std::uint8_t>(shield);
		ar.ValueAsLE(shieldTime);
		ar.ValueAsLE(sugarRushLeft);
		ar.Value<std::uint8_t>(invulnerableType);
		ar.ValueAsLE(invulnerableTime);
		ar.ValueAsLE(dizzyTime);
		ar.Value<std::uint8_t>(modifier);
		ar.ValueAsLE(copterFramesLeft);

		// A warp in progress, its animation isn't kept (a transition has a callback), it's played again from the phase it was in
		std::uint8_t warpPhase = 0;
		if (_currentTransition != nullptr) {
			AnimState state = _currentTransition->State;
			if (state == AnimState::TransitionWarpIn || state == AnimState::TransitionWarpInFreefall) {
				warpPhase = 1;
			} else if (state == AnimState::TransitionWarpOut || state == AnimState::TransitionWarpOutFreefall) {
				warpPhase = 2;
			}
		}
		Vector2f warpPos = _warpTargetPos;
		WarpFlags warpFlags = _warpTargetFlags;
		std::int32_t warpingTo = _warpingTo;
		ar.Value(warpPhase);
		if (warpPhase != 0) {
			ar.ValueAsLE(warpPos.X);
			ar.ValueAsLE(warpPos.Y);
			ar.Value<std::uint32_t>(warpFlags);
			ar.VariableInt32(warpingTo);
		}

		if (ar.IsSaving()) {
			return;
		}
		if (ar.HasError() || shield >= ShieldType::Count || invulnerableType > InvulnerableType::Shielded || modifier > Modifier::LizardCopter ||
			warpPhase > 2) {
			ar.SetError();
			return;
		}

		if (shield != ShieldType::None && shieldTime > 0.0f) {
			// The shield switches to the blaster as it's picked up, the player could have switched since
			WeaponType weapon = _currentWeapon;
			SetShield(shield, shieldTime);
			if (_currentWeapon != weapon) {
				SetCurrentWeapon(weapon, SetCurrentWeaponReason::Rollback);
			}
		}
		if (sugarRushLeft > 0.0f) {
			ActivateSugarRush(sugarRushLeft);
		}
		if (invulnerableTime > 0.0f && invulnerableType != InvulnerableType::Shielded) {
			SetInvulnerability(invulnerableTime, invulnerableType);
		}
		if (dizzyTime > 0.0f) {
			SetDizzy(dizzyTime);
		}
		switch (modifier) {
			case Modifier::Airboard: {
				SetModifier(Modifier::Airboard);
				break;
			}
			case Modifier::Copter: {
				if (SetModifier(Modifier::Copter) && copterFramesLeft > 0.0f) {
					SetCopterFlight(copterFramesLeft);
				}
				break;
			}
			case Modifier::LizardCopter: {
				// The copter is an object of the level, restored with the others but without its rider
				std::shared_ptr<ActorBase> nearest;
				float nearestDistance = std::numeric_limits<float>::max();
				for (const std::shared_ptr<ActorBase>& actor : _levelHandler->GetActors()) {
					auto* copter = runtime_cast<Environment::Copter>(actor.get());
					if (copter != nullptr && copter->IsRidden()) {
						float distance = (copter->GetPos() - _pos).SqrLength();
						if (distance < nearestDistance) {
							nearestDistance = distance;
							nearest = actor;
						}
					}
				}
				if (nearest != nullptr) {
					static_cast<Environment::Copter*>(nearest.get())->PrepareForRider();
				} else {
					// The copter of a lizard isn't an object of an event, it's made again as the lizard makes it
					nearest = std::make_shared<Environment::Copter>();
					std::uint8_t copterParams[1] = { 1 };
					nearest->OnActivated(ActorActivationDetails(_levelHandler,
						Vector3i((std::int32_t)_pos.X, (std::int32_t)_pos.Y, _renderer.GetLayer() - 2), copterParams));
					_levelHandler->AddActor(nearest);
				}
				if (SetModifier(Modifier::LizardCopter, nearest) && copterFramesLeft > 0.0f) {
					SetCopterFlight(copterFramesLeft);
				}
				break;
			}
			default:
				break;
		}

		// Scripts tell a warp by it (`jjPLAYER::warpID`), a death of a script is often a warp to the start
		if (warpPhase != 0) {
			_warpingTo = warpingTo;
			if (warpPhase == 1) {
				WarpToPosition(warpPos, warpFlags & ~WarpFlags::Fast);
			} else {
				// Already where it leads, a lap was counted then, kept for a save made again in it
				_warpTargetPos = warpPos;
				_warpTargetFlags = warpFlags;
				DoWarpOut(_pos, warpFlags & ~WarpFlags::IncrementLaps);
			}
		}
	}

#if defined(WITH_EDITOR)
	void Player::TakeOverPlayTestState(const Player& other)
	{
		_lives = other._lives;
		_score = other._score;
		_health = std::clamp<std::int32_t>(other._health, 1, _maxHealth);
		_inventory = other._inventory;
		_inventoryCheckpoint = other._inventoryCheckpoint;
		std::memcpy(_gemsTotal, other._gemsTotal, sizeof(_gemsTotal));
		if (other._activeShield != ShieldType::None && other._activeShieldTime > 0.0f) {
			SetShield(other._activeShield, other._activeShieldTime);
		}
		// The weapon has to be one there's ammo for, as after a rollback
		WeaponType weapon = other._currentWeapon;
		if (_inventory.WeaponAmmo[(std::int32_t)weapon] == 0) {
			weapon = WeaponType::Blaster;
		}
		SetCurrentWeapon(weapon, SetCurrentWeaponReason::Rollback);
	}
#endif

	bool Player::Respawn(Vector2f pos)
	{
		if (_currentTransition != nullptr && (_currentTransition->State == AnimState::TransitionDeath || _currentTransition->State == AnimState::TransitionFromFrog)) {
			// Still dying, the end of the animation would hide the player again
			return false;
		}
		if ((GetState() & (ActorState::IsInvulnerable | ActorState::ApplyGravitation | ActorState::CollideWithTileset | ActorState::CollideWithOtherActors)) != ActorState::IsInvulnerable) {
			return false;
		}

		_health = _maxHealth;

		MoveInstantly(pos, MoveType::Absolute | MoveType::Force);

		_controllable = true;
		_renderer.SetDrawEnabled(true);
		SetState(ActorState::IsInvulnerable, false);
		SetState(ActorState::ApplyGravitation | ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects | ActorState::CollideWithOtherActors, true);

		ResetLegacyMovementState();

		return true;
	}

	void Player::WarpToPosition(Vector2f pos, WarpFlags flags)
	{
		EndHold();

		// A spectator has nothing to show, the warp animations would make it visible
		if ((flags & WarpFlags::Fast) == WarpFlags::Fast || _playerType == PlayerType::Spectate) {
			_warpingTo = 0;
			Vector2f posPrev = _pos;
			bool hideTrail = (posPrev - pos).Length() > 250.0f;
			MoveInstantly(pos, MoveType::Absolute | MoveType::Force);
			if (hideTrail) {
				_trailLastPos = _pos;
			}
			_levelHandler->HandlePlayerWarped(this, posPrev, flags);
		} else {
			EndDamagingMove();
			// The original ends any flight with a warp that isn't fast, only the copter ears are kept
			if (_activeModifier != Modifier::None && !IsFlyCheatActive()) {
				SetModifier(Modifier::None);
			}
			SetState(ActorState::IsInvulnerable, true);
			SetState(ActorState::ApplyGravitation, false);

			SetAnimation(_currentAnimation->State & ~(AnimState::Uppercut | AnimState::Buttstomp));

			_speed.X = 0.0f;
			_speed.Y = 0.0f;
			_externalForce.X = 0.0f;
			_externalForce.Y = 0.0f;
			_internalForceY = 0.0f;
			_fireFramesLeft = 0.0f;
			_pushFramesLeft = 0.0f;

			ResetLegacyMovementState();

			// For warping from the water
			_renderer.SetRotation(0.0f);

			_warpTargetPos = pos;
			_warpTargetFlags = flags;
			if ((flags & WarpFlags::SkipWarpIn) == WarpFlags::SkipWarpIn) {
				DoWarpOut(pos, flags);
			} else {
				PlayPlayerSfx("WarpIn"_s);
				_levelHandler->PlayerExecuteRumble(this, "Warp"_s);

				SetPlayerTransition(_isFreefall ? AnimState::TransitionWarpInFreefall : AnimState::TransitionWarpIn, false, true, SpecialMoveType::None, [this, pos, flags]() {
					DoWarpOut(pos, flags);
				});
			}
		}
	}

	void Player::DoWarpOut(Vector2f pos, WarpFlags flags)
	{
		Vector2f posPrev = _pos;
		MoveInstantly(pos, MoveType::Absolute | MoveType::Force);
		_trailLastPos = _pos;
		PlayPlayerSfx("WarpOut"_s);
		_levelHandler->PlayerExecuteRumble(this, "Warp"_s);

		_levelHandler->HandlePlayerWarped(this, posPrev, flags);

		_isFreefall |= CanFreefall();

		SetPlayerTransition(_isFreefall ? AnimState::TransitionWarpOutFreefall : AnimState::TransitionWarpOut, false, true, SpecialMoveType::None, [this, flags]() {
			_warpingTo = 0;
			if (_invulnerableTime <= 0.0f) {
				SetState(ActorState::IsInvulnerable, false);
			}
			// Don't re-enable gravity if any modifier is active or a copter survived the warp
			if (_activeModifier == Modifier::None && _copterFramesLeft <= 0.0f) {
				SetState(ActorState::ApplyGravitation, true);
			}

			if ((flags & WarpFlags::Freeze) == WarpFlags::Freeze) {
				Freeze(100.0f);
			} else {
				_controllable = true;
				// UpdateAnimation() was probably skipped in this step, because _controllable was false, so call it here
				UpdateAnimation(0.0f);
			}
		});

		// Outside Reforged, control returns shortly after the warp-out instead of waiting for the animation
		// Must come after SetPlayerTransition(), which resets _controllableTimeout
		if (!_levelHandler->IsReforged() && (flags & WarpFlags::Freeze) != WarpFlags::Freeze) {
			if (_invulnerableTime <= 0.0f) {
				SetState(ActorState::IsInvulnerable, false);
			}
			// Not with a modifier or a copter that survived the warp, the copter owns the descent
			if (_activeModifier == Modifier::None && _copterFramesLeft <= 0.0f) {
				SetState(ActorState::ApplyGravitation, true);
			}
			_controllableTimeout = LegacyWarpOutControlTime;
		}
	}

	void Player::WarpToCheckpoint()
	{
		WarpToPosition(_checkpointPos, WarpFlags::SkipWarpIn);
		_levelHandler->SetAmbientLight(this, _checkpointLight);
	}

	bool Player::InitialPoleStage(bool horizontal, Vector2f eventPos)
	{
		if (_isAttachedToPole || _playerType == PlayerType::Frog || IsBird() ||
			_activeModifier == Modifier::Copter || _activeModifier == Modifier::Airboard) {
			return false;
		}

		// Use the tile the event was found in, not the one the frame ended in
		std::int32_t x = (std::int32_t)eventPos.X / Tiles::TileSet::DefaultTileSize;
		std::int32_t y = (std::int32_t)eventPos.Y / Tiles::TileSet::DefaultTileSize;

		// Only the exact tile just used is excluded, adjacent poles chain as in the original
		if (_lastPoleTime > 0.0f && x == _lastPolePos.X && y == _lastPolePos.Y) {
			return false;
		}

		_lastPoleTime = 80.0f;
		_lastPolePos = Vector2i(x, y);

		float activeForce, lastSpeed;
		if (horizontal) {
			activeForce = (std::abs(_externalForce.X) > 1.0f ? _externalForce.X : _speed.X);
			lastSpeed = _speed.X;
		} else {
			activeForce = _speed.Y;
			lastSpeed = _speed.Y;
		}
		// Measured in the original: a pole entered with zero speed launches left, a vertical one up, so a player on the floor
		// isn't pushed into it
		bool positive = (activeForce > 0.0f);

		float tx = static_cast<float>(x * Tiles::TileSet::DefaultTileSize + Tiles::TileSet::DefaultTileSize / 2);
		float ty = static_cast<float>(y * Tiles::TileSet::DefaultTileSize + Tiles::TileSet::DefaultTileSize / 2);

		if (_levelHandler->IsReforged()) {
			auto* events = _levelHandler->EventMap();
			std::uint8_t* p;
			if (horizontal) {
				if (events->GetEventByPosition(x, (eventPos.Y < ty ? y - 1 : y + 1), &p) == EventType::ModifierHPole) {
					ty = eventPos.Y;
				}
			} else {
				if (events->GetEventByPosition((eventPos.X < tx ? x - 1 : x + 1), y, &p) == EventType::ModifierVPole) {
					tx = eventPos.X;
				}
			}
		}

		MoveInstantly(Vector2f(tx, ty), MoveType::Absolute | MoveType::Force);
		OnUpdateHitbox();

		_speed.X = 0.0f;
		_speed.Y = 0.0f;
		_externalForce.X = 0.0f;
		_externalForce.Y = 0.0f;
		_internalForceY = 0.0f;
		SetState(ActorState::ApplyGravitation, false);
		_renderer.SetRotation(0.0f);
		_isAttachedToPole = true;
		// Remembered now, _isSpring is cleared long before the launch
		_poleEnteredOnSpring = _isSpring;
		if (_inIdleTransition) {
			_inIdleTransition = false;
			CancelTransition();
		}

		_keepRunningTime = 0.0f;
		_pushFramesLeft = 0.0f;
		_fireFramesLeft = 0.0f;
		_copterFramesLeft = 0.0f;

		SetAnimation(_currentAnimation->State & ~(AnimState::Uppercut /*| AnimState::Sidekick*/ | AnimState::Buttstomp));

		AnimState poleAnim = (horizontal ? AnimState::TransitionPoleHSlow : AnimState::TransitionPoleVSlow);
		SetPlayerTransition(poleAnim, false, true, SpecialMoveType::None, [this, horizontal, positive, lastSpeed]() {
			NextPoleStage(horizontal, positive, 2, lastSpeed);
		});

		_controllableTimeout = 80.0f;

		PlayPlayerSfx("Pole"_s, 0.8f, 0.6f);
		return true;
	}

	void Player::NextPoleStage(bool horizontal, bool positive, std::int32_t stagesLeft, float lastSpeed)
	{
		if (_inIdleTransition) {
			_inIdleTransition = false;
			CancelTransition();
		}

		if (stagesLeft > 0) {
			AnimState poleAnim = (horizontal ? AnimState::TransitionPoleH : AnimState::TransitionPoleV);
			SetPlayerTransition(poleAnim, false, true, SpecialMoveType::None, [this, horizontal, positive, stagesLeft, lastSpeed]() {
				NextPoleStage(horizontal, positive, stagesLeft - 1, lastSpeed);
			});

			_controllableTimeout = 80.0f;

			PlayPlayerSfx("Pole"_s, 1.0f, 0.6f);
		} else {
			std::int32_t sign = (positive ? 1 : -1);
			if (horizontal) {
				// To prevent stucking
				for (std::int32_t i = -1; i > -6; i--) {
					if (MoveInstantly(Vector2f(_speed.X, (float)i), MoveType::Relative)) {
						break;
					}
				}

				if (_levelHandler->IsReforged()) {
					_speed.X = 10 * sign + lastSpeed * 0.2f;
					_externalForce.X = 10.0f * sign;
				} else {
					// Measured in the original: entry speed plus a fixed bonus, capped
					_speed.X = std::min(std::abs(lastSpeed) + LegacyHPoleLaunchBonus, LegacyHPoleMaxLaunch) * sign;
					_externalForce.X = 0.0f;
					// Unlike other carries, this one is travelled in full, not held to the cap
					_hPoleCarry = true;
					_thrownCarry = false;
				}
				SetFacingLeft(!positive);

				_keepRunningTime = HPoleKeepRunningTime;
				// A pole's carry blocks the crouch only for its exit pose, unlike a spring's
				_springCarry = false;
				// Nor is it a run-in-place carry
				_revUpCarry = false;

				SetPlayerTransition(AnimState::Dash | AnimState::Jump, true, true, SpecialMoveType::None);
			} else {
				MoveInstantly(Vector2f(0.0f, sign * 16.0f), MoveType::Relative | MoveType::Force);

				// Non-Reforged: stronger vertical launch so spring->pole chains gain ~50% more height
				if (_levelHandler->IsReforged()) {
					_speed.Y = 4.0f * sign + lastSpeed * 1.4f;
					_externalForce.Y = 1.3f * sign;
				} else {
					// Measured in the original: entry speed plus a fixed bonus
					_speed.Y = (LegacyPoleLaunchBonus + std::abs(lastSpeed)) * sign;
					_externalForce.Y = 0.0f;
					// Measured in the original: no direction key works for a while after the launch
					_brakeHoldLeft = LegacyPoleSteerLockTime;
					// Measured in the original: the ascent decays at the released-jump rate even with jump held,
					// except when the pole was entered off a spring
					_jumpReleased = !_poleEnteredOnSpring;
					_riseOwnedByJump = false;
				}
			}

			SetState(ActorState::ApplyGravitation, true);
			_isAttachedToPole = false;
			_wasActivelyPushing = false;

			_controllableTimeout = PoleLaunchControlTimeout;
			_lastPoleTime = 10.0f;
			// The original rolls up into the ball for a while after any pole and can't shoot meanwhile
			if (!_levelHandler->IsReforged()) {
				_tubeBallPoseLeft = TubeBallPoseTime;
			}

			PlayPlayerSfx("HookAttach"_s, 0.8f, 1.2f);
		}
	}

	Player::Modifier Player::GetModifier() const
	{
		return _activeModifier;
	}

	bool Player::IsFlyCheatActive() const
	{
		return _flyCheatActive;
	}

	void Player::SetCopterFlight(float timeLeft, FlightType type)
	{
		if (timeLeft <= 0.0f) {
			_copterFramesLeft = 0.0f;
			_flyCheatActive = false;
			_copterCarried = false;
			_copterLandGraceLeft = 0.0f;
			return;
		}

		_copterFramesLeft = timeLeft;
		_flyCheatActive = (type == FlightType::Cheat);
	}

	void Player::EnableFlyCheat(bool active)
	{
		if (active) {
			_flyCheatActive = true;
		} else {
			SetCopterFlight(0.0f);
		}
	}

	bool Player::SetModifier(Modifier modifier, const std::shared_ptr<ActorBase>& decor)
	{
		if (_activeModifier == modifier) {
			return false;
		}
		// A bird can't use an airboard or a copter, the pickup stays for someone else
		if (IsBird() && modifier != Modifier::None) {
			return false;
		}

		if (_activeModifierDecor != nullptr) {
			_activeModifierDecor->OnDetach(this);
			_activeModifierDecor = nullptr;
		}
		if (modifier != Modifier::None) {
			// A flying player lets go of a vine or a hook
			if (_suspendType == SuspendType::SwingingVine) {
				CancelCarryingObject();
			}
			_suspendType = SuspendType::None;
		}

		switch (modifier) {
			case Modifier::Airboard: {
				_controllable = true;
				EndDamagingMove();
				SetState(ActorState::ApplyGravitation, false);

				_speed.Y = 0.0f;
				_externalForce.Y = 0.0f;
				_internalForceY = 0.0f;

				_activeModifier = Modifier::Airboard;

#if defined(WITH_AUDIO)
			if (_airboardSound == nullptr) {
				_airboardSound = PlaySfx("Airboard"_s, 0.6f, 1.0f);
				if (_airboardSound != nullptr) {
					_airboardSound->SetLooping(true);
				}
			}
#endif

				MoveInstantly(Vector2f(0.0f, -16.0f), MoveType::Relative);
				break;
			}
			case Modifier::Copter: {
				_controllable = true;
				EndDamagingMove();
				SetState(ActorState::ApplyGravitation, false);

				_speed.Y = 0.0f;
				_externalForce.Y = 0.0f;
				_internalForceY = 0.0f;

				_activeModifier = Modifier::Copter;

				// Ten seconds in Reforged, the original flies until a Fly Off area or a death
				SetCopterFlight(_flyCheatActive ? 1e6f
						: (_levelHandler->IsReforged() ? (10.0f * FrameTimer::FramesPerSecond) : LegacyFlyDuration),
					_flyCheatActive ? FlightType::Cheat : FlightType::Normal);

#if defined(WITH_AUDIO)
				if (_copterSound == nullptr) {
					_copterSound = PlaySfx("Copter"_s, 0.6f, 1.5f);
					if (_copterSound != nullptr) {
						_copterSound->SetLooping(true);
					}
				}
#endif
				break;
			}
			case Modifier::LizardCopter: {
				_controllable = true;
				EndDamagingMove();
				SetState(ActorState::ApplyGravitation, false);

				_speed.Y = 0.0f;
				_externalForce.Y = 0.0f;
				_internalForceY = 0.0f;

				_activeModifier = Modifier::LizardCopter;
				// An MP client may not know the copter yet, it flies without it
				_activeModifierDecor = decor;
				if (_activeModifierDecor != nullptr) {
					_activeModifierDecor->OnDetach(this);
				}

				// An MP client gets the time from the server
				auto* copter = runtime_cast<Environment::Copter>(decor.get());
				SetCopterFlight(copter != nullptr ? copter->GetRideTimeLeft() : Environment::Copter::DefaultRideTime, FlightType::Normal);
				break;
			}

			default: {
				SetState(ActorState::CollideWithTileset | ActorState::CollideWithTilesetReduced, true);
				SetCopterFlight(0.0f);
				_activeModifier = Modifier::None;

#if defined(WITH_AUDIO)
				if (_copterSound != nullptr) {
					_copterSound->Stop();
					_copterSound = nullptr;
				}
				if (_airboardSound != nullptr) {
					_airboardSound->Stop();
					_airboardSound = nullptr;
				}
#endif

				SetState(ActorState::CanJump | ActorState::ApplyGravitation, true);

				SetAnimation(AnimState::Fall);
				break;
			}
		}

		return true;
	}

	bool Player::TakeDamage(std::int32_t amount, float pushForce, bool ignoreInvulnerable)
	{
		if (amount <= 0 || _health <= 0 || (!ignoreInvulnerable && GetState(ActorState::IsInvulnerable)) || _levelExiting != LevelExitingState::None) {
			return false;
		}
		// The original refuses every hit during the hover of a buttstomp
		bool legacyHurt = !_levelHandler->IsReforged();
		if (legacyHurt && !ignoreInvulnerable && IsButtstompStarting()) {
			return false;
		}
		// As in the original, a sugar rush refuses a hit, the birdy takes all of it and is lost, then the shield pays for it
		bool absorbedByBird = false;
		if (!ignoreInvulnerable) {
			if (_sugarRushLeft > 0.0f) {
				return false;
			}
			absorbedByBird = (_spawnedBird != nullptr);
			if (!absorbedByBird && _activeShieldTime > 0.0f) {
				DecreaseShieldTime(5.0f * FrameTimer::FramesPerSecond);
				GrantInvulnerability(_levelHandler->GetHurtInvulnerableTime(), InvulnerableType::Blinking);
				PlayPlayerSfx("HurtSoft"_s);
				return false;
			}
		}

		// Cancel active climbing and copter
		if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionLedgeClimb) {
			ForceCancelTransition();
			MoveInstantly(Vector2f(IsFacingLeft() ? 6.0f : -6.0f, 0.0f), MoveType::Relative | MoveType::Force);
		} else if ((_activeModifier == Modifier::LizardCopter || (_activeModifier == Modifier::Copter && !legacyHurt)) && !IsFlyCheatActive()) {
			// The original lets go only of a copter that is ridden, the flying carrot is kept
			SetModifier(Modifier::None);
		} else if (_suspendType == SuspendType::SwingingVine && runtime_cast<Environment::Cheshire>(_carryingObject) != nullptr) {
			CancelCarryingObject();
		}

		if (_spawnedBird != nullptr) {
			_spawnedBird->FlyAway();
			_spawnedBird = nullptr;
		}

		if (!absorbedByBird) {
			DecreaseHealth(amount);
		}

		// Measured in the original: a special move goes on through the hit, only a stomp ends
		bool keepsSpecialMove = (CanBreakSolidObjects() && (_currentSpecialMove == SpecialMoveType::Uppercut || _currentSpecialMove == SpecialMoveType::Sidekick));
		float speedXBeforeHit = _speed.X;
		float speedYBeforeHit = _speed.Y;
		_speed.X = 0.0f;
		_internalForceY = 0.0f;
		_fireFramesLeft = 0.0f;
		// Being hit ends a rev-up launch or wind-up, as running into a wall does
		_keepRunningTime = 0.0f;
		if (_dashGraceLeft > LegacyDashGraceTicks) {
			_dashGraceLeft = 0.0f;
		}
		CancelRevUp();
		if (!IsFlyCheatActive() && !legacyHurt) {
			_copterFramesLeft = 0.0f;
		}
		_pushFramesLeft = 0.0f;
		SetState(ActorState::CanJump, false);
		_isAttachedToPole = false;

		if (_health > 0) {
			_externalForce.X = pushForce;

			if (_inTubeTime > 0.0f && !GetState(ActorState::CollideWithTileset)) {
				// A tube through walls carries the player on, it would fall out into them
				_externalForce.X = 0.0f;
				_speed.X = speedXBeforeHit;
				_speed.Y = speedYBeforeHit;
			} else if (IsBird()) {
				// Measured in the original: the bird is kept and thrown back and up, losing a few feathers
				float direction = (pushForce != 0.0f ? (pushForce < 0.0f ? -1.0f : 1.0f) : (IsFacingLeft() ? 1.0f : -1.0f));
				float maxSpeed = GetBirdMaxSpeed();
				_externalForce.X = 0.0f;
				_speed.X = std::min(BirdHurtKick, maxSpeed) * direction;
				_speed.Y = std::max(_speed.Y - BirdHurtKick, -maxSpeed);
				_birdAccelX = 0.0f;
				CreateSpriteDebris(BirdFeathers, 8, 0.05f);
			} else if (legacyHurt || (!_inWater && _activeModifier == Modifier::None)) {
				if (legacyHurt) {
					// Away from where the player faces, whatever hit it; a rising player keeps its rise
					float facing = (IsFacingLeft() ? -1.0f : 1.0f);
					_externalForce.X = 0.0f;
					_speed.X = (std::abs(speedXBeforeHit) <= LegacyHurtKnockBase
						? -facing * LegacyHurtKnockSpeed
						: -facing * LegacyHurtKnockBase - speedXBeforeHit * 0.5f);
					if (_speed.Y >= 0.0f && !keepsSpecialMove) {
						_speed.Y = -LegacyHurtHopSpeed;
					}
					// The hop slows like a rise with Jump held, whatever the key did before
					_jumpReleased = false;
					_riseFromFloatUp = false;
				} else {
					_speed.Y = (keepsSpecialMove ? speedYBeforeHit : -6.5f);
				}

				SetState(ActorState::CollideWithTileset | ActorState::CollideWithSolidObjects, true);
				if (!_inWater && _activeModifier == Modifier::None && !keepsSpecialMove) {
					CancelSpecialMoveWindUp();
					SetState(ActorState::ApplyGravitation, true);
					SetAnimation(AnimState::Idle);
				}
			}

			float invulnerableTime = _levelHandler->GetHurtInvulnerableTime();
			if (keepsSpecialMove) {
				if (!legacyHurt || _currentSpecialMove == SpecialMoveType::Sidekick) {
					_externalForce.X = 0.0f;
					_speed.X = speedXBeforeHit;
				}
			} else if (SetPlayerTransition(AnimState::Hurt, false, true, SpecialMoveType::None, [this, legacyHurt, invulnerableTime]() {
				// A tube through walls gives the control back itself, the player would leave its path
				if (_inTubeTime <= 0.0f || GetState(ActorState::CollideWithTileset)) {
					_controllable = true;
				}
				// The original starts the blinking protection only once the hurt pose is over
				if (legacyHurt && _invulnerableTime > invulnerableTime && GetInvulnerableType() == InvulnerableType::Blinking) {
					SetInvulnerability(invulnerableTime, InvulnerableType::Blinking);
				}
			}) && legacyHurt && (_playerType == PlayerType::Jazz || _playerType == PlayerType::Spaz || _playerType == PlayerType::Lori)) {
				_renderer.AnimDuration = (_playerType == PlayerType::Jazz ? LegacyJazzHurtPoseTime : LegacySpazHurtPoseTime) / FrameTimer::FramesPerSecond;
			}

			GrantInvulnerability(legacyHurt ? LegacyHurtPoseTime + invulnerableTime : invulnerableTime, InvulnerableType::Blinking);
			PlayPlayerSfx("Hurt"_s);
			_levelHandler->PlayerExecuteRumble(this, "Hurt"_s);
		} else {
			_externalForce.X = 0.0f;
			_speed.Y = 0.0f;

			PlayPlayerSfx("Die"_s, 1.3f);
		}

		return true;
	}

	bool Player::Freeze(float timeLeft)
	{
		if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionDeath) {
			// Don't allow freezing during death transition
			return false;
		}

		if (timeLeft > 0.0f) {
			EndDamagingMove();
			_renderer.AnimPaused = true;
			_controllable = false;
			_controllableTimeout = timeLeft;
			_frozenTimeLeft = timeLeft;
		} else if (_frozenTimeLeft > 0.0f) {
			_controllable = true;
			_controllableTimeout = 0.0f;
			ThawOnNextUpdate();
		}

		return true;
	}

	void Player::SetInvulnerability(float timeLeft, InvulnerableType type)
	{
		_isStartProtected = false;
		if (timeLeft <= 0.0f) {
			if (_invulnerableTime > 0.0f) {
				SetState(ActorState::IsInvulnerable, false);
				_invulnerableTime = 0.0f;
				_shieldSpawnTime = ShieldDisabled;
				_renderer.SetDrawEnabled(true);
			}
			return;
		}

		if (type == InvulnerableType::Shielded) {
			if (_invulnerableTime > 0.0f) {
				// If the player is already blinking, show it now
				_renderer.SetDrawEnabled(true);
			}
			if (_shieldSpawnTime <= ShieldDisabled) {
				_shieldSpawnTime = 1.0f;
			}
		} else {
			_invulnerableBlinkTime = (type == InvulnerableType::Transient ? -1.0f : 0.0f);
			_shieldSpawnTime = ShieldDisabled;
		}

		SetState(ActorState::IsInvulnerable, true);
		_invulnerableTime = timeLeft;
	}

	Player::InvulnerableType Player::GetInvulnerableType() const
	{
		if (_shieldSpawnTime > ShieldDisabled) {
			return InvulnerableType::Shielded;
		}
		// Transient has no visual effect
		return (_invulnerableBlinkTime >= 0.0f ? InvulnerableType::Blinking : InvulnerableType::Transient);
	}

	void Player::GrantInvulnerability(float timeLeft, InvulnerableType type)
	{
		if (timeLeft <= 0.0f) {
			// Not a revocation, clearing is SetInvulnerability()'s job
			return;
		}

		if (_invulnerableTime > 0.0f) {
			// Never shorten a running invulnerability or weaken its effect, each checked separately
			if (GetInvulnerableStrength(GetInvulnerableType()) > GetInvulnerableStrength(type)) {
				type = GetInvulnerableType();
			}
			if (timeLeft < _invulnerableTime) {
				timeLeft = _invulnerableTime;
			}
		}

		// Through the virtual, so the server replicates the resolved values
		SetInvulnerability(timeLeft, type);
	}

	void Player::CancelSpecialMoveWindUp()
	{
		if (_currentTransition != nullptr && _currentTransition->State == AnimState::TransitionUppercutA) {
			// Any other animation would run the callback, which starts the move and turns off the gravity
			ForceCancelTransition();
		}
	}

	void Player::EndDamagingMove()
	{
		if (_currentSpecialMove == SpecialMoveType::None) {
			return;
		}

		CancelSpecialMoveWindUp();
		SetState(ActorState::ApplyGravitation, true);
		SetAnimation(_currentAnimation->State & ~(AnimState::Uppercut | AnimState::Buttstomp));

		if (_currentSpecialMove == SpecialMoveType::Uppercut) {
			if (_suspendType == SuspendType::None) {
				SetTransition(AnimState::TransitionUppercutEnd, false);
			}
			_controllable = true;
			// A move cut short must not carry the weightless gravity into the fall
			_uppercutTimeLeft = 0.0f;

			if (_externalForce.Y < 0.0f) {
				_externalForce.Y = 0.0f;
			}
		} else if (_currentSpecialMove == SpecialMoveType::Sidekick) {
			CancelTransition();
			_controllable = true;
			_controllableTimeout = 10;

			// The end speed is decided in CheckEndOfSpecialMoves(), only drop the remaining distance
			_sidekickDistanceLeft = 0.0f;
			_sidekickTime = 0.0f;
		}

		_currentSpecialMove = SpecialMoveType::None;
	}

	std::int32_t Player::GetScore() const
	{
		return _score;
	}

	void Player::AddScore(std::int32_t amount)
	{
		_score = std::min<std::int32_t>(std::max<std::int32_t>(_score + amount, 0), 999999999);
	}

	bool Player::AddHealth(std::int32_t amount)
	{
		const std::int32_t HealthLimit = GetHealthLimit();

		if (_health >= HealthLimit) {
			return false;
		}

		if (amount < 0) {
			_health = HealthLimit;
			PlayPlayerSfx("PickupMaxCarrot"_s);
		} else {
			_health = std::min(_health + amount, HealthLimit);
			if (_maxHealth < _health) {
				_maxHealth = _health;
			}
			PlayPlayerSfx("PickupFood"_s);
		}

		return true;
	}

	std::int32_t Player::GetHealthLimit() const
	{
		// A level script may raise the maximum health above 5
		return std::max<std::int32_t>(_maxHealth, 5);
	}

	std::int32_t Player::GetLives() const
	{
		return _lives;
	}

	std::int32_t Player::GetShownLives() const
	{
		return (_lives == PlayerCarryOver::InfiniteLives || _levelHandler->IsReforged() ? _lives : _lives - 1);
	}

	bool Player::AddLives(std::int32_t count)
	{
		constexpr std::int32_t ShownLivesLimit = 99;

		std::int32_t shownLives = GetShownLives();
		if (shownLives >= ShownLivesLimit) {
			return false;
		}

		_lives += std::min(count, ShownLivesLimit - shownLives);
		PlayPlayerSfx("PickupOneUp"_s);
		return true;
	}

	std::int32_t Player::GetCoins() const
	{
		return _inventory.Coins;
	}

	void Player::AddCoins(std::int32_t count)
	{
		std::int32_t prevCoins = _inventory.Coins;
		_inventory.Coins += count;
		_levelHandler->HandlePlayerCoins(this, prevCoins, _inventory.Coins);
		PlayPlayerSfx("PickupCoin"_s);
	}

	void Player::AddCoinsInternal(std::int32_t count)
	{
		_inventory.Coins += count;
	}

	std::int32_t Player::GetGems(std::uint8_t gemType) const
	{
		if (gemType >= arraySize(_inventory.Gems)) {
			return 0;
		}

		return _inventory.Gems[gemType];
	}

	void Player::AddGems(std::uint8_t gemType, std::int32_t count)
	{
		if (gemType >= arraySize(_inventory.Gems)) {
			return;
		}

		std::int32_t prevGems = _inventory.Gems[gemType];
		_inventory.Gems[gemType] += count;
		_levelHandler->HandlePlayerGems(this, gemType, prevGems, _inventory.Gems[gemType]);

		float pitch = 1.0f - fabs(2.0f * fmod(_gemsPitch * 0.05f, 1.0f) - 1.0f);
		PlayPlayerSfx("PickupGem"_s, 1.0f, std::min(0.7f + pitch * 0.6f, 1.3f));
		_gemsTimer = 120.0f;
		// The pitch above repeats every 20 gems
		_gemsPitch = (_gemsPitch + 1) % 20;
	}

	std::int32_t Player::GetConsumedFood() const
	{
		return _inventory.FoodEaten;
	}

	void Player::ConsumeFood(bool isDrinkable)
	{
		PlayPlayerSfx(isDrinkable ? "PickupDrink"_s : "PickupFood"_s);

		// The original keeps counting, every hundredth piece starts a rush where it's allowed (level scripts wait for 100), but not in a boss fight
		_inventory.FoodEaten++;
		if ((_inventory.FoodEaten % 100) == 0 && _levelHandler->CanActivateSugarRush() && !_levelHandler->IsBossActive()) {
			ActivateSugarRush(SugarRushDuration);
		}
	}

	void Player::ActivateSugarRush(float duration)
	{
		if (_sugarRushLeft > 0.0f) {
			_sugarRushLeft = std::max(duration, 1.0f);
			return;
		}
		if (duration <= 0.0f) {
			return;
		}
		_sugarRushLeft = duration;
		_renderer.Initialize(ActorRendererType::PartialWhiteMask);
		_weaponWheelState = WeaponWheelState::Hidden;
		_levelHandler->HandleActivateSugarRush(this);
	}

	void Player::DeactivateSugarRush()
	{
		if (_sugarRushLeft <= 0.0f) {
			return;
		}

		_sugarRushLeft = 0.0f;

		// Only revert the renderer if sugar rush set it
		if (_renderer.GetRendererType() == ActorRendererType::PartialWhiteMask) {
			_renderer.Initialize(ActorRendererType::Default);
		}
	}

	bool Player::AddAmmo(WeaponType weaponType, std::int16_t count)
	{
		if (weaponType >= WeaponType::Count) {
			return false;
		}
		const WeaponDefinition& definition = _levelHandler->GetWeaponDefinition(weaponType);
		std::uint16_t& ammo = _inventory.WeaponAmmo[(std::int32_t)weaponType];
		std::uint16_t limit = GetAmmoLimit(definition.Options);
		if (!definition.Options.Allowed || ammo == UINT16_MAX || ammo >= limit) {
			return false;
		}

		bool switchTo = (ammo == 0);

		ammo = std::uint16_t(std::clamp<std::int32_t>(std::int32_t(ammo) + count * 256, 0, limit));

		if (switchTo) {
			// A shield with the blaster in hand keeps the blaster
			if (_activeShield == ShieldType::None || _currentWeapon != WeaponType::Blaster) {
				SetCurrentWeapon(weaponType, SetCurrentWeaponReason::AddAmmo);
			}

			String customPath = (definition.Kind == WeaponKind::Custom ? _levelHandler->GetWeapons().GetSpriteMetadataPath(definition.GetCustom().Shot.Sprite) : String());
			if (!customPath.empty()) {
				PreloadMetadataAsync(customPath);
			} else switch (_currentWeapon) {
				case WeaponType::Blaster: PreloadMetadataAsync("Weapon/Blaster"_s); break;
				case WeaponType::Bouncer: PreloadMetadataAsync("Weapon/Bouncer"_s); break;
				case WeaponType::Freezer: PreloadMetadataAsync("Weapon/Freezer"_s); break;
				case WeaponType::Seeker: PreloadMetadataAsync("Weapon/Seeker"_s); break;
				case WeaponType::RF: PreloadMetadataAsync("Weapon/RF"_s); break;
				case WeaponType::Toaster: PreloadMetadataAsync("Weapon/Toaster"_s); break;
				case WeaponType::TNT: PreloadMetadataAsync("Weapon/TNT"_s); break;
				case WeaponType::Pepper: PreloadMetadataAsync("Weapon/Pepper"_s); break;
				case WeaponType::Electro: PreloadMetadataAsync("Weapon/Electro"_s); break;
				case WeaponType::Thunderbolt: PreloadMetadataAsync("Weapon/Thunderbolt"_s); break;
			}
		}

		PlayPlayerSfx("PickupAmmo"_s);
		return true;
	}

	void Player::AddWeaponUpgrade(WeaponType weaponType, std::uint8_t upgrade)
	{
		if (weaponType >= WeaponType::Count) {
			return;
		}
		const WeaponOptions& options = _levelHandler->GetWeaponDefinition(weaponType).Options;
		if (!options.Allowed || !options.AllowedPowerup) {
			upgrade &= ~0x01;
			if (upgrade == 0) {
				return;
			}
		}

		bool shouldSwitchToWeapon = (_inventory.WeaponUpgrades[(std::int32_t)weaponType] == 0);

		_inventory.WeaponUpgrades[(std::int32_t)weaponType] |= upgrade;

		if (shouldSwitchToWeapon) {
			SetCurrentWeapon(weaponType, SetCurrentWeaponReason::AddUpgrade);
		}
	}

	bool Player::AddFastFire(std::int32_t count)
	{
		// Ten pickups reach the original's floor of 6 ticks
		const std::int32_t FastFireLimit = 10;

		std::int32_t current = (_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] >> 1);
		if (current >= FastFireLimit) {
			return false;
		}

		current = std::min(current + count, FastFireLimit);

		_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] = (std::uint8_t)((_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] & 0x1) | (current << 1));

		PlayPlayerSfx("PickupAmmo"_s);

		return true;
	}

	bool Player::MorphTo(PlayerType type)
	{
		if (_playerType == type) {
			return false;
		}

		// Nothing changes unless the new character's sprites are available
		Metadata* metadata = RequestMorphMetadata(type);
		if (metadata == nullptr) {
			return false;
		}

		PlayerType playerTypePrevious = _playerType;
		// Birds have no transformation, they use the puff of smoke
		bool isBirdMorph = (type == PlayerType::Bird || type == PlayerType::Bird2 ||
			playerTypePrevious == PlayerType::Bird || playerTypePrevious == PlayerType::Bird2);

		// End the stopping chain first, its callback would otherwise see the cleared animation below
		ApplyStopAnimation(false);

		ApplyMorphType(type, metadata);
		// The recolor scheme is per character
		RefreshColorPalette();

		// Refresh animation state, the new metadata has at least the idle pose
		if ((_currentSpecialMove == SpecialMoveType::None) ||
			(_currentSpecialMove == SpecialMoveType::Buttstomp && (type == PlayerType::Jazz || type == PlayerType::Spaz || type == PlayerType::Lori))) {
			AnimState prevAnim = (_currentAnimation != nullptr ? _currentAnimation->State : AnimState::Idle);
			_currentAnimation = nullptr;
			if (!SetAnimation(prevAnim)) {
				SetAnimation(AnimState::Idle);
			}
		} else {
			_currentAnimation = nullptr;
			if (!SetAnimation(AnimState::Fall)) {
				SetAnimation(AnimState::Idle);
			}

			// The move's transitions end with it when morphing into or out of a bird
			if (isBirdMorph) {
				ForceCancelTransition();
			}

			SetState(ActorState::ApplyGravitation, true);
			_controllable = true;

			if (_currentSpecialMove == SpecialMoveType::Uppercut && _externalForce.Y < 0.0f) {
				_externalForce.Y = 0.0f;
			}

			_currentSpecialMove = SpecialMoveType::None;
		}

		ApplyBirdMorph(playerTypePrevious);

		// Set transition
		if (type == PlayerType::Frog && !isBirdMorph) {
			PlayPlayerSfx("Transform");

			_controllable = false;
			_controllableTimeout = 120.0f;

			switch (playerTypePrevious) {
				case PlayerType::Jazz:
					SetTransition(TransformFrogFromJazz, false, [this]() {
						_controllable = true;
						_controllableTimeout = 0.0f;
					});
					break;
				case PlayerType::Spaz:
					SetTransition(TransformFrogFromSpaz, false, [this]() {
						_controllable = true;
						_controllableTimeout = 0.0f;
					});
					break;
				case PlayerType::Lori:
					SetTransition(TransformFrogFromLori, false, [this]() {
						_controllable = true;
						_controllableTimeout = 0.0f;
					});
					break;
			}
		} else if (playerTypePrevious == PlayerType::Frog && _holdTimeLeft > 0.0f && !isBirdMorph) {
			// Measured in the original: Eva lets the player go before it ends, the rest plays only until the player moves
			constexpr float KissedTransformTicks = 160.0f;
			SetTransition(AnimState::TransitionFromFrog, true);
			SetAnimationTicks(KissedTransformTicks);
		} else if (playerTypePrevious == PlayerType::Frog && !isBirdMorph) {
			_controllable = false;
			_controllableTimeout = 120.0f;

			SetTransition(AnimState::TransitionFromFrog, false, [this]() {
				_controllable = true;
				_controllableTimeout = 0.0f;
			});
		} else {
			if (isBirdMorph) {
				// Drop a cosmetic shooting transition, ones like hurt or warp play out
				if (ShouldCancelTransitionOnFire()) {
					ForceCancelTransition();
				}
			}

			Explosion::Create(_levelHandler, Vector3i((std::int32_t)(_pos.X - 12.0f), (std::int32_t)(_pos.Y - 6.0f), _renderer.GetLayer() + 4), Explosion::Type::SmokeBrown);
			Explosion::Create(_levelHandler, Vector3i((std::int32_t)(_pos.X - 8.0f), (std::int32_t)(_pos.Y + 28.0f), _renderer.GetLayer() + 4), Explosion::Type::SmokeBrown);
			Explosion::Create(_levelHandler, Vector3i((std::int32_t)(_pos.X + 12.0f), (std::int32_t)(_pos.Y + 10.0f), _renderer.GetLayer() + 4), Explosion::Type::SmokeBrown);

			Explosion::Create(_levelHandler, Vector3i((std::int32_t)_pos.X, (std::int32_t)(_pos.Y + 12.0f), _renderer.GetLayer() + 6), Explosion::Type::SmokeBrown);
		}

		return true;
	}

	bool Player::MorphToInstantly(PlayerType type)
	{
		if (_playerType == type) {
			return false;
		}

		// Same as in MorphTo(), nothing changes unless the new character can be shown
		Metadata* metadata = RequestMorphMetadata(type);
		if (metadata == nullptr) {
			return false;
		}

		PlayerType playerTypePrevious = _playerType;

		ApplyStopAnimation(false);

		ApplyMorphType(type, metadata);
		RefreshColorPalette();

		// Refresh animation state, special moves of the previous type cannot continue
		AnimState prevState = (_currentAnimation != nullptr ? _currentAnimation->State : AnimState::Idle);
		_currentSpecialMove = SpecialMoveType::None;
		_currentAnimation = nullptr;
		if (!SetAnimation(prevState)) {
			SetAnimation(AnimState::Idle);
		}

		ApplyBirdMorph(playerTypePrevious);

		return true;
	}

	void Player::MorphRevert()
	{
		MorphTo(IsTemporaryForm(_playerType) ? _playerTypeBeforeMorph : _playerTypeOriginal);
	}

	bool Player::CanMorphTo(PlayerType type)
	{
		return (_playerType == type || RequestMorphMetadata(type) != nullptr);
	}

	Metadata* Player::RequestMorphMetadata(PlayerType type)
	{
		// The fur color depends on the type, resolve it for the new one
		PlayerType playerTypePrevious = _playerType;
		_playerType = type;
		// Indexed only when recolored (must match the renderer's current palette state)
		bool useIndexed = (GetEffectiveFurColor() != 0);
		_playerType = playerTypePrevious;

		Metadata* metadata = ContentResolver::Get().RequestMetadata(GetCharacterTraits(type).Metadata, useIndexed);
		if (metadata == nullptr || metadata->FindAnimation(AnimState::Idle) == nullptr) {
			LOGW("Cannot morph to player type {}, its sprites are not available", (std::int32_t)type);
			return nullptr;
		}
		return metadata;
	}

	void Player::ApplyMorphType(PlayerType type, Metadata* metadata)
	{
		// Remember the character the first temporary form was taken from
		if (!IsTemporaryForm(type)) {
			_playerTypeBeforeMorph = type;
		} else if (!IsTemporaryForm(_playerType)) {
			_playerTypeBeforeMorph = _playerType;
		}

		_playerType = type;
		_metadata = metadata;
		RefreshCharacterProfile();
	}

	void Player::ApplyBirdMorph(PlayerType playerTypePrevious)
	{
		// One bird into the other keeps the flight, only the attack differs
		bool wasBird = (playerTypePrevious == PlayerType::Bird || playerTypePrevious == PlayerType::Bird2);
		_birdCharging = false;
		_birdChargeDirY = 0;

		if (IsBird() && !wasBird) {
			// End modifiers, vines and water, gravity is removed every frame in OnUpdatePhysics()
			if (_activeModifier != Modifier::None) {
				SetModifier(Modifier::None);
			}
			if (_suspendType == SuspendType::SwingingVine) {
				CancelCarryingObject();
			}
			_suspendType = SuspendType::None;
			_inWater = false;
			_renderer.SetRotation(0.0f);
			_isFreefall = false;
			_keepRunningTime = 0.0f;
			_externalForce.Y = 0.0f;
			_internalForceY = 0.0f;
			CancelRevUp();
			ResetLegacyMovementState();

			_birdAccelX = 0.0f;
			_birdIdleTime = 0.0f;
			_birdPerched = false;
			_birdPose = 0;
			// A bird made on the floor stands where the rabbit did, as in the original
			_birdStanding = true;
			OnUpdateHitbox();
			AABBf below = AABBInner;
			below.T = below.B;
			below.B += CollisionCheckStep;
			TileCollisionParams params = { TileDestructType::None, true };
			if (_levelHandler->IsPositionEmpty(this, below, params)) {
				_birdStanding = false;
				OnUpdateHitbox();
			}
		} else if (!IsBird() && wasBird) {
			_birdAccelX = 0.0f;
			_birdIdleTime = 0.0f;
			_birdPerched = false;
			_birdStanding = false;
			_birdPose = 0;

			// The character's hitbox is taller, lift it out of the floor
			OnUpdateHitbox();
			TileCollisionParams params = { TileDestructType::None, true };
			if (!_levelHandler->IsPositionEmpty(this, AABBInner, params)) {
				for (std::int32_t lift = 1; lift <= 8; lift++) {
					if (MoveInstantly(Vector2f(0.0f, -float(lift)), MoveType::Relative, params)) {
						break;
					}
				}
			}

			// Gravity comes back, unless a tube still carries the player
			if (_inTubeTime <= 0.0f) {
				SetState(ActorState::ApplyGravitation, true);
			}
		}
	}

	bool Player::SetDizzy(float timeLeft)
	{
		bool wasNotDizzy = (_dizzyTime <= 0.0f);
		_dizzyTime = timeLeft;
		return wasNotDizzy;
	}

	bool Player::ApplyBlastPush(Vector2f blastPos, float reach)
	{
		Vector2f delta = _pos + Vector2f(LegacyOriginOffsetX, LegacyOriginOffsetY) - blastPos;
		if (_health <= 0 || _playerType == PlayerType::Spectate || delta.SqrLength() >= reach * reach) {
			return false;
		}

		// Of the rockets that blow up in the same tick, the lowest one throws, as measured in the original
		float speedY = std::clamp(delta.Y * 0.5f, -BlastPushMaxSpeedY, BlastPushMaxSpeedY) * LegacyFrameRateScale;
		std::int32_t tick = (std::int32_t)(_levelHandler->GetElapsedFrames() * LegacyFrameRateScale);
		if (_blastTick == tick && speedY > _speed.Y) {
			return false;
		}
		_blastTick = tick;

		_speed.X = std::clamp(delta.X * 0.5f, -BlastPushMaxSpeedX, BlastPushMaxSpeedX) * LegacyFrameRateScale;
		_speed.Y = speedY;
		if (speedY < 0.0f && GetState(ActorState::CanJump)) {
			// It rises at once, the ground would hold it for a frame, and the first tick slows it less than the others
			_speed.Y -= BlastPushGroundRise * LegacyFrameRateScale;
			SetState(ActorState::CanJump, false);
		}
		HoldBlastSpeed(BlastPushHoldTime);
		return true;
	}

	void Player::HoldBlastSpeed(float timeLeft)
	{
		_rfBlastLeft = timeLeft;
		OnThrown();
	}

	void Player::ThrowAway(Vector2f speed, float controlLossTime)
	{
		_speed = speed;
		_externalForce = Vector2f::Zero;
		if (_levelHandler->IsReforged() || IsBird()) {
			_controllable = false;
			_controllableTimeout = controlLossTime;
		} else {
			// Measured in the original: carried in full like off a horizontal pole, the keys only turn the player
			_keepRunningTime = controlLossTime;
			_rfBlastLeft = 0.0f;
			_hPoleCarry = true;
			_thrownCarry = true;
			_springCarry = false;
			_revUpCarry = false;
			OnThrown();
		}

		_levelHandler->HandlePlayerPushed(this, controlLossTime);
	}

	void Player::OnThrown()
	{
		// The rise decays at the released rate even with jump held
		_internalForceY = 0.0f;
		_jumpReleased = true;
		_riseOwnedByJump = false;
		_riseFromFloatUp = false;
		_isSpring = false;
	}

	bool Player::IsBlinking() const
	{
		return (_invulnerableTime > 0.0f && GetInvulnerableType() == InvulnerableType::Blinking);
	}

	std::int32_t Player::GetNextToasterStrength()
	{
		_toasterStrength ^= 3;
		return _toasterStrength;
	}

	bool Player::SetShield(ShieldType shieldType, float time)
	{
		bool shouldSwitchToBlaster = (shieldType != ShieldType::None && _activeShield == ShieldType::None);

		_activeShield = shieldType;
		_activeShieldTime = (shieldType != ShieldType::None ? time : 0.0f);

		if (shouldSwitchToBlaster) {
			SetCurrentWeapon(WeaponType::Blaster, SetCurrentWeaponReason::Shield);
		}

		return true;
	}

	bool Player::IncreaseShieldTime(float time)
	{
		if (_activeShieldTime <= 0.0f) {
			return false;
		}

		_activeShieldTime += time;
		PlayPlayerSfx("PickupGem"_s);
		return true;
	}

	void Player::DecreaseShieldTime(float time)
	{
		if (_activeShieldTime > 0.0f) {
			// The original always charges the hit, and a shield with less left is gone
			_activeShieldTime -= time;
			if (_activeShieldTime <= 0.0f) {
				_activeShieldTime = 0.0f;
				_activeShield = ShieldType::None;
			}
		}
	}

	bool Player::SpawnBird(std::uint8_t type, Vector2f pos)
	{
		if (_spawnedBird != nullptr) {
			return false;
		}

		_spawnedBird = std::make_shared<Environment::Bird>();
		std::uint8_t birdParams[2] = { type, (std::uint8_t)_playerIndex };
		_spawnedBird->OnActivated(ActorActivationDetails(
			_levelHandler,
			Vector3i((std::int32_t)pos.X, (std::int32_t)pos.Y, _renderer.GetLayer() + 80),
			birdParams
		));
		_levelHandler->AddActor(_spawnedBird);
		return true;
	}

	bool Player::RestoreBird(const std::shared_ptr<Environment::Bird>& bird)
	{
		// After a return from a special level only the bird the player came back with counts
		if (_levelExitSuppressed || (_spawnedBird != nullptr && _spawnedBird != bird)) {
			return false;
		}

		_spawnedBird = bird;
		return true;
	}

	bool Player::HoldAt(Vector2f pos, float time)
	{
		if (!_controllable || time <= 0.0f || _health <= 0 || _levelExiting != LevelExitingState::None) {
			return false;
		}

		// A transition may give the controls back when it ends, so it has to end before they're taken
		ApplyStopAnimation(false);
		_currentTransitionCancellable = true;
		CancelTransition();
		ResetLegacyMovementState();
		_keepRunningTime = 0.0f;

		_holdPos = pos;
		_holdTimeLeft = time;
		UpdateHold(0.0f);

		SetAnimation(AnimState::Idle);
		return true;
	}

	void Player::UpdateHold(float timeMult)
	{
		if (_holdTimeLeft <= 0.0f) {
			return;
		}
		if (_health <= 0 || _levelExiting != LevelExitingState::None) {
			_holdTimeLeft = 0.0f;
			return;
		}

		_speed = Vector2f::Zero;
		_externalForce = Vector2f::Zero;
		_internalForceY = 0.0f;
		// Nothing else gives the controls back meanwhile
		_controllable = false;
		_controllableTimeout = 0.0f;
		SetState(ActorState::CanJump, true);
		MoveInstantly(_holdPos, MoveType::Absolute | MoveType::Force);

		_holdTimeLeft -= timeMult;
		if (_holdTimeLeft <= 0.0f) {
			_holdTimeLeft = 0.0f;
			_controllable = true;

			// The place can be a few pixels in the ground
			constexpr std::int32_t MaxStepsOut = 32;
			TileCollisionParams params = { TileDestructType::None, true };
			OnUpdateHitbox();
			for (std::int32_t i = 0; i < MaxStepsOut && !_levelHandler->IsPositionEmpty(this, AABBInner, params); i++) {
				MoveInstantly(Vector2f(0.0f, IsGravityFlipped() ? 0.5f : -0.5f), MoveType::Relative | MoveType::Force);
			}
		}
	}

	void Player::EndHold()
	{
		if (_holdTimeLeft > 0.0f) {
			_holdTimeLeft = 0.0f;
			_controllable = true;
		}
	}

	void Player::SetCheckpoint(Vector2f pos, float ambientLight)
	{
		_checkpointPos = Vector2f(pos.X, pos.Y - 20.0f);
		_checkpointLight = ambientLight;
		// Frog and Bird are only temporary forms
		_checkpointPlayerType = GetPlayerTypeBeforeMorph();
		
		_inventoryCheckpoint = _inventory;
	}

	void Player::CancelCarryingObject(ActorBase* expectedActor)
	{
		if (expectedActor != nullptr && _carryingObject != expectedActor) {
			return;
		}

		_carryingObject = nullptr;

		if (_suspendType == SuspendType::SwingingVine) {
			_suspendType = SuspendType::None;
			SetState(ActorState::ApplyGravitation, true);
			_renderer.SetRotation(0.0f);
		}
	}

	void Player::UpdateCarryingObject(ActorBase* actor, SuspendType suspendType)
	{
		DEATH_DEBUG_ASSERT(actor != nullptr);

		if (_carryingObject != nullptr && _carryingObject != actor) {
			return;
		}
		// A bird flies past a swinging vine like any other vine, a player with a modifier couldn't let it go
		if (suspendType == SuspendType::SwingingVine && (IsBird() || _activeModifier != Modifier::None)) {
			return;
		}

		_carryingObject = actor;

		ResetAirJumps();

		if (suspendType == SuspendType::SwingingVine) {
			_suspendType = suspendType;
			SetState(ActorState::ApplyGravitation, false);
		} else if (_suspendType == SuspendType::SwingingVine) {
			_suspendType = SuspendType::None;
			SetState(ActorState::ApplyGravitation, true);
			_renderer.SetRotation(0.0f);
		}
	}

	bool Player::ApplyPlayerBump(Player& other, bool stackingEnabled)
	{
		if (!_levelHandler->IsReforged()) {
			// The original throws both players up and apart at the sum of their speeds, this one moves out of the other
			float dx = other._pos.X - _pos.X;
			float dy = other._pos.Y - _pos.Y;
			if (_isSpring || _invulnerableTime > 0.0f || other._invulnerableTime > 0.0f ||
				std::abs(dx) >= LegacyPlayerBumpDistanceX || std::abs(dy) >= LegacyPlayerBumpDistanceY || std::abs(dx) <= std::abs(dy)) {
				return false;
			}
			float side = (dx < 0.0f ? 1.0f : -1.0f);
			float bumpSpeed = std::abs(_speed.X) + std::abs(other._speed.X);
			MoveInstantly(Vector2f(dx + side * LegacyPlayerBumpDistanceX, 0.0f), MoveType::Relative);
			_speed = Vector2f(side * bumpSpeed, -bumpSpeed);
			other._speed = Vector2f(-side * bumpSpeed, -bumpSpeed);
			for (Player* player : { this, &other }) {
				player->_keepRunningTime = 0.0f;
				if (bumpSpeed > 0.0f) {
					player->SetState(ActorState::CanJump, false);
				}
			}
			return true;
		}

		// Resolve along the axis of least penetration
		const AABBf& a = AABBInner;
		const AABBf& b = other.AABBInner;
		float overlapX = std::min(a.R, b.R) - std::max(a.L, b.L);
		float overlapY = std::min(a.B, b.B) - std::max(a.T, b.T);
		if (overlapX <= 0.0f || overlapY <= 0.0f) {
			// Boxes don't overlap (per-pixel collision reported the hit)
			return false;
		}

		if (overlapY <= overlapX && stackingEnabled) {
			// One player is standing on the other, UpdatePlayerStacking() handles it
			return false;
		}

		// Equal-mass elastic bump, applied only while approaching so it can't compound across frames
		Vector2f normal;
		float penetration;
		if (overlapX < overlapY) {
			normal = Vector2f(_pos.X < other._pos.X ? -1.0f : 1.0f, 0.0f);
			penetration = overlapX;
		} else {
			normal = Vector2f(0.0f, _pos.Y < other._pos.Y ? -1.0f : 1.0f);
			penetration = overlapY;
		}

		float push = std::min(penetration * 0.5f, PlayerBumpMaxSeparationPerFrame);
		MoveInstantly(Vector2f(normal.X * push, normal.Y * push), MoveType::Relative);
		other.MoveInstantly(Vector2f(-normal.X * push, -normal.Y * push), MoveType::Relative);

		Vector2f relativeSpeed = _speed - other._speed;
		float approachSpeed = relativeSpeed.X * normal.X + relativeSpeed.Y * normal.Y;
		if (approachSpeed < 0.0f) {
			float impulse = std::max(-(1.0f + PlayerBumpRestitution) * approachSpeed * 0.5f, PlayerBumpMinSeparationSpeed);
			_speed += normal * impulse;
			other._speed += normal * (-impulse);
		}
		return true;
	}

	void Player::UpdatePlayerStacking(float timeMult, bool snap)
	{
		// A bird flies over another player instead of perching on its head
		ActorBase* ground = (!IsBird() ? _levelHandler->FindPlayerToStandOn(this, timeMult) : nullptr);
		if (ground != nullptr && !_levelHandler->IsReforged() && _currentSpecialMove == SpecialMoveType::Buttstomp &&
			_speed.Y > LegacyAttackFallSpeed) {
			// A buttstomp bounces off a player like off an enemy
			BounceOffBrokenObject(false);
			ground = nullptr;
		}
		if (ground != nullptr) {
			if (snap) {
				// Rest on the other player's head, computed from our own hitbox since a RemoteActor's box is taller
				float groundHead = ground->GetPos().Y + (AABBInner.T - _pos.Y);
				float delta = groundHead - AABBInner.B + PlayerStackSinkDepth;
				if (delta != 0.0f) {
					MoveInstantly(Vector2f(0.0f, delta), MoveType::Relative);
				}
			}
			// Carrying lets us jump off and rest on top instead of falling through
			UpdateCarryingObject(ground);
			_stackCarrying = true;
		} else if (_stackCarrying) {
			// No longer standing on a player, never cancels a real solid object
			CancelCarryingObject();
			_stackCarrying = false;
		}
	}

	bool Player::IsBeingStoodOnByPlayer() const
	{
		// Sees only locally simulated players, so online it's driven from the server
		for (auto* other : _levelHandler->GetPlayers()) {
			if (other != this && other->_stackCarrying && other->_carryingObject == this) {
				return true;
			}
		}
		return false;
	}
}

