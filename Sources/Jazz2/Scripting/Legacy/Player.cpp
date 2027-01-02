#if defined(WITH_ANGELSCRIPT)

#include "Player.h"
#include "AnimationTables.h"
#include "Internal.h"
#include "ObjectHost.h"
#include "WorldCanvas.h"

#include "../../Actors/ActorBase.h"
#include "../../Actors/Player.h"
#include "../../Actors/Collectibles/CollectibleBase.h"
#include "../../Actors/Environment/Spring.h"
#include "../../Actors/Weapons/BlasterShot.h"
#include "../../Actors/Weapons/BouncerShot.h"
#include "../../Actors/Weapons/CustomShot.h"
#include "../../Actors/Weapons/ElectroShot.h"
#include "../../Actors/Weapons/FreezerShot.h"
#include "../../Actors/Weapons/PepperShot.h"
#include "../../Actors/Weapons/RFShot.h"
#include "../../Actors/Weapons/SeekerShot.h"
#include "../../Actors/Weapons/ToasterShot.h"
#include "../../Compatibility/JJ2Strings.h"
#include "../../PreferencesCache.h"
#include "../../Rendering/PlayerViewport.h"

#if defined(WITH_MULTIPLAYER)
#	include "../../Multiplayer/MpLevelHandler.h"
#	include "../../Multiplayer/Teams.h"
#	include "../../Actors/Multiplayer/MpPlayer.h"
#	include "../../Actors/Multiplayer/RemoteActor.h"
#endif

#include "../../../nCine/Base/Algorithms.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include <Containers/StringConcatenable.h>

using namespace Jazz2::Tiles;

namespace Jazz2::Scripting
{
	namespace
	{
		struct PlayerModeInfo {
			bool Jailed = false;
			bool Zombie = false;
			bool Out = false;
			std::int32_t Lives = 0;
			std::int32_t Kills = 0;
			std::int32_t Deaths = 0;
		};

#if defined(WITH_MULTIPLAYER)
		// What a client knows of the player of another machine, nullptr if it's none
		const Multiplayer::MpLevelHandler::PlayerName* GetRemoteInfo(LevelScriptLoader* levelScripts, std::int32_t remotePlayerID)
		{
			auto* mpHandler = (remotePlayerID >= 0 ? runtime_cast<Multiplayer::MpLevelHandler>(levelScripts->GetLevelHandler()) : nullptr);
			return (mpHandler != nullptr ? mpHandler->GetRemotePlayerInfo(std::uint32_t(remotePlayerID)) : nullptr);
		}
#endif

		// Role of the player in a multiplayer game mode, all zero outside of one
		PlayerModeInfo GetPlayerModeInfo(LevelScriptLoader* levelScripts, Actors::Player* player, std::int32_t remotePlayerID)
		{
			PlayerModeInfo info;
#if defined(WITH_MULTIPLAYER)
			using Jazz2::Multiplayer::GameModes::PlayerModeFlags;
			std::uint8_t modeFlags = 0;
			if (auto* mpPlayer = runtime_cast<Actors::Multiplayer::MpPlayer>(player)) {
				if (auto peerDesc = mpPlayer->GetPeerDescriptor()) {
					modeFlags = peerDesc->ModeFlags;
					info.Lives = peerDesc->ModeLives;
					info.Kills = (std::int32_t)peerDesc->Kills;
					info.Deaths = (std::int32_t)peerDesc->Deaths;
				}
			} else if (const auto* remote = GetRemoteInfo(levelScripts, remotePlayerID)) {
				modeFlags = remote->ModeFlags;
				info.Lives = remote->ModeLives;
				info.Kills = (std::int32_t)remote->Kills;
				info.Deaths = (std::int32_t)remote->Deaths;
			}
			info.Jailed = (modeFlags & (std::uint8_t)PlayerModeFlags::Jailed) != 0;
			info.Zombie = (modeFlags & (std::uint8_t)PlayerModeFlags::Zombie) != 0;
			info.Out = (modeFlags & (std::uint8_t)PlayerModeFlags::Eliminated) != 0;
#endif
			return info;
		}

#if defined(WITH_MULTIPLAYER)
		// The peer of a player of a multiplayer game, nullptr for a player of a game without one
		std::shared_ptr<Multiplayer::PeerDescriptor> GetPlayerPeer(Actors::Player* player)
		{
			auto* mpPlayer = runtime_cast<Actors::Multiplayer::MpPlayer>(player);
			return (mpPlayer != nullptr ? mpPlayer->GetPeerDescriptor() : nullptr);
		}

		// The server, when a change a script made to a player of a client goes to the client
		Multiplayer::MpLevelHandler* GetChangeReceiver(LevelScriptLoader* levelScripts, Actors::Player* player)
		{
			auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(levelScripts->GetLevelHandler());
			return (mpHandler != nullptr && mpHandler->IsServer() && player != nullptr && !levelScripts->IsLocalPlayer(player) ? mpHandler : nullptr);
		}
#endif
	}

	namespace Legacy
	{
		namespace
		{
			// JJ2+ names a character by its animation set (CHAR::Char), not by a player type - CHAR::BIRD is the set's
			// own and CHAR::BIRD2 borrows Chuck's. Returns PlayerType::None for a set that isn't a character.
			static PlayerType CharToPlayerType(std::uint32_t character) {
				// The set IDs depend on the version of the game (see AnimationTables)
				bool isTSF = ScriptLoader::FromActiveContext<LevelScriptLoader>()->IsTSF();
				std::int32_t setID = std::int32_t(character);
				if (setID == AnimationTables::GetSetID(mJAZZ, isTSF)) return PlayerType::Jazz;
				if (setID == AnimationTables::GetSetID(mSPAZ, isTSF)) return PlayerType::Spaz;
				if (setID == AnimationTables::GetSetID(mLORI, isTSF)) return PlayerType::Lori;
				if (setID == AnimationTables::GetSetID(mFROG, isTSF)) return PlayerType::Frog;
				if (setID == AnimationTables::GetSetID(mBIRD, isTSF)) return PlayerType::Bird;
				if (setID == AnimationTables::GetSetID(mCHUCK, isTSF)) return PlayerType::Bird2;
				return PlayerType::None;
			}

			// The other direction, for what a script reads back
			static std::uint32_t PlayerTypeToChar(PlayerType playerType, bool isTSF) {
				anim set;
				switch (playerType) {
					default:
					case PlayerType::Jazz: set = mJAZZ; break;
					case PlayerType::Spaz: set = mSPAZ; break;
					case PlayerType::Lori: set = mLORI; break;
					case PlayerType::Frog: set = mFROG; break;
					case PlayerType::Bird: set = mBIRD; break;
					case PlayerType::Bird2: set = mCHUCK; break;
				}
				return std::uint32_t(AnimationTables::GetSetID(set, isTSF));
			}
			static std::uint32_t PlayerTypeToChar(PlayerType playerType) {
				return PlayerTypeToChar(playerType, ScriptLoader::FromActiveContext<LevelScriptLoader>()->IsTSF());
			}
		}

		// LIGHT::PLAYER, the light a player has by default
		static constexpr std::uint32_t LightTypePlayer = 10;

		// Some are a few in a row, the count of the ones before the fire delay is relative to what the server has
		enum class jjPLAYER::ReportedState : std::uint8_t {
			Health,
			Lives,
			Score,
			Coins,
			Food,
			Gems,
			Ammo = Gems + 4,
			Upgrades = Ammo + std::uint8_t(WeaponType::Count),
			FireDelay = Upgrades + std::uint8_t(WeaponType::Count),
			Shield,
			ShieldTime,
			InvulnerabilityType,
			InvulnerabilityTime,
			SugarRushTime,
			FrozenTime,
			Character,
			OriginalCharacter,
			Modifier,
			NoFire,
			Invisibility,
			SpriteMode,
			SpriteParam,

			Count
		};

		struct jjPLAYER::StateReport {
			struct Change {
				std::int32_t Before;
				std::int32_t After;
				bool IsPending;
				// Of a time, what the server got last and when
				std::int32_t SentTime;
				TimeStamp SentAt;
			};
			struct HurtRequest {
				std::int32_t Damage;
				std::int32_t AttackerID;
				bool IsForced;
			};

			static constexpr std::size_t MaxHurts = 16;

			std::int32_t Captured[std::int32_t(ReportedState::Count)];
			Change Changes[std::int32_t(ReportedState::Count)];
			SmallVector<HurtRequest, 0> Hurts;
			// Of the last hurt that wasn't forced and the last kill, the script goes on asking until the answer comes
			TimeStamp HurtAt, KillAt;
		};

		// The vertical speeds of a player under reversed gravity point along it, scripts see them in the world
		static float GravitySign(const Actors::Player* player) {
			return (player->IsGravityFlipped() ? -1.0f : 1.0f);
		}

		jjPLAYER::jjPLAYER(LevelScriptLoader* levelScripts, Actors::Player* player)
			: jumpStrength(-10.0f), _levelScriptLoader(levelScripts), _player(player), _timerCallback(nullptr), _override(nullptr),
				_launchSpeed(Vector2f::Zero), _seenSpringLaunches(player != nullptr ? player->_springLaunchCount : 0), _hasLaunchSpeed{false, false}, _timerState(0), _timerLeft(0.0f), _syncedJumpStrength(-10.0f), _spriteMode(-1), _spriteParam(-1), _lightType(LightTypePlayer), _tickLightType(0),
				_lapsSeen(0), _lapStartTick(-1), _lapTimes{}, _lapTimeBest(0), _light(0), _tickLight(0), _tickLightSet(false),
				_timerPersists(false), _bossLostByDeath(false), _drawnInMode(false), _isOfThisMachine(true), _nameHidden(false), _remotePlayerID(-1), _absentFur(0), _absentPaletteOffset(-1) {
			// Without a player, it stands for the players that aren't in the game, see LevelScriptLoader::GetPlayerBackingStore()
			isLocal = (player != nullptr);
			isActive = (player != nullptr);
			// JJ2+ starts the blaster's count at 99, it never spends it
			_infiniteAmmo[std::int32_t(WeaponType::Blaster)] = 99;
		}
		jjPLAYER::~jjPLAYER() {
			SetTimerCallback(nullptr);
			if (_absentPaletteOffset >= 0) {
				ContentResolver::Get().ReleasePaletteOffset(_absentPaletteOffset);
			}
		}

		jjPLAYER& jjPLAYER::operator=(const jjPLAYER& o)
		{
			// Copy only the content, not the script proxy class
			//_value = o._value;
			return *this;
		}

		std::int32_t jjPLAYER::get_score() const {
			if (_player == nullptr) {
				return {};
			}
			return _player->_score;
		}
		std::int32_t jjPLAYER::set_score(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			if (_player->_score != value) {
				_player->_score = value;
				ForwardState(ForwardedState::Score);
			}
			return _player->_score;
		}
		std::int32_t jjPLAYER::get_scoreDisplayed() const {
			if (_player == nullptr) {
				return {};
			}
			return _player->_score;
		}
		std::int32_t jjPLAYER::set_scoreDisplayed(std::int32_t value) {
			return set_score(value);
		}

		std::int32_t jjPLAYER::setScore(std::int32_t value) {
			return set_score(value);
		}

		float jjPLAYER::get_xPos() const {
			if (_player == nullptr) {
				Actors::ActorBase* remote = GetRemoteActor();
				return (remote != nullptr ? remote->GetPos().X : 0.0f);
			}
			// Where it was when the tick began, see GetTickShift()
			return _player->_pos.X - GetTickShift().X;
		}
		float jjPLAYER::set_xPos(float value) {
			if (_player == nullptr) {
				return {};
			}
			// The hitbox goes along, a move of the player from a stale one would end up inside what it's next to
			float newX = value + GetTickShift().X;
			float delta = newX - _player->_pos.X;
			_player->_pos.X = newX;
			_player->AABBInner.L += delta;
			_player->AABBInner.R += delta;
			// A scripted move is a teleport, not a path the player walked, so nothing between the two positions
			// may be collided with or triggered (see Actors::ActorBase::ResetPathTracking())
			_player->ResetPathTracking();
			ForwardChange(ScriptPlayerChange::XPos, value);
			return value;
		}
		float jjPLAYER::get_yPos() const {
			if (_player == nullptr) {
				Actors::ActorBase* remote = GetRemoteActor();
				return (remote != nullptr ? remote->GetPos().Y + PlayerOffsetY : 0.0f);
			}
			return _player->_pos.Y + PlayerOffsetY - GetTickShift().Y;
		}
		float jjPLAYER::set_yPos(float value) {
			if (_player == nullptr) {
				return {};
			}
			float newY = value - PlayerOffsetY + GetTickShift().Y;
			float delta = newY - _player->_pos.Y;
			_player->_pos.Y = newY;
			_player->AABBInner.T += delta;
			_player->AABBInner.B += delta;
			_player->ResetPathTracking();
			ForwardChange(ScriptPlayerChange::YPos, value);
			return value;
		}
		float jjPLAYER::get_xAcc() const {
			if (_player == nullptr) {
				return {};
			}
			return _player->_externalForce.X;
		}
		float jjPLAYER::set_xAcc(float value) {
			if (_player == nullptr) {
				return {};
			}
			_player->_externalForce.X = value;
			return _player->_externalForce.X;
		}
		float jjPLAYER::get_yAcc() const {
			if (_player == nullptr) {
				return {};
			}
			return _player->_externalForce.Y * GravitySign(_player);
		}
		float jjPLAYER::set_yAcc(float value) {
			if (_player == nullptr) {
				return {};
			}
			_player->_externalForce.Y = value * GravitySign(_player);
			return value;
		}
		float jjPLAYER::get_xOrg() const {
			if (_player == nullptr) {
				return {};
			}
			// The "origin" is the position the player respawns at, i.e. the last checkpoint
			return _player->_checkpointPos.X;
		}
		float jjPLAYER::set_xOrg(float value) {
			if (_player == nullptr) {
				return {};
			}
			_player->_checkpointPos.X = value;
			return _player->_checkpointPos.X;
		}
		float jjPLAYER::get_yOrg() const {
			if (_player == nullptr) {
				return {};
			}
			return _player->_checkpointPos.Y;
		}
		float jjPLAYER::set_yOrg(float value) {
			if (_player == nullptr) {
				return {};
			}
			_player->_checkpointPos.Y = value;
			return _player->_checkpointPos.Y;
		}
		// Speeds are in pixels per tick of JJ2+, 70 in a second, the player moves by frames, 60 in a second (a burger booth
		// lifts the player by 1 a tick, 100 pixels in its 100 ticks)
		static constexpr float PlayerSpeedToTicks = 60.0f / 70.0f;

		float jjPLAYER::get_xSpeed() {
			if (_player == nullptr) {
				return GetRemoteSpeed().X;
			}
			return (_hasLaunchSpeed[0] ? _launchSpeed.X : _player->_speed.X) * PlayerSpeedToTicks;
		}
		float jjPLAYER::set_xSpeed(float value) {
			if (_player == nullptr) {
				return {};
			}
			_hasLaunchSpeed[0] = false;
			_player->_speed.X = value / PlayerSpeedToTicks;
			ForwardChange(ScriptPlayerChange::XSpeed, value);
			CatchUpTickStart(0);
			return value;
		}
		float jjPLAYER::get_ySpeed() {
			if (_player == nullptr) {
				return GetRemoteSpeed().Y;
			}
			if (_hasPendingYSpeed) {
				return _pendingYSpeed;
			}
			// Plus 0 so a stop under reversed gravity doesn't read as -0
			return (_hasLaunchSpeed[1] ? _launchSpeed.Y : _player->_speed.Y) * PlayerSpeedToTicks * GravitySign(_player) + 0.0f;
		}
		float jjPLAYER::set_ySpeed(float value) {
			if (_player == nullptr) {
				return {};
			}
			_hasLaunchSpeed[1] = false;
			if (_levelScriptLoader->_objectBehaviorDepth > 0) {
				// JJ2+ moves the players before the objects, what a behavior sets moves the player from the next tick (a sword
				// stabbing up, measured), the frames of the game until then would move it by it already
				_pendingYSpeed = value;
				_pendingYSpeedTick = _levelScriptLoader->GetGameTick();
				_hasPendingYSpeed = true;
				return value;
			}
			_hasPendingYSpeed = false;
			ApplyYSpeed(value);
			return value;
		}
		void jjPLAYER::ApplyYSpeed(float value) {
			ForwardChange(ScriptPlayerChange::YSpeed, value);
			if (_player->_currentSpecialMove == Actors::Player::SpecialMoveType::Buttstomp) {
				// A buttstomp sets the speed itself in every tick, as measured in JJ2+ (a pole holding the player, a jump off it)
				return;
			}
			_player->_speed.Y = value * GravitySign(_player) / PlayerSpeedToTicks;
			if (value * GravitySign(_player) < 0.0f) {
				// An assigned rise slows by the live Jump key, as a float-up column's (a sword stabbing up)
				_player->_riseFromFloatUp = true;
			}
			CatchUpTickStart(1);
		}
		void jjPLAYER::CatchUpTickStart(std::int32_t axis) {
			// The callbacks of a tick run at the start of a frame that began later than the tick, the player moved since - by
			// the speed set, it would have moved from the start of the tick (a script steering every tick, a loop of tubes)
			float speed = _player->_speed[axis];
			_tickRawSpeed[axis] = speed;
			float lag = _levelScriptLoader->GetTickLagFrames();
			if (lag <= 0.0f) {
				return;
			}
			if (axis == 0 && _player->_maxAppliedSpeedX > 0.0f) {
				speed = std::clamp(speed, -_player->_maxAppliedSpeedX, _player->_maxAppliedSpeedX);
			} else if (axis == 1 && _player->_maxRiseSpeed > 0.0f && speed < -_player->_maxRiseSpeed) {
				speed = -_player->_maxRiseSpeed;
			}
			Vector2f shift;
			shift[axis] = (speed - _tickSpeed[axis]) * lag;
			_tickSpeed[axis] = speed;
			if (shift[axis] != 0.0f) {
				_player->MoveInstantly(shift, Actors::MoveType::Relative);
			}
		}
		Vector2f jjPLAYER::GetTickShift() const {
			float lag = _levelScriptLoader->GetTickLagFrames();
			if (lag <= 0.0f || _player == nullptr) {
				return Vector2f::Zero;
			}
			// The position then on a grid of 1/1024 px, scripts snap players to tiles and move them by whole pixels, the error
			// of the floats would put an edge of a tile a hair off and the script would read the tile before
			Vector2f pos = _player->_pos;
			Vector2f tickPos = pos - _tickSpeed * lag;
			tickPos.X = std::round(tickPos.X * 1024.0f) / 1024.0f;
			tickPos.Y = std::round(tickPos.Y * 1024.0f) / 1024.0f;
			return pos - tickPos;
		}
		void jjPLAYER::BeginTick() {
			_hasLaunchSpeed[0] = _hasLaunchSpeed[1] = false;
			if (_player == nullptr) {
				return;
			}
			_tickStartSpeed = _tickRawSpeed = _player->_speed;
			// A spring launches after the players move, the next tick's callbacks see its speed before the cap (see Player::OnHitSpring())
			if (_player->_springLaunchCount != _seenSpringLaunches) {
				_seenSpringLaunches = _player->_springLaunchCount;
				for (std::int32_t axis = 0; axis < 2; axis++) {
					float launch = _player->_springLaunchSpeed[axis];
					if (launch * _player->_speed[axis] > 0.0f) {
						_launchSpeed[axis] = launch;
						_hasLaunchSpeed[axis] = true;
					}
				}
			}
		}
		void jjPLAYER::CatchUpSpeedChanges() {
			if (_player == nullptr) {
				return;
			}
			for (std::int32_t axis = 0; axis < 2; axis++) {
				if (_player->_speed[axis] != _tickRawSpeed[axis]) {
					CatchUpTickStart(axis);
				}
			}
		}
		void jjPLAYER::BeginFrameTicks(float clock) {
			if (_player == nullptr) {
				return;
			}
			// How the player really moved in the last frame, against a wall it doesn't however fast it runs
			Vector2f pos = _player->_pos;
			float frames = clock - _frameClock;
			_tickSpeed = Vector2f::Zero;
			if (_frameClock >= 0.0f && frames > 0.0f) {
				Vector2f speed = (pos - _framePos) / frames;
				// Not a warp
				if (std::abs(speed.X) < MaxTrackedSpeed && std::abs(speed.Y) < MaxTrackedSpeed) {
					_tickSpeed = speed;
				}
			}
			_framePos = pos;
			_frameClock = clock;

			// The tube time only counts down, a tube that takes the player again raises it and `rolling` reads it again
			if (_tubeTimeZeroedAt > 0.0f) {
				float tubeTime = _player->_inTubeTime;
				_tubeTimeZeroedAt = (tubeTime > 0.0f && tubeTime <= _tubeTimeZeroedAt ? tubeTime : 0.0f);
			}
		}
		void jjPLAYER::EndFrameTicks() {
			if (_player != nullptr) {
				// The frame moves the player from here, the catch-ups of the ticks aren't its speed
				_framePos = _player->_pos;
			}
		}
		void jjPLAYER::ApplyPendingSpeed(std::int32_t currentTick) {
			if (_hasPendingYSpeed && _player != nullptr && currentTick > _pendingYSpeedTick) {
				_hasPendingYSpeed = false;
				ApplyYSpeed(_pendingYSpeed);
			}
		}

		void jjPLAYER::TrackMoves(std::int32_t currentTick) {
			if (_player == nullptr || currentTick == _trackTick) {
				return;
			}
			_trackTick = currentTick;
			auto move = _player->_currentSpecialMove;
			bool stomping = (move == Actors::Player::SpecialMoveType::Buttstomp);
			bool stompFalling = (stomping && !_player->IsButtstompStarting());
			bool onGround = _player->GetState(Actors::ActorState::CanJump);
			if (std::uint8_t(move) != _trackedMove) {
				if (stomping) {
					_stompStartTick = currentTick;
				} else if (move != Actors::Player::SpecialMoveType::None) {
					_moveStartTick = currentTick;
				}
			}
			if (stompFalling && !_trackedStompFalling) {
				_stompFallTick = currentTick;
			}
			if (onGround && !_trackedOnGround) {
				_landTick = currentTick;
			}
			_trackedMove = std::uint8_t(move);
			_trackedStompFalling = stompFalling;
			_trackedOnGround = onGround;
		}
		std::int32_t jjPLAYER::get_buttstomp() const {
			// As the counter of JJ2: from 1 while the buttstomp hovers (up to 39), 40 in the first tick of its fall and 41 then, from
			// 50 up once on the ground, 121 in the air otherwise
			if (_player == nullptr) {
				return 50;
			}
			std::int32_t tick = _levelScriptLoader->GetGameTick();
			if (_player->_currentSpecialMove == Actors::Player::SpecialMoveType::Buttstomp) {
				if (_player->IsButtstompStarting()) {
					return std::clamp<std::int32_t>(1 + tick - _stompStartTick, 1, 39);
				}
				return (tick <= _stompFallTick ? 40 : 41);
			}
			if (_player->GetState(Actors::ActorState::CanJump)) {
				return 50 + std::max<std::int32_t>(tick - _landTick, 0);
			}
			return 121;
		}
		std::int32_t jjPLAYER::set_buttstomp(std::int32_t value) {
			// Scripts end a buttstomp by it before they bounce the player off an enemy or fire down, as measured in JJ2+ - 41 to 49
			// is the fall of a buttstomp still
			if (_player != nullptr && value >= 50 && _player->_currentSpecialMove == Actors::Player::SpecialMoveType::Buttstomp) {
				_player->_controllable = true;
				_player->EndDamagingMove();
			}
			return value;
		}
		std::int32_t jjPLAYER::get_specialMove() const {
			// As JJ2 counts an uppercut or a sidekick from 2 (to 45, or 70 by Spaz), a buttstomp isn't one
			if (_player == nullptr || _player->_currentSpecialMove == Actors::Player::SpecialMoveType::None ||
				_player->_currentSpecialMove == Actors::Player::SpecialMoveType::Buttstomp) {
				return 0;
			}
			std::int32_t last = (_player->_playerType == PlayerType::Spaz ? 70 : 45);
			return std::clamp<std::int32_t>(2 + _levelScriptLoader->GetGameTick() - _moveStartTick, 2, last);
		}
		std::int32_t jjPLAYER::set_specialMove(std::int32_t value) {
			// Scripts end a special move by it once it hit an enemy
			if (_player != nullptr && value == 0 && _player->_currentSpecialMove != Actors::Player::SpecialMoveType::None) {
				_player->_controllable = true;
				_player->EndDamagingMove();
			}
			return value;
		}

		void jjPLAYER::freeze(bool frozen) {
			if (_player == nullptr) {
				return;
			}
			// As an ice bullet freezes a player (see Actors::Multiplayer::PlayerOnServer), who can't move or shoot then - also
			// when frozen again while still blinking from a hurt, which used to give the controls back
			if (frozen) {
				_player->Freeze(3.0f * FrameTimer::FramesPerSecond);
			} else if (_player->_frozenTimeLeft > 0.0f) {
				_player->Freeze(0.0f);
			}
		}
		std::int32_t jjPLAYER::get_currTile() {
			if (_player == nullptr) {
				return {};
			}
			// The tile of `xPos` and `yPos`, scripts compare it with the tile they read the events of
			float x = get_xPos(), y = get_yPos();
			return ((std::int32_t)x / 32) + ((std::int32_t)y / 32 * 65536);
		}
		bool jjPLAYER::startSugarRush(std::int32_t time) {
			if (_player == nullptr) {
				return {};
			}
			if (bossActive || !_levelScriptLoader->GetLevelHandler()->CanActivateSugarRush()) {
				return false;
			}
			_player->ActivateSugarRush((float)time * 60.0f / 70.0f);
			return true;
		}
		std::int8_t jjPLAYER::get_health() const {
			if (_player == nullptr) {
				// A client isn't told how much health the others have
				Actors::ActorBase* remote = GetRemoteActor();
				if (remote == nullptr || (remote->_currentAnimation != nullptr && remote->_currentAnimation->State == AnimState::TransitionDeath)) {
					return 0;
				}
				auto players = _levelScriptLoader->GetPlayers();
				return std::int8_t(players.empty() ? 5 : std::clamp<std::int32_t>(players[0]->GetMaxHealth(), 1, INT8_MAX));
			}
			return (std::int8_t)_player->_health;
		}
		std::int8_t jjPLAYER::set_health(std::int8_t value) {
			if (_player == nullptr) {
				return {};
			}
			if (_player->_health <= 0) {
				// Dying already, it comes back with full health
				return value;
			}
			if (value == 0) {
				// Measured in JJ2+: the player dies of it, also an invincible one, but it takes no life as kill() does
				_player->_keepsLifeOnDeath = !_levelScriptLoader->IsScriptOfServer();
				kill();
				if (_player->_health > 0) {
					_player->_keepsLifeOnDeath = false;
				}
				return value;
			}
			// Nothing happens with a negative one there until the next hit, which is the last one
			std::int32_t health = std::max<std::int32_t>(value, 1);
			if (_player->_health != health) {
				_player->SetHealth(health);
				ForwardState(ForwardedState::Health);
			}
			return value;
		}

		// `fastfire` of JJ2 is the delay between the shots of the blaster, 35 ticks without any fast fire - the game counts the
		// fast fires, each takes 3 ticks off down to 6 (see Player::GetFireIntervalFrames())
		constexpr std::int32_t MaxFastFires = 10;

		std::int32_t jjPLAYER::get_fastfire() const {
			if (_player == nullptr) {
				return (_remotePlayerID >= 0 ? std::int32_t(Actors::Player::FireBaseHoldTicks) : 0);
			}
			std::int32_t count = (_player->_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] >> 1);
			if (_player->_exactFireTicks > 0 && count == _player->_exactFireCount) {
				// What the script set, as it set it (a script that steps it by its own table sees its own steps)
				return _player->_exactFireTicks;
			}
			return std::int32_t(std::max(Actors::Player::FireMinHoldTicks, Actors::Player::FireBaseHoldTicks - count * Actors::Player::FireFastFireStepTicks));
		}
		std::int32_t jjPLAYER::set_fastfire(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			// The nearest count of fast fires for the game, the delay itself is kept to the tick until a pickup changes the count
			std::int32_t count = std::clamp<std::int32_t>(std::int32_t(std::ceil((Actors::Player::FireBaseHoldTicks - float(value)) / Actors::Player::FireFastFireStepTicks)), 0, MaxFastFires);
			std::uint8_t& upgrades = _player->_inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster];
			std::uint8_t prevUpgrades = upgrades;
			upgrades = (std::uint8_t)((upgrades & 0x1) | (count << 1));
			std::int32_t ticks = std::clamp<std::int32_t>(value, 1, UINT8_MAX);
			bool ticksChanged = (_player->_exactFireTicks != ticks || _player->_exactFireCount != count);
			_player->_exactFireTicks = ticks;
			_player->_exactFireCount = count;
			if (upgrades != prevUpgrades) {
				ForwardState(ForwardedState::WeaponUpgrades, (std::int32_t)WeaponType::Blaster);
			}
			if (ticksChanged) {
				ForwardChange(ScriptPlayerChange::FireDelay, ticks);
			}
			return value;
		}

		// The weapons of JJ2+ are numbered from 1 (`WEAPON::BLASTER`), ours from 0, returns -1 if there's no such weapon
		static std::int32_t ToWeaponIndex(std::int32_t number) {
			return (number >= 1 && number <= std::int32_t(WeaponType::Count) ? number - 1 : -1);
		}
		// As ToWeaponIndex(), `WEAPON::CURRENT` is the selected weapon (measured in JJ2+ on `ammo` and `powerup`)
		static std::int32_t ToWeaponIndex(const Actors::Player* player, std::int32_t number) {
			return (number == 0 && player != nullptr ? std::int32_t(player->GetCurrentWeapon()) : ToWeaponIndex(number));
		}

		std::int8_t jjPLAYER::get_currWeapon() const {
			if (_player == nullptr) {
				// A client isn't told what weapon the others hold, and a dedicated server has no player of its own, which scripts
				// don't expect (`jjLocalPlayers[0]`), they index arrays by it
				return 1;
			}
			return std::int8_t(std::int32_t(_player->_currentWeapon) + 1);
		}
		std::int8_t jjPLAYER::set_currWeapon(std::int8_t value) {
			if (_player == nullptr) {
				return {};
			}
			std::int32_t index = ToWeaponIndex(value);
			if (index < 0) {
				return std::int8_t(std::int32_t(_player->_currentWeapon) + 1);
			}
			// Online, the other side is told of it (a pickup of a script switches the weapon of a client's player on the server)
			if (_player->_currentWeapon != (WeaponType)index) {
				_player->SetCurrentWeapon((WeaponType)index, Actors::Player::SetCurrentWeaponReason::Unknown);
			}
			return value;
		}

		/*std::int32_t jjPLAYER::get_lives() const {
			return _player->_lives;
		}
		std::int32_t jjPLAYER::set_lives(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			_player->_lives = value;
			return _player->_lives;
		}*/

		// Ticks that are left of a time in frames, what was set in ticks reads back as the same number
		static std::int32_t GetTicksLeft(float frames) {
			return std::int32_t(std::ceil(frames * 70.0f / FrameTimer::FramesPerSecond - 0.01f));
		}

		std::int32_t jjPLAYER::get_invincibility() const {
			if (_player == nullptr || _player->_invulnerableTime <= 0.0f) {
				return 0;
			}
			// As measured in JJ2+, positive only with the bubble of the invincibility carrot, negative also while a player that has
			// just started blinks - the blinking after a hurt or one a script started isn't a part of it
			Actors::Player::InvulnerableType type = _player->GetInvulnerableType();
			if (type == Actors::Player::InvulnerableType::Blinking && !_player->_isStartProtected) {
				return 0;
			}
			std::int32_t ticks = GetTicksLeft(_player->_invulnerableTime);
			return (type == Actors::Player::InvulnerableType::Shielded ? ticks : -ticks);
		}
		std::uint32_t jjPLAYER::get_lightType() const {
			return _lightType;
		}
		std::uint32_t jjPLAYER::set_lightType(std::uint32_t value) {
			_lightType = value;
			UpdateDrawOverride();
			return value;
		}
		std::int32_t jjPLAYER::set_invincibility(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			if (value > 0) {
				// As JJ2+ shows it, in the bubble of the invincibility carrot
				_player->SetInvulnerability(value * FrameTimer::FramesPerSecond / 70.0f, Actors::Player::InvulnerableType::Shielded);
			} else if (value < 0) {
				// A negative value counts up to 0 in JJ2+, invincible without showing it (during a dialogue, after a stomp)
				_player->SetInvulnerability(-value * FrameTimer::FramesPerSecond / 70.0f, Actors::Player::InvulnerableType::Transient);
			} else if (get_blink() != 0) {
				// Only the invincibility ends, not the blinking, which is a counter of its own in JJ2+
				_player->_isStartProtected = false;
			} else {
				_player->SetInvulnerability(0.0f, Actors::Player::InvulnerableType::Transient);
			}
			return value;
		}

		// The ticks left of the blinking invulnerability, as after a hurt, negative after the start as the invincibility is
		std::int32_t jjPLAYER::get_blink() const {
			if (_player == nullptr || _player->_invulnerableTime <= 0.0f || _player->GetInvulnerableType() != Actors::Player::InvulnerableType::Blinking) {
				return 0;
			}
			std::int32_t ticks = GetTicksLeft(_player->_invulnerableTime);
			return (_player->_isStartProtected ? -ticks : ticks);
		}
		std::int32_t jjPLAYER::set_blink(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			if (value > 0) {
				_player->SetInvulnerability(value * FrameTimer::FramesPerSecond / 70.0f, Actors::Player::InvulnerableType::Blinking);
			} else if (get_blink() < 0) {
				// The invincibility of the start goes on without it
				_player->SetInvulnerability(_player->_invulnerableTime, Actors::Player::InvulnerableType::Transient);
			} else if (get_blink() > 0) {
				// Only the blinking ends, not a shield
				_player->SetInvulnerability(0.0f, Actors::Player::InvulnerableType::Blinking);
			}
			return value;
		}

		std::int32_t jjPLAYER::extendInvincibility(std::int32_t duration) {
			if (_player == nullptr) {
				return {};
			}
			// As measured in JJ2+, the duration is added to what is left whatever the signs are, and a positive one makes it show. A
			// negative one (scripts give a moment of it after a stomp) only makes it last longer, or starts a hidden one.
			std::int32_t current = get_invincibility();
			if (duration > 0) {
				set_invincibility(std::abs(current) + duration);
			} else if (duration < 0) {
				set_invincibility(current > 0 ? current - duration : current + duration);
			}
			return get_invincibility();
		}

		std::int32_t jjPLAYER::get_food() const {
			if (_player == nullptr) {
				return {};
			}
			return _player->_inventory.FoodEaten;
		}
		std::int32_t jjPLAYER::set_food(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			if (_player->_inventory.FoodEaten != value) {
				_player->_inventory.FoodEaten = value;
				ForwardChange(ScriptPlayerChange::Food, value);
			}
			return _player->_inventory.FoodEaten;
		}
		std::int32_t jjPLAYER::get_coins() const {
			if (_player == nullptr) {
				return {};
			}
			return _player->_inventory.Coins;
		}
		std::int32_t jjPLAYER::set_coins(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			if (_player->_inventory.Coins != value) {
				_player->_inventory.Coins = value;
				ForwardChange(ScriptPlayerChange::Coins, value);
			}
			return _player->_inventory.Coins;
		}

		bool jjPLAYER::testForCoins(std::int32_t numberOfCoins) {
			if (_player == nullptr) {
				return {};
			}
			if (numberOfCoins > _player->_inventory.Coins) {
				if (_player->_bonusWarpTimer <= 0.0f) {
					_levelScriptLoader->GetLevelHandler()->HandlePlayerCoins(_player, _player->_inventory.Coins, _player->_inventory.Coins);
					_player->PlaySfx("BonusWarpNotEnoughCoins"_s);
					_player->_bonusWarpTimer = 400.0f;
				}
				return false;
			}
			_player->AddCoins(-numberOfCoins);
			return true;
		}
		std::int32_t* jjPLAYER::GetGemCount(std::uint32_t type) const {
			// GEM::Color counts from 1 (RED), the gems of the player from 0
			return (_player != nullptr && type >= 1 && type <= arraySize(_player->_inventory.Gems) ? &_player->_inventory.Gems[type - 1] : nullptr);
		}
		std::int32_t jjPLAYER::get_gems(std::uint32_t type) const {
			std::int32_t* count = GetGemCount(type);
			return (count != nullptr ? *count : 0);
		}
		std::int32_t jjPLAYER::set_gems(std::uint32_t type, std::int32_t value) {
			std::int32_t* count = GetGemCount(type);
			if (count == nullptr) {
				return 0;
			}
			if (*count != value) {
				*count = value;
				ForwardChange(ScriptPlayerChange(std::uint32_t(ScriptPlayerChange::RedGems) + type - 1), value);
			}
			return value;
		}
		bool jjPLAYER::testForGems(std::int32_t numberOfGems, std::uint32_t type) {
			std::int32_t* count = GetGemCount(type);
			if (count != nullptr && numberOfGems <= *count) {
				if (numberOfGems > 0) {
					set_gems(type, *count - numberOfGems);
				}
				return true;
			}
			if (count != nullptr && _player->_bonusWarpTimer <= 0.0f) {
				_levelScriptLoader->GetLevelHandler()->HandlePlayerGems(_player, std::uint8_t(type - 1), *count, *count);
				_player->PlaySfx("BonusWarpNotEnoughCoins"_s);
				_player->_bonusWarpTimer = 400.0f;
			}
			return false;
		}

		std::int32_t jjPLAYER::get_shieldType() const {
			if (_player == nullptr) {
				return {};
			}
			return (std::int32_t)_player->_activeShield;
		}
		std::int32_t jjPLAYER::set_shieldType(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			if (value >= 0 && value < (std::int32_t)ShieldType::Count && _player->_activeShield != (ShieldType)value) {
				_player->_activeShield = (ShieldType)value;
				ForwardState(ForwardedState::Shield);
			}
			return value;
		}
		std::int32_t jjPLAYER::get_shieldTime() const {
			if (_player == nullptr) {
				return {};
			}
			return (std::int32_t)(_player->_activeShieldTime * 70.0f / FrameTimer::FramesPerSecond);
		}
		std::int32_t jjPLAYER::set_shieldTime(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			float timeLeft = value * FrameTimer::FramesPerSecond / 70.0f;
			if (_player->_activeShieldTime != timeLeft) {
				_player->_activeShieldTime = timeLeft;
				ForwardState(ForwardedState::Shield);
			}
			return value;
		}

		std::int8_t jjPLAYER::get_frozen() const {
			if (_player == nullptr) {
				return {};
			}
			return std::int8_t(std::min(std::ceil(_player->_frozenTimeLeft * 70.0f / FrameTimer::FramesPerSecond), 127.0f));
		}
		std::int8_t jjPLAYER::set_frozen(std::int8_t value) {
			if (_player == nullptr) {
				return {};
			}
			if (value > 0) {
				_player->Freeze(value * FrameTimer::FramesPerSecond / 70.0f);
			} else if (_player->_frozenTimeLeft > 0.0f) {
				_player->Freeze(0.0f);
			}
			return value;
		}
		std::int32_t jjPLAYER::get_lives() const {
			return (_player != nullptr ? _player->GetShownLives() : 0);
		}
		std::int32_t jjPLAYER::set_lives(std::int32_t value) {
			if (_player != nullptr && _player->GetShownLives() != value) {
				bool countsCurrent = (value == PlayerCarryOver::InfiniteLives || _levelScriptLoader->GetLevelHandler()->IsReforged());
				_player->_lives = (countsCurrent ? value : value + 1);
				ForwardState(ForwardedState::Lives);
			}
			return value;
		}
		std::int8_t jjPLAYER::get_direction() const {
			if (_player == nullptr) {
				Actors::ActorBase* remote = GetRemoteActor();
				return (remote != nullptr ? std::int8_t(remote->IsFacingLeft() ? -1 : 1) : 0);
			}
			return std::int8_t(_player->IsFacingLeft() ? -1 : 1);
		}
		std::int8_t jjPLAYER::set_direction(std::int8_t value) {
			if (_player != nullptr && value != 0) {
				_player->SetFacingLeft(value < 0);
				ForwardChange(ScriptPlayerChange::Direction, std::int32_t(value));
			}
			return value;
		}
		std::int32_t jjPLAYER::get_doubleJumpCount() const {
			return (_player != nullptr ? _player->_doubleJumpCount : 0);
		}
		std::int32_t jjPLAYER::set_doubleJumpCount(std::int32_t value) {
			if (_player != nullptr) {
				_player->_doubleJumpCount = std::max<std::int32_t>(value, 0);
				if (_levelScriptLoader->IsRunningOnServerOnly()) {
					// Only its client counts the jumps, the rest of the script does the same there
					ForwardChange(ScriptPlayerChange::DoubleJumpCount, _player->_doubleJumpCount);
				}
			}
			return value;
		}
		bool jjPLAYER::get_alreadyDoubleJumped() const {
			return (get_doubleJumpCount() != 0);
		}
		bool jjPLAYER::set_alreadyDoubleJumped(bool value) {
			if (_player != nullptr) {
				// Uses up every double jump, the character may have more than one
				_player->_doubleJumpCount = (value
					? std::max<std::int32_t>(_player->_levelHandler->GetCharacterProfile(_player->_playerType).DoubleJumpCountMax, 1)
					: 0);
				if (_levelScriptLoader->IsRunningOnServerOnly()) {
					ForwardChange(ScriptPlayerChange::DoubleJumped, std::int32_t(value ? 1 : 0));
				}
			}
			return value;
		}
		std::int32_t jjPLAYER::get_helicopter() const {
			if (_player == nullptr) {
				return {};
			}
			return std::int32_t(std::ceil(std::max(_player->_copterFramesLeft, 0.0f) * 70.0f / FrameTimer::FramesPerSecond));
		}
		std::int32_t jjPLAYER::set_helicopter(std::int32_t value) {
			if (_player != nullptr) {
				_player->_copterFramesLeft = std::max<std::int32_t>(value, 0) * FrameTimer::FramesPerSecond / 70.0f;
				ForwardChange(ScriptPlayerChange::Helicopter, value);
			}
			return value;
		}
		std::int32_t jjPLAYER::get_idle() const {
			if (_player == nullptr) {
				return {};
			}
			return std::int32_t(_player->_idleTime * 70.0f / FrameTimer::FramesPerSecond);
		}
		std::int32_t jjPLAYER::set_idle(std::int32_t value) {
			if (_player != nullptr) {
				_player->_idleTime = std::max<std::int32_t>(value, 0) * FrameTimer::FramesPerSecond / 70.0f;
			}
			return value;
		}

		std::int32_t jjPLAYER::get_rolling() const {
			if (_player == nullptr) {
				return {};
			}
			if (_player->_inTubeTime > 0.0f) {
				// Zero once a script set it so, until another tube takes the player
				if (_player->_inTubeTime <= _tubeTimeZeroedAt) {
					return 0;
				}
				return (std::int32_t)(_player->_inTubeTime * 70.0f / FrameTimer::FramesPerSecond);
			}
			return std::max<std::int32_t>(_ballTime - (_levelScriptLoader->GetGameTick() - _ballTimeTick), 0);
		}
		std::int32_t jjPLAYER::set_rolling(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}

			if (value > 0) {
				// Measured in JJ2+, the player keeps falling and running in a ball (a sword spinning), it isn't a sucker tube
				_ballTime = value;
				_ballTimeTick = _levelScriptLoader->GetGameTick();
				// Curled up as after a sucker tube for as long, the pose only
				_player->_tubeBallPoseLeft = std::max(_player->_tubeBallPoseLeft, value * FrameTimer::FramesPerSecond / 70.0f);
				// ...which can't shoot meanwhile (measured), as on a pinball paddle
				_player->_onPinballPaddleTime = std::max(_player->_onPinballPaddleTime, value * FrameTimer::FramesPerSecond / 70.0f);
				// From the start of the tick, as its speeds (see GetTickShift())
				_player->_ballCarryLeft = std::max(value * FrameTimer::FramesPerSecond / 70.0f - _levelScriptLoader->GetTickLagFrames(), 0.0f);
			} else {
				_ballTime = 0;
				_player->_ballCarryLeft = 0.0f;
				// The ball pose ends with it and so does the ban on shooting (measured in JJ2+, a ball flying off a loop of tubes
				// uncurls)
				_player->_tubeBallPoseLeft = 0.0f;
				_player->_onPinballPaddleTime = 0.0f;
				// A sucker tube of the game launches on without control for its time (measured in JJ2+), a script's noclip tube
				// (see suckerTube()) is let go
				if (_player->_inTubeTime > Actors::Player::TubeControlTime) {
					_player->_controllable = true;
					_player->SetState(Actors::ActorState::ApplyGravitation | Actors::ActorState::CollideWithTileset, true);
					_player->_inTubeTime = 0.0f;
					_tubeTimeZeroedAt = 0.0f;
				} else {
					_tubeTimeZeroedAt = _player->_inTubeTime;
				}
			}
		
			return value;
		}

		std::int8_t jjPLAYER::get_playerID() const {
			if (_player == nullptr) {
				return std::int8_t(_remotePlayerID >= 0 ? _remotePlayerID : 0);
			}
			return (std::int8_t)_levelScriptLoader->GetScriptPlayerID(_player);
		}
		std::int32_t jjPLAYER::get_localPlayerID() const {
			if (_player == nullptr) {
				return {};
			}
			// The index of jjLocalPlayers, 0 for a player of another machine (scripts index arrays of jjLocalPlayerCount by it)
			if (!_levelScriptLoader->IsLocalPlayer(_player)) {
				return 0;
			}
			std::int32_t index = 0;
			for (Actors::Player* player : _levelScriptLoader->GetPlayers()) {
				if (player == _player) {
					break;
				}
				if (_levelScriptLoader->IsLocalPlayer(player)) {
					index++;
				}
			}
			return index;
		}

		std::int32_t jjPLAYER::get_team() const {
#if defined(WITH_MULTIPLAYER)
			auto* mpHandler = runtime_cast<Jazz2::Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
			if (mpHandler != nullptr && Jazz2::Multiplayer::IsTeamGameMode(mpHandler->GetGameMode())) {
				if (auto* mpPlayer = runtime_cast<Actors::Multiplayer::MpPlayer>(_player)) {
					if (auto peerDesc = mpPlayer->GetPeerDescriptor()) {
						return peerDesc->Team;
					}
				}
				if (const auto* remote = GetRemoteInfo(_levelScriptLoader, _remotePlayerID)) {
					return remote->Team;
				}
			}
#endif
			// TEAM::BLUE, as in single player
			return 0;
		}
		bool jjPLAYER::get_teamRed() const {
			return (get_team() != 0);
		}

		bool jjPLAYER::get_running() const {
			if (_player == nullptr) {
				return {};
			}
			return _player->_isRunPressed;
		}
		bool jjPLAYER::set_running(bool value) {
			if (_player == nullptr) {
				return {};
			}
			_player->_isRunPressed = value;
			// Without toggle run the flag follows the key each frame, so the key is held for this tick
			if (!PreferencesCache::ToggleRunAction) {
				_levelScriptLoader->OverridePlayerInput(_player, PlayerAction::Run, value);
			}
			return value;
		}

		std::int32_t jjPLAYER::get_stoned() {
			if (_player == nullptr) {
				return {};
			}
			return (std::int32_t)(_player->_dizzyTime * 70.0f / FrameTimer::FramesPerSecond);
		}
		std::int32_t jjPLAYER::set_stoned(std::int32_t value) {
			if (_player == nullptr) {
				return {};
			}
			_player->SetDizzy(value * FrameTimer::FramesPerSecond / 70.0f);
			return value;
		}

		void jjPLAYER::suckerTube(std::int32_t xSpeed, std::int32_t ySpeed, bool center, bool noclip, bool trigSample) {
			if (_player == nullptr) {
				return;
			}
			noop(); // TODO: trigSample
			ForwardSuckerTube(xSpeed, ySpeed, (center ? 1 : 0) | (noclip ? 2 : 0));

			// As touching a tube event of these speeds (see Player::HandleAreaEventAt())
			using Actors::Player;
			Player* player = _player;
			if (player->_currentTransition != nullptr && (player->_currentTransition->State == AnimState::TransitionWarpOut ||
				player->_currentTransition->State == AnimState::TransitionWarpOutFreefall)) {
				player->_currentTransitionCancellable = true;
				player->CancelTransition();
			}
			player->EndDamagingMove();
			player->SetAnimation(AnimState::Dash | AnimState::Jump);
			player->_tubeBallPoseLeft = Player::TubeBallPoseTime;
			player->_controllable = false;
			player->SetState(Actors::ActorState::CanJump, false);

			bool isReforged = player->_levelHandler->IsReforged();
			player->_speed = Vector2f(float(xSpeed) * Player::LegacyFrameRateScale, float(ySpeed) * Player::LegacyFrameRateScale);
			if (center) {
				Vector2f pos = player->_pos;
				if (xSpeed == 0 || ySpeed != 0) {
					pos.X = std::floor(pos.X / 32.0f) * 32.0f + 16.0f;
				}
				if (ySpeed == 0 || xSpeed != 0) {
					pos.Y = std::floor(pos.Y / 32.0f) * 32.0f + Player::TubeSnapY;
				}
				player->MoveInstantly(pos, Actors::MoveType::Absolute | Actors::MoveType::Force);
				player->ResetPathTracking();
			}

			player->SetState(Actors::ActorState::CollideWithTileset, !noclip);
			if (noclip || isReforged) {
				player->SetState(Actors::ActorState::ApplyGravitation, false);
			} else {
				player->SetState(Actors::ActorState::ApplyGravitation, true);
			}
			player->_inTubeTime = (noclip ? 600.0f : Player::TubeControlTime);
			// The rise decays at the held rate whatever the jump key did or does, as a spring's (measured)
			player->_jumpReleased = false;
			player->_riseFromFloatUp = false;
			player->_riseOwnedByJump = false;
			player->_isSpring = (ySpeed < 0);
			player->_tubeHeldSpeedY = std::min(player->_speed.Y, 0.0f);
			player->_tubeHeldTimeLeft = 140.0f / Player::LegacyFrameRateScale;
		}
		void jjPLAYER::poleSpin(float xSpeed, float ySpeed, std::uint32_t delay) {
			noop();
		}
		void jjPLAYER::spring(float xSpeed, float ySpeed, bool keepZeroSpeeds, bool sample) {
			if (_player == nullptr || (xSpeed == 0.0f && ySpeed == 0.0f)) {
				return;
			}
			// As touching a spring of the speeds of the original, the axis of a zero speed keeps the speed if asked
			auto* levelHandler = _player->_levelHandler;
			Vector2f force(
				xSpeed != 0.0f ? std::copysign(Actors::Environment::Spring::GetStrengthOfLegacySpeed(levelHandler, std::abs(xSpeed), true), xSpeed) : 0.0f,
				ySpeed != 0.0f ? std::copysign(Actors::Environment::Spring::GetStrengthOfLegacySpeed(levelHandler, std::abs(ySpeed), false), ySpeed) : 0.0f);
			bool removeSpecialMove = false;
			_player->OnHitSpring(_player->_pos, force, keepZeroSpeeds && xSpeed == 0.0f, keepZeroSpeeds && ySpeed == 0.0f, removeSpecialMove);
			_hasLaunchSpeed[0] = _hasLaunchSpeed[1] = false;
			if (_levelScriptLoader->_objectBehaviorDepth == 0) {
				// Launched in the phase of the players, the next tick sees it capped already
				_seenSpringLaunches = _player->_springLaunchCount;
			}
			if (removeSpecialMove) {
				_player->_controllable = true;
				_player->EndDamagingMove();
			}
			if (sample) {
				_levelScriptLoader->PlaySample(_player->_pos, sSPRING_SPRING1, 63, 0, false);
			}
		}

		bool jjPLAYER::get_isConnecting() const {
			// A client that hasn't finished joining the level of the server yet
#if defined(WITH_MULTIPLAYER)
			if (auto peer = GetPlayerPeer(_player)) {
				using Multiplayer::PeerLevelState;
				return (peer->RemotePeer && peer->LevelState != PeerLevelState::Spectating &&
					peer->LevelState != PeerLevelState::PlayerReady && peer->LevelState != PeerLevelState::PlayerSpawned);
			}
#endif
			return false;
		}
		bool jjPLAYER::get_isIdle() const {
			// Only a server of JJ2+ that has no player in the level is idle, a server of this game has no player then
			return false;
		}
		bool jjPLAYER::get_isOut() const {
			return GetPlayerModeInfo(_levelScriptLoader, _player, _remotePlayerID).Out;
		}
		bool jjPLAYER::get_isSpectating() const {
			// By choice or by `/forcespectate`, not one that is out of the game
#if defined(WITH_MULTIPLAYER)
			if (auto peer = GetPlayerPeer(_player)) {
				return ((peer->IsSpectating & Multiplayer::SpectateMode::Mask) != Multiplayer::SpectateMode::None && !get_isOut());
			}
#endif
			return false;
		}
		bool jjPLAYER::get_isInGame() const {
			if (_player == nullptr) {
				return (GetRemoteActor() != nullptr);
			}
			return (!get_isConnecting() && !get_isIdle() && !get_isOut() && !get_isSpectating());
		}

		String jjPLAYER::get_name() const {
#if defined(WITH_MULTIPLAYER)
			if (auto peer = GetPlayerPeer(_player)) {
				return peer->PlayerName;
			}
			if (const auto* remote = GetRemoteInfo(_levelScriptLoader, _remotePlayerID)) {
				return remote->Name;
			}
#endif
			if (_player == nullptr) {
				return {};
			}
			return (!_nameOverride.empty() ? _nameOverride : PreferencesCache::GetEffectivePlayerName());
		}
		String jjPLAYER::get_nameUnformatted() const {
			// Without the color codes of JJ2 (`|` steps to the next color)
			String name = get_name();
			std::size_t length = 0;
			for (std::size_t i = 0; i < name.size(); i++) {
				if (name[i] != '|') {
					name[length++] = name[i];
				}
			}
			return String(name.prefix(length));
		}
		bool jjPLAYER::setName(const String& name) {
			// Only a player of a game without a server, the name of a player in multiplayer is the one it joined with
#if defined(WITH_MULTIPLAYER)
			if (GetPlayerPeer(_player) != nullptr) {
				return false;
			}
#endif
			if (_player == nullptr || name.empty()) {
				return false;
			}
			_nameOverride = name;
			return true;
		}
		std::int8_t jjPLAYER::get_light() const {
			return _light;
		}
		std::int8_t jjPLAYER::set_light(std::int8_t value) {
			_light = value;
			UpdateDrawOverride();
			return value;
		}
		std::uint32_t jjPLAYER::get_fur() const {
			if (_player == nullptr) {
#if defined(WITH_MULTIPLAYER)
				if (const auto* remote = GetRemoteInfo(_levelScriptLoader, _remotePlayerID)) {
					return remote->FurColor;
				}
#endif
				return _absentFur;
			}
			// The engine packs one fur-section start index per byte, matching the JJ2+ 4-byte fur model
			return _player->_furColor;
		}
		std::uint32_t jjPLAYER::set_fur(std::uint32_t value) {
			if (_player == nullptr) {
				return {};
			}
			_player->_furColor = value;
			_player->RefreshColorPalette();
			return value;
		}
		void jjPLAYER::getFur(std::uint8_t& a, std::uint8_t& b, std::uint8_t& c, std::uint8_t& d) const {
			std::uint32_t fur = get_fur();
			a = (std::uint8_t)(fur & 0xFF);
			b = (std::uint8_t)((fur >> 8) & 0xFF);
			c = (std::uint8_t)((fur >> 16) & 0xFF);
			d = (std::uint8_t)((fur >> 24) & 0xFF);
		}
		void jjPLAYER::setFur(std::uint8_t a, std::uint8_t b, std::uint8_t c, std::uint8_t d) {
			if (_player == nullptr) {
				// Scripts keep furs of players that aren't in the game to draw rabbits in them (SPRITE::PLAYER)
				_absentFur = (std::uint32_t)a | ((std::uint32_t)b << 8) | ((std::uint32_t)c << 16) | ((std::uint32_t)d << 24);
				auto& resolver = ContentResolver::Get();
				if (!resolver.IsHeadless()) {
					std::int32_t offset = resolver.AcquirePaletteOffset(_absentFur, PlayerType::Jazz);
					if (_absentPaletteOffset >= 0) {
						resolver.ReleasePaletteOffset(_absentPaletteOffset);
					}
					_absentPaletteOffset = offset;
				}
				return;
			}
			_player->_furColor = (std::uint32_t)a | ((std::uint32_t)b << 8) | ((std::uint32_t)c << 16) | ((std::uint32_t)d << 24);
			_player->RefreshColorPalette();
		}

		bool jjPLAYER::get_noFire() const {
			if (_player == nullptr) {
				return {};
			}
			return !_player->_weaponAllowed;
		}
		bool jjPLAYER::set_noFire(bool value) {
			if (_player == nullptr) {
				return {};
			}
			if (_player->_weaponAllowed == value) {
				_player->_weaponAllowed = !value;
				ForwardChange(ScriptPlayerChange::NoFire, std::int32_t(value ? 1 : 0));
			}
			return value;
		}
		bool jjPLAYER::get_antiGrav() const {
			if (_player == nullptr) {
				return {};
			}
			return _player->IsGravityFlipped();
		}
		bool jjPLAYER::set_antiGrav(bool value) {
			if (_player == nullptr) {
				return {};
			}
			_player->SetGravityFlipped(value);
			return value;
		}
		void jjPLAYER::SetMaxHealth(std::int32_t value) {
			if (_player == nullptr || value <= 0) {
				return;
			}
			bool wasFull = (_player->_health > 0 && _player->_health >= _player->_maxHealth);
			_player->_maxHealth = value;
			if (_player->_health > 0 && (wasFull || _player->_health > value)) {
				_player->_health = value;
			}
		}
		bool jjPLAYER::get_invisibility() const {
			return _invisible;
		}
		bool jjPLAYER::set_invisibility(bool value) {
			if (_player == nullptr) {
				// Of a player of another machine only here
				_invisible = (value && _remotePlayerID >= 0);
				UpdateDrawOverride();
				return _invisible;
			}
			_invisible = value;
			_player->_scriptHidesName = value;
			UpdateDrawOverride();
			ForwardChange(ScriptPlayerChange::Invisibility, std::int32_t(value ? 1 : 0));
			return value;
		}
		bool jjPLAYER::get_noclipMode() const {
			if (_player == nullptr) {
				return {};
			}
			return !_player->GetState(Actors::ActorState::CollideWithTileset);
		}
		bool jjPLAYER::set_noclipMode(bool value) {
			if (_player == nullptr) {
				return {};
			}
			// Toggles tileset collision so the player can pass through level geometry, and gravity, a player in noclip mode keeps
			// the speed it has (a burger booth makes the player rise slowly by it)
			bool wasNoclip = !_player->GetState(Actors::ActorState::CollideWithTileset);
			_player->SetState(Actors::ActorState::CollideWithTileset | Actors::ActorState::ApplyGravitation, !value);
			if (wasNoclip && !value && _levelScriptLoader->_inLevelTick && _levelScriptLoader->_objectBehaviorDepth == 0) {
				// As measured in JJ2+, leaving it brings back the speeds the player had when the tick began (what the script set
				// before is lost, a loop of tubes launching the player out), the player rolls on uncapped for 9 ticks after it,
				// whatever `ballTime` becomes, and `ballTime` reads 9 then
				_player->_speed = _tickStartSpeed;
				CatchUpTickStart(0);
				CatchUpTickStart(1);
				// From the start of the tick, as its speeds (see GetTickShift())
				_player->_noclipCarryLeft = std::max(NoclipCarryTicks * FrameTimer::FramesPerSecond / 70.0f - _levelScriptLoader->GetTickLagFrames(), 0.0f);
				std::int32_t tick = _levelScriptLoader->GetGameTick();
				if (_ballTime - (tick - _ballTimeTick) < NoclipCarryTicks) {
					_ballTime = NoclipCarryTicks;
					_ballTimeTick = tick;
				}
			}
			ForwardChange(ScriptPlayerChange::NoclipMode, std::int32_t(value ? 1 : 0));
			return value;
		}
		std::uint8_t jjPLAYER::get_lighting() const {
			if (_player == nullptr) {
				return {};
			}
			// The ambient light of the view of the player, 100 is full light as in JJ2 (see the converter of LIGHT_SET)
			return (std::uint8_t)std::clamp(_levelScriptLoader->_levelHandler->GetAmbientLight(_player) * 100.0f + 0.5f, 0.0f, 255.0f);
		}
		std::uint8_t jjPLAYER::set_lighting(std::uint8_t value) {
			if (_player == nullptr) {
				return {};
			}
			_levelScriptLoader->_levelHandler->SetAmbientLight(_player, value / 100.0f);
			return value;
		}
		std::uint8_t jjPLAYER::resetLight() {
			if (_player == nullptr) {
				return {};
			}
			_levelScriptLoader->_levelHandler->SetAmbientLight(_player, _levelScriptLoader->_levelHandler->GetDefaultAmbientLight());
			return get_lighting();
		}

		bool jjPLAYER::get_playerKeyLeftPressed() {
			if (_player == nullptr) {
				return {};
			}
			return _player->_levelHandler->PlayerActionPressed(_player, PlayerAction::Left);
		}
		bool jjPLAYER::get_playerKeyRightPressed() {
			if (_player == nullptr) {
				return {};
			}
			return _player->_levelHandler->PlayerActionPressed(_player, PlayerAction::Right);
		}
		bool jjPLAYER::get_playerKeyUpPressed() {
			if (_player == nullptr) {
				return {};
			}
			return _player->_levelHandler->PlayerActionPressed(_player, PlayerAction::Up);
		}
		bool jjPLAYER::get_playerKeyDownPressed() {
			if (_player == nullptr) {
				return {};
			}
			return _player->_levelHandler->PlayerActionPressed(_player, PlayerAction::Down);
		}
		bool jjPLAYER::get_playerKeyFirePressed() {
			if (_player == nullptr) {
				return {};
			}
			return _player->_levelHandler->PlayerActionPressed(_player, PlayerAction::Fire);
		}
		bool jjPLAYER::get_playerKeySelectPressed() {
			if (_player == nullptr) {
				return {};
			}
			return _player->_levelHandler->PlayerActionPressed(_player, PlayerAction::ChangeWeapon);
		}
		bool jjPLAYER::get_playerKeyJumpPressed() {
			if (_player == nullptr) {
				return {};
			}
			return _player->_levelHandler->PlayerActionPressed(_player, PlayerAction::Jump);
		}
		bool jjPLAYER::get_playerKeyRunPressed() {
			if (_player == nullptr) {
				return {};
			}
			return _player->_levelHandler->PlayerActionPressed(_player, PlayerAction::Run);
		}
		bool jjPLAYER::set_playerKeyLeftPressed(bool value) {
			if (_player == nullptr) {
				return {};
			}
			ScriptLoader::FromActiveContext<LevelScriptLoader>()->OverridePlayerInput(_player, PlayerAction::Left, value);
			return value;
		}
		bool jjPLAYER::set_playerKeyRightPressed(bool value) {
			if (_player == nullptr) {
				return {};
			}
			ScriptLoader::FromActiveContext<LevelScriptLoader>()->OverridePlayerInput(_player, PlayerAction::Right, value);
			return value;
		}
		bool jjPLAYER::set_playerKeyUpPressed(bool value) {
			if (_player == nullptr) {
				return {};
			}
			ScriptLoader::FromActiveContext<LevelScriptLoader>()->OverridePlayerInput(_player, PlayerAction::Up, value);
			return value;
		}
		bool jjPLAYER::set_playerKeyDownPressed(bool value) {
			if (_player == nullptr) {
				return {};
			}
			// JJ2+ has one key for both, it buttstomps in the air
			auto* levelScripts = ScriptLoader::FromActiveContext<LevelScriptLoader>();
			levelScripts->OverridePlayerInput(_player, PlayerAction::Down, value);
			levelScripts->OverridePlayerInput(_player, PlayerAction::Buttstomp, value);
			return value;
		}
		bool jjPLAYER::set_playerKeyFirePressed(bool value) {
			if (_player == nullptr) {
				return {};
			}
			ScriptLoader::FromActiveContext<LevelScriptLoader>()->OverridePlayerInput(_player, PlayerAction::Fire, value);
			return value;
		}
		bool jjPLAYER::set_playerKeySelectPressed(bool value) {
			if (_player == nullptr) {
				return {};
			}
			ScriptLoader::FromActiveContext<LevelScriptLoader>()->OverridePlayerInput(_player, PlayerAction::ChangeWeapon, value);
			return value;
		}
		bool jjPLAYER::set_playerKeyJumpPressed(bool value) {
			if (_player == nullptr) {
				return {};
			}
			ScriptLoader::FromActiveContext<LevelScriptLoader>()->OverridePlayerInput(_player, PlayerAction::Jump, value);
			return value;
		}
		bool jjPLAYER::set_playerKeyRunPressed(bool value) {
			if (_player == nullptr) {
				return {};
			}
			ScriptLoader::FromActiveContext<LevelScriptLoader>()->OverridePlayerInput(_player, PlayerAction::Run, value);
			return value;
		}

		bool jjPLAYER::get_powerup(std::uint8_t number) {
			std::int32_t index = ToWeaponIndex(_player, number);
			if (_player == nullptr || index < 0) {
				return false;
			}
			return (_player->_inventory.WeaponUpgrades[index] & 0x01) == 0x01;
		}
		bool jjPLAYER::set_powerup(std::uint8_t number, bool value) {
			std::int32_t index = ToWeaponIndex(_player, number);
			if (_player == nullptr || index < 0) {
				return false;
			}
			// The rest of the bits are the fast fire of the blaster (see get_fastfire())
			std::uint8_t& upgrades = _player->_inventory.WeaponUpgrades[index];
			std::uint8_t prevUpgrades = upgrades;
			upgrades = std::uint8_t((upgrades & ~0x01) | (value ? 0x01 : 0x00));
			if (upgrades != prevUpgrades) {
				ForwardState(ForwardedState::WeaponUpgrades, index);
			}
			return value;
		}
		std::int32_t jjPLAYER::get_ammo(std::uint8_t number) const {
			std::int32_t index = ToWeaponIndex(_player, number);
			if (_player == nullptr || index < 0) {
				return 0;
			}
			// In 1/256 units, UINT16_MAX is unlimited: JJ2+ doesn't count the blaster's, the others keep their count
			std::uint16_t ammo = _player->_inventory.WeaponAmmo[index];
			if (ammo == UINT16_MAX) {
				return _infiniteAmmo[index];
			}
			return ammo / 256;
		}
		std::int32_t jjPLAYER::set_ammo(std::uint8_t number, std::int32_t value) {
			std::int32_t index = ToWeaponIndex(_player, number);
			if (_player == nullptr || index < 0) {
				return value;
			}
			// A weapon of `jjWEAPON::infinite` that the player has gets the unlimited ammo the HUD shows as such
			std::uint16_t& ammo = _player->_inventory.WeaponAmmo[index];
			std::uint16_t prevAmmo = ammo;
			// As measured in JJ2+, it can be more than the player could collect
			std::int32_t count = std::clamp<std::int32_t>(value, 0, UINT16_MAX / 256 - 1);
			if (_levelScriptLoader->GetWeapon(std::uint8_t(index + 1))->Infinite) {
				if (count > 0) {
					ammo = UINT16_MAX;
					_infiniteAmmo[index] = std::uint16_t(count);
				} else if (index != std::int32_t(WeaponType::Blaster)) {
					ammo = 0;
				} else {
					_infiniteAmmo[index] = 0;
				}
			} else {
				ammo = std::uint16_t(count * 256);
			}
			// A pickup of a script runs on the server, the client of the player has to know of the ammo to fire it
			if (ammo != prevAmmo) {
				ForwardState(ForwardedState::WeaponAmmo, index);
			}
			return value;
		}

		bool jjPLAYER::offsetPosition(std::int32_t xPixels, std::int32_t yPixels) {
			if (_player == nullptr) {
				return {};
			}

			Vector2f pos = _player->GetPos();
			_player->WarpToPosition(Vector2f(pos.X + xPixels, pos.Y + yPixels), WarpFlags::Fast);
			return true;
		}
		bool jjPLAYER::warpToTile(std::int32_t xTile, std::int32_t yTile, bool fast) {
			if (_player == nullptr) {
				return {};
			}

			// As measured in JJ2+, at the top left corner of the tile, half a pixel above it
			_player->WarpToPosition(Vector2f(float(xTile * TileSet::DefaultTileSize), float(yTile * TileSet::DefaultTileSize) - 0.5f - PlayerOffsetY),
				fast ? WarpFlags::Fast : WarpFlags::Default);
			return true;
		}
		bool jjPLAYER::warpToID(std::uint8_t warpID, bool fast) {
			if (_player == nullptr) {
				return {};
			}

			auto events = _levelScriptLoader->_levelHandler->EventMap();
			Vector2f c = events->GetWarpTarget(warpID);
			if (c.X >= 0.0f && c.Y >= 0.0f) {
				_player->_warpingTo = std::int32_t(warpID) + 1;
				_player->WarpToPosition(c, fast ? WarpFlags::Fast : WarpFlags::Default);
				// As in JJ2+, the script sees the warp right away, not first in the next tick
				this->warpID = GetWarpID();
				return true;
			}
			return false;
		}

		std::uint32_t jjPLAYER::morph(bool rabbitsOnly, bool morphEffect) {
			if (_player == nullptr) {
				return {};
			}
			static const PlayerType Order[] = { PlayerType::Jazz, PlayerType::Spaz, PlayerType::Lori, PlayerType::Bird, PlayerType::Frog };
			std::int32_t count = (rabbitsOnly ? 3 : std::int32_t(arraySize(Order)));
			PlayerType current = (_player->_playerType == PlayerType::Bird2 ? PlayerType::Bird : _player->_playerType);
			std::int32_t index = -1;
			for (std::int32_t i = 0; i < std::int32_t(arraySize(Order)); i++) {
				if (Order[i] == current) {
					index = i;
					break;
				}
			}
			bool isTSF = _levelScriptLoader->IsTSF();
			// A character whose sprites aren't available is skipped
			for (std::int32_t i = 1; i <= count; i++) {
				PlayerType next = (index >= count ? Order[i - 1] : Order[(index + i) % count]);
				if ((next == PlayerType::Lori && !isTSF) || next == _player->_playerType) {
					continue;
				}
				if (morphEffect ? _player->MorphTo(next) : _player->MorphToInstantly(next)) {
					break;
				}
			}
			return PlayerTypeToChar(_player->_playerType, isTSF);
		}
		std::uint32_t jjPLAYER::morphTo(std::uint32_t charNew, bool morphEffect) {
			if (_player == nullptr) {
				return {};
			}
			PlayerType playerType = CharToPlayerType(charNew);
			// The player stays as it is if the character's sprites aren't available (the bird in the shareware data)
			if (playerType != PlayerType::None) {
				if (morphEffect) {
					_player->MorphTo(playerType);
				} else {
					_player->MorphToInstantly(playerType);
				}
			}
			return PlayerTypeToChar(_player->_playerType);
		}
		std::uint32_t jjPLAYER::revertMorph(bool morphEffect) {
			if (_player == nullptr) {
				return {};
			}
			// JJ2+ reverts to charOrig, the same as a Revert Morph area does
			if (morphEffect) {
				_player->MorphTo(_player->_playerTypeOriginal);
			} else {
				_player->MorphToInstantly(_player->_playerTypeOriginal);
			}
			return PlayerTypeToChar(_player->_playerType);
		}
		std::uint32_t jjPLAYER::get_charCurr() const {
			if (!isActive) {
				return {};
			}
			return PlayerTypeToChar(GetCurrentPlayerType(), _levelScriptLoader->IsTSF());
		}
		std::uint32_t jjPLAYER::get_charOrig() const {
			if (!isActive) {
				return {};
			}
			return PlayerTypeToChar(_player != nullptr ? _player->_playerTypeOriginal : GetCurrentPlayerType());
		}
		std::uint32_t jjPLAYER::set_charOrig(std::uint32_t value) {
			if (_player == nullptr) {
				return {};
			}
			PlayerType playerType = CharToPlayerType(value);
			// Only a rabbit can be what the player reverts to, a temporary form is never anyone's original character
			if (playerType == PlayerType::Jazz || playerType == PlayerType::Spaz || playerType == PlayerType::Lori) {
				if (_player->_playerTypeOriginal != playerType) {
					_player->_playerTypeOriginal = playerType;
					ForwardChange(ScriptPlayerChange::OriginalCharacter, std::int32_t(playerType));
				}
			}
			return value;
		}

		void jjPLAYER::kill() {
			if (_player == nullptr) {
				return;
			}
			if (_levelScriptLoader->IsScriptOfServer()) {
				RequestHurt(INT32_MAX, true, nullptr);
				return;
			}
			_player->TakeDamage(INT32_MAX, 0.0f, true);
		}
		bool jjPLAYER::hurt(std::int8_t damage, bool forceHurt, jjPLAYER* attacker) {
			if (_player == nullptr) {
				return {};
			}
			if (_levelScriptLoader->IsScriptOfServer()) {
				return RequestHurt(damage, forceHurt, attacker);
			}
#if defined(WITH_MULTIPLAYER)
			// Hit by the other one as by its bullet, which gets the roast then
			auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
			if (mpHandler != nullptr && attacker != nullptr && attacker->_player != nullptr && attacker != this &&
				!mpHandler->SetPlayerAttacker(_player, attacker->_player)) {
				return false;
			}
#endif
			// Whether the player was hurt, scripts act on it (bombs explode then) - one blinking after
			// a hit is hurt only when forced
			if (forceHurt && _player->_invulnerableTime > 0.0f) {
				_player->_invulnerableTime = 0.0f;
				_player->SetState(Actors::ActorState::IsInvulnerable, false);
			}
			std::int32_t health = _player->GetHealth();
			_player->TakeDamage(damage);
			return (_player->GetHealth() < health);
		}

		std::uint32_t jjPLAYER::get_timerState() const {
			return _timerState;
		}
		bool jjPLAYER::get_timerPersists() const {
			return _timerPersists;
		}
		bool jjPLAYER::set_timerPersists(bool value) {
			_timerPersists = value;
			return value;
		}
		std::uint32_t jjPLAYER::timerStart(std::int32_t ticks, bool startPaused) {
			_timerLeft = (float)ticks * FrameTimer::FramesPerSecond / 70;
			_timerState = (startPaused ? 2 : 1);
			_timerModule = _levelScriptLoader->GetCurrentModuleIndex();
			return _timerState;
		}
		std::uint32_t jjPLAYER::timerPause() {
			// Only a started timer pauses, a stopped one stays stopped
			if (_timerState == 1) { // STARTED
				_timerState = 2; // PAUSED
			}
			return _timerState;
		}
		std::uint32_t jjPLAYER::timerResume() {
			if (_timerState == 2) { // PAUSED
				_timerState = 1; // STARTED
			}
			return _timerState;
		}
		std::uint32_t jjPLAYER::timerStop() {
			_timerLeft = 0.0f;
			_timerState = 0; // STOPPED
			return _timerState;
		}
		std::int32_t jjPLAYER::get_timerTime() const {
			std::int32_t jjTicksLeft = (std::int32_t)(_timerLeft * 70 / FrameTimer::FramesPerSecond);
			return jjTicksLeft;
		}
		std::int32_t jjPLAYER::set_timerTime(std::int32_t value) {
			_timerLeft = (float)value * FrameTimer::FramesPerSecond / 70;
			return value;
		}
		void jjPLAYER::timerFunction(const String& functionName) {
			asIScriptModule* module = _levelScriptLoader->_modules[_levelScriptLoader->GetCurrentModuleIndex()].Module;
			asIScriptFunction* func = (module != nullptr ? module->GetFunctionByName(String::nullTerminatedView(functionName).data()) : nullptr);
			if (func != nullptr) {
				func->AddRef();
			}
			SetTimerCallback(func);
		}
		void jjPLAYER::timerFunctionPtr(void* function) {
			// A handle passed to the application comes with a reference of its own
			SetTimerCallback(static_cast<asIScriptFunction*>(function));
		}
		void jjPLAYER::timerFunctionFuncPtr(void* function) {
			SetTimerCallback(static_cast<asIScriptFunction*>(function));
		}
		void jjPLAYER::SetTimerCallback(asIScriptFunction* function) {
			// Released last, a delegate releases its object and the destructor of that can set the callback again
			auto* previous = static_cast<asIScriptFunction*>(std::exchange(_timerCallback, function));
			if (previous != nullptr) {
				previous->Release();
			}
		}

		bool jjPLAYER::activateBoss(bool activate) {
			if (_player == nullptr) {
				return {};
			}
			if (!activate) {
				bossActive = false;
				return true;
			}

			_bossLostByDeath = false;
			_levelScriptLoader->_levelHandler->BroadcastTriggeredEvent(_player, EventType::AreaActivateBoss, nullptr);
			return true;
		}
		bool jjPLAYER::limitXScroll(std::uint16_t left, std::uint16_t width) {
			if (_player == nullptr) {
				return {};
			}

			std::int32_t leftPx = left * Tiles::TileSet::DefaultTileSize, widthPx = width * Tiles::TileSet::DefaultTileSize;
#if defined(WITH_MULTIPLAYER)
			// Only the view of this player, not of all as in a boss fight of the game
			if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler())) {
				mpHandler->LimitCameraViewOfPlayer(_player, leftPx, widthPx);
				return true;
			}
#endif
			_levelScriptLoader->_levelHandler->LimitCameraView(_player, _player->_pos, leftPx, widthPx);
			return true;
		}
		// An axis given by a bool is let go of if it's true, and left as it is otherwise
		void jjPLAYER::cameraFreezeFF(float xPixel, float yPixel, bool centered, bool instant) {
			if (_player == nullptr) {
				return;
			}
			_levelScriptLoader->_levelHandler->OverrideCameraView(_player, CameraOverride::Fix, xPixel, CameraOverride::Fix, yPixel, centered, instant);
		}
		void jjPLAYER::cameraFreezeBF(bool xUnfreeze, float yPixel, bool centered, bool instant) {
			if (_player == nullptr) {
				return;
			}
			_levelScriptLoader->_levelHandler->OverrideCameraView(_player, xUnfreeze ? CameraOverride::Follow : CameraOverride::Keep, 0.0f,
				CameraOverride::Fix, yPixel, centered, instant);
		}
		void jjPLAYER::cameraFreezeFB(float xPixel, bool yUnfreeze, bool centered, bool instant) {
			if (_player == nullptr) {
				return;
			}
			_levelScriptLoader->_levelHandler->OverrideCameraView(_player, CameraOverride::Fix, xPixel,
				yUnfreeze ? CameraOverride::Follow : CameraOverride::Keep, 0.0f, centered, instant);
		}
		void jjPLAYER::cameraFreezeBB(bool xUnfreeze, bool yUnfreeze, bool centered, bool instant) {
			if (_player == nullptr) {
				return;
			}
			_levelScriptLoader->_levelHandler->OverrideCameraView(_player, xUnfreeze ? CameraOverride::Follow : CameraOverride::Keep, 0.0f,
				yUnfreeze ? CameraOverride::Follow : CameraOverride::Keep, 0.0f, centered, instant);
		}
		void jjPLAYER::cameraUnfreeze(bool instant) {
			if (_player == nullptr) {
				return;
			}
			_levelScriptLoader->_levelHandler->OverrideCameraView(_player, CameraOverride::Follow, 0.0f, CameraOverride::Follow, 0.0f, false, instant);
		}
		void jjPLAYER::showText(const String& text, std::uint32_t size) {
			// In the colors and the encoding of the texts of the level, as JJ2+ shows them
			auto recodedText = Compatibility::JJ2Strings::RecodeString(text);
			_levelScriptLoader->ShowLevelText(recodedText, size, _player);
		}
		void jjPLAYER::showTextByID(std::uint32_t textID, std::uint32_t offset, std::uint32_t size) {
			auto text = _levelScriptLoader->_levelHandler->GetLevelText(textID, offset, '|');
			_levelScriptLoader->ShowLevelText(text, size, _player);
		}

		// FLIGHT::NONE is 0, FLYCARROT 1 (any copter) and AIRBOARD -1
		std::uint32_t jjPLAYER::get_fly() const {
			if (_player == nullptr) {
				return 0;
			}
			switch (_player->GetModifier()) {
				case Actors::Player::Modifier::Airboard: return UINT32_MAX;
				case Actors::Player::Modifier::Copter:
				case Actors::Player::Modifier::LizardCopter: return 1;
				default: return 0;
			}
		}
		std::uint32_t jjPLAYER::set_fly(std::uint32_t value) {
			if (_player == nullptr) {
				return value;
			}
			_player->SetModifier(value == UINT32_MAX ? Actors::Player::Modifier::Airboard
				: (value == 1 ? Actors::Player::Modifier::Copter : Actors::Player::Modifier::None));
			return value;
		}

		std::int32_t jjPLAYER::fireBulletDirection(std::uint8_t gun, bool depleteAmmo, bool requireAmmo, std::uint32_t direction) {
			// As measured in JJ2+: right and left turn the player that way, the current one is up while looking up
			if (_player == nullptr) {
				return 0;
			}
			constexpr float HalfPi = 1.5707963f;
			float angle;
			switch (direction) {
				case dirRIGHT: _player->SetFacingLeft(false); angle = HalfPi; break;
				case dirLEFT: _player->SetFacingLeft(true); angle = 3.0f * HalfPi; break;
				case dirUP: angle = 0.0f; break;
				default: {
					bool lookingUp = ((_player->_currentAnimation->State & AnimState::Lookup) == AnimState::Lookup);
					angle = (lookingUp ? 0.0f : (_player->IsFacingLeft() ? 3.0f * HalfPi : HalfPi));
					break;
				}
			}
			return fireBulletAngle(gun, depleteAmmo, requireAmmo, angle);
		}

		template<typename T>
		Actors::ActorBase* jjPLAYER::FireAimedNativeShot(WeaponType weaponType, float aimAngle) {
			// The shot of the game turned to the angle (0 up, clockwise), the side it goes to is the side it faces
			Vector3i initialPos;
			Vector2f gunspotPos;
			float angle;
			_player->GetFirePointAndAngle(initialPos, gunspotPos, angle);
			float x = std::sin(aimAngle), y = -std::cos(aimAngle);
			bool left = (x < -0.0001f || (std::abs(x) <= 0.0001f && _player->IsFacingLeft()));
			float shotAngle = (left ? std::atan2(-y, -x) : std::atan2(y, x));

			std::uint8_t shotParams[1] = { _player->_inventory.WeaponUpgrades[(std::int32_t)weaponType] };
			std::shared_ptr<T> shot = std::make_shared<T>();
			shot->OnActivated(Actors::ActorActivationDetails(_player->_levelHandler, initialPos, shotParams));
			shot->OnFire(_player->shared_from_this(), gunspotPos, _player->_speed, shotAngle, left);
			_player->_levelHandler->AddActor(shot);
			return shot.get();
		}

		std::int32_t jjPLAYER::fireBulletAngle(std::uint8_t gun, bool depleteAmmo, bool requireAmmo, float angle) {
			// At the angle as measured in JJ2+ (0 up, clockwise)
			if (_player == nullptr) {
				return 0;
			}
			std::int32_t index = (gun == 0 ? std::int32_t(_player->_currentWeapon) : ToWeaponIndex(gun));
			if (index < 0 || index >= std::int32_t(WeaponType::Count)) {
				return 0;
			}
			WeaponType weaponType = WeaponType(index);
			auto& ammo = _player->_inventory.WeaponAmmo[index];
			bool infinite = (weaponType == WeaponType::Blaster || ammo == UINT16_MAX);
			// The blaster's count is never spent, but JJ2+ still refuses it at 0
			if (requireAmmo && (weaponType == WeaponType::Blaster ? get_ammo(std::uint8_t(index + 1)) <= 0 : (!infinite && ammo < 256))) {
				return 0;
			}
			constexpr float TwoPi = 6.2831853f;
			angle = std::fmod(angle, TwoPi);
			if (angle < 0.0f) {
				angle += TwoPi;
			}
			Actors::ActorBase* shot = nullptr;
			ScriptedFire::FlagsType fireFlags = ScriptedFire::FlagsType::FromScript;
			if (depleteAmmo) {
				fireFlags |= ScriptedFire::FlagsType::DepleteAmmo;
			}
			if (requireAmmo) {
				fireFlags |= ScriptedFire::FlagsType::RequireAmmo;
			}
			bool firedByServer = false;
#if defined(WITH_MULTIPLAYER)
			// The server fires the shots of the game for a client, they come back as its objects
			auto* mpHandler = runtime_cast<Jazz2::Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
			if (mpHandler != nullptr && !mpHandler->IsServer() && !_levelScriptLoader->IsScriptedWeapon(weaponType)) {
				ScriptedFire fire = {};
				fire.Weapon = weaponType;
				fire.Flags = fireFlags | ScriptedFire::FlagsType::Native;
				fire.AimAngle = angle;
				fire.OwnerPos = _player->_pos;
				mpHandler->HandleScriptedFire(_player, fire, _levelScriptLoader->_objectBehaviorDepth > 0);
				firedByServer = true;
			}
#endif
			// Fired by the server, the ammo and the wait still go as for a shot fired here
			if (!firedByServer && !FireScriptedWeapon(weaponType, angle, &shot, std::uint8_t(fireFlags))) {
				switch (weaponType) {
					case WeaponType::Blaster: shot = FireAimedNativeShot<Actors::Weapons::BlasterShot>(weaponType, angle); break;
					case WeaponType::Bouncer: shot = FireAimedNativeShot<Actors::Weapons::BouncerShot>(weaponType, angle); break;
					case WeaponType::Freezer: shot = FireAimedNativeShot<Actors::Weapons::FreezerShot>(weaponType, angle); break;
					case WeaponType::Seeker: shot = FireAimedNativeShot<Actors::Weapons::SeekerShot>(weaponType, angle); break;
					case WeaponType::RF: shot = FireAimedNativeShot<Actors::Weapons::RFShot>(weaponType, angle); break;
					case WeaponType::Toaster: shot = FireAimedNativeShot<Actors::Weapons::ToasterShot>(weaponType, angle); break;
					case WeaponType::Pepper: shot = FireAimedNativeShot<Actors::Weapons::PepperShot>(weaponType, angle); break;
					case WeaponType::Electro: shot = FireAimedNativeShot<Actors::Weapons::ElectroShot>(weaponType, angle); break;
					default: noop(); break;
				}
			}
			if (shot == nullptr && !firedByServer) {
				return 0;
			}
			if (depleteAmmo && !infinite) {
				std::uint16_t prevAmmo = ammo;
				ammo -= std::min<std::uint16_t>(ammo, _levelScriptLoader->GetWeapon(index + 1)->GetAmmoCost());
				ForwardState(ForwardedState::WeaponAmmo, index);
				if (_stateReport != nullptr) {
					// The server spends it for the shot too
					_stateReport->Captured[std::int32_t(ReportedState::Ammo) + index] -= prevAmmo - ammo;
				}
			}
			// The weapon waits for the next shot as after one the player fired (see Player::FireCurrentWeapon())
			_player->_weaponCooldown = std::max(_player->_weaponCooldown, _player->GetFastFireIntervalFrames());
			if (shot == nullptr) {
				return 0;
			}
			jjOBJ* obj = _levelScriptLoader->GetObjectView(shot);
			return (obj != nullptr ? obj->objectID : 0);
		}

		// The top left corner of the view, as JJ2+ has it - the layer coordinate of the sprite layer there (see GetLayerPositionInView())
		float jjPLAYER::get_cameraX() const {
			if (_player == nullptr) {
				return {};
			}
			return _levelScriptLoader->GetPlayerCameraPosition(_player).X;
		}
		float jjPLAYER::get_cameraY() const {
			if (_player == nullptr) {
				return {};
			}
			return _levelScriptLoader->GetPlayerCameraPosition(_player).Y;
		}
		std::int32_t jjPLAYER::get_deaths() const {
			return GetPlayerModeInfo(_levelScriptLoader, _player, _remotePlayerID).Deaths;
		}

		bool jjPLAYER::get_isJailed() const {
			return GetPlayerModeInfo(_levelScriptLoader, _player, _remotePlayerID).Jailed;
		}
		bool jjPLAYER::get_isZombie() const {
			return GetPlayerModeInfo(_levelScriptLoader, _player, _remotePlayerID).Zombie;
		}
		std::int32_t jjPLAYER::get_lrsLives() const {
#if defined(WITH_MULTIPLAYER)
			// Negative outside of the Last Rabbit Standing modes, as in JJ2+
			if (auto* mpHandler = runtime_cast<Jazz2::Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler())) {
				auto mode = mpHandler->GetGameMode();
				if (mode == Jazz2::Multiplayer::MpGameMode::LastRabbitStanding || mode == Jazz2::Multiplayer::MpGameMode::ExtendedLastRabbitStanding ||
					mode == Jazz2::Multiplayer::MpGameMode::TeamLastRabbitStanding) {
					return GetPlayerModeInfo(_levelScriptLoader, _player, _remotePlayerID).Lives;
				}
			}
#endif
			return -1;
		}
		std::int32_t jjPLAYER::get_roasts() const {
			return GetPlayerModeInfo(_levelScriptLoader, _player, _remotePlayerID).Kills;
		}
		std::int32_t jjPLAYER::get_laps() const {
#if defined(WITH_MULTIPLAYER)
			if (auto peer = GetPlayerPeer(_player)) {
				return std::int32_t(peer->Laps);
			}
#endif
			return 0;
		}
		std::int32_t jjPLAYER::get_lapTimeCurrent() const {
			return (_lapStartTick >= 0 ? _levelScriptLoader->GetGameTick() - _lapStartTick : 0);
		}
		std::int32_t jjPLAYER::get_lapTimes(std::uint32_t index) const {
			return (index < std::uint32_t((sizeof(_lapTimes) / sizeof(_lapTimes[0]))) ? _lapTimes[index] : 0);
		}
		std::int32_t jjPLAYER::get_lapTimeBest() const {
			return _lapTimeBest;
		}
		void jjPLAYER::UpdateLaps(std::int32_t currentTick) {
			// The times of the laps are taken in the ticks a lap was finished in, as the game counts the laps
#if defined(WITH_MULTIPLAYER)
			auto peer = GetPlayerPeer(_player);
			if (peer == nullptr) {
				return;
			}
			std::int32_t laps = std::int32_t(peer->Laps);
			if (_lapStartTick < 0 || laps < _lapsSeen) {
				// The first lap or a new round
				_lapStartTick = currentTick;
				_lapsSeen = laps;
				if (laps == 0) {
					std::fill(std::begin(_lapTimes), std::end(_lapTimes), 0);
					_lapTimeBest = 0;
				}
				return;
			}
			if (laps > _lapsSeen) {
				std::int32_t lapTime = currentTick - _lapStartTick;
				for (std::size_t i = (sizeof(_lapTimes) / sizeof(_lapTimes[0])) - 1; i > 0; i--) {
					_lapTimes[i] = _lapTimes[i - 1];
				}
				_lapTimes[0] = lapTime;
				if (_lapTimeBest == 0 || lapTime < _lapTimeBest) {
					_lapTimeBest = lapTime;
				}
				_lapStartTick = currentTick;
				_lapsSeen = laps;
			}
#endif
		}
		bool jjPLAYER::get_isAdmin() const {
			// The host of a server is one, a client once the server made it one
#if defined(WITH_MULTIPLAYER)
			if (auto peer = GetPlayerPeer(_player)) {
				if (peer->IsAdmin()) {
					return true;
				}
				auto* mpHandler = runtime_cast<Jazz2::Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
				return (!peer->RemotePeer && mpHandler != nullptr && mpHandler->IsServer());
			}
#endif
			return false;
		}
		bool jjPLAYER::hasPrivilege(const String& privilege, std::uint32_t moduleID) const {
			// The game has no privileges of their own, an administrator has all of them
			return get_isAdmin();
		}
		jjANIMFRAME* jjPLAYER::iconGet() const {
			return (_iconFrame >= 0 ? jjANIMFRAME::get_jjAnimFrames(std::uint32_t(_iconFrame)) : nullptr);
		}
		void jjPLAYER::iconSet(jjANIMFRAME* icon, std::uint8_t param, bool wide) {
			// The list has enough room also for a wide one
			_iconFrame = (icon != nullptr ? std::int32_t(AnimationTables::IndexOf(*icon)) : -1);
			_iconParam = param;
			if (icon != nullptr) {
				// A handle passed to a native function is the function's to release
				icon->Release();
			}
		}

		bool jjPLAYER::doesCollide(const jjOBJ* object, bool always) const {
			// The pixels of the frame the object shows against those of the player, as jjOBJ::doesCollidePlayer()
			bool result = (object != nullptr && _player != nullptr && DoesObjectTouchPlayer(_levelScriptLoader, *object, *_player));
			if (object != nullptr) {
				// A handle passed to a native function is the function's to release
				const_cast<jjOBJ*>(object)->Release();
			}
			return result;
		}
		std::int32_t jjPLAYER::getObjectHitForce(const jjOBJ* target) const {
			std::int32_t result = 0;
			if (_player != nullptr) {
				using Actors::Player;
				auto move = _player->GetSpecialMove();
				if (_player->HasSugarRush() || (move == Player::SpecialMoveType::Buttstomp && !_player->IsButtstompStarting())) {
					result = 1;
				} else if (move != Player::SpecialMoveType::None && move != Player::SpecialMoveType::Buttstomp) {
					result = -1;
				} else if (target != nullptr) {
					std::shared_ptr<Actors::ActorBase> actor = target->_actor.lock();
					if (actor != nullptr && _player->IsRammingFrozen(actor.get())) {
						result = -101;
					}
				}
			}
			if (target != nullptr) {
				// A handle passed to a native function is the function's to release
				const_cast<jjOBJ*>(target)->Release();
			}
			return result;
		}
		bool jjPLAYER::objectHit(jjOBJ* target, std::int32_t force, std::uint32_t playerHandling) {
			// The player collides with the target as with an object of `playerHandling`, even where they aren't, the script sees
			// the energy the target has then - an object of the game with another handling collides as the game has it
			constexpr std::uint32_t HandlingEnemy = 0;
			constexpr std::uint32_t HandlingEnemyBullet = 2;
			constexpr std::uint32_t HandlingPickup = 5;
			constexpr std::uint32_t HandlingDelayedPickup = 6;
			constexpr std::uint32_t HandlingHurt = 7;
			constexpr std::uint32_t HandlingSpecial = 8;
			constexpr std::uint32_t BehaviorExplosion2 = aCOUNT + 21;
			constexpr std::uint32_t HandlingExplosion = 4;
			std::shared_ptr<Actors::ActorBase> victim = (target != nullptr ? target->_actor.lock() : nullptr);
			bool result = false;
			const bool scripted = (_player != nullptr && target != nullptr && target->_scriptedCollisions);
			if (scripted && (playerHandling == HandlingSpecial || playerHandling == HandlingPickup || playerHandling == HandlingDelayedPickup)) {
				// As measured in JJ2+, a special object or a pickup of the script is told of it and the game doesn't collect it,
				// but it's never reported as hit (a bomb that tests what it rolls into finds itself otherwise)
				ScriptObjectHost::CallObjectHit(_levelScriptLoader, *target, nullptr, this, force);
			} else if (_player != nullptr && target != nullptr && (playerHandling == HandlingHurt || playerHandling == HandlingEnemyBullet ||
				(playerHandling == HandlingEnemy && force == 0))) {
				// It hurts the player, a bullet of an enemy explodes on it
				if (!_player->IsInvulnerable() && _player->GetHealth() > 0) {
					_player->TakeDamage(1, 4.0f * (_player->GetPos().X > target->xPos ? 1.0f : -1.0f));
					result = true;
				}
				if (playerHandling == HandlingEnemyBullet) {
					target->state = sEXPLODE;
				}
			} else if (_player != nullptr && target != nullptr && playerHandling == HandlingEnemy && (scripted || victim == nullptr)) {
				// An attacking player hurts an enemy that exists only for the script, as one a script made of another object, and
				// one of `scriptedCollisions` as an enemy of the game, the script isn't told of it (measured in JJ2+)
				target->energy = std::int8_t(std::max<std::int32_t>(target->energy - 4, 0));
				if (target->energy <= 0) {
					target->state = sKILL;
				}
				result = true;
			} else if (scripted) {
				// Nothing else happens to it (measured with HANDLING::PARTICLE)
			} else if (_player != nullptr && target != nullptr && victim == nullptr &&
				(playerHandling == HandlingPickup || playerHandling == HandlingDelayedPickup)) {
				// A pickup that exists only for the script is collected as the pickup of the game of its event
				if (GiveOriginalPickup(_levelScriptLoader, target->eventID, *_player)) {
					target->behavior = BehaviorExplosion2;
					target->_playerHandling = HandlingExplosion;
					result = true;
				}
			} else if (_player != nullptr && victim != nullptr) {
				result = (_player->OnHandleCollision(victim.get()) || victim->OnHandleCollision(_player));
				target->energy = std::int8_t(std::clamp<std::int32_t>(victim->GetHealth(), INT8_MIN, INT8_MAX));
				target->_synced.Energy = target->energy;
				if ((victim->GetHealth() <= 0 || victim->GetState(Actors::ActorState::IsDestroyed)) && runtime_cast<Actors::Collectibles::CollectibleBase>(victim.get()) != nullptr) {
					// A collected pickup is a sparkle at once, as measured in JJ2+ - scripts tell the ones that are gone by their
					// behavior (series of gems keep drawing theirs otherwise)
					target->behavior = BehaviorExplosion2;
					target->_playerHandling = HandlingExplosion;
				}
			}
			if (target != nullptr) {
				// A handle passed to a native function is the function's to release
				target->Release();
			}
			return result;
		}
		bool jjPLAYER::isEnemy(const jjPLAYER* victim) const {
#if defined(WITH_MULTIPLAYER)
			// The damage rules of the server, with the exceptions of the game mode (ring holder, zombies, jailed players)
			if (victim != nullptr && _player != nullptr && victim->_player != nullptr) {
				auto* mpHandler = runtime_cast<Jazz2::Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
				if (mpHandler != nullptr && mpHandler->GetGameMode() != Jazz2::Multiplayer::MpGameMode::Cooperation &&
					runtime_cast<Actors::Multiplayer::MpPlayer>(_player) != nullptr && runtime_cast<Actors::Multiplayer::MpPlayer>(victim->_player) != nullptr) {
					return mpHandler->CanPlayerDamagePlayer(victim->_player, _player);
				}
			} else if (victim != nullptr && victim != this && isActive && victim->isActive) {
				// A client knows only the teams of the others
				auto* mpHandler = runtime_cast<Jazz2::Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
				return (mpHandler != nullptr && !mpHandler->IsServer() && mpHandler->GetGameMode() != Jazz2::Multiplayer::MpGameMode::Cooperation &&
					(!Jazz2::Multiplayer::IsTeamGameMode(mpHandler->GetGameMode()) || mpHandler->GetServerConfiguration().FriendlyFire || get_team() != victim->get_team()));
			}
#endif
			// Nobody is an enemy in single player
			return false;
		}

		std::uint32_t jjPLAYER::get_spriteMode() const {
			// Measured in JJ2+, a number without a player has zeros
			return (_spriteMode >= 0 ? std::uint32_t(_spriteMode) : std::uint32_t(isActive ? spriteType_PLAYER : spriteType_NORMAL));
		}
		class jjPLAYER::PlayerOverride : public Actors::IActorUpdateOverride
		{
		public:
			PlayerOverride()
				: Hidden(false), HasLight(false), LightType(0), Light(0) {
			}

			void OnUpdate(Actors::ActorBase* actor, float timeMult) override {
				RunPlayerUpdate(static_cast<Actors::Player*>(actor), timeMult);
			}
			bool IsDrawn() const override {
				return !Hidden;
			}
			void OnEmitLights(Actors::ActorBase* actor, SmallVectorImpl<LightEmitter>& lights) override {
				if (HasLight) {
					EmitPlayerLight(static_cast<Actors::Player*>(actor), LightType, Light, lights);
				}
			}

			// The state is copied here, the player may outlive the script
			bool Hidden;
			bool HasLight;
			std::uint32_t LightType;
			std::int8_t Light;
		};

		void jjPLAYER::UpdateDrawOverride() {
			bool hidden = (_spriteMode == std::int32_t(spriteType_INVISIBLE) || _invisible || _drawnByScript || _drawnInMode);
			if (_player == nullptr) {
#if defined(WITH_MULTIPLAYER)
				if (auto* remote = runtime_cast<Actors::Multiplayer::RemoteActor>(GetRemoteActor())) {
					remote->SetHiddenByScript(hidden, _nameHidden || _invisible);
				}
#endif
				return;
			}
			// The light of the game unless a script gave the player another one, LIGHT::PLAYER with no size keeps it
			std::uint32_t lightType = (_tickLightSet ? _tickLightType : _lightType);
			std::int8_t light = (_tickLightSet ? _tickLight : _light);
			bool customLight = (lightType != LightTypePlayer || light != 0);
			_player->_lightHiddenByScript = customLight;

			// Nothing else hands over the update of a player
			if (!hidden && !customLight) {
				if (_override != nullptr) {
					_override = nullptr;
					_player->SetUpdateOverride(nullptr);
				}
				return;
			}
			if (_override == nullptr) {
				auto newOverride = std::make_unique<PlayerOverride>();
				_override = newOverride.get();
				_player->SetUpdateOverride(Death::move(newOverride));
			}
			_override->Hidden = hidden;
			_override->HasLight = (customLight && lightType != 0);
			_override->LightType = lightType;
			_override->Light = light;
		}
		void jjPLAYER::EmitPlayerLight(Actors::Player* player, std::uint32_t lightType, std::int8_t light, SmallVectorImpl<LightEmitter>& lights) {
			// In ticks of JJ2+, only flickering and swirling lights change by it
			std::int32_t gameTick = std::int32_t(player->_levelHandler->GetElapsedFrames() * 70.0f / FrameTimer::FramesPerSecond);
			EmitScriptLight(lightType, light, std::uint32_t(player->GetPlayerIndex()), player->IsFacingLeft() ? -1 : 1,
				player->_pos, gameTick, lights);
		}
		bool jjPLAYER::IsSpriteModeDrawnByGame() const {
			// The fur of the player itself is how it draws itself, SPRITE::INVISIBLE hides it anyway
			std::uint32_t mode = get_spriteMode();
			return (mode == spriteType_INVISIBLE || !isActive || (mode == spriteType_PLAYER && get_spriteParam() == std::uint8_t(get_playerID())));
		}
		void jjPLAYER::ResetLook() {
			_invisible = false;
			_spriteMode = _spriteParam = -1;
			_lightType = LightTypePlayer;
			_light = 0;
		}
		void jjPLAYER::DrawInSpriteMode() {
			Actors::ActorBase* actor = (_player != nullptr ? _player : GetRemoteActor());
			if (actor == nullptr) {
				return;
			}
			if (_player == nullptr) {
				RefreshRemotePlayer();
			}
			// A player in another sprite mode is drawn by the level canvas in that mode, it follows the player between ticks
			bool drawn = false;
			if (!_drawnByScript && !IsSpriteModeDrawnByGame() && !_invisible && actor->_renderer.IsDrawEnabled() &&
				!ContentResolver::Get().IsHeadless()) {
				std::uint32_t frame = get_curFrame();
				std::int32_t cell = 0;
				if (auto* graphics = (frame != 0 ? _levelScriptLoader->GetAnimationTables().ResolveFrame(frame, cell) : nullptr)) {
					bool flipped = (_player != nullptr ? _player->IsGravityFlipped() : actor->_renderer.IsFlippedY());
					std::uint32_t mode = get_spriteMode();
					std::uint8_t param = get_spriteParam();
					ScriptWorldCanvas::SpriteDraw sprite = { graphics, cell, 0.0f, 0.0f, 1, actor->IsFacingLeft() ? -1.0f : 1.0f,
						flipped ? -1.0f : 1.0f, 0, mode, param, _levelScriptLoader->GetLayerDrawZ(4),
						_levelScriptLoader->GetSpritePaletteOffset(mode, param), actor };
					_levelScriptLoader->GetWorldCanvas().AddSprite(sprite);
					drawn = true;
				}
			}
			// The actor of a player of another machine is made again whenever it comes back into view
			if (_drawnInMode != drawn || _player == nullptr) {
				_drawnInMode = drawn;
				UpdateDrawOverride();
			}
		}
		void jjPLAYER::ApplyPlayerDraw(const jjPLAYERDRAW& draw, const jjPLAYERDRAW& original) {
			// For this tick only, the next call of onPlayerDraw() starts over
			_nameHidden = !draw.name;
			if (_player == nullptr) {
				return;
			}
			_player->_scriptHidesName = (_nameHidden || _invisible);
			_player->_scriptHidesFlare = !draw.gunFlash;
			_player->_scriptHidesTrail = !draw.trail;
			_player->_scriptHidesSugarRush = !draw.sugarRush;
			bool shieldChanged = (draw._shields != original._shields);
			_player->_scriptHidesShield = shieldChanged;
			_player->_scriptShield = ShieldType::None;
			if (shieldChanged) {
				// The lowest shield the script left drawn, a player shows one at a time
				for (std::int32_t i = 1; i < std::int32_t(ShieldType::Count); i++) {
					if ((draw._shields & (1u << i)) != 0) {
						_player->_scriptShield = ShieldType(i);
						break;
					}
				}
			}
			bool lightChanged = (draw.lightType != original.lightType || draw.light != original.light);
			if (lightChanged || _tickLightSet) {
				_tickLightSet = lightChanged;
				_tickLightType = std::uint32_t(draw.lightType);
				_tickLight = draw.light;
				UpdateDrawOverride();
			}
		}
		void jjPLAYER::SetDrawnByScript(bool value) {
			if (_drawnByScript != value) {
				_drawnByScript = value;
				UpdateDrawOverride();
			}
		}

		void jjPLAYER::RunPlayerUpdate(Actors::Player* player, float timeMult) {
			player->OnUpdate(timeMult);
		}

		std::uint32_t jjPLAYER::set_spriteMode(std::uint32_t value) {
			// INVISIBLE hides the player, the modes it can't draw itself in are drawn by DrawInSpriteMode()
			_spriteMode = std::int32_t(value & UINT8_MAX);
			UpdateDrawOverride();
			return value;
		}
		std::uint8_t jjPLAYER::get_spriteParam() const {
			return (_spriteParam >= 0 ? std::uint8_t(_spriteParam) : std::uint8_t(isActive ? get_playerID() : 0));
		}
		std::uint8_t jjPLAYER::set_spriteParam(std::uint8_t value) {
			_spriteParam = value;
			return value;
		}

		std::int32_t jjPLAYER::get_subscreenX() const {
			return (_player != nullptr ? _levelScriptLoader->GetPlayerSubscreenPosition(_player).X : 0);
		}
		std::int32_t jjPLAYER::get_subscreenY() const {
			return (_player != nullptr ? _levelScriptLoader->GetPlayerSubscreenPosition(_player).Y : 0);
		}

		bool jjPLAYER::FindShownFrame(std::uint32_t& anim, std::uint32_t& position, std::uint32_t& firstFrame) const {
			const Actors::ActorBase* actor = (_player != nullptr ? _player : GetRemoteActor());
			if (actor == nullptr) {
				return false;
			}
			auto& tables = _levelScriptLoader->GetAnimationTables();
			anim = tables.FindAnimationOfGraphics(actor->_renderer.FrameSource);
			if (anim == 0 && actor->_currentTransition != nullptr && actor->_currentAnimation != nullptr) {
				// A transition the original has no animation of (`jump_shoot_end` of the remastered content after a shot in
				// the air), the animation it leads to then - scripts that draw the player themselves would draw nothing
				anim = tables.FindAnimationOfGraphics(actor->_currentAnimation->Base);
			}
			std::uint32_t frameCount;
			if (anim == 0 || !tables.GetAnimationFrames(anim, frameCount, firstFrame) || frameCount == 0) {
				return false;
			}
			position = std::uint32_t(std::max<std::int32_t>(actor->_renderer.CurrentFrame, 0)) % frameCount;
			return true;
		}
		std::uint16_t jjPLAYER::get_curAnim() const {
			std::uint32_t anim, position, firstFrame;
			return (FindShownFrame(anim, position, firstFrame) ? std::uint16_t(anim) : 0);
		}
		std::uint32_t jjPLAYER::get_curFrame() const {
			std::uint32_t anim, position, firstFrame;
			return (FindShownFrame(anim, position, firstFrame) ? firstFrame + position : 0);
		}
		std::uint8_t jjPLAYER::get_frameID() const {
			std::uint32_t anim, position, firstFrame;
			return (FindShownFrame(anim, position, firstFrame) ? std::uint8_t(position) : 0);
		}

		void jjPLAYER::SyncPropertiesToBackingStore() {
			if (_player == nullptr) {
				return;
			}

			// A boss of the game is the one, a boss of a script is told by the script (`boss`)
			// - and what a script set stays as it set it (a boss of a script ends it so when it's slain)
			std::int32_t nativeBoss = _levelScriptLoader->GetActiveBossObjectID();
			if (nativeBoss != 0) {
				bossNumber = nativeBoss;
			}
			bool nativeBossActive = (nativeBoss != 0 || _levelScriptLoader->IsBossAreaActivated());
			if (!nativeBossActive) {
				_bossLostByDeath = false;
			}
			// The death ends the fight for the player as in JJ2+, the boss stays active for the others
			nativeBossActive = (nativeBossActive && !_bossLostByDeath);
			if (!_syncedOnce || bossActive == _syncedBossActive) {
				bossActive = nativeBossActive;
			}
			_syncedBossActive = nativeBossActive;
			_syncedOnce = true;
			// The object the player stands on, if it's an object of the scripts (trapezes are told by it)
			// - none while it dies (a player dying on a trapeze would be drawn still hanging there)
			jjOBJ* standingOn = (_player->_carryingObject != nullptr && _player->GetHealth() > 0
				? _levelScriptLoader->GetObjectView(_player->_carryingObject) : nullptr);
			platform = (standingOn != nullptr ? standingOn->objectID : 0);
			if (platform == 0 && _levelScriptLoader->IsRecentTick(_pushedTick)) {
				platform = _pushedObject;
			}
			// In pixels per tick, up is negative; a change of the script not handed over yet stays
			if (jumpStrength == _syncedJumpStrength) {
				// Exactly -10 by default, without the rounding of the frames
				jumpStrength = (_player->_jumpStrength == Actors::Player::LegacyJumpSpeed ? -10.0f
					: -_player->_jumpStrength / Actors::Player::LegacyFrameRateScale);
				_syncedJumpStrength = jumpStrength;
			}
			warpID = GetWarpID();
#if defined(WITH_MULTIPLAYER)
			// A player of the server's machine is of client 0, one of another machine of the number the server gave it
			if (auto peer = GetPlayerPeer(_player)) {
				auto* mpHandler = runtime_cast<Jazz2::Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
				_isOfThisMachine = !peer->RemotePeer;
				isLocal = (_isOfThisMachine || _levelScriptLoader->StandsInFor(_player));
				if (peer->RemotePeer) {
					clientID = std::int32_t(peer->ClientID);
				} else {
					clientID = (mpHandler != nullptr && !mpHandler->IsServer() ? std::int32_t(mpHandler->GetLocalClientID()) : 0);
				}
				flag = (mpHandler != nullptr && mpHandler->IsCarryingFlag(std::uint32_t(_levelScriptLoader->GetScriptPlayerID(_player))) ? 1 : 0);
			}
#endif
		}
		void jjPLAYER::SyncAbsentLocalPlayer() {
#if defined(WITH_MULTIPLAYER)
			if (auto* mpHandler = runtime_cast<Jazz2::Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler())) {
				clientID = std::int32_t(mpHandler->GetLocalClientID());
			}
#endif
		}
		std::int32_t jjPLAYER::GetWarpID() const {
			const auto* transition = _player->_currentTransition;
			if (transition == nullptr) {
				return 0;
			}
			AnimState state = transition->State;
			if (state != AnimState::TransitionWarpIn && state != AnimState::TransitionWarpOut &&
				state != AnimState::TransitionWarpInFreefall && state != AnimState::TransitionWarpOutFreefall) {
				return 0;
			}
			return (_player->_warpingTo != 0 ? _player->_warpingTo : 1);
		}
		void jjPLAYER::ApplyScriptFields() {
			if (_player == nullptr) {
				return;
			}
			if (jumpStrength != _syncedJumpStrength) {
				_player->_jumpStrength = -jumpStrength * Actors::Player::LegacyFrameRateScale;
				_syncedJumpStrength = jumpStrength;
				ForwardChange(ScriptPlayerChange::JumpStrength, jumpStrength);
			}
		}
		void jjPLAYER::SetPushingSolidObject() {
			// The object keeps the player out by its side, the player never runs into it, so it's held as by a rolling rock
			if (_player != nullptr) {
				_player->_pushObjectHoldTime = std::max(_player->_pushObjectHoldTime, 1.0f);
			}
		}
		bool jjPLAYER::FireScriptedWeapon(WeaponType weaponType, float aimAngle, Actors::ActorBase** lastShot, std::uint8_t fireFlags) {
			// The bullet of the weapon must have a behavior of the script, the behavior moves the bullets then
			if (_player == nullptr || !_levelScriptLoader->IsScriptedWeapon(weaponType)) {
				return false;
			}

			// The player as it fires, the other machines of a multiplayer game fire the same bullets from it
			ScriptedFire fire = {};
			fire.Weapon = weaponType;
			fire.Upgrades = _player->_inventory.WeaponUpgrades[(std::int32_t)weaponType];
			fire.Sequence = _levelScriptLoader->_nextFireSequence++;
			fire.Flags = ScriptedFire::FlagsType(fireFlags);
			fire.FastFire = std::uint8_t(std::clamp<std::int32_t>(get_fastfire(), 0, UINT8_MAX));
			fire.AimAngle = aimAngle;
			fire.OwnerPos = _player->_pos;
			fire.OwnerSpeed = _player->_speed;
			_player->GetFirePointAndAngle(fire.InitialPos, fire.GunspotPos, fire.Angle);
			if (_player->IsFacingLeft()) {
				fire.Flags |= ScriptedFire::FlagsType::FacingLeft;
			}
			if (aimAngle < 0.0f && !_player->_inWater && std::abs(std::sin(fire.Angle)) > 0.5f) {
				fire.Flags |= ScriptedFire::FlagsType::Upward;
			}

			bool replica = false;
#if defined(WITH_MULTIPLAYER)
			// A client's bullets only show, the server fires the ones that hurt
			auto* mpHandler = runtime_cast<Jazz2::Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
			replica = (mpHandler != nullptr && !mpHandler->IsServer());
#endif
			Actors::ActorBase* shot = _levelScriptLoader->FireScriptedBullets(_player->shared_from_this(),
				_levelScriptLoader->GetScriptPlayerID(_player), fire, replica);
			if (lastShot != nullptr && shot != nullptr) {
				*lastShot = shot;
			}
#if defined(WITH_MULTIPLAYER)
			if (mpHandler != nullptr) {
				mpHandler->HandleScriptedFire(_player, fire, _levelScriptLoader->_objectBehaviorDepth > 0);
			}
#endif
			return true;
		}

		bool jjPLAYERDRAW::get_shield(std::int32_t shield) const {
			return (shield > 0 && shield < 32 && (_shields & (1u << shield)) != 0);
		}
		bool jjPLAYERDRAW::set_shield(std::int32_t shield, bool enable) {
			if (shield > 0 && shield < std::int32_t(ShieldType::Count)) {
				if (enable) {
					_shields |= (1u << shield);
				} else {
					_shields &= ~(1u << shield);
				}
			}
			return enable;
		}
		jjPLAYER* jjPLAYERDRAW::get_player() const {
			return _player;
		}
	}

	std::int32_t LevelScriptLoader::GetScriptPlayerID(const Actors::Player* player) const
	{
#if defined(WITH_MULTIPLAYER)
		// A client numbers its own player 0, the server and the scripts of the other machines by the index the server gave it
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler)) {
			std::uint32_t index = mpHandler->GetLocalPlayerIndex();
			if (!mpHandler->IsServer() && index < UINT8_MAX && IsLocalPlayer(player)) {
				return std::int32_t(index);
			}
		}
#endif
		return player->GetPlayerIndex();
	}

	bool LevelScriptLoader::IsCooperation() const
	{
#if defined(WITH_MULTIPLAYER)
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler);
		return (mpHandler != nullptr && mpHandler->GetGameMode() == Multiplayer::MpGameMode::Cooperation);
#else
		return false;
#endif
	}
	bool LevelScriptLoader::IsLocalPlayer(const Actors::Player* player) const
	{
#if defined(WITH_MULTIPLAYER)
		if (auto peer = GetPlayerPeer(const_cast<Actors::Player*>(player))) {
			return !peer->RemotePeer;
		}
#endif
		return true;
	}

	std::int32_t get_jjPlayerCount() {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return owner->GetPlayers().size();
	}
	std::int32_t get_jjLocalPlayerCount() {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return owner->GetLocalPlayerCount();
	}

	jjPLAYER* get_jjP() {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return owner->GetHookPlayer();
	}
	jjPLAYER* get_jjPlayers(std::uint8_t index) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return owner->GetPlayerBackingStore(std::int32_t(index));
	}
	jjPLAYER* get_jjLocalPlayers(std::uint8_t index) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return owner->GetLocalPlayerBackingStore(std::int32_t(index));
	}

	CScriptArray* LevelScriptLoader::jjPlayersWithClientID(std::int32_t clientID)
	{
#if defined(WITH_MULTIPLAYER)
		auto _this = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_this->_levelHandler);
		if (mpHandler != nullptr && mpHandler->IsServer() && !mpHandler->IsLocalSession()) {
			SmallVector<jjPLAYER*, 4> players;
			for (Actors::Player* player : _this->GetPlayers()) {
				auto peer = GetPlayerPeer(player);
				if ((peer != nullptr && peer->RemotePeer ? std::int32_t(peer->ClientID) : 0) == clientID) {
					players.push_back(_this->GetPlayerBackingStore(player));
				}
			}
			CScriptArray* arr = CScriptArray::Create(_this->GetCachedTypeInfo("array<jjPLAYER@>"), std::uint32_t(players.size()));
			for (std::size_t i = 0; i < players.size(); i++) {
				arr->SetValue(std::uint32_t(i), &players[i]);
			}
			return arr;
		}
#endif
		// As in JJ2+, only a server knows them
		return nullptr;
	}

	bool LevelScriptLoader::FirePlayerWeapon(Actors::Player* player, WeaponType weaponType)
	{
		jjPLAYER* p = GetPlayerBackingStore(player);
		return (p != nullptr && p->FireScriptedWeapon(weaponType));
	}

	bool LevelScriptLoader::IsScriptedWeapon(WeaponType weaponType) const
	{
		// The bullet of the weapon must have a behavior of the script, the behavior moves the bullets then
		const Legacy::jjOBJ* preset = FindBulletPreset(weaponType);
		if (preset == nullptr) {
			return false;
		}
		// TNT whose template has a speed flies off as a bullet in JJ2+ (MLLE weapons give it 1 to tell the direction), other
		// TNT is laid down as the game's
		return (weaponType != WeaponType::TNT || preset->xSpeed != 0.0f);
	}

	bool LevelScriptLoader::HasBulletBehavior(WeaponType weaponType) const
	{
		return (FindBulletPreset(weaponType) != nullptr);
	}

	const Legacy::jjOBJ* LevelScriptLoader::FindBulletPreset(WeaponType weaponType) const
	{
		std::uint8_t bullet;
		switch (weaponType) {
			case WeaponType::TNT: bullet = Legacy::aTNT; break;
			case WeaponType::Pepper: bullet = Legacy::aPLAYERBULLET8; break;
			case WeaponType::Electro: bullet = Legacy::aPLAYERBULLET9; break;
			default: bullet = (weaponType <= WeaponType::Toaster ? std::uint8_t(Legacy::aPLAYERBULLET1 + std::int32_t(weaponType)) : std::uint8_t(0)); break;
		}
		const Legacy::jjOBJ* preset = (bullet != 0 ? FindObjectPreset(bullet) : nullptr);
		return (preset != nullptr && (preset->behavior.function != nullptr || preset->behavior.object != nullptr) ? preset : nullptr);
	}

	template<typename T>
	Actors::ActorBase* LevelScriptLoader::FireScriptedBullet(const std::shared_ptr<Actors::ActorBase>& owner, std::int32_t ownerID, const ScriptedFire& fire,
		std::int8_t slot, bool replica, bool clientHits)
	{
		bool facingLeft = ((fire.Flags & ScriptedFire::FlagsType::FacingLeft) == ScriptedFire::FlagsType::FacingLeft);
		bool upward = ((fire.Flags & ScriptedFire::FlagsType::Upward) == ScriptedFire::FlagsType::Upward);
		float angleOffset = (slot != FacingSlot ? slot * (facingLeft ? -0.2f : 0.2f) : 0.0f);
		// Measured in JJ2+, the template says only the way
		float fireSpeed = (GetWeapon(std::int32_t(fire.Weapon) + 1)->Spread == WeaponSpread::Toaster ? std::max<float>(99.0f - float(fire.FastFire), 1.0f) / 32.0f : 0.0f);

		// The weapon is for a custom shot, which stands for the bullet of TNT, the other shots read only the upgrades
		std::uint8_t shotParams[3] = { fire.Upgrades, std::uint8_t(fire.Weapon), 0 };
		std::shared_ptr<T> shot = std::make_shared<T>();
		shot->OnActivated(Actors::ActorActivationDetails(_levelHandler, fire.InitialPos, shotParams));
		shot->OnFire(owner, fire.GunspotPos, fire.OwnerSpeed, fire.Angle + angleOffset, facingLeft);
		// Its view is made as JJ2+ fires it when the level adds it (see EnsureObjectView())
		_firingBullet = { shot.get(), slot, fireSpeed, fire.GunspotPos.Y - fire.OwnerPos.Y, upward, fire.AimAngle, fire.OwnerPos, fire.OwnerSpeed.X,
			facingLeft, replica, ownerID, clientHits };
		_levelHandler->AddActor(shot);
		_firingBullet = {};

#if defined(WITH_MULTIPLAYER)
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler);
		if (mpHandler != nullptr && mpHandler->IsServer() && !mpHandler->IsLocalSession()) {
			// A bullet that hits a player on the server ends there on the clients too (see OnBulletHitPlayer())
			_bulletKeys[shot.get()] = { ownerID, fire.Sequence, slot };
		}
#endif
		if (replica) {
			// The bullet of the player of this client reports what it hits (see ReportBulletHits())
			auto* player = runtime_cast<Actors::Player>(owner.get());
			if (player != nullptr && IsLocalPlayer(player)) {
				_reportingBullets[shot.get()] = { fire.Sequence, slot, {} };
			}
		}
		if (replica || clientHits) {
			// What the client of the player reports it hit is hit by it on the server, a copy on a client ends where the server's
			// one hit a player - the ones gone are dropped now and then
			if (_clientBullets.size() >= 256) {
				SmallVector<std::uint64_t, 0> gone;
				for (const auto& [key, bullet] : _clientBullets) {
					if (bullet.expired()) {
						gone.push_back(key);
					}
				}
				for (std::uint64_t key : gone) {
					_clientBullets.erase(key);
				}
			}
			_clientBullets[GetClientBulletKey(ownerID, fire.Sequence, slot)] = shot;
		}
		return shot.get();
	}

	Actors::ActorBase* LevelScriptLoader::FireScriptedBullets(const std::shared_ptr<Actors::ActorBase>& owner, std::int32_t ownerID, const ScriptedFire& fire, bool replica,
		bool clientHits)
	{
		if (owner == nullptr || fire.Weapon >= WeaponType::Count) {
			return nullptr;
		}

		// As JJ2+ fires by `SPREAD::Spread` (measured): RFNORMAL two bullets angled up and down, RFPU those and a straight
		// one, RF two or three when powered up, ICEPU one where the player faces and one where it aims, ICE when powered up,
		// every other spread one
		WeaponSpread spread = GetWeapon(std::int32_t(fire.Weapon) + 1)->Spread;
		bool upgraded = ((fire.Upgrades & 0x01) != 0);
		bool angled = (spread == WeaponSpread::Double || spread == WeaponSpread::Triple || spread == WeaponSpread::DoubleOrTriple) && fire.AimAngle < 0.0f;
		bool straight = (!angled || spread == WeaponSpread::Triple || (spread == WeaponSpread::DoubleOrTriple && upgraded));
		bool paired = (spread == WeaponSpread::DirectionAndAim || (spread == WeaponSpread::NormalOrDirectionAndAim && upgraded)) && fire.AimAngle < 0.0f;
		Actors::ActorBase* lastShot = nullptr;
		for (std::int8_t slot : { FacingSlot, std::int8_t(-1), std::int8_t(0), std::int8_t(1) }) {
			if (slot == FacingSlot ? !paired : (slot == 0 ? !straight : !angled)) {
				continue;
			}
			Actors::ActorBase* shot = nullptr;
			switch (fire.Weapon) {
				case WeaponType::Blaster: shot = FireScriptedBullet<Actors::Weapons::BlasterShot>(owner, ownerID, fire, slot, replica, clientHits); break;
				case WeaponType::Bouncer: shot = FireScriptedBullet<Actors::Weapons::BouncerShot>(owner, ownerID, fire, slot, replica, clientHits); break;
				case WeaponType::Freezer: shot = FireScriptedBullet<Actors::Weapons::FreezerShot>(owner, ownerID, fire, slot, replica, clientHits); break;
				case WeaponType::Seeker: shot = FireScriptedBullet<Actors::Weapons::SeekerShot>(owner, ownerID, fire, slot, replica, clientHits); break;
				case WeaponType::RF: shot = FireScriptedBullet<Actors::Weapons::RFShot>(owner, ownerID, fire, slot, replica, clientHits); break;
				case WeaponType::Toaster: shot = FireScriptedBullet<Actors::Weapons::ToasterShot>(owner, ownerID, fire, slot, replica, clientHits); break;
				// TNT flying as a bullet (see IsScriptedWeapon()) has no shot of the game, a custom one of the slot carries the behavior
				case WeaponType::TNT: shot = FireScriptedBullet<Actors::Weapons::CustomShot>(owner, ownerID, fire, slot, replica, clientHits); break;
				case WeaponType::Pepper: shot = FireScriptedBullet<Actors::Weapons::PepperShot>(owner, ownerID, fire, slot, replica, clientHits); break;
				case WeaponType::Electro: shot = FireScriptedBullet<Actors::Weapons::ElectroShot>(owner, ownerID, fire, slot, replica, clientHits); break;
				default: break;
			}
			if (shot != nullptr) {
				lastShot = shot;
			}
		}
		return lastShot;
	}

	bool LevelScriptLoader::FireNativeBulletOfClient(Actors::Player* player, const ScriptedFire& fire)
	{
		jjPLAYER* p = GetPlayerBackingStore(player);
		if (p == nullptr || fire.Weapon >= WeaponType::Count) {
			return false;
		}
		bool depleteAmmo = ((fire.Flags & ScriptedFire::FlagsType::DepleteAmmo) == ScriptedFire::FlagsType::DepleteAmmo);
		bool requireAmmo = ((fire.Flags & ScriptedFire::FlagsType::RequireAmmo) == ScriptedFire::FlagsType::RequireAmmo);
		return (p->fireBulletAngle(std::uint8_t(std::int32_t(fire.Weapon) + 1), depleteAmmo, requireAmmo, fire.AimAngle) != 0);
	}

	Actors::ActorBase* LevelScriptLoader::GetRemotePlayerActor(std::int32_t playerID) const
	{
#if defined(WITH_MULTIPLAYER)
		if (playerID >= 0) {
			auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler);
			if (mpHandler != nullptr && !mpHandler->IsServer()) {
				return mpHandler->GetRemotePlayerActor(std::uint32_t(playerID));
			}
		}
#endif
		return nullptr;
	}

	void LevelScriptLoader::ReportBulletHits(Actors::ActorBase* bullet)
	{
#if defined(WITH_MULTIPLAYER)
		auto it = _reportingBullets.find(bullet);
		if (it == _reportingBullets.end()) {
			return;
		}
		auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler);
		if (mpHandler == nullptr || mpHandler->IsServer()) {
			return;
		}
		// Where its frame is, the shot of the game under it may be smaller (a sword)
		AABBf box = bullet->AABBInner;
		if (Legacy::jjOBJ* view = GetObjectView(bullet)) {
			Recti frameRect, pixels;
			if (view->curFrame != 0 && GetAnimationTables().GetFrameBounds(view->curFrame, frameRect, pixels) && pixels.W > 0 && pixels.H > 0) {
				float left = view->xPos + float(view->direction < 0 ? -pixels.X - pixels.W : pixels.X);
				float top = view->yPos + float(pixels.Y);
				box = AABBf::Combine(box, AABBf(left, top, left + float(pixels.W), top + float(pixels.H)));
			}
		}

		// The objects of the server it overlaps here, each once - the server's copy of the bullet hits them there
		SmallVector<Actors::ActorBase*, 4> touched;
		_levelHandler->FindCollisionActorsByAABB(bullet, box, [&touched](Actors::ActorBase* other) {
			touched.push_back(other);
			return true;
		});
		// An object a script draws is where its frames are drawn here, its sprite of the game may not be (zombie dogs)
		for (auto& [actorId, entry] : _remoteObjectDraws) {
			std::shared_ptr<Actors::ActorBase> anchor = entry.Anchor.lock();
			if (anchor == nullptr || !anchor->GetState(Actors::ActorState::CollideWithOtherActors) ||
				std::find(touched.begin(), touched.end(), anchor.get()) != touched.end()) {
				continue;
			}
			AABBf bounds;
			if (GetRemoteObjectBounds(entry, anchor->GetPos(), bounds) && bounds.Overlaps(box)) {
				touched.push_back(anchor.get());
			}
		}

		ReportingBullet& reporting = it->second;
		for (Actors::ActorBase* other : touched) {
			std::uint32_t actorId;
			if (!mpHandler->GetRemoteObjectId(other, actorId) ||
				std::find(reporting.Reported.begin(), reporting.Reported.end(), actorId) != reporting.Reported.end()) {
				continue;
			}
			reporting.Reported.push_back(actorId);
			mpHandler->SendScriptedHit(reporting.Sequence, reporting.Slot, actorId);
		}
#endif
	}

	bool LevelScriptLoader::ApplyClientHit(Actors::Player* player, std::uint16_t sequence, std::int8_t slot, Actors::ActorBase* target, float maxDistance)
	{
		auto it = _clientBullets.find(GetClientBulletKey(GetScriptPlayerID(player), sequence, slot));
		if (it == _clientBullets.end()) {
			return false;
		}
		std::shared_ptr<Actors::ActorBase> bullet = it->second.lock();
		if (bullet == nullptr || bullet->GetState(Actors::ActorState::IsDestroyed) || target->GetState(Actors::ActorState::IsDestroyed)) {
			return false;
		}
		float distance = (bullet->GetPos() - target->GetPos()).Length();
		if (distance > maxDistance) {
			return false;
		}
		// An object only the scripts have finds the shots itself, the others collide as in LevelHandler::UpdatePairs()
		if (HitScriptOnlyObject(target, bullet.get())) {
			return true;
		}
		// A bullet the script moves hits by its frame (a sword), the collision of the game is swallowed for it otherwise
		Legacy::jjOBJ* view = GetObjectView(bullet.get());
		if (view != nullptr && view->_host != nullptr && view->_host->HitByFrame(target)) {
			return true;
		}
		if (!Actors::ActorBase::HandleCollisionByOverride(bullet.get(), target)) {
			if (!bullet->OnHandleCollision(target)) {
				target->OnHandleCollision(bullet.get());
			}
		}
		return true;
	}

	void LevelScriptLoader::OnBulletHitPlayer(Actors::ActorBase* bullet)
	{
#if defined(WITH_MULTIPLAYER)
		auto it = _bulletKeys.find(bullet);
		if (it == _bulletKeys.end()) {
			return;
		}
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler)) {
			mpHandler->SendPlayerStopScriptedBullet(it->second.OwnerID, it->second.Sequence, it->second.Slot, bullet->GetPos());
		}
		_bulletKeys.erase(it);
#endif
	}

	void LevelScriptLoader::StopBulletReplica(std::int32_t ownerID, std::uint16_t sequence, std::int8_t slot, Vector2f pos)
	{
		auto it = _clientBullets.find(GetClientBulletKey(ownerID, sequence, slot));
		if (it == _clientBullets.end()) {
			return;
		}
		std::shared_ptr<Actors::ActorBase> bullet = it->second.lock();
		_clientBullets.erase(it);
		Legacy::jjOBJ* view = (bullet != nullptr ? GetObjectView(bullet.get()) : nullptr);
		if (view == nullptr || !view->_replica || bullet->GetState(Actors::ActorState::IsDestroyed) || bullet->GetHealth() <= 0 ||
			view->state == Legacy::sEXPLODE || view->state == Legacy::sKILL) {
			return;
		}
		// It flew on here meanwhile, it explodes where the server's one hit - as any bullet that hits something (see ScriptObjectHost::OnPerish())
		bullet->MoveInstantly(pos, Actors::MoveType::Absolute | Actors::MoveType::Force);
		view->xPos = pos.X;
		view->yPos = pos.Y;
		bullet->DecreaseHealth(INT32_MAX);
	}

	void LevelScriptLoader::ForgetBullet(const Actors::ActorBase* bullet)
	{
		_reportingBullets.erase(bullet);
		_bulletKeys.erase(bullet);
	}

	void LevelScriptLoader::SendEffectToClients(Vector2f pos, ArrayView<const std::uint8_t> data, Actors::Player* player)
	{
#if defined(WITH_MULTIPLAYER)
		if (auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelHandler)) {
			mpHandler->SendScriptEffect(pos, data, player);
		}
#endif
	}

	void LevelScriptLoader::ReplicateSample(Vector2f pos, std::int32_t sampleId, std::int32_t volume, std::int32_t frequency)
	{
		MemoryStream data(24);
		data.WriteValue<std::uint8_t>(std::uint8_t(RemoteEffect::Sample));
		data.WriteValueAsLE<float>(pos.X);
		data.WriteValueAsLE<float>(pos.Y);
		data.WriteVariableInt32(sampleId);
		data.WriteVariableInt32(volume);
		data.WriteVariableInt32(frequency);
		SendEffectToClients(pos, arrayView(data.GetBuffer(), std::size_t(data.GetSize())));
	}

	void LevelScriptLoader::BeginPlayerStateReport()
	{
		// Only the outermost call, what the scripts called from it do is a part of it
		if (_reportsPlayerState && _scriptCallDepth++ == 0 && !_levelHandler->_players.empty()) {
			GetLocalPlayerBackingStore(0)->BeginStateReport();
		}
	}

	void LevelScriptLoader::EndPlayerStateReport()
	{
		if (_reportsPlayerState && --_scriptCallDepth == 0 && !_levelHandler->_players.empty()) {
			GetLocalPlayerBackingStore(0)->EndStateReport(_discardsPlayerState);
		}
	}

	bool LevelScriptLoader::WriteLocalPlayerState(Stream& dest)
	{
		if (!_reportsPlayerState || _levelHandler->_players.empty()) {
			return false;
		}
		jjPLAYER* p = GetLocalPlayerBackingStore(0);
		if (_scriptCallDepth == 0) {
			return p->WriteStateReport(dest);
		}
		// A running script asks for something that depends on what it did before
		p->EndStateReport(_discardsPlayerState);
		bool written = p->WriteStateReport(dest);
		p->BeginStateReport();
		return written;
	}

	void LevelScriptLoader::ApplyClientPlayerState(Actors::Player* player, Stream& src)
	{
		GetPlayerBackingStore(player)->ApplyStateReport(src, GetPlayerMoves().LocalState);
	}

	bool LevelScriptLoader::IsPlayerInvisible(Actors::Player* player) const
	{
		jjPLAYER* p = FindPlayerBackingStore(player);
		return (p != nullptr && p->_invisible);
	}

	std::int32_t LevelScriptLoader::GetPlayerSpriteMode(Actors::Player* player) const
	{
		jjPLAYER* p = FindPlayerBackingStore(player);
		if (p == nullptr || (p->_spriteMode < 0 && p->_spriteParam < 0)) {
			return -1;
		}
		std::uint32_t mode = p->get_spriteMode();
		std::uint8_t param = p->get_spriteParam();
		return (mode == Legacy::spriteType_PLAYER && param == std::uint8_t(p->get_playerID()) ? -1 : std::int32_t((mode << 8) | param));
	}

	void LevelScriptLoader::SetRemotePlayerSpriteMode(std::uint32_t playerID, std::int32_t spriteMode)
	{
		if (GetContextType() != ScriptContextType::Legacy || playerID >= UINT8_MAX) {
			return;
		}
		auto it = _remotePlayerBackingStore.find(std::uint8_t(playerID));
		if (it == _remotePlayerBackingStore.end()) {
			if (spriteMode < 0) {
				return;
			}
			// Its actor can come later
			it = _remotePlayerBackingStore.emplace(std::uint8_t(playerID), std::make_unique<jjPLAYER>(this, nullptr)).first;
			it->second->SetRemotePlayer(std::int32_t(playerID));
		}
		jjPLAYER* p = it->second.get();
		p->_spriteMode = (spriteMode >= 0 ? (spriteMode >> 8) & UINT8_MAX : -1);
		p->_spriteParam = (spriteMode >= 0 ? spriteMode & UINT8_MAX : -1);
		p->UpdateDrawOverride();
	}

	bool LevelScriptLoader::ApplyRemotePlayerChanges(Stream& src)
	{
		constexpr std::uint32_t MaxChanges = 256;

		jjPLAYER* p = GetLocalPlayerBackingStore(0);
		if (p == nullptr) {
			return false;
		}
		// A number that isn't one would stay in the position of the player for good
		auto readFloat = [&src]() {
			std::uint32_t bits = src.ReadValueAsLE<std::uint32_t>();
			if ((bits & 0x7F800000u) == 0x7F800000u) {
				bits = 0;
			}
			float value;
			std::memcpy(&value, &bits, sizeof(value));
			return value;
		};

		bool moved = false;
		std::uint32_t count = std::min(src.ReadVariableUint32(), MaxChanges);
		for (std::uint32_t i = 0; i < count && src.GetPosition() < src.GetSize(); i++) {
			ScriptPlayerChange change = ScriptPlayerChange(src.ReadValue<std::uint8_t>());
			switch (change) {
				case ScriptPlayerChange::XPos: p->set_xPos(readFloat()); moved = true; break;
				case ScriptPlayerChange::YPos: p->set_yPos(readFloat()); moved = true; break;
				case ScriptPlayerChange::XSpeed: p->set_xSpeed(readFloat()); break;
				case ScriptPlayerChange::YSpeed: p->set_ySpeed(readFloat()); break;
				case ScriptPlayerChange::Direction: p->set_direction(std::int8_t(src.ReadVariableInt32())); break;
				case ScriptPlayerChange::DoubleJumped: p->set_alreadyDoubleJumped(src.ReadVariableInt32() != 0); break;
				case ScriptPlayerChange::Helicopter: p->set_helicopter(src.ReadVariableInt32()); break;
				case ScriptPlayerChange::Invisibility: p->set_invisibility(src.ReadVariableInt32() != 0); break;
				case ScriptPlayerChange::NoclipMode: p->set_noclipMode(src.ReadVariableInt32() != 0); break;
				case ScriptPlayerChange::NoFire: p->set_noFire(src.ReadVariableInt32() != 0); break;
				case ScriptPlayerChange::FireDelay: p->set_fastfire(src.ReadVariableInt32()); break;
				case ScriptPlayerChange::JumpStrength: p->jumpStrength = readFloat(); p->ApplyScriptFields(); break;
				case ScriptPlayerChange::DoubleJumpCount: p->set_doubleJumpCount(src.ReadVariableInt32()); break;
				case ScriptPlayerChange::OriginalCharacter: {
					std::int32_t playerType = src.ReadVariableInt32();
					if (p->_player != nullptr) {
						p->SetReportedState(jjPLAYER::ReportedState::OriginalCharacter, playerType);
					}
					break;
				}
				case ScriptPlayerChange::Food: p->set_food(src.ReadVariableInt32()); break;
				case ScriptPlayerChange::Coins: p->set_coins(src.ReadVariableInt32()); break;
				case ScriptPlayerChange::RedGems:
				case ScriptPlayerChange::GreenGems:
				case ScriptPlayerChange::BlueGems:
				case ScriptPlayerChange::PurpleGems:
					p->set_gems(std::uint32_t(change) - std::uint32_t(ScriptPlayerChange::RedGems) + 1, src.ReadVariableInt32());
					break;
				case ScriptPlayerChange::SuckerTube: {
					std::int32_t xSpeed = src.ReadVariableInt32();
					std::int32_t ySpeed = src.ReadVariableInt32();
					std::int32_t flags = src.ReadVariableInt32();
					p->suckerTube(xSpeed, ySpeed, (flags & 1) != 0, (flags & 2) != 0, false);
					break;
				}
				default:
					// Something this version doesn't know, what follows can't be read
					return moved;
			}
		}
		return moved;
	}

	namespace Legacy
	{
		Actors::ActorBase* jjPLAYER::GetRemoteActor() const {
			return (_remotePlayerID >= 0 ? _levelScriptLoader->GetRemotePlayerActor(_remotePlayerID) : nullptr);
		}
		Vector2f jjPLAYER::GetRemoteSpeed() const {
#if defined(WITH_MULTIPLAYER)
			if (auto* remote = runtime_cast<Actors::Multiplayer::RemoteActor>(GetRemoteActor())) {
				return remote->GetShownSpeed() * PlayerSpeedToTicks;
			}
#endif
			return Vector2f::Zero;
		}
		PlayerType jjPLAYER::GetCurrentPlayerType() const {
			if (_player != nullptr) {
				return _player->_playerType;
			}
#if defined(WITH_MULTIPLAYER)
			if (auto* remote = runtime_cast<Actors::Multiplayer::RemoteActor>(GetRemoteActor())) {
				return remote->GetPlayerType();
			}
#endif
			return PlayerType::Jazz;
		}
		void jjPLAYER::ForwardChange(ScriptPlayerChange change, float value) {
#if defined(WITH_MULTIPLAYER)
			if (auto* mpHandler = GetChangeReceiver(_levelScriptLoader, _player)) {
				MemoryStream data(8);
				data.WriteValue<std::uint8_t>(std::uint8_t(change));
				data.WriteValueAsLE<float>(value);
				mpHandler->QueueScriptPlayerChange(_player, arrayView(data.GetBuffer(), std::size_t(data.GetSize())));
			}
#endif
		}
		void jjPLAYER::ForwardChange(ScriptPlayerChange change, std::int32_t value) {
#if defined(WITH_MULTIPLAYER)
			if (auto* mpHandler = GetChangeReceiver(_levelScriptLoader, _player)) {
				MemoryStream data(8);
				data.WriteValue<std::uint8_t>(std::uint8_t(change));
				data.WriteVariableInt32(value);
				mpHandler->QueueScriptPlayerChange(_player, arrayView(data.GetBuffer(), std::size_t(data.GetSize())));
			}
#endif
		}
		void jjPLAYER::ForwardState(ForwardedState state, std::int32_t weaponIndex) {
#if defined(WITH_MULTIPLAYER)
			if (state == ForwardedState::Shield) {
				// Every peer draws the shield of every player, also of the players of the server
				auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
				if (mpHandler != nullptr && mpHandler->IsServer() && _player != nullptr) {
					mpHandler->HandlePlayerSetShield(_player, _player->_activeShield, _player->_activeShieldTime);
				}
				return;
			}
			auto* mpHandler = GetChangeReceiver(_levelScriptLoader, _player);
			if (mpHandler == nullptr) {
				return;
			}
			switch (state) {
				case ForwardedState::Health: mpHandler->HandlePlayerSetHealth(_player, _player->_health); break;
				case ForwardedState::WeaponAmmo: mpHandler->HandlePlayerRefreshAmmo(_player, WeaponType(weaponIndex)); break;
				case ForwardedState::WeaponUpgrades: mpHandler->HandlePlayerRefreshWeaponUpgrades(_player, WeaponType(weaponIndex)); break;
				case ForwardedState::Score: mpHandler->HandlePlayerSetScore(_player, _player->_score); break;
				case ForwardedState::Lives: mpHandler->HandlePlayerSetLives(_player, _player->_lives); break;
				default: break;
			}
#endif
		}
		void jjPLAYER::ForwardSuckerTube(std::int32_t xSpeed, std::int32_t ySpeed, std::int32_t flags) {
#if defined(WITH_MULTIPLAYER)
			if (auto* mpHandler = GetChangeReceiver(_levelScriptLoader, _player)) {
				MemoryStream data(16);
				data.WriteValue<std::uint8_t>(std::uint8_t(ScriptPlayerChange::SuckerTube));
				data.WriteVariableInt32(xSpeed);
				data.WriteVariableInt32(ySpeed);
				data.WriteVariableInt32(flags);
				mpHandler->QueueScriptPlayerChange(_player, arrayView(data.GetBuffer(), std::size_t(data.GetSize())));
			}
#endif
		}
		std::int32_t jjPLAYER::GetReportedState(ReportedState state) const {
			// No time is longer than this
			static constexpr float MaxTime = 1 << 24;

			const auto& inventory = _player->_inventory;
			std::int32_t index = std::int32_t(state);
			if (state >= ReportedState::Gems && state < ReportedState::Ammo) {
				return inventory.Gems[index - std::int32_t(ReportedState::Gems)];
			}
			if (state >= ReportedState::Ammo && state < ReportedState::Upgrades) {
				return inventory.WeaponAmmo[index - std::int32_t(ReportedState::Ammo)];
			}
			if (state >= ReportedState::Upgrades && state < ReportedState::FireDelay) {
				return inventory.WeaponUpgrades[index - std::int32_t(ReportedState::Upgrades)];
			}
			auto toFrames = [](float time) {
				return std::int32_t(std::ceil(std::clamp(time, 0.0f, MaxTime)));
			};
			switch (state) {
				case ReportedState::Health: return _player->_health;
				case ReportedState::Lives: return _player->_lives;
				case ReportedState::Score: return _player->_score;
				case ReportedState::Coins: return inventory.Coins;
				case ReportedState::Food: return inventory.FoodEaten;
				case ReportedState::FireDelay: {
					std::int32_t count = (inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] >> 1);
					return (count == _player->_exactFireCount ? _player->_exactFireTicks : 0);
				}
				case ReportedState::Shield: return std::int32_t(_player->_activeShield);
				case ReportedState::ShieldTime: return toFrames(_player->_activeShieldTime);
				case ReportedState::InvulnerabilityType: return std::int32_t(_player->GetInvulnerableType());
				case ReportedState::InvulnerabilityTime: return toFrames(_player->_invulnerableTime);
				case ReportedState::SugarRushTime: return toFrames(_player->_sugarRushLeft);
				case ReportedState::FrozenTime: return toFrames(_player->_frozenTimeLeft);
				case ReportedState::Character: return std::int32_t(_player->_playerType);
				case ReportedState::OriginalCharacter: return std::int32_t(_player->_playerTypeOriginal);
				case ReportedState::Modifier: return std::int32_t(_player->_activeModifier);
				case ReportedState::NoFire: return (_player->_weaponAllowed ? 0 : 1);
				case ReportedState::Invisibility: return (_invisible ? 1 : 0);
				case ReportedState::SpriteMode: return std::int32_t(get_spriteMode());
				case ReportedState::SpriteParam: return get_spriteParam();
				default: return 0;
			}
		}
		void jjPLAYER::SetReportedState(ReportedState state, std::int32_t value) {
			// Not the overrides of the server that tell the client, it knows already
			constexpr std::int32_t MaxCount = 999999999;

			auto& inventory = _player->_inventory;
			std::int32_t index = std::int32_t(state);
			std::int32_t count = std::clamp(value, -MaxCount, MaxCount);
			if (state >= ReportedState::Gems && state < ReportedState::Ammo) {
				inventory.Gems[index - std::int32_t(ReportedState::Gems)] = count;
				return;
			}
			if (state >= ReportedState::Ammo && state < ReportedState::Upgrades) {
				inventory.WeaponAmmo[index - std::int32_t(ReportedState::Ammo)] = std::uint16_t(std::clamp<std::int32_t>(value, 0, UINT16_MAX));
				return;
			}
			if (state >= ReportedState::Upgrades && state < ReportedState::FireDelay) {
				std::uint8_t& upgrades = inventory.WeaponUpgrades[index - std::int32_t(ReportedState::Upgrades)];
				std::int32_t fastFires = (state == ReportedState::Upgrades ? std::clamp<std::int32_t>((value & 0xFF) >> 1, 0, MaxFastFires) : (upgrades >> 1));
				upgrades = std::uint8_t((value & 0x01) | (fastFires << 1));
				return;
			}
			switch (state) {
				case ReportedState::Health:
					if (value > 0) {
						_player->SetHealth(std::min<std::int32_t>(value, INT8_MAX));
					} else {
						kill();
					}
					break;
				case ReportedState::Lives: _player->_lives = std::clamp<std::int32_t>(value, 0, PlayerCarryOver::InfiniteLives); break;
				case ReportedState::Score: _player->_score = count; break;
				case ReportedState::Coins: inventory.Coins = count; break;
				case ReportedState::Food: inventory.FoodEaten = count; break;
				case ReportedState::FireDelay:
					_player->_exactFireTicks = std::clamp<std::int32_t>(value, 0, UINT8_MAX);
					_player->_exactFireCount = (inventory.WeaponUpgrades[(std::int32_t)WeaponType::Blaster] >> 1);
					break;
				case ReportedState::Shield:
					if (value >= 0 && value < std::int32_t(ShieldType::Count)) {
						_player->_activeShield = ShieldType(value);
					}
					break;
				case ReportedState::ShieldTime: _player->_activeShieldTime = float(std::max<std::int32_t>(value, 0)); break;
				case ReportedState::SugarRushTime:
					if (value > 0) {
						_player->ActivateSugarRush(float(value));
					} else {
						_player->DeactivateSugarRush();
					}
					break;
				case ReportedState::FrozenTime:
					if (value > 0 || _player->_frozenTimeLeft > 0.0f) {
						_player->Actors::Player::Freeze(float(std::max<std::int32_t>(value, 0)));
#if defined(WITH_MULTIPLAYER)
						if (auto peer = GetPlayerPeer(_player)) {
							// Only a freeze by the server says when the player can't move
							peer->AntiCheat.FrozenSinceMs = 0;
						}
#endif
					}
					break;
				case ReportedState::Character:
					if (value >= std::int32_t(PlayerType::Jazz) && value <= std::int32_t(PlayerType::Bird2)) {
						_player->MorphTo(PlayerType(value));
					}
					break;
				case ReportedState::OriginalCharacter:
					if (value >= std::int32_t(PlayerType::Jazz) && value <= std::int32_t(PlayerType::Lori)) {
						_player->_playerTypeOriginal = PlayerType(value);
					}
					break;
				case ReportedState::Modifier: {
					Actors::Player::Modifier modifier = Actors::Player::Modifier(value);
					if (modifier == Actors::Player::Modifier::None || modifier == Actors::Player::Modifier::Airboard || modifier == Actors::Player::Modifier::Copter) {
						_player->SetModifier(modifier);
					}
					break;
				}
				case ReportedState::NoFire: _player->_weaponAllowed = (value == 0); break;
				case ReportedState::Invisibility:
					_invisible = (value != 0);
					UpdateDrawOverride();
					break;
				case ReportedState::SpriteMode: set_spriteMode(std::uint32_t(value)); break;
				case ReportedState::SpriteParam: set_spriteParam(std::uint8_t(value)); break;
				default: break;
			}
		}
		void jjPLAYER::ForwardReportedState(ReportedState state) {
			std::int32_t index = std::int32_t(state);
			if (state >= ReportedState::Gems && state < ReportedState::Ammo) {
				index -= std::int32_t(ReportedState::Gems);
				ForwardChange(ScriptPlayerChange(std::int32_t(ScriptPlayerChange::RedGems) + index), _player->_inventory.Gems[index]);
				return;
			}
			if (state >= ReportedState::Ammo && state < ReportedState::Upgrades) {
				ForwardState(ForwardedState::WeaponAmmo, index - std::int32_t(ReportedState::Ammo));
				return;
			}
			if (state >= ReportedState::Upgrades && state < ReportedState::FireDelay) {
				ForwardState(ForwardedState::WeaponUpgrades, index - std::int32_t(ReportedState::Upgrades));
				return;
			}
			switch (state) {
				case ReportedState::Health: ForwardState(ForwardedState::Health); break;
				case ReportedState::Lives: ForwardState(ForwardedState::Lives); break;
				case ReportedState::Score: ForwardState(ForwardedState::Score); break;
				case ReportedState::Coins: ForwardChange(ScriptPlayerChange::Coins, _player->_inventory.Coins); break;
				case ReportedState::Food: ForwardChange(ScriptPlayerChange::Food, _player->_inventory.FoodEaten); break;
				default: break;
			}
		}
		PlayerStateFlags jjPLAYER::GetReportedStateFlag(ReportedState state) {
			if (state >= ReportedState::Ammo && state < ReportedState::Upgrades) {
				return PlayerStateFlags::Ammo;
			}
			if (state >= ReportedState::Upgrades && state <= ReportedState::FireDelay) {
				return PlayerStateFlags::Upgrades;
			}
			switch (state) {
				case ReportedState::Health: return PlayerStateFlags::Health;
				case ReportedState::Lives: return PlayerStateFlags::Lives;
				case ReportedState::Shield:
				case ReportedState::ShieldTime: return PlayerStateFlags::Shield;
				case ReportedState::InvulnerabilityType:
				case ReportedState::InvulnerabilityTime:
				case ReportedState::SugarRushTime: return PlayerStateFlags::Invulnerability;
				case ReportedState::FrozenTime: return PlayerStateFlags::Frozen;
				case ReportedState::Character:
				case ReportedState::OriginalCharacter:
				case ReportedState::Modifier: return PlayerStateFlags::Character;
				// Nobody gains anything by not firing
				case ReportedState::NoFire: return PlayerStateFlags::None;
				case ReportedState::Invisibility:
				case ReportedState::SpriteMode:
				case ReportedState::SpriteParam: return PlayerStateFlags::Visibility;
				default: return PlayerStateFlags::Treasure;
			}
		}
		void jjPLAYER::BeginStateReport() {
			if (_player == nullptr) {
				return;
			}
			if (_stateReport == nullptr) {
				_stateReport = std::make_unique<StateReport>();
			}
			for (std::int32_t i = 0; i < std::int32_t(ReportedState::Count); i++) {
				_stateReport->Captured[i] = GetReportedState(ReportedState(i));
			}
		}
		void jjPLAYER::EndStateReport(bool discard) {
			if (_player == nullptr || _stateReport == nullptr || discard) {
				return;
			}
			for (std::int32_t i = 0; i < std::int32_t(ReportedState::Count); i++) {
				std::int32_t captured = _stateReport->Captured[i];
				std::int32_t current = GetReportedState(ReportedState(i));
				if (current == captured) {
					continue;
				}
				StateReport::Change& change = _stateReport->Changes[i];
				if (!change.IsPending) {
					change.IsPending = true;
					change.Before = captured;
					change.After = current;
				} else if (change.After == captured || ReportedState(i) >= ReportedState::Upgrades) {
					change.After = current;
				} else {
					// The server changed it in between, only what the script did counts
					change.After = std::int32_t(std::clamp<std::int64_t>(std::int64_t(change.After) + current - captured, INT32_MIN, INT32_MAX));
				}
			}
		}
		bool jjPLAYER::WriteStateReport(Stream& dest) {
			// A time runs out on both sides, so it's told again only if the server would be this far off. One the script keeps
			// renewing (invincible while it stands somewhere) is told ahead then.
			constexpr std::int32_t MaxTimeDifference = 15, RenewedTime = 21, LowTime = 4;
			constexpr float MaxRenewIntervalMs = 500.0f;

			if (_stateReport == nullptr) {
				return false;
			}
			StateReport& report = *_stateReport;
			if (_player == nullptr || _player->_health <= 0) {
				// The server decides about a dead player. What it had goes away at the end of the animation, what the script gives
				// it after that is told once it lives again, so is what a death doesn't take away (see ApplyStateReport()).
				report.Hurts.clear();
				if (_player == nullptr || (_player->_currentTransition != nullptr && _player->_currentTransition->State == AnimState::TransitionDeath)) {
					for (std::int32_t i = 0; i < std::int32_t(ReportedState::Count); i++) {
						if (_player == nullptr || (ReportedState(i) != ReportedState::Score && ReportedState(i) < ReportedState::NoFire)) {
							report.Changes[i].IsPending = false;
						}
					}
				}
				return false;
			}
			ReportedState states[std::int32_t(ReportedState::Count)];
			std::uint32_t count = 0;
			for (std::int32_t i = 0; i < std::int32_t(ReportedState::Count); i++) {
				ReportedState state = ReportedState(i);
				StateReport::Change& change = report.Changes[i];
				if (!change.IsPending) {
					continue;
				}
				change.IsPending = false;
				if (change.Before == change.After) {
					continue;
				}
				if (state == ReportedState::ShieldTime || state == ReportedState::InvulnerabilityTime || state == ReportedState::SugarRushTime ||
					state == ReportedState::FrozenTime) {
					float sentMs = change.SentAt.GetMillisecondsSince();
					if (change.After > change.Before) {
						std::int32_t left = std::max<std::int32_t>(change.SentTime - std::int32_t(std::min(sentMs, 1e6f) * 0.06f), 0);
						if (left >= LowTime && change.After - left <= MaxTimeDifference) {
							continue;
						}
						if (sentMs < MaxRenewIntervalMs) {
							change.After = std::max(change.After, RenewedTime);
						}
					}
					change.SentTime = change.After;
					change.SentAt = TimeStamp::Now();
				}
				states[count++] = state;
			}
			if (count == 0 && report.Hurts.empty()) {
				return false;
			}

			dest.WriteVariableUint32(count);
			for (std::uint32_t i = 0; i < count; i++) {
				const StateReport::Change& change = report.Changes[std::int32_t(states[i])];
				dest.WriteValue<std::uint8_t>(std::uint8_t(states[i]));
				dest.WriteVariableInt32(change.Before);
				dest.WriteVariableInt32(change.After);
				if (states[i] == ReportedState::InvulnerabilityTime) {
					dest.WriteValue<std::uint8_t>(std::uint8_t(_player->GetInvulnerableType()));
				}
			}
			dest.WriteVariableUint32(std::uint32_t(report.Hurts.size()));
			for (const auto& hurt : report.Hurts) {
				dest.WriteVariableInt32(hurt.Damage);
				dest.WriteVariableInt32(hurt.AttackerID);
				dest.WriteValue<std::uint8_t>(hurt.IsForced ? 1 : 0);
			}
			report.Hurts.clear();
			return true;
		}
		void jjPLAYER::ApplyStateReport(Stream& src, PlayerStateFlags allowed) {
			if (_player == nullptr || _player->_playerType == PlayerType::Spectate) {
				return;
			}
			bool shieldChanged = false;
			std::uint32_t count = std::min<std::uint32_t>(src.ReadVariableUint32(), std::uint32_t(ReportedState::Count));
			for (std::uint32_t i = 0; i < count; i++) {
				ReportedState state = ReportedState(src.ReadValue<std::uint8_t>());
				std::int32_t before = src.ReadVariableInt32();
				std::int32_t after = src.ReadVariableInt32();
				std::uint8_t type = (state == ReportedState::InvulnerabilityTime ? src.ReadValue<std::uint8_t>() : 0);
				if (state >= ReportedState::Count || src.GetPosition() > src.GetSize()) {
					return;
				}
				if (_player->_health <= 0 && state != ReportedState::Score && state < ReportedState::NoFire) {
					// Died here before the client knew it, only what a death doesn't take away still counts
					continue;
				}
				PlayerStateFlags flag = GetReportedStateFlag(state);
				if ((allowed & flag) != flag) {
					LOGD("Refused state {} of player {}, the script doesn't change it", std::int32_t(state), _player->GetPlayerIndex());
					ForwardReportedState(state);
					continue;
				}

				std::int32_t current = GetReportedState(state);
				if (current == after) {
					// The script does the same here, or the server spent the ammo of the shot already
					continue;
				}
				std::int32_t value = after;
				bool isUnlimited = (state == ReportedState::Lives
					? (current == PlayerCarryOver::InfiniteLives || before == PlayerCarryOver::InfiniteLives || after == PlayerCarryOver::InfiniteLives)
					: (state >= ReportedState::Ammo && (current == UINT16_MAX || before == UINT16_MAX || after == UINT16_MAX)));
				if (state < ReportedState::Upgrades && current != before && !isUnlimited) {
					value = std::int32_t(std::clamp<std::int64_t>(std::int64_t(current) + after - before, INT32_MIN, INT32_MAX));
				}
				if (state == ReportedState::InvulnerabilityTime) {
					if (type <= std::uint8_t(Actors::Player::InvulnerableType::Shielded)) {
						_player->Actors::Player::SetInvulnerability(float(std::max<std::int32_t>(value, 0)), Actors::Player::InvulnerableType(type));
					}
					continue;
				}
				SetReportedState(state, value);
				shieldChanged |= (state == ReportedState::Shield || state == ReportedState::ShieldTime);
#if defined(WITH_MULTIPLAYER)
				if (state == ReportedState::Coins) {
					// The others share them in cooperation
					auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
					if (mpHandler != nullptr && mpHandler->GetGameMode() == Multiplayer::MpGameMode::Cooperation) {
						mpHandler->HandlePlayerCoins(_player, current, _player->_inventory.Coins);
						continue;
					}
				}
#endif
				if (GetReportedState(state) != after) {
					ForwardReportedState(state);
				}
			}
			if (shieldChanged) {
				ForwardState(ForwardedState::Shield);
			}

			if ((allowed & PlayerStateFlags::Damage) != PlayerStateFlags::Damage) {
				return;
			}
			std::uint32_t hurtCount = std::min<std::uint32_t>(src.ReadVariableUint32(), std::uint32_t(StateReport::MaxHurts));
			for (std::uint32_t i = 0; i < hurtCount && _player->_health > 0; i++) {
				std::int32_t damage = src.ReadVariableInt32();
				std::int32_t attackerID = src.ReadVariableInt32();
				bool isForced = (src.ReadValue<std::uint8_t>() != 0);
				if (src.GetPosition() > src.GetSize()) {
					return;
				}
				if (damage == INT32_MAX) {
					kill();
				} else if (damage > 0) {
					Actors::Player* attacker = _levelScriptLoader->GetPlayerByScriptID(attackerID);
					hurt(std::int8_t(std::min<std::int32_t>(damage, INT8_MAX)), isForced, attacker != nullptr ? _levelScriptLoader->GetPlayerBackingStore(attacker) : nullptr);
				}
			}
		}
		bool jjPLAYER::RequestHurt(std::int32_t damage, bool forced, const jjPLAYER* attacker) {
			// The answer comes in a moment, a script that goes on asking until then would hurt the player more than once
			constexpr float AnswerTimeMs = 500.0f;

			bool isKill = (damage == INT32_MAX);
			if (_player->_health <= 0 || damage <= 0 || (!isKill && _player->_sugarRushLeft > 0.0f) ||
				(!forced && _player->GetState(Actors::ActorState::IsInvulnerable))) {
				return false;
			}
			// A shield takes the hit, the server charges it
			bool willBeHurt = (isKill || _player->_activeShieldTime <= 0.0f);
			const jjOBJ* object = _levelScriptLoader->_effectObject;
			bool isOwnObject = (object != nullptr && object->_clientLocal && !object->_replica);
			if ((_levelScriptLoader->_objectBehaviorDepth > 0 && !isOwnObject) || _levelScriptLoader->_discardsPlayerState) {
				// The server runs the behaviors of the objects but those only this client has, and in cooperation also this callback
				return willBeHurt;
			}
			if (_stateReport == nullptr) {
				_stateReport = std::make_unique<StateReport>();
			}
			StateReport& report = *_stateReport;
			TimeStamp& requestedAt = (isKill ? report.KillAt : report.HurtAt);
			if ((isKill || !forced) && requestedAt.GetMillisecondsSince() < AnswerTimeMs) {
				return false;
			}
			if (report.Hurts.size() >= StateReport::MaxHurts) {
				return false;
			}
			if (isKill || !forced) {
				requestedAt = TimeStamp::Now();
			}
			std::int32_t attackerID = -1;
			if (attacker != nullptr) {
				attackerID = (attacker->_player != nullptr ? _levelScriptLoader->GetScriptPlayerID(attacker->_player) : attacker->_remotePlayerID);
			}
			report.Hurts.push_back({ damage, attackerID, forced });
			return willBeHurt;
		}
		void jjPLAYER::SetRemotePlayer(std::int32_t playerID) {
			_remotePlayerID = playerID;
			isLocal = false;
			RefreshRemotePlayer();
		}
		bool jjPLAYER::RefreshRemotePlayer() {
			isActive = (GetRemoteActor() != nullptr);
#if defined(WITH_MULTIPLAYER)
			if (const auto* remote = GetRemoteInfo(_levelScriptLoader, _remotePlayerID)) {
				clientID = std::int32_t(remote->ClientID);
			}
			auto* mpHandler = runtime_cast<Multiplayer::MpLevelHandler>(_levelScriptLoader->GetLevelHandler());
			flag = (mpHandler != nullptr && mpHandler->IsCarryingFlag(std::uint32_t(_remotePlayerID)) ? 1 : 0);
#endif
			return isActive;
		}
		void jjPLAYER::LeaveBossFight() {
			_bossLostByDeath = true;
			bossActive = false;
			_syncedBossActive = false;
		}
		void jjPLAYER::Rebind(Actors::Player* player) {
			// The override was owned by the previous actor
			_player = player;
			_override = nullptr;
			isActive = (player != nullptr);
			_seenSpringLaunches = (player != nullptr ? player->_springLaunchCount : 0);
			_hasLaunchSpeed[0] = _hasLaunchSpeed[1] = false;
			if (player != nullptr) {
				UpdateDrawOverride();
			}
		}
	}

	Legacy::jjWEAPON* LevelScriptLoader::GetWeapon(std::int32_t number)
	{
		// The options of the level itself, so the game plays by what a script changes; the entry 0 of JJ2+ is no
		// weapon, it's a scratch one
		if (number >= 1 && number <= std::int32_t(WeaponType::Count)) {
			if (WeaponDefinition* definition = _levelHandler->GetWritableWeaponDefinition(WeaponType(number - 1))) {
				return &definition->Options;
			}
		}
		return &_scratchWeapon;
	}

	Vector2i LevelScriptLoader::GetPlayerSubscreenPosition(Actors::Player* player) const
	{
		for (const auto& viewport : _levelHandler->_assignedViewports) {
			if (viewport->GetTargetActor() == player) {
				// From the left edge of the part the world is shown in, unless the HUD is drawn
				if (_drawingHud) {
					Vector2f pos = viewport->GetHudArea().GetLocation() / GetHudScale();
					return Vector2i(std::int32_t(pos.X), std::int32_t(pos.Y));
				}
				Rectf bounds = viewport->GetBounds();
				return Vector2i(std::int32_t(bounds.X) - _levelHandler->_gameArea.X, std::int32_t(bounds.Y) - _levelHandler->_gameArea.Y);
			}
		}
		return {};
	}

	Vector2f LevelScriptLoader::GetPlayerCameraPosition(Actors::Player* player) const
	{
#if defined(WITH_DYNAMIC_SPLITSCREEN)
		if (_drawingHud) {
			for (const auto& viewport : _levelHandler->_assignedViewports) {
				if (viewport->GetTargetActor() == player && viewport->IsInCell()) {
					// The HUD isn't where the view is, so it's the place under its corner, and what is drawn relatively to it fits
					const Vector2f playerHudPos = viewport->WorldToHud(player->GetPos());
					return player->GetPos() - (playerHudPos - viewport->GetHudArea().GetLocation()) / GetHudScale();
				}
			}
		}
#endif
		// The view can be a pixel above the level, and anywhere for a frame after a warp, scripts index arrays of tiles by it
		Rectf view = _levelHandler->GetCameraView(player);
		Recti levelBounds = _levelHandler->GetLevelBounds();
		return Vector2f(view.W <= float(levelBounds.W) ? std::clamp(view.X, 0.0f, float(levelBounds.W) - view.W) : view.X,
			view.H <= float(levelBounds.H) ? std::clamp(view.Y, 0.0f, float(levelBounds.H) - view.H) : view.Y);
	}

	jjWEAPON* get_jjWEAPON(int index) {
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return owner->GetWeapon(index);
	}

	static bool get_jjWEAPON_infinite(jjWEAPON* self) {
		return self->Infinite;
	}
	static bool set_jjWEAPON_infinite(jjWEAPON* self, bool value) {
		if (self->Infinite == value) {
			return value;
		}
		// The ammo the players have is read as it was and written as it is now, set_ammo() converts it
		auto owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		for (std::int32_t number = 1; number <= std::int32_t(WeaponType::Count); number++) {
			if (owner->GetWeapon(number) != self) {
				continue;
			}
			for (Actors::Player* player : owner->GetPlayers()) {
				if (jjPLAYER* p = owner->GetPlayerBackingStore(player)) {
					std::int32_t ammo = p->get_ammo(std::uint8_t(number));
					self->Infinite = value;
					p->set_ammo(std::uint8_t(number), ammo);
					self->Infinite = !value;
				}
			}
			break;
		}
		self->Infinite = value;
		return value;
	}

	jjCHARACTER* get_jjCHARACTER(int index) {
		auto* owner = ScriptLoader::FromActiveContext<LevelScriptLoader>();
		return owner->GetCharacter(CharToPlayerType(std::uint32_t(index)));
	}

	Legacy::jjCHARACTER* LevelScriptLoader::GetCharacter(PlayerType type)
	{
		constexpr std::int32_t Count = std::int32_t(PlayerType::Bird2) - std::int32_t(PlayerType::Jazz) + 1;
		std::int32_t index = std::int32_t(type) - std::int32_t(PlayerType::Jazz);
		if (index < 0 || index >= Count) {
			// Not a character, writes go nowhere
			_scratchCharacter = {};
			return &_scratchCharacter;
		}

		if (_characters == nullptr) {
			_characters = std::make_unique<jjCHARACTER[]>(Count);
			for (std::int32_t i = 0; i < Count; i++) {
				CharacterProfile profile = CharacterProfile::GetDefault(PlayerType(std::int32_t(PlayerType::Jazz) + i));
				jjCHARACTER& c = _characters[i];
				c.airJump = std::int32_t(profile.AirJump);
				c.groundJump = std::int32_t(profile.GroundJump);
				c.doubleJumpCountMax = profile.DoubleJumpCountMax;
				c.doubleJumpXSpeed = profile.DoubleJumpSpeedX;
				c.doubleJumpYSpeed = profile.DoubleJumpSpeedY;
				c.helicopterDurationMax = profile.CopterDurationMax;
				c.helicopterXSpeed = profile.CopterSpeedX;
				c.helicopterYSpeed = profile.CopterSpeedY;
				c.canHurt = profile.CanHurt;
				c.canRun = profile.CanRun;
				c.morphBoxCycle = profile.MorphBoxCycle;
			}
		}
		return &_characters[index];
	}

	CharacterProfile LevelScriptLoader::GetCharacterProfile(PlayerType type) const
	{
		CharacterProfile profile = CharacterProfile::GetDefault(type);
		std::int32_t index = std::int32_t(type) - std::int32_t(PlayerType::Jazz);
		if (_characters == nullptr || index < 0 || index > std::int32_t(PlayerType::Bird2) - std::int32_t(PlayerType::Jazz)) {
			return profile;
		}

		const jjCHARACTER& c = _characters[index];
		profile.AirJump = (c.airJump >= airjumpNONE && c.airJump <= airjumpSPAZ ? CharacterAirJump(c.airJump) : CharacterAirJump::None);
		profile.GroundJump = (c.groundJump >= groundjumpNONE && c.groundJump <= groundjumpLORI ? CharacterGroundJump(c.groundJump) : CharacterGroundJump::Crouch);
		profile.DoubleJumpCountMax = c.doubleJumpCountMax;
		profile.DoubleJumpSpeedX = c.doubleJumpXSpeed;
		profile.DoubleJumpSpeedY = c.doubleJumpYSpeed;
		profile.CopterDurationMax = c.helicopterDurationMax;
		profile.CopterSpeedX = c.helicopterXSpeed;
		profile.CopterSpeedY = c.helicopterYSpeed;
		profile.CanHurt = c.canHurt;
		profile.CanRun = c.canRun;
		profile.MorphBoxCycle = c.morphBoxCycle;
		return profile;
	}

	void LevelScriptLoader::RegisterLegacyPlayer(asIScriptEngine* engine)
	{
		// TODO
		engine->RegisterObjectType("jjPLAYER", sizeof(jjPLAYER), asOBJ_REF | asOBJ_NOCOUNT);
		engine->RegisterGlobalFunction("const int get_jjPlayerCount()", asFUNCTION(get_jjPlayerCount), asCALL_CDECL);
		engine->RegisterGlobalFunction("const int get_jjLocalPlayerCount()", asFUNCTION(get_jjLocalPlayerCount), asCALL_CDECL);
		/** @deprecated Use @ref jjLocalPlayers or @ref jjPlayers instead, or the player a hook gets as its parameter. */
		engine->RegisterGlobalFunction("jjPLAYER@ get_jjP()", asFUNCTION(get_jjP), asCALL_CDECL); // Deprecated
		/**
		 * @brief Alias of @ref jjP, the only global without the `jj` prefix
		 * @deprecated Use @ref jjLocalPlayers or @ref jjPlayers instead, or the player a hook gets as its parameter.
		 */
		engine->RegisterGlobalFunction("jjPLAYER@ get_p()", asFUNCTION(get_jjP), asCALL_CDECL); // Deprecated
		engine->RegisterGlobalFunction("jjPLAYER@ get_jjPlayers(uint8)", asFUNCTION(get_jjPlayers), asCALL_CDECL);
		engine->RegisterGlobalFunction("jjPLAYER@ get_jjLocalPlayers(uint8)", asFUNCTION(get_jjLocalPlayers), asCALL_CDECL);

		engine->SetDefaultNamespace("WEAPON");
		/**
		 * @brief Weapon a player can use
		 *
		 * Numbered from 1, so plain numbers 1 to 9 work in their place, e.g. as an index of @ref jjPLAYER::ammo or @ref jjWeapons.
		 */
		engine->RegisterEnum("Weapon");
		engine->RegisterEnumValue("Weapon", "BLASTER", 1);
		engine->RegisterEnumValue("Weapon", "BOUNCER", 2);
		engine->RegisterEnumValue("Weapon", "ICE", 3);
		engine->RegisterEnumValue("Weapon", "SEEKER", 4);
		engine->RegisterEnumValue("Weapon", "RF", 5);
		engine->RegisterEnumValue("Weapon", "TOASTER", 6);
		engine->RegisterEnumValue("Weapon", "TNT", 7);
		engine->RegisterEnumValue("Weapon", "GUN8", 8);	///< Pepper spray, or the fireball gun when it is enabled
		engine->RegisterEnumValue("Weapon", "GUN9", 9);	///< Electro blaster, or the blade gun when it is enabled
		engine->RegisterEnumValue("Weapon", "CURRENT", 0);	///< The weapon the player has selected
		/**
		 * @brief How a weapon fires while the fire key is held
		 *
		 * Used by @ref jjWEAPON::style.
		 */
		engine->RegisterEnum("Style");
		engine->RegisterEnumValue("Style", "NORMAL", wsNORMAL);	///< Fires repeatedly, as fast as @ref jjPLAYER::fastfire allows
		engine->RegisterEnumValue("Style", "MISSILE", wsMISSILE);	///< Fires once per press of the fire key
		engine->RegisterEnumValue("Style", "POPCORN", wsPOPCORN);	///< Fires repeatedly by @ref jjPLAYER::fastfire, but never faster than a fixed limit
		engine->RegisterEnumValue("Style", "CAPPED", wsCAPPED);	///< Like NORMAL, but pressing fire faster doesn't beat @ref jjPLAYER::fastfire
		/**
		 * @brief Older name of CAPPED
		 * @deprecated Use @ref WEAPON::CAPPED instead, this is only its older name.
		 */
		engine->RegisterEnumValue("Style", "TUNA", wsCAPPED); // Deprecated
		engine->SetDefaultNamespace("SPREAD");
		/**
		 * @brief How many bullets a weapon fires at once and where
		 *
		 * Used by @ref jjWEAPON::spread.
		 */
		engine->RegisterEnum("Spread");
		engine->RegisterEnumValue("Spread", "NORMAL", wspNORMAL);	///< One bullet
		engine->RegisterEnumValue("Spread", "ICE", wspNORMALORDIRECTIONANDAIM);	///< NORMAL without a powerup, ICEPU with it
		engine->RegisterEnumValue("Spread", "ICEPU", wspDIRECTIONANDAIM);	///< Two bullets, one where the player faces and one where it aims
		engine->RegisterEnumValue("Spread", "RF", wspDOUBLEORTRIPLE);	///< RFNORMAL without a powerup, RFPU with it
		engine->RegisterEnumValue("Spread", "RFNORMAL", wspDOUBLE);	///< Two bullets, angled up and down
		engine->RegisterEnumValue("Spread", "RFPU", wspTRIPLE);	///< Three bullets, angled up, straight and angled down
		engine->RegisterEnumValue("Spread", "TOASTER", wspREFLECTSFASTFIRE);	///< One bullet whose speed depends partly on @ref jjPLAYER::fastfire
		engine->RegisterEnumValue("Spread", "GUN8", wspNORMALORBBGUN);	///< NORMAL when the fireball gun is enabled, PEPPERSPRAY otherwise
		engine->RegisterEnumValue("Spread", "PEPPERSPRAY", wspBBGUN);	///< Two bullets of pepper spray
		engine->SetDefaultNamespace("GEM");
		/** @brief Color of a gem */
		engine->RegisterEnum("Color");
		engine->RegisterEnumValue("Color", "RED", 1);
		engine->RegisterEnumValue("Color", "GREEN", 2);
		engine->RegisterEnumValue("Color", "BLUE", 3);
		engine->RegisterEnumValue("Color", "PURPLE", 4);
		engine->SetDefaultNamespace("SHIELD");
		/** @brief Shield a player can have */
		engine->RegisterEnum("Shield");
		engine->RegisterEnumValue("Shield", "NONE", 0);	///< No shield
		engine->RegisterEnumValue("Shield", "FIRE", 1);
		engine->RegisterEnumValue("Shield", "BUBBLE", 2);	///< Water shield, same as WATER
		engine->RegisterEnumValue("Shield", "WATER", 2);	///< Same as BUBBLE
		engine->RegisterEnumValue("Shield", "LIGHTNING", 3);	///< Same as PLASMA
		engine->RegisterEnumValue("Shield", "PLASMA", 3);	///< Same as LIGHTNING
		engine->RegisterEnumValue("Shield", "LASER", 4);

		engine->SetDefaultNamespace("");
		engine->RegisterObjectMethod("jjPLAYER", "int get_score() const", asMETHOD(jjPLAYER, get_score), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_score(int)", asMETHOD(jjPLAYER, set_score), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_scoreDisplayed() const", asMETHOD(jjPLAYER, get_scoreDisplayed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_scoreDisplayed(int)", asMETHOD(jjPLAYER, set_scoreDisplayed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int setScore(int score)", asMETHOD(jjPLAYER, setScore), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_xPos() const", asMETHOD(jjPLAYER, get_xPos), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float set_xPos(float)", asMETHOD(jjPLAYER, set_xPos), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_yPos() const", asMETHOD(jjPLAYER, get_yPos), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float set_yPos(float)", asMETHOD(jjPLAYER, set_yPos), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_xAcc() const", asMETHOD(jjPLAYER, get_xAcc), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float set_xAcc(float)", asMETHOD(jjPLAYER, set_xAcc), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_yAcc() const", asMETHOD(jjPLAYER, get_yAcc), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float set_yAcc(float)", asMETHOD(jjPLAYER, set_yAcc), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_xOrg() const", asMETHOD(jjPLAYER, get_xOrg), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float set_xOrg(float)", asMETHOD(jjPLAYER, set_xOrg), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_yOrg() const", asMETHOD(jjPLAYER, get_yOrg), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float set_yOrg(float)", asMETHOD(jjPLAYER, set_yOrg), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_xSpeed() const", asMETHOD(jjPLAYER, get_xSpeed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float set_xSpeed(float)", asMETHOD(jjPLAYER, set_xSpeed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_ySpeed() const", asMETHOD(jjPLAYER, get_ySpeed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float set_ySpeed(float)", asMETHOD(jjPLAYER, set_ySpeed), asCALL_THISCALL);
		engine->RegisterObjectProperty("jjPLAYER", "float jumpStrength", asOFFSET(jjPLAYER, jumpStrength));
		engine->RegisterObjectMethod("jjPLAYER", "int8 get_frozen() const", asMETHOD(jjPLAYER, get_frozen), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int8 set_frozen(int8)", asMETHOD(jjPLAYER, set_frozen), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void freeze(bool frozen = true)", asMETHOD(jjPLAYER, freeze), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_currTile() const", asMETHOD(jjPLAYER, get_currTile), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool startSugarRush(int time = 1400)", asMETHOD(jjPLAYER, startSugarRush), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int8 get_health() const", asMETHOD(jjPLAYER, get_health), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int8 set_health(int8)", asMETHOD(jjPLAYER, set_health), asCALL_THISCALL);
		engine->RegisterObjectProperty("jjPLAYER", "const int warpID", asOFFSET(jjPLAYER, warpID));
		engine->RegisterObjectMethod("jjPLAYER", "int get_fastfire() const", asMETHOD(jjPLAYER, get_fastfire), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_fastfire(int)", asMETHOD(jjPLAYER, set_fastfire), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "uint8 get_currWeapon() const", asMETHOD(jjPLAYER, get_currWeapon), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "uint8 set_currWeapon(uint8)", asMETHOD(jjPLAYER, set_currWeapon), asCALL_THISCALL);
		
		//engine->RegisterObjectMethod("jjPLAYER", "int get_lives() const", asMETHOD(jjPLAYER, get_lives), asCALL_THISCALL);
		//engine->RegisterObjectMethod("jjPLAYER", "int set_lives(int)", asMETHOD(jjPLAYER, set_lives), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_lives() const", asMETHOD(jjPLAYER, get_lives), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_lives(int)", asMETHOD(jjPLAYER, set_lives), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "int get_invincibility() const", asMETHOD(jjPLAYER, get_invincibility), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_invincibility(int)", asMETHOD(jjPLAYER, set_invincibility), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_blink() const", asMETHOD(jjPLAYER, get_blink), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_blink(int)", asMETHOD(jjPLAYER, set_blink), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int extendInvincibility(int duration)", asMETHOD(jjPLAYER, extendInvincibility), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_food() const", asMETHOD(jjPLAYER, get_food), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_food(int)", asMETHOD(jjPLAYER, set_food), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_coins() const", asMETHOD(jjPLAYER, get_coins), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_coins(int)", asMETHOD(jjPLAYER, set_coins), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool testForCoins(int numberOfCoins)", asMETHOD(jjPLAYER, testForCoins), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_gems(GEM::Color) const", asMETHOD(jjPLAYER, get_gems), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_gems(GEM::Color, int)", asMETHOD(jjPLAYER, set_gems), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool testForGems(int numberOfGems, GEM::Color type)", asMETHOD(jjPLAYER, testForGems), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_shieldType() const", asMETHOD(jjPLAYER, get_shieldType), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_shieldType(int)", asMETHOD(jjPLAYER, set_shieldType), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_shieldTime() const", asMETHOD(jjPLAYER, get_shieldTime), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_shieldTime(int)", asMETHOD(jjPLAYER, set_shieldTime), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_ballTime() const", asMETHOD(jjPLAYER, get_rolling), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_ballTime(int)", asMETHOD(jjPLAYER, set_rolling), asCALL_THISCALL);
		engine->RegisterObjectProperty("jjPLAYER", "int boss", asOFFSET(jjPLAYER, bossNumber));
		engine->RegisterObjectProperty("jjPLAYER", "bool bossActivated", asOFFSET(jjPLAYER, bossActive));
		engine->RegisterObjectMethod("jjPLAYER", "int8 get_direction() const", asMETHOD(jjPLAYER, get_direction), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int8 set_direction(int8)", asMETHOD(jjPLAYER, set_direction), asCALL_THISCALL);
		engine->RegisterObjectProperty("jjPLAYER", "int platform", asOFFSET(jjPLAYER, platform));
		engine->RegisterObjectProperty("jjPLAYER", "const int flag", asOFFSET(jjPLAYER, flag));
		engine->RegisterObjectProperty("jjPLAYER", "const int clientID", asOFFSET(jjPLAYER, clientID));
		engine->RegisterObjectMethod("jjPLAYER", "int8 get_playerID() const", asMETHOD(jjPLAYER, get_playerID), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_localPlayerID() const", asMETHOD(jjPLAYER, get_localPlayerID), asCALL_THISCALL);
		/**
		 * @brief Whether the player isn't on the blue team
		 *
		 * Also true for the green and yellow teams, use team instead.
		 */
		engine->RegisterObjectMethod("jjPLAYER", "bool get_teamRed() const", asMETHOD(jjPLAYER, get_teamRed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_running() const", asMETHOD(jjPLAYER, get_running), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_running(bool)", asMETHOD(jjPLAYER, set_running), asCALL_THISCALL);
		/** @deprecated Use @ref jjPLAYER::doubleJumpCount instead, which also supports more jumps in the air. */
		engine->RegisterObjectMethod("jjPLAYER", "bool get_alreadyDoubleJumped() const", asMETHOD(jjPLAYER, get_alreadyDoubleJumped), asCALL_THISCALL); // Deprecated
		engine->RegisterObjectMethod("jjPLAYER", "bool set_alreadyDoubleJumped(bool)", asMETHOD(jjPLAYER, set_alreadyDoubleJumped), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_doubleJumpCount() const", asMETHOD(jjPLAYER, get_doubleJumpCount), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_doubleJumpCount(int)", asMETHOD(jjPLAYER, set_doubleJumpCount), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_stoned() const", asMETHOD(jjPLAYER, get_stoned), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_stoned(int)", asMETHOD(jjPLAYER, set_stoned), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_buttstomp() const", asMETHOD(jjPLAYER, get_buttstomp), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_buttstomp(int)", asMETHOD(jjPLAYER, set_buttstomp), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_helicopter() const", asMETHOD(jjPLAYER, get_helicopter), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_helicopter(int)", asMETHOD(jjPLAYER, set_helicopter), asCALL_THISCALL);
		engine->RegisterObjectProperty("jjPLAYER", "int helicopterElapsed", asOFFSET(jjPLAYER, helicopterElapsed));
		engine->RegisterObjectMethod("jjPLAYER", "int get_specialMove() const", asMETHOD(jjPLAYER, get_specialMove), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_specialMove(int)", asMETHOD(jjPLAYER, set_specialMove), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_idle() const", asMETHOD(jjPLAYER, get_idle), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_idle(int)", asMETHOD(jjPLAYER, set_idle), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void suckerTube(int xSpeed, int ySpeed, bool center, bool noclip = false, bool trigSample = false)", asMETHOD(jjPLAYER, suckerTube), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void poleSpin(float xSpeed, float ySpeed, uint delay = 70)", asMETHOD(jjPLAYER, poleSpin), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void spring(float xSpeed, float ySpeed, bool keepZeroSpeeds, bool sample)", asMETHOD(jjPLAYER, spring), asCALL_THISCALL);

		engine->RegisterObjectProperty("jjPLAYER", "const bool isLocal", asOFFSET(jjPLAYER, isLocal));
		engine->RegisterObjectProperty("jjPLAYER", "const bool isActive", asOFFSET(jjPLAYER, isActive));
		engine->RegisterObjectMethod("jjPLAYER", "bool get_isConnecting() const", asMETHOD(jjPLAYER, get_isConnecting), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_isIdle() const", asMETHOD(jjPLAYER, get_isIdle), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_isOut() const", asMETHOD(jjPLAYER, get_isOut), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_isSpectating() const", asMETHOD(jjPLAYER, get_isSpectating), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_isInGame() const", asMETHOD(jjPLAYER, get_isInGame), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "string get_name() const", asMETHOD(jjPLAYER, get_name), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "string get_nameUnformatted() const", asMETHOD(jjPLAYER, get_nameUnformatted), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool setName(const string &in name)", asMETHOD(jjPLAYER, setName), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int8 get_light() const", asMETHOD(jjPLAYER, get_light), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int8 set_light(int8)", asMETHOD(jjPLAYER, set_light), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "uint32 get_fur() const", asMETHOD(jjPLAYER, get_fur), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "uint32 set_fur(uint32)", asMETHOD(jjPLAYER, set_fur), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void furGet(uint8 &out a, uint8 &out b, uint8 &out c, uint8 &out d) const", asMETHOD(jjPLAYER, getFur), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void furSet(uint8 a, uint8 b, uint8 c, uint8 d)", asMETHOD(jjPLAYER, setFur), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "bool get_noFire() const", asMETHOD(jjPLAYER, get_noFire), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_noFire(bool)", asMETHOD(jjPLAYER, set_noFire), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_antiGrav() const", asMETHOD(jjPLAYER, get_antiGrav), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_antiGrav(bool)", asMETHOD(jjPLAYER, set_antiGrav), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_invisibility() const", asMETHOD(jjPLAYER, get_invisibility), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_invisibility(bool)", asMETHOD(jjPLAYER, set_invisibility), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_noclipMode() const", asMETHOD(jjPLAYER, get_noclipMode), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_noclipMode(bool)", asMETHOD(jjPLAYER, set_noclipMode), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "uint8 get_lighting() const", asMETHOD(jjPLAYER, get_lighting), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "uint8 set_lighting(uint8)", asMETHOD(jjPLAYER, set_lighting), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "uint8 resetLight()", asMETHOD(jjPLAYER, resetLight), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "bool get_keyLeft() const", asMETHOD(jjPLAYER, get_playerKeyLeftPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_keyRight() const", asMETHOD(jjPLAYER, get_playerKeyRightPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_keyUp() const", asMETHOD(jjPLAYER, get_playerKeyUpPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_keyDown() const", asMETHOD(jjPLAYER, get_playerKeyDownPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_keyFire() const", asMETHOD(jjPLAYER, get_playerKeyFirePressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_keySelect() const", asMETHOD(jjPLAYER, get_playerKeySelectPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_keyJump() const", asMETHOD(jjPLAYER, get_playerKeyJumpPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_keyRun() const", asMETHOD(jjPLAYER, get_playerKeyRunPressed), asCALL_THISCALL);
		// The value a setter returns is the value of the assignment, so `a.keyLeft = a.keyRight = false` needs it
		engine->RegisterObjectMethod("jjPLAYER", "bool set_keyLeft(bool)", asMETHOD(jjPLAYER, set_playerKeyLeftPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_keyRight(bool)", asMETHOD(jjPLAYER, set_playerKeyRightPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_keyUp(bool)", asMETHOD(jjPLAYER, set_playerKeyUpPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_keyDown(bool)", asMETHOD(jjPLAYER, set_playerKeyDownPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_keyFire(bool)", asMETHOD(jjPLAYER, set_playerKeyFirePressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_keySelect(bool)", asMETHOD(jjPLAYER, set_playerKeySelectPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_keyJump(bool)", asMETHOD(jjPLAYER, set_playerKeyJumpPressed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_keyRun(bool)", asMETHOD(jjPLAYER, set_playerKeyRunPressed), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "bool get_powerup(uint8) const", asMETHOD(jjPLAYER, get_powerup), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_powerup(uint8, bool)", asMETHOD(jjPLAYER, set_powerup), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_ammo(uint8) const", asMETHOD(jjPLAYER, get_ammo), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_ammo(uint8, int)", asMETHOD(jjPLAYER, set_ammo), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "bool offsetPosition(int xPixels, int yPixels)", asMETHOD(jjPLAYER, offsetPosition), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool warpToTile(int xTile, int yTile, bool fast = false)", asMETHOD(jjPLAYER, warpToTile), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool warpToID(uint8 warpID, bool fast = false)", asMETHOD(jjPLAYER, warpToID), asCALL_THISCALL);

		engine->SetDefaultNamespace("CHAR");
		/**
		 * @brief Character a player can be
		 *
		 * Each value is the index of the animation set the character uses.
		 */
		engine->RegisterEnum("Char");
		engine->RegisterEnumValue("Char", "JAZZ", Legacy::AnimationTables::GetSetID(mJAZZ, versionTSF));
		engine->RegisterEnumValue("Char", "SPAZ", Legacy::AnimationTables::GetSetID(mSPAZ, versionTSF));
		engine->RegisterEnumValue("Char", "LORI", Legacy::AnimationTables::GetSetID(mLORI, versionTSF));

		engine->RegisterEnumValue("Char", "BIRD", Legacy::AnimationTables::GetSetID(mBIRD, versionTSF));
		engine->RegisterEnumValue("Char", "BIRD2", Legacy::AnimationTables::GetSetID(mCHUCK, versionTSF));	///< Bird using the sprites of Chuck
		engine->RegisterEnumValue("Char", "FROG", Legacy::AnimationTables::GetSetID(mFROG, versionTSF));
		engine->SetDefaultNamespace("");

		engine->RegisterObjectMethod("jjPLAYER", "CHAR::Char morph(bool rabbitsOnly = false, bool morphEffect = true)", asMETHOD(jjPLAYER, morph), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "CHAR::Char morphTo(CHAR::Char charNew, bool morphEffect = true)", asMETHOD(jjPLAYER, morphTo), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "CHAR::Char revertMorph(bool morphEffect = true)", asMETHOD(jjPLAYER, revertMorph), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "CHAR::Char get_charCurr() const", asMETHOD(jjPLAYER, get_charCurr), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "CHAR::Char get_charOrig() const", asMETHOD(jjPLAYER, get_charOrig), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "CHAR::Char set_charOrig(CHAR::Char)", asMETHOD(jjPLAYER, set_charOrig), asCALL_THISCALL);

		engine->SetDefaultNamespace("TEAM");
		/** @brief Team in team-based game modes */
		engine->RegisterEnum("Color");
		engine->RegisterEnumValue("Color", "NEUTRAL", -1);	///< No team
		engine->RegisterEnumValue("Color", "BLUE", 0);
		engine->RegisterEnumValue("Color", "RED", 1);
		engine->RegisterEnumValue("Color", "GREEN", 2);
		engine->RegisterEnumValue("Color", "YELLOW", 3);
		engine->SetDefaultNamespace("");

		engine->SetDefaultNamespace("CHAT");
		/**
		 * @brief Kind of a chat message
		 *
		 * @partialsupport @ref onLocalChat() and `onChat()` always get @ref NORMAL, the game has no other messages.
		 */
		engine->RegisterEnum("Type");
		engine->RegisterEnumValue("Type", "NORMAL", 0);	///< Message to everyone
		engine->RegisterEnumValue("Type", "TEAMCHAT", 1);	///< Message to the sender's team
		engine->RegisterEnumValue("Type", "WHISPER", 2);	///< Private message to one player
		engine->RegisterEnumValue("Type", "ME", 3);	///< Action message, as sent by the `/me` command
		engine->SetDefaultNamespace("");
		engine->RegisterObjectMethod("jjPLAYER", "TEAM::Color get_team() const", asMETHOD(jjPLAYER, get_team), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "void kill()", asMETHOD(jjPLAYER, kill), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool hurt(int8 damage = 1, bool forceHurt = false, jjPLAYER@ attacker = null)", asMETHOD(jjPLAYER, hurt), asCALL_THISCALL);

		/**
		 * @brief Returns the players of the given client, see @ref jjPLAYER::clientID
		 *
		 * Those of the server's own machine for 0. Returns `null` everywhere but on the server of an online game.
		 */
		engine->RegisterGlobalFunction("array<jjPLAYER@>@ jjPlayersWithClientID(int clientID)", asFUNCTION(jjPlayersWithClientID), asCALL_CDECL);

		engine->SetDefaultNamespace("TIMER");
		/** @brief State of a player's timer */
		engine->RegisterEnum("State");
		engine->RegisterEnumValue("State", "STOPPED", 0);
		engine->RegisterEnumValue("State", "STARTED", 1);
		engine->RegisterEnumValue("State", "PAUSED", 2);
		engine->SetDefaultNamespace("STRING");
		/** @brief How drawn text is styled or animated */
		engine->RegisterEnum("Mode");
		engine->RegisterEnumValue("Mode", "NORMAL", 0);
		engine->RegisterEnumValue("Mode", "DARK", 1);
		engine->RegisterEnumValue("Mode", "RIGHTALIGN", 2);	///< Text ends at the given position instead of starting there
		engine->RegisterEnumValue("Mode", "BOUNCE", 3);
		engine->RegisterEnumValue("Mode", "SPIN", 4);
		engine->RegisterEnumValue("Mode", "PALSHIFT", 5);
		/** @brief Size of text */
		engine->RegisterEnum("Size");
		engine->RegisterEnumValue("Size", "SMALL", 1);
		engine->RegisterEnumValue("Size", "MEDIUM", 0);
		engine->RegisterEnumValue("Size", "LARGE", 2);
		engine->SetDefaultNamespace("");

		/**
		 * @brief Shows a message to the local player
		 *
		 * Small text is added to the messages at the bottom of the screen, other sizes are shown in big letters the
		 * way a Text event shows text.
		 * @param text Text of the message
		 * @param sendToAll Whether a multiplayer server shows it to every player, itself included
		 * @param size @ref STRING::Size of the text
		 */
		engine->RegisterGlobalFunction("void jjAlert(const ::string &in text, bool sendToAll = false, STRING::Size size = STRING::SMALL)", asFUNCTION(jjAlert), asCALL_CDECL);
		/**
		 * @brief Writes text to the log
		 *
		 * @param text Text to write
		 * @param timestamp Currently ignored
		 * @partialsupport The text isn't shown in the game. The `timestamp` parameter is currently ignored.
		 */
		engine->RegisterGlobalFunction("void jjPrint(const ::string &in text, bool timestamp = false)", asFUNCTION(jjPrint), asCALL_CDECL);
		/**
		 * @brief Writes debugging text to the log
		 *
		 * Written as a debug message, so it only appears when the log includes those.
		 * @param text Text to write
		 * @param timestamp Currently ignored
		 * @partialsupport The `timestamp` parameter is currently ignored.
		 */
		engine->RegisterGlobalFunction("void jjDebug(const ::string &in text, bool timestamp = false)", asFUNCTION(jjDebug), asCALL_CDECL);
		/**
		 * @brief Sends a line of chat
		 *
		 * The text is added to the messages at the bottom of the screen. Of the commands, text starting with `/`,
		 * `/smhealth` sets the maximum health of the players, `/maxresolution` sets what @ref jjResolutionMaxWidth
		 * and @ref jjResolutionMaxHeight report, `/difficulty` sets @ref jjDifficulty and `/trigger <id> on|off` sets
		 * a trigger. In multiplayer the local player says it to the others, as typed in the chat (without telling
		 * @ref onLocalChat()).
		 *
		 * A script of the server of an online game can also run these, the number of a player is its
		 * @ref jjPLAYER::playerID plus 1:
		 * -   `/bluescore`, `/redscore`, `/greenscore` and `/yellowscore <score>` --- sets the score of a team
		 * -   `/maxscore <score>` --- sets the score that wins the round (@ref jjMaxScore)
		 * -   `/k all` and `/k <number>` --- roasts players, it doesn't count as a death
		 * -   `/forcespectate <number> on|off` --- makes a player spectate, or lets it play again
		 * -   `/swap <number> <color>` --- moves a player to a team
		 * -   `/stop` --- ends the round, `/r` --- starts the level again (not in its first seconds)
		 * -   `/battle`, `/tb`, `/race`, `/treasure`, `/ctf`, `/coop`, `/rt`, `/lrs`, `/xlrs`, `/pest`, `/tlrs`, `/jb`,
		 *     `/dctf`, `/fr`, `/dom`, `/hh` and `/gamemode <name>` --- changes the game mode
		 * @param text Text of the message
		 * @param teamchat Currently ignored
		 * @partialsupport `teamchat` is ignored, and so are the other commands of a multiplayer server.
		 */
		engine->RegisterGlobalFunction("void jjChat(const ::string &in text, bool teamchat = false)", asFUNCTION(jjChat), asCALL_CDECL);
		/**
		 * @brief Writes a console message
		 *
		 * The text is added to the messages at the bottom of the screen as an important message, and to the log.
		 * @param text Text of the message
		 * @param sendToAll Whether a multiplayer server writes it to every player, itself included
		 */
		engine->RegisterGlobalFunction("void jjConsole(const ::string &in text, bool sendToAll = false)", asFUNCTION(jjConsole), asCALL_CDECL);
		/**
		 * @brief Writes text to the log
		 *
		 * Written as a debug message, so it only appears when the log includes those. The text isn't shown in the
		 * game.
		 */
		engine->RegisterGlobalFunction("void jjSpy(const ::string &in text)", asFUNCTION(jjSpy), asCALL_CDECL);

		engine->RegisterObjectMethod("jjPLAYER", "TIMER::State get_timerState() const", asMETHOD(jjPLAYER, get_timerState), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_timerPersists() const", asMETHOD(jjPLAYER, get_timerPersists), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool set_timerPersists(bool)", asMETHOD(jjPLAYER, set_timerPersists), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "TIMER::State timerStart(int ticks, bool startPaused = false)", asMETHOD(jjPLAYER, timerStart), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "TIMER::State timerPause()", asMETHOD(jjPLAYER, timerPause), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "TIMER::State timerResume()", asMETHOD(jjPLAYER, timerResume), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "TIMER::State timerStop()", asMETHOD(jjPLAYER, timerStop), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_timerTime() const", asMETHOD(jjPLAYER, get_timerTime), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int set_timerTime(int)", asMETHOD(jjPLAYER, set_timerTime), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void timerFunction(const string functionName)", asMETHOD(jjPLAYER, timerFunction), asCALL_THISCALL);
		/** @brief Callback that takes no arguments */
		engine->RegisterFuncdef("void jjVOIDFUNC()");
		engine->RegisterObjectMethod("jjPLAYER", "void timerFunction(jjVOIDFUNC@ function)", asMETHOD(jjPLAYER, timerFunctionPtr), asCALL_THISCALL);
		/** @brief Callback that takes a player */
		engine->RegisterFuncdef("void jjVOIDFUNCPLAYER(jjPLAYER@)");
		engine->RegisterObjectMethod("jjPLAYER", "void timerFunction(jjVOIDFUNCPLAYER@ function)", asMETHOD(jjPLAYER, timerFunctionFuncPtr), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "bool activateBoss(bool activate = true)", asMETHOD(jjPLAYER, activateBoss), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool limitXScroll(uint16 left, uint16 width)", asMETHOD(jjPLAYER, limitXScroll), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void cameraFreeze(float xPixel, float yPixel, bool centered, bool instant)", asMETHOD(jjPLAYER, cameraFreezeFF), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void cameraFreeze(bool xUnfreeze, float yPixel, bool centered, bool instant)", asMETHOD(jjPLAYER, cameraFreezeBF), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void cameraFreeze(float xPixel, bool yUnfreeze, bool centered, bool instant)", asMETHOD(jjPLAYER, cameraFreezeFB), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void cameraFreeze(bool xUnfreeze, bool yUnfreeze, bool centered, bool instant)", asMETHOD(jjPLAYER, cameraFreezeBB), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void cameraUnfreeze(bool instant = true)", asMETHOD(jjPLAYER, cameraUnfreeze), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void showText(string &in text, STRING::Size size = STRING::SMALL)", asMETHOD(jjPLAYER, showText), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "void showText(uint textID, uint offset, STRING::Size size = STRING::SMALL)", asMETHOD(jjPLAYER, showTextByID), asCALL_THISCALL);

		engine->SetDefaultNamespace("FLIGHT");
		/**
		 * @brief How a player is flying
		 *
		 * Used by @ref jjPLAYER::fly.
		 */
		engine->RegisterEnum("Mode");
		engine->RegisterEnumValue("Mode", "NONE", 0);	///< Not flying
		engine->RegisterEnumValue("Mode", "FLYCARROT", 1);	///< Flying with a copter, as from a fly carrot
		engine->RegisterEnumValue("Mode", "AIRBOARD", -1);	///< Riding an airboard
		engine->SetDefaultNamespace("");
		engine->RegisterObjectMethod("jjPLAYER", "FLIGHT::Mode get_fly() const", asMETHOD(jjPLAYER, get_fly), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "FLIGHT::Mode set_fly(FLIGHT::Mode)", asMETHOD(jjPLAYER, set_fly), asCALL_THISCALL);

		engine->SetDefaultNamespace("DIRECTION");
		/** @brief Direction to fire in */
		engine->RegisterEnum("Dir");
		engine->RegisterEnumValue("Dir", "RIGHT", dirRIGHT);
		engine->RegisterEnumValue("Dir", "LEFT", dirLEFT);
		engine->RegisterEnumValue("Dir", "UP", dirUP);
		engine->RegisterEnumValue("Dir", "CURRENT", dirCURRENT);	///< Where the player currently aims
		engine->SetDefaultNamespace("");

		engine->RegisterObjectMethod("jjPLAYER", "int fireBullet(uint8 gun = 0, bool depleteAmmo = true, bool requireAmmo = true, DIRECTION::Dir direction = DIRECTION::CURRENT)", asMETHOD(jjPLAYER, fireBulletDirection), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int fireBullet(uint8 gun, bool depleteAmmo, bool requireAmmo, float angle)", asMETHOD(jjPLAYER, fireBulletAngle), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "int get_subscreenX() const", asMETHOD(jjPLAYER, get_subscreenX), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_subscreenY() const", asMETHOD(jjPLAYER, get_subscreenY), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_cameraX() const", asMETHOD(jjPLAYER, get_cameraX), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "float get_cameraY() const", asMETHOD(jjPLAYER, get_cameraY), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "int get_deaths() const", asMETHOD(jjPLAYER, get_deaths), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_isJailed() const", asMETHOD(jjPLAYER, get_isJailed), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool get_isZombie() const", asMETHOD(jjPLAYER, get_isZombie), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_lrsLives() const", asMETHOD(jjPLAYER, get_lrsLives), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_roasts() const", asMETHOD(jjPLAYER, get_roasts), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_laps() const", asMETHOD(jjPLAYER, get_laps), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_lapTimeCurrent() const", asMETHOD(jjPLAYER, get_lapTimeCurrent), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_lapTimes(uint) const", asMETHOD(jjPLAYER, get_lapTimes), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "int get_lapTimeBest() const", asMETHOD(jjPLAYER, get_lapTimeBest), asCALL_THISCALL);

		engine->RegisterObjectMethod("jjPLAYER", "bool get_isAdmin() const", asMETHOD(jjPLAYER, get_isAdmin), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYER", "bool hasPrivilege(const string &in privilege, uint moduleID = ::jjScriptModuleID) const", asMETHOD(jjPLAYER, hasPrivilege), asCALL_THISCALL);
	}

	void LevelScriptLoader::RegisterLegacyCharacters(asIScriptEngine* engine)
	{
		/**
		 * @brief Options of one weapon
		 *
		 * Reached through @ref jjWeapons, indexed by @ref WEAPON::Weapon. These are the options the game itself plays the level
		 * by, so changing them changes how the weapon behaves for every player.
		 */
		engine->RegisterObjectType("jjWEAPON", sizeof(jjWEAPON), asOBJ_REF | asOBJ_NOCOUNT);
		engine->RegisterGlobalFunction("jjWEAPON@ get_jjWeapons(int)", asFUNCTION(get_jjWEAPON), asCALL_CDECL);
		/**
		 * @brief Whether the ammo of the weapon never runs out
		 *
		 * The HUD shows such ammo as unlimited. True by default for the blaster only. Changing it converts the ammo
		 * every player has of the weapon accordingly.
		 */
		engine->RegisterObjectMethod("jjWEAPON", "bool get_infinite() const", asFUNCTION(get_jjWEAPON_infinite), asCALL_CDECL_OBJFIRST);
		engine->RegisterObjectMethod("jjWEAPON", "bool set_infinite(bool)", asFUNCTION(set_jjWEAPON_infinite), asCALL_CDECL_OBJFIRST);
		/**
		 * @brief Whether the ammo is refilled to the maximum when the level starts
		 *
		 * False by default.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "bool replenishes", asOFFSET(jjWEAPON, Replenishes));
		/**
		 * @brief Whether an active shield fires in place of the weapon
		 *
		 * True by default for the blaster only.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "bool replacedByShield", asOFFSET(jjWEAPON, ReplacedByShield));
		/**
		 * @brief Whether the weapon fires air bubbles under water
		 *
		 * False by default.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "bool replacedByBubbles", asOFFSET(jjWEAPON, ReplacedByBubbles));
		/**
		 * @brief Whether gun crates and gun barrels can drop ammo of the weapon
		 *
		 * True by default for every weapon but the blaster.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "bool comesFromGunCrates", asOFFSET(jjWEAPON, ComesFromGunCrates));
		/**
		 * @brief Whether bullets turn towards where the player aims over a few shots
		 *
		 * Kept for scripts, the game's own weapons don't use it.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "bool gradualAim", asOFFSET(jjWEAPON, GradualAim));
		/**
		 * @brief How many shots one ammo is enough for
		 *
		 * With `WEAPON::POPCORN` how many ticks of firing. 1 by default, the toaster burns one ammo in 32 ticks then.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "int multiplier", asOFFSET(jjWEAPON, Multiplier));
		/**
		 * @brief Most ammo of the weapon a player can carry
		 *
		 * 0 or less means the default of 99, higher values are capped at 255. -1 by default.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "int maximum", asOFFSET(jjWEAPON, Maximum));
		/**
		 * @brief Gems a player hit by the weapon loses in Treasure Hunt
		 *
		 * 3 by default.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "int gemsLost", asOFFSET(jjWEAPON, GemsLost));
		/**
		 * @brief Gems a player hit by the powered-up weapon loses in Treasure Hunt
		 *
		 * 3 by default.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "int gemsLostPowerup", asOFFSET(jjWEAPON, GemsLostPowerup));
		/**
		 * @brief How the weapon fires while the fire key is held
		 *
		 * A @ref WEAPON::Style value.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "int8 style", asOFFSET(jjWEAPON, Style));
		/**
		 * @brief How many bullets the weapon fires at once
		 *
		 * @partialsupport Currently only used by weapons whose bullets a script behavior controls.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "SPREAD::Spread spread", asOFFSET(jjWEAPON, Spread));
		/** @brief Whether the sound of firing the weapon is played */
		engine->RegisterObjectProperty("jjWEAPON", "bool defaultSample", asOFFSET(jjWEAPON, DefaultSample));
		/**
		 * @brief Whether the weapon can be used in the level
		 *
		 * When false, players can't fire it and lose their ammo of it when the level starts. True by default.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "bool allowed", asOFFSET(jjWEAPON, Allowed));
		/**
		 * @brief Whether the weapon can be powered up in the level
		 *
		 * When false, players don't get or keep the powerup of it. True by default.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "bool allowedPowerup", asOFFSET(jjWEAPON, AllowedPowerup));
		/**
		 * @brief Whether a companion bird fires the weapon
		 *
		 * Otherwise the bird fires blaster bullets, whatever weapon the player has selected.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "bool comesFromBirds", asOFFSET(jjWEAPON, ComesFromBirds));
		/**
		 * @brief Whether a companion bird fires the weapon powered up
		 *
		 * Only when comesFromBirds is true and the player has the powerup of the weapon.
		 */
		engine->RegisterObjectProperty("jjWEAPON", "bool comesFromBirdsPowerup", asOFFSET(jjWEAPON, ComesFromBirdsPowerup));

		engine->SetDefaultNamespace("AIR");
		/**
		 * @brief What a character does when jump is pressed in the air
		 *
		 * Used by @ref jjCHARACTER::airJump.
		 */
		engine->RegisterEnum("Jump");
		engine->RegisterEnumValue("Jump", "NONE", airjumpNONE);	///< Nothing
		engine->RegisterEnumValue("Jump", "HELICOPTER", airjumpHELICOPTER);	///< Helicopter ears
		engine->RegisterEnumValue("Jump", "DOUBLEJUMP", airjumpSPAZ);	///< Another jump in the air
		engine->SetDefaultNamespace("GROUND");
		/**
		 * @brief What a character does when jump is pressed while crouching
		 *
		 * Used by @ref jjCHARACTER::groundJump.
		 */
		engine->RegisterEnum("Jump");
		engine->RegisterEnumValue("Jump", "CROUCH", groundjumpNONE);	///< Keeps crouching without jumping
		engine->RegisterEnumValue("Jump", "JUMP", groundjumpREGULARJUMP);	///< A plain jump that doesn't turn into a buttstomp
		engine->RegisterEnumValue("Jump", "JAZZ", groundjumpJAZZ);	///< The move of Jazz
		engine->RegisterEnumValue("Jump", "SPAZ", groundjumpSPAZ);	///< The move of Spaz
		engine->RegisterEnumValue("Jump", "LORI", groundjumpLORI);	///< The move of Lori
		engine->SetDefaultNamespace("");
		engine->RegisterObjectType("jjCHARACTER", sizeof(jjCHARACTER), asOBJ_REF | asOBJ_NOCOUNT);
		engine->RegisterGlobalFunction("jjCHARACTER@ get_jjCharacters(CHAR::Char)", asFUNCTION(get_jjCHARACTER), asCALL_CDECL);
		engine->RegisterObjectProperty("jjCHARACTER", "AIR::Jump airJump", asOFFSET(jjCHARACTER, airJump));
		engine->RegisterObjectProperty("jjCHARACTER", "GROUND::Jump groundJump", asOFFSET(jjCHARACTER, groundJump));
		engine->RegisterObjectProperty("jjCHARACTER", "int doubleJumpCountMax", asOFFSET(jjCHARACTER, doubleJumpCountMax));
		engine->RegisterObjectProperty("jjCHARACTER", "float doubleJumpXSpeed", asOFFSET(jjCHARACTER, doubleJumpXSpeed));
		engine->RegisterObjectProperty("jjCHARACTER", "float doubleJumpYSpeed", asOFFSET(jjCHARACTER, doubleJumpYSpeed));
		engine->RegisterObjectProperty("jjCHARACTER", "int helicopterDurationMax", asOFFSET(jjCHARACTER, helicopterDurationMax));
		engine->RegisterObjectProperty("jjCHARACTER", "float helicopterXSpeed", asOFFSET(jjCHARACTER, helicopterXSpeed));
		engine->RegisterObjectProperty("jjCHARACTER", "float helicopterYSpeed", asOFFSET(jjCHARACTER, helicopterYSpeed));
		engine->RegisterObjectProperty("jjCHARACTER", "bool canHurt", asOFFSET(jjCHARACTER, canHurt));
		engine->RegisterObjectProperty("jjCHARACTER", "bool canRun", asOFFSET(jjCHARACTER, canRun));
		engine->RegisterObjectProperty("jjCHARACTER", "bool morphBoxCycle", asOFFSET(jjCHARACTER, morphBoxCycle));
	}

	void LevelScriptLoader::RegisterLegacyPlayerDraw(asIScriptEngine* engine)
	{
		// TODO
		engine->RegisterObjectType("jjPLAYERDRAW", sizeof(jjPLAYERDRAW), asOBJ_REF | asOBJ_NOCOUNT);
		engine->RegisterObjectProperty("jjPLAYERDRAW", "bool name", asOFFSET(jjPLAYERDRAW, name));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "bool sprite", asOFFSET(jjPLAYERDRAW, sprite));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "bool sugarRush", asOFFSET(jjPLAYERDRAW, sugarRush));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "bool gunFlash", asOFFSET(jjPLAYERDRAW, gunFlash));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "bool invincibility", asOFFSET(jjPLAYERDRAW,invincibility));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "bool trail", asOFFSET(jjPLAYERDRAW, trail));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "bool morphingExplosions", asOFFSET(jjPLAYERDRAW, morphingExplosions));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "bool airboardBouncingMotion", asOFFSET(jjPLAYERDRAW, airboardBouncingMotion));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "bool airboardPuff", asOFFSET(jjPLAYERDRAW, airboardPuff));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "SPRITE::Mode spriteMode", asOFFSET(jjPLAYERDRAW, spriteMode));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "uint8 spriteParam", asOFFSET(jjPLAYERDRAW, spriteParam));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "LIGHT::Type lightType", asOFFSET(jjPLAYERDRAW, lightType));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "int8 light", asOFFSET(jjPLAYERDRAW, light));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "int layer", asOFFSET(jjPLAYERDRAW, layer));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "uint curFrame", asOFFSET(jjPLAYERDRAW, curFrame));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "int angle", asOFFSET(jjPLAYERDRAW, angle));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "float xOffset", asOFFSET(jjPLAYERDRAW, xOffset));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "float yOffset", asOFFSET(jjPLAYERDRAW, yOffset));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "float xScale", asOFFSET(jjPLAYERDRAW, xScale));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "float yScale", asOFFSET(jjPLAYERDRAW, yScale));
		engine->RegisterObjectProperty("jjPLAYERDRAW", "TEAM::Color flag", asOFFSET(jjPLAYERDRAW, flag));
		engine->RegisterObjectMethod("jjPLAYERDRAW", "bool get_shield(SHIELD::Shield) const", asMETHOD(jjPLAYERDRAW, get_shield), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYERDRAW", "bool set_shield(SHIELD::Shield, bool)", asMETHOD(jjPLAYERDRAW, set_shield), asCALL_THISCALL);
		engine->RegisterObjectMethod("jjPLAYERDRAW", "jjPLAYER@ get_player() const", asMETHOD(jjPLAYERDRAW, get_player), asCALL_THISCALL);
	}
}

#endif
